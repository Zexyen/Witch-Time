/* What Affogato's runtime calls of this game (project.h GAME_IMPORTS, GAME_PAD_POLL, GAME_COMMANDS, GAME_PAD_LAYOUTS). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "game_options.h"
#include "gfx_options.h"
#include "nnpad.h"
#include "rebind.h"
#include "achievements.h"

/* ---- GAME_IMPORTS: called last before the game starts */
void options_row_install(void);                         /* options_row.c */
void presence_start(void);                              /* presence.c */
static void ret0(Ctx *c) { c->x[0] = 0; }
static void ret1(Ctx *c) { c->x[0] = 1; }
void register_b3_game(void) {
    static const ImportDef imports[] = {
        {"_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE", ret0},      /* the applet: "controllers are fine" */
        /* The game only asks this about Bayonetta 1 and 2, to put Scarborough Fair and Love Is Blue in the shop. A PC has
         * neither game's save, so say yes for both, otherwise nobody can get them (#495). */
        {"_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE", ret1},
    };
    register_imports(imports, sizeof imports / sizeof *imports);
    options_row_install();
    presence_start();
    achievements_start();
}

/* ---- GAME_COMMANDS: `<main.elf> --pkz-dump <folder | -> [filter...]`, the RomFS archives through the game's own Kraken decoder */
int pkz_dump(const char *out, char **filter, int nfilter);      /* pkz_dump.c */
int b3_command(int argc, char **argv) {
    if (argc > 3 && !strcmp(argv[2], "--pkz-dump")) return pkz_dump(argv[3], argv + 4, argc - 4);
    printf("%s: not a command of this program\n", argv[2]);
    return 2;
}

/* ---- GAME_PAD_POLL */
void menu_swap_tick(void);                              /* options_row.c */
__declspec(dllimport) extern volatile int game_hud_centre;      /* game_shim_eh.c h_ui_element */
void b3_pad_poll(void) {
    menu_swap_tick();
    game_hud_centre = gfx_options()->hud_centre;        /* the HUD area row, at once */
}

/* ---- each character's button layout (rebind.h), controllers.ini [general] bind_bayonetta and bind_viola: "game", or one Pro
 * button name per button, each once */
int options_control_type(int ch);                       /* options_row.c */
static const char *const k_pro[16] = {"A", "B", "X", "Y", "STICK_L", "STICK_R", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};
static const char *const k_bind[2] = {"bind_bayonetta", "bind_viola"};
static SRWLOCK g_bind_lock = SRWLOCK_INIT;              /* the pad poll reads, the panel writes */
static struct { int on; uint8_t r[16]; } g_bind[2];
static int g_bind_read;
static unsigned g_bind_gen;
static int bind_parse(const char *val, uint8_t *o) {
    uint8_t r[16];
    int n = 0;
    while (*val && *val != ';') {
        size_t l = strcspn(val, " \t,");
        if (l) {
            int b = 0;
            while (b < 16 && (strlen(k_pro[b]) != l || _strnicmp(val, k_pro[b], l))) b++;
            if (b == 16 || n == 16) return 0;
            r[n++] = (uint8_t)b;
            val += l;
        } else val++;
    }
    if (n != 16 || !rb_valid(r)) return 0;
    memcpy(o, r, 16);
    return 1;
}
static void bind_read(void) {                           /* g_bind_lock held: again after controllers.ini was read again */
    unsigned gen = nnpad_bindings_gen();
    if (g_bind_read && gen == g_bind_gen) return;
    g_bind_read = 1; g_bind_gen = gen;
    for (int ch = 0; ch < 2; ch++) {
        char v[160] = "";
        nnpad_game_key(k_bind[ch], v, sizeof v);
        g_bind[ch].on = bind_parse(v, g_bind[ch].r);
        if (!g_bind[ch].on && v[0] && _stricmp(v, "game")) printf("nn::pad: %s is not 16 Pro buttons, each once: the game's control type\n", k_bind[ch]);
    }
}
int nnpad_bind_get(int ch, unsigned char *out) {        /* 1 and the layout, or 0 = the game's control type */
    AcquireSRWLockExclusive(&g_bind_lock);
    bind_read();
    int on = g_bind[ch].on;
    if (on) memcpy(out, g_bind[ch].r, 16);
    ReleaseSRWLockExclusive(&g_bind_lock);
    return on;
}
static int bind_set(int ch, const uint8_t *r) {         /* NULL = the game's control type */
    char v[16 * 8] = "game";
    if (r) { v[0] = 0; for (int b = 0; b < 16; b++) { if (b) strcat(v, " "); strcat(v, k_pro[r[b]]); } }
    if (!nnpad_game_key_set(k_bind[ch], v)) return 0;
    AcquireSRWLockExclusive(&g_bind_lock);
    g_bind[ch].on = r != NULL;
    if (r) memcpy(g_bind[ch].r, r, 16);
    ReleaseSRWLockExclusive(&g_bind_lock);
    printf("pcmenu: %s = %s\n", k_bind[ch], v);
    return 1;
}
static void bind_now(int ch, uint8_t *r) { if (!nnpad_bind_get(ch, r)) rb_preset(ch, options_control_type(ch), r); }
/* the panel's Controller Buttons page */
int game_pad_button(int who, int slot) { uint8_t r[16]; bind_now(who, r); return r[slot]; }
int game_pad_bind(int who, int slot, int button) {      /* the button that had it takes the row's old one */
    uint8_t r[16];
    if (button < 0 || button > 15) return 0;            /* no action is ever left without a button */
    bind_now(who, r);
    for (int b = 0; b < 16; b++) if (r[b] == button) r[b] = r[slot];
    r[slot] = (uint8_t)button;
    return bind_set(who, r);
}
int game_pad_preset(int who) {                          /* 0 the game's setting, 1 .. 4 Type A .. D, -1 none of them */
    uint8_t r[16], p[16];
    if (!nnpad_bind_get(who, r)) return 0;
    for (int t = 0; t < 4; t++) { rb_preset(who, t, p); if (!memcmp(p, r, 16)) return t + 1; }
    return -1;
}
int game_pad_preset_set(int who, int k) {
    uint8_t r[16];
    if (k) rb_preset(who, k - 1, r);
    return bind_set(who, k ? r : NULL);
}

/* ---- the note that says where the PC settings are, when the game's pause menu opens (game_fs.h, a guest thread) */
void pcmenu_note_for(const char *t, int ms);            /* pcmenu.c */
int pcmenu_is_open(void);
void pcmenu_hint(void) {
#ifndef __ANDROID__                                     /* no F1 there; the Options tab leads to the panel */
    static int ms = -1, shown;
    static char when[16] = "first";                     /* graphics.ini pause_hint (issue #42) */
    if (ms < 0) {
        const char *e = getenv("AG_PCMENU_HINT");       /* seconds; 0 = never */
        ms = e ? atoi(e) * 1000 : 8000;
        gfx_ini_get("pause_hint", when, sizeof when);
        if (!_stricmp(when, "off")) ms = 0;
    }
    if (!ms || pcmenu_is_open() || (shown && _stricmp(when, "always"))) return;
    shown = 1;
    printf("pcmenu: the game's pause menu opened: the hint is shown for %d s\n", ms / 1000);
    pcmenu_note_for("PC SETTINGS   F1 \xC2\xB7 Start + Select", ms);
#endif
}
