#include "control.h"
#include "car_motor.h"
#include "car_encoder.h"
#include <math.h>
#define CONTROL_PWM_MAX ((float)PWM_DUTY_MAX)
// 单轮目标速度上限：支持 0.70 m/s 巡航时仍有完整 0.70 m/s 差速转向余量
#define CONTROL_TARGET_MAX_MPS 1.40f

#define CONTROL_DT_S        0.001f                                                      // 控制周期：1 ms
#define CONTROL_D_TAU_S     0.010f                                                      // D 支路滤波时间常数：10 ms
#define CONTROL_D_ALPHA \
    (CONTROL_DT_S / (CONTROL_D_TAU_S + CONTROL_DT_S))                                   // D 支路滤波系数
// 一个轮子的速度控制器
typedef struct
{
    volatile float target_mps;      // 目标速度，单位 m/s

    float kp;             // 比例系数
    float ki;             // 积分系数
    float kd;             // 微分系数

    volatile float integral;                                // 累计误差
    volatile float last_measured_mps;                       // 上一次实测速度
    volatile float d_filtered;                              // 滤波后的速度变化率
    volatile uint8 d_ready;                                 // 是否已有上一拍测量
    uint8 reverse_active;                                   // 是否正在反向驱动
    uint8 near_stop_ms;                                     // 目标速度为零时，连续多少毫秒后才允许反向驱动
} speed_pid_t;

// 左右轮各自保存控制状态
static speed_pid_t left_pid;
static speed_pid_t right_pid;

#define TURN_PERIOD_MS   10u                                // 转向控制周期：10 ms，低于 10 ms 可能导致环岛过弯时 PID 输出抖动
#define TURN_DT_S        (CONTROL_DT_S * TURN_PERIOD_MS)
#define TURN_KP          0.0200f                            // 0.50 m/s 基准比例系数，高速按前速线性补偿曲率
#define TURN_KI          0.0082f                            // 锁定角度过弯积分系数，(m/s)/(deg*s)
#define TURN_KD          0.00032f                           // 偏航角速度阻尼，抑制 0.70 m/s 满速直道与出弯摆动
#define TURN_TOL_DEG     3.0f                               // 目标角度容差，低于此值认为已到达目标
#define TURN_STOP_DPS    5.0f                               // 目标角度容差内的偏航速度阈值，低于此值认为已停止
#define TURN_REF_MPS     0.50f                              // 参考速度，低于此速度时不使用积分，避免低速过弯时积分累积

/* 取消慢加速爬坡：10 ms 单拍直达 0.70 m/s，差速步长适配 0.70 m/s 平滑快速过弯。 */
#define HEADING_ACCEL_STEP_MPS   0.350f                     // 10 ms 内加速步长，单位 m/s
#define HEADING_DECEL_STEP_MPS   0.350f                     // 10 ms 内减速步长，单位 m/s
#define HEADING_STEER_STEP_MPS   0.090f                     // 10 ms 内差速步长，单位 m/s
#define HEADING_DEADBAND_DEG     0.5f                       // 目标角度与当前角度的容差，低于此值认为已到达目标
#define HEADING_COMMAND_AGE_MS  150u                        // 目标角度超过此时间未更新则认为失效，停止差速转向

static volatile control_turn_state_t turn_state;
static volatile float turn_angle_deg;
static float turn_target_deg;
static float turn_deg_per_mps_sample;
static float turn_integral_deg_s;
static float turn_last_angle_deg;
static uint8 turn_ticks;

static uint8 heading_active;
static uint8 heading_target_locked;
static uint16 heading_age_ms;
static float heading_target_mps;
static float heading_min_wheel_mps;
static float heading_forward_mps;
static float heading_correction_mps;

/**
 * @brief 开始转向控制
 * @param target_deg 目标角度
 * @param track_m 轨迹半径
 */
