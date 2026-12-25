/* Self-test of the PC settings menu without the game: graphics.ini rewritten in place (gfx_option_set, gfx_ini_get) and the
 * panel drawn at two window sizes (pcmenu.c), the pictures written as BMP into the folder given (for a look).
 *   clang -D_GNU_SOURCE -D'__declspec(x)=' -Iruntime/posix -Iruntime -Iruntime/gen tests/pcmenu_selftest.c runtime/gfx_options.c \
 *         runtime/plat_posix.c -lm -o /tmp/pcmenu_selftest && /tmp/pcmenu_selftest /tmp/pcmenu_test */
#include "../runtime/pcmenu.c"
#include <assert.h>
#include <sys/stat.h>

volatile LONG g_guest_frozen, g_display_close;
volatile int game_model_lod;
volatile int game_effects;
volatile int game_hud_centre;
static int g_vsync_applied, g_win_applied;
void nnhid_menu_read(uint64_t *b, int *lx, int *ly, int swap_ab) { (void)swap_ab; *b = 0; *lx = *ly = 0; }
int nnhid_menu_key(int vk) { (void)vk; return 0; }
int nvn_front_post_pcmenu(void) { return 1; }
int nvn_vk_hdr_on(void) { return 0; }
void display_vsync_apply(void) { g_vsync_applied++; }
int display_window_apply(void) { g_win_applied++; return 1; }
static int g_quits;
void display_quit(void) { g_quits++; }
void display_mouse_want(int on) { (void)on; }
/* issue 338: the keyboard's bindings, as nnpad_sdl.c keeps them (first | second << 8) */
#define TKB2(a, b) ((a) | ((b) << 8))
static const int g_tkb_def[25] = {TKB2(VK_RBUTTON, VK_RETURN), TKB2(VK_SPACE, VK_BACK), VK_LBUTTON, 'E', 'C', TKB2(VK_MBUTTON, 'V'),
    'R', 'F', TKB2('Q', VK_XBUTTON1), VK_LSHIFT, VK_ESCAPE, VK_TAB, TKB2(VK_LEFT, '1'), TKB2(VK_UP, '2'), TKB2(VK_RIGHT, '3'), TKB2(VK_DOWN, 'T'),
    'A', 'W', 'D', 'S', 'J', 'I', 'L', 'K', VK_LCONTROL};
static int g_tkb[25], g_mcam = 1, g_minv, g_any_vk;
static float g_msens = 1.0f;
static const char *g_mouse_spin = "on";
int nnpad_mouse_cfg(float *s, int *i) { *s = g_msens; *i = g_minv; return g_mcam; }
int nnpad_mouse_cam_set(const char *v) { g_mcam = !strcmp(v, "stick") ? 2 : !strcmp(v, "on"); return 1; }
int nnpad_mouse_sens_set(const char *v) { g_msens = (float)atof(v); return 1; }
int nnpad_mouse_inv_set(const char *v) { g_minv = !strcmp(v, "on"); return 1; }
int nnpad_kb_vk(int idx) { return g_tkb[idx]; }
int nnpad_kb_set(int idx, int vk) { g_tkb[idx] = vk; return 1; }
int nnpad_kb_reset(void) { memcpy(g_tkb, g_tkb_def, sizeof g_tkb); g_mcam = 1; g_msens = 1.0f; g_minv = 0; g_mouse_spin = "on"; return 1; }
int nnhid_menu_any_vk(void) { return g_any_vk; }
int display_mouse_wheel_take(void) { return 0; }
static const char *g_prompts = "playstation";
const char *nnpad_prompts_setting(void) { return g_prompts; }
int nnpad_prompts_set(const char *val) { g_prompts = val; return 1; }
static const char *g_menu_swap = "off";
const char *nnpad_menu_swap_setting(void) { return g_menu_swap; }
int nnpad_menu_swap_set(const char *val) { g_menu_swap = val; return 1; }
int nnpad_menu_swapped(void) { return !strcmp(g_menu_swap, "on"); }
static const char *g_layout = "auto";
const char *nnpad_layout_setting(void) { return g_layout; }
int nnpad_layout_set(const char *val) { g_layout = val; return 1; }
static const char *g_deadzone = "0.10";
const char *nnpad_deadzone_setting(void) { return g_deadzone; }
int nnpad_deadzone_set(const char *val) { g_deadzone = val; return 1; }
const char *nnpad_mouse_spin_setting(void) { return g_mouse_spin; }
int nnpad_mouse_spin_set(const char *val) { g_mouse_spin = val; return 1; }
int nnpad_button_prompts(void) { return 3; }
int nnpad_prompts_by_letter(void) { return 1; }
static uint8_t g_saved[2][16];
static int g_saved_on[2], g_type[2];
int nnpad_bind_get(int ch, unsigned char *o) { if (g_saved_on[ch]) memcpy(o, g_saved[ch], 16); return g_saved_on[ch]; }
int nnpad_bind_set(int ch, const unsigned char *b) { g_saved_on[ch] = b != NULL; if (b) memcpy(g_saved[ch], b, 16); return 1; }
int options_control_type(int ch) { return g_type[ch]; }
static uint32_t g_pad;
uint32_t nnhid_menu_pad(void) { return g_pad; }
int display_mouse_pixels(int *x, int *y) { *x = *y = -1; return 0; }
int mod_switch_mod_count(void) { return 0; }
const char *mod_switch_mod_name(int i) { (void)i; return ""; }
int mod_switch_mod_get(int i) { (void)i; return 0; }
int mod_switch_mod_set(int i, int on) { (void)i; (void)on; return 0; }
SHORT GetAsyncKeyState(int vk) { (void)vk; return 0; }

