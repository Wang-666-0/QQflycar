/* 单独编译：把预期透视图反投影为摄像头图，再运行原路况测试。
   适用于当前m20=m10=0的矩阵；不是实车画面或标定正确性的证明。 */
#include "../project/code/vision.c"
#include <stdio.h>
#include <string.h>
#if !VISION_PERSPECTIVE_ENABLE
#error 此测试需要启用透视变换
#endif

static uint8_t test_camera[VISION_MAX_H][VISION_MAX_W];
static void simulate_camera(vision_context_t *ctx, const uint8_t *view,
                            uint16_t w, uint16_t h, uint16_t stride)
{
    int x, y;
    float a=perspective_matrix[0][0], b=perspective_matrix[0][1];
    float c=perspective_matrix[0][2], d=perspective_matrix[1][1];
    float e=perspective_matrix[1][2], f=perspective_matrix[2][1], g=perspective_matrix[2][2];
    memset(test_camera, 35, sizeof(test_camera));
    for (y=0; y<h; ++y) for (x=0; x<w; ++x)
    {
        float den=(float)y*f-d, py, px;
        int ix, iy, rx, ry;
        if (den > -0.000001f && den < 0.000001f) continue;
        py=(e-(float)y*g)/den;
        px=((float)x*(f*py+g)-b*py-c)/a;
        if (px < 0 || px >= w || py < 0 || py >= h) continue;
        ix=(int)(px+0.5f); iy=(int)(py+0.5f);
        if (ix>=w || iy>=h) continue;
        rx=ctx->rotate_180 ? w-1-x : x;
        ry=ctx->rotate_180 ? h-1-y : y;
        test_camera[ry][rx] = ctx->rotate_180 ?
            view[(h-1-iy)*stride+(w-1-ix)] : view[iy*stride+ix];
    }
    vision_process(ctx, &test_camera[0][0], w, h, VISION_MAX_W);
}

#define vision_process simulate_camera
#define main calibrated_scenarios_main
#include "vision_smoke.c"
#undef main

int main(void)
{
    if (perspective_matrix[2][0] != 0.0f || perspective_matrix[1][0] != 0.0f ||
        (perspective_matrix[0][0] > -0.000001f && perspective_matrix[0][0] < 0.000001f))
    {
        fprintf(stderr, "matrix shape unsupported by test camera simulation\n");
        return 1;
    }
    return calibrated_scenarios_main();
}
