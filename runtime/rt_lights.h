/* [witchtime] config/rt_lights.txt, the hand-placed lights of ray tracing / path tracing: its parser and writer (included by
 * runtime/nvn_vk_rt.c; kept apart, with no Vulkan in it, so tests/rt_lights_test.c checks them on their own).
 *
 *   room <name> none|<ax ay az>{1..4} [area=<sub-phase name>|0x<its hash>|p<phase in hex>] [box=x0,y0,z0,x1,y1,z1]
 *   point   x y z  r g b  reach                          [soft=<m>] [start=<m>] [name=<label>]
 *   spot    x y z  tx ty tz  half_angle  r g b  reach    [soft=<m>] [start=<m>] [name=<label>]
 *   probe   x y z  r g b  reach                          [wrap=0.5] [start=<m>] [name=<label>]
 *   ambient x0 y0 z0  x1 y1 z1  r g b                    [fade=1] [name=<label>]
 *
 * The options come after the numbers, so Hotel Luigi's parser (sscanf of the numbers alone) still reads a file of ours: an
 * area= room is an always-lit "none" room to it, and it keeps probe / ambient lines as text. A room is lit while every
 * condition it states holds (rt_room_where, then the anchors in nvn_vk_rt.c): its area is the game's, its box holds the
 * camera, one of its anchors is a game lamp of this frame. Whatever follows the numbers (options, a comment) is kept as the
 * line's tail and written back by rt_rooms_write, so the light page's options survive an F7 save. */
#pragma once
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RT_ROOMS 256
/* l[i]: [0..2] position (an ambient box: its min), [3..5] colour, [6] reach, [7] 1 = spot, [8..10] where a spot points (a box:
 * its max), [11] the spot's cone cosine, [12] 3 probe, 4 ambient (0 point or spot), [13] soft, [14] start, [15] wrap or fade.
 * area_kind: 1 phase, 2 sub-phase hash. tail / ltail: the line's text after the numbers. */
typedef struct {
    char name[32]; float anchor[4][3]; int any, na, n; long long seen, lit; float l[16][16]; char *pre;
    int area_kind; uint32_t area; int has_box; float box[6]; char tail[256], ltail[16][256];
} RtRoom;

