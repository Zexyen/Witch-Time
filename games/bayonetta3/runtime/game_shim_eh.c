/* Bayonetta 3's hooks: the functions of main that lifter/ and agbuild/mod.rs (HOST_OVERRIDES, native_edit) send here. */
#include "game_shim_eh.h"
#include "scene_step.h"
#include "spider_ride.h"

/* [witchtime] Bayonetta 3's lifted functions the overrides below call: weak, so the game library of another program of the
 * application (the picture book's, issue 115), which defines none of them and never calls an override, still links
 * (lld-link: a weak external; ELF: game.so loads with RTLD_NOW) */
#define B3_FN __attribute__((weak))

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "quad_walk.h"
#include "model_lode.h"
#include "rebind.h"
/* [witchtime] Button rebinding (docs/RE_NOTES.md section 9). The runtime keeps these (options_row.c menu_swap_tick). */
__declspec(dllexport) uint8_t game_rebind[2][16];      /* by character, 0 Bayonetta, 1 Viola: the layout, rebind.h */
__declspec(dllexport) uint8_t game_rebind_on[2];       /* the character has a layout of its own, not the game's control type */
__declspec(dllexport) volatile int game_rebind_live;   /* a pad is in use: the keyboard has its own bindings on top of Type A */
B3_FN void f_7100987cb0(Ctx *c);                             /* -> the current character */
static int rebind_of(int ch) { return game_rebind_live && game_rebind_on[ch != 0]; }
static const uint8_t *rebind_cur(Ctx *c) {
    f_7100987cb0(c);
    int ch = (uint32_t)c->x[0] == 1;
    return rebind_of(ch) ? game_rebind[ch] : NULL;
}
/* [witchtime] What runtime/presence.c shows on Discord (docs/RE_NOTES.md section 10): chapter, difficulty, verse (0: none), location
 * banner. Read on the game's thread: the two getters are the game's own, and the verse records are remade between phases. */
__declspec(dllexport) volatile int game_presence[4] = {-1, 0, 0, 0};
B3_FN void f_71007bcc50(Ctx *c);                             /* (x0 the flow object) -> the current chapter, -1 outside one */
B3_FN void f_7100b286c0(Ctx *c);                             /* -> the difficulty, 0 .. 3 */
static void presence_tick(Ctx *c) {
    static unsigned frame;
    if (frame++ & 63) return;
    c->x[0] = 0x7104379ca8ull; f_71007bcc50(c); game_presence[0] = (int)c->x[0];
    f_7100b286c0(c); game_presence[1] = (int)c->x[0];
    int verse = *(int *)(uintptr_t)0x71026cb410ull;    /* the last verse started in this phase, -1: none */
    uint64_t count = *(uint64_t *)(uintptr_t)0x71026cb400ull, records = *(uint64_t *)(uintptr_t)0x71026cb3f0ull;
    const char *record = (const char *)(uintptr_t)(records + 2320ull * verse);
    game_presence[2] = verse >= 0 && (uint64_t)verse < count && *(const int *)(record + 2248) != 15 ? *(const int *)(record + 68) + 1 : 0;      /* 15: over */
    game_presence[3] = *(int *)(uintptr_t)0x7104dbb128ull;
}
/* [witchtime] Recomp Achievements (docs/RE_NOTES.md section 12, docs/ACHIEVEMENTS.md): story chapter clears,
 * difficulty completion, Platinum & Infinite Climax Pure Platinum mastery, secret bosses (Golem, Rodin),
 * Witch Trials 1-3, and weapon/demon unlocks (ids 1..50). Chapter-record commits (f_7100b2a6c0, f_7100b2c740)
 * and weapon/demon unlocks (f_7100b2cf90, f_7100b2d050) evaluate milestones live; achieve_tick also polls save
 * state so loaded saves report earlier unlocks and un-relifted builds still report unlocks. */
#include "achievements.h"
B3_FN void f_7100b29be0(Ctx *c);                             /* (w0 diff, w1 chapter, x2 out[10], x3 out_ok) -> w0 1 if cleared */
B3_FN void f_7100b2a6c0(Ctx *c);                             /* commits a normal chapter's clear record & medal to save_obj */
B3_FN void f_7100b2c740(Ctx *c);                             /* commits a side chapter's clear record & medal to save_obj */
B3_FN void f_7100b2cf90(Ctx *c);                             /* (w0 id, w1 on): set/clear owned weapon bit in save_obj + 6492 */
B3_FN void f_7100b2d050(Ctx *c);                             /* (w0 id, w1 on): set/clear owned Infernal Demon bit in save_obj + 6496 */
static uint64_t g_ach_ms_seen, g_ach_ms_sent;
__declspec(dllexport) void (*volatile game_ach_event)(int, uint32_t, const char *, const char *, uint32_t);      /* achievements.c sets it */
static int g_ach_defined, g_ach_casual_debug, g_ach_env = -1;
static int ach_active(void) {
    if (!game_ach_event) return 0;
    if (g_ach_env < 0) { const char *e = getenv("RL_SESSION"); g_ach_env = e && e[0]; }
    return g_ach_env;
}
static void achieve_casual_debug(void) {
    if (g_ach_casual_debug || !ach_active()) return;
    g_ach_casual_debug = 1;
    game_ach_event(ACH_EV_CASUAL, 0, "debug", NULL, 0);
}
static void achieve_define_all(void) {
    game_ach_event(ACH_EV_READY, 0, NULL, NULL, 0);
    g_ach_defined = 1;
}
static int8_t achieve_query_medal(Ctx *c, uint32_t diff, uint32_t ch) {
    uint32_t rec[10] = {0xffffffffu, 0xffffffffu, 0, 0, 0, 0, 0xffffffffu, 0x7fffffffu, 0, 0};
    uint32_t ok = 1;
    Ctx t = *c;
    t.x[0] = diff;
    t.x[1] = ch;
    t.x[2] = (uint64_t)(uintptr_t)rec;
    t.x[3] = (uint64_t)(uintptr_t)&ok;
    f_7100b29be0(&t);
    return ((uint32_t)t.x[0] && ok && rec[3] <= 6u) ? (int8_t)rec[3] : (int8_t)-1;
}
static void achieve_eval_milestones(Ctx *c, int live) {
    if (!ach_active() || !g_ach_defined || !f_7100b29be0) return;
    uint64_t save_obj = *(const uint64_t *)(uintptr_t)0x710249c4f0ull;
    if (!save_obj || !*(const uint64_t *)(uintptr_t)0x710249c728ull) return;
    WtAchSnapshot snap;
    memset(&snap, 0, sizeof snap);
    for (uint32_t i = 0; i < AG_ACH_STORY_CHAPTERS; i++)
        for (uint32_t d = 0; d < 4; d++)
            snap.story[i][d] = achieve_query_medal(c, d, ag_ach_story_chapters[i]);
    for (uint32_t d = 0; d < 4; d++)
        if (achieve_query_medal(c, d, AG_ACH_CH_GOLEM) >= 0) { snap.golem_cleared = 1; break; }
    snap.rodin_cleared = achieve_query_medal(c, 3u, AG_ACH_CH_RODIN) >= 0;
    snap.witch_trial_cleared[0] = achieve_query_medal(c, 1u, AG_ACH_CH_WITCH_TRIAL_1) >= 0;
    snap.witch_trial_cleared[1] = achieve_query_medal(c, 2u, AG_ACH_CH_WITCH_TRIAL_2) >= 0;
    snap.witch_trial_cleared[2] = achieve_query_medal(c, 3u, AG_ACH_CH_WITCH_TRIAL_3) >= 0;
    snap.weapons_mask = *(const uint32_t *)(uintptr_t)(save_obj + 6492ull);
    snap.demons_mask = *(const uint32_t *)(uintptr_t)(save_obj + 6496ull);
    uint64_t mask = ag_ach_eval(&snap);
    uint64_t added = mask & ~g_ach_ms_seen;
    if (added) {
        uint32_t n_new = (uint32_t)__builtin_popcountll(added);
        for (uint32_t i = 0; i < AG_ACH_COUNT; i++) {
            uint64_t bit = 1ull << i;
            if ((added & bit) && !(g_ach_ms_sent & bit)) {
                g_ach_ms_sent |= bit;
                if (live) game_ach_event(ACH_EV_UNLOCK, AG_ACH_BASE + i, NULL, NULL, 0);
                else game_ach_event(ACH_EV_BITFIELD, AG_ACH_BASE + i, NULL, NULL, n_new);
            }
        }
    }
    g_ach_ms_seen = mask;
}
void h_chapter_record_save(Ctx *c) {
    f_7100b2a6c0(c);
    achieve_eval_milestones(c, 1);
}
void h_side_chapter_record_save(Ctx *c) {
    f_7100b2c740(c);
    achieve_eval_milestones(c, 1);
}
void h_weapon_unlock(Ctx *c) {
    uint32_t on = (uint32_t)c->x[1];
    uint64_t save_obj = *(const uint64_t *)(uintptr_t)0x710249c4f0ull;
    uint32_t before = save_obj ? *(const uint32_t *)(uintptr_t)(save_obj + 6492ull) : 0u;
    f_7100b2cf90(c);
    if (on && save_obj && *(const uint32_t *)(uintptr_t)(save_obj + 6492ull) != before)
        achieve_eval_milestones(c, 1);
}
void h_demon_unlock(Ctx *c) {
    uint32_t on = (uint32_t)c->x[1];
    uint64_t save_obj = *(const uint64_t *)(uintptr_t)0x710249c4f0ull;
    uint32_t before = save_obj ? *(const uint32_t *)(uintptr_t)(save_obj + 6496ull) : 0u;
    f_7100b2d050(c);
    if (on && save_obj && *(const uint32_t *)(uintptr_t)(save_obj + 6496ull) != before)
        achieve_eval_milestones(c, 1);
}
static void achieve_tick(Ctx *c) {
    static unsigned tick_frame;
    if (!ach_active()) return;
    unsigned f = tick_frame++;
    if (!g_ach_defined) achieve_define_all();
    if ((f & 63) == 0) achieve_eval_milestones(c, 0);
    game_ach_event(ACH_EV_FRAME, 0, NULL, NULL, 0);
}
/* [witchtime] Debug commands, TEST ONLY (docs/RE_NOTES.md section 11; the game ships no debug menu). AG_DEBUG=<file>: the file is
 * read and deleted whenever it appears, one command a line, each answered on stdout with "debug:":
 *   phase <sub-phase>            go to a phase by its sub-phase's name (p9a0_training, pc20_ChapterSelect; "phases" lists them)
 *   phase <number> <sub-phase>   the same for a name that does not start with its phase's number
 *   spawn <object> [n] [x y z]   n of an object (em0010, or 20010) at the player plus x y z (default 0 0 3), once its files are loaded
 *   effect <n> [object] [x y z]  play effect n (599 or 0x257) of the common effect file, or of a loaded object's (wp1090: effect/wp1090.eff),
 *                                on the player, x y z away from it
 *   pos / warp <x> <y> <z>       the player's position
 *   pad <bits> [frames]          hold player 1's buttons (hex, the game's bits of RE_NOTES section 9: 10 A, 20 B, 100 Plus) for 8 frames
 *   phases / objects [prefix]    the sub-phase names in main / the object classes (objects em)
 * Runs on the game's thread, in the frame's empty call (h_rebind_pads). */
