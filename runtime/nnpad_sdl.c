/* nnpad_sdl.c: every pad the game can see, through SDL3 (public release 3.4.18, reference\upstream).
 * SDL is started with the gamepad / joystick / events subsystems only: no video, no window, nothing that touches this
 * process's window messages. Devices are enumerated with SDL_GetJoysticks on each poll (hot-plug by diffing the list);
 * SDL's own event queue is flushed unread. A device SDL has a mapping for is opened as a GAMEPAD (Xbox, PlayStation,
 * Switch Pro / Joy-Con, GameCube adapter, 8BitDo, generic mapped HID / DirectInput pads); one without a mapping is
 * opened as a plain JOYSTICK and gets a guessed default (buttons in order, hat 0 = d-pad, axes 0..3 = sticks) that
 * controllers.ini or `--pad-map` corrects.
 * What the file does and how it is written: see the comment block written to controllers.ini (default_ini below)
 * and plan\phases\C1_controllers.md. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <windows.h>
#include <SDL3/SDL.h>
#include "nnpad.h"
#include "rebind.h"
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
/* [witchtime] #389: HD Rumble through RenHDrum (renhdrum.dll / librenhdrum.so beside the game, shipped in the Windows and
 * Linux releases). Only player 1's pad is given to it: the bridge has one stream for all its pads. It takes the pads it
 * knows (DualSense, Switch Pro, Xbox, Steam Controller 2026); every other pad keeps the two-motor rumble below. */
#define WT_HD_RUMBLE 1
#include "third_party/renhdrum/renhdrum_recomp_bridge.h"
#define HD_ACTIVE(d) ((d)->hd && (d)->gp && rh_is_active((d)->gp))
#define HD_DETACH(d) do { if ((d)->hd && (d)->gp) rh_detach((d)->gp); (d)->hd = 0; } while (0)
#else
#define HD_ACTIVE(d) 0
#define HD_DETACH(d) ((void)0)
#endif

#define MAXDEV 16
#define MAXCFG 64
enum { SK_NONE = 0, SK_BTN, SK_AXP, SK_AXN, SK_HAT, SK_AXF };
typedef struct { unsigned char kind, raw; short idx; } Src;     /* raw: joystick numbering (button3, axis2, hat0up); else SDL gamepad names */
typedef struct {
    char guid[40], name[80];
    int layout;                 /* -1 unset, 0 positional, 1 labels, 2 auto */
    float dz, outer, trig, rstr;/* < 0 = unset */
    int rumble;                 /* -1 unset */
    int inv[4];
    Src axis[4]; char has_axis[4];
    Src map[16][4]; int nmap[16];       /* -1 = unset: the default for this device */
} DevCfg;
typedef struct {
    char path[MAX_PATH]; ULONGLONG mtime;
    DevCfg def; DevCfg dev[MAXCFG]; int ndev;
    char pguid[8][40]; int pnone[8];    /* [players]: a GUID reserves the slot for that device, none = nobody */
    char ignore[16][40]; int nignore;   /* [general] ignore = <GUID>: devices that are never used */
    int kb_player;                      /* -2 auto, -1 none, 0..7 */
    int kb_vk[KB_N];                    /* [Recomps#1] up to two keys per binding: vk | vk2 << 8 */
    int mouse_cam, mouse_inv, mouse_spin;/* [Recomps#1] [keyboard] mouse_camera (default on), mouse_invert_y; [witchtime] mouse_spin (default on, #194) */
    float mouse_sens;                   /* [Recomps#1] [keyboard] mouse_sensitivity (default 1.0) */
    int prompts;                        /* [Recomps#1] [general] button_prompts: 0 auto, 1 switch, 2 playstation, 3 xbox */
    int menu_swap;                      /* [witchtime] [general] swap_confirm */
    int hd;                             /* [witchtime] [general] hd_rumble (default on; needs renhdrum.dll, #389) */
    unsigned char bind[2][16];          /* [witchtime] [general] bind_bayonetta, bind_viola: the layout (rebind.h) */
    int bind_on[2];                     /* 0 = game: the game's own control type */
    int input;                          /* [Recomps#1] [general] input: 0 both, 1 keyboard (pads unused), 2 controller (keyboard and mouse unused) */
} Cfg;
typedef struct {
    int used, ignored;
    SDL_JoystickID id; SDL_Gamepad *gp; SDL_Joystick *js;
    int slot, wireless, dropped, nbtn, naxes, nhats, gtype, has_accel, has_gyro, virt;
    char guid[40], name[80];
    Uint16 rl, rh, rwant_l, rwant_h; int rpend; ULONGLONG rsent;
    int hd;                             /* [witchtime] #389: given to RenHDrum (rh_attach) */
    int armed;                          /* [witchtime] stick axes (bit i = LX LY RX RY) of an unmapped joystick seen near the centre */
    uint64_t handover_btn;              /* button state snapshot while player 1 has no pad (rising-edge handover) */
} Dev;

static const char *const g_pro[16] = {"A", "B", "X", "Y", "STICK_L", "STICK_R", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};
static const char *const g_gpbtn[] = {"south", "east", "west", "north", "back", "guide", "start", "leftstick", "rightstick", "leftshoulder", "rightshoulder",
    "dpup", "dpdown", "dpleft", "dpright", "misc1", "rightpaddle1", "leftpaddle1", "rightpaddle2", "leftpaddle2", "touchpad", "misc2", "misc3", "misc4", "misc5", "misc6"};
static const char *const g_gpax[6] = {"leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger"};
static const char *const g_stk[4] = {"LX", "LY", "RX", "RY"};
static const char *const g_kbn[KB_N] = {"A", "B", "X", "Y", "STICK_L", "STICK_R", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN",
    "LSTICK_LEFT", "LSTICK_UP", "LSTICK_RIGHT", "LSTICK_DOWN", "RSTICK_LEFT", "RSTICK_UP", "RSTICK_RIGHT", "RSTICK_DOWN", "WALK"};
/* [witchtime] the default layout for Bayonetta 3, by the game's own controller page (Options, Controller, Type A): X punch,
 * A kick / confirm, B jump / back, Y shoot, ZL Demon Slave, L weapon switch, ZR dodge, R stance change, right stick press
 * camera / lock-on, left stick press waypoint, D-pad left / up / right Demon Select, down taunt, Minus subscreen, Plus pause.
 * X = left mouse, A = right mouse or Enter, B = Space or Backspace, Y = E, ZL = Q or mouse 4, L = R, ZR = left Shift, R = F,
 * STICK_R = middle mouse or V, STICK_L = C, D-pad = the arrows or 1 2 3 (demons) and T (taunt), Minus = Tab, Plus = Esc,
 * left stick = W A S D (walk: left Ctrl), right stick = I J K L and the mouse */
#define KB2(a, b) ((a) | (b) << 8)
static const int g_kb_default[KB_N] = {KB2(VK_RBUTTON, VK_RETURN), KB2(VK_SPACE, VK_BACK), VK_LBUTTON, 'E', 'C', KB2(VK_MBUTTON, 'V'),
    'R', 'F', KB2('Q', VK_XBUTTON1), VK_LSHIFT, VK_ESCAPE, VK_TAB, KB2(VK_LEFT, '1'), KB2(VK_UP, '2'), KB2(VK_RIGHT, '3'), KB2(VK_DOWN, 'T'),
    'A', 'W', 'D', 'S', 'J', 'I', 'L', 'K', VK_LCONTROL};

static CRITICAL_SECTION g_cs;
static volatile LONG g_cs_ready;
static int g_sdl_ok, g_inited, g_only_virtual, g_quiet;
static Cfg g_cfg;
static Dev g_dev[MAXDEV];
static struct { char guid[40]; int slot; } g_mem[32];
static int g_mem_n;
static int g_kb_slot = -3;                  /* resolved lazily */
static int g_kb_shared;                     /* [Recomps#1] pads may take the keyboard's slot too (merged; finding 106) */
static ULONGLONG g_init_ms;
static LARGE_INTEGER g_qpf, g_last_poll;
static ULONGLONG g_last_cfg_check, g_last_scan_ms;
static int g_p1_empty;                      /* slot 0 had no pad on the previous poll (handover baseline armed) */

static void lock(void) { if (!g_cs_ready) { if (InterlockedCompareExchange(&g_cs_ready, 2, 0) == 0) { InitializeCriticalSection(&g_cs); g_cs_ready = 1; } while (g_cs_ready != 1) Sleep(0); } EnterCriticalSection(&g_cs); }
static void unlock(void) { LeaveCriticalSection(&g_cs); }
#define say(...) do { if (!g_quiet) printf(__VA_ARGS__); } while (0)

/* ================================================================ sources
 * gamepad devices: south east west north back guide start leftstick rightstick leftshoulder rightshoulder dpup dpdown dpleft dpright
 *                  misc1 rightpaddle1 leftpaddle1 rightpaddle2 leftpaddle2 touchpad misc2..misc6, and the axes leftx lefty rightx righty
 *                  lefttrigger righttrigger with an optional + or - (half of the axis).
 * any device:      button<N>, axis<N>[+|-], hat<N>up|right|down|left (the device's own numbering, 0-based) */
static void src_name(Src s, char *o, size_t n) {
    static const char *const dir[4] = {"up", "right", "down", "left"};
    o[0] = 0;
    if (s.kind == SK_NONE) snprintf(o, n, "none");
    else if (!s.raw && s.kind == SK_BTN) snprintf(o, n, "%s", s.idx >= 0 && s.idx < (int)(sizeof g_gpbtn / sizeof g_gpbtn[0]) ? g_gpbtn[s.idx] : "?");
    else if (!s.raw) snprintf(o, n, "%s%s", s.idx >= 0 && s.idx < 6 ? g_gpax[s.idx] : "?", s.kind == SK_AXP ? (s.idx >= 4 ? "" : "+") : s.kind == SK_AXN ? "-" : "");
    else if (s.kind == SK_BTN) snprintf(o, n, "button%d", s.idx);
    else if (s.kind == SK_HAT) { int d = 0; while (d < 3 && !((s.idx & 15) >> d & 1)) d++; snprintf(o, n, "hat%d%s", s.idx >> 4, dir[d]); }
    else snprintf(o, n, "axis%d%s", s.idx, s.kind == SK_AXP ? "+" : s.kind == SK_AXN ? "-" : "");
}
static int src_parse(const char *t, Src *s) {
    char b[48];
    size_t n;
    memset(s, 0, sizeof *s);
    while (*t == ' ' || *t == '\t') t++;
    snprintf(b, sizeof b, "%s", t);
    n = strlen(b);
    while (n && (b[n - 1] == ' ' || b[n - 1] == '\t' || b[n - 1] == '\r' || b[n - 1] == '\n')) b[--n] = 0;
    if (!_stricmp(b, "none") || !b[0]) return 1;
    for (int i = 0; i < (int)(sizeof g_gpbtn / sizeof g_gpbtn[0]); i++) if (!_stricmp(b, g_gpbtn[i])) { s->kind = SK_BTN; s->idx = (short)i; return 1; }
    for (int i = 0; i < 6; i++) {
        size_t l = strlen(g_gpax[i]);
        if (_strnicmp(b, g_gpax[i], l)) continue;
        if (!b[l]) { s->kind = i >= 4 ? SK_AXP : SK_AXF; s->idx = (short)i; return 1; }
        if (!b[l + 1] && (b[l] == '+' || b[l] == '-')) { s->kind = b[l] == '+' ? SK_AXP : SK_AXN; s->idx = (short)i; return 1; }
    }
    s->raw = 1;
    if (!_strnicmp(b, "button", 6) && b[6] >= '0' && b[6] <= '9') { s->kind = SK_BTN; s->idx = (short)atoi(b + 6); return 1; }
    if (!_strnicmp(b, "axis", 4) && b[4] >= '0' && b[4] <= '9') {
        char *e; int i = (int)strtol(b + 4, &e, 10);
        s->idx = (short)i; s->kind = *e == '+' ? SK_AXP : *e == '-' ? SK_AXN : SK_AXF;
        return !*e || ((*e == '+' || *e == '-') && !e[1]);
    }
    if (!_strnicmp(b, "hat", 3) && b[3] >= '0' && b[3] <= '9') {
        char *e; int h = (int)strtol(b + 3, &e, 10);
        static const char *const dir[4] = {"up", "right", "down", "left"};
        for (int d = 0; d < 4; d++) if (!_stricmp(e, dir[d])) { s->kind = SK_HAT; s->idx = (short)(h << 4 | 1 << d); return 1; }
    }
    memset(s, 0, sizeof *s);
    return 0;
}

/* ================================================================ configuration */
static const char *const g_default_ini =
"; controllers.ini: pads and keyboard for the native build (read by nnpad_sdl.c; reloaded within a second of being saved).\r\n"
"; Lines starting with ; or # are comments. Names are not case sensitive. Delete this file to get it written again.\r\n"
";\r\n"
"; Find out what SDL sees:       witch-time-game --pad-test       (devices, GUIDs, live button names)\r\n"
"; Map a pad by pressing keys:   witch-time-game --pad-map 1      (player 1; writes a [device <GUID>] section below)\r\n"
";\r\n"
"; Pro Controller buttons: A B X Y STICK_L STICK_R L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN\r\n"
"; Sources on a pad SDL has a mapping for: south east west north back guide start leftstick rightstick leftshoulder\r\n"
";   rightshoulder dpup dpdown dpleft dpright misc1 rightpaddle1 leftpaddle1 rightpaddle2 leftpaddle2 touchpad misc2..misc6\r\n"
";   and the axes leftx lefty rightx righty lefttrigger righttrigger (leftx+ / leftx- = the positive / negative half).\r\n"
"; Sources on any device (the device's own numbers, from 0): button<N>  axis<N>[+|-]  hat<N>up|right|down|left\r\n"
"\r\n"
"[general]\r\n"
"; Face buttons. positional = the button in Nintendo's A position (right) acts as A: right = A, bottom = B, top = X, left = Y.\r\n"
";   labels = the printed letter decides (an Xbox pad's A is Pro A; on a PlayStation pad Cross is A, Circle B, Square X,\r\n"
";   Triangle Y), and the PlayStation / Xbox button pictures follow it. auto = labels for GameCube controllers, positional otherwise.\r\n"
"layout = auto\r\n"
"; Radial dead zone and outer zone of the sticks (fractions of full travel): inside the dead zone nothing, beyond the outer\r\n"
"; zone full deflection; the stick is rescaled in between and its length is limited to 1 (circular gate).\r\n"
"deadzone = 0.10\r\n"
"outer_zone = 0.98\r\n"
"; Trigger travel (0..1) from which ZL / ZR (or any axis mapped to a button) counts as pressed.\r\n"
"trigger_threshold = 0.33\r\n"
"; Vibration: on / off and a strength factor (0..2)\r\n"
"rumble = on\r\n"
"rumble_strength = 1.0\r\n"
"; HD Rumble for player 1 (Windows, Linux): on / off. RenHDrum (github.com/trzz1214/RenHDrum) plays the game's detailed\r\n"
";   rumble on a DualSense, DualShock 4, Switch Pro, Switch 2 Pro, Xbox or Steam Controller (2026) pad; other pads keep\r\n"
";   normal rumble. Its own settings are in renhdrum.ini beside the game, and rumble_strength does not apply to a pad it drives.\r\n"
"hd_rumble = on\r\n"
"; Button prompts the game shows: auto (follows what you use, at once: a PlayStation pad -> playstation, an Xbox pad -> xbox,\r\n"
";   other pads -> switch, keyboard or mouse -> keyboard, and no pad -> keyboard), switch, playstation, xbox, keyboard (the keys\r\n"
";   bound in [keyboard] below). All built in, no mod needed.\r\n"
"button_prompts = auto\r\n"
"; Menus confirm with B and go back with A, and their button prompts show it: on / off. Gameplay keeps its buttons, and the\r\n"
";   keyboard its keys. Which button is B depends on layout above: with positional, the bottom one (A on an Xbox pad).\r\n"
"swap_confirm = off\r\n"
"; Gameplay's buttons, for each character: game = the Controls setting of the game's Options, or for each Pro button in the order\r\n"
";   A B X Y STICK_L STICK_R L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN the button you press for what it does in Type A; each one once.\r\n"
";   R and ZR changed: A B X Y STICK_L STICK_R L ZR ZL R PLUS MINUS LEFT UP RIGHT DOWN. Options, Controller, Controls sets it in the\r\n"
";   game, and the prompts follow. Menus and the keyboard keep their buttons.\r\n"
"bind_bayonetta = game\r\n"
"bind_viola = game\r\n"
"; Which input the game takes: both (pads and the keyboard + mouse, merged), keyboard (pads are ignored), controller (the\r\n"
";   keyboard and mouse are ignored). The keyboard part takes effect when the game starts, the pads part at once.\r\n"
"input = both\r\n"
"; Android: the on-screen touch controls (android/app TouchControls.java reads this key). auto = shown while no controller\r\n"
";   is connected (a handheld's built-in controller, or one paired later, hides them), on = always, off = never.\r\n"
"touch_controls = auto\r\n"
"; Devices that must never be used (GUIDs from --pad-test; e.g. a keyboard receiver that presents itself as a joystick). One line per device:\r\n"
"; ignore = 03000000efbe00006d04000000000000\r\n"
"\r\n"
"[players]\r\n"
"; Which device is player 1..8: auto (first free slot when it connects; a pad that comes back gets its old slot if free),\r\n"
"; a device GUID (from --pad-test; that slot is kept for that device) or none (nobody uses the slot).\r\n"
"player1 = auto\r\nplayer2 = auto\r\nplayer3 = auto\r\nplayer4 = auto\r\nplayer5 = auto\r\nplayer6 = auto\r\nplayer7 = auto\r\nplayer8 = auto\r\n"
"\r\n"
"[keyboard]\r\n"
"; auto = player 1, together with player 1's pad (Bayonetta 3 is a one-player game: it reads only player 1); 1..8 = that\r\n"
"; player (merged with the pad of that player); none = no keyboard.\r\n"
"; The environment variable WT_KEYBOARD_PLAYER (0 = none, 1..8) overrides this line. The keyboard counts only while the game window has the focus.\r\n"
"player = auto\r\n"
"; Keys: a letter or digit, LEFT UP RIGHT DOWN ENTER BACKSPACE SPACE TAB ESC SHIFT CTRL ALT LSHIFT RSHIFT LCTRL RCTRL LALT RALT F1..F12,\r\n"
"; NUM0..NUM9 NUMPLUS NUMMINUS NUMMUL NUMDIV NUMDOT, MOUSE1..MOUSE5 (left, right, middle, back, forward), INS DEL HOME END PAGEUP\r\n"
"; PAGEDOWN CAPSLOCK, punctuation (e.g. + - . / ; [ ] ', PLUS MINUS COMMA), or 0x<virtual key code>; none = unbound (a key name\r\n"
"; it does not know keeps the button's key). Two keys for one button: separated by a comma (A = MOUSE2, ENTER). Pad and keyboard\r\n"
"; work at the same time (no switch needed). The Pro buttons as Bayonetta 3 uses them (the game's Options, Controller page,\r\n"
"; Type A; another Type there changes them on top of these):\r\n"
"; punch\r\n"
"X = MOUSE1\r\n"
"; kick; confirm in menus\r\n"
"A = MOUSE2, ENTER\r\n"
"; jump; back in menus\r\n"
"B = SPACE, BACKSPACE\r\n"
"; shoot (hold)\r\n"
"Y = E\r\n"
"; dodge\r\n"
"ZR = LSHIFT\r\n"
"; Demon Slave (hold, with the attack keys)\r\n"
"ZL = Q, MOUSE4\r\n"
"; weapon switch\r\n"
"L = R\r\n"
"; stance change\r\n"
"R = F\r\n"
"; camera / lock-on\r\n"
"STICK_R = MOUSE3, V\r\n"
"; waypoint\r\n"
"STICK_L = C\r\n"
"; pause (also lets the mouse go)\r\n"
"PLUS = ESC\r\n"
"; subscreen\r\n"
"MINUS = TAB\r\n"
"; D-pad: left / up / right = Demon Select, down = taunt; moves in menus\r\n"
"LEFT = LEFT, 1\r\nUP = UP, 2\r\nRIGHT = RIGHT, 3\r\nDOWN = DOWN, T\r\n"
"; Left stick (moving; the menus too). A diagonal is as long as a straight push; WALK held = 0.4 of the travel (walking).\r\n"
"LSTICK_LEFT = A\r\nLSTICK_UP = W\r\nLSTICK_RIGHT = D\r\nLSTICK_DOWN = S\r\nWALK = LCTRL\r\n"
"; Right stick (the camera) from keys; the mouse moves it too\r\n"
"RSTICK_LEFT = J\r\nRSTICK_UP = I\r\nRSTICK_RIGHT = L\r\nRSTICK_DOWN = K\r\n"
"; The mouse moves the camera (the right stick) once you click into the game (borderless / fullscreen: at once): the cursor\r\n"
"; is hidden and kept in the window (the capturing click is not passed to the game); Esc (pause) or Alt+Tab lets it go.\r\n"
"; mouse_camera: on = the mouse turns the camera itself, as far as it moves; stick = the mouse is the right stick (the camera's\r\n"
"; dead zone and top speed apply); off. Where the game has no free camera, on is the right stick too.\r\n"
"; mouse_sensitivity: 1.0 = about 0.06 degrees a count (as the stick: full stick at 1200 counts a second); mouse_invert_y = on:\r\n"
"; mouse up = camera down.\r\n"
"; mouse_spin = on: circling the mouse triggers 360-degree spin moves (Bullet Climax, Demon Slave spin), spin QTEs and Hourglass wheels, as in Bayonetta 1 on PC (needs mouse_camera = on).\r\n"
"mouse_camera = on\r\nmouse_sensitivity = 1.0\r\nmouse_invert_y = off\r\nmouse_spin = on\r\n"
"\r\n"
"; Per device (GUID from --pad-test). Every key is optional; what is missing falls back to [general] and the built-in default:\r\n"
"; [device 03000000de280000ff11000000007801]\r\n"
"; name = Example pad\r\n"
"; layout = labels            ; positional | labels | auto\r\n"
"; deadzone = 0.15\r\n"
"; outer_zone = 0.95\r\n"
"; trigger_threshold = 0.5\r\n"
"; rumble = off\r\n"
"; rumble_strength = 0.6\r\n"
"; map.A = south, button7      ; any source(s) for a Pro button; the button is pressed when any of them is\r\n"
"; map.ZL = leftshoulder\r\n"
"; axis.LX = leftx             ; which axis feeds a Pro stick axis (LX LY RX RY)\r\n"
"; invert.LY = on              ; flip it (up is already handled: SDL's y axis is down-positive)\r\n";

