#include "../project/code/vision.h"
#include <stdio.h>
#include <string.h>

static vision_context_t normal, rotated;
static uint8_t frame[120][188], reverse_frame[120][188];
static uint8_t out[VISION_MAX_H][VISION_MASK_STRIDE];

int main(void)
{
    static const float identity[3][3] = {{1,0,0},{0,1,0},{0,0,1}};
    static const float shift[3][3] = {{1,0,3},{0,1,0},{0,0,1}};
    static const float invalid[3][3] = {{1,0,0},{0,1,0},{0,0,0}};
    int x, y;
    memset(frame, 30, sizeof(frame));
    for (y = 10; y < 110; ++y)
        for (x = 34; x < 42; ++x) frame[y][x] = 220;
    for (y = 0; y < 120; ++y)
        for (x = 0; x < 188; ++x) reverse_frame[119-y][187-x] = frame[y][x];
    vision_init(&normal);
    vision_init(&rotated);
    vision_set_rotate_180(&rotated, 1);
    vision_process(&normal, &frame[0][0], 188, 120, 188);
    vision_process(&rotated, &reverse_frame[0][0], 188, 120, 188);
    if (memcmp(normal.result.mask, rotated.result.mask, sizeof(out))) return 1;
    if (!vision_perspective_binary(&rotated.result, 188, 120, identity, out) ||
        memcmp(rotated.result.mask, out, sizeof(out))) return 2;
    if (!vision_perspective_binary(&rotated.result, 188, 120, shift, out)) return 3;
    for (y = 0; y < 120; ++y)
        for (x = 0; x < 188; ++x)
            if (((out[y][x >> 3] >> (x & 7)) & 1) !=
                (x + 3 < 188 ? vision_binary_get(&rotated.result, x + 3, y) : 0)) return 4;
    if (!vision_perspective_binary(&rotated.result, 188, 120, invalid, out)) return 5;
    for (y = 0; y < 120; ++y)
        for (x = 0; x < VISION_MASK_STRIDE; ++x)
            if (out[y][x]) return 6;
    if (vision_perspective_binary(&rotated.result, 188, 120, identity, rotated.result.mask)) return 7;
    puts("perspective identity, rotation, shift, bounds, zero denominator and alias: OK");
    return 0;
}
