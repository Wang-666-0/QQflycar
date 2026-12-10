#ifndef FLYCAR_IMAGE_TRANSFER_H
#define FLYCAR_IMAGE_TRANSFER_H

#include "zf_common_headfile.h"

/* SPI1: H2/PB3=SCK, H2/PB5=MOSI, H5/PB0=CS; MISO/CTS 未接。
   SPI2 留给屏幕，PB14 留给按键。 */
#define IMAGE_TRANSFER_SPI_HZ       1000000u
#define IMAGE_TRANSFER_ROTATE_180   1
#define IMAGE_TRANSFER_FRAME_GAP_MS 20u

/* 专用图传联调入口；不要在高速巡线中每帧阻塞发送全图。 */
void image_transfer_init(void);
/* DVP 帧完成中断调用；未初始化图传时没有副作用。 */
void image_transfer_frame_done(void);
uint8 image_transfer_frame_ready(void);
/* 返回1仅表示SPI已写完，不能代替无线链路/上位机的确认。 */
uint8 image_transfer_send_gray(const uint8 *gray, uint16 width,
                               uint16 height, uint16 stride, uint8 rotate_180);
void image_transfer_resume_capture(void);
/* 巡线模式：只在申请快照时暂停采集，缩小到94x60后立即恢复。 */
void image_transfer_running_init(void);
void image_transfer_request_snapshot(void);
uint8 image_transfer_running_active(void);
/* 等主循环清除摄像头完成标志后再启动新快照的发送。 */
void image_transfer_running_poll(void);

#endif
