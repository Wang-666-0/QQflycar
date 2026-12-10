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
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90) ||
        !ctx.result.corner_preconfirmed) return 3;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_preconfirmed) return 6;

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

static void make_straight(void)
{
    int x, y;
    memset(frame, 35, sizeof(frame));
    for (y = 20; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
}

/* 误入类似环岛的圈后若驶上干净长直道，应自动脱困进入冷却期并放行后续直角。 */
static int check_circle_straight_escape(int side)
{
    int i;
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_CIRCLE;
    ctx.ring_entry_side = (int8_t)side;
    ctx.ring_perimeter_counts = 0;
    make_straight();
    for (i = 0; i < 11; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_CIRCLE) return 1;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_COOLDOWN) return 2;
    make_corner(side);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 3;
    return 0;
}

/* 出环切线对准出口（环圈向内侧剥离）或连续干净长直道时确认出口，同时保留短折边防误退。 */
static int check_clean_exit_confirm(int side)
{
    int i, x, y;
    /* 1. 车身已切线对准出环直道、环圈向内侧剥离时单帧即确认出口。 */
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_EXIT_READY;
    ctx.ring_entry_side = (int8_t)-side;
    ctx.ring_side = (int8_t)side;
    ctx.ring_exit_seen = 1;
    make_straight();
    for (y = 50; y <= 68; ++y)
    {
        int cx = 94 - side * (20 + (68 - y));
        for (x = cx - 2; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (!ctx.ring_exit_confirmed) return 1;

    /* 2. 短直边（6 帧）不能误确认；连续干净长直道满 10 帧兜底确认并直通后续直角。 */
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_EXIT_READY;
    ctx.ring_entry_side = (int8_t)-side;
    ctx.ring_side = (int8_t)side;
    ctx.ring_exit_seen = 1;
    make_straight();
    for (i = 0; i < 6; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_exit_confirmed) return 2;
    for (i = 0; i < 4; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (!ctx.ring_exit_confirmed) return 3;
    make_corner(side);
    for (i = 0; i < 2; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_COOLDOWN ||
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90) ||
        !ctx.result.corner_preconfirmed) return 4;
    return 0;
}

/* 冷却期内侧边残留环岛弧线不能误杀上方主线彻底断头的真实直角。 */
static int check_cooldown_residual_arc(int side)
{
    int x, y;
    make_straight();
    for (y = 64; y <= 79; ++y)
    {
        int cx = 94 - side * (22 + (y - 64));
        for (x = cx - 2; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    vision_init(&ctx);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (!ctx.last_ring_hint) return 1;

    make_corner(side);
    for (y = 64; y <= 79; ++y)
    {
        int cx = 94 - side * (22 + (y - 64));
        for (x = cx - 2; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_COOLDOWN;
    ctx.ring_cooldown_frames = 10;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.last_ring_hint ||
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 2;
    return 0;
}

/* 出环带偏角导致直角横臂在单行不足 44 像素时，5 行斜横臂包络仍应识别出直角。 */
static int check_tilted_corner(int side)
{
    int k, x, y;
    memset(frame, 35, sizeof(frame));
    for (y = 65; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (k = 0; k < 5; ++k)
    {
        int ry = 64 - k;
        int start = side > 0 ? (91 + k * 7) : (64 - k * 7);
        for (x = start; x < start + 30; ++x) frame[ry][x] = 220;
    }
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_COOLDOWN;
    ctx.ring_cooldown_frames = 10;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 1;
    return 0;
}

int main(void)
{
    int a = check_corner(-1, VISION_RING_COOLDOWN);
    int b = check_corner(1, VISION_RING_COOLDOWN);
    int c = check_corner(-1, VISION_RING_CIRCLE);
    int d = check_corner(1, VISION_RING_CIRCLE);
    int e = check_exit_handoff(-1), f = check_exit_handoff(1);
    int g = check_circle_straight_escape(-1) || check_circle_straight_escape(1);
    int h = check_clean_exit_confirm(-1) || check_clean_exit_confirm(1);
    int m = check_cooldown_residual_arc(-1) || check_cooldown_residual_arc(1);
    int n = check_tilted_corner(-1) || check_tilted_corner(1);
    if (a || b || c || d || e || f || g || h || m || n)
    {
        printf("ring/corner failed: %d %d %d %d %d %d %d %d %d %d\n",
               a, b, c, d, e, f, g, h, m, n);
        return 1;
    }
    puts("ring cooldown corner detection: OK");
    return 0;
}
