/* Witch Time's identity and settings: what the shared runtime, launcher and build tool (affogato/) know of this game. The
 * names are read by C, C++, resources, CMake and agbuild's build.rs, which takes the lines `#define PROJECT_X "..."` as they
 * are. affogato/runtime/game_options.h explains every GAME_* setting and has its default. */
#ifndef PROJECT_H
#define PROJECT_H
#define PROJECT_NAME "Witch Time"        /* as the player sees it: window titles, messages, shortcuts */
#define PROJECT_SLUG "witch-time"        /* window and desktop ids; the game's program is witch-time-game */
#define PROJECT_ENV "WT"                 /* the players' variables: WT_X is read as AG_X */
#define PROJECT_REPO "Zexyen/Witch-Time"         /* the launcher updates from its releases */
#define PROJECT_LAUNCHER "witch-time"    /* the launcher, which players start, as it was named since the first release */
#define PROJECT_APPIMAGE_NAME "WitchTime"        /* the AppImage's folder beside it, since the first release */

#define LAUNCHER_FONTS {"Marcellus-Regular.ttf", "Marcellus", 400}      /* launcher/ui/fonts */
#define LAUNCHER_ROWS {"icon", "Launcher icon", "The window's, and a new desktop shortcut's", \
    {{"standard", "Standard"}, {"ornate", "Ornate dial"}}, 4, nullptr, "/launcher.ini"},      /* launcher/launcher_app.h */

/* agbuild/mod.rs STEPS */
#define GAME_STEPS(X) X("book", 10, "building the picture book") X("text", 2, "making menu text")
/* runtime/game_fs.h builtin_mods_init reads it */
#define GAME_BUILTIN_MODS(X) \
    X("training-infinite-hp", "Training room: infinite enemy HP", "Enemies in the training room cannot die and refill their health; next start")
#define GAME_MODS_NOTE " No achievements while a code mod is on."
#define GAME_PROGRAM_MISSING "The Old Picture Book isn't built. Use Change dump: an XCI or NSP with Update 1.2.0, or a folder with program1."

/* What nn::settings gives the game (its main has these ten). */
#define GAME_LANGUAGES(X) \
    X("en-US", "English") X("fr", "French") X("de", "German") X("it", "Italian") X("es", "Spanish") X("ja", "Japanese") \
    X("ko", "Korean") X("zh-Hans", "Chinese (Simp.)") X("zh-Hant", "Chinese (Trad.)") X("ru", "Russian")

#define GAME_IMPORTS register_b3_game            /* b3_hooks.c, these three */
#define GAME_PAD_POLL b3_pad_poll
#define GAME_COMMANDS b3_command
#define GAME_PROMPT_TEXTURES 1                   /* prompts.c */
/* graphics.ini's key without a row: b3_hooks.c pcmenu_hint */
#define GAME_INI \
    "; pause_hint = first | always | off\r\n" \
    ";   The small \"PC SETTINGS  F1 \xC2\xB7 Start + Select\" note at the bottom right when the game's pause menu opens. first: only at the\r\n" \
    ";   first pause after each start. always: at every pause. off: never.\r\n" \
    "pause_hint = first\r\n" \
    "\r\n"
#define GAME_FS_HOOKS 1                          /* game_fs.h, these two */
#define GAME_FS_ARCHIVES 1

#define GAME_FPS 60
/* Interval 2 above 60 fps is the spider ride's exact-step scene (eva142): 60 single steps a second at any frame_rate
 * (game_shim_eh.c h_fps_mode_set). Below 60 it is the console's 30 fps mode. */
#define GAME_INTERVAL_HZ(iv, rate) ((iv) == 2 && (rate) > 60 ? 60 : 60 / (iv))
/* A scene's movie (ev*.webm) is told as 30 fps whatever its file has: the game counts its frames in 30ths of a second (seconds *
 * 30.0 at 0x7100cd7650 while a sound leads it, picture time * this rate at 0x7100cd74f4 when none does, and the scene doubles
 * both), so a 60 fps replacement ran subtitles and rumble at twice the speed in the movies without a sound to follow (ev0011).
 * Pictures are shown by their time: all 60 still appear (#213). */
#define GAME_MOVIE_FPS(name, fps) (!strncmp(name, "ev", 2) ? 30 : (fps))
#define GAME_HAS_CUTSCENE_FPS 0
#define GAME_HAS_RAY_TRACING 0
#ifdef __ANDROID__
#define GAME_FLASHLOG 0
#endif
#define GAME_SWITCHES(X) \
    X(DISCORD, "discord_presence", "Discord status", "Your friends see the chapter and verse", \
      "A running Discord client shows your friends the chapter, verse, difficulty, area and time in the chapter.")

