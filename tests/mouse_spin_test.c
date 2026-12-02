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
    assert(mouse_spin_update(&s, 0.0, 0.0, 0.6, 1.0f) == 0);
    assert(!mouse_spin_active(&s));

    mouse_spin_reset(&s);
    assert(feed_circle(&s, 80.0, 0.24, 60, +1, 1.0f, 1.0) == 1);
    mouse_spin_reset(&s);
    assert(!mouse_spin_active(&s));

    printf("mouse_spin_test: all checks passed\n");
    return 0;
}
