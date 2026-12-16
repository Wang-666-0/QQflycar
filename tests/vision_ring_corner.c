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

/* 大环岛单条直边（如 35 帧）内绝不能提前早退为冷却期；只有真正超过大环岛直边的超长直道（55 帧）才自动脱困。 */
static int check_circle_straight_escape(int side)
{
    int i;
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_CIRCLE;
    ctx.ring_entry_side = (int8_t)side;
    ctx.ring_perimeter_counts = 0;
    make_straight();
    for (i = 0; i < 35; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_CIRCLE) return 1;
    for (i = 35; i < RING_ESCAPE_STRAIGHT_FRAMES - 1; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_CIRCLE) return 4;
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

/* 小六边形环岛 30° 顶点汇合成 >38 px 宽白块（持续 6 行）时，ring_hint 仍须穿过汇合区识别入环。 */
static int check_hexagon_merged_entry(int side)
{
    int i, x, y;
    make_straight();
    for (y = 66; y <= 71; ++y)
    {
        int l = side > 0 ? 91 : 46;
        int r = side > 0 ? 142 : 97;
        for (x = l; x <= r; ++x) frame[y][x] = 220;
    }
    for (y = 36; y <= 65; ++y)
    {
        int cx = 94 + side * (16 + (65 - y));
        for (x = cx - 3; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    vision_init(&ctx);
    for (i = 0; i < 2; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_ENTER || ctx.ring_entry_side != side)
        return 1;
    return 0;
}

/* 大六边形环岛从右往左（10 点钟->9 点钟，出环线仍偏左 far_x < near_x）确认出口，并识别带残留环边的紧邻直角。 */
static int check_big_hexagon_rtl_exit_corner(void)
{
    int i, x, y;
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_EXIT_READY;
    ctx.ring_entry_side = -1;
    ctx.ring_lap_turned = 1;

    memset(frame, 35, sizeof(frame));
    for (y = 68; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (y = 35; y <= 67; ++y)
    {
        /* 9 点钟出环分支（偏左但居右）与 8 点钟环内继续分支（更偏左），两者均 < near_x(94) */
        int exit_cx = 90 - (67 - y) / 3;
        int ring_cx = 76 - (67 - y);
        for (x = exit_cx - 3; x <= exit_cx + 3; ++x) frame[y][x] = 220;
        if (ring_cx >= 8)
            for (x = ring_cx - 3; x <= ring_cx + 3; ++x) frame[y][x] = 220;
    }
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (!ctx.ring_exit_seen || !ctx.ring_exit_confirmed) return 1;

    /* 紧接着出现右转 90° Z 字连续弯（└─┐，横臂远端 x=158 处继续向上延伸直道），
       同时左下近区（y=82..94）残留六边形左上斜边（near_split_rows > 2）。 */
    make_corner(1);
    for (y = 22; y <= 56; ++y)
        for (x = 155; x <= 161; ++x) frame[y][x] = 220;
    for (y = 82; y <= 94; ++y)
        for (x = 52; x <= 57; ++x) frame[y][x] = 220;
    for (i = 0; i < 2; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_COOLDOWN ||
        ctx.result.corner_angle_deg != -90 ||
        !ctx.result.corner_preconfirmed) return 2;
    return 0;
}

/* 凸字形口袋弯红圈处（含偏航导致斜屋顶带单行宽达 48 px > 38 px 的情形）应判为普通弯，
   而出口处的 └─┐ 连续真 90° Z 字直角绝不能被误杀。 */
static int check_mushroom_pocket_eave(int side)
{
    int x, y;
    /* 1. 屋顶攀升接尖顶折返 */
    memset(frame, 35, sizeof(frame));
    for (y = 66; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (y = 62; y <= 65; ++y)
    {
        int l = side > 0 ? 91 : 46;
        int r = side > 0 ? 142 : 97;
        for (x = l; x <= r; ++x) frame[y][x] = 220;
    }
    for (y = 48; y <= 61; ++y)
    {
        int cx = 94 + side * (42 + (61 - y) * 3 / 2);
        for (x = cx - 3; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    for (y = 38; y <= 47; ++y)
    {
        int cx = 94 + side * (62 - (47 - y) * 2);
        for (x = cx - 3; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    vision_init(&ctx);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != 0 ||
        ctx.result.feature != VISION_BEND ||
        ctx.result.error * side <= 12) return 1;

    /* 2. 偏航下斜屋顶带单行切片宽达 48 px（> NORMAL_RUN_MAX=38），未见尖顶折返仍应识别为钝角斜带 */
    memset(frame, 35, sizeof(frame));
    for (y = 68; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (y = 54; y <= 67; ++y)
    {
        int shift = (67 - y) * 5 / 2;
        int start = side > 0 ? (91 + shift) : (47 - shift);
        for (x = start; x < start + 48; ++x)
            if (x >= 1 && x < 187) frame[y][x] = 220;
    }
    vision_init(&ctx);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != 0 ||
        ctx.result.feature != VISION_BEND ||
        ctx.result.error * side <= 12) return 3;

    /* 3. 口袋弯出口 └─┐ 连续 90° Z 字真直角（远端向上接下一弯主线）必须正常输出 ±90° */
    make_corner(-side);
    for (y = 20; y <= 56; ++y)
    {
        int zx = -side > 0 ? 162 : 26;
        for (x = zx - 3; x <= zx + 3; ++x) frame[y][x] = 220;
    }
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != (side > 0 ? 90 : -90)) return 2;
    return 0;
}

/* 普通 IDLE 态离开口袋弯绿圈直角（对面约 43 px 处并列外扩竖颈）及 Y 岔路汇合后直角：
   严禁误入环或被 near_split_rows 屏蔽 ±90° 锁角。 */
static int check_idle_neighbor_dead_end_corner(int side)
{
    int i, x, y;
    /* 1. 口袋弯出口：对侧约 42～56 px 处存在并列外扩竖颈（near_split_rows > 10） */
    make_corner(side);
    for (y = 58; y <= 102; ++y)
    {
        int cx = 94 - side * (42 + (102 - y) / 3);
        for (x = cx - 3; x <= cx + 3; ++x)
            if (x >= 1 && x < 187) frame[y][x] = 220;
    }
    vision_init(&ctx);
    for (i = 0; i < 2; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_IDLE || ctx.last_ring_hint ||
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 1;

    /* 2. Y 岔路出去后紧接断头真直角：后方 y=68..86 仍有汇合斜支线（间距 20～34 px） */
    make_corner(side);
    for (y = 68; y <= 86; ++y)
    {
        int cx = 94 - side * (20 + (y - 68));
        for (x = cx - 2; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    vision_init(&ctx);
    for (i = 0; i < 2; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_IDLE || ctx.last_ring_hint ||
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 2;
    return 0;
}

/* 斜向拐入短直道即遇直角（口袋弯绿圈/Y岔路出口/连续弯）：须输出正确符号的入弯主干偏航补偿角。 */
static int check_oblique_stem_yaw(int side)
{
    int x, y;
    memset(frame, 35, sizeof(frame));
    for (y = 64; y < 118; ++y)
    {
        /* side > 0（右转 -90°）：车头偏左（如从 5 点钟斜入 6 点钟），主干向前向右斜（dx > 0），需补偿负角（多向右转） */
        int cx = 94 - side * ((y - 64) / 3);
        for (x = cx - 3; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    for (y = 58; y <= 63; ++y)
        for (x = side > 0 ? 91 : 16; x <= (side > 0 ? 172 : 97); ++x)
            frame[y][x] = 220;
    vision_init(&ctx);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 1;
    if (side > 0 && ctx.result.corner_stem_yaw_deg > -12) return 2;
    if (side < 0 && ctx.result.corner_stem_yaw_deg < 12) return 3;
    return 0;
}

/* Y 型岔路从下往上：1) 经过底部对称分叉后，顶部人字汇合口绝不能误触发环岛，随后带右侧十字竖线的红圈直角正常锁角；
   2) 即使中途直接放入岔路支线使人字汇合口触发未确认转角的伪环岛态，遇到红圈断头直角也应立即撤销伪环岛并输出 -90°。 */
static int check_y_fork_merge_to_corner(int merge_side)
{
    int i, x, y;
    vision_init(&ctx);
    /* 1. 底部对称 Y 岔路 */
    memset(frame, 35, sizeof(frame));
    for (y = 72; y < 120; ++y)
        for (x = 91; x <= 97; ++x) frame[y][x] = 220;
    for (y = 32; y < 72; ++y)
    {
        int off = 8 + (72 - y);
        for (x = 94 - off - 3; x <= 94 - off + 3; ++x)
            if (x >= 1 && x < 187) frame[y][x] = 220;
        for (x = 94 + off - 3; x <= 94 + off + 3; ++x)
            if (x >= 1 && x < 187) frame[y][x] = 220;
    }
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.feature != VISION_FORK || !ctx.fork_merge_frames || ctx.fork_active) return 1;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.feature != VISION_FORK || !ctx.fork_active || ctx.fork_merge_frames < 100) return 1;

    /* 沿支线行驶 20 帧后到达顶部人字汇合口（另一支线从侧方收敛汇入） */
    make_straight();
    for (i = 0; i < 20; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    for (y = 60; y <= 78; ++y)
    {
        int cx = 94 + merge_side * (18 + (y - 60));
        for (x = cx - 3; x <= cx + 3; ++x) frame[y][x] = 220;
    }
    for (i = 0; i < 4; ++i)
        vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_IDLE) return 2;

    /* 汇合后约 25 cm 遇到红圈右转 90° 直角（右侧 x=162 处带十字贯穿竖线） */
    make_corner(1);
    for (y = 18; y < 118; ++y)
        for (x = 160; x <= 165; ++x) frame[y][x] = 220;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != -90) return 3;

    /* 2. 中途手放进岔路支线（未经过底部分叉），人字汇合误入未确认转角的伪环岛态，遇红圈断头直角须立即恢复 */
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_CIRCLE;
    ctx.ring_entry_side = (int8_t)merge_side;
    ctx.ring_confirmed_turn = 0;
    make_corner(1);
    for (y = 18; y < 118; ++y)
        for (x = 160; x <= 165; ++x) frame[y][x] = 220;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_IDLE ||
        ctx.result.corner_angle_deg != -90) return 4;
    return 0;
}

/* 离开口袋弯绿圈直角（IDLE 态 + 对侧约 43 px 并列竖颈干扰）：
   1) 车身从 ↘ 斜颈拐入时尚带 ~22° 左偏航，使右转 90° 横臂向右下倾斜（y=64..86，单行宽仅 22 px < 44 px 且与主干分叉）；
   2) 车身回正过头带 ~18° 右偏航，使右转 90° 横臂向右上倾斜（斜率 ~2.9 px/行），均须由二维点积正交判据识别为真直角。 */
static int check_green_circle_yawed_pocket_exit(int side)
{
    int x, y;
    /* 1. 横臂向右下/左下倾斜（单行切片仅 22 px < 44 px，落在顶点下方） */
    memset(frame, 35, sizeof(frame));
    for (y = 64; y <= 116; ++y)
    {
        int cx = 96 - side * ((y - 64) * 2 / 5);
        for (x = cx - 4; x <= cx + 4; ++x) frame[y][x] = 220;
    }
    for (y = 64; y <= 86; ++y)
    {
        int start = side > 0 ? (96 + (y - 64) * 5 / 2) : (75 - (y - 64) * 5 / 2);
        for (x = start; x < start + 22; ++x)
            if (x >= 1 && x < 187) frame[y][x] = 220;
    }
    for (y = 58; y <= 104; ++y)
    {
        int opp = 96 - side * (44 + (104 - y) / 4);
        for (x = opp - 3; x <= opp + 3; ++x)
            if (x >= 1 && x < 187) frame[y][x] = 220;
    }
    vision_init(&ctx);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_IDLE ||
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 1;
    if (side > 0 && ctx.result.corner_stem_yaw_deg > -14) return 2;
    if (side < 0 && ctx.result.corner_stem_yaw_deg < 14) return 3;

    /* 1b. 若此前在口袋弯双竖颈/斜屋顶处误入伪环岛 CIRCLE 态并绕过屋顶 180°（ring_confirmed_turn=1），
       遇到反侧断头绿圈直角时也必须立即脱困解锁 ±90°。 */
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_CIRCLE;
    ctx.ring_entry_side = (int8_t)-side;
    ctx.ring_confirmed_turn = 1;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.ring_phase != VISION_RING_IDLE ||
        ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 5;

    /* 2. 横臂向右上/左上倾斜（主干反向倾斜，二者地面夹角仍为 90° 正交，不能被误滤为屋顶钝角） */
    memset(frame, 35, sizeof(frame));
    for (y = 68; y <= 116; ++y)
    {
        int cx = 94 + side * ((y - 68) / 3);
        for (x = cx - 4; x <= cx + 4; ++x) frame[y][x] = 220;
    }
    for (y = 54; y <= 67; ++y)
    {
        int shift = (67 - y) * 14 / 5;
        int start = side > 0 ? (90 + shift) : (52 - shift);
        for (x = start; x < start + 46; ++x)
            if (x >= 1 && x < 187) frame[y][x] = 220;
    }
    vision_init(&ctx);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.corner_angle_deg != (side > 0 ? -90 : 90)) return 4;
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
    int p = check_hexagon_merged_entry(-1) || check_hexagon_merged_entry(1);
    int q = check_big_hexagon_rtl_exit_corner();
    int s = check_mushroom_pocket_eave(-1) || check_mushroom_pocket_eave(1);
    int t = check_idle_neighbor_dead_end_corner(-1) || check_idle_neighbor_dead_end_corner(1);
    int u = check_oblique_stem_yaw(-1) || check_oblique_stem_yaw(1);
    int v = check_y_fork_merge_to_corner(-1) || check_y_fork_merge_to_corner(1);
    int w = check_green_circle_yawed_pocket_exit(-1) || check_green_circle_yawed_pocket_exit(1);
    if (a || b || c || d || e || f || g || h || m || n || p || q || s || t || u || v || w)
    {
        printf("ring/corner failed: %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n",
               a, b, c, d, e, f, g, h, m, n, p, q, s, t, u, v, w);
        return 1;
    }
    puts("ring cooldown corner detection: OK");
    return 0;
}