static const char *const g_prompts_name[5] = {"auto", "switch", "playstation", "xbox", "keyboard"};
static int prompts_value(const char *val) { for (int i = 1; i < 5; i++) if (!_stricmp(val, g_prompts_name[i])) return i; return 0; }
static void cfg_init_dev(DevCfg *d) {
    memset(d, 0, sizeof *d);
    d->layout = -1; d->dz = d->outer = d->trig = d->rstr = -1.0f; d->rumble = -1;
    for (int i = 0; i < 16; i++) d->nmap[i] = -1;
}
static void cfg_defaults(Cfg *c) {
    memset(c, 0, sizeof *c);
    cfg_init_dev(&c->def);
    c->def.layout = 2; c->def.dz = 0.10f; c->def.outer = 0.98f; c->def.trig = 0.33f; c->def.rstr = 1.0f; c->def.rumble = 1;
    c->kb_player = -2;
    memcpy(c->kb_vk, g_kb_default, sizeof c->kb_vk);
    c->mouse_cam = 1; c->mouse_sens = 1.0f; c->mouse_spin = 1; c->hd = 1;
}
static int parse_vk1(const char *t) {
    char b[24];
    snprintf(b, sizeof b, "%s", t);
    while (b[0] == ' ' || b[0] == '\t') memmove(b, b + 1, strlen(b));
    for (char *p = b + strlen(b); p > b && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r' || p[-1] == '\n'); ) *--p = 0;
    if (!b[0] || !_stricmp(b, "none")) return 0;
    if (b[1] == 0) {
        char ch = b[0];
        if (ch >= 'a' && ch <= 'z') return ch - 32;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) return ch;
        switch (ch) {
        case ';': return 0xBA; case '=': case '+': return 0xBB; case '-': return 0xBD; case '.': return 0xBE;
        case '/': return 0xBF; case '`': return 0xC0; case '[': return 0xDB; case '\\': return 0xDC;
        case ']': return 0xDD; case '\'': return 0xDE;
        default: return 0;
        }
    }
    if (!_stricmp(b, "LEFT")) return VK_LEFT; if (!_stricmp(b, "UP")) return VK_UP;
    if (!_stricmp(b, "RIGHT")) return VK_RIGHT; if (!_stricmp(b, "DOWN")) return VK_DOWN;
    if (!_stricmp(b, "ENTER") || !_stricmp(b, "RETURN")) return VK_RETURN; if (!_stricmp(b, "BACKSPACE")) return VK_BACK;      /* [witchtime] RETURN, ESCAPE: SDL's names */
    if (!_stricmp(b, "SPACE")) return VK_SPACE; if (!_stricmp(b, "TAB")) return VK_TAB; if (!_stricmp(b, "ESC") || !_stricmp(b, "ESCAPE")) return VK_ESCAPE;
    if (!_stricmp(b, "SHIFT")) return VK_SHIFT; if (!_stricmp(b, "CTRL") || !_stricmp(b, "CONTROL")) return VK_CONTROL; if (!_stricmp(b, "ALT")) return VK_MENU;
    /* [Recomps#1] the mouse buttons and the left / right modifier keys */
    if (!_strnicmp(b, "MOUSE", 5) && b[5] >= '1' && b[5] <= '5' && !b[6]) { static const int mb[5] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2}; return mb[b[5] - '1']; }
    if (!_stricmp(b, "LMB")) return VK_LBUTTON; if (!_stricmp(b, "RMB")) return VK_RBUTTON; if (!_stricmp(b, "MMB")) return VK_MBUTTON;
    if (!_stricmp(b, "LSHIFT") || !_stricmp(b, "L_SHIFT") || !_stricmp(b, "LEFT_SHIFT")) return VK_LSHIFT;
    if (!_stricmp(b, "RSHIFT") || !_stricmp(b, "R_SHIFT") || !_stricmp(b, "RIGHT_SHIFT")) return VK_RSHIFT;
    if (!_stricmp(b, "LCTRL") || !_stricmp(b, "L_CTRL") || !_stricmp(b, "LEFT_CTRL") || !_stricmp(b, "LCONTROL")) return VK_LCONTROL;
    if (!_stricmp(b, "RCTRL") || !_stricmp(b, "R_CTRL") || !_stricmp(b, "RIGHT_CTRL") || !_stricmp(b, "RCONTROL")) return VK_RCONTROL;
    if (!_stricmp(b, "LALT") || !_stricmp(b, "L_ALT") || !_stricmp(b, "LEFT_ALT")) return VK_LMENU;
    if (!_stricmp(b, "RALT") || !_stricmp(b, "R_ALT") || !_stricmp(b, "RIGHT_ALT")) return VK_RMENU;
    if (!_stricmp(b, "CAPS") || !_stricmp(b, "CAPSLOCK")) return 0x14;
    if (!_stricmp(b, "PGUP") || !_stricmp(b, "PAGEUP")) return 0x21; if (!_stricmp(b, "PGDN") || !_stricmp(b, "PAGEDOWN")) return 0x22;
    if (!_stricmp(b, "END")) return 0x23; if (!_stricmp(b, "HOME")) return 0x24;
    if (!_stricmp(b, "INS") || !_stricmp(b, "INSERT")) return 0x2D; if (!_stricmp(b, "DEL") || !_stricmp(b, "DELETE")) return 0x2E;
    if (!_stricmp(b, "COMMA")) return 0xBC;
    if (!_stricmp(b, "PLUS") || !_stricmp(b, "EQUALS") || !_stricmp(b, "EQUAL")) return 0xBB;      /* the =/+ key of a US layout */
    if (!_stricmp(b, "MINUS")) return 0xBD;
    if ((b[0] == 'F' || b[0] == 'f') && atoi(b + 1) >= 1 && atoi(b + 1) <= 12) return VK_F1 + atoi(b + 1) - 1;
    if (!_strnicmp(b, "NUMPAD", 6) || !_strnicmp(b, "NUM", 3) || !_strnicmp(b, "KP_", 3)) {      /* NUM4, NUMPAD4, KP_4; NUMPLUS, NUM+, KP_MINUS ... */
        const char *s = !_strnicmp(b, "NUMPAD", 6) ? b + 6 : b + 3;
        if (*s == '_') s++;
        if (s[0] >= '0' && s[0] <= '9' && !s[1]) return VK_NUMPAD0 + s[0] - '0';
        if (!_stricmp(s, "PLUS") || !_stricmp(s, "ADD") || !strcmp(s, "+")) return 0x6B;
        if (!_stricmp(s, "MINUS") || !_stricmp(s, "SUB") || !_stricmp(s, "SUBTRACT") || !strcmp(s, "-")) return 0x6D;
        if (!_stricmp(s, "MUL") || !_stricmp(s, "MULTIPLY") || !strcmp(s, "*")) return 0x6A;
        if (!_stricmp(s, "DIV") || !_stricmp(s, "DIVIDE") || !strcmp(s, "/")) return 0x6F;
        if (!_stricmp(s, "DOT") || !_stricmp(s, "PERIOD") || !_stricmp(s, "DECIMAL") || !strcmp(s, ".")) return 0x6E;
    }
    if (b[0] == '0' && (b[1] == 'x' || b[1] == 'X')) return (int)strtol(b, NULL, 16);
    return 0;
}
static int parse_vk_tok(const char *t, const char *bind, int *is_none) {
    char b[24];
    snprintf(b, sizeof b, "%s", t);
    while (b[0] == ' ' || b[0] == '\t') memmove(b, b + 1, strlen(b));
    for (char *p = b + strlen(b); p > b && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r' || p[-1] == '\n'); ) *--p = 0;
    if (!_stricmp(b, "none")) { *is_none = 1; return 0; }
    int vk = parse_vk1(b);
    if (bind && !vk && b[0]) say("nn::pad: [keyboard] %s: unknown key \"%s\" (ignored)\n", bind, b);
    return vk;
}
/* [Recomps#1] one key, or two separated by a comma ("E, MOUSE3"): vk | vk2 << 8. A line of only unknown names keeps fallback
 * (the default, or an earlier line's) instead of unbinding the button; "none" still unbinds */
static int parse_vk(const char *t, const char *bind, int fallback) {
    char b[48];
    snprintf(b, sizeof b, "%s", t);
    int is_none = 0, v1, v2 = 0;
    char *c = strchr(b, ',');
    if (c) *c = 0;
    v1 = parse_vk_tok(b, bind, &is_none);
    if (c) v2 = parse_vk_tok(c + 1, bind, &is_none);
    if (!v1) { v1 = v2; v2 = 0; }
    return v1 || is_none ? v1 | v2 << 8 : fallback;
}
static int parse_bool(const char *v) { return !(_stricmp(v, "off") && _stricmp(v, "0") && _stricmp(v, "no") && _stricmp(v, "false")) ? 0 : 1; }

static DevCfg *cfg_find(Cfg *c, const char *guid, int create) {
    for (int i = 0; i < c->ndev; i++) if (!_stricmp(c->dev[i].guid, guid)) return &c->dev[i];
    if (!create || c->ndev >= MAXCFG) return NULL;
    cfg_init_dev(&c->dev[c->ndev]);
    snprintf(c->dev[c->ndev].guid, sizeof c->dev[0].guid, "%s", guid);
    return &c->dev[c->ndev++];
}
static void cfg_set(Cfg *c, DevCfg *d, int in_dev, const char *key, char *val) {
    if (!_stricmp(key, "layout")) d->layout = !_stricmp(val, "labels") || !_stricmp(val, "label") ? 1 : !_stricmp(val, "auto") ? 2 : 0;
    else if (!_stricmp(key, "deadzone")) { char *e = NULL; float v = strtof(val, &e); if (e != val && isfinite(v)) d->dz = v < 0.0f ? 0.0f : v > 0.90f ? 0.90f : v; }      /* a hand-written -1 or 5 no longer takes the stick away */
    else if (!_stricmp(key, "outer_zone")) d->outer = (float)atof(val);
    else if (!_stricmp(key, "trigger_threshold")) d->trig = (float)atof(val);
    else if (!_stricmp(key, "rumble")) d->rumble = parse_bool(val);
    else if (!_stricmp(key, "rumble_strength")) d->rstr = (float)atof(val);
    else if (in_dev && !_stricmp(key, "name")) snprintf(d->name, sizeof d->name, "%s", val);
    else if (in_dev && !_strnicmp(key, "invert.", 7)) { for (int i = 0; i < 4; i++) if (!_stricmp(key + 7, g_stk[i])) d->inv[i] = parse_bool(val); }
    else if (in_dev && !_strnicmp(key, "axis.", 5)) { for (int i = 0; i < 4; i++) if (!_stricmp(key + 5, g_stk[i]) && src_parse(val, &d->axis[i])) d->has_axis[i] = d->axis[i].kind != SK_NONE; }
    else if (in_dev && !_strnicmp(key, "map.", 4)) {
        for (int b = 0; b < 16; b++) {
            if (_stricmp(key + 4, g_pro[b])) continue;
            d->nmap[b] = 0;
            for (char *tok = val; tok && d->nmap[b] < 4; ) {            /* not strtok: cfg_parse is using it */
                char *comma = strchr(tok, ',');
                Src s;
                if (comma) *comma = 0;
                if (src_parse(tok, &s) && s.kind) d->map[b][d->nmap[b]++] = s;
                tok = comma ? comma + 1 : NULL;
            }
        }
    }
    (void)c;
}
/* one name of g_pro per button, each once; anything else is no layout */
static int bind_parse(const char *val, unsigned char *o) {
    unsigned char r[16];
    int n = 0;
    while (*val && n <= 16) {
        const char *e = val;
        while (*e && *e != ' ' && *e != '\t' && *e != ',') e++;
        if (e > val) {
            int b = 0;
            while (b < 16 && (strlen(g_pro[b]) != (size_t)(e - val) || _strnicmp(val, g_pro[b], (size_t)(e - val)))) b++;
            if (b == 16 || n == 16) return 0;
            r[n++] = (unsigned char)b;
        }
        val = *e ? e + 1 : e;
    }
    if (n != 16 || !rb_valid(r)) return 0;
    memcpy(o, r, 16);
    return 1;
}
static void cfg_parse(Cfg *c, char *text) {
    DevCfg *cur = NULL;
    int sect = 0;                                     /* 1 general, 2 players, 3 keyboard, 4 device */
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) text += 3;      /* UTF-8 BOM (Windows Notepad) */
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        while (*line == ' ' || *line == '\t') line++;
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = 0;
        if (!n || *line == ';' || *line == '#') continue;
        if (*line == '[') {
            char *e = strchr(line, ']');
            if (e) *e = 0;
            if (!_stricmp(line + 1, "general")) sect = 1; else if (!_stricmp(line + 1, "players")) sect = 2;
            else if (!_stricmp(line + 1, "keyboard")) sect = 3;
            else if (!_strnicmp(line + 1, "device ", 7)) { char *g = line + 8; while (*g == ' ') g++; cur = cfg_find(c, g, 1); sect = cur ? 4 : 0; }
            else sect = 0;
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        for (char *p = key + strlen(key); p > key && (p[-1] == ' ' || p[-1] == '\t'); ) *--p = 0;
        while (*val == ' ' || *val == '\t') val++;
        if (_stricmp(key, "name")) for (char *p = val; *p; p++) if ((*p == ';' || *p == '#') && p > val && (p[-1] == ' ' || p[-1] == '\t')) { *p = 0; break; }
        for (char *p = val + strlen(val); p > val && (p[-1] == ' ' || p[-1] == '\t'); ) *--p = 0;
        if (sect == 1 && !_stricmp(key, "input"))                                              /* [Recomps#1] */
            c->input = !_stricmp(val, "keyboard") ? 1 : !_stricmp(val, "controller") ? 2 : 0;
        else if (sect == 1 && !_stricmp(key, "button_prompts"))                                /* [Recomps#1] */
            c->prompts = prompts_value(val);
        else if (sect == 1 && !_stricmp(key, "swap_confirm")) c->menu_swap = !_stricmp(val, "on");
        else if (sect == 1 && !_stricmp(key, "hd_rumble")) c->hd = parse_bool(val);
        else if (sect == 1 && (!_stricmp(key, "bind_bayonetta") || !_stricmp(key, "bind_viola"))) {
            int ch = !_stricmp(key, "bind_viola");
            c->bind_on[ch] = bind_parse(val, c->bind[ch]);
            if (!c->bind_on[ch] && _stricmp(val, "game")) printf("nn::pad: %s is not 16 Pro buttons, each once: the game's control type\n", key);
        }
        else if (sect == 1 && !_stricmp(key, "ignore")) { if (c->nignore < 16) snprintf(c->ignore[c->nignore++], sizeof c->ignore[0], "%s", val); }
        else if (sect == 1) {
            for (int i = 0; i < KB_N; i++) if (!_stricmp(key, g_kbn[i])) say("nn::pad: [general] \"%s = %s\" belongs under [keyboard], ignored\n", key, val);
            cfg_set(c, &c->def, 0, key, val);
        }
        else if (sect == 4 && cur) cfg_set(c, cur, 1, key, val);
        else if (sect == 2 && !_strnicmp(key, "player", 6) && key[6] >= '1' && key[6] <= '8' && !key[7]) {
            int p = key[6] - '1';
            c->pguid[p][0] = 0; c->pnone[p] = 0;
            if (!_stricmp(val, "none")) c->pnone[p] = 1; else if (_stricmp(val, "auto")) snprintf(c->pguid[p], sizeof c->pguid[0], "%s", val);
        } else if (sect == 3) {
            if (!_stricmp(key, "player")) c->kb_player = !_stricmp(val, "auto") ? -2 : !_stricmp(val, "none") ? -1 : atoi(val) >= 1 && atoi(val) <= 8 ? atoi(val) - 1 : -2;
            else if (!_stricmp(key, "mouse_camera")) c->mouse_cam = !_stricmp(val, "stick") ? 2 : parse_bool(val);    /* [Recomps#1]; [witchtime] #404: stick */
            else if (!_stricmp(key, "mouse_sensitivity")) { float v = (float)atof(val); if (v > 0.01f && v <= 20.0f) c->mouse_sens = v; }
            else if (!_stricmp(key, "mouse_invert_y")) c->mouse_inv = parse_bool(val);
            else if (!_stricmp(key, "mouse_spin")) c->mouse_spin = parse_bool(val);
            else for (int i = 0; i < KB_N; i++) if (!_stricmp(key, g_kbn[i])) c->kb_vk[i] = parse_vk(val, g_kbn[i], c->kb_vk[i]);
        }
    }
}
static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 2);
    size_t got = b ? fread(b, 1, (size_t)n, f) : 0;
    fclose(f);
    if (!b) return NULL;
    b[got] = 0; if (len) *len = got;
    return b;
}
static ULONGLONG file_mtime(const char *path) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return 0;
    return ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}
