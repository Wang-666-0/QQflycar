/* 宿主机替身捕获 SPI 字节流，核对 CS 事务、宽高字节序、stride 和倒装画面。 */
#include "image_transfer.h"

static uint8 captured[MT9V03X_W * MT9V03X_H + 8];
static uint8 source[MT9V03X_H][MT9V03X_W + 4];
uint8 mt9v03x_image[MT9V03X_H][MT9V03X_W];
static uint32 length, low_count, high_count, errors;
static uint8 selected;
volatile uint8 mt9v03x_finish_flag;
test_dvp_t test_dvp;

void gpio_init(int pin, int direction, int level, int mode)
{
    if (pin != B0 || direction != GPO || level != GPIO_HIGH || mode != GPO_PUSH_PULL)
        ++errors;
}
void gpio_low(int pin)
{
    if (pin != B0 || selected) ++errors;
    selected = 1;
    ++low_count;
}
void gpio_high(int pin)
{
    if (pin != B0 || !selected) ++errors;
    selected = 0;
    ++high_count;
}
void spi_init(int bus, int mode, uint32 hz, int sck, int mosi, int miso, int cs)
{
    if (bus != SPI_1 || mode != SPI_MODE3 || hz != 1000000u ||
        sck != SPI1_MAP1_SCK_B3 || mosi != SPI1_MAP1_MOSI_B5 ||
        miso != SPI_MISO_NULL || cs != PIN_NULL) ++errors;
}
void GPIO_PinRemapConfig(unsigned int remap, int enabled)
{
    if (remap != GPIO_Remap_SWJ_JTAGDisable || enabled != ENABLE) ++errors;
}
void spi_write_8bit_array(int bus, const uint8 *data, uint32 count)
{
    uint32 i;
    if (bus != SPI_1 || !selected || length + count > sizeof(captured))
    {
        ++errors;
        return;
    }
    for (i = 0; i < count; ++i) captured[length++] = data[i];
}

unsigned int stream_packet_size(void) { return length; }
unsigned int stream_packet_byte(unsigned int index)
{
    return index < length ? captured[index] : 0;
}

int main(void)
{
    uint16 x, y;
    test_dvp.CR0 = RB_DVP_ENABLE;
    image_transfer_frame_done();
    if (image_transfer_frame_ready() || test_dvp.CR0 != RB_DVP_ENABLE)
        return __LINE__;
    image_transfer_init();
    if (errors) return __LINE__;
    image_transfer_frame_done();
    if (!image_transfer_frame_ready() || (test_dvp.CR0 & RB_DVP_ENABLE))
        return __LINE__;
    if (image_transfer_send_gray(0, 4, 4, 4, 0) ||
        image_transfer_send_gray(&source[0][0], 4, 4, 3, 0) || low_count)
        return __LINE__;
    for (y = 0; y < MT9V03X_H; ++y)
        for (x = 0; x < MT9V03X_W; ++x)
            source[y][x] = (uint8)(x * 11u + y * 17u);
    for (y = 0; y < 2; ++y)
    {
        uint16 r, c;
        length = low_count = high_count = 0;
        if (!image_transfer_send_gray(&source[0][0], MT9V03X_W, MT9V03X_H,
                                      MT9V03X_W + 4, (uint8)y)) return __LINE__;
        if (errors || length != 22568 || low_count != 1 || high_count != 1 ||
            captured[0] != 0xAA || captured[1] != 0x55 ||
            captured[2] != 0 || captured[3] != 188 || captured[4] != 0 ||
            captured[5] != 120 || captured[length-2] != 0x55 ||
            captured[length-1] != 0xAA) return __LINE__;
        for (r = 0; r < MT9V03X_H; ++r)
            for (c = 0; c < MT9V03X_W; ++c)
                if (captured[6u + (uint32)r * MT9V03X_W + c] !=
                    source[y ? MT9V03X_H-1-r : r][y ? MT9V03X_W-1-c : c])
                    return __LINE__;
    }
    mt9v03x_finish_flag = 1;
    image_transfer_resume_capture();
    if (image_transfer_frame_ready() || mt9v03x_finish_flag ||
        !(test_dvp.CR0 & RB_DVP_ENABLE)) return __LINE__;
    /* 巡线模式：每帧结束暂停采集，等待视觉处理后恢复；无快照时不发送。 */
    image_transfer_running_init();
    image_transfer_frame_done();
    mt9v03x_finish_flag = 1; /* 模拟摄像头中断回调。 */
    image_transfer_running_poll();
    if (!image_transfer_frame_ready() || (test_dvp.CR0 & RB_DVP_ENABLE)) return __LINE__;
    mt9v03x_finish_flag = 0; /* 模拟视觉处理完成。 */
    length = low_count = high_count = 0;
    image_transfer_running_poll();
    if (image_transfer_frame_ready() || !(test_dvp.CR0 & RB_DVP_ENABLE) ||
        length || low_count || high_count) return __LINE__;
    for (y = 0; y < MT9V03X_H; ++y)
        for (x = 0; x < MT9V03X_W; ++x)
            mt9v03x_image[y][x] = (uint8)(x * 11u + y * 17u);
    image_transfer_request_snapshot();
    image_transfer_frame_done();
    length = low_count = high_count = 0;
    mt9v03x_finish_flag = 1;
    image_transfer_running_poll();
    if (!mt9v03x_finish_flag || !image_transfer_frame_ready() ||
        (test_dvp.CR0 & RB_DVP_ENABLE) || length || low_count || high_count)
        return __LINE__;
    mt9v03x_finish_flag = 0;
    image_transfer_running_poll(); /* 开始分块发送后收到一帧普通图像。 */
    image_transfer_frame_done();
    mt9v03x_finish_flag = 1;
    image_transfer_running_poll();
    if (!image_transfer_frame_ready() || (test_dvp.CR0 & RB_DVP_ENABLE)) return __LINE__;
    mt9v03x_finish_flag = 0;
    image_transfer_running_poll();
    if (image_transfer_frame_ready() || !(test_dvp.CR0 & RB_DVP_ENABLE)) return __LINE__;
    for (y = 0; y < 100 && image_transfer_running_active(); ++y)
        image_transfer_running_poll();
    if (errors || image_transfer_running_active() || length != 94u * 60u + 8u ||
        low_count != 1 || high_count != 1 || captured[3] != 94 || captured[5] != 60 ||
        !(test_dvp.CR0 & RB_DVP_ENABLE)) return __LINE__;
    for (y = 0; y < 60; ++y)
        for (x = 0; x < 94; ++x)
            if (captured[6u + (uint32)y * 94u + x] !=
                mt9v03x_image[119u - y * 2u][187u - x * 2u]) return __LINE__;
    return 0;
}
