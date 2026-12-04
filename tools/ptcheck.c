/* [witchtime] Offline check of the path tracing material patch (runtime/nvn_vk_game_rt_patch.h) on the game's fragment
 * stages: translated with runtime/mx_translate.c as nvn_vk_draw.c does (target 1, fragment bindings at 40), patched, and
 * compiled by glslang. Prints the coverage per material family (mode D / mode B / not patched) and the compile failures of
 * the patched text, for each option set the runtime can translate with: seq_all 0 (desktop) and 1 (Turnip), screen_scale
 * 0 and 1 (resolution scale off / on). The patch matches fixed text forms of the translator, so a translator change that
 * alters them shows here as a coverage drop.
 *
 * Input: a folder of the user's own shaders, never the repo: either .pso files (the game's shader containers: control
 * section at +0x0c (length +0x08), data section at +0x14 (length +0x10); only PS_FP_* names, the materials) or the .mxd
 * stages of a run (WT_SHADERDUMP_ALL=<dir>; no names, so every fragment stage counts, family "mxd").
 *
 *   clang -O1 -I runtime tools/ptcheck.c runtime/mx_translate.c -lglslang -lglslang-default-resource-limits -lm -o build/ptcheck
 *   build/ptcheck <dir> [--seq 0|1] [--scale 0|1] [--sig] [-o <dir for the patched GLSL>] [-g <dir for the translated GLSL>]
 *   build/ptcheck --selftest
 *
 * --sig prints one line per stage, "name N" or "name D K=<p: x pi, c: / c5[7], 1: none> line:channel:light:albedo ..." or
 * "name B sv=<sun mask divided out> sky=<IBL cube read> ...", with the lines of the translated text (1-based), read back
 * from the patched text so it checks what the runtime would compile. --selftest runs the patch on hand-written stages in
 * the translator's text form (no game text) and asserts the wrapped lines. */
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#include "mx_translate.h"
#include "nvn_vk_game_rt_patch.h"

#define TEX_BASE 40u          /* fragment stage: 40 * stage (nvn_vk_draw.c) */

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static int compile_fs(const char *src, char *log, size_t n) {
    glslang_input_t in;
    memset(&in, 0, sizeof in);
    in.language = GLSLANG_SOURCE_GLSL; in.stage = GLSLANG_STAGE_FRAGMENT;
    in.client = GLSLANG_CLIENT_VULKAN; in.client_version = GLSLANG_TARGET_VULKAN_1_3;
    in.target_language = GLSLANG_TARGET_SPV; in.target_language_version = GLSLANG_TARGET_SPV_1_6;
    in.code = src; in.default_version = 460; in.default_profile = GLSLANG_NO_PROFILE;
    in.messages = GLSLANG_MSG_DEFAULT_BIT | GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT;
    in.resource = glslang_default_resource();
    glslang_shader_t *sh = glslang_shader_create(&in);
    int ok = glslang_shader_preprocess(sh, &in) && glslang_shader_parse(sh, &in);
    if (!ok) snprintf(log, n, "%s", glslang_shader_get_info_log(sh));
    else {
        glslang_program_t *pr = glslang_program_create();
        glslang_program_add_shader(pr, sh);
        ok = glslang_program_link(pr, in.messages);
        if (!ok) snprintf(log, n, "%s", glslang_program_get_info_log(pr));
        glslang_program_delete(pr);
    }
    glslang_shader_delete(sh);
    return ok;
}

