/* [witchtime] Bayonetta 3's material patch for path tracing. Self-contained: no MxOut, no H, so tools/ptcheck.c
 * includes it as it is and checks it offline against the player's own shader set (docs/STATUS.md).
 *
 * Every lit B3 material (PS_FP_*) has one pure-diffuse light source and multiplies it by the diffuse albedo at one
 * statement per channel:
 *   mode D (dynamic): the IBL diffuse, a textureLod of the unit 5 cube whose result reaches c5[7] or 1/pi;
 *   mode B (baked): a unit 1 lightmap read on UV1 (in_attr0.zw), times the albedo, with no IBL diffuse.
 * The patch wraps the light operand of those three multiplies, (F(rX)) -> (rt_eD(<c>u, F(rX))) or rt_eB, so the traced
 * light (unit 31, E) takes the place of the game's diffuse light while specular, emission, AO, grade and fog stay the
 * game's. Where E holds no data (alpha < 0, the 1x1 dummy), both functions return the game's own value.
 *
 * The rule works on the text mx_translate writes (one statement per line, registers rN, "{ float f = (F(rA)) * (F(rB));
 * rD = U(f); }"): it parses written / read registers per line and follows the three channels of a sample forward
 * ("slice"). No regular expressions; all patterns are fixed text and r<digits> scans. Ported from an offline proof in
 * Python, which patched 1,696 mode D + 639 mode B of the 2,758 PS_FP variants; tools/ptcheck.c showed the port wraps the
 * same lines of every stage. A stage that does not match is left alone (returns 0): it keeps the game's lighting. */
#ifndef NVN_VK_GAME_RT_PATCH_H
#define NVN_VK_GAME_RT_PATCH_H
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GAME_RT_PATCH_VER 2      /* part of the stage hash: bump on every change of the emitted text (the SPIR-V cache is on disk) */

typedef struct { const char *s; int len, d0, nd, s0, ns; char pred; } RpLine;      /* a line, the registers it writes (d) and reads (s) */
typedef struct { RpLine *L; int nl, nreg, *pool; } RpCtx;
typedef struct { int j[3], x[3], p[3]; } RpMul;                                  /* per channel: the albedo multiply's line, light operand, partner */

static int rp_word(char c) { return isalnum((unsigned char)c) || c == '_'; }
static int rp_has(const RpLine *l, const char *k) {
    size_t n = strlen(k);
    for (int i = 0; i + (int)n <= l->len; i++) if (!memcmp(l->s + i, k, n)) return 1;
    return 0;
}
/* "r<digits>" at s[i] as a whole word: its number, and *e = the index after it; -1 if none */
static int rp_reg_at(const char *s, int len, int i, int *e) {
    if (s[i] != 'r' || (i > 0 && rp_word(s[i - 1])) || i + 1 >= len || !isdigit((unsigned char)s[i + 1])) return -1;
    int k = i + 1, v = 0;
    while (k < len && isdigit((unsigned char)s[k])) { if (v < 1000000) v = v * 10 + (s[k] - '0'); k++; }
    if (k < len && rp_word(s[k])) return -1;
    *e = k;
    return v;
}
static int rp_in(const RpCtx *c, int i, int r, int w) {        /* does line i write (w) / read (!w) register r */
    const RpLine *l = &c->L[i];
    const int *a = c->pool + (w ? l->d0 : l->s0);
    for (int k = 0, n = w ? l->nd : l->ns; k < n; k++) if (a[k] == r) return 1;
    return 0;
}