#include "debug_cmd.h"
B3_FN void f_710066f464(Ctx *c);                             /* (x0 flow, w1 phase, x2 sub-phase, w3 0, w4 0, w5 -1 = the fade): go to a phase */
B3_FN void f_710081bca8(Ctx *c);                             /* (x0 files, w1 object, 0, 0, w4 -1, 0): ask for an object's files */
B3_FN void f_710081baf4(Ctx *c);                             /* (x0 files, w1 object, 0) -> 1 once they are loaded */
B3_FN void f_71006421c8(Ctx *c);                             /* (x0 scene, x1 name, w2 object, x3 0) -> the entity, its object at +0x60 */
B3_FN void f_710074d490(Ctx *c);                             /* (0, 0) -> the player's object; an object's position is 4 floats at +0x50 */
B3_FN void f_7100b90954(Ctx *c);                             /* (x0 an effect's parameters): the defaults; +0x70 its place (4 floats), +0xa8 its parents */
B3_FN void f_7100b8fd44(Ctx *c);                             /* (x0 parameters, x1 entity, w2 0xff): the entity the effect hangs on */
B3_FN void f_7100b8f970(Ctx *c);                             /* (x0 {u32 2, u32 object}: whose effect file, w1 number, x2 a 4x4 scale, x3 parameters): play it */
static float *debug_player_pos(Ctx *c) {
    c->x[0] = c->x[1] = 0; f_710074d490(c);
    return c->x[0] ? (float *)(uintptr_t)(c->x[0] + 0x50) : NULL;
}
static struct { unsigned id; int n, age; float at[3]; char name[8]; } g_debug_spawn[16];
static void debug_spawns(Ctx *c) {
    for (int i = 0; i < 16; i++) {
        if (!g_debug_spawn[i].id) continue;
        unsigned id = g_debug_spawn[i].id;
        c->x[0] = 0x7104d728f0ull; c->x[1] = id; c->x[2] = 0; f_710081baf4(c);
        if (!(uint32_t)c->x[0]) {
            if (++g_debug_spawn[i].age > 1800) { printf("debug: spawn %s: its files did not load\n", g_debug_spawn[i].name); g_debug_spawn[i].id = 0; }
            continue;
        }
        float *p = debug_player_pos(c);
        int made = 0;
        for (int k = 0; p && k < g_debug_spawn[i].n; k++) {
            c->x[0] = 0x71024c1dc0ull; c->x[1] = (uint64_t)(uintptr_t)g_debug_spawn[i].name; c->x[2] = id; c->x[3] = 0; f_71006421c8(c);
            uint64_t obj = c->x[0] ? *(uint64_t *)(uintptr_t)(c->x[0] + 0x60) : 0;
            if (!obj) break;
            float *q = (float *)(uintptr_t)(obj + 0x50);
            for (int a = 0; a < 3; a++) q[a] = p[a] + g_debug_spawn[i].at[a] + (a == 0 ? 1.5f * k : 0);       /* a row along x */
            made++;
        }
        printf("debug: spawn %s: %d of %d made%s\n", g_debug_spawn[i].name, made, g_debug_spawn[i].n, p ? "" : " (no player here)");
        g_debug_spawn[i].id = 0;
    }
}
static uint32_t g_debug_pad, g_debug_pad_edge[2];            /* what "pad" holds, and its first frame's presses: gameplay's copies, the menus' */
static int g_debug_pad_frames;
static void debug_pad(uint64_t copy, int menus) {            /* a pad's copy: +0 held, +4 pressed */
    uint32_t *w = (uint32_t *)(uintptr_t)copy;
    w[0] |= g_debug_pad; w[1] |= g_debug_pad_edge[menus];
}
static void debug_command(Ctx *c, char *line) {
    char a[64] = "", b[64] = "";
    float v[3] = {0, 0, 3};
    int n = 1, words = sscanf(line, "%*s %63s %63s", a, b);
    if (!strncmp(line, "phases", 6)) {                       /* main's .rodata strings (0x7101324000 .. 0x7101b4f000) that look like one */
        for (const char *s = (const char *)(uintptr_t)0x7101324000ull, *end = (const char *)(uintptr_t)0x7101b4f000ull; s < end; s++)
            if (s[-1] == 0 && s[0] == 'p' && dbg_phase_of(s) >= 0x100 && (s[4] == '_' || (s[4] >= 'A' && s[4] <= 'Z')) && strlen(s) < 32) printf("debug: phase %s\n", s);
    } else if (!strncmp(line, "phase", 5) && words >= 1) {
        const char *name = words == 2 ? b : a;
        int phase = words == 2 ? (int)strtol(a, NULL, 16) : dbg_phase_of(a);
        if (phase < 0) { printf("debug: phase: %s does not start with a phase number\n", a); return; }
        achieve_casual_debug();
        c->x[0] = 0x71024c2220ull; c->x[1] = (uint32_t)phase; c->x[2] = (uint64_t)(uintptr_t)name; c->x[3] = c->x[4] = 0; c->x[5] = 0xffffffffull;
        f_710066f464(c);
        printf("debug: phase %x %s asked for\n", phase, name);
    } else if (!strncmp(line, "spawn", 5) && words >= 1) {
        unsigned id = dbg_obj_id(a);
        int slot = 0;
        sscanf(line, "%*s %*s %d %f %f %f", &n, &v[0], &v[1], &v[2]);
        while (slot < 16 && g_debug_spawn[slot].id) slot++;
        if (!id || slot == 16 || n < 1 || n > 32) { printf("debug: spawn: %s\n", !id ? "not an object (em0010 or 20010)" : slot == 16 ? "16 are waiting already" : "1 to 32 at a time"); return; }
        achieve_casual_debug();
        c->x[0] = 0x7104d728f0ull; c->x[1] = id; c->x[2] = c->x[3] = c->x[5] = 0; c->x[4] = 0xffffffffull; f_710081bca8(c);
        g_debug_spawn[slot].id = id; g_debug_spawn[slot].n = n; g_debug_spawn[slot].age = 0; memcpy(g_debug_spawn[slot].at, v, sizeof v);
        snprintf(g_debug_spawn[slot].name, sizeof g_debug_spawn[slot].name, "%.7s", a);
        printf("debug: spawn %s (%x): files asked for\n", a, id);
    } else if (!strncmp(line, "effect", 6) && words >= 1) {
        c->x[0] = c->x[1] = 0; f_710074d490(c);
        uint64_t pl = c->x[0], entity = pl ? *(uint64_t *)(uintptr_t)(pl + 0x12e0) : 0;
        if (!entity) { printf("debug: effect: no player here\n"); return; }
        achieve_casual_debug();
        static _Alignas(16) uint8_t par[0x400];                /* the game's own are 0x130 on its stack */
        _Alignas(16) float scale[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, at[4] = {0, 0, 0, 1};
        uint32_t key[2] = {dbg_obj_id(b) ? 2 : 1, dbg_obj_id(b)};       /* {1, 0}: the file every scene has */
        sscanf(line, dbg_obj_id(b) ? "%*s %*s %*s %f %f %f" : "%*s %*s %f %f %f", &at[0], &at[1], &at[2]);
        c->x[0] = (uint64_t)(uintptr_t)par; f_7100b90954(c);
        c->x[0] = (uint64_t)(uintptr_t)par; c->x[1] = entity; c->x[2] = 0xff; f_7100b8fd44(c);
        memcpy(par + 0x70, at, sizeof at);
        c->x[0] = (uint64_t)(uintptr_t)key; c->x[1] = (uint32_t)strtol(a, NULL, 0); c->x[2] = (uint64_t)(uintptr_t)scale; c->x[3] = (uint64_t)(uintptr_t)par;
        f_7100b8f970(c);
        printf("debug: effect %ld of %s: %s\n", strtol(a, NULL, 0), key[1] ? b : "the common file", (uint32_t)c->x[0] ? "played" : "not played (no such effect, or its file is not loaded)");
    } else if (!strncmp(line, "pad", 3) && words >= 1) {
        achieve_casual_debug();
        g_debug_pad_edge[0] = g_debug_pad_edge[1] = g_debug_pad = (uint32_t)strtoul(a, NULL, 16); g_debug_pad_frames = words == 2 && atoi(b) > 0 ? atoi(b) : 8;
        printf("debug: pad %x for %d frames\n", g_debug_pad, g_debug_pad_frames);
    } else if (!strncmp(line, "pos", 3) || !strncmp(line, "warp", 4)) {
        float *p = debug_player_pos(c);
        if (p && line[0] == 'w' && sscanf(line, "%*s %f %f %f", &v[0], &v[1], &v[2]) == 3) { achieve_casual_debug(); memcpy(p, v, sizeof v); }
        if (p) printf("debug: player at %.2f %.2f %.2f\n", p[0], p[1], p[2]); else printf("debug: no player here\n");
    } else if (!strncmp(line, "objects", 7)) {               /* the game's class table: 1694 x {u32 object, fn, kind, name} */
        for (int i = 0; i < 1694; i++) {
            const uint64_t *row = (const uint64_t *)(uintptr_t)(0x7101bb7338ull + 32ull * i);
            unsigned id = (uint32_t)row[0];
            char name[8];
            snprintf(name, sizeof name, "%s%04x", id >> 16 == 1 ? "pl" : id >> 16 == 2 ? "em" : id >> 16 == 3 ? "wp" : id >> 16 == 4 ? "et" : id >> 16 == 6 ? "es" : id >> 16 == 7 ? "it" : id >> 16 == 0xc ? "bg" : id >> 16 == 0xd ? "bm" : id >> 16 == 0xe ? "bh" : id >> 16 == 0xf ? "ba" : "??", id & 0xffff);
            if (!a[0] || !strncmp(name, a, strlen(a))) printf("debug: object %s %x %s\n", name, id, (const char *)(uintptr_t)row[3]);
        }
    } else printf("debug: unknown command: %s\n", line);
}
static void debug_tick(Ctx *c) {
    static const char *path;
    static int on = -1;
    static unsigned frame;
    if (on < 0) { path = getenv("AG_DEBUG"); on = path && path[0]; if (on) printf("debug: commands from %s\n", path); }
    if (!on) return;
    if (g_debug_pad) {                                       /* the copies gameplay reads; the menus' copy is made later (h_rebind_menu_pads) */
        debug_pad(0x7104d8f338ull, 0); debug_pad(0x7104d8f418ull, 0); debug_pad(0x7104d8f5d8ull, 0);
        g_debug_pad_edge[0] = 0;
        if (--g_debug_pad_frames <= 0) g_debug_pad = 0;
    }
    debug_spawns(c);
    if (frame++ & 7) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char lines[32][160];
    int count = 0;
    while (count < 32 && fgets(lines[count], sizeof lines[0], f)) { lines[count][strcspn(lines[count], "\r\n")] = 0; if (lines[count][0]) count++; }
    fclose(f); remove(path);
    for (int i = 0; i < count; i++) debug_command(c, lines[i]);
    fflush(stdout);
}
/* [witchtime] Mouse 360-degree spin activation (#194, docs/RE_NOTES.md section 9). nnhid.c sets game_mouse_spin
 * (+1 CW, -1 CCW, 0 idle) and adds signed rotation milliradians to game_mouse_spin_mrad while a circular mouse sweep
 * is active. From h_rebind_pads (before f_7100559c2c -> f_710055a7ec and f_71007ac21c run for the frame), we drive:
 *  1. Cutscene / Event spin QTEs (f_71007ac21c, singleton 0x71043798f0): injects rotating LS cardinal bits into
 *     all_pads[0] (0x7104d8f338); gameplay pads are suppressed during cutscenes so this runs before the pad-flag check.
 *  2. Enemy Torture Attack / Climax spin QTEs (f_710010a9d8, HUD prompt 0x0a) and Hourglass crank puzzles (player state
 *     157 -> f_71004aaf4c): injects a rotating virtual left stick + cardinal bits into gameplay_pads[0] (0x7104d8f418)
 *     so f_710055a7ec drives +452/+456 (Torture Attack) and +460/+464 (Hourglass CW/CCW) and f_710055bd94 sees edges.
 *  3. Combat 360 moves (Bullet Climax, weapon 360+P/K, Demon Slave 360): keeps the eight octant timers
 *     (player + 0x1780 + 376 / + 408) >= 5 without touching the left stick or WASD movement. */
#define MOUSE_SPIN_PAD_ONLY
#include "mouse_spin.h"
static MouseSpinPad g_mouse_spin_pad;
static void mouse_spin_tick(Ctx *c) {
    int spin = game_mouse_spin;
    int delta_mrad = __atomic_exchange_n(&game_mouse_spin_mrad, 0, __ATOMIC_RELAXED);

    /* 1. Cutscene / Event spin QTE (GIGATON): active (+596 != 0), not done (+568 == 0), LS spin type (+612 == 5). */
    uint64_t ev = rd64(0x710249ee20ull);
    if (ev && rd32(ev + 596ull) != 0 && rd32(ev + 568ull) == 0 && rd32(ev + 612ull) == 5u) {
        float vx = 0.0f, vy = 0.0f;
        uint32_t held_ls = 0, pressed_ls = 0;
        if (mouse_spin_pad_step(&g_mouse_spin_pad, spin, delta_mrad, &vx, &vy, &held_ls, &pressed_ls)) {
            uint32_t *w = (uint32_t *)(uintptr_t)0x7104d8f338ull; /* all_pads[0] */
            w[0] = (w[0] & ~0xf0000u) | held_ls;
            w[1] = (w[1] & ~0xf0000u) | pressed_ls;
        }
        return;
    }

    uint64_t fp = rd64(0x710249c388ull);
    if (!fp || !f_710074d490) { mouse_spin_pad_reset(&g_mouse_spin_pad); return; }
    uint8_t b = rd8(fp + 0x12ull);
    uint16_t h = rd16(fp + 0x16ull);
    if ((b & 0x20) || (h & 0x2008)) { mouse_spin_pad_reset(&g_mouse_spin_pad); return; } /* menu / gameplay pad suppressed */

    Ctx t = *c;
    t.x[0] = 0; t.x[1] = 0;
    f_710074d490(&t);
    uint64_t pl = t.x[0];
    if (!pl) { mouse_spin_pad_reset(&g_mouse_spin_pad); return; }

    /* 2. Torture Attack / Climax spin QTE (HUD prompt 0x0a) or Hourglass crank (player state 157). */
    uint64_t hud_ld = rd64(0x71024a91f8ull), hud_lf = rd64(0x71024a9208ull), hud_le = rd64(0x71024a9218ull);
    uint64_t hud_id = rd64(0x71024a8fa0ull), hud_if = rd64(0x71024a8fa8ull), hud_ie = rd64(0x71024a8fb8ull);
    int torture_spin = (hud_ld && hud_lf && hud_le && rd32(hud_lf) != 0 && rd32(hud_ld) == 0x0au && rd32(hud_le) == 0)
                    || (hud_id && hud_if && hud_ie && rd32(hud_if) != 0 && rd32(hud_id) == 0x0au && rd32(hud_ie) == 0);
    int hourglass = rd32(pl + 5208ull) == 157u;
    if (torture_spin || hourglass) {
        float vx = 0.0f, vy = 0.0f;
        uint32_t held_ls = 0, pressed_ls = 0;
        if (mouse_spin_pad_step(&g_mouse_spin_pad, spin, delta_mrad, &vx, &vy, &held_ls, &pressed_ls)) {
            uint32_t *w = (uint32_t *)(uintptr_t)0x7104d8f418ull; /* gameplay_pads[0] */
            w[0] = (w[0] & ~0xf0000u) | held_ls;
            w[1] = (w[1] & ~0xf0000u) | pressed_ls;
            memcpy(w + 4, &vx, 4);
            memcpy(w + 5, &vy, 4);
        }
    } else {
        mouse_spin_pad_reset(&g_mouse_spin_pad);
    }

    /* 3. Combat 360 moves: keep octant timers >= 5 so f_710055a7ec sets +444/+448 without touching WASD. */
    if (!spin) return;
    int32_t *t1 = (int32_t *)(uintptr_t)(pl + 0x1780ull + 376ull);
    int32_t *t2 = (int32_t *)(uintptr_t)(pl + 0x1780ull + 408ull);
    for (int i = 0; i < 8; i++) {
        if (t1[i] < 5) t1[i] = 5;
        if (t2[i] < 5) t2[i] = 5;
    }
}
/* [witchtime] The mouse turns the gameplay camera itself (issue 404, docs/RE_NOTES.md section 9): as a right stick it had the
 * camera's dead zone and its top speed. nnhid.c adds the mouse's movement to game_mouse_cam as an angle (microradians: right,
 * up) while game_mouse_cam_live says the camera took it in the frame before; elsewhere the mouse stays a stick. The camera's
 * stick function 0x710063c148 calls here at two places (lifter/eh.rs FPS_EASE_SITES): site 0, the stick just loaded (s1 x,
 * s0 y, +-1000, dead zone 200): a moving mouse puts a resting stick just past the dead zone, so the camera knows it is being
 * steered (it stops following on its own); site 1, the frame's pitch (s9) and yaw (s0) from the stick (0.0349 a frame at
 * most: 120 degrees a second): the mouse's angle is added before the camera's own rules (axes off, lock-on, the Options'
 * inverts, the pitch limits). */
static int g_mouse_cam_ran;
void mouse_cam(Ctx *c, int site) {
    if (site == 0) {
        if ((game_mouse_cam[0] | game_mouse_cam[1]) && __builtin_fabsf(c->v[1].f[0]) <= 200.0f && __builtin_fabsf(c->v[0].f[0]) <= 200.0f) c->v[1].f[0] = 200.0001f;
        return;
    }
    g_mouse_cam_ran = 1;
    c->v[0].f[0] += (float)__atomic_exchange_n(&game_mouse_cam[0], 0, __ATOMIC_RELAXED) * 1e-6f;
    c->v[9].f[0] -= (float)__atomic_exchange_n(&game_mouse_cam[1], 0, __ATOMIC_RELAXED) * 1e-6f;     /* the stick's up is a negative pitch here */
}
static void mouse_cam_tick(void) {                           /* once a frame: an angle no camera took is dropped, not kept for later */
    if (!(game_mouse_cam_live = g_mouse_cam_ran)) game_mouse_cam[0] = game_mouse_cam[1] = 0;
    g_mouse_cam_ran = 0;
}
/* [witchtime] Built-in mod: infinite enemy HP in the training room (issue #214, runtime/training_mod.h).
 * Set by nnfs.c from config/mods.ini ([mods] training-infinite-hp = on) or AG_TRAINING_INF_HP=1. */
#include "training_mod.h"
__declspec(dllexport) volatile int game_training_inf_hp;
static void training_inf_hp_tick(Ctx *c) {
    if (!game_training_inf_hp) return;
    if (!ag_is_training_room(rd32(AG_ADDR_PHASE), rd32(AG_ADDR_PHASE + 4))) return;
    uint64_t em_type = rd64(AG_ADDR_EMBASE_RTTI_GOT);
    if (!em_type) return;
    uint64_t node = rd64(AG_ADDR_SCENE + 112), end = rd64(AG_ADDR_SCENE + 120);
    for (int lim = 0; node && node != end && lim < 4096; node = rd64(node + 16), lim++) {
        uint64_t ent = rd64(node);
        if (!ent) continue;
        uint8_t ent_flags = rd8(ent + AG_ENT_FLAGS_OFF);
        if (ent_flags & 3u) continue;
        uint64_t obj = rd64(ent + AG_ENT_OBJ_OFF);
        if (!obj) continue;
        uint64_t vt = rd64(obj);
        if (!vt) continue;
        uint64_t get_rtti = rd64(vt + AG_VT_GET_RTTI_OFF);
        if (!get_rtti) continue;
        Ctx t = *c;
        t.x[0] = obj;
        call_indirect(&t, get_rtti);
        uint64_t rtti = t.x[0];
        int is_em = 0;
        for (int depth = 0; rtti && depth < 16; depth++) {
            if (rtti == em_type) { is_em = 1; break; }
            rtti = rd64(rtti);
        }
        if (!is_em) continue;
        int32_t hp = (int32_t)rd32(obj + AG_EM_HP_OFF);
        int32_t max_hp = (int32_t)rd32(obj + AG_EM_MAX_HP_OFF);
        int32_t min_hp = (int32_t)rd32(obj + AG_EM_MIN_HP_OFF);
        int32_t orig_hp = hp, orig_min = min_hp;
        ag_training_enemy_step(&hp, max_hp, &min_hp,
                               rd32(obj + AG_EM_DESPAWN_REQ1_OFF),
                               rd32(obj + AG_EM_DESPAWN_REQ2_OFF),
                               rd32(obj + AG_EM_DESPAWN_FLAGS_OFF),
                               ent_flags);
        if (min_hp != orig_min) wr32(obj + AG_EM_MIN_HP_OFF, (uint32_t)min_hp);
        if (hp != orig_hp) wr32(obj + AG_EM_HP_OFF, (uint32_t)hp);
    }
}
/* 0x7100983610 is empty and called once, just after the frame's pads were copied (0x710095f40c). What gameplay reads is rewritten
 * here: every pad of the first copy, the gameplay copy, the one record. The menus' copy comes from the raw pads later (0x710095f464). */
void h_rebind_pads(Ctx *c) {
    static const struct { uint64_t at; int n; } copies[] = {{0x7104d8f338ull, 4}, {0x7104d8f418ull, 4}, {0x7104d8f5d8ull, 1}};
    presence_tick(c);
    debug_tick(c);
    achieve_tick(c);
    mouse_spin_tick(c);
    mouse_cam_tick();
    training_inf_hp_tick(c);
    if (!game_rebind_live || !(game_rebind_on[0] | game_rebind_on[1])) return;
    const uint8_t *r = rebind_cur(c);
    if (!r) return;
    {   /* test aid: AG_REBIND_LOG=1, player 1's buttons at every change, as the pad has them and as gameplay gets them */
        static int on = -1; static uint32_t last;
        uint32_t w = *(uint32_t *)(uintptr_t)copies[0].at;
        if (on < 0) on = getenv("AG_REBIND_LOG") != NULL;
        if (on && w != last) { last = w; printf("rebind: pad %05x -> game %05x\n", w, rb_to_game(r, w)); fflush(stdout); }
    }
    for (int i = 0; i < 3; i++) for (int p = 0; p < copies[i].n; p++) {
        uint32_t *w = (uint32_t *)(uintptr_t)(copies[i].at + 0x38ull * p);       /* held, pressed, and two more of the same kind */
        for (int k = 0; k < 4; k++) w[k] = rb_to_game(r, w[k]);
    }
}
/* f_710095f464 makes the menus' copy. Pause and Subscreen are read from it (0x7100983660, in 36 places with the menus' own uses of
 * those bits), so while gameplay has the pad, the flags that let the gameplay copy through (0x710095f300), its two bits follow the
 * layout there too. Nothing else of the copy moves, and in a menu nothing does. */
B3_FN void f_710095f464(Ctx *c);
void h_rebind_menu_pads(Ctx *c) {
    f_710095f464(c);
    if (g_debug_pad) { debug_pad(0x7104d8f4f8ull, 1); g_debug_pad_edge[1] = 0; }
    if (!game_rebind_live || !(game_rebind_on[0] | game_rebind_on[1])) return;
    uint64_t fp; uint8_t b; uint16_t h;
    memcpy(&fp, (void *)(uintptr_t)0x710249c388ull, 8); memcpy(&b, (void *)(uintptr_t)(fp + 0x12), 1); memcpy(&h, (void *)(uintptr_t)(fp + 0x16), 2);
    if ((b & 0x20) || (h & 0x2008)) return;
    const uint8_t *r = rebind_cur(c);
    if (!r) return;
    for (int p = 0; p < 4; p++) {
        uint32_t *w = (uint32_t *)(uintptr_t)(0x7104d8f4f8ull + 0x38ull * p);
        for (int k = 0; k < 4; k++) w[k] = (w[k] & ~0x300u) | (rb_to_game(r, w[k]) & 0x300u);
    }
}
/* f_7100b22cc0(character w0, type w1, action w2) -> the prompt's number */
B3_FN void f_7100b22cc0(Ctx *c);
void h_prompt_number(Ctx *c) {
    int ch = (uint32_t)c->x[0] == 1;
    f_7100b22cc0(c);
    if (rebind_of(ch)) c->x[0] = (uint32_t)rb_number(game_rebind[ch], (int)(uint32_t)c->x[0]);
}
/* f_7100b22ee0, the same -> the mask; its one caller tests the menus' copy of the pad, which is not rewritten */
B3_FN void f_7100b22ee0(Ctx *c);
void h_action_mask(Ctx *c) {
    int ch = (uint32_t)c->x[0] == 1;
    f_7100b22ee0(c);
    if (rebind_of(ch)) c->x[0] = rb_to_pad(game_rebind[ch], (uint32_t)c->x[0]);
}
/* f_7100b31b60(settings x0, character w1) -> the control type. A layout counts from Type A, and the type stays in the save */
B3_FN void f_7100b31b60(Ctx *c);
void h_control_type(Ctx *c) {
    int ch = (uint32_t)c->x[1] == 1;
    f_7100b31b60(c);
    if (game_rebind_on[ch]) c->x[0] = 0;
}
/* f_7100c0f960(x0 a text's tag, UTF-16) -> the tag's symbol. Every button tag of the game's text comes here, the HUD's lists every
 * frame: [BTN:R2 ], and [KC:AVOID ] by way of its button (0x7100961b44). By Pro button; the space is in the name. */
B3_FN void f_7100c0f960(Ctx *c);
void h_text_symbol(Ctx *c) {
    static const uint16_t *const tag[16] = {(const uint16_t *)u"[BTN:A ]", (const uint16_t *)u"[BTN:B ]", (const uint16_t *)u"[BTN:X ]", (const uint16_t *)u"[BTN:Y ]",
        (const uint16_t *)u"[BTN:L3 ]", (const uint16_t *)u"[BTN:R3 ]", (const uint16_t *)u"[BTN:L1 ]", (const uint16_t *)u"[BTN:R1 ]", (const uint16_t *)u"[BTN:L2 ]", (const uint16_t *)u"[BTN:R2 ]",
        (const uint16_t *)u"[BTN:START ]", (const uint16_t *)u"[BTN:SELECT ]", (const uint16_t *)u"[BTN:DP_L ]", (const uint16_t *)u"[BTN:DP_U ]", (const uint16_t *)u"[BTN:DP_R ]", (const uint16_t *)u"[BTN:DP_D ]"};
    uint64_t text = c->x[0];
    const uint8_t *r = text ? rebind_cur(c) : NULL;
    c->x[0] = text;
    for (int b = 0; r && b < 16; b++) {
        const uint16_t *name = tag[b], *t = (const uint16_t *)(uintptr_t)text;
        int i = 1;                                         /* past the [ or the < */
        while (name[i] != ']' && t[i] == name[i]) i++;
        if (name[i] == ']' && (t[i] == ']' || t[i] == '>')) { c->x[0] = (uint64_t)(uintptr_t)tag[r[b]]; break; }
    }
    f_7100c0f960(c);
}
/* [witchtime] Host versions of game functions (tools/agbuild/src/lifter/eh.rs HOST_OVERRIDES: their direct calls come here).
 * f_7100b382c0(value w0, uint32 *even x1, uint32 *odd x2): even = the even bits of the value packed into 16, odd = the odd
 * bits; returns odd in x0 (the original: three bit reversals and a 32-step loop of read-modify-writes, about 1,300
 * instructions). Outputs that overlap go to the lifted original (its order of stores decides there).
 * AG_HOSTFN_CHECK=1 (test): on the first call, 200,000 values through both, outputs and x0 compared. */
B3_FN void f_7100b382c0(Ctx *c);
static uint32_t even_bits16(uint32_t v) {
    v &= 0x55555555u; v = (v | v >> 1) & 0x33333333u; v = (v | v >> 2) & 0x0F0F0F0Fu; v = (v | v >> 4) & 0x00FF00FFu;
    return (v | v >> 8) & 0x0000FFFFu;
}
static void morton_split32(Ctx *c) {
    uint64_t a = c->x[1], b = c->x[2];
    uint32_t v = (uint32_t)c->x[0], e = even_bits16(v), o = even_bits16(v >> 1);
    memcpy((void *)(uintptr_t)a, &e, 4); memcpy((void *)(uintptr_t)b, &o, 4);
    c->x[0] = o; c->x[8] = 32; c->x[9] = 0x80000000u;
}
static void morton_check(Ctx *c) {
    static uint32_t out[4];
    uint64_t s = 0x9E3779B97F4A7C15ull;
    long bad = 0;
    for (int i = 0; i < 200000; i++) {
        Ctx t = *c, u = *c;
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        uint32_t v = i < 64 ? (i < 32 ? 1u << i : ~(1u << (i - 32))) : (uint32_t)s;
        t.x[0] = u.x[0] = v; t.x[1] = u.x[1] = (uint64_t)(uintptr_t)&out[0]; t.x[2] = u.x[2] = (uint64_t)(uintptr_t)&out[1];
        out[0] = out[1] = 0xdeadbeef; morton_split32(&t); uint32_t e = out[0], o = out[1];
        out[0] = out[1] = 0xdeadbeef; f_7100b382c0(&u);
        if (e != out[0] || o != out[1] || t.x[0] != u.x[0]) { if (bad++ < 5) printf("hostfn: TEST: morton_split32(%08x): host %08x %08x x0 %llx, game %08x %08x x0 %llx\n", v, e, o, (unsigned long long)t.x[0], out[0], out[1], (unsigned long long)u.x[0]); }
    }
#ifndef _WIN32
    {   /* the time of each, on this thread (Linux only: clock_gettime) */
        struct timespec t0, t1, t2;
        Ctx t = *c; t.x[1] = (uint64_t)(uintptr_t)&out[0]; t.x[2] = (uint64_t)(uintptr_t)&out[1];
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int i = 0; i < 100000; i++) { t.x[0] = (uint32_t)(i * 2654435761u); morton_split32(&t); }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        for (int i = 0; i < 100000; i++) { t.x[0] = (uint32_t)(i * 2654435761u); t.x[31] = c->x[31]; f_7100b382c0(&t); }
        clock_gettime(CLOCK_MONOTONIC, &t2);
        printf("hostfn: TEST: morton_split32 %.1f ns a call, the lifted original %.1f ns\n", ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / 1e5,
               ((t2.tv_sec - t1.tv_sec) * 1e9 + (t2.tv_nsec - t1.tv_nsec)) / 1e5);
    }
#endif
    printf("hostfn: TEST: morton_split32 against the game's f_7100b382c0: 200000 values, %ld differ\n", bad);
}
void h_morton_split32(Ctx *c) {
    static int chk = -1;
    if (chk < 0) { chk = 0; if (getenv("AG_HOSTFN_CHECK")) morton_check(c); }
    uint64_t a = c->x[1], b = c->x[2];
    if (a < b + 4 && b < a + 4) { f_7100b382c0(c); return; }
    morton_split32(c);
}