static void cfg_path(char *out) {
    const char *e = getenv("WT_CONFIG");
    if (e && e[0]) { snprintf(out, MAX_PATH, "%s", e); return; }
    const char *d = getenv("WT_DATA");      /* [witchtime] the launcher's data folder, as graphics.ini (gfx_options.c opt_path) */
    if (d && d[0]) { snprintf(out, MAX_PATH, "%s\\config\\controllers.ini", d); return; }
    char exe[MAX_PATH], tmp[MAX_PATH];
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    char *s = strrchr(exe, '\\'), *s2 = strrchr(exe, '/');      /* [witchtime] '/' on Linux too, as gfx_options.c opt_path */
    if (s2 > s) s = s2;
    if (s) *s = 0;
    snprintf(tmp, sizeof tmp, "%s\\..\\config\\controllers.ini", exe);
    if (!_fullpath(out, tmp, MAX_PATH)) snprintf(out, MAX_PATH, "%s", tmp);
}
static void make_dirs(const char *file) {
    char b[MAX_PATH];
    snprintf(b, sizeof b, "%s", file);
    for (char *p = b + 3; *p; p++) if (*p == '\\' || *p == '/') { *p = 0; CreateDirectoryA(b, NULL); *p = '\\'; }
}
static int has_section(const char *text, const char *name) {
    size_t nl = strlen(name);
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) text += 3;
    for (const char *p = text; *p; ) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '[' && !_strnicmp(p + 1, name, nl) && p[1 + nl] == ']') return 1;
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }
    return 0;
}
static void cfg_ensure_keyboard_section(const char *path) {      /* a partial file written by the launcher / RecompLauncher before first run lacks [keyboard] */
    size_t len = 0;
    char *text = read_file(path, &len);
    if (!text) return;
    if (!has_section(text, "keyboard")) {
        const char *sec = strstr(g_default_ini, has_section(text, "players") ? "[keyboard]" : "[players]");
        if (sec) {
            FILE *f = fopen(path, "ab");
            if (f) {
                if (len && text[len - 1] != '\n') fwrite("\r\n", 1, 2, f);
                fwrite("\r\n", 1, 2, f);
                fwrite(sec, 1, strlen(sec), f);
                fclose(f);
                say("nn::pad: added missing [keyboard] defaults to %s\n", path);
            }
        }
    }
    free(text);
}
static void cfg_load(int first) {                 /* lock held */
    static Cfg n;
    char *text;
    if (first) cfg_path(g_cfg.path);
    if (!g_cfg.path[0]) cfg_path(g_cfg.path);
    if (first && !file_mtime(g_cfg.path)) {
        make_dirs(g_cfg.path);
        FILE *f = fopen(g_cfg.path, "wb");
        if (f) { fwrite(g_default_ini, 1, strlen(g_default_ini), f); fclose(f); say("nn::pad: wrote the default %s\n", g_cfg.path); }
    } else if (first && !getenv("WT_CONFIG")) {
        cfg_ensure_keyboard_section(g_cfg.path);
    }
    cfg_defaults(&n);
    text = read_file(g_cfg.path, NULL);
    ULONGLONG mt = file_mtime(g_cfg.path);
    if (text) { cfg_parse(&n, text); free(text); }
    strcpy(n.path, g_cfg.path);
    n.mtime = mt;
    for (int i = 0; i < KB_N; i++) for (int j = i + 1; j < KB_N; j++) for (int k = 0; k < 4; k++) {     /* [witchtime] a key that does two things */
        int x = n.kb_vk[i] >> (k & 1) * 8 & 0xff;
        if (x && x == (n.kb_vk[j] >> (k >> 1) * 8 & 0xff)) say("nn::pad: [keyboard] key 0x%02x is bound to both %s and %s\n", x, g_kbn[i], g_kbn[j]);
    }
    {   const char *l = getenv("WT_PAD_LAYOUT");
        if (l && l[0]) n.def.layout = !_stricmp(l, "label") || !_stricmp(l, "labels") ? 1 : 0; }
    g_cfg = n;
}

/* ================================================================ devices */
static const DevCfg *dev_cfg(const Dev *d) { for (int i = 0; i < g_cfg.ndev; i++) if (!_stricmp(g_cfg.dev[i].guid, d->guid)) return &g_cfg.dev[i]; return NULL; }
static float eff_f(const Dev *d, size_t off, float def) {
    const DevCfg *c = dev_cfg(d);
    float v = c ? *(const float *)((const char *)c + off) : -1.0f;
    (void)def;
    return v >= 0 ? v : *(const float *)((const char *)&g_cfg.def + off);
}
#define EFF(d, field) eff_f(d, offsetof(DevCfg, field), 0)
static int eff_layout(const Dev *d) {
    const DevCfg *c = dev_cfg(d);
    int l = c && c->layout >= 0 ? c->layout : g_cfg.def.layout;
    if (l == 2) l = d->gtype == SDL_GAMEPAD_TYPE_GAMECUBE;
    return l;
}
static int eff_rumble(const Dev *d) { const DevCfg *c = dev_cfg(d); return c && c->rumble >= 0 ? c->rumble : g_cfg.def.rumble; }

static int slot_usable(int p, const char *guid) {            /* configured reservations */
    if (g_cfg.pnone[p]) return 0;
    if (g_cfg.pguid[p][0] && _stricmp(g_cfg.pguid[p], guid)) return 0;
    return 1;
}
static int slot_taken(int p) { for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].slot == p) return 1; return 0; }
static int assign_slot(const Dev *d) {
    for (int p = 0; p < 8; p++) if (g_cfg.pguid[p][0] && !_stricmp(g_cfg.pguid[p], d->guid) && !slot_taken(p)) return p;
    for (int i = 0; i < g_mem_n; i++) {
        int p = g_mem[i].slot;
        if (!_stricmp(g_mem[i].guid, d->guid) && !slot_taken(p) && slot_usable(p, d->guid) && (p != g_kb_slot || g_kb_shared)) return p;
    }
    for (int p = 0; p < 8; p++) if (!slot_taken(p) && slot_usable(p, d->guid) && !g_cfg.pguid[p][0] && (p != g_kb_slot || g_kb_shared)) return p;
    return -1;
}
static void remember(const char *guid, int slot) {
    int i;
    for (i = 0; i < g_mem_n; i++) if (!_stricmp(g_mem[i].guid, guid)) break;
    if (i == g_mem_n) { if (g_mem_n == 32) return; g_mem_n++; snprintf(g_mem[i].guid, sizeof g_mem[0].guid, "%s", guid); }
    g_mem[i].slot = slot;
}
static void apply_player_index(Dev *d) {
    static const Uint8 col[8][3] = {{0, 80, 255}, {255, 30, 30}, {30, 200, 30}, {255, 200, 0}, {200, 0, 255}, {0, 220, 220}, {255, 120, 0}, {255, 255, 255}};
    if (!d->gp || d->slot < 0) return;
    SDL_SetGamepadPlayerIndex(d->gp, d->slot);
    SDL_SetGamepadLED(d->gp, col[d->slot][0], col[d->slot][1], col[d->slot][2]);
}
static const char *type_name(int t) {
    static const char *const n[] = {"unknown", "standard", "Xbox 360", "Xbox One", "PS3", "PS4", "PS5", "Switch Pro", "Joy-Con left", "Joy-Con right", "Joy-Con pair", "GameCube"};
    return t >= 0 && t < (int)(sizeof n / sizeof n[0]) ? n[t] : "other";
}
static int dev_vid(const Dev *d) { return d->gp ? SDL_GetGamepadVendor(d->gp) : d->js ? SDL_GetJoystickVendor(d->js) : 0; }
static int dev_pid(const Dev *d) { return d->gp ? SDL_GetGamepadProduct(d->gp) : d->js ? SDL_GetJoystickProduct(d->js) : 0; }
static int is_steam_virtual_pad(const Dev *d) { return dev_vid(d) == 0x28de && dev_pid(d) == 0x11ff; }
static int is_steam_deck_pad(const Dev *d) { return d->gp && dev_vid(d) == 0x28de && dev_pid(d) == 0x1205; }
static int guid_pinned(const char *guid) {
    for (int p = 0; p < 8; p++) if (g_cfg.pguid[p][0] && !_stricmp(g_cfg.pguid[p], guid)) return 1;
    return 0;
}
static void dev_add(SDL_JoystickID id) {
    Dev *d = NULL;
    for (int i = 0; i < MAXDEV && !d; i++) if (!g_dev[i].used) d = &g_dev[i];
    if (!d) return;
    memset(d, 0, sizeof *d);
    d->used = 1; d->id = id; d->slot = -1;
    d->virt = SDL_IsJoystickVirtual(id);
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), d->guid, sizeof d->guid);
    snprintf(d->name, sizeof d->name, "%s", SDL_GetJoystickNameForID(id) ? SDL_GetJoystickNameForID(id) : "?");
    if (g_only_virtual && !d->virt) { d->ignored = 1; return; }
    if (SDL_IsGamepad(id)) { d->gp = SDL_OpenGamepad(id); if (d->gp) d->js = SDL_GetGamepadJoystick(d->gp); }
    else d->js = SDL_OpenJoystick(id);
    if (!d->js) { d->ignored = 1; return; }
    d->nbtn = SDL_GetNumJoystickButtons(d->js); d->naxes = SDL_GetNumJoystickAxes(d->js); d->nhats = SDL_GetNumJoystickHats(d->js);
    for (int i = 0; i < g_cfg.nignore; i++) if (!_stricmp(g_cfg.ignore[i], d->guid)) { d->ignored = 1; say("nn::pad: ignored \"%s\" %s (ignore = in controllers.ini)\n", d->name, d->guid); SDL_CloseJoystick(d->js); if (d->gp) SDL_CloseGamepad(d->gp); d->js = NULL; d->gp = NULL; return; }
    if (!d->gp && (!strncmp(d->name, "0x", 2) || d->naxes < 2 || d->nbtn < 4)) {       /* "0xVID/0xPID" is SDL's name for a HID device without a product string: not a pad */ d->ignored = 1; say("nn::pad: ignored \"%s\" %s: no mapping and only %d axes / %d buttons\n", d->name, d->guid, d->naxes, d->nbtn); SDL_CloseJoystick(d->js); d->js = NULL; return; }
    if (d->gp) {
        d->gtype = SDL_GetGamepadType(d->gp);
        d->has_accel = SDL_GamepadHasSensor(d->gp, SDL_SENSOR_ACCEL); d->has_gyro = SDL_GamepadHasSensor(d->gp, SDL_SENSOR_GYRO);
        if (d->has_accel) SDL_SetGamepadSensorEnabled(d->gp, SDL_SENSOR_ACCEL, true);
        if (d->has_gyro) SDL_SetGamepadSensorEnabled(d->gp, SDL_SENSOR_GYRO, true);
    }
    /* When both Steam Virtual Gamepad (0x28de:0x11ff, no IMU) and the physical Steam Deck (0x28de:0x1205, with IMU)
     * are visible to SDL3, keep only the physical Steam Deck so it owns player 1 with native gyro and no phantom 2P. */
    if (is_steam_virtual_pad(d) && !guid_pinned(d->guid)) {
        for (int i = 0; i < MAXDEV; i++) if (&g_dev[i] != d && g_dev[i].used && !g_dev[i].ignored && is_steam_deck_pad(&g_dev[i])) {
            d->ignored = 1;
            say("nn::pad: ignored \"%s\" %s (physical Steam Deck already connected)\n", d->name, d->guid);
            if (d->gp) SDL_CloseGamepad(d->gp); else SDL_CloseJoystick(d->js);
            d->gp = NULL; d->js = NULL;
            return;
        }
    } else if (is_steam_deck_pad(d)) {
        for (int i = 0; i < MAXDEV; i++) if (&g_dev[i] != d && g_dev[i].used && !g_dev[i].ignored && is_steam_virtual_pad(&g_dev[i]) && !guid_pinned(g_dev[i].guid)) {
            say("nn::pad: replacing \"%s\" (slot %d) with physical Steam Deck \"%s\"\n", g_dev[i].name, g_dev[i].slot + 1, d->name);
            HD_DETACH(&g_dev[i]);
            if (g_dev[i].gp) SDL_CloseGamepad(g_dev[i].gp); else if (g_dev[i].js) SDL_CloseJoystick(g_dev[i].js);
            g_dev[i].gp = NULL; g_dev[i].js = NULL; g_dev[i].slot = -1; g_dev[i].ignored = 1;
        }
    }
    d->wireless = SDL_GetJoystickConnectionState(d->js) == SDL_JOYSTICK_CONNECTION_WIRELESS;
    d->slot = assign_slot(d);
    if (d->slot >= 0) { remember(d->guid, d->slot); apply_player_index(d); }
    say("nn::pad: connected \"%s\" (%s, %s%s) GUID %s -> %s", d->name, d->gp ? "gamepad" : "joystick WITHOUT mapping (guessed layout)", d->gp ? type_name(d->gtype) : "raw",
        d->has_gyro ? ", gyro" : "", d->guid, d->slot >= 0 ? "player " : "no free slot\n");
    if (d->slot >= 0) say("%d\n", d->slot + 1);
}
/* [witchtime] #389: the pad of player 1, and only it, is RenHDrum's. Called after every change of slots (lock held). */
#ifdef WT_HD_RUMBLE
static const float g_hd_rest[4] = {0.0f, 160.0f, 0.0f, 320.0f};
static float g_hd_v[2][4];                        /* player 1's last value per handle, resent by nnpad_poll (lock held) */
static volatile LONG64 g_hd_at;                   /* when it last reached the bridge (hos_now_ns); 0 = resting */
static void hd_send_locked(int side, const float *v) {   /* lock held: values reach the bridge in the order they are set */
    memcpy(g_hd_v[side], v, sizeof g_hd_rest);
    rh_vibration(side, v[0], v[1], v[2], v[3]);
}
#endif
static void hd_sync(void) {
#ifdef WT_HD_RUMBLE
    static const Uint8 pro_rest[10] = {0x10, 0, 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40};
    int changed = 0;
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < MAXDEV; i++) {     /* detach first: the bridge takes one pad of a kind */
        Dev *d = &g_dev[i];
        int want = d->used && !d->ignored && d->gp && d->slot == 0 && !is_steam_virtual_pad(d);
        if (want == d->hd || want != pass) continue;
        d->hd = want; changed = 1;
        if (!want) { if (d->gp) rh_detach(d->gp); continue; }
        /* a Switch Pro that SDL drives without its HID driver (no hidraw access on Linux) takes no raw packet: normal rumble */
        if (dev_vid(d) == 0x057e && dev_pid(d) == 0x2009 && !SDL_SendGamepadEffect(d->gp, pro_rest, sizeof pro_rest)) {
            say("nn::pad: \"%s\": no raw rumble packets (%s), normal rumble\n", d->name, SDL_GetError());
            continue;
        }
        rh_attach(d->gp);                         /* Steam Input's stand-ins and SDL's virtual pads are refused there */
    }
    if (changed) { memcpy(g_hd_v[0], g_hd_rest, sizeof g_hd_rest); memcpy(g_hd_v[1], g_hd_rest, sizeof g_hd_rest); InterlockedExchange64(&g_hd_at, 0); }   /* a new player 1 starts still */