/* lines and registers; 0 if the text has no "void main() {" line or a register number out of range */
static int rp_parse(RpCtx *c, const char *t, int *main_line) {
    int nl = 1, nr = 0;
    for (const char *p = t; *p; p++) { if (*p == '\n') nl++; if (*p == 'r') nr++; }
    c->L = calloc((size_t)nl, sizeof *c->L); c->pool = malloc(sizeof(int) * (size_t)(nr + 1)); c->nl = nl; c->nreg = 0;
    if (!c->L || !c->pool) return 0;
    *main_line = -1;
    int np = 0;
    const char *p = t;
    for (int i = 0; i < nl; i++) {
        const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        RpLine *l = &c->L[i]; l->s = p; l->len = (int)(e - p);
        const char *q = p; while (q < e && isspace((unsigned char)*q)) q++;
        l->pred = e - q >= 4 && !memcmp(q, "if (", 4);
        if (l->len == 13 && !memcmp(p, "void main() {", 13) && *main_line < 0) *main_line = i;
        for (int pass = 1; pass >= 0; pass--) {          /* writes first, then reads, each a set in the pool (a register-list declaration has 100+) */
            int *a = c->pool + np, n = 0;
            for (int k = 0; k < l->len; k++) {
                int end, r = rp_reg_at(p, l->len, k, &end);
                if (r < 0) continue;
                if (r > 65535) return 0;
                int m = end; while (m < l->len && isspace((unsigned char)p[m])) m++;
                int w = (m < l->len && p[m] == '=' && !(m + 1 < l->len && p[m + 1] == '=')) ||
                        (m + 1 < l->len && (p[m] == '&' || p[m] == '|') && p[m + 1] == '=');
                int dup = w != pass;
                for (int u = 0; u < n && !dup; u++) dup = a[u] == r;
                if (!dup) a[n++] = r;
                if (r + 1 > c->nreg) c->nreg = r + 1;
                k = end - 1;
            }
            if (pass) { l->d0 = np; l->nd = n; } else { l->s0 = np; l->ns = n; }
            np += n;
        }
        p = *e ? e + 1 : e;
    }
    return *main_line >= 0;
}

/* forward taint from a line: lab[r] = the channels (bits) register r carries. rp_slice_next gives each later line that
 * reads a labelled register, with lab as it was before that line, at most maxn of them. A predicated write keeps the old
 * label too; an unpredicated write of an unlabelled value clears it. */
typedef struct { const RpCtx *c; unsigned char *lab; int nlab, i, n, maxn, pend, done; unsigned u; } RpSlice;
static void rp_slice_upd(RpSlice *it, int i, unsigned u) {
    const RpLine *l = &it->c->L[i];
    for (int k = 0; k < l->nd; k++) {
        int r = it->c->pool[l->d0 + k]; unsigned old = it->lab[r];
        unsigned v = u ? (u | (l->pred ? old : 0)) : (l->pred ? old : 0);
        it->nlab += (v != 0) - (old != 0); it->lab[r] = (unsigned char)v;
    }
    if (it->n >= it->maxn || !it->nlab) it->done = 1;
}
static int rp_slice_next(RpSlice *it) {
    if (it->pend >= 0) { rp_slice_upd(it, it->pend, it->u); it->pend = -1; }
    while (!it->done && ++it->i < it->c->nl) {
        const RpLine *l = &it->c->L[it->i]; unsigned u = 0;
        for (int k = 0; k < l->ns; k++) u |= it->lab[it->c->pool[l->s0 + k]];
        if (u) { it->n++; it->pend = it->i; it->u = u; return it->i; }
        rp_slice_upd(it, it->i, 0);
    }
    it->done = 1;
    return -1;
}
static void rp_slice_init(RpSlice *it, const RpCtx *c, unsigned char *lab, int start, int maxn) {
    memset(it, 0, sizeof *it); it->c = c; it->lab = lab; it->i = start; it->maxn = maxn; it->pend = -1;
    for (int r = 0; r < c->nreg; r++) it->nlab += lab[r] != 0;
}
/* the sample's "rN = U(tv[k])" for k < 3 label rN with channel k; the count of labelled registers */
static int rp_tv_lab(const RpCtx *c, int i, unsigned char *lab) {
    memset(lab, 0, (size_t)c->nreg);
    const RpLine *l = &c->L[i]; int n = 0;
    for (int k = 0; k + 8 <= l->len; k++) {
        if (memcmp(l->s + k, " = U(tv[", 8) || k + 11 > l->len || !isdigit((unsigned char)l->s[k + 8]) || memcmp(l->s + k + 9, "])", 2)) continue;
        int b = k; while (b > 0 && isdigit((unsigned char)l->s[b - 1])) b--;
        if (b == k || b == 0 || l->s[b - 1] != 'r') continue;
        int ch = l->s[k + 8] - '0', r = atoi(l->s + b);
        if (ch >= 3 || r < 0 || r >= c->nreg) continue;      /* (a number too long for an int: atoi overflows) */
        n += !lab[r]; lab[r] = (unsigned char)(1u << ch);
    }
    return n;
}
static int rp_last_def(const RpCtx *c, int r, int before) { for (int i = before - 1; i >= 0; i--) if (rp_in(c, i, r, 1)) return i; return -1; }