/* the signature, read back from the patched text: the wrapped lines with the header's lines taken out, and the header's choices */
static void sig_of(const char *g, int mode, char *out, size_t n) {
    char hdr[80]; snprintf(hdr, sizeof hdr, "layout(set = 1, binding = %u) uniform sampler2D rt_pt;", TEX_BASE + 31);
    int h0 = -1, m = -1, k = 0, line[3] = {0}, x[3] = {0}, p[3] = {0}, kpi = 0, kc5 = 0, sv = 0, sky = 1;
    for (const char *l = g; *l; k++) {
        const char *e = strchr(l, '\n'); size_t len = e ? (size_t)(e - l) : strlen(l);
        char t[2048]; snprintf(t, sizeof t, "%.*s", (int)(len < sizeof t - 1 ? len : sizeof t - 1), l);
        if (h0 < 0 && !strcmp(t, hdr)) h0 = k;
        if (m < 0 && !strcmp(t, "void main() {")) m = k;
        if (strstr(t, "float rt_eD(")) { kpi = !!strstr(t, "3.14159265"); kc5 = !!strstr(t, "max(F(c5[7u])"); }
        if (strstr(t, "float rt_sv()")) sv = !!strstr(t, "c6[9u]");
        if (strstr(t, "float sky = 0.0;")) sky = 0;
        const char *w = m >= 0 && k > m ? strstr(t, mode == 1 ? "(rt_eD(" : "(rt_eB(") : NULL;
        if (w) {
            int c = w[7] ? w[7] - '0' : -1, xr = -1, f[2] = {-1, -1}, nf = 0;      /* (a line cut right after "(rt_eD(": nothing past the end) */
            if (c >= 0) sscanf(w + 8, "u, F(r%d)", &xr);
            for (const char *q = t; (q = strstr(q, "F(r")); q += 3) if (nf < 2) f[nf++] = atoi(q + 3);
            if (c >= 0 && c < 3) { line[c] = k - (m - h0) + 1; x[c] = xr; p[c] = f[0] == xr ? f[1] : f[0]; }
        }
        l = e ? e + 1 : l + len;
    }
    int o = mode == 1 ? snprintf(out, n, "D K=%s", kpi && kc5 ? "pc" : kpi ? "p" : kc5 ? "c" : "1") : snprintf(out, n, "B sv=%d sky=%d", sv, sky);
    for (int c = 0; c < 3; c++) o += snprintf(out + o, n - (size_t)o, " %d:%d:r%d:r%d", line[c], c, x[c], p[c]);
}

/* "PS_FP_<letters><digits>" of a material's file name */
static void family(const char *name, char *f, size_t n) {
    if (strncmp(name, "PS_FP_", 6)) { snprintf(f, n, "mxd"); return; }
    const char *p = name + 6, *q = p;
    while ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z')) q++;
    while (*q >= '0' && *q <= '9') q++;
    snprintf(f, n, "%.*s", (int)(q - p), p);
}

#define MAXF 256
static struct { char name[32]; int n, d, b, fail; } g_fam[MAXF];
static int g_nfam;

static int fam_ix(const char *f) {
    for (int i = 0; i < g_nfam; i++) if (!strcmp(g_fam[i].name, f)) return i;
    if (g_nfam == MAXF) return MAXF - 1;
    memset(&g_fam[g_nfam], 0, sizeof g_fam[0]); snprintf(g_fam[g_nfam].name, sizeof g_fam[0].name, "%s", f);
    return g_nfam++;
}

/* a fragment stage of a .pso / .mxd file, translated; NULL when it is not one */
static char *translate(const char *dir, const char *fname, int seq, int scale, int *why) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, fname);
    FILE *f = fopen(path, "rb");
    *why = 1;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = sz > 0x40 ? malloc((size_t)sz) : NULL;
    if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(b); return NULL; }
    fclose(f);
    const uint8_t *ctl, *data; uint32_t ctl_len, data_len;
    if (strstr(fname, ".mxd")) {
        ctl_len = rd32(b + 12); data_len = rd32(b + 16); ctl = b + 20; data = ctl + ctl_len;
        if (20ull + ctl_len + data_len > (uint64_t)sz || rd32(ctl + 0x18)) { free(b); return NULL; }   /* assembly text */
    } else {
        ctl_len = rd32(b + 8); data_len = rd32(b + 16);
        uint32_t ctl_off = rd32(b + 12), data_off = rd32(b + 20);
        if ((uint64_t)ctl_off + ctl_len > (uint64_t)sz || (uint64_t)data_off + data_len > (uint64_t)sz) { free(b); return NULL; }
        ctl = b + ctl_off; data = b + data_off;
    }
    if (ctl_len < 0x718 || data_len < 0x80 || rd32(ctl + 0x714) == 5 || rd32(data) != 0x12345678u || ((rd32(data + 0x30) >> 10) & 15) != 5) { free(b); return NULL; }   /* not a fragment stage */
    MxIn in; MxOut out;
    memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
    uint32_t len = rd32(ctl + 0x6f8), csize = rd32(ctl + 0x6fc), coff = rd32(ctl + 0x700);
    if (0x30ull + len > data_len) { free(b); return NULL; }
    in.stage = MX_FRAGMENT; in.code = data + 0x30; in.code_len = (int)len;
    if (csize && coff && coff + csize <= data_len) { in.cdata = data + coff; in.cdata_size = csize; }
    in.target = 1; in.binding_base = TEX_BASE; in.ssbo_base = TEX_BASE + 20; in.tex_base = TEX_BASE; in.image_base = TEX_BASE + 32; in.wmask_binding = TEX_BASE + 38;
    in.seq_all = seq; in.screen_scale = scale;
    *why = 2;
    char *g = mx_translate(&in, &out) ? out.glsl : NULL;
    free(b);
    return g;
}

