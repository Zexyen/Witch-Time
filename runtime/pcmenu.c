/* [witchtime] PC settings menu: a panel drawn by the runtime over the game, for the keys of graphics.ini.
 *
 * Open: F1 on the keyboard, or Start + Select (Plus + Minus) on player 1's controller; seen at the game's own pad reads
 * (pcmenu_gate, nnhid.c), so nothing runs while it is closed but one key and one mask test per read. While it is open:
 *   - the game is held: every guest thread stops at its next SDK call (hostrt.c g_guest_frozen, the console's suspension);
 *     its sound runs dry; the game's pad reads (none while held) get an idle pad, and after the menu
 *     closes too, until the buttons that closed it are let go;
 *   - a thread of its own reads player 1 (nnhid_menu_read: test scripts, the keyboard player's keys, the first controller),
 *     the arrow keys / Enter / Escape / F1 and the mouse, and posts a job to the render thread about 60 times a second that
 *     presents the game's last picture again with the panel over it (nvn_vk_pcmenu.c).
 * Controls: up / down choose a row, left / right (or A / Enter, B / Escape closes) change it; the mouse: point at a row,
 * click on the value (on '‹' for the one before). A change is written to graphics.ini at once (gfx_option_set: comments and
 * other keys kept) and applied while the game runs where the runtime can: vsync
 * (present mode and pacing), the window (Linux), model detail, film grain, aspect,
 * resolution_scale (when the panel closes, so that going past 3.0 does not make its images; from the game's Options rows at
 * once: nvn_vk_draw.c rs_apply). The rest (frame_rate) is marked "applies at the next start". A key set by an environment
 * variable is shown and locked.
 * Rows with `optional` appear only when graphics.ini has their key (for keys of later builds; a frame-rate cap: one more row,
 * and its live field in gfx_option_set). Anisotropic filtering and the mip bias are fixed (16, -1; gfx_options.c) and have no rows since 2026-11-10.
 * The panel: drawn on the CPU (BGRA) when something changes, text with stb_truetype (third_party/, public domain / MIT) in
 * subsets of Marcellus and Source Sans 3 (SIL OFL 1.1, third_party/OFL-*.txt), embedded with #embed, the pictures from
 * runtime/art the same way; opaque, the whole window: the launcher's look (launcher/ui/witch.rcss). The same drawing
 * makes the first-start screen (draw_prep) for nvn_vk_draw.c.
 * Some rows are not graphics.ini's: button_prompts, swap_confirm, layout and deadzone, of controllers.ini, shown by the game when it runs on (prompts.c).
 * Three pages, Graphics, Controls and Mods, as tabs by the title: L / R on the pad, Q / E on the keyboard (the tab before,
 * the tab after) or a click change page. Mods (issue 253) is there only when a mod in the mods folder has code mod switches
 * (nnfs.c mod_switch_mod_count; none: two tabs): a row a mod, Off / On, On while any of its switches runs. A change switches
 * the game's code while the panel holds the game (each thread at its next SDK call: a mod works as the game next runs its
 * code, one that sets a value once only after a reload) and writes config/mods.ini, so the next start keeps it; while any
 * code mod is on, achievements are not given (achievements.c). The rows are read from nnfs.c when the panel opens and the
 * page is entered.
 * A page of more than 10 rows scrolls with the chosen row (a bar at the right shows where; the mouse: press or drag on it).
 * Controls has the four rows of controllers.ini and Rebind buttons, which opens a page under it (back returns) with the
 * buttons of gameplay by character (docs/RE_NOTES.md section 9): A on a row, then the button
 * to use for it, or left / right to go through them (for a player without a pad to press). A button already in use changes
 * places with the row's: a layout stays one button per action. From the game's Options, Controller, Controls the panel
 * opens on that page, and back closes it.
 * The last row of the first page, Quit to desktop (issues 212, 277): A twice ends the game as closing its window does (display_quit).
 * Test aids: WT_PCMENU_SHOT=<folder> (nvn_vk_pcmenu.c), WT_PCMENU_OPEN=<seconds> opens it that long after the first pad
 * read (for scripted runs without keys), WT_PCMENU_LOG=1 logs each input step. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <time.h>
#include "gfx_options.h"
#include "rebind.h"
#include "svg_rast.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb_truetype.h"

static const unsigned char k_font_head[] = {               /* Marcellus (SIL OFL 1.1, third_party/OFL-Marcellus.txt): titles */
#embed "third_party/Marcellus-pcmenu.ttf"
};
static const unsigned char k_font_ui[] = {                 /* Source Sans 3 Regular and SemiBold (SIL OFL 1.1, third_party/OFL-SourceSans3.txt) */
#embed "third_party/SourceSans3-pcmenu.ttf"
};
static const unsigned char k_font_uib[] = {
#embed "third_party/SourceSans3-SemiBold-pcmenu.ttf"
};

extern volatile LONG g_guest_frozen;                       /* hostrt.c */
extern volatile LONG g_display_close;                      /* display.c: the window is being closed (the game must run to exit) */
__declspec(dllimport) extern volatile int game_model_lod;      /* game_shim_eh.c (the game library) */
__declspec(dllimport) extern volatile int game_effects;        /* [witchtime] issue 434: game_shim_eh.c h_effect_play */
void nnhid_menu_read(uint64_t *buttons, int *lx, int *ly, int swap_ab);       /* nnhid.c */
__declspec(dllimport) extern volatile int game_hud_centre;        /* [witchtime] game_shim_eh.c h_ui_element */
int nnhid_menu_key(int vk);
int nnhid_menu_any_vk(void);                              /* the first key or mouse button down that can be bound (not F1, Esc) */
uint32_t nnhid_menu_pad(void);
int nvn_front_post_pcmenu(void);                           /* nvn_gl.c: 0 = not the Vulkan renderer */
int nvn_vk_hdr_on(void);                                   /* nvn_vk.c: the picture goes out as HDR now */
void display_vsync_apply(void);                            /* display.c */
int display_window_apply(void);
void display_quit(void);                                   /* the window's close, asked from here */
void display_mouse_want(int on);
int display_mouse_wheel_take(void);
int nnpad_mouse_cfg(float *sens, int *invert);             /* nnpad_sdl.c */
int nnpad_mouse_cam_set(const char *val);
int nnpad_mouse_sens_set(const char *val);
int nnpad_mouse_inv_set(const char *val);
int nnpad_kb_vk(int idx);
int nnpad_kb_set(int idx, int vk_packed);
int nnpad_kb_reset(void);
const char *nnpad_prompts_setting(void);
int nnpad_prompts_set(const char *val);
const char *nnpad_menu_swap_setting(void);
int nnpad_menu_swap_set(const char *val);
int nnpad_menu_swapped(void);
const char *nnpad_layout_setting(void);
int nnpad_layout_set(const char *val);
const char *nnpad_deadzone_setting(void);
int nnpad_deadzone_set(const char *val);
const char *nnpad_mouse_spin_setting(void);
int nnpad_mouse_spin_set(const char *val);
int nnpad_button_prompts(void);
int nnpad_prompts_by_letter(void);
int nnpad_bind_get(int ch, unsigned char *out);
int nnpad_bind_set(int ch, const unsigned char *b);
int options_control_type(int ch);                          /* options_row.c */
int mod_switch_mod_count(void);                            /* nnfs.c, issue 253: the mods with code mod switches (0: no Mods tab) */
const char *mod_switch_mod_name(int i);                    /* the mod's folder name */
int mod_switch_mod_get(int i);                             /* 1 when any of its switches runs now */
int mod_switch_mod_set(int i, int on);                     /* writes mods.ini and switches the game's code; 0: mods.ini not written; 2: written, but its blocks are off */
int mod_switch_any_on(void);                               /* 1 while any is on: no achievements */

