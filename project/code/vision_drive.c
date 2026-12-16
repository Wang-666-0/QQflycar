#include "vision_drive.h"
#include "zf_common_headfile.h"
#include "car_encoder.h"
#include "car_motor.h"
#include "control.h"
#include "vision.h"
#include <math.h>

// 全程统一 0.70 m/s 满速巡航，取消多档降速与逐帧慢爬坡
#define FLYCAR_CRUISE_SPEED_MPS         0.70f                                                   // 满速巡航速度
#define FLYCAR_BASE_SPEED_MPS           FLYCAR_CRUISE_SPEED_MPS                                 // 直道基础速度
#define FLYCAR_TURN_SPEED_MPS           FLYCAR_CRUISE_SPEED_MPS                                 // 直角转弯速度
#define FLYCAR_BEND_SPEED_MPS           FLYCAR_CRUISE_SPEED_MPS                                 // 过弯速度
#define FLYCAR_RING_SPEED_MPS           FLYCAR_CRUISE_SPEED_MPS                                 // 环岛过弯速度
#define FLYCAR_TIGHT_SPEED_MPS          FLYCAR_CRUISE_SPEED_MPS                                 // 过紧弯速度
#define FLYCAR_SHORT_VIEW_MPS           FLYCAR_CRUISE_SPEED_MPS                                 // 近处短视野巡航速度

/* 像素偏差向右为正，编码器航向向左为正。
   直道小偏差柔和防画龙，弯道大偏差渐进放大提高 0.70 m/s 切弯响应。 */
#define FLYCAR_STEER_DEG_PER_PX         0.235f                                                  // 0.70 m/s 差速转向增益，单位：度/像素
#define FLYCAR_STEER_SMALL_DEG_PER_PX   0.215f                                                  // 0.70 m/s 小偏差柔和增益，单位：度/像素
#define FLYCAR_STEER_EXTRA_DEG_PER_PX   0.100f                                                  // 0.70 m/s 大偏差渐进增益，单位：度/像素
#define FLYCAR_STEER_BOOST_START_PX     10.0f                                                   // 0.70 m/s 差速转向渐进增益起始点，单位：像素
#define FLYCAR_STEER_BOOST_SPAN_PX      40.0f                                                   // 0.70 m/s 差速转向渐进增益跨度，单位：像素
#define FLYCAR_STEER_DEADBAND_PX        2                                                       // 0.70 m/s 差速转向死区，单位：像素
#define FLYCAR_TRACK_M                  0.1634f                                                 // 车轮间距，单位：米

/* 0.70 m/s 全速圆弧过直角：提前至 68 行入弯，内轮最低 0.0 m/s 免换向顿挫。 */
#define FLYCAR_CORNER_ENTRY_ROW         (17 * MT9V03X_H / 30)                                   // 直角入弯行号，单位：像素行
#define FLYCAR_CORNER_CONFIRM_FRAMES    2                                                       // 直角确认帧数，单位：帧
#define FLYCAR_CORNER_RECENTER_FRAMES   4                                                       // 直角出弯后视觉重心回正帧数，单位：帧
#define FLYCAR_NEXT_CORNER_ROW_MARGIN    8                                                      // 直角入弯行号与下一个角点行号的最小间隔，单位：像素行
#define FLYCAR_CORNER_FORWARD_MPS       FLYCAR_CRUISE_SPEED_MPS                                 // 直角入弯前的前进速度，单位：米/秒
#define FLYCAR_CORNER_MIN_WHEEL_MPS     0.0f                                                    // 直角入弯时的内轮最小速度，单位：米/秒
#define FLYCAR_CORNER_EXIT_DEG          16.0f                                                   // 直角出弯时的航向差阈值，单位：度（收紧以确保 90° 实打实转到位）
#define FLYCAR_CORNER_OBTUSE_EXIT_DEG   48.0f                                                   // 已转过至少 42° 且正对居中长直线时，允许 120°/135° 折线提前回接
#define FLYCAR_CORNER_REVERSE_EXIT_DEG  26.0f                                                   // 远处出现反向新直角时须至少转过 64° 才允许解锁，防止 Z 弯半途早退
#define FLYCAR_CORNER_NEAR_REV_EXIT_DEG 42.0f                                                   // 反向新直角已抵近入弯行（<=15 cm）时允许提前解锁交接
#define FLYCAR_CORNER_ALIGN_DEG          8.0f                                                   // 直角入弯后，连续两帧确认同向角点时的航向差阈值，单位：度
#define FLYCAR_CORNER_EXIT_ERROR_PX     22                                                      // 直角出弯时的像素偏差阈值，单位：像素
#define FLYCAR_CORNER_REVERSE_ERROR_PX  56                                                      // 反向/同向近距新直角交接时的入口像素偏差容差，单位：像素
#define FLYCAR_CORNER_OBTUSE_ERROR_PX   12                                                      // 120°/135° 折线过弯提前交回视觉时的像素偏差阈值，单位：像素
#define FLYCAR_CORNER_OBTUSE_HEADING_PX 10                                                      // 120°/135° 折线过弯提前交回视觉时的航向像素偏差阈值，单位：像素
#define FLYCAR_CORNER_TRAVEL_COUNTS     34000u                                                  // 约 0.40 m，覆盖 0.70 m/s 切线圆弧过弯及出弯找线

