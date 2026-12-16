#include "../project/code/vision.h"

#include <stdio.h>
#include <string.h>

#define W 188
#define H 120

static uint8_t frame[H][W];
static vision_context_t vision;

static void clear_frame(void)
{
    memset(frame, 35, sizeof(frame));
    vision_init(&vision);
}

static void empty_frame(void)
{
    memset(frame, 35, sizeof(frame));
}

static void rotate_frame_180(void)
{
    int i;
    for (i = 0; i < W * H / 2; ++i)
    {
        uint8_t t = (&frame[0][0])[i];
        (&frame[0][0])[i] = (&frame[0][0])[W * H - 1 - i];
        (&frame[0][0])[W * H - 1 - i] = t;
    }
}

static void plot(int x, int y, int radius)
{
    int dx, dy;
    for (dy = -radius; dy <= radius; ++dy)
        for (dx = -radius; dx <= radius; ++dx)
            if (x + dx >= 0 && x + dx < W && y + dy >= 0 && y + dy < H)
                frame[y + dy][x + dx] = 220;
}

static void line(int x0, int y0, int x1, int y1, int radius)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    for (;;)
    {
        int e2;
        plot(x0, y0, radius);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

static int check(const char *name, vision_feature_t expected, int sign)
{
    const vision_result_t *r;
    vision_process(&vision, &frame[0][0], W, H, W);
    r = &vision.result;
    printf("%-12s feature=%-11s error=%4d heading=%4d curve=%4d preview=%3u confidence=%3u threshold=%3u\n",
           name, vision_feature_name(r->feature), r->error,
           r->heading, r->curvature, (unsigned)r->preview_percent,
           (unsigned)r->confidence, (unsigned)r->threshold);
    if (r->feature != expected || (sign < 0 && r->error >= -5) ||
        (sign > 0 && r->error <= 5) || (sign == 0 &&
         (r->error < -5 || r->error > 5))) return 1;
    return 0;
}

/* Same fixture runs with perspective off and through the simulated camera. */
static int check_zigzag(int side, int exiting)
{
    clear_frame();
    if (exiting)
    {
        vision.ring_phase = VISION_RING_EXIT_READY;
        vision.ring_entry_side = (int8_t)side;
        vision.ring_exit_seen = vision.ring_exit_confirmed = 1;
    }
    line(94, 1, 94, 54, 3);
    line(94, 54, 94 - side * 26, 65, 3);
    line(94 - side * 26, 65, 94, 76, 3);
    line(94, 76, 94 + side * 30, 88, 3);
    line(94 + side * 30, 88, 94, 102, 3);
    line(94, 102, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (!vision.result.switchback || side * vision.result.error <= 10 || vision.result.preview_percent == 100)
    {
        printf("zigzag side=%d exiting=%d error=%d preview=%u feature=%s\n",
               side, exiting, vision.result.error, vision.result.preview_percent,
               vision_feature_name(vision.result.feature));
        return 1;
    }
    return vision.result.feature != (exiting ? VISION_RING_EXIT : VISION_BEND);
}

/* 从 Y 字汇合的任一支路驶向主干，入口保护已过期。 */
static int check_fork_rejoin(int branch_side)
{
    int i, trunk_error;
    clear_frame();
    vision.fork_first_side = (int8_t)-branch_side;
    vision.fork_passes = 1;
    /* 前一帧曾误报侧线，本帧确认汇合后须清除旧候选。 */
    vision.ring_hint_frames = 1;
    vision.ring_entry_side = (int8_t)-branch_side;
    line(94, 119, 94, 76, 3);
    line(94, 76, 94 - branch_side * 9, 56, 3);
    line(94 - branch_side * 9, 56, 94 - branch_side * 29, 0, 3);
    line(94 - branch_side * 64, 109, 94 - branch_side * 9, 56, 3);
    for (i = 0; i < 3; ++i)
        vision_process(&vision, &frame[0][0], W, H, W);
    trunk_error = vision.result.center[36] - (94 - branch_side * 16);
    if (vision.ring_phase != VISION_RING_IDLE || vision.last_ring_hint ||
        vision.ring_hint_frames ||
        vision.result.feature == VISION_FORK || vision.fork_passes != 1 ||
        !vision.result.valid[36] || trunk_error < -8 || trunk_error > 8)
    {
        printf("fork rejoin side=%d ring=%d hint=%d feature=%s x36=%d\n",
               branch_side, vision.ring_phase, vision.last_ring_hint,
               vision_feature_name(vision.result.feature), vision.result.center[36]);
        return 1;
    }
    /* 汇合后遇到同侧真正分出的环岛，不能被前一段的处理遮掉。 */
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 94 + branch_side * 46, 65, 3);
    line(94 + branch_side * 46, 65, 94 + branch_side * 46, 40, 3);
    line(94 + branch_side * 46, 40, 94, 25, 3);
    for (i = 0; i < 2; ++i)
        vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_ENTER || vision.ring_entry_side != branch_side)
    {
        printf("ring after fork rejoin side=%d skipped\n", branch_side);
        return 1;
    }
    return 0;
}

