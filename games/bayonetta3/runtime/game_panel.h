/* Witch Time's look of the settings panel and the first-start screen (Affogato's pcmenu.c includes this in place of its own look
 * and draws the rows, tabs and texts with it): a pearl ground with an indigo runic stripe on its edge, the chosen row a violet
 * glow and a clockwork wheel turning behind the rows; the first-start screen has the wheel in lilac on indigo, with hands that
 * tell the PC's time. The launcher's look too (../launcher/ui/witch.rcss). Everything is laid out for 1280 x 720 and scaled by s.
 * Marcellus: SIL OFL 1.1, third_party/OFL-Marcellus.txt. */
#include <time.h>
#include "svg_rast.h"
static const unsigned char k_font_head[] = {
#embed "third_party/Marcellus-pcmenu.ttf"
};
static stbtt_fontinfo g_f_head;
static int panel_fonts(void) { return stbtt_InitFont(&g_f_head, k_font_head, stbtt_GetFontOffsetForIndex(k_font_head, 0)); }
#define PANEL_HEAD (&g_f_head)
#define PANEL_LABEL(sel) (&g_f_ui)
#define PANEL_LEFT 52
#define PANEL_LABEL_X 16
#define PANEL_ROWS_SLIDE 1
static const Rgb C_PEARL = {242, 237, 238}, C_PEARL_LO = {218, 209, 211}, C_INK = {46, 32, 36}, C_MUTE = {104, 88, 93},
                 C_INDIGO = {40, 22, 27}, C_INDIGO0 = {28, 15, 18}, C_INDIGO1 = {54, 27, 34}, C_INDIGO2 = {66, 33, 42}, C_STRIPE0 = {72, 33, 43}, C_STRIPE1 = {98, 45, 58},
                 C_VIOLET = {208, 73, 106}, C_VIOLET0 = {196, 60, 90}, C_LAV = {236, 144, 166}, C_LAV2 = {230, 117, 143}, C_LILAC = {247, 204, 215},
                 C_WHITE = {255, 255, 255}, C_RED = {75, 51, 229}, C_BAND = {32, 18, 22}, C_FOOT = {222, 212, 214}, C_FOOT_DK = {44, 22, 28};
/* what pcmenu.c calls them */
#define C_TEXT         C_INK
#define C_MUTED        C_MUTE
#define C_ACCENT       C_VIOLET
#define C_PANEL        C_PEARL
#define C_BORDER       C_LAV
#define C_ROW_SEL      C_LAV2
#define C_TAB_ON       C_INK
#define C_SEL_TEXT     C_WHITE
#define C_SEL_VALUE    C_WHITE
#define C_SEL_MUTED    C_PEARL_LO
#define C_SEL_KEY2     C_LILAC
#define C_SEL_LINE     C_WHITE
#define C_SEL_LINE_CAP C_RED
#define C_NOTE         C_VIOLET0
#define TAN22 0.4040f                                      /* the first-start screen's diagonal: 22 degrees from the vertical */
static void hgrad(int x, int y, int w, int h, Rgb a, Rgb b) { for (int i = 0; i < w; i++) rect(x + i, y, 1, h, mix(a, b, (float)i / (w > 1 ? w - 1 : 1)), 1); }
static void hgrad_a(int x, int y, int w, int h, Rgb a, Rgb b, float a0, float a1) {      /* with the alpha fading too */
    for (int i = 0; i < w; i++) { float t = (float)i / (w > 1 ? w - 1 : 1); rect(x + i, y, 1, h, mix(a, b, t), a0 + (a1 - a0) * t); }
}
/* a parallelogram leaning 22 degrees, skewed about its bottom left corner (row j of h is shifted right by (h - j) * TAN22),
 * filled left to right with c0 -> c1 -> c2 (c1 at t1) and the alpha a0 -> a2 */
