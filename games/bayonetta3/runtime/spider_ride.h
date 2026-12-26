/* Bayonetta 3's own fixed-step rules, beside Affogato's scene_step.h (game_shim_eh.c; tests/spider_ride_test.c). */
#pragma once
/* The step of the spider ride's scene (eva142 with flag 16; the other rides' scenes take scene_step, #156): its prompt code
 * (0x7100867380) works only when each logic step advances exactly 1.0. Above that a window's end is jumped over and the ride hangs before the parking lot; below it a
 * model has the ride reach its death cut (one run at 0.9 passed). So the step never changes, and a whole even step owed runs both logic steps of a console frame (*one = 0, even doubled).
 * half: the last frame ran the first kind alone (h_step_kind), so a pair can't start here. Ahead of real time at most one
 * even step is kept: only a frame rate above 60 gets there, and it runs slightly fast rather than slow down. */
static inline float scene_even(float *owed, float due, float even, int *one, int half) {
    if (*one && !half && *owed + due - even >= even) { *one = 0; even *= 2.0f; }
    float o = *owed + due - even;
    *owed = o < -even ? -even : o > 90.0f ? 90.0f : o;
    return even;
}
/* The frame of a movie scene is the movie's frame times 2 only while flags 28 and 30 are set (0x7100707840), so with 28 clear
 * its subtitles and cues run at half speed to the scene's end (#72). fps / base == 2 is the test of the scene's start. */
static inline int movie_flag_lost(unsigned flags, int movie, int fps, int base) {
    return movie && base && fps / base == 2 && (flags & 0x50000000u) == 0x40000000u;
}
/* May a jump that has just left the ground land (#453)? The ridden spider's first landing test reaches 0.5 below it; the console's
 * first frame in the air has carried it 0.6 up by then, a 144 fps one 0.26. So not before one 60 Hz frame of flight. *air: that
 * flight so far, *last: the update of the last call, step: this update's. 0.95: a late limiter tick (at 120 two halves of
 * 0.497) must not cost a frame, and 0.95 of the first frame still clears 0.5. */
static inline int jump_may_land(float *air, unsigned long long *last, unsigned long long now, float step) {
    if (now != *last) { *air = now == *last + 1 ? *air + step : step; *last = now; }
    return *air >= 0.95f;
}