/* A_QUIT: ends the game. From A_PROMPTS on the Controls page's rows: A_PROMPTS, A_MENU_SWAP, A_LAYOUT, A_DEADZONE keys of controllers.ini (A_MOUSE_CAM .. A_MOUSE_SPIN too, on the keys' page), A_PAGE opens a page of its own (slot: 2 the pad's buttons, rows from A_CHAR on; 3 the keyboard and mouse, issue 338, rows from A_KB_RESET on). A_MOD: the Mods page's rows (issue 253), slot = the mod */
enum { A_LIVE, A_MODEL, A_EFFECTS, A_VSYNC, A_WINDOW, A_SIZE, A_SCALE, A_RESTART, A_HUD, A_GFX_PRESET, A_QUIT, A_PROMPTS, A_MENU_SWAP, A_LAYOUT, A_DEADZONE, A_PAGE, A_CHAR, A_PRESET, A_BIND, A_KB_RESET, A_MOUSE_CAM, A_MOUSE_SENS, A_MOUSE_INV, A_MOUSE_SPIN, A_KB, A_MOD };
#define ROW_VALUES 31
typedef struct {
    const char *key, *label, *help, *env, *dflt;           /* dflt: the reader's value when the key is not in the file */
    int apply, optional;
    const char *val[ROW_VALUES], *name[ROW_VALUES];
    int slot;                                              /* A_BIND: the Pro button that does this in Type A; A_KB: the [keyboard] binding 0..24 (nnpad_kb_vk); A_PAGE: the page */
} Row;
#define BIND(key, label, slot) {key, label, "A, then the button to use (it changes places with the one that had it). Left / right go through them.", NULL, NULL, A_BIND, 0, {0}, {0}, slot}
#define KB(key, label, slot) {key, label, "A or a click, then the key or mouse button to use (it changes places with the action that had it). Left / right: first or second key. Del clears.", NULL, NULL, A_KB, 0, {0}, {0}, slot}
/* issue 253: not keys of graphics.ini; the label is the mod's folder name (row_label) */
#define MOD(n) {"mod_" #n, "Code mod", "A code mod from the mods folder. It switches now and works as the game next runs its code (some only after a reload), and stays so at the next start (config/mods.ini). While any code mod is on, achievements are not given.", NULL, "on", A_MOD, 0, {"off", "on"}, {"Off", "On"}, n}
#define NMOD 32                                                /* shortcut: mods past the 32nd get no row; raise NMOD (and the MOD rows) if players have more */
static const Row k_rows[] = {
    {"window", "Display mode", "Windowed: a window of the size below. Borderless and fullscreen cover the monitor the window is on.", NULL, "windowed", A_WINDOW, 0,
     {"windowed", "borderless", "fullscreen"}, {"Windowed", "Borderless", "Fullscreen"}},
    {"size", "Window size", "The window's size in windowed mode. The game is drawn at the internal resolution and shown at this size.", "WT_WINDOW", NULL, A_SIZE, 0,
     {"1280x720", "1600x900", "1920x1080", "2560x1440", "3840x2160"}, {"1280 \xC3\x97 720", "1600 \xC3\x97 900", "1920 \xC3\x97 1080", "2560 \xC3\x97 1440", "3840 \xC3\x97 2160"}},
    {"vsync", "Vertical sync", "Auto: locked to a 60 / 120 / 240 Hz display, else the game paces itself at 60. Off: no waiting, tearing allowed. On: waits for the display, no tearing.", "WT_VK_PRESENT", "auto", A_VSYNC, 0,
     {"auto", "display", "clock", "off", "on", "mailbox"}, {"Auto", "Display", "Clock", "Off", "On", "Mailbox"}},
    {"frame_rate", "Frame rate (experimental)", "Target frame rate (30 to 960 in graphics.ini), keeping real time down to 15 fps. Below 60 caps cleanly for weaker hardware; above 60 some effects, input windows and countdowns may still differ from 60. Applies at the next start.", NULL, "60", A_RESTART, 0,
     {"30", "40", "60", "90", "120", "144", "165", "240"}, {"30 fps", "40 fps", "60 fps", "90 fps", "120 fps", "144 fps", "165 fps", "240 fps"}},
    {"graphics_preset", "Graphics preset", "Sets internal resolution, HUD upscaling, ambient occlusion, debanding and model detail together. Each can still be changed on its own afterwards.", NULL, "medium", A_GFX_PRESET, 0,
     {"low", "medium", "high", "ultra"}, {"Low", "Medium", "High", "Ultra"}},      /* [witchtime] from Moon River #133 (gfx_options.c gfx_presets); Custom when the rows match none */
    {"resolution_scale", "Internal resolution", "The size the game renders at (900p is its own; 496p with console_mode = handheld). Applies when this panel closes. The first time away from 900p the game may stop for a while as its shaders are prepared.", "WT_VK_SCALE", "1.0", A_SCALE, 0,
     {"0.4", "0.5", "0.6", "0.75", "0.8", "1.0", "1.2", "1.6", "2.0", "2.4", "3.0"},
     {"360p", "450p", "540p", "675p", "720p", "900p", "1080p", "1440p", "1800p", "2160p", "2700p"}},
    {"model_lod", "Model detail", "Highest: models keep their finest detail at any distance and far ones stay drawn. Weaker GPUs may lose frame rate.", "WT_MODEL_LOD", "game", A_MODEL, 0,
     {"game", "highest"}, {"Game", "Highest"}},
    {"film_grain", "Film grain", "The game's moving noise over the picture. Off: a clean picture; the vignette stays.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}},
    {"upscaler", "Upscaling", "TAA is lightweight built-in temporal AA/upscaling. FSR 1 is fast single-frame spatial upscaling for integrated and older GPUs (works at any resolution, including below 900p). Experimental temporal modes: FSR 3.1, DLSS, FSR 4 or XeSS smooth edges over frames and upscale above 900p. DLAA and DLSS (Windows and Linux), FSR 4 and XeSS (Windows) need their vendor's files beside witch-time (Get DLSS, Get FSR 4 and Get XeSS in the launcher's Upscaling settings), else FSR 3.1 runs. Applies when this panel closes.", "WT_UPSCALER", "off", A_SCALE, 0,
     {"off", "fsr3", "fsr3_quality", "fsr3_balanced", "fsr3_performance", "fsr3_ultra_performance", "dlaa", "dlss_quality", "dlss_balanced", "dlss_performance", "dlss_ultra_performance",
      "fsr4", "fsr4_quality", "fsr4_balanced", "fsr4_performance", "fsr4_ultra_performance", "xess", "xess_quality", "xess_balanced", "xess_performance", "xess_ultra_performance",
      "fsr1", "fsr1_quality", "fsr1_balanced", "fsr1_performance", "fsr1_ultra_performance",
      "taa", "taa_quality", "taa_balanced", "taa_performance", "taa_ultra_performance"},
     {"Off", "FSR 3 Native AA", "FSR 3 Quality", "FSR 3 Balanced", "FSR 3 Performance", "FSR 3 Ultra Performance", "DLAA", "DLSS Quality", "DLSS Balanced", "DLSS Performance", "DLSS Ultra Performance",
      "FSR 4 Native AA", "FSR 4 Quality", "FSR 4 Balanced", "FSR 4 Performance", "FSR 4 Ultra Performance", "XeSS Native AA", "XeSS Quality", "XeSS Balanced", "XeSS Performance", "XeSS Ultra Performance",
      "FSR 1", "FSR 1 Quality", "FSR 1 Balanced", "FSR 1 Performance", "FSR 1 Ultra Performance",
      "TAA", "TAA Quality", "TAA Balanced", "TAA Performance", "TAA Ultra Performance"}},      /* [witchtime] issue 190: the DLSS values need an NVIDIA RTX GPU and the player's nvngx_dlss.dll (Linux: libnvidia-ngx-dlss.so.<version>); else FSR runs */
    {"sharpness", "Sharpness", "Sharpens the picture after the upscaler (FSR 1, FSR 3, DLSS, FSR 4, XeSS or TAA alike). Needs Upscaling on. High values can show bright outlines and more noise.", "WT_SHARPNESS", "0", A_LIVE, 0,
     {"0", "20", "40", "60", "80", "100"}, {"Off", "20 %", "40 %", "60 %", "80 %", "100 %"}},      /* [witchtime] issue 119 (nvn_vk_fsr.c fsr_run) */
    {"frame_generation", "Frame generation", "Experimental. Doubles the on-screen frame rate (needs 2x display refresh, e.g. 60 Hz for 30 fps / 120 Hz for 60 fps, or vsync off). Motion Warp is built in (all platforms, any upscaler, 0 added latency). FSR and DLSS (Windows) need a temporal upscaler (FSR 3, DLSS, FSR 4, XeSS or TAA) and their DLLs beside witch-time.exe.", "WT_FRAMEGEN", "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}},      /* [witchtime] issue 119 (nvn_vk_fg.c) */
    {"frame_generator", "Frame generation: type", "Motion Warp: built-in lightweight extrapolation (works on all GPUs/platforms with any upscaler, including FSR 1 and Off, no extra files). FSR / DLSS (Windows): vendor DLLs beside witch-time.exe.", NULL, "fsr", A_LIVE, 0,
     {"fsr", "dlss", "warp"}, {"FSR", "DLSS", "Motion Warp"}},
    {"frame_generation_hud", "Frame generation: HUD", "On: the generator also gets each frame without the HUD, so health bars, the combo counter and prompts stay sharp on generated pictures. Off: the finished frame only (the HUD can smear). Try Off if the HUD flickers.", "WT_FG_HUD", "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}},      /* [witchtime] issue 119 (nvn_vk_fg.c fg_draw) */
    {"deband", "Debanding", "Smooths the blocky color bands of dark skies, fog and glows. Edges and texture are kept. Off shows the picture exactly as the game draws it.", "WT_DEBAND", "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}},      /* [witchtime] from Moon River #75 (nvn_vk_draw.c deband_want) */
    {"ambient_occlusion", "Ambient occlusion", "Soft shadows where surfaces meet: corners, creases and the ground under characters, worked out from the scene's depth (the game has none of its own). Costs some GPU time. Applies live.", "WT_AO", "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}},
    {"ambient_occlusion_strength", "Ambient occlusion: strength", "How dark the ambient occlusion gets. 100 % is the full effect; lower is subtler. Applies live.", NULL, "75", A_LIVE, 0,
     {"25", "50", "75", "100"}, {"25 %", "50 %", "75 %", "100 %"}},
    {"ambient_occlusion_radius", "Ambient occlusion: radius", "How far the shading reaches. Small keeps it to creases and contact shadows; large also darkens wide corners and the ground around characters. Applies live.", NULL, "1", A_LIVE, 0,
     {"0.25", "0.5", "1", "2"}, {"0.25 m", "0.5 m", "1 m", "2 m"}},
    {"color_depth", "Color depth", "16-bit: the window picture the game draws its scene and HUD into keeps 16 bits a colour instead of 8, so fog, glows and dark skies keep their fine steps (dithered once at the end). Costs some GPU time and memory. Applies at the next start.", "WT_COLOR_DEPTH", "8", A_RESTART, 0,
     {"8", "16"}, {"8-bit (Game)", "16-bit"}},      /* [witchtime] from Moon River #152 (nvn_vk_draw.c rt16_on) */
    {"effects", "Effects", "Game: every effect and particle as on the console. Reduced: hides the player's and weapons' own trails and sparkles in fights while keeping enemy attacks, hit flashes and blood.", "WT_EFFECTS", "game", A_EFFECTS, 0,
     {"game", "reduced"}, {"Game", "Reduced"}},      /* [witchtime] issue 434 (game_shim_eh.c h_effect_play) */
    {"hdr", "HDR", "Auto: HDR output while the desktop's HDR is on for this monitor. The scene's lights go above white, up to HDR peak; menus and the HUD stay at white.", NULL, "auto", A_LIVE, 0,
     {"auto", "off", "on"}, {"Auto", "Off", "On"}},
    {"hdr_paper_white", "HDR white", "How bright the game's white is with HDR on. Auto: the desktop's brightness of SDR programs.", NULL, "auto", A_LIVE, 0,
     {"auto", "100", "150", "200", "250", "300", "400"}, {"Auto", "100 nits", "150 nits", "200 nits", "250 nits", "300 nits", "400 nits"}},
    {"hdr_peak", "HDR peak", "How bright the scene's brightest parts get with HDR on: your monitor's peak brightness. Auto: what the desktop says (Linux), 1000 on Windows.", NULL, "auto", A_LIVE, 0,
     {"auto", "400", "600", "800", "1000", "1500", "2000", "4000"}, {"Auto", "400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits", "2000 nits", "4000 nits"}},
    {"aspect", "Picture fit", "Keep shape: the picture keeps its shape, with black bars on a window of another shape. Stretch: it fills the window.", NULL, "keep", A_LIVE, 0,
     {"keep", "stretch"}, {"Keep shape", "Stretch"}},
    {"aspect_ratio", "Aspect ratio", "Fixed: the game's 16:9. Unlocked: the window's shape at the start (borderless and fullscreen: the monitor's); wider shows more at the sides, narrower more above and below.", "RECOMPS_ASPECT", "16:9", A_RESTART, 0,
     {"16:9", "auto"}, {"Fixed", "Unlocked"}},
    {"hud_area", "HUD layout", "With an aspect ratio other than 16:9. Full Screen: health, gauges and score at the screen's edges. Centered: in a 16:9 area in the middle.", NULL, "screen", A_HUD, 0,
     {"screen", "16:9"}, {"Full Screen", "Centered"}},
    {"hud_upscale", "HUD upscaling", "Sharpens HUD and UI textures on the GPU (edge-directed + neural filter). 2\xC3\x97 uses less VRAM; 4\xC3\x97 is sharpest for 4K. Applies live.", "WT_HUD_UPSCALE", "off", A_LIVE, 0,
     {"off", "2x", "4x"}, {"Off", "2\xC3\x97", "4\xC3\x97"}},
    {"frame_time_overlay", "Performance overlay", "The frame rate and the frame time of the last second, at the top right of the picture.", NULL, "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}},
    {"audio_output", "Audio output", "Stereo: the game mixes down to two channels, as a console set to stereo. Surround: the game's own 5.1 mix goes to your sound device (fewer speakers get it mixed down). Applies at the next start.", "WT_AUDIO_CHANNELS", "stereo", A_RESTART, 0,
     {"stereo", "surround"}, {"Stereo", "Surround (5.1)"}},
    {"volume", "Volume", "The game's loudness. 100 % is the game's own level; above it the loudest passages can distort.", NULL, "100", A_LIVE, 0,
     {"0", "25", "50", "75", "100", "125", "150", "175", "200"}, {"Muted", "25 %", "50 %", "75 %", "100 %", "125 %", "150 %", "175 %", "200 %"}},
    {"language", "Language", "The game's language. Auto follows your system display language. Applies at the next start.", "WT_LANGUAGE", "auto", A_RESTART, 0,
     {"auto", "en-US", "fr", "de", "it", "es", "ja", "ko", "zh-Hans", "zh-Hant", "ru"},
     {"Auto", "English", "French", "German", "Italian", "Spanish", "Japanese", "Korean", "Chinese (Simp.)", "Chinese (Trad.)", "Russian"}},
    {"quit", "Quit to desktop", "Ends the game, as closing its window does. Progress since the last save is lost. A asks once more first.", NULL, "quit", A_QUIT, 0,
     {"quit"}, {"Quit"}},      /* issues 212, 277: a pad-only player in fullscreen had no way out */
    {"bind_character", "Character", "Each character keeps a layout.", NULL, "bayonetta", A_CHAR, 0, {"bayonetta", "viola"}, {"Bayonetta", "Viola"}},
    {"bind_preset", "Preset", "The game's four control types, as a start. Game's setting: no layout, what the save had.", NULL, "game", A_PRESET, 0,
     {"game", "a", "b", "c", "d"}, {"Game's setting", "Type A", "Type B", "Type C", "Type D"}},
    BIND("bind_punch", "Punch", 2), BIND("bind_kick", "Kick", 0), BIND("bind_jump", "Jump", 1), BIND("bind_shoot", "Shoot", 3),
    BIND("bind_dodge", "Dodge", RB_ZR), BIND("bind_demon", "Demon Slave", RB_ZL), BIND("bind_weapon", "Weapon Switch", RB_L),
    BIND("bind_stance", "Stance Change", RB_R), BIND("bind_lock", "Camera / Lock On", 5), BIND("bind_way", "Waypoint", 4),
    BIND("bind_d1", "Demon Select, left", 12), BIND("bind_d2", "Demon Select, up", 13), BIND("bind_d3", "Demon Select, right", 14),
    BIND("bind_taunt", "Taunt", RB_DOWN), BIND("bind_sub", "Subscreen", 11), BIND("bind_pause", "Pause", 10),
    {"button_prompts", "Button prompts", "Which buttons the game shows. Auto follows what you use, pad, keyboard or mouse. The others always show that set.", NULL, "auto", A_PROMPTS, 0,
     {"auto", "playstation", "xbox", "switch", "keyboard"}, {"Auto", "PlayStation", "Xbox", "Switch", "Keyboard"}},
    {"swap_confirm", "Swap Confirm", "Menus confirm with B and go back with A, and show it. Gameplay and the keyboard stay the same. This panel follows when it next opens.", NULL, "off", A_MENU_SWAP, 0,
     {"off", "on"}, {"Off", "On"}},
    {"layout", "Face buttons", "Position: the right button acts as A, as on a Switch. Printed letter: the button marked A, Cross as A on PlayStation pads. Prompts follow.", NULL, "auto", A_LAYOUT, 0,
     {"auto", "positional", "labels"}, {"Auto", "Position", "Printed letter"}},
    {"deadzone", "Stick dead zone", "How far a stick moves before the game sees it, both sticks. Raise it if the character or the camera moves on its own.", NULL, "0.10", A_DEADZONE, 0,
     {"0.00", "0.05", "0.10", "0.15", "0.20", "0.25", "0.30", "0.35", "0.40", "0.45", "0.50"},
     {"0 %", "5 %", "10 %", "15 %", "20 %", "25 %", "30 %", "35 %", "40 %", "45 %", "50 %"}},
    {"controls", "Rebind buttons", "Rebind every button of gameplay, for Bayonetta and for Viola. Menus keep theirs, and the game's prompts show yours.", NULL, "open", A_PAGE, 0,
     {"open"}, {"Open"}, 2},
    {"kb_controls", "Rebind keys", "Rebind the keyboard and the mouse buttons, two keys an action, and set the mouse camera. The game's prompts show the first key.", NULL, "open", A_PAGE, 0,
     {"open"}, {"Open"}, 3},
    /* issue 338: the keyboard and mouse page, [keyboard] of controllers.ini */
    {"kb_reset", "Reset to defaults", "Every key, mouse button and mouse setting as the game came. A asks once more first.", NULL, "reset", A_KB_RESET, 0,
     {"reset"}, {"Reset"}},
    {"mouse_camera", "Mouse camera", "The mouse moves the camera while the game window is in front. Esc or Alt+Tab lets the cursor go. Right stick: as a stick, with its dead zone and top speed.", NULL, "on", A_MOUSE_CAM, 0,
     {"off", "stick", "on"}, {"Off", "Right stick", "On"}},
    {"mouse_sensitivity", "Mouse sensitivity", "How far the mouse turns the camera. 1.0\xC3\x97: about 0.06 degrees a count.", NULL, "1.0", A_MOUSE_SENS, 0,
     {"0.25", "0.5", "0.75", "1.0", "1.25", "1.5", "2.0", "2.5", "3.0"},
     {"0.25\xC3\x97", "0.5\xC3\x97", "0.75\xC3\x97", "1.0\xC3\x97", "1.25\xC3\x97", "1.5\xC3\x97", "2.0\xC3\x97", "2.5\xC3\x97", "3.0\xC3\x97"}},
    {"mouse_invert_y", "Invert mouse Y", "On: the mouse up turns the camera down.", NULL, "off", A_MOUSE_INV, 0,
     {"off", "on"}, {"Off", "On"}},
    {"mouse_spin", "Mouse spin", "Circle the mouse for 360-degree attacks, Bullet Climax, Demon Slave spins, spin QTEs and Hourglass wheels (with Mouse camera on). WASD always works too.", NULL, "on", A_MOUSE_SPIN, 0,
     {"off", "on"}, {"Off", "On"}},      /* issue 194 */
    KB("kb_punch", "Punch", 2), KB("kb_kick", "Kick / Confirm", 0), KB("kb_jump", "Jump / Back", 1), KB("kb_shoot", "Shoot", 3),
    KB("kb_dodge", "Dodge", RB_ZR), KB("kb_demon", "Demon Slave", RB_ZL), KB("kb_weapon", "Weapon Switch", RB_L),
    KB("kb_stance", "Stance Change", RB_R), KB("kb_lock", "Camera / Lock On", 5), KB("kb_way", "Waypoint", 4),
    KB("kb_d1", "Demon Select / Menu, left", 12), KB("kb_d2", "Demon Select / Menu, up", 13), KB("kb_d3", "Demon Select / Menu, right", 14),
    KB("kb_taunt", "Taunt / Menu, down", RB_DOWN), KB("kb_sub", "Subscreen", 11), KB("kb_pause", "Pause", 10),
    KB("kb_move_u", "Move up", 17), KB("kb_move_d", "Move down", 19), KB("kb_move_l", "Move left", 16), KB("kb_move_r", "Move right", 18), KB("kb_walk", "Walk", 24),
    KB("kb_cam_u", "Camera up", 21), KB("kb_cam_d", "Camera down", 23), KB("kb_cam_l", "Camera left", 20), KB("kb_cam_r", "Camera right", 22),
    /* issue 253: the Mods page, a slot a mod (shown while n < mod_switch_mod_count()) */
    MOD(0), MOD(1), MOD(2), MOD(3), MOD(4), MOD(5), MOD(6), MOD(7), MOD(8), MOD(9), MOD(10), MOD(11), MOD(12), MOD(13), MOD(14), MOD(15),
    MOD(16), MOD(17), MOD(18), MOD(19), MOD(20), MOD(21), MOD(22), MOD(23), MOD(24), MOD(25), MOD(26), MOD(27), MOD(28), MOD(29), MOD(30), MOD(31),
};
#define NROW ((int)(sizeof k_rows / sizeof k_rows[0]))

static SRWLOCK g_lock = SRWLOCK_INIT;
static volatile LONG g_open, g_work, g_job;
static ULONGLONG g_open_at, g_close_at;                    /* the opening's and the closing's start (the GPU path animates them: pcmenu_gpu_scene) */
#define PCM_OPEN_MS 320                                        /* the opening: a quick start, a gradual finish (ease_out) */
#define PCM_CLOSE_MS 220                                       /* the closing: the same way back, quicker */
static volatile LONG g_release;                            /* a bit per npad id: that player still holds what was pressed in the menu */
static int g_sel, g_cur[NROW], g_start[NROW], g_shown[NROW], g_lock_why[NROW], g_inited, g_said_restart[NROW], g_nowin;
static char g_raw[NROW][32];                               /* a value of the file that is none of the row's: shown as it is */
static unsigned g_ver;
static int g_env_set[NROW];
static int g_swap;                                         /* swap_confirm as this opening of the panel began: a change must not turn the press that made it into "close" */
static int g_quit_ask;                                    /* the Quit row (or the keys' Reset row) was pressed once: the next press on it does it */
#define PCM_VIS 10                                             /* the rows a page shows at once (the launcher's) */
static int g_scroll, g_bar[4], g_bar_n;                    /* the first row shown, of the page's; the scroll bar's box and the page's rows (0: no bar) */
static int g_page, g_direct, g_tab_r[3][4];                /* the page: 0 Graphics, 1 Controls, 2 its buttons (g_direct: opened there, so back closes), 3 its keys, 4 Mods; the tabs' boxes (clicks) */
static int g_mods, g_mod_fail = -1, g_mod_why;                        /* issue 253: the mods with switches (0: two tabs); the Mods row whose mods.ini write failed */
static int g_kb[25], g_kb_col, g_cap_col;                  /* issue 338: the keys shown (first | second << 8); the column chosen (0 first key, 1 second) and the one that waits */
static int g_ch, g_cap = -1, g_fam, g_letter;              /* the character shown; the row that waits for a button; the button names */
static uint8_t g_b[2][16];                                 /* the layouts shown: as saved, else the game's type */
static int g_b_on[2];                                      /* saved */
/* the environment as the program started (gfx_options sets WT_MODEL_LOD / RECOMPS_ASPECT itself, later) */
__attribute__((constructor)) static void pcmenu_env(void) {
    for (int i = 0; i < NROW; i++) g_env_set[i] = k_rows[i].env && getenv(k_rows[i].env) != NULL;
}
/* [witchtime] Android: no window, keyboard, mouse, upscaler libraries or HDR desktop there, and the game's screen always takes the phone's shape (gfx_options.c), so their rows are in neither this panel nor
 * the Options tab (options_row.c). kb_controls is the only way to the keys' page. */
int pcmenu_key_hidden(const char *key) {
#ifdef __ANDROID__
    static const char *const k[] = {"window", "size", "upscaler", "sharpness", "frame_generation", "frame_generator", "frame_generation_hud", "hdr", "hdr_paper_white", "hdr_peak", "aspect", "aspect_ratio", "kb_controls"};
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) if (!strcmp(key, k[i])) return 1;
#else
    (void)key;
#endif
    return 0;
}
static int row_on(int i) { return g_shown[i] && g_page == (k_rows[i].apply == A_MOD ? 4 : k_rows[i].apply >= A_KB_RESET ? 3 :k_rows[i].apply >= A_CHAR ? 2 : k_rows[i].apply >= A_PROMPTS) && (strncmp(k_rows[i].key, "hdr_", 4) || nvn_vk_hdr_on()); }      /* HDR's two brightness rows: while the picture goes out as HDR */
static int row_count(int i) { if (k_rows[i].apply == A_BIND) return 16; int n = 0; while (n < ROW_VALUES && k_rows[i].val[n]) n++; return n; }
static int find_val(int i, const char *v) {
    for (int k = 0; k < row_count(i); k++) {
        if (!_stricmp(k_rows[i].val[k], v)) return k;
        char *e; double a = strtod(v, &e), b = atof(k_rows[i].val[k]);       /* numbers: 1 = 1.0, 0.50 = 0.5 */
        if (e != v && !*e && strspn(k_rows[i].val[k], "+-.0123456789") == strlen(k_rows[i].val[k]) && fabs(a - b) < 1e-6) return k;
    }
    return -1;
}
static void binds_show(void) {                             /* the Controls rows from the layouts */
    for (int i = 0; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (r->apply == A_CHAR) g_cur[i] = g_ch;
        else if (r->apply == A_BIND) g_cur[i] = g_b[g_ch][r->slot];
        else if (r->apply == A_PRESET) {
            g_cur[i] = g_b_on[g_ch] ? -1 : 0;
            for (int t = 0; t < 4 && g_cur[i] < 0; t++) { uint8_t p[16]; rb_preset(g_ch, t, p); if (!memcmp(p, g_b[g_ch], 16)) g_cur[i] = t + 1; }
            if (g_cur[i] < 0) snprintf(g_raw[i], sizeof g_raw[i], "Custom");
        } else continue;
        g_start[i] = g_cur[i];
    }
}
static void kb_show(void) {                                /* the keys' rows from controllers.ini as it is now; a key's g_cur is its two keys */
    float sens = 1; int inv = 0, cam = nnpad_mouse_cfg(&sens, &inv);
    char sv[16];
    snprintf(sv, sizeof sv, "%.4g", sens);
    for (int k = 0; k < 25; k++) g_kb[k] = nnpad_kb_vk(k);
    for (int i = 0; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (r->apply == A_KB) g_cur[i] = g_kb[r->slot];
        else if (r->apply == A_MOUSE_CAM) g_cur[i] = cam == 2 ? 1 : cam ? 2 : 0;
        else if (r->apply == A_MOUSE_INV) g_cur[i] = inv != 0;
        else if (r->apply == A_MOUSE_SPIN) g_cur[i] = find_val(i, nnpad_mouse_spin_setting());
        else if (r->apply == A_MOUSE_SENS) { if ((g_cur[i] = find_val(i, sv)) < 0) snprintf(g_raw[i], sizeof g_raw[i], "%s\xC3\x97", sv); }
    }
}
static void binds_load(void) {
    for (int ch = 0; ch < 2; ch++) if (!(g_b_on[ch] = nnpad_bind_get(ch, g_b[ch]))) rb_preset(ch, options_control_type(ch), g_b[ch]);
    binds_show();
    kb_show();
    for (int i = 0; i < NROW; i++) if (k_rows[i].apply >= A_KB_RESET) g_start[i] = g_cur[i];
}
static int bind_assign(int slot, int button) {             /* the button that had it takes the row's old one */
    uint8_t *r = g_b[g_ch];
    for (int b = 0; b < 16; b++) if (r[b] == button) r[b] = r[slot];
    r[slot] = (uint8_t)button;
    g_b_on[g_ch] = 1;
    return nnpad_bind_set(g_ch, r);
}
static void mods_show(void) {                              /* issue 253: the Mods rows from nnfs.c as it is now */
    g_mods = mod_switch_mod_count();
    if (g_mods > NMOD) g_mods = NMOD;
    for (int i = 0; i < NROW; i++)
        if (k_rows[i].apply == A_MOD) { g_shown[i] = k_rows[i].slot < g_mods; g_cur[i] = g_start[i] = g_shown[i] && mod_switch_mod_get(k_rows[i].slot) != 0; }
}
static int tab_of(int page) { return page == 4 ? 2 : page != 0; }      /* Rebind buttons and keys are under Controls */
static int tab_page(int tab) { return tab == 2 ? 4 : tab; }
static void page_go(int page) {
    if (page == 4) mods_show();
    g_page = page; g_cap = -1; g_quit_ask = 0; g_kb_col = 0; g_mod_fail = -1;
    if (page != 2) g_direct = 0;
    g_sel = 0;
    while (g_sel < NROW - 1 && !row_on(g_sel)) g_sel++;
}
static void preset_show(int first) {                       /* the preset row from what runs: a preset, or Custom */
    int p = gfx_preset_match(gfx_options());
    for (int i = 0; i < NROW; i++) {
        if (k_rows[i].apply != A_GFX_PRESET) continue;
        if ((g_cur[i] = p) < 0) snprintf(g_raw[i], sizeof g_raw[i], "Custom");
        if (first) g_start[i] = p;
    }
}
static void menu_init(void) {                              /* the first opening: the file's values = what runs */
    const GfxOptions *o = gfx_options();
    char v[64];
    for (int i = 0; i < NROW; i++) {
        const Row *r = &k_rows[i];
        int have = r->apply == A_SIZE || r->apply >= A_QUIT || gfx_ini_get(r->key, v, sizeof v);
        if (r->apply == A_WINDOW) { static const char *const w[3] = {"windowed", "borderless", "fullscreen"}; snprintf(v, sizeof v, "%s", w[o->window_mode]); have = 1; }      /* [witchtime] what runs: Big Picture's borderless included (gfx_options.c) */
        else if (r->apply == A_SIZE) snprintf(v, sizeof v, "%dx%d", o->width, o->height);      /* WT_WINDOW included */
        else if (r->apply == A_PROMPTS) snprintf(v, sizeof v, "%s", nnpad_prompts_setting());
        else if (r->apply == A_MENU_SWAP) snprintf(v, sizeof v, "%s", nnpad_menu_swap_setting());
        else if (r->apply == A_LAYOUT) snprintf(v, sizeof v, "%s", nnpad_layout_setting());
        else if (r->apply == A_DEADZONE) snprintf(v, sizeof v, "%s", nnpad_deadzone_setting());
        else if (r->apply == A_MOUSE_SPIN) snprintf(v, sizeof v, "%s", nnpad_mouse_spin_setting());
        else if (r->apply == A_BIND || r->apply == A_KB) { g_shown[i] = 1; continue; }
        else if (r->apply == A_MOD) continue;              /* (not graphics.ini's: mods_show) */
        else if (!have || r->apply >= A_QUIT) snprintf(v, sizeof v, "%s", r->dflt);
        g_shown[i] = (!r->optional || have) && !pcmenu_key_hidden(r->key);
        if ((g_cur[i] = find_val(i, v)) < 0) snprintf(g_raw[i], sizeof g_raw[i], "%s", v);
        g_start[i] = g_cur[i];
        g_lock_why[i] = g_env_set[i] ? 1 : r->apply == A_SIZE && g_cur[i - 1] ? 3 : 0;   /* 3: not windowed (the window row is the one above) */
    }
    preset_show(1);
    if (!g_shown[g_sel]) g_sel = 0;
    g_inited = 1;
}

/* ---------------------------------------------------------------- drawing (BGRA, on the CPU) */
/* The look (the launcher's too, launcher/ui/witch.rcss; the design page in the project files): a pearl ground crossed by an
 * indigo panel on a 22 degree diagonal with a runic stripe on its edge, settings as a staircase of rows stepping down the
 * diagonal, the chosen row a violet glow, a clockwork wheel behind, a dark message band and a pale hint band at the bottom.
 * The in-game panel (2026-11-02, Kevin's ask) is the pearl segment alone, right of the stripe, over the game's picture;
 * nothing of the indigo panel stays but the stripe on its edge (the CPU fallback, which cannot show the game there, fills
 * the left with flat indigo). Everything is laid out for 1280 x 720 and scaled by s = min(W / 1280, H / 720); the rows
 * keep to the right edge. */
static stbtt_fontinfo g_f_head, g_f_ui, g_f_uib;          /* Marcellus (titles); Source Sans 3 Regular and SemiBold */
static uint8_t *g_px;                                      /* the panel */
static int g_pw, g_ph, g_rect[4], g_for_w, g_for_h;
/* A layer: the same size as the panel, premultiplied BGRA, with the box that was drawn in. While g_to is set, put() and
 * put_pre() draw into it instead of the panel; layer_over() composes it onto the panel. The panel's moving parts (the
 * wheels) are drawn each frame between a cached ground and the layers drawn once: the hubs, then the words. */
typedef struct { uint8_t *px; int n, x0, y0, x1, y1; } Layer;              /* n: the pixels allocated */
static Layer *g_to;
static void layer_clear(Layer *l) {
    if (!l->px || l->n != g_pw * g_ph) { free(l->px); l->px = calloc((size_t)g_pw * g_ph, 4); l->n = g_pw * g_ph; }
    else memset(l->px, 0, (size_t)g_pw * g_ph * 4);
    l->x0 = g_pw; l->y0 = g_ph; l->x1 = l->y1 = 0;
}
static void layer_free(Layer *l) { free(l->px); l->px = NULL; l->n = 0; }
static void layer_over(const Layer *l) {
    if (!l->px) return;
    for (int j = l->y0; j < l->y1; j++) for (int i = l->x0; i < l->x1; i++) {
        const uint8_t *q = l->px + ((size_t)j * g_pw + i) * 4;
        if (!q[3]) continue;
        uint8_t *p = g_px + ((size_t)j * g_pw + i) * 4;
        float k = 1 - q[3] / 255.0f;
        p[0] = (uint8_t)(p[0] * k + q[0] + 0.5f); p[1] = (uint8_t)(p[1] * k + q[1] + 0.5f); p[2] = (uint8_t)(p[2] * k + q[2] + 0.5f);
    }
}
static void layer_blend(int x, int y, float b, float g, float r, float a) {   /* a premultiplied source over the layer */
    Layer *l = g_to;
    uint8_t *p = l->px + ((size_t)y * g_pw + x) * 4;
    float k = 1 - a;
    p[0] = (uint8_t)(p[0] * k + b + 0.5f); p[1] = (uint8_t)(p[1] * k + g + 0.5f); p[2] = (uint8_t)(p[2] * k + r + 0.5f); p[3] = (uint8_t)(p[3] * k + a * 255 + 0.5f);
    if (x < l->x0) l->x0 = x; if (y < l->y0) l->y0 = y; if (x + 1 > l->x1) l->x1 = x + 1; if (y + 1 > l->y1) l->y1 = y + 1;
}
static unsigned g_drawn_ver = ~0u, g_gen;
static int g_pill_x[NROW][2];                              /* a key row's two boxes: where each starts (hover, clicks) */
static int g_row_y[NROW], g_row_h, g_row_x0[NROW], g_row_x1[NROW], g_val_x0[NROW], g_val_x1[NROW], g_close_r[4];   /* row_x: a row's own span (hover, clicks) */
typedef struct { uint8_t b, g, r; } Rgb;
static const Rgb C_PEARL = {242, 237, 238}, C_PEARL_LO = {218, 209, 211}, C_INK = {46, 32, 36}, C_MUTE = {104, 88, 93},
                 C_INDIGO = {40, 22, 27}, C_INDIGO0 = {28, 15, 18}, C_INDIGO1 = {54, 27, 34}, C_INDIGO2 = {66, 33, 42}, C_STRIPE0 = {72, 33, 43}, C_STRIPE1 = {98, 45, 58},
                 C_VIOLET = {208, 73, 106}, C_VIOLET0 = {196, 60, 90}, C_LAV = {236, 144, 166}, C_LAV2 = {230, 117, 143}, C_LILAC = {247, 204, 215},
                 C_WHITE = {255, 255, 255}, C_RED = {75, 51, 229}, C_BAND = {32, 18, 22}, C_FOOT = {222, 212, 214}, C_FOOT_DK = {44, 22, 28};
#define TAN22 0.4040f                                      /* the diagonal: 22 degrees from the vertical */
static int fonts_init(void) {
    return stbtt_InitFont(&g_f_head, k_font_head, stbtt_GetFontOffsetForIndex(k_font_head, 0)) &&
           stbtt_InitFont(&g_f_ui, k_font_ui, stbtt_GetFontOffsetForIndex(k_font_ui, 0)) &&
           stbtt_InitFont(&g_f_uib, k_font_uib, stbtt_GetFontOffsetForIndex(k_font_uib, 0));
}
/* Under g_lock, before anything is drawn. The fonts have their own test: the Options screen's rows (pcmenu_key_get) call
 * menu_init without them, and a hint drawn after that read a font that was never set up (issue #245). */
static int draw_ready(void) {
    if (!g_f_ui.data && !fonts_init()) return 0;
    if (!g_inited) menu_init();
    return 1;
}
static void put(int x, int y, Rgb c, float a) {
    if (x < 0 || y < 0 || x >= g_pw || y >= g_ph || a <= 0) return;
    if (g_to) { if (a > 1) a = 1; layer_blend(x, y, c.b * a, c.g * a, c.r * a, a); return; }
    uint8_t *p = g_px + ((size_t)y * g_pw + x) * 4;
    if (a >= 1) { p[0] = c.b; p[1] = c.g; p[2] = c.r; p[3] = 255; return; }
    p[0] = (uint8_t)(p[0] + (c.b - p[0]) * a); p[1] = (uint8_t)(p[1] + (c.g - p[1]) * a); p[2] = (uint8_t)(p[2] + (c.r - p[2]) * a);
}
static Rgb mix(Rgb a, Rgb b, float t) { Rgb c = {(uint8_t)(a.b + (b.b - a.b) * t), (uint8_t)(a.g + (b.g - a.g) * t), (uint8_t)(a.r + (b.r - a.r) * t)}; return c; }
static void rect(int x, int y, int w, int h, Rgb c, float a) { for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) put(i, j, c, a); }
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
static void disc(float cx, float cy, float r, Rgb c, float ring) {      /* ring > 0: only the outline */
    for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++) for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
        float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy)), a = r - d + 0.5f;
        if (ring > 0) { float b = d - (r - ring) + 0.5f; a = a < b ? a : b; }
        put(x, y, c, a > 1 ? 1 : a);
    }
}
static void soft_disc(float cx, float cy, float r, Rgb c, float a) {     /* a glow: c fading out from the centre */
    for (int y = (int)(cy - r); y <= (int)(cy + r); y++) for (int x = (int)(cx - r); x <= (int)(cx + r); x++) {
        float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy)) / r;
        if (d < 1) put(x, y, c, a * (1 - d) * (1 - d));
    }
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
/* the picture fitted to the box (x, y, w, h), turned by `deg` about the box's centre, at the opacity `alpha`; on the window,
 * only where x < xmax(y) when clip_top is not NOCLIP (a slanted edge: xmax = clip_top + y * TAN22; it may start left of the window) */