/* [witchtime] CP5C: f_7100d03ac0(x0 unused, x1 base, w2 lo, w3 hi): Hoare quicksort of 48-byte records by unsigned
 * key ((uint64_t)u32[+32] << 32) | u32[+36]. Exact midpoint, comparison order, swap behavior and recursion bounds
 * match f_7100d03ac0 bit-for-bit even on duplicate keys. AG_HOSTFN_CHECK=1 verifies against lifted f_7100d03ac0. */
B3_FN void f_7100d03ac0(Ctx *c);
#ifndef _WIN32
static _Thread_local uint64_t g_sort48_chk_buf;
static inline uint64_t sort48_chk_load(void) { return g_sort48_chk_buf; }
static inline void sort48_chk_store(uint64_t v) { g_sort48_chk_buf = v; }
#else
static uint64_t g_sort48_chk_buf;
static inline uint64_t sort48_chk_load(void) { return __atomic_load_n(&g_sort48_chk_buf, __ATOMIC_ACQUIRE); }
static inline void sort48_chk_store(uint64_t v) { __atomic_store_n(&g_sort48_chk_buf, v, __ATOMIC_RELEASE); }
#endif
static inline uint64_t sort48_key(const uint8_t *p) {
    uint32_t k0, k1;
    memcpy(&k0, p + 32, 4);
    memcpy(&k1, p + 36, 4);
    return ((uint64_t)k0 << 32) | (uint64_t)k1;
}
static inline void sort48_swap(uint8_t *a, uint8_t *b) {
    uint64_t t[6], u[6];
    memcpy(t, a, 48);
    memcpy(u, b, 48);
    memcpy(a, u, 48);
    memcpy(b, t, 48);
}
static void sort48_impl(uint8_t *base, int32_t lo, int32_t hi) {
    for (;;) {
        uint32_t sum = (uint32_t)hi + (uint32_t)lo;
        int32_t mid = ((int32_t)sum >= 0 ? (int32_t)sum : (int32_t)(sum + 1u)) >> 1;
        uint64_t pkey = sort48_key(base + (int64_t)mid * 48);
        int32_t i = lo, j = hi;
        for (;;) {
            while (sort48_key(base + (int64_t)i * 48) < pkey) i++;
            while (pkey < sort48_key(base + (int64_t)j * 48)) j--;
            if (j <= i) break;
            sort48_swap(base + (int64_t)i * 48, base + (int64_t)j * 48);
            i++;
            j--;
        }
        int32_t left_hi = i - 1;
        int32_t right_lo = j + 1;
        int do_left = lo < left_hi;
        int do_right = right_lo < hi;
        if (do_left && do_right) {
            if (left_hi - lo < hi - right_lo) {
                sort48_impl(base, lo, left_hi);
                lo = right_lo;
            } else {
                sort48_impl(base, right_lo, hi);
                hi = left_hi;
            }
        } else if (do_left) {
            hi = left_hi;
        } else if (do_right) {
            lo = right_lo;
        } else {
            return;
        }
    }
}
static void sort48_check(Ctx *c) {
    /* Guard sentinels on both sides + unaligned +1 offset test + sorted/reverse/equal/duplicate/extreme keys */
    static uint8_t buf_a[264 * 48 + 16], buf_b[264 * 48 + 16];
    uint64_t s = 0xD1B54A32D192ED03ull;
    long bad = 0;
    for (int t = 0; t < 400; t++) {
        int unalign = (t % 7 == 0) ? 1 : 0;
        int total = (t < 16) ? (t + 1) : (int)(1 + (s % 240));
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        int lo = (t % 5 == 0 && total > 4) ? (int)(s % (uint64_t)(total / 2)) : 0;
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        int hi = (t % 5 == 0 && total > 4) ? (lo + (int)(s % (uint64_t)(total - lo))) : (total - 1);
        int pad = 4; /* 4 untouched sentinel records before and after */
        size_t bytes = (size_t)(total + 2 * pad) * 48;
        uint8_t *a = buf_a + unalign, *b = buf_b + unalign;
        for (size_t k = 0; k < bytes; k++) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; a[k] = (uint8_t)s; }
        uint8_t *base_a = a + (size_t)pad * 48, *base_b = b + (size_t)pad * 48;
        if (t == 20) { /* already sorted */
            for (int i = 0; i < total; i++) { uint32_t k0 = (uint32_t)i, k1 = (uint32_t)i; memcpy(base_a + i * 48 + 32, &k0, 4); memcpy(base_a + i * 48 + 36, &k1, 4); }
        } else if (t == 21) { /* reverse sorted */
            for (int i = 0; i < total; i++) { uint32_t k0 = (uint32_t)(total - i), k1 = 0xffffffffu - (uint32_t)i; memcpy(base_a + i * 48 + 32, &k0, 4); memcpy(base_a + i * 48 + 36, &k1, 4); }
        } else if (t == 22) { /* all equal keys */
            for (int i = 0; i < total; i++) { uint32_t k0 = 0x80000000u, k1 = 0x12345678u; memcpy(base_a + i * 48 + 32, &k0, 4); memcpy(base_a + i * 48 + 36, &k1, 4); }
        } else if (t % 4 == 0) { /* heavy duplicates + extreme unsigned values */
            static const uint32_t vals[6] = {0u, 1u, 0x7fffffffu, 0x80000000u, 0xfffffffeu, 0xffffffffu};
            for (int i = 0; i < total; i++) {
                s ^= s << 13; s ^= s >> 7; s ^= s << 17;
                uint32_t k0 = vals[s % 6], k1 = vals[(s >> 8) % 6];
                memcpy(base_a + i * 48 + 32, &k0, 4); memcpy(base_a + i * 48 + 36, &k1, 4);
            }
        }
        memcpy(b, a, bytes);
        sort48_impl(base_a, lo, hi);
        /* Bypass h_sort48 for base_b so f_7100d03ac0 executes 100% lifted including recursive calls */
        sort48_chk_store((uint64_t)(uintptr_t)base_b);
        Ctx u = *c;
        u.x[0] = 0; u.x[1] = (uint64_t)(uintptr_t)base_b; u.x[2] = (uint32_t)lo; u.x[3] = (uint32_t)hi;
        f_7100d03ac0(&u);
        sort48_chk_store(0);
        if (memcmp(a, b, bytes) != 0) {
            if (bad++ < 5) printf("hostfn: TEST: sort48 trial %d (total=%d lo=%d hi=%d unalign=%d) differs\n", t, total, lo, hi, unalign);
        }
    }
    printf("hostfn: TEST: sort48 against the game's f_7100d03ac0: 400 arrays (sentinels+duplicates+unaligned), %ld differ\n", bad);
    fflush(stdout);
}
void h_sort48(Ctx *c) {
    static int chk;
    uint64_t cb = sort48_chk_load();
    if (__builtin_expect(cb && c->x[1] == cb, 0)) { f_7100d03ac0(c); return; }
    if (__builtin_expect(!__atomic_load_n(&chk, __ATOMIC_RELAXED), 0)) {
        if (__atomic_exchange_n(&chk, 1, __ATOMIC_ACQ_REL) == 0 && getenv("AG_HOSTFN_CHECK")) sort48_check(c);
    }
    if (__builtin_expect(!c->x[1], 0)) { f_7100d03ac0(c); return; }
    int32_t lo = (int32_t)(uint32_t)c->x[2], hi = (int32_t)(uint32_t)c->x[3];
    if (__builtin_expect(lo >= hi, 0)) { if (lo > hi) f_7100d03ac0(c); return; }
    sort48_impl((uint8_t *)(uintptr_t)c->x[1], lo, hi);
}

/* [witchtime] CP6B: f_7100cca690(x0 out_quat[4], x1 in_euler[4]): Euler angles to normalized quaternion using exact
 * minimax sin/cos polynomials, IEEE-754 mul/add order (FP_CONTRACT OFF; fmaf ONLY on the single F_MLA range reduction),
 * and lifted fallback on non-finite / out-of-range / NaN-norm inputs. Verified bit-exact via AG_HOSTFN_CHECK=1. */
B3_FN void f_7100cca690(Ctx *c);
static inline float e2q_f32(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }
#pragma STDC FP_CONTRACT OFF
static int euler_to_quat_fast(float *out, const float *in_ptr) {
    float in[4];
    memcpy(in, in_ptr, 16);
    /* Require finite inputs well within int32 range for exact F1_CVTZS equivalence; fallback handles NaN/Inf/huge. */
    for (int k = 0; k < 3; k++) {
        uint32_t bits; memcpy(&bits, &in[k], 4);
        if ((bits & 0x7fffffffu) >= 0x4e6e6b28u) return 0; /* |in[k]| >= 1e9f or NaN/Inf */
    }
    const float c_inv2pi = e2q_f32(0x3e22f983u);
    const float c_neg2pi = e2q_f32(0xc0c90fdbu);
    const float c_s4 = e2q_f32(0x362e9c5bu), c_s3 = e2q_f32(0xb94fb223u), c_s2 = e2q_f32(0x3c08873eu), c_s1 = e2q_f32(0xbe2aaaa4u);
    const float c_c4 = e2q_f32(0x37bf6415u), c_c3 = e2q_f32(0xbab55937u), c_c2 = e2q_f32(0x3d2aa441u), c_c1 = e2q_f32(0xbeffffa7u), c_c0 = e2q_f32(0x3f7ffffdu);
    float s[3], co[3];
    for (int k = 0; k < 3; k++) {
        float x = in[k] * 0.5f;
        float q = x * c_inv2pi;
        float adj = (q >= 0.0f) ? 0.5f : -0.5f;
        float n = (float)(int32_t)(q + adj);
        x = fmaf(c_neg2pi, n, x);
        float x2 = x * x;
        float sv = x2 * c_s4; sv = sv + c_s3;
        sv = x2 * sv; sv = sv + c_s2;
        sv = x2 * sv; sv = sv + c_s1;
        sv = x2 * sv; sv = sv + 1.0f;
        s[k] = x * sv;
        float cv = x2 * c_c4; cv = cv + c_c3;
        cv = x2 * cv; cv = cv + c_c2;
        cv = x2 * cv; cv = cv + c_c1;
        cv = x2 * cv; cv = cv + c_c0;
        co[k] = cv;
    }
    float c0s1 = co[0] * s[1];
    float c1s0 = co[1] * s[0];
    float q0 = (c1s0 * co[2]) - (c0s1 * s[2]);
    float q1 = (c1s0 * s[2]) + (c0s1 * co[2]);
    float s0s1 = s[0] * s[1];
    float c0c1 = co[0] * co[1];
    float q2 = (c0c1 * s[2]) - (s0s1 * co[2]);
    float q3 = (c0c1 * co[2]) + (s0s1 * s[2]);
    float len2 = (q2 * q2 + q0 * q0) + (q3 * q3 + q1 * q1);
    float len = sqrtf(len2);
    if (!isfinite(len) || len == 0.0f) return 0;
    float inv = 1.0f / len;
    float res[4] = {q0 * inv, q1 * inv, q2 * inv, q3 * inv};
    memcpy(out, res, 16);
    return 1;
}
#pragma STDC FP_CONTRACT DEFAULT
static void euler_to_quat_check(Ctx *c) {
    uint64_t rng = 0x9E3779B97F4A7C15ull;
    long bad = 0;
    static const uint32_t edge[] = {
        0x00000000u, 0x80000000u, 0x00000001u, 0x80000001u, 0x3f800000u, 0xbf800000u,
        0x40490fdbu, 0xc0490fdbu, 0x40c90fdbu, 0xc0c90fdbu, 0x47c35000u, 0xc7c35000u,
        0x4e6e6b27u, 0x4e6e6b28u, 0x7f800000u, 0xff800000u, 0x7fc00000u
    };
    int nedge = (int)(sizeof edge / sizeof edge[0]);
    for (int i = 0; i < 200000; i++) {
        float in[4], out_h[4], out_g[4];
        if (i < nedge * nedge) {
            uint32_t b0 = edge[i / nedge], b1 = edge[i % nedge], b2 = edge[(i * 7) % nedge];
            memcpy(&in[0], &b0, 4); memcpy(&in[1], &b1, 4); memcpy(&in[2], &b2, 4); in[3] = 0.0f;
        } else {
            for (int k = 0; k < 4; k++) {
                rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
                in[k] = ((int32_t)(rng & 0xffffffu) - 0x800000) * 1e-4f;
            }
        }
        int aliased = (i % 13 == 0);
        float alias_h[4], alias_g[4];
        memcpy(alias_h, in, 16); memcpy(alias_g, in, 16);
        Ctx t = *c, u = *c;
        t.x[0] = (uint64_t)(uintptr_t)(aliased ? alias_h : out_h);
        t.x[1] = (uint64_t)(uintptr_t)(aliased ? alias_h : in);
        if (!euler_to_quat_fast((float *)(uintptr_t)t.x[0], (const float *)(uintptr_t)t.x[1])) f_7100cca690(&t);
        u.x[0] = (uint64_t)(uintptr_t)(aliased ? alias_g : out_g);
        u.x[1] = (uint64_t)(uintptr_t)(aliased ? alias_g : in);
        f_7100cca690(&u);
        const void *ph = aliased ? alias_h : out_h;
        const void *pg = aliased ? alias_g : out_g;
        if (memcmp(ph, pg, 16) != 0) {
            if (bad++ < 5) {
                const uint32_t *ah = (const uint32_t *)ph, *ag = (const uint32_t *)pg;
                printf("hostfn: TEST: euler_to_quat trial %d differs: host %08x %08x %08x %08x vs game %08x %08x %08x %08x\n",
                       i, ah[0], ah[1], ah[2], ah[3], ag[0], ag[1], ag[2], ag[3]);
            }
        }
    }
    printf("hostfn: TEST: euler_to_quat against the game's f_7100cca690: 200000 vectors (edge+NaN+aliased), %ld differ\n", bad);
    fflush(stdout);
}
void h_euler_to_quat(Ctx *c) {
    static int chk;
    if (__builtin_expect(!__atomic_load_n(&chk, __ATOMIC_RELAXED), 0)) {
        if (__atomic_exchange_n(&chk, 1, __ATOMIC_ACQ_REL) == 0 && getenv("AG_HOSTFN_CHECK")) euler_to_quat_check(c);
    }
    if (__builtin_expect(!c->x[0] || !c->x[1], 0) ||
        !euler_to_quat_fast((float *)(uintptr_t)c->x[0], (const float *)(uintptr_t)c->x[1])) {
        f_7100cca690(c);
    }
}

/* f_71007e1fe4: see quad_walk.h. w1 width, w2 height, w7 levels below this node; on the stack the node's Morton index and the
 * two maps. AG_QUADWALK=0 off; AG_QUADWALK_CHECK=1 (test): the lifted walk runs too and must return the same. */
B3_FN void f_71007e1fe4(Ctx *c);
void h_quad_walk(Ctx *c) {
    static int on = -1, chk;
    static int lifted;                             /* the check's walk: every node lifted (the game DLL has no thread-local storage; one thread walks) */
    if (on < 0) { const char *e = getenv("AG_QUADWALK"); chk = getenv("AG_QUADWALK_CHECK") != NULL; on = !(e && !atoi(e)); }
    int d = (int)(uint32_t)c->x[7];
    if (on && !lifted && d >= 2 && d < 16) {
        uint64_t sp = c->x[31], pa, pb;
        uint32_t idx;
        memcpy(&idx, (void *)(uintptr_t)sp, 4); memcpy(&pa, (void *)(uintptr_t)(sp + 8), 8); memcpy(&pb, (void *)(uintptr_t)(sp + 16), 8);
        int r = quad_state((const uint8_t *)(uintptr_t)pa, (const uint8_t *)(uintptr_t)pb, (uint32_t)c->x[1], (uint32_t)c->x[2], even_bits16(idx) << d, even_bits16(idx >> 1) << d, 1u << d);
        if (r >= 0) {
            if (chk) { lifted = 1; f_71007e1fe4(c); lifted = 0; if ((uint32_t)c->x[0] != (uint32_t)r) printf("quadwalk: TEST: FAILED: levels %d: %d here, %u lifted\n", d, r, (uint32_t)c->x[0]); }
            c->x[0] = (uint32_t)r;
            return;
        }
    }
    f_71007e1fe4(c);
}

/* f_7100d02de0(mode w0): the game's main loop (0x7100670b80) asks for its frame-rate mode each frame from its own state
 * flags (1 = 30 fps on the title, in menus and cutscenes; 0 = 60; 2 = 15); the mode is applied at 0x7100cfd9b8 (present
 * interval 1 / 2 / 4) and read back by 0x7100670c08 and 0x7100cb4f54 (frames -> seconds at 60 / 30 / 15). By default a 1
 * is made 0 so the title, menus and cutscenes run at 60 fps (or frame_rate above 60; AG_CUTSCENE_FPS=30 keeps the console's
 * 30 fps mode for testing). Each change of the mode asked for is logged with the wall-clock time (the start and end of a
 * cutscene). */
