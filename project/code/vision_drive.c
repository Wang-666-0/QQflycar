#include "vision_drive.h"
#include "zf_common_headfile.h"
#include "car_encoder.h"
#include "car_motor.h"
#include "control.h"
#include "vision.h"
#include <math.h>

// 基础速度和路况限速，单位 m/s（0.70 m/s 巡航档位，按曲率/视野/元素分级控速保完赛）
#define FLYCAR_BASE_SPEED_MPS       0.70f
#define FLYCAR_TURN_SPEED_MPS       0.42f
#define FLYCAR_BEND_SPEED_MPS       0.52f
#define FLYCAR_RING_SPEED_MPS       0.46f
#define FLYCAR_TIGHT_SPEED_MPS      0.36f
#define FLYCAR_SHORT_VIEW_MPS       0.32f
#define FLYCAR_BASE_RISE_MPS        0.022f   // 每个视觉帧允许的提速量
#define FLYCAR_STRAIGHT_FRAMES      3
#define FLYCAR_LARGE_ERROR_PX      24

/* 像素偏差向右为正，编码器航向向左为正。系数和轮距沿用串级 PID 分支。 */
#define FLYCAR_STEER_DEG_PER_PX       0.235f
#define FLYCAR_STEER_DEADBAND_PX      2
#define FLYCAR_TRACK_M                0.1634f

/* 以视觉处理后的图像为准；开启透视后须按标定后的画面重调行号。 */
#define FLYCAR_CORNER_SLOW_ROW          (3 * MT9V03X_H / 8)
#define FLYCAR_CORNER_ENTRY_ROW         (2 * MT9V03X_H / 3)
#define FLYCAR_CORNER_CONFIRM_FRAMES    2
#define FLYCAR_CORNER_FORWARD_MPS       0.28f
#define FLYCAR_CORNER_MIN_WHEEL_MPS    -0.14f
#define FLYCAR_CORNER_EXIT_DEG          20.0f
#define FLYCAR_CORNER_OBTUSE_EXIT_DEG   55.0f  // 已转过至少 35° 且正对长直线时，允许 120°/135° 折线提前回接
#define FLYCAR_CORNER_ALIGN_DEG          6.0f
#define FLYCAR_CORNER_EXIT_ERROR_PX     24
#define FLYCAR_CORNER_OBTUSE_ERROR_PX   12
#define FLYCAR_CORNER_OBTUSE_HEADING_PX 10
#define FLYCAR_CORNER_TRAVEL_COUNTS     26000u // 约 0.31 m，覆盖高速入弯圆弧及出弯找线

#define FLYCAR_MIN_CONFIDENCE        15
#define FLYCAR_PREVIEW_PERCENT       55
#define FLYCAR_CAMERA_ROTATE_180      1
#define FLYCAR_LINE_POLARITY          VISION_LINE_BRIGHT
#define FLYCAR_RING_PERIMETER_COUNTS  151000u // 六边形约 1.8 m，实车测一圈后修正

typedef enum
{
    CORNER_FOLLOW,
    CORNER_APPROACH,
    CORNER_TURNING,
    CORNER_REACQUIRE
} corner_phase_t;

static vision_context_t vision;
static uint8 motor_enabled;
static float last_base_speed;
static uint8 stable_straight_frames;
static corner_phase_t corner_phase;
static int8_t corner_target_deg;
static uint8 corner_frames;
static uint8 corner_row;
static int16_t corner_entry_error;
static float corner_heading_deg;
static uint32 corner_start_counts;

static void clear_corner(void)
{
    corner_phase = CORNER_FOLLOW;
    corner_target_deg = 0;
    corner_frames = 0;
    corner_row = 0;
}

static void reset_vision(void)
{
    vision_init(&vision);
    vision_set_line_polarity(&vision, FLYCAR_LINE_POLARITY);
    vision_set_rotate_180(&vision, FLYCAR_CAMERA_ROTATE_180);
    vision_set_preview(&vision, FLYCAR_PREVIEW_PERCENT);
    vision_set_ring_perimeter(&vision, FLYCAR_RING_PERIMETER_COUNTS);
    clear_corner();
    stable_straight_frames = 0;
    last_base_speed = 0.0f;
}

