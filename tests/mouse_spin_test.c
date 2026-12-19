/* Unit test for runtime/mouse_spin.h (issue 194: circular mouse motion -> 360-degree spin moves).
 *   clang -O2 -Wall -I runtime tests/mouse_spin_test.c -lm -o /tmp/mouse_spin_test && /tmp/mouse_spin_test */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "mouse_spin.h"

static int feed_circle(MouseSpin *s, double radius, double duration, int fps, int dir, float sens, double turns) {
    int steps = (int)round(duration * fps);
    if (steps < 4) steps = 4;
    double dt = duration / steps;
    int fired = 0;
    double prev_x = radius, prev_y = 0.0;
    for (int i = 1; i <= steps; i++) {
        double a = dir * turns * 2.0 * MOUSE_SPIN_PI * (double)i / (double)steps;
        double x = radius * cos(a), y = radius * sin(a);
        if (mouse_spin_update(s, x - prev_x, y - prev_y, dt, sens)) fired = 1;
        prev_x = x; prev_y = y;
    }
    return fired;
}

int main(void) {
    MouseSpin s;

    /* 1. CW and CCW circles work identically across 30, 60, 120, and 240 fps */
    static const int rates[] = {30, 60, 120, 240};
    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        int fps = rates[i];
        mouse_spin_reset(&s);
        assert(feed_circle(&s, 80.0, 0.24, fps, +1, 1.0f, 1.0) == 1);
        assert(mouse_spin_active(&s));
        /* hold lasts ~MOUSE_SPIN_HOLD then expires cleanly when mouse stops */
        double dt = 1.0 / fps;
        for (int k = 0; k < (int)(fps * 0.40); k++) mouse_spin_update(&s, 0.0, 0.0, dt, 1.0f);
        assert(!mouse_spin_active(&s));

        mouse_spin_reset(&s);
        assert(feed_circle(&s, 80.0, 0.24, fps, -1, 1.0f, 1.0) == 1);
        assert(mouse_spin_active(&s));
    }

    /* 2. Tight fast wrist circle (small radius) still triggers */
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 30.0, 0.20, 60, +1, 1.0f, 1.0) == 1);

    /* 3. Sloppy square-like hand circle (right, down, left, up) triggers */
    mouse_spin_reset(&s);
    assert(mouse_spin_update(&s, 50, 0, 0.04, 1.0f) == 0);
    assert(mouse_spin_update(&s, 0, 50, 0.04, 1.0f) == 0);
    assert(mouse_spin_update(&s, -50, 0, 0.04, 1.0f) == 0);
    assert(mouse_spin_update(&s, 0, -50, 0.04, 1.0f) == 1);

    /* 4. Continuous circling keeps spin active without dropping out */
    mouse_spin_reset(&s);
    int ever_dropped = 0, started = 0;
    double prev_x = 80.0, prev_y = 0.0;
    for (int i = 1; i <= 72; i++) { /* 1.2 s at 60 fps = 4 full circles */
        double a = 4.0 * 2.0 * MOUSE_SPIN_PI * (double)i / 72.0;
        double x = 80.0 * cos(a), y = 80.0 * sin(a);
        int on = mouse_spin_update(&s, x - prev_x, y - prev_y, 1.0 / 60.0, 1.0f);
        if (on) started = 1;
        else if (started) ever_dropped = 1;
        prev_x = x; prev_y = y;
    }
    assert(started && !ever_dropped);

    /* 5. Sensitivity scaling normalizes DPI */
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 320.0, 0.24, 60, +1, 0.25f, 1.0) == 1);
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 40.0, 0.24, 60, +1, 2.0f, 1.0) == 1);

    /* 6. Linear horizontal / vertical camera pans never trigger */
    mouse_spin_reset(&s);
    for (int i = 0; i < 60; i++) assert(mouse_spin_update(&s, 30.0, 1.0, 1.0 / 60.0, 1.0f) == 0);
    mouse_spin_reset(&s);
    for (int i = 0; i < 60; i++) assert(mouse_spin_update(&s, 0.0, -25.0, 1.0 / 60.0, 1.0f) == 0);

    /* 7. Rapid back-and-forth left-right camera flicks never trigger */
    mouse_spin_reset(&s);
    for (int i = 0; i < 20; i++) {
        double dx = (i & 1) ? -80.0 : 80.0;
        assert(mouse_spin_update(&s, dx, (i & 1) ? -5.0 : 5.0, 0.03, 1.0f) == 0);
    }

    /* 8. S-curve / figure-8 camera sweep cancels out and never triggers */
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 80.0, 0.16, 60, +1, 1.0f, 0.5) == 0);
    assert(feed_circle(&s, 80.0, 0.16, 60, -1, 1.0f, 0.5) == 0);

    /* 9. Half-circle / U-turn (180 degrees) does not trigger */
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 100.0, 0.20, 60, +1, 1.0f, 0.5) == 0);

    /* 10. Slow 360-degree camera look-around (1.2 s) does not trigger */
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 120.0, 1.20, 60, +1, 1.0f, 1.0) == 0);

    /* 11. Micro-jitter / tiny noisy circles never trigger */
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 5.0, 0.20, 60, +1, 1.0f, 2.0) == 0);

    /* 12. Stall (dt > 0.5) and explicit reset clear active hold */
    mouse_spin_reset(&s);
    assert(feed_circle(&s, 80.0, 0.24, 60, +1, 1.0f, 1.0) == 1);
    assert(mouse_spin_dir(&s) == +1);
    assert(mouse_spin_update(&s, 0.0, 0.0, 0.6, 1.0f) == 0);
    assert(!mouse_spin_active(&s) && mouse_spin_dir(&s) == 0);

    mouse_spin_reset(&s);
    assert(feed_circle(&s, 80.0, 0.24, 60, -1, 1.0f, 1.0) == 1);
    assert(mouse_spin_dir(&s) == -1);
    mouse_spin_reset(&s);
    assert(!mouse_spin_active(&s) && mouse_spin_dir(&s) == 0);

    /* 13. Exact angular winding: no double-counting, no dropout on slower large-radius circles */
    {
        mouse_spin_reset(&s);
        double total = 0.0;
        int steps = 120, started_c = 0, dropped_c = 0;
        double px = 200.0, py = 0.0;
        for (int i = 1; i <= steps; i++) { /* 2.0 s at 60 fps = 3.0 turns at 1.5 rev/s? Start fast, then steady 1.5 rev/s */
            double a = (i <= 36 ? 1.5 * (double)i / 36.0 : 1.5 + 2.1 * (double)(i - 36) / 84.0) * 2.0 * MOUSE_SPIN_PI;
            double x = 200.0 * cos(a), y = 200.0 * sin(a);
            int on = mouse_spin_update(&s, x - px, y - py, 1.0 / 60.0, 1.0f);
            if (on) { started_c = 1; assert(mouse_spin_dir(&s) == +1); }
            else if (started_c) dropped_c = 1;
            total += mouse_spin_step_rad(&s);
            px = x; py = y;
        }
        assert(started_c && !dropped_c);
        /* Expected 3.6 turns = 7.2 * pi ~= 22.62 rad; verify no double-counting or large loss */
        assert(total > 6.5 * MOUSE_SPIN_PI && total < 7.5 * MOUSE_SPIN_PI);
        /* Stopping immediately stops emitting rotation, and hold expires cleanly */
        for (int k = 0; k < 24; k++) {
            mouse_spin_update(&s, 0.0, 0.0, 1.0 / 60.0, 1.0f);
            assert(mouse_spin_step_rad(&s) == 0.0);
        }
        assert(!mouse_spin_active(&s));
    }

    /* 14. End-to-end Cutscene GIGATON spin QTE simulation (f_71007ac21c) across 30..240 fps, CW and CCW */
    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        int fps = rates[i];
        for (int dir = -1; dir <= 1; dir += 2) {
            MouseSpinPad pad;
            mouse_spin_reset(&s);
            mouse_spin_pad_reset(&pad);
            /* Exact f_71007ac21c quadrant state machine */
            int prev = -1, rot_dir = 0, qcount = 0;
            float score = 0.0f;
            int total_frames = fps * 2; /* 2 seconds of circling at 3 rev/s = 6 turns */
            double dt = 1.0 / fps;
            double px = 80.0, py = 0.0;
            for (int f = 1; f <= total_frames; f++) {
                double a = dir * 6.0 * 2.0 * MOUSE_SPIN_PI * (double)f / (double)total_frames;
                double x = 80.0 * cos(a), y = 80.0 * sin(a);
                int on = mouse_spin_update(&s, x - px, y - py, dt, 1.0f);
                int mrad = (int)lround(mouse_spin_step_rad(&s) * 1000.0);
                px = x; py = y;

                float lx = 0.0f, ly = 0.0f;
                uint32_t held_ls = 0, pressed_ls = 0;
                mouse_spin_pad_step(&pad, on ? mouse_spin_dir(&s) : 0, mrad, &lx, &ly, &held_ls, &pressed_ls);

                int d = -1, is0 = 0, is3 = 0;
                if (pressed_ls & 0x10000u)      { d = 0; is0 = 1; }
                else if (pressed_ls & 0x40000u) { d = 1; }
                else if (pressed_ls & 0x20000u) { d = 2; }
                else if (pressed_ls & 0x80000u) { d = 3; is3 = 1; }
                int hit = 0;
                if (d >= 0) {
                    int rd = 0;
                    if (prev == -1) rd = 0;
                    else if (prev == 3 && is0) rd = 2;
                    else if (prev == 0 && is3) rd = 1;
                    else rd = (d <= prev) ? 1 : 2;
                    if (rd == rot_dir) {
                        qcount++;
                        if (qcount >= 4) { score += 1.0f; qcount = 0; hit = 1; }
                    } else {
                        qcount = 0;
                    }
                    prev = d; rot_dir = rd;
                }
                if ((held_ls & 0xf0000u) == 0) { prev = -1; rot_dir = 0; qcount = 0; }
                if (hit) score += 1.2f;
            }
            /* 6 full turns -> ~5 completed revolutions * 2.2f = ~11.0f (same across all framerates) */
            assert(score >= 8.0f && score <= 14.0f);
            /* Stopping mouse must not earn phantom hits once queued rotation drains */
            float score_after_drain = score;
            for (int f = 0; f < fps; f++) {
                int on = mouse_spin_update(&s, 0.0, 0.0, dt, 1.0f);
                float lx = 0.0f, ly = 0.0f;
                uint32_t held_ls = 0, pressed_ls = 0;
                mouse_spin_pad_step(&pad, on ? mouse_spin_dir(&s) : 0, 0, &lx, &ly, &held_ls, &pressed_ls);
                if (f > 8) assert(pressed_ls == 0);
            }
            assert(!mouse_spin_active(&s) && score_after_drain == score);
        }
    }

    /* 15. End-to-end Torture Attack MEGATON QTE (f_710010a9d8) & Hourglass CW/CCW (f_71004aaf4c) via f_710055a7ec */
    {
        static const float k_thr[7] = {
            0.78539819f, 1.57079637f, 2.35619450f, 3.14159274f, 3.92699075f, 4.71238899f, 5.49778700f
        };
        /* Test Torture Attack: 24 hits needed within 3.0s at 60 fps (and 30 fps) */
        for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++) {
            int fps = rates[i];
            MouseSpinPad pad;
            mouse_spin_reset(&s);
            mouse_spin_pad_reset(&pad);
            int t1[8] = {0}, prev_oct = -1, f452 = 0, f456 = 0, f460 = 0, f464 = 0;
            int remaining = 24;
            double dt = 1.0 / fps;
            double px = 80.0, py = 0.0;
            for (int f = 1; f <= fps * 3 && remaining > 0; f++) {
                double a = 3.0 * 2.0 * MOUSE_SPIN_PI * (double)f / (double)fps; /* 3 rev/s CW */
                double x = 80.0 * cos(a), y = 80.0 * sin(a);
                int on = mouse_spin_update(&s, x - px, y - py, dt, 1.0f);
                int mrad = (int)lround(mouse_spin_step_rad(&s) * 1000.0);
                px = x; py = y;

                float lx = 0.0f, ly = 0.0f;
                uint32_t held_ls = 0, pressed_ls = 0;
                mouse_spin_pad_step(&pad, on ? mouse_spin_dir(&s) : 0, mrad, &lx, &ly, &held_ls, &pressed_ls);
                if (on) for (int o = 0; o < 8; o++) if (t1[o] < 5) t1[o] = 5;

                /* Simulate f_710055a7ec */
                for (int o = 0; o < 8; o++) if (t1[o] > 0) t1[o]--;
                int x0 = 0, x16 = 0;
                if (lx * lx + ly * ly <= 640000.0f) {
                    prev_oct = -1; f452 = f456 = f460 = f464 = 0;
                } else {
                    float ang = atan2f(-lx, -ly) + 3.14159274f;
                    int oct = 7;
                    for (int o = 0; o < 7; o++) if (ang <= k_thr[o]) { oct = o; break; }
                    t1[oct] = 22;
                    if (prev_oct >= 0 && prev_oct != oct) {
                        int d = prev_oct - oct;
                        int r = (d + 4 < 0) ? (d + 12) : (d + 4);
                        if (r > 7) r -= 8;
                        x16 = (r < 5); x0 = (r > 4);
                    }
                    prev_oct = oct;
                }
                int c1 = 0;
                for (int o = 0; o < 8; o++) if (t1[o] > 0) c1++;
                if (c1 >= 6) {
                    if (x0)  { f452 = 1; f456 = 0; }
                    if (x16) { f452 = 0; f456 = 1; }
                }
                if (c1 >= 3) {
                    if (x0)  { f460 = 1; f464 = 0; }
                    if (x16) { f460 = 0; f464 = 1; }
                }
                /* f_710010a9d8 check: (+452 || +456) && f_710055bd94(pressed & 0x00ff00f0) */
                if ((f452 || f456) && (pressed_ls & 0x00ff00f0u)) remaining--;
            }
            assert(remaining == 0);
        }

        /* Hourglass CW -> live reversal to CCW -> stop */
        MouseSpinPad pad;
        mouse_spin_reset(&s);
        mouse_spin_pad_reset(&pad);
        int t1[8] = {0}, prev_oct = -1, f460 = 0, f464 = 0;
        int saw_cw = 0, saw_ccw = 0;
        double px = 80.0, py = 0.0;
        for (int phase = 0; phase < 3; phase++) {
            int nframes = (phase == 2) ? 30 : 45;
            for (int f = 1; f <= nframes; f++) {
                double dx = 0.0, dy = 0.0;
                if (phase < 2) {
                    int dir = (phase == 0) ? +1 : -1;
                    double a = dir * 2.5 * 2.0 * MOUSE_SPIN_PI * (double)f / 45.0;
                    double x = 80.0 * cos(a), y = 80.0 * sin(a);
                    dx = x - px; dy = y - py; px = x; py = y;
                }
                int on = mouse_spin_update(&s, dx, dy, 1.0 / 60.0, 1.0f);
                int mrad = (int)lround(mouse_spin_step_rad(&s) * 1000.0);
                float lx = 0.0f, ly = 0.0f;
                uint32_t held_ls = 0, pressed_ls = 0;
                mouse_spin_pad_step(&pad, on ? mouse_spin_dir(&s) : 0, mrad, &lx, &ly, &held_ls, &pressed_ls);
                if (on) for (int o = 0; o < 8; o++) if (t1[o] < 5) t1[o] = 5;

                for (int o = 0; o < 8; o++) if (t1[o] > 0) t1[o]--;
                int x0 = 0, x16 = 0;
                if (lx * lx + ly * ly <= 640000.0f) {
                    prev_oct = -1; f460 = f464 = 0;
                } else {
                    float ang = atan2f(-lx, -ly) + 3.14159274f;
                    int oct = 7;
                    for (int o = 0; o < 7; o++) if (ang <= k_thr[o]) { oct = o; break; }
                    t1[oct] = 22;
                    if (prev_oct >= 0 && prev_oct != oct) {
                        int d = prev_oct - oct;
                        int r = (d + 4 < 0) ? (d + 12) : (d + 4);
                        if (r > 7) r -= 8;
                        x16 = (r < 5); x0 = (r > 4);
                    }
                    prev_oct = oct;
                }
                int c1 = 0;
                for (int o = 0; o < 8; o++) if (t1[o] > 0) c1++;
                if (c1 >= 3) {
                    if (x0)  { f460 = 1; f464 = 0; }
                    if (x16) { f460 = 0; f464 = 1; }
                }
                if (phase == 0 && f460 && !f464) saw_cw = 1;
                if (phase == 1 && f464 && !f460) saw_ccw = 1;
            }
        }
        assert(saw_cw && saw_ccw && !f460 && !f464);
    }

    printf("mouse_spin_test: all checks passed\n");
    return 0;
}