int main(void)
{
    int failed = 0, i, short_error, long_error;
    const int8_t right_route[] = {1};
    clear_frame();
    line(94, 0, 94, 119, 3);
    failed += check("straight", VISION_STRAIGHT, 0);

    clear_frame();
    line(94, 0, 94, 119, 3);
    for (i = 0; i < W * H; ++i)
        (&frame[0][0])[i] = (uint8_t)(255 - (&frame[0][0])[i]);
    vision_set_line_polarity(&vision, VISION_LINE_DARK);
    failed += check("dark line", VISION_STRAIGHT, 0);

    clear_frame();
    line(94, 119, 140, 0, 3);
    vision_set_preview(&vision, 50);
    failed += check("bend", VISION_BEND, 1);
    if (vision.result.preview_percent <= 50) ++failed;

    clear_frame();
    line(94, 119, 48, 0, 3);
    vision_set_preview(&vision, 50);
    failed += check("left preview", VISION_BEND, -1);
    if (vision.result.preview_percent <= 50) ++failed;

    /* 远处孤立的另一条白线不能触发增强前瞻。 */
    clear_frame();
    line(94, 119, 94, 65, 3);
    line(140, 45, 140, 30, 3);
    vision_set_preview(&vision, 50);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.preview_percent > 50) ++failed; /* 断线时可收近前瞻，但不能错误增大 */

    /* 赛道视频中的折角含一段 45 度过渡线，而非单个横向直角白条。 */
    clear_frame();
    line(94, 119, 94, 75, 3);
    line(94, 75, 135, 35, 3);
    line(135, 35, 135, 0, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("chamfer      feature=%s error=%d heading=%d curvature=%d confidence=%u\n",
           vision_feature_name(vision.result.feature), vision.result.error,
           vision.result.heading, vision.result.curvature,
           (unsigned)vision.result.confidence);
    if (vision.result.feature == VISION_LOST || vision.result.error <= 12)
        ++failed;

    clear_frame();
    line(94, 119, 94, 75, 3);
    line(94, 75, 53, 35, 3);
    line(53, 35, 53, 0, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature == VISION_LOST || vision.result.error >= -12)
        ++failed;

    clear_frame();
    line(94, 119, 94, 60, 3);
    line(94, 60, 172, 60, 3);
    failed += check("right angle", VISION_TURN_RIGHT, 1);
    if (vision.result.confidence < 40) ++failed;

    clear_frame();
    line(94, 119, 94, 60, 3);
    line(94, 60, 16, 60, 3);
    failed += check("left angle", VISION_TURN_LEFT, -1);

    /* 直角白线已到车底：近处没有线，只剩远处单侧横臂。
       必须先见过主线，且最多短时续认；不能把孤立横线当作直角。 */
    clear_frame();
    line(16, 60, 94, 60, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_LOST) ++failed;
    clear_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    for (i = 0; i < 4; ++i)
    {
        empty_frame();
        line(16, 60, 94, 60, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (i < 3 && (vision.result.feature != VISION_TURN_LEFT ||
                      !vision.result.sparse_corner || vision.result.error >= -12))
            ++failed;
    }
    if (vision.result.feature != VISION_LOST) ++failed;
    clear_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    empty_frame();
    line(94, 60, 172, 60, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_TURN_RIGHT ||
        !vision.result.sparse_corner || vision.result.error <= 12) ++failed;

    /* 低机位时横向白线会占较多图像行，仍需按直角处理。 */
    clear_frame();
    line(94, 119, 94, 60, 3);
    line(94, 60, 16, 60, 8);
    failed += check("thick left", VISION_TURN_LEFT, -1);

    /* 上方残留一小段白线时，单侧横臂仍应优先判为直角。 */
    clear_frame();
    line(94, 119, 94, 60, 3);
    line(94, 60, 172, 60, 3);
    line(94, 57, 94, 38, 3);
    failed += check("turn not cross", VISION_TURN_RIGHT, 1);

    clear_frame();
    line(94, 119, 94, 60, 3);
    line(94, 60, 172, 60, 3);
    rotate_frame_180();
    vision_set_rotate_180(&vision, 1);
    failed += check("rotated turn", VISION_TURN_RIGHT, 1);

    clear_frame();
    line(94, 119, 94, 60, 3);
    line(94, 60, 16, 60, 3);
    rotate_frame_180();
    vision_set_rotate_180(&vision, 1);
    failed += check("rotated left", VISION_TURN_LEFT, -1);

    /* 近处短横臂左右近似对称，远一点的最长横臂明确指向左侧。 */
    clear_frame();
    line(94, 119, 94, 50, 2);
    line(70, 70, 118, 70, 2);
    line(16, 60, 94, 60, 2);
    failed += check("widest left", VISION_TURN_LEFT, -1);

    /* 同一个直角由远到近：转向量应逐步增加，短暂遮挡不能立刻回正。
       新线出现后又必须解除锁定，避免直角后继续朝旧方向打舵。 */
    clear_frame();
    line(94, 119, 94, 45, 3);
    line(94, 45, 172, 45, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    short_error = vision.result.error;
    if (vision.result.feature != VISION_TURN_RIGHT || short_error <= 5)
        ++failed;
    empty_frame();
    line(94, 119, 94, 70, 3);
    line(94, 70, 172, 70, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    long_error = vision.result.error;
    if (vision.result.feature != VISION_TURN_RIGHT ||
        long_error <= short_error + 4) ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_TURN_RIGHT ||
        vision.result.error <= 5) ++failed;
    for (i = 0; i < 3; ++i)
    {
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    if (vision.result.feature != VISION_STRAIGHT ||
        vision.result.error < -5 || vision.result.error > 5) ++failed;

    clear_frame();
    line(94, 119, 94, 70, 3);
    line(94, 70, 16, 70, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_TURN_LEFT ||
        vision.result.error >= -12) ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(3, 60, 184, 60, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_CROSS ||
        vision.corner_side != 0) ++failed;

    clear_frame();
    line(94, 0, 94, 119, 3);
    line(3, 60, 184, 60, 3);
    vision_set_preview(&vision, 50);
    failed += check("cross", VISION_CROSS, 0);
    if (vision.result.preview_percent != 50) ++failed;

    clear_frame();
    line(100, 0, 100, 119, 3);
    line(3, 60, 184, 60, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("cross offset feature=%s error=%d\n",
           vision_feature_name(vision.result.feature), vision.result.error);
    if (vision.result.feature != VISION_CROSS ||
        vision.result.error < 1 || vision.result.error > 5) ++failed;

    clear_frame();
    line(94, 0, 94, 119, 3);
    for (i = 0; i < 90; ++i)
        frame[(i * 37) % H][(i * 53) % W] = 255;
    failed += check("noise", VISION_STRAIGHT, 0);

    clear_frame();
    failed += check("lost", VISION_LOST, 0);

    clear_frame();
    line(94, 119, 94, 70, 3);
    line(94, 70, 54, 8, 3);
    line(94, 70, 134, 8, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_FORK ||
        (vision.result.error >= -5 && vision.result.error <= 5)) ++failed;

    clear_frame();
    line(94, 119, 94, 70, 3);
    line(94, 70, 54, 8, 3);
    line(94, 70, 134, 8, 3);
    vision_set_fork_route(&vision, right_route, 1);
    failed += check("fork route", VISION_FORK, 1);

    /* 环内出现同样的分叉形状时，普通赛道的岔路记忆不能抢走主线。 */
    vision.ring_phase = VISION_RING_CIRCLE;
    vision.ring_entry_side = -1;
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 70, 54, 8, 3);
    line(94, 70, 134, 8, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.center[50] < 85 || vision.result.center[50] > 103)
        ++failed;

    clear_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 140, 65, 3);
    line(140, 65, 140, 40, 3);
    line(140, 40, 94, 25, 3);
    /* 连续两帧才确认环岛入口，避免单帧平行线把追线拉偏。 */
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature == VISION_FORK || vision.fork_active ||
        vision.fork_first_side) ++failed;
    failed += check("ring hint", VISION_RING_RIGHT, 1);

    clear_frame();
    line(94, 0, 94, 119, 3);
    line(117, 60, 121, 60, 1);
    line(137, 60, 141, 60, 1);
    line(157, 60, 161, 60, 1);
    failed += check("side specks", VISION_STRAIGHT, 0);

    clear_frame();
    line(94, 0, 94, 119, 3);
    line(52, 30, 52, 90, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("parallel     center=%d error=%d feature=%s\n",
           vision.result.center[60], vision.result.error,
           vision_feature_name(vision.result.feature));
    if (!vision.result.valid[60] || vision.result.center[60] < 85 ||
        vision.result.center[60] > 103 || vision.ring_phase != VISION_RING_IDLE)
        ++failed;

    /* 两条静止的邻近赛道线也不能伪造一个弯曲的环岛支线。 */
    clear_frame();
    line(94, 0, 94, 119, 3);
    line(52, 30, 52, 90, 3);
    line(20, 30, 20, 90, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_IDLE ||
        vision.result.error < -5 || vision.result.error > 5) ++failed;

    /* 两条相邻线一直在近处并行，不能在中远处套用岔路选左偏好。 */
    clear_frame();
    line(100, 0, 100, 119, 3);
    line(80, 0, 80, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("nearby lines center=%d error=%d phase=%d\n",
           vision.result.center[60], vision.result.error, vision.ring_phase);
    if (!vision.result.valid[60] || vision.result.center[60] < 95 ||
        vision.result.center[60] > 105 || vision.ring_phase != VISION_RING_IDLE)
        ++failed;

    /* 右顶点驶入时的左侧支线可容忍一帧遮挡，但不能靠单帧就入环。 */
    clear_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 48, 65, 3);
    line(48, 65, 48, 40, 3);
    line(48, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("right entry first hint=%d phase=%d\n",
           vision.last_ring_hint, vision.ring_phase);
    if (vision.last_ring_hint != -1 ||
        vision.ring_phase != VISION_RING_IDLE) ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("right entry gap hint=%d phase=%d\n",
           vision.last_ring_hint, vision.ring_phase);
    if (vision.last_ring_hint != 0 ||
        vision.ring_phase != VISION_RING_IDLE) ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 48, 65, 3);
    line(48, 65, 48, 40, 3);
    line(48, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("right entry second hint=%d phase=%d feature=%s\n",
           vision.last_ring_hint, vision.ring_phase,
           vision_feature_name(vision.result.feature));
    if (vision.ring_phase != VISION_RING_ENTER ||
        vision.result.feature != VISION_RING_LEFT) ++failed;

    clear_frame();
    line(94, 119, 140, 0, 3);
    vision_set_preview(&vision, 20);
    vision_process(&vision, &frame[0][0], W, H, W);
    short_error = vision.result.error;
    clear_frame();
    line(94, 119, 140, 0, 3);
    vision_set_preview(&vision, 80);
    vision_process(&vision, &frame[0][0], W, H, W);
    long_error = vision.result.error;
    printf("preview      short=%d long=%d\n", short_error, long_error);
    if (long_error <= short_error + 5) ++failed;

    clear_frame();
    line(94, 119, 94, 85, 3);
    line(94, 85, 100, 60, 3);
    line(100, 60, 150, 0, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("curved path  heading=%d curvature=%d preview=%u\n",
           vision.result.heading, vision.result.curvature,
           (unsigned)vision.result.preview_percent);
    if (vision.result.curvature < 6) ++failed;

    clear_frame();
    line(165, 0, 165, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    memset(frame, 35, sizeof(frame));
    line(40, 0, 40, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    printf("reacquire    feature=%s error=%d confidence=%u\n",
           vision_feature_name(vision.result.feature), vision.result.error,
           (unsigned)vision.result.confidence);
    if (vision.result.feature == VISION_LOST || vision.result.error >= -20 ||
        vision.result.confidence < 80) ++failed;

    /* 未预置方向时，记住第一圈实际选线，第二圈选择相反分支。 */
    clear_frame();
    for (i = 0; i < 2; ++i)
    {
        int j;
        empty_frame();
        line(94, 119, 94, 70, 3);
        line(94, 70, 54, 8, 3);
        line(94, 70, 134, 8, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.fork_active || vision.fork_passes != i) ++failed;
        vision_process(&vision, &frame[0][0], W, H, W);
        printf("lap %d feature=%s error=%d first=%d passes=%u far=%d\n",
               i + 1, vision_feature_name(vision.result.feature),
               vision.result.error, vision.fork_first_side,
               (unsigned)vision.fork_passes, vision.result.center[30]);
        if (vision.result.feature != VISION_FORK ||
            !vision.fork_first_side ||
            (i == 0 && vision.result.error * vision.fork_first_side <= 5) ||
            (i == 1 && vision.result.error * vision.fork_first_side >= -5))
            ++failed;
        for (j = 0; j < 4; ++j)
        {
            empty_frame();
            line(94, 0, 94, 119, 3);
            vision_process(&vision, &frame[0][0], W, H, W);
        }
        if (vision.fork_passes != i + 1 || vision.lap_count != i + 1)
            ++failed;
    }

    /* 左进右出：左侧入口入环，绕行足够距离后只从右侧支线退出。 */
    clear_frame();
    for (i = 0; i < 2; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        line(94, 80, 48, 65, 3);
        line(48, 65, 48, 40, 3);
        line(48, 40, 94, 25, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    if (vision.ring_phase != VISION_RING_ENTER) ++failed;
    for (i = 0; i < 5; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    if (vision.ring_phase != VISION_RING_CIRCLE) ++failed;
    for (i = 0; i < 8; ++i)
    {
        int j;
        empty_frame();
        line(94, 119, 140, 0, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        for (j = 0; j < 3; ++j)
        {
            empty_frame();
            line(94, 0, 94, 119, 3);
            vision_process(&vision, &frame[0][0], W, H, W);
        }
        if (i == 5 && vision.ring_phase != VISION_RING_CIRCLE) ++failed;
    }
    if (vision.ring_corner_count != 8 ||
        vision.ring_phase != VISION_RING_EXIT_READY) ++failed;
    /* 待出口时再次看到左入口，仍应留在环内。 */
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 48, 65, 3);
    line(48, 65, 48, 40, 3);
    line(48, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_exit_seen || vision.result.feature == VISION_RING_EXIT)
        ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 140, 65, 3);
    line(140, 65, 140, 40, 3);
    line(140, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_RING_EXIT) ++failed;
    for (i = 0; i < 5; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    if (vision.ring_phase != VISION_RING_COOLDOWN) ++failed;

    /* 低机位可能漏数图像折角：四个以上折角后再看见左入口，
       应提前等待右出口；确认右支线后目标必须向右偏。 */
    clear_frame();
    for (i = 0; i < 2; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        line(94, 80, 48, 65, 3);
        line(48, 65, 48, 40, 3);
        line(48, 40, 94, 25, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    for (i = 0; i < 5; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    for (i = 0; i < 4; ++i)
    {
        int j;
        empty_frame();
        line(94, 119, 140, 0, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        for (j = 0; j < 3; ++j)
        {
            empty_frame();
            line(94, 0, 94, 119, 3);
            vision_process(&vision, &frame[0][0], W, H, W);
        }
    }
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 48, 65, 3);
    line(48, 65, 48, 40, 3);
    line(48, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_EXIT_READY ||
        !vision.ring_entry_revisited) ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 140, 65, 3);
    line(140, 65, 140, 40, 3);
    line(140, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_RING_EXIT ||
        vision.result.error <= 5) ++failed;

    /* 16 位编码器从 32760 回绕到 -32760，实际只前进 16 格。 */
    clear_frame();
    vision_update_odometry(&vision, -32760, 32760);
    vision_update_odometry(&vision, 32760, -32760);
    if (vision.distance_counts != 16) ++failed;
    vision_update_odometry(&vision, -32760, -32744); /* 左轮后退、右轮前进：原地转向 */
    if (vision.distance_counts != 16) ++failed;

    /* 标定距离到一整圈后才开放出口；不再额外等到 1.3 圈。 */
    clear_frame();
    vision_set_ring_perimeter(&vision, 100);
    vision_update_odometry(&vision, 0, 0);
    for (i = 0; i < 2; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        line(94, 80, 48, 65, 3);
        line(48, 65, 48, 40, 3);
        line(48, 40, 94, 25, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    for (i = 0; i < 5; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    vision.ring_corner_count = 8; /* 模拟图像误数，里程未够时仍不能待出口。 */
    vision_update_odometry(&vision, -99, 99);
    empty_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_CIRCLE) ++failed;
    vision_update_odometry(&vision, -100, 100);
    empty_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_EXIT_READY) ++failed;

    /* 反方向行驶时右侧入口也必须能绕行，再从相反侧出口离开。 */
    clear_frame();
    vision_set_ring_perimeter(&vision, 100);
    vision_update_odometry(&vision, 0, 0);
    for (i = 0; i < 2; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        line(94, 80, 140, 65, 3);
        line(140, 65, 140, 40, 3);
        line(140, 40, 94, 25, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    if (vision.ring_phase != VISION_RING_ENTER ||
        vision.ring_entry_side != 1) ++failed;
    for (i = 0; i < 5; ++i)
    {
        empty_frame();
        line(94, 0, 94, 119, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
    }
    if (vision.ring_phase != VISION_RING_CIRCLE) ++failed;
    vision_update_odometry(&vision, -100, 100);
    empty_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_EXIT_READY) ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    line(94, 80, 48, 65, 3);
    line(48, 65, 48, 40, 3);
    line(48, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_RING_EXIT ||
        vision.result.error >= -5) ++failed;

    /* 找不到出口的超时应锁定停车，不能下一帧又继续绕圈。 */
    clear_frame();
    vision.ring_phase = VISION_RING_CIRCLE;
    vision.ring_frames = 500;
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_ABORT ||
        vision.result.feature != VISION_LOST) ++failed;
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_LOST) ++failed;

    /* 旧右直角结束后，下一左弯即使没有宽横臂也必须立即接管；左右镜像。 */
    for (i = -1; i <= 1; i += 2)
    {
        clear_frame();
        line(94, 119, 94, 70, 3);
        line(94, 70, 94 + i * 78, 70, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        empty_frame();
        line(94, 119, 94 - i * 46, 0, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.corner_side || !vision.result.turn_transition ||
            vision.result.feature != VISION_BEND || vision.result.error * i >= -5)
            ++failed;
    }

    /* S 弯远点回到中间时，不能把当前右弯目标算成左转，左弯同理。 */
    for (i = -1; i <= 1; i += 2)
    {
        clear_frame();
        line(94, 119, 94, 100, 3);
        line(94, 100, 94 + i * 28, 70, 3);
        line(94 + i * 28, 70, 94, 35, 3);
        line(94, 35, 94, 0, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (!vision.result.switchback || vision.result.error * i <= 5)
            ++failed;
    }

    /* 环岛入口在左右平移/偏航下都应识别；偏航的平行邻线仍不应触发。 */
    for (i = -1; i <= 1; i += 2)
    {
        int offset, yaw;
        for (offset = -18; offset <= 18; offset += 18)
            for (yaw = -30; yaw <= 30; yaw += 30)
            {
                int x = 94 + offset, j;
                clear_frame();
                line(x, 119, x + yaw, 0, 3);
                line(x + yaw * 39 / 119, 80,
                     x + yaw * 54 / 119 + i * 46, 65, 3);
                line(x + yaw * 54 / 119 + i * 46, 65,
                     x + yaw * 79 / 119 + i * 46, 40, 3);
                line(x + yaw * 79 / 119 + i * 46, 40,
                     x + yaw * 94 / 119, 25, 3);
                for (j = 0; j < 2; ++j)
                    vision_process(&vision, &frame[0][0], W, H, W);
                if (vision.ring_phase != VISION_RING_ENTER ||
                    vision.ring_entry_side != i) ++failed;

                clear_frame();
                /* 两线使用相同斜率，而不是一根倾斜、一根竖直。 */
                line(x, 119, x + yaw, 0, 3);
                line(x + yaw * 29 / 119 + i * 42, 90,
                     x + yaw * 89 / 119 + i * 42, 30, 3);
                for (j = 0; j < 2; ++j)
                    vision_process(&vision, &frame[0][0], W, H, W);
                if (vision.ring_phase != VISION_RING_IDLE) ++failed;
            }
    }

    /* 刚够一圈时本帧就出现出口，必须立即选线；遮挡后继续保留出口侧。 */
    clear_frame();
    vision_set_ring_perimeter(&vision, 100);
    vision.ring_phase = VISION_RING_CIRCLE;
    vision.ring_entry_side = -1;
    vision.distance_counts = 100;
    line(94, 0, 94, 119, 3);
    line(94, 80, 140, 65, 3);
    line(140, 65, 140, 40, 3);
    line(140, 40, 94, 25, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.result.feature != VISION_RING_EXIT ||
        !vision.ring_exit_confirmed || vision.result.error <= 5) ++failed;
    empty_frame();
    line(94, 0, 94, 119, 3);
    vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_side != 1 || vision.result.feature != VISION_RING_EXIT)
        ++failed;

    /* 只记录过出口提示却没真正选到出口线，不能因提示消失就宣布出环。 */
    clear_frame();
    vision.ring_phase = VISION_RING_EXIT_READY;
    vision.ring_entry_side = -1;
    vision.ring_exit_seen = 1;
    line(94, 0, 94, 119, 3);
    for (i = 0; i < 6; ++i)
        vision_process(&vision, &frame[0][0], W, H, W);
    if (vision.ring_phase != VISION_RING_EXIT_READY || vision.ring_exit_confirmed)
        ++failed;

    failed += check_zigzag(-1, 0) + check_zigzag(1, 0);
    failed += check_zigzag(-1, 1) + check_zigzag(1, 1);
    failed += check_fork_rejoin(-1) + check_fork_rejoin(1);
    if (failed) fprintf(stderr, "%d smoke cases failed\n", failed);
    return failed ? 1 : 0;
}
