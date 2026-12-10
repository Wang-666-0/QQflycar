/* 比较整行快速路径和逐点参考路径；独立编译此文件。 */
#define VISION_PERSPECTIVE_ENABLE 0
#include "../project/code/vision.c"
#include <stdio.h>

static vision_result_t input;
static uint8_t output[VISION_MAX_H][VISION_MASK_STRIDE];

int main(void)
{
    static const float matrices[][3][3] = {
        {{1,0,0},{0,1,0},{0,0,1}},
        {{0.9882352941f,-0.2411764706f,-10.89411765f},
         {0,0.7470588235f,-11.17647059f},{0,-0.002941176471f,1}},
        {{0.9f,0.1f,2},{0.02f,1.1f,-3},{0.00001f,0.0002f,1}},
        {{1,0,0},{0,1,0},{0,0,0}}
    };
    unsigned m; int x,y,sx,sy,expected,actual, old_difference = 0;
    memset(&input, 0, sizeof(input));
    for (y=0; y<120; ++y) for (x=0; x<188; ++x)
        if ((x*11 + y*17) % 7 < 3) mask_set(&input,x,y);
    for (m=0; m<sizeof(matrices)/sizeof(matrices[0]); ++m)
    {
        if (!vision_perspective_binary(&input,188,120,matrices[m],output)) return 1;
        for (y=0; y<120; ++y) for (x=0; x<188; ++x)
        {
            expected = perspective_source(matrices[m],x,y,188,120,&sx,&sy) ?
                       vision_binary_get(&input,(uint16_t)sx,(uint16_t)sy) : 0;
            actual = (output[y][x>>3] >> (x&7)) & 1;
            if (expected != actual) {printf("m=%u x=%d y=%d\n",m,x,y); return 2;}
            /* 比较优化前的两次除法，观察边界浮点舍入有无改变采样。 */
            {
                float d=matrices[m][2][0]*x+matrices[m][2][1]*y+matrices[m][2][2];
                if (d > 0.000001f || d < -0.000001f)
                {
                    float old_x=(matrices[m][0][0]*x+matrices[m][0][1]*y+matrices[m][0][2])/d;
                    float old_y=(matrices[m][1][0]*x+matrices[m][1][1]*y+matrices[m][1][2])/d;
                    int old = (old_x>=0 && old_x<188 && old_y>=0 && old_y<120) ?
                        vision_binary_get(&input,(uint16_t)old_x,(uint16_t)old_y) : 0;
                    if (old != actual) ++old_difference;
                }
            }
        }
    }
    printf("perspective row and per-pixel mappings match; prior rounding pixel differences=%d\n",old_difference);
    return 0;
}