#endif
}
static void dev_remove(Dev *d) {
    if (d->used && !d->ignored) {
        HD_DETACH(d);
        if (d->gp) { SDL_RumbleGamepad(d->gp, 0, 0, 0); SDL_CloseGamepad(d->gp); } else if (d->js) SDL_CloseJoystick(d->js);
        say("nn::pad: disconnected \"%s\" (player %d)\n", d->name, d->slot + 1);
    }
    memset(d, 0, sizeof *d);
}
static void reassign_all(void) {                  /* [players] changed in the file */
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) g_dev[i].slot = -1;
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) {
        g_dev[i].slot = assign_slot(&g_dev[i]);
        if (g_dev[i].slot >= 0) { remember(g_dev[i].guid, g_dev[i].slot); apply_player_index(&g_dev[i]); }
        say("nn::pad: \"%s\" -> player %d\n", g_dev[i].name, g_dev[i].slot + 1);
    }
}
#define RUMBLE_MIN_MS   40                        /* <= 25 Hz: avoids flooding synchronous HIDAPI Steam Deck USB EP0 rumble reports */
#define RUMBLE_SURGE_MS   12                      /* a big upward jump goes out sooner: a hit whose small ramp-in started the motors would else lose its peak in the 40 ms window */
#define RUMBLE_SURGE_STEP 8192                    /* ~12.5% of 65535 up on either motor */
#define RUMBLE_DEADBAND 512                       /* ~0.8% of 65535: skip tiny waveform jitter while motors are already running */
static int rumble_diff(Uint16 a, Uint16 b) { return a > b ? (int)(a - b) : (int)(b - a); }
static int rumble_surge(Uint16 rl, Uint16 rh, Uint16 prev_l, Uint16 prev_h) {
    return (int)rl - (int)prev_l >= RUMBLE_SURGE_STEP || (int)rh - (int)prev_h >= RUMBLE_SURGE_STEP;
}
static void dev_rumble_send(Dev *d, Uint16 rl, Uint16 rh, ULONGLONG now) {     /* lock held */
    d->rl = rl; d->rh = rh; d->rpend = 0; d->rsent = now;
    if (d->gp) SDL_RumbleGamepad(d->gp, rl, rh, rl || rh ? 30000 : 0);
    else if (d->js) SDL_RumbleJoystick(d->js, rl, rh, rl || rh ? 30000 : 0);
}
static void dev_rumble_flush(Dev *d, ULONGLONG now) {                          /* lock held */
    if (!d->rpend || (!d->gp && !d->js) || g_cfg.input == 1) return;
    Uint16 rl = d->rwant_l, rh = d->rwant_h;
    ULONGLONG dt = now >= d->rsent ? now - d->rsent : 0;
    if (dt < (rumble_surge(rl, rh, d->rl, d->rh) ? RUMBLE_SURGE_MS : RUMBLE_MIN_MS)) return;
    int active = rl || rh, was = d->rl || d->rh;
    if (!active && !was) { d->rpend = 0; return; }
    if (active && was && rumble_diff(rl, d->rl) < RUMBLE_DEADBAND && rumble_diff(rh, d->rh) < RUMBLE_DEADBAND) {
        if (dt > 20000) dev_rumble_send(d, rl, rh, now);
        else d->rpend = 0;
        return;
    }
    dev_rumble_send(d, rl, rh, now);
}
static uint64_t dev_buttons(const Dev *d);
static void hd_keepalive(void);
static void poll_devices(int scan_hotplug) {      /* lock held */
    ULONGLONG now = GetTickCount64();
    SDL_UpdateJoysticks();
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    int any_dev = 0;
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) { any_dev = 1; break; }
    if (scan_hotplug || !any_dev || now - g_last_scan_ms >= 250) {
        int n = 0;
        g_last_scan_ms = now;
        SDL_JoystickID *ids = SDL_GetJoysticks(&n);
        for (int i = 0; i < MAXDEV; i++) {
            int alive = 0;
            if (!g_dev[i].used) continue;
            for (int k = 0; k < n && ids; k++) if (ids[k] == g_dev[i].id) alive = 1;
            if (!alive) dev_remove(&g_dev[i]);
        }
        for (int k = 0; k < n && ids; k++) {
            int have = 0;
            for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && g_dev[i].id == ids[k]) have = 1;
            if (!have) dev_add(ids[k]);
        }
        SDL_free(ids);
        for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].slot < 0) {      /* a slot may have been freed */
            g_dev[i].slot = assign_slot(&g_dev[i]);
            if (g_dev[i].slot >= 0) { remember(g_dev[i].guid, g_dev[i].slot); apply_player_index(&g_dev[i]); say("nn::pad: \"%s\" -> player %d\n", g_dev[i].name, g_dev[i].slot + 1); }
        }
    }
    if (!slot_taken(0) && !g_cfg.pnone[0] && !g_cfg.pguid[0][0] && (g_kb_slot != 0 || g_kb_shared)) {
        if (!g_p1_empty) {
            g_p1_empty = 1;
            for (int i = 0; i < MAXDEV; i++) {
                Dev *d = &g_dev[i];
                if (d->used && !d->ignored && d->slot > 0 && !d->dropped) d->handover_btn = dev_buttons(d);
            }
        } else {
            for (int i = 0; i < MAXDEV; i++) {
                Dev *d = &g_dev[i];
                if (!d->used || d->ignored || d->slot <= 0 || d->dropped) continue;
                if (g_cfg.pguid[d->slot][0] && !_stricmp(g_cfg.pguid[d->slot], d->guid)) continue;      /* pinned to its slot */
                uint64_t btn = dev_buttons(d);
                uint64_t newly = btn & ~d->handover_btn;
                d->handover_btn = btn;
                if (!newly) continue;
                say("nn::pad: player 1 has no pad; \"%s\" pressed a button: player %d -> player 1\n", d->name, d->slot + 1);
                if (d->rl || d->rh) dev_rumble_send(d, 0, 0, now);
                d->rpend = 0;
                d->slot = 0; remember(d->guid, 0); apply_player_index(d);
                g_p1_empty = 0;
                break;
            }
        }
    } else {
        g_p1_empty = 0;
    }
    hd_sync();
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) dev_rumble_flush(&g_dev[i], now);
}
static void check_config(int force) {             /* lock held */
    ULONGLONG now = GetTickCount64();
    if (!force && now - g_last_cfg_check < 1000) return;
    g_last_cfg_check = now;
    ULONGLONG mt = file_mtime(g_cfg.path);
    if (!mt || mt == g_cfg.mtime) return;
    char before[8][40]; int bn[8];
    memcpy(before, g_cfg.pguid, sizeof before); memcpy(bn, g_cfg.pnone, sizeof bn);
    cfg_load(0);
    say("nn::pad: %s changed, reloaded\n", g_cfg.path);
#ifdef WT_HD_RUMBLE
    rh_set_enabled(g_cfg.hd);
#endif
    if (memcmp(before, g_cfg.pguid, sizeof before) || memcmp(bn, g_cfg.pnone, sizeof bn)) { reassign_all(); hd_sync(); }
}

int nnpad_init(void) {
    lock();
    if (g_inited) { unlock(); return g_sdl_ok; }
    g_inited = 1;
    g_init_ms = GetTickCount64();
    QueryPerformanceFrequency(&g_qpf);
    cfg_load(1);
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");     /* the game's own focus rule decides (nnhid.c devices_live) */
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS)) { printf("nn::pad: SDL_Init failed: %s\n", SDL_GetError()); unlock(); return 0; }
    SDL_SetJoystickEventsEnabled(false); SDL_SetGamepadEventsEnabled(false);       /* state is read directly; events would only fill a queue */
    g_sdl_ok = 1;
#ifdef WT_HD_RUMBLE
    rh_set_switch_gen(1);                         /* a Switch 1 game's amplitudes and frequencies */
    rh_set_enabled(g_cfg.hd);
#endif
    poll_devices(1);
    say("nn::pad: SDL %d.%d.%d ready (no video); %s\n", SDL_GetVersion() / 1000000, SDL_GetVersion() / 1000 % 1000, SDL_GetVersion() % 1000, g_cfg.path);
    unlock();
    return 1;
}
void nnpad_poll(int force) {
    LARGE_INTEGER t;
    if (!g_sdl_ok) return;
    QueryPerformanceCounter(&t);
    if (!force && (t.QuadPart - g_last_poll.QuadPart) * 250 < g_qpf.QuadPart) return;      /* 4 ms (250 Hz): matches Steam Deck HID cadence and cuts SDL_UpdateJoysticks contention */
    lock();
    g_last_poll = t;
    if (g_cfg.input != 1) poll_devices(force);
    check_config(force);
    unlock();
    hd_keepalive();
}

/* ================================================================ state */
static float src_val(const Dev *d, Src s) {
    int rawdev = s.raw || !d->gp;
    switch (s.kind) {
    case SK_BTN: return rawdev ? SDL_GetJoystickButton(d->js, s.idx) : SDL_GetGamepadButton(d->gp, (SDL_GamepadButton)s.idx);
    case SK_HAT: return (SDL_GetJoystickHat(d->js, s.idx >> 4) & (s.idx & 15)) != 0;
    case SK_AXP: case SK_AXN: case SK_AXF: {
        Sint16 r = rawdev ? SDL_GetJoystickAxis(d->js, s.idx) : SDL_GetGamepadAxis(d->gp, (SDL_GamepadAxis)s.idx);
        float v = r >= 0 ? r / 32767.0f : r / 32768.0f;
        return s.kind == SK_AXP ? (v > 0 ? v : 0) : s.kind == SK_AXN ? (v < 0 ? -v : 0) : v;
    }
    }
    return 0;
}
static Src mk(int kind, int idx, int raw) { Src s; s.kind = (unsigned char)kind; s.raw = (unsigned char)raw; s.idx = (short)idx; return s; }
static int def_map(const Dev *d, int labels, int b, Src *o) {          /* the built-in default sources of a Pro button */
    int n = 0;
    if (d->gp) {
        static const int face[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH};
        static const int pos[4] = {1, 0, 3, 2};                         /* south -> B, east -> A, west -> Y, north -> X */
        for (int i = 0; i < 4; i++) {
            int target = pos[i];
            if (labels) {      /* [Recomps#1] finding 148: a PlayStation pad's symbols count as the letters in their place on an Xbox pad (Cross = A) */
                SDL_GamepadButtonLabel l = SDL_GetGamepadButtonLabel(d->gp, (SDL_GamepadButton)face[i]);
                target = l == SDL_GAMEPAD_BUTTON_LABEL_A || l == SDL_GAMEPAD_BUTTON_LABEL_CROSS ? 0 : l == SDL_GAMEPAD_BUTTON_LABEL_B || l == SDL_GAMEPAD_BUTTON_LABEL_CIRCLE ? 1
                       : l == SDL_GAMEPAD_BUTTON_LABEL_X || l == SDL_GAMEPAD_BUTTON_LABEL_SQUARE ? 2 : l == SDL_GAMEPAD_BUTTON_LABEL_Y || l == SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE ? 3 : pos[i];
            }
            if (target == b) o[n++] = mk(SK_BTN, face[i], 0);
        }
        switch (b) {
        case 4: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_LEFT_STICK, 0); break;
        case 5: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_RIGHT_STICK, 0); break;
        case 6: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 0); break;
        case 7: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 0); break;
        case 8: o[n++] = mk(SK_AXP, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0); break;
        case 9: o[n++] = mk(SK_AXP, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0); break;
        case 10: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_START, 0); break;
        case 11: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_BACK, 0); break;
        case 12: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0); break;
        case 13: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_UP, 0); break;
        case 14: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0); break;
        case 15: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0); break;
        }
        return n;
    }
    {   /* an unmapped joystick: buttons in the usual DirectInput order, hat 0 = d-pad (a guess; --pad-map fixes it) */
        static const signed char btn[12] = {1, 0, 3, 2, 6, 7, 8, 9, 11, 10, 4, 5};      /* raw button k acts as Pro button btn[k]... inverted below */
        for (int k = 0; k < 12; k++) if (btn[k] == b) o[n++] = mk(SK_BTN, k, 1);
        if (b >= 12) o[n++] = mk(SK_HAT, b == 12 ? 8 : b == 13 ? 1 : b == 14 ? 2 : 4, 1);
        return n;
    }
}
static int stick_src(const Dev *d, int i, Src *s) {
    const DevCfg *c = dev_cfg(d);
    if (c && c->has_axis[i]) { *s = c->axis[i]; return 1; }
    *s = d->gp ? mk(SK_AXF, i, 0) : mk(SK_AXF, i, 1);
    if (!d->gp && i >= 2 && d->naxes >= 6) *s = mk(SK_AXF, i == 2 ? 2 : 3, 1);
    return d->gp || d->naxes > i;
}
static void sensors(const Dev *d, NnPadState *o) {
    float a[3], g[3];
    o->accel[2] = -1.0f;
    if (!d->gp || !d->has_accel || !d->has_gyro) return;
    if (!SDL_GetGamepadSensorData(d->gp, SDL_SENSOR_ACCEL, a, 3) || !SDL_GetGamepadSensorData(d->gp, SDL_SENSOR_GYRO, g, 3)) return;
    /* SDL: x right, y up, z towards the viewer, gravity reads +z when the pad lies face up. The record at rest of nnhid.c is (0, 0, -1)
     * for a pad lying face up, so the Nintendo frame is taken as SDL's turned 180 degrees about y: (x, y, z) -> (-x, y, -z). */
    o->has_motion = 1;
    o->accel[0] = -a[0] / SDL_STANDARD_GRAVITY; o->accel[1] = a[1] / SDL_STANDARD_GRAVITY; o->accel[2] = -a[2] / SDL_STANDARD_GRAVITY;
    o->gyro[0] = -g[0] / 6.2831853f; o->gyro[1] = g[1] / 6.2831853f; o->gyro[2] = -g[2] / 6.2831853f;
}
static uint64_t dev_buttons(const Dev *d) {               /* lock held */
    float trig = EFF(d, trig);
    const DevCfg *dc = dev_cfg(d);
    int labels = eff_layout(d);
    uint64_t buttons = 0;
    for (int b = 0; b < 16; b++) {
        Src s[4]; int n;
        if (dc && dc->nmap[b] >= 0) { n = dc->nmap[b]; memcpy(s, dc->map[b], sizeof s); } else n = def_map(d, labels, b, s);
        for (int k = 0; k < n; k++) {
            float x = src_val(d, s[k]);
            int axis = s[k].kind == SK_AXP || s[k].kind == SK_AXN || s[k].kind == SK_AXF;
            float thr = axis && (b == 8 || b == 9 || (!s[k].raw && s[k].idx >= 4)) ? trig : 0.5f;
            if (x > 0 && x >= thr) buttons |= 1ull << b;
        }
    }
    return buttons;
}
static void dev_state(Dev *d, NnPadState *o) {            /* lock held */
    float dz = EFF(d, dz), outer = EFF(d, outer);
    const DevCfg *dc = dev_cfg(d);
    float v[4];
    memset(o, 0, sizeof *o);
    o->wired = !d->wireless;
    o->buttons = dev_buttons(d);
    for (int i = 0; i < 4; i++) {
        Src s;
        v[i] = stick_src(d, i, &s) ? src_val(d, s) : 0;
        /* [witchtime] an unmapped joystick's axis drives a stick only once it has been near the centre: a mouse receiver that
         * presents itself as a joystick (a Swiftpoint Z3: five axes resting at -32768) otherwise held both sticks pushed */
        if (!d->gp) { if (fabsf(v[i]) < 0.25f) d->armed |= 1 << i; if (!(d->armed >> i & 1)) v[i] = 0; }
        if (i & 1) v[i] = -v[i];                             /* SDL: down is positive; the Npad: up is positive */
        if (dc && dc->inv[i]) v[i] = -v[i];
        if (v[i] > 1) v[i] = 1; if (v[i] < -1) v[i] = -1;
    }
    for (int st = 0; st < 2; st++) {
        float x = v[st * 2], y = v[st * 2 + 1], m = sqrtf(x * x + y * y), k = 0;
        int *px = st ? &o->rx : &o->lx, *py = st ? &o->ry : &o->ly;
        if (m > dz && m > 0) {
            float mm = (m - dz) / (outer > dz + 0.01f ? outer - dz : 0.01f);
            k = (mm > 1 ? 1 : mm) / m;
        }
        *px = (int)(x * k * 32767.0f + (x * k >= 0 ? 0.5f : -0.5f)); *py = (int)(y * k * 32767.0f + (y * k >= 0 ? 0.5f : -0.5f));
    }
    sensors(d, o);
}
static Dev *dev_of(int player) { for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].slot == player) return &g_dev[i]; return NULL; }