static void write_to(const char *dir, const char *name, const char *text) {
    char p[1024]; snprintf(p, sizeof p, "%s/%s.glsl", dir, name);
    FILE *g = fopen(p, "w");
    if (g) { fputs(text, g); fclose(g); }
}

static int pso_pick(const struct dirent *e) { return (strstr(e->d_name, ".pso") && !strncmp(e->d_name, "PS_FP_", 6)) || strstr(e->d_name, ".mxd"); }

static int run(const char *dir, int seq, int scale, int sig, const char *odir, const char *gdir) {
    struct dirent **ls; int nls = scandir(dir, &ls, pso_pick, alphasort), tot = 0, td = 0, tb = 0, tf = 0, terr = 0;
    if (nls < 0) { perror(dir); return 2; }
    g_nfam = 0;
    for (int i = 0; i < nls; i++) {
        const char *name = ls[i]->d_name; int why;
        char *g = translate(dir, name, seq, scale, &why);
        if (!g) { terr += why == 2; free(ls[i]); continue; }
        char fam[32]; family(name, fam, sizeof fam);
        int fi = fam_ix(fam), mode = 0;
        tot++; g_fam[fi].n++;
        if (gdir) write_to(gdir, name, g);
        if (game_rt_material_patch(&g, TEX_BASE, &mode)) {
            char log[4096], s[256];
            if (mode == 1) { g_fam[fi].d++; td++; } else { g_fam[fi].b++; tb++; }
            if (!compile_fs(g, log, sizeof log)) {
                g_fam[fi].fail++; tf++;
                char *e = strstr(log, "ERROR: "), *nl;
                if (e && (nl = strchr(e, '\n'))) *nl = 0;
                printf("FAIL %s: %s\n", name, e ? e : log);
            }
            if (sig) { sig_of(g, mode, s, sizeof s); printf("%s %s\n", name, s); }
            if (odir) write_to(odir, name, g);
        } else if (sig) printf("%s N\n", name);
        free(g); free(ls[i]);
    }
    free(ls);
    printf("seq_all %d screen_scale %d: %d fragment stages (%d did not translate), mode D %d, mode B %d, patched %d, not patched %d, glslang failures %d\n",
           seq, scale, tot, terr, td, tb, td + tb, tot - td - tb, tf);
    for (int i = 0; i < g_nfam; i++) for (int j = i + 1; j < g_nfam; j++) if (g_fam[j].n > g_fam[i].n) { __typeof__(g_fam[0]) t = g_fam[i]; g_fam[i] = g_fam[j]; g_fam[j] = t; }
    if (!sig) for (int i = 0; i < g_nfam; i++)
        printf("  %-14s n=%-4d D=%-4d B=%-4d none=%-4d%s\n", g_fam[i].name, g_fam[i].n, g_fam[i].d, g_fam[i].b, g_fam[i].n - g_fam[i].d - g_fam[i].b, g_fam[i].fail ? "  COMPILE FAILURES" : "");
    return tf != 0;
}

