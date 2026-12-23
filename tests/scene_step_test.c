/* runtime/scene_step.h: steady frames take the even step, a hitch is paid gently, a stall in full, a slow machine keeps real
 * time within an even step, also right after a pause (#368); the ride's steps stay exact and its two kinds alternate. The write of bit 27, the reset on a seek and the choice of
 * flag 16 are in game_shim_eh.c, for the game's runs to show.   clang -O2 -Wall -I runtime tests/scene_step_test.c -o build/scene_step_test */
#include <math.h>
#include <stdio.h>
#include "scene_step.h"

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

/* Frames alternating a and b (steady when equal) at even for n frames, from a scene's start with the mean at even (a cold
 * start: no frames before it at this rate): the most the picture is behind real time over the first half (*cold) and the last
 * half (*behind); then a pause as h_frame_clock makes it (owed 0, the mean kept) and n more frames at the rate (*paused); then
 * the most it runs ahead in 2000 on-time frames after. */
static void slow_run(float a, float b, float even, int n, float *cold, float *behind, float *paused, float *ahead) {
    float owed = 0.0f, avg = even;
    *cold = *behind = *paused = -1e9f; *ahead = 0.0f;
    for (int i = 0; i < n; i++) {
        scene_step(&owed, &avg, i & 1 ? b : a, even);
        float *top = i < n / 2 ? cold : behind;
        if (owed > *top) *top = owed;
    }
    owed = 0.0f;
    for (int i = 0; i < n; i++) { scene_step(&owed, &avg, i & 1 ? b : a, even); if (owed > *paused) *paused = owed; }
    for (int i = 0; i < 2000; i++) { scene_step(&owed, &avg, even, even); if (-owed > *ahead) *ahead = -owed; }
}

/* The most a single late frame of due (then on-time frames) makes the step, in even steps, from a scene's start (avg = even
 * as h_frame_clock seeds it): the mean it raises pays the debt faster for the next frames. */
static float hitch_top(float due, float even) {
    float owed = 0.0f, avg = even, top = scene_step(&owed, &avg, due, even);
    for (int i = 0; i < 200; i++) { float k = scene_step(&owed, &avg, even, even); if (k > top) top = k; }
    return top / even;
}

