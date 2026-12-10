#ifndef VISION_DRIVE_H
#define VISION_DRIVE_H

#include <stdint.h>

/* 初始化摄像头、编码器和控制器；成功返回 1，电机仍处于停止状态。 */
uint8_t vision_drive_init(void);

/* 轮询按键；收到完整图像才更新视觉及航向目标。有新帧时返回 1。 */
uint8_t vision_drive_poll(void);

#endif