/* ---- selftest: hand-written stages in the translator's text form (no game text) ---- */
#define ST_HEAD \
    "#version 460\n#define F(x) uintBitsToFloat(x)\n#define U(x) floatBitsToUint(x)\n" \
    "layout(set = 1, binding = 40) uniform sampler2D mx_t0_sampler2D;\n" \
    "layout(set = 1, binding = 41) uniform sampler2D mx_t1_sampler2D;\n" \
    "layout(set = 1, binding = 45) uniform samplerCube mx_t5_samplerCube;\n" \
    "layout(set = 1, binding = 51) uniform sampler2D mx_t11_sampler2D;\n" \
    "layout(std430, set = 0, binding = 45) readonly buffer CB5 { uint c5[]; };\n" \
    "layout(std430, set = 0, binding = 46) readonly buffer CB6 { uint c6[]; };\n" \
    "layout(location = 0) in vec4 in_attr0;\nlayout(location = 1) in vec4 in_attr1;\nlayout(location = 0) out vec4 frag0;\n" \
    "void main() {\n uint r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10;\n"
/* mode D: the IBL cube along a normal, a shadow floor shared by the three channels (skipped), the albedo multiply, then
 * c5[7] and 1/pi after it (so K = pi / c5[7]) */
static const char k_st_d[] = ST_HEAD
    " r0 = U(in_attr1[0]);\n r1 = U(in_attr1[1]);\n r2 = U(in_attr1[2]);\n"                                  /* 15-17 */
    " { vec4 tv = textureLod(mx_t5_samplerCube, vec3(F(r0), F(r1), F(r2)), F(0x40000000u)); r3 = U(tv[0]); r4 = U(tv[1]); r5 = U(tv[2]); }\n"
    " { vec4 tv = texture(mx_t0_sampler2D, vec2(F(r0), F(r1))); r6 = U(tv[0]); r7 = U(tv[1]); r8 = U(tv[2]); }\n"
    " r9 = c5[30u];\n"
    " { float f = (F(r3)) * (F(r9)); r3 = U(f); }\n"                                                          /* 21-23: shared scalar */
    " { float f = (F(r4)) * (F(r9)); r4 = U(f); }\n"
    " { float f = (F(r5)) * (F(r9)); r5 = U(f); }\n"
    " { float f = (F(r6)) * (F(r3)); r3 = U(f); }\n"                                                          /* 24-26: albedo */
    " { float f = (F(r4)) * (F(r7)); r4 = U(f); }\n"
    " { float f = (F(r8)) * (F(r5)); r5 = U(f); }\n"
    " { float f = (F(r3)) * (F(c5[7u])); r3 = U(f); }\n"
    " { float f = (F(r4)) * (F(c5[7u])); r4 = U(f); }\n"
    " { float f = (F(r5)) * (F(c5[7u])); r5 = U(f); }\n"
    " { float f = (F(r3)) * (F(0x3ea2f983u)); r3 = U(f); }\n"
    " { float f = (F(r4)) * (F(0x3ea2f983u)); r4 = U(f); }\n"
    " { float f = (F(r5)) * (F(0x3ea2f983u)); r5 = U(f); }\n"
    " frag0 = vec4(F(r3), F(r4), F(r5), 1.0);\n}\n";
/* mode B: a unit 1 sample on UV1 (in_attr0.zw) times the albedo, then the sun mask clamp(t11.x + c5[31]) before the grade */
static const char k_st_b[] = ST_HEAD
    " r0 = U(in_attr0[2]);\n r1 = U(in_attr0[3]);\n"                                                          /* 15-16 */
    " { vec4 tv = texture(mx_t1_sampler2D, vec2(F(r0), F(r1))); r2 = U(tv[0]); r3 = U(tv[1]); r4 = U(tv[2]); }\n"
    " { vec4 tv = texture(mx_t0_sampler2D, in_attr0.xy); r5 = U(tv[0]); r6 = U(tv[1]); r7 = U(tv[2]); }\n"
    " { float f = (F(r2)) * (F(r5)); r2 = U(f); }\n"                                                          /* 19-21: albedo */
    " { float f = (F(r6)) * (F(r3)); r3 = U(f); }\n"
    " { float f = (F(r4)) * (F(r7)); r4 = U(f); }\n"
    " { vec4 tv = texture(mx_t11_sampler2D, gl_FragCoord.xy); r8 = U(tv[0]); }\n"
    " { float f = (F(r8)) + (F(c5[31u])); f = clamp(f, 0.0, 1.0); r8 = U(f); }\n"
    " { float f = (F(r2)) * (F(r8)); r2 = U(f); }\n"
    " { float f = (F(r3)) * (F(r8)); r3 = U(f); }\n"
    " { float f = (F(r4)) * (F(r8)); r4 = U(f); }\n"
    " { float f = (F(r2)) * (F(0x3e990afeu)); r9 = U(f); }\n"
    " frag0 = vec4(F(r2), F(r3), F(r4), F(r9));\n}\n";