#define FLYCAR_MIN_CONFIDENCE           15                                                      // 视觉有效扫描行占比阈值，低于此值认为赛道丢失
#define FLYCAR_PREVIEW_PERCENT          60                                                      // 视觉前瞻比例，限制在 15～90
#define FLYCAR_CAMERA_ROTATE_180        1                                                       // 摄像头旋转 180°，实车需根据安装方向设置
#define FLYCAR_LINE_POLARITY            VISION_LINE_BRIGHT                                      // 视觉识别主线为亮色，实车需根据赛道颜色设置
#define FLYCAR_RING_PERIMETER_COUNTS    0u                                                      // 不绑定单一周长；结合编码器累计转角与图像事件判断
#define FLYCAR_RING_LAP_TURN_DEG        245.0f                                                  // 大小六边形环岛通用：环内累计转向满 245° 即开放出口选线

typedef enum
{
    CORNER_FOLLOW,
    CORNER_APPROACH,
    CORNER_TURNING,
    CORNER_REACQUIRE
} corner_phase_t;

static vision_context_t vision;
static uint8 motor_enabled;
static corner_phase_t corner_phase;
static int8_t corner_target_deg;
static uint8 corner_frames;
static uint8 corner_row;
static uint8 corner_recenter_frames;
static int16_t corner_entry_error;
static int8_t corner_stem_yaw_deg;
static float corner_heading_deg;
static uint32 corner_start_counts;
static float ring_entry_heading_deg;
static uint8 ring_heading_latched;

/*
    视觉转角状态机：
    1. CORNER_FOLLOW：未见角点，按航向控制前进；
    2. CORNER_APPROACH：见角点，按航向控制前进；
    3. CORNER_TURNING：已锁定角点，按编码器航向控制转弯；
    4. CORNER_REACQUIRE：已转过角点，按航向控制前进，等待视觉收回控制权。
*/
static void clear_corner(void)
{
    corner_phase = CORNER_FOLLOW;
    corner_target_deg = 0;
    corner_frames = 0;
    corner_row = 0;
    corner_stem_yaw_deg = 0;
}

/**
 * 重置视觉系统
 * @param void
 * @return void
 */
static void reset_vision(void)
{
    vision_init(&vision);
    vision_set_line_polarity(&vision, FLYCAR_LINE_POLARITY);
    vision_set_rotate_180(&vision, FLYCAR_CAMERA_ROTATE_180);
    vision_set_preview(&vision, FLYCAR_PREVIEW_PERCENT);
    vision_set_ring_perimeter(&vision, FLYCAR_RING_PERIMETER_COUNTS);
    clear_corner();
    corner_recenter_frames = 0;
    ring_entry_heading_deg = 0.0f;
    ring_heading_latched = 0;
}