static void para(float x, float y, float w, float h, Rgb c0, Rgb c1, Rgb c2, float t1, float a0, float a2) {
    for (int j = (int)y; j < (int)(y + h); j++) {
        float off = (y + h - j) * TAN22, x0 = x + off;
        int i0 = (int)floorf(x0), i1 = (int)ceilf(x0 + w);
        for (int i = i0; i < i1; i++) {
            float t = (i + 0.5f - x0) / w, cov = 1;
            if (t < 0 || t > 1) { cov = t < 0 ? 1 + t * w : 1 - (t - 1) * w; if (cov <= 0) continue; t = t < 0 ? 0 : 1; }      /* the slanted ends smoothed */
            Rgb c = t < t1 ? mix(c0, c1, t1 > 0 ? t / t1 : 1) : mix(c1, c2, t1 < 1 ? (t - t1) / (1 - t1) : 1);
            put(i, j, c, (a0 + (a2 - a0) * t) * cov);
        }
    }
}
static void slant_line(float x_top, int H, float w, Rgb c, float a) {      /* a thin line down the diagonal */
    for (int j = 0; j < H; j++) { float x = x_top + j * TAN22; int i = (int)floorf(x); float f = x - i; put(i, j, c, a * (1 - f) * w); put(i + 1, j, c, a * f * w); if (w > 1) for (int k = 1; k < (int)w; k++) put(i + k, j, c, a); }
}
/* ---- the art (runtime/art): 8-bit BMPs whose palette carries alpha in its fourth byte (colours premultiplied), and
 * SVGs rasterized into premultiplied BGRA (the two hands). The wheel in pearl-side grey and indigo-side lilac, the hands, the stripe. ---- */