int nnpad_present(int player) {
    int r = 0;
    if (!g_sdl_ok || player < 0 || player > 7) return 0;
    nnpad_poll(0);
    lock();
    if (g_cfg.input != 1) {          /* [Recomps#1] input = keyboard: no pads (config reload still runs above) */
        Dev *d = dev_of(player);
        if (d && d->dropped) { NnPadState s; dev_state(d, &s); if (s.buttons) d->dropped = 0; }
        r = d && !d->dropped;
    }
    unlock();
    return r;
}
int nnpad_get(int player, NnPadState *out) {
    int r = 0;
    if (!g_sdl_ok || player < 0 || player > 7) return 0;
    nnpad_poll(0);
    lock();
    if (g_cfg.input != 1) {          /* [Recomps#1] input = keyboard (config reload still runs above) */
        Dev *d = dev_of(player);
        if (d && !d->dropped) { dev_state(d, out); r = 1; }
    }
    unlock();
    return r;
}
void nnpad_disconnect(int player) {
    Dev *d;
    lock();
    if ((d = dev_of(player)) != NULL) { d->dropped = 1; if (d->gp) SDL_RumbleGamepad(d->gp, 0, 0, 0); d->rl = d->rh = 0; d->rpend = 0; }
    unlock();
}
#ifdef WT_HD_RUMBLE
/* what the bridge asks of its host */
void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); if (!g_quiet) { vprintf(fmt, ap); printf("\n"); } va_end(ap); }
int64_t hos_now_ns(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (int64_t)(t.QuadPart / g_qpf.QuadPart * 1000000000LL + t.QuadPart % g_qpf.QuadPart * 1000000000LL / g_qpf.QuadPart); }
int hos_sdl_init(uint32_t subsystems) {
    bool plat_audio_init(void);                   /* plat_audio_sdl.c: on Linux PulseAudio first (issue 235), as the game's sound */
    if ((subsystems & SDL_INIT_AUDIO) && !SDL_WasInit(SDL_INIT_AUDIO) && !plat_audio_init()) return 0;
    return SDL_InitSubSystem(subsystems) ? 1 : 0;
}
static int hd_on(void) {                          /* lock held: player 1's pad is RenHDrum's and may rumble */
    Dev *d = dev_of(0);
    return d && d->hd && !d->dropped && eff_rumble(d) && g_cfg.input != 1;
}
#endif
/* [witchtime] #389: one handle's whole value {ampLow, freqLow, ampHigh, freqHigh} (NULL = rest) for RenHDrum. The game
 * sends a value when it changes; the bridge rests a side after 250 ms without one, so nnpad_poll repeats it. */
void nnpad_hd_rumble(int player, int side, const float *v) {
#ifdef WT_HD_RUMBLE
    if (!g_sdl_ok || player != 0 || side < 0 || side > 1) return;
    lock();
    hd_send_locked(side, v && hd_on() ? v : g_hd_rest);
    InterlockedExchange64(&g_hd_at, hos_now_ns());
    unlock();
#else
    (void)player; (void)side; (void)v;
#endif
}
static void hd_keepalive(void) {                  /* lock not held */
#ifdef WT_HD_RUMBLE
    int64_t now = hos_now_ns(), at = InterlockedCompareExchange64(&g_hd_at, 0, 0);
    if (!at || now - at < 100000000LL) return;    /* every 100 ms, well inside the bridge's 250 */
    lock();
    if (InterlockedCompareExchange64(&g_hd_at, 0, 0) == at) {     /* nothing newer came meanwhile */
        float v[2][4];
        memcpy(v, g_hd_v, sizeof v);
        if (!hd_on()) memcpy(v[0], g_hd_rest, sizeof g_hd_rest), memcpy(v[1], g_hd_rest, sizeof g_hd_rest);   /* unplugged, dropped, rumble off */
        hd_send_locked(0, v[0]); hd_send_locked(1, v[1]);
        InterlockedExchange64(&g_hd_at, v[0][0] > 0 || v[0][2] > 0 || v[1][0] > 0 || v[1][2] > 0 ? now : 0);   /* resting: nothing to hold */
    }
    unlock();
#endif
}
void nnpad_shutdown(void) {                       /* a normal quit or a program switch: motors, speaker and triggers released */
#ifdef WT_HD_RUMBLE
    rh_shutdown();
#endif
}
void nnpad_rumble(int player, float low, float high) {
    Dev *d;
    if (!g_sdl_ok || player < 0 || player > 7) return;
    lock();
    if ((d = dev_of(player)) != NULL && (d->gp || d->js) && g_cfg.input != 1) {        /* [Recomps#1] input = keyboard: pads stay still */
        float s = eff_rumble(d) && !HD_ACTIVE(d) ? EFF(d, rstr) : 0.0f;       /* #389: RenHDrum plays this pad */
        float l = low * s, h = high * s;
        Uint16 rl = (Uint16)(l >= 1 ? 65535 : l <= 0 ? 0 : (int)(l * 65535.0f)), rh = (Uint16)(h >= 1 ? 65535 : h <= 0 ? 0 : (int)(h * 65535.0f));
        ULONGLONG now = GetTickCount64(), dt = now >= d->rsent ? now - d->rsent : 0;
        int active = rl || rh, was = d->rl || d->rh;
        if (!active) {
            d->rpend = 0;
            if (was) dev_rumble_send(d, 0, 0, now);                                    /* stop immediately */
        } else if (!was || dt > 20000) {
            dev_rumble_send(d, rl, rh, now);                                           /* start from rest or keep-alive immediately */
        } else if (dt >= RUMBLE_MIN_MS || (dt >= RUMBLE_SURGE_MS && rumble_surge(rl, rh, d->rl, d->rh))) {
            if (rumble_diff(rl, d->rl) >= RUMBLE_DEADBAND || rumble_diff(rh, d->rh) >= RUMBLE_DEADBAND)
                dev_rumble_send(d, rl, rh, now);
            else d->rpend = 0;
        } else {
            d->rwant_l = rl; d->rwant_h = rh; d->rpend = 1;                            /* coalesce rapid HD-rumble updates until the window elapses */
        }
    }
    unlock();
}

/* ================================================================ keyboard */
static int env_kb(void) { const char *k = getenv("WT_KEYBOARD_PLAYER"); return k && k[0] ? atoi(k) : -1; }   /* -1 unset; 0 none; 1..8 */
int nnpad_keyboard_player(void) {
    int r;
    lock();
    if (g_kb_slot == -3) {
        int e = env_kb();
        if (!g_cfg.path[0]) cfg_load(1);
        if (e >= 0) g_kb_slot = e == 0 ? -1 : e <= 8 ? e - 1 : -1;
        else if (g_cfg.input == 2) g_kb_slot = -1;                /* [Recomps#1] input = controller: no keyboard, no mouse camera */
        else if (g_cfg.kb_player == -1) g_kb_slot = -1;
        else if (g_cfg.kb_player >= 0) { g_kb_slot = g_cfg.kb_player; g_kb_shared = 1; }
        else { g_kb_slot = 0; g_kb_shared = 1; }
        /* [Recomps#1] auto = player 1, merged with player 1's pad (and a 1..8 player merges with that player's pad, as the
         * file says). Upstream gave auto the first slot no pad had at start: with a pad connected that was player 2, which
         * Bayonetta 2, a one-player game, never reads (keys did nothing). Pads keep taking the keyboard's slot (g_kb_shared),
         * so the 1.5 s wait for late pads before choosing the keyboard's slot is gone too. */
        if (g_kb_slot >= 0) say("nn::pad: keyboard = player %d\n", g_kb_slot + 1); else say("nn::pad: keyboard = nobody\n");
    }
    r = g_kb_slot;
    unlock();
    return r;
}
int nnpad_mouse_cfg(float *sens, int *invert) {      /* [Recomps#1] mouse_camera on? (+ its sensitivity, invert-y) */
    if (!g_inited) { lock(); if (!g_cfg.path[0]) { cfg_load(1); } unlock(); }
    if (sens) *sens = g_cfg.mouse_sens > 0 ? g_cfg.mouse_sens : 1.0f;
    if (invert) *invert = g_cfg.mouse_inv;
    return g_cfg.mouse_cam;
}
int nnpad_mouse_spin(void) {                         /* [witchtime] #194: [keyboard] mouse_spin on? */
    if (!g_inited) { lock(); if (!g_cfg.path[0]) { cfg_load(1); } unlock(); }
    return g_cfg.mouse_spin;
}
/* [Recomps#1] button_prompts of [general] -> 1 switch, 2 playstation, 3 xbox, 4 keyboard. auto: the keyboard when it was used
 * last, else the SDL gamepad type of player 1's pad (else of the first pad) at the moment of the call, the keyboard without
 * one. prompts.c asks all the time; nnfs.c once, when it sets up the RomFS mods at the first file access. Scripted runs (WT_SEQ) and the XInput backend never read pads, so auto means switch there. */
/* [witchtime] the PC settings panel (pcmenu.c): [general] button_prompts, as written in the file; a set keeps every other line
 * and counts at once. 0 = not written. */
const char *nnpad_prompts_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); const char *s = g_prompts_name[g_cfg.prompts]; unlock();
    return s;
}
static int cfg_section_key_set(const char *section, const char *key, const char *val) {      /* lock held */
    if (!g_cfg.path[0]) cfg_load(1);
    size_t len = 0, done = 0, kn = strlen(key), sn = strlen(section);
    char *b = read_file(g_cfg.path, &len), tmp[MAX_PATH + 8];
    const char *eol = (b && strstr(b, "\r\n")) ? "\r\n" : "\n";
    int in_sect = 0;
    snprintf(tmp, sizeof tmp, "%s.tmp", g_cfg.path);
    FILE *f = fopen(tmp, "wb");
    int ok = f != NULL;
    for (size_t s = 0; f && b && s < len; ) {
        size_t e = s, k = s;
        while (e < len && b[e] != '\n') e++;
        if (e < len) e++;
        if (s == 0 && len >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF) k = 3;      /* UTF-8 BOM, as cfg_parse skips it */
        while (k < e && (b[k] == ' ' || b[k] == '\t')) k++;
        if (k < e && b[k] == '[') {
            if (in_sect && !done) { fprintf(f, "%s = %s%s", key, val, eol); done = 1; }
            size_t p = k + 1;
            while (p < e && (b[p] == ' ' || b[p] == '\t')) p++;
            size_t q = p;
            while (q < e && b[q] != ']' && b[q] != '\r' && b[q] != '\n') q++;
            while (q > p && (b[q - 1] == ' ' || b[q - 1] == '\t')) q--;
            in_sect = (q - p == sn && !_strnicmp(b + p, section, sn));
            fwrite(b + s, 1, e - s, f);
        } else if (in_sect && !done && k < e && b[k] != ';' && b[k] != '#' && e - k > kn &&
                   !_strnicmp(b + k, key, kn) && (b[k + kn] == ' ' || b[k + kn] == '\t' || b[k + kn] == '=')) {
            fprintf(f, "%s = %s%s", key, val, b[e - 1] != '\n' ? "" : e - s > 1 && b[e - 2] == '\r' ? "\r\n" : "\n");
            done = 1;
        } else fwrite(b + s, 1, e - s, f);
        s = e;
    }
    int need_nl = len > 0 && b && b[len - 1] != '\n';
    free(b);
    if (f) {
        if (!done) {
            if (need_nl) fputs(eol, f);
            if (in_sect) fprintf(f, "%s = %s%s", key, val, eol);
            else fprintf(f, "%s[%s]%s%s = %s%s", eol, section, eol, key, val, eol);
        }
        ok = !fclose(f);
    }
    if (ok) ok = MoveFileExA(tmp, g_cfg.path, MOVEFILE_REPLACE_EXISTING) != 0;
    if (ok) g_cfg.mtime = file_mtime(g_cfg.path);
    if (!ok) DeleteFileA(tmp);
    return ok;
}
static int cfg_key_set(const char *key, const char *val) { return cfg_section_key_set("general", key, val); }
int nnpad_prompts_set(const char *val) {
    lock();
    int ok = cfg_key_set("button_prompts", val);
    if (ok) g_cfg.prompts = prompts_value(val);
    unlock();
    return ok;
}
/* [witchtime] swap_confirm, the same way */
const char *nnpad_menu_swap_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); const char *s = g_cfg.menu_swap ? "on" : "off"; unlock();
    return s;
}
int nnpad_menu_swap_set(const char *val) {
    lock();
    int ok = cfg_key_set("swap_confirm", val);
    if (ok) g_cfg.menu_swap = !_stricmp(val, "on");
    unlock();
    return ok;
}
/* [witchtime] layout (face buttons), the same way */
const char *nnpad_layout_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); int l = g_cfg.def.layout; unlock();
    return l == 1 ? "labels" : l == 2 ? "auto" : "positional";
}
int nnpad_layout_set(const char *val) {
    lock();
    int ok = cfg_key_set("layout", val);
    if (ok) g_cfg.def.layout = !_stricmp(val, "labels") ? 1 : !_stricmp(val, "auto") ? 2 : 0;
    unlock();
    return ok;
}
/* [witchtime] deadzone ([general] stick dead zone), the same way; a [device] deadzone still wins for its pad */
const char *nnpad_deadzone_setting(void) {
    static char buf[16];
    lock();
    if (!g_cfg.path[0]) cfg_load(1);
    float dz = g_cfg.def.dz;
    if (fabsf(dz * 100.0f - roundf(dz * 100.0f)) < 1e-3f) snprintf(buf, sizeof buf, "%.2f", dz);
    else snprintf(buf, sizeof buf, "%.4g", (double)dz);
    unlock();
    return buf;
}
int nnpad_deadzone_set(const char *val) {
    if (!val || !val[0]) return 0;
    char *e = NULL;
    float dz = strtof(val, &e);
    if (e == val || *e || !isfinite(dz) || dz < 0.0f || dz > 0.90f) return 0;
    lock();
    int ok = cfg_key_set("deadzone", val);
    if (ok) g_cfg.def.dz = dz;
    unlock();
    return ok;
}
/* [witchtime] #194: [keyboard] mouse_spin, the same way */
const char *nnpad_mouse_spin_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); const char *s = g_cfg.mouse_spin ? "on" : "off"; unlock();
    return s;
}
int nnpad_mouse_spin_set(const char *val) {
    int on = parse_bool(val);
    lock();
    int ok = cfg_section_key_set("keyboard", "mouse_spin", on ? "on" : "off");
    if (ok) g_cfg.mouse_spin = on;
    unlock();
    return ok;
}
/* [witchtime] the layouts (rebind.h). ch: 0 Bayonetta, 1 Viola. get: 1 and the layout, 0 = the game's control type. set: NULL = that */
int nnpad_bind_get(int ch, unsigned char *out) {
    lock(); if (!g_cfg.path[0]) cfg_load(1);
    int on = g_cfg.bind_on[ch];
    if (on) memcpy(out, g_cfg.bind[ch], 16);
    unlock();
    return on;
}
int nnpad_bind_set(int ch, const unsigned char *b) {
    char v[16 * 8] = "game";
    if (b) { v[0] = 0; for (int i = 0; i < 16; i++) { if (i) strcat(v, " "); strcat(v, g_pro[b[i]]); } }
    lock();
    int ok = cfg_key_set(ch ? "bind_viola" : "bind_bayonetta", v);
    if (ok) { g_cfg.bind_on[ch] = b != NULL; if (b) memcpy(g_cfg.bind[ch], b, 16); }
    unlock();
    return ok;
}
static volatile int g_prompts_kb;                    /* the last device player 1 used was the keyboard */
void nnpad_prompts_used(int keyboard) { g_prompts_kb = keyboard; }
int nnpad_bind_live(void) { return !g_prompts_kb; }  /* the layouts are the pads'; the keyboard has [keyboard] */
/* swap_confirm in force: only for a pad, or Enter would go back and the keyboard's prompts (its keys, on the A and B pictures) would lie */
int nnpad_menu_swapped(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); int on = g_cfg.menu_swap; unlock();
    return on && nnpad_button_prompts() != 4;
}
int nnpad_button_prompts(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); int p = g_cfg.prompts, kb_only = g_cfg.input == 1; unlock();
    if (p) return p;
    if (kb_only || g_prompts_kb) return 4;
    const char *seq = getenv("WT_SEQ"), *backend = getenv("WT_PAD_BACKEND");
    if ((seq && seq[0]) || (backend && !_stricmp(backend, "xinput")) || !nnpad_init()) return 1;
    lock();
    const Dev *best = NULL;
    for (int i = 0; i < MAXDEV; i++) {
        const Dev *d = &g_dev[i];
        if (!d->used || d->ignored || !d->gp) continue;
        if (d->slot == 0) { best = d; break; }
        if (!best) best = d;
    }
    int t = best ? best->gtype : SDL_GAMEPAD_TYPE_UNKNOWN;
    SDL_GamepadButtonLabel south = best ? SDL_GetGamepadButtonLabel(best->gp, SDL_GAMEPAD_BUTTON_SOUTH) : SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    unlock();
    switch (t) {
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return 2;
    case SDL_GAMEPAD_TYPE_XBOX360: case SDL_GAMEPAD_TYPE_XBOXONE: return 3;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
    case SDL_GAMEPAD_TYPE_GAMECUBE: return 1;
    default:
        if (!best) {      /* [witchtime] no pad seen yet (one can connect late): RecompLauncher's word for the one plugged in */
            const char *rl = getenv("RECOMPLAUNCHER_PAD");
            if (rl && !_stricmp(rl, "playstation")) return 2;
            if (rl && !_stricmp(rl, "xbox")) return 3;
            return nnpad_keyboard_player() < 0 ? 1 : 4;      /* no pad: the keyboard is what there is, if it is on */
        }
        if (south == SDL_GAMEPAD_BUTTON_LABEL_CROSS) return 2;
        if (south == SDL_GAMEPAD_BUTTON_LABEL_A) return 3;         /* Steam Deck, Steam Virtual Gamepad and generic A-south pads */
        return 1;
    }
}
/* [Recomps#1] finding 148: do player 1's face buttons go by printed letter, A being the bottom button (Xbox A, PlayStation
 * Cross)? Then the PlayStation / Xbox prompt mod's pictures of A and B, and of X and Y, change places (nnfs.c). Asked of
 * what really drives Pro A on player 1's pad (else the first pad): its [device] map.A, else the default of its layout
 * (def_map): the bottom button = by letter, the right one = by position. Without a pad (scripted runs, XInput) [general]
 * layout. At the moment of the call (nnfs.c, the first file access). */