static int selftest(void) {
    static const struct { const char *src, *sig; int mode; } t[] = {
        {k_st_d, "D K=pc 24:0:r3:r6 25:1:r4:r7 26:2:r5:r8", 1},
        {k_st_b, "B sv=1 sky=1 19:0:r2:r5 20:1:r3:r6 21:2:r4:r7", 2},
    };
    int bad = 0;
    for (int i = 0; i < 2; i++) {
        char *g = strdup(t[i].src), log[4096], s[256]; int mode = 0;
        if (!compile_fs(g, log, sizeof log)) { printf("selftest %d: the unpatched stage does not compile: %s\n", i, log); bad++; }
        if (!game_rt_material_patch(&g, TEX_BASE, &mode) || mode != t[i].mode) { printf("selftest %d: not patched (mode %d)\n", i, mode); bad++; free(g); continue; }
        sig_of(g, mode, s, sizeof s);
        if (strcmp(s, t[i].sig)) { printf("selftest %d: %s, want %s\n", i, s, t[i].sig); bad++; }
        if (!compile_fs(g, log, sizeof log)) { printf("selftest %d: the patched stage does not compile: %s\n", i, log); bad++; }
        free(g);
    }
    {   /* refused and untouched: unit 31 already the game's, and a stage with no light source sample */
        char *g = malloc(sizeof k_st_d + 64), *h = strdup("#version 460\nvoid main() {\n}\n"); int mode = 0;
        snprintf(g, sizeof k_st_d + 64, "%s// mx_t31_sampler2D\n", k_st_d);
        char *g0 = g, *h0 = h;
        if (game_rt_material_patch(&g, TEX_BASE, &mode) || g != g0) { printf("selftest: unit 31 in use, patched anyway\n"); bad++; }
        if (game_rt_material_patch(&h, TEX_BASE, &mode) || h != h0) { printf("selftest: no light source, patched anyway\n"); bad++; }
        free(g); free(h);
    }
    printf(bad ? "selftest FAILED (%d)\n" : "selftest ok\n", bad);
    return bad != 0;
}

int main(int argc, char **argv) {
    const char *dir = NULL, *odir = NULL, *gdir = NULL;
    int seq = -1, scale = -1, sig = 0, st = 0, rc = 0;
    for (int a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--selftest")) st = 1;
        else if (!strcmp(argv[a], "--sig")) sig = 1;
        else if (!strcmp(argv[a], "--seq") && a + 1 < argc) seq = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--scale") && a + 1 < argc) scale = atoi(argv[++a]);
        else if (!strcmp(argv[a], "-o") && a + 1 < argc) odir = argv[++a];
        else if (!strcmp(argv[a], "-g") && a + 1 < argc) gdir = argv[++a];
        else dir = argv[a];
    }
    if (!st && !dir) { fprintf(stderr, "usage: ptcheck <dir of .pso / .mxd> [--seq 0|1] [--scale 0|1] [--sig] [-o dir] [-g dir] | --selftest\n"); return 2; }
    glslang_initialize_process();
    if (st) rc = selftest();
    else for (int q = 0; q < 2; q++) for (int f = 0; f < 2; f++)
        if ((seq < 0 || seq == q) && (scale < 0 || scale == f)) rc |= run(dir, q, f, sig, odir, gdir);
    glslang_finalize_process();
    return rc;
}
