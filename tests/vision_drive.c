/* 宿主机测试：检查视觉状态和航向目标。 */
#include <math.h>
#include "../project/code/vision_drive.c"

static float observed_heading, observed_forward, observed_min_wheel;
static unsigned stop_count;

void control_drive_heading(float target_deg, float forward_mps,
                           float min_wheel_mps, float track_m)
{
    (void)track_m;
    observed_heading = target_deg;
    observed_forward = forward_mps;
    observed_min_wheel = min_wheel_mps;
}

void control_stop(void)
{
    observed_forward = 0.0f;
    ++stop_count;
}

static vision_result_t near_corner(int side, uint8_t row)
{
    return (vision_result_t){
        .feature = side > 0 ? VISION_TURN_LEFT : VISION_TURN_RIGHT,
        .error = (int16_t)(-side * 40),
        .confidence = 100,
        .far_rows = 30,
        .corner_angle_deg = (int8_t)(side * 90),
        .corner_row = row,
        .corner_entry_error = 4,
    };
}

int main(void)
{
    vision_result_t r = {0};
    const float heading = 12.0f;
    int i, side;
    unsigned stops_before;

    reset_vision();
    r.feature = VISION_STRAIGHT;
    r.confidence = 100;
    r.far_rows = 30;
    for (i = 0; i < 50; ++i) drive_from_vision(&r, heading);
    if (observed_forward < 0.69f) return __LINE__;

    /* 已经在高速直道，看到反向连续弯必须立即减速。 */
    r.feature = VISION_BEND;
    r.error = 20;
    r.switchback = 1;
    r.bend_strength = 25;
    drive_from_vision(&r, heading);
    if (observed_forward > 0.361f || observed_heading >= heading)
        return __LINE__;

    /* 新的反向弯要及时改变航向目标。 */
    r.error = -30;
    r.turn_transition = 1;
    drive_from_vision(&r, heading);
    if (observed_heading <= heading || corner_phase != CORNER_FOLLOW)
        return __LINE__;

    /* 刚出弯不能立刻恢复 0.70m/s；稳定后才逐步恢复。 */
    r.feature = VISION_STRAIGHT;
    r.error = 0;
    r.turn_transition = r.switchback = r.bend_strength = 0;
    drive_from_vision(&r, heading);
    if (observed_forward > 0.39f) return __LINE__;
    for (i = 0; i < 25; ++i) drive_from_vision(&r, heading);
    if (observed_forward < 0.69f) return __LINE__;

    /* 短视野和明显偏线分别限制速度，左右误差使用同一规则。 */
    r.confidence = 35;
    r.far_rows = 2;
    drive_from_vision(&r, heading);
    if (observed_forward > 0.321f || stop_count) return __LINE__;
    r.confidence = 100;
    r.far_rows = 30;
    for (i = -1; i <= 1; i += 2)
    {
        r.error = i * 35;
        r.turn_transition = 1;
        drive_from_vision(&r, heading);
        if (observed_forward > 0.361f ||
            (observed_heading - heading) * i >= 0.0f) return __LINE__;
    }

    /* 环岛保持降速，不接收新的独立直角动作。 */
    vision.ring_phase = VISION_RING_CIRCLE;
    r.error = r.turn_transition = 0;
    for (i = 0; i < 25; ++i) drive_from_vision(&r, heading);
    if (observed_forward > 0.461f) return __LINE__;
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_FOLLOW) return __LINE__;

    for (side = -1; side <= 1; side += 2)
    {
        float locked_heading;

        reset_vision();
        r = near_corner(side, FLYCAR_CORNER_ENTRY_ROW + 4);
        drive_from_vision(&r, heading);
        if (corner_phase != CORNER_APPROACH) return __LINE__;
        drive_from_vision(&r, heading);
        locked_heading = heading + side * 90.0f -
                         FLYCAR_STEER_DEG_PER_PX * r.corner_entry_error;
        if (corner_phase != CORNER_TURNING ||
            fabsf(observed_heading - locked_heading) > 0.001f ||
            (observed_heading - heading) * side <= 0.0f ||
            observed_min_wheel >= 0.0f) return __LINE__;

        /* 新横臂可以用于回接，先保留旧航向，再用两帧新入口确认。 */
        r = near_corner(-side, FLYCAR_CORNER_ENTRY_ROW + 4);
        drive_from_vision(&r, heading);
        if (corner_phase != CORNER_TURNING ||
            fabsf(observed_heading - locked_heading) > 0.001f) return __LINE__;
        drive_from_vision(&r, locked_heading - side * 10.0f);
        if (fabsf(observed_heading - locked_heading) > 0.001f) return __LINE__;
        drive_from_vision(&r, locked_heading - side * 10.0f);
        if (corner_phase == CORNER_TURNING || corner_phase == CORNER_REACQUIRE ||
            fabsf(observed_heading - locked_heading) < 0.001f) return __LINE__;
    }

    reset_vision();
    r = (vision_result_t){.feature = VISION_TURN_LEFT, .sparse_corner = 1};
    stops_before = stop_count;
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_FOLLOW || stop_count != stops_before + 1)
        return __LINE__;

    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW - 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    r = (vision_result_t){.feature = VISION_TURN_RIGHT, .sparse_corner = 1};
    stops_before = stop_count;
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_FOLLOW || stop_count != stops_before + 1)
        return __LINE__;

    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW - 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_APPROACH) return __LINE__;
    r = (vision_result_t){.feature = VISION_TURN_LEFT, .sparse_corner = 1};
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING || observed_heading <= heading)
        return __LINE__;

    r = (vision_result_t){.feature = VISION_LOST};
    vision.distance_counts += FLYCAR_CORNER_TRAVEL_COUNTS;
    stops_before = stop_count;
    drive_from_vision(&r, heading);
    if (observed_forward != 0.0f || stop_count != stops_before + 1)
        return __LINE__;

    reset_vision();
    stops_before = stop_count;
    drive_from_vision(&r, heading);
    if (observed_forward != 0.0f || stop_count != stops_before + 1)
        return __LINE__;

    /* 120°/135° 折角误锁 90° 后：斜切线不能提前退出，正对长直道满两帧可提前回接。 */
    reset_vision();
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING) return __LINE__;
    r = (vision_result_t){
        .feature = VISION_BEND, .confidence = 80, .far_rows = 12,
        .error = 5, .heading = 28
    };
    drive_from_vision(&r, heading + 45.0f);
    drive_from_vision(&r, heading + 45.0f);
    if (corner_phase != CORNER_TURNING) return __LINE__;
    r.feature = VISION_STRAIGHT;
    r.heading = 4;
    drive_from_vision(&r, heading + 45.0f);
    if (corner_phase != CORNER_TURNING) return __LINE__;
    drive_from_vision(&r, heading + 45.0f);
    if (corner_phase != CORNER_FOLLOW) return __LINE__;

    return 0;
}
