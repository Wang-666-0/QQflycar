/* 宿主机测试：只检查视觉给出的轮速目标，不替代电机闭环或实车测试。 */
#define vision_run static vision_firmware_main
#include "../project/code/vision_main.c"
#undef vision_run

static float observed_left, observed_right;
static unsigned stop_count;

void control_set_target(float left, float right)
{
    observed_left = left;
    observed_right = right;
}

void control_stop(void)
{
    observed_left = observed_right = 0.0f;
    ++stop_count;
}

static float observed_base(void)
{
    return (observed_left + observed_right) / 2.0f;
}

int main(void)
{
    vision_result_t r = {0};
    int i;
    vision_init(&vision);
    r.feature = VISION_STRAIGHT;
    r.confidence = 100;
    r.far_rows = 30;
    for (i = 0; i < 50; ++i) drive_from_vision(&r);
    if (observed_base() < 0.49f) return __LINE__;

    /* 已经在高速直道，看到反向连续弯必须立即减速。 */
    r.feature = VISION_BEND;
    r.error = 20;
    r.switchback = 1;
    r.bend_strength = 25;
    drive_from_vision(&r);
    if (observed_base() > 0.281f || observed_left <= observed_right)
        return __LINE__;

    /* 上一个右直角的命令/续转资格不能压住已确认的左弯。 */
    corner_recovery_side = 1;
    corner_recent_frames = 4;
    last_steer_correction = 0.35f;
    last_steer_feature = VISION_TURN_RIGHT;
    r.error = -30;
    r.turn_transition = 1;
    drive_from_vision(&r);
    if (observed_left >= observed_right || corner_recovery_side)
        return __LINE__;

    /* 刚出弯不能立刻恢复 0.50m/s；稳定后才逐步恢复。 */
    r.feature = VISION_STRAIGHT;
    r.error = 0;
    r.turn_transition = r.switchback = r.bend_strength = 0;
    drive_from_vision(&r);
    if (observed_base() > 0.31f) return __LINE__;
    for (i = 0; i < 25; ++i) drive_from_vision(&r);
    if (observed_base() < 0.49f) return __LINE__;

    /* 短视野和明显偏线分别限制速度，左右误差使用同一规则。 */
    r.confidence = 35;
    r.far_rows = 2;
    drive_from_vision(&r);
    if (observed_base() > 0.251f || stop_count) return __LINE__;
    r.confidence = 100;
    r.far_rows = 30;
    for (i = -1; i <= 1; i += 2)
    {
        r.error = i * 35;
        r.turn_transition = 1;
        drive_from_vision(&r);
        if (observed_base() > 0.281f ||
            (observed_left - observed_right) * i <= 0) return __LINE__;
    }

    /* 环岛保持降速；短时丢线续转预算用尽必须停车。 */
    vision.ring_phase = VISION_RING_CIRCLE;
    r.error = r.turn_transition = 0;
    for (i = 0; i < 25; ++i) drive_from_vision(&r);
    if (observed_base() > 0.351f) return __LINE__;
    vision.ring_phase = VISION_RING_IDLE;
    r.feature = VISION_TURN_LEFT;
    r.sparse_corner = 1;
    r.confidence = 5;
    r.error = -40;
    for (i = 0; i < FLYCAR_CORNER_RECOVERY_FRAMES; ++i)
    {
        drive_from_vision(&r);
        if (observed_left >= observed_right || stop_count) return __LINE__;
    }
    drive_from_vision(&r);
    if (observed_base() != 0.0f || stop_count != 1) return __LINE__;
    return 0;
}