/* fixed-text matching on a line without its surrounding blanks */
static void rp_strip(const RpLine *l, const char **a, const char **b) {
    *a = l->s; *b = l->s + l->len;
    while (*a < *b && isspace((unsigned char)**a)) (*a)++;
    while (*b > *a && isspace((unsigned char)(*b)[-1])) (*b)--;
}
static int rp_lit(const char **p, const char *e, const char *k) { size_t n = strlen(k); if ((size_t)(e - *p) < n || memcmp(*p, k, n)) return 0; *p += n; return 1; }
static int rp_rn(const char **p, const char *e, int *r) {
    if (*p >= e || **p != 'r' || *p + 1 >= e || !isdigit((unsigned char)(*p)[1])) return 0;
    const char *q = *p + 1; int v = 0;
    while (q < e && isdigit((unsigned char)*q)) { if (v < 1000000) v = v * 10 + (*q - '0'); q++; }
    *r = v; *p = q; return 1;
}
/* "{ float f = (F(rA)) * (F(<b>)); rD = U(f); }": b is a register (bk == NULL) or the literal bk */
static int rp_mul(const RpLine *l, int *a, int *b, const char *bk) {
    const char *p, *e; int d;
    rp_strip(l, &p, &e);
    if (!rp_lit(&p, e, "{ float f = (F(") || !rp_rn(&p, e, a) || !rp_lit(&p, e, ")) * (F(")) return 0;
    if (bk ? !rp_lit(&p, e, bk) : !rp_rn(&p, e, b)) return 0;
    return rp_lit(&p, e, ")); ") && rp_rn(&p, e, &d) && rp_lit(&p, e, " = U(f); }") && p == e;
}

/* the albedo multiply of each channel in the sample's slice: the first multiply where one operand carries exactly one
 * channel and the other is a register. The partner is a value (register + the line that last wrote it); a value multiplied
 * into two or more channels is a shared scalar (a shadow floor, an instance scale) and skipped. Needs three channels with
 * three different partner values. */