/* 利用双轮编码器累计航向角识别环岛绕圈进度：无论小环岛还是大环岛，绕行一圈转角均为 ~330°。 */
static void update_ring_heading_progress(float heading_deg)
{
    if (vision.ring_phase == VISION_RING_IDLE ||
        vision.ring_phase == VISION_RING_COOLDOWN ||
        vision.ring_phase == VISION_RING_ABORT)
    {
        if (vision.ring_phase != VISION_RING_IDLE || !vision.ring_hint_frames)
        {
            ring_entry_heading_deg = heading_deg;
            ring_heading_latched = 1;
        }
        vision.ring_lap_turned = 0;
        vision.ring_confirmed_turn = 0;
        return;
    }
    if (!ring_heading_latched)
    {
        ring_entry_heading_deg = heading_deg;
        ring_heading_latched = 1;
    }
    if (vision.ring_entry_side != 0)
    {
        float turned_deg = -(float)vision.ring_entry_side *
                           (heading_deg - ring_entry_heading_deg);
        /* Y 岔路顶部人字汇合口处，另一支线从侧方汇入虽形似环岛入口，但车身实际朝远离该支线的方向拐回主干
           （turned_deg <= -12°），立即撤销误触发的环岛状态，避免屏蔽 25 cm 后的红圈直角弯。 */
        if ((vision.ring_phase == VISION_RING_ENTER ||
             vision.ring_phase == VISION_RING_CIRCLE) &&
            !vision.ring_confirmed_turn && turned_deg <= -12.0f)
        {
            vision.ring_phase = VISION_RING_IDLE;
            vision.ring_side = 0;
            vision.ring_hint_frames = 0;
            vision.ring_entry_gap_frames = 0;
            vision.ring_entry_side = 0;
            vision.ring_clear_frames = 0;
            return;
        }
        if (turned_deg >= 48.0f)
        {
            vision.ring_confirmed_turn = 1;
        }
        if (turned_deg >= FLYCAR_RING_LAP_TURN_DEG)
        {
            vision.ring_lap_turned = 1;
            if (vision.ring_phase == VISION_RING_ENTER ||
                vision.ring_phase == VISION_RING_CIRCLE)
            {
                vision.ring_phase = VISION_RING_EXIT_READY;
                vision.ring_clear_frames = 0;
            }
        }
    }
}

/**
 * 检查赛道是否可见
 * @param r 视觉结果指针
 * @return uint8 1表示可见，0表示不可见
 */
static uint8 track_visible(const vision_result_t *r)
{
    return r->feature != VISION_LOST && !r->sparse_corner &&
           r->confidence >= FLYCAR_MIN_CONFIDENCE;
}

/**
 * 获取转角方向
 * @param r 视觉结果指针
 * @return int8_t 90表示左转，-90表示右转，0表示无转角
 */
static int8_t corner_direction(const vision_result_t *r)
{
    return r->feature == VISION_TURN_LEFT ? 90 :
           r->feature == VISION_TURN_RIGHT ? -90 : 0;
}

/**
 * 根据误差计算转向角度
 * @param error_px 误差像素值
 * @return float 转向角度
 */
/* 小误差柔和稳住 0.70 m/s 直道，大误差渐进增强转向力矩以不减速平滑切入弯道/环岛。 */
static float steer_angle_from_error(int16_t error_px)
{
    float abs_px = fabsf((float)error_px);
    float boost = (abs_px - FLYCAR_STEER_BOOST_START_PX) / FLYCAR_STEER_BOOST_SPAN_PX;
    boost = fminf(fmaxf(boost, 0.0f), 1.0f);
    return (float)error_px *
           (FLYCAR_STEER_SMALL_DEG_PER_PX + FLYCAR_STEER_EXTRA_DEG_PER_PX * boost);
}

/**
 * 跟随已锁定的转角
 * @param r 视觉结果指针
 * @param heading_deg 当前航向
 * @return uint8 1表示继续跟随，0表示停止跟随
 */