void control_turn_start(float target_deg, float track_m)
{
    if (!isfinite(track_m) || track_m <= 0.0f || !isfinite(target_deg))
    {
        return;
    }

    uint32 irq_token = interrupt_global_disable();
    if (turn_state != CONTROL_TURN_RUNNING || heading_active)
    {
        heading_active = 0;
        turn_angle_deg = 0.0f;
        turn_target_deg = target_deg;
        turn_deg_per_mps_sample = CONTROL_DT_S * 57.29578f / track_m;
        turn_integral_deg_s = 0.0f;
        turn_last_angle_deg = 0.0f;
        turn_ticks = 0;
        left_pid.target_mps = 0.0f;
        right_pid.target_mps = 0.0f;
        turn_state = CONTROL_TURN_RUNNING;
    }
    interrupt_global_enable(irq_token);
}

/**
 * @brief 读取转向状态
 * @param angle_deg 当前角度
 * @return 转向状态
 */
control_turn_state_t control_turn_read(float *angle_deg)
{
    uint32 irq_token = interrupt_global_disable();
    *angle_deg = turn_angle_deg;
    control_turn_state_t state = turn_state;
    interrupt_global_enable(irq_token);
    return state;
}

/**
 * @brief 限制速度范围
 * @param value 待限制的值
 * @param minimum 最小值
 * @param maximum 最大值
 * @return 限制后的值
 */
static float clamp_speed(float value, float minimum, float maximum)
{
    return fminf(fmaxf(value, minimum), maximum);
}

/**
 * @brief 转向修正
 * @param error_deg 角度误差
 * @param yaw_rate_dps 偏航角速度
 * @param kp 比例系数
 * @param use_integral 是否使用积分
 * @param min_mps 最小速度
 * @param max_mps 最大速度
 * @return 修正后的速度
 */
static float turn_correction(float error_deg, float yaw_rate_dps,
                             float kp, uint8 use_integral,
                             float min_mps, float max_mps)
{
    float pd_mps = kp * error_deg - TURN_KD * yaw_rate_dps;
    if (!use_integral)
    {
        turn_integral_deg_s = 0.0f;
        return clamp_speed(pd_mps, min_mps, max_mps);
    }

    float integral = turn_integral_deg_s + error_deg * TURN_DT_S;
    float requested = pd_mps + TURN_KI * integral;

    if (!((requested > max_mps && error_deg > 0.0f) ||
          (requested < min_mps && error_deg < 0.0f)))
    {
        turn_integral_deg_s = integral;
    }
    return clamp_speed(pd_mps + TURN_KI * turn_integral_deg_s, min_mps, max_mps);
}

/**
 * @brief 驾驶控制
 * @param target_deg 目标角度
 * @param forward_mps 前进速度
 * @param min_wheel_mps 最小轮速
 * @param track_m 轨迹半径
 */
