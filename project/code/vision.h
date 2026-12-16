#ifndef FLYCAR_VISION_H
#define FLYCAR_VISION_H

#include <stdint.h>

/* 当前透视矩阵和经验阈值针对 188×120；vision_process 仅接受此尺寸。 */
#define VISION_MAX_W 188
#define VISION_MAX_H 120
#define VISION_MASK_STRIDE ((VISION_MAX_W + 7) / 8)
#define VISION_MAX_FORK_ROUTE 16

/* 图纸颜色不等于实物颜色：按摄像头实际画面选择亮线或暗线。 */
typedef enum
{
    VISION_LINE_BRIGHT = 0,
    VISION_LINE_DARK
} vision_line_polarity_t;

/* 路况分类：丢线、直道、普通弯道、直角、十字、岔路及环岛进出。 */
typedef enum
{
    VISION_LOST = 0,
    VISION_STRAIGHT,
    VISION_BEND,
    VISION_TURN_LEFT,
    VISION_TURN_RIGHT,
    VISION_CROSS,
    VISION_FORK,
    VISION_RING_LEFT,
    VISION_RING_RIGHT,
    VISION_RING_EXIT
} vision_feature_t;

typedef enum
{
    VISION_RING_IDLE = 0,
    VISION_RING_ENTER,
    VISION_RING_CIRCLE,
    VISION_RING_EXIT_READY,
    VISION_RING_COOLDOWN,
    VISION_RING_ABORT
} vision_ring_phase_t;

/* 单帧输出：逐行白线位置、转向目标与识别可信度。 */
typedef struct
{
    uint8_t mask[VISION_MAX_H][VISION_MASK_STRIDE];
    int16_t left[VISION_MAX_H];
    int16_t right[VISION_MAX_H];
    int16_t center[VISION_MAX_H];
    uint8_t valid[VISION_MAX_H];
    int16_t error;             /* 目标点相对图像中心的像素偏差；正值表示线在右侧 */
    int16_t heading;           /* 远处中心减近处中心，单位为像素 */
    int16_t curvature;         /* 远 - 2×中 + 近；仅为图像内的弯曲趋势 */
    int16_t preview_x;         /* 本帧选出的目标横坐标 */
    uint8_t preview_percent;   /* 普通弯可自适应增加前瞻，范围 15～90；岔路/出口记为 100 */
    uint8_t threshold;
    uint8_t confidence;        /* 下方 3/4 视野的有效扫描行占比，范围 0～100 */
    uint8_t valid_rows;
    uint8_t sparse_corner;     /* 近处白线入车底，仅远处单侧横臂支持短时直角续转 */
    uint8_t far_rows;          /* 远区有效行数；短视野时用于降低视觉速度目标 */
    uint8_t bend_strength;     /* 相邻近/中/远区最大横移，像素量，不是物理曲率 */
    uint8_t switchback;        /* 中段与远段明显反向：先跟当前弯，并预告下一弯减速 */
    uint8_t turn_transition;   /* 已解除旧直角或确认反向新目标，避免旧误差继续拖住 */
    uint8_t corner_preconfirmed;/* 出环交接时视觉已连续两帧确认同向直角，驱动层无需再等第3帧 */
    int8_t corner_angle_deg;   /* 本帧确认的直角，+90 左转、-90 右转、0 无 */
    int8_t corner_stem_yaw_deg;/* 入弯主干线相对车头的偏航补偿角（左正右负，度），消除斜向入弯欠转 */
    uint8_t corner_row;        /* 处理后图像中的横臂行号；透视开启时为透视图坐标 */
    int16_t corner_entry_error;/* 处理后图像中的入口偏差，向右为正，单位像素 */
    vision_feature_t feature;
} vision_result_t;

