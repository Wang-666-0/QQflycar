#include "image_transfer.h"

static volatile uint8 stream_capture_enabled = 0;
static volatile uint8 frame_ready = 0;
static volatile uint8 running_mode = 0;
static volatile uint8 snapshot_requested = 0;
static volatile uint8 frame_needs_snapshot = 0;
static uint8 snapshot[MT9V03X_H / 2][MT9V03X_W / 2];
static uint32 stream_position = 0;
static uint8 stream_active = 0;

void image_transfer_init(void)
{
    gpio_init(B0, GPO, GPIO_HIGH, GPO_PUSH_PULL);
    spi_init(SPI_1, SPI_MODE3, IMAGE_TRANSFER_SPI_HZ,
             SPI1_MAP1_SCK_B3, SPI1_MAP1_MOSI_B5, SPI_MISO_NULL, PIN_NULL);
    /* 释放PB3的JTAG复用，保留两线调试接口。 */
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_JTAGDisable, ENABLE);
    frame_ready = 0;
    running_mode = 0;
    snapshot_requested = 0;
    frame_needs_snapshot = 0;
    stream_capture_enabled = 1;
}

void image_transfer_frame_done(void)
{
    if (!stream_capture_enabled) return;
    /* 只有一个DMA缓冲区。每帧结束先暂停，直到巡线处理完该帧，
       避免后续采集覆盖正在处理的图像；中断内不做复制或SPI发送。 */
    DVP->CR0 &= (uint8)~RB_DVP_ENABLE;
    frame_needs_snapshot = snapshot_requested;
    snapshot_requested = 0;
    frame_ready = 1;
}

uint8 image_transfer_frame_ready(void)
{
    return frame_ready;
}

uint8 image_transfer_send_gray(const uint8 *gray, uint16 width,
                               uint16 height, uint16 stride, uint8 rotate_180)
{
    uint8 header[6], tail[2] = {0x55, 0xAA};
    uint8 row[MT9V03X_W];
    uint16 x, y;
    if (!gray || !width || !height || width > MT9V03X_W ||
        height > MT9V03X_H || stride < width) return 0;

    /* 简易图传V0.3: AA 55 | 宽高各2字节大端 | 灰度数据 | 55 AA。
       188x120的完整包为22568字节；一幅图从包头到包尾只拉低一次CS。
       保持当前4x4测试的原始透传协议，不混入其他Pico固件的填充格式。 */
    header[0] = 0xAA; header[1] = 0x55;
    header[2] = (uint8)(width >> 8); header[3] = (uint8)width;
    header[4] = (uint8)(height >> 8); header[5] = (uint8)height;
    gpio_low(B0);
    spi_write_8bit_array(SPI_1, header, sizeof(header));
    for (y = 0; y < height; ++y)
    {
        if (rotate_180)
        {
            const uint8 *source = gray + (uint32)(height - 1u - y) * stride;
            for (x = 0; x < width; ++x) row[x] = source[width - 1u - x];
            spi_write_8bit_array(SPI_1, row, width);
        }
        else
            spi_write_8bit_array(SPI_1, gray + (uint32)y * stride, width);
    }
    spi_write_8bit_array(SPI_1, tail, sizeof(tail));
    gpio_high(B0);
    return 1;
}

void image_transfer_resume_capture(void)
{
    if (!stream_capture_enabled) return;
    mt9v03x_finish_flag = 0;
    frame_ready = 0;
    frame_needs_snapshot = 0;
    DVP->CR0 |= RB_DVP_ENABLE;
}

void image_transfer_running_init(void)
{
    image_transfer_init();
    running_mode = 1;
    stream_active = 0;
}

void image_transfer_request_snapshot(void)
{
    if (running_mode && !stream_active && !frame_ready)
        snapshot_requested = 1;
}

uint8 image_transfer_running_active(void)
{
    return stream_active || frame_ready || snapshot_requested;
}

void image_transfer_running_poll(void)
{
    enum { W = MT9V03X_W / 2, H = MT9V03X_H / 2, CHUNK = 96 };
    uint8 header[6] = {0xAA, 0x55, (uint8)(W >> 8), (uint8)W,
                       (uint8)(H >> 8), (uint8)H};
    uint8 tail[2] = {0x55, 0xAA};
    uint32 remaining, length;
    uint16 x, y;
    if (!running_mode) return;
    /* 先让巡线处理完整帧；普通帧立即恢复，有请求时先复制快照。
       即使上一张图传尚未发完，也要及时释放普通帧，不能让摄像头长期暂停。 */
    if (frame_ready && !mt9v03x_finish_flag && !frame_needs_snapshot)
        image_transfer_resume_capture();
    if (frame_ready && !stream_active && !mt9v03x_finish_flag && frame_needs_snapshot)
    {
        for (y = 0; y < H; ++y)
            for (x = 0; x < W; ++x)
                snapshot[y][x] = IMAGE_TRANSFER_ROTATE_180 ?
                    mt9v03x_image[MT9V03X_H - 1 - y * 2][MT9V03X_W - 1 - x * 2] :
                    mt9v03x_image[y * 2][x * 2];
        image_transfer_resume_capture();
        stream_position = 0;
        stream_active = 1;
        gpio_low(B0);
        spi_write_8bit_array(SPI_1, header, sizeof(header));
    }
    if (!stream_active) return;
    remaining = (uint32)W * H - stream_position;
    length = remaining > CHUNK ? CHUNK : remaining;
    if (length)
    {
        spi_write_8bit_array(SPI_1, &snapshot[0][0] + stream_position, length);
        stream_position += length;
    }
    if (stream_position == (uint32)W * H)
    {
        spi_write_8bit_array(SPI_1, tail, sizeof(tail));
        gpio_high(B0);
        stream_active = 0;
    }
}