#define GAME_NATIVE_H_DOCKED 900
#define GAME_NATIVE_H_HANDHELD 496
/* The clouds are cut out around whoever stands in front of them in a 520x360 pass, so draw it as wide as the 1440 scene, otherwise
 * the player's outline turns into blocks (#207, #478). */
#define GAME_RS_EXTRA_FACTOR (1440.0f / 520.0f)
#define GAME_HAS_ASPECT 1
#define GAME_LIVE_ASPECT 1               /* game_shim_eh.c takes a new shape while the game runs (Android foldables) */
#define GAME_HAS_HUD_AREA 1
#define GAME_HAS_MODEL_LOD 1
#define GAME_HAS_EFFECTS 1
#define GAME_HAS_FILM_GRAIN 1
#define GAME_HAS_AO 1
#define GAME_HAS_MOUSE_SPIN 1
#define GAME_HAS_SURROUND 1

#define GAME_TEXTURES_GB 15.7
#define GAME_SCALES(X) X("0.4") X("0.5") X("0.6") X("0.75") X("0.8") X("1.0") X("1.2") X("1.6") X("2.0") X("2.4") X("3.0")   /* 360p to 2700p */
#define GAME_GFX_PRESETS(X) \
    X("resolution_scale",  "0.5",  "1.0",  "1.2",     "1.6") \
    X("hud_upscale",       "off",  "off",  "2x",      "4x") \
    X("deband",            "off",  "on",   "on",      "on") \
    X("model_lod",         "game", "game", "highest", "highest") \
    X("ambient_occlusion", "off",  "off",  "on",      "on")

/* The panel's own look: runtime/game_panel.h. Its turning wheel is 14 pictures; each character keeps a button layout that starts
 * as one of the game's control types (options_row.c game_pad_*). */
#define GAME_PANEL_ART 14
#define GAME_PAD_LAYOUTS "Bayonetta", "Viola"
#define GAME_PAD_PRESETS "Game's setting", "Type A", "Type B", "Type C", "Type D"

/* what the buttons do in play, in the panel's Keyboard & Mouse and Controller Buttons pages */
#define GAME_ROW_TEXTS(X) \
    X("kb_x", "Punch", "") X("kb_a", "Kick / Confirm", "") X("kb_b", "Jump / Back", "") X("kb_y", "Shoot", "") X("kb_zr", "Dodge", "") \
    X("kb_zl", "Demon Slave", "") X("kb_l", "Weapon Switch", "") X("kb_r", "Stance Change", "") X("kb_r3", "Camera / Lock On", "") \
    X("kb_l3", "Waypoint", "") X("kb_left", "Demon Select / Menu, left", "") X("kb_up", "Demon Select / Menu, up", "") \
    X("kb_right", "Demon Select / Menu, right", "") X("kb_down", "Taunt / Menu, down", "") X("kb_minus", "Subscreen", "") \
    X("kb_plus", "Pause", "") X("kb_ls_up", "Move up", "") X("kb_ls_down", "Move down", "") X("kb_ls_left", "Move left", "") \
    X("kb_ls_right", "Move right", "") X("kb_walk", "Walk", "") X("kb_rs_up", "Camera up", "") X("kb_rs_down", "Camera down", "") \
    X("kb_rs_left", "Camera left", "") X("kb_rs_right", "Camera right", "") \
    X("pad_x", "Punch", "") X("pad_a", "Kick", "") X("pad_b", "Jump", "") X("pad_y", "Shoot", "") X("pad_zr", "Dodge", "") \
    X("pad_zl", "Demon Slave", "") X("pad_l", "Weapon Switch", "") X("pad_r", "Stance Change", "") X("pad_r3", "Camera / Lock On", "") \
    X("pad_l3", "Waypoint", "") X("pad_left", "Demon Select, left", "") X("pad_up", "Demon Select, up", "") \
    X("pad_right", "Demon Select, right", "") X("pad_down", "Taunt", "") X("pad_minus", "Subscreen", "") X("pad_plus", "Pause", "") \
    X("hd_rumble", "", "On a DualSense, DualShock 4, Switch Pro or Xbox controller (RenHDrum). Off, and on others: plain rumble.") \
    X("pad_controls", "", "Rebind every button of gameplay, for Bayonetta and for Viola. Menus keep theirs, and the game's prompts show yours.") \
    X("effects", "", "Reduced hides the player's and weapons' own trails and sparkles in fights; enemy attacks, hit flashes and blood stay.") \
    X("mouse_spin", "", "Circle the mouse for 360-degree attacks, Bullet Climax, Demon Slave spins, spin QTEs and Hourglass wheels (with Mouse camera on). WASD always works too.") \
    X("mods", "", "A code mod from the mods folder. It switches now and works as the game next runs its code (some only after a reload), and stays so at the next start (config/mods.ini). While any code mod is on, achievements are not given.")
#endif
