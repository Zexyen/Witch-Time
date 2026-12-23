/* The step of a fixed-step frame (game_shim_eh.c h_frame_clock), in 30 Hz frames (#47). A cutscene's long sounds run on real
 * time, but the timeline starts them and its other sounds, so a scene that lags or rushes takes them along. On time the step
 * is even, so jitter in the measured length does not move the picture. *owed is how far the scene is behind real time: up to
 * one even step stays owed, past that an eighth of the rest goes each frame, at most 2.0 a frame, so a stall is paid without
 * a burst and a machine below the frame rate still keeps real time (down to 15 fps; slower, it lags by at most 90 frames).
 * *avg is a slow mean of the frame length (#368): once it is clearly above even the frame rate is below the scene's, so the
 * step is the mean, up to what real time has run (owed + due), and the picture keeps within one even step of the sound
 * instead of 8 times the shortfall behind (133 ms at 30 fps in a 60 fps scene). A hitch moves the mean by 1/16 of its excess,
 * so for about 30 frames after it the debt is paid a little faster (1.22 times the even step at most after 3 even steps late,
 * against 1.13). The mean is the machine's: h_frame_clock keeps it through loads and pauses and feeds it gameplay frames too
 * (scene_mean), so a scene starts at the frame rate the machine has been running instead of climbing to it. */
#ifndef SCENE_STEP_H
#define SCENE_STEP_H
static void scene_mean(float *avg, float due) { *avg += ((due < 2.0f ? due : 2.0f) - *avg) / 16.0f; }
static float scene_step(float *owed, float *avg, float due, float even) {
    float base = even, run = *owed + due < *avg ? *owed + due : *avg;    /* the mean, but never past real time (a stale mean after slow frames) */
    if (*avg > even * 1.02f && run > even) base = run;
    float o = *owed + due - base, k = base;
    if (o > 90.0f) o = 90.0f;                      /* a window held for minutes must not fast-forward the scene for minutes */
    if (o < -90.0f) o = -90.0f;
    if (o > even) k += (o - even) / 8.0f; else if (o < -even) k += (o + even) / 8.0f;
    if (k < 0.03125f) k = 0.03125f;                /* 1/32 of a 30 Hz frame = 1/16 of 60 Hz (960 fps floor) */
    if (k > 2.0f) k = 2.0f;
    *owed = o + base - k;
    scene_mean(avg, due);
    return k;
}
/* A machine below about 30 fps takes the console's two logic steps a frame instead of one of twice the size (#421): at 22 fps
 * the single step was 45 ms against the 16.7 ms the game's physics were made for (hats, rocks and cars shook, dialogue
 * trailed its sound), and two steps a frame are then at most 63 a second, about the console's 60. due is a frame's length
 * in 30 Hz frames. Eight slow frames in a row (31.7 ms and up) switch it on, so a hitch or a load on a fast machine does
 * not; two fast frames in a row switch it off, before two even steps a frame can run the scene more than a frame ahead. */
static int scene_two_steps(int *two, int *run, float due) {
    int slow = due >= 0.95f;
    if (slow == *two) *run = 0; else if (++*run >= (*two ? 2 : 8)) { *two = slow; *run = 0; }
    return *two;
}
/* The step of the spider ride's scene (eva142 with flag 16; the other rides' scenes take scene_step, #156): its prompt code
 * (0x7100867380) works only when each logic step advances exactly 1.0. Above that a window's end is jumped over and the ride hangs before the parking lot; below it a
 * model has the ride reach its death cut (one run at 0.9 passed). So the step never changes, and a whole even step owed runs both logic steps of a console frame (*one = 0, even doubled).
 * half: the last frame ran the first kind alone (h_step_kind), so a pair can't start here. Ahead of real time at most one
 * even step is kept: only a frame rate above 60 gets there, and it runs slightly fast rather than slow down. */
static float scene_even(float *owed, float due, float even, int *one, int half) {
    if (*one && !half && *owed + due - even >= even) { *one = 0; even *= 2.0f; }
    float o = *owed + due - even;
    *owed = o < -even ? -even : o > 90.0f ? 90.0f : o;
    return even;
}
/* A single step above 30 fps: the kinds take turns (game_shim_eh.c h_step_kind). half is scene_even's; is this one the second? */
static int scene_second(int *half, int one) {
    int second = one && *half;
    *half = one && !*half;
    return second;
}
/* The frame of a movie scene is the movie's frame times 2 only while flags 28 and 30 are set (0x7100707840), so with 28 clear
 * its subtitles and cues run at half speed to the scene's end (#72). fps / base == 2 is the test of the scene's start. */
static int movie_flag_lost(unsigned flags, int movie, int fps, int base) {
    return movie && base && fps / base == 2 && (flags & 0x50000000u) == 0x40000000u;
}
/* May a jump that has just left the ground land (#453)? The ridden spider's first landing test reaches 0.5 below it; the console's
 * first frame in the air has carried it 0.6 up by then, a 144 fps one 0.26. So not before one 60 Hz frame of flight. *air: that
 * flight so far, *last: the update of the last call, step: this update's. 0.95: a late limiter tick (at 120 two halves of
 * 0.497) must not cost a frame, and 0.95 of the first frame still clears 0.5. */
static int jump_may_land(float *air, unsigned long long *last, unsigned long long now, float step) {
    if (now != *last) { *air = now == *last + 1 ? *air + step : step; *last = now; }
    return *air >= 0.95f;
}
#endif
