/* [witchtime] Circular mouse motion detector for 360-degree spin moves (Bullet Climax, weapon 360+P/K, Demon Slave spin),
 * spin QTEs (cutscene GIGATON, enemy Torture Attack MEGATON), and Hourglass wheels (issue 194, after Bayonetta 1 on PC).
 * Tracks signed angular winding of mouse velocity over a real-time sliding window so it behaves identically at any frame
 * rate (30..240+ fps), rejects back-and-forth camera flicks / linear pans / desk sensor jitter, and exposes signed direction
 * and per-update circular angle steps for MouseSpinPad. Define MOUSE_SPIN_PAD_ONLY before including to get only the
 * freestanding MouseSpinPad stepper (zero libm / libc calls, safe in game_shim_eh.c). */
#ifndef MOUSE_SPIN_H
#define MOUSE_SPIN_H
#include <stdint.h>

#define MOUSE_SPIN_OCT_MRAD  785      /* pi / 4 rad in milliradians (45 deg = 1 octant in f_710055a7ec) */
#define MOUSE_SPIN_TURN_MRAD 6283     /* 2 * pi rad in milliradians (cap queued rotation at 1 full turn) */

/* Freestanding virtual left-stick stepper for non-combat spin states (Cutscene QTE, Torture Attack QTE, Hourglass).
 * Uses the 8 octant centers (22.5 + k*45 deg, radius 1000) in Bayonetta 3's pad coordinate system (+X right, +Y down,
 * matching mouse screen coordinates) so each CW/CCW step lands dead center in f_710055a7ec's octants and fires clean
 * 90-degree cardinal edges (0x10000 L, 0x40000 U, 0x20000 R, 0x80000 D) for f_71007ac21c and f_710055bd94. */
typedef struct {
    int oct;       /* 0..7 CW octant index */
    int acc_mrad;  /* unconsumed signed milliradians queued from mouse circling */
    int prev_bit;  /* last cardinal LS bit emitted (0x10000..0x80000), or 0 when idle */
} MouseSpinPad;

static inline void mouse_spin_pad_reset(MouseSpinPad *p) {
    p->oct = 0;
    p->acc_mrad = 0;
    p->prev_bit = 0;
}

/* Advance virtual left stick by at most 1 octant (45 deg) per frame from queued signed mouse rotation.
 * spin_dir: +1 CW, -1 CCW, 0 inactive. Returns 1 while a virtual left stick should be injected into the pad copy. */
static inline int mouse_spin_pad_step(MouseSpinPad *p, int spin_dir, int delta_mrad,
                                      float *lx, float *ly, uint32_t *held_ls, uint32_t *pressed_ls) {
    static const float k_xy[8][2] = {
        { 923.8795f,  382.6834f}, /* 0: R-D ( 22.5 deg) -> f_710055a7ec oct 1, R */
        { 382.6834f,  923.8795f}, /* 1: D-R ( 67.5 deg) -> f_710055a7ec oct 0, D */
        {-382.6834f,  923.8795f}, /* 2: D-L (112.5 deg) -> f_710055a7ec oct 7, D */
        {-923.8795f,  382.6834f}, /* 3: L-D (157.5 deg) -> f_710055a7ec oct 6, L */
        {-923.8795f, -382.6834f}, /* 4: L-U (202.5 deg) -> f_710055a7ec oct 5, L */
        {-382.6834f, -923.8795f}, /* 5: U-L (247.5 deg) -> f_710055a7ec oct 4, U */
        { 382.6834f, -923.8795f}, /* 6: U-R (292.5 deg) -> f_710055a7ec oct 3, U */
        { 923.8795f, -382.6834f}, /* 7: R-U (337.5 deg) -> f_710055a7ec oct 2, R */
    };
    static const uint32_t k_bit[8] = {
        0x20000u, /* R */
        0x80000u, /* D */
        0x80000u, /* D */
        0x10000u, /* L */
        0x10000u, /* L */
        0x40000u, /* U */
        0x40000u, /* U */
        0x20000u, /* R */
    };
    if (!spin_dir) {
        mouse_spin_pad_reset(p);
        return 0;
    }
    if ((spin_dir > 0 && p->acc_mrad < 0) || (spin_dir < 0 && p->acc_mrad > 0) ||
        (p->acc_mrad > 0 && delta_mrad < 0) || (p->acc_mrad < 0 && delta_mrad > 0))
        p->acc_mrad = 0; /* direction reversed: drop stale remainder of old direction */
    p->acc_mrad += delta_mrad;
    if (p->acc_mrad > MOUSE_SPIN_TURN_MRAD) p->acc_mrad = MOUSE_SPIN_TURN_MRAD;
    else if (p->acc_mrad < -MOUSE_SPIN_TURN_MRAD) p->acc_mrad = -MOUSE_SPIN_TURN_MRAD;

    if (p->acc_mrad >= MOUSE_SPIN_OCT_MRAD) {
        p->oct = (p->oct + 1) & 7;
        p->acc_mrad -= MOUSE_SPIN_OCT_MRAD;
    } else if (p->acc_mrad <= -MOUSE_SPIN_OCT_MRAD) {
        p->oct = (p->oct + 7) & 7;
        p->acc_mrad += MOUSE_SPIN_OCT_MRAD;
    }

    uint32_t bit = k_bit[p->oct];
    *lx = k_xy[p->oct][0];
    *ly = k_xy[p->oct][1];
    *held_ls = bit;
    *pressed_ls = (bit != (uint32_t)p->prev_bit) ? bit : 0u;
    p->prev_bit = (int)bit;
    return 1;
}

