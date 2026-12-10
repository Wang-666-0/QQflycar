/* 出环冷却期仍须能识别独立直角；此测试使用未透视的合成二值线。 */
#define VISION_PERSPECTIVE_ENABLE 0
#include "../project/code/vision.c"
#include <stdio.h>
#include <string.h>

static uint8_t frame[120][188];
static vision_context_t ctx;

static int check_corner(int side, vision_ring_phase_t phase)
{
    int x, y, i;
    memset(frame, 35, sizeof(frame));
    for (y = 60; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (y = 57; y <= 63; ++y)
        for (x = side > 0 ? 94 : 16; x <= (side > 0 ? 172 : 94); ++x)
            frame[y][x] = 220;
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

int main(void)
{
    int a = check_corner(-1, VISION_RING_COOLDOWN);
    int b = check_corner(1, VISION_RING_COOLDOWN);
    int c = check_corner(-1, VISION_RING_CIRCLE);
    int d = check_corner(1, VISION_RING_CIRCLE);
    if (a || b || c || d)
    {
        printf("ring/corner failed: %d %d %d %d\n", a, b, c, d);
        return 1;
    }
    puts("ring cooldown corner detection: OK");
    return 0;
}
