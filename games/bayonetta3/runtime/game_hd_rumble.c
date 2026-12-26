/* #389: HD Rumble through RenHDrum's own bridge (third_party/renhdrum), in place of Affogato's DualSense-only backend:
 * runtime/nnpad_renhdrum.c includes this file. The bridge takes the pads it knows (DualSense, DualShock 4, Switch Pro and
 * Switch 2 Pro, Xbox, Steam Controller 2026) and has one stream for all of them, so it gets one pad: the one the game rumbles,
 * player 1's. Every other pad keeps the two-motor rumble. Its settings are in renhdrum.ini beside the game, and
 * rumble_strength does not apply to a pad it drives. RenHDrum builds neither for Android nor for Intel Macs. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include <SDL3/SDL.h>
#include "nnpad_renhdrum.h"
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
#include "third_party/renhdrum/renhdrum_recomp_bridge.h"
static struct { SDL_JoystickID id; SDL_Gamepad *gp; int on, hd; } g_pad[16];      /* the pads nnpad_sdl.c has open; its lock guards all of this */
static int g_quiet;
static SDL_JoystickID g_cur, g_want;              /* the bridge's pad; the one the game last rumbled */
static const float k_rest[4] = {0.0f, 160.0f, 0.0f, 320.0f};
static float g_v[2][4];                           /* the last value per handle, sent again by nnpad_rh_poll */
static int64_t g_at;                              /* when one last reached the bridge; 0 = resting */

