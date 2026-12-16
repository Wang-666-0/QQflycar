#include "vision.h"

#include <string.h>

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")
#endif

/* 针对深色赛道上的约 20 mm 白色引导线设置的经验阈值，实车需再标定。 */
#define MIN_RUN_PIXELS       2
#define NORMAL_RUN_MAX      38
#define WIDE_RUN_MIN        44
#define BRANCH_GAP_MIN      10 /* 选中外侧出口时，两支线中心的最小像素间隔 */
#define BRANCH_ROWS_MIN      5
#define FORK_CLEAR_FRAMES    4 /* 连续可靠单主线帧数；20/60 FPS 约为 200/67 ms */
#define FORK_CONFIRM_FRAMES  2 /* 连续识别才确认进入岔路 */
#define TRACK_MAX_GAP_ROWS  12 /* 主线锚定后最多跨越的连续缺失行数 */
#define RING_ENTRY_FRAMES    2
#define RING_REVISIT_CORNERS 4 /* 避免刚入环时把同一入口误当作绕行一圈 */
#define RING_CLEAR_FRAMES    5
#define RING_EXIT_CORNER_FRAMES 2 /* 已确认出口且无支线时，下一个独立直角的确认帧数 */
#define RING_EXIT_STRAIGHT_FRAMES 10 /* 见出口后连续干净长直道无分叉，兜底确认已驶上出环道 */
#define RING_ESCAPE_STRAIGHT_FRAMES 55 /* 须明显大于大六边形单条直边帧数，防止环内中途早退并在出口二次误进环 */
#define RING_COOLDOWN_FRAMES 60 /* 20/60 FPS 约为 3/1 s */
#define RING_TIMEOUT_FRAMES  500 /* 20/60 FPS 约为 25/8.3 s */
#define RING_EXIT_DISTANCE_PERCENT 100 /* 达到实测一圈后允许寻找对侧出口 */
#define DEFAULT_PREVIEW     60
#define SPARSE_CORNER_TRACK_FRAMES 4
#define CORNER_HOLD_FRAMES   3
#define CORNER_TARGET_STEP  16
#define CORNER_ARM_TARGET_DIVISOR 250 /* 横臂权重最大为 100 / 250 = 40% */
#define ERROR_REVERSAL_MIN_PX 8
#define PREVIEW_BEND_HEADING_MIN 8
#define PREVIEW_BEND_EXTRA_MAX  15
#define PREVIEW_MIN_CONTIGUOUS_ROWS 8
#define PREVIEW_TIP_ROWS     4
#define SWITCHBACK_SAMPLE_ROWS 8
#define SWITCHBACK_MIN_SHIFT_PX 8

/* 透视变换试验开关：按用户要求开启。
   当前矩阵根据94×60旋正图标定并换算到188×120，须静态验证后再低速试车。
   启用会额外占用约 2880 字节，逐像素浮点除法也可能影响处理帧率。 */
#ifndef VISION_PERSPECTIVE_ENABLE
#define VISION_PERSPECTIVE_ENABLE 1
/*开关 */
#endif

#if VISION_PERSPECTIVE_ENABLE
/* 用户提供的逆矩阵：输出 188×120 坐标 -> 旋正后的输入坐标。
   矩阵直接用于完整分辨率图像；换相机安装位置后需要重新核验。 */
static const float perspective_matrix[3][3] = {
    {1.084374f, -0.311610f, -7.063170f},
    {0.000000f,  0.766872f, -2.136336f},
    {0.000000f, -0.003315f,  1.009235f}
};
static uint8_t perspective_mask[VISION_MAX_H][VISION_MASK_STRIDE];
#endif

typedef struct
{
    int16_t left;
    int16_t right;
    int16_t center;
    int16_t width;
} run_t;

