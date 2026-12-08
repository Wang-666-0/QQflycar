/* 验证直角数据与处理后 mask 位于同一坐标系；单独编译此文件。 */
#include "../project/code/vision.c"
#include <stdio.h>
#include <string.h>

static uint8_t frame[120][188];
static vision_context_t ctx;

static int check_corner(int direction)
{
    int x, y, widest = 0, wide_y = -1, near_sum = 0, near_count = 0;
    int anchor, sum = 0, count = 0;
    memset(frame, 35, sizeof(frame));
    for (y = 60; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (y = 57; y <= 63; ++y)
        for (x = direction > 0 ? 94 : 16; x <= (direction > 0 ? 172 : 94); ++x)
            frame[y][x] = 220;
    vision_init(&ctx);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != (direction > 0 ? -90 : 90)) return 1;
    for (y = 118; y >= 1; --y)
    {
        int width = ctx.result.right[y] - ctx.result.left[y] + 1;
        if (!ctx.result.valid[y]) continue;
        if (width >= WIDE_RUN_MIN && y > 120/6 && y < 120*5/6 && width > widest)
            { widest = width; wide_y = y; }
        if (y >= 120*2/3 && y <= 120*9/10)
            { near_sum += ctx.result.center[y]; ++near_count; }
    }
    if (wide_y < 0 || !near_count || ctx.result.corner_row != wide_y) return 2;
    anchor = near_sum / near_count;
    for (y = wide_y + 3; y < 119 && y <= wide_y + 120/4; ++y)
        if (ctx.result.valid[y] &&
            ctx.result.right[y] - ctx.result.left[y] + 1 <= NORMAL_RUN_MAX &&
            abs_i(ctx.result.center[y] - anchor) <= 188/8)
            { sum += ctx.result.center[y]; ++count; }
    if (count >= 3) anchor = sum / count;
    if (ctx.result.corner_entry_error != anchor - 188/2) return 3;
    return 0;
}

int main(void)
{
    int left = check_corner(-1), right = check_corner(1);
    if (left || right) { printf("left=%d right=%d\n", left, right); return 1; }
    puts("left/right corner coordinates match processed image: OK");
    return 0;
}