/* 跨帧状态：保留上次线位、岔路次数和短时环岛提示。 */
typedef struct
{
    vision_result_t result;
    int16_t last_center;
    int16_t last_error;
    uint8_t recent_track_frames; /* 近几帧确实追到主线，限制稀疏直角的误触发 */
    int8_t corner_side;        /* 已确认的直角方向：-1 左，+1 右 */
    int16_t corner_origin_x;   /* 直角入口主线位置，用于判断是否已转上新线 */
    int16_t corner_target_x;   /* 上帧的直角目标，避免横臂长度变化导致目标跳变 */
    uint8_t corner_hold_frames;/* 横臂短暂消失时保留转向的剩余帧数 */
    uint8_t fork_passes;       /* 完整通过岔路的次数，用奇偶决定下次选左/右 */
    int8_t fork_first_side;    /* 未预置路线时，记住第一次实际选择的岔路方向 */
    uint8_t fork_active;
    uint8_t fork_candidate_frames; /* 连续岔路候选确认计数 */
    uint8_t fork_clear_frames;
    uint8_t fork_merge_frames; /* 进入 Y 岔路后的汇合保护期：抑制顶部人字汇合口被误判为环岛入口 */
    uint8_t ring_confirmed_turn;/* 编码器确认车身已向环岛侧转入足够角度，区分真环岛与岔路汇合误触发 */
    int8_t ring_side;          /* -1 左侧支线，+1 右侧支线，0 无环岛提示 */
    int8_t last_ring_hint;     /* 当前帧直接看到的侧支线，便于排查环岛入口漏检 */
    uint8_t preview_setting;   /* 用户设定的前瞻比例，限制在 15～90 */
    vision_line_polarity_t line_polarity;
    int8_t fork_route[VISION_MAX_FORK_ROUTE]; /* -1 左，+1 右；按通过岔路的次数索引 */
    uint8_t fork_route_len;     /* 为 0 时首圈自主选线，第二次走相反分支 */
    uint8_t rotate_180;        /* 摄像头倒装时将原始帧旋转 180° 后再识别 */
    uint8_t lap_count;         /* 岔路通过次数的镜像，不是独立起终点计圈 */
    vision_ring_phase_t ring_phase;
    uint8_t ring_hint_frames;
    uint8_t ring_entry_gap_frames; /* 入口提示短暂遮挡时保留一次机会 */
    uint8_t ring_clear_frames;
    uint8_t ring_corner_count;
    uint8_t ring_bend_active;
    uint8_t ring_straight_frames;
    uint8_t ring_cooldown_frames;
    uint16_t ring_frames;
    int8_t ring_entry_side;
    uint8_t ring_exit_seen;
    uint8_t ring_exit_confirmed; /* 已选中的远区线确实朝出口侧延伸，才允许结束出环 */
    int8_t ring_exit_corner_side; /* 出口后的直角候选方向；跨帧必须一致 */
    uint8_t ring_exit_corner_frames; /* 连续确认独立直角的帧数 */
    uint8_t ring_exit_straight_frames; /* 见到出口后连续无分支单线帧数，防止近接直角截断远区卡死 */
    uint8_t ring_escape_frames; /* 环内连续长直道帧数，误入类似环岛的圈后自动脱困 */
    uint8_t ring_lap_turned;   /* 编码器累计环内转角已满大半圈，开放并偏置出口选线 */
    uint8_t ring_entry_revisited; /* 绕行后再次见到入口支线，允许寻找对侧出口 */
    uint8_t ring_branch_active;   /* 同一连接点连续出现在多帧时只计一次 */
    uint32_t distance_counts;  /* 前进路程累计：左轮反向、右轮正向的有符号平均 */
    uint32_t ring_entry_counts;
    uint32_t ring_perimeter_counts; /* 六边形一圈计数；0 时按转角数判断 */
    int32_t odom_last_left;
    int32_t odom_last_right;
    uint8_t odom_valid;
} vision_context_t;

/* 每次上电或从起点重新出发时初始化一次；其中包含跨帧跟踪状态。 */
void vision_init(vision_context_t *ctx);
/* 调整前瞻比例。数值越大，目标点越偏向图像远处。 */
void vision_set_preview(vision_context_t *ctx, uint8_t percent);
/* 默认亮线；暗线赛道需在初始化后设为 VISION_LINE_DARK。 */
void vision_set_line_polarity(vision_context_t *ctx, vision_line_polarity_t polarity);
void vision_set_rotate_180(vision_context_t *ctx, uint8_t enabled);
/* 六边形一圈的编码器计数，需按实车测量；0 时用转角数退化判断。 */
void vision_set_ring_perimeter(vision_context_t *ctx, uint32_t counts);
void vision_update_odometry(vision_context_t *ctx, int32_t left, int32_t right);
/* 预置最多 16 次岔路选择；每项 -1 为左、+1 为右，传 NULL 或 count=0 可清除。 */
void vision_set_fork_route(vision_context_t *ctx, const int8_t *sides, uint8_t count);
/* 输入一帧 8 位灰度图；stride 是相邻两行起点间的字节数。 */
void vision_process(vision_context_t *ctx, const uint8_t *gray,
                    uint16_t width, uint16_t height, uint16_t stride);
/* 读取二值化结果：1 为白线像素，0 为背景。 */
uint8_t vision_binary_get(const vision_result_t *result, uint16_t x, uint16_t y);
/* 对已经完成摄像头方向校正的二值图做逆向透视映射。
   matrix 将输出坐标映射到输入坐标；out 必须是独立的位图缓冲区。
   越界位置置背景。返回 1 表示处理成功，0 表示参数无效。 */
uint8_t vision_perspective_binary(const vision_result_t *result,
    uint16_t width, uint16_t height, const float matrix[3][3],
    uint8_t out[VISION_MAX_H][VISION_MASK_STRIDE]);
/* 将识别结果转成英文短名称，便于调试输出。 */
const char *vision_feature_name(vision_feature_t feature);
#endif