static int abs_i(int x) { return x < 0 ? -x : x; }
static int clamp_i(int x, int lo, int hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

static void mask_set(vision_result_t *r, int x, int y)
{
    /* 一字节存 8 个像素，降低单片机内存占用。 */
    r->mask[y][x >> 3] |= (uint8_t)(1u << (x & 7));
}

uint8_t vision_binary_get(const vision_result_t *r, uint16_t x, uint16_t y)
{
    if (!r || x >= VISION_MAX_W || y >= VISION_MAX_H) return 0;
    return (uint8_t)((r->mask[y][x >> 3] >> (x & 7)) & 1u);
}

/* 输出图坐标反查旋正后二值图坐标；越界或分母过小返回0。 */
static int perspective_source(const float matrix[3][3], int x, int y,
                              int width, int height, int *source_x, int *source_y)
{
    float denominator = matrix[2][0] * x + matrix[2][1] * y + matrix[2][2];
    float inverse, sx, sy;
    if (!(denominator > 0.000001f || denominator < -0.000001f)) return 0;
    /* x、y共用一个分母：只求一次倒数，减少逐像素浮点除法。 */
    inverse = 1.0f / denominator;
    sx = (matrix[0][0] * x + matrix[0][1] * y + matrix[0][2]) * inverse;
    sy = (matrix[1][0] * x + matrix[1][1] * y + matrix[1][2]) * inverse;
    if (!(sx >= 0.0f && sx < width && sy >= 0.0f && sy < height)) return 0;
    *source_x = (int)sx;
    *source_y = (int)sy;
    return 1;
}

uint8_t vision_perspective_binary(const vision_result_t *r,
    uint16_t width, uint16_t height, const float matrix[3][3],
    uint8_t out[VISION_MAX_H][VISION_MASK_STRIDE])
{
    uint16_t x, y;
    if (!r || !matrix || !out || !width || !height ||
        width > VISION_MAX_W || height > VISION_MAX_H || &out[0][0] == &r->mask[0][0])
        return 0;
    memset(out, 0, VISION_MAX_H * VISION_MASK_STRIDE);
    for (y = 0; y < height; ++y)
    {
        /* 若分母不随x变化，一整行共用倒数；这是常见的水平对称标定矩阵。
           其他矩阵使用逐点计算，不假设所有标定图都水平对称。 */
        float denominator = matrix[2][1] * y + matrix[2][2];
        int row_constant = matrix[2][0] == 0.0f;
        int row_const_y = row_constant && matrix[1][0] == 0.0f;
        float inverse = 0.0f;
        int const_source_y = 0;
        if (row_constant)
        {
            if (!(denominator > 0.000001f || denominator < -0.000001f)) continue;
            inverse = 1.0f / denominator;
            if (row_const_y)
            {
                float sy = (matrix[1][1] * y + matrix[1][2]) * inverse;
                if (!(sy >= 0.0f && sy < height)) continue;
                const_source_y = (int)sy;
            }
        }
        for (x = 0; x < width; ++x)
        {
            int source_x, source_y;
            if (row_const_y)
            {
                float sx = (matrix[0][0] * x + matrix[0][1] * y + matrix[0][2]) * inverse;
                if (!(sx >= 0.0f && sx < width)) continue;
                source_x = (int)sx;
                source_y = const_source_y;
            }
            else if (row_constant)
            {
                float sx = (matrix[0][0] * x + matrix[0][1] * y + matrix[0][2]) * inverse;
                float sy = (matrix[1][0] * x + matrix[1][1] * y + matrix[1][2]) * inverse;
                if (!(sx >= 0.0f && sx < width && sy >= 0.0f && sy < height)) continue;
                source_x = (int)sx;
                source_y = (int)sy;
            }
            else if (!perspective_source(matrix, x, y, width, height, &source_x, &source_y))
                continue;
            if ((r->mask[source_y][source_x >> 3] >> (source_x & 7)) & 1u)
                out[y][x >> 3] |= (uint8_t)(1u << (x & 7));
        }
    }
    return 1;
}

static int white(const vision_result_t *r, int x, int y)
{
    return (r->mask[y][x >> 3] >> (x & 7)) & 1u;
}

/* 隔行隔列采样（约 1/4 像素）计算 Otsu 阈值，减少单核 MCU 的运算量。 */
static uint8_t otsu(const uint8_t *gray, int w, int h, int stride,
                    int rotate_180, int *contrast)
{
    uint16_t hist[256] = {0};
    uint32_t sum = 0, sum_b = 0;
    uint32_t total = 0, weight_b = 0;
    float best = -1.0f;
    int low = 255, high = 0, threshold = 110;
    int x, y, i;

    for (y = 0; y < h; y += 2)
        for (x = 0; x < w; x += 2)
        {
            int raw_y = rotate_180 ? h - 1 - y : y;
            int v = gray[raw_y * stride + x];
            hist[v]++;
            sum += (uint32_t)v;
            total++;
        }
    /* 估算对比度时忽略只出现一两次的极端亮度，避免噪点误导判断。 */
    for (i = 0; i < 256; ++i)
        if (hist[i] >= 3) { low = i; break; }
    for (i = 255; i >= 0; --i)
        if (hist[i] >= 3) { high = i; break; }
    *contrast = high - low;

    for (i = 0; i < 256; ++i)
    {
        float diff, score;
        weight_b += hist[i];
        sum_b += (uint32_t)i * hist[i];
        if (!weight_b || weight_b == total) continue;
        diff = (float)sum_b / weight_b -
               (float)(sum - sum_b) / (total - weight_b);
        score = (float)weight_b * (total - weight_b) * diff * diff;
        if (score > best) { best = score; threshold = i; }
    }
    /* 白线占比很小时，限制阈值不要贴近亮度范围的两端。 */
    if (threshold < low + 8) threshold = low + 8;
    if (threshold > high - 8) threshold = high - 8;
    return (uint8_t)clamp_i(threshold, 1, 254);
}

/* 供滑动窗口内层使用的亮线/暗线像素判定。 */
#define LINE_PIXEL(v) (dark_line ? (v) < threshold : (v) > threshold)

/* 3×3 邻域中过半为赛道线才保留；复用滑动列和，每个像素只新增 3 次比较。
   只写前景位，调用前 vision_process 已清零整个结果。 */
static void make_mask(vision_result_t *r, const uint8_t *gray,
                      int w, int h, int stride, int threshold, int dark_line,
                      int rotate_180)
{
    int x, y, step = rotate_180 ? -1 : 1;
    for (y = 1; y < h - 1; ++y)
    {
        const uint8_t *top = gray + (rotate_180 ? h - y : y - 1) * stride +
                             (rotate_180 ? w - 1 : 0);
        const uint8_t *mid = gray + (rotate_180 ? h - 1 - y : y) * stride +
                             (rotate_180 ? w - 1 : 0);
        const uint8_t *bottom = gray + (rotate_180 ? h - 2 - y : y + 1) * stride +
                                (rotate_180 ? w - 1 : 0);
        int left = LINE_PIXEL(top[0]) + LINE_PIXEL(mid[0]) +
                   LINE_PIXEL(bottom[0]);
        int center = LINE_PIXEL(top[step]) + LINE_PIXEL(mid[step]) +
                     LINE_PIXEL(bottom[step]);
        for (x = 1; x < w - 1; ++x)
        {
            int right = LINE_PIXEL(top[(x + 1) * step]) +
                        LINE_PIXEL(mid[(x + 1) * step]) +
                        LINE_PIXEL(bottom[(x + 1) * step]);
            if (left + center + right >= 5) mask_set(r, x, y);
            left = center;
            center = right;
        }
    }
}

#undef LINE_PIXEL

static int row_runs(const vision_result_t *r, int w, int y,
                    run_t *runs, int capacity)
{
    /* 将一行中的连续白色像素提取成若干线段，记录左右边界和中心。 */
    int x = 1, n = 0;
    while (x < w - 1)
    {
        int start, end;
        while (x < w - 1 && !white(r, x, y)) ++x;
        start = x;
        while (x < w - 1 && white(r, x, y)) ++x;
        end = x - 1;
        if (end - start + 1 < MIN_RUN_PIXELS) continue;
        if (n < capacity)
        {
            runs[n].left = (int16_t)start;
            runs[n].right = (int16_t)end;
            runs[n].center = (int16_t)((start + end) / 2);
            runs[n].width = (int16_t)(end - start + 1);
            ++n;
        }
    }
    return n;
}

/* 先从车前向远处追当前主线，再按每行主线位置寻找侧支线。
   用侧线相对主线的间距变化区分分支和平行邻线，容忍车身偏位和偏航。 */
static int ring_hint(const vision_result_t *r, int w, int h, int track_x,
                     int idle_entry_only, int *fork_join)
{
    int left = 0, right = 0, y;
    int left_min = w, left_max = 0, right_min = w, right_max = 0;
    int left_first_gap = 0, left_last_gap = 0;
    int right_first_gap = 0, right_last_gap = 0;
    int left_first_y = 0, left_last_y = 0, right_first_y = 0, right_last_y = 0;
    int last_main_y = -1, last_main_x = track_x;
    int prev = track_x, anchored = 0, gap = 0, junction_rows = 0;
    int origin_x = track_x, origin_y = h - 2, base_x = track_x, base_y = h - 2;
    for (y = h - 2; y >= h / 4; --y)
    {
        run_t runs[12];
        int n = row_runs(r, w, y, runs, 12);
        int i, main_run = -1, distance = w, left_gap = w, right_gap = w;
        int reference = prev, bridged = 0;
        /* 用当前帧近处主线方向预测中央延续线，避免沿 Y 岔路一侧爬升后
           把另一侧误当环岛。轻微偏航时参考随 y 倾斜，而非固定竖线。 */
        if (y < h * 2 / 3 && origin_y > base_y)
            reference = base_x + (base_x - origin_x) *
                        (base_y - y) / (origin_y - base_y);
        for (i = 0; i < n; ++i)
            if (runs[i].width <= NORMAL_RUN_MAX &&
                abs_i(runs[i].center - reference) < distance)
            {
                main_run = i;
                distance = abs_i(runs[i].center - reference);
            }
        if (main_run < 0 || distance > (anchored ? w / 16 : w / 3))
        {
            if (anchored)
            {
                for (i = 0; i < n; ++i)
                    if (runs[i].width <= w * 2 / 3 &&
                        runs[i].left <= reference + 6 &&
                        runs[i].right >= reference - 6)
                        { bridged = 1; last_main_y = y; last_main_x = reference; break; }
            }
            /* 六边形 30° 顶点处主线与斜边汇合成较宽白块，允许穿过汇合区继续扫描上方分叉；
               真正的黑底断线仍最多允许 3 行缺口，不能越过长断线接到另一条赛道。 */
            if (bridged && ++junction_rows <= 12) continue;
            if (++gap > 3 && anchored) break;
            continue;
        }
        if (!anchored && y < h * 2 / 3) break;
        if (!anchored)
        {
            origin_x = runs[main_run].center;
            origin_y = y;
        }
        anchored = 1;
        gap = 0;
        junction_rows = 0;
        prev = runs[main_run].center;
        last_main_y = y;
        last_main_x = prev;
        if (y >= h * 2 / 3) { base_x = prev; base_y = y; }
        if (y >= h * 7 / 8) continue;
        for (i = 0; i < n; ++i)
        {
            int delta = runs[i].center - prev;
            if (i == main_run || runs[i].width > NORMAL_RUN_MAX) continue;
            if (delta < -w / 12 && -delta < left_gap) left_gap = -delta;
            if (delta > w / 12 && delta < right_gap) right_gap = delta;
        }
        if (left_gap < w / 2)
        {
            if (!left)
            {
                left_first_gap = left_gap;
                left_first_y = y;
            }
            left_last_gap = left_gap;
            left_last_y = y;
            ++left;
            if (left_gap < left_min) left_min = left_gap;
            if (left_gap > left_max) left_max = left_gap;
        }
        if (right_gap < w / 2)
        {
            if (!right)
            {
                right_first_gap = right_gap;
                right_first_y = y;
            }
            right_last_gap = right_gap;
            right_last_y = y;
            ++right;
            if (right_gap < right_min) right_min = right_gap;
            if (right_gap > right_max) right_max = right_gap;
        }
    }
    /* 偏航进入真 90° 断头直角（如离开口袋弯的绿圈）时，横臂向右下/左下倾斜（单行切片 <= 38 px），
       与主干向上收敛至断头顶点且顶点上方无延续赛道；真环岛入口（Y/卜分叉）前方必有环道向上延伸。 */
    if (idle_entry_only && last_main_y >= h / 4 + 8)
    {
        int check_y, above_apex = 0;
        for (check_y = last_main_y - 2;
             check_y >= 12 && check_y >= last_main_y - 12; --check_y)
        {
            run_t ar[12];
            int an = row_runs(r, w, check_y, ar, 12), ai;
            for (ai = 0; ai < an; ++ai)
                if (abs_i(ar[ai].center - last_main_x) <= 22)
                    { above_apex = 1; break; }
            if (above_apex) break;
        }
        if (!above_apex)
        {
            if (right && right_last_gap + 6 < right_first_gap) right = 0;
            if (left && left_last_gap + 6 < left_first_gap) left = 0;
        }
    }
    /* 从支路驶向 Y 字汇合端时，另一条腿从近区开始就已分开，
       往前逐渐靠近，消失后当前主线还向远处延伸。只在检查新入口时
       排除这种形状；已入环的出口跟踪仍使用原来的侧线证据。 */
    if (fork_join &&
        ((left >= 4 && left_first_y >= h * 3 / 5 &&
          left_first_gap - left_last_gap >= w / 16 &&
          left_max <= left_first_gap + w / 24 &&
          left_last_gap <= w / 12 + 4 && left_last_y - last_main_y >= 6) ||
         (right >= 4 && right_first_y >= h * 3 / 5 &&
          right_first_gap - right_last_gap >= w / 16 &&
          right_max <= right_first_gap + w / 24 &&
          right_last_gap <= w / 12 + 4 && right_last_y - last_main_y >= 6)))
    {
        *fork_join = 1;
        return 0;
    }
    /* 邻近赛道（如凸字形口袋弯对面竖颈，间距约 40～48 px）即使外扩也不与当前主线相连；
       真正从主线分出的环岛支线最小间距必贴近分叉口（<= w/5 ≈ 37 px），且须有明显横向汇合/张开变化。 */
    if (right >= 4 && right > left + 2 &&
        right_min <= w / 5 && right_max - right_min >= w / 16) return 1;
    if (left >= 4 && left > right + 2 &&
        left_min <= w / 5 && left_max - left_min >= w / 16) return -1;
    return 0;
}

static int choose_run(const run_t *runs, int n, int target,
                      int ring_side, int fork_side, int w)
{
    /* 优先延续上一行的位置；分叉时再按环岛提示或岔路轮换方向选支线。 */
    int i, best = -1, best_score = 100000;
    int branch = 0;
    for (i = 0; i < n; ++i)
        if (runs[i].width <= NORMAL_RUN_MAX &&
            abs_i(runs[i].center - target) < w / 3) ++branch;

    for (i = 0; i < n; ++i)
    {
        int score = abs_i(runs[i].center - target) * 4;
        if (runs[i].width > NORMAL_RUN_MAX) score += 50;
        if (runs[i].width > w / 2) score += 100;
        if (branch >= 2 && runs[i].width <= NORMAL_RUN_MAX)
        {
            int side = ring_side ? ring_side : fork_side;
            int bonus = ring_side ? w * 3 : w;
            /* 固定方向奖励，避免距离越远反而分数越低而跳到旁边的赛道线。 */
            if (side * (runs[i].center - target) > 0) score -= bonus;
            else if (side * (runs[i].center - target) < 0) score += bonus;
        }
        if (score < best_score) { best_score = score; best = i; }
    }
    return best;
}

/* 在白线外侧的黑色区域扶墙行走：左侧爬虫右手贴白线，右侧爬虫左手贴白线。
   方向依次为上、右、下、左；每次检查前方和靠墙侧的斜前方。
   每行只记第一次遇到的边界，避免绕过拐点后回走覆盖原路径。 */
static void maze_walk(const vision_result_t *r, int w, int h,
                      int x, int y, int hand, int16_t *edge)
{
    static const int8_t dx[4] = {0, 1, 0, -1};
    static const int8_t dy[4] = {-1, 0, 1, 0};
    int dir = 0, start_x = x, start_y = y, turns = 0, steps;
    int budget = 4 * (w + h);
    for (steps = 0; steps < budget; ++steps)
    {
        int side = (dir + hand + 4) & 3;
        int wx = x + dx[side], wy = y + dy[side];
        int fx = x + dx[dir], fy = y + dy[dir];
        int ax = fx + dx[side], ay = fy + dy[side];
        if (wx >= 0 && wx < w && wy >= 0 && wy < h && white(r, wx, wy) && edge[wy] < 0)
            edge[wy] = (int16_t)wx;
        if (fx <= 0 || fx >= w - 1 || fy <= 0 || fy >= h - 1) break;
        if (white(r, fx, fy))
        {
            dir = (dir - hand + 4) & 3;
            if (++turns >= 4) break;
        }
        else if (ax > 0 && ax < w - 1 && ay > 0 && ay < h - 1 && !white(r, ax, ay))
        {
            x = ax; y = ay; dir = side; turns = 0;
        }
        else
        {
            x = fx; y = fy; turns = 0;
        }
        if (steps > 0 && x == start_x && y == start_y && dir == 0) break;
    }
}

/* 底部只扫描以找到种子白线；后续由左右两个迷宫爬虫沿其边界前进。 */
static int maze_trace(const vision_result_t *r, int w, int h, int target,
                      int16_t *left, int16_t *right)
{
    int y;
    for (y = 0; y < h; ++y) left[y] = right[y] = -1;
    for (y = h - 2; y >= h * 2 / 3; --y)
    {
        run_t runs[16];
        int n = row_runs(r, w, y, runs, 16);
        int pick = choose_run(runs, n, target, 0, 0, w);
        if (pick < 0 || runs[pick].width > NORMAL_RUN_MAX ||
            abs_i(runs[pick].center - target) > w / 3) continue;
        if (runs[pick].left <= 1 || runs[pick].right >= w - 2) continue;
        maze_walk(r, w, h, runs[pick].left - 1, y, 1, left);
        maze_walk(r, w, h, runs[pick].right + 1, y, -1, right);
        return 1;
    }
    return 0;
}

void vision_init(vision_context_t *ctx)
{
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->last_center = VISION_MAX_W / 2;
    ctx->preview_setting = DEFAULT_PREVIEW;
}

void vision_set_preview(vision_context_t *ctx, uint8_t percent)
{
    if (ctx) ctx->preview_setting = (uint8_t)clamp_i(percent, 15, 90);
}

void vision_set_line_polarity(vision_context_t *ctx, vision_line_polarity_t polarity)
{
    if (ctx) ctx->line_polarity = polarity == VISION_LINE_DARK ?
                                  VISION_LINE_DARK : VISION_LINE_BRIGHT;
}

void vision_set_rotate_180(vision_context_t *ctx, uint8_t enabled)
{
    if (ctx) ctx->rotate_180 = enabled ? 1 : 0;
}

void vision_set_ring_perimeter(vision_context_t *ctx, uint32_t counts)
{
    if (ctx) ctx->ring_perimeter_counts = counts;
}

static int ring_lap_complete(const vision_context_t *ctx)
{
    uint32_t counts = ctx->ring_perimeter_counts;
    uint32_t minimum = counts / 100u * RING_EXIT_DISTANCE_PERCENT +
                       counts % 100u * RING_EXIT_DISTANCE_PERCENT / 100u;
    return counts && ctx->distance_counts - ctx->ring_entry_counts >= minimum;
}

void vision_update_odometry(vision_context_t *ctx, int32_t left, int32_t right)
{
    int dl, dr, forward;
    if (!ctx) return;
    if (!ctx->odom_valid)
    {
        ctx->odom_last_left = left;
        ctx->odom_last_right = right;
        ctx->odom_valid = 1;
        return;
    }
    /* 底层读数是 16 位有符号计数，按 16 位差分处理回绕。 */
    dl = (int16_t)((int16_t)left - (int16_t)ctx->odom_last_left);
    dr = (int16_t)((int16_t)right - (int16_t)ctx->odom_last_right);
    ctx->odom_last_left = left;
    ctx->odom_last_right = right;
    /* 实车左编码器前进为负、右编码器前进为正（与 car_encoder.c 一致）。
       用两轮有符号前进量的平均估计车体路程；原先取绝对值会把原地
       转向或一轮倒转也算作向前行驶，导致环岛过早到 P=3。 */
    /* 高速外轮最高可达 1.40 m/s，放宽单帧跳变保护阈值避免丢里程导致环岛不退出。 */
    if (abs_i(dl) > 20000 || abs_i(dr) > 20000) return;
    forward = (dr - dl) / 2;
    if (forward > 0) ctx->distance_counts += (uint32_t)forward;
}

void vision_set_fork_route(vision_context_t *ctx, const int8_t *sides, uint8_t count)
{
    uint8_t i;
    if (!ctx) return;
    if (!sides || !count)
    {
        ctx->fork_route_len = 0;
        return;
    }
    if (count > VISION_MAX_FORK_ROUTE) count = VISION_MAX_FORK_ROUTE;
    for (i = 0; i < count; ++i)
        if (sides[i] != -1 && sides[i] != 1) return;
    for (i = 0; i < count; ++i)
        ctx->fork_route[i] = sides[i];
    ctx->fork_route_len = count;
}

/* 提取拐点 vy 下方窄主干的方向向量 S = (sx, sy)（指向车前方拐点，故 sy < 0）。 */
static int stem_vector(const vision_result_t *r, int w, int h,
                       int vy, int vx, int *sx, int *sy)
{
    int y, top_cnt = 0, tx = 0, ty = 0, bot_cnt = 0, bx = 0, by = 0, total = 0;
    for (y = vy + 3; y < h - 2; ++y)
    {
        if (r->valid[y] && r->right[y] - r->left[y] + 1 <= NORMAL_RUN_MAX - 6 &&
            abs_i(r->center[y] - vx) <= w / 4)
        {
            ++total;
            if (top_cnt < 3) { tx += r->center[y]; ty += y; ++top_cnt; }
        }
    }
    for (y = h - 3; y >= vy + 3 && bot_cnt < 3; --y)
    {
        if (r->valid[y] && r->right[y] - r->left[y] + 1 <= NORMAL_RUN_MAX - 6 &&
            abs_i(r->center[y] - vx) <= w / 4)
        {
            bx += r->center[y];
            by += y;
            ++bot_cnt;
        }
    }
    if (total < 6 || top_cnt < 3 || bot_cnt < 3) return 0;
    tx /= 3; ty /= 3; bx /= 3; by /= 3;
    if (by - ty < 8) return 0;
    *sx = tx - bx;
    *sy = ty - by;
    return 1;
}

/* 旋转不变二维向量点积正交判据：校验主干向量 S 与横臂向量 A 的真实地面折角 >= 72.5°（cos <= 0.30）。 */
static int is_orthogonal_turn(int sx, int sy, int ax, int ay)
{
    int dot = sx * ax + sy * ay;
    int s2 = sx * sx + sy * sy;
    int a2 = ax * ax + ay * ay;
    if (s2 < 64 || a2 < 100) return 0;
    if (dot <= 0) return 1;
    return (int64_t)dot * (int64_t)dot <= (int64_t)s2 * (int64_t)a2 * 9 / 100;
}

/* 区分真 90° 断头横臂（含 └─┐ 近距连续直角 Z 弯与带偏航的真直角）与凸字形口袋弯/屋顶檐口钝角折弯：
   1. 真 90° 横臂的宽白带紧贴主干 x 平拉展开；若远端接下一反向直角（└─┐），其向上直道起点跳至横臂远端
      （first_inner_gap > 30 且直行不向内折返 hooked_back == 0）；
   2. 若车身带右/左偏航接近真 90° 直角（如离开口袋弯的绿圈），主干 S 与延伸臂 A 的地面夹角仍正交（is_orthogonal_turn == 1）；
   3. 屋顶红圈钝角檐口（~110°～125°）不满足正交角，且在拐点上方渐进脱离主干（first_inner_gap <= 30）或向尖顶内侧折返。 */
static int is_obtuse_pocket_bend(const vision_result_t *r, int w, int h,
                                 int wide_y, int x, int wide_left,
                                 int wide_right, int arm_side)
{
    int arm_top_y = wide_y, y, gap = 0;
    int cur_c = (x + (arm_side > 0 ? wide_right : wide_left)) / 2;
    int above_arm_rows = 0, first_c = 0, last_c = 0, first_y = 0, last_y = 0;
    int first_inner_gap = w, max_off = 0, hooked_back = 0;
    /* 只跳过内侧仍锚定在主干 x 附近的纯水平横臂行；斜带一旦内侧脱离主干立即纳入上方斜率统计。 */
    while (arm_top_y > 1 && r->valid[arm_top_y] &&
           r->right[arm_top_y] - r->left[arm_top_y] + 1 >= WIDE_RUN_MIN - 6 &&
           (arm_side > 0 ? (r->left[arm_top_y] <= x + 10) :
                           (r->right[arm_top_y] >= x - 10)))
    {
        --arm_top_y;
    }
    for (y = arm_top_y - 1; y >= 1 && y >= arm_top_y - h / 3; --y)
    {
        run_t runs[16];
        int n = row_runs(r, w, y, runs, 16), i, best = -1, best_dist = w;
        for (i = 0; i < n; ++i)
        {
            int off = arm_side * (runs[i].center - x);
            int inner_gap = arm_side > 0 ? (runs[i].left - x) : (x - runs[i].right);
            int max_w = WIDE_RUN_MIN + 16;
            int connected = !above_arm_rows ?
                            (runs[i].right >= wide_left - 6 && runs[i].left <= wide_right + 6) :
                            (abs_i(runs[i].center - cur_c) <= 20);
            int dist = abs_i(runs[i].center - cur_c);
            if (runs[i].width <= max_w && inner_gap > 5 && off >= 10 &&
                connected && dist < best_dist)
            {
                best_dist = dist;
                best = i;
            }
        }
        if (best >= 0)
        {
            int off = arm_side * (runs[best].center - x);
            int inner_gap = arm_side > 0 ? (runs[best].left - x) : (x - runs[best].right);
            gap = 0;
            cur_c = runs[best].center;
            if (!above_arm_rows)
            {
                first_c = cur_c;
                first_y = y;
                first_inner_gap = inner_gap;
            }
            last_c = cur_c;
            last_y = y;
            ++above_arm_rows;
            if (off > max_off) max_off = off;
            else if (max_off - off >= 6) hooked_back = 1;
        }
        else if (++gap > 2)
        {
            break;
        }
    }
    if (above_arm_rows >= 4 && !hooked_back && first_y - last_y >= 3)
    {
        int sx = 0, sy = 0;
        if (stem_vector(r, w, h, wide_y, x, &sx, &sy) &&
            is_orthogonal_turn(sx, sy, last_c - first_c, last_y - first_y))
            return 0;
    }
    return above_arm_rows >= 4 && (first_inner_gap <= 30 || hooked_back) &&
           (hooked_back || arm_side * (last_c - first_c) <= above_arm_rows * 16 / 5);
}

/* 有些折返在同一近/中区内就转向，分区均值会把两侧混在一起。
   从车前向远处找第一个横移方向反转；用连续窄线约束每个采样窗口。 */
static int first_switchback_tip(const vision_result_t *r, int h)
{
    int y, narrow_rows = 0;
    for (y = h - 2; y >= h / 4; --y)
    {
        int tip, incoming, outgoing;
        if (!r->valid[y] || r->right[y] - r->left[y] + 1 > NORMAL_RUN_MAX)
        {
            if (narrow_rows) break; /* 远处重新接上的线不参与首弯定位。 */
            continue;
        }
        if (++narrow_rows < 2 * SWITCHBACK_SAMPLE_ROWS + 1) continue;
        tip = y + SWITCHBACK_SAMPLE_ROWS;
        incoming = r->center[tip] - r->center[tip + SWITCHBACK_SAMPLE_ROWS];
        outgoing = r->center[y] - r->center[tip];
        if (abs_i(incoming) >= SWITCHBACK_MIN_SHIFT_PX &&
            abs_i(outgoing) >= SWITCHBACK_MIN_SHIFT_PX && incoming * outgoing < 0)
            return r->center[tip];
    }
    return -1;
}

/* 主线丢失时中断所有连续观测，保留已经确认的环岛阶段和岔路次数。 */
static void clear_frame_evidence(vision_context_t *ctx)
{
    ctx->last_ring_hint = 0;
    if (ctx->ring_phase == VISION_RING_IDLE)
    {
        ctx->ring_entry_side = 0;
        ctx->ring_hint_frames = ctx->ring_entry_gap_frames = 0;
    }
    ctx->ring_clear_frames = 0;
    ctx->ring_exit_corner_side = 0;
    ctx->ring_exit_corner_frames = ctx->ring_exit_straight_frames = 0;
    ctx->ring_escape_frames = 0;
    ctx->fork_candidate_frames = ctx->fork_clear_frames = 0;
}

void vision_process(vision_context_t *ctx, const uint8_t *gray,
                    uint16_t width, uint16_t height, uint16_t stride)
{
    /* 单帧流程：自适应阈值→二值化→逐行追线→识别路况→计算转向偏差。 */
    vision_result_t *r;
    int w = width, h = height, contrast = 0, hint, fork_join = 0, y;
    int prev, near_sum = 0, near_count = 0;
    int mid_sum = 0, mid_count = 0, far_sum = 0, far_count = 0;
    int wide_y = -1, wide_left = 0, wide_right = 0, widest_run = 0;
    int wide_rows = 0, split_rows = 0, symmetric_split_rows = 0;
    int near_split_rows = 0, exit_branch_picked_rows = 0;
    int valid_rows = 0, roi_valid_rows = 0;
    int target, error, fork_side, retry = 0;
    int preview_lead = 0, corner_entry_x = -1, corner_dead_end = 0;
    int strict_dead_end = 0, branch_a_row = -1, last_valid_y = -1;
    uint8_t exit_corner_preconfirmed = 0, entered_ring_this_frame = 0;
    uint8_t exit_hint;
    int track_ring_side = 0;
    vision_ring_phase_t track_ring_phase;
    int near_x, mid_x, far_x, preview, mid_direction, far_direction;
    int switchback_tip = -1;
    int16_t maze_left[VISION_MAX_H], maze_right[VISION_MAX_H];
    int maze_found;

    if (!ctx) return;
    r = &ctx->result;
    memset(r, 0, sizeof(*r));
    if (ctx->recent_track_frames) --ctx->recent_track_frames;
    if (ctx->fork_merge_frames) --ctx->fork_merge_frames;
    ctx->last_ring_hint = 0;
    if (ctx->ring_phase == VISION_RING_ABORT)
        return; /* 重新初始化才解除超时停车；清零后的 feature 为 VISION_LOST。 */

    /* 超时和冷却属于计时保护，每次调用推进，包括丢线的帧。 */
    if (ctx->ring_phase == VISION_RING_COOLDOWN)
    {
        if (ctx->ring_cooldown_frames) --ctx->ring_cooldown_frames;
        else
        {
            ctx->ring_phase = VISION_RING_IDLE;
            ctx->ring_entry_side = 0;
            ctx->ring_hint_frames = ctx->ring_entry_gap_frames = 0;
        }
    }
    if ((ctx->ring_phase == VISION_RING_ENTER ||
         ctx->ring_phase == VISION_RING_CIRCLE ||
         ctx->ring_phase == VISION_RING_EXIT_READY) &&
        ++ctx->ring_frames > RING_TIMEOUT_FRAMES)
    {
        ctx->ring_phase = VISION_RING_ABORT;
        clear_frame_evidence(ctx);
        return;
    }

    if (!gray || w != VISION_MAX_W || h != VISION_MAX_H || stride < width)
        goto lost_track;
    r->threshold = otsu(gray, w, h, stride, ctx->rotate_180, &contrast);
    if (contrast < 18)
        goto lost_track;

    make_mask(r, gray, w, h, stride, r->threshold,
              ctx->line_polarity == VISION_LINE_DARK, ctx->rotate_180);
#if VISION_PERSPECTIVE_ENABLE
    /* make_mask 已经完成 180° 校正；矩阵按校正后的方向标定。 */
    if (vision_perspective_binary(r, width, height, perspective_matrix, perspective_mask))
        memcpy(r->mask, perspective_mask, sizeof(r->mask));
#endif
    hint = ring_hint(r, w, h, clamp_i(ctx->last_center, 1, w - 2),
                     ctx->ring_phase == VISION_RING_IDLE ||
                     ctx->ring_phase == VISION_RING_COOLDOWN,
                     ctx->ring_phase == VISION_RING_IDLE ? &fork_join : NULL);
    if (ctx->ring_phase == VISION_RING_IDLE && ctx->fork_merge_frames)
        hint = 0; /* 避免把 Y 岔路汇合处的支线当成环岛入口。 */

    /* 入口或出口只为当前帧提供试选方向；主线验证后才写入跨帧状态。
       这样确认当帧即可选择支线，避免低机位错过短暂出现的出口。 */
    track_ring_phase = ctx->ring_phase;
    entered_ring_this_frame = (uint8_t)(track_ring_phase == VISION_RING_IDLE &&
        hint && hint == ctx->ring_entry_side &&
        ctx->ring_hint_frames >= RING_ENTRY_FRAMES - 1);
    if (entered_ring_this_frame)
        track_ring_phase = VISION_RING_ENTER;
    else if (track_ring_phase == VISION_RING_CIRCLE && ring_lap_complete(ctx))
        track_ring_phase = VISION_RING_EXIT_READY;

    exit_hint = (uint8_t)(track_ring_phase == VISION_RING_EXIT_READY && hint &&
        (hint != ctx->ring_entry_side || ctx->ring_lap_turned));
    if (track_ring_phase == VISION_RING_ENTER)
        track_ring_side = entered_ring_this_frame ? hint : ctx->ring_entry_side;
    else if (track_ring_phase == VISION_RING_EXIT_READY &&
             (ctx->ring_exit_seen || ctx->ring_lap_turned || exit_hint))
        track_ring_side = -ctx->ring_entry_side;

    /* 已设路线时按表选岔路；未设路线时记住首圈实际选线，次圈取反。 */
    fork_side = ctx->fork_passes < ctx->fork_route_len ?
                ctx->fork_route[ctx->fork_passes] :
                (ctx->fork_first_side ?
                 ((ctx->fork_passes & 1u) ? -ctx->fork_first_side :
                                              ctx->fork_first_side) : 0);
track_rows:
    /* 从画面下方向上追踪白线；首次从上一帧中心开始，失败后从画面中心重试。 */
    prev = retry ? w / 2 : clamp_i(ctx->last_center, 1, w - 2);
    maze_found = maze_trace(r, w, h, prev, maze_left, maze_right);
    near_sum = near_count = mid_sum = mid_count = far_sum = far_count = 0;
    wide_y = -1;
    wide_left = wide_right = wide_rows = widest_run = split_rows = 0;
    symmetric_split_rows = near_split_rows = exit_branch_picked_rows = 0;
    valid_rows = roi_valid_rows = 0;
    last_valid_y = -1;
    if (retry)
    {
        memset(r->left, 0, sizeof(r->left));
        memset(r->right, 0, sizeof(r->right));
        memset(r->center, 0, sizeof(r->center));
        memset(r->valid, 0, sizeof(r->valid));
    }
    for (y = h - 2; y >= 1; --y)
    {
        run_t runs[16];
        int n = row_runs(r, w, y, runs, 16);
        int pick, i, nearby = 0, left_branch = 0, right_branch = 0;
        /* 已找到近处主线后，不能跨越大段黑底接到远处另一条线。 */
        if (last_valid_y >= 0 && last_valid_y - y > TRACK_MAX_GAP_ROWS) break;
        for (i = 0; i < n; ++i)
        {
            if (runs[i].width <= NORMAL_RUN_MAX &&
                abs_i(runs[i].center - prev) < w / 3) ++nearby;
            if (runs[i].width <= NORMAL_RUN_MAX &&
                runs[i].center < ctx->last_center - w / 12) left_branch = 1;
            if (runs[i].width <= NORMAL_RUN_MAX &&
                runs[i].center > ctx->last_center + w / 12) right_branch = 1;
        }
        if (nearby >= 2 && y > h / 4 && y < h * 2 / 3) ++split_rows;
        if (left_branch && right_branch && y > h / 4 && y < h * 2 / 3)
            ++symmetric_split_rows;
        if (nearby >= 2 && y >= h * 2 / 3 && y <= h * 9 / 10)
            ++near_split_rows;
        if (!n) continue;
        /* 近处已有多条平行线时，不允许把预设岔路方向用于邻线。
           已出现非岔路画面后，停止继续施加旧岔路方向奖励；
           清除计数仍按原来的多帧条件，避免一次岔路计数多次。 */
        {
            int active_fork_side = track_ring_phase == VISION_RING_IDLE && !hint && !fork_join &&
                                   (!ctx->fork_active || ctx->fork_clear_frames == 0) &&
                                   symmetric_split_rows >= 2 &&
                                   y < h * 2 / 3 && near_split_rows <= 2 ?
                                   fork_side : 0;
            pick = choose_run(runs, n, prev, track_ring_side, active_fork_side, w);
            /* 普通路段优先采用两侧爬虫共同到达的白段，即使附近出现平行线。
               十字/直角宽段和环岛/岔路仍需原有路口识别和选支逻辑。 */
            if (maze_found && !hint &&
                (track_ring_phase == VISION_RING_IDLE || track_ring_phase == VISION_RING_COOLDOWN) &&
                symmetric_split_rows < 2 && maze_left[y] >= 0 && maze_right[y] >= maze_left[y] &&
                maze_right[y] - maze_left[y] + 1 <= NORMAL_RUN_MAX)
                for (i = 0; i < n; ++i)
                    if (runs[i].left <= maze_left[y] && runs[i].right >= maze_right[y])
                        { pick = i; break; }
            /* 已在当前帧锚定主线后，非环岛/非对称岔路选支状态下，窄线不允许单行跨越黑底瞬移到 40+ px 外的邻近平行赛道（如口袋弯对侧竖颈）。 */
            if (pick >= 0 && valid_rows >= 4 && last_valid_y > 0 &&
                track_ring_side == 0 && active_fork_side == 0 &&
                runs[pick].width <= NORMAL_RUN_MAX)
            {
                int row_gap = last_valid_y - y;
                int max_edge_gap = row_gap <= 4 ? (10 + 6 * row_gap) : 24;
                if (runs[pick].left > r->right[last_valid_y] + max_edge_gap ||
                    runs[pick].right < r->left[last_valid_y] - max_edge_gap)
                    pick = -1;
            }
        }
        if (pick < 0 || abs_i(runs[pick].center - prev) > w / 3)
        {
            /* 横向白条可能覆盖原线：若它跨过预测中心，仍允许继续追踪。 */
            pick = -1;
            for (i = 0; i < n; ++i)
                if (runs[i].left <= prev && runs[i].right >= prev)
                    { pick = i; break; }
            if (pick < 0) continue;
        }
        r->left[y] = runs[pick].left;
        r->right[y] = runs[pick].right;
        r->center[y] = runs[pick].width >= WIDE_RUN_MIN ?
                       (int16_t)prev : runs[pick].center;
        r->valid[y] = 1;
        last_valid_y = y;
        if (track_ring_side != 0 && y > h / 6 && y < h * 4 / 5 &&
            runs[pick].width <= NORMAL_RUN_MAX)
        {
            for (i = 0; i < n; ++i)
                if (i != pick && runs[i].width <= NORMAL_RUN_MAX &&
                    abs_i(runs[i].center - prev) < w / 3 &&
                    track_ring_side * (runs[pick].center - runs[i].center) >= BRANCH_GAP_MIN)
                    { ++exit_branch_picked_rows; break; }
        }
        prev = r->center[y];
        if (runs[pick].width >= WIDE_RUN_MIN &&
            y > h / 6 && y < h * 9 / 10)
        {
            ++wide_rows;
            /* 最靠近车的一行可能只碰到横臂末端；用最宽的一行判断左右方向。 */
            if (runs[pick].width > widest_run)
            {
                wide_y = y;
                wide_left = runs[pick].left;
                wide_right = runs[pick].right;
                widest_run = runs[pick].width;
            }
        }
        if (y >= h * 2 / 3 && y <= h * 9 / 10)
        {
            near_sum += prev;
            ++near_count;
        }
        if (y >= h / 2 && y < h * 2 / 3)
        {
            mid_sum += prev;
            ++mid_count;
        }
        if (y >= h / 4 && y < h / 2)
        {
            far_sum += prev;
            ++far_count;
        }
        ++valid_rows;
        if (y >= h / 4) ++roi_valid_rows;
    }
    if ((valid_rows < h / 7 || !near_count) && !retry)
    {
        retry = 1;
        goto track_rows;
    }
    r->valid_rows = (uint8_t)valid_rows;
    r->far_rows = (uint8_t)far_count;
    /* 保留真实有效行比例；只在有近期主线记忆且远处单侧横臂明确时允许短时续转。 */
    /* 图像最远处常在视野外；置信度以可用于追线的下方 3/4 区域为基准。 */
    r->confidence = (uint8_t)clamp_i(roi_valid_rows * 100 /
                                      (h - 1 - h / 4), 0, 100);
    if (valid_rows < h / 7 || !near_count)
    {
        if (!near_count && ctx->recent_track_frames &&
            (ctx->ring_phase == VISION_RING_IDLE || ctx->ring_phase == VISION_RING_COOLDOWN) && !hint &&
            wide_y >= 0 && wide_rows <= h / 5 && widest_run >= WIDE_RUN_MIN)
        {
            int x = clamp_i(ctx->last_center, 1, w - 2);
            int left_arm = x - wide_left, right_arm = wide_right - x;
            int side = right_arm >= 14 && right_arm > left_arm + 12 ? 1 :
                       (left_arm >= 14 && left_arm > right_arm + 12 ? -1 : 0);

            /* 残留横臂可续转，但不能反转已保持的方向，也不发布新角度。 */
            if (side && (!ctx->corner_side || ctx->corner_side == side))
            {
                clear_frame_evidence(ctx);
                r->sparse_corner = 1;
                r->feature = side > 0 ? VISION_TURN_RIGHT : VISION_TURN_LEFT;
                target = (x + (side > 0 ? wide_right : wide_left)) / 2;
                if (ctx->corner_hold_frames) --ctx->corner_hold_frames;
                near_x = ctx->last_center;
                goto publish_result;
            }
        }
        goto lost_track;
    }

    ctx->last_ring_hint = (int8_t)hint;
    if (ctx->ring_phase == VISION_RING_IDLE)
    {
        if (hint && hint == ctx->ring_entry_side)
        {
            ++ctx->ring_hint_frames;
            ctx->ring_entry_gap_frames = 0;
        }
        else if (hint)
        {
            ctx->ring_entry_side = (int8_t)hint;
            ctx->ring_hint_frames = 1;
            ctx->ring_entry_gap_frames = 0;
        }
        else if (!fork_join && ctx->ring_hint_frames && !ctx->ring_entry_gap_frames)
        {
            /* 低机位下支线可能在相邻两帧间被车头短暂遮挡。 */
            ctx->ring_entry_gap_frames = 1;
        }
        else
        {
            ctx->ring_entry_side = 0;
            ctx->ring_hint_frames = 0;
            ctx->ring_entry_gap_frames = 0;
        }
        if (entered_ring_this_frame)
        {
            ctx->ring_phase = VISION_RING_ENTER;
            ctx->ring_entry_counts = ctx->distance_counts;
            ctx->ring_frames = 1;
            ctx->ring_corner_count = 0;
            ctx->ring_clear_frames = ctx->ring_exit_seen = 0;
            ctx->ring_exit_confirmed = 0;
            ctx->ring_exit_corner_frames = 0;
            ctx->ring_exit_corner_side = 0;
            ctx->ring_exit_straight_frames = 0;
            ctx->ring_escape_frames = 0;
            ctx->ring_lap_turned = 0;
            ctx->ring_confirmed_turn = 0;
            ctx->ring_entry_revisited = 0;
            ctx->ring_branch_active = 1;
            ctx->ring_bend_active = 0;
            ctx->ring_straight_frames = 2;
        }
    }
    if (track_ring_phase == VISION_RING_EXIT_READY)
    {
        ctx->ring_phase = VISION_RING_EXIT_READY;
        if (exit_hint) ctx->ring_exit_seen = 1;
    }
    ctx->ring_side = (int8_t)track_ring_side;

    near_x = near_sum / near_count;
    mid_x = mid_count ? mid_sum / mid_count : near_x;
    far_x = far_count ? far_sum / far_count : mid_x;
    r->heading = (int16_t)(far_x - near_x);
    r->curvature = (int16_t)(far_count && mid_count ?
                             far_x - 2 * mid_x + near_x : 0);
    mid_direction = mid_x - near_x;
    far_direction = far_x - mid_x;
    r->bend_strength = (uint8_t)clamp_i(
        abs_i(mid_direction) > abs_i(far_direction) ?
        abs_i(mid_direction) : abs_i(far_direction), 0, 100);
    r->switchback = (uint8_t)(mid_count >= 6 && far_count >= 6 &&
        abs_i(mid_direction) >= 6 && abs_i(far_direction) >= 6 &&
        mid_direction * far_direction < 0);
    if (!hint && wide_rows < 2 && split_rows < 2 && near_split_rows == 0 &&
        (ctx->ring_phase == VISION_RING_IDLE || ctx->ring_phase == VISION_RING_COOLDOWN ||
         (ctx->ring_phase == VISION_RING_EXIT_READY && ctx->ring_exit_confirmed)))
    {
        switchback_tip = first_switchback_tip(r, h);
        if (switchback_tip >= 0) r->switchback = 1;
    }
    /* 近、中、远三段均值给出基础前瞻；低置信度时少看远处。
       普通弯道若远处主线连续可见，则按远近偏差增加前瞻，
       再取该连续线段最远的几行补一点提前量。路口、旁线、环岛
       不使用增强前瞻，避免目标被另一条白线拉走。 */
    preview = ctx->preview_setting;
    if (r->confidence < 50) preview -= 10;
    preview = clamp_i(preview, 15, 90);
    if (r->confidence >= 50 && mid_count >= 6 && near_count >= 8 &&
        abs_i(r->heading) >= PREVIEW_BEND_HEADING_MIN &&
        wide_rows < 2 && split_rows < 2 &&
        near_split_rows == 0 && !hint && !r->switchback &&
        ctx->ring_phase == VISION_RING_IDLE)
    {
        int contiguous = 0, farthest = h / 2;
        /* 从中区向远处连续追踪，不能从断开的远处亮点取目标。 */
        for (y = h / 2 - 1; y >= h / 4; --y)
        {
            if (!r->valid[y] ||
                r->right[y] - r->left[y] + 1 > NORMAL_RUN_MAX ||
                (contiguous && abs_i(r->center[y] - r->center[y + 1]) > w / 12))
                break;
            farthest = y;
            ++contiguous;
        }
        if (contiguous >= PREVIEW_MIN_CONTIGUOUS_ROWS)
        {
            int tip_x = 0, lead, i;
            for (i = 0; i < PREVIEW_TIP_ROWS; ++i)
                tip_x += r->center[farthest + i];
            tip_x /= PREVIEW_TIP_ROWS;
            lead = tip_x - far_x;
            preview = clamp_i(preview +
                              clamp_i((abs_i(r->heading) - 6) * 2 / 3,
                                      0, PREVIEW_BEND_EXTRA_MAX),
                              15, 90);
            /* 远端必须继续朝当前弯曲方向延伸，且不得突然跳到邻线。 */
            if (lead * r->heading > 0 && abs_i(lead) <= w / 8)
                preview_lead = lead / 2;
        }
    }
    r->preview_percent = (uint8_t)preview;
    target = near_x + r->heading * preview / 100 +
             r->curvature * preview * (100 - preview) / 10000 +
             preview_lead;
    /* 连续反向弯优先使用第一个折点；仅有分区折返证据时使用近、中段。
       远区不足 6 行时同样减少远处碎线对转向目标的影响。 */
    if (switchback_tip >= 0)
        target = near_x + (switchback_tip - near_x) * preview / 100;
    else if (r->switchback || (far_count < 6 && mid_count >= 6))
        target = near_x + mid_direction * preview / 100;
    target = clamp_i(target, 1, w - 2);
    /* 普通弯先分类，再判断能否保持旧直角；新弯不能被临时的“直道”覆盖。 */
    r->feature = mid_count && (r->bend_strength > 6 ||
                 abs_i(r->heading) > 8 || abs_i(r->curvature) > 6) ?
                 VISION_BEND : VISION_STRAIGHT;
    /* 车身带 12°～32° 偏角接近真 90° 直角（如离开口袋弯短斜颈进入绿圈直角，或出环带偏角）：
       1) 若偏航使横臂向右上/左上倾斜（68°～85°），单行宽度跌破 44 px，通过 5 行窗口包络 + 正交角校验补回；
       2) 若偏航使横臂向右下/左下倾斜（95°～125°，如 5 点钟车头进入 6->9 点钟右转绿圈），主干在画面中段彻底断头，
          横臂落在断头顶点下方与主干分离的行带中，从断头顶点向下做逐行连通搜索 + 正交角校验补回。 */
    if (wide_rows < 2 && near_count >= 4 &&
        (ctx->ring_phase == VISION_RING_IDLE ||
         ctx->ring_phase == VISION_RING_COOLDOWN ||
         entered_ring_this_frame ||
         ((ctx->ring_phase == VISION_RING_ENTER ||
           ctx->ring_phase == VISION_RING_CIRCLE) &&
          ctx->ring_entry_side != 0) ||
         (ctx->ring_phase == VISION_RING_EXIT_READY && ctx->ring_exit_confirmed)))
    {
        int stem_x = clamp_i(near_sum / near_count, 1, w - 2);
        int top_y = -1, last_c = 0, miss = 0;
        for (y = h - 3; y >= 15; --y)
        {
            if (r->valid[y])
            {
                if (top_y >= 0 && abs_i(r->center[y] - last_c) > 22)
                    break;
                top_y = y;
                last_c = r->center[y];
                miss = 0;
            }
            else if (top_y >= 0 && ++miss > 3)
            {
                break;
            }
        }

        /* 分支 A：断头顶点下方连通横臂搜索（覆盖横臂向右下/左下倾斜 95°～125° 的大偏航真直角） */
        if (top_y >= h / 4 && top_y <= h * 5 / 6 && r->valid[top_y])
        {
            int vx = r->center[top_y], k, above_dead = 1, sx = 0, sy = 0;
            if (top_y + 3 < h - 2 && r->valid[top_y + 3] &&
                r->right[top_y + 3] - r->left[top_y + 3] + 1 <= 20)
                vx = r->center[top_y + 3];
            for (k = top_y - 2; k >= 15 && k >= top_y - 14; --k)
            {
                run_t ar[16];
                int an = row_runs(r, w, k, ar, 16), ai;
                for (ai = 0; ai < an; ++ai)
                    if (ar[ai].width <= NORMAL_RUN_MAX &&
                        abs_i(ar[ai].center - vx) <= 18)
                        { above_dead = 0; break; }
                if (!above_dead) break;
            }
            if (above_dead && stem_vector(r, w, h, top_y + 2, vx, &sx, &sy))
            {
                int cur_l = r->left[top_y], cur_r = r->right[top_y];
                int out_lc = cur_l, out_rc = cur_r;
                int out_ly = top_y, out_ry = top_y, gap_l = 0, gap_r = 0;
                for (k = top_y; k < h - 2 && k <= top_y + 26; ++k)
                {
                    run_t dr[16];
                    int dn = row_runs(r, w, k, dr, 16), di;
                    int grew_l = 0, grew_r = 0;
                    for (di = 0; di < dn; ++di)
                    {
                        if (k >= top_y + 4 && r->valid[k] &&
                            dr[di].left == r->left[k] && dr[di].right == r->right[k])
                            continue;
                        if (gap_r <= 2 && dr[di].left <= cur_r + 6 && dr[di].right > cur_r)
                        {
                            cur_r = dr[di].right;
                            out_rc = dr[di].center;
                            out_ry = k;
                            grew_r = 1;
                        }
                        if (gap_l <= 2 && dr[di].right >= cur_l - 6 && dr[di].left < cur_l)
                        {
                            cur_l = dr[di].left;
                            out_lc = dr[di].center;
                            out_ly = k;
                            grew_l = 1;
                        }
                    }
                    if (grew_r) gap_r = 0;
                    else if (k > top_y + 3) ++gap_r;
                    if (grew_l) gap_l = 0;
                    else if (k > top_y + 3) ++gap_l;
                }
                if (cur_r - vx >= 34 && vx - cur_l <= 18 &&
                    is_orthogonal_turn(sx, sy, out_rc - vx, out_ry - top_y))
                {
                    wide_y = top_y;
                    branch_a_row = clamp_i((top_y + out_ry) / 2, top_y, top_y + 8);
                    wide_left = clamp_i(vx - 4, 1, w - 2);
                    wide_right = cur_r;
                    widest_run = wide_right - wide_left + 1;
                    wide_rows = 2;
                }
                else if (vx - cur_l >= 34 && cur_r - vx <= 18 &&
                         is_orthogonal_turn(sx, sy, out_lc - vx, out_ly - top_y))
                {
                    wide_y = top_y;
                    branch_a_row = clamp_i((top_y + out_ly) / 2, top_y, top_y + 8);
                    wide_left = cur_l;
                    wide_right = clamp_i(vx + 4, 1, w - 2);
                    widest_run = wide_right - wide_left + 1;
                    wide_rows = 2;
                }
            }
        }

        /* 分支 B：5 行窗口包络 + 正交角校验（覆盖横臂向右上/左上倾斜 68°～85° 的偏航真直角） */
        if (wide_rows < 2 &&
            (ctx->ring_phase == VISION_RING_COOLDOWN ||
             ctx->ring_phase == VISION_RING_EXIT_READY ||
             symmetric_split_rows < BRANCH_ROWS_MIN))
        {
            for (y = h / 6 + 4; y <= h * 9 / 10 - 6; ++y)
            {
                int k, env_l = w, env_r = 0, medium_rows = 0, all_valid = 1;
                int above_check = 0, below_check = 0, sx = 0, sy = 0;
                for (k = 0; k < 5; ++k)
                {
                    int ry = y + k, rw;
                    if (!r->valid[ry]) { all_valid = 0; break; }
                    rw = r->right[ry] - r->left[ry] + 1;
                    if (rw >= 20) ++medium_rows;
                    if (r->left[ry] < env_l) env_l = r->left[ry];
                    if (r->right[ry] > env_r) env_r = r->right[ry];
                }
                if (!all_valid || medium_rows < 2 || env_r - env_l + 1 < WIDE_RUN_MIN + 2)
                    continue;
                for (k = y + 5; k < h - 1 && k <= y + 5 + h / 5; ++k)
                    if (r->valid[k] && r->right[k] - r->left[k] + 1 <= NORMAL_RUN_MAX &&
                        abs_i(r->center[k] - stem_x) <= w / 7)
                        ++below_check;
                if (below_check < 3) continue;
                for (k = y - 2; k >= 1 && k >= y - h / 5; --k)
                {
                    run_t ar[16];
                    int an = row_runs(r, w, k, ar, 16), ai;
                    for (ai = 0; ai < an; ++ai)
                        if (ar[ai].width <= NORMAL_RUN_MAX &&
                            abs_i(ar[ai].center - stem_x) <= 16)
                            { ++above_check; break; }
                    if (above_check) break;
                }
                if (above_check != 0) continue;
                if (ctx->ring_phase != VISION_RING_COOLDOWN &&
                    ctx->ring_phase != VISION_RING_EXIT_READY)
                {
                    int arm_dx = (env_r - stem_x > stem_x - env_l) ?
                                 (env_r - stem_x) : (env_l - stem_x);
                    if (!stem_vector(r, w, h, y + 4, stem_x, &sx, &sy) ||
                        !is_orthogonal_turn(sx, sy, arm_dx, -4))
                        continue;
                }
                wide_y = y + 2;
                wide_left = env_l;
                wide_right = env_r;
                widest_run = env_r - env_l + 1;
                wide_rows = 2;
                break;
            }
        }
    }
    /* 低机位下横向白线会显得更厚；允许最多约 1/5 帧高的宽行。
       再厚的整块亮区仍不按直角处理。 */
    if (wide_y >= 0 && wide_rows >= 2 && wide_rows <= h / 5)
    {
        int above = 0, above_wide = 0, below = 0, below_sum = 0;
        int x = clamp_i(near_sum / near_count, 1, w - 2);
        int left_arm = x - wide_left, right_arm = wide_right - x;
        int arm_top_y = wide_y, stem_sx = 0, stem_sy = 0, stem_ok = 0, vx_anchor;
        /* 横臂必须接在从车前延续上来的主线上；用折点下方的局部
           中线作锚点，避免近段弯线的平均位置把横臂左右长度算偏。 */
        for (y = wide_y + 3; y < h - 1 && y <= wide_y + h / 4; ++y)
            if (r->valid[y] && r->right[y] - r->left[y] + 1 <= NORMAL_RUN_MAX &&
                abs_i(r->center[y] - x) <= w / 6)
            {
                below_sum += r->center[y];
                ++below;
            }
        if (below >= 3) x = below_sum / below;
        vx_anchor = (wide_y + 3 < h - 2 && r->valid[wide_y + 3] &&
                     r->right[wide_y + 3] - r->left[wide_y + 3] + 1 <= 20) ?
                    r->center[wide_y + 3] : x;
        stem_ok = stem_vector(r, w, h, wide_y, x, &stem_sx, &stem_sy) && stem_sy < -6;
        if (stem_ok) stem_sx = clamp_i(stem_sx, stem_sy, -stem_sy);
        left_arm = x - wide_left;
        right_arm = wide_right - x;
        while (arm_top_y > 1 && r->valid[arm_top_y] &&
               r->right[arm_top_y] - r->left[arm_top_y] + 1 >= WIDE_RUN_MIN - 6)
            --arm_top_y;
        for (y = wide_y - 4; y >= 1 && y >= wide_y - h / 4; --y)
        {
            run_t above_runs[16];
            int n = row_runs(r, w, y, above_runs, 16), i;
            int ref_x = stem_ok ?
                        clamp_i(vx_anchor + stem_sx * (wide_y - y) / (-stem_sy), 1, w - 2) : x;
            for (i = 0; i < n; ++i)
            {
                if (above_runs[i].width <= NORMAL_RUN_MAX &&
                    abs_i(above_runs[i].center - ref_x) <= 12)
                    { ++above; break; }
            }
        }
        for (y = arm_top_y - 2; y >= 1 && y >= arm_top_y - h / 4; --y)
        {
            run_t above_runs[16];
            int n = row_runs(r, w, y, above_runs, 16), i;
            int ref_x = stem_ok ?
                        clamp_i(vx_anchor + stem_sx * (wide_y - y) / (-stem_sy), 1, w - 2) : x;
            for (i = 0; i < n; ++i)
                if (above_runs[i].width <= NORMAL_RUN_MAX &&
                    abs_i(above_runs[i].center - ref_x) <= 18)
                    { ++above_wide; break; }
        }
        /* 十字的两条横臂都必须有足够长度。轻微偏离中心时两臂长度
           不会完全相等，上方延续主线充足时适度放宽单臂下限防止刚出弯偏位把十字误判成直角。 */
        if (below >= 3 && above >= 4 &&
            ((left_arm >= w / 6 && right_arm >= w / 6) ||
             (above >= 6 && left_arm >= w / 8 && right_arm >= w / 8)))
        {
            r->feature = VISION_CROSS;
            ctx->fork_merge_frames = 0;
            target = (near_x + ctx->last_center) / 2;
        }
        else if (below >= 3 && right_arm >= 14 &&
                 right_arm > left_arm + 12)
        {
            if ((ctx->ring_phase == VISION_RING_IDLE || entered_ring_this_frame ||
                 ((ctx->ring_phase == VISION_RING_ENTER ||
                   ctx->ring_phase == VISION_RING_CIRCLE) &&
                  ctx->ring_entry_side != 0)) &&
                is_obtuse_pocket_bend(r, w, h, wide_y, x, wide_left, wide_right, 1))
            {
                r->feature = VISION_BEND;
                target = x + (wide_right - x) * 2 / 3;
                if (far_count >= 3 && far_x > target) target = far_x;
            }
            else
            {
                r->feature = VISION_TURN_RIGHT;
                corner_entry_x = x;
                corner_dead_end = (above <= 1);
                strict_dead_end = (above == 0 && above_wide == 0 &&
                                   right_arm >= 24 &&
                                   (left_arm <= 16 || (left_arm <= 22 && right_arm >= 34)));
                target = x + (wide_right - x) *
                         clamp_i((wide_y - h / 4) * 100 / (h / 2), 20, 100) / CORNER_ARM_TARGET_DIVISOR;
            }
        }
        else if (below >= 3 && left_arm >= 14 &&
                 left_arm > right_arm + 12)
        {
            if ((ctx->ring_phase == VISION_RING_IDLE || entered_ring_this_frame ||
                 ((ctx->ring_phase == VISION_RING_ENTER ||
                   ctx->ring_phase == VISION_RING_CIRCLE) &&
                  ctx->ring_entry_side != 0)) &&
                is_obtuse_pocket_bend(r, w, h, wide_y, x, wide_left, wide_right, -1))
            {
                r->feature = VISION_BEND;
                target = x + (wide_left - x) * 2 / 3;
                if (far_count >= 3 && far_x < target) target = far_x;
            }
            else
            {
                r->feature = VISION_TURN_LEFT;
                corner_entry_x = x;
                corner_dead_end = (above <= 1);
                strict_dead_end = (above == 0 && above_wide == 0 &&
                                   left_arm >= 24 &&
                                   (right_arm <= 16 || (right_arm <= 22 && left_arm >= 34)));
                target = x + (wide_left - x) *
                         clamp_i((wide_y - h / 4) * 100 / (h / 2), 20, 100) / CORNER_ARM_TARGET_DIVISOR;
            }
        }
    }
    /* 真环岛入口主线必然向上持续贯穿（above_wide > 0），且环内只会朝入环同侧折转 120° 钝角；
       若遇到上方彻底断头的单侧真直角，而当前只是普通态、刚误入环、尚未确认转角，或虽绕过口袋弯屋顶 180°
       但遇到与入环方向完全相反的断头 90° 出口直角（如口袋弯绿圈），立即撤销伪环岛状态并锁角。 */
    if (corner_entry_x >= 0 &&
        ((ctx->ring_phase == VISION_RING_COOLDOWN && corner_dead_end) ||
         ((ctx->ring_phase == VISION_RING_IDLE || entered_ring_this_frame ||
           ((ctx->ring_phase == VISION_RING_ENTER || ctx->ring_phase == VISION_RING_CIRCLE) &&
            ctx->ring_entry_side != 0 &&
            (!ctx->ring_confirmed_turn ||
             (r->feature == VISION_TURN_RIGHT ? 1 : -1) == -ctx->ring_entry_side))) &&
          strict_dead_end)))
    {
        if (ctx->ring_phase != VISION_RING_COOLDOWN)
        {
            ctx->ring_phase = VISION_RING_IDLE;
            ctx->ring_side = 0;
            ctx->ring_hint_frames = 0;
            ctx->ring_entry_gap_frames = 0;
            ctx->ring_entry_side = 0;
        }
        hint = 0;
        ctx->last_ring_hint = 0;
    }
    /* 正常直角：越靠近车头，前瞻越偏向横臂，最多取横臂长度的 40%。
       横臂暂时消失时短时保留同向目标，新主线进入近区后解除。 */
    if (r->feature == VISION_TURN_LEFT || r->feature == VISION_TURN_RIGHT)
    {
        int side = r->feature == VISION_TURN_LEFT ? -1 : 1;
        if ((ctx->ring_phase == VISION_RING_IDLE || ctx->ring_phase == VISION_RING_COOLDOWN) && !hint)
        {
            if (ctx->corner_side == side)
                target = clamp_i(target, ctx->corner_target_x - CORNER_TARGET_STEP,
                                 ctx->corner_target_x + CORNER_TARGET_STEP);
            else
            {
                if (ctx->corner_side) r->turn_transition = 1;
                ctx->corner_origin_x = (int16_t)near_x;
            }
            ctx->corner_side = (int8_t)side;
            ctx->corner_target_x = (int16_t)target;
            ctx->corner_hold_frames = CORNER_HOLD_FRAMES;
        }
        else ctx->corner_side = ctx->corner_hold_frames = 0;
    }
    else if (ctx->corner_side && ctx->corner_hold_frames && !hint &&
             (ctx->ring_phase == VISION_RING_IDLE || ctx->ring_phase == VISION_RING_COOLDOWN) &&
             r->feature == VISION_STRAIGHT &&
             ctx->corner_side * (near_x - ctx->corner_origin_x) < w / 10)
    {
        r->feature = ctx->corner_side < 0 ?
                     VISION_TURN_LEFT : VISION_TURN_RIGHT;
        target = ctx->corner_target_x;
        --ctx->corner_hold_frames;
    }
    else
    {
        if (ctx->corner_side) r->turn_transition = 1;
        ctx->corner_side = ctx->corner_hold_frames = 0;
    }
    if (ctx->ring_phase == VISION_RING_ENTER)
    {
        if (hint) ctx->ring_clear_frames = 0;
        else if (++ctx->ring_clear_frames >= RING_CLEAR_FRAMES)
        {
            ctx->ring_phase = VISION_RING_CIRCLE;
            ctx->ring_clear_frames = 0;
            ctx->ring_side = 0;
            ctx->ring_branch_active = 0;
        }
    }
    if (ctx->ring_phase == VISION_RING_CIRCLE)
    {
        int bend = abs_i(r->heading) >= 14 || abs_i(r->curvature) >= 10;
        /* 支线从无到有是一次连接点事件，连续拍到同一支线不能重复计数。 */
        if (!hint) ctx->ring_branch_active = 0;
        else if (!ctx->ring_branch_active)
        {
            ctx->ring_branch_active = 1;
            if (hint == ctx->ring_entry_side &&
                ctx->ring_corner_count >= RING_REVISIT_CORNERS)
                ctx->ring_entry_revisited = 1;
        }
        if (bend)
        {
            if (!ctx->ring_bend_active && ctx->ring_straight_frames >= 2)
            {
                ++ctx->ring_corner_count;
                ctx->ring_bend_active = 1;
            }
            ctx->ring_straight_frames = 0;
        }
        else if (!bend)
        {
            if (ctx->ring_straight_frames < 2) ++ctx->ring_straight_frames;
            if (ctx->ring_straight_frames >= 2) ctx->ring_bend_active = 0;
        }
    }

    /* 已在环内或等待出口时，连续出现干净长直道可解除误入的环岛状态。 */
    if (ctx->ring_phase == VISION_RING_CIRCLE ||
        (ctx->ring_phase == VISION_RING_EXIT_READY && !ctx->ring_exit_seen))
    {
        if (!ctx->ring_perimeter_counts && !hint &&
            split_rows == 0 && near_split_rows == 0 && wide_rows < 2 &&
            r->confidence >= 60 && far_count >= 8 &&
            r->bend_strength <= 6 && abs_i(r->heading) <= 8)
        {
            if (++ctx->ring_escape_frames >= RING_ESCAPE_STRAIGHT_FRAMES)
            {
                ctx->ring_phase = VISION_RING_COOLDOWN;
                ctx->ring_cooldown_frames = RING_COOLDOWN_FRAMES;
                ctx->ring_side = 0;
                ctx->ring_lap_turned = 0;
                ctx->ring_escape_frames = 0;
            }
        }
        else
        {
            ctx->ring_escape_frames = 0;
        }
        /* 非零周长按实测一圈开放出口，不再额外等 1.3 圈而错过短出口。
           周长未标定时才用入口重访/转角数退化判断。 */
        if (ctx->ring_phase == VISION_RING_CIRCLE && !ctx->ring_perimeter_counts &&
            (ctx->ring_entry_revisited || ctx->ring_corner_count >= 8))
            ctx->ring_phase = VISION_RING_EXIT_READY;
    }
    if (ctx->ring_phase == VISION_RING_EXIT_READY && ctx->ring_lap_turned &&
        exit_branch_picked_rows >= 2)
    {
        ctx->ring_exit_seen = 1;
    }
    if (ctx->ring_phase == VISION_RING_EXIT_READY && ctx->ring_exit_seen)
    {
        int corner_side;
        /* 看见支线还不等于已驶出：远区选线朝出口侧延伸，或在顶点分叉处明确选中了外侧出环支线
           （含正六边形 10 点钟->9 点钟切线出环、far_x < near_x 的情形）；
           若已驶上连续干净长直道（超过环内折边长度），也兜底确认出口。 */
        if (exit_branch_picked_rows >= 2 ||
            (far_count >= 4 &&
             (ctx->ring_side * (far_x - near_x) > w / 16 ||
              ((split_rows >= 2 || hint == ctx->ring_side) &&
               ctx->ring_side * (far_x - near_x) > w / 28) ||
              (split_rows >= 3 && hint == ctx->ring_entry_side &&
               ctx->ring_side * (far_x - near_x) >= -2))))
            ctx->ring_exit_confirmed = 1;
        if (!ctx->ring_exit_confirmed)
        {
            if (!hint && wide_rows == 0 && split_rows == 0 &&
                near_split_rows == 0 && r->confidence >= 60 && far_count >= 8 &&
                r->bend_strength <= 6 && abs_i(r->heading) <= 8)
            {
                if (++ctx->ring_exit_straight_frames >= RING_EXIT_STRAIGHT_FRAMES)
                    ctx->ring_exit_confirmed = 1;
            }
            else
            {
                ctx->ring_exit_straight_frames = 0;
            }
        }
        /* 已经确认选上出口线后，若主线接着出现连续同方向直角，
           提前完成交接；不能凭一次横臂就认定已出环。 */
        corner_side = r->feature == VISION_TURN_LEFT ? -1 :
                      (r->feature == VISION_TURN_RIGHT ? 1 : 0);
        if (ctx->ring_exit_confirmed && (!hint || corner_dead_end) && r->confidence >= 45 &&
            corner_entry_x >= 0 && corner_side &&
            (near_split_rows <= 2 || corner_dead_end) &&
            (symmetric_split_rows < BRANCH_ROWS_MIN || corner_dead_end))
        {
            if (ctx->ring_exit_corner_side != corner_side)
            {
                ctx->ring_exit_corner_side = (int8_t)corner_side;
                ctx->ring_exit_corner_frames = 0;
            }
            if (ctx->ring_exit_corner_frames < RING_EXIT_CORNER_FRAMES)
                ++ctx->ring_exit_corner_frames;
        }
        else
        {
            ctx->ring_exit_corner_side = 0;
            ctx->ring_exit_corner_frames = 0;
        }
        if (hint && !(ctx->ring_exit_confirmed && corner_dead_end))
            ctx->ring_clear_frames = 0;
        else if (!ctx->ring_exit_confirmed || r->confidence < 20)
            ctx->ring_clear_frames = 0;
        else if (ctx->ring_exit_corner_frames >= RING_EXIT_CORNER_FRAMES ||
                 ++ctx->ring_clear_frames >= RING_CLEAR_FRAMES)
        {
            if (ctx->ring_exit_corner_frames >= RING_EXIT_CORNER_FRAMES)
            {
                exit_corner_preconfirmed = 1;
                hint = 0;
                ctx->last_ring_hint = 0;
            }
            ctx->ring_phase = VISION_RING_COOLDOWN;
            ctx->ring_cooldown_frames = RING_COOLDOWN_FRAMES;
            ctx->ring_side = 0;
            ctx->ring_lap_turned = 0;
            ctx->ring_exit_corner_side = 0;
            ctx->ring_exit_corner_frames = 0;
            ctx->ring_exit_straight_frames = 0;
        }
    }
    if (ctx->ring_phase == VISION_RING_EXIT_READY && ctx->ring_exit_seen)
        r->feature = VISION_RING_EXIT;
    else if (ctx->ring_phase == VISION_RING_ENTER)
    {
        /* 通过后续直角排除检查后，才结束原来的岔路观察。 */
        if (entered_ring_this_frame) ctx->fork_active = 0;
        r->feature = ctx->ring_side < 0 ? VISION_RING_LEFT : VISION_RING_RIGHT;
    }
    else if (r->feature != VISION_CROSS && r->feature != VISION_TURN_LEFT &&
             r->feature != VISION_TURN_RIGHT)
    {
        if (ctx->ring_phase == VISION_RING_IDLE && !hint && !fork_join &&
            split_rows >= BRANCH_ROWS_MIN &&
            symmetric_split_rows >= BRANCH_ROWS_MIN &&
            near_split_rows <= 2)
            r->feature = VISION_FORK;
        else if (mid_count && (r->bend_strength > 6 ||
                              abs_i(r->heading) > 8 || abs_i(r->curvature) > 6))
            r->feature = VISION_BEND;
    }
    /* 岔路取已追踪支线中最远的可靠行，避免近处分叉点把平均值拉回中间。 */
    if (r->feature == VISION_FORK && far_count)
    {
        target = far_x;
        for (y = h / 4; y < h / 2; ++y)
            if (r->valid[y]) { target = r->center[y]; break; }
        r->preview_percent = 100;
    }
    /* 仍在选出口支线时才追远端。确认驶上同一条出口线后，即使状态还在
       等清除帧，也按正常前瞻跟住眼前的弯。已见到独立横臂时保留横臂目标。 */
    if (r->feature == VISION_RING_EXIT && !ctx->ring_exit_corner_frames && far_count &&
        (!ctx->ring_exit_confirmed || (hint && !r->switchback)))
    {
        target = far_x;
        for (y = h / 4; y < h / 2; ++y)
            if (r->valid[y]) { target = r->center[y]; break; }
        r->preview_percent = 100;
    }

    /* 只有本帧与入口主线相连的单侧横臂才发布角度目标。
       环岛、岔路和沿用上一帧方向的暂态仍使用原来的判线结果。 */
    /* 冷却只禁止重复进入环岛；出口确认后仍需识别连接在主线上的直角。
       存在侧支线提示时继续阻止，避免把环岛出口误当成直角。 */
    if (corner_entry_x >= 0 &&
        (ctx->ring_phase == VISION_RING_IDLE || ctx->ring_phase == VISION_RING_COOLDOWN) && !hint &&
        (near_split_rows <= 2 || strict_dead_end ||
         (ctx->ring_phase == VISION_RING_COOLDOWN && corner_dead_end)) &&
        (symmetric_split_rows < BRANCH_ROWS_MIN || strict_dead_end ||
         (ctx->ring_phase == VISION_RING_COOLDOWN && corner_dead_end)) &&
        (r->feature == VISION_TURN_LEFT || r->feature == VISION_TURN_RIGHT))
    {
        int sy, stem_cnt = 0, top_cnt = 0, top_x = 0, top_y = 0;
        int bot_cnt = 0, bot_x = 0, bot_y = 0, stem_yaw = 0;
        for (sy = wide_y + 4; sy < h - 2; ++sy)
        {
            if (r->valid[sy] &&
                r->right[sy] - r->left[sy] + 1 <= NORMAL_RUN_MAX - 8 &&
                abs_i(r->center[sy] - corner_entry_x) <= w / 5)
            {
                ++stem_cnt;
                if (top_cnt < 4)
                {
                    top_x += r->center[sy];
                    top_y += sy;
                    ++top_cnt;
                }
            }
        }
        for (sy = h - 3; sy >= wide_y + 4 && bot_cnt < 4; --sy)
        {
            if (r->valid[sy] &&
                r->right[sy] - r->left[sy] + 1 <= NORMAL_RUN_MAX - 8 &&
                abs_i(r->center[sy] - corner_entry_x) <= w / 5)
            {
                bot_x += r->center[sy];
                bot_y += sy;
                ++bot_cnt;
            }
        }
        if (stem_cnt >= 8 && top_cnt == 4 && bot_cnt == 4)
        {
            int dx = (top_x - bot_x) / 4;
            int dy = (bot_y - top_y) / 4;
            if (dy >= 10 && abs_i(dx) > 2)
            {
                int num = -57 * dx * dy;
                int den = dy * dy + (dx * dx * 28) / 100;
                if (den > 0) stem_yaw = clamp_i(num / den, -32, 32);
            }
        }
        /* 与 error 使用同一张处理后图像的坐标；关闭透视时就是旋正图坐标。
           这两个量是像素位置/偏差，物理转角仍由控制层和编码器计算。 */
        r->corner_angle_deg = r->feature == VISION_TURN_LEFT ? 90 : -90;
        r->corner_stem_yaw_deg = (int8_t)stem_yaw;
        r->corner_row = (uint8_t)(branch_a_row > wide_y ? branch_a_row : wide_y);
        r->corner_entry_error = (int16_t)(corner_entry_x - w / 2);
        r->corner_preconfirmed = exit_corner_preconfirmed;
        ctx->fork_merge_frames = 0;
    }

    /* 支线消失并保持数帧后才计为通过一次岔路，避免同一岔路被连续计数。 */
    if (r->feature == VISION_FORK)
    {
        if (ctx->fork_candidate_frames < FORK_CONFIRM_FRAMES)
            ++ctx->fork_candidate_frames;
        if (ctx->fork_candidate_frames >= FORK_CONFIRM_FRAMES &&
            !ctx->fork_first_side && !ctx->fork_passes)
        {
            int chosen = far_x - near_x;
            if (chosen > w / 16) ctx->fork_first_side = 1;
            else if (chosen < -w / 16) ctx->fork_first_side = -1;
        }
        /* 候选第一帧给予短保护，避免下一帧岔路汇合处被抢判为环岛；
           只有连续确认后才启用完整保护并开始计次。 */
        if (!ctx->fork_active && ctx->fork_candidate_frames < FORK_CONFIRM_FRAMES &&
            ctx->fork_merge_frames < 5) ctx->fork_merge_frames = 5;
        if (ctx->fork_candidate_frames >= FORK_CONFIRM_FRAMES)
        {
            ctx->fork_active = 1;
            ctx->fork_merge_frames = 110;
        }
        ctx->fork_clear_frames = 0;
    }
    else
    {
        ctx->fork_candidate_frames = 0;
        /* 仅可靠的单主线路况才能累积离开证据；十字、直角不作通过确认。 */
        if (ctx->fork_active &&
            (r->feature == VISION_STRAIGHT || r->feature == VISION_BEND) &&
            !hint && split_rows == 0 && near_split_rows == 0 &&
            near_count >= 4 && far_count >= 4 && r->confidence >= 35)
        {
            if (++ctx->fork_clear_frames >= FORK_CLEAR_FRAMES)
            {
                if (ctx->fork_passes < 255) ++ctx->fork_passes;
                ctx->lap_count = ctx->fork_passes; /* 岔路通过次数，不是独立起终点计圈 */
                ctx->fork_active = 0;
                ctx->fork_clear_frames = 0;
            }
        }
        else ctx->fork_clear_frames = 0;
    }

publish_result:
    r->preview_x = (int16_t)target;
    error = clamp_i(target - w / 2, -w / 2, w / 2);
    /* turn_transition 专门表示直角状态切换。误差反向只影响本帧平滑，
       且要求前后两个偏差都足够大，避免正负一两个像素来回跳。 */
    if (!r->turn_transition &&
        (r->feature == VISION_STRAIGHT || r->feature == VISION_BEND) &&
        !(r->confidence >= 50 && mid_count >= 6 &&
          abs_i(error) >= ERROR_REVERSAL_MIN_PX &&
          abs_i(ctx->last_error) >= ERROR_REVERSAL_MIN_PX &&
          error * ctx->last_error < 0))
        error = (error * 3 + ctx->last_error) / 4;
    r->error = (int16_t)error;
    ctx->last_error = r->error;
    if (!r->sparse_corner)
    {
        ctx->last_center = (int16_t)clamp_i(
            r->feature == VISION_CROSS ? (near_x + ctx->last_center) / 2 : near_x,
            1, w - 2);
        if (r->confidence >= 20)
            ctx->recent_track_frames = SPARSE_CORNER_TRACK_FRAMES;
    }
    return;

lost_track:
    clear_frame_evidence(ctx);
    ctx->corner_side = ctx->corner_hold_frames = 0;
}

const char *vision_feature_name(vision_feature_t feature)
{
    switch (feature)
    {
    case VISION_STRAIGHT: return "straight";
    case VISION_BEND: return "bend";
    case VISION_TURN_LEFT: return "turn left";
    case VISION_TURN_RIGHT: return "turn right";
    case VISION_CROSS: return "cross";
    case VISION_FORK: return "fork";
    case VISION_RING_LEFT: return "ring left";
    case VISION_RING_RIGHT: return "ring right";
    case VISION_RING_EXIT: return "ring exit";
    default: return "lost";
    }
}
