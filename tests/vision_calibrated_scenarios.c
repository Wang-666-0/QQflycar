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
    int side, i;
    if (perspective_matrix[2][0] != 0.0f || perspective_matrix[1][0] != 0.0f ||
        (perspective_matrix[0][0] > -0.000001f && perspective_matrix[0][0] < 0.000001f))
    {
        fprintf(stderr, "matrix shape unsupported by test camera simulation\n");
        return 1;
    }
    if (calibrated_scenarios_main()) return 1;
    /* 约 120° 内角的单条折线，即使连续出现多帧，也不能仅因拐角触发环岛。 */
    for (side = -1; side <= 1; side += 2)
    {
        int offset;
        for (offset = -12; offset <= 12; offset += 12)
        {
            clear_frame();
            line(94 + offset, 119, 94 + offset, 70, 3);
            line(94 + offset, 70, 94 + offset + side * 52, 40, 3);
            for (i = 0; i < 4; ++i)
            {
                vision_process(&vision, &frame[0][0], W, H, W);
                if (vision.ring_phase != VISION_RING_IDLE || vision.last_ring_hint)
                {
                    printf("120-degree corner misread as ring: side=%d offset=%d frame=%d\n",
                           side, offset, i);
                    return 9;
                }
            }
        }
    }
    puts("calibrated synthetic 120-degree corners are not ring entries: OK");
    /* 中间低对比丢帧不能被当成环岛入口的连续确认。 */
    for (side = -1; side <= 1; side += 2)
    {
        clear_frame();
        line(94, 0, 94, 119, 3);
        line(94, 80, 94 + side * 46, 65, 3);
        line(94 + side * 46, 65, 94 + side * 46, 40, 3);
        line(94 + side * 46, 40, 94, 25, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_phase != VISION_RING_IDLE || vision.ring_hint_frames != 1) return 10;
        empty_frame();
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_hint_frames || vision.ring_phase != VISION_RING_IDLE) return 11;
        line(94, 0, 94, 119, 3);
        line(94, 80, 94 + side * 46, 65, 3);
        line(94 + side * 46, 65, 94 + side * 46, 40, 3);
        line(94 + side * 46, 40, 94, 25, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_phase != VISION_RING_IDLE || vision.ring_hint_frames != 1) return 12;
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_phase != VISION_RING_ENTER) return 13;
    }
    puts("invalid frames do not confirm ring entry: OK");
    /* 在启用透视的合成相机帧中，先选到真实出口形状，紧接着出现直角。 */
    for (side = -1; side <= 1; side += 2)
    {
        clear_frame();
        vision_set_ring_perimeter(&vision, 100);
        vision.ring_phase = VISION_RING_CIRCLE;
        vision.ring_entry_side = (int8_t)-side;
        vision.distance_counts = 100;
        line(94, 0, 94, 119, 3);
        line(94, 80, 94 + side * 46, 65, 3);
        line(94 + side * 46, 65, 94 + side * 46, 40, 3);
        line(94 + side * 46, 40, 94, 25, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_phase != VISION_RING_EXIT_READY ||
            !vision.ring_exit_seen || !vision.ring_exit_confirmed) return 2;
        empty_frame();
        line(94, 119, 94, 60, 3);
        line(94, 60, 94 + side * 78, 60, 3);
        for (i = 0; i < 2; ++i)
            vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_phase != VISION_RING_COOLDOWN ||
            vision.result.corner_angle_deg != -side * 90) return 3;
    }
    puts("calibrated synthetic ring exit to corner: OK");
    /* 周长设为 0 时，不同里程下都必须依赖绕行证据而非固定距离。 */
    for (i = 0; i < 2; ++i)
    {
        clear_frame();
        vision_set_ring_perimeter(&vision, 0);
        vision.ring_phase = VISION_RING_CIRCLE;
        vision.distance_counts = i ? 250000u : 1000u;
        line(94, 0, 94, 119, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_phase != VISION_RING_CIRCLE) return 6;
        vision.ring_entry_revisited = 1;
        vision.ring_corner_count = 4;
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.ring_phase != VISION_RING_EXIT_READY) return 7;
    }
    /* 同一视觉上下文：岔路后立即出现左右直角，检查是否被岔路记忆覆盖。 */
    for (side = -1; side <= 1; side += 2)
    {
        clear_frame();
        line(94, 119, 94, 70, 3);
        line(94, 70, 54, 8, 3);
        line(94, 70, 134, 8, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.result.feature != VISION_FORK || vision.fork_active) return 4;
        vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.result.feature != VISION_FORK || !vision.fork_active) return 4;
        empty_frame();
        line(94, 0, 94, 119, 3);
        vision_process(&vision, &frame[0][0], W, H, W);
        if (!vision.fork_active || vision.fork_clear_frames != 1 || vision.fork_passes)
            return 8;
        empty_frame();
        line(94, 119, 94, 60, 3);
        line(94, 60, 94 + side * 78, 60, 3);
        for (i = 0; i < 2; ++i)
            vision_process(&vision, &frame[0][0], W, H, W);
        if (vision.result.corner_angle_deg != -side * 90)
        {
            printf("fork->corner side=%d feature=%d hint=%d ring=%d corner=%d\n",
                   side, vision.result.feature, vision.last_ring_hint,
                   vision.ring_phase, vision.result.corner_angle_deg);
            return 5;
        }
    }
    puts("calibrated synthetic fork to corner: OK");
    return 0;
}