int nnpad_prompts_by_letter(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); int def = g_cfg.def.layout == 1; unlock();
    const char *seq = getenv("WT_SEQ"), *backend = getenv("WT_PAD_BACKEND");
    if ((seq && seq[0]) || (backend && !_stricmp(backend, "xinput")) || !nnpad_init()) return def;
    lock();
    const Dev *best = NULL;
    for (int i = 0; i < MAXDEV; i++) {
        const Dev *d = &g_dev[i];
        if (!d->used || d->ignored || !d->gp) continue;
        if (d->slot == 0) { best = d; break; }
        if (!best) best = d;
    }
    int r = def;
    if (best) {
        const DevCfg *dc = dev_cfg(best);
        Src s[4];
        int n, south = 0, east = 0;
        if (dc && dc->nmap[0] >= 0) { n = dc->nmap[0]; memcpy(s, dc->map[0], sizeof s); } else n = def_map(best, eff_layout(best), 0, s);
        for (int k = 0; k < n; k++) if (s[k].kind == SK_BTN && !s[k].raw) { south |= s[k].idx == SDL_GAMEPAD_BUTTON_SOUTH; east |= s[k].idx == SDL_GAMEPAD_BUTTON_EAST; }
        r = south && !east;
    }
    unlock();
    return r;
}
int nnpad_kb_vk(int idx) {
    if (!g_inited) { lock(); if (!g_cfg.path[0]) { cfg_load(1); } unlock(); }
    return idx >= 0 && idx < KB_N ? g_cfg.kb_vk[idx] : 0;
}
int nnpad_kb_default_vk(int idx) { return idx >= 0 && idx < KB_N ? g_kb_default[idx] : 0; }
static void vk_ini_name(int vk, char *out, size_t cap) {
    vk &= 0xff;
    if (!vk) { snprintf(out, cap, "none"); return; }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(out, cap, "%c", vk); return; }
    switch (vk) {
    case VK_LBUTTON:  snprintf(out, cap, "MOUSE1"); return;
    case VK_RBUTTON:  snprintf(out, cap, "MOUSE2"); return;
    case VK_MBUTTON:  snprintf(out, cap, "MOUSE3"); return;
    case VK_XBUTTON1: snprintf(out, cap, "MOUSE4"); return;
    case VK_XBUTTON2: snprintf(out, cap, "MOUSE5"); return;
    case VK_LEFT:     snprintf(out, cap, "LEFT"); return;
    case VK_UP:       snprintf(out, cap, "UP"); return;
    case VK_RIGHT:    snprintf(out, cap, "RIGHT"); return;
    case VK_DOWN:     snprintf(out, cap, "DOWN"); return;
    case VK_RETURN:   snprintf(out, cap, "ENTER"); return;
    case VK_BACK:     snprintf(out, cap, "BACKSPACE"); return;
    case VK_SPACE:    snprintf(out, cap, "SPACE"); return;
    case VK_TAB:      snprintf(out, cap, "TAB"); return;
    case VK_ESCAPE:   snprintf(out, cap, "ESC"); return;
    case VK_SHIFT:    snprintf(out, cap, "SHIFT"); return;
    case VK_CONTROL:  snprintf(out, cap, "CTRL"); return;
    case VK_MENU:     snprintf(out, cap, "ALT"); return;
    case VK_LSHIFT:   snprintf(out, cap, "LSHIFT"); return;
    case VK_RSHIFT:   snprintf(out, cap, "RSHIFT"); return;
    case VK_LCONTROL: snprintf(out, cap, "LCTRL"); return;
    case VK_RCONTROL: snprintf(out, cap, "RCTRL"); return;
    case VK_LMENU:    snprintf(out, cap, "LALT"); return;
    case VK_RMENU:    snprintf(out, cap, "RALT"); return;
    default:
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9) { snprintf(out, cap, "NUM%d", vk - VK_NUMPAD0); return; }
        if (vk >= VK_F1 && vk <= VK_F1 + 11) { snprintf(out, cap, "F%d", vk - VK_F1 + 1); return; }
        snprintf(out, cap, "0x%02X", vk);
        return;
    }
}
static int kb_set_locked(int idx, int vk_packed) {      /* lock held */
    int k1 = vk_packed & 0xff, k2 = (vk_packed >> 8) & 0xff;
    if (!k1 && k2) { k1 = k2; k2 = 0; }
    if (k1 && k1 == k2) k2 = 0;
    char s1[16], s2[16], val[40];
    if (!k1) snprintf(val, sizeof val, "none");
    else if (!k2) { vk_ini_name(k1, s1, sizeof s1); snprintf(val, sizeof val, "%s", s1); }
    else { vk_ini_name(k1, s1, sizeof s1); vk_ini_name(k2, s2, sizeof s2); snprintf(val, sizeof val, "%s, %s", s1, s2); }
    int ok = cfg_section_key_set("keyboard", g_kbn[idx], val);
    if (ok) g_cfg.kb_vk[idx] = k1 | (k2 << 8);
    return ok;
}
int nnpad_kb_set(int idx, int vk_packed) {
    if (idx < 0 || idx >= KB_N) return 0;
    lock();
    int ok = kb_set_locked(idx, vk_packed);
    unlock();
    return ok;
}
int nnpad_mouse_cam_set(const char *val) {
    int on = !_stricmp(val, "stick") ? 2 : parse_bool(val);
    lock();
    int ok = cfg_section_key_set("keyboard", "mouse_camera", on == 2 ? "stick" : on ? "on" : "off");
    if (ok) g_cfg.mouse_cam = on;
    unlock();
    return ok;
}
int nnpad_mouse_sens_set(const char *val) {
    float v = (float)atof(val);
    if (!(v > 0.01f && v <= 20.0f)) return 0;
    lock();
    int ok = cfg_section_key_set("keyboard", "mouse_sensitivity", val);
    if (ok) g_cfg.mouse_sens = v;
    unlock();
    return ok;
}
int nnpad_mouse_inv_set(const char *val) {
    int on = parse_bool(val);
    lock();
    int ok = cfg_section_key_set("keyboard", "mouse_invert_y", on ? "on" : "off");
    if (ok) g_cfg.mouse_inv = on;
    unlock();
    return ok;
}
int nnpad_kb_is_default(void) {
    lock();
    if (!g_cfg.path[0]) cfg_load(1);
    int def = g_cfg.mouse_cam == 1 && !g_cfg.mouse_inv && fabsf(g_cfg.mouse_sens - 1.0f) < 0.01f && g_cfg.mouse_spin == 1;
    for (int i = 0; def && i < KB_N; i++) if (g_cfg.kb_vk[i] != g_kb_default[i]) def = 0;
    unlock();
    return def;
}
int nnpad_kb_reset(void) {
    lock();
    int ok = 1;
    for (int i = 0; i < KB_N && ok; i++) ok = kb_set_locked(i, g_kb_default[i]);
    if (ok) { ok = cfg_section_key_set("keyboard", "mouse_camera", "on"); if (ok) g_cfg.mouse_cam = 1; }
    if (ok) { ok = cfg_section_key_set("keyboard", "mouse_sensitivity", "1.0"); if (ok) g_cfg.mouse_sens = 1.0f; }
    if (ok) { ok = cfg_section_key_set("keyboard", "mouse_invert_y", "off"); if (ok) g_cfg.mouse_inv = 0; }
    if (ok) { ok = cfg_section_key_set("keyboard", "mouse_spin", "on"); if (ok) g_cfg.mouse_spin = 1; }
    unlock();
    return ok;
}
int nnpad_key_vk(const char *name) { return parse_vk1(name); }

/* ================================================================ tools: --pad-test, --pad-map */
static int active_sources(const Dev *d, char out[][24], int max) {
    int n = 0;
    Src s;
    if (d->gp) {
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT && i < 26 && n < max; i++) if (SDL_GetGamepadButton(d->gp, (SDL_GamepadButton)i)) { s = mk(SK_BTN, i, 0); src_name(s, out[n++], 24); }
        for (int i = 0; i < 6 && n < max; i++) for (int sg = 0; sg < 2; sg++) {
            s = mk(i >= 4 ? SK_AXP : sg ? SK_AXN : SK_AXP, i, 0);
            if (i >= 4 && sg) continue;
            if (src_val(d, s) >= 0.5f && n < max) src_name(s, out[n++], 24);
        }
    } else {
        for (int i = 0; i < d->nbtn && n < max; i++) if (SDL_GetJoystickButton(d->js, i)) { s = mk(SK_BTN, i, 1); src_name(s, out[n++], 24); }
        for (int h = 0; h < d->nhats; h++) for (int k = 0; k < 4 && n < max; k++) { s = mk(SK_HAT, h << 4 | 1 << k, 1); if (src_val(d, s) > 0) src_name(s, out[n++], 24); }
        for (int i = 0; i < d->naxes; i++) for (int sg = 0; sg < 2 && n < max; sg++) { s = mk(sg ? SK_AXN : SK_AXP, i, 1); if (src_val(d, s) >= 0.6f) src_name(s, out[n++], 24); }
    }
    return n;
}
static void print_devices(void) {
    for (int i = 0; i < MAXDEV; i++) {
        const Dev *d = &g_dev[i];
        if (!d->used) continue;
        if (d->ignored) { printf("  (ignored) \"%s\" GUID %s\n", d->name, d->guid); continue; }
        printf("  player %d: \"%s\"\n    GUID %s   type %s   SDL mapping: %s   buttons %d axes %d hats %d   %s%s%s\n", d->slot + 1, d->name, d->guid,
               d->gp ? type_name(d->gtype) : "raw joystick", d->gp ? "yes" : "NO (guessed layout; use --pad-map)", d->nbtn, d->naxes, d->nhats,
               d->wireless ? "wireless" : "wired/unknown", d->has_gyro ? "   gyro+accel" : "", d->gp && SDL_GetBooleanProperty(SDL_GetGamepadProperties(d->gp), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false) ? "   rumble" : "");
    }
}
static int tool_init(void) {
    if (!nnpad_init()) return 0;
    Sleep(800); nnpad_poll(1);                             /* pads that appear a moment after SDL starts */
    return 1;
}
static int pad_test(int seconds) {
    char prev[MAXDEV][8][24] = {{{0}}};
    int pn[MAXDEV] = {0};
    int lastq[MAXDEV][4] = {{0}}, known = 0;
    if (!tool_init()) return 1;
    printf("pad-test: devices SDL sees (config %s):\n", g_cfg.path);
    print_devices();
    printf("pad-test: press buttons / move sticks; plug and unplug pads. %s\n", seconds ? "Stops by itself." : "Ctrl+C to stop.");
    ULONGLONG t0 = GetTickCount64();
    while (!seconds || GetTickCount64() - t0 < (ULONGLONG)seconds * 1000) {
        nnpad_poll(1);
        lock();
        int cnt = 0;
        for (int i = 0; i < MAXDEV; i++) cnt += g_dev[i].used;
        if (cnt != known) { known = cnt; printf("pad-test: %d device(s)\n", cnt); print_devices(); }
        for (int i = 0; i < MAXDEV; i++) {
            Dev *d = &g_dev[i];
            char cur[8][24];
            int n, q[4];
            NnPadState s;
            if (!d->used || d->ignored) continue;
            n = active_sources(d, cur, 8);
            dev_state(d, &s);
            q[0] = s.lx / 4096; q[1] = s.ly / 4096; q[2] = s.rx / 4096; q[3] = s.ry / 4096;
            if (n != pn[i] || memcmp(cur, prev[i], (size_t)n * 24) || memcmp(q, lastq[i], sizeof q)) {
                printf("  player %d  sources:", d->slot + 1);
                for (int k = 0; k < n; k++) printf(" %s", cur[k]);
                printf("   ->  Pro buttons:");
                for (int b = 0; b < 16; b++) if (s.buttons >> b & 1) printf(" %s", g_pro[b]);
                printf("   L(%d,%d) R(%d,%d)\n", s.lx, s.ly, s.rx, s.ry);
                pn[i] = n; memcpy(prev[i], cur, sizeof cur); memcpy(lastq[i], q, sizeof q);
            }
        }
        unlock();
        Sleep(8);
    }
    return 0;
}

static void ini_replace_section(const char *path, const char *header, const char *body) {
    size_t len = 0;
    char *old = read_file(path, &len), *out = malloc(len + strlen(body) + strlen(header) + 64);
    size_t o = 0;
    int skipping = 0;
    if (!out) { free(old); return; }
    if (old) for (char *p = old; *p; ) {
        char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) + 1 : strlen(p);
        if (*p == '[') skipping = !_strnicmp(p, header, strlen(header));
        if (!skipping) { memcpy(out + o, p, l); o += l; }
        p += l;
    }
    if (o && out[o - 1] != '\n') { out[o++] = '\r'; out[o++] = '\n'; }
    o += (size_t)sprintf(out + o, "%s\r\n%s", header, body);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(out, 1, o, f); fclose(f); }
    free(old); free(out);
}
static void write_device(const Dev *d, const DevCfg *c) {  /* [device GUID] with the mapping in c (map / axis / invert only; the rest is kept) */
    char head[80], body[4096], tmp[64];
    size_t o = 0;
    snprintf(head, sizeof head, "[device %s]", d->guid);
    o += (size_t)snprintf(body + o, sizeof body - o, "name = %s\r\n", d->name);
    for (int b = 0; b < 16; b++) if (c->nmap[b] >= 0) {
        o += (size_t)snprintf(body + o, sizeof body - o, "map.%s = ", g_pro[b]);
        if (!c->nmap[b]) o += (size_t)snprintf(body + o, sizeof body - o, "none");
        for (int k = 0; k < c->nmap[b]; k++) { src_name(c->map[b][k], tmp, sizeof tmp); o += (size_t)snprintf(body + o, sizeof body - o, "%s%s", k ? ", " : "", tmp); }
        o += (size_t)snprintf(body + o, sizeof body - o, "\r\n");
    }
    for (int i = 0; i < 4; i++) {
        if (c->has_axis[i]) { src_name(c->axis[i], tmp, sizeof tmp); o += (size_t)snprintf(body + o, sizeof body - o, "axis.%s = %s\r\n", g_stk[i], tmp); }
        if (c->inv[i]) o += (size_t)snprintf(body + o, sizeof body - o, "invert.%s = on\r\n", g_stk[i]);
    }
    ini_replace_section(g_cfg.path, head, body);
}
static int wait_press(Dev *d, int seconds, Src *out) {     /* waits for release of everything, then for a new source; 1 = got one */
    char cur[8][24];
    ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < (ULONGLONG)seconds * 1000) { nnpad_poll(1); lock(); int n = active_sources(d, cur, 8); unlock(); if (!n) break; Sleep(20); }
    while (GetTickCount64() - t0 < (ULONGLONG)seconds * 1000) {
        nnpad_poll(1);
        lock();
        int n = active_sources(d, cur, 8);
        unlock();
        if (n) { Src s; if (src_parse(cur[0], &s)) { *out = s; return 1; } }
        Sleep(10);
    }
    return 0;
}
static int pad_map(int player) {
    static const int order[16] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 4, 5, 13, 15, 12, 14};
    static const char *const sname[4] = {"LEFT stick pushed RIGHT", "LEFT stick pushed DOWN", "RIGHT stick pushed RIGHT", "RIGHT stick pushed DOWN"};
    DevCfg c;
    Dev *d = NULL;
    cfg_init_dev(&c);
    if (!tool_init()) return 1;
    if (player < 1 || player > 8) { printf("pad-map: player must be 1..8\n"); return 2; }
    for (int w = 0; w < 100 && !d; w++) { nnpad_poll(1); lock(); d = dev_of(player - 1); unlock(); if (!d) { if (w == 0) printf("pad-map: waiting for a pad on player %d (10 s)...\n", player); Sleep(100); } }
    if (!d) { printf("pad-map: no device on player %d. Devices:\n", player); print_devices(); return 1; }
    printf("pad-map: \"%s\" GUID %s (%s). Press the button named; it is skipped (default kept) after 8 s.\n", d->name, d->guid, d->gp ? "SDL gamepad: names like south/east" : "raw joystick");
    for (int k = 0; k < 16; k++) {
        int b = order[k];
        Src s;
        printf("  press %-8s ... ", g_pro[b]); fflush(stdout);
        if (wait_press(d, 8, &s)) {
            char nm[32];
            src_name(s, nm, sizeof nm);
            /* a stick pushed far enough counts as an axis half; a trigger as the axis */
            c.map[b][0] = s; c.nmap[b] = 1;
            printf("%s\n", nm);
        } else printf("skipped\n");
    }
    for (int i = 0; i < 4; i++) {
        Src s;
        printf("  move the %s ... ", sname[i]); fflush(stdout);
        if (wait_press(d, 8, &s) && (s.kind == SK_AXP || s.kind == SK_AXN)) {
            char nm[32];
            c.axis[i] = mk(SK_AXF, s.idx, s.raw); c.has_axis[i] = 1;
            /* right-pushed is + for x; pushed down must come out negative on the Npad, the flip for y is automatic (SDL down = positive) */
            c.inv[i] = (i & 1) ? (s.kind == SK_AXN) : (s.kind == SK_AXN);
            src_name(c.axis[i], nm, sizeof nm);
            printf("%s%s\n", nm, c.inv[i] ? " (inverted)" : "");
        } else printf("skipped\n");
    }
    write_device(d, &c);
    printf("pad-map: written to %s ([device %s]); a running game picks it up within a second.\n", g_cfg.path, d->guid);
    return 0;
}
int nnpad_tool(int argc, char **argv) {
    int secs = 0;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--seconds") && i + 1 < argc) secs = atoi(argv[i + 1]);
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--pad-map")) return pad_map(i + 1 < argc ? atoi(argv[i + 1]) : 1);
    if ((argc > 1 && !strcmp(argv[1], "--pad-test")) || getenv("WT_PAD_TEST")) return pad_test(secs);
    return -1;
}