static int rp_albedo(const RpCtx *c, int i, unsigned char *lab, RpMul *m) {
    if (rp_tv_lab(c, i, lab) < 3) return 0;
    int rj[64], rc[64], rx[64], rpp[64], rv[64], n = 0;
    RpSlice it; rp_slice_init(&it, c, lab, i, 40);
    for (int j; (j = rp_slice_next(&it)) >= 0; ) {
        int a, b;
        if (!rp_mul(&c->L[j], &a, &b, NULL)) continue;
        unsigned la = a < c->nreg ? lab[a] : 0, lb = b < c->nreg ? lab[b] : 0;
        if (!la == !lb) continue;
        int x = la ? a : b, p = la ? b : a; unsigned lx = la ? la : lb;
        if (lx & (lx - 1)) continue;
        if (n == 64) break;
        rj[n] = j; rc[n] = lx == 1 ? 0 : lx == 2 ? 1 : 2; rx[n] = x; rpp[n] = p; rv[n] = rp_last_def(c, p, j); n++;
    }
    int got = 0;
    for (int k = 0; k < n; k++) {
        if (got >> rc[k] & 1) continue;
        unsigned ch = 0;
        for (int q = 0; q < n; q++) if (rpp[q] == rpp[k] && rv[q] == rv[k]) ch |= 1u << rc[q];
        if (ch & (ch - 1)) continue;
        m->j[rc[k]] = rj[k]; m->x[rc[k]] = rx[k]; m->p[rc[k]] = rpp[k]; got |= 1 << rc[k];
    }
    return got == 7;      /* the three partner values differ: a value seen in two channels was skipped above */
}
static int rp_jmax(const RpMul *m) { int J = m->j[0]; if (m->j[1] > J) J = m->j[1]; if (m->j[2] > J) J = m->j[2]; return J; }
/* does a line of the sample's slice (60 lines) before (or up to, le) line J contain k (or one of k2)? */
static int rp_slice_has(const RpCtx *c, int i, unsigned char *lab, int J, int le, const char *k, const char *k2) {
    rp_tv_lab(c, i, lab);
    RpSlice it; rp_slice_init(&it, c, lab, i, 60);
    for (int j; (j = rp_slice_next(&it)) >= 0; )
        if ((le ? j <= J : j < J) && (rp_has(&c->L[j], k) || (k2 && rp_has(&c->L[j], k2)))) return 1;
    return 0;
}
/* a texture / textureLod / textureGrad of unit u ("mx_t<u>_<type>,") on line i */
static int rp_sample(const RpLine *l, int u) {
    char un[16]; int n = snprintf(un, sizeof un, "%d", u);
    for (int k = 0; k < l->len; k++) {
        if (l->s[k] != 't' || (k > 0 && rp_word(l->s[k - 1]))) continue;
        const char *p = l->s + k, *e = l->s + l->len;
        if (!rp_lit(&p, e, "texture")) continue;
        if (!rp_lit(&p, e, "(")) { if (!rp_lit(&p, e, "Lod(") && !rp_lit(&p, e, "Grad(")) continue; }
        if (!rp_lit(&p, e, "mx_t")) continue;
        const char *d = p; while (p < e && isdigit((unsigned char)*p)) p++;
        if (p == d || p >= e || *p != '_') continue;
        int same = p - d == n && !memcmp(d, un, (size_t)n);
        p++;
        const char *w = p; while (p < e && rp_word(*p)) p++;
        if (p > w && p < e && *p == ',' && same) return 1;
    }
    return 0;
}
/* the sample's 2D coordinate (first "vec2(F(rU), F(rV))") is made only from UV1, in_attr0[2] and in_attr0[3] (backward slice) */
static int rp_uv1(const RpCtx *c, int i, unsigned char *want) {
    const RpLine *l = &c->L[i]; const char *p = NULL, *e = l->s + l->len; int u, v;
    for (int k = 0; k < l->len && !p; k++) {
        const char *q = l->s + k;
        if (rp_lit(&q, e, "vec2(F(") && rp_rn(&q, e, &u) && rp_lit(&q, e, "), F(") && rp_rn(&q, e, &v) && rp_lit(&q, e, "))")) p = q;
    }
    if (!p || u >= c->nreg || v >= c->nreg) return 0;
    memset(want, 0, (size_t)c->nreg); want[u] = want[v] = 1;
    int nw = u == v ? 1 : 2, f2 = 0, f3 = 0, other = 0;
    for (int k = i - 1; k >= 0 && nw; k--) {
        const RpLine *m = &c->L[k]; int hit = 0;
        for (int q = 0; q < m->nd; q++) hit |= want[c->pool[m->d0 + q]];
        if (!hit) continue;
        for (int q = 0; q + 11 <= m->len; q++) {
            const char *s = m->s + q;
            if (memcmp(s, "in_attr", 7) || !isdigit((unsigned char)s[7]) || s[8] != '[' || !isdigit((unsigned char)s[9]) || s[10] != ']') continue;
            if (s[7] == '0' && s[9] == '2') f2 = 1; else if (s[7] == '0' && s[9] == '3') f3 = 1; else other = 1;
            q += 10;
        }
        if (!m->pred) for (int q = 0; q < m->nd; q++) { int r = c->pool[m->d0 + q]; if (want[r]) { want[r] = 0; nw--; } }
        for (int q = 0; q < m->ns; q++) { int r = c->pool[m->s0 + q]; if (!want[r]) { want[r] = 1; nw++; } }
    }
    return f2 && f3 && !other;
}
/* does a value made from line a's outputs meet one made from line b's outputs on one line before `until`? */
static int rp_meets(const RpCtx *c, int a, int b, int until, unsigned char *ta, unsigned char *tb) {
    memset(ta, 0, (size_t)c->nreg); memset(tb, 0, (size_t)c->nreg);
    for (int i = a < b ? a : b; i < until; i++) {
        const RpLine *l = &c->L[i];
        if (i == a) for (int q = 0; q < l->nd; q++) ta[c->pool[l->d0 + q]] = 1;
        if (i == b) for (int q = 0; q < l->nd; q++) tb[c->pool[l->d0 + q]] = 1;
        if (i == a || i == b) continue;
        int ha = 0, hb = 0;
        for (int q = 0; q < l->ns; q++) { int r = c->pool[l->s0 + q]; ha |= ta[r]; hb |= tb[r]; }
        if (ha && hb) return 1;
        for (int q = 0; q < l->nd; q++) {
            int r = c->pool[l->d0 + q];
            if (ha) ta[r] = 1; else if (!l->pred) ta[r] = 0;
            if (hb) tb[r] = 1; else if (!l->pred) tb[r] = 0;
        }
    }
    return 0;
}

typedef struct { char *p; size_t n, cap; int bad; } RpStr;
static void rp_put(RpStr *s, const char *t, size_t n) {
    if (s->bad) return;
    if (s->n + n + 1 > s->cap) { size_t cap = (s->n + n + 1) * 2; char *p = realloc(s->p, cap); if (!p) { s->bad = 1; return; } s->p = p; s->cap = cap; }
    memcpy(s->p + s->n, t, n); s->n += n; s->p[s->n] = 0;
}
static void rp_puts(RpStr *s, const char *t) { rp_put(s, t, strlen(t)); }