B3_FN void f_7100d02de0(Ctx *c);
B3_FN void f_7100d02e10(Ctx *c);
B3_FN void f_7100cfd7ac(Ctx *c);
/* frame_rate above 60 (graphics.ini; gfx_options.c sets RECOMPS_UNCAP=1 and RECOMPS_TARGET_FPS=<fps>): the clock below measures real time below 1.0 */
static int uncap_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("RECOMPS_UNCAP"); v = e && atoi(e); } return v; }
static int pace_rate(void) { static int v = -1; if (v < 0) { const char *e = getenv("RECOMPS_TARGET_FPS"); v = e ? atoi(e) : 0; } return v; }
static int cutscene_30(void) { static int v = -1; if (v < 0) { const char *e = getenv("AG_CUTSCENE_FPS"); v = e && atoi(e) == 30; } return v; }
static int g_fps_forced;                           /* the game asked for 30 fps and runs at 60 / frame_rate */
static uint64_t g_fps_gfx_obj;                     /* graphics object for which the logical mode shadow state is valid */
static int g_fps_want_req;                         /* game's un-forced requested mode (0=60, 1=30, 2=15) */
static int g_fps_want_applied;                     /* game's un-forced applied mode (committed when f_7100cfd7ac succeeds) */
static int g_one_pass;                             /* h_frame_clock: this fixed-step frame runs one logic step (h_main_pass) */
static int g_half;                                 /* the last frame ran the first kind of logic step alone, so this one is the second (h_step_kind) */
static int g_exact;                                /* h_frame_clock: this frame is a fixed-step one of the spider ride's scene, whose steps must be 1.0 (scene_even) */
static uint32_t state_flags(void) { uint64_t fp; uint32_t f; memcpy(&fp, (void *)(uintptr_t)0x710249c388ull, 8); memcpy(&f, (void *)(uintptr_t)fp, 4); return f; }
static uint64_t b3_gfx_obj(void) { uint64_t g = 0; memcpy(&g, (void *)(uintptr_t)0x71024accc0ull, 8); return g; }
static void fps_mode_shadow_reset(void) {
    __atomic_store_n(&g_fps_gfx_obj, 0ull, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fps_want_req, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fps_want_applied, 0, __ATOMIC_RELEASE);
}
void h_fps_mode_set(Ctx *c) {
    static int last = -1;
    int sixty = !cutscene_30();
    int rate = pace_rate(), below = rate > 0 && rate < 60;
    int want = (int)(uint32_t)c->x[0];
    /* title, menus, cutscenes and rides (flag 16) run at 60 fps or frame_rate (real time). At frame_rate <= 30 they keep
     * the console's native 30 fps 2-pass mode. The chapter 3 spider ride's prompt scene (g_exact = eva142) keeps exact 1.0
     * steps: 60 single steps/s at >= 60 (display.c paces interval 2 at 60 Hz above 60), or 30 two-step frames/s below 60. */
    g_fps_forced = want == 1 && (rate > 0 && rate <= 30 ? 0 : g_exact ? (!uncap_on() && !below) : (uncap_on() || below || sixty || (state_flags() & 0x10000)));
    if (want != last) {
        struct timespec ts; timespec_get(&ts, TIME_UTC);
        printf("fps mode: the game asks for mode %d (%s) at %.3f s (wall clock; AG_FRAMETIMES has it per frame)%s\n", want, want == 0 ? "60 fps" : want == 1 ? "30 fps" : want == 2 ? "15 fps" : "?",
               (double)ts.tv_sec + ts.tv_nsec / 1e9,
               g_fps_forced ? (uncap_on() || below ? ": runs at frame_rate" : ": runs at 60")
                            : (want == 1 && g_exact && uncap_on() ? ": runs at 60 (exact step)"
                             : want == 1 && g_exact && below ? ": runs at 30 (exact step)" : ""));
        fflush(stdout);
        last = want;
    }
    if (g_fps_forced) c->x[0] = 0;
    f_7100d02de0(c);
    if ((uint32_t)c->x[0] != 0) {
        uint64_t obj = b3_gfx_obj();
        if (obj) {
            if (obj != __atomic_load_n(&g_fps_gfx_obj, __ATOMIC_ACQUIRE)) {
                uint32_t cur_applied = 0;
                memcpy(&cur_applied, (void *)(uintptr_t)(obj + 1292ull), 4);
                __atomic_store_n(&g_fps_want_applied, (int)cur_applied, __ATOMIC_RELEASE);
                __atomic_store_n(&g_fps_gfx_obj, obj, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&g_fps_want_req, want, __ATOMIC_RELEASE);
        }
    }
}
/* f_7100cfd7ac: applies the requested mode (+1288 -> +1292) at frame end. Commit the game's logical (un-forced) mode on
 * success so f_7100cb4f20 (frames -> seconds) keeps the exact 1-frame apply cadence and original 30 fps divisor when mode 1
 * was forced to mode 0 for presentation. */
void h_gfx_mode_apply(Ctx *c) {
    uint64_t obj = c->x[0];
    f_7100cfd7ac(c);
    if ((uint32_t)c->x[0] != 0 && obj) {
        if (obj == __atomic_load_n(&g_fps_gfx_obj, __ATOMIC_ACQUIRE)) {
            int req = __atomic_load_n(&g_fps_want_req, __ATOMIC_ACQUIRE);
            __atomic_store_n(&g_fps_want_applied, req, __ATOMIC_RELEASE);
        } else {
            uint32_t cur_applied = 0;
            memcpy(&cur_applied, (void *)(uintptr_t)(obj + 1292ull), 4);
            __atomic_store_n(&g_fps_want_req, (int)cur_applied, __ATOMIC_RELEASE);
            __atomic_store_n(&g_fps_want_applied, (int)cur_applied, __ATOMIC_RELEASE);
            __atomic_store_n(&g_fps_gfx_obj, obj, __ATOMIC_RELEASE);
        }
    }
}
/* f_7100d02e10: returns the applied frame-rate mode (+1292). When called from f_7100cb4f20 (0x7100cb4f54, frames -> seconds)
 * while mode 1 was forced to mode 0, return 1 so frame-count durations divide by 30 instead of 60 (avoiding 2x speedup). */
void h_fps_mode_get(Ctx *c) {
    uint64_t lr = c->x[30];
    f_7100d02e10(c);
    if (lr == 0x7100cb4f58ull && (uint32_t)c->x[0] == 0) {
        uint64_t obj = b3_gfx_obj();
        if (obj && obj == __atomic_load_n(&g_fps_gfx_obj, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&g_fps_want_applied, __ATOMIC_ACQUIRE) == 1) {
            c->x[0] = 1;
        }
    }
}
/* f_7100c1f600(clock x0, step s0, measured w1): the main loop's per-frame clock, called just before the mode is chosen. It
 * stores the last frame's length in ms at clock+0xf0 and keeps the frame's step at clock+0xe0: with w1 = 1 (gameplay) a
 * ratio of the measured frame time, with w1 = 0 (the title, menus and cutscenes: the game's state flags 28 and 30) s0 as it
 * is, 1.0 a logic step, two of them a 30 Hz frame (h_main_pass). Such a scene follows real time at any frame rate (#45, #47: its long sounds do, they never wait for a late frame):
 * the step stays even, 0.5 at 60, 1.0 at 30, and what late frames owe is paid off gently (scene_step.h), on the spider ride in whole frames (scene_even). (A fixed 0.5: 92.3 s for the 92.1 s cutscene at 60 fps, but 97.9 s at 56 fps in 4K.) A measured step (w1 = 1)
 * follows the real frame time already. */
B3_FN void f_7100c1f600(Ctx *c);
/* Is scene ev%04x playing? The scene slots: *0x71024aae68, 8 of 112 bytes, +0 bit 0 on, +56 the scene, its header at +8, the number at +4. */
static int scene_playing(uint32_t ev) {
    uint64_t slots;
    memcpy(&slots, (void *)(uintptr_t)0x71024aae68ull, 8);
    for (int i = 0; slots && i < 8; i++) {
        uint64_t q = slots + 112 * (uint64_t)i, sc, hdr; uint32_t on, n;
        memcpy(&on, (void *)(uintptr_t)q, 4); memcpy(&sc, (void *)(uintptr_t)(q + 56), 8);
        if (!(on & 1) || !sc) continue;
        memcpy(&hdr, (void *)(uintptr_t)(sc + 8), 8);
        if (!hdr) continue;
        memcpy(&n, (void *)(uintptr_t)(hdr + 4), 4);
        if (n == ev) return 1;
    }
    return 0;
}
/* The main loop runs two logic steps in a frame of a fixed-step scene, when flags 28 and 30 were set before the frame's first:
 * 2 steps of 1.0 a 30 Hz frame, 60 a second, each 1/60 s. They are of two kinds. In the first, flag 27 set (0x7100670d0c to
 * 0x7100670d90), the timeline update 0x7100bbcb94 recomputes its pause bits. In the second (0x7100670da4: pads, 0x7100671600) it
 * latches what was asked for: a skip, a branch, a chain, ProgressAct (0x71007078a0, 0x7100707860 read the flag). At 60 fps
 * both are 120 steps a second, so whatever counts steps runs twice as fast whatever the step (#45: the spider ride's third
 * jump prompt, not found by the census), and the first kind alone latches nothing (#65: a chained scene's skip sticks and it
 * plays on behind black; #67, #69: the ride's ProgressAct is lost and it runs into its death cut). So above 30 fps a frame
 * takes one step of twice the size and the kinds take turns (h_step_kind): on time those are the console's logic steps,
 * one a frame. f_7100b20a20 ends a logic step; called from 0x7100670d88 it comes just before the loop's test of bit 28 of
 * w21, that register's last use. Flag 21 repeats the second step until the scene player reaches a frame it seeks
 * (0x7100bb2350 clears the flag), so it is read after the first step; the console's next frame starts with the first kind. */
B3_FN void f_7100b20a20(Ctx *c);
void h_main_pass(Ctx *c) {
    int first = c->x[30] == 0x7100670d8cull;
    f_7100b20a20(c);
    if (!first || !g_one_pass) return;
    if (state_flags() & 0x200000) g_half = 0; else c->x[21] &= ~(uint64_t)0x10000000;
}
/* f_710067037c: its one call, 0x7100670d18, comes just after flag 27 is set in the word at x19 and before the first step's jobs */
B3_FN void f_710067037c(Ctx *c);
void h_step_kind(Ctx *c) {
    if (scene_second(&g_half, g_one_pass)) { uint32_t f = state_flags() & ~0x8000000u; memcpy((void *)(uintptr_t)c->x[19], &f, 4); }
    f_710067037c(c);
}
/* Statically verified once-per-render-frame counter sites (outside the 2-pass logic loop in fixed-step 30 fps scenes).
 * In promoted single-pass fixed scenes (g_one_pass = 1, step = 2*k = 60 units/s), these scale by the coherent outer_scale
 * (0.5) so they preserve their original 30 Hz cadence instead of running at 2x speed. */
static float b3_site_scale(uint64_t key, float outer_scale) {
    if (outer_scale == 1.0f) return 1.0f;
    switch (key) {
    case 0x71006dfb74ull: case 0x71006e0200ull: case 0x71006e1c2cull: case 0x71006e25bcull:
    case 0x7100bd5d98ull: case 0x7100bd5dbcull: case 0x7100bf0aa8ull: case 0x7100bf0ba4ull:
        return outer_scale;
    default:
        return 1.0f;
    }
}
#define FPS_COUNTERS_PER_FIELD 1
#define FPS_SITE_SCALE(key, outer_scale) b3_site_scale((key), (outer_scale))
#include "fps_counters.h"
/* [witchtime] rumble blend 0x7100cc3710 (slots A and B: 0x7100cc379c, 0x7100cc3800): stock computes weight from
 * (old_remaining - 2) / total assuming de == 1. When fps_ci returns de == 0 at remaining == 1, old_remaining - 2 == -1
 * extrapolates outside [0, 1]. Setting x12 = new_remaining (x13) + 1 makes x12 - 2 == new_remaining - 1 >= 0 (identical
 * to stock when de == 1, 0 when de == 0 at remaining == 1, accurate when de > 1). */
void fps_rumble_rem(Ctx *c, int r) {
    (void)r;
    c->x[12] = (uint32_t)c->x[13] + 1U;
}
/* a smoothing x += k (T - x) a frame (lifter/eh.rs FPS_EASE_SITES; k in s<r>): k becomes 1 - (1 - k)^step, what frames of
 * this update's length add up to in the same time; unchanged at a step of 1.0. Off: stock. */
void fps_ease(Ctx *c, int r) {
    float k = c->v[r].f[0], st = fps_ease_step();
    if (fc_sites_on() && st != 1.0f && k > 0.0f && k < 1.0f) c->v[r].f[0] = 1.0f - powf(1.0f - k, st);
}
/* The cloth and hair tick 0x71008132f8 (#487; the sites are in agbuild/edits.rs). Its pull to the animated pose, its sway and its
 * soft bend limit ran once a frame at full strength while gravity took the step, so hair and skirts hung higher the higher the
 * frame rate. The tick's own step is at sp + 0x60 and never above 1. When it's 1 the terms are right as made, and that covers
 * 60 fps and below and the 15 whole steps it runs at once to settle after a reset. */
static float cloth_step(Ctx *c) {
    float own, st = fps_ease_step();
    memcpy(&own, (void *)(uintptr_t)(c->x[31] + 0x60), 4);
    return fc_sites_on() && own < 1.0f && st < 1.0f ? st : 1.0f;
}
void cloth_ease(Ctx *c, int r) { if (cloth_step(c) < 1.0f) fps_ease(c, r); }
void cloth_scale(Ctx *c, int r) { c->v[r].f[0] *= cloth_step(c); }
void cloth_keep(Ctx *c, int r) { c->v[r].f[0] = powf(c->v[r].f[0], cloth_step(c)); }
/* the breaking floors of Ginnungagap count in 60 Hz frames, so only this update's part of a frame is taken (#487) */
void fall_step(Ctx *c, int r) { if (fc_sites_on()) c->v[r].f[0] *= fps_ease_step(); }
/* The purple flash at the end of a combo (#489): its count goes from 45 to 0, and the game plays the flash when the count it just
 * loaded (w8) is 44. Above 60 fps the count stays at 44 for more than one update and below 60 it can skip it, so the flash goes
 * with the one update that takes the count (w9 is the new one) below 44. At 60 that's the same frame as before. */
void combo_light(Ctx *c, int r) { c->x[r] = (int32_t)c->x[r] >= 44 && (int32_t)c->x[9] < 44 ? 44 : 0; }
/* The black part of the credits (#497). After the last fight the game sets 0x40000000 so Bayonetta stops, and a scene's start clears
 * it (0x71007b5ef8). At 60 the scene after that fight has already started by then, at 120 it starts a frame later and the flag is
 * lost, so you could hear her fight on behind the credits. It goes back on as the game starts running again after the scene, and
 * the game clears it itself when the credits are over. */
void credits_hold(Ctx *c, int r) { uint64_t a = c->x[r] + 0x10; wr32(a, rd32(a) | 0x40000000u); }
/* f_71007077d0(w0): the game's set / clear of flag 28, called by a scene's start (0x7100bb1bf4) and end (0x7100bb2a6c, after it
 * zeroes the movie handle at +168). A movie scene left without it plays on with the subtitles of a 30 fps scene (#72), so it is
 * set again here. Not seen on Linux; the line in the log tells whether that is what a reporter's PC does. */
B3_FN void f_71007077d0(Ctx *c);
static void keep_movie_flag(Ctx *c) {
    static uint64_t told;
    uint64_t slots, x0 = c->x[0];
    memcpy(&slots, (void *)(uintptr_t)0x71024aae68ull, 8);
    for (int i = 0; slots && i < 8; i++) {
        uint64_t q = slots + 112 * (uint64_t)i, sc, hdr; uint32_t on, movie; int8_t fps, base;
        memcpy(&on, (void *)(uintptr_t)q, 4); memcpy(&sc, (void *)(uintptr_t)(q + 56), 8);
        if (!(on & 1) || !sc) continue;
        memcpy(&movie, (void *)(uintptr_t)(sc + 168), 4); memcpy(&hdr, (void *)(uintptr_t)(sc + 8), 8);
        memcpy(&fps, (void *)(uintptr_t)(hdr + 144), 1); memcpy(&base, (void *)(uintptr_t)(hdr + 145), 1);
        uint32_t flags = state_flags();
        if (!movie_flag_lost(flags, movie != 0, fps, base)) continue;
        c->x[0] = 1; f_71007077d0(c); c->x[0] = x0;
        if (sc != told) { told = sc; printf("movie scene %d: flag 28 was clear, set again (flags %08x -> %08x)\n", i, flags, state_flags()); fflush(stdout); }
        return;
    }
}
/* [witchtime] issue 86: model_lod = highest. 7100bd563c picks a mesh's level into *x1 (-2 none, -1 hidden, 0 finest): every
 * multi-level mesh stays at its finest, also past its last distance, so the far ones stay drawn. Meshes with one level keep
 * their distance cut, as with the Switch "Increased LOD" mod (mov w8, #0 at 7100bd5b2c), which runs after that cut. The
 * finest is LODE (level *(x0 + 0x1c)), which the game itself picks only in cutscenes, else 0 (issue 443). Bit
 * *(x0 + 0x18) + 8 of the mesh flags *(x6 + 28) says LODE can be drawn: it is clear while LODE's event file is not loaded.
 * A level is picked for the whole model, so one whose LODE drops a mesh stays at LOD0 in play, otherwise Luka has no coat
 * (issue 476). The instance is the x19 the one caller, 7100bd5b3c, keeps at sp + 72; its model is at + 8, the .wmb at + 0. */
B3_FN void f_7100bd563c(Ctx *c);
static int model_lod_highest(void) {
    if (!game_model_lod) { const char *e = getenv("AG_MODEL_LOD"); game_model_lod = e && !strcmp(e, "highest") ? 2 : 1; }
    return game_model_lod == 2;
}
void h_model_lod(Ctx *c) {
    int32_t last, bit, lode, *out = (int32_t *)(uintptr_t)c->x[1]; uint32_t flags;
    memcpy(&last, (void *)(uintptr_t)(c->x[0] + 0x14), 4);
    memcpy(&bit, (void *)(uintptr_t)(c->x[0] + 0x18), 4);
    memcpy(&lode, (void *)(uintptr_t)(c->x[0] + 0x1c), 4);
    memcpy(&flags, (void *)(uintptr_t)(c->x[6] + 28), 4);
    int finest = bit >= 0 && flags >> ((bit + 8) & 31) & 1 ? lode : 0;
    uint64_t inst, res, wmb; memcpy(&inst, (void *)(uintptr_t)(c->x[31] + 72), 8);
    int levels = (int32_t)c->x[2] < last ? (int32_t)c->x[2] : last;      /* the last level this call may pick */
    f_7100bd563c(c);
    if (!model_lod_highest() || (*out < 0 && (*out != -1 || levels <= 0))) return;
    if (finest && *out != lode) {      /* a cutscene keeps the LODE the game picked */
        memcpy(&res, (void *)(uintptr_t)(inst + 8), 8); memcpy(&wmb, (void *)(uintptr_t)res, 8);
        if (wmb && lode_drops_mesh((const uint8_t *)(uintptr_t)wmb, lode)) finest = 0;
    }
    *out = finest;
}
/* [witchtime] issue 443: LODE of 79 models is in an event file (.wme) of their own, which the game loads when an instance's
 * flags ask for it (cutscenes; bit 0: the pause menu and photo mode) and drops 3 frames after the last one did. With
 * model_lod = highest every drawn instance asks. 7100bd2034 (x0 an instance, once a frame) gathers the flags into the file's
 * job *(resource + 256), 7100bcf4dc (x0 the job, x1 the manager) reads and clears them. Bit 27 is ours, seen here only. */
#define EVENT_MODEL_WANTED (1u << 27)
#define EVENT_HEAP_KEEP (16u << 20)       /* bytes that stay free for the cutscenes: the files are up to 33 MB, the heap 56 */
B3_FN void f_7100bd2034(Ctx *c);
B3_FN void f_7100bcf4dc(Ctx *c);
B3_FN void f_7100cd3bec(Ctx *c);          /* x0 a heap -> its largest free block */
void h_model_frame(Ctx *c) {
    uint64_t inst = c->x[0], drawn, res, job = 0; uint32_t flags;
    f_7100bd2034(c);
    if (!model_lod_highest()) return;
    memcpy(&drawn, (void *)(uintptr_t)(inst + 392), 8); memcpy(&res, (void *)(uintptr_t)(inst + 8), 8);
    if (drawn && res) memcpy(&job, (void *)(uintptr_t)(res + 256), 8);
    if (!job) return;
    memcpy(&flags, (void *)(uintptr_t)(job + 8), 4); flags |= EVENT_MODEL_WANTED; memcpy((void *)(uintptr_t)(job + 8), &flags, 4);
}
static int event_heap_has_room(Ctx *c, uint64_t job, uint64_t mgr) {
    uint64_t size, heaps, heap; memcpy(&size, (void *)(uintptr_t)(job + 72), 8); memcpy(&heaps, (void *)(uintptr_t)(mgr + 352), 8);
    for (uint64_t i = 0; i < heaps; i++) {
        if (!(*(uint8_t *)(uintptr_t)(mgr + 368 + 16 * i) & 1)) continue;      /* bit 0: the heap for event files */
        memcpy(&heap, (void *)(uintptr_t)(mgr + 360 + 16 * i), 8);
        c->x[0] = heap; f_7100cd3bec(c); uint64_t room = c->x[0]; c->x[0] = job; c->x[1] = mgr;
        return room >= size + EVENT_HEAP_KEEP;
    }
    return 0;
}
void h_event_model(Ctx *c) {
    uint64_t job = c->x[0], mgr = c->x[1]; uint32_t flags, state;
    memcpy(&flags, (void *)(uintptr_t)(job + 8), 4); memcpy(&state, (void *)(uintptr_t)(job + 16), 4);
    if (flags & EVENT_MODEL_WANTED && model_lod_highest() && (state != 1 || event_heap_has_room(c, job, mgr))) {      /* 1: not loaded */
        flags |= 1; memcpy((void *)(uintptr_t)(job + 8), &flags, 4);
    }
    f_7100bcf4dc(c);
}
/* [witchtime] issue 434: effects = reduced. Every effect start comes through 7100b90780 (x0 {u32 kind, u32 object},
 * w1 number; 0 back = no such effect, which callers take): kind 1 is the common file, kind 2 an object's, the object's
 * category in bits 16..19 (1 pl, 2 em, 3 wp, 4 et ...; docs/RE_NOTES.md section 11). Mask 0xa (bits 1 and 3: player and
 * weapons) leaves out Bayonetta's limb and weapon trails, sparkles and shards (~70 % of a training-room fight's starts)
 * and keeps enemies' attacks, hit flashes, blood and tracers. AG_EFFECT_HIDE=<hex mask> overrides the mask for testing. */
B3_FN void f_7100b90780(Ctx *c);
static int effect_hide_mask(void) {
    static int env_mask = -2;
    if (env_mask == -2) { const char *e = getenv("AG_EFFECT_HIDE"); env_mask = e && e[0] ? (int)strtol(e, NULL, 16) : -1; }
    if (env_mask >= 0) return env_mask;
    if (!game_effects) { const char *e = getenv("AG_EFFECTS"); game_effects = e && !strcmp(e, "reduced") ? 2 : 1; }
    return game_effects == 2 ? 0xa : 0;
}
void h_effect_play(Ctx *c) {
    int hide = effect_hide_mask();
    if (hide) {
        const uint32_t *key = (const uint32_t *)(uintptr_t)c->x[0];
        if (key[0] - 1 < 2 && (hide >> (key[0] == 2 ? (key[1] >> 16) & 15 : 0) & 1)) { c->x[0] = 0; return; }
    }
    f_7100b90780(c);
}
/* [witchtime] issue 223: the white puff under the flower groups is its own model (It0003_ground, object 0xeef00 at x19 + 0x12d0),
 * hidden below 0.05 of the screen, the default 710082064c stores from w[r] when the object is set up. With model_lod =
 * highest it gets a cutoff next to none (not 0: the function reads a level's 0 as not set). Found by ekius42. */
void lod_cut(Ctx *c, int r) {
    uint32_t id; memcpy(&id, (void *)(uintptr_t)(c->x[19] + 0x12d0), 4);
    if (id == 0xeef00 && (uint32_t)c->x[r] == 0x3d4ccccd && model_lod_highest()) c->x[r] = 0x358637bd;      /* 1e-6f */
}
/* [witchtime] issue 245: DLAA takes no scene smaller than its output, so the game's resolution levels are held at the top,
 * for every player. 71006d3bb4, once a frame, picks the scene's target set (8 sets, 1600x896 .. 640x360; 0 and 1 are both 1600x896).
 * In play (no flag at G + 0x4a44 / 0x4a38, G = *0x710249c4a8) the set is table[min(n, cap) + 3] of {1, 1, 2, 3, 4, 5, 6}
 * (0x710183beb4), n = the int at G + 0x4a34 plus a global's and a flag's part: 0 gives set 3, 1440x816, and -3 or less the
 * first entry, 1600x896. The int at G + 0xd610 (-1 as a rule) only moves the second index the function makes. Held: the
 * selector runs with -8 there and the game's own number is put back.
 * Not covered: set 7 (640x360), picked without n when *(*0x710249d0d8 + 816) is 1; never seen in a run. */
B3_FN void f_71006d3bb4(Ctx *c);
void h_res_select(Ctx *c) {
    static int hold = -1;      /* AG_RES_HOLD=0: the game's own levels (TEST) */
    if (hold < 0) { const char *e = getenv("AG_RES_HOLD"); hold = !e || atoi(e); }
    uint64_t g; memcpy(&g, (void *)(uintptr_t)0x710249c4a8ull, 8);
    if (!hold || !g) { f_71006d3bb4(c); return; }
    int32_t *n = (int32_t *)(uintptr_t)(g + 0x4a34), was = *n;
    *n = -8;
    f_71006d3bb4(c);
    *n = was;
}
/* TEST ONLY: RECOMPS_TEST_WITCHTIME=<s>[,<s>...]: Witch Time starts at those seconds after the first frame, as a dodge at the
 * last moment starts it: 0x71007a2894(manager *0x710249c470, w1..w5 0, speed s0 0.02, length s1 180 frames, s2 0; the
 * dodge's caller 0x710039d86c), called from the main loop's clock (the game's thread, between frames) with the guest's
 * registers kept. The start routine leaves it alone when the manager is busy or off (+0x9c, +0x168). */
B3_FN void f_71007a2894(Ctx *c);
static void test_witch_time(Ctx *c) {
    static int n = -1; static double at[16], t0; static int next;
    struct timespec ts; timespec_get(&ts, TIME_UTC);
    double now = (double)ts.tv_sec + ts.tv_nsec / 1e9;
    if (n < 0) {
        const char *e = getenv("RECOMPS_TEST_WITCHTIME"); n = 0; t0 = now;
        while (e && *e && n < 16) { at[n++] = atof(e); e = strchr(e, ','); if (e) e++; else break; }
    }
    if (next >= n || now - t0 < at[next]) return;
    next++;
    uint64_t mgr = 0; memcpy(&mgr, (void *)(uintptr_t)0x710249c470ull, 8);
    if (!mgr) {
        printf("test: Witch Time skipped at %.1f s (manager unavailable)\n", now - t0); fflush(stdout);
        return;
    }
    int32_t busy156 = 0; uint32_t en360 = 0; float before36 = 0.0f, after36 = 0.0f;
    memcpy(&busy156, (void *)(uintptr_t)(mgr + 156ull), 4);
    memcpy(&en360, (void *)(uintptr_t)(mgr + 360ull), 4);
    memcpy(&before36, (void *)(uintptr_t)(mgr + 36ull), 4);
    Ctx keep = *c;
    c->x[0] = mgr; c->x[1] = c->x[2] = c->x[3] = c->x[4] = c->x[5] = 0;
    memset(&c->v[0], 0, sizeof c->v[0]); memset(&c->v[1], 0, sizeof c->v[1]); memset(&c->v[2], 0, sizeof c->v[2]);
    c->v[0].f[0] = 0.02f; c->v[1].f[0] = 180.0f;
    f_71007a2894(c);
    *c = keep;
    memcpy(&after36, (void *)(uintptr_t)(mgr + 36ull), 4);
    const char *status = busy156 > 0 ? "rejected (busy)" : en360 == 0 ? "rejected (disabled)"
                       : (before36 <= 0.0f && after36 > 0.0f) ? "activated"
                       : (before36 > 0.0f && after36 > before36) ? "extended"
                       : (before36 > 0.0f && after36 == before36) ? "already active"
                       : "no activation (unexpected)";
    printf("test: Witch Time %s at %.1f s (RECOMPS_TEST_WITCHTIME; mgr %llx, dur %.1f->%.1f, +156=%d, +360=%u)\n",
           status, now - t0, (unsigned long long)mgr, before36, after36, busy156, en360);
    fflush(stdout);
}
void h_frame_clock(Ctx *c) {
    uint64_t obj = c->x[0];
    __atomic_store_n(&g_clock_ctx, c, __ATOMIC_RELAXED);
    keep_movie_flag(c);
    {   /* [witchtime] TEST ONLY: AG_TEST_FRAME_MS=<ms> spins that long every frame: a slow machine's frame rate (#421) */
        static int ms = -1;
        if (ms < 0) { const char *e = getenv("AG_TEST_FRAME_MS"); ms = e ? atoi(e) : 0; }
        if (ms > 0) {                              /* a spin: no sleep call is common to both platforms here */
            struct timespec a, b; timespec_get(&a, TIME_UTC);
            do timespec_get(&b, TIME_UTC); while ((b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6 < ms);
        }
    }
    test_witch_time(c);
    int fixed = (uint32_t)c->x[1] == 0, ride = state_flags() & 0x10000;
    float s0 = c->v[0].f[0];
    int scene_fixed = fixed && s0 == 1.0f;         /* mode 2 loading passes s0 = 4.0: excluded from 30 Hz scene scaling */
    int rate = pace_rate(), below = rate > 0 && rate < 60;
    g_exact = scene_fixed && ride && scene_playing(0xa142);
    /* s0 is 4.0 in the game's mode 2; at frame_rate <= 30 (or eva142 below 60) keep the console's 2-pass 30 Hz mode */
    static int two, slow_run, told;                /* the machine is below 30 fps: two logic steps a frame (#421, scene_step.h); never changed between the two kinds of a pair */
    float last_ms; memcpy(&last_ms, (void *)(uintptr_t)(obj + 0xf0), 4);      /* the frame before the last one's length: the call below stores the last one's */
    if (!scene_fixed) two = slow_run = 0;          /* only a scene's own frames count: a loading screen's are 66 ms on any machine */
    else if (!g_half && last_ms > 0.0f) {
        int was = two;
        if (scene_two_steps(&two, &slow_run, last_ms / (1000.0f / 30.0f)) != was && told++ < 20) { printf("fixed-step clock: %s (frame %.1f ms)\n", two ? "below 30 fps, two logic steps a frame" : "one logic step a frame again", last_ms); fflush(stdout); }
    }
    g_one_pass = scene_fixed && (rate > 0 && rate <= 30 ? 0 : g_exact ? !below : two ? 0 : (!cutscene_30() || uncap_on() || below || ride));
    float old_carry = 0.0f;
    if (!fixed) memcpy(&old_carry, (void *)(uintptr_t)(obj + 0xe4), 4);
    f_7100c1f600(c);
    int pause_measured = 0;
    float pause_ms = 0.0f;
    {
        static float owed, avg;                    /* 30 Hz frames of real time the scene is behind, and its mean frame (scene_step.h) */
        static int was_fixed, was_paused, frames;
        if (scene_fixed) {
            float v, ms;
            uint32_t flags = state_flags();
            memcpy(&v, (void *)(uintptr_t)(obj + 0xe0), 4); memcpy(&ms, (void *)(uintptr_t)(obj + 0xf0), 4);
            float even = g_one_pass ? 0.5f : 1.0f;     /* the step of a frame on time; at frame_rate != 60 a frame is shorter or longer */
            if (g_one_pass && !g_exact && rate > 0 && rate != 60) even = 30.0f / (float)(rate > 60 && game_pace_hz >= 60 && game_pace_hz < rate ? game_pace_hz : rate);      /* frame generation's cap: the ticks the game gets */
            float due = isfinite(ms) && ms > 0.0f ? ms / (1000.0f / 30.0f) : even;
            if (uncap_on() && !rate && due < even && !g_exact) even = due;
            /* the load before a scene is not the scene's time, nor is its pause menu (flags 14 and 0: its clock stands); the
             * mean frame is kept through both (#368: reset to even, a slow machine fell 75-135 ms behind for 3-5 s after each) */
            int entering = !was_fixed;
            int paused = (flags & 0x4001u) != 0;
            int reset = entering || paused;
            if (reset) { owed = 0.0f; due = even; if (avg < even) avg = even; }
            float k = g_exact ? scene_even(&owed, due, even, &g_one_pass, g_half) : reset ? even : scene_step(&owed, &avg, due, even);
            if (entering) frames = 0;
            if (!g_exact && !reset && ++frames % 600 == 0) printf("fixed-step clock: picture %.0f ms behind real time (avg frame %.1f ms, step %.3f)\n", owed * (1000.0f / 30.0f), avg * (1000.0f / 30.0f), k);
            v *= g_one_pass ? 2.0f * k : k;            /* one logic step: it is 2 of the 1/60 s ones of a 30 Hz frame */
            memcpy((void *)(uintptr_t)(obj + 0xe0), &v, 4);
            /* On sustained pause frames (not scene entry, which can carry a 66 ms load frame), feed the measured time
             * of a late frame to frame counters so UI counters do not slow down when actual fps < target rate; halve on 2-pass frames so
             * counters visited on both passes do not double-charge. */
            if (paused && !entering && was_paused && !g_exact && isfinite(ms) && ms > 0.0f) {
                pause_measured = 1;
                pause_ms = ms;
            }
            was_paused = paused;
        } else if (!fixed) {                       /* gameplay's frames: a scene starts at the machine's frame rate */
            float ms; memcpy(&ms, (void *)(uintptr_t)(obj + 0xf0), 4);
            if (isfinite(ms) && ms > 0.0f) scene_mean(&avg, ms / (1000.0f / 30.0f));
            was_paused = 0;
        } else {                                   /* mode 2 loading (s0 == 4.0): leave step untouched and do not pollute avg */
            was_paused = 0;
        }
        was_fixed = scene_fixed;
    }
    /* Gameplay (w1 = 1): keep real time down to 15 fps (4.0 ceiling, matching the game's 15 fps mode and scene_step.h;
     * stock f_7100c1f600 clamps at 2.0, slowing down below 30 fps — issue 210). Above 60 fps (uncap_on), also lower the
     * 1.0 floor to 1/16 (960 fps) with no carry. The global override (7100ba3300's float, when above 0) always wins. */
    if (!fixed) {
        uint64_t p; float ov, ms, per;
        memcpy(&p, (void *)(uintptr_t)0x71024aaea0ull, 8); memcpy(&ov, (void *)(uintptr_t)p, 4);
        memcpy(&ms, (void *)(uintptr_t)(obj + 0xf0), 4); memcpy(&per, (void *)(uintptr_t)(obj + 0xec), 4);
        if (!(ov > 0.0f) && per > 0.0f && isfinite(ms)) {
            if (uncap_on()) {
                float s = ms / per, z = 0.0f;
                s = s < 0.0625f ? 0.0625f : s > 4.0f ? 4.0f : s;
                memcpy((void *)(uintptr_t)(obj + 0xe0), &s, 4); memcpy((void *)(uintptr_t)(obj + 0xe4), &z, 4);
            } else {
                float s = ms / per - (isfinite(old_carry) ? old_carry : 0.0f);
                if (s > 2.0f) {
                    float z = 0.0f;
                    if (s > 4.0f) s = 4.0f;
                    memcpy((void *)(uintptr_t)(obj + 0xe0), &s, 4); memcpy((void *)(uintptr_t)(obj + 0xe4), &z, 4);
                }
            }
        }
    }
    {   /* publish coherent counter step, outer-frame scale (0.5 in promoted 1-pass scenes) and easing step */
        float st = 0.0f; memcpy(&st, (void *)(uintptr_t)(obj + 0xe0), 4);
        float counter_st = st;
        if (pause_measured) {
            float frame60 = pause_ms / (1000.0f / 60.0f);
            if (frame60 > 4.0f) frame60 = 4.0f;
            float measured = g_one_pass ? frame60 : frame60 * 0.5f;
            if (measured > st * 1.1f) counter_st = measured;     /* a frame on time keeps the even step: jitter made counters stand still and jump */
        }
        float outer_scale = (scene_fixed && g_one_pass) ? 0.5f : 1.0f;
        fps_counters_tick_ex(c, counter_st, outer_scale, st);
        static int log = -1;                       /* [witchtime] TEST ONLY: AG_STEPLOG=1: the game's step every 300 updates */
        if (log < 0) log = getenv("AG_STEPLOG") != NULL;
        uint64_t upd = fps_counters_upd();
        if (log && upd % 300 == 0) {
            float ms, per; memcpy(&ms, (void *)(uintptr_t)(obj + 0xf0), 4); memcpy(&per, (void *)(uintptr_t)(obj + 0xec), 4);
            printf("steplog: update %llu fixed %d step %g counter_st %g outer %g ms %g per %g\n",
                   (unsigned long long)upd, fixed, st, counter_st, outer_scale, ms, per);
        }
    }
}

/* [witchtime] aspect ratios (graphics.ini aspect_ratio; gfx_options.c hands it on as RECOMPS_ASPECT = width / height;
 * docs/STATUS.md "Aspect ratios"). f_710070a740(int *w x0, int *h x1) answers the docked screen size, 1600x900;
 * f_710070a760 the handheld one, 1280x720. Their callers (the NVN window textures, 0x7100d0c990; the docked / handheld
 * switch, 0x7100cfdc50) take it as the window's size. The height stays, the width follows the ratio (even). The scene's
 * targets keep their 16:9 sizes in the game (nvn_vk_draw.c makes them wider: rs_xstretch); the cameras follow below.
 * shortcut: checked on the title screen and 4 minutes of Shibuya (movies, menus and a real ultrawide monitor not yet). */
B3_FN void f_710070a740(Ctx *c);
B3_FN void f_710070a760(Ctx *c);
/* [witchtime] A live shape (Android foldables: folded, unfolded). RECOMPS_ASPECT_MAX (the app sets it on a phone with a
 * hinge) makes the window textures and the render-target heap for the widest shape up to it at the start; the game only crops
 * inside them (0x7100cfd9f4: on a docked / handheld change it waits 3 frames, then asks the screen getter, crops the window
 * to the answer, stores it as the window's size at graphics + 0x10cc, makes its scene targets again and gives the cameras
 * that follow the window the new aspect). The runtime asks for a new shape in game_aspect_want (display.c); h_ui_element
 * starts that change by the game's own latch (0x7104f1b9f0) and countdown (0x710224b6e0), and the shape the overrides
 * use (game_aspect) becomes the new one when the getter is asked, the moment the game crops. */
__declspec(dllexport) volatile float game_aspect = -1.0f, game_aspect_want;      /* the shape in use (width / height; 0: the game's 16:9); the one asked for */
static float aspect_want(void) {
    if (game_aspect < 0.0f) { const char *e = getenv("RECOMPS_ASPECT"); float v = e ? (float)atof(e) : 0.0f; game_aspect = v >= 0.25f && v <= 8.0f ? v : 0.0f; }
    return game_aspect;
}
static float aspect_max(void) {      /* the widest shape the window and the heap are made for: the start's, or RECOMPS_ASPECT_MAX when wider */
    static float m = -1.0f;
    if (m < 0.0f) { const char *e = getenv("RECOMPS_ASPECT_MAX"); float v = e ? (float)atof(e) : 0.0f, a = aspect_want(); m = v >= 0.25f && v <= 8.0f && v > (a > 0.0f ? a : 16.0f / 9.0f) ? v : a; }
    return m;
}
static void screen_size_aspect(Ctx *c) {
    float a = aspect_want();
    if (c->x[30] == 0x7100d0c994ull) a = aspect_max();      /* the window textures' size (the window set-up, 0x7100d0c914) */
    else if ((c->x[30] == 0x7100cfdbdcull || c->x[30] == 0x7100cfdc54ull) && game_aspect_want > 0.0f) a = game_aspect = game_aspect_want;      /* the game crops to the new shape now */
    if (a <= 0.0f) return;
    int32_t w, h; memcpy(&w, (void *)(uintptr_t)c->x[0], 4); memcpy(&h, (void *)(uintptr_t)c->x[1], 4);
    w = 2 * (int32_t)((float)h * a / 2.0f + 0.5f);
    memcpy((void *)(uintptr_t)c->x[0], &w, 4);
}
void h_screen_docked(Ctx *c) { f_710070a740(c); screen_size_aspect(c); }      /* the originals only store: x0, x1 stay */
void h_screen_handheld(Ctx *c) { f_710070a760(c); screen_size_aspect(c); }
/* The chapter select's aim (0x7100920570) is a point on the map moved by the stick. It is projected with the camera's
 * viewport, which has the screen getters' width (h_screen_*), and kept on screen by the screen's corners mapped back with
 * 0x7100d02d70's width (+304 of the graphics object, 1280 whatever the window): wider than 16:9 the aim could not reach
 * the right part of the screen. Those calls that work in the camera's viewport get its width: the aim, the fights'
 * off-screen arrow, tests whether a projected point is on screen, target picks around the middle, the ray through the
 * middle, the stick-aim cursor (at rest half the width, moved within 80 % of that, its ray left of the middle at 21:9). The
 * getter's other callers want 1280 (the capture effects' texel sizes, the UI camera) or are not about the screen.
 * f_7100a6f5a0(x s0, y s1) stores the aim's position on screen (one caller, 0x710091c298, by the same projection) for
 * the ring drawn there, in the UI's space (h_ui_ortho): at 21:9 the ring was 290 units right of the aim. */
B3_FN void f_7100d02d70(Ctx *c);
void h_screen_w(Ctx *c) {
    f_7100d02d70(c);
    float a = aspect_want();
    if (a <= 0.0f) return;
    switch (c->x[30]) {
    case 0x71009207fcull:      /* the aim */
    case 0x71009c93b8ull: case 0x71009c9520ull: case 0x71009c9640ull:      /* the arrow */
    case 0x7100269080ull: case 0x71005a1a00ull: case 0x7100864cc4ull: case 0x710086fb10ull: case 0x71008af4f8ull:      /* on screen? */
    case 0x7100787350ull: case 0x7100787360ull: case 0x71007834ecull: case 0x7100783500ull: case 0x7100783534ull:      /* picks */
    case 0x710052dfecull:      /* the ray */
    case 0x71004f63d4ull: case 0x71004f65acull: case 0x71004f7390ull: case 0x71004f7438ull: case 0x710041af94ull: case 0x71004a9828ull:      /* the aim cursor (+0x17c40): */
    case 0x71004d8954ull: case 0x71004d8c7cull: case 0x7100536c84ull: case 0x710053819cull: case 0x7100538710ull: case 0x7100398c74ull: break;      /* half this width, then unprojected */
    default: return;
    }
    uint64_t g; int32_t h; memcpy(&g, (void *)(uintptr_t)0x71024accc0ull, 8); memcpy(&h, (void *)(uintptr_t)(g + 308), 4);
    c->x[0] = (uint32_t)(2 * (int32_t)((float)h * a / 2.0f + 0.5f));
}
/* f_7100c1dfe8: a UI clip element (the HUD's gauges: health, magic, the enemy bars; their fill is the scissor) turns its
 * rectangle into the target's pixels as (x + 640) * the target's width (0x7100d02d90) / 1280: the UI's 1280 x 720 with
 * its centre at 640. Wider than 16:9 the UI is 720 * ratio wide with its centre in the middle, so the fill was cut
 * short (74 % of a full health bar at 21:9 with the HUD at the edges, 20 % centred). The width it reads is scaled to
 * 1280 / (720 * ratio) (target_w), and the rectangle is moved right by half the extra width (clip_cmd: the command it
 * is copied into is allocated at 0x7100c1e388, then the rectangle is read back from [sp]). A taller screen does the same with
 * the height (target_h, 0x7100d02db0). A rectangle over all of the 1280 (or 720) becomes all of the screen: what it clips
 * is widened by h_ui_element. */
static float g_clip_off, g_clip_y, g_clip_w, g_clip_h;
B3_FN void f_7100d02d90(Ctx *c);
void h_target_w(Ctx *c) {
    f_7100d02d90(c);
    float a = aspect_want();
    if (c->x[30] == 0x7100c1e044ull || c->x[30] == 0x7100c1e110ull) g_clip_off = 0.0f;      /* not wider any more (a live shape) */
    if (a > 16.0f / 9.0f && (c->x[30] == 0x7100c1e044ull || c->x[30] == 0x7100c1e110ull)) {
        double ui = (double)(2 * (int32_t)(720.0f * a / 2.0f + 0.5f)), w = (double)(uint32_t)c->x[0];
        g_clip_off = (float)((ui - 1280.0) / 2.0 * w / ui); g_clip_w = (float)w;
        c->x[0] = (uint32_t)(w * 1280.0 / ui + 0.5);
    }
}
B3_FN void f_7100d02db0(Ctx *c);
void h_target_h(Ctx *c) {
    f_7100d02db0(c);
    float a = aspect_want();
    if (c->x[30] == 0x7100c1e04cull || c->x[30] == 0x7100c1e118ull) g_clip_y = 0.0f;
    if (a > 0.0f && a < 16.0f / 9.0f && (c->x[30] == 0x7100c1e04cull || c->x[30] == 0x7100c1e118ull)) {
        double ui = 1280.0 / (double)a, h = (double)(uint32_t)c->x[0];
        g_clip_y = (float)((ui - 720.0) / 2.0 * h / ui); g_clip_h = (float)h;
        c->x[0] = (uint32_t)(h * 720.0 / ui + 0.5);
    }
}
B3_FN void f_7100d04414(Ctx *c);
void h_clip_cmd(Ctx *c) {
    int ours = c->x[30] == 0x7100c1e38cull && aspect_want() > 0.0f;
    f_7100d04414(c);
    if (!ours || (g_clip_off == 0.0f && g_clip_y == 0.0f)) return;
    float r[4]; memcpy(r, (void *)(uintptr_t)c->x[31], 16);      /* x0 y0 x1 y1 */
    float t = (g_clip_w - 2.0f * g_clip_off) * 0.99f;      /* it must reach the 1280's right edge too: a heading's wipe is as long at very wide ratios, ui_rule */
    if (g_clip_off != 0.0f && r[2] - r[0] >= t && r[2] >= t) { r[0] = 0.0f; r[2] = g_clip_w; }
    else { r[0] += g_clip_off; r[2] += g_clip_off; }
    if (g_clip_y != 0.0f && r[3] - r[1] >= (g_clip_h - 2.0f * g_clip_y) * 0.99f) { r[1] = 0.0f; r[3] = g_clip_h; }
    else { r[1] += g_clip_y; r[3] += g_clip_y; }
    memcpy((void *)(uintptr_t)c->x[31], r, 16);
}
/* f_7100d07610(slot w0, left s0, right s1, top s2, bottom s3, near s4, far s5): the UI's flat projection, one caller (0x7100640218),
 * 0 to 1280 and 0 to 720 whatever the screen: the chapter select and the menus were stretched with it. It gets the space
 * the UI's camera shows in a fight (h_camera_perspective): the 1280 x 720 in the middle, unstretched, and more around it. */
static float ui_x0, ui_y0, ui_k = 1.0f;      /* a point of the screen in 720 high units (the viewport's) -> the UI's: x * ui_k + ui_x0, y * ui_k + ui_y0 */
static float ui_ortho_for = -1.0f;           /* the shape the projection was made for: the game makes it once (graphics set-up 0x7100640120) */
B3_FN void f_7100d07610(Ctx *c);
void h_ui_ortho(Ctx *c) {
    float a = aspect_want();
    ui_ortho_for = a;
    ui_x0 = ui_y0 = 0.0f; ui_k = 1.0f;      /* a live shape can go from wider to narrower */
    if (a > 16.0f / 9.0f) { ui_x0 = (1280.0f - (float)(2 * (int32_t)(720.0f * a / 2.0f + 0.5f))) / 2.0f; c->v[0].f[0] += ui_x0; c->v[1].f[0] -= ui_x0; }
    else if (a > 0.0f) { ui_k = 1280.0f / (720.0f * a); ui_y0 = (720.0f - 720.0f * ui_k) / 2.0f; c->v[2].f[0] += ui_y0; c->v[3].f[0] -= ui_y0; }
    f_7100d07610(c);
}
/* The screen's size in that space, for a sprite in the UI's screen mode (lifter eh.rs UI_SIZE_SITES). */
uint32_t ag_ui_w_bits(void) { float w = 1280.0f - 2.0f * ui_x0; uint32_t b; memcpy(&b, &w, 4); return b; }
uint32_t ag_ui_h_bits(void) { float h = 720.0f - 2.0f * ui_y0; uint32_t b; memcpy(&b, &h, 4); return b; }
/* The capture effects (element types 1000 gauss, 1011 colour shift, 1020 and 1021 radial, the Yes / No dialog's last element)
 * copy the window to a texture and draw it back with u = UI x / 1280, v = UI y / 720 (0x7100d02d70 and 0x7100d02d80), so u = 1
 * was the right of the window. In the space above the window's left edge is ui_x0: the dialog came out squeezed into the
 * middle 1280, and 1021's shader paints outside 0..1 black. 0x7100c025a4 and 0x7100c00b98 (quad, x2 -> u0 v0 u1 v1) get them
 * corrected. 1011 has the same call with the sprite's own UVs when [x21 + 0x18] = 0 (material, not capture). Types 1001
 * and 1010 are in no layout. */
static void ui_capture_uv(float *t) {
    if (ui_x0 == 0.0f && ui_y0 == 0.0f) return;
    float w = 1280.0f - 2.0f * ui_x0, h = 720.0f - 2.0f * ui_y0;
    t[0] = (t[0] * 1280.0f - ui_x0) / w; t[2] = (t[2] * 1280.0f - ui_x0) / w;
    t[1] = (t[1] * 720.0f - ui_y0) / h; t[3] = (t[3] * 720.0f - ui_y0) / h;
}
B3_FN void f_7100c025a4(Ctx *c);
void h_capture_quad(Ctx *c) {
    float t[4]; uint64_t lr = c->x[30]; uint32_t cap = 1;
    if (lr == 0x7100972924ull) memcpy(&cap, (void *)(uintptr_t)(c->x[21] + 0x18), 4);
    if ((lr == 0x71009732dcull || lr == 0x7100972dc8ull || lr == 0x7100972924ull) && cap) {
        memcpy(t, (void *)(uintptr_t)c->x[2], 16); ui_capture_uv(t); c->x[2] = (uint64_t)(uintptr_t)t;
    }
    f_7100c025a4(c);
}
B3_FN void f_7100c00b98(Ctx *c);
void h_gauss_quad(Ctx *c) {      /* two callers, 1000's two passes, with the same rectangle: corrected in a copy */
    float t[4]; memcpy(t, (void *)(uintptr_t)c->x[2], 16); ui_capture_uv(t); c->x[2] = (uint64_t)(uintptr_t)t;
    f_7100c00b98(c);
}
/* HUD elements placed at a point of the 3D view: 0x7100626004 gives it in the camera's viewport (0 to 720 * ratio), and they
 * take that as the UI's position (0x7100c1656c), a reticle, an icon, a small gauge (hud0340, hud0360, hud0380) and the off-screen
 * arrow (hud0420): at 21:9 they stood 220 right of their targets. Same mapping as the aim, also for the stick-aim reticle,
 * whose cursor is in the viewport (h_screen_w). The ones that test the
 * viewport's right edge with the UI's width (0x7100bfcf70) get the viewport's width. Others place themselves at 0..1 of the
 * screen times the UI's size, kept on screen: they get the real size, and the left and top edge by ag_ui_mark (lifter). */
static float ui_view_w(void) { float a = aspect_want(); return a > 0.0f ? (float)(2 * (int32_t)(720.0f * a / 2.0f + 0.5f)) : 1280.0f; }
B3_FN void f_7100c1656c(Ctx *c);
void h_ui_pos(Ctx *c) {
    float p[3];
    switch (c->x[30]) {
    case 0x71009ae8c0ull: case 0x71009aedb0ull: case 0x71009b2380ull: case 0x71009b2440ull: case 0x71009b3ff4ull: case 0x71009b40c4ull: case 0x71009c961cull:
    case 0x71009b6fe8ull: case 0x71009b709cull:      /* the stick-aim reticle (HUD + 0x173e0, its cursor copied to +0x68 at 0x710098784c) */
        memcpy(p, (void *)(uintptr_t)c->x[1], 12); p[0] = p[0] * ui_k + ui_x0; p[1] = p[1] * ui_k + ui_y0; c->x[1] = (uint64_t)(uintptr_t)p;
    }
    f_7100c1656c(c);
}
B3_FN void f_7100bfcf70(Ctx *c);
void h_ui_w(Ctx *c) {
    f_7100bfcf70(c);
    uint64_t lr = c->x[30];
    if (lr == 0x71009a83a8ull || lr == 0x71009b05a0ull) c->v[0].f[0] = 1280.0f - 2.0f * ui_x0;
    else if (lr == 0x71009b274cull || lr == 0x71009b28a0ull || lr == 0x71009b48a4ull) c->v[0].f[0] = ui_view_w();
}
B3_FN void f_7100bfcf80(Ctx *c);
void h_ui_h(Ctx *c) {
    f_7100bfcf80(c);
    if (c->x[30] == 0x71009a83b0ull || c->x[30] == 0x71009b05a8ull) c->v[0].f[0] = 720.0f - 2.0f * ui_y0;
}
void ag_ui_mark(Ctx *c, int x, int y) { c->v[x].f[0] += ui_x0; c->v[y].f[0] += ui_y0; }
B3_FN void f_7100a6f5a0(Ctx *c);
void h_aim_pos(Ctx *c) {
    c->v[0].f[0] = c->v[0].f[0] * ui_k + ui_x0; c->v[1].f[0] = c->v[1].f[0] * ui_k + ui_y0;
    f_7100a6f5a0(c);
}
/* f_7100d01380(config x0): the graphics set-up (one caller, 0x710069d1ec). config + 0x90 is the size of the heap the
 * render targets and the window textures are placed in, 0x10400000 (260 MB; the game's last memory block, 0x10600000).
 * Wider than 16:9 it grows with the width (r2_imports.c adds as much to the memory the game is told it has): at 21:9
 * the 84th render target, 1600x896, did not fit. */
B3_FN void f_7100d01380(Ctx *c);
void h_gfx_setup(Ctx *c) {
    fps_mode_shadow_reset();
    float a = aspect_max();
    if (a > 16.0f / 9.0f) {
        uint64_t sz; memcpy(&sz, (void *)(uintptr_t)(c->x[0] + 0x90), 8);
        uint64_t extra = ((uint64_t)((double)sz * (a * 9.0 / 16.0 - 1.0)) + 0x1fffff) & ~0x1fffffull;      /* same as r2_imports.c */
        sz += extra;
        memcpy((void *)(uintptr_t)(c->x[0] + 0x90), &sz, 8);
        printf("aspect: the render-target heap is 0x%llx bytes (RECOMPS_ASPECT)\n", (unsigned long long)sz);
    }
    f_7100d01380(c);
}
/* f_7100cba90c(camera x0, fov s0, near s1, far s2, width w1, height w2): a camera's perspective (fov: vertical, radians);
 * its aspect (camera + 0x3d8, read by the projection 0x7100cb9920) is width / height. Its callers give fixed sizes:
 * 1280x720 (0x7100624e10, 0x7100c04b00), 256 high (0x7100646b64, not 16:9), the caller's own (0x710063fe50). A 16:9 size
 * (within 1 %) gets the screen's shape: wider, the same vertical view and more at the sides (Hor+); narrower, the same
 * horizontal view and more above and below (Vert+: the vertical angle grows). */
B3_FN void f_7100cba90c(Ctx *c);
float tanf(float); float atanf(float);
static float vert_plus(float fov, float a) { return 2.0f * atanf(tanf(fov * 0.5f) * (16.0f / 9.0f) / a); }
void h_camera_perspective(Ctx *c) {
    float a = aspect_want();
    int32_t w = (int32_t)c->x[1], h = (int32_t)c->x[2];
    float d = h > 0 ? (float)w / (float)h - 16.0f / 9.0f : 1.0f;
    if (a > 0.0f && d < 0.018f && d > -0.018f) {
        c->x[1] = (uint32_t)(int32_t)((float)h * a + 0.5f);
        if (a < 16.0f / 9.0f) c->v[0].f[0] = vert_plus(c->v[0].f[0], a);
    }
    f_7100cba90c(c);
}
/* f_7100cba384(camera x0, eye x1, target x2, up x3: 16-byte vectors, w4, w5): a camera's view. It also makes the projection
 * (0x7100cb9920, while +0x3f4 says the perspective changed) and, with w5, the frustum it culls with (0x7100cb8b30, of the angle
 * and the aspect). Most cameras get it every frame; the UI's camera of the fights' HUD once, at its set-up (0x7100c04b20): after
 * a live shape (cameras_reshape) its projection and frustum stayed the old shape's, the HUD's icons culled and out of place.
 * The last view of each camera is kept to make them again. */
static struct { uint64_t cam; uint8_t v[48]; uint32_t w4, w5; } g_camv[64];
static int g_ncamv;
B3_FN void f_7100cba384(Ctx *c);
void h_camera_view(Ctx *c) {
    int i;
    for (i = 0; i < g_ncamv && g_camv[i].cam != c->x[0]; i++) ;
    if (i < 64) {
        if (i == g_ncamv) g_ncamv++;
        g_camv[i].cam = c->x[0]; g_camv[i].w4 = (uint32_t)c->x[4]; g_camv[i].w5 = (uint32_t)c->x[5];
        for (int k = 0; k < 3; k++) memcpy(g_camv[i].v + 16 * k, (void *)(uintptr_t)c->x[1 + k], 16);
    }
    f_7100cba384(c);
}
/* A live shape (aspect_max above): the cameras h_camera_perspective gave the old shape get the new one. The pool *0x71024ac350
 * (records of 0x410 from +0, the count at +0x10) is the one the game itself walks on a docked / handheld change (0x7100cbb6a0),
 * where it moves only the cameras that follow the window (+0x3ec set; in use: +0x3f8): aspect +0x3d8, vertical angle +0x3dc,
 * size +0x3c8 / +0x3cc, +0x3f4 = changed. The UI's camera of the fights' HUD is one of the others. */
static void cameras_reshape(Ctx *c, float from, float to) {
    const float w169 = 16.0f / 9.0f;
    float f = from > 0.0f ? from : w169, t = to > 0.0f ? to : w169;
    uint64_t pool, base; int32_t n;
    memcpy(&pool, (void *)(uintptr_t)0x71024ac350ull, 8);
    if (!pool) return;
    memcpy(&base, (void *)(uintptr_t)pool, 8); memcpy(&n, (void *)(uintptr_t)(pool + 0x10), 4);
    for (int32_t i = 0; base && i < n && i < 4096; i++) {
        uint64_t r = base + (uint64_t)i * 0x410;
        int32_t used, own, h, one = 1; float ca, fov;
        memcpy(&used, (void *)(uintptr_t)(r + 0x3f8), 4); memcpy(&own, (void *)(uintptr_t)(r + 0x3ec), 4); memcpy(&ca, (void *)(uintptr_t)(r + 0x3d8), 4);
        if (!used || own || !(ca > f * 0.999f && ca < f * 1.001f)) continue;
        memcpy(&fov, (void *)(uintptr_t)(r + 0x3dc), 4); memcpy(&h, (void *)(uintptr_t)(r + 0x3cc), 4);
        if (f < w169) fov = 2.0f * atanf(tanf(fov * 0.5f) * f / w169);      /* the game's angle again (vert_plus undone) */
        if (t < w169) fov = vert_plus(fov, t);
        int32_t w = (int32_t)((float)h * t + 0.5f);
        memcpy((void *)(uintptr_t)(r + 0x3d8), &t, 4); memcpy((void *)(uintptr_t)(r + 0x3dc), &fov, 4); memcpy((void *)(uintptr_t)(r + 0x3c8), &w, 4); memcpy((void *)(uintptr_t)(r + 0x3f4), &one, 4);
        for (int k = 0; k < g_ncamv; k++) {      /* its view again: the projection and the frustum of the new shape (h_camera_view) */
            uint64_t rec; memcpy(&rec, (void *)(uintptr_t)g_camv[k].cam, 8);
            if (rec != r) continue;
            uint64_t sx[32]; V128 sv[8];
            memcpy(sx, c->x, sizeof sx); memcpy(sv, c->v, sizeof sv);
            c->x[31] = (c->x[31] - 0x40) & ~0xfull;      /* the vectors on the guest's stack, below what the callee saves */
            memcpy((void *)(uintptr_t)c->x[31], g_camv[k].v, 48);
            c->x[0] = g_camv[k].cam; c->x[1] = c->x[31]; c->x[2] = c->x[31] + 16; c->x[3] = c->x[31] + 32; c->x[4] = g_camv[k].w4; c->x[5] = g_camv[k].w5;
            f_7100cba384(c);
            memcpy(c->x, sx, sizeof sx); memcpy(c->v, sv, sizeof sv);
        }
    }
}
/* f_7100cba97c(camera x0, fov s0): the vertical angle alone (3 callers: the scenes' cameras move it every frame). On a camera
 * whose aspect is the screen's (set above), narrower than 16:9, it grows as above. */
B3_FN void f_7100cba97c(Ctx *c);
void h_camera_fov(Ctx *c) {
    float a = aspect_want(), ca;
    uint64_t cam; memcpy(&cam, (void *)(uintptr_t)c->x[0], 8); memcpy(&ca, (void *)(uintptr_t)(cam + 0x3d8), 4);
    if (a > 0.0f && a < 16.0f / 9.0f && ca == ca && ca - a < 0.001f && a - ca < 0.001f) c->v[0].f[0] = vert_plus(c->v[0].f[0], a);
    f_7100cba97c(c);
}
/* [witchtime] issue 118: FSR's jitter. f_7100cb9440(record x0) uploads one camera's 0x330-byte constant buffer (c3: view +0x00,
 * projection +0x40, view-projection +0x80, inverse view +0xc0, column major, uploaded as rows) while +0x3f0 says it changed; with
 * +0x400 set it also writes the last upload's copies and then refreshes them from those fields (+0x170 ..). Its one caller,
 * 0x7100cbb4d4, walks the pool *(0x71024ac350) (records of 0x410) every frame. The scene's passes bind the record
 * *(*(0x710249d0d8) + 0x16d0) (0x71006888dc). While the runtime runs FSR it sets game_fsr_w / _h to the scene image's size
 * (nvn_vk_fsr.c); that record is then uploaded every frame with its projection and view-projection shifted by a Halton(2,3)
 * step of up to half a pixel (FSR's sequence: 8 steps at 1:1), and both, with the copies made from them (+0x1b0), are put back
 * after: the CPU (culling, the aim, the next frame's previous matrix at +0x2e0) never sees the jitter. Shadows (c8), the
 * full-screen filters (c4) and the HUD (its own cameras) do not read this buffer. */
B3_FN void f_7100cb9440(Ctx *c);
static float halton(int i, int b) { float f = 1.0f, r = 0.0f; for (; i > 0; i /= b) { f /= (float)b; r += f * (float)(i % b); } return r; }
void h_cam_upload(Ctx *c) {
    int w = game_fsr_w, h = game_fsr_h;
    uint64_t rec = c->x[0], pool = 0, recs = 0, mgr = 0;
    uint32_t idx = 0, one = 1, ext;
    if (w > 0 && h > 0) { memcpy(&pool, (void *)(uintptr_t)0x71024ac350ull, 8); memcpy(&mgr, (void *)(uintptr_t)0x710249d0d8ull, 8); }
    if (pool && mgr) { memcpy(&recs, (void *)(uintptr_t)pool, 8); memcpy(&idx, (void *)(uintptr_t)(mgr + 0x16d0), 4); }
    static uint64_t jrec;                                   /* the record last jittered: uploaded once more without jitter when FSR stops or the scene takes another */
    if (!recs || rec != recs + (uint64_t)idx * 0x410) {
        if (rec == jrec) { memcpy((void *)(uintptr_t)(rec + 0x3f0), &one, 4); jrec = 0; }
        f_7100cb9440(c); return;
    }
    jrec = rec;
    static uint32_t n;
    int k = (int)(n++ % (uint32_t)(game_fsr_phases > 0 ? game_fsr_phases : 8)) + 1;      /* ffxFsr3UpscalerGetJitterOffset's index */
    float jx = 2.0f * (halton(k, 2) - 0.5f) / (float)w, jy = -2.0f * (halton(k, 3) - 0.5f) / (float)h;      /* NDC, y up: AMD's projection offset */
    float m[32], j[32];
    memcpy(m, (void *)(uintptr_t)(rec + 0x40), sizeof m); memcpy(j, m, sizeof j);
    for (int a = 0; a < 32; a += 4) { j[a] += jx * j[a + 3]; j[a + 1] += jy * j[a + 3]; }      /* each column: row 0 += jx * row 3, row 1 += jy * row 3 */
    memcpy(&ext, (void *)(uintptr_t)(rec + 0x400), 4);
    memcpy((void *)(uintptr_t)(rec + 0x40), j, sizeof j);
    memcpy((void *)(uintptr_t)(rec + 0x3f0), &one, 4);      /* uploaded every frame: the jitter moves even when the camera does not */
    f_7100cb9440(c);
    memcpy((void *)(uintptr_t)(rec + 0x40), m, sizeof m);
    if (ext) memcpy((void *)(uintptr_t)(rec + 0x1b0), m, sizeof m);
}
/* [witchtime] motion vectors: which slot held an object's bone palette last frame. f_7100d17d44(object x0, buffer table x1,
 * mesh part x2 = {u16 *bones, int count}) writes the part's palette (3 x 4 floats a bone, x [object + 0x40] instances) into
 * constant buffer 14's slot: buffer = *(x1 + [object + 0x88] * 0x18), slot = buffer[+0x30] + buffer[+0x38] * index, the index
 * at +0x68 (+0x6c when [+0x18] is not 0) going 0, 1, 2 with each write; returns 1 when it wrote. The table's entry is one of
 * two buffers in turn, each with its own index, so a part's palette goes through six slots and nothing in the buffers says
 * which one was last frame's. While FSR runs (game_fsr_w) each write is noted here by object and part, and the pair (this
 * slot, the slot of the write before) goes to the runtime (nvn_vk_fsr.c fsr_mv_last). An older write needs no check here: the
 * runtime has only the bytes of the slots drawn in the last frame, and a part's slots are its own. Three job threads call it
 * at once: one lock.
 * shortcut: both tables are direct mapped, so two parts of one hash lose a pair (the camera's motion is used); 65,536
 * entries for the few hundred parts of a frame. */
B3_FN void f_7100d17d44(Ctx *c);
static uint32_t mv_hash(uint64_t a, uint64_t b) { uint64_t h = (a ^ (b << 1) ^ (b >> 7)) * 0x9e3779b97f4a7c15ull; return (uint32_t)(h >> 48); }
void h_palette_upload(Ctx *c) {
    uint64_t obj = c->x[0], tab = c->x[1], part = c->x[2], buf = 0, base = 0, stride = 0;
    int32_t ent = 0; uint32_t alt = 0, idx = 0;
    if (game_fsr_w > 0) { memcpy(&ent, (void *)(uintptr_t)(obj + 0x88), 4); memcpy(&buf, (void *)(uintptr_t)(tab + (uint64_t)((int64_t)ent * 0x18)), 8); }
    if (buf) { memcpy(&alt, (void *)(uintptr_t)(buf + 0x18), 4); memcpy(&idx, (void *)(uintptr_t)(buf + (alt ? 0x6c : 0x68)), 4); memcpy(&base, (void *)(uintptr_t)(buf + 0x30), 8); memcpy(&stride, (void *)(uintptr_t)(buf + 0x38), 8); }
    f_7100d17d44(c);
    if (!buf || (uint32_t)c->x[0] != 1 || !base) return;
    static struct { uint64_t obj, part, dst; } last[1 << 16];
    static char lock;
    uint64_t dst = base + stride * (uint64_t)(int64_t)(int32_t)idx, prev = 0;
    while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {}
    {   __typeof__(last[0]) *l = &last[mv_hash(obj, part)];
        if (l->obj == obj && l->part == part) prev = l->dst;
        l->obj = obj; l->part = part; l->dst = dst;
        GameMvPair *p = &game_mv_pairs[mv_hash(dst, 0)];
        p->dst = 0; p->prev = prev; p->dst = dst;      /* (the runtime reads dst, prev, dst) */
    }
    __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
}
/* f_7100c0ef04(layout x0, state out x1, element w2, time s0): one element of a UI layout (a .uid of ui/*.dat: elements of 0x1b4
 * bytes from layout + [layout + 0xc]) at this frame: its base position (+0, +4), turn, scale and colours into out + 0x10 ..,
 * then its animation tracks; one caller, 0x7100c12340, every frame. The layouts are in a 1280x720 space around the
 * centre. Wider than 16:9 the cameras and the flat projection keep that space in the middle (h_camera_perspective,
 * h_ui_ortho). What is 1280 across (not turned, in the middle: dims, strips, the cutscene bars) gets the screen's width
 * here, some named below. Of the HUD: a root (element 0) of a layout of the HUD's files (a .uid named hud*: ui_hud.dat, ui_hud_bayo1.dat) placed 200 or more from the centre in
 * the file (health -492, 269; the gauges -572, -316; the score 260, 297 ...) moves out by half the extra width, to the
 * screen's edge as at 16:9; narrower, a root in a corner (200 or more from the centre both ways) moves to the screen's top or
 * bottom. Centred layouts (prompts, subtitles, the boss's bar) stay. hud_area = 16:9 (graphics.ini;
 * RECOMPS_HUD_CENTRE=1; "Centered" in the PC menu and the Options screen, at once: game_hud_centre) keeps them in the middle. */
B3_FN void f_7100c0ef04(Ctx *c);
/* The name of the layout at lay, an entry of a DAT archive in memory, or "". The archive ("DAT\0", file count, offset table at
 * +8, name table at +0x10: u32 name size, then the names) starts before it, 4-aligned, within 16 MB (the UI archives are
 * a few MB); its offset table holds lay - archive. Looked up once per layout loaded (a table of 1024). */
static const char *ui_name(uint64_t lay) {
    static struct { uint64_t lay, sig; const char *name; } t[1024];
    uint32_t h = (uint32_t)((lay >> 2) * 0x9E3779B1u) >> 22, q[3];
    memcpy(q, (void *)(uintptr_t)lay, 4); memcpy(q + 1, (void *)(uintptr_t)(lay + 4), 4); memcpy(q + 2, (void *)(uintptr_t)(lay + 0x10), 4);
    uint64_t sig = q[0] | (uint64_t)q[1] << 16 ^ (uint64_t)q[2] << 32;      /* another layout loaded at this address has other counts and sizes */
    for (uint32_t i = 0; i < 8; i++) if (t[(h + i) & 1023].lay == lay && t[(h + i) & 1023].sig == sig) return t[(h + i) & 1023].name;
    const char *name = "";
    for (uint64_t p = lay & ~3ull; p + (16u << 20) > lay && p >= 0x1000; p -= 4) {
        uint32_t w; memcpy(&w, (void *)(uintptr_t)p, 4);
        if (w != 0x00544144u) continue;      /* "DAT\0" */
        uint32_t n, po, no, nl; memcpy(&n, (void *)(uintptr_t)(p + 4), 4); memcpy(&po, (void *)(uintptr_t)(p + 8), 4); memcpy(&no, (void *)(uintptr_t)(p + 0x10), 4);
        if (n == 0 || n > 4096 || po > (16u << 20) || no > (16u << 20)) continue;
        memcpy(&nl, (void *)(uintptr_t)(p + no), 4);
        if (nl == 0 || nl > 256) continue;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t o; memcpy(&o, (void *)(uintptr_t)(p + po + 4 * i), 4);
            if (p + o == lay) { name = (const char *)(uintptr_t)(p + no + 4 + (uint64_t)i * nl); goto found; }
        }
    }
found:;
    uint32_t e = h;      /* the first free or stale slot of the 8, else the first: a bounded probe, so a full table costs a scan of one layout, not of every one every frame */
    for (uint32_t i = 0; i < 8; i++) if (!t[(h + i) & 1023].lay || t[(h + i) & 1023].lay == lay) { e = (h + i) & 1023; break; }
    t[e].lay = lay; t[e].sig = sig; t[e].name = name;
    return name;
}
__declspec(dllexport) volatile int game_hud_centre = -1;      /* -1 = not read yet; 0 / 1; the PC menu and the Options row (pcmenu.c) change it while the game runs */
static float fabsf_(float x) { return x < 0.0f ? -x : x; }
/* The rule under a heading (Main Menu, Options, Brightness, Difficulty, Play History, the Shop ...): one picture (the diagonal
 * rules use it too) in a nine-grid (kind 2), anchored left, starting past the 1280's left edge. 0x7100c1b25c keeps its caps' size
 * at any scale, so scale lengthens only the straight middle: the tip in the left cap and the ornament in the right stay as drawn.
 * Half of them are wiped in by a clip (kind 6, always the element before them), whose rectangle cut them at the 1280's edge; they
 * inherit its position, not its scale. Answers 0 if el is not one, else the scale that takes the clip to the screen's left edge (1: no clip). */
static float ui_rule(uint64_t lay, uint32_t el) {
    uint32_t n, f, kind, d, part, anchor; int32_t par; float rot, px, w; uint64_t e, p;
    memcpy(&n, (void *)(uintptr_t)lay, 4); memcpy(&f, (void *)(uintptr_t)(lay + 0xc), 4);
    if (el >= n) return 0.0f;
    e = lay + f + el * 0x1b4ull;
    memcpy(&rot, (void *)(uintptr_t)(e + 0x14), 4); memcpy(&par, (void *)(uintptr_t)(e + 0x44), 4);
    memcpy(&kind, (void *)(uintptr_t)(e + 0x198), 4); memcpy(&d, (void *)(uintptr_t)(e + 0x1a4), 4);
    if (kind != 2 || !d || par < 0 || rot != 0.0f) return 0.0f;
    memcpy(&part, (void *)(uintptr_t)(lay + d + 0x24), 4); memcpy(&anchor, (void *)(uintptr_t)(lay + d + 0x10), 4);
    p = lay + f + (uint32_t)par * 0x1b4ull;
    memcpy(&px, (void *)(uintptr_t)p, 4); memcpy(&rot, (void *)(uintptr_t)(p + 0x14), 4);
    memcpy(&kind, (void *)(uintptr_t)(p + 0x198), 4); memcpy(&d, (void *)(uintptr_t)(p + 0x1a4), 4);
    if (part != 0x364a6e68u || anchor || px > -620.0f || rot != 0.0f) return 0.0f;
    if (kind != 6) return 1.0f;
    memcpy(&w, (void *)(uintptr_t)(lay + d + 0xc), 4);
    return (w - ui_x0) / w;
}
void h_ui_element(Ctx *c) {
    uint64_t lay = c->x[0], out = c->x[1]; uint32_t el = (uint32_t)c->x[2];
    f_7100c0ef04(c);
    float a = aspect_want(), want = game_aspect_want;
    static float shape_done = -1.0f;
    if (shape_done < 0.0f) shape_done = a;
    else if (shape_done != a) {      /* the shape changed (a foldable): what the game set up once for the old one */
        cameras_reshape(c, shape_done, a);
        shape_done = a;
        if (ui_ortho_for >= 0.0f) {      /* the UI's flat projection, as the set-up made it (slot 0, 1280 x 720, far 65535) */
            uint64_t sx[31]; V128 sv[8];
            memcpy(sx, c->x, sizeof sx); memcpy(sv, c->v, sizeof sv);
            c->x[0] = 0; c->v[0].f[0] = 0.0f; c->v[1].f[0] = 1280.0f; c->v[2].f[0] = 0.0f; c->v[3].f[0] = 720.0f; c->v[4].f[0] = 0.0f; c->v[5].f[0] = 65535.0f;
            h_ui_ortho(c);
            memcpy(c->x, sx, sizeof sx); memcpy(c->v, sv, sizeof sv);
        }
    }
    if (want > 0.0f && want != a) {      /* a new shape asked for (game_aspect above): the game's docked / handheld change, its mode unchanged */
        uint8_t latch; memcpy(&latch, (void *)(uintptr_t)0x7104f1b9f0ull, 1);
        if (!latch) { int32_t n = 3; memcpy((void *)(uintptr_t)0x710224b6e0ull, &n, 4); latch = 1; memcpy((void *)(uintptr_t)0x7104f1b9f0ull, &latch, 1); }
    }
    if (game_hud_centre < 0) { const char *e = getenv("RECOMPS_HUD_CENTRE"); game_hud_centre = e && atoi(e); }
    if (a <= 0.0f || !(uint32_t)c->x[0]) return;      /* x0 = 0: no such element */
    uint32_t f, kind, ty, d, mode = 0; float ex[2], sc[2], rot, sz[2] = {0, 0}, v[2];
    memcpy(&f, (void *)(uintptr_t)(lay + 0xc), 4);
    uint64_t e = lay + f + el * 0x1b4;
    memcpy(ex, (void *)(uintptr_t)e, 8); memcpy(&rot, (void *)(uintptr_t)(e + 0x14), 4); memcpy(sc, (void *)(uintptr_t)(e + 0x18), 8);
    memcpy(&kind, (void *)(uintptr_t)(e + 0x198), 4); memcpy(&ty, (void *)(uintptr_t)(e + 0x19c), 4); memcpy(&d, (void *)(uintptr_t)(e + 0x1a4), 4);
    if ((kind == 1 || kind == 2) && d) { memcpy(sz, (void *)(uintptr_t)(lay + d), 8); memcpy(&mode, (void *)(uintptr_t)(lay + d + 0x18), 4); }      /* a picture's or a framed panel's size; mode 1: the size of the screen (UI_SIZE_SITES) */
    memcpy(v, (void *)(uintptr_t)(out + 0x50), 8);
    float wd = sz[0] * sc[0], ht = sz[1] * sc[1];
    if ((ty == 0 || ty == 2001 || ty == 1021 || ty == 1000) && mode != 1 && (wd >= 1270.0f || (wd >= 1260.0f && ht < 100.0f)) && sz[1] >= 1.0f && sz[0] != sz[1] && rot == 0.0f && ex[0] >= -30.0f && ex[0] <= 30.0f) {      /* 1280 across: dims, pictures, strips, the cutscene bars; none has children */
        if (el != 4 || strncmp(ui_name(lay), "event0015", 9)) {      /* its neighbours are 1280 away: below */
            int full = ht >= 700.0f, shot = ty == 1021 || ty == 1000;      /* a whole screen keeps its shape and loses a little at the edges; the screen's capture is the screen's shape already */
            float k = a > 16.0f / 9.0f ? a * 9.0f / 16.0f : 16.0f / (a * 9.0f);
            if (a > 16.0f / 9.0f ? 1 : full && !shot) v[0] *= k;
            if (a > 16.0f / 9.0f ? full && !shot : full) v[1] *= k;
            memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
            if (a < 16.0f / 9.0f && !full && (ex[1] >= 300.0f || ex[1] <= -300.0f) && !strncmp(ui_name(lay), "huda02a", 7)) {      /* the ride's cutscene bars at the 720's top and bottom: to a taller screen's, as event0020's shutter below */
                float y; memcpy(&y, (void *)(uintptr_t)(out + 0x14), 4); y += ex[1] < 0.0f ? ui_y0 : -ui_y0; memcpy((void *)(uintptr_t)(out + 0x14), &y, 4);
            }
        }
    } else if (a > 16.0f / 9.0f && kind == 2 && ht >= 1240.0f && ex[0] >= -30.0f && ex[0] <= 30.0f && (fabsf_(rot - 1.5708f) < 0.02f || fabsf_(rot + 1.5708f) < 0.02f)) {      /* the same turned a quarter (the vignettes): their length is y; no children, no scale tracks */
        v[1] *= a * 9.0f / 16.0f; memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
    } else if (el >= 11 && el <= 22 && !strncmp(ui_name(lay), "hud0100", 7)) {      /* Game Over's paper */
        if (el <= 12) {      /* its speckles, 1600 x 1000, drift 200 from their place 39 right of the middle: as the rule, or their edge comes to the 1280's */
            float k = a > 16.0f / 9.0f ? a * 9.0f / 16.0f : 16.0f / (a * 9.0f);
            v[0] *= k; v[1] *= k; memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
        } else if (el >= 17) {      /* the right triangles that fill its corners and the bands along its top and bottom, anchored at their ends: their edges are the 1280 x 720's, so they go to the screen's corners, the bands as much longer */
            float pos[2]; memcpy(pos, (void *)(uintptr_t)(out + 0x10), 8);
            pos[0] += pos[0] < 0.0f ? ui_x0 : -ui_x0; pos[1] += pos[1] < 0.0f ? ui_y0 : -ui_y0;
            memcpy((void *)(uintptr_t)(out + 0x10), pos, 8);
            if (el >= 21) { v[1] -= 2.0f * ui_x0 / sz[1]; memcpy((void *)(uintptr_t)(out + 0x50), v, 8); }
        }
    } else if (el >= 20 && el <= 23) {
        if (!strncmp(ui_name(lay), "menu006a", 8)) {      /* Play History's vignette: strips down the sides at the 1280's edges, or along the top and bottom at the 720's */
            float pos[2]; memcpy(pos, (void *)(uintptr_t)(out + 0x10), 8);
            if (a > 16.0f / 9.0f) { if (el >= 22) pos[0] += el == 22 ? ui_x0 : -ui_x0; }
            else if (el < 22) pos[1] += el == 20 ? ui_y0 : -ui_y0;
            else { v[1] *= 16.0f / (a * 9.0f); memcpy((void *)(uintptr_t)(out + 0x50), v, 8); }
            memcpy((void *)(uintptr_t)(out + 0x10), pos, 8);
        }
    } else if ((el == 2 || el == 3) && a > 16.0f / 9.0f && !strncmp(ui_name(lay), "hud04", 5) && (!strncmp(ui_name(lay) + 5, "30", 2) || !strncmp(ui_name(lay) + 5, "50", 2))) {      /* the lines at the ends of the bands of hud0430 and hud0450, anchored at those ends */
        float k = a * 9.0f / 16.0f, x; v[0] *= k; memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
        memcpy(&x, (void *)(uintptr_t)(out + 0x10), 4); x *= k; memcpy((void *)(uintptr_t)(out + 0x10), &x, 4);
    } else if ((el == 7 || el == 8) && ui_y0 != 0.0f && !strncmp(ui_name(lay), "event0020", 9)) {      /* its shutter, from the top and bottom of a taller screen */
        float y; memcpy(&y, (void *)(uintptr_t)(out + 0x14), 4); y += el == 7 ? ui_y0 : -ui_y0; memcpy((void *)(uintptr_t)(out + 0x14), &y, 4);
    } else if (el == 1 || el == 2) {
        const char *nm = ui_name(lay);
        if (!strncmp(nm, "menu000b", 8)) {      /* the banner of the chapter select, the Shop's panels: a picture with a diagonal edge. Scaled around a point of that edge (149 right of its centre) the diagonal stays. Shop, Items is the panel nearest the middle: its far edge is 1317 of the UI, and moved 151 at a scale of 1.368, so 410 from there */
            float k = (380.0f - ui_x0) / 410.0f, ky = (360.0f - ui_y0) / 360.0f, x;
            if (ky > k) k = ky;
            if (k > 1.0f) {
                v[0] *= k; v[1] *= k; memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
                memcpy(&x, (void *)(uintptr_t)(out + 0x10), 4); x += 149.0f * (1.0f - k); memcpy((void *)(uintptr_t)(out + 0x10), &x, 4);
            }
        } else if (el == 1 && !strncmp(nm, "event0015", 9)) {      /* the credits' ring of 5 pictures, 1280 apart: the whole ring evenly */
            float k = a > 16.0f / 9.0f ? a * 9.0f / 16.0f : 16.0f / (a * 9.0f);
            v[0] *= k; v[1] *= k; memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
        }
    } else if (kind == 1 && ty == 2001 && sz[0] == 600.0f && sz[1] == 720.0f && !strncmp(ui_name(lay), "hud0200", 7)) {
        /* Verse Results' white painted backdrop (el 26, 27; 27, 28 in en-GB): right-anchored at x = 640 with a diagonal left
         * edge ~350 left of that anchor at y = 0. With hud_area = screen on ultrawide, el 0 moves the whole layout to the
         * right edge below. Centered on ultrawide or on a taller screen, scale uniformly around that diagonal point so the
         * slope stays and the right / top / bottom edges reach the screen's. */
        float ex_w = game_hud_centre && a > 16.0f / 9.0f ? (720.0f * a - 1280.0f) * 0.5f : 0.0f;
        float ex_h = a < 16.0f / 9.0f ? (1280.0f / a - 720.0f) * 0.5f : 0.0f;
        float k = (350.0f + ex_w) / 350.0f, ky = (360.0f + ex_h) / 360.0f;
        if (ky > k) k = ky;
        if (k > 1.0f) {
            float x;
            v[0] *= k; v[1] *= k; memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
            memcpy(&x, (void *)(uintptr_t)(out + 0x10), 4); x += 350.0f * (k - 1.0f); memcpy((void *)(uintptr_t)(out + 0x10), &x, 4);
        }
    } else if ((el == 3 || el == 4 || el == 5 || el == 37) && (ex[0] == 640.0f || ex[0] == -640.0f) && !strncmp(ui_name(lay), "huda07a", 7)) {
        /* Jeanne side-mission Verse Results: el 2 is a 1280x720 dim (widened above); el 3, 4 are its right-anchored 500x720
         * backdrop at x = 640; el 5 (id 97) holds the rows at x = 640; el 37 (child of el 5, x = -640) sits centred at x = 0. */
        float x; memcpy(&x, (void *)(uintptr_t)(out + 0x10), 4);
        if (a > 16.0f / 9.0f) {
            float extra = (720.0f * a - 1280.0f) * 0.5f;
            if (!game_hud_centre) {
                x += el == 37 ? -extra : extra;
                memcpy((void *)(uintptr_t)(out + 0x10), &x, 4);
            } else if (el == 3 || el == 4) {
                x += extra; v[0] *= (500.0f + extra) / 500.0f;
                memcpy((void *)(uintptr_t)(out + 0x10), &x, 4); memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
            }
        } else if (a < 16.0f / 9.0f && (el == 3 || el == 4)) {
            v[1] *= 16.0f / (a * 9.0f); memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
        }
    }
    if (a < 16.0f / 9.0f) {      /* narrower (a foldable's inner screen): the HUD's corners, a hud* root 200 or more from the centre both ways, go to the screen's top and bottom as wider they go to its sides */
        if (el != 0 || game_hud_centre || !(ex[0] >= 200.0f || ex[0] <= -200.0f) || !(ex[1] >= 200.0f || ex[1] <= -200.0f) || strncmp(ui_name(lay), "hud", 3)) return;
        float y; memcpy(&y, (void *)(uintptr_t)(out + 0x14), 4); y += ex[1] < 0.0f ? ui_y0 : -ui_y0; memcpy((void *)(uintptr_t)(out + 0x14), &y, 4);
        return;
    }
    if (!(a > 16.0f / 9.0f)) return;
    float rule = kind == 2 ? ui_rule(lay, el) : kind == 6 ? ui_rule(lay, el + 1) : 0.0f;
    if (kind == 2 ? rule > 0.0f : rule > 1.0f) {      /* the left end moves by ui_x0, the right end stays, and a wipe still starts at the screen's left */
        float rx; memcpy(&rx, (void *)(uintptr_t)(out + 0x10), 4);
        if (kind == 6) { rx += ui_x0; v[0] *= rule; }
        else { if (rule == 1.0f) rx += ui_x0; v[0] -= ui_x0 / sz[0]; }
        memcpy((void *)(uintptr_t)(out + 0x10), &rx, 4); memcpy((void *)(uintptr_t)(out + 0x50), v, 8);
    }
    if (el != 0 || game_hud_centre) return;
    float x0 = ex[0], x;
    if (!(x0 >= 200.0f || x0 <= -200.0f) && x0 != 0.0f) return;
    const char *nm = ui_name(lay);
    int vr = x0 == 0.0f && !strncmp(nm, "hud0200", 7);      /* Verse Results: el 0 is at (0, 0), all children sit on the right edge (640) */
    if (!vr && (!(x0 >= 200.0f || x0 <= -200.0f) || strncmp(nm, "hud", 3))) return;
    memcpy(&x, (void *)(uintptr_t)(out + 0x10), 4);
    float extra = (720.0f * a - 1280.0f) * 0.5f;
    x += (vr || x0 > 0.0f) ? extra : -extra;
    memcpy((void *)(uintptr_t)(out + 0x10), &x, 4);
}

/* [witchtime] The Options screen's fifth tab, "PC Settings" (docs/RE_NOTES.md section 8, "The fifth tab"). The game has four
 * categories in about 30 places, so it keeps four: the fifth tab is category 3 (Screen Display) with another row list.
 * - the strip's layout (option0011.uid) gets an eighth element, a fifth anchor like the other four, and the five 160 apart
 * - each strip gets a fifth tab object in the page of runtime/options_row.c, which also has the strip's methods call it
 * - the tab select, which every change of category calls just after storing it, counts five positions and stores 3 for 3 and 4
 * - the list build takes the row list of the position */
#define OPTX        0x7105a00000ull                       /* runtime/options_row.c OPTX_BASE */
#define OPT_SLOT(i) (OPTX + 0x900 + 0xc0ull * (i))        /* four of them: +0 the strip, +0x10 its fifth tab (0xb0 bytes) */
#define OPT_LIST(k) (OPTX + 0xc00 + 0x80ull * (k))        /* u32 count and row numbers: 0 Screen Display with the PC rows (four tabs), 1 the game's Screen Display, 2 PC Settings */
#define OPT_PC_LABEL 0x1a9a646fu                          /* crc32("menu_option_list_pc_settings") & 0x7fffffff */
__declspec(dllexport) volatile int game_opt_five;         /* 0 four tabs; 1 five wanted (options_row.c: its rows have their text); 2 and the layout has the fifth anchor */
static struct { int at; uint32_t cursor[2]; } opt_state[4];      /* by slot: the position 0 .. 4, and the cursors of Screen Display and PC Settings */
B3_FN void f_7100c0f6d0(Ctx *c);      /* (w0 a layout group, w1 a number) -> the .uid file; one caller, the layout's set-up 0x7100c10c14 */
B3_FN void f_7100aa4c64(Ctx *c);      /* the tab strip's constructor */
B3_FN void f_7100aa4de4(Ctx *c);      /* and destructor */
B3_FN void f_7100aa5718(Ctx *c);      /* (x0 strip, w1 tab, w2 at once) select */
B3_FN void f_7100aa6148(Ctx *c);      /* (x0 tab, w1 message) the tab's label */
B3_FN void f_7100a32390(Ctx *c);      /* (x0 screen) the list build */
B3_FN void f_7100b27ea4(Ctx *c);      /* a widget's constructor */
B3_FN void f_7100b2866c(Ctx *c);      /* and destructor */
B3_FN void f_7100c1525c(Ctx *c);      /* (x0 a widget's layout, w1 animation, w2 6 = at its end, s0 -1.0) play */
static int opt_slot(uint64_t strip) {
    for (int i = 0; game_opt_five && i < 4; i++) if (rd64(OPT_SLOT(i)) == strip) return i;
    return -1;
}
/* The file read is not changed: the copy has the elements (0x1b4 bytes each, x at +0, the number at +0x48) and the table of
 * numbers again at its end, where the header now points. Only the known file is taken. */
void h_ui_file(Ctx *c) {
    static _Alignas(16) uint8_t five[0x121c + 8 * 0x1b4 + 8 * 8];
    static const uint32_t head[6] = {7, 7, 5, 0x30, 0x10a4, 0x10dc};
    static const float x[8] = {0, -415, 455, -300, -140, 20, 180, 340};      /* the L and R pictures, the five tabs (the game: -380, 380, -250, -80, 80, 250) */
    uint32_t number = (uint32_t)c->x[1];
    f_7100c0f6d0(c);
    const uint8_t *file = (const uint8_t *)(uintptr_t)c->x[0];
    if (!game_opt_five || number != 0x11 || !file || memcmp(file, head, sizeof head)) return;
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 0x121c; i++) h = (h ^ file[i]) * 0x100000001b3ull;
    if (h != 0x4d453533ae09e664ull) {
        static int told;
        if (!told++) printf("options tabs: option0011.uid is not the file known: four tabs, the PC rows stay on Screen Display\n");
        return;
    }
    if (game_opt_five == 1) {
        uint8_t *el = five + 0x121c;
        uint32_t *map = (uint32_t *)(el + 8 * 0x1b4);
        memcpy(five, file, 0x121c);
        memcpy(el, file + 0x30, 7 * 0x1b4);
        memcpy(el + 7 * 0x1b4, file + 0x30 + 6 * 0x1b4, 0x1b4);
        *(uint32_t *)(el + 7 * 0x1b4 + 0x48) = 7;
        for (int i = 1; i < 8; i++) memcpy(el + i * 0x1b4, &x[i], 4);
        for (uint32_t i = 0; i < 7; i++) { map[2 * i] = i + 1; map[2 * i + 1] = i + 1; }      /* {number, element}, by number */
        map[14] = 0x63; map[15] = 0;
        ((uint32_t *)five)[0] = ((uint32_t *)five)[1] = 8;
        ((uint32_t *)five)[3] = 0x121c;
        ((uint32_t *)five)[4] = 0x121c + 8 * 0x1b4;
        game_opt_five = 2;
    }
    c->x[0] = (uint64_t)(uintptr_t)five;
}
void h_tabs_ctor(Ctx *c) {
    uint64_t strip = c->x[0];
    f_7100aa4c64(c);
    for (int i = 0; game_opt_five && i < 4; i++) if (!rd64(OPT_SLOT(i))) {
        uint64_t tab = OPT_SLOT(i) + 0x10;
        c->x[0] = tab; f_7100b27ea4(c);
        memcpy((void *)(uintptr_t)(tab + 0x38), (void *)(uintptr_t)(strip + 0xa0 + 0x38), 0xb0 - 0x38);      /* as the constructor leaves the four: method tables and constants */
        wr64(tab, rd64(strip + 0xa0));
        wr64(OPT_SLOT(i), strip);
        memset(&opt_state[i], 0, sizeof opt_state[i]);
        break;
    }
    c->x[0] = strip;
}
static void opt_unlink(uint64_t node) {      /* {next, previous, list}, as the destructor does for each tab */
    uint64_t list = rd64(node + 0x10);
    if (!list) return;
    wr64(rd64(node) + 0x10, rd64(node + 8));
    wr64(rd64(node + 8) + 8, rd64(node));
    wr64(node, 0); wr64(node + 8, 0); wr64(node + 0x10, 0);
    wr32(list + 0x18, rd32(list + 0x18) - 1);
}
void h_tabs_dtor(Ctx *c) {
    uint64_t strip = c->x[0];
    int s = opt_slot(strip);
    if (s >= 0) {
        uint64_t tab = OPT_SLOT(s) + 0x10;
        wr64(tab + 0x70, rd64(0x71024aa2d0ull) + 0x10); opt_unlink(tab + 0x80);
        wr64(tab + 0x48, rd64(0x71024aa2d8ull) + 0x10); opt_unlink(tab + 0x58);
        c->x[0] = tab; f_7100b2866c(c);
        wr64(OPT_SLOT(s), 0);
        c->x[0] = strip;
    }
    f_7100aa4de4(c);
}
void h_tabs_select(Ctx *c) {
    uint64_t strip = c->x[0], screen = strip - 0x1d0, cursor = screen + 0x40e0 + 4 * 3;
    int to = (int)(uint32_t)c->x[1], at_once = (uint32_t)c->x[2] != 0, s = game_opt_five == 2 ? opt_slot(strip) : -1;
    if (s < 0 || to < 0 || to > 3) { f_7100aa5718(c); return; }
    int was = opt_state[s].at, step = (to - (was == 4 ? 3 : was)) & 3;
    int at = at_once ? to : step == 1 ? (was + 1) % 5 : step == 3 ? (was + 4) % 5 : to;      /* the screen's entry, R, L */
    if (at_once) opt_state[s].cursor[0] = opt_state[s].cursor[1] = 0;      /* the screen opens at Controller with its cursors at the top (0x7100a2f938) */
    else if (was >= 3 && at != was) opt_state[s].cursor[was - 3] = rd32(cursor);
    if (!at_once && at >= 3 && at != was) wr32(cursor, opt_state[s].cursor[at - 3]);
    opt_state[s].at = at;
    wr32(screen + 0x40c8, at == 4 ? 3 : (uint32_t)at);
    c->x[1] = (uint32_t)at;                  /* 4: none of the four */
    f_7100aa5718(c);
    uint64_t tab = OPT_SLOT(s) + 0x10;
    c->x[0] = tab; c->x[1] = OPT_PC_LABEL; c->x[2] = 1; f_7100aa6148(c);
    if ((rd32(tab + 0xa0) & 1) != (uint32_t)(at == 4)) {      /* as the select does for each of the four */
        c->x[0] = tab + 8; c->x[1] = at == 4 ? 4 : 5; c->x[2] = at_once ? 6 : 0;
        c->v[0].d[0] = c->v[0].d[1] = 0; c->v[0].f[0] = -1.0f;
        f_7100c1525c(c);
        wr32(tab + 0xa0, rd32(tab + 0xa0) ^ 1);
    }
}
void h_options_list(Ctx *c) {
    if (game_opt_five == 2) {
        int s = opt_slot(c->x[0] + 0x1d0);
        const uint32_t *list = (const uint32_t *)(uintptr_t)OPT_LIST(s < 0 ? 0 : opt_state[s].at == 4 ? 2 : 1);
        memcpy((void *)(uintptr_t)OPTX, list + 1, 4 * list[0]);
        wr32(OPTX + 0xffc, list[0]);
    }
    f_7100a32390(c);
}
/* f_710009fe38(object x0) -> does it stand on something? In a few states a ray from 5 above to 0.5 below answers too. The ridden
 * Phantasmaraneae's jump (state 264, f_7100191818) asks from its first frame in the air (step 3) on: above about 70 fps it had
 * not risen 0.5 by then, landed at once and never got off the ground (#453; scene_step.h jump_may_land). The two calls of that
 * jump and of the jump off a wall (state 268, f_7100198298) only. */