static uint8 track_visible(const vision_result_t *r)
{
    return r->feature != VISION_LOST && !r->sparse_corner &&
           r->confidence >= FLYCAR_MIN_CONFIDENCE;
}

static int8_t corner_direction(const vision_result_t *r)
{
    return r->feature == VISION_TURN_LEFT ? 90 :
           r->feature == VISION_TURN_RIGHT ? -90 : 0;
}

static float vision_base_speed(const vision_result_t *r)
{
    float base = FLYCAR_BASE_SPEED_MPS;

    if (vision.last_ring_hint || vision.ring_phase == VISION_RING_CIRCLE ||
        vision.ring_phase == VISION_RING_EXIT_READY ||
        r->feature == VISION_RING_LEFT || r->feature == VISION_RING_RIGHT ||
        r->feature == VISION_RING_EXIT)
    {
        base = FLYCAR_RING_SPEED_MPS;
    }
    else if (corner_direction(r))
    {
        base = FLYCAR_TURN_SPEED_MPS;
    }
    else if (r->feature == VISION_BEND || r->feature == VISION_CROSS ||
             r->feature == VISION_FORK)
    {
        base = FLYCAR_BEND_SPEED_MPS;
    }

    /* 连续反向弯、明显横移和短视野先降速。直线连续稳定后才恢复巡航。 */
    if (r->switchback || r->bend_strength >= 18 || abs(r->error) >= FLYCAR_LARGE_ERROR_PX)
        base = fminf(base, FLYCAR_TIGHT_SPEED_MPS);
    if (r->far_rows < 6 || r->confidence < 50)
        base = fminf(base, FLYCAR_SHORT_VIEW_MPS);
    if (r->feature == VISION_STRAIGHT && r->confidence >= 70 &&
        r->far_rows >= 6 && r->bend_strength <= 4 && abs(r->error) <= 5 &&
        !vision.last_ring_hint && vision.ring_phase == VISION_RING_IDLE)
    {
        if (stable_straight_frames < FLYCAR_STRAIGHT_FRAMES) ++stable_straight_frames;
    }
    else stable_straight_frames = 0;
    if (stable_straight_frames < FLYCAR_STRAIGHT_FRAMES)
        base = fminf(base, FLYCAR_BEND_SPEED_MPS);
    return base;
}