static void rt_str_add(char **s, const char *t) { size_t a = *s ? strlen(*s) : 0, b = strlen(t); char *n = realloc(*s, a + b + 1); if (n) { memcpy(n + a, t, b + 1); *s = n; } }
/* the game's sub-phase hash is the zlib CRC-32 of the name & 0x7fffffff ("p9a0_training" = 0x58722612, training_mod.h) */
static uint32_t rt_crc32(const char *s) {
    uint32_t c = 0xffffffffu;
    for (; *s; s++) { c ^= (unsigned char)*s; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320u & (0u - (c & 1u))); }
    return ~c;
}
static const char *rt_opt(const char *s, const char *key) {      /* the value of "key=" in a tail, before any '#' comment */
    size_t k = strlen(key);
    for (const char *p = s; *p && *p != '#'; p++)
        if ((p == s || p[-1] == ' ' || p[-1] == '\t') && !strncmp(p, key, k) && p[k] == '=') return p + k + 1;
    return NULL;
}
static float rt_opt_f(const char *s, const char *key, float def) { const char *v = rt_opt(s, key); return v ? (float)atof(v) : def; }
static int rt_all_hex(const char *s) { if (!*s) return 0; for (; *s; s++) if (!isxdigit((unsigned char)*s)) return 0; return 1; }
static void rt_tail(char *out, const char *s) {      /* the rest of a line, without its line end */
    size_t n = strcspn(s, "\r\n");
    if (n > 255) n = 255;
    memcpy(out, s, n); out[n] = 0;
}
static void rt_room_opts(RtRoom *r) {
    const char *v = rt_opt(r->tail, "area");
    if (v) {
        char a[64]; size_t n = strcspn(v, " \t#");
        if (n > 63) n = 63;
        memcpy(a, v, n); a[n] = 0;
        if (a[0] == 'p' && rt_all_hex(a + 1)) { r->area_kind = 1; r->area = (uint32_t)strtoul(a + 1, NULL, 16); }
        else if (a[0] == '0' && (a[1] == 'x' || a[1] == 'X') && rt_all_hex(a + 2)) { r->area_kind = 2; r->area = (uint32_t)strtoul(a + 2, NULL, 16); }
        else if (a[0]) { r->area_kind = 2; r->area = rt_crc32(a) & 0x7fffffffu; }
    }
    float b[6];
    if ((v = rt_opt(r->tail, "box")) && sscanf(v, "%f,%f,%f,%f,%f,%f", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
        r->has_box = 1;
        for (int j = 0; j < 3; j++) { r->box[j] = fminf(b[j], b[3 + j]); r->box[3 + j] = fmaxf(b[j], b[3 + j]); }
    }
}
/* area: the game's phase and sub-phase hash (have: 0 when the game gives none); cp: the camera in world space */
static int rt_room_where(const RtRoom *r, int have, const uint32_t area[2], const float cp[3]) {
    if (r->area_kind && (!have || r->area != area[r->area_kind - 1])) return 0;
    for (int j = 0; r->has_box && j < 3; j++) if (cp[j] < r->box[j] || cp[j] > r->box[3 + j]) return 0;
    return 1;
}
/* Reads the file into rooms[]: lines it does not take (comments, blank lines, rooms past RT_ROOMS) go into the next room's
 * pre, or *tail after the last room. Returns how many lights it read. */
static int rt_rooms_parse(FILE *f, RtRoom *rooms, int *nroom, char **tail) {
    char line[256], *keep = NULL; int nl = 0, full = 0, end;
    *nroom = 0;
    while (fgets(line, sizeof line, f)) {
        RtRoom *r = *nroom ? &rooms[*nroom - 1] : NULL;
        float v[11]; char nm[32];
        if (!full && (sscanf(line, " room %31s %f %f %f", nm, &v[0], &v[1], &v[2]) == 4 || (sscanf(line, " room %31s none", nm) == 1 && strstr(line, "none")))) {
            if (*nroom == RT_ROOMS) { full = 1; rt_str_add(&keep, line); continue; }
            r = &rooms[(*nroom)++]; memset(r, 0, sizeof *r); snprintf(r->name, sizeof r->name, "%s", nm);
            int at = 0, used = 0;
            sscanf(line, " room %*s%n", &at);
            sscanf(line + at, " none%n", &used);      /* the word after the name (a name may hold "none") */
            r->any = used > 0; at += used; r->seen = r->lit = -1000;
            for (; !r->any && r->na < 4 && sscanf(line + at, " %f %f %f%n", &v[0], &v[1], &v[2], &used) == 3; at += used) memcpy(r->anchor[r->na++], v, 12);
            rt_tail(r->tail, line + at);
            rt_room_opts(r);
            r->pre = keep; keep = NULL;
            continue;
        }
        float *l = r && !full && r->n < 16 ? r->l[r->n] : NULL;
        end = 0;
        if (l && sscanf(line, " point %f %f %f %f %f %f %f%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &end) == 7 && end) {
            memset(l, 0, sizeof r->l[0]); memcpy(l, v, 28);
        } else if (l && sscanf(line, " spot %f %f %f %f %f %f %f %f %f %f %f%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &end) == 11 && end) {
            memset(l, 0, sizeof r->l[0]); memcpy(l, v, 12); memcpy(l + 3, v + 7, 16); l[7] = 1.0f; memcpy(l + 8, v + 3, 12); l[11] = cosf(v[6] * 3.14159265f / 180.0f);
        } else if (l && sscanf(line, " probe %f %f %f %f %f %f %f%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &end) == 7 && end) {
            memset(l, 0, sizeof r->l[0]); memcpy(l, v, 28); l[12] = 3.0f;
        } else if (l && sscanf(line, " ambient %f %f %f %f %f %f %f %f %f%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &end) == 9 && end) {
            memset(l, 0, sizeof r->l[0]); l[12] = 4.0f;
            for (int j = 0; j < 3; j++) { l[j] = fminf(v[j], v[3 + j]); l[8 + j] = fmaxf(v[j], v[3 + j]); l[3 + j] = v[6 + j]; }
        } else { rt_str_add(&keep, line); continue; }
        char *t = r->ltail[r->n];
        rt_tail(t, line + end);
        l[13] = rt_opt_f(t, "soft", 0.0f); l[14] = rt_opt_f(t, "start", 0.0f);
        l[15] = l[12] > 3.5f ? rt_opt_f(t, "fade", 1.0f) : l[12] > 2.5f ? rt_opt_f(t, "wrap", 0.5f) : 0.0f;
        r->n++; nl++;
    }
    *tail = keep;
    return nl;
}
static void rt_rooms_write(FILE *f, const RtRoom *rooms, int nroom, const char *tail) {
    for (int k = 0; k < nroom; k++) {
        const RtRoom *r = &rooms[k];
        fputs(r->pre ? r->pre : "\n", f);
        fprintf(f, "room %s%s", r->name, r->any ? " none" : "");
        for (int a = 0; a < r->na; a++) fprintf(f, "  %.2f %.2f %.2f", r->anchor[a][0], r->anchor[a][1], r->anchor[a][2]);
        fprintf(f, "%s\n", r->tail);
        for (int i = 0; i < r->n; i++) {
            const float *l = r->l[i]; const char *t = r->ltail[i];
            if (l[12] > 3.5f) fprintf(f, "ambient %.2f %.2f %.2f  %.2f %.2f %.2f  %.2f %.2f %.2f%s\n", l[0], l[1], l[2], l[8], l[9], l[10], l[3], l[4], l[5], t);
            else if (l[12] > 2.5f) fprintf(f, "probe %.2f %.2f %.2f  %.2f %.2f %.2f  %.1f%s\n", l[0], l[1], l[2], l[3], l[4], l[5], l[6], t);
            else if (l[7] > 0.5f) fprintf(f, "spot %.2f %.2f %.2f  %.2f %.2f %.2f  %.0f  %.2f %.2f %.2f  %.1f%s\n", l[0], l[1], l[2], l[8], l[9], l[10], acosf(l[11]) * 180.0f / 3.14159265f, l[3], l[4], l[5], l[6], t);
            else fprintf(f, "point %.2f %.2f %.2f  %.2f %.2f %.2f  %.1f%s\n", l[0], l[1], l[2], l[3], l[4], l[5], l[6], t);
        }
    }
    if (tail) fputs(tail, f);
}
