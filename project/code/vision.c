#include "vision.h"

#include <string.h>

/* 针对深色赛道上的约 20 mm 白色引导线设置的经验阈值，实车需再标定。 */
#define MIN_RUN_PIXELS       2
#define NORMAL_RUN_MAX      38
#define WIDE_RUN_MIN        44
#define BRANCH_GAP_MIN      10
#define BRANCH_ROWS_MIN      5
#define FORK_CLEAR_FRAMES    4
#define RING_ENTRY_FRAMES    2
#define RING_REVISIT_CORNERS 4 /* 避免刚入环时把同一入口误当作绕行一圈 */
#define RING_CLEAR_FRAMES    5
#define RING_COOLDOWN_FRAMES 60
#define RING_TIMEOUT_FRAMES  500
#define RING_EXIT_DISTANCE_PERCENT 100 /* 达到实测一圈后允许寻找对侧出口 */
#define DEFAULT_PREVIEW     60
#define SPARSE_CORNER_TRACK_FRAMES 4
#define CORNER_HOLD_FRAMES   3
#define CORNER_TARGET_STEP  16
#define PREVIEW_BEND_HEADING_MIN 8
#define PREVIEW_BEND_EXTRA_MAX  15
#define PREVIEW_MIN_CONTIGUOUS_ROWS 8
#define PREVIEW_TIP_ROWS     4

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

/* 工程当前不启用编译优化；用宏避免在最内层逐像素调用函数。 */
#define LINE_PIXEL(v) (dark_line ? (v) < threshold : (v) > threshold)