/* 已锁定的转角由编码器航向控制，到出弯区域后才允许视觉收回控制权。 */
static uint8 follow_locked_corner(const vision_result_t *r, float heading_deg)
{
    float remaining_deg = fabsf(corner_heading_deg - heading_deg);
    int8_t direction = corner_direction(r);
    uint8 next_corner = r->corner_angle_deg == -corner_target_deg;
    int16_t error_px = next_corner ? r->corner_entry_error : r->error;
    uint8 standard_exit = remaining_deg <= FLYCAR_CORNER_EXIT_DEG && track_visible(r) &&
                          (!direction || next_corner) &&
                          abs(error_px) <= FLYCAR_CORNER_EXIT_ERROR_PX;
    uint8 obtuse_exit = remaining_deg <= FLYCAR_CORNER_OBTUSE_EXIT_DEG && track_visible(r) &&
                        !direction && r->confidence >= 65 && r->far_rows >= 8 &&
                        abs(r->error) <= FLYCAR_CORNER_OBTUSE_ERROR_PX &&
                        abs(r->heading) <= FLYCAR_CORNER_OBTUSE_HEADING_PX;

    /* 连续直角可以看到反向新弯，用新弯入口线确认已经接回赛道；
       120°/135° 折线若误触发 90° 锁存，在转过 35° 且正对长直线后提前交回视觉。 */
    if (standard_exit || obtuse_exit)
    {
        if (++corner_frames >= FLYCAR_CORNER_CONFIRM_FRAMES)
        {
            clear_corner();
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

static void drive_from_vision(const vision_result_t *r, float heading_deg)
{
    uint8 visible = track_visible(r);
    uint8 standalone_corner = vision.ring_phase == VISION_RING_IDLE && !vision.last_ring_hint;
    uint8 fresh_corner = visible && standalone_corner && r->corner_angle_deg;
    int16_t error_px = r->error;
    float base;

    if ((corner_phase == CORNER_TURNING || corner_phase == CORNER_REACQUIRE) &&
        follow_locked_corner(r, heading_deg)) return;

    if (fresh_corner)
    {
        if (corner_target_deg != r->corner_angle_deg)
        {
            corner_target_deg = r->corner_angle_deg;
            corner_frames = 0;
        }
        if (corner_frames < FLYCAR_CORNER_CONFIRM_FRAMES) ++corner_frames;
        corner_row = r->corner_row;
        corner_entry_error = r->corner_entry_error;
        corner_phase = CORNER_APPROACH;
    }
    else if (!(standalone_corner && corner_phase == CORNER_APPROACH &&
               corner_frames >= FLYCAR_CORNER_CONFIRM_FRAMES &&
               corner_direction(r) == corner_target_deg && (visible || r->sparse_corner)))
    {
        clear_corner();
    }

    /* 识别到足够近的直角才锁定航向。近角钻到车下时只延续已确认的同侧动作。 */
    if (corner_phase == CORNER_APPROACH && corner_frames >= FLYCAR_CORNER_CONFIRM_FRAMES &&
        ((fresh_corner && corner_row >= FLYCAR_CORNER_ENTRY_ROW) ||
         (r->sparse_corner && corner_row >= FLYCAR_CORNER_ENTRY_ROW - 6)))
    {
        corner_heading_deg = heading_deg + corner_target_deg -
                             FLYCAR_STEER_DEG_PER_PX * corner_entry_error;
        corner_start_counts = vision.distance_counts;
        corner_frames = 0;
        corner_phase = CORNER_TURNING;
        last_base_speed = FLYCAR_CORNER_FORWARD_MPS;
        stable_straight_frames = 0;
        control_drive_heading(corner_heading_deg, FLYCAR_CORNER_FORWARD_MPS,
                              FLYCAR_CORNER_MIN_WHEEL_MPS, FLYCAR_TRACK_M);
        return;
    }

    if (!visible)
    {
        clear_corner();
        stable_straight_frames = 0;
        last_base_speed = 0.0f;
        control_stop();
        return;
    }

    base = vision_base_speed(r);
    if (corner_phase == CORNER_APPROACH)
    {
        float approach_start = fminf(base, FLYCAR_TURN_SPEED_MPS);
        float progress = (float)((int)corner_row - FLYCAR_CORNER_SLOW_ROW) /
                         (float)(FLYCAR_CORNER_ENTRY_ROW - FLYCAR_CORNER_SLOW_ROW);
        progress = fminf(fmaxf(progress, 0.0f), 1.0f);
        base = fminf(base, approach_start +
                     progress * (FLYCAR_CORNER_FORWARD_MPS - approach_start));
        error_px = corner_entry_error;
    }

    base = fminf(base, last_base_speed + FLYCAR_BASE_RISE_MPS);
    last_base_speed = base;
    if (r->feature == VISION_STRAIGHT && abs(error_px) <= FLYCAR_STEER_DEADBAND_PX)
        error_px = 0;

    // 外环每 10 ms 更新差速目标，内环每 1 ms 根据两轮编码器调节 PWM。
    control_drive_heading(heading_deg - FLYCAR_STEER_DEG_PER_PX * error_px,
                          base, 0.0f, FLYCAR_TRACK_M);
}

uint8_t vision_drive_init(void)
{
    clock_init(SYSTEM_CLOCK_120M);
    debug_init();
    car_motor_init();
    control_init();
    gpio_init(B14, GPI, GPIO_HIGH, GPI_PULL_UP);
    gpio_init(B12, GPI, GPIO_HIGH, GPI_PULL_UP);
    gpio_init(D8,  GPI, GPIO_HIGH, GPI_PULL_UP);
    gpio_init(TFT180_BL_PIN, GPO, GPIO_LOW, GPO_PUSH_PULL);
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
            reset_vision();
            motor_enabled = 1;
        }
    }

    if (!mt9v03x_finish_flag) return 0;
    mt9v03x_finish_flag = 0;
    vision_update_odometry(&vision, encoder_get_count(TIM2_ENCOEDER),
                           encoder_get_count(TIM4_ENCOEDER));
    control_turn_read(&heading_deg);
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
    return 1;
}
