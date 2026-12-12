/* Host side of nn::hid devices: the one interface nnhid.c uses to read pads (nnpad_sdl.c implements it with SDL3).
 * Button numbers are the Pro Controller bits of nnhid.c (0 A, 1 B, 2 X, 3 Y, 4 StickL, 5 StickR, 6 L, 7 R, 8 ZL, 9 ZR,
 * 10 Plus, 11 Minus, 12 Left, 13 Up, 14 Right, 15 Down). Players are 0..7. */
#ifndef NNPAD_H
#define NNPAD_H
#include <stdint.h>

typedef struct {
    uint64_t buttons;           /* bits 0..15 only (the stick-as-button bits are derived by nnhid.c) */
    int lx, ly, rx, ry;         /* -32767..32767, up/right positive, dead zone and circular normalisation applied */
    int wired;                  /* 0 = bluetooth / wireless */
    int has_motion;             /* the device has a gyro and accelerometer */
    float accel[3];             /* in G, Nintendo axes (see nnpad_sdl.c; the frame is NOT VERIFIED against a console) */
    float gyro[3];              /* in revolutions per second, same axes */
} NnPadState;

int  nnpad_button_prompts(void);                /* [Recomps#1] [general] button_prompts: 1 switch, 2 playstation, 3 xbox, 4 keyboard (auto resolved) */
void nnpad_prompts_used(int keyboard);          /* player 1 used a pad (0) or the keyboard / mouse (1): button_prompts = auto follows */
int  nnpad_prompts_by_letter(void);             /* [Recomps#1] finding 148: player 1's face buttons by printed letter (A = the bottom button) */
int  nnpad_menu_swapped(void);                  /* [witchtime] [general] swap_confirm, for the device in use: menus confirm with B, back with A */
int  nnpad_bind_get(int ch, unsigned char *out);  /* [witchtime] the layout of a character (rebind.h; 0 Bayonetta, 1 Viola): 0 = none, the game's control type */
int  nnpad_bind_set(int ch, const unsigned char *b);   /* writes it to controllers.ini; NULL = none */
int  nnpad_bind_live(void);                      /* a pad, not the keyboard, is in use: the layouts count */
int  nnpad_init(void);                           /* SDL up (no video, no window); 0 = failed. Also loads controllers.ini. */
void nnpad_poll(int force);                      /* hot-plug, config reload; cheap when called often (at most once per ms) */
int  nnpad_present(int player);                  /* a device is assigned to this player slot */
int  nnpad_get(int player, NnPadState *out);     /* 0 = none */
void nnpad_rumble(int player, float low, float high);   /* amplitudes 0..1 of the low and high band */
void nnpad_hd_rumble(int player, int side, const float *v);   /* [witchtime] #389: a handle's whole value for RenHDrum (Windows, renhdrum.dll present); NULL = rest */
void nnpad_shutdown(void);                       /* [witchtime] #389: a normal quit releases what RenHDrum holds */
void nnpad_disconnect(int player);               /* DisconnectNpad: hidden until one of its buttons is pressed */
int  nnpad_mouse_cfg(float *sens, int *invert);  /* [Recomps#1] mouse_camera on? (+ sensitivity, invert-y) */
int  nnpad_mouse_cam_set(const char *val);       /* [witchtime] [keyboard] mouse_camera: on / off */
int  nnpad_mouse_sens_set(const char *val);      /* [witchtime] [keyboard] mouse_sensitivity: e.g. "1.0" */
int  nnpad_mouse_inv_set(const char *val);       /* [witchtime] [keyboard] mouse_invert_y: on / off */
int  nnpad_mouse_spin(void);                     /* [witchtime] [keyboard] mouse_spin on? (issue 194: circling the mouse spins) */
const char *nnpad_mouse_spin_setting(void);     /* [witchtime] [keyboard] mouse_spin as the file has it: on / off */
int  nnpad_mouse_spin_set(const char *val);     /* [witchtime] [keyboard] mouse_spin: on / off */
int  nnpad_keyboard_player(void);                /* 0..7, -1 = nobody; fixed once resolved (see controllers.ini) */
#define KB_N 25
int  nnpad_kb_vk(int idx);                       /* configured virtual key: 0..15 = Pro buttons, 16..19 = left stick left/up/right/down, 20..23 = right stick, 24 = walk; 0 = unbound */
int  nnpad_kb_default_vk(int idx);               /* [witchtime] built-in default packed primary | (secondary << 8) for slot idx */
int  nnpad_kb_set(int idx, int vk_packed);       /* [witchtime] writes [keyboard] key to controllers.ini (vk1 | vk2 << 8; 0 = none) */
int  nnpad_kb_reset(void);                       /* [witchtime] resets all [keyboard] keys and mouse settings (camera, spin) to defaults */
int  nnpad_kb_is_default(void);                  /* [witchtime] 1 when [keyboard] bindings & mouse settings match built-in defaults */
int  nnpad_key_vk(const char *name);             /* one key name of controllers.ini (W, SPACE, LSHIFT, MOUSE1, ...) -> virtual key, 0 = unknown */
int  nnpad_tool(int argc, char **argv);          /* --pad-test / --pad-map <n> / WT_PAD_TEST: returns the exit code, or -1 if this is no tool request */

/* self-test hooks implemented by nnhid.c (they call the handlers the game calls) */
typedef struct {
    uint32_t (*style)(uint32_t id);
    void (*state)(uint32_t id, uint64_t *buttons, int32_t stick[4], uint32_t *attr);
    void (*vibrate)(uint32_t id, float low, float high);
    int (*six)(uint32_t id, float accel[3], float gyro[3], int *at_rest);
    void (*test_mode)(int on);
    uint32_t (*led)(uint32_t id);
    void (*kb)(int on);                          /* keyboard + mouse = player 1, driven by key() / mouse() instead of the real devices */
    void (*key)(int vk, int down);
    void (*mouse)(int dx, int dy);               /* raw mouse counts, as the window gathers them */
} NnHidHooks;
int nnpad_selftest(const NnHidHooks *h);         /* number of failed checks; only virtual devices count while it runs */
#endif