typedef struct { int w, h, stride; const uint8_t *pal, *px; const uint8_t *bgra; int bx0, by0, bx1, by1; } Art;      /* px: bottom row first (BMP); bgra: top row first (SVG); b: alpha box */
static Art art_load(const unsigned char *b, size_t n) {
    Art a = {0};
    if (n < 54 + 1024 || b[0] != 'B' || b[1] != 'M') return a;
    uint32_t hs = b[14] | b[15] << 8 | b[16] << 16 | (uint32_t)b[17] << 24, off = b[10] | b[11] << 8 | b[12] << 16 | (uint32_t)b[13] << 24;
    a.w = (int)(b[18] | b[19] << 8 | b[20] << 16 | (uint32_t)b[21] << 24); a.h = (int)(b[22] | b[23] << 8 | b[24] << 16 | (uint32_t)b[25] << 24);
    a.stride = (a.w + 3) & ~3; a.pal = b + 14 + hs; a.px = b + off;
    if (a.w <= 0 || a.h <= 0 || off + (size_t)a.stride * a.h > n) a.w = 0;
    a.bx0 = a.w; a.by0 = a.h; a.bx1 = a.by1 = 0;
    for (int y = 0; y < a.h; y++) for (int x = 0; x < a.w; x++)
        if (a.pal[(size_t)a.px[(size_t)(a.h - 1 - y) * a.stride + x] * 4 + 3]) { if (x < a.bx0) a.bx0 = x; if (y < a.by0) a.by0 = y; if (x + 1 > a.bx1) a.bx1 = x + 1; if (y + 1 > a.by1) a.by1 = y + 1; }
    if (a.bx1 <= a.bx0) a.w = 0;
    return a;
}
static Art art_load_svg(const unsigned char *b, size_t n, int target_h) {
    Art a = {0};
    uint8_t *px = svg_rasterize(b, n, target_h, 1.0f, 1, &a.w, &a.h);
    if (!px) return a;
    a.bgra = px;
    a.bx0 = a.w; a.by0 = a.h; a.bx1 = a.by1 = 0;
    for (int y = 0; y < a.h; y++) for (int x = 0; x < a.w; x++)
        if (px[((size_t)y * a.w + x) * 4 + 3]) { if (x < a.bx0) a.bx0 = x; if (y < a.by0) a.by0 = y; if (x + 1 > a.bx1) a.bx1 = x + 1; if (y + 1 > a.by1) a.by1 = y + 1; }
    if (a.bx1 <= a.bx0) { free(px); a.bgra = NULL; a.w = a.h = 0; }
    return a;
}
static const uint8_t k_clear[4];
static inline const uint8_t *art_entry(const Art *a, int x, int y) {    /* premultiplied BGRA of a texel; clear outside */
    if (x < 0 || y < 0 || x >= a->w || y >= a->h) return k_clear;
    if (a->bgra) return a->bgra + ((size_t)y * a->w + x) * 4;
    return a->pal + (size_t)a->px[(size_t)(a->h - 1 - y) * a->stride + x] * 4;
}
static inline void art_sample(const Art *a, float u, float v, float out[4]) {  /* bilinear at source coordinates (u, v) */
    float fu = u - 0.5f, fv = v - 0.5f;
    int x = (int)floorf(fu), y = (int)floorf(fv);
    float fx = fu - x, fy = fv - y;
    const uint8_t *e00 = art_entry(a, x, y), *e10 = art_entry(a, x + 1, y), *e01 = art_entry(a, x, y + 1), *e11 = art_entry(a, x + 1, y + 1);
    if (!(e00[3] | e10[3] | e01[3] | e11[3])) { out[3] = 0; return; }   /* nothing here: most of a gear's box, a hand's */
    float w00 = (1 - fx) * (1 - fy), w10 = fx * (1 - fy), w01 = (1 - fx) * fy, w11 = fx * fy;
    for (int k = 0; k < 4; k++) out[k] = e00[k] * w00 + e10[k] * w10 + e01[k] * w01 + e11[k] * w11;
}
static void put_pre(int x, int y, const float c[4], float a) {          /* premultiplied source over the opaque panel */
    if (x < 0 || y < 0 || x >= g_pw || y >= g_ph) return;
    if (g_to) { layer_blend(x, y, c[0] * a, c[1] * a, c[2] * a, c[3] * a / 255.0f); return; }
    uint8_t *p = g_px + ((size_t)y * g_pw + x) * 4;
    float k = 1 - c[3] * a / 255.0f;
    p[0] = (uint8_t)(p[0] * k + c[0] * a + 0.5f); p[1] = (uint8_t)(p[1] * k + c[1] * a + 0.5f); p[2] = (uint8_t)(p[2] * k + c[2] * a + 0.5f);
}
/* the picture fitted to the box (x, y, w, h), turned by `deg` about the box's centre, at the opacity `alpha`, right of `left` */
static float g_ann0, g_ann1;                               /* set: only the ring between these fractions of the box's half is drawn */
static void art_blit(const Art *a, float x, float y, float w, float h, float alpha, float deg, float left) {
    if (!a->w) return;
    float cx = x + w / 2, cy = y + h / 2, cs = cosf(deg * 3.14159265f / 180), sn = sinf(deg * 3.14159265f / 180), sx = a->w / w, sy = a->h / h;
    /* the window's box of the picture's alpha box, turned */
    float bx[2] = {x + a->bx0 / sx, x + a->bx1 / sx}, by[2] = {y + a->by0 / sy, y + a->by1 / sy}, fx0 = 1e9f, fy0 = 1e9f, fx1 = -1e9f, fy1 = -1e9f;
    for (int k = 0; k < 4; k++) {
        float dx = bx[k & 1] - cx, dy = by[k >> 1] - cy, rx = cx + dx * cs - dy * sn, ry = cy + dx * sn + dy * cs;
        if (rx < fx0) fx0 = rx; if (rx > fx1) fx1 = rx; if (ry < fy0) fy0 = ry; if (ry > fy1) fy1 = ry;
    }
    int x0 = (int)floorf(fx0) - 1, y0 = (int)floorf(fy0) - 1, x1 = (int)ceilf(fx1) + 1, y1 = (int)ceilf(fy1) + 1;
    if (x0 < left) x0 = (int)left; if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > g_pw) x1 = g_pw; if (y1 > g_ph) y1 = g_ph;
    float r0 = g_ann0 * w / 2, r1 = g_ann1 * w / 2;
    for (int j = y0; j < y1; j++) {
        for (int i = x0; i < x1; i++) {
            float dx = i + 0.5f - cx, dy = j + 0.5f - cy;
            if (g_ann1 > 0) { float rr = dx * dx + dy * dy; if (rr < r0 * r0 || rr > r1 * r1) continue; }
            float u = (dx * cs + dy * sn + w / 2) * sx, v = (-dx * sn + dy * cs + h / 2) * sy, c[4];
            if (u < 0 || v < 0 || u >= a->w || v >= a->h) continue;
            art_sample(a, u, v, c);
            if (c[3] > 0) put_pre(i, j, c, alpha);
        }
    }
}
/* the runic stripe: the text picture down the band (x_top, w) over the window's height; lean: the band slants (TAN22), else it is upright */
static void stripe_text(const Art *a, float x_top, float w, int H, float lean) {
    if (!a->w) return;
    for (int j = 0; j < H; j++) {
        float e = x_top + j * lean;
        for (int i = (int)e; i < (int)(e + w) + 1; i++) {
            float u = (i + 0.5f - e) / w * a->w, v = (float)j / H * a->h, c[4];
            if (u < 0 || u >= a->w) continue;
            art_sample(a, u, v, c);
            if (c[3] > 0) put_pre(i, j, c, 1);
        }
    }
}
/* the wheel in the design page's layers: two rings, the base, three gears, the hub; a light set and a dark one */
static const unsigned char k_wl_ring1[] = {
#embed "art/wheel-ring1.bmp"
};
static const unsigned char k_wl_ring2[] = {
#embed "art/wheel-ring2.bmp"
};
static const unsigned char k_wl_base[] = {
#embed "art/wheel-base.bmp"
};
static const unsigned char k_wl_gear1[] = {
#embed "art/wheel-gear1.bmp"
};
static const unsigned char k_wl_gear2[] = {
#embed "art/wheel-gear2.bmp"
};
static const unsigned char k_wl_gear3[] = {
#embed "art/wheel-gear3.bmp"
};
static const unsigned char k_wl_top[] = {
#embed "art/wheel-top.bmp"
};
static const unsigned char k_wd_ring1[] = {
#embed "art/wheel-dark-ring1.bmp"
};
static const unsigned char k_wd_ring2[] = {
#embed "art/wheel-dark-ring2.bmp"
};
static const unsigned char k_wd_base[] = {
#embed "art/wheel-dark-base.bmp"
};
static const unsigned char k_wd_gear1[] = {
#embed "art/wheel-dark-gear1.bmp"
};
static const unsigned char k_wd_gear2[] = {
#embed "art/wheel-dark-gear2.bmp"
};
static const unsigned char k_wd_gear3[] = {
#embed "art/wheel-dark-gear3.bmp"
};
static const unsigned char k_wd_top[] = {
#embed "art/wheel-dark-top.bmp"
};
static const unsigned char k_art_hand_minute[] = {
#embed "art/hand-minute.svg"
};
static const unsigned char k_art_hand_hour[] = {
#embed "art/hand-hour.svg"
};
static const unsigned char k_art_stripe[] = {
#embed "art/stripe.bmp"
};
typedef struct { Art ring1, ring2, base, gear1, gear2, gear3, top; } Wheel;
static Wheel g_wheel, g_wheel_dark;
static Art g_hand_minute, g_hand_hour, g_stripe;
static void art_init(void) {
    if (g_wheel.base.w) return;
#define LOAD(dst, src) dst = art_load(src, sizeof src)
    LOAD(g_wheel.ring1, k_wl_ring1); LOAD(g_wheel.ring2, k_wl_ring2); LOAD(g_wheel.base, k_wl_base); LOAD(g_wheel.top, k_wl_top);
    LOAD(g_wheel.gear1, k_wl_gear1); LOAD(g_wheel.gear2, k_wl_gear2); LOAD(g_wheel.gear3, k_wl_gear3);
    LOAD(g_wheel_dark.ring1, k_wd_ring1); LOAD(g_wheel_dark.ring2, k_wd_ring2); LOAD(g_wheel_dark.base, k_wd_base); LOAD(g_wheel_dark.top, k_wd_top);
    LOAD(g_wheel_dark.gear1, k_wd_gear1); LOAD(g_wheel_dark.gear2, k_wd_gear2); LOAD(g_wheel_dark.gear3, k_wd_gear3);
#undef LOAD
    g_hand_minute = art_load_svg(k_art_hand_minute, sizeof k_art_hand_minute, 1920);
    g_hand_hour = art_load_svg(k_art_hand_hour, sizeof k_art_hand_hour, 1920);
    g_stripe = art_load(k_art_stripe, sizeof k_art_stripe);
}
/* the pictures the GPU draws every frame (GAME_PANEL_ART): each wheel's turning parts and its hub, and the two hands */
static const Art *const k_art[GAME_PANEL_ART] = {&g_wheel.ring1, &g_wheel.ring2, &g_wheel.gear1, &g_wheel.gear2, &g_wheel.gear3, &g_wheel.top,
    &g_wheel_dark.ring1, &g_wheel_dark.ring2, &g_wheel_dark.gear1, &g_wheel_dark.gear2, &g_wheel_dark.gear3, &g_wheel_dark.top, &g_hand_minute, &g_hand_hour};