/* ================================================================ self-test (WT_PAD_SELFTEST=1): SDL virtual joysticks, no physical pad */
static struct { Uint16 lo, hi; int calls, led_r, led_g, led_b, pidx; } g_vj[16];
static bool SDLCALL vj_rumble(void *u, Uint16 lo, Uint16 hi) { int i = (int)(intptr_t)u; g_vj[i].lo = lo; g_vj[i].hi = hi; g_vj[i].calls++; return true; }
static bool SDLCALL vj_led(void *u, Uint8 r, Uint8 g, Uint8 b) { int i = (int)(intptr_t)u; g_vj[i].led_r = r; g_vj[i].led_g = g; g_vj[i].led_b = b; return true; }
static void SDLCALL vj_pidx(void *u, int p) { g_vj[(int)(intptr_t)u].pidx = p; }
static int g_t_pass, g_t_fail;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "PASS" : "FAIL", what); if (ok) g_t_pass++; else g_t_fail++; }
static SDL_JoystickID vj_make(int idx, int pid, int gamepad, int sensors_on) {
    static const SDL_VirtualJoystickSensorDesc sd[2] = {{SDL_SENSOR_ACCEL, 100.0f}, {SDL_SENSOR_GYRO, 100.0f}};
    SDL_VirtualJoystickDesc d;
    static char names[16][40];
    SDL_INIT_INTERFACE(&d);
    snprintf(names[idx], sizeof names[0], "Selftest %s %d", gamepad ? "pad" : "raw stick", idx);
    d.type = gamepad ? SDL_JOYSTICK_TYPE_GAMEPAD : SDL_JOYSTICK_TYPE_UNKNOWN;
    d.vendor_id = 0x1209; d.product_id = (Uint16)pid;
    d.naxes = gamepad ? SDL_GAMEPAD_AXIS_COUNT : 6; d.nbuttons = gamepad ? SDL_GAMEPAD_BUTTON_COUNT : 12; d.nhats = gamepad ? 0 : 1;
    d.name = names[idx]; d.userdata = (void *)(intptr_t)idx;
    d.Rumble = vj_rumble; d.SetLED = vj_led; d.SetPlayerIndex = vj_pidx;
    if (sensors_on) { d.nsensors = 2; d.sensors = sd; }
    return SDL_AttachVirtualJoystick(&d);
}
static void settle(void) { Sleep(3); nnpad_poll(1); }
static void vj_clear(SDL_Joystick *j, int n_btn, int n_ax) { for (int i = 0; i < n_btn; i++) SDL_SetJoystickVirtualButton(j, i, false); for (int i = 0; i < n_ax; i++) SDL_SetJoystickVirtualAxis(j, i, n_ax == 6 && (i == 4 || i == 5) ? -32768 : 0); }   /* a virtual trigger rests at the bottom of its raw range */
static void write_text(const char *path, const char *text) { FILE *f = fopen(path, "wb"); if (f) { fputs(text, f); fclose(f); } }
static int near_(int a, int b, int tol) { return abs(a - b) <= tol; }