static float g_ann0, g_ann1;                                /* set: only the ring between these fractions of the box's half is drawn */
#define NOCLIP (-1e9f)                                         /* clip_top: no slanted edge (a real edge may start left of the window: the opening) */
#define CLIPPED(c) ((c) > -1e8f)
static int g_clip_right;                                     /* set: clip_top keeps what is right of the slanted edge instead */
/* The GPU path (nvn_vk_pcmenu.c, pcmenu_gpu): the ground and the layers are still drawn here, once a version; the moving
 * parts are not drawn but listed as sprites (PcmSprite: the same box, turn, opacity, ring and slanted clip as art_blit's)
 * for the renderer to draw every frame with the art as textures. While g_emit is set, art_blit lists instead of drawing. */
typedef struct {
    int art;                                               /* pcmenu_art_pixels' id; -1 the hubs layer, -2 the words layer, -3 the ground, -4 a flat pearl */
    float x, y, w, h, deg, alpha, ann0, ann1;
    float clip_top; int clip_right;                        /* the slanted edge, as art_blit's (NOCLIP: none) */
    float clip2_top; int clip2_right;                      /* a second slanted edge, both kept */
    float y0, y1;                                          /* set (y1 > y0): only this band of rows */
} PcmSprite;
static PcmSprite *g_emit; static int g_emit_n, g_emit_max, g_gpu;
static int art_id(const Art *a);
static void art_blit(const Art *a, float x, float y, float w, float h, float alpha, float deg, float clip_top) {
    if (!a->w) return;
    if (g_emit) {
        if (g_emit_n < g_emit_max) { PcmSprite e = {art_id(a), x, y, w, h, deg, alpha, g_ann0, g_ann1, clip_top, g_clip_right, NOCLIP, 0, 0, 0}; g_emit[g_emit_n++] = e; }
        return;
    }
    float cx = x + w / 2, cy = y + h / 2, cs = cosf(deg * 3.14159265f / 180), sn = sinf(deg * 3.14159265f / 180), sx = a->w / w, sy = a->h / h;
    /* the window's box of the picture's alpha box, turned */
    float bx[2] = {x + a->bx0 / sx, x + a->bx1 / sx}, by[2] = {y + a->by0 / sy, y + a->by1 / sy}, fx0 = 1e9f, fy0 = 1e9f, fx1 = -1e9f, fy1 = -1e9f;
    for (int k = 0; k < 4; k++) {
        float dx = bx[k & 1] - cx, dy = by[k >> 1] - cy, rx = cx + dx * cs - dy * sn, ry = cy + dx * sn + dy * cs;
        if (rx < fx0) fx0 = rx; if (rx > fx1) fx1 = rx; if (ry < fy0) fy0 = ry; if (ry > fy1) fy1 = ry;
    }
    int x0 = (int)floorf(fx0) - 1, y0 = (int)floorf(fy0) - 1, x1 = (int)ceilf(fx1) + 1, y1 = (int)ceilf(fy1) + 1;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > g_pw) x1 = g_pw; if (y1 > g_ph) y1 = g_ph;
    float r0 = g_ann0 * w / 2, r1 = g_ann1 * w / 2;
    for (int j = y0; j < y1; j++) {
        int jx0 = x0, jx1 = x1;
        if (CLIPPED(clip_top)) { int e = (int)floorf(clip_top + j * TAN22); if (g_clip_right) { if (e > jx0) jx0 = e; } else if (e < jx1) jx1 = e; }
        for (int i = jx0; i < jx1; i++) {
            float dx = i + 0.5f - cx, dy = j + 0.5f - cy;
            if (g_ann1 > 0) { float rr = dx * dx + dy * dy; if (rr < r0 * r0 || rr > r1 * r1) continue; }
            float u = (dx * cs + dy * sn + w / 2) * sx, v = (-dx * sn + dy * cs + h / 2) * sy, c[4];
            if (u < 0 || v < 0 || u >= a->w || v >= a->h) continue;
            art_sample(a, u, v, c);
            if (c[3] > 0) put_pre(i, j, c, alpha);
        }
    }
}
/* the runic stripe: the text picture down the slanted band (x_top, w) over the window's height */
static void stripe_text(const Art *a, float x_top, float w, int H, float alpha) {
    if (!a->w) return;
    for (int j = 0; j < H; j++) {
        float e = x_top + j * TAN22;
        for (int i = (int)e; i < (int)(e + w) + 1; i++) {
            float u = (i + 0.5f - e) / w * a->w, v = (float)j / H * a->h, c[4];
            if (u < 0 || u >= a->w) continue;
            art_sample(a, u, v, c);
            if (c[3] > 0) put_pre(i, j, c, alpha);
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
static int art_id(const Art *a) {                           /* the art's number for the GPU path: the light wheel's 7 layers, the dark wheel's, the two hands */
    const Art *k[16] = {&g_wheel.ring1, &g_wheel.ring2, &g_wheel.base, &g_wheel.gear1, &g_wheel.gear2, &g_wheel.gear3, &g_wheel.top,
                        &g_wheel_dark.ring1, &g_wheel_dark.ring2, &g_wheel_dark.base, &g_wheel_dark.gear1, &g_wheel_dark.gear2, &g_wheel_dark.gear3, &g_wheel_dark.top, &g_hand_minute, &g_hand_hour};
    for (int i = 0; i < 16; i++) if (k[i] == a) return i;
    return -3;
}
/* the art as premultiplied BGRA, the top row first, for the renderer's textures (malloc'd; NULL: no such art) */
void *pcmenu_art_pixels(int id, int *w, int *h) {
    const Art *k[16] = {&g_wheel.ring1, &g_wheel.ring2, &g_wheel.base, &g_wheel.gear1, &g_wheel.gear2, &g_wheel.gear3, &g_wheel.top,
                        &g_wheel_dark.ring1, &g_wheel_dark.ring2, &g_wheel_dark.base, &g_wheel_dark.gear1, &g_wheel_dark.gear2, &g_wheel_dark.gear3, &g_wheel_dark.top, &g_hand_minute, &g_hand_hour};
    art_init();
    if (id == 16) { uint8_t *px = malloc(4); if (px) { px[0] = C_PEARL.b; px[1] = C_PEARL.g; px[2] = C_PEARL.r; px[3] = 255; *w = *h = 1; } return px; }      /* a flat pearl texel (the opening) */
    if (id < 0 || id >= 16 || !k[id]->w) return NULL;
    const Art *a = k[id];
    uint8_t *px = malloc((size_t)a->w * a->h * 4);
    if (!px) return NULL;
    for (int y = 0; y < a->h; y++) for (int x = 0; x < a->w; x++) memcpy(px + ((size_t)y * a->w + x) * 4, art_entry(a, x, y), 4);
    *w = a->w; *h = a->h;
    return px;
}
/* The wheel of radius R at (cx, cy), in three passes, as the launcher's layers: wheel_still draws the base once into the
 * ground; wheel_turn draws, each frame, the rings (once round in 120 s, the inner one the other way in 160 s), the gears
 * (10 s and 14 s, about their own centres) and the hands at this PC's local time; wheel_hub draws the hub (into a layer
 * composed over the moving parts). The gears' centres and size are fractions of the 800 px drawing. */
static void wheel_still(const Wheel *w, float cx, float cy, float R, float alpha, float clip_top) { art_blit(&w->base, cx - R, cy - R, 2 * R, 2 * R, alpha, 0, clip_top); }
static void wheel_hub(const Wheel *w, float cx, float cy, float R, float alpha, float clip_top) { art_blit(&w->top, cx - R, cy - R, 2 * R, 2 * R, alpha, 0, clip_top); }
static void wheel_turn(const Wheel *w, float cx, float cy, float R, float alpha, float clip_top, double t) {
    float deg = (float)fmod(t * 3, 360), deg2 = (float)fmod(t * 360 / 160, 360), dg1 = (float)fmod(t * 36, 360), dg2 = (float)fmod(t * 360 / 14, 360);
    g_ann0 = 0.78f; g_ann1 = 0.985f; art_blit(&w->ring1, cx - R, cy - R, 2 * R, 2 * R, alpha, deg, clip_top);
    g_ann0 = 0.61f; g_ann1 = 0.73f; art_blit(&w->ring2, cx - R, cy - R, 2 * R, 2 * R, alpha, -deg2, clip_top);
    g_ann0 = g_ann1 = 0;
    static const float gc[3][2] = {{0.3726f, 0.3481f}, {0.6274f, 0.6519f}, {0.7254f, 0.4608f}};
    const Art *g[3] = {&w->gear1, &w->gear2, &w->gear3};
    float gs = 0.2f * 2 * R;
    for (int k = 0; k < 3; k++) art_blit(g[k], cx - R + gc[k][0] * 2 * R - gs / 2, cy - R + gc[k][1] * 2 * R - gs / 2, gs, gs, alpha, k == 0 ? -dg1 : dg2, clip_top);
}
static void wheel_hands(float cx, float cy, float R, float alpha, float clip_top) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    float m = tm ? tm->tm_min + tm->tm_sec / 60.0f : 0, h = tm ? (tm->tm_hour % 12) + m / 60 : 0, hb = 2 * R;
    if (g_hand_hour.h) { float hw = hb * g_hand_hour.w / g_hand_hour.h; art_blit(&g_hand_hour, cx - hw / 2, cy - hb / 2, hw, hb, alpha, h * 30, clip_top); }
    if (g_hand_minute.h) { float mw = hb * g_hand_minute.w / g_hand_minute.h; art_blit(&g_hand_minute, cx - mw / 2, cy - hb / 2, mw, hb, alpha, m * 6, clip_top); }
}
static double anim_t(void) { return (double)(GetTickCount64() % 3600000ull) / 1000.0; }     /* seconds, wrapping each hour (the turns divide an hour) */

/* ---- text ---- */
static int utf8(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    int c = *p++;
    if (c >= 0xF0) { c = (c & 7) << 18 | (p[0] & 63) << 12 | (p[1] & 63) << 6 | (p[2] & 63); p += 3; }
    else if (c >= 0xE0) { c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63); p += 2; }
    else if (c >= 0xC0) { c = (c & 31) << 6 | (p[0] & 63); p += 1; }
    *s = (const char *)p;
    return c;
}
static float text_w(const stbtt_fontinfo *f, const char *s, float px, float track) {
    float sc = stbtt_ScaleForPixelHeight(f, px), w = 0;
    int prev = 0, adv, lsb;
    while (*s) { int c = utf8(&s); if (prev) w += sc * stbtt_GetCodepointKernAdvance(f, prev, c); stbtt_GetCodepointHMetrics(f, c, &adv, &lsb); w += adv * sc + track; prev = c; }
    return w - (prev ? track : 0);
}
static float text_a(const stbtt_fontinfo *f, float x, int base, const char *s, float px, Rgb col, float track, float alpha) {      /* returns the pen's end */
    static uint8_t buf[256 * 256];
    float sc = stbtt_ScaleForPixelHeight(f, px);
    int prev = 0, adv, lsb;
    while (*s) {
        int c = utf8(&s), x0, y0, x1, y1;
        if (prev) x += sc * stbtt_GetCodepointKernAdvance(f, prev, c);
        float fx = x - floorf(x);
        stbtt_GetCodepointBitmapBoxSubpixel(f, c, sc, sc, fx, 0, &x0, &y0, &x1, &y1);
        int w = x1 - x0, h = y1 - y0;
        if (w > 0 && h > 0 && w <= 256 && h <= 256) {
            stbtt_MakeCodepointBitmapSubpixel(f, buf, w, h, w, sc, sc, fx, 0, c);
            for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) if (buf[j * w + i]) put((int)floorf(x) + x0 + i, base + y0 + j, col, buf[j * w + i] / 255.0f * alpha);
        }
        stbtt_GetCodepointHMetrics(f, c, &adv, &lsb);
        x += adv * sc + track;
        prev = c;
    }
    return x;
}
static float text(const stbtt_fontinfo *f, float x, int base, const char *s, float px, Rgb col, float track) { return text_a(f, x, base, s, px, col, track, 1); }
static int wrap(const stbtt_fontinfo *f, char lines[][160], int maxl, const char *s, float px, float track, float width) {      /* word wrap; track: the letter spacing it is drawn with */
    int n = 0;
    while (*s && n < maxl) {
        char line[160] = "";
        const char *best = s;
        for (const char *p = s; ; p++) {
            if (*p == ' ' || !*p) {
                char t[160]; size_t len = (size_t)(p - s) < sizeof t - 1 ? (size_t)(p - s) : sizeof t - 1;
                memcpy(t, s, len); t[len] = 0;
                if (text_w(f, t, px, track) > width && best != s) break;
                memcpy(line, t, len + 1); best = p;
                if (!*p) break;
            }
        }
        snprintf(lines[n++], 160, "%s", line);
        s = *best ? best + 1 : best;
    }
    return n;
}
static const char *pad_name(int b) {                       /* the button on a pad of the family in use: by position, its Pro name's place */
    static const char *const sw[16] = {"A", "B", "X", "Y", "Left stick press", "Right stick press", "L", "R", "ZL", "ZR", "Plus", "Minus", "D-pad left", "D-pad up", "D-pad right", "D-pad down"};
    static const char *const face[2][2][4] = {{{"Circle", "Cross", "Triangle", "Square"}, {"Cross", "Circle", "Square", "Triangle"}}, {{"B", "A", "Y", "X"}, {"A", "B", "X", "Y"}}};
    static const char *const ps[6] = {"L1", "R1", "L2", "R2", "Options", "Create"}, *const xb[6] = {"LB", "RB", "LT", "RT", "Menu", "View"};
    if (g_fam != 2 && g_fam != 3) return sw[b];
    if (b < 4) return face[g_fam == 3][g_letter][b];
    if (b >= 6 && b <= 11) return (g_fam == 3 ? xb : ps)[b - 6];
    return sw[b];
}
static const char *row_label(int i) {                      /* the words of the game's own picture of the pad for Viola, who has no weapons or demons */
    int s = k_rows[i].slot;
    if (k_rows[i].apply == A_MOD) { const char *n = mod_switch_mod_name(s); return n && *n ? n : k_rows[i].label; }      /* issue 253: the mod's folder name */
    if (k_rows[i].apply != A_BIND || !g_ch) return k_rows[i].label;
    return s == RB_R ? "Block" : s == RB_ZL ? "Summon Cheshire" : s == RB_L || (s >= 12 && s <= 14) ? "Not used" : k_rows[i].label;
}
static const char *kb_vk_label(int vk, char *out, size_t cap) {
    vk &= 0xff;
    if (!vk) { snprintf(out, cap, "-"); return out; }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(out, cap, "%c", vk); return out; }
    switch (vk) {
    case VK_LBUTTON:  snprintf(out, cap, "Mouse 1"); return out;
    case VK_RBUTTON:  snprintf(out, cap, "Mouse 2"); return out;
    case VK_MBUTTON:  snprintf(out, cap, "Mouse 3"); return out;
    case VK_XBUTTON1: snprintf(out, cap, "Mouse 4"); return out;
    case VK_XBUTTON2: snprintf(out, cap, "Mouse 5"); return out;
    case VK_LEFT:     snprintf(out, cap, "Left"); return out;
    case VK_UP:       snprintf(out, cap, "Up"); return out;
    case VK_RIGHT:    snprintf(out, cap, "Right"); return out;
    case VK_DOWN:     snprintf(out, cap, "Down"); return out;
    case VK_RETURN:   snprintf(out, cap, "Enter"); return out;
    case VK_BACK:     snprintf(out, cap, "Backspace"); return out;
    case VK_SPACE:    snprintf(out, cap, "Space"); return out;
    case VK_TAB:      snprintf(out, cap, "Tab"); return out;
    case VK_ESCAPE:   snprintf(out, cap, "Esc"); return out;
    case VK_SHIFT:    snprintf(out, cap, "Shift"); return out;
    case VK_CONTROL:  snprintf(out, cap, "Ctrl"); return out;
    case VK_MENU:     snprintf(out, cap, "Alt"); return out;
    case VK_LSHIFT:   snprintf(out, cap, "LShift"); return out;
    case VK_RSHIFT:   snprintf(out, cap, "RShift"); return out;
    case VK_LCONTROL: snprintf(out, cap, "LCtrl"); return out;
    case VK_RCONTROL: snprintf(out, cap, "RCtrl"); return out;
    case VK_LMENU:    snprintf(out, cap, "LAlt"); return out;
    case VK_RMENU:    snprintf(out, cap, "RAlt"); return out;
    case 0x21:        snprintf(out, cap, "PgUp"); return out;
    case 0x22:        snprintf(out, cap, "PgDn"); return out;
    case 0x23:        snprintf(out, cap, "End"); return out;
    case 0x24:        snprintf(out, cap, "Home"); return out;
    case 0x2D:        snprintf(out, cap, "Ins"); return out;
    case 0x2E:        snprintf(out, cap, "Del"); return out;
    case 0xBA:        snprintf(out, cap, ";"); return out;
    case 0xBB:        snprintf(out, cap, "="); return out;
    case 0xBC:        snprintf(out, cap, ","); return out;
    case 0xBD:        snprintf(out, cap, "-"); return out;
    case 0xBE:        snprintf(out, cap, "."); return out;
    case 0xBF:        snprintf(out, cap, "/"); return out;
    case 0xC0:        snprintf(out, cap, "`"); return out;
    case 0xDB:        snprintf(out, cap, "["); return out;
    case 0xDC:        snprintf(out, cap, "\\"); return out;
    case 0xDD:        snprintf(out, cap, "]"); return out;
    case 0xDE:        snprintf(out, cap, "'"); return out;
    default:
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9) { snprintf(out, cap, "Num %d", vk - VK_NUMPAD0); return out; }
        if (vk >= 0x6A && vk <= 0x6F && vk != 0x6C) { snprintf(out, cap, "Num %c", "*+ -./"[vk - 0x6A]); return out; }
        if (vk >= VK_F1 && vk <= VK_F1 + 11) { snprintf(out, cap, "F%d", vk - VK_F1 + 1); return out; }
        snprintf(out, cap, "0x%02X", vk);
        return out;
    }
}
static const char *val_name(int i) {
    if (i == g_cap) return "Press a button\xE2\x80\xA6";
    if (k_rows[i].apply == A_QUIT && g_quit_ask) return "Press again to quit";
    if (k_rows[i].apply == A_KB_RESET && g_quit_ask) return "Press again to reset";
    if (k_rows[i].apply == A_KB) return "";               /* (its two boxes are drawn by the row) */
    if (k_rows[i].apply == A_BIND) return pad_name(g_cur[i]);
    if (g_cur[i] >= 0 && k_rows[i].apply == A_SCALE && !strcmp(k_rows[i].key, "resolution_scale") && gfx_options()->handheld) {      /* the names are docked heights; handheld scenes are 496 high (nvn_vk_draw.c rs_handheld) */
        static char b[16];
        snprintf(b, sizeof b, "%dp", (int)(atof(k_rows[i].val[g_cur[i]]) * 496 + 0.5));
        return b;
    }
    return g_cur[i] >= 0 ? k_rows[i].name[g_cur[i]] : g_raw[i];
}
static int row_of(const char *key);
static int row_restart(int i) {                            /* a value that is not the running one yet */
    if (k_rows[i].apply == A_GFX_PRESET) return row_restart(row_of("resolution_scale"));      /* (its only key that waits) */
    if (g_cur[i] == g_start[i]) return 0;
    return k_rows[i].apply == A_RESTART || (k_rows[i].apply == A_SCALE && g_open) || ((k_rows[i].apply == A_WINDOW || k_rows[i].apply == A_SIZE) && g_nowin);
}
/* a button hint on the pale band: the button that acts as Pro button b (0 = A, 1 = B) on player 1's pad, drawn as the
 * prompts show it (g_fam: 1 Switch, 2 PlayStation, 3 Xbox, 4 the keyboard; g_letter: PlayStation and Xbox pads by printed
 * letter or by position, the Face buttons row): a letter cut pale in a dark disc, a PlayStation shape, or a key cap;
 * then the word. Returns the width used; draw = 0 measures only. */