static void *panel_art_pixels(int id, int *w, int *h) {
    art_init();
    const Art *a = k_art[id];
    uint8_t *px = a->w ? malloc((size_t)a->w * a->h * 4) : NULL;
    if (!px) return NULL;
    for (int y = 0; y < a->h; y++) for (int x = 0; x < a->w; x++) memcpy(px + ((size_t)y * a->w + x) * 4, art_entry(a, x, y), 4);
    *w = a->w; *h = a->h;
    return px;
}
/* a part of the scene: into the list for the GPU (g_emit), else drawn here, where it stands */
static PcmSprite *g_emit; static int g_emit_n, g_emit_max;
static void part(const Art *a, float x, float y, float w, float h, float alpha, float deg, float left) {
    if (!g_emit) { art_blit(a, x, y, w, h, alpha, deg, left); return; }
    int id = 0;
    while (id < GAME_PANEL_ART && k_art[id] != a) id++;
    if (id == GAME_PANEL_ART || !a->w || g_emit_n >= g_emit_max) return;
    PcmSprite e = {id, x, y, w, h, deg, alpha, g_ann0, g_ann1, left, 1, NOCLIP, 0, 0, 0};
    g_emit[g_emit_n++] = e;
}
/* The wheel of radius R at (cx, cy), as the launcher's: its base is in the ground; the rings turn once in 120 s (the inner one the
 * other way, in 160 s), the gears in 10 s and 14 s about their own centres, and the hub covers them. The gears' centres and size
 * are fractions of the 800 px drawing. left: nothing is drawn left of it (NOCLIP: everywhere). */
