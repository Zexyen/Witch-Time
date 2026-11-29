/* [witchtime] Circular mouse motion detector for 360-degree spin moves (Bullet Climax, weapon 360+P/K, Demon Slave spin;
 * issue 194, after Bayonetta 1 on PC). Tracks signed angular winding of mouse velocity over a real-time sliding window
 * so it behaves identically at any frame rate (30..240+ fps), rejects back-and-forth camera flicks / linear pans / desk
 * sensor jitter, and holds the spin state briefly once a ~270-degree circle completes (matching Bayonetta 3's 6-of-8
 * octant detector in f_710055a7ec). Pure header for standalone unit testing (tests/mouse_spin_test.c). */
#ifndef MOUSE_SPIN_H
#define MOUSE_SPIN_H
#include <math.h>
#include <string.h>

#define MOUSE_SPIN_CAP       128
#define MOUSE_SPIN_PI        3.14159265358979323846
#define MOUSE_SPIN_MIN_SEG   10.0     /* sensitivity-scaled counts before committing a direction vector (suppresses 1-count integer jitter) */
#define MOUSE_SPIN_MAX_TURN  2.35     /* rad (~135 deg): sharper jumps are back-and-forth flicks, not circular sweeps */
#define MOUSE_SPIN_WINDOW    0.42     /* s: sliding window to complete a 270-degree turn (matches B3's 22..27 frames at 60 fps) */
#define MOUSE_SPIN_IDLE      0.14     /* s: pause length that breaks heading continuity between separate camera moves */
#define MOUSE_SPIN_THRESHOLD 4.71238898038468985769 /* 1.5 * pi (270 deg), matching 6 of 8 octants */
#define MOUSE_SPIN_MIN_DIST  90.0     /* minimum sensitivity-scaled travel in the window (rejects micro-jitter) */
#define MOUSE_SPIN_HOLD      0.25     /* s: real-time hold after trigger (plus B3's ~4-frame octant timer tail) */

typedef struct {
    double t, dtheta, dist;
} MouseSpinSample;

typedef struct {
    MouseSpinSample ring[MOUSE_SPIN_CAP];
    int head, n;
    double now, hold;
    double acc_x, acc_y;
    double prev_theta, last_seg_t, last_move_t;
    int has_prev, has_move;
} MouseSpin;

static inline double mouse_spin_wrap_pi(double a) {
    while (a > MOUSE_SPIN_PI) a -= 2.0 * MOUSE_SPIN_PI;
    while (a <= -MOUSE_SPIN_PI) a += 2.0 * MOUSE_SPIN_PI;
    return a;
}

static inline void mouse_spin_reset(MouseSpin *s) {
    memset(s, 0, sizeof *s);
}

static inline int mouse_spin_active(const MouseSpin *s) {
    return s->hold > 0.0;
}

/* Feed one raw mouse delta (dx, dy) over elapsed time dt (seconds), scaled by mouse_sensitivity (sens).
 * Returns 1 while a detected circular spin is active. */
static inline int mouse_spin_update(MouseSpin *s, double dx, double dy, double dt, float sens) {
    if (dt < 0.0) dt = 0.0;
    if (dt > 0.5) {
        s->now += dt;
        s->hold = 0.0;
        s->head = s->n = 0;
        s->acc_x = s->acc_y = 0.0;
        s->has_prev = s->has_move = 0;
        return 0;
    }
    s->now += dt;
    if (s->hold > 0.0) {
        s->hold -= dt;
        if (s->hold < 0.0) s->hold = 0.0;
    }
    while (s->n > 0 && s->now - s->ring[s->head].t > MOUSE_SPIN_WINDOW) {
        s->head = (s->head + 1) % MOUSE_SPIN_CAP;
        s->n--;
    }
    double sc = sens > 0.0f ? (double)sens : 1.0;
    double sx = dx * sc, sy = dy * sc;
    if (sx != 0.0 || sy != 0.0) {
        if (s->has_move && s->now - s->last_move_t > MOUSE_SPIN_IDLE) {
            s->acc_x = s->acc_y = 0.0;
            s->has_prev = 0;
        }
        s->has_move = 1;
        s->last_move_t = s->now;
        s->acc_x += sx;
        s->acc_y += sy;
        double len = hypot(s->acc_x, s->acc_y);
        if (len >= MOUSE_SPIN_MIN_SEG) {
            double theta = atan2(s->acc_y, s->acc_x);
            s->acc_x = s->acc_y = 0.0;
            if (s->has_prev && s->now - s->last_seg_t <= MOUSE_SPIN_IDLE) {
                double dtheta = mouse_spin_wrap_pi(theta - s->prev_theta);
                if (fabs(dtheta) > MOUSE_SPIN_MAX_TURN) {
                    s->head = s->n = 0;
                } else {
                    if (s->n == MOUSE_SPIN_CAP) {
                        s->head = (s->head + 1) % MOUSE_SPIN_CAP;
                        s->n--;
                    }
                    int tail = (s->head + s->n) % MOUSE_SPIN_CAP;
                    s->ring[tail].t = s->now;
                    s->ring[tail].dtheta = dtheta;
                    s->ring[tail].dist = len;
                    s->n++;
                }
            }
            s->prev_theta = theta;
            s->has_prev = 1;
            s->last_seg_t = s->now;
        }
    } else if (s->has_move && s->now - s->last_move_t > MOUSE_SPIN_IDLE) {
        s->acc_x = s->acc_y = 0.0;
        s->has_prev = 0;
    }

    double net = 0.0, dist = 0.0;
    for (int i = 0; i < s->n; i++) {
        const MouseSpinSample *e = &s->ring[(s->head + i) % MOUSE_SPIN_CAP];
        net += e->dtheta;
        dist += e->dist;
    }
    if (fabs(net) >= MOUSE_SPIN_THRESHOLD - 1e-4 && dist >= MOUSE_SPIN_MIN_DIST) {
        s->hold = MOUSE_SPIN_HOLD;
        s->head = s->n = 0; /* consume this circle; keep prev_theta so continuous circling re-arms cleanly */
    }
    return s->hold > 0.0;
}
#endif