/* B3 materials (PS_FP_*): wrap the light operand of the three albedo multiplies of the pure-diffuse light source with
 * rt_eD (IBL, mode D) or rt_eB (lightmap, mode B). Returns 0 and leaves *glsl alone when the stage does not match.
 * mode: 1 D, 2 B. The added functions read unit 31 (tex_base + 31) and, mode B, unit 30. */
static int game_rt_material_patch(char **glsl, unsigned tex_base, int *mode) {
    const char *t = *glsl;
    char busy[2][32];
    snprintf(busy[0], sizeof busy[0], "binding = %u)", tex_base + 31); snprintf(busy[1], sizeof busy[1], "binding = %u)", tex_base + 30);
    if (!t || strstr(t, "mx_t31_") || strstr(t, "mx_t30_") || strstr(t, busy[0]) || strstr(t, busy[1])) return 0;   /* units 30 / 31 are the game's here */
    RpCtx c = {0};
    unsigned char *lab = NULL, *tb = NULL;
    int ok = 0, ml, src = -1, md = 0, masked = 0, kpi = 0, kc5 = 0;
    RpMul am;
    if (!rp_parse(&c, t, &ml) || !(lab = malloc((size_t)c.nreg + 1)) || !(tb = malloc((size_t)c.nreg + 1))) goto out;
    for (int i = 0; i < c.nl; i++) {                    /* mode D: the one t5 cube sample whose slice soon meets c5[7] or 1/pi */
        if (!rp_sample(&c.L[i], 5) || !rp_has(&c.L[i], "mx_t5_samplerCube")) continue;
        memset(lab, 0, (size_t)c.nreg);
        for (int q = 0; q < c.L[i].nd; q++) lab[c.pool[c.L[i].d0 + q]] = 1;
        RpSlice it; rp_slice_init(&it, &c, lab, i, 12); int hit = 0;
        for (int j; (j = rp_slice_next(&it)) >= 0; ) hit |= rp_has(&c.L[j], "c5[7u]") || rp_has(&c.L[j], "0x3ea2f983u");
        if (!hit) continue;
        if (src >= 0) goto out;                          /* two IBL diffuse samples: not a shape this rule knows */
        src = i; md = 1;
    }
    if (src < 0) {                                       /* mode B: one unit 1 sample on UV1 times the albedo, not a base colour */
        for (int i = 0; i < c.nl; i++) {
            if (!rp_sample(&c.L[i], 1) || !rp_albedo(&c, i, lab, &am)) continue;
            if (rp_slice_has(&c, i, lab, rp_jmax(&am), 1, "0xbcf5c28fu", "0xbda3d70au")) continue;   /* albedo - F0 floor (-0.03 / -0.08) */
            if (!rp_uv1(&c, i, lab)) continue;
            if (src >= 0) goto out;
            src = i; md = 2;
        }
        if (src < 0) goto out;
    }
    if (!rp_albedo(&c, src, lab, &am)) goto out;
    if (md == 2) {                                       /* is the lightmap multiplied by the sun mask, clamp(t11.x + c5[31])? */
        int s = -1, anchor = c.nl, a, b;
        for (int i = 0; i < c.nl && s < 0; i++) if (rp_has(&c.L[i], "(F(c5[31u])); f = clamp(f, 0.0, 1.0);")) s = i;
        for (int i = 0; i < c.nl; i++) if (rp_mul(&c.L[i], &a, &b, "0x3e990afeu")) { anchor = i; break; }   /* the grade's luminance */
        masked = s >= 0 && rp_meets(&c, src, s, anchor, lab, tb);
        if (!strstr(t, "{ uint c5[]; }")) goto out;
        if (masked && (!strstr(t, "uniform sampler2D mx_t11_sampler2D;") || !strstr(t, "{ uint c6[]; }"))) goto out;   /* rt_sv() rebuilds the mask from them */
    } else {                                             /* undo only the scales the game applies after the wrap: 1/pi and c5[7] */
        int J = rp_jmax(&am), any7 = 0;
        kpi = !rp_slice_has(&c, src, lab, J, 0, "0x3ea2f983u", NULL);
        for (int i = 0; i < c.nl && !any7; i++) any7 = rp_has(&c.L[i], "c5[7u]");
        kc5 = any7 && !rp_slice_has(&c, src, lab, J, 0, "c5[7u]", NULL);
    }

    RpStr o = {0};
    char hb[1024];
    for (int i = 0; i < c.nl; i++) {
        const RpLine *l = &c.L[i];
        if (i == ml) {
            snprintf(hb, sizeof hb, "layout(set = 1, binding = %u) uniform sampler2D rt_pt;\n", tex_base + 31); rp_puts(&o, hb);
            if (md == 2) { snprintf(hb, sizeof hb, "layout(set = 1, binding = %u) uniform sampler2D rt_ps;\n", tex_base + 30); rp_puts(&o, hb); }
            rp_puts(&o, "vec4 rt_px() { return textureLod(rt_pt, gl_FragCoord.xy / vec2(textureSize(rt_pt, 0)), 0.0); }\n");
            if (md == 1) {   /* the game's sky term times our sky visibility, plus our bounce and hand-placed light in the game's units */
                snprintf(hb, sizeof hb, "float rt_eD(uint c, float g) { vec4 e = rt_px(); return e.a < 0.0 ? g : g * e.a + e[c] * %s; }\n",
                         kpi && kc5 ? "3.14159265 * (1.0 / max(F(c5[7u]), 1e-6))" : kpi ? "3.14159265" : kc5 ? "(1.0 / max(F(c5[7u]), 1e-6))" : "1.0");
                rp_puts(&o, hb);
            } else {         /* our light replaces the lightmap; the game multiplies by its sun-mask factor afterwards, so it is divided out */
                rp_puts(&o, masked ? "float rt_sv() { if (c6[9u] != 0u) return 1.0; return clamp(textureLod(mx_t11_sampler2D, gl_FragCoord.xy / vec2(textureSize(mx_t11_sampler2D, 0)), 0.0).x + F(c5[31u]), 0.0, 1.0); }\n"
                                   : "float rt_sv() { return 1.0; }\n");
                rp_puts(&o, "float rt_eB(uint c, float g) { vec4 e = rt_px(); if (e.a < 0.0) return g;\n"
                            "  vec4 s = textureLod(rt_ps, gl_FragCoord.xy / vec2(textureSize(rt_ps, 0)), 0.0);\n");
                rp_puts(&o, strstr(t, "mx_t5_samplerCube") ? "  float sky = e.a * textureLod(mx_t5_samplerCube, vec3(0.0, 1.0, 0.0), float(textureQueryLevels(mx_t5_samplerCube) - 1))[c] * F(c5[7u]) * 0.31830989;\n"
                                                           : "  float sky = 0.0;\n");
                /* s.a 0 (default): the game's lightmap stays, darkened by our sky visibility, plus our bounce: replacing it took its sky
                 * from the level's IBL cube straight up, which these surfaces were never lit by (Shibuya's crossing came out green);
                 * s.a 1 (WT_RT_PT_BAKE=1): our light replaces it */
                rp_puts(&o, "  return s.a > 0.5 ? (e[c] + s[c] + sky) / max(rt_sv(), 1.0 / 256.0) : g * e.a + e[c] / max(rt_sv(), 1.0 / 256.0); }\n");
            }
        }
        int ch = i == am.j[0] ? 0 : i == am.j[1] ? 1 : i == am.j[2] ? 2 : -1, done = 0;
        if (ch >= 0) {                                   /* (F(rX)) -> (rt_eD(<c>u, F(rX))): the first such operand on the line */
            char k[32]; int kn = snprintf(k, sizeof k, "(F(r%d))", am.x[ch]);
            for (int q = 0; q + kn <= l->len && !done; q++) {
                if (memcmp(l->s + q, k, (size_t)kn)) continue;
                rp_put(&o, l->s, (size_t)q);
                snprintf(hb, sizeof hb, "(%s(%du, F(r%d)))", md == 1 ? "rt_eD" : "rt_eB", ch, am.x[ch]); rp_puts(&o, hb);
                rp_put(&o, l->s + q + kn, (size_t)(l->len - q - kn)); done = 1;
            }
        }
        if (!done) rp_put(&o, l->s, (size_t)l->len);
        if (i + 1 < c.nl) rp_put(&o, "\n", 1);
    }
    if (o.bad) { free(o.p); goto out; }
    free(*glsl); *glsl = o.p; *mode = md; ok = 1;
out:
    free(c.L); free(c.pool); free(lab); free(tb);
    return ok;
}

#endif