void control_drive_heading(float target_deg, float forward_mps,
                           float min_wheel_mps, float track_m)
{
    if (!(track_m > 0.0f) || !isfinite(track_m) || !isfinite(target_deg) ||
        !isfinite(forward_mps) || !isfinite(min_wheel_mps))
    {
        return;
    }

    forward_mps = clamp_speed(forward_mps, 0.0f, CONTROL_TARGET_MAX_MPS);
    min_wheel_mps = clamp_speed(min_wheel_mps, -CONTROL_TARGET_MAX_MPS, 0.0f);
    float degrees_per_sample = CONTROL_DT_S * 57.29578f / track_m;

    uint32 irq_token = interrupt_global_disable();
    if (!heading_active)
    {
        heading_forward_mps = clamp_speed((left_pid.target_mps + right_pid.target_mps) * 0.5f,
                                          0.0f, CONTROL_TARGET_MAX_MPS);
        heading_correction_mps = (right_pid.target_mps - left_pid.target_mps) * 0.5f;
        heading_target_locked = 0;
        turn_integral_deg_s = 0.0f;
        turn_last_angle_deg = turn_angle_deg;
        turn_ticks = 0;
    }
    else if (fabsf(target_deg - turn_target_deg) <= 0.01f)
    {
        heading_target_locked = 1;
    }
    else
    {
        /* 连续视觉巡线每帧刷新相对目标角，清空积分防止长弯/环岛累积幽灵偏置；
           新进入锁定直角时也清零历史积分，且若残留差速与新转向相反则立即归零防外抛。 */
        if (fabsf(target_deg - turn_target_deg) >= 35.0f &&
             (target_deg - turn_angle_deg) * heading_correction_mps < 0.0f)
        {
            heading_correction_mps = 0.0f;
            left_pid.target_mps = heading_forward_mps;
            right_pid.target_mps = heading_forward_mps;
        }
        heading_target_locked = 0;
        turn_integral_deg_s = 0.0f;
    }
    turn_deg_per_mps_sample = degrees_per_sample;
    turn_target_deg = target_deg;
    heading_target_mps = forward_mps;
    heading_min_wheel_mps = min_wheel_mps;
    heading_age_ms = 0;
    heading_active = 1;
    turn_state = CONTROL_TURN_RUNNING;
    interrupt_global_enable(irq_token);
}

/**
 * @brief 滚动航向更新
 * @param error_deg 角度误差
 * @param yaw_rate_dps 偏航角速度
 */
static void rolling_heading_update(float error_deg, float yaw_rate_dps)
{
    float kp_eff;
    uint8 locked_corner_mode;

    heading_forward_mps += clamp_speed(heading_target_mps - heading_forward_mps,
                                       -HEADING_DECEL_STEP_MPS, HEADING_ACCEL_STEP_MPS);

    /* 在两只轮子可实现的目标范围内保留车身前进分量。 */
    float available = fminf(CONTROL_TARGET_MAX_MPS - heading_forward_mps,
                            heading_forward_mps - heading_min_wheel_mps);
    float lower = clamp_speed(heading_correction_mps - HEADING_STEER_STEP_MPS, -available, available);
    float upper = clamp_speed(heading_correction_mps + HEADING_STEER_STEP_MPS, -available, available);
    if (fabsf(error_deg) <= HEADING_DEADBAND_DEG)
    {
        turn_integral_deg_s = 0.0f;
        error_deg = 0.0f;
    }
    /* 高于 0.50 m/s 时按前速线性放大航向比例增益，保持相同的几何转向曲率。 */
    kp_eff = TURN_KP * fmaxf(1.0f, heading_forward_mps / TURN_REF_MPS);
    locked_corner_mode = heading_target_locked;
    heading_correction_mps = turn_correction(error_deg, yaw_rate_dps,
                                             kp_eff, locked_corner_mode,
                                             lower, upper);
    left_pid.target_mps = heading_forward_mps - heading_correction_mps;
    right_pid.target_mps = heading_forward_mps + heading_correction_mps;
}

/**
 * @brief 转向更新
 */
static void turn_update_1ms(void)
{
    if (turn_state != CONTROL_TURN_RUNNING)
    {
        return;
    }

    if (heading_active && ++heading_age_ms >= HEADING_COMMAND_AGE_MS)
    {
        heading_active = 0;
        turn_state = CONTROL_TURN_IDLE;
        left_pid.target_mps = 0.0f;
        right_pid.target_mps = 0.0f;
        return;
    }

    turn_angle_deg += (car_speed_right_mps - car_speed_left_mps) * turn_deg_per_mps_sample;
    if (++turn_ticks < TURN_PERIOD_MS)
    {
        return;
    }
    turn_ticks = 0;

    float angle_deg = turn_angle_deg;
    float error_deg = turn_target_deg - angle_deg;
    float yaw_rate_dps = (angle_deg - turn_last_angle_deg) / TURN_DT_S;
    turn_last_angle_deg = angle_deg;
    if (heading_active)
    {
        rolling_heading_update(error_deg, yaw_rate_dps);
        return;
    }

    float speed_mps = 0.0f;
    if (fabsf(error_deg) <= TURN_TOL_DEG)
    {
        turn_integral_deg_s = 0.0f;
        if (fabsf(yaw_rate_dps) <= TURN_STOP_DPS)
        {
            turn_state = CONTROL_TURN_DONE;
        }
    }
    else
    {
        speed_mps = turn_correction(error_deg, yaw_rate_dps, TURN_KP, 1,
                                    -CONTROL_TARGET_MAX_MPS, CONTROL_TARGET_MAX_MPS);
    }

    left_pid.target_mps = -speed_mps;
    right_pid.target_mps = speed_mps;
}

