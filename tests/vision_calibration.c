/* 单独编译：核对94×60标定软件逆矩阵与188×120固件坐标换算。 */
#include "../project/code/vision.c"
#include <stdio.h>

#if !VISION_PERSPECTIVE_ENABLE
#error 此测试需要启用透视矩阵
#endif

int main(void)
{
    static const float rubo[3][3] = {
        {0.516860f, -0.144598f, 0.578391f},
        {0.000000f, 0.390722f, -5.845446f},
        {0.000000f, -0.003077f, 1.046027f}
    };
    int x, y, sx, sy, checked = 0;
    for (y = 0; y < 120; y += 7)
        for (x = 0; x < 188; x += 9)
        {
            float den = rubo[2][0] * x + rubo[2][1] * y + rubo[2][2];
            float expected_x = 2.0f * (rubo[0][0]*x + rubo[0][1]*y + rubo[0][2]) / den;
            float expected_y = 2.0f * (rubo[1][0]*x + rubo[1][1]*y + rubo[1][2]) / den;
            int valid = expected_x >= 0 && expected_x < 188 && expected_y >= 0 && expected_y < 120;
            int mapped = perspective_source(perspective_matrix, x, y, 188, 120, &sx, &sy);
            if (mapped != valid) return 1;
            if (mapped && (abs_i(sx - (int)expected_x) > 1 || abs_i(sy - (int)expected_y) > 1)) return 2;
            if (mapped) ++checked;
        }
    if (checked < 50) return 3;
    printf("94x60 calibration to 188x120 input: %d points OK\n",checked);
    return 0;
}