static void wheel_turn(const Wheel *w, float cx, float cy, float R, float alpha, float hub, float left) {
    double t = g_emit ? (double)(GetTickCount64() % 3600000ull) / 1000.0 : 0;      /* (the turns divide an hour) */
    float deg = (float)fmod(t * 3, 360), deg2 = (float)fmod(t * 360 / 160, 360), dg1 = (float)fmod(t * 36, 360), dg2 = (float)fmod(t * 360 / 14, 360);
    g_ann0 = 0.78f; g_ann1 = 0.985f; part(&w->ring1, cx - R, cy - R, 2 * R, 2 * R, alpha, deg, left);
    g_ann0 = 0.61f; g_ann1 = 0.73f; part(&w->ring2, cx - R, cy - R, 2 * R, 2 * R, alpha, -deg2, left);
    g_ann0 = g_ann1 = 0;
    static const float gc[3][2] = {{0.3726f, 0.3481f}, {0.6274f, 0.6519f}, {0.7254f, 0.4608f}};
    const Art *g[3] = {&w->gear1, &w->gear2, &w->gear3};
    float gs = 0.2f * 2 * R;
    for (int k = 0; k < 3; k++) part(g[k], cx - R + gc[k][0] * 2 * R - gs / 2, cy - R + gc[k][1] * 2 * R - gs / 2, gs, gs, alpha, k == 0 ? -dg1 : dg2, left);
    part(&w->top, cx - R, cy - R, 2 * R, 2 * R, hub, 0, left);
}
static void wheel_hands(float cx, float cy, float R, float alpha) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    float m = tm ? tm->tm_min + tm->tm_sec / 60.0f : 0, h = tm ? (tm->tm_hour % 12) + m / 60 : 0, hb = 2 * R;
    if (g_hand_hour.h) { float hw = hb * g_hand_hour.w / g_hand_hour.h; part(&g_hand_hour, cx - hw / 2, cy - hb / 2, hw, hb, alpha, h * 30, NOCLIP); }
    if (g_hand_minute.h) { float mw = hb * g_hand_minute.w / g_hand_minute.h; part(&g_hand_minute, cx - mw / 2, cy - hb / 2, mw, hb, alpha, m * 6, NOCLIP); }
}
/* the panel's wheel, behind the rows */
static void panel_wheel(int W, int H, float s, float dx, float left) { wheel_turn(&g_wheel, W - 300 * s + dx, H * 0.5f, 360 * s, 0.34f, 0.34f, left); }
static void prep_wheel(float s) { wheel_turn(&g_wheel_dark, 760 * s, 330 * s, 300 * s, 0.75f, 0.28f, NOCLIP); wheel_hands(760 * s, 330 * s, 300 * s, 0.65f); }
static int panel_art(int kind, int W, int H, float s, float dx, float edge, PcmSprite *out, int max) {
    g_emit = out; g_emit_n = 0; g_emit_max = max;
    if (kind == 3) prep_wheel(s); else panel_wheel(W, H, s, dx, edge + dx);
    g_emit = NULL;
    return g_emit_n;
}

