#ifndef CONTROL_H
#define CONTROL_H

void control_init(void);// 初始化控制器
void control_set_target(float left_mps, float right_mps);// 设置目标速度，单位 m/s
void control_stop(void);// 停止控制器
void control_update_1ms(void);// 1 ms 定时更新控制器，计算输出占空比

typedef enum
{
    CONTROL_TURN_IDLE = 0,
    CONTROL_TURN_RUNNING,
    CONTROL_TURN_DONE
} control_turn_state_t;

void control_turn_start(float target_deg, float track_m);
control_turn_state_t control_turn_read(float *angle_deg);
// Update the absolute encoder heading target on each camera frame.
void control_drive_heading(float target_deg, float forward_mps,
                           float min_wheel_mps, float track_m);

#endif