int main(void) {
    float owed = 0.0f, avg = 1.0f, k, top = 0.0f;
    for (int i = 0; i < 1000; i++) check("on time: the even step", scene_step(&owed, &avg, 1.0f, 1.0f) == 1.0f);
    for (int i = 0; i < 1000; i++) check("jitter within a frame: the even step", scene_step(&owed, &avg, i & 1 ? 1.2f : 0.8f, 1.0f) == 1.0f);
    printf("  hitch of 3 even steps: top step %.3f at even 1.0, %.3f at even 0.5, %.3f at even 0.25 (times even)\n", hitch_top(3.0f, 1.0f), hitch_top(1.5f, 0.5f), hitch_top(0.75f, 0.25f));
    check("a hitch is no burst", hitch_top(3.0f, 1.0f) < 1.2f && hitch_top(1.5f, 0.5f) < 1.25f && hitch_top(0.75f, 0.25f) < 1.25f);
    owed = 0.0f; avg = 1.0f;
    k = scene_step(&owed, &avg, 9.0f, 1.0f);                     /* a 300 ms stall */
    for (int i = 0; i < 200; i++) { k = scene_step(&owed, &avg, 1.0f, 1.0f); if (k > top) top = k; }
    check("a stall is paid down to a frame", owed < 1.01f && fabsf(k - 1.0f) < 0.001f && top < 2.0f);
    owed = 0.0f; avg = 0.0f;
    for (int i = 0; i < 1000; i++) k = scene_step(&owed, &avg, 1.5f, 1.0f);   /* 20 fps in a 30 fps scene */
    check("a slow machine keeps real time", fabsf(k - 1.5f) < 0.001f && owed < 6.0f);
    owed = 0.0f; avg = 0.0f;
    for (int i = 0; i < 100000; i++) k = scene_step(&owed, &avg, 100.0f, 1.0f);
    check("the debt is capped", owed <= 90.0f && k <= 2.0f);

    int two = 0, run = 0;
    for (int i = 0; i < 1000; i++) scene_two_steps(&two, &run, i % 8 == 7 ? 0.5f : i % 8 ? 3.0f : 9.0f);
    check("hitches and loads of up to 7 slow frames on a fast machine: one logic step", !two);
    for (int i = 0; i < 8; i++) scene_two_steps(&two, &run, 1.36f);
    check("8 frames at 22 fps: two logic steps", two);
    for (int i = 0; i < 1000; i++) scene_two_steps(&two, &run, i % 5 ? 1.36f : 0.5f);
    check("a lone fast frame keeps two steps", two);
    scene_two_steps(&two, &run, 0.9f); scene_two_steps(&two, &run, 0.9f);
    check("two fast frames in a row: one step again", !two);
    for (int i = 0; i < 1000; i++) scene_two_steps(&two, &run, i & 1 ? 0.9f : 1.05f);
    check("a machine around 30 fps does not flap into two steps", !two);

    int one = 0, half = 0, kind = 2, steps = 0;
    owed = 0.0f; avg = 0.0f;
    check("ride, cutscene_fps 30: the step is the game's at any lateness", scene_even(&owed, 1.2f, 1.0f, &one, 0) == 1.0f && fabsf(owed - 0.2f) < 0.001f);
    owed = 0.0f; avg = 0.0f;
    for (int i = 0; i < 1000; i++) scene_even(&owed, 0.0f, 1.0f, &one, 0);
    check("ride: ahead by at most an even step", owed == -1.0f);
    for (int i = 0; i < 1000; i++) check("ride, cutscene_fps 30: never a pair", scene_even(&owed, 3.0f, 1.0f, &one, 0) == 1.0f);
    check("ride: the debt is capped", owed == 90.0f);
    one = 1; owed = 0.5f;
    k = scene_even(&owed, 0.5f, 0.5f, &one, 1);
    check("ride: no pair in the middle of a pair", one == 1 && k == 0.5f);
    k = scene_even(&owed, 0.5f, 0.5f, &one, 0);
    check("ride: a whole frame owed runs a pair", one == 0 && k == 1.0f);

    owed = 0.0f; avg = 0.0f;
    for (int i = 0; i < 1000; i++) steps += ride_frame(&owed, &half, &kind, 0.5f);
    check("ride on time: one step a frame", steps == 1000 && owed == 0.0f);
    check("ride: 60 steps a second at 60 and 41-60 fps", fabs(ride_rate(1000.0 / 59.94) - 60.0) < 0.01 && fabs(ride_rate(20.0) - 60.0) < 0.01 && fabs(ride_rate(1000.0 / 41.0) - 60.0) < 0.01);
    check("ride: a pair every frame at 30 fps and below", fabs(ride_rate(1000.0 / 30.0) - 60.0) < 0.01 && fabs(ride_rate(40.0) - 50.0) < 0.01);
    unsigned r = 1;
    owed = 0.0f; avg = 0.0f;
    for (int i = 0; i < 1000000; i++) {                    /* any frame lengths, a stall now and then, a menu's reset */
        r = r * 1103515245u + 12345u;
        float due = (r >> 16 & 0xff) / 128.0f + (r >> 8 & 0xff ? 0.0f : 30.0f);
        if (!(r >> 24 & 0x3f)) { owed = 0.0f; avg = 0.0f; due = 0.5f; }
        ride_frame(&owed, &half, &kind, due);
        check("ride: the debt stays in its range", owed >= -1.0f && owed <= 90.0f);
    }
    check("movie scene without flag 28", movie_flag_lost(0x40000000u, 1, 60, 30));
    check("flag 28 set: nothing to do", !movie_flag_lost(0x58000000u, 1, 60, 30));
    check("not a fixed-step frame: nothing to do", !movie_flag_lost(0x00000000u, 1, 60, 30));
    check("no movie: nothing to do", !movie_flag_lost(0x40000000u, 0, 60, 30));
    check("a scene the game runs without the flag", !movie_flag_lost(0x40000000u, 1, 60, 60));
    check("an empty header", !movie_flag_lost(0x40000000u, 1, 60, 0));

    /* Arbitrary frame rates (90, 120, 144, 165, 240, 360): even step is 30 / rate, jitter stays even, slower or faster
     * real rates keep real time and never go non-positive. */
    static const int rates[] = {75, 90, 100, 120, 144, 165, 180, 240, 360};
    for (size_t ri = 0; ri < sizeof rates / sizeof rates[0]; ri++) {
        int hz = rates[ri];
        float even = 30.0f / (float)hz;
        owed = 0.0f; avg = 0.0f;
        for (int i = 0; i < 1000; i++) {
            float jitter = (i & 1 ? 0.25f : -0.25f) * even;
            check("arbitrary fps: jitter within a frame keeps the even step", scene_step(&owed, &avg, even + jitter, even) == even);
        }
        /* GPU slower than target (e.g. 85 fps at target hz): keeps real time */
        owed = 0.0f; avg = 0.0f;
        double sum = 0.0;
        float slow_due = 30.0f / 85.0f;
        for (int i = 0; i < 2000; i++) { k = scene_step(&owed, &avg, slow_due, even); check("arbitrary fps: positive step", k >= 0.03125f); sum += k; }
        check("arbitrary fps: slower GPU keeps real time", fabs(sum - 2000.0 * slow_due) < 6.0);
        /* Faster than target (e.g. sudden jump to 500 fps): stays positive and keeps real time */
        owed = 0.0f; avg = 0.0f;
        sum = 0.0;
        float fast_due = 30.0f / 500.0f;
        for (int i = 0; i < 2000; i++) { k = scene_step(&owed, &avg, fast_due, even); check("arbitrary fps: fast step positive", k >= 0.03125f); sum += k; }
        check("arbitrary fps: faster rate keeps real time", fabs(sum - 2000.0 * fast_due) < 6.0);

        /* eva142 (scene_even) under display.c's 60 Hz next_due_tick cadence at this pace rate: exact 60 steps/s, 0 pairs */
        owed = 0.0f; avg = 0.0f;
        half = 0; kind = 2;
        long long prev = 0, total_steps = 0, pairs = 0;
        for (int i = 0; i < 6000; i++) {
            long long c = prev * 60 / hz + 1;
            long long next = (c * hz + 59) / 60;
            float dt_due = (float)((double)(next - prev) * 30.0 / (double)hz);
            prev = next;
            int s = ride_frame(&owed, &half, &kind, dt_due);
            if (s == 2) pairs++;
            total_steps += s;
        }
        double secs = (double)prev / (double)hz;
        check("ride at arbitrary frame_rate: exact 60 steps/s, no pair frames", pairs == 0 && fabs((double)total_steps / secs - 60.0) < 0.01);
    }

    /* Frame rates below 60 (30, 40, 45, 50): 30 uses native 2-pass (even = 1.0); 31..59 uses 1-pass with even = 30 / rate.
     * Both keep real time on time and when dropping down to 15 fps. */
    static const int low_rates[] = {30, 40, 45, 50};
    for (size_t ri = 0; ri < sizeof low_rates / sizeof low_rates[0]; ri++) {
        int hz = low_rates[ri];
        int one_pass = hz > 30;
        float even = one_pass ? 30.0f / (float)hz : 1.0f;
        owed = 0.0f; avg = 0.0f;
        for (int i = 0; i < 1000; i++) {
            float jitter = (i & 1 ? 0.25f : -0.25f) * even;
            check("low fps: jitter within a frame keeps the even step", scene_step(&owed, &avg, even + jitter, even) == even);
        }
        /* Dropping to 20 fps keeps real time (30/20 = 1.5 30-Hz frames per frame; steady debt is 8*due - 7*even) */
        owed = 0.0f; avg = 0.0f;
        double sum = 0.0;
        float slow_due = 30.0f / 20.0f;
        for (int i = 0; i < 2000; i++) { k = scene_step(&owed, &avg, slow_due, even); sum += k; }
        check("low fps: dropping to 20 fps keeps real time", fabsf(k - slow_due) < 0.001f && fabs(sum + owed - 2000.0 * slow_due) < 0.1 && owed < 8.5f);
        /* Dropping to 15 fps keeps real time (30/15 = 2.0 30-Hz frames per frame, ceiling) */
        owed = 0.0f; avg = 0.0f;
        sum = 0.0;
        float slow15 = 30.0f / 15.0f;
        for (int i = 0; i < 2000; i++) { k = scene_step(&owed, &avg, slow15, even); sum += k; }
        check("low fps: dropping to 15 fps keeps real time", fabsf(k - slow15) < 0.001f && fabs(sum + owed - 2000.0 * slow15) < 0.1 && owed < 13.0f);
        /* display.c next_due_tick at low rate: iv == 2 -> 30 Hz, iv == 4 -> 15 Hz */
        long long prev = 0, ticks30 = 0, ticks15 = 0;
        for (int i = 0; i < 300; i++) {
            long long next = (30 >= hz) ? prev + 1 : (((prev * 30 / hz + 1) * hz + 29) / 30);
            prev = next; ticks30++;
        }
        check("low fps: interval 2 paces at 30 Hz", fabs((double)ticks30 / ((double)prev / (double)hz) - 30.0) < 0.1);
        prev = 0;
        for (int i = 0; i < 150; i++) {
            long long next = (15 >= hz) ? prev + 1 : (((prev * 15 / hz + 1) * hz + 14) / 15);
            prev = next; ticks15++;
        }
        check("low fps: interval 4 paces at 15 Hz", fabs((double)ticks15 / ((double)prev / (double)hz) - 15.0) < 0.1);
    }
    /* #368: below the scene's frame rate the picture stays within one even step of the sound (it was 8 times the shortfall
     * behind: 2.5 frames at 40 fps in a 60 fps scene, 4.5 at 30), and back on time it never runs ahead of it. */
    static const struct { float a, b, even; const char *what; } slow[] = {
        {0.75f, 0.75f, 0.5f, "40 fps in a 60 fps scene"}, {1.0f, 1.0f, 0.5f, "30 fps in a 60 fps scene"},
        {1.5f, 1.5f, 0.5f, "20 fps in a 60 fps scene"}, {0.55f, 0.55f, 0.5f, "55 fps in a 60 fps scene"},
        {1.5f, 1.5f, 1.0f, "20 fps in a 30 fps scene"}, {1.2f, 1.2f, 1.0f, "25 fps in a 30 fps scene"},
        {1.8f, 1.8f, 1.0f, "17 fps in a 30 fps scene"}, {1.03f, 1.03f, 1.0f, "29 fps in a 30 fps scene"},
        {0.6f, 1.0f, 0.5f, "frames of 0.6 and 1.0 in a 60 fps scene"}, {0.5f, 1.0f, 0.5f, "frames of 0.5 and 1.0 in a 60 fps scene"},
        {1.0f, 2.0f, 1.0f, "frames of 1.0 and 2.0 in a 30 fps scene"}, {0.3f, 0.45f, 0.25f, "70-100 fps in a 120 fps scene"},
    };
    for (size_t i = 0; i < sizeof slow / sizeof slow[0]; i++) {
        float cold, behind, paused, ahead;
        slow_run(slow[i].a, slow[i].b, slow[i].even, 4000, &cold, &behind, &paused, &ahead);
        printf("  %-42s behind %.3f (cold start %.3f, after a pause %.3f), ahead after %.3f (even %.2f)\n", slow[i].what, behind, cold, paused, ahead, slow[i].even);
        check("a slow frame rate: within an even step of the sound", behind <= slow[i].even * 1.01f);
        check("after a pause: within an even step of the sound at once", paused <= slow[i].even * 1.01f);
        check("back on time: never ahead of the sound", ahead <= slow[i].even * 0.01f);
    }
    /* #453: the ridden spider's jump (0.63 a frame up, 0.034 a frame less each) clears its 0.5 landing ray before it may land */
    for (int hz = 60; hz <= 480; hz += 12) {
        float air = 0, step = 60.0f / (float)hz, y = 0, v = 0.63f; unsigned long long last = 0; int n = 0;
        do { v -= 0.034f * step; y += v * step; n++; } while (!jump_may_land(&air, &last, 100u + (unsigned)n, step));
        check("a jump clears the ground before it may land", y > 0.5f && (hz > 60 || n == 1));
        check("the same update answers the same", jump_may_land(&air, &last, 100u + (unsigned)n, step));
        check("the next jump starts anew", hz == 60 || !jump_may_land(&air, &last, 200u + (unsigned)n, step));
    }
    if (!bad) printf("scene_step: ok\n");
    return bad;
}