B3_FN void f_710009fe38(Ctx *c);
void h_on_ground(Ctx *c) {
    static float air; static unsigned long long last;
    uint64_t lr = c->x[30];
    float step; memcpy(&step, (void *)(uintptr_t)(c->x[0] + 0x160d0), 4);      /* the object's own: slow motion counts */
    if ((lr == 0x7100191d00ull || lr == 0x7100192394ull || lr == 0x71001986b0ull || lr == 0x7100198f4cull) && !jump_may_land(&air, &last, g_upd, step)) { c->x[0] = 0; return; }
    f_710009fe38(c);
}
/* The jump off a wall (state 268) falls (267) when its ray finds no wall (w[r] = 0) and it is not rising. The climbable building
 * (f_71003b5794) switches its collision off a fixed time after the jump began: at 60 fps in the frame the spider leaves, above
 * it an update or two earlier, and the jump was dropped on the wall (#453). Step 3 is the flight: before it the wall counts. */
void wall_held(Ctx *c, int r) {
    if (!(uint32_t)c->x[r] && rd32(c->x[19] + 0x145c) < 3) c->x[r] = 1;
}

/* The material loop's guard (agbuild/edits.rs guard_material_param_groups) where main runs in place: 1 = leave the loop */
int guard_material(Ctx *c) { return !c->x[27] || c->x[24] >= ((uint64_t)rd32(c->x[19] + 104ULL) << 4); }
