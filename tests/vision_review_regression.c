#define VISION_PERSPECTIVE_ENABLE 0
#include "../project/code/vision.c"
#include <stdio.h>
#include <string.h>
static vision_context_t ctx;
static uint8_t frame[120][188];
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
    puts("vision review regression: OK");
    return 0;
}