/* 已锁定的转角由编码器航向控制，到出弯区域后才允许视觉收回控制权。 */
static uint8 follow_locked_corner(const vision_result_t *r, float heading_deg)
{
    float remaining_deg = fabsf(corner_heading_deg - heading_deg);
    int8_t direction = corner_direction(r);
    uint8 next_corner = r->corner_angle_deg == -corner_target_deg;
    int16_t error_px = next_corner ? r->corner_entry_error : r->error;
    uint8 reverse_ready = next_corner &&
                          abs(error_px) <= FLYCAR_CORNER_REVERSE_ERROR_PX &&
                          (remaining_deg <= FLYCAR_CORNER_REVERSE_EXIT_DEG ||
                           (r->corner_row >= FLYCAR_CORNER_ENTRY_ROW &&
                            remaining_deg <= FLYCAR_CORNER_NEAR_REV_EXIT_DEG) ||
                           (r->corner_row >= FLYCAR_CORNER_ENTRY_ROW + 8 &&
                            remaining_deg <= 60.0f));
    uint8 standard_exit = track_visible(r) &&
                          ((!direction && remaining_deg <= FLYCAR_CORNER_EXIT_DEG &&
                            abs(error_px) <= FLYCAR_CORNER_EXIT_ERROR_PX) ||
                           reverse_ready);
    /* 旧弯已基本转到位（或已实际驶过旧弯圆弧行程），新同向角点出现时及时交接给下一同向直角（如起点窄 U 弯）。 */
    uint8 same_side_next = remaining_deg <= FLYCAR_CORNER_EXIT_DEG &&
                           track_visible(r) && r->confidence >= 40 &&
                           direction == corner_target_deg &&
                           r->corner_angle_deg == corner_target_deg &&
                           (r->corner_row + FLYCAR_NEXT_CORNER_ROW_MARGIN < corner_row ||
                            vision.distance_counts - corner_start_counts >= FLYCAR_CORNER_TRAVEL_COUNTS / 3u) &&
                           abs(r->corner_entry_error) <= FLYCAR_CORNER_REVERSE_ERROR_PX;
    uint8 obtuse_exit = remaining_deg <= FLYCAR_CORNER_OBTUSE_EXIT_DEG && track_visible(r) &&
                        !direction && r->confidence >= 70 && r->far_rows >= 10 &&
                        abs(r->error) <= FLYCAR_CORNER_OBTUSE_ERROR_PX &&
                        abs(r->heading) <= FLYCAR_CORNER_OBTUSE_HEADING_PX;

    /* 连续直角可以看到反向新弯，用新弯入口线确认已经接回赛道；
       120°/135° 折线若误触发 90° 锁存，在转过 35° 且正对长直线后提前交回视觉。 */
    if (standard_exit || obtuse_exit || same_side_next)
    {
        if (++corner_frames >= FLYCAR_CORNER_CONFIRM_FRAMES)
        {
            clear_corner();
            corner_recenter_frames = FLYCAR_CORNER_RECENTER_FRAMES;
            return 0;
        }
    }
    else corner_frames = 0;

    if (remaining_deg <= FLYCAR_CORNER_ALIGN_DEG) corner_phase = CORNER_REACQUIRE;
    if (vision.distance_counts - corner_start_counts >= FLYCAR_CORNER_TRAVEL_COUNTS)
    {
        control_stop();
    }
    else
    {
        control_drive_heading(corner_heading_deg, FLYCAR_CORNER_FORWARD_MPS,
                              FLYCAR_CORNER_MIN_WHEEL_MPS, FLYCAR_TRACK_M);
    }
    return 1;
}

/**
 * 从视觉结果驱动车辆
 * @param r 视觉结果指针
 * @param heading_deg 当前航向
 * @return void
 */