#ifndef MOUSE_SPIN_PAD_ONLY
#include <math.h>
#include <string.h>

#define MOUSE_SPIN_CAP         128
#define MOUSE_SPIN_PI          3.14159265358979323846
#define MOUSE_SPIN_MIN_SEG     10.0     /* sensitivity-scaled counts before committing a direction vector (suppresses 1-count integer jitter) */
#define MOUSE_SPIN_MAX_TURN    2.35     /* rad (~135 deg): sharper jumps are back-and-forth flicks, not circular sweeps */
#define MOUSE_SPIN_WINDOW      0.42     /* s: sliding window to complete a 270-degree turn (matches B3's 22..27 frames at 60 fps) */
#define MOUSE_SPIN_IDLE        0.14     /* s: pause length that breaks heading continuity between separate camera moves */
#define MOUSE_SPIN_THRESHOLD   4.71238898038468985769 /* 1.5 * pi (270 deg), matching 6 of 8 octants */
#define MOUSE_SPIN_CONT_THRESH 2.35619449019234492885 /* 0.75 * pi (135 deg): continuation refresh while already spinning */
#define MOUSE_SPIN_MIN_DIST    90.0     /* minimum sensitivity-scaled travel in the window (rejects micro-jitter) */
#define MOUSE_SPIN_CONT_DIST   45.0     /* minimum travel for continuation refresh */
#define MOUSE_SPIN_HOLD        0.25     /* s: real-time hold after trigger (plus B3's ~4-frame octant timer tail) */

typedef struct {
    double t, dtheta, dist;
} MouseSpinSample;

typedef struct {
    MouseSpinSample ring[MOUSE_SPIN_CAP];
    int head, n;
    double now, hold;
    double acc_x, acc_y;
    double prev_theta, last_seg_t, last_move_t;
    double step_rad; /* signed radians credited on the most recent mouse_spin_update call */
    int has_prev, has_move;
    int dir;         /* +1 CW (screen +x right, +y down), -1 CCW, 0 inactive */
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

static inline int mouse_spin_dir(const MouseSpin *s) {
    return s->hold > 0.0 ? s->dir : 0;
}

static inline double mouse_spin_step_rad(const MouseSpin *s) {
    return s->step_rad;
}

/* Feed one raw mouse delta (dx, dy) over elapsed time dt (seconds), scaled by mouse_sensitivity (sens).
 * Returns 1 while a detected circular spin is active. Call mouse_spin_dir() for CW (+1) / CCW (-1) and
 * mouse_spin_step_rad() for the signed circular rotation earned on this update (in radians). */
static inline int mouse_spin_update(MouseSpin *s, double dx, double dy, double dt, float sens) {
    s->step_rad = 0.0;
    if (dt < 0.0) dt = 0.0;
    if (dt > 0.5) {
        s->now += dt;
        s->hold = 0.0;
        s->dir = 0;
        s->head = s->n = 0;
        s->acc_x = s->acc_y = 0.0;
        s->has_prev = s->has_move = 0;
        return 0;
    }
    s->now += dt;
    if (s->hold > 0.0) {
        s->hold -= dt;
        if (s->hold <= 0.0) {
            s->hold = 0.0;
            s->dir = 0;
        }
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
                    /* While already spinning, credit same-direction segments immediately for smooth QTE/Hourglass response. */
                    if (s->hold > 0.0 && s->dir != 0 && dtheta * (double)s->dir > 0.0)
                        s->step_rad += dtheta;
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
    if (s->hold > 0.0 && s->dir != 0) {
        if (net * (double)s->dir >= MOUSE_SPIN_CONT_THRESH - 1e-4 && dist >= MOUSE_SPIN_CONT_DIST) {
            /* Continued circling in the same direction: refresh hold without re-crediting already-streamed segments. */
            s->hold = MOUSE_SPIN_HOLD;
            s->head = s->n = 0;
        } else if (-net * (double)s->dir >= MOUSE_SPIN_THRESHOLD - 1e-4 && dist >= MOUSE_SPIN_MIN_DIST) {
            /* Reversed into a full circle the other way: flip direction and credit the accumulated reverse circle. */
            s->dir = -s->dir;
            s->hold = MOUSE_SPIN_HOLD;
            s->step_rad += net;
            s->head = s->n = 0;
        }
    } else if (fabs(net) >= MOUSE_SPIN_THRESHOLD - 1e-4 && dist >= MOUSE_SPIN_MIN_DIST) {
        s->dir = net > 0.0 ? 1 : -1;
        s->hold = MOUSE_SPIN_HOLD;
        s->step_rad += net; /* credit the triggering 270-degree circle immediately */
        s->head = s->n = 0; /* consume this circle; keep prev_theta so continuous circling re-arms cleanly */
    }
    return s->hold > 0.0;
}
#endif /* !MOUSE_SPIN_PAD_ONLY */
#endif