int nnpad_selftest(const NnHidHooks *h) {
    char path[MAX_PATH], guid0[40];
    SDL_JoystickID id[10];
    SDL_Joystick *js[10];
    uint64_t btn; int32_t st[4]; uint32_t attr;
    GetTempPathA(MAX_PATH, path); strcat(path, "wt_pad_selftest\\controllers.ini");
    make_dirs(path);
    DeleteFileA(path);
    _putenv_s("WT_CONFIG", path);
    _putenv_s("WT_KEYBOARD_PLAYER", "0");
    _putenv_s("WT_PAD_LAYOUT", "");
    g_only_virtual = 1;
    h->test_mode(1);
    printf("pad self-test (SDL virtual joysticks, no physical pad):\n");
    check(nnpad_init() != 0, "SDL started with gamepad/joystick/events only (no video)");
    check(!SDL_WasInit(SDL_INIT_VIDEO), "SDL video subsystem NOT initialised: no window, no window messages");
    check(file_mtime(path) != 0, "controllers.ini written with defaults on first run");
    { size_t n = 0; char *t = read_file(path, &n); check(t && strstr(t, "[keyboard]") && strstr(t, "layout = auto") && strstr(t, "--pad-map"), "default file is documented (sections, layout, tool hints)"); free(t); }
    check(h->style(0) == 0, "no device: style set 0");

    /* ---- detection and slot of one pad */
    id[0] = vj_make(0, 0x100, 1, 1);
    check(id[0] != 0, "virtual gamepad attached");
    settle();
    js[0] = SDL_OpenJoystick(id[0]);
    check(SDL_IsGamepad(id[0]), "SDL has a mapping for the virtual gamepad (opened as GAMEPAD)");
    check(h->style(0) == 1 && nnpad_present(0), "pad appears as player 1 (style FullKey) after attach");
    h->state(0, &btn, st, &attr);
    check(attr == 3 && btn == 0 && st[0] == 0 && st[1] == 0, "connected state: attribute 3 (connected, wired), all zero");
    check(g_vj[0].pidx == 0 && g_vj[0].led_b == 255, "player index and LED colour set on the pad (player 1)");
    check(h->led(0) == 1, "player LED pattern for player 1 reported");
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[0]), guid0, sizeof guid0);

    /* ---- hot-plug out and in */
    SDL_CloseJoystick(js[0]);
    SDL_DetachVirtualJoystick(id[0]);
    settle();
    h->state(0, &btn, st, &attr);
    check(h->style(0) == 0 && attr == 0 && !nnpad_present(0), "unplug: style 0, state all zero, player 1 gone");
    id[0] = vj_make(0, 0x100, 1, 1);
    settle();
    js[0] = SDL_OpenJoystick(id[0]);
    check(h->style(0) == 1, "replug: back in its old slot (player 1)");

    /* ---- buttons, positional layout */
    {
        static const struct { int sdl, pro; const char *n; } m[] = {
            {SDL_GAMEPAD_BUTTON_EAST, 0, "east -> A"}, {SDL_GAMEPAD_BUTTON_SOUTH, 1, "south -> B"}, {SDL_GAMEPAD_BUTTON_NORTH, 2, "north -> X"}, {SDL_GAMEPAD_BUTTON_WEST, 3, "west -> Y"},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK, 4, "left stick click"}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, 5, "right stick click"},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 6, "L"}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 7, "R"}, {SDL_GAMEPAD_BUTTON_START, 10, "start -> Plus"},
            {SDL_GAMEPAD_BUTTON_BACK, 11, "back -> Minus"}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, 12, "d-pad left"}, {SDL_GAMEPAD_BUTTON_DPAD_UP, 13, "d-pad up"},
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 14, "d-pad right"}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, 15, "d-pad down"},
        };
        int ok = 1;
        for (size_t i = 0; i < sizeof m / sizeof m[0]; i++) {
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[0], m[i].sdl, true);
            settle();
            h->state(0, &btn, st, &attr);
            if (btn != 1ull << m[i].pro) { ok = 0; printf("    %s: got %llx expected bit %d\n", m[i].n, (unsigned long long)btn, m[i].pro); }
        }
        check(ok, "14 buttons one by one, positional layout: each reaches exactly its Pro Controller bit");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_GUIDE, true); settle(); h->state(0, &btn, st, &attr);
        check(btn == 0, "guide/home is not mapped (no Pro bit)");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
    }

    /* ---- axes */
    {
        int ok;
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 32767); settle(); h->state(0, &btn, st, &attr);
        check(st[0] == 32767 && st[1] == 0, "left stick full right: lx = +32767");
        check((btn >> 18 & 1) == 1 && (btn >> 16 & 1) == 0, "stick-as-button bit for left-stick right (bit 18) set");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, -32768); settle(); h->state(0, &btn, st, &attr);
        check(st[1] == 32767 && st[0] == 0, "left stick full UP (SDL y = -32768): ly = +32767 (up positive)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, 32767); settle(); h->state(0, &btn, st, &attr);
        if (st[1] != -32767) printf("    ly=%d lx=%d\n", st[1], st[0]);
        check(st[1] == -32767, "left stick full down: ly = -32767");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTX, -32768); SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTY, -32768); settle(); h->state(0, &btn, st, &attr);
        ok = st[2] < 0 && st[3] > 0 && st[2] >= -32767 && st[3] <= 32767 && (int)sqrt((double)st[2] * st[2] + (double)st[3] * st[3]) <= 32768;
        check(ok, "right stick into the square corner: x<0, y>0 and the length is limited to the unit circle (circular gate)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTX, 0); SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTY, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 2500); settle(); h->state(0, &btn, st, &attr);     /* 0.076 < dead zone 0.10 */
        check(st[0] == 0, "stick inside the dead zone (0.076 of travel) reads 0");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 16384); settle(); h->state(0, &btn, st, &attr);
        check(st[0] > 12000 && st[0] < 20000, "half deflection rescaled past the dead zone: 0.5 -> ~0.45..0.6 of range");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 10000 * 2 - 32768); settle(); h->state(0, &btn, st, &attr);
        check((btn >> 8 & 1) == 0, "left trigger at 0.305 (below the 0.33 threshold): no ZL");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 11000 * 2 - 32768); settle(); h->state(0, &btn, st, &attr);
        check((btn >> 8 & 1) == 1 && (btn >> 9 & 1) == 0, "left trigger at 0.336: ZL (analog trigger -> digital)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767); settle(); h->state(0, &btn, st, &attr);
        check(btn == 1ull << 9, "right trigger full: exactly ZR");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768); settle();
        (void)ok;
    }

    /* ---- rumble, six-axis */
    {
        h->vibrate(0, 0.5f, 0.25f);
        check(g_vj[0].calls > 0 && near_(g_vj[0].lo, 32767, 2) && near_(g_vj[0].hi, 16383, 2), "rumble: the game's low band 0.5 / high band 0.25 reach the pad as 32767 / 16383");
        h->vibrate(0, 0, 0);
        check(g_vj[0].lo == 0 && g_vj[0].hi == 0, "rumble stop reaches the pad");
        {   /* a small ramp-in starts the motors, the big jump right after is held, then goes out at RUMBLE_SURGE_MS, not 40 ms */
            int c0 = g_vj[0].calls;
            h->vibrate(0, 0.02f, 0.0f);
            int started = g_vj[0].calls == c0 + 1;
            h->vibrate(0, 0.85f, 0.60f);
            int held = g_vj[0].calls == c0 + 1;
            Sleep(RUMBLE_SURGE_MS + 6);
            nnpad_poll(1);
            int surged = g_vj[0].calls == c0 + 2 && near_(g_vj[0].lo, (int)(0.85f * 65535.0f), 4) && near_(g_vj[0].hi, (int)(0.60f * 65535.0f), 4);
            h->vibrate(0, 0, 0);
            check(started && held && surged && g_vj[0].lo == 0, "rumble surge: a big upward jump after a small ramp-in reaches the pad after RUMBLE_SURGE_MS");
        }
        float a[3] = {9, 9, 9}, g[3] = {9, 9, 9}; int rest = 0;
        float acc[3] = {0, 0, SDL_STANDARD_GRAVITY}, gy[3] = {0, 0, 0};
        SDL_SendJoystickVirtualSensorData(js[0], SDL_SENSOR_ACCEL, SDL_GetTicksNS(), acc, 3);
        SDL_SendJoystickVirtualSensorData(js[0], SDL_SENSOR_GYRO, SDL_GetTicksNS(), gy, 3);
        settle();
        h->six(0, a, g, &rest);
        check(fabsf(a[0]) < 0.01f && fabsf(a[1]) < 0.01f && fabsf(a[2] + 1.0f) < 0.01f && fabsf(g[0]) + fabsf(g[1]) + fabsf(g[2]) < 0.01f && rest, "six-axis from a pad with sensors, lying still: accel (0,0,-1) G, gyro 0, at rest");
        gy[2] = 6.2831853f;
        SDL_SendJoystickVirtualSensorData(js[0], SDL_SENSOR_GYRO, SDL_GetTicksNS(), gy, 3);
        settle();
        h->six(0, a, g, &rest);
        check(fabsf(fabsf(g[2]) - 1.0f) < 0.01f && !rest, "six-axis: a turn of 2*pi rad/s arrives as 1 revolution/s, not at rest");
    }
    h->vibrate(0, 0, 0);

    /* ---- [witchtime] keyboard + mouse on player 1, merged with its pad; bindings from the default file, then rebound */
    {
        int ok = 1;
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6); settle();
        h->kb(1);
        for (int b = 0; b < 16; b++) for (int k = 0; k < 2; k++) {        /* every bound key of every Pro button, one at a time */
            int vk = nnpad_kb_vk(b) >> (8 * k) & 0xff;
            if (!vk) continue;
            h->key(vk, 1); h->state(0, &btn, st, &attr); h->key(vk, 0);
            if ((btn & 0xffff) != 1ull << b) { ok = 0; printf("    %s key %d: got %llx\n", g_kbn[b], k + 1, (unsigned long long)btn); }
        }
        check(ok && nnpad_kb_vk(2) == VK_LBUTTON && (nnpad_kb_vk(0) & 0xff) == VK_RBUTTON, "default keys (controllers.ini as written): each bound key / mouse button gives exactly its Pro bit; punch X = left mouse, kick A = right mouse");
        h->key('W', 1); h->state(0, &btn, st, &attr);
        check(st[0] == 0 && st[1] == 32767 && (btn >> 17 & 1), "W: left stick full up (and its stick-as-button bit)");
        h->key('D', 1); h->state(0, &btn, st, &attr);
        check(st[0] == 23170 && st[1] == 23170, "W + D: a diagonal of the length of a straight push (0.707, 0.707)");
        h->key('D', 0); h->key(VK_LCONTROL, 1); h->state(0, &btn, st, &attr);
        check(st[0] == 0 && st[1] == 13106 && !(btn >> 17 & 1), "W + walk (left Ctrl): 0.4 of the travel, no stick-as-button bit");
        h->key(VK_LCONTROL, 0); h->key('W', 0);
        h->state(0, &btn, st, &attr); Sleep(20); h->mouse(6, 0); h->state(0, &btn, st, &attr);
        int rx1 = st[2];
        check(st[2] > 3000 && st[2] < 9000 && st[3] == 0, "mouse 6 counts right in ~20 ms: right stick about 0.25 right (1200 counts/s = full)");
        Sleep(20); h->mouse(0, 6); h->state(0, &btn, st, &attr);
        check(st[3] < -3000 && st[3] > -9000 && st[2] == 0, "mouse down: right stick down");
        Sleep(20); h->state(0, &btn, st, &attr);
        check(st[2] == 0 && st[3] == 0, "mouse still: right stick back in the middle");
        /* pad and keyboard at once: buttons add up, the pad's stick wins while it is off centre */
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, true); h->key('W', 1); h->key(VK_SPACE, 1); settle(); h->state(0, &btn, st, &attr);
        ok = (btn & 0xffff) == 3 && st[1] == 32767;
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 32767); settle(); h->state(0, &btn, st, &attr);
        ok = ok && st[0] == 32767 && st[1] == 0;
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0); settle(); h->state(0, &btn, st, &attr);
        ok = ok && st[0] == 0 && st[1] == 32767;
        check(ok, "pad + keyboard on player 1 together: pad A + Space = A + B; the pad's stick wins while pushed, W again once it is centred");
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, false); h->key('W', 0); h->key(VK_SPACE, 0); settle();
        /* #178: the pad was used last (its A, above): a creeping mouse does not steer, a real move takes the camera back */
        h->state(0, &btn, st, &attr); Sleep(20); h->mouse(0, -3); h->state(0, &btn, st, &attr);
        ok = st[2] == 0 && st[3] == 0;
        Sleep(20); h->mouse(0, -30); h->state(0, &btn, st, &attr);
        ok = ok && st[3] > 8191;
        Sleep(20); h->mouse(0, -3); h->state(0, &btn, st, &attr);
        check(ok && st[3] > 0, "pad used last: a slow mouse (150 counts/s) leaves the right stick centred; a brisk move steers, and then slow moves do too");
        /* rebinding from the file, reloaded while running */
        Sleep(1100);
        write_text(path, "[keyboard]\r\nplayer = none\r\nX = U\r\nZR = MOUSE5, O\r\nWALK = none\r\nmouse_invert_y = on\r\nmouse_sensitivity = 2.0\r\n");
        Sleep(1100); nnpad_poll(1);
        ok = 1;
        h->key('U', 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 2; h->key('U', 0);
        h->key(VK_LBUTTON, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 0; h->key(VK_LBUTTON, 0);
        h->key(VK_XBUTTON2, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 9; h->key(VK_XBUTTON2, 0);
        h->key('O', 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 9; h->key('O', 0);
        h->key('W', 1); h->key(VK_LCONTROL, 1); h->state(0, &btn, st, &attr); ok = ok && st[1] == 32767; h->key('W', 0); h->key(VK_LCONTROL, 0);
        check(ok, "rebound in the file while running: X = U (left mouse no longer punches), ZR = MOUSE5 or O, WALK = none");
        h->state(0, &btn, st, &attr); Sleep(20); h->mouse(6, 6); h->state(0, &btn, st, &attr);
        check(st[3] > 0 && st[2] > rx1 * 3 / 2, "mouse_invert_y = on: mouse down = stick up; mouse_sensitivity = 2: about twice the deflection");
        {   /* #404: while the gameplay camera takes the mouse it gets the angle, and the stick stays centred */
            __declspec(dllimport) extern volatile int game_mouse_cam[2], game_mouse_cam_live;
            game_mouse_cam_live = 1; game_mouse_cam[0] = game_mouse_cam[1] = 0;
            Sleep(20); h->mouse(10, -5); h->state(0, &btn, st, &attr);
            check(st[2] == 0 && st[3] == 0 && game_mouse_cam[0] == 20000 && game_mouse_cam[1] == -10000, "mouse_camera = on with a camera that takes it: 10 counts right, 5 up = 20000, -10000 microradians (sensitivity 2, inverted), no stick");
            game_mouse_cam_live = 0; game_mouse_cam[0] = game_mouse_cam[1] = 0;
            Sleep(20); h->mouse(10, -5); h->state(0, &btn, st, &attr);
            check(st[2] > 0 && game_mouse_cam[0] == 0, "no such camera: the mouse is the right stick again");
        }
        /* numpad operators and PLUS / MINUS by name; a line of unknown names keeps the default, "none" still unbinds */
        Sleep(1100);
        write_text(path, "[keyboard]\r\nplayer = none\r\nPLUS = PLUS\r\nMINUS = NUMMINUS\r\nX = NOTAKEY\r\nY = NOTAKEY, F\r\nSTICK_L = none\r\n");
        Sleep(1100); nnpad_poll(1);
        ok = nnpad_kb_vk(10) == 0xBB && nnpad_kb_vk(11) == 0x6D && nnpad_kb_vk(2) == VK_LBUTTON && nnpad_kb_vk(3) == 'F' && nnpad_kb_vk(4) == 0;
        h->key(0x6D, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 11; h->key(0x6D, 0);
        h->key(0xBB, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 10; h->key(0xBB, 0);
        ok = ok && nnpad_key_vk("+") == 0xBB && nnpad_key_vk("PLUS") == 0xBB && nnpad_key_vk("EQUALS") == 0xBB && nnpad_key_vk("MINUS") == 0xBD &&
             nnpad_key_vk("NUMPLUS") == 0x6B && nnpad_key_vk("NUMADD") == 0x6B && nnpad_key_vk("NUM+") == 0x6B &&
             nnpad_key_vk("NUMMINUS") == 0x6D && nnpad_key_vk("NUMSUB") == 0x6D && nnpad_key_vk("NUM-") == 0x6D &&
             nnpad_key_vk("NUMMUL") == 0x6A && nnpad_key_vk("NUMDIV") == 0x6F && nnpad_key_vk("NUMDOT") == 0x6E &&
             nnpad_key_vk("NUMPAD4") == VK_NUMPAD0 + 4 && nnpad_key_vk("KP_MINUS") == 0x6D && nnpad_key_vk("NUM4") == VK_NUMPAD0 + 4 && nnpad_key_vk("NUM12") == 0;
        check(ok, "NUMMINUS / PLUS and the numpad operators parse and press MINUS / PLUS; unknown key names keep the default, none unbinds");
        h->kb(0);
        h->state(0, &btn, st, &attr);
        check(btn == 0 && st[0] == 0 && st[1] == 0, "keyboard off again: player 1 is the pad alone");
    }

    /* ---- 8 pads, slot assignment */
    {
        int ok = 1;
        for (int i = 1; i < 8; i++) { id[i] = vj_make(i, 0x100 + i, 1, 0); settle(); js[i] = SDL_OpenJoystick(id[i]); }
        for (int i = 0; i < 8; i++) if (h->style(i) != 1) ok = 0;
        check(ok, "8 pads attached one after another: players 1..8 all present");
        ok = 1;
        for (int i = 0; i < 8; i++) {
            vj_clear(js[i], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[i], SDL_GAMEPAD_BUTTON_EAST, true);
            settle();
            for (int p = 0; p < 8; p++) { h->state(p, &btn, st, &attr); if ((btn & 1) != (p == i ? 1u : 0u)) ok = 0; }
            SDL_SetJoystickVirtualButton(js[i], SDL_GAMEPAD_BUTTON_EAST, false);
        }
        check(ok, "pad k (attach order) drives exactly player k, no crosstalk between the 8");
        ok = g_vj[7].pidx == 7;
        check(ok, "player index 7 set on the 8th pad (LED/lightbar slot)");
        SDL_CloseJoystick(js[2]); SDL_DetachVirtualJoystick(id[2]); js[2] = NULL; id[2] = 0; settle();
        check(h->style(2) == 0 && h->style(1) == 1 && h->style(3) == 1, "pad 3 unplugged: only player 3 disappears, the others keep their slots");
        SDL_CloseJoystick(js[5]); SDL_DetachVirtualJoystick(id[5]); settle();
        id[8] = vj_make(8, 0x200, 1, 0); settle(); js[8] = SDL_OpenJoystick(id[8]);
        check(h->style(2) == 1 && h->style(5) == 0, "a NEW pad takes the first free slot (player 3) while player 6 is empty");
        SDL_CloseJoystick(js[8]); SDL_DetachVirtualJoystick(id[8]); settle();
        id[5] = vj_make(5, 0x105, 1, 0); settle(); js[5] = SDL_OpenJoystick(id[5]);
        vj_clear(js[5], SDL_GAMEPAD_BUTTON_COUNT, 6); SDL_SetJoystickVirtualButton(js[5], SDL_GAMEPAD_BUTTON_EAST, true); settle();
        h->state(5, &btn, st, &attr); ok = btn & 1; h->state(2, &btn, st, &attr); ok = ok && !(btn & 1) && h->style(2) == 0;
        SDL_SetJoystickVirtualButton(js[5], SDL_GAMEPAD_BUTTON_EAST, false);
        check(ok, "pad 6 replugged while player 3 is also free: it returns to ITS slot (player 6), not the first free one");
    }

    /* ---- remap from the ini, layout labels, hot reload */
    {
        char text[4096], g5[40];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[0]), g5, sizeof g5);
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_SOUTH, true); settle(); h->state(0, &btn, st, &attr);
        int before = btn == 1ull << 1;
        snprintf(text, sizeof text,
                 "[general]\r\nlayout = positional\r\ndeadzone = 0.10\r\nswap_confirm = on\r\n[keyboard]\r\nplayer = none\r\n"
                 "[device %s]\r\nlayout = labels\r\nmap.PLUS = north, button14\r\nmap.MINUS = none\r\nmap.Y = none\r\naxis.RX = leftx\r\ninvert.LY = on\r\nrumble = off\r\n", g5);
        Sleep(1100);
        write_text(path, text);
        Sleep(1100); nnpad_poll(1);
        h->state(0, &btn, st, &attr);
        check(before && btn == 1ull << 0, "ini edited while running: reloaded within ~1 s; layout=labels turns south (printed A on this pad) into Pro A");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_NORTH, true); settle(); h->state(0, &btn, st, &attr);
        check(btn == 1ull << 10, "remap: north -> Plus (map.PLUS); X no longer gets north");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_BACK, true); settle(); h->state(0, &btn, st, &attr);
        check(btn == 0, "remap: map.MINUS = none removes the button");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 32767); settle(); h->state(0, &btn, st, &attr);
        check(st[2] == 32767, "remap: axis.RX = leftx (left stick x drives the Pro right-stick x)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, -32768); settle(); h->state(0, &btn, st, &attr);
        check(st[1] == -32767, "remap: invert.LY = on flips the up/down axis");
        int ok = !strcmp(nnpad_menu_swap_setting(), "on") && nnpad_menu_swap_set("off") && !strcmp(nnpad_menu_swap_setting(), "off");
        { size_t n = 0; char *t = read_file(g_cfg.path, &n); ok = ok && t && strstr(t, "swap_confirm = off\r\n[keyboard]") && strstr(t, "deadzone = 0.10\r\n"); free(t); }
        check(ok, "swap_confirm read from the ini; set keeps the file's other lines");
        {   /* deadzone: the panel's setter checks the range, writes [general] and applies live (axis.RX = leftx above: st[2]) */
            int dz_ok = !strcmp(nnpad_deadzone_setting(), "0.10") && !nnpad_deadzone_set("-0.05") && !nnpad_deadzone_set("0.95") && !nnpad_deadzone_set("abc");
            SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 6553); settle(); h->state(0, &btn, st, &attr);      /* ~0.20 > 0.10 */
            dz_ok = dz_ok && st[2] > 0;
            dz_ok = dz_ok && nnpad_deadzone_set("0.25") && !strcmp(nnpad_deadzone_setting(), "0.25");
            settle(); h->state(0, &btn, st, &attr);
            dz_ok = dz_ok && st[2] == 0;                                                                                 /* 0.20 < 0.25 */
            { size_t n = 0; char *t = read_file(g_cfg.path, &n); dz_ok = dz_ok && t && strstr(t, "deadzone = 0.25\r\n"); free(t); }
            dz_ok = dz_ok && nnpad_deadzone_set("0.10") && !strcmp(nnpad_deadzone_setting(), "0.10");
            SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
            check(dz_ok, "deadzone setting checks the range, writes [general] deadzone and takes effect live");
        }
        ok = !strcmp(nnpad_mouse_spin_setting(), "on") && nnpad_mouse_spin_set("off") && !strcmp(nnpad_mouse_spin_setting(), "off") && !nnpad_mouse_spin();
        { size_t n = 0; char *t = read_file(g_cfg.path, &n); ok = ok && t && strstr(t, "[keyboard]\r\nplayer = none\r\nmouse_spin = off\r\n[device "); free(t); }
        ok = ok && nnpad_mouse_spin_set("on") && nnpad_mouse_spin();
        check(ok, "mouse_spin defaults on, inserts into [keyboard] when absent, and toggles in place");
        {
            int kok = nnpad_kb_set(0, KB2('K', VK_RETURN)) && nnpad_kb_vk(0) == KB2('K', VK_RETURN);
            kok = kok && nnpad_mouse_sens_set("1.5") && nnpad_mouse_inv_set("on") && nnpad_mouse_cam_set("off") && nnpad_mouse_spin_set("off");
            float s = 0; int inv = 0; int cam = nnpad_mouse_cfg(&s, &inv);
            kok = kok && !cam && fabsf(s - 1.5f) < 0.01f && inv == 1 && !nnpad_kb_is_default();
            kok = kok && nnpad_kb_reset() && nnpad_kb_is_default() && nnpad_kb_vk(0) == g_kb_default[0] && nnpad_mouse_spin();
            check(kok, "[keyboard] bindings and mouse settings saved to controllers.ini and reset to defaults");
        }
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, 0);
        h->vibrate(0, 1.0f, 1.0f);
        check(g_vj[0].lo == 0 && g_vj[0].hi == 0, "rumble = off for this device: nothing reaches the pad");
        /* writer used by --pad-map: write a mapping, reload, effect */
        {
            Dev dd; DevCfg c;
            memset(&dd, 0, sizeof dd); snprintf(dd.guid, sizeof dd.guid, "%s", g5); snprintf(dd.name, sizeof dd.name, "Selftest pad 0");
            cfg_init_dev(&c);
            c.map[3][0] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_EAST, 0); c.map[3][1] = mk(SK_AXP, 3, 1); c.nmap[3] = 2; c.nmap[0] = 0;      /* Y <- east, axis3+ */
            c.axis[0] = mk(SK_AXF, SDL_GAMEPAD_AXIS_RIGHTX, 0); c.has_axis[0] = 1; c.inv[0] = 1;
            Sleep(1100);
            write_device(&dd, &c);
            Sleep(1100); nnpad_poll(1);
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, true);
            SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTX, 32767); settle(); h->state(0, &btn, st, &attr);
            check((btn & 0xffff) == (1ull << 3) && st[0] == -32767, "--pad-map writer round trip: [device] section written, reloaded; map.Y = east, axis.LX = rightx inverted");
        }
        /* source detection used by --pad-map */
        {
            char names[8][24]; int n;
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_WEST, true); settle();
            lock(); n = active_sources(dev_of(0), names, 8); unlock();
            check(n == 1 && !strcmp(names[0], "west"), "--pad-map / --pad-test source detection names the pressed button (west)");
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        }
        /* [players]: a GUID pins the device to a slot, none removes a slot */
        {
            char g3[40];
            SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[3]), g3, sizeof g3);
            snprintf(text, sizeof text, "[keyboard]\r\nplayer = none\r\n[players]\r\nplayer1 = %s\r\nplayer2 = none\r\n", g3);
            Sleep(1100); write_text(path, text); Sleep(1100); nnpad_poll(1);
            vj_clear(js[3], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[3], SDL_GAMEPAD_BUTTON_EAST, true); settle(); h->state(0, &btn, st, &attr);
            check((btn & 1) == 1 && h->style(1) == 0, "[players]: player1 = <GUID of pad 4> puts that pad on player 1; player2 = none leaves slot 2 empty");
            SDL_SetJoystickVirtualButton(js[3], SDL_GAMEPAD_BUTTON_EAST, false);
        }
    }

    /* ---- a joystick SDL has no mapping for */
    {
        SDL_JoystickID fill = vj_make(12, 0x600, 1, 0), rid;
        SDL_Joystick *rj, *fj;
        int p = -1, raw_has = 0;
        Sleep(1100); write_text(path, "[keyboard]\r\nplayer = none\r\n"); Sleep(1100); nnpad_poll(1);       /* back to the default player assignment */
        settle();
        fj = SDL_OpenJoystick(fill);                         /* fills the last free slot: 8 pads */
        rid = vj_make(10, 0x400, 0, 0);
        rj = SDL_OpenJoystick(rid);
        for (int a = 0; a < 6; a++) SDL_SetJoystickVirtualAxis(rj, a, -32768);      /* [witchtime] axes resting at one end, as a mouse receiver's */
        settle();
        check(rid != 0 && !SDL_IsGamepad(rid), "a virtual joystick of unknown type has NO gamepad mapping");
        for (int i = 0; i < 8; i++) { lock(); Dev *d = dev_of(i); if (d && !d->gp) raw_has = 1; unlock(); }
        check(raw_has == 0, "8 slots full: a 9th device gets no slot and does not disturb the others");
        SDL_CloseJoystick(js[7]); SDL_DetachVirtualJoystick(id[7]); js[7] = NULL; id[7] = 0; settle();
        for (int i = 0; i < 8; i++) { lock(); Dev *d = dev_of(i); int raw = d && !d->gp; unlock(); if (raw) p = i; }
        check(p >= 0, "the unmapped joystick is opened as a plain joystick and gets the free slot");
        if (p >= 0) {
            h->state((uint32_t)p, &btn, st, &attr);
            check(st[0] == 0 && st[1] == 0 && st[2] == 0 && st[3] == 0, "unmapped joystick with every axis resting at -32768 (a mouse receiver): both sticks read centred");
            for (int a = 0; a < 6; a++) SDL_SetJoystickVirtualAxis(rj, a, 0);
            settle(); h->state((uint32_t)p, &btn, st, &attr);
            SDL_SetJoystickVirtualButton(rj, 1, true); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int a = btn == 1ull << 0;
            SDL_SetJoystickVirtualButton(rj, 1, false); SDL_SetJoystickVirtualButton(rj, 0, true); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int b = btn == 1ull << 1;
            SDL_SetJoystickVirtualButton(rj, 0, false); SDL_SetJoystickVirtualHat(rj, 0, SDL_HAT_UP); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int u = btn == 1ull << 13;
            SDL_SetJoystickVirtualHat(rj, 0, SDL_HAT_CENTERED); SDL_SetJoystickVirtualAxis(rj, 0, 32767); settle(); h->state((uint32_t)p, &btn, st, &attr); int sx = st[0]; SDL_SetJoystickVirtualAxis(rj, 0, 0); SDL_SetJoystickVirtualAxis(rj, 1, -32768); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int s = sx == 32767 && st[0] == 0 && st[1] == 32767;
            if (!(a && b && u && s)) printf("    a=%d b=%d u=%d s=%d btn=%llx stick %d %d\n", a, b, u, s, (unsigned long long)btn, st[0], st[1]);
            check(a && b && u && s, "fallback default for an unmapped joystick: button1 = A, button0 = B, hat up = d-pad up, axes 0/1 = left stick (y inverted)");
            SDL_SetJoystickVirtualAxis(rj, 0, 0); SDL_SetJoystickVirtualAxis(rj, 1, 0);
        }
        SDL_CloseJoystick(rj); SDL_DetachVirtualJoystick(rid);
    }

    /* ---- clean up */
    for (int i = 0; i < 8; i++) { if (id[i] && js[i]) { SDL_CloseJoystick(js[i]); SDL_DetachVirtualJoystick(id[i]); } }
    settle();
    check(h->style(0) == 0 && h->style(7) == 0, "all pads detached: no player present");
    h->test_mode(0);
    printf("pad self-test: %d passed, %d failed\n", g_t_pass, g_t_fail);
    printf("PAD SELFTEST %s (%d/%d)\n", g_t_fail ? "FAILED" : "PASSED", g_t_pass, g_t_pass + g_t_fail);
    return g_t_fail;
}