static void panel_ground(int W, int H, float s, float edge) {      /* left of the edge: only seen when the panel cannot be laid over the game */
    int ex = (int)edge, sw = (int)(28 * s);
    art_init();
    rect(0, 0, ex, H, C_INDIGO0, 1);
    for (int y = 0; y < H; y++) rect(ex, y, W - ex, 1, mix(C_PEARL, C_PEARL_LO, (float)y / H), 1);
    soft_disc(W - 260 * s, H * 0.45f, H * 0.6f, C_WHITE, 0.9f);
    if (ex > 0) rect(0, 0, ex, H, C_INDIGO0, 1);           /* (what the glow put there) */
    art_blit(&g_wheel.base, W - 660 * s, H * 0.5f - 360 * s, 720 * s, 720 * s, 0.34f, 0, edge);
    if (!g_gpu) panel_wheel(W, H, s, 0, edge);
    hgrad(ex, 0, sw, H, C_STRIPE0, C_STRIPE1);
    stripe_text(&g_stripe, edge, (float)sw, H, 0);
    rect(ex + sw + (int)(6 * s), 0, 1, H, C_INK, 0.35f); rect(ex + sw + (int)(10 * s), 0, 1, H, C_INK, 0.35f);
}
static void panel_sel(float left, float y, float width, float rowh, float s, int cap, int row) {      /* under the chosen row; cap: it waits for a key */
    (void)s; (void)row;
    int w1 = (int)(width * 0.55f);
    hgrad_a((int)left, (int)y, w1, (int)rowh, cap ? C_INDIGO1 : C_VIOLET0, cap ? C_STRIPE1 : C_VIOLET, 1, 1);
    hgrad_a((int)left + w1, (int)y, (int)width - w1, (int)rowh, cap ? C_STRIPE1 : C_VIOLET, cap ? C_STRIPE1 : C_LAV2, 1, 1);
}
static void panel_row(float left, float y, float width, float rowh, float s) {      /* under the other rows */
    (void)s;
    hgrad_a((int)left, (int)y + (int)rowh - 1, (int)width, 1, C_INK, C_INK, 0.28f, 0);
}
static void panel_foot(int ex, int W, int H, float band_y, float s) {      /* under the help text and the button hints */
    int x = ex + (int)(28 * s);
    rect(x, (int)band_y, W - x, (int)(54 * s), C_FOOT, 0.86f);
    rect(x, (int)band_y, W - x, 1, C_VIOLET, 0.35f);
    for (int j = (int)(H - 64 * s); j < H; j++) rect(x, j, W - x, 1, mix(C_FOOT, C_INK, 0.06f * (j - (H - 64 * s)) / (64 * s)), 0.94f);
}