static float hint_btn(float x, int base, float px, int b, const char *what, Rgb disc_c, Rgb mark_c, Rgb text_c, int draw) {
    float r = px * 0.6f, cx = x + r, cy = base - px * 0.33f, gw;
    if (g_fam == 4) {                                      /* the keyboard: Enter confirms, Esc leaves (menu_read) */
        const char *key = b ? "ESC" : "ENT";
        float kpx = px * 0.5f, kw = text_w(&g_f_uib, key, kpx, 1 * px / 20) + px * 0.6f, kh = 2 * r * 0.85f, rr = px * 0.15f;
        gw = kw;
        if (draw) {
            float x0 = x, y0 = cy - kh / 2;
            for (int j = (int)y0 - 1; j <= (int)(y0 + kh) + 1; j++) for (int i = (int)x0 - 1; i <= (int)(x0 + kw) + 1; i++) {      /* a rounded box */
                float dx = fabsf(i + 0.5f - (x0 + kw / 2)) - (kw / 2 - rr), dy = fabsf(j + 0.5f - (y0 + kh / 2)) - (kh / 2 - rr);
                float ox = dx > 0 ? dx : 0, oy = dy > 0 ? dy : 0, in = dx > dy ? dx : dy, d = sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - rr;
                float a = 0.5f - d;
                if (a > 0) put(i, j, disc_c, a > 1 ? 1 : a);
            }
            float lw = text_w(&g_f_uib, key, kpx, 1 * px / 20);
            text(&g_f_uib, x0 + (kw - lw) / 2, (int)(cy + kpx * 0.36f), key, kpx, mark_c, 1 * px / 20);
        }
    } else {
        gw = 2 * r;
        if (draw) {
            disc(cx, cy, r, disc_c, 0);
            if (g_fam == 2) {                              /* PlayStation: by position Circle acts as A, by letter Cross does */
                int cross = (b == 0) == (g_letter != 0);
                if (cross) {
                    float L = r * 0.4f, w = px * 0.07f;
                    for (int j = (int)(cy - L - 1); j <= (int)(cy + L + 1); j++) for (int i = (int)(cx - L - 1); i <= (int)(cx + L + 1); i++) {
                        float dx = i + 0.5f - cx, dy = j + 0.5f - cy, u = fabsf(dx + dy) * 0.70710678f, v = fabsf(dx - dy) * 0.70710678f;
                        float d1 = u > w ? u - w : 0, e1 = v > L ? v - L : 0, d2 = v > w ? v - w : 0, e2 = u > L ? u - L : 0;
                        float d = sqrtf(d1 * d1 + e1 * e1); float f = sqrtf(d2 * d2 + e2 * e2); if (f < d) d = f;
                        float a = 1 - d; if (a > 0) put(i, j, mark_c, a > 1 ? 1 : a);
                    }
                } else disc(cx, cy, r * 0.46f, mark_c, px * 0.085f);
            } else {
                const char *letter = pad_name(b);
                float lw = text_w(&g_f_uib, letter, px * 0.72f, 0);
                text(&g_f_uib, cx - lw / 2, (int)(cy + px * 0.26f), letter, px * 0.72f, mark_c, 0);
            }
        }
    }
    if (draw) text(&g_f_ui, x + gw + px * 0.4f, base, what, px, text_c, 0);
    return gw + px * 0.4f + text_w(&g_f_ui, what, px, 0);
}
static void alloc_panel(int pw, int ph) {
    if (pw * ph != g_pw * g_ph) { free(g_px); g_px = malloc((size_t)pw * ph * 4); }
    g_pw = pw; g_ph = ph;
}
/* the panel's stage: the pearl ground; left of the slanted edge (x_top at the top of the window) flat indigo, which only
 * the CPU fallback shows (the GPU path clips the ground at the edge and the game's picture is there); the runic stripe
 * and the rules right of the edge */
