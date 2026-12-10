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
    /* 第一帧直接拉满 0.70 m/s，取消慢加速爬坡。 */
    drive_from_vision(&r, heading);
    if (fabsf(observed_forward - 0.70f) > 0.001f) return __LINE__;

    /* 连续反向弯保持 0.70 m/s 满速，并及时输出渐进增强转向角。 */
    r.feature = VISION_BEND;
    r.error = 20;
    r.switchback = 1;
    r.bend_strength = 25;
    drive_from_vision(&r, heading);
    if (fabsf(observed_forward - 0.70f) > 0.001f || observed_heading >= heading)
        return __LINE__;

    /* 新的反向弯要及时改变航向目标。 */
    r.error = -30;
    r.turn_transition = 1;
    drive_from_vision(&r, heading);
    if (fabsf(observed_forward - 0.70f) > 0.001f ||
        observed_heading <= heading || corner_phase != CORNER_FOLLOW)
        return __LINE__;

    /* 出弯同样直接保持 0.70 m/s，无爬坡迟滞。 */
    r.feature = VISION_STRAIGHT;
    r.error = 0;
    r.turn_transition = r.switchback = r.bend_strength = 0;
    drive_from_vision(&r, heading);
    if (fabsf(observed_forward - 0.70f) > 0.001f) return __LINE__;

    /* 短视野和明显偏线均保持 0.70 m/s 满速，大偏差比小偏差具有更高单位像素转向增益。 */
    r.confidence = 35;
    r.far_rows = 2;
    drive_from_vision(&r, heading);
    if (fabsf(observed_forward - 0.70f) > 0.001f || stop_count) return __LINE__;
    r.confidence = 100;
    r.far_rows = 30;
    for (i = -1; i <= 1; i += 2)
    {
        r.error = i * 35;
        r.turn_transition = 1;
        drive_from_vision(&r, heading);
        if (fabsf(observed_forward - 0.70f) > 0.001f ||
            (observed_heading - heading) * i >= 0.0f) return __LINE__;
    }

    /* 环岛同样保持 0.70 m/s 满速，不接收新的独立直角动作。 */
    vision.ring_phase = VISION_RING_CIRCLE;
    r.error = r.turn_transition = 0;
    drive_from_vision(&r, heading);
    if (fabsf(observed_forward - 0.70f) > 0.001f) return __LINE__;
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_FOLLOW) return __LINE__;

    /* 冷却期允许后续独立直角，但有环岛支线提示时仍禁止锁角。 */
    reset_vision();
    vision.ring_phase = VISION_RING_COOLDOWN;
    vision.last_ring_hint = 1;
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_FOLLOW) return __LINE__;
    vision.last_ring_hint = 0;
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING) return __LINE__;

    /* 出环已两帧确认的直角交接帧应即刻锁角，无需再等第 3 帧。 */
    reset_vision();
    vision.ring_phase = VISION_RING_COOLDOWN;
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    r.corner_preconfirmed = 1;
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING) return __LINE__;

    /* 冷却期内已连续两帧确认接近直角后，单帧旁线闪烁不应清空待锁直角。 */
    reset_vision();
    vision.ring_phase = VISION_RING_COOLDOWN;
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW - 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_APPROACH) return __LINE__;
    vision.last_ring_hint = 1;
    r.corner_angle_deg = 0;
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_APPROACH) return __LINE__;
    vision.last_ring_hint = 0;
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 2);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING) return __LINE__;

    /* 编码器累计环内转角满 235° 后（大小环岛通用），无需满 8 个图像角点也应自动开放出口选线。 */
    for (side = -1; side <= 1; side += 2)
    {
        reset_vision();
        r = (vision_result_t){.feature = VISION_STRAIGHT, .confidence = 90, .far_rows = 20};
        drive_from_vision(&r, heading);
        vision.ring_phase = VISION_RING_CIRCLE;
        vision.ring_entry_side = (int8_t)side;
        drive_from_vision(&r, heading - side * 180.0f);
        if (vision.ring_phase != VISION_RING_CIRCLE || vision.ring_lap_turned)
            return __LINE__;
        drive_from_vision(&r, heading - side * 250.0f);
        if (vision.ring_phase != VISION_RING_EXIT_READY || !vision.ring_lap_turned)
            return __LINE__;

        /* Y 岔路顶部人字汇合若误触发环岛态，车身朝远离汇入支线的方向拐回主干（turned <= -12°）时立即退回 IDLE。 */
        reset_vision();
        r = (vision_result_t){.feature = VISION_STRAIGHT, .confidence = 90, .far_rows = 20};
        drive_from_vision(&r, heading);
        vision.ring_phase = VISION_RING_CIRCLE;
        vision.ring_entry_side = (int8_t)side;
        drive_from_vision(&r, heading + side * 18.0f);
        if (vision.ring_phase != VISION_RING_IDLE) return __LINE__;
        r = near_corner(-1, FLYCAR_CORNER_ENTRY_ROW + 4);
        drive_from_vision(&r, heading + side * 18.0f);
        drive_from_vision(&r, heading + side * 18.0f);
        if (corner_phase != CORNER_TURNING) return __LINE__;
    }

    /* 若前序 ~50° 钝角曾误锁 90°，远处（row < ENTRY_ROW）的反向 Z 弯横臂绝不能在半途提前打断当前直角；
       只有反向新直角已抵近入弯线（row >= ENTRY_ROW）时才允许两帧解锁交接。 */
    reset_vision();
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING) return __LINE__;
    r = near_corner(-1, FLYCAR_CORNER_ENTRY_ROW - 12);
    drive_from_vision(&r, heading + 50.0f);
    drive_from_vision(&r, heading + 50.0f);
    if (corner_phase != CORNER_TURNING || corner_target_deg != 90) return __LINE__;
    r = near_corner(-1, FLYCAR_CORNER_ENTRY_ROW + 4);
    r.corner_entry_error = 44;
    drive_from_vision(&r, heading + 50.0f);
    if (corner_phase != CORNER_TURNING) return __LINE__;
    drive_from_vision(&r, heading + 50.0f);
    if (corner_phase != CORNER_APPROACH || corner_target_deg != -90) return __LINE__;
    drive_from_vision(&r, heading + 50.0f);
    if (corner_phase != CORNER_TURNING || corner_target_deg != -90) return __LINE__;

    /* 斜向入弯主干偏航补偿 + 起点窄 U 弯（已驶过旧弯圆弧行程后紧接同向直角）必须补足完整转角。 */
    reset_vision();
    r = near_corner(-1, FLYCAR_CORNER_ENTRY_ROW + 2);
    r.valid_rows = 50;
    r.corner_stem_yaw_deg = -22;
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING ||
        observed_heading > heading - 110.0f) return __LINE__;
    reset_vision();
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 1);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    if (corner_phase != CORNER_TURNING) return __LINE__;
    vision.distance_counts += FLYCAR_CORNER_TRAVEL_COUNTS / 3u + 100u;
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    r.corner_entry_error = 36;
    drive_from_vision(&r, corner_heading_deg - 12.0f);
    drive_from_vision(&r, corner_heading_deg - 12.0f);
    if (corner_phase != CORNER_APPROACH) return __LINE__;
    drive_from_vision(&r, corner_heading_deg - 12.0f);
    if (corner_phase != CORNER_TURNING) return __LINE__;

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
            fabsf(observed_forward - 0.70f) > 0.001f ||
            fabsf(observed_heading - locked_heading) > 0.001f ||
            (observed_heading - heading) * side <= 0.0f ||
            observed_min_wheel != 0.0f) return __LINE__;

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

    /* 同向连续弯：旧弯接近完成且新角在远处，确认后允许识别下一弯。 */
    for (side = -1; side <= 1; side += 2)
    {
        float locked;
        reset_vision();
        r = near_corner(side, FLYCAR_CORNER_ENTRY_ROW + 4);
        drive_from_vision(&r, heading);
        drive_from_vision(&r, heading);
        locked = corner_heading_deg;
        r = near_corner(side, FLYCAR_CORNER_ENTRY_ROW - FLYCAR_NEXT_CORNER_ROW_MARGIN - 1);
        drive_from_vision(&r, locked - side * 4.0f);
        if (corner_phase != CORNER_REACQUIRE) return __LINE__;
        drive_from_vision(&r, locked - side * 4.0f);
        if (corner_phase != CORNER_APPROACH || corner_target_deg != side * 90)
            return __LINE__;

        /* 新角已接近入弯行，但比旧角更远，仍应交接；同一旧角不能重复触发。 */
        reset_vision();
        r = near_corner(side, FLYCAR_CORNER_ENTRY_ROW + 20);
        drive_from_vision(&r, heading);
        drive_from_vision(&r, heading);
        locked = corner_heading_deg;
        drive_from_vision(&r, locked - side * 4.0f);
        drive_from_vision(&r, locked - side * 4.0f);
        if (corner_phase != CORNER_REACQUIRE) return __LINE__;
        r = near_corner(side, FLYCAR_CORNER_ENTRY_ROW + 4);
        drive_from_vision(&r, locked - side * 4.0f);
        drive_from_vision(&r, locked - side * 4.0f);
        if (corner_phase != CORNER_APPROACH) return __LINE__;
        drive_from_vision(&r, locked - side * 4.0f);
        if (corner_phase != CORNER_TURNING) return __LINE__;
    }

    /* 出弯后跟近处线修正，丢线仍立即停止。 */
    reset_vision();
    r = near_corner(1, FLYCAR_CORNER_ENTRY_ROW + 4);
    drive_from_vision(&r, heading);
    drive_from_vision(&r, heading);
    {
        float locked = corner_heading_deg;
        r = (vision_result_t){.feature = VISION_STRAIGHT, .confidence = 80,
                              .far_rows = 12, .error = 0};
        for (i = VISION_MAX_H * 2 / 3; i < VISION_MAX_H; ++i)
        {
            r.valid[i] = 1;
            r.center[i] = VISION_MAX_W / 2 + 20;
        }
        drive_from_vision(&r, locked);
        drive_from_vision(&r, locked);
        if (corner_phase != CORNER_FOLLOW || observed_heading >= locked ||
            corner_recenter_frames != FLYCAR_CORNER_RECENTER_FRAMES - 1)
            return __LINE__;
        r.feature = VISION_LOST;
        stops_before = stop_count;
        drive_from_vision(&r, locked);
        if (stop_count != stops_before + 1 || corner_recenter_frames) return __LINE__;
    }
    return 0;
}