static char *slurp(const char *path) { FILE *f = fopen(path, "rb"); fseek(f, 0, SEEK_END); long z = ftell(f); fseek(f, 0, SEEK_SET); char *b = malloc((size_t)z + 1); size_t n = fread(b, 1, (size_t)z, f); fclose(f); b[n] = 0; return b; }      /* whole: graphics.ini is past 16 KB */
static void spit(const char *path, const char *s) { FILE *f = fopen(path, "wb"); fputs(s, f); fclose(f); }
static void save_bmp(const char *path, const uint8_t *px, int w, int h) {
    FILE *f = fopen(path, "wb");
    uint8_t head[54] = {'B', 'M'};
    uint32_t row = ((uint32_t)w * 3 + 3) & ~3u, size = 54 + row * (uint32_t)h, v;
    memcpy(head + 2, &size, 4); v = 54; memcpy(head + 10, &v, 4); v = 40; memcpy(head + 14, &v, 4); memcpy(head + 18, &w, 4); memcpy(head + 22, &h, 4); head[26] = 1; head[28] = 24;
    fwrite(head, 1, 54, f);
    uint8_t *r = calloc(1, row);
    for (int y = h - 1; y >= 0; y--) { for (int x = 0; x < w; x++) memcpy(r + x * 3, px + ((size_t)y * w + x) * 4, 3); fwrite(r, 1, row, f); }
    free(r); fclose(f);
}
static void panel(const char *dir, const char *name, int W, int H) {
    int r[4]; unsigned gen;
    assert(pcmenu_panel_size(W, H, r, &gen));
    assert(r[0] >= 0 && r[1] >= 0 && r[0] + r[2] <= W && r[1] + r[3] <= H && r[2] > 100 && r[3] > 100);
    uint8_t *px = malloc((size_t)r[2] * r[3] * 4);
    pcmenu_panel_read(px, r[2], r[3]);
    char path[300]; snprintf(path, sizeof path, "%s/%s.bmp", dir, name);
    save_bmp(path, px, r[2], r[3]);
    printf("panel %dx%d in a %dx%d window: %s\n", r[2], r[3], W, H, path);
    free(px);
}