static void stage_ground(int W, int H) {
    for (int y = 0; y < H; y++) rect(0, y, W, 1, mix(C_PEARL, C_PEARL_LO, (float)y / H), 1);
    soft_disc(W * 0.7f, H * 0.45f, H * 0.9f, C_WHITE, 0.9f);
}
static void stage_edge(int W, int H, float s, float x_top) {
    (void)W;
    for (int j = 0; j < H; j++) { float e = x_top + j * TAN22; int i1 = (int)ceilf(e); if (i1 > 0) rect(0, j, i1, 1, C_INDIGO0, 1); put(i1, j, C_INDIGO0, i1 - e); }
    for (int j = 0; j < H; j++) { float e = x_top + j * TAN22; hgrad((int)e, j, (int)(40 * s) + 1, 1, C_STRIPE0, C_STRIPE1); }
    stripe_text(&g_stripe, x_top, 40 * s, H, 1);
    slant_line(x_top + 50 * s, H, 1, C_INK, 0.35f); slant_line(x_top + 55 * s, H, 1, C_INK, 0.35f);
}
static void bands(int W, int H, float s, Rgb band_c, float band_a, Rgb foot_c, float foot_a) {
    rect(0, (int)(H - 126 * s), W, (int)(52 * s), band_c, band_a);
    for (int j = 0; j < (int)(74 * s); j++) rect(0, (int)(H - 74 * s) + j, W, 1, mix(foot_c, mix(foot_c, C_INK, 0.06f), j / (74 * s)), foot_a);
}
static void draw_panel_words(int W, int H, float s);
static uint8_t *g_pbg; static int g_pbg_w, g_pbg_h; static unsigned g_pbg_ver = ~0u;     /* the panel's ground, once a size */
static Layer g_hubs, g_words;                                                          /* over the wheels: the hubs, then the words, once a version */
static float scale_of(int W, int H) { float s = (float)W / 1280.0f < (float)H / 720.0f ? (float)W / 1280.0f : (float)H / 720.0f; return s < 0.45f ? 0.45f : s; }
/* the panel's wheel (centre, radius), behind the rows, right of the slanted edge (edge: its x at the top of the window) */
static void panel_wheel(int W, float s, float wl[3], float *edge) { wl[0] = W - 300 * s; wl[1] = 360 * s; wl[2] = 360 * s; *edge = 360 * s; }
static void draw_panel(int W, int H) {
    float s = scale_of(W, H), wl[3], edge;
    art_init();
    alloc_panel(W, H);
    if (!g_px) return;
    g_rect[0] = 0; g_rect[1] = 0; g_rect[2] = W; g_rect[3] = H;
    panel_wheel(W, s, wl, &edge);
    const float wl_x = wl[0], wl_y = wl[1], wl_r = wl[2];
    if (g_pbg && (g_pbg_w != W || g_pbg_h != H)) { free(g_pbg); g_pbg = NULL; }
    if (g_pbg && g_pbg_ver == g_ver) {
        memcpy(g_px, g_pbg, (size_t)W * H * 4);
    } else {
        if (!g_pbg) {
            /* the stage: the ground, the base of the wheel on it, the edge */
            stage_ground(W, H);
            g_clip_right = 1; wheel_still(&g_wheel, wl_x, wl_y, wl_r, 0.34f, edge); g_clip_right = 0;
            stage_edge(W, H, s, edge);
            g_pbg = malloc((size_t)W * H * 4); g_pbg_w = W; g_pbg_h = H;
            if (g_pbg) memcpy(g_pbg, g_px, (size_t)W * H * 4);
        } else memcpy(g_px, g_pbg, (size_t)W * H * 4);
        layer_clear(&g_hubs); layer_clear(&g_words);
        g_to = &g_hubs;
        g_clip_right = 1; wheel_hub(&g_wheel, wl_x, wl_y, wl_r, 0.34f, edge); g_clip_right = 0;
        g_to = &g_words;
        draw_panel_words(W, H, s);
        g_to = NULL;
        g_pbg_ver = g_ver;
    }
    if (g_gpu) return;                             /* the renderer draws the moving parts and the layers over this ground */
    double t = anim_t();
    g_clip_right = 1; wheel_turn(&g_wheel, wl_x, wl_y, wl_r, 0.34f, edge, t); g_clip_right = 0;
    layer_over(&g_hubs);
    layer_over(&g_words);
}
static void draw_panel_words(int W, int H, float s) {
    /* a page of more than PCM_VIS rows scrolls: that many are shown, the chosen one always among them */
    int nall = 0, selk = 0;
    for (int i = 0; i < NROW; i++) { if (i == g_sel) selk = nall; nall += row_on(i); }
    int nshow = nall > PCM_VIS ? PCM_VIS : nall;
    if (selk < g_scroll) g_scroll = selk;
    if (selk >= g_scroll + nshow) g_scroll = selk - nshow + 1;
    if (g_scroll > nall - nshow) g_scroll = nall - nshow;
    /* where you are: the title at the top of the segment, by the stripe */
    float edge = 360 * s;                                  /* (panel_wheel's) */
    int ty = (int)(40 * s), tx = (int)(edge + 40 * TAN22 * s + 76 * s);
    float ttl = 32 * s;
    if (g_page == 2 || g_page == 3) text(&g_f_ui, tx, ty - (int)(14 * s), g_page == 3 ? "Controls  \xE2\x80\xBA  Rebind keys" : "Controls  \xE2\x80\xBA  Rebind buttons", 14 * s, C_VIOLET, 2 * s);
    text(&g_f_head, tx, ty + (int)(ttl * 0.78f), "PC Settings", ttl, C_INK, 0);
    /* the pages: tabs right of the title, between the names of the buttons that change page */
    static const char *const pages[3] = {"Graphics", "Controls", "Mods"};
    const char *kl = g_fam == 4 ? "Q" : pad_name(RB_L), *kr = g_fam == 4 ? "E" : pad_name(RB_R);
    int pb = ty + (int)(ttl * 0.78f), on_tab = tab_of(g_page);
    float px1 = W - 50 * s - text_w(&g_f_uib, kr, 14 * s, 1 * s);
    text(&g_f_uib, px1, pb, kr, 14 * s, C_MUTE, 1 * s);
    for (int p = (g_mods ? 3 : 2) - 1; p >= 0; p--) {
        float w = text_w(&g_f_uib, pages[p], 20 * s, 0);
        px1 -= w + 24 * s;
        text(&g_f_uib, px1, pb, pages[p], 20 * s, p == on_tab ? C_INK : C_MUTE, 0);
        if (p == on_tab) rect((int)px1, pb + (int)(7 * s), (int)w, (int)ceilf(2 * s), C_VIOLET, 1);
        g_tab_r[p][0] = (int)(px1 - 12 * s); g_tab_r[p][1] = pb - (int)(26 * s); g_tab_r[p][2] = (int)(w + 24 * s); g_tab_r[p][3] = (int)(40 * s);
    }
    text(&g_f_uib, px1 - 24 * s - text_w(&g_f_uib, kl, 14 * s, 1 * s), pb, kl, 14 * s, C_MUTE, 1 * s);
    hgrad_a(tx, ty + (int)(ttl * 1.05f), (int)(190 * s), 1, C_VIOLET, C_VIOLET, 0.5f, 0.1f);
    text(&g_f_ui, tx, ty + (int)(ttl * 1.05f + 22 * s), g_page == 4 ? "Switches now. While any is on, achievements are not given." : g_page == 3 ? "First and second key. Actions as in the game's Control Type A." : g_page == 2 ? "Each character keeps a layout." : "The game waits while this is open.", 15 * s, C_MUTE, 1 * s);
    /* the rows: a staircase down the diagonal, both ends stepping as the launcher's rows do; the last ends 50 from the edge */
    float band_y = H - 126 * s, top = nshow > 9 ? 136 * s : 200 * s, rowh = 50 * s;
    if (top + nshow * rowh > band_y - 40 * s) rowh = (band_y - 40 * s - top) / nshow;
    float st = 26 * s, w0 = 460 * s;
    if (nshow > 1 && st * (nshow - 1) > 200 * s) st = 200 * s / (nshow - 1);
    float x0 = W - 50 * s - w0 - st * (nshow > 1 ? nshow - 1 : 0);
    float rpx = rowh * 0.46f, vpx = rowh * 0.44f;
    g_row_h = (int)rowh;
    int y = (int)top, k = 0, ord = 0;
    for (int i = 0; i < NROW; i++) {
        g_row_y[i] = -1;
        if (!row_on(i) || ord++ < g_scroll || k >= nshow) continue;
        g_row_y[i] = y;
        float left = x0 + k * st, width = w0;
        g_val_x0[i] = (int)(left + width - 232 * s); g_val_x1[i] = (int)(left + width - 22 * s); g_row_x0[i] = (int)left; g_row_x1[i] = (int)(left + width);
        int sel = i == g_sel, base = y + (int)(rowh * 0.66f);
        if (sel) {
            para(left, (float)y, width, rowh, C_VIOLET0, C_LAV2, C_LAV, 0.55f, 1, 0.55f);
            text(&g_f_ui, left + 6 * s, base + (int)(rowh * 0.02f), "\xC2\xBB", rowh * 0.6f, C_WHITE, 0);      /* inside the glow, where white shows */
        } else hgrad_a((int)left, y + (int)rowh - 1, (int)width, 1, C_INK, C_INK, 0.28f, 0);
        Rgb tc = g_lock_why[i] ? C_MUTE : sel ? C_WHITE : C_INK;
        const char *lab = row_label(i);
        char cut[64];
        if (k_rows[i].apply == A_MOD && text_w(&g_f_ui, lab, rpx, 0.5f * s) > width - 270 * s) {      /* a long mod folder name: cut with an ellipsis before the value's '‹' */
            size_t n = strlen(lab) < sizeof cut - 4 ? strlen(lab) : sizeof cut - 4;
            for (;; n--) {
                while (n && ((unsigned char)lab[n] & 0xC0) == 0x80) n--;      /* (a whole UTF-8 character) */
                memcpy(cut, lab, n); memcpy(cut + n, "\xE2\x80\xA6", 4);
                if (!n || text_w(&g_f_ui, cut, rpx, 0.5f * s) <= width - 270 * s) break;
            }
            lab = cut;
        }
        text(&g_f_ui, left + 30 * s, base, lab, rpx, tc, 0.5f * s);
        const char *v = val_name(i);
        float vx1 = left + width - 22 * s, vx0 = vx1 - 210 * s, vw = text_w(&g_f_uib, v, vpx, 0);
        Rgb vc = g_lock_why[i] ? C_MUTE : sel ? C_WHITE : C_VIOLET;
        if (k_rows[i].apply == A_KB) {                     /* two boxes, the first key and the second; the chosen one outlined */
            float gap = 8 * s, bw = (vx1 - vx0 - gap) / 2, bh = rowh * 0.72f, by = y + (rowh - bh) / 2;
            for (int c = 0; c < 2; c++) {
                float bx = vx0 + c * (bw + gap), kpx = vpx * 0.9f;
                char lb[24];
                int on = sel && g_kb_col == c, cap = i == g_cap && g_cap_col == c;
                g_pill_x[i][c] = (int)bx;
                if (cap) snprintf(lb, sizeof lb, "Press\xE2\x80\xA6"); else kb_vk_label(g_kb[k_rows[i].slot] >> c * 8, lb, sizeof lb);
                float lw = text_w(&g_f_uib, lb, kpx, 0), a = on ? 1 : 0.35f;
                if (lw > bw - 10 * s) { kpx *= (bw - 10 * s) / lw; lw = bw - 10 * s; }
                rect((int)bx, (int)by, (int)bw, 1, vc, a); rect((int)bx, (int)(by + bh) - 1, (int)bw, 1, vc, a);
                rect((int)bx, (int)by, 1, (int)bh, vc, a); rect((int)(bx + bw) - 1, (int)by, 1, (int)bh, vc, a);
                text(&g_f_uib, bx + (bw - lw) / 2, (int)(by + bh / 2 + kpx * 0.34f), lb, kpx, vc, 0);
            }
            y += (int)rowh; k++;
            continue;
        }
        text(&g_f_uib, (vx0 + vx1) / 2 - vw / 2, base, v, vpx, vc, 0);
        if (!g_lock_why[i]) {
            text_a(&g_f_ui, vx0, base, "\xE2\x80\xB9", vpx * 1.25f, sel ? C_WHITE : C_VIOLET, 0, sel ? 1 : 0.55f);
            text_a(&g_f_ui, vx1 - text_w(&g_f_ui, "\xE2\x80\xBA", vpx * 1.25f, 0), base, "\xE2\x80\xBA", vpx * 1.25f, sel ? C_WHITE : C_VIOLET, 0, sel ? 1 : 0.55f);
        }
        if (row_restart(i)) disc(vx0 - 14 * s, base - rpx * 0.3f, 5 * s, C_RED, 0);
        y += (int)rowh; k++;
    }
    g_bar_n = nall > nshow ? nall : 0;                     /* the scroll bar, right of the rows: where the shown ones are among all; a press on it goes there */
    if (g_bar_n) {
        int bx = (int)(W - 20 * s), bh = y - (int)top, bw = (int)ceilf(4 * s);
        rect(bx, (int)top, bw, bh, C_INK, 0.15f);
        rect(bx, (int)top + bh * g_scroll / nall, bw, bh * nshow / nall, C_VIOLET, 1);
        g_bar[0] = bx - (int)(8 * s); g_bar[1] = (int)top; g_bar[2] = bw + (int)(16 * s); g_bar[3] = bh;
    }
    /* the state of the chosen row, under the rows at the right */
    char st_txt[160] = "";
    Rgb sc = C_INK; int dot = 0;
    if (g_lock_why[g_sel] == 1) { snprintf(st_txt, sizeof st_txt, "Set by the environment variable %s", k_rows[g_sel].env); sc = C_MUTE; }
    else if (g_lock_why[g_sel] == 3) { snprintf(st_txt, sizeof st_txt, "Borderless and fullscreen use the monitor's size"); sc = C_MUTE; }
    else if (g_sel == g_mod_fail) { snprintf(st_txt, sizeof st_txt, g_mod_why ? "Its blocks are off: turn them on in the launcher's Mods window" : "config/mods.ini could not be written; not changed"); dot = 1; }
    else if (row_restart(g_sel)) { snprintf(st_txt, sizeof st_txt, "Saved; applies %s", k_rows[g_sel].apply == A_SCALE || k_rows[g_sel].apply == A_GFX_PRESET ? "when this panel closes" : "at the next start"); dot = 1; }
    else if (g_cur[g_sel] != g_start[g_sel]) snprintf(st_txt, sizeof st_txt, "Applied and saved");
    if (st_txt[0]) {
        float px = 16 * s, w = text_w(&g_f_ui, st_txt, px, 0.5f * s), xr = W - 50 * s - 22 * s;
        int sb = y + (int)(28 * s);
        if (dot) disc(xr - w - 14 * s, sb - px * 0.3f, 5 * s, C_RED, 0);
        text(&g_f_ui, xr - w, sb, st_txt, px, sc, 0.5f * s);
    }
    /* the message band: the chosen row's help, one line when it fits right of the stripe, else two; the hint band: the buttons */
    bands(W, H, s, C_BAND, 0.78f, C_FOOT, 0.94f);
    const char *help = g_cap < 0 ? k_rows[g_sel].help : k_rows[g_cap].apply == A_KB ? "Press the key or mouse button for this. Esc leaves it as it is." : "Press the button for this, on the pad. Esc leaves it as it is.";
    float hpx = 20 * s, hw = text_w(&g_f_ui, help, hpx, 1.5f * s), bx = edge + (band_y + 26 * s) * TAN22 + 60 * s, bw = W - 40 * s - bx;
    if (hw <= bw) text(&g_f_ui, bx + (bw - hw) / 2, (int)(band_y + 26 * s + hpx * 0.35f), help, hpx, C_WHITE, 1.5f * s);
    else {
        char ln[3][160];
        int n;                                             /* two lines, in smaller type until all of it fits; a narrow window (4:3): three */
        for (hpx = 17 * s; (n = wrap(&g_f_ui, ln, 3, help, hpx, 1 * s, bw * 0.92f)) > 2 && hpx > 14 * s; hpx -= 0.5f * s) {}
        for (int l = 0; l < n; l++) { float w = text_w(&g_f_ui, ln[l], hpx, 1 * s); text(&g_f_ui, bx + (bw - w) / 2, (int)(band_y + (n == 1 ? 26 * s : n == 2 ? 17 * s + l * 21 * s : 11 * s + l * 15 * s) + hpx * 0.35f), ln[l], hpx, C_WHITE, 1 * s); }
    }
    int fb = (int)(H - 37 * s + 7 * s);
    float fpx = 20 * s;
    text(&g_f_ui, edge + fb * TAN22 + 70 * s, fb, "F1  \xC2\xB7  Start + Select", 15 * s, C_MUTE, 1 * s);
    const char *close = (g_page == 2 || g_page == 3) && !g_direct ? "Back" : "Close";
    float wc = hint_btn(0, fb, fpx, g_swap ? 1 : 0, "Change", C_INK, C_PEARL, C_INK, 0), wb = hint_btn(0, fb, fpx, g_swap ? 0 : 1, close, C_INK, C_PEARL, C_INK, 0), x = W - 60 * s - wc - 30 * s - wb;
    hint_btn(x, fb, fpx, g_swap ? 1 : 0, "Change", C_INK, C_PEARL, C_INK, 1);
    x += wc + 30 * s;
    g_close_r[0] = (int)(x - 10 * s); g_close_r[1] = fb - (int)(30 * s); g_close_r[2] = (int)(wb + 20 * s); g_close_r[3] = (int)(44 * s);
    hint_btn(x, fb, fpx, g_swap ? 0 : 1, close, C_INK, C_PEARL, C_INK, 1);
}