/* 3×3 邻域中过半为赛道线才保留；列和滑动复用，逐像素只新增 3 次比较。 */
static void make_mask(vision_result_t *r, const uint8_t *gray,
                      int w, int h, int stride, int threshold, int dark_line,
                      int rotate_180)
{
    int x, y, step = rotate_180 ? -1 : 1;
    memset(r->mask, 0, sizeof(r->mask));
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
static int ring_hint(const vision_result_t *r, int w, int h, int track_x)
{
    int left = 0, right = 0, y;
    int left_min = w, left_max = 0, right_min = w, right_max = 0;
    int prev = track_x, anchored = 0, gap = 0;
    int origin_x = track_x, origin_y = h - 2, base_x = track_x, base_y = h - 2;
    for (y = h - 2; y >= h / 4; --y)
    {
        run_t runs[12];
        int n = row_runs(r, w, y, runs, 12);
        int i, main_run = -1, distance = w, left_gap = w, right_gap = w;
        int reference = prev;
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
            /* 横向连接处允许短缺口，不能越过长断线接到另一条赛道。 */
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
        prev = runs[main_run].center;
        if (y >= h * 2 / 3) { base_x = prev; base_y = y; }
        if (y >= h * 4 / 5) continue;
        for (i = 0; i < n; ++i)
        {
            int delta = runs[i].center - prev;
            if (i == main_run || runs[i].width > NORMAL_RUN_MAX) continue;
            if (delta < -w / 10 && -delta < left_gap) left_gap = -delta;
            if (delta > w / 10 && delta < right_gap) right_gap = delta;
        }
        if (left_gap < w / 2)
        {
            ++left;
            if (left_gap < left_min) left_min = left_gap;
            if (left_gap > left_max) left_max = left_gap;
        }
        if (right_gap < w / 2)
        {
            ++right;
            if (right_gap < right_min) right_min = right_gap;
            if (right_gap > right_max) right_max = right_gap;
        }
    }
    /* 邻近赛道的平行白线也能持续出现很多行，但不会向主线汇合。
       侧线在画面中的横向变化不足时不能触发环岛状态，否则会强制追到邻线。 */
    if (right >= BRANCH_ROWS_MIN && right > left + 2 &&
        right_min <= w / 4 && right_max - right_min >= w / 16) return 1;
    if (left >= BRANCH_ROWS_MIN && left > right + 2 &&
        left_min <= w / 4 && left_max - left_min >= w / 16) return -1;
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
    if (abs_i(dl) > 5000 || abs_i(dr) > 5000) return;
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

void vision_process(vision_context_t *ctx, const uint8_t *gray,
                    uint16_t width, uint16_t height, uint16_t stride)
{
    /* 单帧流程：自适应阈值→二值化→逐行追线→识别路况→计算转向偏差。 */
    vision_result_t *r;
    int w = width, h = height, contrast = 0, hint, y;
    int prev, near_sum = 0, near_count = 0;
    int mid_sum = 0, mid_count = 0, far_sum = 0, far_count = 0;
    int wide_y = -1, wide_left = 0, wide_right = 0, widest_run = 0;
    int wide_rows = 0, split_rows = 0, symmetric_split_rows = 0;
    int near_split_rows = 0;
    int valid_rows = 0, roi_valid_rows = 0;
    int target, error, fork_side, retry = 0, corner_released = 0;
    int preview_lead = 0, corner_entry_x = -1;
    int near_x, mid_x, far_x, preview, mid_direction, far_direction;

    if (!ctx) return;
    r = &ctx->result;
    memset(r, 0, sizeof(*r));
    if (ctx->recent_track_frames) --ctx->recent_track_frames;
    ctx->last_ring_hint = 0;
    if (ctx->ring_phase == VISION_RING_ABORT)
    {
        r->feature = VISION_LOST;
        return; /* 只有重新从起点初始化才解除超时停车。 */
    }
    /* 输入无效或画面几乎无明暗对比时，直接报告丢线。 */
    if (!gray || w < 16 || w > VISION_MAX_W || h < 16 || h > VISION_MAX_H ||
        stride < width) { r->feature = VISION_LOST; return; }

    r->threshold = otsu(gray, w, h, stride, ctx->rotate_180, &contrast);
    if (contrast < 18) { r->feature = VISION_LOST; return; }
    make_mask(r, gray, w, h, stride, r->threshold,
              ctx->line_polarity == VISION_LINE_DARK, ctx->rotate_180);
    hint = ring_hint(r, w, h, clamp_i(ctx->last_center, 1, w - 2));
    ctx->last_ring_hint = (int8_t)hint;
    if (ctx->ring_phase == VISION_RING_COOLDOWN)
    {
        if (ctx->ring_cooldown_frames) --ctx->ring_cooldown_frames;
        else
        {
            ctx->ring_phase = VISION_RING_IDLE;
            ctx->ring_hint_frames = 0;
            ctx->ring_entry_gap_frames = 0;
        }
    }
    ctx->ring_side = 0;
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
        else if (ctx->ring_hint_frames && !ctx->ring_entry_gap_frames)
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
        if (ctx->ring_hint_frames >= RING_ENTRY_FRAMES)
        {
            ctx->ring_phase = VISION_RING_ENTER;
            ctx->ring_entry_counts = ctx->distance_counts;
            ctx->ring_frames = ctx->ring_corner_count = 0;
            ctx->ring_clear_frames = ctx->ring_exit_seen = 0;
            ctx->ring_exit_confirmed = 0;
            ctx->ring_entry_revisited = 0;
            ctx->ring_branch_active = 1;
            ctx->ring_bend_active = 0;
            ctx->ring_straight_frames = 3;
            ctx->fork_active = 0;
        }
    }
    /* 在本帧选线前开放出口，避免刚到一圈的这一帧短支线被白白错过。 */
    if (ctx->ring_phase == VISION_RING_CIRCLE && ring_lap_complete(ctx))
        ctx->ring_phase = VISION_RING_EXIT_READY;
    if (ctx->ring_phase == VISION_RING_ENTER)
        ctx->ring_side = ctx->ring_entry_side;
    else if (ctx->ring_phase == VISION_RING_EXIT_READY &&
             (ctx->ring_exit_seen || (hint && hint != ctx->ring_entry_side)))
    {
        /* 一圈后再次看到侧支线时，将它作为离开环岛的出口。 */
        /* 出口一旦出现，保留选线侧别，不能因一帧遮挡又选回环内主线。 */
        ctx->ring_side = (int8_t)-ctx->ring_entry_side;
        ctx->ring_exit_seen = 1;
    }
    if (ctx->ring_phase == VISION_RING_ENTER ||
        ctx->ring_phase == VISION_RING_CIRCLE ||
        ctx->ring_phase == VISION_RING_EXIT_READY)
    {
        if (++ctx->ring_frames > RING_TIMEOUT_FRAMES)
        {
            /* 无法确认出口时停车，避免一直绕圈。 */
            ctx->ring_phase = VISION_RING_ABORT;
            r->feature = VISION_LOST;
            return;
        }
    }

    /* 已设路线时按表选岔路；未设路线时记住首圈实际选线，次圈取反。 */
    fork_side = ctx->fork_passes < ctx->fork_route_len ?
                ctx->fork_route[ctx->fork_passes] :
                (ctx->fork_first_side ?
                 ((ctx->fork_passes & 1u) ? -ctx->fork_first_side :
                                              ctx->fork_first_side) : 0);
track_rows:
    /* 从画面下方向上追踪白线；首次从上一帧中心开始，失败后从画面中心重试。 */
    prev = retry ? w / 2 : clamp_i(ctx->last_center, 1, w - 2);
    near_sum = near_count = mid_sum = mid_count = far_sum = far_count = 0;
    wide_y = -1;
    wide_left = wide_right = wide_rows = widest_run = split_rows = 0;
    symmetric_split_rows = near_split_rows = 0;
    valid_rows = roi_valid_rows = 0;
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
           真岔路近处仍是单线，只在中远处分开时启用路线偏好。 */
        pick = choose_run(runs, n, prev, ctx->ring_side,
                          ctx->ring_phase == VISION_RING_IDLE && !hint &&
                          symmetric_split_rows >= 2 &&
                          y < h * 2 / 3 && near_split_rows <= 2 ?
                          fork_side : 0, w);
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
        prev = r->center[y];
        if (runs[pick].width >= WIDE_RUN_MIN &&
            y > h / 6 && y < h * 5 / 6)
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
            ctx->ring_phase == VISION_RING_IDLE &&
            wide_y >= 0 && wide_rows <= h / 5 && widest_run >= WIDE_RUN_MIN)
        {
            int x = clamp_i(ctx->last_center, 1, w - 2);
            int left_arm = x - wide_left, right_arm = wide_right - x;
            int side = right_arm >= 14 && right_arm > left_arm + 12 ? 1 :
                       (left_arm >= 14 && left_arm > right_arm + 12 ? -1 : 0);
            if (side)
            {
                int target_x = (x + (side > 0 ? wide_right : wide_left)) / 2;
                r->feature = side > 0 ? VISION_TURN_RIGHT : VISION_TURN_LEFT;
                r->preview_x = (int16_t)target_x;
                r->error = (int16_t)clamp_i(target_x - w / 2, -w / 2, w / 2);
                r->sparse_corner = 1;
                return;
            }
        }
        ctx->corner_side = 0;
        ctx->corner_hold_frames = 0;
        r->feature = VISION_LOST;
        r->error = 0;
        return;
    }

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
    /* 连续反向弯先贴住近中段，远段只预告减速，避免三段平均直接切弯。
       远区不足 6 行时也不凭零碎远线猛打方向，保留中段可见的转向趋势。 */
    if (r->switchback || (far_count < 6 && mid_count >= 6))
        target = near_x + mid_direction * preview / 100;
    target = clamp_i(target, 1, w - 2);
    /* 普通弯先分类，再判断能否保持旧直角；新弯不能被临时的“直道”覆盖。 */
    r->feature = mid_count && (r->bend_strength > 6 ||
                 abs_i(r->heading) > 8 || abs_i(r->curvature) > 6) ?
                 VISION_BEND : VISION_STRAIGHT;
    /* 低机位下横向白线会显得更厚；允许最多约 1/5 帧高的宽行。
       再厚的整块亮区仍不按直角处理。 */
    if (wide_y >= 0 && wide_rows >= 2 && wide_rows <= h / 5)
    {
        int above = 0, below = 0, below_sum = 0;
        int x = clamp_i(near_sum / near_count, 1, w - 2);
        int left_arm = x - wide_left, right_arm = wide_right - x;
        /* 横臂必须接在从车前延续上来的主线上；用折点下方的局部
           中线作锚点，避免近段弯线的平均位置把横臂左右长度算偏。 */
        for (y = wide_y + 3; y < h - 1 && y <= wide_y + h / 4; ++y)
            if (r->valid[y] && r->right[y] - r->left[y] + 1 <= NORMAL_RUN_MAX &&
                abs_i(r->center[y] - x) <= w / 8)
            {
                below_sum += r->center[y];
                ++below;
            }
        if (below >= 3) x = below_sum / below;
        left_arm = x - wide_left;
        right_arm = wide_right - x;
        for (y = wide_y - 4; y >= 1 && y >= wide_y - h / 4; --y)
        {
            run_t above_runs[16];
            int n = row_runs(r, w, y, above_runs, 16), i;
            for (i = 0; i < n; ++i)
                if (above_runs[i].width <= NORMAL_RUN_MAX &&
                    abs_i(above_runs[i].center - x) <= 12)
                    { ++above; break; }
        }
        /* 十字的两条横臂都必须有足够长度。轻微偏离中心时两臂长度
           不会完全相等，不能因相差十几像素就误判为单侧直角。 */
        if (below >= 3 && left_arm >= w / 6 &&
            right_arm >= w / 6 && above >= 4)
        {
            r->feature = VISION_CROSS;
            target = (near_x + ctx->last_center) / 2;
        }
        else if (below >= 3 && right_arm >= 14 &&
                 right_arm > left_arm + 12)
        {
            r->feature = VISION_TURN_RIGHT;
            corner_entry_x = x;
            target = x + (wide_right - x) *
                     clamp_i((wide_y - h / 4) * 100 / (h / 2), 20, 100) / 250;/*改前瞻*/
        }
        else if (below >= 3 && left_arm >= 14 &&
                 left_arm > right_arm + 12)
        {
            r->feature = VISION_TURN_LEFT;
            corner_entry_x = x;
            target = x + (wide_left - x) *
                     clamp_i((wide_y - h / 4) * 100 / (h / 2), 20, 100) / 250;
        }
    }
    /* 折角由远及近时逐渐增加转向量，近处最多取横臂约 2/3，
       比旧版取 1/2 更能在低机位下及时切入直角；横臂短暂被车头挡住时继续
       沿同一方向走。新直线进入近处视野后立刻解除，避免回正滞后。 */
    if (r->feature == VISION_TURN_LEFT || r->feature == VISION_TURN_RIGHT)
    {
        int side = r->feature == VISION_TURN_LEFT ? -1 : 1;
        if (ctx->ring_phase == VISION_RING_IDLE && !hint)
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
             ctx->ring_phase == VISION_RING_IDLE &&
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
        corner_released = ctx->corner_side != 0;
        if (corner_released) r->turn_transition = 1;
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
            if (!ctx->ring_bend_active && ctx->ring_straight_frames >= 3)
            {
                ++ctx->ring_corner_count;
                ctx->ring_bend_active = 1;
            }
            ctx->ring_straight_frames = 0;
        }
        else if (!bend)
        {
            if (ctx->ring_straight_frames < 3) ++ctx->ring_straight_frames;
            if (ctx->ring_straight_frames >= 3) ctx->ring_bend_active = 0;
        }
        /* 非零周长按实测一圈开放出口，不再额外等 1.3 圈而错过短出口。
           周长未标定时才用入口重访/转角数退化判断。 */
        if (!ctx->ring_perimeter_counts &&
            (ctx->ring_entry_revisited || ctx->ring_corner_count >= 8))
            ctx->ring_phase = VISION_RING_EXIT_READY;
    }
    if (ctx->ring_phase == VISION_RING_EXIT_READY && ctx->ring_exit_seen)
    {
        /* 看见支线还不等于已驶出：远区选线必须确实朝出口侧延伸。 */
        if (far_count >= 4 &&
            ctx->ring_side * (far_x - near_x) > w / 16)
            ctx->ring_exit_confirmed = 1;
        if (hint || !ctx->ring_exit_confirmed || r->confidence < 20)
            ctx->ring_clear_frames = 0;
        else if (++ctx->ring_clear_frames >= RING_CLEAR_FRAMES)
        {
            ctx->ring_phase = VISION_RING_COOLDOWN;
            ctx->ring_cooldown_frames = RING_COOLDOWN_FRAMES;
            ctx->ring_side = 0;
        }
    }
    if (ctx->ring_phase == VISION_RING_EXIT_READY && ctx->ring_exit_seen)
        r->feature = VISION_RING_EXIT;
    else if (ctx->ring_phase == VISION_RING_ENTER)
        r->feature = ctx->ring_side < 0 ? VISION_RING_LEFT : VISION_RING_RIGHT;
    else if (r->feature != VISION_CROSS && r->feature != VISION_TURN_LEFT &&
             r->feature != VISION_TURN_RIGHT)
    {
        if (ctx->ring_phase == VISION_RING_IDLE && !hint &&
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
    /* 出口已确认时，目标跟随刚选中的远处支线，不能继续对准环岛主线。 */
    if (r->feature == VISION_RING_EXIT && far_count)
    {
        target = far_x;
        for (y = h / 4; y < h / 2; ++y)
            if (r->valid[y]) { target = r->center[y]; break; }
        r->preview_percent = 100;
    }

    /* 只有本帧与入口主线相连的单侧横臂才发布角度目标。
       环岛、岔路和沿用上一帧方向的暂态仍使用原来的判线结果。 */
    if (corner_entry_x >= 0 && ctx->ring_phase == VISION_RING_IDLE && !hint &&
        near_split_rows <= 2 && symmetric_split_rows < BRANCH_ROWS_MIN &&
        (r->feature == VISION_TURN_LEFT || r->feature == VISION_TURN_RIGHT))
    {
        r->corner_angle_deg = r->feature == VISION_TURN_LEFT ? 90 : -90;
        r->corner_row = (uint8_t)wide_y;
        r->corner_entry_error = (int16_t)(corner_entry_x - w / 2);
    }

    r->preview_x = (int16_t)target;

    /* 支线消失并保持数帧后才计为通过一次岔路，避免同一岔路被连续计数。 */
    if (r->feature == VISION_FORK)
    {
        if (!ctx->fork_first_side && !ctx->fork_passes)
        {
            int chosen = far_x - near_x;
            if (chosen > w / 16) ctx->fork_first_side = 1;
            else if (chosen < -w / 16) ctx->fork_first_side = -1;
        }
        ctx->fork_active = 1;
        ctx->fork_clear_frames = 0;
    }
    else if (ctx->fork_active && ++ctx->fork_clear_frames >= FORK_CLEAR_FRAMES)
    {
        if (ctx->fork_passes < 255) ++ctx->fork_passes;
        ctx->lap_count = ctx->fork_passes;
        ctx->fork_active = 0;
        ctx->fork_clear_frames = 0;
    }

    error = clamp_i(target - w / 2, -w / 2, w / 2);
    if (r->confidence >= 50 && mid_count >= 6 &&
        abs_i(error) >= 8 && error * ctx->last_error < 0)
        r->turn_transition = 1;
    /* 直道和普通弯道对偏差做简单平滑；急转、路口等保留即时响应。 */
    if (!corner_released && !r->turn_transition &&
        (r->feature == VISION_STRAIGHT || r->feature == VISION_BEND))
        error = (error * 3 + ctx->last_error) / 4;
    r->error = (int16_t)error;
    ctx->last_error = r->error;
    ctx->last_center = (int16_t)clamp_i(
        r->feature == VISION_CROSS ? (near_x + ctx->last_center) / 2 : near_x,
        1, w - 2);
    if (r->confidence >= 20)
        ctx->recent_track_frames = SPARSE_CORNER_TRACK_FRAMES;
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
