/* 出环冷却期仍须能识别独立直角；此测试使用未透视的合成二值线。 */
#define VISION_PERSPECTIVE_ENABLE 0
#include "../project/code/vision.c"
#include <stdio.h>
#include <string.h>

static uint8_t frame[120][188];
static vision_context_t ctx;

static void make_corner(int side)
{
    int x, y;
    memset(frame, 35, sizeof(frame));
    for (y = 60; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (y = 57; y <= 63; ++y)
        for (x = side > 0 ? 94 : 16; x <= (side > 0 ? 172 : 94); ++x)
            frame[y][x] = 220;
}

static int check_corner(int side, vision_ring_phase_t phase)
{
    int i;
    make_corner(side);
    vision_init(&ctx);
    ctx.ring_phase = phase;
    ctx.ring_cooldown_frames = 10;
    for (i = 0; i < 2; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.last_ring_hint) return 1;
    if (phase == VISION_RING_COOLDOWN)
    {
        if (ctx.ring_phase != VISION_RING_COOLDOWN || ctx.ring_cooldown_frames != 8)
            return 2;
        if (ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 3;
    }
    else if (ctx.result.corner_angle_deg != 0) return 4;
    return 0;
}

/* 已选择出口后立即遇到直角：必须两帧同向，并保留未确认出口的保护。 */
static int check_exit_handoff(int side)
{
    int i;
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_EXIT_READY;
    ctx.ring_entry_side = -side;
    ctx.ring_exit_seen = 1;
    ctx.ring_exit_confirmed = 1;
    make_corner(side);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_EXIT_READY || ctx.ring_exit_corner_frames != 1 ||
        ctx.result.corner_angle_deg) return 1;
    make_corner(-side);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_EXIT_READY || ctx.ring_exit_corner_frames != 1 ||
        ctx.ring_exit_corner_side != -side) return 5;
    /* 一帧无对比画面必须打断连续确认。 */
    memset(frame, 35, sizeof(frame));
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_exit_corner_frames) return 2;
    make_corner(side);
    for (i = 0; i < 2; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_COOLDOWN ||
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 3;

    /* 只看过出口提示，不能因为横臂就跳过出口选择验证。 */
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_EXIT_READY;
    ctx.ring_entry_side = -side;
    ctx.ring_exit_seen = 1;
    for (i = 0; i < 3; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_EXIT_READY || ctx.ring_exit_confirmed ||
        ctx.result.corner_angle_deg) return 4;
    return 0;
}

int main(void)
{
    int a = check_corner(-1, VISION_RING_COOLDOWN);
    int b = check_corner(1, VISION_RING_COOLDOWN);
    int c = check_corner(-1, VISION_RING_CIRCLE);
    int d = check_corner(1, VISION_RING_CIRCLE);
    int e = check_exit_handoff(-1), f = check_exit_handoff(1);
    if (a || b || c || d || e || f)
    {
        printf("ring/corner failed: %d %d %d %d %d %d\n", a, b, c, d, e, f);
        return 1;
    }
    puts("ring cooldown corner detection: OK");
    return 0;
}
