/* affogato/runtime/mouse_spin.h against what Bayonetta 3's own spin prompts ask for (issue 194), rebuilt here from the game's functions. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "mouse_spin.h"

int main(void) {
    MouseSpin s;
    static const int rates[] = {30, 60, 120, 240};

    /* End-to-end Cutscene GIGATON spin QTE simulation (f_71007ac21c) across 30..240 fps, CW and CCW */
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

    /* End-to-end Torture Attack MEGATON QTE (f_710010a9d8) & Hourglass CW/CCW (f_71004aaf4c) via f_710055a7ec */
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

    printf("spin_qte_test: all checks passed\n");
    return 0;
}
