/* 单独编译此文件，用内部函数验证迷宫爬线，不连接另一份 vision.c。 */
#define VISION_PERSPECTIVE_ENABLE 0
#include "../project/code/vision.c"
#include <stdio.h>

static vision_result_t result;
static int16_t left_edge[VISION_MAX_H], right_edge[VISION_MAX_H];

int main(void)
{
    int x, y, count = 0;
    int source_x, source_y;
    static const float shift[3][3] = {{1,0,3},{0,1,7},{0,0,1}};
    static const float invalid[3][3] = {{1,0,0},{0,1,0},{0,0,0}};
    if (!perspective_source(shift, 40, 50, 188, 120, &source_x, &source_y) ||
        source_x != 43 || source_y != 57) return 8;
    if (perspective_source(shift, 187, 119, 188, 120, &source_x, &source_y) ||
        perspective_source(invalid, 40, 50, 188, 120, &source_x, &source_y)) return 9;
    memset(&result, 0, sizeof(result));
    for (y = 10; y <= 118; ++y)
        for (x = 90; x <= 98; ++x) mask_set(&result, x, y);
    if (!maze_trace(&result, 188, 120, 94, left_edge, right_edge)) return 1;
    for (y = 20; y <= 110; ++y)
        if (left_edge[y] == 90 && right_edge[y] == 98) ++count;
    if (count < 80) { printf("straight boundary rows: %d\n", count); return 2; }
    memset(&result, 0, sizeof(result));
    for (y = 20; y <= 118; ++y)
        for (x = 70 + y / 5; x <= 78 + y / 5; ++x) mask_set(&result, x, y);
    if (!maze_trace(&result, 188, 120, 94, left_edge, right_edge)) return 6;
    count = 0;
    for (y = 30; y <= 110; ++y)
        if (left_edge[y] == 70 + y / 5 && right_edge[y] == 78 + y / 5) ++count;
    if (count < 50) { printf("diagonal boundary rows: %d\n", count); return 7; }
    memset(&result, 0, sizeof(result));
    mask_set(&result, 94, 118); /* 单个孤立点不应作为种子。 */
    if (maze_trace(&result, 188, 120, 94, left_edge, right_edge)) return 3;
    memset(&result, 0, sizeof(result));
    for (y = 90; y <= 118; ++y)
        for (x = 90; x <= 98; ++x) mask_set(&result, x, y);
    if (!maze_trace(&result, 188, 120, 94, left_edge, right_edge)) return 4;
    if (left_edge[70] >= 0 || right_edge[70] >= 0) return 5;
    puts("maze straight and diagonal boundaries, isolated noise and disconnected line: OK");
    return 0;
}