int main(int argc, char **argv) {
    memcpy(g_tkb, g_tkb_def, sizeof g_tkb);
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char ini[300], buf[64];
    snprintf(ini, sizeof ini, "%s/graphics_test.ini", dir);
    mkdir(dir, 0755);
    /* a file of CRLF lines with comments, an unknown key, a key twice, no newline at the end */
    spit(ini, "; comment = not a key\r\nwindow = windowed\r\nvsync   =   auto   \r\nmystery = 7\r\naspect_ratio = 21:9\r\nhud_area = 16:9\r\n[section]\r\nvsync = clock\r\nresolution_scale = 1.0");
    setenv("WT_GRAPHICS_CONFIG", ini, 1);
    /* a value not in a row's list (v0.5.2's 1.4, a hand-edited 16:10, custom frame_rate 100): the nearest one that way; none: left / right stay */
    int rs = row_of("resolution_scale"), ar = row_of("aspect_ratio"), ws = row_of("size"), fr = row_of("frame_rate");
    assert(row_of("cutscene_fps") < 0 && fr == 3);
    snprintf(g_raw[rs], sizeof g_raw[rs], "1.4");
    assert(!strcmp(k_rows[rs].val[nearest(rs, 1, 0)], "1.6") && !strcmp(k_rows[rs].val[nearest(rs, -1, 0)], "1.2"));
    snprintf(g_raw[rs], sizeof g_raw[rs], "9");
    assert(nearest(rs, 1, 0) == -1 && nearest(rs, 1, 1) == 0 && !strcmp(k_rows[rs].val[nearest(rs, -1, 0)], "3.0"));
    snprintf(g_raw[ar], sizeof g_raw[ar], "16:10");
    assert(!strcmp(k_rows[ar].val[nearest(ar, -1, 0)], "16:9") && nearest(ar, 1, 0) == -1);
    snprintf(g_raw[ws], sizeof g_raw[ws], "1280x800");
    assert(!strcmp(k_rows[ws].val[nearest(ws, -1, 0)], "1280x720") && !strcmp(k_rows[ws].val[nearest(ws, 1, 0)], "1600x900"));
    snprintf(g_raw[fr], sizeof g_raw[fr], "100");
    assert(!strcmp(k_rows[fr].val[nearest(fr, -1, 0)], "90") && !strcmp(k_rows[fr].val[nearest(fr, 1, 0)], "120"));
    snprintf(g_raw[fr], sizeof g_raw[fr], "35");
    assert(!strcmp(k_rows[fr].val[nearest(fr, -1, 0)], "30") && !strcmp(k_rows[fr].val[nearest(fr, 1, 0)], "40"));
    int vs = row_of("vsync");                              /* a number in a row of words: the ends, as before */
    snprintf(g_raw[vs], sizeof g_raw[vs], "1");
    assert(nearest(vs, 1, 0) == 0 && nearest(vs, -1, 0) == row_count(vs) - 1);
    g_raw[rs][0] = g_raw[ar][0] = g_raw[ws][0] = g_raw[fr][0] = g_raw[vs][0] = 0;
    {   /* the size row is locked while the window is not windowed (borderless and fullscreen take the monitor's size) */
        int wm = row_of("window"), was = g_cur[wm];
        set_value(wm, 2); assert(g_lock_why[ws] == 3);
        set_value(wm, 0); assert(g_lock_why[ws] == 0);
        set_value(wm, was);
    }
    assert(gfx_options()->present == 0);                   /* the last vsync line wins: clock */
    assert(gfx_ini_get("vsync", buf, sizeof buf) && !strcmp(buf, "clock"));
    assert(fabsf(gfx_options()->aspect_ratio - 21.0f / 9.0f) < 1e-5f && fabs(atof(getenv("RECOMPS_ASPECT")) - 21.0 / 9.0) < 1e-5);      /* <w>:<h>, handed on */
    assert(gfx_options()->hud_centre == 1 && !strcmp(getenv("RECOMPS_HUD_CENTRE"), "1"));
    assert(!gfx_ini_get("aspect", buf, sizeof buf));
    assert(gfx_option_set("vsync", "off") && gfx_options()->present == 2);
    char *s = slurp(ini);
    assert(!strcmp(s, "; comment = not a key\r\nwindow = windowed\r\nvsync   =   off   \r\nmystery = 7\r\naspect_ratio = 21:9\r\nhud_area = 16:9\r\n[section]\r\nvsync = off\r\nresolution_scale = 1.0"));
    free(s);
    assert(gfx_option_set("aspect", "stretch") && gfx_options()->aspect_stretch == 1);
    s = slurp(ini);
    assert(strstr(s, "resolution_scale = 1.0\r\naspect = stretch\r\n") && strstr(s, "mystery = 7\r\n"));
    free(s);
    assert(gfx_option_set("resolution_scale", "2.4") && gfx_options()->scale == 2.4f);
    spit(ini, "window = windowed\nwidth = 1280\nheight = 720\nvsync = auto\nresolution_scale = 1.6\nanisotropic_filtering = 8\ncutscene_fps = 30\n");      /* LF file */
    assert(gfx_option_set("width", "1920") && gfx_option_set("height", "1080") && gfx_options()->width == 1920 && gfx_options()->height == 1080);
    s = slurp(ini);
    assert(!strcmp(s, "window = windowed\nwidth = 1920\nheight = 1080\nvsync = auto\nresolution_scale = 1.6\nanisotropic_filtering = 8\ncutscene_fps = 30\n"));
    free(s);
    /* opening from the pad: Start + Select together, not one of them and not the sticks */
    assert(pcmenu_gate(0, 0x30) == 0 && pcmenu_gate(0, 0) == 0 && pcmenu_gate(0, 1u << 10) == 0 && pcmenu_gate(0, 1u << 11) == 0 && !g_open);
    assert(pcmenu_gate(0, 0) == 0 && pcmenu_gate(0, 0xc00) == 1 && g_open);
    InterlockedExchange(&g_open, 0); Sleep(200);
    /* the menu's rows from that file; changes through the menu */
    g_type[1] = 2;                                         /* Viola on the game's Type C */
    menu_open("test", 0, 0);                              /* (its thread runs on with the stubs' idle input) */
    assert(g_cur[5] == 7 && !strcmp(val_name(5), "1440p"));
    { GfxOptions *go = (GfxOptions *)gfx_options(); go->handheld = 1; assert(!strcmp(val_name(5), "794p")); go->handheld = 0; }      /* 1.6 of handheld's 496 */
    assert(gfx_options()->aniso == 16 && gfx_options()->texture_lod_bias == -1.0f);      /* fixed: the file's anisotropic_filtering = 8 is not used */
    assert(!gfx_options()->model_lod_high && g_cur[6] == 0);
    change(6, 1, 0); assert(gfx_options()->model_lod_high && game_model_lod == 2 && !row_restart(6));
    assert(gfx_ini_get("model_lod", buf, sizeof buf) && !strcmp(buf, "highest"));
    change(6, -1, 0); assert(!gfx_options()->model_lod_high && game_model_lod == 1);
    assert(!gfx_options()->no_film_grain && g_cur[7] == 0);      /* not in the file: the game's own */
    change(7, 1, 0); assert(gfx_options()->no_film_grain && !row_restart(7));
    assert(gfx_ini_get("film_grain", buf, sizeof buf) && !strcmp(buf, "off"));
    change(7, -1, 0); assert(!gfx_options()->no_film_grain);
    {   int db = row_of("deband");      /* from Moon River #75: not in the file: on (off on Android) */
        assert(db >= 0 && !gfx_options()->no_deband && g_cur[db] == 0);
        change(db, 1, 0); assert(gfx_options()->no_deband && !row_restart(db));
        assert(gfx_ini_get("deband", buf, sizeof buf) && !strcmp(buf, "off"));
        change(db, -1, 0); assert(!gfx_options()->no_deband);
    }
    {
    /* ambient_occlusion (issue 348): off / on, applies live (gfx_option_set's copy into the running options) */
    int aor = row_of("ambient_occlusion");
    assert(aor >= 0 && row_count(aor) == 2 && gfx_options()->ambient_occlusion == 0 && !row_restart(aor));
    change(aor, 1, 0); assert(gfx_options()->ambient_occlusion == 1 && !row_restart(aor) && gfx_ini_get("ambient_occlusion", buf, sizeof buf) && !strcmp(buf, "on"));
    set_value(aor, 0); assert(gfx_options()->ambient_occlusion == 0);
    int aos = row_of("ambient_occlusion_strength"), aorr = row_of("ambient_occlusion_radius");      /* its strength and radius: live, the file's defaults 75 % and 1 m */
    assert(aos >= 0 && row_count(aos) == 4 && gfx_options()->ao_strength == 0.75f && !strcmp(k_rows[aos].val[g_cur[aos]], "75") && !row_restart(aos));
    assert(aorr >= 0 && row_count(aorr) == 4 && gfx_options()->ao_radius == 1.0f && !strcmp(k_rows[aorr].val[g_cur[aorr]], "1") && !row_restart(aorr));
    change(aos, 1, 0); assert(gfx_options()->ao_strength == 1.0f && gfx_ini_get("ambient_occlusion_strength", buf, sizeof buf) && !strcmp(buf, "100"));
    set_value(aorr, 1); assert(gfx_options()->ao_radius == 0.5f);
    set_value(aos, 2); set_value(aorr, 2); assert(gfx_options()->ao_strength == 0.75f && gfx_options()->ao_radius == 1.0f);
    assert(gfx_option_set("ambient_occlusion_strength", "nan") && gfx_options()->ao_strength == 0.0f && gfx_option_set("ambient_occlusion_radius", "nan") && gfx_options()->ao_radius == 0.1f);      /* a hand-typed nan stays in range */
        gfx_option_set("ambient_occlusion_strength", "75"); gfx_option_set("ambient_occlusion_radius", "1");
    }
    {   /* effects (issue 434): game | reduced, applies live through game_effects and WT_EFFECTS */
        int ef = row_of("effects");
        assert(ef >= 0 && row_count(ef) == 2 && k_rows[ef].apply == A_EFFECTS);
        for (const char *c = k_rows[ef].label; *c; ) { int cp = utf8(&c); assert(cp == ' ' || stbtt_FindGlyphIndex(&g_f_uib, cp)); }
        for (int k = 0; k < row_count(ef); k++)
            for (const char *c = k_rows[ef].name[k]; *c; ) { int cp = utf8(&c); assert(cp == ' ' || stbtt_FindGlyphIndex(&g_f_uib, cp)); }
        for (const char *c = k_rows[ef].help; *c; ) { int cp = utf8(&c); assert(cp == ' ' || stbtt_FindGlyphIndex(&g_f_ui, cp)); }
        assert(!gfx_options()->effects_reduced && g_cur[ef] == 0 && !row_restart(ef));
        change(ef, 1, 0); assert(gfx_options()->effects_reduced && game_effects == 2 && !row_restart(ef));
        assert(gfx_ini_get("effects", buf, sizeof buf) && !strcmp(buf, "reduced") && !strcmp(getenv("WT_EFFECTS"), "reduced"));
        change(ef, -1, 0); assert(!gfx_options()->effects_reduced && game_effects == 1 && !strcmp(getenv("WT_EFFECTS"), "game"));
        assert(gfx_option_set("effects", "bogus") && !gfx_options()->effects_reduced);
        pcmenu_key_set("effects", "reduced");
        int ef_pending = 1;
        assert(!strcmp(pcmenu_key_get("effects", &ef_pending), "reduced") && !ef_pending && gfx_options()->effects_reduced && game_effects == 2);
        pcmenu_key_set("effects", "game");
        assert(!strcmp(pcmenu_key_get("effects", &ef_pending), "game") && !ef_pending && !gfx_options()->effects_reduced && game_effects == 1);
    }
    {   /* hud_upscale (from Moon River #107): off / 2x / 4x, applies live */
        int hur = row_of("hud_upscale");
        assert(hur >= 0 && row_count(hur) == 3 && k_rows[hur].apply == A_LIVE);
        for (const char *c = k_rows[hur].label; *c; ) { int cp = utf8(&c); assert(cp == ' ' || stbtt_FindGlyphIndex(&g_f_uib, cp)); }
        for (int k = 0; k < row_count(hur); k++)
            for (const char *c = k_rows[hur].name[k]; *c; ) { int cp = utf8(&c); assert(cp == ' ' || stbtt_FindGlyphIndex(&g_f_uib, cp)); }
        for (const char *c = k_rows[hur].help; *c; ) { int cp = utf8(&c); assert(cp == ' ' || stbtt_FindGlyphIndex(&g_f_ui, cp)); }
        assert(gfx_options()->hud_upscale == 0 && !strcmp(k_rows[hur].val[g_cur[hur]], "off") && !row_restart(hur));
        change(hur, 1, 0); assert(gfx_options()->hud_upscale == 2 && !row_restart(hur) && gfx_ini_get("hud_upscale", buf, sizeof buf) && !strcmp(buf, "2x"));
        change(hur, 1, 0); assert(gfx_options()->hud_upscale == 4 && !row_restart(hur) && gfx_ini_get("hud_upscale", buf, sizeof buf) && !strcmp(buf, "4x"));
        assert(gfx_option_set("hud_upscale", "bogus") && gfx_options()->hud_upscale == 0);
        set_value(hur, 0); assert(gfx_options()->hud_upscale == 0 && gfx_ini_get("hud_upscale", buf, sizeof buf) && !strcmp(buf, "off"));
    }
    {   /* graphics_preset (from Moon River #133): four rows set together through their own rows, Custom when they match no preset, nothing locked */
        int gp = row_of("graphics_preset"), rsr = row_of("resolution_scale"), db = row_of("deband");
        assert(gp == 4 && row_count(gp) == GFX_PRESET_COUNT && k_rows[gp].apply == A_GFX_PRESET && row_on(gp) && !g_lock_why[gp]);
        for (const char *c = k_rows[gp].help; *c; ) { int cp = utf8(&c); assert(cp == ' ' || stbtt_FindGlyphIndex(&g_f_ui, cp)); }
        assert(g_cur[gp] == -1 && !strcmp(val_name(gp), "Custom") && !row_restart(gp));      /* the file's 1.6 with the HUD off */
        pcmenu_take_work();
        set_value(gp, 0);                                  /* Low */
        assert(g_cur[gp] == 0 && !strcmp(val_name(gp), "Low") && gfx_options()->scale == 0.5f && !gfx_options()->hud_upscale && gfx_options()->no_deband && !gfx_options()->model_lod_high && game_model_lod == 1 && !gfx_options()->ambient_occlusion);
        assert(gfx_options()->aniso == 16 && gfx_options()->texture_lod_bias == -1.0f && !strcmp(val_name(rsr), "450p"));
        assert(row_restart(gp) && row_restart(rsr) && !(g_work & 4) && gfx_ini_get("deband", buf, sizeof buf) && !strcmp(buf, "off"));
        change(db, -1, 0); assert(g_cur[gp] == -1 && !strcmp(val_name(gp), "Custom") && !gfx_options()->no_deband && !g_lock_why[db]);
        change(db, 1, 0); assert(g_cur[gp] == 0);          /* back to Low's values: Low again */
        set_value(gp, 2);                                  /* High */
        assert(g_cur[gp] == 2 && gfx_options()->scale == 1.2f && gfx_options()->hud_upscale == 2 && !gfx_options()->no_deband && gfx_options()->model_lod_high && game_model_lod == 2 && gfx_options()->ambient_occlusion == 1);      /* issue 348: AO on in High and Ultra */
        set_value(gp, 3);                                  /* Ultra: 1.6, the running scale, so nothing waits */
        assert(g_cur[gp] == 3 && gfx_options()->scale == 1.6f && gfx_options()->hud_upscale == 4 && gfx_options()->model_lod_high && !row_restart(gp));
        assert(gfx_ini_get("hud_upscale", buf, sizeof buf) && !strcmp(buf, "4x") && gfx_ini_get("model_lod", buf, sizeof buf) && !strcmp(buf, "highest"));
        pcmenu_key_set("graphics_preset", "medium");       /* the game's Options path: the same */
        assert(!strcmp(pcmenu_key_get("graphics_preset", NULL), "medium") && gfx_options()->scale == 1.0f && !gfx_options()->hud_upscale && !gfx_options()->no_deband && !gfx_options()->model_lod_high && game_model_lod == 1 && !gfx_options()->ambient_occlusion);
        set_value(rsr, find_val(rsr, "1.6")); assert(g_cur[gp] == -1 && !strcmp(pcmenu_key_get("graphics_preset", NULL), "Custom"));
        /* an older file's profile = low forces nothing now */
        assert(gfx_option_set("profile", "low") && gfx_options()->scale == 1.6f && gfx_options()->aniso == 16 && gfx_options()->texture_lod_bias == -1.0f && !gfx_options()->no_deband);
    }
    assert(!gfx_options()->upscaler && g_cur[8] == 0);      /* issue 118: not in the file: off */
    pcmenu_take_work(); change(8, 1, 0); assert(gfx_options()->upscaler == 1 && row_restart(8) && !(g_work & 4));      /* applies when the panel closes */
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "fsr3"));
    change(8, 1, 0); change(8, 1, 0); change(8, 1, 0); change(8, 1, 0); assert(gfx_options()->upscaler == 5 && !strcmp(val_name(8), "FSR 3 Ultra Performance"));
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "fsr3_ultra_performance"));
    for (int i = 0; i < 10; i++) change(8, 1, 0);      /* DLSS (6 .. 10), then FSR 4 (11 .. 15) */
    assert(gfx_options()->upscaler == 15 && !strcmp(val_name(8), "FSR 4 Ultra Performance"));
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "fsr4_ultra_performance"));
    for (int i = 0; i < 5; i++) change(8, 1, 0);       /* XeSS (16 .. 20) */
    assert(gfx_options()->upscaler == 20 && !strcmp(val_name(8), "XeSS Ultra Performance"));
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "xess_ultra_performance"));
    change(8, 1, 0);                                   /* FSR 1 (21 .. 25) */
    assert(gfx_options()->upscaler == 21 && !strcmp(val_name(8), "FSR 1"));
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "fsr1"));
    for (int i = 0; i < 4; i++) change(8, 1, 0);
    assert(gfx_options()->upscaler == 25 && !strcmp(val_name(8), "FSR 1 Ultra Performance"));
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "fsr1_ultra_performance"));
    change(8, 1, 0);                                   /* TAA / TAAU (26 .. 30): the last of the 31 values */
    assert(gfx_options()->upscaler == 26 && !strcmp(val_name(8), "TAA"));
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "taa"));
    for (int i = 0; i < 4; i++) change(8, 1, 0);
    assert(gfx_options()->upscaler == 30 && !strcmp(val_name(8), "TAA Ultra Performance"));
    assert(gfx_ini_get("upscaler", buf, sizeof buf) && !strcmp(buf, "taa_ultra_performance"));
    for (int k = 0; k < 30; k++) change(8, -1, 0);
    assert(!gfx_options()->upscaler);
    assert(gfx_options()->sharpness == 0.0f && g_cur[9] == 0);      /* issue 119: not in the file: off */
    change(9, 1, 0); change(9, 1, 0); assert(fabsf(gfx_options()->sharpness - 0.4f) < 1e-6f && !row_restart(9) && !strcmp(val_name(9), "40 %"));      /* applies while the game runs */
    assert(gfx_ini_get("sharpness", buf, sizeof buf) && !strcmp(buf, "40"));
    change(9, -1, 0); change(9, -1, 0); assert(gfx_options()->sharpness == 0.0f);
    assert(!gfx_options()->frame_gen && g_cur[10] == 0);      /* issue 119: not in the file: off */
    change(10, 1, 0); assert(gfx_options()->frame_gen == 1 && !row_restart(10) && !strcmp(val_name(10), "On"));      /* on: the generator's row decides which (fsr when not in the file); applies while the game runs */
    assert(gfx_ini_get("frame_generation", buf, sizeof buf) && !strcmp(buf, "on"));
    change(11, 1, 0); assert(gfx_options()->frame_gen == 2 && !strcmp(val_name(11), "DLSS"));
    change(11, 1, 0); assert(gfx_options()->frame_gen == 3 && !strcmp(val_name(11), "Motion Warp"));
    assert(gfx_ini_get("frame_generator", buf, sizeof buf) && !strcmp(buf, "warp"));
    change(10, -1, 0); assert(!gfx_options()->frame_gen && gfx_options()->frame_gen_kind == 3);      /* off keeps the choice */
    change(10, 1, 0); assert(gfx_options()->frame_gen == 3);
    change(10, -1, 0); change(11, -1, 0); change(11, -1, 0); assert(!gfx_options()->frame_gen);
    change(2, 1, 0); assert(gfx_options()->present == 4 && g_vsync_applied == 1 && (g_work & 2));      /* auto -> display */
    assert(!strcmp(val_name(3), "60 fps") && !row_restart(3));
    change(3, -1, 0); assert(!strcmp(val_name(3), "40 fps") && row_restart(3));
    assert(gfx_ini_get("frame_rate", buf, sizeof buf) && !strcmp(buf, "40"));
    change(3, -1, 0); assert(!strcmp(val_name(3), "30 fps") && row_restart(3));
    assert(gfx_ini_get("frame_rate", buf, sizeof buf) && !strcmp(buf, "30"));
    change(3, 1, 0); change(3, 1, 0); assert(!strcmp(val_name(3), "60 fps") && !row_restart(3));
    change(3, 1, 0); change(3, 1, 0); change(3, 1, 0); assert(!strcmp(val_name(3), "144 fps") && row_restart(3));
    assert(gfx_ini_get("frame_rate", buf, sizeof buf) && !strcmp(buf, "144"));
    change(3, 1, 0); assert(!strcmp(val_name(3), "165 fps"));
    change(3, 1, 0); assert(!strcmp(val_name(3), "240 fps"));
    for (int k = 0; k < 5; k++) change(3, -1, 0);
    assert(!strcmp(val_name(3), "60 fps") && !row_restart(3));
    pcmenu_take_work(); change(5, 1, 0); assert(row_restart(5) && !(g_work & 4));      /* 1.6 -> 2.0: applies when the panel closes */
    change(5, 1, 0); change(5, 1, 0); change(5, 1, 0); assert(g_cur[5] == 10);      /* 3.0, the last: right stops there */
    change(5, 1, 1); assert(g_cur[5] == 0); change(5, 1, 0); change(5, 1, 0); change(5, 1, 0); change(5, 1, 0); change(5, 1, 0);      /* A goes round */
    g_sel = 5; g_ver++;
    panel(dir, "pcmenu_1280x720", 1280, 720);
    panel(dir, "pcmenu_3840x2160", 3840, 2160);
    g_sel = 2; g_ver++;
    panel(dir, "pcmenu_1920x1080", 1920, 1080);
    /* Quit to desktop (issues 212, 277): the first press asks, a move away forgets it, the second press quits; left / right do nothing */
    /* issue 351: audio_output (next start) and volume (live, 0 .. 200 %) */
    assert(!gfx_options()->surround && gfx_options()->volume == 1.0f);
    assert(gfx_option_set("volume", "150") && gfx_options()->volume == 1.5f && gfx_option_set("volume", "999") && gfx_options()->volume == 2.0f);
    assert(gfx_option_set("volume", "100") && gfx_options()->volume == 1.0f);
    { int ao = row_of("audio_output"), vo = row_of("volume"); assert(ao >= 0 && row_count(ao) == 2 && k_rows[ao].apply == A_RESTART && vo >= 0 && row_count(vo) == 9 && k_rows[vo].apply == A_LIVE); }
    {   /* performance overlay row and language row */
        int po = row_of("frame_time_overlay");
        assert(po >= 0 && k_rows[po].apply == A_LIVE && g_cur[po] == 0);
        change(po, 1, 0); assert(gfx_options()->overlay == 1 && !row_restart(po));
        assert(gfx_ini_get("frame_time_overlay", buf, sizeof buf) && !strcmp(buf, "on"));
        change(po, -1, 0); assert(gfx_options()->overlay == 0);
        int lr = row_of("language");
        assert(lr >= 0 && row_count(lr) == 11 && k_rows[lr].apply == A_RESTART);
        for (int k = 0; k < row_count(lr); k++)
            for (const char *c = k_rows[lr].name[k]; *c; c++)
                assert(*c == ' ' || stbtt_FindGlyphIndex(&g_f_head, *c));
        assert(g_cur[lr] == 0 && !row_restart(lr));
        change(lr, 1, 0); change(lr, 1, 0);                        /* auto -> en-US -> fr */
        assert(!strcmp(k_rows[lr].val[g_cur[lr]], "fr") && row_restart(lr));
        assert(gfx_ini_get("language", buf, sizeof buf) && !strcmp(buf, "fr"));
        change(lr, -1, 0); change(lr, -1, 0);                      /* back to auto */
        assert(g_cur[lr] == 0 && !row_restart(lr));
    }
    int quit = row_of("quit");
    assert(quit >= 0 && row_on(quit) && !strcmp(val_name(quit), "Quit"));
    change(quit, 1, 0); change(quit, -1, 0); assert(!g_quits && !g_quit_ask && !row_restart(quit));
    assert(activate(quit, 1) && !g_quits && !strcmp(val_name(quit), "Press again to quit"));
    AcquireSRWLockExclusive(&g_lock); page_go(0); ReleaseSRWLockExclusive(&g_lock);
    assert(!g_quit_ask && activate(quit, 1) && !g_quits && activate(quit, 1) && g_quits == 1);
    g_sel = quit; g_ver++;
    panel(dir, "quit_1280x720", 1280, 720);
    { int n = 0; for (int i = 0; i < NROW; i++) n += g_row_y[i] >= 0; assert(n == PCM_VIS && g_row_y[quit] >= 0 && g_row_y[0] < 0 && g_bar_n > PCM_VIS); }      /* scrolled to the last row */
    AcquireSRWLockExclusive(&g_lock); page_go(0); g_ver++; ReleaseSRWLockExclusive(&g_lock);
    /* the Controls page. No layout yet: the game's type shows; a change makes a layout from it, and the button that had it moves */
    int row[16], preset = -1, chr = -1;
    for (int i = 0; i < NROW; i++) { if (k_rows[i].apply == A_BIND) row[k_rows[i].slot] = i; if (k_rows[i].apply == A_PRESET) preset = i; if (k_rows[i].apply == A_CHAR) chr = i; }
    int bp = row_of("button_prompts"), rb = row_of("controls");      /* the Controls page: the pad's rows and the way to the buttons, nothing else */
    assert(!row_on(row[RB_ZR]) && row_on(0) && !row_on(bp) && !row_on(rb));
    AcquireSRWLockExclusive(&g_lock); page_go(1); g_ver++; ReleaseSRWLockExclusive(&g_lock);
    { int n = 0; for (int i = 0; i < NROW; i++) n += row_on(i); assert(n == 6 && row_on(bp) && row_on(rb) && g_sel == bp); }
    panel(dir, "controls_tab_1280x720", 1280, 720);
    {   /* the dead zone row: its names and help in the fonts' subsets, applied at once, a hand-written value between two */
        int dz = row_of("deadzone");
        assert(dz >= 0 && row_on(dz) && row_count(dz) == 11 && k_rows[dz].apply == A_DEADZONE);
        for (int k = 0; k < row_count(dz); k++) for (const char *c = k_rows[dz].name[k]; *c; c++) assert(*c == ' ' || stbtt_FindGlyphIndex(&g_f_uib, *c));
        for (const char *c = k_rows[dz].help; *c; c++) assert(*c == ' ' || stbtt_FindGlyphIndex(&g_f_ui, *c));
        assert(g_cur[dz] == 2 && !row_restart(dz));
        change(dz, 1, 0); change(dz, 1, 0);                        /* 0.10 -> 0.15 -> 0.20 */
        assert(!strcmp(k_rows[dz].val[g_cur[dz]], "0.20") && !strcmp(g_deadzone, "0.20") && !row_restart(dz));
        snprintf(g_raw[dz], sizeof g_raw[dz], "0.12");
        assert(!strcmp(k_rows[dz].val[nearest(dz, -1, 0)], "0.10") && !strcmp(k_rows[dz].val[nearest(dz, 1, 0)], "0.15"));
        g_raw[dz][0] = 0;
    }
    AcquireSRWLockExclusive(&g_lock); assert(activate(rb, 1) && g_page == 2); g_ver++; ReleaseSRWLockExclusive(&g_lock);
    assert(row_on(row[RB_ZR]) && !row_on(0) && !row_on(bp) && g_sel == chr && g_cur[preset] == 0);
    panel(dir, "controls_1920x1080", 1920, 1080);
    panel(dir, "controls_1280x720", 1280, 720);
    assert(!strcmp(val_name(row[RB_ZR]), "RT") && !strcmp(val_name(row[0]), "A"));        /* an Xbox pad, by letter */
    set_value(row[RB_ZR], RB_R);                           /* issue 82: dodge on the bumper */
    assert(g_saved_on[0] && g_saved[0][RB_ZR] == RB_R && g_saved[0][RB_R] == RB_ZR && rb_valid(g_saved[0]));
    assert(g_cur[row[RB_R]] == RB_ZR && !strcmp(val_name(row[RB_R]), "RT") && !strcmp(g_raw[preset], "Custom") && g_cur[preset] < 0);
    change(chr, 1, 0); assert(g_ch == 1 && !g_saved_on[1] && g_cur[row[RB_L]] == RB_R);    /* Viola: her Type C, nothing saved */
    change(row[9], 1, 1); assert(g_saved_on[1] && rb_valid(g_saved[1]));                   /* left / right on a row go round and swap too */
    set_value(preset, 4); assert(g_saved_on[1] && g_saved[1][RB_ZR] == RB_R && g_cur[preset] == 4);      /* her Type D */
    set_value(preset, 0); assert(!g_saved_on[1] && g_cur[preset] == 0 && g_cur[row[RB_L]] == RB_R);      /* the game's setting again */
    change(chr, -1, 0); assert(g_ch == 0 && g_cur[row[RB_ZR]] == RB_R);
    /* a press on the row: what is down has to go up first, then the next button is taken and does nothing else */
    AcquireSRWLockExclusive(&g_lock); g_sel = row[RB_ZR]; activate(g_sel, 1); ReleaseSRWLockExclusive(&g_lock);
    assert(g_cap == row[RB_ZR] && !strcmp(val_name(g_cap), "Press a button\xE2\x80\xA6"));
    g_pad = 1u << 2; Sleep(100); assert(g_cap >= 0);       /* held from before */
    g_pad = 0; Sleep(100); g_pad = 1u << 3; Sleep(100); assert(g_cap < 0 && g_saved[0][RB_ZR] == 3 && rb_valid(g_saved[0]));
    g_pad = 0; Sleep(100);
    assert(g_sel == row[RB_ZR] && g_page == 2);
    /* issue 338: the keys' page. A key taken from another action changes places with it, and that action keeps its second key */
    {
        int kbr = row_of("kb_controls"), rst = row_of("kb_reset"), sens = row_of("mouse_sensitivity"), kick = row_of("kb_kick"), dodge = row_of("kb_dodge"), camr = row_of("kb_cam_r"), spin = row_of("mouse_spin");
        AcquireSRWLockExclusive(&g_lock); page_go(1); assert(row_on(kbr) && activate(kbr, 1) && g_page == 3 && g_sel == rst && !row_on(kbr)); g_ver++; ReleaseSRWLockExclusive(&g_lock);
        { int n = 0; for (int i = 0; i < NROW; i++) n += row_on(i); assert(n == 30); }
        panel(dir, "keys_1280x720", 1280, 720);
        change(sens, 1, 0); assert(fabsf(g_msens - 1.25f) < 0.01f);
        { int mc = row_of("mouse_camera"); assert(g_cur[mc] == 2); change(mc, -1, 0); assert(g_mcam == 2 && g_cur[mc] == 1); change(mc, 1, 0); assert(g_mcam == 1 && g_cur[mc] == 2); }      /* issue 404: off, right stick, on */
        assert(row_on(spin) && g_cur[spin] == 1); change(spin, -1, 0); assert(!strcmp(g_mouse_spin, "off") && g_cur[spin] == 0);      /* issue 194 */
        change(kick, 1, 0); change(kick, -1, 1); assert(g_tkb[0] == g_tkb_def[0]);      /* left / right step through nothing on a key row */
        AcquireSRWLockExclusive(&g_lock); g_sel = dodge; g_kb_col = 0; activate(dodge, 1); ReleaseSRWLockExclusive(&g_lock);
        assert(g_cap == dodge && g_cap_col == 0);
        g_any_vk = VK_RETURN; Sleep(100); assert(g_cap == dodge);      /* held from before (the Enter that opened it) */
        g_any_vk = 0; Sleep(100); g_any_vk = VK_RBUTTON; Sleep(100); g_any_vk = 0; Sleep(100);
        assert(g_cap < 0 && g_tkb[RB_ZR] == VK_RBUTTON && g_tkb[0] == TKB2(VK_LSHIFT, VK_RETURN) && g_sel == dodge);      /* Mouse 2 and LShift changed places; Enter still confirms */
        AcquireSRWLockExclusive(&g_lock);
        kb_assign(0, 0, VK_RETURN); assert(g_tkb[0] == TKB2(VK_RETURN, VK_LSHIFT));      /* a row's own other key: the two change places */
        kb_assign(0, 1, 0); assert(g_tkb[0] == VK_RETURN);                              /* Del */
        kb_assign(0, 1, 'K'); assert(g_tkb[0] == TKB2(VK_RETURN, 'K') && g_tkb[23] == 0);      /* a second key taken from a row with one key: that row is left without */
        g_sel = camr; g_kb_col = 1; g_ver++;
        ReleaseSRWLockExclusive(&g_lock);
        panel(dir, "keys_end_1280x720", 1280, 720);
        assert(g_scroll == 30 - PCM_VIS && g_row_y[camr] >= 0 && g_row_y[rst] < 0 && g_pill_x[camr][1] > g_pill_x[camr][0]);
        assert(activate(rst, 1) && g_tkb[0] != g_tkb_def[0] && !strcmp(val_name(rst), "Press again to reset"));
        assert(activate(rst, 1) && !memcmp(g_tkb, g_tkb_def, sizeof g_tkb) && g_mcam && fabsf(g_msens - 1.0f) < 0.01f && g_cur[kick] == g_tkb_def[0] && !strcmp(g_mouse_spin, "on") && g_cur[spin] == 1);
    }
    /* the first page again */
    AcquireSRWLockExclusive(&g_lock); page_go(0); g_ver++; ReleaseSRWLockExclusive(&g_lock);
    /* closing: every player reads an idle pad until that player has let go (player 2 = a keyboard holding Esc = Plus) */
    InterlockedExchange(&g_open, 0); Sleep(200);           /* the menu's thread ends: what it does at a close */
    assert(g_release == 0xff && !g_guest_frozen && (g_work & 4) && !row_restart(5));
    pcmenu_take_work();
    assert(pcmenu_gate(1, 1u << 10) == 1);                 /* player 2 still holds Plus: not given */
    assert(pcmenu_gate(0, 0) == 0);                        /* player 1 let go: its input is back at once */
    assert(pcmenu_gate(1, 1u << 10) == 1);                 /* player 1's release does not free player 2 */
    assert(pcmenu_gate(1, 0) == 0 && pcmenu_gate(1, 1u << 10) == 0);      /* let go, then a new press reaches the game */
    assert(pcmenu_gate(0, 1u << 0) == 0);
    /* performance overlay (kind 2, issue #339): renders opaque top-right pixels, updates on 1 Hz text / hint transition / resize, no ghosting */
    {
        int r[4], r2[4];
        unsigned g1 = 0, g2 = 0, g3 = 0, g4 = 0, g5 = 0;
        assert(pcmenu_kind() == 0 && !pcmenu_panel_size(1280, 720, r, &g1));
        assert(gfx_option_set("frame_time_overlay", "on") && gfx_options()->overlay == 1);
        assert(pcmenu_kind() == 0);                        /* still 0 until display.c reports the first second */
        pcmenu_perf(60, 16.67, 0);
        assert(pcmenu_kind() == 2);
        assert(pcmenu_panel_size(1280, 720, r, &g1) == 2);
        assert(r[0] > 0 && r[1] > 0 && r[2] > 0 && r[3] > 0 && r[0] + r[2] <= 1280 && r[1] + r[3] <= 720);
        uint8_t *px = malloc((size_t)r[2] * r[3] * 4);
        assert(px != NULL);
        pcmenu_panel_read(px, r[2], r[3]);
        /* every pixel must have opaque alpha (255) and interior background pixels must match C_BAND cleanly */
        int bright = 0;
        for (int i = 0; i < r[2] * r[3]; i++) {
            assert(px[i * 4 + 3] == 255);
            if (px[i * 4 + 0] > 180 && px[i * 4 + 1] > 180 && px[i * 4 + 2] > 180) bright++;
        }
        assert(bright > 20);                               /* text glyphs actually rendered */
        assert(px[((size_t)2 * r[2] + 1) * 4 + 0] == C_BAND.b && px[((size_t)2 * r[2] + 1) * 4 + 1] == C_BAND.g && px[((size_t)2 * r[2] + 1) * 4 + 2] == C_BAND.r);
        /* poison g_px and redraw with updated text: no uninitialized/previous-frame bleed */
        memset(g_px, 0xAA, (size_t)g_pw * g_ph * 4);
        pcmenu_perf(59, 16.95, 0);
        assert(pcmenu_panel_size(1280, 720, r2, &g2) == 2 && g2 != g1);
        uint8_t *px2 = malloc((size_t)r2[2] * r2[3] * 4);
        assert(px2 != NULL);
        pcmenu_panel_read(px2, r2[2], r2[3]);
        assert(px2[((size_t)2 * r2[2] + 1) * 4 + 0] == C_BAND.b && px2[((size_t)2 * r2[2] + 1) * 4 + 1] == C_BAND.g && px2[((size_t)2 * r2[2] + 1) * 4 + 2] == C_BAND.r && px2[((size_t)2 * r2[2] + 1) * 4 + 3] == 255);
        { char ppath[300]; snprintf(ppath, sizeof ppath, "%s/pcmenu_perf_1280x720.bmp", dir); save_bmp(ppath, px2, r2[2], r2[3]); }
        /* pause hint preempts perf overlay while active, then perf returns cleanly when hint expires (both are kind 2) */
        g_hint_until = GetTickCount64() + 5000;
        assert(pcmenu_panel_size(1280, 720, r2, &g3) == 2 && g3 != g2 && r2[1] > r[1]);
        g_hint_until = 0;
        assert(pcmenu_panel_size(1280, 720, r2, &g4) == 2 && g4 != g3 && r2[1] == r[1]);
        /* resize repositions to top-right of new window size and bumps gen */
        assert(pcmenu_panel_size(1920, 1080, r2, &g5) == 2 && g5 != g4 && r2[0] > r[0] && r2[0] + r2[2] <= 1920);
        free(px); free(px2);
        pcmenu_perf(59, 16.67, 60); assert(!strcmp(g_perf, "119(59) fps  16.7 ms"));      /* frame generation: on screen (the game's own) */
        assert(gfx_option_set("frame_time_overlay", "off") && gfx_options()->overlay == 0);
        assert(pcmenu_kind() == 0 && !pcmenu_panel_size(1920, 1080, r2, &g5));
    }
    /* the game's Options rows (options_row.c): by key, through the same change path */
    int pending;
    pcmenu_key_set("aspect", "keep"); assert(gfx_options()->aspect_stretch == 0 && !strcmp(pcmenu_key_get("aspect", NULL), "keep"));
    pcmenu_key_set("resolution_scale", "1.6"); assert(!strcmp(pcmenu_key_get("resolution_scale", &pending), "1.6") && !pending && (g_work & 4));      /* at once */
    pcmenu_key_set("resolution_scale", "2.4"); assert(!strcmp(pcmenu_key_get("resolution_scale", &pending), "2.4") && !pending && gfx_options()->scale == 2.4f);
    pcmenu_key_set("resolution_scale", "7"); assert(!strcmp(pcmenu_key_get("resolution_scale", NULL), "2.4"));      /* none of the row's */
    s = slurp(ini); assert(strstr(s, "resolution_scale = 2.4\n") && strstr(s, "anisotropic_filtering = 8\n")); free(s);      /* an old key's line stays as it was */
    assert(!strcmp(pcmenu_key_get("no_such_key", NULL), ""));
    pcmenu_key_set("swap_confirm", "on"); assert(!strcmp(g_menu_swap, "on") && !strcmp(pcmenu_key_get("swap_confirm", NULL), "on"));      /* a key of controllers.ini */
    pcmenu_key_set("swap_confirm", "off"); assert(!strcmp(g_menu_swap, "off"));
    pcmenu_key_set("layout", "labels"); assert(!strcmp(g_layout, "labels") && !strcmp(pcmenu_key_get("layout", NULL), "labels"));
    pcmenu_key_set("mouse_spin", "off"); assert(!strcmp(g_mouse_spin, "off") && !strcmp(pcmenu_key_get("mouse_spin", NULL), "off"));
    pcmenu_key_set("mouse_spin", "on"); assert(!strcmp(g_mouse_spin, "on"));
    /* a new version over a player's file: its comments and keys, the player's values and keys, the old file kept */
    char old[320], bak[330];
    snprintf(old, sizeof old, "%s/graphics_old.ini", dir); snprintf(bak, sizeof bak, "%s.bak", old);
    const char *player = "; my note\r\n;   The small \"PC SETTINGS  F1 L3 + R3\" note\r\nvsync = off\r\nVSYNC = on\r\nmystery = 7\r\nwindow=borderless\r\nanisotropic_filtering = 8";
    remove(old);
    assert(gfx_ini_refresh(old) == 0);                     /* no file: nothing to do */
    spit(old, player);
    assert(gfx_ini_refresh(old) == 1);
    s = slurp(old);
    assert(strstr(s, "Start + Select") && !strstr(s, "L3 + R3") && !strstr(s, "my note"));
    assert(strstr(s, "\r\nvsync = on\r\n") && strstr(s, "\r\nwindow = borderless\r\n") && strstr(s, "\r\nanisotropic_filtering = 8\r\n"));      /* the last line with a key won */
    assert(strstr(s, "\r\nhdr = auto\r\n") && strstr(s, "\r\n\r\nmystery = 7\r\n") && !strcmp(slurp(bak), player));
    assert(gfx_ini_refresh(old) == 0 && !strcmp(slurp(old), s));      /* once */
    spit(old, "; my note\r\n"); { FILE *f = fopen(old, "ab"); fputs(s, f); fclose(f); }
    assert(gfx_ini_refresh(old) == 0 && strstr(slurp(old), "my note"));      /* the player's comment stays while the defaults stand */
    s = slurp("config/graphics.ini");                      /* the shipped file: LF, and nothing to do at a new install's first start */
    assert(!strstr(s, "\r\n"));
    spit(old, s);
    assert(gfx_ini_refresh(old) == 0);
    {   /* Moon River #133: an older file's profile line goes, and profile = low comes forward as the Low preset's values */
        spit(old, "profile = low\nresolution_scale = 1.6\nhud_upscale = 4x\nvsync = off\nmystery = 7\n");
        assert(gfx_ini_refresh(old) == 1);
        char *m = slurp(old);
        assert(!strstr(m, "profile") && strstr(m, "\nresolution_scale = 0.5\n") && strstr(m, "\nhud_upscale = off\n") && strstr(m, "\ndeband = off\n") && strstr(m, "\nmodel_lod = game\n"));
        assert(strstr(m, "\nvsync = off\n") && strstr(m, "\nmystery = 7\n") && gfx_ini_refresh(old) == 0);      /* other keys kept; once */
        free(m);
        spit(old, "profile = custom\nresolution_scale = 1.6\n");
        assert(gfx_ini_refresh(old) == 1 && !strstr(m = slurp(old), "profile") && strstr(m, "\nresolution_scale = 1.6\n")); free(m);
    }
    { char *d = strstr(s, "\nvsync = auto\n") + 1; memmove(d, d + 13, strlen(d + 13) + 1); }      /* a key gone: LF stays */
    spit(old, s);
    assert(gfx_ini_refresh(old) == 1 && !strstr(slurp(old), "\r\n") && strstr(slurp(old), "\nvsync = auto\n"));
    printf("pcmenu self-test: all checks passed\n");
    return 0;
}