/* The hint: a small slanted bar at the bottom right for a few seconds when the game's pause menu opens (nnfs.c sees it
 * load), the way into the game's own Options. The Options screen itself is not recognised (its UI is loaded once at the start). */
static volatile ULONGLONG g_hint_until;
static void draw_hint(int W, int H) {
    float s = (float)W / 1920.0f < (float)H / 1080.0f ? (float)W / 1920.0f : (float)H / 1080.0f;
    if (s < 0.45f) s = 0.45f;
    const char *t1 = "PC Settings", *t2 = "F1  \xC2\xB7  Start + Select";
    float p1 = 24 * s, p2 = 17 * s, w1 = text_w(&g_f_head, t1, p1, 0), w2 = text_w(&g_f_ui, t2, p2, 1 * s);
    int ph = (int)(78 * s), lean = (int)(ph * TAN22), pw = (int)((w1 > w2 ? w1 : w2) + 64 * s) + lean;
    alloc_panel(pw, ph);
    if (!g_px) return;
    g_rect[0] = W - pw - (int)(40 * s); g_rect[1] = H - ph - (int)(96 * s); g_rect[2] = pw; g_rect[3] = ph;
    for (int y = 0; y < ph; y++) rect(0, y, pw, 1, C_PEARL, 1);      /* copied over the game opaque: a pale ground, the slanted bar on it */
    para(0, 0, (float)(pw - lean - 1), (float)ph, C_INDIGO0, C_INDIGO1, C_INDIGO2, 0.7f, 1, 1);
    text(&g_f_head, lean + 28 * s, (int)(34 * s), t1, p1, C_WHITE, 0);
    text(&g_f_ui, lean + 28 * s, (int)(60 * s), t2, p2, C_LILAC, 1 * s);
}

/* The first-start screen (nvn_vk_draw.c prep_first_hold): the game is held at its first frame while every shader is
 * prepared; the render thread sets the numbers here about ten times a second and copies the panel over the frame. The
 * ground, the wheel and the words are drawn once a size (g_bg) and the numbers over a copy of it. */
static struct { int on, pct, eta, reading; long long done, total; char info[96]; } g_prep;
static uint8_t *g_bg; static int g_bg_w, g_bg_h;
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
        wheel_still(&g_wheel_dark, 760 * s, 330 * s, 300 * s, 0.65f, NOCLIP);
        soft_disc(760 * s, 330 * s, 125 * s, c_mid, 0.58f);      /* tame the bright white centre bloom behind the hub */
        float x_top = W - 200 * s;                             /* the pearl panel at the right, its stripe and rules */
        for (int j = 0; j < H; j++) { float e = x_top + j * TAN22; int i0 = (int)e; for (int i = i0; i < W; i++) put(i, j, mix(C_PEARL, C_PEARL_LO, (float)(i - i0) / (W - x_top)), i == i0 ? 1 - (e - i0) : 1); }
        for (int j = 0; j < H; j++) { float e = x_top - 40 * s + j * TAN22; hgrad((int)e, j, (int)(40 * s) + 1, 1, C_STRIPE0, C_STRIPE1); }
        stripe_text(&g_stripe, x_top - 40 * s, 40 * s, H, 1);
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
        g_bg = malloc((size_t)W * H * 4); g_bg_w = W; g_bg_h = H;
        if (g_bg) memcpy(g_bg, g_px, (size_t)W * H * 4);
        layer_clear(&g_hubs); g_to = &g_hubs; wheel_hub(&g_wheel_dark, 760 * s, 330 * s, 300 * s, 0.28f, NOCLIP); g_to = NULL;
    } else memcpy(g_px, g_bg, (size_t)W * H * 4);
    if (!g_gpu) { wheel_turn(&g_wheel_dark, 760 * s, 330 * s, 300 * s, 0.75f, NOCLIP, anim_t()); layer_over(&g_hubs); wheel_hands(760 * s, 330 * s, 300 * s, 0.65f, NOCLIP); }      /* else the renderer draws them over the numbers */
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
/* the render thread (nvn_vk_draw.c): the first-start screen's numbers; reading: the game data is still being read */
void pcmenu_prep_show(int pct, long long done, long long total, int eta, int reading, const char *info) {
    AcquireSRWLockExclusive(&g_lock);
    draw_ready();
    if (!g_prep.on || g_prep.pct != pct || g_prep.done != done || g_prep.total != total || g_prep.eta != eta || g_prep.reading != reading) g_ver++;
    g_prep.on = 1; g_prep.pct = pct; g_prep.done = done; g_prep.total = total; g_prep.eta = eta; g_prep.reading = reading;
    snprintf(g_prep.info, sizeof g_prep.info, "%s", info ? info : "");
    ReleaseSRWLockExclusive(&g_lock);
}
void pcmenu_prep_hide(void) {
    AcquireSRWLockExclusive(&g_lock);
    g_prep.on = 0; g_ver++;
    free(g_bg); g_bg = NULL; layer_free(&g_hubs);
    ReleaseSRWLockExclusive(&g_lock);
}
static int hint_on(void) {
    ULONGLONG u = g_hint_until;
    if (!u) return 0;
    if (GetTickCount64() < u) return 1;
    g_hint_until = 0;
    return 0;
}
static DWORD WINAPI hint_late_job(LPVOID arg) { (void)arg; Sleep(500); nvn_front_post_pcmenu(); return 0; }
void pcmenu_hint(void) {                                   /* nnfs.c, a guest thread: the pause menu is opening */
    static int ms = -1, shown;
    static char when[16] = "first";                        /* graphics.ini pause_hint: first (the first pause of each start), always, off (issue #42) */
    if (ms < 0) {
        const char *e = getenv("WT_PCMENU_HINT");        /* seconds; 0 = never */
        ms = e ? atoi(e) * 1000 : 8000;
        gfx_ini_get("pause_hint", when, sizeof when);
        if (!_stricmp(when, "off")) ms = 0;
#ifdef __ANDROID__
        ms = 0;                                            /* [witchtime] Android: no hint (no F1 there; the Options tab leads to the panel) */
#endif
    }
    if (g_open || !ms || (shown && _stricmp(when, "always"))) return;
    shown = 1;
    AcquireSRWLockExclusive(&g_lock); int ok = draw_ready(); ReleaseSRWLockExclusive(&g_lock);
    if (!ok) return;
    g_hint_until = GetTickCount64() + (ULONGLONG)ms;
    printf("pcmenu: the game's pause menu opened: the hint is shown for %d s\n", ms / 1000);
    nvn_front_post_pcmenu();                               /* its pixels into the staging buffer; the game's presents copy them */
    if (getenv("WT_PCMENU_SHOT")) { HANDLE th = CreateThread(NULL, 0, hint_late_job, NULL, 0, NULL); if (th) CloseHandle(th); }      /* (writes the picture) */
}

/* The performance overlay (frame_time_overlay = on): display.c's last second at the top right, over the running game as
 * the hint is (kind 2), which is shown instead of it while it is on. Drawn again only when its text changed. */
static char g_perf[48];
void pcmenu_perf(int fps, double ms, int fg) {      /* fg: frame generation's pictures in that second (0: off) */
    char t[sizeof g_perf];
    if (fg > 0) snprintf(t, sizeof t, "%d(%d) fps  %.1f ms", fps + fg, fps, ms);      /* on screen (the game's own), the game's frame time: "120(60) fps  16.7 ms" */
    else snprintf(t, sizeof t, "%d fps  %.1f ms", fps, ms);
    AcquireSRWLockExclusive(&g_lock);
    if (strcmp(t, g_perf) && draw_ready()) { strcpy(g_perf, t); g_ver++; }
    ReleaseSRWLockExclusive(&g_lock);
}
static int perf_on(void) { return g_perf[0] && gfx_options()->overlay; }
static void draw_perf(int W, int H) {
    float s = scale_of(W, H), px = 17 * s;
    int pad = (int)(8 * s), w = (int)ceilf(text_w(&g_f_head, g_perf, px, 0)) + 2 * pad, h = (int)(26 * s);
    alloc_panel(w, h);
    if (!g_px) return;
    g_rect[0] = W - w - pad; g_rect[1] = pad; g_rect[2] = w; g_rect[3] = h;
    rect(0, 0, w, h, C_BAND, 1.0f);
    text(&g_f_head, (float)pad, (int)(h * 0.72f), g_perf, px, C_LILAC, 0);
}