/**
 * @brief 重置速度 PID 控制器状态
 * @param pid 指向速度 PID 控制器的指针
 */
static void speed_pid_reset_state(speed_pid_t *pid)
{
    pid->integral = 0.0f;

    pid->last_measured_mps = 0.0f;
    pid->d_filtered = 0.0f;
    pid->d_ready = 0;
}

/**
 * @brief 初始化控制模块
 * @note 此函数应在系统启动时调用，用于初始化所有控制相关的参数和状态
 */
void control_init(void)
{
    turn_state = CONTROL_TURN_IDLE;
    heading_active = 0;
    turn_angle_deg = 0.0f;
    left_pid.target_mps = 0.0f;

    left_pid.kp = 24000.0f;
    left_pid.ki = 1875.0f;
    left_pid.kd = 10.0f;
    left_pid.reverse_active = 0;
    left_pid.near_stop_ms = 0;

    speed_pid_reset_state(&left_pid);

    // 初始值相同，之后两套状态分别更新
    right_pid = left_pid;

    gpio_set_level(LEFT_MOTOR_PH_PIN, LEFT_FORWARD_LEVEL);
    gpio_set_level(RIGHT_MOTOR_PH_PIN, RIGHT_FORWARD_LEVEL);
    car_motor_stop();
}

/**
 * @brief 计算一个轮子的 P 控制输出
 * @param pid 指向速度 PID 控制器的指针
 * @param measured_mps 实测速度，单位 m/s
 * @param ph_pin 使能引脚
 * @param forward_level 正转电平
 * @return PWM 输出值
 */
static float speed_pid_calculate(
    speed_pid_t *pid, float measured_mps,gpio_pin_enum ph_pin, uint8 forward_level)
{
    float error;                                            // 速度误差
    float p_term;                                           // P 项
    float d_raw;                                            // D 项原始值
    float d_term;                                           // D 项
    float next_integral;                                    // 积分项的下一拍值
    float next_output;                                      // 下一拍输出值
    float output;                                           // 输出值

    float target = pid->target_mps;
    uint8 reverse = target < 0.0f;

    if (target == 0.0f)                                             // 目标速度为 0 时，立即清除积分并关闭输出
    {
        pid->near_stop_ms = 0;
        speed_pid_reset_state(pid);
        return 0.0f;
    }

    if (reverse != pid->reverse_active)                             // 目标方向改变时，立即清除积分并关闭输出
    {
        speed_pid_reset_state(pid);

        if (measured_mps < -0.03f || measured_mps > 0.03f)          // 速度仍然不为零，先反向制动
        {
            pid->near_stop_ms = 0;
        }
        else if (++pid->near_stop_ms >= 2)
        {
            gpio_set_level(ph_pin, forward_level ^ reverse);
            pid->reverse_active = reverse;
            pid->near_stop_ms = 0;
        }
        return 0.0f;
    }

    pid->near_stop_ms = 0;
    if (reverse)
    {
        target = -target;
        measured_mps = -measured_mps;
    }
    error = target - measured_mps;

    p_term = pid->kp * error;

    // 首次启动只记录当前速度，避免产生虚假的微分冲击
    if (pid->d_ready == 0)
    {
        pid->d_filtered = 0.0f;
        pid->d_ready = 1;
    }
    else
    {
        // 对实测速度求微分
        d_raw = (measured_mps - pid->last_measured_mps)
              / CONTROL_DT_S;

        // 对速度变化率进行一阶低通滤波
        pid->d_filtered += CONTROL_D_ALPHA
                         * (d_raw - pid->d_filtered);
    }

    pid->last_measured_mps = measured_mps;

    // 注意负号：速度快速增加时，减小驱动输出
    d_term = -pid->kd * pid->d_filtered;

    next_integral = pid->integral + error * CONTROL_DT_S;

    // 积分防饱和判断也必须包含 D 项
    next_output = p_term
                + pid->ki * next_integral
                + d_term;

    if (!((next_output > CONTROL_PWM_MAX && error > 0.0f)
       || (next_output < 0.0f && error < 0.0f)))
    {
        pid->integral = next_integral;
    }

    output = p_term
           + pid->ki * pid->integral
           + d_term;

    if (output < 0.0f)
    {
        output = 0.0f;
    }
    else if (output > CONTROL_PWM_MAX)
    {
        output = CONTROL_PWM_MAX;
    }

    return output;
}