/* what the bridge asks of its host */
void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); if (!g_quiet) { vprintf(fmt, ap); printf("\n"); } va_end(ap); }
int64_t hos_now_ns(void) { return (int64_t)SDL_GetTicksNS() + 1; }
int hos_sdl_init(uint32_t subsystems) {
    bool plat_audio_init(void);                   /* plat_audio_sdl.c: on Linux PulseAudio first (issue 235), as the game's sound */
    if ((subsystems & SDL_INIT_AUDIO) && !SDL_WasInit(SDL_INIT_AUDIO) && !plat_audio_init()) return 0;
    return SDL_InitSubSystem(subsystems) ? 1 : 0;
}
static int pad_of(SDL_JoystickID id) { for (int i = 0; id && i < 16; i++) if (g_pad[i].id == id) return i; return -1; }
static void handle_send(int side, const float *v) { memcpy(g_v[side], v, sizeof g_v[side]); rh_vibration(side, v[0], v[1], v[2], v[3]); }
static void rest(void) { memcpy(g_v[0], k_rest, sizeof k_rest); memcpy(g_v[1], k_rest, sizeof k_rest); g_at = 0; }
static void choose(void) {                        /* the bridge's pad follows the player's; the first one open until the game rumbles one */
    int w = pad_of(g_want);
    for (int i = 0; w < 0 && i < 16; i++) if (g_pad[i].id) w = i;
    SDL_JoystickID id = w >= 0 && g_pad[w].hd ? g_pad[w].id : 0;
    if (id == g_cur) return;
    int c = pad_of(g_cur);
    if (c >= 0) rh_detach(g_pad[c].gp);           /* first: it takes one pad of a kind */
    g_cur = id;
    rest();                                       /* a new pad starts still */
    if (!id) return;
    /* a Switch Pro that SDL drives without its HID driver (no hidraw access on Linux) takes no raw packet: normal rumble */
    static const Uint8 pro_rest[10] = {0x10, 0, 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40};
    if (SDL_GetGamepadVendor(g_pad[w].gp) == 0x057e && SDL_GetGamepadProduct(g_pad[w].gp) == 0x2009 && !SDL_SendGamepadEffect(g_pad[w].gp, pro_rest, sizeof pro_rest)) {
        hos_log("nn::pad: \"%s\": no raw rumble packets (%s), normal rumble", SDL_GetGamepadName(g_pad[w].gp), SDL_GetError());
        return;
    }
    rh_attach(g_pad[w].gp);                       /* Steam Input's stand-ins and SDL's virtual pads are refused there */
}
void nnpad_rh_init(int quiet) { g_quiet = quiet; rh_set_switch_gen(1); rh_set_enabled(1); }      /* a Switch 1 game's amplitudes and frequencies */
void nnpad_rh_shutdown(void) { rh_shutdown(); memset(g_pad, 0, sizeof g_pad); g_cur = g_want = 0; }      /* motors, speaker and triggers released */
void nnpad_rh_attach(SDL_JoystickID id, SDL_Gamepad *gp, SDL_Joystick *js, int wireless, int rumble_on, int hd_on, float strength) {
    int i = pad_of(id);
    (void)js; (void)wireless; (void)strength;
    for (int k = 0; i < 0 && k < 16; k++) if (!g_pad[k].id) i = k;
    if (i < 0 || !gp) return;
    g_pad[i].id = id; g_pad[i].gp = gp; g_pad[i].on = rumble_on; g_pad[i].hd = hd_on;
}
void nnpad_rh_detach(SDL_JoystickID id) {
    int i = pad_of(id);
    if (i < 0) return;
    if (g_cur == id) { rh_detach(g_pad[i].gp); g_cur = 0; rest(); }
    memset(&g_pad[i], 0, sizeof g_pad[i]);
}
void nnpad_rh_set_pad_cfg(SDL_JoystickID id, int rumble_on, int hd_on, float strength) {
    int i = pad_of(id);
    (void)strength;
    if (i < 0) return;
    g_pad[i].on = rumble_on; g_pad[i].hd = hd_on;
    if (id == g_cur && !rumble_on) nnpad_rh_silence(id);
}
int nnpad_rh_is_claimed(SDL_JoystickID id) { int i = pad_of(id); return i >= 0 && id == g_cur && rh_is_active(g_pad[i].gp); }
int nnpad_rh_push(SDL_JoystickID id, int dev, float al, float fl, float ah, float fh) {
    const float v[4] = {al, fl, ah, fh};
    g_want = id;
    if (!nnpad_rh_is_claimed(id)) return 0;
    handle_send(dev & 1, g_pad[pad_of(id)].on ? v : k_rest);
    g_at = hos_now_ns();
    return 1;
}
void nnpad_rh_silence(SDL_JoystickID id) { if (id && id == g_cur) { handle_send(0, k_rest); handle_send(1, k_rest); g_at = 0; } }
void nnpad_rh_input_state(SDL_JoystickID id, uint8_t l2, uint8_t r2, int other_l, int other_r) { (void)id; (void)l2; (void)r2; (void)other_l; (void)other_r; }      /* the bridge reads the pad itself */
void nnpad_rh_poll(void) {
    choose();
    /* the game sends a value when it changes; the bridge rests a side after 250 ms without one */
    int64_t now = hos_now_ns();
    if (!g_at || now - g_at < 100000000LL) return;
    handle_send(0, g_v[0]); handle_send(1, g_v[1]);
    g_at = g_v[0][0] > 0 || g_v[0][2] > 0 || g_v[1][0] > 0 || g_v[1][2] > 0 ? now : 0;      /* resting: nothing to hold */
}
int nnpad_rh_loaded(void) { return rh_load(); }
#else
void nnpad_rh_init(int quiet) { (void)quiet; }
void nnpad_rh_shutdown(void) {}
void nnpad_rh_attach(SDL_JoystickID id, SDL_Gamepad *gp, SDL_Joystick *js, int wireless, int rumble_on, int hd_on, float strength) { (void)id; (void)gp; (void)js; (void)wireless; (void)rumble_on; (void)hd_on; (void)strength; }
void nnpad_rh_detach(SDL_JoystickID id) { (void)id; }
void nnpad_rh_set_pad_cfg(SDL_JoystickID id, int rumble_on, int hd_on, float strength) { (void)id; (void)rumble_on; (void)hd_on; (void)strength; }
int nnpad_rh_is_claimed(SDL_JoystickID id) { (void)id; return 0; }
int nnpad_rh_push(SDL_JoystickID id, int dev, float al, float fl, float ah, float fh) { (void)id; (void)dev; (void)al; (void)fl; (void)ah; (void)fh; return 0; }
void nnpad_rh_silence(SDL_JoystickID id) { (void)id; }
void nnpad_rh_input_state(SDL_JoystickID id, uint8_t l2, uint8_t r2, int other_l, int other_r) { (void)id; (void)l2; (void)r2; (void)other_l; (void)other_r; }
void nnpad_rh_poll(void) {}
int nnpad_rh_loaded(void) { return 0; }
#endif
uint32_t nnpad_rh_version(void) { return 0; }
int nnpad_rh_selftest(void) { return 0; }