/* render thread (nvn_vk_pcmenu.c): the panel (or the hint / performance overlay) for this window size, drawn again when something changed */
int pcmenu_is_open(void) { return g_open != 0; }
int pcmenu_kind(void) { return g_open ? 1 : g_prep.on ? 3 : hint_on() || perf_on() ? 2 : 0; }      /* what is shown: the menu, the first-start screen, the hint or performance overlay */
int pcmenu_settled(void) { return pcmenu_kind() != 1 || (!g_close_at && GetTickCount64() - g_open_at >= 1000); }    /* the menu done opening (its slide, its rows): WT_PCMENU_SHOT waits for it */
int pcmenu_visible(void) { return pcmenu_kind() != 0; }
int pcmenu_panel_size(int W, int H, int r[4], unsigned *gen) {
    static int drawn_kind = -1;
    static ULONGLONG drawn_at;
    AcquireSRWLockExclusive(&g_lock);
    int kind = pcmenu_kind(), draw_k = kind == 2 && !hint_on() ? 4 : kind;      /* 4: the performance overlay (renderer's kind 2, its own drawing) */
    if (!kind) { ReleaseSRWLockExclusive(&g_lock); return 0; }
    static ULONGLONG took = 33;
    ULONGLONG now = GetTickCount64();
    int turn = !g_gpu && (draw_k == 1 || draw_k == 3) && now - drawn_at >= (took > 33 ? took : 33);     /* the wheel turns: up to 30 frames a second, never more than half a core (the GPU path turns it every frame) */
    if (g_drawn_ver != g_ver || g_for_w != W || g_for_h != H || drawn_kind != draw_k || turn) {
        if (draw_k == 1) draw_panel(W, H); else if (draw_k == 3) draw_prep(W, H); else if (draw_k == 4) draw_perf(W, H); else draw_hint(W, H);
        g_drawn_ver = g_ver; g_for_w = W; g_for_h = H; drawn_kind = draw_k; g_gen++; drawn_at = now;
        took = GetTickCount64() - now;
    }
    memcpy(r, g_rect, sizeof g_rect); *gen = g_gen;
    int ok = g_px != NULL ? kind : 0;
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}
void pcmenu_panel_read(void *dst, int w, int h) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_px && w == g_pw && h == g_ph) memcpy(dst, g_px, (size_t)w * h * 4);
    ReleaseSRWLockExclusive(&g_lock);
}
int pcmenu_take_work(void) { InterlockedExchange(&g_job, 0); return (int)InterlockedExchange(&g_work, 0); }
/* The GPU path (nvn_vk_pcmenu.c): on, the panel and the first-start screen stop composing their moving parts here; the
 * renderer draws them every frame from pcmenu_gpu_scene over the ground it copies, with the layers (pcmenu_layer_read:
 * 1 the hubs, 2 the words; premultiplied BGRA of the panel's size, drawn once a version) between. Changing the mode draws
 * the panel again. */
void pcmenu_gpu(int on) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_gpu != (on != 0)) { g_gpu = on != 0; g_drawn_ver = ~0u; free(g_pbg); g_pbg = NULL; }
    ReleaseSRWLockExclusive(&g_lock);
}
static float ease_out(float t) { if (t <= 0) return 0; if (t >= 1) return 1; float u = 1 - t; return 1 - u * u * u; }      /* a quick start, a gradual finish */
static void emit(int art, float x, float y, float w, float h, float alpha, float clip_top, int clip_right, float clip2_top, int clip2_right, float y0, float y1) {
    if (g_emit_n >= g_emit_max || alpha <= 0) return;
    PcmSprite e = {art, x, y, w, h, 0, alpha, 0, 0, clip_top, clip_right, clip2_top, clip2_right, y0, y1};
    g_emit[g_emit_n++] = e;
}
/* The sprites to draw for the window (W, H) now, in order. The first-start screen, and the panel when the renderer cannot
 * start from the game's picture (over_game in): over the ground it copied, the wheel's moving parts with the hubs and the
 * words between (*over_game = 0). The panel otherwise (*over_game = 1): the segment as sprites over the game's picture,
 * clipped at its slanted edge, so the game shows left of it; while it opens (PCM_OPEN_MS) it slides in from the right
 * with its wheel, and the rows step in from the right one after another; closing (PCM_CLOSE_MS) slides it out, together. */
int pcmenu_gpu_scene(int W, int H, PcmSprite *out, int max, int *over_game) {
    int kind = pcmenu_kind(), can = *over_game;
    *over_game = 0;
    if (kind != 1 && kind != 3) return 0;
    AcquireSRWLockExclusive(&g_lock);
    float s = scale_of(W, H);
    double t = anim_t();
    ULONGLONG now = GetTickCount64();
    g_emit = out; g_emit_n = 0; g_emit_max = max;
    PcmSprite hubs = {-1, 0, 0, (float)W, (float)H, 0, 1, 0, 0, NOCLIP, 0, NOCLIP, 0, 0, 0}, words = hubs;
    words.art = -2;
    if (kind == 3) {
        wheel_turn(&g_wheel_dark, 760 * s, 330 * s, 300 * s, 0.75f, NOCLIP, t);
        if (g_emit_n < max) out[g_emit_n++] = hubs;
        wheel_hands(760 * s, 330 * s, 300 * s, 0.65f, NOCLIP);
    } else {
        float wl[3], edge;
        panel_wheel(W, s, wl, &edge);
        if (!can) {
            g_clip_right = 1; wheel_turn(&g_wheel, wl[0], wl[1], wl[2], 0.34f, edge, t); g_clip_right = 0;
            if (g_emit_n < max) out[g_emit_n++] = hubs;
            if (g_emit_n < max) out[g_emit_n++] = words;
        } else {
            *over_game = 1;
            float open = g_close_at ? 1 - ease_out((float)(now - g_close_at) / PCM_CLOSE_MS) : ease_out((float)(now - g_open_at) / PCM_OPEN_MS);      /* 0 away .. 1 in place */
            float dx = (1 - open) * (W - edge), ex = edge + dx, fw = (float)W, fh = (float)H;
            emit(-3, dx, 0, fw, fh, 1, ex, 1, NOCLIP, 0, 0, 0);
            g_clip_right = 1; wheel_turn(&g_wheel, wl[0] + dx, wl[1], wl[2], 0.34f, ex, t); g_clip_right = 0;
            emit(-1, dx, 0, fw, fh, 1, ex, 1, NOCLIP, 0, 0, 0);
            if (open >= 1 && !g_close_at) emit(-2, 0, 0, fw, fh, 1, edge, 1, NOCLIP, 0, 0, 0);
            else {                                 /* the rows one after another from the right, within the segment; the rest with it */
                float rows_top = fh, rows_bot = 0;
                int k = 0, nshow = 0;
                for (int i = 0; i < NROW; i++) nshow += g_row_y[i] >= 0;
                float stag = nshow > 1 ? (0.2f / (nshow - 1) < 0.04f ? 0.2f / (nshow - 1) : 0.04f) : 0;
                for (int i = 0; i < NROW; i++) {
                    if (g_row_y[i] < 0) continue;
                    float y0 = (float)g_row_y[i], y1 = y0 + g_row_h;
                    if (y0 < rows_top) rows_top = y0; if (y1 > rows_bot) rows_bot = y1;
                    float p = g_close_at ? open : ease_out(((float)(now - g_open_at) / 1000 - 0.06f - k * stag) / 0.24f), sh = (1 - p) * 70 * s;
                    emit(-2, dx + sh, 0, fw, fh, p, ex, 1, NOCLIP, 0, y0, y1);
                    k++;
                }
                if (rows_top > rows_bot) emit(-2, dx, 0, fw, fh, 1, ex, 1, NOCLIP, 0, 0, 0);
                else { emit(-2, dx, 0, fw, fh, 1, ex, 1, NOCLIP, 0, 0, rows_top); emit(-2, dx, 0, fw, fh, 1, ex, 1, NOCLIP, 0, rows_bot, fh); }
            }
        }
    }
    int n = g_emit_n;
    g_emit = NULL; g_emit_n = g_emit_max = 0;
    ReleaseSRWLockExclusive(&g_lock);
    return n;
}
int pcmenu_layer_read(int which, void *dst, int w, int h) {          /* the layer's pixels (w x h, the panel's size): 0 when there are none */
    const Layer *l = which == 1 ? &g_hubs : which == 2 ? &g_words : NULL;
    int ok = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (l && l->px && w == g_pw && h == g_ph && l->n == w * h && l->x1 > l->x0) { memcpy(dst, l->px, (size_t)w * h * 4); ok = 1; }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* ---------------------------------------------------------------- changes */
static void add_work(LONG bit) { LONG o; do o = g_work; while (InterlockedCompareExchange(&g_work, o | bit, o) != o); }
/* Assign or clear (vk == 0) one Primary (col 0) or Secondary (col 1) keyboard/mouse binding.
 * Swaps on conflict so secondary menu keys (Enter / Backspace / Arrows) stay preserved when primary combat keys move. */
static void kb_assign(int slot, int col, int vk) {
    if (slot < 0 || slot >= 25 || (col != 0 && col != 1)) return;
    vk &= 0xff;
    int cur = g_kb[slot], p = cur & 0xff, s = (cur >> 8) & 0xff;
    if (!vk) {
        int next = col == 0 ? s : p;
        if (next == cur) return;
        if (!nnpad_kb_set(slot, next)) return;
        kb_show();
        printf("pcmenu: kb[%d] cleared slot %d -> 0x%04x (applied)\n", slot, col, next);
        return;
    }
    if ((col == 0 && p == vk) || (col == 1 && s == vk)) return;
    /* Self-swap primary <-> secondary if choosing the key already in this row's other slot */
    if ((col == 0 && s == vk) || (col == 1 && p == vk)) {
        int next = col == 0 ? (vk | (p << 8)) : (s ? (s | (vk << 8)) : vk);
        if (!nnpad_kb_set(slot, next)) return;
        kb_show();
        printf("pcmenu: kb[%d] swapped primary/secondary -> 0x%04x (applied)\n", slot, next);
        return;
    }
    int old_vk = col == 0 ? p : s;
    /* Swap with any other action holding vk (preserving that action's other slot, e.g. menu Enter/Backspace) */
    for (int j = 0; j < 25; j++) {
        if (j == slot) continue;
        int op = g_kb[j] & 0xff, os = (g_kb[j] >> 8) & 0xff;
        if (op == vk) {
            int rep = (old_vk && old_vk != os) ? old_vk : 0;
            int onext = rep ? (rep | (os << 8)) : os;
            nnpad_kb_set(j, onext);
        } else if (os == vk) {
            int rep = (old_vk && old_vk != op) ? old_vk : 0;
            int onext = op ? (op | (rep << 8)) : rep;
            nnpad_kb_set(j, onext);
        }
    }
    int next = col == 0 ? (vk | (s << 8)) : (p ? (p | (vk << 8)) : vk);
    if (!nnpad_kb_set(slot, next)) return;
    kb_show();
    { char lb[24]; printf("pcmenu: kb[%d] slot %d = %s (applied)\n", slot, col, kb_vk_label(vk, lb, sizeof lb)); }
}
static void set_value(int i, int k) {                    /* value k of row i: written, and applied where it can be */
    const Row *r = &k_rows[i];
    if (g_lock_why[i] || k < 0 || k >= row_count(i) || k == g_cur[i]) return;
    int ok;
    if (r->apply == A_SIZE) { char w[16], h[16]; sscanf(r->val[k], "%15[0-9]x%15[0-9]", w, h); ok = gfx_option_set("width", w) && gfx_option_set("height", h); }
    else if (r->apply == A_PROMPTS) { ok = nnpad_prompts_set(r->val[k]); g_fam = nnpad_button_prompts(); g_letter = nnpad_prompts_by_letter(); }      /* the hints and the bind names follow */
    else if (r->apply == A_MENU_SWAP) ok = nnpad_menu_swap_set(r->val[k]);
    else if (r->apply == A_LAYOUT) { ok = nnpad_layout_set(r->val[k]); g_letter = nnpad_prompts_by_letter(); }
    else if (r->apply == A_DEADZONE) ok = nnpad_deadzone_set(r->val[k]);
    else if (r->apply == A_CHAR) { g_ch = k; binds_show(); return; }
    else if (r->apply == A_BIND) { if (bind_assign(r->slot, k)) printf("pcmenu: %s = %s (%s)\n", r->key, pad_name(k), g_ch ? "Viola" : "Bayonetta"); binds_show(); return; }
    else if (r->apply == A_PRESET) {
        g_b_on[g_ch] = k != 0;
        rb_preset(g_ch, k ? k - 1 : options_control_type(g_ch), g_b[g_ch]);
        nnpad_bind_set(g_ch, k ? g_b[g_ch] : NULL);
        printf("pcmenu: %s = %s (%s)\n", r->key, r->val[k], g_ch ? "Viola" : "Bayonetta");
        binds_show();
        return;
    }
    else if (r->apply == A_PAGE || r->apply == A_KB_RESET) return;
    else if (r->apply == A_GFX_PRESET) {                   /* each key through its own row: written and applied as there (a row set by a variable stays) */
        const GfxPreset *p = &gfx_presets[k];
        const char *const key[5] = {"resolution_scale", "hud_upscale", "deband", "model_lod", "ambient_occlusion"}, *const val[5] = {p->resolution_scale, p->hud_upscale, p->deband, p->model_lod, p->ambient_occlusion};
        for (int m = 0; m < 5; m++) { int j = row_of(key[m]); set_value(j, find_val(j, val[m])); }
        printf("pcmenu: %s = %s (%s)\n", r->key, r->val[k], g_cur[i] != k ? "not every key could change: Custom" : row_restart(i) ? "applies when the panel closes" : "applied");
        return;
    }
    else if (r->apply == A_MOD) {                          /* issue 253: the game's code now (the panel holds the game), mods.ini for the next start */
        ok = mod_switch_mod_set(r->slot, k);
        g_cur[i] = mod_switch_mod_get(r->slot);            /* what runs now: also when not written, or its blocks are off */
        g_mod_fail = ok == 1 ? -1 : i;
        g_mod_why = ok;
        g_ver++;                                           /* (the failure's line too, when the value stays) */
        printf("pcmenu: mod %s = %s%s\n", row_label(i), r->val[k], ok == 1 ? " (applied)" : ok ? ": its blocks are off in config/mods.ini" : ": config/mods.ini could not be written");
        return;
    }
    else if (r->apply == A_MOUSE_CAM) ok = nnpad_mouse_cam_set(r->val[k]);
    else if (r->apply == A_MOUSE_SENS) ok = nnpad_mouse_sens_set(r->val[k]);
    else if (r->apply == A_MOUSE_INV) ok = nnpad_mouse_inv_set(r->val[k]);
    else if (r->apply == A_MOUSE_SPIN) ok = nnpad_mouse_spin_set(r->val[k]);
    else ok = gfx_option_set(r->key, r->val[k]);
    if (!ok) return;
    g_cur[i] = k;
    switch (r->apply) {
    case A_MODEL: game_model_lod = k + 1; break;
    case A_EFFECTS: game_effects = k + 1; break;
    case A_HUD: game_hud_centre = !strcmp(r->val[k], "16:9"); break;
    case A_VSYNC: display_vsync_apply(); add_work(2); break;
    case A_WINDOW: if (g_lock_why[i + 1] != 1) g_lock_why[i + 1] = k ? 3 : 0;      /* the size row below: borderless and fullscreen take the monitor's */
        /* fallthrough */
    case A_SIZE: if (!display_window_apply()) g_nowin = 1; break;
    case A_SCALE: if (!g_open) add_work(4); break;         /* (the panel: when it closes) */
    default: break;
    }
    preset_show(0);
    printf("pcmenu: %s = %s (%s)\n", r->key, r->val[k], !row_restart(i) ? "applied" : r->apply == A_SCALE ? "applies when the panel closes" : "applies at the next start");
}
/* a value's first two numbers (1.4; 1366x768; 16:10); 0 when it starts with none (auto, game) */
static int numbers2(const char *s, double *a, double *b) {
    char *e; *a = strtod(s, &e); *b = e != s && *e ? strtod(e + 1, NULL) : 0;
    return e != s;
}
static int before2(double a0, double a1, double b0, double b1) { return a0 < b0 || (a0 == b0 && a1 < b1); }
/* from a value not in the list (another version's, or the file edited by hand): the nearest one that way by its numbers
 * (1.4 -> 1.2 or 1.6, 16:10 -> 16:9 on the left); none that way: the ends when round (wrap), else -1 (stays) */
static int nearest(int i, int dir, int wrap) {
    double v0, v1, o0, o1, b0 = 0, b1 = 0;
    int n = row_count(i), best = -1, num = numbers2(g_raw[i], &v0, &v1), any = 0;      /* any: a row of numbers */
    for (int k = 0; k < n && num && k_rows[i].apply != A_BIND; k++) {
        if (!numbers2(k_rows[i].val[k], &o0, &o1)) continue;
        any = 1;
        if ((dir > 0 ? before2(v0, v1, o0, o1) : before2(o0, o1, v0, v1)) &&
            (best < 0 || (dir > 0 ? before2(o0, o1, b0, b1) : before2(b0, b1, o0, o1)))) { best = k; b0 = o0; b1 = o1; }
    }
    return best >= 0 ? best : wrap || !any ? (dir > 0 ? 0 : n - 1) : -1;
}
static void change(int i, int dir, int wrap) {             /* wrap 0 (left / right): stops at the ends; 1 (A, a click): round */
    int n = row_count(i);
    if (!n) return;                                        /* (a key row: its boxes are chosen, not stepped through) */
    if (k_rows[i].apply == A_BIND) wrap = 1;
    set_value(i, g_cur[i] < 0 ? nearest(i, dir, wrap) : wrap ? (g_cur[i] + dir + n) % n : g_cur[i] + dir);
}
static ULONGLONG g_cap_t;
static int g_cap_armed;
static int activate(int i, int dir) {                      /* A or a click on a row; 1 = it took the press and the row's value is not what changes */
    if (k_rows[i].apply == A_PAGE) { page_go(k_rows[i].slot); return 1; }
    if (k_rows[i].apply == A_KB) { g_cap = i; g_cap_col = g_kb_col; g_cap_t = GetTickCount64(); g_cap_armed = 0; return 1; }
    if (k_rows[i].apply == A_KB_RESET) {
        if (!g_quit_ask) { g_quit_ask = 1; return 1; }
        g_quit_ask = 0;
        if (nnpad_kb_reset()) { kb_show(); printf("pcmenu: keyboard and mouse reset to the defaults\n"); }
        return 1;
    }
    if (k_rows[i].apply == A_QUIT) {
        if (!g_quit_ask) { g_quit_ask = 1; return 1; }
        printf("pcmenu: Quit to desktop chosen\n");
        display_quit();                                    /* the window thread sets g_display_close: this panel closes, and nn::oe decides as for the window */
        return 1;
    }
    if (k_rows[i].apply == A_BIND) { g_cap = i; g_cap_t = GetTickCount64(); g_cap_armed = 0; return 1; }
    change(i, dir, 1);
    return 0;
}
/* options_row.c, the game's main thread: the rows by key for the game's own Options screen. The value as the panel has it
 * (one of the row's spellings, else the file's text as it is) and whether it waits for the next start; a set goes through
 * set_value, so the file and what applies at once are the panel's. */
static int row_of(const char *key) { for (int i = 0; i < NROW; i++) if (!strcmp(k_rows[i].key, key)) return i; return -1; }
const char *pcmenu_key_get(const char *key, int *pending) {
    int i = row_of(key);
    if (i < 0) return "";
    AcquireSRWLockExclusive(&g_lock);
    if (!g_inited) menu_init();
    const char *v = g_cur[i] >= 0 ? k_rows[i].val[g_cur[i]] : g_raw[i];
    if (pending) *pending = row_restart(i);
    ReleaseSRWLockExclusive(&g_lock);
    return v;
}
void pcmenu_key_set(const char *key, const char *val) {
    int i = row_of(key);
    if (i < 0) return;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_inited) menu_init();
    int was = g_cur[i];
    set_value(i, find_val(i, val));
    if (g_cur[i] != was) g_ver++;
    else if (g_lock_why[i]) printf("pcmenu: %s is set by %s: not changed\n", key, g_lock_why[i] == 1 ? k_rows[i].env : "the display mode");
    ReleaseSRWLockExclusive(&g_lock);
    if (g_work && !g_open) nvn_front_post_pcmenu();        /* (outside the lock: the job takes it, and this may wait for room in the queue) */
}