/**
 * @brief 每 1 ms 更新一次控制
 * @note 此函数应在 1 ms 定时中断中调用
 * @see control_update_1ms
 */
void control_update_1ms(void)
{
    float left_pwm;
    float right_pwm;

    turn_update_1ms();
    left_pwm = speed_pid_calculate(&left_pid, car_speed_left_mps, LEFT_MOTOR_PH_PIN, LEFT_FORWARD_LEVEL);
    right_pwm = speed_pid_calculate(&right_pid, car_speed_right_mps, RIGHT_MOTOR_PH_PIN, RIGHT_FORWARD_LEVEL);

    car_motor_set((uint16)left_pwm, (uint16)right_pwm);
}
/**
 * @brief 设置目标速度
 * @param left_mps 左轮目标速度
 * @param right_mps 右轮目标速度
 * @note 此函数应在主循环中调用，用于设置左右轮的目标速度
 */
void control_set_target(float left_mps, float right_mps)
{
    uint32 irq_token;

    // 处理 NaN 值
    if (left_mps != left_mps) left_mps = 0.0f;
    if (right_mps != right_mps) right_mps = 0.0f;

    if (left_mps < -CONTROL_TARGET_MAX_MPS) left_mps = -CONTROL_TARGET_MAX_MPS;
    if (right_mps < -CONTROL_TARGET_MAX_MPS) right_mps = -CONTROL_TARGET_MAX_MPS;

    // 限制调试阶段的目标速度
    if (left_mps > CONTROL_TARGET_MAX_MPS)
        left_mps = CONTROL_TARGET_MAX_MPS;

    if (right_mps > CONTROL_TARGET_MAX_MPS)
        right_mps = CONTROL_TARGET_MAX_MPS;

    // 短暂关闭中断，成对修改左右目标
    irq_token = interrupt_global_disable();

    turn_state = CONTROL_TURN_IDLE;
    heading_active = 0;
    left_pid.target_mps = left_mps;
    right_pid.target_mps = right_mps;

    interrupt_global_enable(irq_token);
}

/**
 * @brief 停止控制
 * @note 此函数应在主循环中调用，用于撤销目标并关闭驱动输出
 */
void control_stop(void)
{
    uint32 irq_token;

    irq_token = interrupt_global_disable();

    turn_state = CONTROL_TURN_IDLE;
    heading_active = 0;
    left_pid.target_mps = 0.0f;
    right_pid.target_mps = 0.0f;

    speed_pid_reset_state(&left_pid);
    speed_pid_reset_state(&right_pid);

    car_motor_stop();

    interrupt_global_enable(irq_token);
}