static void drive_from_vision(const vision_result_t *r, float heading_deg)
{
    uint8 visible = track_visible(r);
    update_ring_heading_progress(heading_deg);
    /* 确认出环后的冷却只抑制再次入环，不能屏蔽紧接着的独立直角。 */
    uint8 standalone_corner = (vision.ring_phase == VISION_RING_IDLE ||
                               vision.ring_phase == VISION_RING_COOLDOWN) &&
                              !vision.last_ring_hint;
    uint8 fresh_corner = visible && standalone_corner && r->corner_angle_deg;
    int16_t error_px = r->error;

    if ((corner_phase == CORNER_TURNING || corner_phase == CORNER_REACQUIRE) &&
        follow_locked_corner(r, heading_deg)) return;

    if (fresh_corner)
    {
        if (corner_target_deg != r->corner_angle_deg)
        {
            corner_target_deg = r->corner_angle_deg;
            corner_frames = 0;
        }
        if (r->corner_preconfirmed)
        {
            corner_frames = FLYCAR_CORNER_CONFIRM_FRAMES;
        }
        else if (corner_frames < FLYCAR_CORNER_CONFIRM_FRAMES)
        {
            ++corner_frames;
        }
        corner_row = r->corner_row;
        corner_entry_error = r->corner_entry_error;
        corner_stem_yaw_deg = r->corner_stem_yaw_deg;
        corner_phase = CORNER_APPROACH;
    }
    else if (!((vision.ring_phase == VISION_RING_IDLE ||
                vision.ring_phase == VISION_RING_COOLDOWN) &&
               corner_phase == CORNER_APPROACH &&
               corner_frames >= FLYCAR_CORNER_CONFIRM_FRAMES &&
               corner_direction(r) == corner_target_deg && (visible || r->sparse_corner)))
    {
        clear_corner();
    }

    /* 识别到足够近的直角即刻按 0.70 m/s 切线圆弧锁航向过弯；叠加入弯主干偏航补偿消除斜向入弯欠转。 */
    if (corner_phase == CORNER_APPROACH && corner_frames >= FLYCAR_CORNER_CONFIRM_FRAMES &&
        ((fresh_corner && corner_row >= FLYCAR_CORNER_ENTRY_ROW) ||
         (r->sparse_corner && corner_row >= FLYCAR_CORNER_ENTRY_ROW - 8)))
    {
        float entry_trim_deg = -FLYCAR_STEER_DEG_PER_PX * (float)corner_entry_error;
        if (r->valid_rows > 0)
        {
            if (corner_target_deg > 0 && entry_trim_deg < -3.0f) entry_trim_deg = -3.0f;
            if (corner_target_deg < 0 && entry_trim_deg > 3.0f) entry_trim_deg = 3.0f;
        }
        corner_heading_deg = heading_deg + (float)corner_stem_yaw_deg +
                             (float)corner_target_deg + entry_trim_deg;
        corner_start_counts = vision.distance_counts;
        corner_frames = 0;
        corner_phase = CORNER_TURNING;
        corner_recenter_frames = 0;
        control_drive_heading(corner_heading_deg, FLYCAR_CORNER_FORWARD_MPS,
                              FLYCAR_CORNER_MIN_WHEEL_MPS, FLYCAR_TRACK_M);
        return;
    }

    if (!visible)
    {
        clear_corner();
        corner_recenter_frames = 0;
        control_stop();
        return;
    }

    if (corner_phase == CORNER_APPROACH)
    {
        error_px = corner_entry_error;
        /* 直角已逼近入弯线时，禁止准备帧因偏位朝转弯反方向打舵外抛。 */
        if (corner_row >= FLYCAR_CORNER_ENTRY_ROW - 10 &&
            (int)corner_target_deg * (int)error_px > 0)
        {
            error_px = 0;
        }
    }

    /* 出弯短暂使用近处可靠线位修正车身位置；仍可照常识别下一直角。
       行数据不足时沿用原有目标，不把空行当成白线。 */
    if (corner_recenter_frames && corner_phase == CORNER_FOLLOW)
    {
        int y, near_sum = 0, near_count = 0;
        for (y = VISION_MAX_H * 2 / 3; y < VISION_MAX_H; ++y)
        {
            if (r->valid[y]) { near_sum += r->center[y]; ++near_count; }
        }
        if (near_count >= 6 && r->confidence >= 50)
            error_px = (int16_t)((error_px + (near_sum / near_count - VISION_MAX_W / 2)) / 2);
        --corner_recenter_frames;
    }

    if (r->feature == VISION_STRAIGHT && abs(error_px) <= FLYCAR_STEER_DEADBAND_PX)
        error_px = 0;

    // 全程直接给定 0.70 m/s 满速，外环 10 ms 更新差速，内环 1 ms 闭环驱动 PWM。
    control_drive_heading(heading_deg - steer_angle_from_error(error_px),
                          FLYCAR_CRUISE_SPEED_MPS, 0.0f, FLYCAR_TRACK_M);
}

/**
 * 待发车时显示巡线使用的二值图。图像已在视觉处理中旋正，按竖屏宽度等比缩放。
 */