/* ---------------------------------------------------------------- the menu's thread */
static int g_log = -1;
static void mouse_at(int *x, int *y, int *down) {          /* window pixels; -1 = not over the window */
    *x = *y = -1;
    *down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
#ifdef _WIN32
    POINT p; HWND h = GetForegroundWindow(); DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) { *down = 0; return; }       /* another program in front: its pointer and clicks are not ours (as nnhid.c's keyboard_ours) */
    if (GetCursorPos(&p) && ScreenToClient(h, &p)) { *x = p.x; *y = p.y; }
#else
    { extern int display_mouse_pixels(int *x, int *y); display_mouse_pixels(x, y); }
#endif
}
static DWORD WINAPI menu_thread(LPVOID arg) {
    (void)arg;
    int prev_dir = 0, prev_ok = 1, prev_back = 1, prev_tab = 1, prev_click = 1, prev_del = 1, rep_at = 0, mx0 = -2, my0 = -2;
    ULONGLONG t_dir = 0;
    float sens; int inv;
    display_mouse_want(0);                                 /* the cursor back for the menu (the mouse camera lets it go) */
    display_mouse_wheel_take();                            /* (what the wheel did in the game is not the menu's) */
    while (g_open && !g_display_close) {
        uint64_t b; int lx, ly, mx, my, md;
        nnhid_menu_read(&b, &lx, &ly, g_swap);
        enum { BA = 1 << 0, BB = 1 << 1, BL = 1 << 6, BR = 1 << 7, BPLUS = 1 << 10, BMINUS = 1 << 11, BLEFT = 1 << 12, BUP = 1 << 13, BRIGHT = 1 << 14, BDOWN = 1 << 15 };
        int up = (b & BUP) || ly > 16000 || nnhid_menu_key(VK_UP), down = (b & BDOWN) || ly < -16000 || nnhid_menu_key(VK_DOWN);
        int left = (b & BLEFT) || lx < -16000 || nnhid_menu_key(VK_LEFT), right = (b & BRIGHT) || lx > 16000 || nnhid_menu_key(VK_RIGHT);
        int ok = (b & BA) || nnhid_menu_key(VK_RETURN) || nnhid_menu_key(VK_SPACE);
        int back = (b & BB) || nnhid_menu_key(VK_ESCAPE) || nnhid_menu_key(VK_BACK) || nnhid_menu_key(VK_F1) || (b & (BPLUS | BMINUS)) == (BPLUS | BMINUS);
        int tab_next = (b & BR) || nnhid_menu_key('E'), tab = tab_next || (b & BL) || nnhid_menu_key('Q');      /* L / Q the tab before, R / E the one after (two tabs: either way is the other one) */
        int del = nnhid_menu_key(0x2E), wheel = display_mouse_wheel_take();      /* Del: a key row's chosen box is emptied */
        int dir = up ? 1 : down ? 2 : left ? 3 : right ? 4 : 0;
        ULONGLONG now = GetTickCount64();
        if (g_cap >= 0) {                                  /* a row waits: only its device counts (the pad, or keys and mouse buttons), and what is down now has to go up first */
            int kb = k_rows[g_cap].apply == A_KB, esc = nnhid_menu_key(VK_ESCAPE);
            uint32_t p = kb ? (uint32_t)nnhid_menu_any_vk() : nnhid_menu_pad();
            g_cap_armed |= !p && !esc;
            if (esc || now - g_cap_t > 8000 || (g_cap_armed && p)) {
                AcquireSRWLockExclusive(&g_lock);
                if (!esc && p && kb) kb_assign(k_rows[g_cap].slot, g_cap_col, (int)p);
                else if (!esc && p) { int k = 0; while (!(p >> k & 1)) k++; set_value(g_cap, k); }
                g_cap = -1; g_ver++;
                ReleaseSRWLockExclusive(&g_lock);
            }
            ok = back = tab = del = prev_ok = prev_back = prev_tab = prev_del = prev_click = 1; wheel = 0;      /* (the press that ends it does nothing else) */
            if (g_cap >= 0) dir = 0; else { prev_dir = dir; rep_at = 0; }      /* (an arrow that was taken moves nothing while it stays down) */
        }
        int step = dir && (dir != prev_dir || (rep_at && now >= t_dir + (ULONGLONG)rep_at));
        if (dir != prev_dir) { t_dir = now; rep_at = 380; } else if (step) { t_dir = now; rep_at = 90; }
        prev_dir = dir;
        mouse_at(&mx, &my, &md);
        AcquireSRWLockExclusive(&g_lock);
        int was_sel = g_sel, was_cur[NROW], was_col = g_kb_col;
        memcpy(was_cur, g_cur, sizeof g_cur);
        if (step && (dir == 1 || dir == 2)) { do g_sel = (g_sel + (dir == 1 ? NROW - 1 : 1)) % NROW; while (!row_on(g_sel)); }
        for (int n = wheel < 0 ? -wheel : wheel; n > 0; n--)      /* the wheel: a row a notch, stopping at the ends */
            for (int i = g_sel + (wheel < 0 ? 1 : -1); i >= 0 && i < NROW; i += wheel < 0 ? 1 : -1) if (row_on(i)) { g_sel = i; break; }
        if (step && (dir == 3 || dir == 4) && k_rows[g_sel].apply == A_KB) g_kb_col = dir == 4;
        else if (step && (dir == 3 || dir == 4)) change(g_sel, dir == 3 ? -1 : 1, 0);
        if (del && !prev_del && k_rows[g_sel].apply == A_KB) { kb_assign(k_rows[g_sel].slot, g_kb_col, 0); g_ver++; }
        if (ok && !prev_ok) { activate(g_sel, 1); g_ver++; }
        if (tab && !prev_tab) { int nt = g_mods ? 3 : 2; page_go(tab_page((tab_of(g_page) + (tab_next ? 1 : nt - 1)) % nt)); g_ver++; }      /* (from the buttons or the keys: as from Controls) */
        int px = mx - g_rect[0], py = my - g_rect[1], click = md && !prev_click;
        if (mx >= 0 && (mx != mx0 || my != my0 || click) && px >= 0 && px < g_pw && py >= 0 && py < g_ph) {      /* the mouse: hover chooses, a click changes */
            for (int i = 0; i < NROW; i++)                 /* a row's own span: the panel covers the window, its rows step down the diagonal */
                if (g_row_y[i] >= 0 && py >= g_row_y[i] && py < g_row_y[i] + g_row_h && px >= g_row_x0[i] && px < g_row_x1[i] && g_cap < 0) {
                    g_sel = i;
                    if (k_rows[i].apply == A_KB && px >= g_pill_x[i][0]) g_kb_col = px >= g_pill_x[i][1];
                    if (click && px >= g_val_x0[i] - g_row_h) { activate(i, px < g_val_x0[i] + g_row_h ? -1 : 1); g_ver++; break; }
                }
            if (md && g_bar_n && g_cap < 0 && px >= g_bar[0] && px < g_bar[0] + g_bar[2] && py >= g_bar[1] && py < g_bar[1] + g_bar[3])
                for (int i = 0, o = 0, want = (py - g_bar[1]) * g_bar_n / g_bar[3]; i < NROW; i++) if (row_on(i) && o++ == want) g_sel = i;
            for (int p = 0; p < (g_mods ? 3 : 2); p++)
                if (click && tab_page(p) != g_page && px >= g_tab_r[p][0] && px < g_tab_r[p][0] + g_tab_r[p][2] && py >= g_tab_r[p][1] && py < g_tab_r[p][1] + g_tab_r[p][3]) { page_go(tab_page(p)); g_ver++; }
            if (click && px >= g_close_r[0] && px < g_close_r[0] + g_close_r[2] && py >= g_close_r[1] && py < g_close_r[1] + g_close_r[3]) back = 1, prev_back = 0;
        }
        mx0 = mx; my0 = my;
        if (g_sel != was_sel) g_quit_ask = 0;              /* asked on another row since: from the start */
        if (g_sel != was_sel || g_kb_col != was_col || memcmp(was_cur, g_cur, sizeof g_cur)) g_ver++;
        ReleaseSRWLockExclusive(&g_lock);
        if (g_log && (step || (ok && !prev_ok) || (back && !prev_back) || (tab && !prev_tab) || click)) printf("pcmenu: input: %s%s%s%s%s -> row %d (%s)\n", step ? (dir == 1 ? "up " : dir == 2 ? "down " : dir == 3 ? "left " : "right ") : "", ok && !prev_ok ? "A " : "", back && !prev_back ? "B " : "", tab && !prev_tab ? "page " : "", click ? "click " : "", g_sel, k_rows[g_sel].key);
        prev_ok = ok; prev_click = md; prev_tab = tab; prev_del = del;
        if (back && !prev_back && !g_close_at) {
            if (g_page < 2 || g_page == 4 || g_direct) { g_close_at = now; g_ver++; }      /* the closing plays (PCM_CLOSE_MS); the game goes on after it */
            else {
                AcquireSRWLockExclusive(&g_lock);
                int from = g_page;
                page_go(1); g_sel = row_of(from == 3 ? "kb_controls" : "controls"); g_ver++;
                ReleaseSRWLockExclusive(&g_lock);
            }
        }
        prev_back = back;
        if (g_close_at && (now - g_close_at >= PCM_CLOSE_MS || !g_gpu)) break;
        if (!InterlockedExchange(&g_job, 1) && !nvn_front_post_pcmenu()) InterlockedExchange(&g_job, 0);
        Sleep(16);
    }
    InterlockedExchange(&g_release, 0xff);                 /* each player reads an idle pad until it has let go of everything */
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < NROW; i++) if (k_rows[i].apply == A_SCALE || k_rows[i].apply == A_GFX_PRESET) g_start[i] = g_cur[i];
    InterlockedExchange(&g_open, 0);
    ReleaseSRWLockExclusive(&g_lock);
    if (!g_display_close) { add_work(4); nvn_front_post_pcmenu(); }      /* before the game goes on: its next commands come after the job */
    InterlockedExchange(&g_guest_frozen, 0);
    if (nnpad_mouse_cfg(&sens, &inv)) display_mouse_want(1);
    printf("pcmenu: closed; the game goes on\n");
    fflush(stdout);
    return 0;
}
static void menu_open(const char *why, int controls, int ch) {
    if (InterlockedExchange(&g_open, 1)) return;
    g_hint_until = 0;
    if (g_log < 0) g_log = getenv("WT_PCMENU_LOG") && atoi(getenv("WT_PCMENU_LOG"));
    AcquireSRWLockExclusive(&g_lock);
    if (!g_f_ui.data && !fonts_init()) { ReleaseSRWLockExclusive(&g_lock); InterlockedExchange(&g_open, 0); printf("pcmenu: the font cannot be read\n"); return; }
    if (!g_inited) menu_init();
    g_swap = nnpad_menu_swapped();
    g_fam = nnpad_button_prompts();
    g_letter = nnpad_prompts_by_letter();
    g_open_at = GetTickCount64(); g_close_at = 0;
    g_ch = ch;
    binds_load();
    mods_show();
    page_go(controls ? 2 : 0); g_direct = controls;
    g_ver++;
    ReleaseSRWLockExclusive(&g_lock);
    InterlockedExchange(&g_guest_frozen, 1);               /* the game stops at its next SDK call (hostrt.c) */
    printf("pcmenu: opened (%s); the game is held\n", why);
    fflush(stdout);
    HANDLE th = CreateThread(NULL, 0, menu_thread, NULL, 0, NULL);
    if (th) CloseHandle(th); else { InterlockedExchange(&g_guest_frozen, 0); InterlockedExchange(&g_open, 0); }
}
void pcmenu_open_game(void) { menu_open("the game's Options: PC Settings", 0, 0); }     /* options_row.c, the game's main thread */
void pcmenu_open_controls(int ch) { menu_open("the game's Options: Controls", 1, ch); }
/* nnhid.c, at every pad state the game reads: opens the menu, and says when the game gets an idle pad */
int pcmenu_gate(uint32_t id, uint64_t buttons) {
    static int prev = 1, test = -1;
    static ULONGLONG t0;
    LONG bit = id < 8 ? 1L << id : 0, o;
    if (g_open) return 1;
    if (id == 0) {
        int f1 = nnhid_menu_key(VK_F1), combo = (buttons & 0xc00) == 0xc00;      /* Start + Select (the game uses L3 and R3) */
        if (test < 0) { const char *e = getenv("WT_PCMENU_OPEN"); test = e ? atoi(e) : 0; t0 = GetTickCount64(); }
        if (test > 0 && GetTickCount64() - t0 >= (ULONGLONG)test * 1000) { test = 0; menu_open("WT_PCMENU_OPEN", 0, 0); return 1; }
        if ((f1 || combo) && !prev && !(g_release & 1)) { prev = 1; menu_open(f1 ? "F1" : "Start + Select", 0, 0); return 1; }
        prev = f1 || combo;
        if (prev && (g_release & 1)) return 1;             /* the F1 that closed it is still down */
    }
    if (!(g_release & bit)) return 0;
    if (buttons) return 1;
    do o = g_release; while (InterlockedCompareExchange(&g_release, o & ~bit, o) != o);
    if (g_log > 0) printf("pcmenu: player %u's input reaches the game again\n", id + 1);
    return 0;
}
