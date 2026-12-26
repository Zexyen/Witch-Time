/* games/bayonetta3/runtime/spider_ride.h: the ride's steps stay exact and its two kinds alternate; a movie scene without its
 * flag. The write of bit 27, the reset on a seek and the choice of flag 16 are in game_shim_eh.c, for the game's runs to show. */
#include <math.h>
#include <stdio.h>
#include "scene_step.h"
#include "spider_ride.h"

static int bad;
static void check(const char *what, int ok) { if (!ok) { printf("FAILED: %s\n", what); bad = 1; } }

/* A frame of the ride at cutscene_fps 60, as h_frame_clock and h_step_kind run it: the steps it takes. Each must be exactly
 * 1.0, and the kinds (*kind: 1 first, 2 second) must alternate as on the console, through pair frames too. */
static int ride_frame(float *owed, int *half, int *kind, float due) {
    int one = 1;
    float k = scene_even(owed, due, 0.5f, &one, *half);
    check("ride: a step of exactly 1.0", (one ? 2.0f * k : k) == 1.0f);
    int second = scene_second(half, one);
    check("ride: the kinds alternate", !second == (*kind == 2));
    *kind = one && !second ? 1 : 2;
    return one ? 1 : 2;
}
/* steps a second on the ride at a steady frame length */
static double ride_rate(double ms) {
    float owed = 0.0f;
    int half = 0, kind = 2;
    long steps = 0;
    for (int i = 0; i < 100000; i++) steps += ride_frame(&owed, &half, &kind, (float)(ms / (1000.0 / 30.0)));
    return steps / (100000 * ms / 1000.0);
}

int main(void) {
    float owed, k;
    int one = 0, half = 0, kind = 2, steps = 0;
    owed = 0.0f;
    check("ride, cutscene_fps 30: the step is the game's at any lateness", scene_even(&owed, 1.2f, 1.0f, &one, 0) == 1.0f && fabsf(owed - 0.2f) < 0.001f);
    owed = 0.0f;
    for (int i = 0; i < 1000; i++) scene_even(&owed, 0.0f, 1.0f, &one, 0);
    check("ride: ahead by at most an even step", owed == -1.0f);
    for (int i = 0; i < 1000; i++) check("ride, cutscene_fps 30: never a pair", scene_even(&owed, 3.0f, 1.0f, &one, 0) == 1.0f);
    check("ride: the debt is capped", owed == 90.0f);
    one = 1; owed = 0.5f;
    k = scene_even(&owed, 0.5f, 0.5f, &one, 1);
    check("ride: no pair in the middle of a pair", one == 1 && k == 0.5f);
    k = scene_even(&owed, 0.5f, 0.5f, &one, 0);
    check("ride: a whole frame owed runs a pair", one == 0 && k == 1.0f);

    owed = 0.0f;
    for (int i = 0; i < 1000; i++) steps += ride_frame(&owed, &half, &kind, 0.5f);
    check("ride on time: one step a frame", steps == 1000 && owed == 0.0f);
    check("ride: 60 steps a second at 60 and 41-60 fps", fabs(ride_rate(1000.0 / 59.94) - 60.0) < 0.01 && fabs(ride_rate(20.0) - 60.0) < 0.01 && fabs(ride_rate(1000.0 / 41.0) - 60.0) < 0.01);
    check("ride: a pair every frame at 30 fps and below", fabs(ride_rate(1000.0 / 30.0) - 60.0) < 0.01 && fabs(ride_rate(40.0) - 50.0) < 0.01);
    unsigned r = 1;
    owed = 0.0f;
    for (int i = 0; i < 1000000; i++) {                    /* any frame lengths, a stall now and then, a menu's reset */
        r = r * 1103515245u + 12345u;
        float due = (r >> 16 & 0xff) / 128.0f + (r >> 8 & 0xff ? 0.0f : 30.0f);
        if (!(r >> 24 & 0x3f)) { owed = 0.0f; due = 0.5f; }
        ride_frame(&owed, &half, &kind, due);
        check("ride: the debt stays in its range", owed >= -1.0f && owed <= 90.0f);
    }
    check("movie scene without flag 28", movie_flag_lost(0x40000000u, 1, 60, 30));
    check("flag 28 set: nothing to do", !movie_flag_lost(0x58000000u, 1, 60, 30));
    check("not a fixed-step frame: nothing to do", !movie_flag_lost(0x00000000u, 1, 60, 30));
    check("no movie: nothing to do", !movie_flag_lost(0x40000000u, 0, 60, 30));
    check("a scene the game runs without the flag", !movie_flag_lost(0x40000000u, 1, 60, 60));
    check("an empty header", !movie_flag_lost(0x40000000u, 1, 60, 0));

    /* #453: the ridden spider's jump (0.63 a frame up, 0.034 a frame less each) clears its 0.5 landing ray before it may land */
    for (int hz = 60; hz <= 480; hz += 12) {
        float air = 0, step = 60.0f / (float)hz, y = 0, v = 0.63f; unsigned long long last = 0; int n = 0;
        do { v -= 0.034f * step; y += v * step; n++; } while (!jump_may_land(&air, &last, 100u + (unsigned)n, step));
        check("a jump clears the ground before it may land", y > 0.5f && (hz > 60 || n == 1));
        check("the same update answers the same", jump_may_land(&air, &last, 100u + (unsigned)n, step));
        check("the next jump starts anew", hz == 60 || !jump_may_land(&air, &last, 200u + (unsigned)n, step));
    }
    if (!bad) printf("spider_ride_test: all checks passed\n");
    return bad;
}