static void show_vision_preview(const vision_result_t *result)
{
    enum {
        PREVIEW_WIDTH = 128,
        PREVIEW_HEIGHT = (MT9V03X_H * PREVIEW_WIDTH + MT9V03X_W / 2) / MT9V03X_W,
        PREVIEW_TOP = (160 - PREVIEW_HEIGHT) / 2
    };
    uint8 row[PREVIEW_WIDTH];
    uint16 x, y;

    // 视觉位图按行补齐，逐行解包成 0/1，避免再分配整帧缓冲区。
    for (y = 0; y < PREVIEW_HEIGHT; ++y)
    {
        uint16 source_y = (y * MT9V03X_H + PREVIEW_HEIGHT / 2) / PREVIEW_HEIGHT;
        for (x = 0; x < PREVIEW_WIDTH; ++x)
        {
            uint16 source_x = (x * MT9V03X_W + PREVIEW_WIDTH / 2) / PREVIEW_WIDTH;
            row[x] = vision_binary_get(result, source_x, source_y);
        }
        tft180_show_gray_image(0, PREVIEW_TOP + y, row, PREVIEW_WIDTH, 1, PREVIEW_WIDTH, 1, 1);
    }
}

/**
 * 初始化视觉驱动
 * @param void
 * @return uint8 1表示初始化成功，0表示初始化失败
 */
uint8_t vision_drive_init(void)
{
    clock_init(SYSTEM_CLOCK_120M);
    car_motor_init();
    control_init();
    tft180_set_color(RGB565_WHITE, RGB565_BLACK);
    tft180_init();
    TFT180_BLK(0);  // 首帧绘制完成后再点亮背光
    debug_init();   // TFT 初始化会注册屏幕调试输出，恢复原有串口调试
    gpio_init(B14, GPI, GPIO_HIGH, GPI_PULL_UP);
    gpio_init(B12, GPI, GPIO_HIGH, GPI_PULL_UP);
    gpio_init(D8,  GPI, GPIO_HIGH, GPI_PULL_UP);
    if (mt9v03x_init()) return 0;
    car_encoder_init();
    reset_vision();
    motor_enabled = 0;
    pit_ms_init(TIM6_PIT, 1);
    return 1;
}

static uint8 read_key_code(void)
{
    return (gpio_get_level(B14) << 2) | (gpio_get_level(B12) << 1) | gpio_get_level(D8);
}

/**
 * 轮询视觉驱动
 * @param void
 * @return uint8 1表示有数据，0表示无数据
 */
uint8_t vision_drive_poll(void)
{
    uint8 key_code = read_key_code();
    float heading_deg;

    // KEY2 停车；KEY1 消抖确认发车。未发车时仍处理图像。
    if (motor_enabled && key_code == 0)
    {
        motor_enabled = 0;
        clear_corner();
        control_stop();
    }
    else if (!motor_enabled && key_code == 3)
    {
        system_delay_ms(20);
        if (read_key_code() == 3)
        {
            TFT180_BLK(0);
            reset_vision();
            motor_enabled = 1;
        }
    }

    if (!mt9v03x_finish_flag) return 0;
    mt9v03x_finish_flag = 0;
    vision_update_odometry(&vision, encoder_get_count(TIM2_ENCOEDER),
                           encoder_get_count(TIM4_ENCOEDER));
    control_turn_read(&heading_deg);
    update_ring_heading_progress(heading_deg);
    /* 出弯区域重新从当前图像找线，清除入弯横臂的历史保持。 */
    if (corner_phase == CORNER_REACQUIRE ||
        (corner_phase == CORNER_TURNING &&
         fabsf(corner_heading_deg - heading_deg) <= FLYCAR_CORNER_OBTUSE_EXIT_DEG))
    {
        vision.corner_side = 0;
        vision.corner_hold_frames = 0;
        vision.recent_track_frames = 0;
    }
    vision_process(&vision, &mt9v03x_image[0][0], MT9V03X_W, MT9V03X_H, MT9V03X_W);
    if (motor_enabled) drive_from_vision(&vision.result, heading_deg);
    else
    {
        show_vision_preview(&vision.result);
        TFT180_BLK(1);
    }
    return 1;
}
