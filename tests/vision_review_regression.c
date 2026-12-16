#define VISION_PERSPECTIVE_ENABLE 0
#include "../project/code/vision.c"
#include <stdio.h>
#include <string.h>
static vision_context_t ctx;
static uint8_t frame[120][188];
static void paint_segment(int y0, int x0, int y1, int x1)
{
    int x, y;
    for (y = y0; y <= y1; ++y)
    {
        int center = x0 + (x1 - x0) * (y - y0) / (y1 - y0);
        for (x = center - 3; x <= center + 3; ++x) frame[y][x] = 220;
    }
}

static int check_exit_rejects_untracked_hint(void)
{
    vision_init(&ctx);
    ctx.ring_phase = VISION_RING_EXIT_READY;
    ctx.ring_entry_side = -1;
    ctx.ring_lap_turned = 1;
    memset(frame, 35, sizeof(frame));
    paint_segment(82, 94, 95, 94);
    paint_segment(82, 114, 95, 142);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    return ring_hint(&ctx.result, 188, 120, 94, 0, NULL) != 1 ||
           ctx.result.feature != VISION_LOST ||
           ctx.ring_phase != VISION_RING_EXIT_READY || ctx.ring_exit_seen;
}

static int check_small_error_reversal(void)
{
    vision_init(&ctx);
    ctx.last_error = -1;
    memset(frame, 35, sizeof(frame));
    paint_segment(0, 104, 119, 104);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    return ctx.result.feature != VISION_STRAIGHT ||
           ctx.result.turn_transition || ctx.result.error != 7;
}

static int check_sparse_history(void)
{
    int x, y;
    vision_init(&ctx);
    memset(frame, 35, sizeof(frame));
    paint_segment(0, 94, 119, 94);
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    memset(frame, 35, sizeof(frame));
    for (y = 57; y <= 63; ++y)
        for (x = 94; x <= 172; ++x) frame[y][x] = 220;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    return !ctx.result.sparse_corner || ctx.result.corner_angle_deg ||
           ctx.result.error <= 0 || ctx.last_error != ctx.result.error ||
           ctx.last_center != 94 || ctx.recent_track_frames != SPARSE_CORNER_TRACK_FRAMES - 1;
}

int main(void)
{
    int x, y;
    vision_init(&ctx);
    memset(frame, 35, sizeof frame);
    for (y=75;y<120;y++) for(x=91;x<=97;x++) frame[y][x]=220;
    for (y=25;y<55;y++) for(x=91;x<=97;x++) frame[y][x]=220;
    vision_process(&ctx, &frame[0][0], 188, 120, 188);
    if (ctx.result.valid[40]) { puts("reconnected across long gap"); return 1; }
    vision_init(&ctx);
    ctx.ring_hint_frames=1; ctx.ring_entry_side=1; ctx.fork_candidate_frames=1;
    memset(frame,35,sizeof frame);
    for (y=20;y<30;y++) for(x=20;x<30;x++) frame[y][x]=220;
    vision_process(&ctx,&frame[0][0],188,120,188);
    if(ctx.result.feature!=VISION_LOST || ctx.ring_hint_frames ||
       ctx.ring_phase!=VISION_RING_IDLE || ctx.fork_candidate_frames)
    { puts("invalid tracking retained candidate"); return 2; }
    vision_process(&ctx,&frame[0][0],94,60,188);
    if(ctx.result.feature!=VISION_LOST) { puts("unsupported size accepted"); return 3; }
    if (check_exit_rejects_untracked_hint())
    { puts("untracked frame was accepted as an exit"); return 4; }
    if (check_small_error_reversal())
    { puts("small error reversal bypassed smoothing"); return 6; }
    if (check_sparse_history())
    { puts("sparse corner corrupted tracking history"); return 7; }
    puts("vision review regression: OK");
    return 0;
}