/* The first-start screen (nvn_vk_draw.c prep_first_hold): the game is held at its first frame while every shader is
 * prepared; the render thread sets the numbers here about ten times a second and copies the panel over the frame. The
 * ground, the wheel and the words are drawn once a size (g_bg) and the numbers over a copy of it. */
static void draw_prep(int W, int H) {
    float s = scale_of(W, H);
    art_init();
    alloc_panel(W, H);
    if (!g_px) return;
    g_rect[0] = 0; g_rect[1] = 0; g_rect[2] = W; g_rect[3] = H;
    if (g_bg && (g_bg_w != W || g_bg_h != H)) { free(g_bg); g_bg = NULL; }
    if (!g_bg) {
        const Rgb c_in = {66, 33, 42}, c_mid = {31, 16, 21}, c_out = {20, 9, 12};
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {      /* the dark ground, lit a little behind the wheel */
            float dx = (x + 0.5f - 0.62f * W) / (0.55f * W), dy = (y + 0.5f - 0.48f * H) / (0.7f * H), d = sqrtf(dx * dx + dy * dy);
            put(x, y, d < 0.55f ? mix(c_in, c_mid, d / 0.55f) : mix(c_mid, c_out, d > 1 ? 1 : (d - 0.55f) / 0.45f), 1);
        }
        art_blit(&g_wheel_dark.base, 460 * s, 30 * s, 600 * s, 600 * s, 0.65f, 0, NOCLIP);
        soft_disc(760 * s, 330 * s, 125 * s, c_mid, 0.58f);      /* tame the bright white centre bloom behind the hub */
        float x_top = W - 200 * s;                             /* the pearl panel at the right, its stripe and rules */
        for (int j = 0; j < H; j++) { float e = x_top + j * TAN22; int i0 = (int)e; for (int i = i0; i < W; i++) put(i, j, mix(C_PEARL, C_PEARL_LO, (float)(i - i0) / (W - x_top)), i == i0 ? 1 - (e - i0) : 1); }
        for (int j = 0; j < H; j++) { float e = x_top - 40 * s + j * TAN22; hgrad((int)e, j, (int)(40 * s) + 1, 1, C_STRIPE0, C_STRIPE1); }
        stripe_text(&g_stripe, x_top - 40 * s, 40 * s, H, TAN22);
        slant_line(x_top + 18 * s, H, 1, C_LILAC, 0.35f); slant_line(x_top + 23 * s, H, 1, C_LILAC, 0.35f);
        /* the plate and the title */
        hgrad_a(0, (int)(30 * s), (int)(420 * s), (int)(44 * s), C_INDIGO0, C_INDIGO, 1, 0);
        float px = 14 * s, x = 44 * s;
        int pb = (int)(30 * s + 44 * s * 0.66f);
        x = text(&g_f_ui, x, pb, "WITCH TIME", px, C_LILAC, 3 * s) + 12 * s;
        { float r = 4 * s, cx = x + r, cy = pb - px * 0.33f; for (int j = (int)(cy - r - 1); j <= (int)(cy + r + 1); j++) for (int i = (int)(cx - r - 1); i <= (int)(cx + r + 1); i++) { float d = fabsf(i + 0.5f - cx) + fabsf(j + 0.5f - cy), a = r - d + 0.5f, b = d - (r - 1.2f * s) + 0.5f; a = a < b ? a : b; put(i, j, C_LILAC, a > 1 ? 1 : a); } x += 2 * r + 12 * s; }
        text(&g_f_uib, x, pb, "FIRST START", 22 * s, C_WHITE, 3 * s);
        float ttl = 54 * s;
        text(&g_f_head, 72 * s, (int)(150 * s + ttl * 0.78f), "Preparing shaders", ttl, C_WHITE, 0);
        hgrad_a((int)(72 * s), (int)(150 * s + ttl * 1.05f), (int)(260 * s), 1, C_LAV, C_LAV, 1, 0.1f);
        text(&g_f_ui, 72 * s, (int)(572 * s + 14 * s), "FIRST START ONLY  \xC2\xB7  CLOSING THE WINDOW KEEPS WHAT IS DONE", 14 * s, C_LILAC, 2 * s);
        for (int j = 0; j < (int)(74 * s); j++) rect(0, (int)(H - 74 * s) + j, W, 1, mix(C_FOOT_DK, C_INDIGO0, j / (74 * s)), 0.94f);
        text(&g_f_ui, 60 * s, (int)(H - 30 * s), g_prep.info, 15 * s, C_LILAC, 1 * s);
        if (!g_gpu) prep_wheel(s);
        g_bg = malloc((size_t)W * H * 4); g_bg_w = W; g_bg_h = H;
        if (g_bg) memcpy(g_bg, g_px, (size_t)W * H * 4);
    } else memcpy(g_px, g_bg, (size_t)W * H * 4);
    /* the numbers */
    char t[64];
    float big = 84 * s, x = 72 * s;
    int pb = (int)(430 * s + big * 0.78f);
    snprintf(t, sizeof t, "%d", g_prep.pct);
    x = text(&g_f_head, x, pb, t, big, C_WHITE, 0);
    x = text(&g_f_head, x + 2 * s, pb, "%", 36 * s, C_LILAC, 0) + 18 * s;
    if (g_prep.reading) snprintf(t, sizeof t, "reading the game data");
    else snprintf(t, sizeof t, "%lld of about %lld stages", g_prep.done, g_prep.total);
    text(&g_f_ui, x, pb - (int)(24 * s), t, 18 * s, C_LILAC, 1 * s);
    if (g_prep.eta >= 0) snprintf(t, sizeof t, "about %d:%02d left", g_prep.eta / 60, g_prep.eta % 60); else snprintf(t, sizeof t, "working out the time left");
    text(&g_f_ui, x, pb, t, 18 * s, C_LILAC, 1 * s);
    para(72 * s, 548 * s, 560 * s, 10 * s, C_LILAC, C_LILAC, C_LILAC, 0.5f, 0.18f, 0.18f);
    float f = g_prep.pct / 100.0f;
    if (f > 0.005f) para(72 * s, 548 * s, 560 * s * f, 10 * s, C_VIOLET0, C_LAV2, C_LAV, 0.6f, 1, 1);
}
