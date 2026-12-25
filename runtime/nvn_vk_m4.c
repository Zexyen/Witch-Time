/* Track V, session 4 (M4, design section 5): stages, pipelines and the worker threads that make them AHEAD of the draw.
 * Included by nvn_vk_draw.c (not a build unit of its own); replaces that file's "stages" and "pipelines" sections and its
 * start-up workers of session 3.
 *
 *   - nvnProgramSetShaders (guest thread) -> nvn_vk_program_set: a copy of the program's machine code goes to the worker
 *     queue at once. A worker translates each stage (mx_translate -> glslang -> module, or the record on disk), then makes
 *     pipelines for the pair: the keys of ..\cache\vk\pipes.bin were all made at start; for a pair with no recorded key the
 *     keys are PREDICTED = the pair x the pass signatures most used so far (at most 3), triangles.
 *   - a draw looks up; when its stage or pipeline is being made by a worker it WAITS for it, when nobody makes it it makes
 *     it itself. Either way the render thread stands still at that draw: the present is late, no draw is dropped or
 *     reordered. Every such hold is counted (g_hold_*; "holds so far" in the nvn_vk_perf line).
 *   - with VK_EXT_extended_dynamic_state3 blend enable / equation / write mask, polygon mode, alpha to coverage, depth
 *     clamp and the sample mask are dynamic state, so the key is (stages, topology class, pass formats, samples, logic op,
 *     sample shading): few keys per pair, which is what makes the prediction possible.
 * One lock (g_sh_lock) guards the stage table, the pipeline table, the signature / pair tables and the job queue. */
typedef struct { uint8_t unit, dim, shadow; uint16_t binding; } VSmp;
typedef struct VStage {
    uint64_t h, hb;                                /* h: this variant (code, constants, canonical key, forced outputs); hb: code and constants only */
    int stage, code_len, ok; volatile LONG state, cp_state;      /* state: 1 being made, 2 made (ok says how it went); cp_state: compute pipeline 0 none, 1 being made, 2 made */
    uint32_t key[4], fo, in_attr, out_attr, id, cbufs, ssbos, ssbo_w, images, dep, tex_units; int uses_alpha, nsmp, cp_recorded, from_rec, fragonly, temp;      /* fragonly (session 9): handed over by a program without a vertex stage */
    VkPipeline cp; VkPipelineLayout cl; VkDescriptorSetLayout cdl[2];      /* compute stage: its pipeline */
    uint32_t local[3];
    VSmp smp[64];
    VkShaderModule mod; struct VStage *next, *next_h;
    VkPipeline lib[2], lib2[2]; volatile LONG lib_state[2], lib2_state[2];      /* session 9 (WT_VK_GPL=2): the stage's pipeline library (index = depthClampEnable when !has_eds3, 0 otherwise); lib2: vertex stage with empty fragment shader state */
    uint32_t vlay;                                 /* finding 116, a GPU without dynamic vertex input: the vertex layout this vertex stage was last drawn with (predictions take it) */
    uint16_t img_fmt[8]; uint8_t img_type[8];      /* [witchtime] storage image k: the shader's typed format (GL internal format, 0 = the texture's own) and its type (MxOut) */
    volatile LONG warm;                            /* [witchtime] a pipeline was made with this stage: the driver has compiled it (warm_main) */
    int early;                                     /* fragment: MxOut.early_tests (2: a draw whose alpha test or alpha-to-coverage can discard takes the MX_FO_NO_EARLY variant) */
    uint64_t tbind_hash; int tbind_ok;             /* cached Set-1 binding-number hash for g_tset lookup */
} VStage;
#define MX_VK_VERSION 24u                        /* part of every hash: change it when mx_translate's Vulkan text or these records change */
typedef struct { uint32_t magic; int32_t stage, code_len; uint32_t key[4], fo; uint64_t spv, hb; uint32_t cbufs, ssbos, ssbo_w, images, dep, tex_units, in_attr, out_attr; int32_t uses_alpha, nsmp; VSmp smp[64]; uint16_t img_fmt[8]; uint8_t img_type[8]; int32_t early; } StageRec;
typedef struct { uint32_t magic, key[4], fo, dep, tex; uint64_t vh; } VarRec;      /* ..\cache\vk\stage\<stage>_<hb>.var: the variants of one code */
#define STAGEREC_MAGIC (0x52545356u + MX_VK_VERSION)
typedef struct { int stage, code_len, serial, rs, nograin; uint32_t hdr; const uint8_t *code, *cdata; uint32_t cdata_size, local[3], smem, lmem, tess[4]; } SSrc;      /* tess: the evaluation stage's mode (Stage.tess); rs: a fragment stage translated for a scale other than 1.0, kept here because a worker may build it after the scale changed */
static CRITICAL_SECTION g_sh_lock;
static CONDITION_VARIABLE g_sh_cv, g_jq_cv;        /* g_sh_cv: something was finished; g_jq_cv: a job was queued */
/* ---- Session 12: the freeze watchdog's wait registry (nvn_vk_wd.c writes the report). Every wait of ours that has no
 * time-out, and the long ones, are entered here with the function and line that waits; the report names them. */
typedef struct { volatile LONG tid; const char *fn; int line; LONG64 since; } WdWait;
static WdWait g_wd_wait[64];
static volatile LONG64 g_wd_beat;                  /* QueryPerformanceCounter of the last present (normal or progress bar) */
static volatile LONG g_wd_where;                   /* the render thread's place in a present (1 barrier, 2 acquire, 4 present) */
static volatile LONG g_pcsave_want;                /* see pcache_save_at */
static void pcache_save_at(int where, int marker);
static volatile LONG64 g_wd_try;                 /* present attempts (one that failed or was skipped counts here, not in g_wd_beat) */
static int wd_enter(const char *fn, int line) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    LONG me = (LONG)GetCurrentThreadId();
    for (int i = 0; i < 64; i++) if (!g_wd_wait[i].tid && InterlockedCompareExchange(&g_wd_wait[i].tid, me, 0) == 0) { g_wd_wait[i].fn = fn; g_wd_wait[i].line = line; g_wd_wait[i].since = t.QuadPart; return i; }
    return -1;
}
static void wd_leave(int i) { if (i >= 0) g_wd_wait[i].tid = 0; }
#define WD_SLEEP(cv, lock, ms) do { int wd_i_ = wd_enter(__func__, __LINE__); SleepConditionVariableCS(cv, lock, ms); wd_leave(wd_i_); } while (0)
static VkPipelineCache g_pcache;
/* ---- [witchtime] Metal's shader compiles, ahead (macOS; WT_VK_WARM=0 off). The preparation translates every stage of the
 * game's data, and with pipeline libraries it also has the driver compile each one. MoltenVK has no libraries: Metal
 * compiles a stage's text when the first pipeline with it is made, at the draw. Measured in a fight with empty caches: a
 * pipeline whose fragment stage Metal had not compiled 139 ms (mean of 138), one whose fragment stage it had compiled for
 * another pipeline 15 ms (58), whatever the pass or the blend state. The pipeline itself cannot be made ahead (the blend
 * state is part of its key on Metal, and B3 hands its stages over one by one), so warm_main makes ONE pipeline with every
 * fragment stage record of the cache and destroys it: what stays is the compiled text in Metal's own cache on disk, which
 * the draw's pipeline then finds. Its vertex stage writes what the fragment stage reads. The text Metal gets depends on
 * which attachments the stage may write: a pass with colour and one with depth only (18 of 122 fragment stages of a
 * fight were drawn in such a pass, their colour output left out of the text) give every text of that fight. Metal's
 * code generation comes after the text and is made anew for another attachment format or blend state (a stage compiled
 * for eight RGBA8 attachments: 38 ms at its first draw, for the pass it is drawn in: 19 ms), so each stage is compiled
 * for the passes of g_warm_pass. The vertex stages are not compiled ahead: tried (a depth-only pipeline of each, its
 * attributes as four floats or integers), 20 ms each and no shorter holds.
 * One thread, while the game runs: Metal compiles one text at a time whatever the number of threads asking (13 workers:
 * 880 ms each, its compiler process on 1.2 cores), and what several PROCESSES compile at once each keeps in a cache file
 * of its own that a later run does not read (12 processes: 246 s for 7,662 stages, and a lone process then compiled them
 * again). About 160 ms a stage, once per macOS version; a marker in the cache folder says it is done. */
static int g_warm, g_warm_nvs;
static LONG64 g_warm_n, g_warm_fail, g_warm_skip, g_warm_tk, g_warm_total;
static struct VStage *g_warm_vs[256];
static HANDLE g_warm_thread;
static char g_warm_marker[260];
static LONG64 g_pw_stages, g_pw_pipes, g_pw_failed, g_pipe_miss;
static VStage *g_vstage[4096], *g_vh[4096];        /* by hb, by h */
static uint32_t g_vstage_ids;
static int (*g_glsl_to_spirv)(int, const char *, uint32_t **, size_t *, char *, size_t);
static void (*g_spirv_free)(uint32_t *);
enum { H_STAGE_DRAW, H_STAGE_WAIT, H_PIPE_DRAW, H_PIPE_WAIT, H_N };
static LONG64 g_hold_n[H_N], g_hold_tk[H_N], g_hold_max;
static LONG64 g_w_progs, g_w_stages, g_w_pipes, g_pred_made, g_pred_used, g_set_held, g_set_held_tk;
static void hold_note(int what, LONG64 ticks) { g_hold_n[what]++; g_hold_tk[what] += ticks; if (ticks > g_hold_max) g_hold_max = ticks; }
static int holdlog_on(void) { static int on = -1; if (on < 0) on = getenv("WT_VK_HOLDLOG") && atoi(getenv("WT_VK_HOLDLOG")); return on; }      /* session 7: a "nvn_vk_hold:" line for every stage / pipeline made at a draw */
static volatile LONG g_in_fight;
/* Session 7: the last frame that had compute dispatches. g_in_fight is per frame and some frames of a fight have none (run
 * s7fn2, frame 2072: nvnProgramSetShaders held the main thread 45 ms for background work in the middle of the countdown):
 * "in a fight" for the purpose of NOT holding a caller = a fight frame within the last 600 frames. */
static volatile LONG64 g_fight_last = -100000;
static int fight_recent(void) { return g_in_fight || nvn_front_frame_next() - g_fight_last < 600; }
static LONG64 g_var_known;
static LONG64 g_jq_queued, g_jq_done, g_bq_queued, g_bq_done;
/* WT_VK_HOLDLOG=1 only: when and by whom a stage's code was first handed to the workers (0 = nvnProgramSetShaders,
 * 1 = the container scan's background queue), so that a hold can say whether anyone knew the code before its draw. */
static struct { uint64_t hb; int32_t frame; int32_t origin; } g_ho[65536];
static void ho_note(uint64_t hb, int origin) {
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 48);
    for (int n = 0; n < 16; n++, i = (i + 1) & 65535) { if (g_ho[i].hb == hb) return; if (!g_ho[i].hb) { g_ho[i].hb = hb; g_ho[i].frame = (int32_t)nvn_front_frame_next(); g_ho[i].origin = origin; return; } }
}
static const char *ho_text(uint64_t hb) {
    static char b[96];
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 48);
    for (int n = 0; n < 16; n++, i = (i + 1) & 65535) if (g_ho[i].hb == hb) { snprintf(b, sizeof b, "code first handed over at frame %d by %s", g_ho[i].frame, g_ho[i].origin == 2 ? "the preparation" : g_ho[i].origin ? "the container scan" : "nvnProgramSetShaders"); return b; }
    return "code never handed over before this draw";
}
static uint64_t fnv(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ULL; return h; }
/* Session 7: the cache folder. WT_VK_CACHE=<folder> (tests: a first run on a cache of one's own, without touching the
 * shared ..\cache\vk); first called on the starting thread, before the workers exist. */
static const char *vkc_dir(void) {
    static char d[200];
    if (!d[0]) { const char *e = getenv("WT_VK_CACHE"); snprintf(d, sizeof d, "%s", e && e[0] ? e : "../cache/vk"); }
    return d;
}
static const char *vkc_file(const char *name) { static char p[4][260]; static LONG i; char *b = p[InterlockedIncrement(&i) & 3]; snprintf(b, 260, "%s/%s", vkc_dir(), name); return b; }
static void compute_pipe_make(VStage *v);
static uint64_t g_spv_unused;
static int g_offline;                              /* --prepare-shaders: stages are translated and written to ..\cache\vk, no Vulkan device exists */
static PFN_vkCmdSetColorBlendEnableEXT vkCmdSetColorBlendEnableEXT;
static PFN_vkCmdSetColorBlendEquationEXT vkCmdSetColorBlendEquationEXT;
static PFN_vkCmdSetColorWriteMaskEXT vkCmdSetColorWriteMaskEXT;
static PFN_vkCmdSetPolygonModeEXT vkCmdSetPolygonModeEXT;
static PFN_vkCmdSetAlphaToCoverageEnableEXT vkCmdSetAlphaToCoverageEnableEXT;
static PFN_vkCmdSetDepthClampEnableEXT vkCmdSetDepthClampEnableEXT;
static PFN_vkCmdSetSampleMaskEXT vkCmdSetSampleMaskEXT;

/* ---------------------------------------------------------------- stages: machine code -> Vulkan GLSL -> SPIR-V -> module */
/* [witchtime] issue 86: the fragment stages the option film_grain acts on, by the hash of their machine code
 * (found by translating every pixel shader of the game's archives: 4 of 5,485 have the grain, none shares these hashes).
 * The four tonemap stages draw the grain as colour * (1 + (0.5 - noise) * c4[13]), so 0 there removes it and keeps the
 * vignette; the jitter (c4[12]) then moves nothing. A mod's own shader is not recognised.
 * Issue 118: FX_DOWN, filterdownsample.pso and filterbloomwithdownsample.pso (shader.dat): the bloom's first step reads the
 * finished scene, where FSR runs (nvn_vk_fsr.c); the tonemaps are its fallback.
 * Issue 348: FX_RESOLVE, FilterShaderResolveWithHalf.pso: the one draw between the opaque and the transparent scene (nvn_vk_ao.c). */
enum { FX_GRAIN = 1, FX_DOWN, FX_RESOLVE };
static int stage_fx(Stage *st) {
    if (st->fx_code != st->code) {
        uint64_t h = fnv(0xcbf29ce484222325ULL ^ 1u, st->code, (size_t)st->code_len);
        st->fx = h == 0x44931dbda608639dULL || h == 0x48c1d6be354413c1ULL || h == 0xe84083dddb26435cULL || h == 0xe3b5d8050915b977ULL ? FX_GRAIN
               : h == 0x1a41284bacd70a1cULL || h == 0xa6fbe1d9cb8d40e5ULL ? FX_DOWN : h == 0x89a1fad9a86ac3ceULL ? FX_RESOLVE : 0;
        st->fx_code = st->code;
    }
    return st->fx;
}
static uint32_t stage_hdr(Stage *st) { return g_hdr_var && stage_fx(st) == FX_GRAIN ? (uint32_t)g_hdr_var : 0; }      /* [witchtime] SSrc.hdr of a fragment stage: hdr_stage_text */
static int ssrc_of(SSrc *o, const Prog *p, int s) {
    const Stage *st = &p->st[s];
    memset(o, 0, sizeof *o);
    if (!st->code || st->code_len <= 0) return 0;
    o->stage = s; o->code = st->code; o->code_len = st->code_len; o->serial = p->serial; o->rs = s == 1 && RS_ON;
    o->nograin = s == 1 && gfx_options()->no_film_grain && stage_fx((Stage *)st) == FX_GRAIN;
    o->hdr = s == 1 ? stage_hdr((Stage *)st) : 0;
    if (st->ctl[3] && st->ctl[4]) { o->cdata = st->code - (s == 5 ? 0 : 0x30) + st->ctl[4]; o->cdata_size = st->ctl[3]; }      /* a compute stage has no program header */
    memcpy(o->local, st->local, sizeof o->local); o->smem = st->smem_bytes; o->lmem = st->lmem_bytes; memcpy(o->tess, st->tess, sizeof o->tess);
    return 1;
}
/* [issue 26] TEST: WT_VK_LOOPDEBUG=<n>: graphics stages are ended after n jumps back (0 or empty: the usual limit) and a
 * fragment stage ended so writes magenta. Part of the stage hash, so the cache keeps the two translations apart. */
static unsigned vk_loopdebug(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("WT_VK_LOOPDEBUG"); v = e ? (atoi(e) > 0 ? atoi(e) : 4096) : 0; if (v) printf("nvn_vk: WT_VK_LOOPDEBUG: graphics stages end after %d jumps back; fragment stages that do write magenta\n", v); }
    return (unsigned)v;
}
/* [witchtime] MxIn.lone_lane: a vertex or tessellation stage on a GPU without subgroup operations in it (Metal).
 * [issue 207] And a tessellation stage on every GPU: a subgroup's lanes are other vertices there, and B3's evaluation stages take
 * their noise coordinates through a shuffle from "the group's first lane" (the clouds of erasure: every vertex displaced by a
 * neighbour's noise, slivers between the patches).
 * shortcut: tessellation stages only; a vertex stage with a shuffle needs the same, with MX_VK_VERSION raised. */
static int vk_lone_lane(int stage) {
    if (stage == 3 || stage == 4) return 1;
    static const uint32_t bit[6] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, 0, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
    return D.sg_known && stage >= 0 && stage < 6 && stage != 1 && stage != 5 && bit[stage] && !(D.sg_stages & bit[stage]);
}
static int vk_earlyz_off(void) {
    static int off = -1;
    if (off < 0) { const char *e = getenv("WT_VK_EARLYZ"); off = e && !atoi(e); }
    return off;
}
/* These full-screen filters spend most of their GPU time stepping through the short-shader
 * dispatcher at 4K. ResolveWithHalf has no branch around any of its quad snapshots;
 * MergeFogs has only forward jumps and no quad shuffles. Both can use mx_translate's
 * in-order blocks. Match the unmodified program, independent of driver, scale and constants. */
static int fs_ordered_filter(int len, uint64_t code_hash) {
    return (len == 1040 && code_hash == 0x89a1fad9a86ac3ceULL) ||
           (len == 5968 && code_hash == 0x1e227fc7f1b56424ULL);
}
static int cs_no_wave(void) {
    return D.no_wave || (D.sg_known && (!(D.sg_stages & VK_SHADER_STAGE_COMPUTE_BIT) ||
           (D.sg_ops & (VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)) != (VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)));
}
static uint64_t ssrc_hb(const SSrc *o) {
    uint32_t ver = MX_VK_VERSION, ld = vk_loopdebug();
    uint64_t h = fnv(0xcbf29ce484222325ULL ^ (uint64_t)o->stage, o->code, (size_t)o->code_len);
    int seq = D.seq_all || (o->stage == 1 && fs_ordered_filter(o->code_len, h));
    if (o->stage == 5) {
        h = fnv(h, o->local, sizeof o->local); h = fnv(h, &o->smem, 4); h = fnv(h, &o->lmem, 4);
        const char *e_cs = getenv("WT_MX_CSSEQ");
        if (e_cs && !atoi(e_cs)) h = fnv(h, "cs3w", 4);
        else h = fnv(h, "cs4", 3);      /* [issues 240, 244] looping BAR stages: barrier after the dispatcher (was cs3 for issue 251, cs2 for issue 163) */
        if (cs_no_wave()) h = fnv(h, "nw1", 3);
    }
    if (o->stage == 4) h = fnv(h, o->tess, sizeof o->tess);      /* [witchtime] the mode is part of the evaluation stage's text */
    if (o->stage == 3 || o->stage == 4) h = fnv(h, "tess2", 5);    /* [witchtime] the tessellation stages' own version: change it when their text changes (not MX_VK_VERSION: that makes every stage again) */
    if (o->cdata) h = fnv(h ^ o->cdata_size, o->cdata, o->cdata_size);
    if (!D.f2.features.shaderInt64) h = fnv(h, "i32", 3);
    if (D.nan_exact) h = fnv(h, "nan", 3);                  /* [witchtime] MxIn.nan_exact: another text; on AMD / NVIDIA / Intel the hash is the one it always was */
    if (D.no_switch) h = fnv(h, "nsw2", 4);                 /* [witchtime] MxIn.no_switch (Qualcomm): another text; 2: mx_ldg / mx_stg / mx_atom too */
    if (D.cb_ubo && o->stage != 5) h = fnv(h, "ubo1", 4);    /* [witchtime] MxIn.cb_ubo: another text */
    if (D.fs_test && o->stage == 1) { h = fnv(h, "fst", 3); h = fnv(h, &D.fs_test, 4); }      /* [witchtime] TEST: another text */
    if (D.no_wave && o->stage == 1) h = fnv(h, "nw1", 3);      /* [witchtime] MxIn.no_wave: another text */
    if (seq && o->stage == 1) h = fnv(h, "sqa", 3);      /* [witchtime] MxIn.seq_all: another text */
    if (D.no_fc) h = fnv(h, "nfc", 3);                      /* [witchtime] MxIn.no_fc: another text */
    if (o->stage != 5 && ld) h = fnv(h, &ld, 4);              /* [issue 26] WT_VK_LOOPDEBUG is another translation */
    if (o->hdr) { h = fnv(h, "hdr3", 4); h = fnv(h, &o->hdr, 4); }      /* [witchtime] HDR: another translation per peak / white; without it the hash is the one it always was */
    if (o->stage == 1 && vk_earlyz_off()) h = fnv(h, "ez0", 3);      /* mx_translate: fragment stages without early fragment tests are another translation */
    if (o->nograin) h = fnv(h, "ng1", 3);      /* issue 86: another translation; with the grain on the hash is the one it always was */
    if (vk_lone_lane(o->stage)) h = fnv(h, "ll1", 3);      /* [witchtime] MxIn.lone_lane is another translation; where the GPU has subgroups in the stage the hash is the one it always was */
    if (o->rs) h = fnv(h, "rs3", 3);      /* track O: the fragment stages of a run with an internal resolution scale are another translation (MxIn.screen_scale); at 1.0 the hash is the one it always was */
    return fnv(h, &ver, 4);
}
#define VK_CPF_FAULT ((VkResult)-368)              /* [issue 368] cpf_make: the driver faulted in the call, now or in an earlier run */
static VkResult cpf_make(int kind, uint64_t key, void *ci, void *out);
static int cpf_count(uint64_t h);
static void cpf_note(uint64_t h, int cached);
static VkShaderModule module_from_spv(uint64_t h) {              /* any thread; NULL when the file is not there */
    char path[300];
    VkShaderModule mod = NULL;
    snprintf(path, sizeof path, "%s/spv/%016llx.spv", vkc_dir(), (unsigned long long)h);
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (g_offline) { fclose(fp); return (VkShaderModule)(uintptr_t)1; }      /* --prepare-shaders: no device; the file being there is all that is asked */
    fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint32_t *words = n > 20 && n % 4 == 0 ? malloc((size_t)n) : NULL;
    if (words && fread(words, 1, (size_t)n, fp) == (size_t)n && words[0] == 0x07230203) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = (size_t)n; ci.pCode = words;
        if (cpf_make(2, h, &ci, &mod) != VK_SUCCESS) mod = NULL;
    }
    free(words); fclose(fp);
    return mod;
}
static VkShaderModule module_from_glsl(int stage, const char *glsl, const char *what, uint64_t *spv_hash) {      /* any thread */
    char path[300], log[2000];
    uint32_t *words = NULL;
    size_t count = 0;
    VkShaderModule mod = NULL;
    uint64_t h = fnv(0xcbf29ce484222325ULL ^ (uint64_t)stage ^ 0x5601, glsl, strlen(glsl));
    *spv_hash = h;
    if ((mod = module_from_spv(h)) != NULL) { InterlockedIncrement64(&R.modules); return mod; }
    if (!g_glsl_to_spirv(stage, glsl, &words, &count, log, sizeof log)) { printf("nvn_vk: %s: glslang rejected the translated text: %s\n", what, log); fflush(stdout); return NULL; }
    snprintf(path, sizeof path, "%s/spv/%016llx.spv", vkc_dir(), (unsigned long long)h);
    FILE *fp = fopen(path, "wb");
    if (fp) { fwrite(words, 4, count, fp); fclose(fp); }
    if (g_offline) { g_spirv_free(words); InterlockedIncrement64(&R.modules); return (VkShaderModule)(uintptr_t)1; }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = count * 4; ci.pCode = words;
    VkResult r = cpf_make(2, h, &ci, &mod);
    if (r != VK_SUCCESS && r != VK_CPF_FAULT) vk_fatal("vkCreateShaderModule", r);
    g_spirv_free(words);
    if (r != VK_SUCCESS) return NULL;              /* [issue 368] the driver faulted on it: as when glslang rejects the text */
    InterlockedIncrement64(&R.modules);
    return mod;
}
/* [witchtime] TEST ONLY: WT_VK_FSSTUB=1: every pipeline gets one small fragment stage (grey), to tell what the game's fragment stages cost */
static VkShaderModule fs_stub(VkShaderModule m, int binding) {      /* =2: it also reads every input location, so the vertex stage keeps all its outputs; =4: and it names the stage's first texture (never sampled), so the driver loads the pipeline's texture set */
    static int on = -1; static VkShaderModule stub[8192], key[8192]; static SRWLOCK lk = SRWLOCK_INIT; uint64_t h;      /* =5: a small stage of its own per game stage (as many programs as the game has); =6: that, each with the long block of =3 */
    if (on < 0) on = getenv("WT_VK_FSSTUB") ? atoi(getenv("WT_VK_FSSTUB")) : 0;
    if (!on) return m;
    int slot = on == 4 && binding >= 0 && binding < 511 ? binding + 1 : 0;
    AcquireSRWLockExclusive(&lk);
    if (on >= 5) { slot = 512 + (int)(((uint64_t)(uintptr_t)m * 0x9E3779B97F4A7C15ull) >> 52) % 7000; while (key[slot] && key[slot] != m) slot = slot == 8191 ? 512 : slot + 1; key[slot] = m; }
    if (!stub[slot]) {
        static char src[400000]; int n = snprintf(src, sizeof src, "#version 460\nlayout(push_constant) uniform MXPC { uvec2 mx_alpha; float mx_point_size; };\nlayout(location = 0) out vec4 o0; layout(location = 1) out vec4 o1; layout(location = 2) out vec4 o2; layout(location = 3) out vec4 o3;\n");
        if (slot) n += snprintf(src + n, sizeof src - (size_t)n, "layout(set = 1, binding = %d) uniform sampler2D t;\n", binding);
        for (int k = 0; on >= 2 && k < 32; k++) n += snprintf(src + n, sizeof src - (size_t)n, "layout(location = %d) in vec4 i%d;\n", k, k);
        n += snprintf(src + n, sizeof src - (size_t)n, "void main() { vec4 a = vec4(0.3, 0.3, %d.0 / 8192.0, 1.0);\n", slot);
        for (int k = 0; on >= 2 && k < 32; k++) n += snprintf(src + n, sizeof src - (size_t)n, " a += i%d * 1e-6;\n", k);
        if (slot) n += snprintf(src + n, sizeof src - (size_t)n, " if (mx_alpha.x == 0xdeadbeefu) a += textureLod(t, gl_FragCoord.xy, 0.0);\n");
        if (on == 3 || on == 6) {                             /* =3,<statements>: and a long block that never runs: does a stage's size alone cost? */
            const char *c = strchr(getenv("WT_VK_FSSTUB"), ','); int len = c ? atoi(c + 1) : 3000;
            n += snprintf(src + n, sizeof src - (size_t)n, " if (mx_alpha.x == 0xdeadbeefu) {\n");
            for (int k = 0; k < len && n < (int)sizeof src - 200; k++) n += snprintf(src + n, sizeof src - (size_t)n, "  a += gl_FragCoord.yxwz * %d.5;\n", k + 1);
            n += snprintf(src + n, sizeof src - (size_t)n, " }\n");
        }
        snprintf(src + n, sizeof src - (size_t)n, " o0 = o1 = o2 = o3 = a; }\n");
        stub[slot] = module_from_glsl(1, src, "WT_VK_FSSTUB", &h);
    }
    VkShaderModule r = stub[slot] ? stub[slot] : m;
    ReleaseSRWLockExclusive(&lk);
    return r;
}
static int stage_rec_read(int s, uint64_t vh, StageRec *r) {
    char path[300];
    snprintf(path, sizeof path, "%s/stage/%d_%016llx.st", vkc_dir(), s, (unsigned long long)vh);
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    size_t got = fread(r, 1, sizeof *r, fp);
    fclose(fp);
    return got == sizeof *r && r->magic == STAGEREC_MAGIC && r->stage == s && r->nsmp >= 0 && r->nsmp <= 64
        && !(s != 5 && (r->cbufs & 1));      /* finding 124: a graphics stage that reads c0 was translated before the fix: made again (only those records change) */
}
static void vstage_from_rec(VStage *v, const StageRec *r, uint64_t vh, VkShaderModule mod) {
    v->h = vh; v->hb = r->hb; v->code_len = r->code_len; memcpy(v->key, r->key, 16); v->fo = r->fo;
    v->cbufs = r->cbufs; v->ssbos = r->ssbos; v->ssbo_w = r->ssbo_w; v->images = r->images; v->dep = r->dep; v->tex_units = r->tex_units; v->in_attr = r->in_attr; v->out_attr = r->out_attr;
    v->uses_alpha = r->uses_alpha; v->nsmp = r->nsmp; memcpy(v->smp, r->smp, sizeof v->smp);
    memcpy(v->img_fmt, r->img_fmt, sizeof v->img_fmt); memcpy(v->img_type, r->img_type, sizeof v->img_type);
    v->early = r->early;
    v->mod = mod; v->ok = 1;
}
static int key_fits(int s, const uint32_t *want, const uint32_t *have, uint32_t dep, uint32_t tex) {
    uint32_t da = s == 0 ? dep : 0;
    return !((want[0] ^ have[0]) & da) && !((want[1] ^ have[1]) & da) && !((want[2] ^ have[2]) & tex) && !((want[3] ^ have[3]) & tex);
}
/* g_sh_lock held. The variant of this code that serves `key` (compared under the variant's own masks: a stage that reads no
 * integer attribute and no integer texture has ONE variant whatever the draw's state is). *busy: a variant of the same code
 * still in the making, whose masks are not known yet. */
static VStage *vstage_find(uint64_t hb, int s, int code_len, const uint32_t *key, uint32_t fo, VStage **busy) {
    *busy = NULL;
    for (VStage *v = g_vstage[hb & 4095]; v; v = v->next) {
        if (v->hb != hb || v->stage != s || v->code_len != code_len || v->fo != fo) continue;
        if (v->state < 2) { if (!memcmp(v->key, key, 16)) return v; *busy = v; continue; }
        if (key_fits(s, key, v->key, v->dep, v->tex_units)) return v;
    }
    return NULL;
}
static VStage *vstage_new(uint64_t hb, int s, int code_len, const uint32_t *key, uint32_t fo) {      /* g_sh_lock held */
    VStage *v = calloc(1, sizeof *v);
    v->hb = hb; v->stage = s; v->code_len = code_len; memcpy(v->key, key, 16); v->fo = fo; v->id = ++g_vstage_ids; v->state = 1;
    v->next = g_vstage[hb & 4095]; g_vstage[hb & 4095] = v;
    return v;
}
/* Any thread, no lock: fills v (in the table, state 1) from its record on disk, else with the translator and glslang. */
static void module_name(VkShaderModule mod, const SSrc *src) {
    if (!vkSetDebugUtilsObjectNameEXT || !mod || g_offline) return;
    char nm[48]; snprintf(nm, sizeof nm, "program #%d stage %d", src->serial, src->stage);
    VkDebugUtilsObjectNameInfoEXT ni = {VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    ni.objectType = VK_OBJECT_TYPE_SHADER_MODULE; ni.objectHandle = (uint64_t)(uintptr_t)mod; ni.pObjectName = nm;
    vkSetDebugUtilsObjectNameEXT(V.device, &ni);
    printf("nvn_vk: shader module 0x%llx = %s\n", (unsigned long long)ni.objectHandle, nm);      /* GPU-AV names the module by handle only */
}
/* [witchtime] The scaled translations, made ahead (docs/STATUS.md "Aspect ratios"). A run at resolution_scale 1.0 and 16:9
 * translates its fragment stages without the screen scale; a run at any other scale or aspect ratio needs them translated
 * with it (one set for every scale and ratio: the factors are push constants), 3,755 of them on the route measured: 29.5 s
 * of held loading screens the first time. So each fragment stage translated (not read from its record) in an unscaled run
 * (or read from its record) is copied and its scaled translation made by one thread at the lowest priority and written to the cache as a scaled run
 * writes it (spv, the stage record, the variants list under the scaled code hash), unless it is there; its module is not
 * kept. It waits while the workers have jobs or a fight is near: measured, without that it added 3-5 s to the first run's
 * held loading screens (20.9 / 22.7 s off, 25.9 / 25.9 s on). WT_VK_RS_PREP=0: off. The driver's pipelines (they need a draw's state) are not made ahead. */
typedef struct RsJob { struct RsJob *next; SSrc src; uint32_t key[4], fo; uint8_t data[1]; } RsJob;
static RsJob *g_rs_head, **g_rs_tail = &g_rs_head;
static CRITICAL_SECTION g_rs_lock; static CONDITION_VARIABLE g_rs_cv; static volatile LONG g_rs_started; static HANDLE g_rs_thread; static int g_m4_quit;
static LONG64 g_rs_pre_made, g_rs_pre_had, g_rs_pre_queued;
static void vstage_build(VStage *v, const SSrc *src);
static int rs_pre_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("WT_VK_RS_PREP"); on = !(e && !atoi(e)) && !g_offline; } return on; }
static int rs_pre_have(const SSrc *src, uint64_t hb, const uint32_t *key, uint32_t fo) {      /* a scaled variant serving key is on disk */
    char path[300]; VarRec e; StageRec r; int have = 0;
    snprintf(path, sizeof path, "%s/stage/%d_%016llx.var", vkc_dir(), src->stage, (unsigned long long)hb);
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    while (!have && fread(&e, 1, sizeof e, fp) == sizeof e)
        have = e.magic == STAGEREC_MAGIC && e.fo == fo && key_fits(src->stage, key, e.key, e.dep, e.tex) && stage_rec_read(src->stage, e.vh, &r);
    fclose(fp);
    return have;
}
static int rs_pre_idle(void);
static DWORD WINAPI rs_pre_thread(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    for (;;) {
        EnterCriticalSection(&g_rs_lock);
        while (!g_rs_head && !g_m4_quit) SleepConditionVariableCS(&g_rs_cv, &g_rs_lock, INFINITE);
        RsJob *j = g_m4_quit ? NULL : g_rs_head;
        if (j) { g_rs_head = j->next; if (!g_rs_head) g_rs_tail = &g_rs_head; }
        LeaveCriticalSection(&g_rs_lock);
        if (!j) return 0;                          /* m4_stop: the device goes next */
        while (!rs_pre_idle() && !g_m4_quit) Sleep(50);      /* the workers' own jobs (a loading screen waits for them) and fights first */
        if (g_m4_quit) { free(j); return 0; }
        j->src.rs = 1;
        uint64_t hb = ssrc_hb(&j->src);
        if (rs_pre_have(&j->src, hb, j->key, j->fo)) InterlockedIncrement64(&g_rs_pre_had);
        else {
            VStage *v = calloc(1, sizeof *v);
            v->hb = hb; v->stage = j->src.stage; v->code_len = j->src.code_len; memcpy(v->key, j->key, 16); v->fo = j->fo; v->state = 1; v->temp = 1;
            vstage_build(v, &j->src);
            if (v->mod) vkDestroyShaderModule(V.device, v->mod, NULL);
            free(v);
            InterlockedIncrement64(&g_rs_pre_made);
        }
        free(j);
    }
    return 0;
}
static void rs_pre_queue(const SSrc *src, const uint32_t *key, uint32_t fo) {      /* any thread: a copy of the code (the program's may go) */
    if (!rs_pre_on()) return;
    if (InterlockedCompareExchange(&g_rs_started, 1, 0) == 0) {
        InitializeCriticalSection(&g_rs_lock); InitializeConditionVariable(&g_rs_cv);
        g_rs_thread = CreateThread(NULL, 8 << 20, rs_pre_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);      /* [issue 368] 8 MB, as pw_main's */
        InterlockedExchange(&g_rs_started, 2);
    }
    while (g_rs_started != 2) Sleep(0);
    RsJob *j = malloc(sizeof *j + (size_t)src->code_len + src->cdata_size);
    if (!j) return;
    j->next = NULL; j->src = *src; memcpy(j->key, key, 16); j->fo = fo;
    memcpy(j->data, src->code, (size_t)src->code_len); j->src.code = j->data;
    if (src->cdata && src->cdata_size) { memcpy(j->data + src->code_len, src->cdata, src->cdata_size); j->src.cdata = j->data + src->code_len; }
    EnterCriticalSection(&g_rs_lock);
    *g_rs_tail = j; g_rs_tail = &j->next;
    WakeConditionVariable(&g_rs_cv);
    LeaveCriticalSection(&g_rs_lock);
    InterlockedIncrement64(&g_rs_pre_queued);
}
/* word w of c4 as mx_translate writes it (CW: MxIn.cb_ubo reads uvec4 elements); the tone map stages are fragment stages */
static const char *c4w(char b[16], unsigned w) { if (D.cb_ubo) snprintf(b, 16, "c4[%uu][%u]", w >> 2, w & 3); else snprintf(b, 16, "c4[%uu]", w); return b; }
/* [witchtime] HDR, the scene's bright parts above white. The four tone map stages (stage_fx FX_GRAIN) put each channel x of the
 * scene through the game's curve: a toe, a straight part of slope k = c4[17], and from x0 = c4[20] a shoulder
 * y = W - S * exp(-(x - x0) * k / S) that ends at W = c4[16] (S = c4[21]; 0 in Shibuya: y is cut off at W). Then grain and
 * vignette, a clamp to 0..1, the sRGB encoding and, in three of them, the grading table. The translation made here leaves all
 * of that as it is and multiplies the result by one gain per pixel: with x the largest channel going into the curve and y the
 * largest coming out, the shoulder that starts at the same place with the same slope but ends at P * W (P = peak / white,
 * var in eighths) gives h = P * W - Sh * exp(-(x - x0) * k / Sh), Sh = P * W - (W - S), and the gain is h / y: 1 up to x0,
 * towards P for the brightest things of the scene. One gain for the three channels keeps the hue the game's curve and
 * grading gave the pixel. The gain is of light, so it goes through the curve the HDR pass reads the picture with (var bit
 * 30: sRGB, else gamma 2.2). The text is found by its shape: the three comparisons with c4[20], and three lines "y * g,
 * clamped" after the grain's line, g the same in all. A stage where it is not found stays as it is (white at most) and says so. */
static void hdr_stage_text(char **glsl, uint32_t var) {
    char k13[16], k16[16], k17[16], k20[16], k21[16], pg[24], px[40];
    c4w(k13, 13); c4w(k16, 16); c4w(k17, 17); c4w(k20, 20); c4w(k21, 21);
    snprintf(pg, sizeof pg, "(F(%s))", k13); snprintf(px, sizeof px, ")) >= (F(%s)))", k20);
    char *t = *glsl, *g = strstr(t, pg), *m = strstr(t, "\nvoid main() {"), *fe = NULL, *at[6], *o, *w;
    int a[3], b[3], x[3], c, n = 0, nx = 0;
    for (char *f = t; (f = strstr(f, " frag0 = vec4(")) != NULL; f++) fe = f;
    if (fe) fe = strstr(fe, ");");
    for (char *l = m ? strchr(m + 1, '\n') : NULL; l; l = strchr(l + 1, '\n'))
        if (!strncmp(l + 1, "{ uint res = (((F(r", 19) && strstr(l + 1, px) == strchr(l + 1, ')')) { if (nx < 3) { at[nx] = l + 1; x[nx] = atoi(l + 20); } nx++; }
    for (char *l = g ? strchr(g, '\n') : NULL; l && n < 3; l = strchr(l + 1, '\n'))
        if (sscanf(l + 1, "{ float f = (F(r%d)) * (F(r%d)); f = clamp(f, 0.0, 1.0); r%d = U(f); }", &a[n], &b[n], &c) == 3 && (at[3 + n] = strstr(l + 1, "f = clamp(")) != NULL) n++;
    int ys = n == 3 && b[0] == b[1] && b[1] == b[2] ? 0 : n == 3 && a[0] == a[1] && a[1] == a[2] ? 1 : -1;
    if (ys < 0 || nx != 3 || !fe || fe < at[5] || fe < at[2] || !strstr(t, k16) || !strstr(t, k17) || !strstr(t, k21) || !(o = malloc(strlen(t) + 2000))) {
        printf("nvn_vk_hdr: a tone map stage does not have the text looked for: its picture stays at white or below\n"); fflush(stdout);
        return;
    }
    w = o;
#define PUT(from, to) do { memcpy(w, from, (size_t)((to) - (from))); w += (to) - (from); } while (0)
    PUT(t, m + 1);
    w += sprintf(w, "float mx_hdr_x = 0.0, mx_hdr_y = 0.0;\n"
                    "vec3 mx_hdr_out(vec3 c) {\n"
                    "  float W = F(%s), x0 = F(%s), k = F(%s), T = %u.%03u * W, Sh = T - (W - F(%s));\n"
                    "  if (!(mx_hdr_x > x0 && mx_hdr_y > 1e-4 && k > 0.0 && Sh > 0.0)) return c;\n"      /* (false for a NaN too) */
                    "  float g = max((T - Sh * exp((x0 - mx_hdr_x) * k / Sh)) / mx_hdr_y, 1.0);\n"
                    "%s}\n", k16, k20, k17, (var & 0xffff) / 8, (var & 7) * 125, k21, var & (1u << 30)
                    ? "  vec3 l = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045))) * g;\n"
                      "  return mix(l * 12.92, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, greaterThan(l, vec3(0.0031308)));\n"
                    : "  return c * pow(g, 1.0 / 2.2);\n");
    char *from = m + 1;
    for (int i = 0, j = 3; i < 3 || j < 6; ) {      /* the six places in the text's order (a comparison can come after the first y) */
        if (j == 6 || (i < 3 && at[i] < at[j])) { PUT(from, at[i]); w += sprintf(w, "mx_hdr_x = max(mx_hdr_x, F(r%d));\n", x[i]); from = at[i++]; }
        else { PUT(from, at[j]); w += sprintf(w, "mx_hdr_y = max(mx_hdr_y, F(r%d)); ", ys ? b[j - 3] : a[j - 3]); from = at[j++]; }
    }
    PUT(from, fe + 2);
    w += sprintf(w, " frag0.rgb = mx_hdr_out(frag0.rgb);");
    strcpy(w, fe + 2);
#undef PUT
    free(t);
    *glsl = o;
}
static void vstage_build(VStage *v, const SSrc *src) {
    int s = v->stage, done = 0;
    char path[300];
    StageRec r;
    snprintf(path, sizeof path, "%s/stage/%d_%016llx.var", vkc_dir(), s, (unsigned long long)v->hb);
    FILE *fp = fopen(path, "rb");
    if (fp && getenv("WT_VK_GLSLIN")) {           /* [witchtime] TEST ONLY: a stage WT_VK_GLSLIN replaces is translated again, not taken from the cache */
        char gp[MAX_PATH]; FILE *g;
        snprintf(gp, sizeof gp, "%s/p%05d_%s.glsl", getenv("WT_VK_GLSLIN"), src->serial, s == 5 ? "cs" : s ? "fs" : "vs");
        if ((g = fopen(gp, "rb")) != NULL) { fclose(g); fclose(fp); fp = NULL; }
    }
    if (fp) {
        VarRec e;
        while (!done && fread(&e, 1, sizeof e, fp) == sizeof e) {
            VkShaderModule mod;
            if (e.magic != STAGEREC_MAGIC || e.fo != v->fo || !key_fits(s, v->key, e.key, e.dep, e.tex)) continue;
            if (stage_rec_read(s, e.vh, &r) && (mod = module_from_spv(r.spv)) != NULL) { module_name(mod, src); vstage_from_rec(v, &r, e.vh, mod); v->from_rec = 1; InterlockedIncrement64(&R.modules); done = 1; }
        }
        fclose(fp);
    }
    if (!done) {
        MxIn in;
        MxOut out;
        char what[64];
        memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
        in.stage = s; in.code = src->code; in.code_len = src->code_len; in.cdata = src->cdata; in.cdata_size = src->cdata ? src->cdata_size : 0;
        in.int_attrs = v->key[0]; in.sint_attrs = v->key[1]; in.int_tex = v->key[2]; in.sint_tex = v->key[3]; in.force_out = v->fo;
        in.target = 1; in.no_int64 = !D.f2.features.shaderInt64; in.nan_exact = D.nan_exact; in.no_switch = D.no_switch; in.no_fc = D.no_fc; in.cb_ubo = D.cb_ubo && s != 5; in.seq_all = D.seq_all; in.no_wave = D.no_wave; in.fs_test = D.fs_test; in.binding_base = 40u * (unsigned)s; in.ssbo_base = 40u * (unsigned)s + 20; in.tex_base = 40u * (unsigned)s; in.image_base = 40u * (unsigned)s + 32; in.wmask_binding = 40u * (unsigned)s + 38;
        if (s == 1 && !in.seq_all && (src->code_len == 1040 || src->code_len == 5968))
            in.seq_all = fs_ordered_filter(src->code_len, fnv(0xcbf29ce484222325ULL ^ 1, src->code, (size_t)src->code_len));
        if (s == 5) {                              /* compute has a layout of its own (design, section 4): the bindings of stage 0 */
            in.binding_base = 0; in.ssbo_base = 20; in.tex_base = 0; in.image_base = 32; in.wmask_binding = 38; in.track_writes = 1;
            if (cs_no_wave()) in.no_wave = 1;
            memcpy(in.local_size, src->local, sizeof in.local_size); in.smem_bytes = src->smem; in.lmem_bytes = src->lmem;
        }
        if (s == 4) { in.tess_prim = src->tess[0]; in.tess_spacing = src->tess[1]; in.tess_point = src->tess[2]; in.tess_order = src->tess[3]; }
        snprintf(what, sizeof what, "program #%d %s stage", src->serial, s == 5 ? "compute" : s == 3 ? "tess control" : s == 4 ? "tess evaluation" : s ? "fragment" : "vertex");
        in.screen_scale = src->rs;
        if (s != 5) in.loopdebug = vk_loopdebug();
        in.lone_lane = vk_lone_lane(s);
        if (!mx_translate(&in, &out)) { printf("nvn_vk: %s: machine code not translated: %s\n", what, out.why); fflush(stdout); }
        else {
            uint64_t spv_hash = 0;
            if (src->hdr) hdr_stage_text(&out.glsl, src->hdr);      /* [witchtime] before the grain's text goes */
            if (src->nograin) { char k[16], p[24], *g; snprintf(p, sizeof p, "(F(%s))", c4w(k, 13)); if ((g = strstr(out.glsl, p)) != NULL) { size_t n = strlen(p); memset(g, ' ', n); memcpy(g, "(0.0", 4); g[n - 1] = ')'; } }      /* issue 86, stage_fx */
            if (getenv("WT_VK_GLSLDUMP")) {          /* [Recomps#1] TEST ONLY: WT_VK_GLSLDUMP (nvn_vk_draw.c), named by the variant hash v->h gets below */
                uint32_t dep = s == 0 ? out.int_dep : 0, ck[4] = { v->key[0] & dep, v->key[1] & dep, v->key[2] & out.tex_units, v->key[3] & out.tex_units };
                glsl_dump(src->serial, s, fnv(fnv(v->hb, ck, 16), &v->fo, 4), out.glsl);
            }
            int glslin_used = 0;
            if (getenv("WT_VK_GLSLIN")) {            /* [witchtime] TEST ONLY: WT_VK_GLSLIN=<dir>: <dir>/p<serial>_<vs|fs|cs>.glsl replaces the translation (a stage
                                                         * written as WT_VK_GLSLDUMP gives it, edited by hand; without "image" in it the stage binds no storage image) */
                char path[MAX_PATH];
                snprintf(path, sizeof path, "%s/p%05d_%s.glsl", getenv("WT_VK_GLSLIN"), src->serial, s == 5 ? "cs" : s ? "fs" : "vs");
                FILE *gf = fopen(path, "rb");
                if (gf) { char *buf = malloc(1 << 20); size_t n = fread(buf, 1, (1 << 20) - 1, gf); buf[n] = 0; fclose(gf); free(out.glsl); out.glsl = buf; glslin_used = 1; if (!strstr(buf, "image")) out.images = 0; printf("nvn_vk: TEST %s from %s (WT_VK_GLSLIN)\n", what, path); }
            }
            if (in.screen_scale) { InterlockedIncrement64(&g_rs_stages); if (strstr(out.glsl, "mx_fcs)")) InterlockedIncrement64(&g_rs_fcs); if (strstr(out.glsl, "mx_tf(")) InterlockedIncrement64(&g_rs_tf); }
            v->mod = module_from_glsl(s, out.glsl, what, &spv_hash);
            module_name(v->mod, src);
            v->cbufs = out.cbufs; v->ssbos = out.ssbos; v->ssbo_w = out.ssbo_written; v->images = out.images; v->in_attr = out.in_attr; v->out_attr = out.out_attr;
            v->dep = s == 0 ? out.int_dep : 0; v->tex_units = out.tex_units; v->uses_alpha = out.uses_alpha; v->nsmp = out.nsmp; v->early = out.early_tests;
            memcpy(v->img_fmt, out.image_gl_format, sizeof v->img_fmt); memcpy(v->img_type, out.image_type, sizeof v->img_type);
            for (int i = 0; i < out.nsmp && i < 64; i++) {
                const char *ty = out.smp[i].type;
                int arr = strstr(ty, "Array") != NULL, dim = strstr(ty, "Cube") ? (arr ? DIM_CUBEA : DIM_CUBE) : strstr(ty, "3D") ? DIM_3D : strstr(ty, "1D") ? (arr ? DIM_1DA : DIM_1D) : (arr ? DIM_2DA : DIM_2D);
                if (strstr(ty, "MS") || strstr(ty, "Rect") || strstr(ty, "Buffer")) { static char msg[96]; snprintf(msg, sizeof msg, "a shader sampler of type %s", ty); nvn_vk_missing(msg); }
                v->smp[i].unit = out.smp[i].unit; v->smp[i].dim = (uint8_t)dim; v->smp[i].shadow = out.smp[i].shadow; v->smp[i].binding = out.smp[i].binding;
            }
            free(out.glsl);
            v->ok = v->mod != NULL;
            if (v->ok) {                           /* the canonical key: only the bits the code looks at */
                VarRec e;
                v->key[0] &= v->dep; v->key[1] &= v->dep; v->key[2] &= v->tex_units; v->key[3] &= v->tex_units;
                v->h = fnv(fnv(v->hb, v->key, 16), &v->fo, 4);
                memset(&r, 0, sizeof r);
                r.magic = STAGEREC_MAGIC; r.stage = s; r.code_len = v->code_len; memcpy(r.key, v->key, 16); r.fo = v->fo; r.spv = spv_hash; r.hb = v->hb;
                r.cbufs = v->cbufs; r.ssbos = v->ssbos; r.ssbo_w = v->ssbo_w; r.images = v->images; r.dep = v->dep; r.tex_units = v->tex_units; r.in_attr = v->in_attr; r.out_attr = v->out_attr;
                r.uses_alpha = v->uses_alpha; r.nsmp = v->nsmp; memcpy(r.smp, v->smp, sizeof r.smp); r.early = v->early;
                memcpy(r.img_fmt, v->img_fmt, sizeof r.img_fmt); memcpy(r.img_type, v->img_type, sizeof r.img_type);
                snprintf(path, sizeof path, "%s/stage/%d_%016llx.st", vkc_dir(), s, (unsigned long long)v->h);
                if (!glslin_used && (fp = fopen(path, "wb")) != NULL) { fwrite(&r, 1, sizeof r, fp); fclose(fp); }      /* a test override is never cached */
                memset(&e, 0, sizeof e);
                e.magic = STAGEREC_MAGIC; memcpy(e.key, v->key, 16); e.fo = v->fo; e.dep = v->dep; e.tex = v->tex_units; e.vh = v->h;
                snprintf(path, sizeof path, "%s/stage/%d_%016llx.var", vkc_dir(), s, (unsigned long long)v->hb);
                if (!glslin_used && (fp = fopen(path, "ab")) != NULL) { fwrite(&e, 1, sizeof e, fp); fclose(fp); }
            }
        }
    }
    if (s == 1 && v->ok && !v->temp && !src->rs) rs_pre_queue(src, v->key, v->fo);      /* [witchtime] its scaled translation, ahead (also for a stage read from its record: a cache from before) */
    EnterCriticalSection(&g_sh_lock);
    if (v->ok && !v->temp) { v->next_h = g_vh[v->h & 4095]; g_vh[v->h & 4095] = v; }      /* temp (session 10): a stage of the preparation that is in no table */
    v->state = 2;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
}
/* Any thread: the variant of this code for (key, fo). *how: 0 it was there, 1 made by this call, 2 waited for the thread
 * that was making it. */
static void workers_boost(void);
static VStage *stage_ensure(const SSrc *src, uint64_t hb, const uint32_t *key, uint32_t fo, int *how) {
    VStage *v, *busy;
    *how = 0;
    EnterCriticalSection(&g_sh_lock);
    for (;;) {
        v = vstage_find(hb, src->stage, src->code_len, key, fo, &busy);
        if (v && v->state == 2) break;
        if (!v) v = busy;
        if (v) { if (!*how) { *how = 2; workers_boost(); } while (v->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); continue; }
        v = vstage_new(hb, src->stage, src->code_len, key, fo);
        LeaveCriticalSection(&g_sh_lock);
        vstage_build(v, src);
        *how = 1;
        EnterCriticalSection(&g_sh_lock);
    }
    LeaveCriticalSection(&g_sh_lock);
    return v;
}
/* Render thread, at a draw or dispatch. */
/* ---- Session 9: shader_wait = skip (graphics.ini; WT_VK_NOHOLD=1 / =0 wins). What emulators call asynchronous shader
 * compilation: near a fight (fight_recent) a draw whose stage or pipeline is not ready is NOT waited for: the draw is left
 * out, a worker makes what was missing, and the draw appears in a later frame. Every draw left out is counted
 * ("nvn_vk_skip:" lines, "nvn_vk_skipf:" per frame, total at exit). Compute stages (skinning) are never skipped. Off by
 * default: the picture is wrong for the frames in which something is left out. */
static int skip_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("WT_VK_NOHOLD"); on = e ? atoi(e) != 0 : gfx_options()->shader_skip; } return on; }
static int fight_recent(void);
static int skip_active(void) { return skip_on() && fight_recent(); }
static LONG64 g_skip_n, g_skip_frames, g_skip_fr_n, g_skip_stage, g_skip_pipe;
static int g_skip_flag;                            /* set by vstage_get when it returned NULL because the stage is being made */
static void skip_queue_stage(const SSrc *src, const uint32_t *key, uint32_t fo);
static void skip_note(int what, uint64_t vh, uint64_t fh) {
    g_skip_n++; g_skip_fr_n++; if (what) g_skip_pipe++; else g_skip_stage++;
    { static int nl; if (nl++ < 600) printf("nvn_vk_skip: frame %lld: a draw left out, its %s was not ready: vertex code %016llx, fragment code %016llx\n", (long long)nvn_front_frame_next(), what ? "pipeline (stage library or link)" : "stage", (unsigned long long)vh, (unsigned long long)fh); }
}
static VStage *vstage_get(Prog *p, int s, const uint32_t *key, uint32_t fo) {
    Stage *st = &p->st[s];
    VStage *v = st->vk;
    SSrc src;
    int how;
    if (!st->code) return NULL;
    if (s == 1 && stage_fx(st) == FX_GRAIN && st->nograin != gfx_options()->no_film_grain) { st->nograin = gfx_options()->no_film_grain; st->vk = v = NULL; }      /* issue 86: film_grain changed */
    if (s == 1 && st->hdr != stage_hdr(st)) { st->hdr = stage_hdr(st); st->vk = v = NULL; }      /* [witchtime] HDR on or off, or another peak / white */
    if (s == 1 && st->rs_flips != g_rs_flips) { st->rs_flips = g_rs_flips; st->vk = v = NULL; }      /* [witchtime] the scale left or reached 1.0: the other translation (rs_apply) */
    if (v && v->state == 2 && v->fo == fo && key_fits(s, key, v->key, v->dep, v->tex_units)) return v->ok ? v : NULL;
    if (!ssrc_of(&src, p, s)) return NULL;
    if (s != 5 && skip_active()) {                 /* shader_wait = skip: only what is ready */
        VStage *busy = NULL;
        uint64_t hb = ssrc_hb(&src);
        EnterCriticalSection(&g_sh_lock);
        v = vstage_find(hb, src.stage, src.code_len, key, fo, &busy);
        int ready = v && v->state == 2;
        LeaveCriticalSection(&g_sh_lock);
        if (!ready) { if (!v && !busy) skip_queue_stage(&src, key, fo); g_skip_flag = 1; skip_note(0, s ? 0 : hb, s ? hb : 0); return NULL; }
    }
    LONG64 t0 = tk();
    v = stage_ensure(&src, ssrc_hb(&src), key, fo, &how);
    if (how) { LONG64 dt = tk() - t0; hold_note(how == 1 ? H_STAGE_DRAW : H_STAGE_WAIT, dt); g_tm[6] += dt;
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
            printf("nvn_vk_hold: frame %lld (%s): %s STAGE %s, %.2f ms: program #%d, code %016llx, key asked %x %x %x %x (kept %x %x %x %x), forced outputs %x; %s\n", (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight",
                   s == 5 ? "compute" : s ? "fragment" : "vertex", how == 1 ? "made at the draw" : "waited for (a worker was making it)", (double)dt * 1000.0 / (double)fq.QuadPart, p->serial, (unsigned long long)v->hb,
                   key[0], key[1], key[2], key[3], v->key[0], v->key[1], v->key[2], v->key[3], fo, v->from_rec ? "from its record on disk" : "translated now (no record)");
            EnterCriticalSection(&g_sh_lock);
            printf("nvn_vk_hold:     %s; jobs waiting now: %lld foreground, %lld background (container scan)\n", ho_text(v->hb), (long long)(g_jq_queued - g_jq_done), (long long)(g_bq_queued - g_bq_done));
            LeaveCriticalSection(&g_sh_lock); } }
    st->vk = v; memcpy(v->local, st->local, sizeof v->local);
    return v->ok ? v : NULL;
}

/* ---------------------------------------------------------------- pipelines */
typedef struct { uint32_t vs, fs, chanmask, sample_mask; int32_t cfmt[8], dfmt; uint8_t topo_class, ncolor, samples, poly, a2c, dclamp, logic, sshade, blend_on, pad[3]; uint8_t blend[8][8]; } PKey;
typedef struct Pipe { PKey k; VkPipeline p, p_fast; /* p_fast: the pipeline linked at once, after the optimised one took its place */ VkPipelineLayout layout; VkDescriptorSetLayout dl[2]; int nb[2], push0; VStage *vs, *fs; volatile LONG state; uint8_t recorded, predicted, used, libbed, lib_how; struct Pipe *next; VStage *tcs, *tes; uint32_t patch; uint8_t warm; /* [witchtime] warm_main: the pipeline is not kept */ } Pipe;      /* tcs, tes, patch: [witchtime] a tessellated pipeline (tess_pipe_get), never in g_pipes / pipes.bin */      /* libbed: linked from libraries (layout and set layouts belong to the pair library); lib_how: 0 the pair library was there, 1 compiled by this build, 2 waited for */      /* state: 0 queued for a worker, 1 being made, 2 made */
static Pipe *g_pipes[1024];
static void pkey_targets(PKey *k);
static int pkey_targets_of(PKey *k, int ncol, const TargetRef *col, const TargetRef *depth);
/* ---- [Recomps#1] finding 116: GPUs WITHOUT VK_EXT_vertex_input_dynamic_state (AMD Polaris RX 400/500 on Windows: no
 * driver of AMD has it there). The vertex layout of a draw is then part of its pipeline: its number in the table of the
 * layouts met (1, 2, ...; 0 = no vertex input, the internal stencil clear) is kept in the three pad bytes of the key. With
 * the extension those bytes stay 0, so keys, pipes.bin and everything else are what they were. The table is
 * ..\cache\vk\vlayouts.bin (a layout's number = its place in the file), so the keys pipes.bin holds mean the same in the
 * next run. Strides and divisors are part of a layout (static, as the draw had them). */
typedef struct { uint32_t nb, na; struct { uint32_t stride, divisor; } b[17]; struct { uint32_t location, binding, format, offset; } a[16]; } VLay;      /* divisor 0: per vertex */
#define VLAY_MAX 16384
#define VLAY_MAGIC 0x59414c56u
static VLay *g_vlay[VLAY_MAX];
static volatile LONG g_nvlay;                      /* published entries (written whole before the count moves) */
static uint32_t g_vlay_slot[2 * VLAY_MAX];         /* open addressing by hash: layout number, 0 = empty */
static CRITICAL_SECTION g_vlay_lock;
static LONG64 g_vlay_loaded, g_vlay_new, g_vlay_lookups;
static uint32_t pkey_vlay(const PKey *k) { return k->pad[0] | (uint32_t)k->pad[1] << 8 | (uint32_t)k->pad[2] << 16; }
static void pkey_vlay_set(PKey *k, uint32_t n) { k->pad[0] = (uint8_t)n; k->pad[1] = (uint8_t)(n >> 8); k->pad[2] = (uint8_t)(n >> 16); }
static const VLay *vlay_of(uint32_t n) { return n && n <= (uint32_t)g_nvlay ? g_vlay[n - 1] : NULL; }
static uint32_t vlay_add(const VLay *l, uint64_t h, int save) {      /* g_vlay_lock held: the number of l, entered when new */
    unsigned s = (unsigned)h & (2 * VLAY_MAX - 1);
    for (; g_vlay_slot[s]; s = (s + 1) & (2 * VLAY_MAX - 1)) if (!memcmp(g_vlay[g_vlay_slot[s] - 1], l, sizeof *l)) return g_vlay_slot[s];
    if (g_nvlay == VLAY_MAX) { nvn_vk_missing("more than 16384 vertex layouts (GPU without dynamic vertex input)"); return 0; }
    VLay *e = malloc(sizeof *e);
    *e = *l;
    g_vlay[g_nvlay] = e;
    MemoryBarrier();
    uint32_t n = (uint32_t)InterlockedIncrement(&g_nvlay);
    g_vlay_slot[s] = n;
    if (save) {
        uint32_t magic = VLAY_MAGIC;
        FILE *fp = fopen(vkc_file("vlayouts.bin"), "ab");
        if (fp) { fwrite(&magic, 4, 1, fp); fwrite(l, sizeof *l, 1, fp); fclose(fp); }
        g_vlay_new++;
    }
    return n;
}
static void vlay_load(void) {                      /* start-up, before pipes.bin is read; a damaged tail is cut so the numbers stay the places in the file */
    FILE *fp = fopen(vkc_file("vlayouts.bin"), "rb");
    struct { uint32_t magic; VLay l; } r;
    int bad = 0;
    long good = 0;                                 /* the end of the last record taken */
    if (!fp) return;
    while (fread(&r, sizeof r, 1, fp) == 1) {
        if (r.magic != VLAY_MAGIC || r.l.nb > 17 || r.l.na > 16) { bad = 1; break; }
        LONG before = g_nvlay;
        vlay_add(&r.l, fnv(0xcbf29ce484222325ULL, &r.l, sizeof r.l), 0);
        if (g_nvlay != before + 1) { bad = 1; break; }      /* a layout twice (not written by us): the numbers after it would move */
        good = ftell(fp);
    }
    fseek(fp, 0, SEEK_END);
    if (ftell(fp) != good) bad = 1;                /* a bad record or a part of one at the end */
    fclose(fp);
    g_vlay_loaded = g_nvlay;
    if (bad) {                                     /* rewritten with the layouts that were read */
        printf("nvn_vk: ../cache/vk/vlayouts.bin is damaged after layout %ld: cut there\n", (long)g_nvlay);
        fp = fopen(vkc_file("vlayouts.bin"), "wb");
        if (fp) { for (LONG i = 0; i < g_nvlay; i++) { uint32_t magic = VLAY_MAGIC; fwrite(&magic, 4, 1, fp); fwrite(g_vlay[i], sizeof(VLay), 1, fp); } fclose(fp); }
    }
}
/* The number of a draw's vertex layout (render thread and the look-ahead). Each thread keeps the last 16 layouts it met,
 * found by a hash of the words in use: the table's lock and the hash over all 400 bytes only for a layout not among them
 * (it was 5 % of the render thread on an AYN Thor: a memset, a compare of 400 bytes and two thread-local lookups a draw,
 * the lock and the hash whenever two layouts took turns). */
static uint32_t vlay_number(const VkVertexInputBindingDescription2EXT *bd, uint32_t nb, const VkVertexInputAttributeDescription2EXT *ad, uint32_t na) {
    static _Thread_local struct { VLay l; uint32_t n; } seen[16];
    VLay l;
    uint64_t h = (uint64_t)nb << 32 | na;
    l.nb = nb; l.na = na;
    for (uint32_t i = 0; i < nb; i++) {
        l.b[i].stride = bd[i].stride; l.b[i].divisor = bd[i].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE ? bd[i].divisor : 0;
        h = (h ^ ((uint64_t)l.b[i].stride << 32 | l.b[i].divisor)) * 0x9E3779B97F4A7C15ULL;
    }
    for (uint32_t i = 0; i < na; i++) {
        l.a[i].location = ad[i].location; l.a[i].binding = ad[i].binding; l.a[i].format = (uint32_t)ad[i].format; l.a[i].offset = ad[i].offset;
        h = (h ^ ((uint64_t)(l.a[i].location | l.a[i].binding << 8 | l.a[i].offset << 16) << 32 | l.a[i].format)) * 0x9E3779B97F4A7C15ULL;
    }
    __typeof__(&seen[0]) e = &seen[(h >> 60) & 15];
    if (e->n && e->l.nb == nb && e->l.na == na && !memcmp(e->l.b, l.b, nb * sizeof l.b[0]) && !memcmp(e->l.a, l.a, na * sizeof l.a[0])) return e->n;
    memset(&l.b[nb], 0, (17 - nb) * sizeof l.b[0]); memset(&l.a[na], 0, (16 - na) * sizeof l.a[0]);      /* the table's hash and file take all 400 bytes */
    EnterCriticalSection(&g_vlay_lock);
    uint32_t n = vlay_add(&l, fnv(0xcbf29ce484222325ULL, &l, sizeof l), 1);
    g_vlay_lookups++;
    LeaveCriticalSection(&g_vlay_lock);
    e->l = l; e->n = n;
    return n;
}
/* The vertex input state of a pipeline of layout n (pipe_build, without the extension). */
static void vlay_state(uint32_t n, VkPipelineVertexInputStateCreateInfo *vi, VkVertexInputBindingDescription *b, VkVertexInputAttributeDescription *a,
                       VkPipelineVertexInputDivisorStateCreateInfoEXT *dv, VkVertexInputBindingDivisorDescriptionEXT *d) {
    const VLay *l = vlay_of(n);
    memset(vi, 0, sizeof *vi); memset(dv, 0, sizeof *dv);
    vi->sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    dv->sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT;
    if (!l) return;                                /* 0: no vertex input */
    for (uint32_t i = 0; i < l->nb; i++) {
        b[i].binding = i; b[i].stride = l->b[i].stride; b[i].inputRate = l->b[i].divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
        if (l->b[i].divisor > 1) {
            if (D.has_vad && D.vad.vertexAttributeInstanceRateDivisor) { d[dv->vertexBindingDivisorCount].binding = i; d[dv->vertexBindingDivisorCount++].divisor = l->b[i].divisor; }
            else nvn_vk_missing("an instance divisor above 1 on a GPU without dynamic vertex input or VK_EXT_vertex_attribute_divisor");
        }
    }
    for (uint32_t i = 0; i < l->na; i++) { a[i].location = l->a[i].location; a[i].binding = l->a[i].binding; a[i].format = (VkFormat)l->a[i].format; a[i].offset = l->a[i].offset; }
    vi->vertexBindingDescriptionCount = l->nb; vi->pVertexBindingDescriptions = b;
    vi->vertexAttributeDescriptionCount = l->na; vi->pVertexAttributeDescriptions = a;
    if (dv->vertexBindingDivisorCount) { dv->pVertexBindingDivisors = d; vi->pNext = dv; }
}
static VkBlendFactor blend_factor(unsigned f) {
    static const uint8_t m[9] = {VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
                                 VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
    if (f >= 3 && f <= 0xB) return (VkBlendFactor)m[f - 3];
    switch (f) { case 1: return VK_BLEND_FACTOR_ZERO; case 2: return VK_BLEND_FACTOR_ONE; case 0x10: return VK_BLEND_FACTOR_SRC1_COLOR; case 0x11: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR; case 0x12: return VK_BLEND_FACTOR_SRC1_ALPHA;
                 case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; case 0x61: return VK_BLEND_FACTOR_CONSTANT_COLOR; case 0x62: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR; case 0x63: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
                 case 0x64: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA; }
    return VK_BLEND_FACTOR_ONE;
}
static VkBlendOp blend_op(unsigned e) { static const uint8_t m[6] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX}; return (VkBlendOp)m[e < 6 ? e : 1]; }
static void layout_bindings(VStage *v, int s, VkDescriptorSetLayoutBinding *b0, int *n0, VkDescriptorSetLayoutBinding *b1, int *n1) {
    VkFlags sf = s == 3 ? VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT : s == 4 ? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT : s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
    for (unsigned n = 1; n < 18; n++) if (v->cbufs >> n & 1) { VkDescriptorSetLayoutBinding b = {40u * (unsigned)s + n, CB_DT, 1, sf, NULL}; b0[(*n0)++] = b; }
    for (unsigned k = 0; k < 16; k++) if (v->ssbos >> k & 1) { VkDescriptorSetLayoutBinding b = {40u * (unsigned)s + 20 + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, sf, NULL}; b0[(*n0)++] = b; }
    for (int i = 0; i < v->nsmp; i++) { VkDescriptorSetLayoutBinding b = {v->smp[i].binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, sf, NULL}; b1[(*n1)++] = b; }
    for (unsigned k = 0; k < 8; k++) if (v->images >> k & 1) { VkDescriptorSetLayoutBinding b = {40u * (unsigned)s + 32 + k, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, sf, NULL}; b1[(*n1)++] = b; }      /* [witchtime] */
}
static Pipe *pipe_find(const PKey *k, uint64_t h) { for (Pipe *p = g_pipes[h & 1023]; p; p = p->next) if (!memcmp(&p->k, k, sizeof *k)) return p; return NULL; }      /* g_sh_lock held */
static Pipe *pipe_new(const PKey *k, VStage *vs, VStage *fs, uint64_t h, int state) {                                                                                 /* g_sh_lock held */
    Pipe *p = calloc(1, sizeof *p);
    p->k = *k; p->vs = vs; p->fs = fs; p->state = state;
    p->next = g_pipes[h & 1023]; g_pipes[h & 1023] = p;
    return p;
}
/* ---- Session 9: graphics pipeline libraries (VK_EXT_graphics_pipeline_library; D.has_gpl, WT_VK_GPL=1).
 * What a first run did not know at loading is (a) the pass formats a stage pair will be drawn with and (b) the topology
 * class: everything else of the key is dynamic state since session 4. With libraries the expensive part, the two shader
 * stages, is compiled WITHOUT those: one "pair library" per (vertex stage, fragment stage, samples, sample shading) holds
 * the pre-rasterization and the fragment shader state; it is made by the workers when the game hands the program over
 * (job_prog). The formats live in a "fragment output" library per pass signature and the topology class in a "vertex input"
 * library (three of them): both hold no shader and are made in microseconds. A draw LINKS the three (no compilation).
 * Not covered: a pair nobody announced (a fragment stage bound with the vertex stage of another program): its pair
 * library is compiled at the draw as the whole pipeline was before (counted: "pair library compiled at a draw"). */
typedef struct PairLib { VStage *vs, *fs; uint8_t samples, sshade; volatile LONG state; VkPipeline lib; VkPipelineLayout layout; VkDescriptorSetLayout dl[2]; int nb[2], push0; struct PairLib *next; } PairLib;
static PairLib *g_plib[1024];
static CRITICAL_SECTION g_gpl_lock;
static volatile LONG g_in_fight;
/* Session 13: PIPELINE CREATION FEEDBACK (core in Vulkan 1.3): the driver's own answer to "was this compiled now or taken
 * from the pipeline cache". Chained to every stage library and every link. [0] stage libraries, [1] links; hit = the
 * driver set APPLICATION_PIPELINE_CACHE_HIT, miss = valid feedback without it, none = the driver gave no valid feedback.
 * The same split for creations on the render thread in a fight frame ("f"), with the time of the misses. Line
 * "nvn_vk_feedback:" at exit; with WT_VK_HOLDLOG=1 one line "nvn_vk_first:" per creation at a draw in a fight frame. */
typedef struct { uint32_t flags; uint64_t duration; } FbRec;
typedef struct { VkStructureType sType; const void *pNext; FbRec *pPipelineCreationFeedback; uint32_t pipelineStageCreationFeedbackCount; FbRec *pPipelineStageCreationFeedbacks; } FbInfo;      /* [issue 448] always one record per stage: AMD's drivers of 2022 (seen: 22.6.1, 2.0.226) write them without looking at the count, so 0 / NULL is a fault in every pipeline */
static volatile LONG64 g_pc_dirty, g_pc_dirty_saved;      /* session 14: creations the driver's cache did not answer (stage libraries by feedback; the rest by pc_dirty_note), and the count at the last read-out */
static void pc_dirty_time(LONG64 t0) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); if ((tk() - t0) * 1000 > 3 * fq.QuadPart) InterlockedIncrement64(&g_pc_dirty); }
/* [issue 368] after a creation that succeeded: was it compiled rather than found in the pipeline cache? The driver's feedback
 * when it gives one (f), else over 3 ms since t0. Whole, compute and pair-library creations never counted, so on a driver
 * without graphics pipeline libraries the cache file kept its first-run contents and every start compiled again what
 * pipes.bin had gained since. A key made without the cache (cpf_make: listed in driver_faults) adds nothing to it. */
static void pc_dirty_note(uint64_t key, const FbRec *f, LONG64 t0) {
    if (cpf_count(key)) return;
    if (f && (f->flags & 1)) { if (!(f->flags & 2)) InterlockedIncrement64(&g_pc_dirty); }
    else pc_dirty_time(t0);
}
static LONG64 g_fb_hit[2], g_fb_miss[2], g_fb_none[2], g_fb_fhit[2], g_fb_fmiss[2], g_fb_fmiss_tk[2], g_fb_fhit_tk[2], g_fb_miss_ns[2];
static DWORD g_render_tid;
static void fb_note(int kind, const FbRec *f, LONG64 ticks) {
    int valid = f->flags & 1, hit = valid && (f->flags & 2);
    InterlockedIncrement64(!valid ? &g_fb_none[kind] : hit ? &g_fb_hit[kind] : &g_fb_miss[kind]);
    if (kind == 0 && !hit) InterlockedIncrement64(&g_pc_dirty);      /* session 14: a stage library the pipeline cache did not have: the file on disk is now older than the cache */
    if (valid && !hit) InterlockedAdd64(&g_fb_miss_ns[kind], (LONG64)f->duration);
    if (GetCurrentThreadId() == g_render_tid && g_in_fight) {
        static int nl;
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        if (hit) { g_fb_fhit[kind]++; g_fb_fhit_tk[kind] += ticks; } else { g_fb_fmiss[kind]++; g_fb_fmiss_tk[kind] += ticks; }
        if (holdlog_on() && nl++ < 2000) printf("nvn_vk_first: frame %lld (fight): %s at a draw: %s, %.3f ms (the driver's own time %.3f ms)\n", (long long)nvn_front_frame_next(), kind ? "pipeline LINKED" : "stage LIBRARY made",
                                                !valid ? "no feedback from the driver" : hit ? "pipeline cache HIT" : "COMPILED NOW (not in the pipeline cache)", (double)ticks * 1000.0 / (double)fq.QuadPart, (double)f->duration / 1e6);
    }
}
typedef struct OLib { PKey k; VkPipeline lib; struct OLib *next; } OLib;
static OLib *g_olib[256];
static int g_nolib;
static VkPipeline g_vilib[3];
static LONG64 g_gpl_made, g_gpl_made_tk, g_gpl_draw, g_gpl_draw_tk, g_gpl_draw_max, g_gpl_wait, g_gpl_wait_tk, g_gpl_link, g_gpl_link_tk, g_gpl_link_max, g_gpl_dlink, g_gpl_dlink_tk, g_gpl_dlink_max, g_gpl_dlink_fight;
static DWORD g_render_tid;
/* [witchtime] the depth bounds test is dynamic state in every pipeline of the draws (when the GPU has the feature) */
static uint32_t dyn_depth_bounds(VkDynamicState *d) {
    if (!D.f2.features.depthBounds) return 0;
    d[0] = VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE; d[1] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;
    return 2;
}
static uint32_t pipe_dyn_list(VkDynamicState *dyn) {
    static const VkDynamicState base[20] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
        VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    uint32_t ndyn = 20;
    memcpy(dyn, base, sizeof base);
    if (D.has_eds3) {
        dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_POLYGON_MODE_EXT;
        if (D.dyn_a2c) dyn[ndyn++] = VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT;      /* [issue 50] else static, from the key */
        dyn[ndyn++] = VK_DYNAMIC_STATE_SAMPLE_MASK_EXT;
        if (D.f2.features.depthClamp) dyn[ndyn++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
    }
    ndyn += dyn_depth_bounds(dyn + ndyn);
    return ndyn;
}
static void gpl_ms(VkPipelineMultisampleStateCreateInfo *ms, VkSampleMask *smask, int samples, int sshade) {      /* the same in the pair library and in the fragment output library */
    memset(ms, 0, sizeof *ms);
    ms->sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    *smask = 0xffffffffu;
    ms->rasterizationSamples = (VkSampleCountFlagBits)(samples ? samples : 1); ms->pSampleMask = smask;
    if (sshade == 1 && D.f2.features.sampleRateShading) { ms->sampleShadingEnable = VK_TRUE; ms->minSampleShading = 1.0f; }
}
/* Any thread, no lock held: the pair library; *how: 0 it was there, 1 compiled by this call, 2 waited for the thread compiling it. */
/* [Recomps#1] finding 120: a driver whose compiler gives up on one of our stages (a player's RX 9070 XT: the stage library of
 * one vertex stage of 1,294 returned VK_ERROR_INITIALIZATION_FAILED) no longer ends the game. A library that cannot be made
 * leaves its stage to WHOLE pipelines; a whole pipeline that cannot be made leaves its draws out. One line per failure names
 * the stage by its variant hash: translation is deterministic, so the same .st / .spv files are in our own cache.
 * TEST: WT_VK_FAILLIB=<n> makes the n-th stage or pair library fail (-1: every one), WT_VK_FAILPIPE=<n> the n-th whole pipeline. */
static LONG64 g_fail_lib, g_fail_pipe, g_fail_draws;
static int fail_test(const char *env, volatile LONG *count) {
    static int lib = -2, pipe = -2;
    int *v = env[12] == 'L' ? &lib : &pipe;        /* WT_VK_FAIL[L]IB / WT_VK_FAIL[P]IPE */
    if (*v == -2) *v = getenv(env) ? atoi(getenv(env)) : 0;
    return *v && (*v < 0 || InterlockedIncrement(count) == *v);
}
static void fail_note(const char *what, const VStage *vs, const VStage *fs, int alone, VkResult r, const char *then) {
    static volatile LONG lines;
    StageRec rec;
    char spv[48] = "";
    LONG n = InterlockedIncrement(&lines);
    if (n > 64) { if (n == 65) printf("nvn_vk: more than 64 refusals by the driver: the rest are only counted (nvn_vk_fail line at exit)\n"); return; }
    if (vs && stage_rec_read(vs->stage, vs->h, &rec)) snprintf(spv, sizeof spv, ", SPIR-V spv\\%016llx.spv", (unsigned long long)rec.spv);
    printf("nvn_vk: THE DRIVER REFUSED %s: %s (%s code %016llx, variant %016llx = cache\\vk\\stage\\%d_%016llx.st%s, key %x %x %x %x, forced outputs %x%s%s",
           what, vk_result_name(r), vs && vs->stage == 1 ? "fragment" : "vertex", vs ? (unsigned long long)vs->hb : 0ull, vs ? (unsigned long long)vs->h : 0ull, vs ? vs->stage : 0, vs ? (unsigned long long)vs->h : 0ull, spv,
           vs ? vs->key[0] : 0, vs ? vs->key[1] : 0, vs ? vs->key[2] : 0, vs ? vs->key[3] : 0, vs ? vs->fo : 0, alone ? ", drawn without a fragment stage" : "", fs ? "" : ")");
    if (fs) printf("; fragment code %016llx, variant %016llx)", (unsigned long long)fs->hb, (unsigned long long)fs->h);
    printf(": %s\n", then);
    fflush(stdout);
}
static PairLib *pairlib_ensure(VStage *vs, VStage *fs, int samples, int sshade, int *how) {
    unsigned h = (vs->id * 2654435761u ^ (fs ? fs->id * 40503u : 0) ^ (unsigned)(samples * 131 + sshade)) & 1023;
    PairLib *l;
    int mine = 0;
    LONG64 t0 = tk();
    *how = 0;
    EnterCriticalSection(&g_sh_lock);
    for (l = g_plib[h]; l; l = l->next) if (l->vs == vs && l->fs == fs && l->samples == samples && l->sshade == sshade) break;
    if (!l) { l = calloc(1, sizeof *l); l->vs = vs; l->fs = fs; l->samples = (uint8_t)samples; l->sshade = (uint8_t)sshade; l->state = 1; l->next = g_plib[h]; g_plib[h] = l; mine = 1; }
    else if (l->state == 1) { *how = 2; while (l->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); }
    LeaveCriticalSection(&g_sh_lock);
    if (!mine) { if (*how == 2) { InterlockedIncrement64(&g_gpl_wait); InterlockedAdd64(&g_gpl_wait_tk, tk() - t0); } return l; }
    *how = 1;
    VkDescriptorSetLayoutBinding b0[80], b1[160];
    layout_bindings(vs, 0, b0, &l->nb[0], b1, &l->nb[1]);
    if (fs) layout_bindings(fs, 1, b0, &l->nb[0], b1, &l->nb[1]);
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = (uint32_t)l->nb[i]; li.pBindings = i ? b1 : b0;
        if (i == 0 && D.has_push && l->nb[0] > 0 && l->nb[0] <= 32) { li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; l->push0 = 1; }
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &l->dl[i]));
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20};      /* [witchtime] 20: mx_fcs_y */
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2; pl.pSetLayouts = l->dl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc;
    VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &l->layout));
    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs->mod; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs ? fs_stub(fs->mod, fs->nsmp ? (int)fs->smp[0].binding : -1) : NULL; st[1].pName = "main";
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
    pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f;
    if (D.has_pv) rs.pNext = &pv;
    VkPipelineMultisampleStateCreateInfo ms; VkSampleMask smask;
    gpl_ms(&ms, &smask, samples, sshade);
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkDynamicState dyn[32];
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
    gl.pNext = &ri; gl.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT; gi.stageCount = fs ? 2 : 1; gi.pStages = st; gi.pViewportState = &vp; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds; gi.pDynamicState = &dy; gi.layout = l->layout;
    static volatile LONG nfail;
    uint64_t ck[3] = {vs->h, fs ? fs->h : 0, (uint64_t)(samples * 131 + sshade)};      /* [issue 368] its name in the driver_faults file */
    uint64_t lk = fnv(0xcbf29ce484222325ULL, ck, sizeof ck);
    FbRec fb = {0, 0}, fb_st[2] = {{0, 0}};
    FbInfo fbi = {(VkStructureType)1000192000, NULL, &fb, gi.stageCount, fb_st};
    ri.pNext = &fbi;
    LONG64 t_mk = tk();
    VkResult r = fail_test("WT_VK_FAILLIB", &nfail) ? VK_ERROR_INITIALIZATION_FAILED : cpf_make(1, lk, &gi, &l->lib);
    if (r == VK_SUCCESS) pc_dirty_note(lk, &fb, t_mk);
    if (r != VK_SUCCESS) {                         /* finding 120: its pipelines are made whole */
        l->lib = VK_NULL_HANDLE;
        InterlockedIncrement64(&g_fail_lib);
        fail_note("A PAIR LIBRARY", vs, fs, 0, r, "pipelines of this pair are made whole instead");
    }
    LONG64 dt = tk() - t0;
    EnterCriticalSection(&g_sh_lock);
    l->state = 2;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    if (GetCurrentThreadId() == g_render_tid) {    /* compiled at a draw: the hold the libraries are there to remove */
        g_gpl_draw++; g_gpl_draw_tk += dt; if (dt > g_gpl_draw_max) g_gpl_draw_max = dt;
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); printf("nvn_vk_hold: frame %lld (%s): PAIR LIBRARY compiled at the draw, %.2f ms: vertex code %016llx (forced outputs %x), fragment code %016llx (%s)\n", (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight",
                                   (double)dt * 1000.0 / (double)fq.QuadPart, (unsigned long long)vs->hb, vs->fo, (unsigned long long)(fs ? fs->hb : 0), fs && fs->fragonly ? "a fragment stage of a program without a vertex stage" : "a program with both stages, or a pair the look-ahead met"); }
    } else { InterlockedIncrement64(&g_gpl_made); InterlockedAdd64(&g_gpl_made_tk, dt); }
    return l;
}
static VkPipeline gpl_vilib(int topo_class) {
    EnterCriticalSection(&g_gpl_lock);
    if (!g_vilib[topo_class]) {
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topo_class == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : topo_class == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkDynamicState dyn[32];
        VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
        VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
        gl.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT; gi.pInputAssemblyState = &ia; gi.pDynamicState = &dy;
        VKC(vkCreateGraphicsPipelines(V.device, NULL, 1, &gi, NULL, &g_vilib[topo_class]));
    }
    VkPipeline p = g_vilib[topo_class];
    LeaveCriticalSection(&g_gpl_lock);
    return p;
}
static VkPipeline gpl_olib(const PKey *k0) {
    PKey k = *k0;
    k.vs = k.fs = 0; k.topo_class = 0; k.poly = 0; k.dclamp = 0;
    k.pad[0] = k.pad[1] = k.pad[2] = 0;
    if (D.has_eds3) {
        k.chanmask = 0; k.sample_mask = 0; k.blend_on = 0;
        memset(k.blend, 0, sizeof k.blend);
    } else if (k.ncolor == 0) {
        k.chanmask = 0; k.blend_on = 0;
        memset(k.blend, 0, sizeof k.blend);
    } else {
        if (k.ncolor < 8) k.chanmask &= (1u << (k.ncolor * 4)) - 1u;
        k.blend_on &= (uint8_t)((1u << k.ncolor) - 1u);
        for (int c = 0; c < 8; c++) {
            if (c >= k.ncolor || !(k.blend_on >> c & 1)) memset(k.blend[c], 0, sizeof k.blend[c]);
            else k.blend[c][6] = k.blend[c][7] = 0;
        }
    }
    if (D.dyn_a2c) k.a2c = 0;
    unsigned h = (unsigned)fnv(0xcbf29ce484222325ULL, &k, sizeof k) & 255u;
    EnterCriticalSection(&g_gpl_lock);
    OLib *o;
    for (o = g_olib[h]; o; o = o->next) if (!memcmp(&o->k, &k, sizeof k)) break;
    if (!o) {
        VkPipelineMultisampleStateCreateInfo ms; VkSampleMask smask;
        gpl_ms(&ms, &smask, k.samples, k.sshade);
        if (!D.has_eds3) smask = k.sample_mask;
        if (!D.dyn_a2c) ms.alphaToCoverageEnable = k.a2c ? VK_TRUE : VK_FALSE;
        VkPipelineColorBlendAttachmentState ba[8];
        memset(ba, 0, sizeof ba);
        for (int c = 0; c < k.ncolor; c++) {
            if (D.has_eds3) {
                ba[c].colorWriteMask = 15; ba[c].srcColorBlendFactor = ba[c].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; ba[c].dstColorBlendFactor = ba[c].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;      /* dynamic (extended dynamic state 3) */
            } else {
                const uint8_t *b = k.blend[c];
                ba[c].blendEnable = (k.blend_on >> c) & 1; ba[c].colorWriteMask = (k.chanmask >> (c * 4)) & 15;
                if (ba[c].blendEnable) {
                    ba[c].srcColorBlendFactor = blend_factor(b[0]); ba[c].dstColorBlendFactor = blend_factor(b[1]);
                    ba[c].srcAlphaBlendFactor = blend_factor(b[2]); ba[c].dstAlphaBlendFactor = blend_factor(b[3]);
                    ba[c].colorBlendOp = blend_op(b[4]); ba[c].alphaBlendOp = blend_op(b[5]);
                } else {
                    ba[c].srcColorBlendFactor = ba[c].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    ba[c].dstColorBlendFactor = ba[c].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
                    ba[c].colorBlendOp = ba[c].alphaBlendOp = VK_BLEND_OP_ADD;
                }
            }
        }
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = k.ncolor; cb.pAttachments = ba;
        if (k.logic != 3 && D.f2.features.logicOp) { cb.logicOpEnable = VK_TRUE; cb.logicOp = (VkLogicOp)(k.logic & 15); }
        VkDynamicState dyn[32];
        VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        VkFormat cf[8];
        for (int c = 0; c < 8; c++) cf[c] = (VkFormat)k.cfmt[c];
        ri.colorAttachmentCount = k.ncolor; ri.pColorAttachmentFormats = cf;
        if (fmt_aspect((VkFormat)k.dfmt) & VK_IMAGE_ASPECT_DEPTH_BIT) ri.depthAttachmentFormat = (VkFormat)k.dfmt;
        if (k.dfmt && (fmt_aspect((VkFormat)k.dfmt) & VK_IMAGE_ASPECT_STENCIL_BIT)) ri.stencilAttachmentFormat = (VkFormat)k.dfmt;
        VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
        gl.pNext = &ri; gl.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT; gi.pMultisampleState = &ms; gi.pColorBlendState = &cb; gi.pDynamicState = &dy;
        VkPipeline lib = VK_NULL_HANDLE;
        VKC(vkCreateGraphicsPipelines(V.device, NULL, 1, &gi, NULL, &lib));
        o = malloc(sizeof *o);
        o->k = k; o->lib = lib; o->next = g_olib[h]; g_olib[h] = o;
        g_nolib++;
    }
    VkPipeline p = o->lib;
    LeaveCriticalSection(&g_gpl_lock);
    return p;
}
/* ---- WT_VK_GPL=2: one library per STAGE instead of per pair, so that no pair has to be known before its draw (a fragment
 * stage of a program without a vertex stage is drawn with the vertex stage of another program: 24 of the 30 libraries still
 * compiled at a draw in run s9gn2). Two libraries of one pipeline must agree on every descriptor set layout both use, and our
 * sets hold the bindings of both stages; so every stage library is made with ONE layout that declares every binding a vertex
 * or a fragment stage can have (set 0: 66 buffers, set 1: 128 samplers; a declared binding a shader does not use needs no
 * descriptor). The price: set 0 is too large for push descriptors (32), so a draw allocates and writes a set instead.
 * A draw links: vertex input + vertex stage library + fragment stage library + fragment output. A vertex stage drawn with no
 * fragment stage has a second library holding the (empty) fragment shader state as well. Sample shading (never met:
 * 0 of 1,380 recorded keys) takes the pair library path. */
static VkDescriptorSetLayout g_udl[2];
static unsigned g_ubuf_storage, g_ubuf_uniform;    /* descriptors required per universal buffer set */
static VkPipelineLayout g_ulayout;
static int gpl_sep(void) { static int m = -1; if (m < 0) m = D.has_gpl && vk_gpl_mode() >= 2; return m; }
static void gpl_universal(void) {
    EnterCriticalSection(&g_gpl_lock);
    if (!g_ulayout) {
        static VkDescriptorSetLayoutBinding b0[66], b1[144];
        int n0 = 0, n1 = 0;
        for (unsigned s = 0; s < 2; s++) {
            VkFlags sf = s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            for (unsigned n = 1; n < 18; n++) { VkDescriptorSetLayoutBinding b = {40u * s + n, CB_DT, 1, sf, NULL}; b0[n0++] = b; }
            for (unsigned k = 0; k < 16; k++) { VkDescriptorSetLayoutBinding b = {40u * s + 20 + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, sf, NULL}; b0[n0++] = b; }
            for (unsigned u = 0; u < 32; u++) { VkDescriptorSetLayoutBinding b = {40u * s + u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, sf, NULL}; b1[n1++] = b; b.binding += 240; b1[n1++] = b; }
            for (unsigned k = 0; k < 8; k++) { VkDescriptorSetLayoutBinding b = {40u * s + 32 + k, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, sf, NULL}; b1[n1++] = b; }      /* [witchtime] storage images */
        }
        g_ubuf_uniform = 0;
        for (int i = 0; i < n0; i++) if (b0[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) g_ubuf_uniform += b0[i].descriptorCount;
        g_ubuf_storage = (unsigned)n0 - g_ubuf_uniform;      /* every binding above has one descriptor */
        for (int i = 0; i < 2; i++) {
            VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            li.bindingCount = (uint32_t)(i ? n1 : n0); li.pBindings = i ? b1 : b0;
            VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &g_udl[i]));
        }
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20};      /* [witchtime] 20: mx_fcs_y */
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 2; pl.pSetLayouts = g_udl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc;
        VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &g_ulayout));
    }
    LeaveCriticalSection(&g_gpl_lock);
}
static int gpl_opt_on(void);
static int stage_fits_universal(const VStage *v) { for (int i = 0; i < v->nsmp; i++) { unsigned b = v->smp[i].binding; if (b >= 240) b -= 240; if (b >= 80 || b % 40u >= 32) return 0; } return 1; }      /* texture units 0..31 only */
/* Any thread, no lock held: the library of one stage (alone: a vertex stage that is drawn without a fragment stage;
 * dclamp: depthClampEnable for a vertex stage when extended dynamic state 3 is off). */
static VkPipeline stagelib_ensure(VStage *v, int alone, int dclamp, int *how) {
    int isfs = v->stage == 1;
    int dc = (!D.has_eds3 && !isfs && dclamp && D.f2.features.depthClamp) ? 1 : 0;
    VkPipeline *lib = alone ? &v->lib2[dc] : &v->lib[dc];
    volatile LONG *state = alone ? &v->lib2_state[dc] : &v->lib_state[dc];
    int mine = 0;
    LONG64 t0 = tk();
    *how = 0;
    gpl_universal();
    EnterCriticalSection(&g_sh_lock);
    if (*state == 0) { *state = 1; mine = 1; }
    else if (*state == 1) { *how = 2; workers_boost(); while (*state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); }
    LeaveCriticalSection(&g_sh_lock);
    if (!mine) { if (*how == 2) { InterlockedIncrement64(&g_gpl_wait); InterlockedAdd64(&g_gpl_wait_tk, tk() - t0); } return *lib; }
    *how = 1;
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    st.stage = isfs ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT; st.module = v->mod; st.pName = "main";
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
    pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.depthClampEnable = dc ? VK_TRUE : VK_FALSE; rs.lineWidth = 1.0f;
    if (D.has_pv) rs.pNext = &pv;
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkDynamicState dyn[32];
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
    gl.pNext = &ri; gl.flags = isfs ? VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT : VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | (alone ? VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT : 0);
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    /* session 10: the link-time-optimisation information is kept only when something will ask for it (WT_VK_GPL_OPT=1) */
    gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | (gpl_opt_on() ? VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT : 0); gi.stageCount = 1; gi.pStages = &st; gi.pDynamicState = &dy; gi.layout = g_ulayout;
    if (!isfs) { gi.pViewportState = &vp; gi.pRasterizationState = &rs; }
    if (isfs || alone) gi.pDepthStencilState = &ds;
    FbRec fb_all = {0, 0}, fb_st = {0, 0};
    FbInfo fbi = {(VkStructureType)1000192000, NULL, &fb_all, 1, &fb_st};
    ri.pNext = &fbi;
    static volatile LONG nfail;
    VkResult r = fail_test("WT_VK_FAILLIB", &nfail) ? VK_ERROR_INITIALIZATION_FAILED : cpf_make(1, v->h, &gi, lib);
    if (r != VK_SUCCESS) {                         /* finding 120: state 3 = no library; pipe_build makes this stage's pipelines whole */
        *lib = VK_NULL_HANDLE;
        InterlockedIncrement64(&g_fail_lib);
        fail_note("A STAGE LIBRARY", v, NULL, alone, r, r == VK_CPF_FAULT ? "pipelines with this stage are left out (issue 368)" : "pipelines with this stage are made whole instead");
        EnterCriticalSection(&g_sh_lock);
        *state = 3;
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
        return VK_NULL_HANDLE;
    }
    LONG64 dt = tk() - t0;
    fb_note(0, &fb_all, dt);
    EnterCriticalSection(&g_sh_lock);
    *state = 2;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    if (GetCurrentThreadId() == g_render_tid) {
        g_gpl_draw++; g_gpl_draw_tk += dt; if (dt > g_gpl_draw_max) g_gpl_draw_max = dt;
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); printf("nvn_vk_hold: frame %lld (%s): STAGE LIBRARY compiled at the draw, %.2f ms: %s code %016llx (key %x %x %x %x, forced outputs %x)%s\n", (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight",
                                   (double)dt * 1000.0 / (double)fq.QuadPart, isfs ? "fragment" : "vertex", (unsigned long long)v->hb, v->key[0], v->key[1], v->key[2], v->key[3], v->fo, alone ? " (a vertex stage drawn without a fragment stage)" : ""); }
    } else { InterlockedIncrement64(&g_gpl_made); InterlockedAdd64(&g_gpl_made_tk, dt); }
    return *lib;
}
static void gpl_destroy(void) {
    for (int i = 0; i < 4096; i++) for (VStage *v = g_vstage[i]; v; v = v->next) for (int c = 0; c < 2; c++) { if (v->lib[c]) { vkDestroyPipeline(V.device, v->lib[c], NULL); v->lib[c] = NULL; } if (v->lib2[c]) { vkDestroyPipeline(V.device, v->lib2[c], NULL); v->lib2[c] = NULL; } }
    if (g_ulayout) { vkDestroyPipelineLayout(V.device, g_ulayout, NULL); vkDestroyDescriptorSetLayout(V.device, g_udl[0], NULL); vkDestroyDescriptorSetLayout(V.device, g_udl[1], NULL); g_ulayout = NULL; }
    for (int i = 0; i < 1024; i++) for (PairLib *l = g_plib[i], *n; l; l = n) { n = l->next; if (l->lib) vkDestroyPipeline(V.device, l->lib, NULL); if (l->layout) vkDestroyPipelineLayout(V.device, l->layout, NULL); for (int k = 0; k < 2; k++) if (l->dl[k]) vkDestroyDescriptorSetLayout(V.device, l->dl[k], NULL); free(l); g_plib[i] = NULL; }
    for (int i = 0; i < 256; i++) for (OLib *o = g_olib[i], *n; o; o = n) { n = o->next; vkDestroyPipeline(V.device, o->lib, NULL); free(o); g_olib[i] = NULL; }
    g_nolib = 0;
    for (int i = 0; i < 3; i++) if (g_vilib[i]) { vkDestroyPipeline(V.device, g_vilib[i], NULL); g_vilib[i] = NULL; }
}
/* A pipeline linked at once from libraries is not optimised across its stages (run s9g2n1, NVIDIA: 3.3 ms of GPU time per
 * fight frame against 1.6 ms). So every pipeline linked from stage libraries is linked AGAIN by a worker with
 * VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION (a full compilation, background queue) and the handle is exchanged; the first
 * one stays alive until shutdown (command buffers in flight use it). WT_VK_GPL_OPT=0 turns this off. */
static void gpl_opt_push(struct Pipe *p);          /* g_sh_lock held (defined after the job queue) */
static LONG64 g_gpl_opt_q, g_gpl_opt_n, g_gpl_opt_tk;
static int g_m4_quit;
/* MEASURED (runs s9g3n1 / s9g3i1 against s9g2n1 / s9g2i1, first runs): OFF by default, except on AMD's LLPC driver (issue 444). It cost 195 s (NVIDIA) and 304 s
 * (Intel) of worker time in one run, the GPU time per fight frame did not change (NVIDIA 3.23 against 3.34 ms, Intel 8.60
 * against 8.80) and the holds went UP (16 / 744 ms against 13 / 732 ms; Intel 53 / 2,055 ms against 37 / 1,199 ms). A second
 * run has the normal GPU time without it (s9g2n2: 1.59 ms), so the higher first-run number is not the missing optimisation. */
static int gpl_opt_on(void) { return D.gpl_opt; }
/* [issue 368] a pipeline's name in the driver_faults file, the same in every run: its stages' variants and its key without the
 * run's stage numbers; how: 0 whole, 1 a link of stage libraries, 2 a link of a pair library, 3 gpl_optimise */
static uint64_t pipe_cpf_key(const Pipe *p, int how) {
    PKey k = p->k;
    uint64_t s[5] = {p->vs->h, p->fs ? p->fs->h : 0, p->tcs ? p->tcs->h : 0, p->tes ? p->tes->h : 0, (uint64_t)p->patch << 8 | (unsigned)how};
    k.vs = k.fs = 0;
    return fnv(fnv(0xcbf29ce484222325ULL, s, sizeof s), &k, sizeof k);
}
static void gpl_optimise(Pipe *p) {                /* a worker */
    const PKey *k = &p->k;
    LONG64 t0 = tk();
    int n = 0;
    VkPipeline libs[4], opt = NULL;
    int dc = !D.has_eds3 && k->dclamp && D.f2.features.depthClamp;
    libs[n++] = gpl_vilib(k->topo_class < 3 ? k->topo_class : 2);
    libs[n++] = p->fs ? p->vs->lib[dc] : p->vs->lib2[dc];
    if (p->fs) libs[n++] = p->fs->lib[0];
    libs[n++] = gpl_olib(k);
    for (int i = 0; i < n; i++) if (!libs[i]) return;
    VkPipelineLibraryCreateInfoKHR pli = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};
    pli.libraryCount = (uint32_t)n; pli.pLibraries = libs;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &pli; gi.layout = g_ulayout; gi.flags = VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT;
    LONG64 t_dirty = tk();
    if (cpf_make(1, pipe_cpf_key(p, 3), &gi, &opt) != VK_SUCCESS || !opt) return;
    pc_dirty_time(t_dirty);
    p->p_fast = InterlockedExchangePointer((void *volatile *)&p->p, opt);
    InterlockedIncrement64(&g_gpl_opt_n); InterlockedAdd64(&g_gpl_opt_tk, tk() - t0);
}
/* Makes the pipeline of p->k (any thread, no lock: the device calls are thread-safe, the pipeline cache is synchronised by
 * the driver), then marks it made. Returns the milliseconds it took. */
static double pipe_build(Pipe *p) {
    const PKey *k = &p->k;
    VStage *vs = p->vs, *fs = p->fs;
    LONG64 t0 = tk();
    if (!p->tcs && D.has_gpl && gpl_sep() && !k->sshade && (D.has_eds3 || k->poly == 2) && stage_fits_universal(vs) && (!fs || stage_fits_universal(fs))) {      /* session 9, WT_VK_GPL=2: linked from one library per stage */
        int how, how2 = 0, n = 0;
        VkPipeline libs[4];
        libs[n++] = gpl_vilib(k->topo_class < 3 ? k->topo_class : 2);
        libs[n++] = stagelib_ensure(vs, !fs, k->dclamp, &how);
        if (fs) libs[n++] = stagelib_ensure(fs, 0, 0, &how2);
        libs[n++] = gpl_olib(k);
        if (!libs[1] || (fs && !libs[2])) goto whole;  /* finding 120: a stage library the driver refused */
        if (how2 == 1 || how == 1) how = 1; else if (how2 == 2 || how == 2) how = 2;
        LONG64 t1 = tk();
        VkPipelineLibraryCreateInfoKHR pli = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};
        pli.libraryCount = (uint32_t)n; pli.pLibraries = libs;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &pli; gi.layout = g_ulayout;
        FbRec fb_all = {0, 0};
        FbInfo fbi = {(VkStructureType)1000192000, NULL, &fb_all, 0, NULL};
        pli.pNext = &fbi;
        VkResult r = cpf_make(1, pipe_cpf_key(p, 1), &gi, &p->p);
        if (r != VK_SUCCESS) { p->p = VK_NULL_HANDLE; fail_note("A LINK OF STAGE LIBRARIES", vs, fs, !fs, r, "this pipeline is made whole instead"); goto whole; }
        LONG64 dt = tk() - t1;
        fb_note(1, &fb_all, dt);
        pc_dirty_note(pipe_cpf_key(p, 1), NULL, t1);      /* [issue 368] a link by its time: a fast link is never a cache hit on some drivers (RADV), so its feedback would rewrite the file every run */
        p->layout = g_ulayout; p->dl[0] = g_udl[0]; p->dl[1] = g_udl[1]; p->nb[0] = 66; p->nb[1] = 128; p->push0 = 0; p->libbed = 1; p->lib_how = (uint8_t)how;
        InterlockedIncrement64(&R.pipelines);
        if (GetCurrentThreadId() == g_render_tid) { g_gpl_dlink++; g_gpl_dlink_tk += dt; if (dt > g_gpl_dlink_max) g_gpl_dlink_max = dt; if (g_in_fight) g_gpl_dlink_fight++; }
        else { InterlockedIncrement64(&g_gpl_link); InterlockedAdd64(&g_gpl_link_tk, dt); }
        EnterCriticalSection(&g_sh_lock);
        p->state = 2;
        if (gpl_opt_on() && !g_m4_quit) gpl_opt_push(p);      /* the same pipeline again, optimised across its stages, on a worker */
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
        { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); return (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart; }
    }
    if (!p->tcs && D.has_gpl && D.has_eds3 && (D.dyn_a2c || !k->a2c)) {                    /* session 9: linked from libraries */
        int how;
        PairLib *l = pairlib_ensure(vs, fs, k->samples, k->sshade, &how);
        if (!l->lib) goto whole;                   /* finding 120: a pair library the driver refused */
        VkPipeline libs[3];
        libs[0] = gpl_vilib(k->topo_class < 3 ? k->topo_class : 2); libs[1] = l->lib; libs[2] = gpl_olib(k);
        LONG64 t1 = tk();
        VkPipelineLibraryCreateInfoKHR pli = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};
        pli.libraryCount = 3; pli.pLibraries = libs;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &pli; gi.layout = l->layout;
        VkResult r = cpf_make(1, pipe_cpf_key(p, 2), &gi, &p->p);
        if (r != VK_SUCCESS) { p->p = VK_NULL_HANDLE; fail_note("A LINK OF LIBRARIES", vs, fs, 0, r, "this pipeline is made whole instead"); goto whole; }
        LONG64 dt = tk() - t1;
        pc_dirty_note(pipe_cpf_key(p, 2), NULL, t1);      /* [issue 368] a link by its time, as above */
        p->layout = l->layout; p->dl[0] = l->dl[0]; p->dl[1] = l->dl[1]; p->nb[0] = l->nb[0]; p->nb[1] = l->nb[1]; p->push0 = l->push0; p->libbed = 1; p->lib_how = (uint8_t)how;
        InterlockedIncrement64(&R.pipelines);
        if (GetCurrentThreadId() == g_render_tid) { g_gpl_dlink++; g_gpl_dlink_tk += dt; if (dt > g_gpl_dlink_max) g_gpl_dlink_max = dt; if (g_in_fight) g_gpl_dlink_fight++; }
        else { InterlockedIncrement64(&g_gpl_link); InterlockedAdd64(&g_gpl_link_tk, dt); }
        EnterCriticalSection(&g_sh_lock);
        p->state = 2;
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
        { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); return (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart; }
    }
whole:;
    if (fs && !p->warm) fs->warm = 1;              /* [witchtime] this pipeline has the driver compile the stage: warm_main's first round leaves it out */
    VkDescriptorSetLayoutBinding b0[80], b1[160];
    layout_bindings(vs, 0, b0, &p->nb[0], b1, &p->nb[1]);
    if (fs) layout_bindings(fs, 1, b0, &p->nb[0], b1, &p->nb[1]);
    if (p->tcs) { layout_bindings(p->tcs, 3, b0, &p->nb[0], b1, &p->nb[1]); layout_bindings(p->tes, 4, b0, &p->nb[0], b1, &p->nb[1]); }
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = (uint32_t)p->nb[i]; li.pBindings = i ? b1 : b0;
        if (i == 0 && D.has_push && p->nb[0] > 0 && p->nb[0] <= 32) { li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; p->push0 = 1; }      /* 32: the smallest maxPushDescriptors a device may have; > 0 avoids empty push-descriptor layouts on Intel Gen9 */
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &p->dl[i]));
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20};      /* [witchtime] 20: mx_fcs_y */
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2; pl.pSetLayouts = p->dl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc;
    VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &p->layout));

    VkPipelineShaderStageCreateInfo st[4];
    uint32_t nst = 0;
    memset(st, 0, sizeof st);
    for (int i = 0; i < 4; i++) { st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; st[i].pName = "main"; }
    st[nst].stage = VK_SHADER_STAGE_VERTEX_BIT; st[nst++].module = vs->mod;
    if (p->tcs) { st[nst].stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT; st[nst++].module = p->tcs->mod; st[nst].stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT; st[nst++].module = p->tes->mod; }
    if (fs) { st[nst].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[nst++].module = fs_stub(fs->mod, fs->nsmp ? (int)fs->smp[0].binding : -1); }
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = p->tcs ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : k->topo_class == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : k->topo_class == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    /* [witchtime] the tessellator's domain origin as in OpenGL (the back end flips the viewport the OpenGL way), so GL_CCW keeps its meaning */
    VkPipelineTessellationDomainOriginStateCreateInfo tdo = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO, NULL, VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT};
    VkPipelineTessellationStateCreateInfo ts = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, &tdo, 0, p->patch ? p->patch : 1};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
    pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = D.has_eds3 ? VK_POLYGON_MODE_FILL : k->poly == 0 ? VK_POLYGON_MODE_POINT : k->poly == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; rs.depthClampEnable = k->dclamp; rs.lineWidth = 1.0f;
    if (D.has_pv) rs.pNext = &pv;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkSampleMask smask = D.has_eds3 ? 0xffffffffu : k->sample_mask;
    ms.rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1); ms.alphaToCoverageEnable = k->a2c; ms.pSampleMask = &smask;
    if (k->sshade == 1 && D.f2.features.sampleRateShading) { ms.sampleShadingEnable = VK_TRUE; ms.minSampleShading = 1.0f; }
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkPipelineColorBlendAttachmentState ba[8];
    memset(ba, 0, sizeof ba);
    for (int i = 0; i < k->ncolor; i++) {
        const uint8_t *b = k->blend[i];
        ba[i].blendEnable = k->blend_on >> i & 1; ba[i].colorWriteMask = D.has_eds3 ? 15 : (k->chanmask >> (i * 4)) & 15;
        ba[i].srcColorBlendFactor = blend_factor(b[0]); ba[i].dstColorBlendFactor = blend_factor(b[1]); ba[i].srcAlphaBlendFactor = blend_factor(b[2]); ba[i].dstAlphaBlendFactor = blend_factor(b[3]);
        ba[i].colorBlendOp = blend_op(b[4]); ba[i].alphaBlendOp = blend_op(b[5]);
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = k->ncolor; cb.pAttachments = ba;
    if (k->logic != 3 && D.f2.features.logicOp) { cb.logicOpEnable = VK_TRUE; cb.logicOp = (VkLogicOp)(k->logic & 15); }
    VkDynamicState dyn[32] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
        VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    uint32_t ndyn = D.has_vids ? 20 : 19;          /* finding 116: without the extension the vertex input is in the pipeline (the last entry is left out) */
    if (D.has_eds3) {
        dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_POLYGON_MODE_EXT;
        if (D.dyn_a2c) dyn[ndyn++] = VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT;      /* [issue 50] else static, from the key */
        dyn[ndyn++] = VK_DYNAMIC_STATE_SAMPLE_MASK_EXT;
        if (D.f2.features.depthClamp) dyn[ndyn++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
    }
    ndyn += dyn_depth_bounds(dyn + ndyn);
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = ndyn; dy.pDynamicStates = dyn;
    VkPipelineVertexInputStateCreateInfo vi;
    VkVertexInputBindingDescription vib[17];
    VkVertexInputAttributeDescription via[16];
    VkPipelineVertexInputDivisorStateCreateInfoEXT vdv;
    VkVertexInputBindingDivisorDescriptionEXT vdd[17];
    if (!D.has_vids) vlay_state(pkey_vlay(k), &vi, vib, via, &vdv, vdd);
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkFormat cf[8];
    for (int i = 0; i < 8; i++) cf[i] = (VkFormat)k->cfmt[i];
    ri.colorAttachmentCount = k->ncolor; ri.pColorAttachmentFormats = cf;
    if (fmt_aspect((VkFormat)k->dfmt) & VK_IMAGE_ASPECT_DEPTH_BIT) ri.depthAttachmentFormat = (VkFormat)k->dfmt;
    if (k->dfmt && (fmt_aspect((VkFormat)k->dfmt) & VK_IMAGE_ASPECT_STENCIL_BIT)) ri.stencilAttachmentFormat = (VkFormat)k->dfmt;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    if (D.use_rp) {
        RpKey rk;
        memset(&rk, 0, sizeof rk);
        rk.ncolor = k->ncolor; rk.dfmt = k->dfmt; rk.samples = k->samples ? k->samples : 1;
        for (int i = 0; i < k->ncolor && i < 8; i++) rk.cfmt[i] = k->cfmt[i];
        gi.renderPass = rp_get(&rk);
    } else gi.pNext = &ri;
    gi.stageCount = nst; gi.pStages = st; gi.pTessellationState = p->tcs ? &ts : NULL; gi.pInputAssemblyState = &ia; gi.pViewportState = &vp; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds; gi.pColorBlendState = &cb; gi.pDynamicState = &dy; gi.layout = p->layout;
    if (!D.has_vids) gi.pVertexInputState = &vi;
    FbRec fb = {0, 0}, fb_st[4] = {{0, 0}};
    FbInfo fbi = {(VkStructureType)1000192000, gi.pNext, &fb, nst, fb_st};
    gi.pNext = &fbi;
    static volatile LONG nfail;
    uint64_t pk = pipe_cpf_key(p, 0), sk = fs ? fs->h : vs->h;      /* [issue 368] a fault here is put on the stage too: its other pipelines are not asked again in this run */
    int listed = cpf_count(pk) >= 2;
    LONG64 t_mk = tk();
    VkResult r = fail_test("WT_VK_FAILPIPE", &nfail) ? VK_ERROR_INITIALIZATION_FAILED : cpf_count(sk) >= 2 ? VK_CPF_FAULT : cpf_make(1, pk, &gi, &p->p);
    if (r == VK_CPF_FAULT && !listed && cpf_count(sk) < 2) cpf_note(sk, 0);
    if (r == VK_SUCCESS) pc_dirty_note(pk, &fb, t_mk);      /* warm pipelines too: they exist to fill the cache */
    if (p->warm) {                                 /* [witchtime] warm_main: made for the driver's cache of compiled stages only */
        if (r == VK_SUCCESS) vkDestroyPipeline(V.device, p->p, NULL); else g_warm_fail++;
        vkDestroyPipelineLayout(V.device, p->layout, NULL);
        for (int i = 0; i < 2; i++) vkDestroyDescriptorSetLayout(V.device, p->dl[i], NULL);
        return 0;
    }
    if (r != VK_SUCCESS) {                         /* finding 120: no pipeline: its draws are left out (pipe_get's callers), the game goes on */
        p->p = VK_NULL_HANDLE;
        InterlockedIncrement64(&g_fail_pipe);
        fail_note("A WHOLE PIPELINE", vs, fs, !fs, r, "the draws with it are left out");
    }
    InterlockedIncrement64(&R.pipelines);
    EnterCriticalSection(&g_sh_lock);
    p->state = 2;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); return (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart; }
}
/* ..\cache\vk\pipes.bin: every pipeline key a draw on this PC ever USED, with its stages named by their variant hashes.
 * Read at start by the workers. A predicted pipeline is written here only when a draw uses it. */
typedef struct { uint32_t magic, compute; uint64_t vs_h, fs_h; PKey k; } PipeRec;
#define PIPEREC_MAGIC (0x31455049u + MX_VK_VERSION)
/* [witchtime] MxIn.cb_ubo: a graphics record names stages whose blocks are uniform (or storage) blocks, which the other mode's
 * layout does not take (VUID-07990 at start); without WT_VK_CBUBO=1 the magic is the one it always was */
static uint32_t piperec_magic(uint32_t compute) { return PIPEREC_MAGIC ^ (D.cb_ubo && !compute ? 0x80000000u : 0u); }
static void piperec_append(const PKey *k, VStage *vs, VStage *fs, int compute) {
    PipeRec r;
    memset(&r, 0, sizeof r);
    r.magic = piperec_magic((uint32_t)compute); r.compute = (uint32_t)compute; r.vs_h = vs->h; r.fs_h = fs ? fs->h : 0;
    if (k) { r.k = *k; r.k.vs = r.k.fs = 0; }
    FILE *fp = fopen(vkc_file(rt16_on() ? "pipes16.bin" : "pipes.bin"), "ab");      /* [witchtime] from Moon River #152: the 16-bit targets' keys of their own (color_depth = 16) */
    if (fp) { fwrite(&r, 1, sizeof r, fp); fclose(fp); }
}

/* ---- prediction: pass signatures seen so far, and the stage pairs the game handed over */
typedef struct { PKey k; int uses; } Sig;          /* k with vs = fs = 0, triangles, no sample shading */
typedef struct PairRec { VStage *vs, *fs; uint8_t drawn, npred, sshade; int16_t cont; uint64_t sigs, used; struct PairRec *next, *all; } PairRec;      /* cont: 1 + index of the shader container the pair was found in (session 6), used: the pass signatures draws used it with */
static Sig g_sig[64];
static int g_nsig, g_predict;
static PairRec *g_pair_tab[1024], *g_pair_all;
static PairRec *pair_get(VStage *vs, VStage *fs) {                 /* g_sh_lock held */
    unsigned h = (vs->id * 2654435761u ^ (fs ? fs->id * 40503u : 0)) & 1023;
    PairRec *r;
    for (r = g_pair_tab[h]; r; r = r->next) if (r->vs == vs && r->fs == fs) return r;
    r = calloc(1, sizeof *r);
    r->vs = vs; r->fs = fs; r->next = g_pair_tab[h]; g_pair_tab[h] = r; r->all = g_pair_all; g_pair_all = r;
    return r;
}
static int sig_note(const PKey *k, int *idx) {     /* g_sh_lock held: the index of the signature when it is NEW, else -1; *idx: its index either way (-1: table full) */
    PKey s = *k;
    s.vs = s.fs = 0; s.topo_class = 2; s.sshade = 0;
    pkey_vlay_set(&s, 0);                          /* finding 116: a prediction takes the layout of its own vertex stage */
    for (int i = 0; i < g_nsig; i++) if (!memcmp(&g_sig[i].k, &s, sizeof s)) { g_sig[i].uses++; *idx = i; return -1; }
    *idx = -1;
    if (g_nsig == 64) return -1;
    g_sig[g_nsig].k = s; g_sig[g_nsig].uses = 1;
    *idx = g_nsig;
    return g_nsig++;
}
static void cont_learn(PairRec *pr);
static void gpl_shared_vs(VStage *vs);
/* ---- the job queue of the workers */
typedef struct Job { struct Job *next; int kind, sshade, cont, has[3], prep, dat; /* prep (session 10): a variation of the preparation (queue g_pq); dat: a stage of B3's shader archives (dat_walk) */ Pipe *pipe; VStage *lvs, *lfs; /* kind 5 (session 9): the pair library of these two stages */ PKey k; uint32_t key0[4], key1[4]; SSrc src[3]; uint64_t cbase, csize, cobase; /* kind 4 (session 7): a copy of a container to walk, its size, the address it was copied from */ uint8_t data[1]; } Job;      /* kind: 0 a program handed over, 1 one pipeline, 2 the stages and the pipeline of a draw the look-ahead met */
static Job *g_jq_head, *g_jq_tail, *g_bq_head, *g_bq_tail;      /* g_bq: the background queue (container scan, session 6): taken only when g_jq is empty */
static LONG64 g_jq_queued, g_jq_done, g_bq_queued, g_bq_done;
/* Session 10, the PREPARATION queue: every variation of every container of the game's data (prep_main, end of this file).
 * A worker takes from it only when the two queues above are empty, so whatever the game itself hands over or announces
 * (a fight's containers, at its loading screen) always goes first; nobody waits for this queue (not the barrier, not a
 * caller of nvnProgramSetShaders). */
static Job *g_pq_head, *g_pq_tail;
static LONG64 g_pq_queued, g_pq_done, g_pq_running;
static int g_prep_state, g_prep_fight_cap = 0 /* run s10n2: 4 workers at the lowest priority compiling libraries during the fight = 35 frames per second (the render thread in "present": the driver), so the preparation PAUSES near a fight */, g_prep_cap = 8, g_prep_keep = 0;     /* state: 0 not started, 1 running, 2 finished, 3 no container source, 4 done by an earlier run; caps: workers on this queue at a time (in a fight / otherwise: the others stay free, at normal priority, for what the game hands over; run s10n1 had all 16 on it at low priority on a busy PC and the game's own programs waited 101 s); keep: the first n containers are made INTO MEMORY (stage + library stay), the rest into the cache only */
static int rs_pre_idle(void) { return g_jq_queued == g_jq_done && g_pq_queued == g_pq_done && g_prep_state != 1 && !fight_recent(); }      /* [witchtime] rs_pre_thread */
static HANDLE g_prep_thread;
static LONG64 g_pk_queued, g_pk_done, g_bar_keep_n, g_bar_keep_tk;      /* the jobs of the containers made into memory (prep == 1) */
static volatile LONG g_prep_urgent;                /* a loading screen waits for them: every worker, normal priority */
static LONG64 g_prep_t0, g_prep_t1, g_prep_vars, g_prep_fight_frames, g_boosts;
static int g_prep_nfiles, g_prep_read, g_prep_bad;
static volatile int g_prep_marked, g_prep_frag_only;
static void prep_start(void);
static void prep_line(const char *what);
static void job_push_prep(Job *j) {                /* g_sh_lock held; j->prep set by the caller: 1 into memory, 2 into the cache only */
    j->next = NULL;
    if (j->prep == 1) g_pk_queued++;
    if (g_pq_tail) g_pq_tail->next = j; else g_pq_head = j;
    g_pq_tail = j; g_pq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_push_bg(Job *j) {                  /* g_sh_lock held */
    j->next = NULL;
    if (g_bq_tail) g_bq_tail->next = j; else g_bq_head = j;
    g_bq_tail = j; g_bq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_push_front(Job *j);
static void job_copy_src(Job *j, uint8_t **d, int i, const SSrc *s);
static void skip_queue_stage(const SSrc *src, const uint32_t *key, uint32_t fo) {      /* render thread, no lock held: the stage a skipped draw needs, to the front of the workers' queue (once) */
    static uint64_t asked[2048]; static int nasked;
    uint64_t id = fnv(fnv(ssrc_hb(src), key, 16), &fo, 4) ^ (uint64_t)src->stage;
    for (int i = 0; i < nasked; i++) if (asked[i] == id) return;
    if (nasked < 2048) asked[nasked++] = id;
    Job *j = calloc(1, sizeof *j + (size_t)src->code_len + src->cdata_size + 16);
    uint8_t *d = j->data;
    j->kind = 7; j->sshade = (int)fo; memcpy(j->key1, key, 16);
    job_copy_src(j, &d, 1, src);
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    LeaveCriticalSection(&g_sh_lock);
}
static void gpl_opt_push(Pipe *p) { Job *j = calloc(1, sizeof *j); j->kind = 6; j->pipe = p; g_gpl_opt_q++; job_push_bg(j); }
static int g_m4_on, g_m4_quit, g_scan_on, g_m4_force_gfx;
static LONG64 g_m4_gfx_skipped;
static LONG64 g_scan_jobs, g_scan_pipes, g_cs_pairs;
static volatile LONG g_in_fight;
static struct { int w, h, ncol, cf, df, lv; long long n, fight, first; } g_rtlog[256];      /* WT_VK_RTLOG=1: render-target sizes (nvn_vk_draw.c, where a pass begins) */
static int g_rtlog_n;
static int g_ncont, g_cscan, g_cscan_log, g_cpredict;     /* the container scan (end of this file) */
static LONG64 g_cs_scans, g_cs_vars, g_cs_jobs, g_cs_tk, g_cs_pred, g_cs_bytes;
static LONG64 g_cs_neg_hit, g_cs_neg_ext, g_cs_search, g_cs_gaveup;      /* session 8: the container search's negative intervals and time budget */
static uint64_t g_cscan_reach = 64, g_cscan_step = 0x1000;    /* MB searched below a control section for the header of its container, and the alignment a header is looked for at (WT_VK_CSCAN_STEP) */
static void job_push(Job *j) {                     /* g_sh_lock held */
    j->next = NULL;
    if (g_jq_tail) g_jq_tail->next = j; else g_jq_head = j;
    g_jq_tail = j; g_jq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_push_front(Job *j) {               /* g_sh_lock held: needed by the batch about to be replayed */
    j->next = g_jq_head;
    g_jq_head = j;
    if (!g_jq_tail) g_jq_tail = j;
    g_jq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_copy_src(Job *j, uint8_t **d, int i, const SSrc *s) {
    j->has[i] = 1; j->src[i] = *s;
    memcpy(*d, s->code, (size_t)s->code_len); j->src[i].code = *d; *d += (s->code_len + 7) & ~7;
    if (s->cdata) { memcpy(*d, s->cdata, s->cdata_size); j->src[i].cdata = *d; *d += (s->cdata_size + 7) & ~7u; }
}
/* g_sh_lock held: queues the pipeline of this pair for signature i, unless the pair was already drawn, has had its three
 * predictions, or the pipeline exists. */
static void predict_pair(PairRec *pr, int i) {
    if (pr->drawn || pr->npred >= 3 || (pr->sigs >> i & 1)) return;
    if (!D.has_vids && !pr->vs->vlay) return;      /* finding 116: the vertex stage was never drawn: its layout is not known yet */
    PKey k = g_sig[i].k;
    k.vs = pr->vs->id; k.fs = pr->fs ? pr->fs->id : 0; k.sshade = pr->fs ? pr->sshade : 0;
    if (!D.has_vids) pkey_vlay_set(&k, pr->vs->vlay);
    uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
    pr->sigs |= 1ull << i;
    if (pipe_find(&k, h)) return;
    pr->npred++;
    Job *j = calloc(1, sizeof *j);
    j->kind = 1; j->pipe = pipe_new(&k, pr->vs, pr->fs, h, 0); j->pipe->predicted = 1;
    g_pred_made++;
    job_push(j);
}
/* [witchtime] warm_main's thread: one pipeline with the fragment stage, made and destroyed. */
/* The passes a fragment stage is compiled for, most used first: what B3 draws with on this driver (704 pipelines of two
 * hours of play: these five are 529 of them). The first two give Metal the two texts of a stage (with its colour
 * output, without); the others cost only Metal's code generation, which is made anew for another attachment format,
 * blend state or write mask. Formats: 122 = B10G11R11 float, 130 = D32 float + S8. */
static const struct { uint8_t ncolor, blend_on, blend[6]; uint32_t chanmask; } g_warm_pass[] = {
    {1, 0, {2, 1, 2, 1, 1, 1}, 0xf},               /* opaque */
    {0, 0, {2, 1, 2, 1, 1, 1}, 0},                 /* depth only */
    {1, 1, {5, 6, 2, 2, 1, 5}, 0xf},               /* blended: source alpha, one minus source alpha */
    {1, 0, {2, 1, 2, 1, 1, 1}, 0x7},               /* opaque, alpha not written */
    {1, 1, {5, 2, 2, 2, 1, 5}, 0xf},               /* added: source alpha, one */
};
#define WARM_NPASS ((int)(sizeof g_warm_pass / sizeof g_warm_pass[0]))
static void pipe_warm(VStage *fs, int pass) {
    static Pipe p;
    VStage *vs = NULL;
    for (int i = 0; i < g_warm_nvs; i++) if (g_warm_vs[i]->out_attr == fs->in_attr) vs = g_warm_vs[i];
    if (!vs) {                                     /* the vertex stage that writes exactly what this stage reads (all of them vec4, as mx_translate declares them) */
        char src[2600], *d = src;
        uint64_t h;
        if (g_warm_nvs == 256) { g_warm_fail++; return; }
        d += sprintf(d, "#version 450\n");
        for (unsigned n = 0; n < 32; n++) if (fs->in_attr >> n & 1) d += sprintf(d, "layout(location = %u) out vec4 out_attr%u;\n", n, n);
        d += sprintf(d, "void main() {\n    gl_Position = vec4(0.0);\n");
        for (unsigned n = 0; n < 32; n++) if (fs->in_attr >> n & 1) d += sprintf(d, "    out_attr%u = vec4(0.0);\n", n);
        sprintf(d, "}\n");
        vs = calloc(1, sizeof *vs);
        vs->out_attr = fs->in_attr; vs->ok = 1; vs->state = 2;
        vs->mod = module_from_glsl(0, src, "the vertex stage of a compile made ahead", &h);
        if (!vs->mod) { free(vs); g_warm_fail++; return; }
        g_warm_vs[g_warm_nvs++] = vs;
    }
    memset(&p, 0, sizeof p);
    PKey *k = &p.k;
    k->ncolor = g_warm_pass[pass].ncolor; if (k->ncolor) k->cfmt[0] = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    k->dfmt = VK_FORMAT_D32_SFLOAT_S8_UINT; k->samples = 1; k->poly = 2; k->logic = 3; k->sample_mask = 0xffffffffu; k->topo_class = 2;
    k->chanmask = g_warm_pass[pass].chanmask; k->blend_on = g_warm_pass[pass].blend_on;
    for (int i = 0; i < 8; i++) memcpy(k->blend[i], g_warm_pass[i ? 0 : pass].blend, 6);
    p.vs = vs; p.fs = fs; p.warm = 1;
    LONG64 t0 = tk();
    pipe_build(&p);
    g_warm_tk += tk() - t0; g_warm_n++;
}
static int warm_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static DWORD WINAPI warm_main(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    while (!g_m4_quit && g_prep_thread && g_prep_state != 2 && g_prep_state != 3) Sleep(500);      /* after the preparation: its records are what is compiled */
    char pat[300];
    WIN32_FIND_DATAA fd;
    uint64_t *vh = NULL;                           /* the variants of the fragment stage records */
    int n = 0, cap = 0;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk(), last = t0;
    snprintf(pat, sizeof pat, "%s/*.st", vkc_file("stage"));
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] != '1' || fd.cFileName[1] != '_') continue;
            if (n == cap) vh = realloc(vh, (size_t)(cap = cap ? cap * 2 : 4096) * sizeof *vh);
            vh[n++] = strtoull(fd.cFileName + 2, NULL, 16);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(vh, (size_t)n, sizeof *vh, warm_cmp);    /* the same order in every run: one that was cut short finds its first part in Metal's cache */
    g_warm_total = (LONG64)WARM_NPASS * n;
    printf("nvn_vk_warm: %d fragment stages of the cache are compiled by Metal now, each for the %d passes most used, one at a time, while the game runs (a first use of one not yet done holds its frame as before)\n", n, WARM_NPASS);
    for (LONG64 i = 0; i < g_warm_total && !g_m4_quit; i++) {      /* every stage for the first pass, then every stage for the second ... */
        int pass = (int)(i / n);
        uint64_t h1 = vh[i % n];
        StageRec r;
        VkShaderModule mod;
        VStage *v, t;
        EnterCriticalSection(&g_sh_lock);
        for (v = g_vh[h1 & 4095]; v; v = v->next_h) if (v->h == h1 && v->stage == 1) break;
        LeaveCriticalSection(&g_sh_lock);
        if (v && v->warm && !pass) { g_warm_skip++; continue; }      /* a pipeline of the game was made with it (for which pass is not known: the later rounds take every stage) */
        if (!stage_rec_read(1, h1, &r) || !(mod = module_from_spv(r.spv))) { g_warm_fail++; continue; }
        memset(&t, 0, sizeof t);
        vstage_from_rec(&t, &r, h1, mod);
        t.stage = 1; t.state = 2;
        pipe_warm(&t, pass);
        vkDestroyShaderModule(V.device, mod, NULL);
        if (tk() - last > 60 * fq.QuadPart) { last = tk(); printf("nvn_vk_warm: %lld of %lld compiles (%.0f s)\n", (long long)i + 1, (long long)g_warm_total, (double)(last - t0) / (double)fq.QuadPart); }
    }
    if (!g_m4_quit) {
        FILE *fp = fopen(g_warm_marker, "wb");
        if (fp) { fprintf(fp, "%d fragment stages\n", n); fclose(fp); }
        printf("nvn_vk_warm: FINISHED: %lld compiles in %.0f s (%lld left out: a pipeline of the game had them compiled; %lld the driver refused or without their files); marker %s\n",
               (long long)g_warm_n, (double)(tk() - t0) / (double)fq.QuadPart, (long long)g_warm_skip, (long long)g_warm_fail, g_warm_marker);
    }
    free(vh);
    return 0;
}
static void warm_start(void) {                     /* after prep_start */
#ifdef __APPLE__
    char os[64] = "";
    size_t len = sizeof os - 1;
    int sysctlbyname(const char *, void *, size_t *, void *, size_t);
    g_warm = !D.has_gpl && !(getenv("WT_VK_WARM") && !atoi(getenv("WT_VK_WARM")));
    if (sysctlbyname("kern.osversion", os, &len, NULL, 0) != 0) os[0] = 0;      /* Metal empties its cache when the system is updated */
#else
    const char *os = "";
    g_warm = !D.has_gpl && getenv("WT_VK_WARM") && atoi(getenv("WT_VK_WARM"));
#endif
    if (!g_warm) return;
    snprintf(g_warm_marker, sizeof g_warm_marker, "%s/compiled4_v%u_s%d_%s_%04x_%04x_%08x.txt", vkc_dir(), MX_VK_VERSION, RS_ON ? 3 : 0, os, (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
    if (GetFileAttributesA(g_warm_marker) != INVALID_FILE_ATTRIBUTES && !(getenv("WT_VK_WARM") && atoi(getenv("WT_VK_WARM")) == 2)) {
        printf("nvn_vk_warm: the fragment stages of the cache were compiled by Metal in an earlier run (%s; WT_VK_WARM=2 does it again)\n", g_warm_marker);
        return;
    }
    g_warm_thread = CreateThread(NULL, 8 << 20, warm_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);      /* [issue 368] 8 MB, as pw_main's */
}
/* Render thread, at a draw: the pipeline of the key; made here, or waited for, when it is not ready (the frame is late). */
/* [witchtime] Tessellated pipelines (B3: 29 control / evaluation pairs): made whole (no libraries) on the render thread at their
 * first draw and kept here, keyed by the draw's key, the two stages and the patch size; not in g_pipes, pipes.bin or the workers'
 * queues. shortcut: made at the draw (a hitch the first time; the driver's pipeline cache keeps it for the next run); upgrade to
 * the workers and pipes.bin if a game tessellates much more. */
static Pipe *g_tpipes[64];
static Pipe *tess_pipe_get(const PKey *k, VStage *vs, VStage *tcs, VStage *tes, VStage *fs, uint32_t patch) {
    uint64_t h = fnv(fnv(fnv(0xcbf29ce484222325ULL, k, sizeof *k), &tcs->id, sizeof tcs->id), &tes->id, sizeof tes->id) ^ patch;
    for (Pipe *p = g_tpipes[h & 63]; p; p = p->next) if (p->tcs == tcs && p->tes == tes && p->patch == patch && p->fs == fs && p->vs == vs && !memcmp(&p->k, k, sizeof *k)) return p;
    Pipe *p = calloc(1, sizeof *p);
    p->k = *k; p->vs = vs; p->fs = fs; p->tcs = tcs; p->tes = tes; p->patch = patch; p->state = 1;
    LONG64 t0 = tk();
    pipe_build(p);
    hold_note(H_PIPE_DRAW, tk() - t0);
    p->next = g_tpipes[h & 63]; g_tpipes[h & 63] = p;
    return p;
}
static Pipe *pipe_get(const PKey *k, VStage *vs, VStage *fs) {
    /* [Recomps#1] finding 93 + render-thread direct-mapped cache: hits skip byte-wise FNV and g_sh_lock
     * even when alternating between pipelines within a pass (render thread only; pipelines live until shutdown). */
    static Pipe *last, *rt_cache[512];
    if (last && last->state == 2 && last->used && !memcmp(&last->k, k, sizeof *k)) return last;
    uint64_t rh = 0xcbf29ce484222325ULL;
    {   const uint8_t *kp = (const uint8_t *)k;
        size_t i = 0;
        for (; i + 8 <= sizeof *k; i += 8) { uint64_t w; memcpy(&w, kp + i, 8); rh = (rh ^ w) * 0x9E3779B97F4A7C15ull; rh ^= rh >> 29; }
        for (; i < sizeof *k; i++) rh = (rh ^ kp[i]) * 0x100000001B3ULL;
    }
    unsigned rslot = (unsigned)(rh >> 23) & 511;
    Pipe *rc = rt_cache[rslot];
    if (rc && rc->state == 2 && rc->used && !memcmp(&rc->k, k, sizeof *k)) { last = rc; return rc; }
    uint64_t h = fnv(0xcbf29ce484222325ULL, k, sizeof *k);
    int mine = 0, waited = 0;
    LONG64 t0 = 0;
    EnterCriticalSection(&g_sh_lock);
    Pipe *p = pipe_find(k, h);
    int was_queued = 0;
    if (skip_active() && !(p && p->state == 2)) {  /* shader_wait = skip: a pipeline that is not there is made by a worker; ready stage libraries are linked here (microseconds) */
        int dc = !D.has_eds3 && k->dclamp && D.f2.features.depthClamp;
        int libs_ready = D.has_gpl && gpl_sep() && !k->sshade && (D.has_eds3 || k->poly == 2) && (fs ? vs->lib_state[dc] == 2 && fs->lib_state[0] == 2 : vs->lib2_state[dc] == 2);
        if (!(libs_ready && (!p || p->state == 0))) {
            if (!p) { Job *j = calloc(1, sizeof *j); j->kind = 1; j->pipe = pipe_new(k, vs, fs, h, 0); job_push_front(j); }
            LeaveCriticalSection(&g_sh_lock);
            skip_note(1, vs->hb, fs ? fs->hb : 0);
            return NULL;
        }
    }
    if (!p) { p = pipe_new(k, vs, fs, h, 1); mine = 1; }
    else if (p->state == 0) { p->state = 1; mine = 1; was_queued = 1; }          /* queued, no worker has begun: made here rather than waited for behind the queue */
    else if (p->state == 1) { waited = 1; t0 = tk(); while (p->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); }
    if (!p->used) {
        int idx, i = sig_note(k, &idx);
        PairRec *pr0 = pair_get(vs, fs);
        pr0->drawn = 1;
        if (idx >= 0) { pr0->used |= 1ull << idx; cont_learn(pr0); }
        if (i >= 0) g_fu_fr_newsig++;
        if (D.has_gpl && !gpl_sep() && fs && fs->fragonly) gpl_shared_vs(vs);
        if (i >= 0 && g_predict) for (PairRec *pr = g_pair_all; pr; pr = pr->all) predict_pair(pr, i);      /* a pass signature never seen: the pairs not yet drawn get it now, on the workers */
    }
    LeaveCriticalSection(&g_sh_lock);
    if (waited) {
        LONG64 dt = tk() - t0; hold_note(H_PIPE_WAIT, dt); g_tm[5] += dt;
        /* session 11: the line session 10 lacked (its "0 holds in fight frames" could not see these) */
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); printf("nvn_vk_hold: frame %lld (%s): PIPELINE waited for (a worker was making it), %.2f ms: vertex code %016llx (key %x %x %x %x, forced outputs %x), fragment code %016llx, topology class %d, %d colour (format %d), depth %d; made %s\n",
                                 (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight", (double)dt * 1000.0 / (double)fq.QuadPart, (unsigned long long)vs->hb, vs->key[0], vs->key[1], vs->key[2], vs->key[3], vs->fo, (unsigned long long)(fs ? fs->hb : 0),
                                 k->topo_class, k->ncolor, k->cfmt[0], k->dfmt, !D.has_gpl ? "whole (no libraries)" : p->lib_how == 0 ? "by a link of ready stage libraries" : "with a library compiled for it"); }
    }
    if (mine) {
        t0 = tk();
        g_render_tid = GetCurrentThreadId();
        double ms = pipe_build(p);
        LONG64 dt = tk() - t0;
        g_tm[5] += dt;
        if (!(D.has_gpl && p->lib_how == 0)) { hold_note(H_PIPE_DRAW, dt); g_pipe_miss++; }      /* session 9: a link of ready libraries is not a hold (counted on its own: "linked at a draw") */
        if (holdlog_on() && !(D.has_gpl && p->lib_how == 0)) printf("nvn_vk_hold: frame %lld (%s): PIPELINE made at the draw, %.2f ms: vertex code %016llx (variant key %x %x %x %x, forced outputs %x), fragment code %016llx, topology class %d, %d colour (format %d), depth %d, samples %d; it was %s\n",
                                 (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight", ms, (unsigned long long)vs->hb, vs->key[0], vs->key[1], vs->key[2], vs->key[3], vs->fo, (unsigned long long)(fs ? fs->hb : 0),
                                 k->topo_class, k->ncolor, k->cfmt[0], k->dfmt, k->samples, was_queued ? "queued for a worker that had not begun" : "not known to anyone (no record, no prediction)");
        if (D.debug) printf("nvn_vk: pipeline made at a draw (%lld): stages %u/%u, class %d, %d colour (format %d), depth %d, samples %d: %.1f ms\n", (long long)g_pipe_miss, k->vs, k->fs, k->topo_class, k->ncolor, k->cfmt[0], k->dfmt, k->samples, ms);
    }
    if (!p->used) {
        p->used = 1;
        g_fu_fr_n++; if (mine) { if (D.has_gpl && p->lib_how == 0) g_fu_fr_linked++; else g_fu_fr_made++; g_fu_fr_tk += tk() - t0; } if (waited) g_fu_fr_made++;      /* round 16, WT_VK_FIRSTLOG: first draws of a pipeline (pair + pass signature) per frame */
        if (p->predicted && !mine) g_pred_used++;
        if (!p->recorded) { piperec_append(k, vs, fs, 0); p->recorded = 1; }
    }
    last = p;
    if (p->state == 2 && p->used) rt_cache[rslot] = p;
    return p;
}
/* Any thread: the compute pipeline of a stage. Returns 1 when this call made it, 2 when it waited for another thread, 0 when it was there. */
static int compute_pipe_ensure(VStage *v) {
    int how = 0;
    if (v->cp_state == 2) return 0;
    EnterCriticalSection(&g_sh_lock);
    if (v->cp_state == 0) { v->cp_state = 1; how = 1; }
    else if (v->cp_state == 1) { how = 2; while (v->cp_state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); }
    LeaveCriticalSection(&g_sh_lock);
    if (how == 1) {
        compute_pipe_make(v);
        EnterCriticalSection(&g_sh_lock);
        v->cp_state = 2;
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
    }
    return how;
}
/* [issue 368] Intel's Windows driver 101.6881 (UHD 8086:9a78) faults inside vkCreateComputePipelines on one valid stage
 * (the game's TilebasedFowardPlus.cso, made at boot and never seen dispatched); other Switch ports crashed the same way on Intel
 * in vkCreateShaderModule and vkCreateGraphicsPipelines. Every driver call that compiles the game's shader code goes through
 * cpf_make: a fault inside it is caught (hostrt.c host_fault_hook), the call fails as the driver refusing it would (a compute
 * stage's dispatches skipped, a module as if glslang had rejected its text, a library's pipelines made whole, a pipeline's draws
 * left out), it is not asked of the driver again in that run, and its key (compute: the variant, module: the SPIR-V, stage
 * library: the variant, pair library and pipeline: below) is added to <cache>/driver_faults_<vendor>_<device>_<driver>.txt.
 * Listed once: a pipeline is made without the driver's optimisation and without the pipeline cache, a module is not made;
 * listed twice or more: not made. A whole pipeline's fault also lists its fragment stage (its vertex stage when it has none),
 * and a whole pipeline is not made while that stage counts twice, so a stage the driver faults on costs one fault per run,
 * not one per pipeline (a stage library's fault, under the same key, stops its whole pipelines the same way). A fault in a call that used the pipeline cache keeps the cache (and with it the
 * preparation's marker) from being saved in that run, as the driver may have left it half-written. Locks the driver held at
 * the fault stay held: a freeze after a caught fault would be that. WT_VK_TEST_CPFAULT=<key hex>: TEST ONLY, a fault in place
 * of that key's call (checks this path on any GPU). */
static char g_cpf_path[260];
static uint64_t g_cpf_h[64];
static int g_cpf_n[64];
static volatile LONG g_cpf_cnt;
static volatile LONG g_cpf_now;                    /* faults caught in this run in a call that used the pipeline cache */
#include <setjmp.h>
#ifdef _WIN32                                      /* no frame: the CRT's longjmp restores the registers (xmm6-15 too) without unwinding through the
                                                    * driver's frames; __builtin_setjmp lands with rbp 0x80 off on Win64 (clang 23) */
static _Thread_local jmp_buf t_cpf_jb;
#define CPF_SETJMP() _setjmp(t_cpf_jb, NULL)
#define CPF_LONGJMP() longjmp(t_cpf_jb, 1)
#else                                              /* out of the SIGSEGV handler; the saved mask comes back (macOS ww_signal has no SA_NODEFER); SIGBUS/SIGILL/SIGFPE are not caught */
static _Thread_local sigjmp_buf t_cpf_jb;
#define CPF_SETJMP() sigsetjmp(t_cpf_jb, 1)
#define CPF_LONGJMP() siglongjmp(t_cpf_jb, 1)
#endif
static _Thread_local int t_cpf_in, t_cpf_kind;
static _Thread_local uint64_t t_cpf_h;
extern void (*host_fault_hook)(unsigned long code, const char *what);
static void cpf_hook(unsigned long code, const char *what) {
    static const char *const kind[3] = {"the pipeline of compute variant", "the graphics pipeline or library", "the shader module of SPIR-V"};
    if (!t_cpf_in) return;
#ifdef _WIN32
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_IN_PAGE_ERROR && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO) return;
#else
    (void)code;
#endif
    t_cpf_in = 0;
    printf("nvn_vk: %s came from inside the driver while it made %s %016llx: caught, that call fails\n", what, kind[t_cpf_kind], (unsigned long long)t_cpf_h);
    fflush(stdout);
    CPF_LONGJMP();
}
static void cpf_load(void) {                       /* at device creation, before the workers */
    /* [issue 448] AMD: a new name, as v0.24.0 to v1.2.0 listed every pipeline of its 2022 drivers for a fault of the runtime's own making */
    snprintf(g_cpf_path, sizeof g_cpf_path, "%s/driver_faults%s_%04x_%04x_%08x.txt", vkc_dir(), V.props.vendorID == 0x1002 ? "2" : "", (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
    FILE *f = fopen(g_cpf_path, "r");
    char line[64];
    while (f && fgets(line, sizeof line, f)) {
        uint64_t h = strtoull(line, NULL, 16);
        int i = 0;
        if (!h) continue;
        while (i < g_cpf_cnt && g_cpf_h[i] != h) i++;
        if (i == g_cpf_cnt) { if (i == 64) break; g_cpf_h[g_cpf_cnt++] = h; }
        g_cpf_n[i]++;
    }
    if (f) fclose(f);
    for (int i = 0; i < g_cpf_cnt; i++)
        printf("nvn_vk: driver call %016llx faulted in this driver %d time(s) before (%s): %s\n", (unsigned long long)g_cpf_h[i], g_cpf_n[i], g_cpf_path,
               g_cpf_n[i] >= 2 ? "not made" : "a pipeline is made without the driver's optimisation, a shader module not made");
    host_fault_hook = cpf_hook;
}
static int cpf_count(uint64_t h) { for (int i = 0; i < g_cpf_cnt; i++) if (g_cpf_h[i] == h) return g_cpf_n[i]; return 0; }
static void cpf_note(uint64_t h, int cached) {
    static SRWLOCK lk = SRWLOCK_INIT;
    int i = 0;
    if (cached) InterlockedIncrement(&g_cpf_now);
    AcquireSRWLockExclusive(&lk);
    FILE *f = fopen(g_cpf_path, "a");
    if (f) { fprintf(f, "%016llx\n", (unsigned long long)h); fclose(f); }
    while (i < g_cpf_cnt && g_cpf_h[i] != h) i++;  /* not asked of the driver again in this run (a module that faulted from its file is asked again from its text) */
    if (i < 64) { g_cpf_n[i] = 2; g_cpf_h[i] = h; if (i == g_cpf_cnt) InterlockedIncrement(&g_cpf_cnt); }
    ReleaseSRWLockExclusive(&lk);
}
/* kind 0 vkCreateComputePipelines, 1 vkCreateGraphicsPipelines, 2 vkCreateShaderModule; ci and out as that call takes them.
 * setjmp needs only a frame that stays live during the call: this one. */
static VkResult cpf_make(int kind, uint64_t key, void *ci, void *out) {
    static int test_on = -1;
    static uint64_t test_h;
    if (test_on < 0) { const char *e = getenv("WT_VK_TEST_CPFAULT"); test_h = e ? strtoull(e, NULL, 16) : 0; test_on = test_h != 0; }
    int n = cpf_count(key);
    VkPipelineCache pc = n || kind == 2 ? VK_NULL_HANDLE : g_pcache;
    if (n >= 2 || (n && kind == 2)) return VK_CPF_FAULT;
    if (n) ((VkComputePipelineCreateInfo *)ci)->flags |= VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT;      /* flags sit where they do in VkGraphicsPipelineCreateInfo; the optimiser is the usual culprit */
    t_cpf_h = key; t_cpf_kind = kind;
    if (CPF_SETJMP() != 0) { cpf_note(key, pc != VK_NULL_HANDLE); return VK_CPF_FAULT; }      /* cpf_hook: the driver faulted */
    t_cpf_in = 1;
    if (test_on && key == test_h) *(volatile int *)(uintptr_t)8 = 0;      /* WT_VK_TEST_CPFAULT */
    VkResult r = kind == 0 ? vkCreateComputePipelines(V.device, pc, 1, ci, NULL, out) : kind == 1 ? vkCreateGraphicsPipelines(V.device, pc, 1, ci, NULL, out) : vkCreateShaderModule(V.device, ci, NULL, out);
    t_cpf_in = 0;
    return r;
}

/* ---------------------------------------------------------------- the workers */
static HANDLE g_pw_thread[16], g_pw_gate;
/* Session 10: the render thread is about to wait for something a worker is making, and that worker may be a preparation
 * job at the lowest priority: every worker back to normal priority (each sets its own again at its next job). */
static int g_pw_nthread;
static void workers_boost(void) {
    if (g_offline || GetCurrentThreadId() != g_render_tid) return;
    for (int i = 0; i < g_pw_nthread; i++) if (g_pw_thread[i]) SetThreadPriority(g_pw_thread[i], THREAD_PRIORITY_NORMAL);
    g_boosts++;
}
static int g_pw_nthread, g_pw_n, g_pw_waited;
typedef struct { uint32_t magic, compute; uint64_t vs_h, fs_h; PKey k; } PipeRecIn;
static PipeRec *g_pw_rec;
static volatile LONG g_pw_next, g_pw_left;
static LONG64 g_pw_t0, g_pw_t1;
static char g_pcache_path[300];
static void vh_unlink(VStage *v) {                 /* g_sh_lock held */
    for (VStage **pp = &g_vh[v->h & 4095]; *pp; pp = &(*pp)->next_h)
        if (*pp == v) { *pp = v->next_h; return; }
}
static VStage *pw_stage(int s, uint64_t vh) {      /* no lock held: a variant named by pipes.bin, from its record */
    StageRec r;
    VkShaderModule mod = NULL;
    VStage *v;
    EnterCriticalSection(&g_sh_lock);
    for (;;) {
        for (v = g_vh[vh & 4095]; v; v = v->next_h) if (v->h == vh && v->stage == s) break;
        if (v) {
            if (v->state < 2) { WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); continue; }
            VStage *ret = v->ok ? v : NULL;
            LeaveCriticalSection(&g_sh_lock);
            return ret;
        }
        v = calloc(1, sizeof *v);
        v->h = vh; v->stage = s; v->state = 1;
        v->next_h = g_vh[vh & 4095]; g_vh[vh & 4095] = v;
        break;
    }
    LeaveCriticalSection(&g_sh_lock);
    int ok = stage_rec_read(s, vh, &r) && (mod = module_from_spv(r.spv)) != NULL;
    VStage *ret = NULL;
    VkShaderModule drop = NULL;
    EnterCriticalSection(&g_sh_lock);
    if (ok) {
        for (;;) {
            VStage *busy = NULL, *ex = vstage_find(r.hb, s, r.code_len, r.key, r.fo, &busy);
            if (!ex && busy) { while (busy->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); continue; }
            if (ex) {
                while (ex->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE);
                vh_unlink(v); free(v);
                drop = mod;
                ret = ex->ok ? ex : NULL;
            } else {
                v->id = ++g_vstage_ids;
                vstage_from_rec(v, &r, vh, mod);
                v->from_rec = 1;
                v->next = g_vstage[r.hb & 4095]; g_vstage[r.hb & 4095] = v;
                v->state = 2;
                InterlockedIncrement64(&R.modules); InterlockedIncrement64(&g_pw_stages);
                ret = v;
            }
            break;
        }
    } else {
        vh_unlink(v); free(v);
    }
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    if (drop) vkDestroyShaderModule(V.device, drop, NULL);
    return ret;
}
/* A worker that is about to make a vertex stage gives the fragment stage of the same program to another worker first
 * (kind 3), so that a program created in the middle of a fight costs the longer of the two stages, not their sum. */
static void spawn_stage(const SSrc *src, const uint32_t *key) {
    Job *j = calloc(1, sizeof *j + (size_t)src->code_len + src->cdata_size + 16);
    uint8_t *d = j->data;
    j->kind = 3; memcpy(j->key1, key, 16);
    job_copy_src(j, &d, 1, src);
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    LeaveCriticalSection(&g_sh_lock);
}
/* ---- Session 9: pairs nobody announces. A program without a vertex stage (session 8, WT_VK_FRAGONLY) is drawn with the
 * vertex stage of ANOTHER program, so its pair is only known at the draw. The vertex stages used that way are few (one
 * screen-quad stage made 13 of the 26 unknown pipelines of run s8n1): every vertex stage ever drawn with such a fragment
 * stage is remembered ("shared"), and the pair library of shared vertex stage x fragment stage without a program of its own
 * is made by the workers (background queue) as soon as both are known. */
static VStage *g_fo[8192], *g_shvs[64];
static int g_nfo, g_nshvs;
static LONG64 g_gpl_cross;
/* WT_VK_GPL_CROSS: 0 no such pairs are made ahead; 1 (default) only where the fragment stage reads EXACTLY what the vertex
 * stage writes; 2 wherever the draw would take this vertex variant (run s9gn1: 3,906 such fragment stages x 21 shared vertex
 * stages = 37,059 libraries asked for, 17,693 compiled in 1,216 s of worker time: the workers were busy through the whole
 * fight and the run was WORSE than without libraries: 82 holds, 5.8 s). */
static int gpl_cross_mode(void) { static int m = -1; if (m < 0) m = getenv("WT_VK_GPL_CROSS") ? atoi(getenv("WT_VK_GPL_CROSS")) : 1; return m; }
static int gpl_pair_fits(const VStage *vs, const VStage *fs) {
    if (gpl_cross_mode() == 1) return !vs->fo && fs->in_attr == vs->out_attr;
    return (fs->in_attr & ~(vs->out_attr & ~vs->fo)) == vs->fo;      /* the draw takes the vertex variant whose forced outputs are exactly the fragment inputs the code does not write */
}
static void gpl_cross_push(VStage *vs, VStage *fs) {       /* g_sh_lock held */
    if (!gpl_cross_mode() || !gpl_pair_fits(vs, fs)) return;
    Job *j = calloc(1, sizeof *j);
    j->kind = 5; j->lvs = vs; j->lfs = fs;
    g_gpl_cross++;
    job_push_bg(j);
}
static void gpl_fo_made(VStage *v) {               /* a worker: the fragment stage of a program without a vertex stage is ready */
    if (!D.has_gpl) return;
    EnterCriticalSection(&g_sh_lock);
    if (!v->fragonly && g_nfo < 8192) { v->fragonly = 1; g_fo[g_nfo++] = v; for (int i = 0; i < g_nshvs; i++) gpl_cross_push(g_shvs[i], v); }
    LeaveCriticalSection(&g_sh_lock);
}
static void gpl_shared_vs(VStage *vs) {            /* g_sh_lock held, render thread: vs was drawn with a fragment stage of a program without a vertex stage */
    for (int i = 0; i < g_nshvs; i++) if (g_shvs[i] == vs) return;
    if (g_nshvs == 64) return;
    g_shvs[g_nshvs++] = vs;
    for (int i = 0; i < g_nfo; i++) gpl_cross_push(vs, g_fo[i]);
}
static void spawn_stage_fo(const SSrc *src, const uint32_t *key) {      /* as spawn_stage, marked: the stage of a program without a vertex stage */
    Job *j = calloc(1, sizeof *j + (size_t)src->code_len + src->cdata_size + 16);
    uint8_t *d = j->data;
    j->kind = 3; j->cont = -7; memcpy(j->key1, key, 16);
    job_copy_src(j, &d, 1, src);
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    LeaveCriticalSection(&g_sh_lock);
}
/* The barrier (session 9): a frame that is a loading screen (at most 60 draws) is not presented while the workers still have
 * a queued stage, pair library or pipeline: the game leaves its loading screen only when everything handed over is ready.
 * On by default with pipeline libraries (WT_VK_BARRIER=0 / =1 forces it). Time-out 20 s, logged loudly. */
static LONG64 g_bar_n, g_bar_tk, g_bar_max, g_bar_timeout;
static void m4_barrier(LONG64 frame, LONG64 draws) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("WT_VK_BARRIER"); on = e ? atoi(e) != 0 : D.has_gpl; }
    if (!on || draws > 60 || !g_pw_nthread) return;
    int save = 0;
    EnterCriticalSection(&g_sh_lock);
    if (g_jq_queued != g_jq_done || g_bq_queued != g_bq_done) {
        LONG64 t0 = tk();
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        /* session 10: a loading screen that waits for the workers anyway (after the boot: frame 300 on) also waits for the
         * part of the preparation that is made into memory (the largest container: the one a fight hands over at "GO"), and
         * while it waits that part has every worker at normal priority */
        int keep = frame >= 300 && g_pk_queued != g_pk_done;
        if (keep) { g_prep_urgent = 1; g_bar_keep_n++; WakeAllConditionVariable(&g_jq_cv); }
        LONG64 d0 = g_jq_done + g_bq_done, tlast = t0;
        while ((g_jq_queued != g_jq_done || g_bq_queued != g_bq_done || (keep && g_pk_queued != g_pk_done)) && tk() - t0 < 20 * fq.QuadPart) {
            WD_SLEEP(&g_sh_cv, &g_sh_lock, 20);
            if (tk() - t0 > fq.QuadPart * 15 / 100 && tk() - tlast > fq.QuadPart / 10) {      /* session 11: held longer than 150 ms: the same picture again, with the progress bar, ten times a second */
                LONG64 tot = g_jq_queued + g_bq_queued - d0, dn = g_jq_done + g_bq_done - d0;
                tlast = tk();
                LeaveCriticalSection(&g_sh_lock);
                present_progress(tot > 0 ? (float)dn / (float)tot : 0.0f);
                EnterCriticalSection(&g_sh_lock);
            }
        }
        g_prep_urgent = 0;
        LONG64 dt = tk() - t0;
        if (keep) { g_bar_keep_tk += dt; printf("nvn_vk_barrier: frame %lld: the loading screen also waited for the preparation's containers kept in memory (%.0f ms in all for this frame)\n", (long long)frame, (double)dt * 1000.0 / (double)fq.QuadPart); }
        g_bar_n++; g_bar_tk += dt; if (dt > g_bar_max) g_bar_max = dt;
        if (g_jq_queued != g_jq_done || g_bq_queued != g_bq_done) { g_bar_timeout++; printf("nvn_vk_barrier: TIME-OUT at frame %lld: after 20 s the workers still have %lld + %lld jobs: the frame is presented, pipelines may be made at a draw\n", (long long)frame, (long long)(g_jq_queued - g_jq_done), (long long)(g_bq_queued - g_bq_done)); }
        else if (dt * 10 > fq.QuadPart) printf("nvn_vk_barrier: frame %lld (a loading screen: %lld draws) was held %.0f ms until the workers had finished every queued stage and pipeline\n", (long long)frame, (long long)draws, (double)dt * 1000.0 / (double)fq.QuadPart);
        save = g_pcsave_want && frame >= 300 && !fight_recent();
    }
    LeaveCriticalSection(&g_sh_lock);
    /* session 12: the one place where the live pipeline cache is read out while the game runs: this thread, in a loading screen it holds anyway */
    if (save && InterlockedExchange(&g_pcsave_want, 0)) pcache_save_at(1, 1);
}
/* [witchtime] issues 257, 323. A fragment stage translated with early fragment tests that hold only while the draw's alpha test
 * and alpha-to-coverage cannot discard (early 2: nearly every fragment stage since the alpha test's discard is left out, #276)
 * has a second variant, MX_FO_NO_EARLY, that a draw with alpha function 1..7 or alpha-to-coverage takes (nvn_vk_draw.c). Only
 * that draw asked for it, so the first such draw of each stage translated and compiled it with the game held: a v0.16.0 player's
 * first 28 minutes on a new cache had 250 stages made at a draw (7.3 s) and 264 libraries compiled at a draw (11.5 s), where
 * v0.12 and v0.13 had 0 to 8 stages in a run. The variant is now made with its plain one: by the worker that makes a program's
 * fragment stage (with its library), and by the first-run preparation. WT_VK_NOEARLY_AHEAD=0: at the draw, as before. */
static LONG64 g_ne_made;
static int noearly_ahead(void) { static int on = -1; if (on < 0) on = !(getenv("WT_VK_NOEARLY_AHEAD") && !atoi(getenv("WT_VK_NOEARLY_AHEAD"))); return on; }
static int prep_pairs_on(void) { static int on = -1; if (on < 0) on = !(getenv("WT_VK_PREP_PAIRS") && !atoi(getenv("WT_VK_PREP_PAIRS"))); return on; }      /* dat_pairs; part of the preparation marker's name */
static VStage *noearly_sibling(const SSrc *src, const VStage *fs, const uint32_t *key) {      /* a worker; NULL: none, or it failed */
    int how;
    if (!fs || !fs->ok || fs->stage != 1 || fs->early != 2 || fs->fo || !noearly_ahead()) return NULL;
    VStage *n = stage_ensure(src, fs->hb, key, MX_FO_NO_EARLY, &how);
    if (how == 1) { InterlockedIncrement64(&g_w_stages); InterlockedIncrement64(&g_ne_made); }
    return n && n->ok ? n : NULL;
}
/* Session 7. The variants of one code that only a draw decides (integer vertex attributes, integer textures, vertex outputs
 * forced by the fragment stage of the draw) are listed in the code's .var file by the run that first needed them. Here,
 * when the program is handed over (loading), each listed variant is made from its record, so the draw finds it. */
static void variants_known(const SSrc *src, uint64_t hb) {
    char path[300];
    VarRec e[32];
    int n, how;
    snprintf(path, sizeof path, "%s/stage/%d_%016llx.var", vkc_dir(), src->stage, (unsigned long long)hb);
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    n = (int)fread(e, sizeof e[0], 32, fp);
    fclose(fp);
    for (int i = 0; i < n; i++) {
        if (e[i].magic != STAGEREC_MAGIC || !(e[i].key[0] | e[i].key[1] | e[i].key[2] | e[i].key[3] | e[i].fo)) continue;
        stage_ensure(src, hb, e[i].key, e[i].fo, &how);
        if (how == 1) { InterlockedIncrement64(&g_w_stages); InterlockedIncrement64(&g_var_known); }
    }
}
static int g_pix_ready;
static LONG64 g_pix_ambiguous;
static uint8_t g_pix_announced[1024];
static int pix_find(uint64_t hb, int *files);
static void pix_announce(int f, int why);
static void job_prog(Job *j) {
    static const uint32_t zero[4];
    int how;
    InterlockedIncrement64(&g_w_progs);
    if (!j->prep && g_pix_ready) {                 /* session 10: a program of a container of the game's data: the whole container is announced */
        uint64_t hk[3] = {0, 0, 0};
        int files[4], nf;
        for (int i = 0; i < 3; i++) if (j->has[i]) hk[i] = ssrc_hb(&j->src[i]);
        nf = pix_find(fnv(0xcbf29ce484222325ULL, hk, sizeof hk), files);
        /* only a variation that ONE file holds names its container (run s10n4: 6,693 of 24,042 index entries are variations
         * several files hold; announcing each holder made the title screen wait 15 s for 4,800 variations of containers nobody had loaded) */
        if (nf == 1 && !g_pix_announced[files[0]]) pix_announce(files[0], 1);
        else if (nf > 1) InterlockedIncrement64(&g_pix_ambiguous);
    }
    if (j->has[0] && j->has[1] && !j->prep) spawn_stage(&j->src[1], zero);      /* the preparation puts nothing on the foreground queue */
    if (j->has[2]) {
        VStage *c = stage_ensure(&j->src[2], ssrc_hb(&j->src[2]), zero, 0, &how);
        if (how == 1) InterlockedIncrement64(&g_w_stages);
        if (!g_offline && c->ok && c->nsmp <= 32) compute_pipe_ensure(c);      /* stages with images too: compute_pipe_make needs nothing from the dispatch */
    }
    if (!j->has[0]) return;
    uint64_t hv = ssrc_hb(&j->src[0]);
    VStage *vs = stage_ensure(&j->src[0], hv, zero, 0, &how), *fs = NULL;
    if (how == 1) InterlockedIncrement64(&g_w_stages);
    if (j->has[1]) { fs = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), zero, 0, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); }
    if (!vs->ok || (fs && !fs->ok)) return;
    VStage *fne = fs ? noearly_sibling(&j->src[1], fs, zero) : NULL;      /* issues 257, 323 */
    variants_known(&j->src[0], hv);                /* session 7: what earlier runs needed of this code at a draw */
    if (fs) variants_known(&j->src[1], fs->hb);
    if (fs && (fs->in_attr & ~vs->out_attr)) {    /* fragment inputs the vertex code never writes: the variant that declares them */
        vs = stage_ensure(&j->src[0], hv, zero, fs->in_attr & ~vs->out_attr, &how);
        if (how == 1) InterlockedIncrement64(&g_w_stages);
        if (!vs->ok) return;
    }
    if (j->cont) {                                 /* found by the container scan: the pair belongs to that container */
        EnterCriticalSection(&g_sh_lock);
        PairRec *pc = pair_get(vs, fs);
        if (!pc->cont) { pc->cont = (int16_t)j->cont; g_cs_pairs++; }
        cont_learn(pc);
        LeaveCriticalSection(&g_sh_lock);
    }
    if (D.has_gpl && !g_offline && gpl_sep() && !(fs && j->sshade) && stage_fits_universal(vs) && (!fs || stage_fits_universal(fs))) { int lh; stagelib_ensure(vs, 0, 1, &lh); if (fs) stagelib_ensure(fs, 0, 0, &lh); else stagelib_ensure(vs, 1, 1, &lh); if (fne && stage_fits_universal(fne)) stagelib_ensure(fne, 0, 0, &lh); }      /* WT_VK_GPL=2: a library per stage (a program without a fragment stage: both forms of its vertex stage) */
    else
    if (D.has_gpl && D.has_eds3 && !g_offline && !j->prep) { int lh; pairlib_ensure(vs, fs, 1, fs ? j->sshade : 0, &lh); if (fne) pairlib_ensure(vs, fne, 1, j->sshade, &lh); }      /* session 9: the pair's shaders compiled now, without pass formats; a draw links */
    if (!g_predict || j->prep) return;
    EnterCriticalSection(&g_sh_lock);
    PairRec *pr = pair_get(vs, fs);
    pr->sshade = (uint8_t)j->sshade;
    for (int n = 0; n < 3 && !pr->drawn; n++) {    /* the three signatures most used so far */
        int best = -1;
        for (int i = 0; i < g_nsig; i++) if (!(pr->sigs >> i & 1) && (best < 0 || g_sig[i].uses > g_sig[best].uses)) best = i;
        if (best < 0) break;
        predict_pair(pr, best);
    }
    LeaveCriticalSection(&g_sh_lock);
}
static void job_draw(Job *j) {                     /* a draw the look-ahead met whose stages were not all made yet */
    int how;
    VStage *fs = NULL;
    if (j->has[1]) spawn_stage(&j->src[1], j->key1);
    uint64_t hv = ssrc_hb(&j->src[0]);
    VStage *vs = stage_ensure(&j->src[0], hv, j->key0, 0, &how);
    if (how == 1) InterlockedIncrement64(&g_w_stages);
    if (j->has[1]) { fs = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), j->key1, 0, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (!fs->ok) return; }
    if (!vs->ok) return;
    if (fs && (fs->in_attr & ~vs->out_attr)) { vs = stage_ensure(&j->src[0], hv, j->key0, fs->in_attr & ~vs->out_attr, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (!vs->ok) return; }
    if (!D.has_eds3) return;                       /* the key holds blend state the look-ahead does not follow */
    PKey k = j->k;
    k.vs = vs->id; k.fs = fs ? fs->id : 0;
    uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
    int mine = 0;
    EnterCriticalSection(&g_sh_lock);
    Pipe *p = pipe_find(&k, h);
    if (!p) { p = pipe_new(&k, vs, fs, h, 1); mine = 1; } else if (p->state == 0) { p->state = 1; mine = 1; }
    LeaveCriticalSection(&g_sh_lock);
    if (mine) { pipe_build(p); InterlockedIncrement64(&g_w_pipes); }
}
static int cont_walk(uint64_t base, uint64_t size, int tag, int *njobs, uint64_t obase);
static LONG64 g_cs_vars, g_cs_jobs, g_cs_tk;
/* ---- Session 10: the INDEX of the game's containers (made by the preparation thread in the first seconds of a run, no
 * translation: hashing only). Every stage code of every container file -> its file; and the first 1024 bytes of each file's
 * lowest graphics code -> its file. With it a container is ANNOUNCED whole (its file read from disk, every variation queued
 * for the workers, the loading barrier waits) as soon as the game shows any sign of it: (a) it lays a pool over the code
 * (loading; nvn_front_pool_made) or (b) it hands over ONE of its programs. Unlike the container scan this does not need the
 * container's header to be found in the game's memory (run s10n2: the searches around the programs handed over in the
 * fight all failed or were given up at their time budget, and those programs came one by one, in the fight). */
typedef struct { uint64_t hb; uint16_t file; } PixEnt;
static PixEnt g_pix[1 << 18];
static uint64_t g_pix_pool[1024], g_pix_lo;
static uint8_t g_pix_announced[1024];
static int g_pix_cur, g_pix_ready;
static LONG64 g_pix_shared, g_cs_skipped;
static LONG64 g_pix_n, g_pix_ann_pool, g_pix_ann_prog, g_pix_ann_vars, g_pix_ann_fight, g_pix_pool_hit, g_pix_pool_miss;
static char g_prep_dir[240];
static void pix_add(uint64_t hb, int file) {       /* the preparation thread only, before g_pix_ready */
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 46);
    int same = 0;
    if (!hb) return;
    for (int n = 0; n < 4096; n++, i = (i + 1) & ((1u << 18) - 1)) {      /* the same variation in several files: up to 4 of them are kept */
        if (g_pix[i].hb == hb) { if (g_pix[i].file == file || ++same >= 4) return; continue; }
        if (!g_pix[i].hb) { g_pix[i].hb = hb; g_pix[i].file = (uint16_t)file; g_pix_n++; if (same) g_pix_shared++; return; }
    }
}
static int pix_find(uint64_t hb, int *files) {     /* any thread: the container files (at most 4) that hold this variation; returns their count */
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 46);
    int nf = 0;
    if (!g_pix_ready || !hb) return 0;
    for (int n = 0; n < 4096 && nf < 4; n++, i = (i + 1) & ((1u << 18) - 1)) { if (g_pix[i].hb == hb) files[nf++] = g_pix[i].file; else if (!g_pix[i].hb) break; }
    return nf;
}
typedef struct { char name[40]; uint32_t size; uint8_t layout /* a layout archive's container ("...ArchiveShader...") */, late /* its pool was laid inside a fight (this run or an earlier one) */; } PrepFile;
static PrepFile g_prep_file[1024];
/* A worker: container file `f` is read and every variation goes to the background queue (the barrier and the callers of
 * nvnProgramSetShaders outside a fight wait for that queue). why: 0 a pool was laid over its code, 1 one of its programs was handed over. */
static void pix_announce(int f, int why) {
    char path[400];
    if (f < 0 || f >= 1024) return;
    EnterCriticalSection(&g_sh_lock);
    int was = g_pix_announced[f];
    g_pix_announced[f] = 1;
    LeaveCriticalSection(&g_sh_lock);
    if (was) return;
    snprintf(path, sizeof path, "%s/%s", g_prep_dir, g_prep_file[f].name);
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    size_t n = g_prep_file[f].size;
    uint8_t *raw = malloc(n + 128), *buf = raw ? raw + 16 : NULL;
    int nj = 0, nv = -1;
    if (buf && fread(buf, 1, n, fp) == n) nv = cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, -4, &nj, 0);
    free(raw);
    fclose(fp);
    InterlockedIncrement64(why ? &g_pix_ann_prog : &g_pix_ann_pool); InterlockedAdd64(&g_pix_ann_vars, nv > 0 ? nv : 0);
    if (g_in_fight) InterlockedIncrement64(&g_pix_ann_fight);
    if (g_in_fight && !g_prep_file[f].late) {       /* session 11: a pool laid inside a fight: remembered, so that the next start prepares this file first */
        g_prep_file[f].late = 1;
        EnterCriticalSection(&g_sh_lock);
        FILE *lf = fopen(vkc_file("late_containers.txt"), "ab");
        if (lf) { fprintf(lf, "%s\n", g_prep_file[f].name); fclose(lf); }
        LeaveCriticalSection(&g_sh_lock);
    }
    printf("nvn_vk_prep: container file %s (%u KB, %d variations) ANNOUNCED at frame %lld (%s) because %s: every variation queued for the workers\n", g_prep_file[f].name, (unsigned)(n >> 10), nv, (long long)nvn_front_frame_next(),
           g_in_fight ? "IN A FIGHT" : "no fight", why ? "the game handed over one of its programs" : "the game laid a pool over its code");
    fflush(stdout);
}
static void job_scan(Job *j) {                     /* session 7: a container met by the game's thread, walked here on its copy */
    LONG64 t0 = tk();
    int njobs = 0, nvar = cont_walk(j->cbase, j->csize, j->cont, &njobs, j->cobase);
    InterlockedAdd64(&g_cs_vars, nvar > 0 ? nvar : 0); InterlockedAdd64(&g_cs_jobs, njobs); InterlockedAdd64(&g_cs_tk, tk() - t0);
    if (nvar < 0) { printf("nvn_vk_cscan: container #%d (%llu KB, copied from %llx): NOT UNDERSTOOD (no grsc block or variation array out of the file)\n", j->cont - 1, (unsigned long long)(j->csize >> 10), (unsigned long long)j->cobase); fflush(stdout); }
    free((void *)(uintptr_t)j->cbase);
}
/* Session 10, the preparation's variation job in its normal form (prep == 2, "to the cache"): each stage is translated
 * (record + SPIR-V on disk), its library is compiled (into the driver's pipeline cache) and BOTH are destroyed again: nothing
 * stays in memory (measured, run s10n1: 9,324 stage libraries kept = 4.5 GB more private memory on NVIDIA; the game has about
 * 25,000 stage variants). When the game later hands the container over, each stage is a record read and its library a hit
 * of the pipeline cache. A code the game has handed over itself is left to that path. Compute stages are few: made and kept. */
typedef struct { uint64_t key; uint32_t in_attr, out_attr, dep; int ok, done, early; } PrepSt;
static PrepSt g_prep_st[1 << 17];
static LONG64 g_prep_stages, g_prep_fromrec, g_prep_dup, g_prep_had, g_prep_libs, g_prep_tr_tk, g_prep_lib_tk;
static PrepSt prep_stage(const SSrc *src, const uint32_t *vkey, uint32_t fo, int alone) {
    PrepSt r;
    uint64_t hb = ssrc_hb(src), key = fnv(fnv(fnv(hb, &fo, 4), &src->stage, 4), vkey, 16) * 2 + (uint64_t)(alone != 0);
    VStage *busy = NULL, *v;
    unsigned i = (unsigned)(key * 0x9E3779B97F4A7C15ull >> 47);
    int how;
    memset(&r, 0, sizeof r);
    if (!key) key = 2;
    EnterCriticalSection(&g_sh_lock);
    v = vstage_find(hb, src->stage, src->code_len, vkey, fo, &busy);
    if (!v && !busy) {
        for (;; i = (i + 1) & ((1u << 17) - 1)) {
            if (g_prep_st[i].key == key) { while (!g_prep_st[i].done) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); r = g_prep_st[i]; g_prep_dup++; LeaveCriticalSection(&g_sh_lock); return r; }
            if (!g_prep_st[i].key) { g_prep_st[i].key = key; break; }
        }
    }
    LeaveCriticalSection(&g_sh_lock);
    if (v || busy) {                               /* the game handed this code over itself */
        v = stage_ensure(src, hb, vkey, fo, &how);
        r.ok = v->ok; r.in_attr = v->in_attr; r.out_attr = v->out_attr; r.dep = v->dep; r.early = v->early; r.done = 1;
        InterlockedIncrement64(&g_prep_had);
        return r;
    }
    VStage *t = calloc(1, sizeof *t);
    LONG64 t0 = tk();
    t->hb = hb; t->stage = src->stage; t->code_len = src->code_len; t->fo = fo; t->state = 1; t->temp = 1;
    memcpy(t->key, vkey, 16);
    vstage_build(t, src);
    LONG64 t1 = tk();
    InterlockedIncrement64(&g_prep_stages); if (t->from_rec) InterlockedIncrement64(&g_prep_fromrec);
    InterlockedAdd64(&g_prep_tr_tk, t1 - t0);
    if (t->ok && t->stage <= 1 && D.has_gpl && gpl_sep() && stage_fits_universal(t)) {      /* [witchtime] a library is a vertex or fragment stage's (dat_walk also queues tessellation stages: translated only) */
        int lh;
        stagelib_ensure(t, 0, 1, &lh); InterlockedIncrement64(&g_prep_libs);
        if (alone) { stagelib_ensure(t, 1, 1, &lh); InterlockedIncrement64(&g_prep_libs); }
        InterlockedAdd64(&g_prep_lib_tk, tk() - t1);
    }
    for (int c = 0; c < 2; c++) {
        if (t->lib[c]) vkDestroyPipeline(V.device, t->lib[c], NULL);
        if (t->lib2[c]) vkDestroyPipeline(V.device, t->lib2[c], NULL);
    }
    if (t->mod) vkDestroyShaderModule(V.device, t->mod, NULL);
    r.key = key; r.ok = t->ok; r.in_attr = t->in_attr; r.out_attr = t->out_attr; r.dep = t->dep; r.early = t->early; r.done = 1;
    free(t);
    EnterCriticalSection(&g_sh_lock);
    g_prep_st[i] = r;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    return r;
}
static void job_prep(Job *j) {
    static const uint32_t zero[4], int2[4] = {4, 0, 0, 0};
    if (j->has[2]) {
        int how;
        VStage *c = stage_ensure(&j->src[2], ssrc_hb(&j->src[2]), zero, 0, &how);
        if (c->ok && c->nsmp <= 32) compute_pipe_ensure(c);
    }
    if (!j->has[0]) { if (j->has[1]) { PrepSt a = prep_stage(&j->src[1], zero, 0, 0); if (a.ok && a.early == 2 && j->src[1].stage == 1 && noearly_ahead()) prep_stage(&j->src[1], zero, MX_FO_NO_EARLY, 0); } return; }      /* [witchtime] a stage of B3's shader archives, queued alone (dat_walk) */
    /* B3's archive stages come alone (prep == 2) but are never drawn without a fragment stage (0 of 37,426 pipes.bin records):
     * no vertex + empty fragment library for them; a program the game hands over without one still gets it (job_prog) */
    int alone = !j->has[1] && !j->dat;
    PrepSt vs = prep_stage(&j->src[0], zero, 0, alone), fs;
    memset(&fs, 0, sizeof fs);
    if (j->has[1]) fs = prep_stage(&j->src[1], zero, 0, 0);
    if (fs.ok && fs.early == 2 && noearly_ahead()) prep_stage(&j->src[1], zero, MX_FO_NO_EARLY, 0);      /* issues 257, 323: the variant a draw with an alpha test takes (noearly_sibling) */
    uint32_t need = vs.ok && fs.ok ? fs.in_attr & ~vs.out_attr : 0;
    if (need) prep_stage(&j->src[0], zero, need, 0);      /* fragment inputs the vertex code never writes: the variant that declares them */
    /* [issue 54] Attribute 2 as integers: skinned draws, whose variant was first compiled at the draw: a frame of 8-9 s in a cutscene.
     * shortcut: only attribute 2, the one integer key in the .var files of the scenes run so far; add others if .var files show them */
    if (vs.ok && (vs.dep & 4)) {
        prep_stage(&j->src[0], int2, 0, alone);
        if (need) prep_stage(&j->src[0], int2, need, 0);
    }
}
static DWORD WINAPI pw_main(void *arg) {
    (void)arg;
    for (;;) {                                     /* 1. the keys of earlier runs */
        LONG i = InterlockedIncrement(&g_pw_next) - 1;
        if (i >= g_pw_n) break;
        PipeRec *r = &g_pw_rec[i];
        VStage *vs = pw_stage(r->compute ? 5 : 0, r->vs_h), *fs = r->fs_h ? pw_stage(1, r->fs_h) : NULL;
        Pipe *p = NULL;
        if (vs && !r->compute && (!r->fs_h || fs)) {
            EnterCriticalSection(&g_sh_lock);
            r->k.vs = vs->id; r->k.fs = fs ? fs->id : 0;
            uint64_t h = fnv(0xcbf29ce484222325ULL, &r->k, sizeof r->k);
            if (!pipe_find(&r->k, h)) { p = pipe_new(&r->k, vs, fs, h, 1); p->recorded = 1; }
            int idx;
            sig_note(&r->k, &idx);
            PairRec *pr0 = pair_get(vs, fs);
            pr0->drawn = 1;                        /* a pair with recorded keys needs no prediction */
            if (idx >= 0) pr0->used |= 1ull << idx;
            LeaveCriticalSection(&g_sh_lock);
        }
        if (!vs || (r->fs_h && !fs)) { InterlockedIncrement64(&g_pw_failed); continue; }      /* a stage record or SPIR-V file is gone: made when the game hands the program over, as on a first run */
        if (r->compute) { vs->cp_recorded = 1; if (compute_pipe_ensure(vs) == 1 && vs->cp) InterlockedIncrement64(&g_pw_pipes); continue; }
        if (p) { pipe_build(p); InterlockedIncrement64(&g_pw_pipes); }
    }
    InterlockedExchange64(&g_pw_t1, tk());
    if (InterlockedDecrement(&g_pw_left) == 0) SetEvent(g_pw_gate);
    int prio = THREAD_PRIORITY_NORMAL;
    for (;;) {                                     /* 2. what the game hands over while it runs */
        {   /* Session 7: in a fight the workers run BELOW the game's threads (measured, run s7fn1 frames 2101-2118: the 16
             * workers making the container scan's pipelines kept the CPU 80% busy and the main thread's frames took 32-40 ms).
             * WT_VK_WORKER_PRIO=0 keeps them at normal priority. */
            static int on = -1;
            if (on < 0) on = !(getenv("WT_VK_WORKER_PRIO") && !atoi(getenv("WT_VK_WORKER_PRIO")));
            int want = on && g_in_fight ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL;
            if (want != prio) { SetThreadPriority(GetCurrentThread(), want); prio = want; }
        }
        EnterCriticalSection(&g_sh_lock);
        /* session 10: a preparation job may be taken when nothing else waits; in a fight by at most g_prep_fight_cap workers */
#define PQ_OK (g_pq_head && g_pq_running < (g_prep_urgent ? 64 : fight_recent() ? g_prep_fight_cap : g_prep_cap))
        while (!g_jq_head && !g_bq_head && !PQ_OK && !g_m4_quit) SleepConditionVariableCS(&g_jq_cv, &g_sh_lock, g_pq_head ? 50 : INFINITE);
        Job *j = g_jq_head;
        int bg = 0;
        if (j) { g_jq_head = j->next; if (!g_jq_head) g_jq_tail = NULL; }
        else if (!g_m4_quit && (j = g_bq_head) != NULL) { g_bq_head = j->next; if (!g_bq_head) g_bq_tail = NULL; bg = 1; }      /* at exit the background work is left undone */
        else if (!g_m4_quit && PQ_OK) { j = g_pq_head; g_pq_head = j->next; if (!g_pq_head) g_pq_tail = NULL; bg = 2; g_pq_running++; }
        Pipe *p = NULL;
        if (j && j->kind == 1 && j->pipe->state == 0) { p = j->pipe; p->state = 1; }
        LeaveCriticalSection(&g_sh_lock);
        if (!j) break;
        if (bg == 2) {                             /* the preparation runs BELOW everything of the game: below normal in menus, lowest in a fight */
            int want = g_prep_urgent ? THREAD_PRIORITY_NORMAL : g_in_fight ? THREAD_PRIORITY_LOWEST : THREAD_PRIORITY_BELOW_NORMAL;
            SetThreadPriority(GetCurrentThread(), want); prio = -99;      /* set again at the next job (workers_boost may have changed it meanwhile) */
        }
        if (j->kind == 0) { if (j->prep == 2) job_prep(j); else job_prog(j); }
        else if (j->kind == 2) job_draw(j);
        else if (j->kind == 3) { int how; VStage *v = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), j->key1, 0, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (v && v->ok) { if (D.has_gpl && gpl_sep() && !g_offline && stage_fits_universal(v)) { int lh; stagelib_ensure(v, 0, 0, &lh); VStage *ne = noearly_sibling(&j->src[1], v, j->key1); if (ne && stage_fits_universal(ne)) stagelib_ensure(ne, 0, 0, &lh); } else { if (j->cont == -7) gpl_fo_made(v); VStage *ne = noearly_sibling(&j->src[1], v, j->key1); if (j->cont == -7 && ne) gpl_fo_made(ne); } } }
        else if (j->kind == 5) { int lh; pairlib_ensure(j->lvs, j->lfs, 1, 0, &lh); }
        else if (j->kind == 6) gpl_optimise(j->pipe);
        else if (j->kind == 7) { int how, lh; VStage *v = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), j->key1, (uint32_t)j->sshade, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (v && v->ok && D.has_gpl && gpl_sep() && stage_fits_universal(v)) stagelib_ensure(v, 0, 0, &lh); }      /* the stage a skipped draw waits for */
        else if (j->kind == 4) job_scan(j);
        else if (j->kind == 8) pix_announce(j->cont, 0);
        else if (p) { pipe_build(p); InterlockedIncrement64(&g_w_pipes); }
        int pk = j->prep == 1;
        free(j);
        EnterCriticalSection(&g_sh_lock);
        if (bg == 2) { g_pq_done++; g_pq_running--; if (pk) g_pk_done++; } else if (bg) g_bq_done++; else g_jq_done++;
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
    }
    return 0;
}
/* nvnProgramSetShaders, GUEST thread (called by the front end when the renderer is Vulkan): the program's stages go to
 * the workers now. The caller is held only while more jobs wait than there are workers (a burst of a loading thread),
 * so that loading ends when its shaders are ready; a single program created during a fight does not hold its caller. */
/* Session 7 (WT_VK_STAGECOPY=1; OFF by default until it has a whole verification). Measured in a first run (s7gn1, hold
 * log): 32 of the 34 stages made or waited for at a draw had a code hash that NOBODY had handed over, although their programs
 * were set long before: Stage.code points into the GAME's memory and that memory no longer held at the draw what it held at
 * nvnProgramSetShaders (a console's driver compiles at that call and never reads the memory again). With the switch the
 * stage's bytes (program header, code, constant-buffer-1 data, in their relative places) are copied at the call and the
 * stage points at the copy; the copy of an earlier call for the same stage is freed. */
static struct { Stage *st; void *blk; } g_scopy[65536];
static LONG64 g_scopy_n, g_scopy_bytes;
static void stage_copy(Stage *st, int s) {
    if (!st->code || st->code_len <= 0) return;
    const uint8_t *lo = st->code - (s == 5 ? 0 : 0x30), *hi = st->code + st->code_len;
    if (st->ctl[3] && st->ctl[4] && lo + st->ctl[4] + st->ctl[3] > hi) hi = lo + st->ctl[4] + st->ctl[3];
    size_t n = (size_t)(hi - lo);
    if (n > (16u << 20)) return;
    unsigned i = (unsigned)(((uintptr_t)st * 0x9E3779B97F4A7C15ull) >> 48);
    int k;
    for (k = 0; k < 64; k++, i = (i + 1) & 65535) if (g_scopy[i].st == st || !g_scopy[i].st) break;
    if (k == 64) return;                           /* table neighbourhood full: the stage keeps pointing at the game's memory */
    if (g_scopy[i].st == st && st->code >= (const uint8_t *)g_scopy[i].blk && st->code < (const uint8_t *)g_scopy[i].blk + (16u << 20) && lo == (const uint8_t *)g_scopy[i].blk) return;      /* already the copy */
    uint8_t *blk = malloc(n);
    if (!blk) return;
    memcpy(blk, lo, n);
    free(g_scopy[i].blk);
    g_scopy[i].st = st; g_scopy[i].blk = blk;
    st->code = blk + (st->code - lo);
    g_scopy_n++; g_scopy_bytes += (LONG64)n;
}
extern volatile LONG g_display_close;              /* display.c */
void nvn_vk_program_set(void *prog) {
    Prog *p = prog;
    SSrc s[3];
    if (!g_m4_on || g_m4_quit || g_display_close || p->st[2].state || p->st[3].state || p->st[4].state) return;
    {   static int on = -1;
        if (on < 0) on = getenv("WT_VK_STAGECOPY") && atoi(getenv("WT_VK_STAGECOPY"));
        if (on) { EnterCriticalSection(&g_sh_lock); stage_copy(&p->st[0], 0); stage_copy(&p->st[1], 1); stage_copy(&p->st[5], 5); LeaveCriticalSection(&g_sh_lock); }
    }
    int has[3] = {ssrc_of(&s[0], p, 0), ssrc_of(&s[1], p, 1), ssrc_of(&s[2], p, 5)};
    /* [issue 425] On a prepared install without pipeline libraries, eager handover of graphics programs compiles no
     * pipelines and only loads ~10,000 stages (~1.1 GB across ~30,000 files) from disk, holding boot on a cold disk.
     * Compute programs still hand over (their pipelines compile ahead); graphics stages load via pipes.bin / look-ahead / draws. */
    if (!has[2] && g_prep_marked && !D.has_gpl && !g_predict && !g_m4_force_gfx) {
        InterlockedIncrement64(&g_m4_gfx_skipped);
        return;
    }
    if (!has[0] && !has[2] && has[1]) {
        /* Session 7, WT_VK_FRAGONLY=1 (written at the end of the session, compiled, NOT RUN: off by default). A program
         * with a fragment stage and no vertex stage (the game binds stages of different programs) was never handed over:
         * its fragment stage was translated at its first draw. Believed to be the "code never handed over" stages of the
         * hold log (28-32 of the 29-34 stage holds of a first run: all fragment stages of programs set at start). */
        /* Session 8: RUN, and ON by default (WT_VK_FRAGONLY=0 = as before). First run on an empty cache, same exe, quiet PC:
         * off (s8e0) 24 stages made at a draw (297 ms) + 13 waited for (127 ms), 123 holds / 730 ms in all, 0 of 6 fight
         * windows clean; on (s8e1) 0 made + 4 waited for (29 ms), 81 holds / 250 ms, 6 of 8 clean. The price is at loading:
         * 7,740 stages made by the workers instead of 3,872, callers of nvnProgramSetShaders held 17.5 s instead of 7.4 s
         * over the whole first run (a second run reads them from the cache). */
        static int on = -1;
        if (on < 0) on = !(getenv("WT_VK_FRAGONLY") && !atoi(getenv("WT_VK_FRAGONLY")));
        if (on) { static const uint32_t zero[4]; if (holdlog_on()) { EnterCriticalSection(&g_sh_lock); ho_note(ssrc_hb(&s[1]), 0); LeaveCriticalSection(&g_sh_lock); } spawn_stage_fo(&s[1], zero); }
        return;
    }
    if (!has[0] && !has[2]) return;
    LONG64 ta = tk();
    size_t need = 0;
    for (int i = 0; i < 3; i++) if (has[i]) need += (size_t)s[i].code_len + s[i].cdata_size + 16;
    Job *j = calloc(1, sizeof *j + need);
    uint8_t *d = j->data;
    j->sshade = p->sample_shading;
    for (int i = 0; i < 3; i++) if (has[i]) job_copy_src(j, &d, i, &s[i]);
    uint64_t hn[2] = {0, 0};
    if (holdlog_on()) for (int i = 0; i < 2; i++) if (has[i]) hn[i] = ssrc_hb(&s[i]);      /* session 8: hashed before the lock is taken */
    LONG64 tb = tk();
    nvn_setsh_part[5] += tb - ta;
    EnterCriticalSection(&g_sh_lock);
    nvn_setsh_part[6] += tk() - tb;
    if (!g_m4_on || g_m4_quit || g_display_close) { LeaveCriticalSection(&g_sh_lock); free(j); return; }
    if (holdlog_on()) for (int i = 0; i < 2; i++) if (has[i]) ho_note(hn[i], 0);
    job_push(j);
    /* session 6: outside a fight (no compute dispatch in the last frame) the caller is also held while the container scan
     * still has work: loading ends when everything the container holds is ready */
    int fr = fight_recent();
    /* session 7: in a fight the caller (the game's main thread) is not held at all: a draw that needs the program waits for it
     * on the render thread, a program not drawn in this frame costs nothing */
    if (!fr && (g_jq_queued - g_jq_done > g_pw_nthread || g_bq_queued > g_bq_done)) {
        LONG64 t0 = tk();
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        while (!g_m4_quit && !g_display_close && (g_jq_queued - g_jq_done > g_pw_nthread || g_bq_queued > g_bq_done) && tk() - t0 < 30 * fq.QuadPart) WD_SLEEP(&g_sh_cv, &g_sh_lock, 100);
        g_set_held++; g_set_held_tk += tk() - t0;
        nvn_setsh_part[7] += tk() - t0;
    }
    LeaveCriticalSection(&g_sh_lock);
}
static int piperec_cmp(const void *a, const void *b) { return memcmp(a, b, sizeof(PipeRec)); }
/* Every translator version used to pile its libraries into one pipelines_<gpu>_<driver>.bin, read in full at every start
 * (219 MB here: 792 ms before the device is ready) and written in full at exit. This GPU's files of other versions or
 * drivers are deleted; an unversioned file of this driver is renamed instead, once, so a player whose marker says
 * "prepared" keeps this version's libraries. Other GPUs' files stay (a laptop's two GPUs). */
static void pcache_prune(void) {
    char pat[300], cur[300], dev[32], path[300];
    WIN32_FIND_DATAA fd;
    const char *base = strrchr(g_pcache_path, '/') + 1;
    snprintf(dev, sizeof dev, "_%04x_%04x_", (unsigned)V.props.vendorID, (unsigned)V.props.deviceID);
    snprintf(cur, sizeof cur, "pipelines_%04x_%04x_%08x.bin", (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
    snprintf(pat, sizeof pat, "%s/pipelines_*.bin", vkc_dir());
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const char *nm = fd.cFileName;
        if (!strcmp(nm, base) || !strstr(nm, dev)) continue;
        snprintf(path, sizeof path, "%s/%s", vkc_dir(), nm);
        if (!strcmp(nm, cur) && GetFileAttributesA(g_pcache_path) == INVALID_FILE_ATTRIBUTES && MoveFileExA(path, g_pcache_path, 0)) { printf("nvn_vk: pipeline cache %s renamed to %s\n", nm, base); continue; }
        printf("nvn_vk: pipeline cache %s (%llu MB) deleted: another translator version or driver\n", nm, (unsigned long long)(fd.nFileSizeLow | (uint64_t)fd.nFileSizeHigh << 32) >> 20);
        DeleteFileA(path);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
static void prewarm_start(void) {
    InitializeCriticalSection(&g_sh_lock); InitializeCriticalSection(&g_gpl_lock); InitializeCriticalSection(&g_vlay_lock);
    InitializeConditionVariable(&g_sh_cv); InitializeConditionVariable(&g_jq_cv);
    CreateDirectoryA(vkc_dir(), NULL); CreateDirectoryA(vkc_file("spv"), NULL); CreateDirectoryA(vkc_file("stage"), NULL);
    if (getenv("WT_VK_CACHE")) printf("nvn_vk: cache folder %s (WT_VK_CACHE)\n", vkc_dir());
    {   HMODULE m = LoadLibraryA("wt_glslang.dll");
        g_glsl_to_spirv = m ? (void *)GetProcAddress(m, "wt_glsl_to_spirv") : NULL; g_spirv_free = m ? (void *)GetProcAddress(m, "wt_spirv_free") : NULL;
        if (!g_glsl_to_spirv || !g_spirv_free) vkd_fail("wt_glslang.dll cannot be loaded (the build puts it beside the program)");
    }
    {   /* the driver's pipeline cache, ours on disk: keyed by translator version, GPU and driver version (the driver checks its own header too) */
        VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        void *data = NULL;
        snprintf(g_pcache_path, sizeof g_pcache_path, "%s/pipelines_v%u_%04x_%04x_%08x.bin", vkc_dir(), MX_VK_VERSION, (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
        pcache_prune();
        cpf_load();
        LONG64 tp0 = tk(), tp1;
        LARGE_INTEGER pfq; QueryPerformanceFrequency(&pfq);
        FILE *fp = fopen(g_pcache_path, "rb");
        if (fp) { _fseeki64(fp, 0, SEEK_END); long long n = _ftelli64(fp); _fseeki64(fp, 0, SEEK_SET); if (n > 0 && (data = malloc((size_t)n)) && fread(data, 1, (size_t)n, fp) == (size_t)n) { ci.initialDataSize = (size_t)n; ci.pInitialData = data; } fclose(fp); }
        tp1 = tk();
        if (vkCreatePipelineCache(V.device, &ci, NULL, &g_pcache) != VK_SUCCESS) { ci.initialDataSize = 0; ci.pInitialData = NULL; VKC(vkCreatePipelineCache(V.device, &ci, NULL, &g_pcache)); }
        /* session 11: what the whole-file read costs at every start (file read, then the driver taking the data) */
        printf("nvn_vk: pipeline cache %s: %llu KB read (file read %.0f ms, driver took it in %.0f ms: start-up time on the thread that creates the device)\n", g_pcache_path, (unsigned long long)(ci.initialDataSize >> 10), (double)(tp1 - tp0) * 1000.0 / (double)pfq.QuadPart, (double)(tk() - tp1) * 1000.0 / (double)pfq.QuadPart);
        free(data);
    }
    /* Blind prediction (pair x most used pass signatures) is OFF unless WT_VK_PREDICT=1: measured on a first run it made
     * 8,418 pipelines of which draws used 324, and kept the workers from the programs being handed over. The look-ahead
     * (scan_list below) names exactly what a batch needs instead. */
    g_predict = D.has_eds3 && getenv("WT_VK_PREDICT") && atoi(getenv("WT_VK_PREDICT"));
    g_scan_on = D.has_eds3 && !(getenv("WT_VK_LOOKAHEAD") && !atoi(getenv("WT_VK_LOOKAHEAD")));
    g_cscan = !(getenv("WT_VK_CSCAN") && !atoi(getenv("WT_VK_CSCAN")));                              /* session 6: the container scan */
    g_cpredict = D.has_eds3 && !(getenv("WT_VK_CPREDICT") && !atoi(getenv("WT_VK_CPREDICT")));      /* and the pipelines of a container's pass signatures for all its pairs */
    g_cscan_log = getenv("WT_VK_CSCAN_LOG") && atoi(getenv("WT_VK_CSCAN_LOG"));
    if (getenv("WT_VK_CSCAN_STEP") && atoi(getenv("WT_VK_CSCAN_STEP")) >= 8) g_cscan_step = (uint64_t)atoi(getenv("WT_VK_CSCAN_STEP")) & ~7ull;
    if (getenv("WT_VK_CSCAN_REACH") && atoi(getenv("WT_VK_CSCAN_REACH")) > 0) g_cscan_reach = (uint64_t)atoi(getenv("WT_VK_CSCAN_REACH"));
    if (!D.has_vids) vlay_load();                  /* finding 116: the layout numbers pipes.bin's keys hold */
    int ahead = !(getenv("WT_VK_PREWARM") && !atoi(getenv("WT_VK_PREWARM")));
    FILE *fp = ahead ? fopen(vkc_file(rt16_on() ? "pipes16.bin" : "pipes.bin"), "rb") : NULL;
    if (fp) {
        fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
        g_pw_rec = malloc((size_t)n + 1);
        g_pw_n = (int)(fread(g_pw_rec, sizeof(PipeRec), (size_t)n / sizeof(PipeRec), fp));
        fclose(fp);
        int kept = 0;
        qsort(g_pw_rec, (size_t)g_pw_n, sizeof(PipeRec), piperec_cmp);
        /* finding 116: a key with a vertex layout only on a GPU without dynamic vertex input (and one it knows), a key without one only with it */
        for (int i = 0; i < g_pw_n; i++) if (g_pw_rec[i].magic == piperec_magic(g_pw_rec[i].compute) && (!kept || memcmp(&g_pw_rec[kept - 1], &g_pw_rec[i], sizeof(PipeRec)))
                                            && (g_pw_rec[i].compute || (D.has_vids ? !pkey_vlay(&g_pw_rec[i].k) : vlay_of(pkey_vlay(&g_pw_rec[i].k)) != NULL))) g_pw_rec[kept++] = g_pw_rec[i];
        g_pw_n = kept;
    } else printf(ahead ? "nvn_vk: no ../cache/vk/pipes.bin: a first run on this PC; stages and pipelines are made when the game hands its programs over\n" : "nvn_vk: WT_VK_PREWARM=0: the pipeline list of earlier runs is not read\n");
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_pw_nthread = (int)si.dwNumberOfProcessors - 2;
    if (g_pw_nthread < 1) g_pw_nthread = 1;
    if (g_pw_nthread > 16) g_pw_nthread = 16;
    if (getenv("WT_VK_WORKERS") && atoi(getenv("WT_VK_WORKERS")) > 0 && atoi(getenv("WT_VK_WORKERS")) <= 16) g_pw_nthread = atoi(getenv("WT_VK_WORKERS"));
    g_pw_gate = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_pw_left = g_pw_nthread;
    g_pw_t0 = tk();
    for (int i = 0; i < g_pw_nthread; i++) g_pw_thread[i] = CreateThread(NULL, 8 << 20, pw_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);      /* [issue 368] 8 MB: Intel's driver compiles on the calling thread, and the 1 MB default closed other ports on Intel HD */
    {   const char *e = getenv("WT_VK_HANDOVER");
        g_m4_on = !(e && !atoi(e));
        g_m4_force_gfx = e && atoi(e) > 0;
    }
    printf("nvn_vk: %d pipelines listed in ../cache/vk/pipes.bin; %d worker threads; programs are handed to them when the game sets their shaders: %s; key prediction: %s\n", g_pw_n, g_pw_nthread,
           g_m4_on ? "yes" : "no (WT_VK_HANDOVER=0)", g_predict ? "blind (WT_VK_PREDICT=1)" : g_scan_on ? "look-ahead of every batch" : D.has_eds3 ? "none (WT_VK_LOOKAHEAD=0)" : "none (blend state is part of the key on this GPU)");
    prep_start();
    warm_start();
}
/* ---------------------------------------------------------------- look-ahead: what a batch will draw, before it is replayed
 * The lists of a submitted batch are read once for the (stage pair, pass formats, topology class) of every draw. A
 * combination not met before whose stages or pipeline do not exist goes to the FRONT of the worker queue; the replay that
 * follows then finds them made, waits for the one being made, or makes a queued one itself: the work of a frame that needs
 * many new pipelines at once (the first frame of a fight) is spread over all cores instead of done one by one at the draws.
 * Not followed: integer texture formats (taken as bound now) and, without extended dynamic state 3, anything. */
typedef struct { Prog *prog[2]; int ncol, nattr, sig_ok, attr_new; TargetRef col[8], depth; uint32_t vattr[32], ints, sints, sig_tag; uint8_t logic; PKey sig; uint32_t vstream[64], vbuf_on; } Scan;      /* vstream, vbuf_on (finding 116): {stride, divisor} per stream, streams with a buffer */
static uint64_t g_scan_seen[8192];
static void scan_sig(Scan *s) {
    memset(&s->sig, 0, sizeof s->sig);
    s->sig_ok = pkey_targets_of(&s->sig, s->ncol, s->col, &s->depth) && (s->ncol || s->depth.tex);
    s->sig_tag = (uint32_t)fnv(0xcbf29ce484222325ULL, &s->sig, sizeof s->sig);
}
static void scan_begin(Scan *s) {
    s->prog[0] = R.prog[0]; s->prog[1] = R.prog[1]; s->ncol = R.ncol; memcpy(s->col, R.col, sizeof s->col); s->depth = R.depth;
    s->nattr = R.nattr; memcpy(s->vattr, R.vattr, sizeof s->vattr); s->attr_new = 1; s->logic = R.logic;
    memcpy(s->vstream, R.vstream, sizeof s->vstream); s->vbuf_on = 0;
    for (int i = 0; i < 32; i++) if (R.vbuf[i].addr && R.vbuf[i].size) s->vbuf_on |= 1u << i;
    scan_sig(s);
}
static void scan_draw(Scan *s, unsigned prim) {
    static const uint8_t tclass[7] = {0, 1, 1, 1, 2, 2, 2};
    Prog *p0 = s->prog[0], *p1 = s->prog[1];
    if (!p0 || prim > 6 || !s->sig_ok || !p0->st[0].code || (p1 && !p1->st[1].code) || p0->dead || (p1 && p1->dead)) return;
    if (s->attr_new) {                             /* which attributes are integers (as draw_prepare) */
        s->ints = s->sints = 0; s->attr_new = 0;
        for (int i = 0; i < 16 && i < s->nattr; i++) {
            int nf = (int)(s->vattr[i] & 0xff), k = nf >= 0x6D ? nf - 0x6D : (nf - 1) % 12;
            if (((nf >= 1 && nf <= 0x30) || (nf >= 0x6D && nf <= 0x78)) && (k == 2 || k == 3 || k == 7 || k == 8 || k == 10 || k == 11)) { s->ints |= 1u << i; if (k == 3 || k == 8 || k == 11) s->sints |= 1u << i; }
            if (nf == 0x3E) s->ints |= 1u << i;
            if (nf == 0x6A) { s->ints |= 1u << i; s->sints |= 1u << i; }
        }
    }
    uint64_t tag = 0xcbf29ce484222325ULL;
#define SCK(v) (tag = (tag ^ (uint64_t)(v)) * 0x9E3779B97F4A7C15ull, tag ^= tag >> 29)
    SCK((uint64_t)(uintptr_t)p0->st[0].code ^ ((uint64_t)p0->serial << 44));
    SCK(p1 ? (uint64_t)(uintptr_t)p1->st[1].code ^ ((uint64_t)p1->serial << 44) : 0);
    SCK(s->sig_tag);
    SCK(tclass[prim] | (uint64_t)s->logic << 8 | (uint64_t)(p1 ? p1->sample_shading & 1 : 0) << 16);
    SCK((uint64_t)s->ints << 32 | s->sints);
    SCK((uint64_t)R.tex_int[0] << 32 | R.tex_int[1]);
#undef SCK
    tag |= 1;
    uint32_t vl = 0;
    if (!D.has_vids) {                             /* finding 116: the vertex layout the draw will have is part of its key */
        VkVertexInputBindingDescription2EXT bd[17];
        VkVertexInputAttributeDescription2EXT ad[16];
        uint32_t nb, na;
        int bs[17], bad;
        vin_describe(s->nattr, s->vattr, s->vstream, s->vbuf_on & 0xffff, s->ints, s->sints, bd, &nb, ad, &na, bs, &bad);
        if (bad) return;                           /* the draw reports it */
        vl = vlay_number(bd, nb, ad, na);
        tag = (tag ^ (uint64_t)vl * 0x9E3779B97F4A7C15ull) | 1;
    }
    unsigned slot = (unsigned)(tag >> 20) & 8191;
    if (g_scan_seen[slot] == tag) return;
    g_scan_seen[slot] = tag;
    uint32_t key0[4] = {s->ints, s->sints, R.tex_int[0], R.tex_sint[0]}, key1[4] = {0, 0, R.tex_int[1], R.tex_sint[1]};
    VStage *vs = p0->st[0].vk, *fs = p1 ? p1->st[1].vk : NULL;
    int fs_made = !p1 || (fs && fs->state == 2 && fs->fo == 0 && key_fits(1, key1, fs->key, fs->dep, fs->tex_units));
    int vs_made = fs_made && vs && vs->state == 2 && key_fits(0, key0, vs->key, vs->dep, vs->tex_units) && vs->fo == (fs && fs->ok ? fs->in_attr & ~(vs->out_attr & ~vs->fo) : 0);
    PKey k = s->sig;
    k.topo_class = tclass[prim]; k.logic = s->logic; k.sshade = p1 ? (uint8_t)p1->sample_shading : 0;
    if (vl) pkey_vlay_set(&k, vl);
    if (vs_made && fs_made) {
        if (!vs->ok || (fs && !fs->ok)) return;
        k.vs = vs->id; k.fs = fs ? fs->id : 0;
        uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
        EnterCriticalSection(&g_sh_lock);
        Pipe *pf = pipe_find(&k, h);
        if (!pf || pf->state == 0) {               /* not there, or waiting in the background queue: to the front */
            Job *j = calloc(1, sizeof *j);
            j->kind = 1; j->pipe = pf ? pf : pipe_new(&k, vs, fs, h, 0);
            job_push_front(j);
            g_scan_pipes++;
        }
        LeaveCriticalSection(&g_sh_lock);
        return;
    }
    SSrc a, b;
    if (!ssrc_of(&a, p0, 0)) return;
    int has_f = p1 && ssrc_of(&b, p1, 1);
    Job *j = calloc(1, sizeof *j + (size_t)a.code_len + a.cdata_size + 16 + (has_f ? (size_t)b.code_len + b.cdata_size + 16 : 0));
    uint8_t *d = j->data;
    j->kind = 2; j->k = k; memcpy(j->key0, key0, 16); memcpy(j->key1, key1, 16);
    job_copy_src(j, &d, 0, &a);
    if (has_f) job_copy_src(j, &d, 1, &b);
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    g_scan_jobs++;
    LeaveCriticalSection(&g_sh_lock);
}
static void scan_list(uint64_t handle, int depth, Scan *s) {
    size_t len = 0;
    uint8_t *data = nvn_front_list(handle, &len);
    if (!data) return;
    for (size_t off = 0; off + sizeof(Cmd) <= len;) {
        const Cmd *m = (const Cmd *)(data + off);
        const uint64_t *a = m->a;
        if (m->size < sizeof(Cmd)) break;
        switch (m->op) {
        case OP_PROGRAM: for (int st = 0; st < 2; st++) if (a[1] & (1u << st)) { Prog *p = P(a[0]); s->prog[st] = p && !p->dead && p->st[st].state ? p : NULL; } break;
        case OP_TARGETS: {
            const TargetRef *col = (const TargetRef *)BLOB(m), *dep = col + 8;
            int n = (int)a[0] < 8 ? (int)a[0] : 8;
            memset(s->col, 0, sizeof s->col); memset(&s->depth, 0, sizeof s->depth); s->ncol = 0;
            for (int i = 0; i < n; i++) if (col[i].tex && !col[i].tex->dead) { s->col[i] = col[i]; s->ncol = i + 1; }
            if (dep->tex && !dep->tex->dead) s->depth = *dep;
            scan_sig(s);
            break;
        }
        case OP_VATTR: s->nattr = (int)a[0] < 32 ? (int)a[0] : 32; memcpy(s->vattr, BLOB(m), (size_t)s->nattr * 4); s->attr_new = 1; break;
        case OP_VBUF: if (!D.has_vids) for (int i = 0; i < (int)a[1] && (int)a[0] + i < 32; i++) { uint64_t r2[2]; memcpy(r2, BLOB(m) + i * 16, 16); if (r2[0] && r2[1]) s->vbuf_on |= 1u << (a[0] + i); else s->vbuf_on &= ~(1u << (a[0] + i)); } break;
        case OP_VSTREAM: if (!D.has_vids) for (int i = 0; i < (int)a[0] && i < 32; i++) memcpy(&s->vstream[i * 2], BLOB(m) + i * 8, 8); break;
        case OP_COLOR: s->logic = ((const uint8_t *)&a[0])[1]; break;
        case OP_DRAW_ARRAYS: case OP_DRAW_ELEMENTS: scan_draw(s, (unsigned)a[0]); break;
        case OP_CALL: for (int i = 0; i < (int)a[0]; i++) { uint64_t h; memcpy(&h, BLOB(m) + i * 8, 8); if (depth < 8) scan_list(h, depth + 1, s); } break;
        default: break;
        }
        off += m->next_scan ? (size_t)m->next_scan * 8 : m->size;    /* zero at the tail or across a long gap: walk normally */
    }
}
static void prewarm_wait(void) {                   /* render thread, before its first batch */
    if (g_pw_waited) return;
    g_pw_waited = 1;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk();
    WaitForSingleObject(g_pw_gate, INFINITE);
    printf("nvn_vk: pipelines made ahead: %lld of %d listed (%lld stages from their records, %lld entries without their stage files) in %.0f ms on %d threads; the first batch waited %.0f ms for them\n",
           (long long)g_pw_pipes, g_pw_n, (long long)g_pw_stages, (long long)g_pw_failed, (double)(g_pw_t1 - g_pw_t0) * 1000.0 / (double)fq.QuadPart, g_pw_nthread, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
    fflush(stdout);
    free(g_pw_rec); g_pw_rec = NULL;
}
#define printf rpt_printf                  /* [Recomps#1] to the #undef after m4_report: its lines in one write (hostrt.c rpt_begin) */
static void m4_report(void) {
    rpt_begin();
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    if (!D.has_vids) printf("nvn_vk_vlay: no dynamic vertex input: %ld vertex layouts (%lld from ../cache/vk/vlayouts.bin, %lld new in this run), %lld looked up in the table (the draw before had another)\n",
                            (long)g_nvlay, (long long)g_vlay_loaded, (long long)g_vlay_new, (long long)g_vlay_lookups);
    if (g_fail_lib || g_fail_pipe)                 /* finding 120 */
        printf("nvn_vk_fail: the driver refused %lld libraries (their pipelines made whole) and %lld whole pipelines (%lld draws left out); the \"THE DRIVER REFUSED\" lines name the stages\n",
               (long long)g_fail_lib, (long long)g_fail_pipe, (long long)g_fail_draws);
    if (D.has_gpl) {
        double q = 1000.0 / (double)fq.QuadPart;
        printf("nvn_vk_gpl: pair libraries compiled by the workers: %lld (%.0f ms of worker time; %lld of them asked for as shared vertex stage x fragment stage without a program of its own: %d such fragment stages, %d shared vertex stages); "
               "PAIR LIBRARY COMPILED AT A DRAW (a hold): %lld, %.1f ms, longest %.2f ms; waited for at a draw or by a worker: %lld, %.1f ms | pipelines LINKED at a draw from ready libraries: %lld (%lld in fight frames), %.1f ms in all, longest %.2f ms; linked by workers: %lld, %.0f ms; %d fragment output libraries\n",
               (long long)g_gpl_made, (double)g_gpl_made_tk * q, (long long)g_gpl_cross, g_nfo, g_nshvs, (long long)g_gpl_draw, (double)g_gpl_draw_tk * q, (double)g_gpl_draw_max * q, (long long)g_gpl_wait, (double)g_gpl_wait_tk * q,
               (long long)g_gpl_dlink, (long long)g_gpl_dlink_fight, (double)g_gpl_dlink_tk * q, (double)g_gpl_dlink_max * q, (long long)g_gpl_link, (double)g_gpl_link_tk * q, g_nolib);
    }
    if (D.has_gpl) {
        double q2 = 1000.0 / (double)fq.QuadPart;
        printf("nvn_vk_feedback: the driver's creation feedback: stage libraries: %lld pipeline-cache HITS, %lld COMPILED NOW (%.0f ms of driver time), %lld without feedback | links: %lld hits, %lld compiled now (%.0f ms), %lld without feedback | "
               "on the render thread in FIGHT frames: libraries %lld hits (%.1f ms) / %lld compiled (%.1f ms); links %lld hits (%.1f ms) / %lld not hits (%.1f ms)\n",
               (long long)g_fb_hit[0], (long long)g_fb_miss[0], (double)g_fb_miss_ns[0] / 1e6, (long long)g_fb_none[0], (long long)g_fb_hit[1], (long long)g_fb_miss[1], (double)g_fb_miss_ns[1] / 1e6, (long long)g_fb_none[1],
               (long long)g_fb_fhit[0], (double)g_fb_fhit_tk[0] * q2, (long long)g_fb_fmiss[0], (double)g_fb_fmiss_tk[0] * q2, (long long)g_fb_fhit[1], (double)g_fb_fhit_tk[1] * q2, (long long)g_fb_fmiss[1], (double)g_fb_fmiss_tk[1] * q2);
    }
    if (D.has_gpl) printf("nvn_vk_gpl: mode %s; pipelines linked again with optimisation by the workers: %lld of %lld queued, %.0f ms of worker time\n", gpl_sep() ? "2 (a library per stage)" : "1 (a library per stage pair)", (long long)g_gpl_opt_n, (long long)g_gpl_opt_q, (double)g_gpl_opt_tk * 1000.0 / (double)fq.QuadPart);
    {   /* [Recomps#1] finding 118 (nvn_vk_draw.c lr_record / lr_land) */
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        printf("nvn_vk_linread: texels the game reads on the CPU: %lld read-backs recorded, %lld landed in guest memory (%.1f MB, %.1f ms of render-thread time), %lld dropped (texture finalized), %lld images of another kind, %lld over the per-buffer limit\n",
               (long long)g_lr_recorded, (long long)g_lr_landed, (double)g_lr_bytes / 1048576.0, (double)g_lr_land_tk * 1000.0 / (double)fq.QuadPart, (long long)g_lr_dropped, (long long)g_lr_skipped, (long long)g_lr_full);
    }
    printf("nvn_vk_skip: shader_wait = %s; draws left out because a stage or pipeline was not ready: %lld in %lld frames (stage not ready %lld, pipeline not ready %lld)\n", skip_on() ? "skip (near a fight)" : "hold (the default)", (long long)g_skip_n, (long long)g_skip_frames, (long long)g_skip_stage, (long long)g_skip_pipe);
    if (g_pix_ready) printf("nvn_vk_prep: containers announced whole from the index: %lld because a pool was laid over their code, %lld because one of their programs was handed over (%lld of all these while IN A FIGHT), %lld variations queued; pools looked up: %lld found in the index, %lld not; programs handed over whose variation several files hold (no container named): %lld; header searches not made near a fight: %lld\n",
                            (long long)g_pix_ann_pool, (long long)g_pix_ann_prog, (long long)g_pix_ann_fight, (long long)g_pix_ann_vars, (long long)g_pix_pool_hit, (long long)g_pix_pool_miss, (long long)g_pix_ambiguous, (long long)g_cs_skipped);
    if (g_prep_state == 1 || g_prep_state == 2) { prep_line(g_prep_state == 2 ? "report (finished)" : "report (NOT finished)"); printf("nvn_vk_prep: fight frames that passed while it ran: %lld; times the render thread raised the workers' priority because it had to wait for one: %lld; loading-screen frames that also waited for the containers kept in memory: %lld, %.0f ms in all\n", (long long)g_prep_fight_frames, (long long)g_boosts, (long long)g_bar_keep_n, (double)g_bar_keep_tk * 1000.0 / (double)fq.QuadPart); }
    printf("nvn_vk_barrier: loading-screen frames held for the workers: %lld, %.0f ms in all, longest %.0f ms, time-outs %lld | progress bar: %lld extra presents of a held loading screen, %lld normal frames with the thin bar (store / preparation running, no fight near)\n", (long long)g_bar_n, (double)g_bar_tk * 1000.0 / (double)fq.QuadPart, (double)g_bar_max * 1000.0 / (double)fq.QuadPart, (long long)g_bar_timeout, (long long)g_ovl_presents, (long long)g_ovl_frames);
    for (int i = 0; i < g_rtlog_n; i++) printf("nvn_vk_rt: %d x %d (mip level %d), %d colour targets (first format 0x%x), depth format 0x%x: %lld passes, %lld of them in fight frames, first in frame %lld\n", g_rtlog[i].w, g_rtlog[i].h, g_rtlog[i].lv, g_rtlog[i].ncol, g_rtlog[i].cf, g_rtlog[i].df, g_rtlog[i].n, g_rtlog[i].fight, g_rtlog[i].first);
    double k = 1000.0 / (double)fq.QuadPart;
    LONG64 n = 0, t = 0;
    for (int i = 0; i < H_N; i++) { n += g_hold_n[i]; t += g_hold_tk[i]; }
    printf("nvn_vk: texture descriptor sets: %lld reused after a full comparison of their lists, %lld hash hits with a different list (given a set of their own); samplers given a dummy because the texture is of another kind than the shader declares: %lld\n", (long long)R.sets_reused, (long long)R.tset_collisions, (long long)R.dummy_kind);
    printf("nvn_vk_m4: holds of the render thread at a draw: %lld, %.0f ms in all, longest %.1f ms (stage made at the draw %lld / %.0f ms, stage waited for %lld / %.0f ms, pipeline made at the draw %lld / %.0f ms, pipeline waited for %lld / %.0f ms)\n",
           (long long)n, (double)t * k, (double)g_hold_max * k, (long long)g_hold_n[0], (double)g_hold_tk[0] * k, (long long)g_hold_n[1], (double)g_hold_tk[1] * k, (long long)g_hold_n[2], (double)g_hold_tk[2] * k, (long long)g_hold_n[3], (double)g_hold_tk[3] * k);
    printf("nvn_vk_m4: fragment variants without early tests made ahead with their plain one (issues 257, 323; WT_VK_NOEARLY_AHEAD=0 off): %lld\n", (long long)g_ne_made);
    printf("nvn_vk_m4: workers: %lld programs handed over, %lld stages made by them, %lld pipelines made by them; look-ahead: %lld pipelines and %lld draws with stages still to make sent ahead, %.0f ms of reading in all; blind prediction: %lld keys, %lld used; pass signatures %d; nvnProgramSetShaders held its caller %lld times, %.0f ms in all\n",
           (long long)g_w_progs, (long long)g_w_stages, (long long)g_w_pipes, (long long)g_scan_pipes, (long long)g_scan_jobs, (double)g_tm[9] * k, (long long)g_pred_made, (long long)g_pred_used, g_nsig, (long long)g_set_held, (double)g_set_held_tk * k);
    if (g_m4_gfx_skipped) printf("nvn_vk_m4: marked install without pipeline libraries: %lld graphics programs deferred to pipes.bin / look-ahead / draws (WT_VK_HANDOVER=1 = eager)\n", (long long)g_m4_gfx_skipped);
    if (g_warm_thread || g_warm_total) printf("nvn_vk_warm: compiles of stages by Metal ahead in this run: %lld of %lld (%.0f ms each), %lld left out (a pipeline of the game had them compiled), %lld refused or without their files\n", (long long)g_warm_n, (long long)g_warm_total, g_warm_n ? (double)g_warm_tk * k / (double)g_warm_n : 0.0, (long long)g_warm_skip, (long long)g_warm_fail);
    printf("nvn_vk_cscan: searches for a container header: %lld made (%lld given up at their time budget); answered by an interval a failed search had proved empty: %lld at once, %lld after looking at the steps above it\n", (long long)g_cs_search, (long long)g_cs_gaveup, (long long)g_cs_neg_hit, (long long)g_cs_neg_ext);
    printf("nvn_vk_cscan: container scan %s: %lld containers scanned (%d known), %lld variations, %lld handed to the workers (%lld KB of code copied), %lld pairs found, %.0f ms of the guest threads' time; pipelines made for a container's pass signatures: %lld (counted in the keys above), background jobs %lld queued / %lld done\n",
           g_cscan ? "on" : "off (WT_VK_CSCAN=0)", (long long)g_cs_scans, g_ncont, (long long)g_cs_vars, (long long)g_cs_jobs, (long long)(g_cs_bytes >> 10), (long long)g_cs_pairs, (double)g_cs_tk * k, (long long)g_cs_pred, (long long)g_bq_queued, (long long)g_bq_done);
    rpt_end();
}
#undef printf
static void m4_stop(void) {
    if (!g_pw_nthread) return;
    prewarm_wait();
    EnterCriticalSection(&g_sh_lock);
    g_m4_on = 0; g_m4_quit = 1;
    WakeAllConditionVariable(&g_jq_cv);
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    WaitForMultipleObjects((DWORD)g_pw_nthread, g_pw_thread, TRUE, 60000);
    for (int i = 0; i < g_pw_nthread; i++) CloseHandle(g_pw_thread[i]);
    g_pw_nthread = 0;
    if (g_prep_thread) { WaitForSingleObject(g_prep_thread, 30000); CloseHandle(g_prep_thread); g_prep_thread = NULL; }
    EnterCriticalSection(&g_sh_lock);
    while (g_jq_head) { Job *n = g_jq_head->next; free(g_jq_head); g_jq_head = n; } g_jq_tail = NULL;
    while (g_bq_head) { Job *n = g_bq_head->next; free(g_bq_head); g_bq_head = n; } g_bq_tail = NULL;
    while (g_pq_head) { Job *n = g_pq_head->next; free(g_pq_head); g_pq_head = n; } g_pq_tail = NULL;
    LeaveCriticalSection(&g_sh_lock);
    if (g_warm_thread) { WaitForSingleObject(g_warm_thread, 30000); CloseHandle(g_warm_thread); g_warm_thread = NULL; }      /* [witchtime] it ends after the stage it is at */
    if (g_rs_thread) {
        EnterCriticalSection(&g_rs_lock); WakeAllConditionVariable(&g_rs_cv); LeaveCriticalSection(&g_rs_lock);
        WaitForSingleObject(g_rs_thread, 30000); CloseHandle(g_rs_thread); g_rs_thread = NULL;
    }
    m4_report();
}
/* ---- Session 12: WHERE the driver's pipeline cache is written. The owner's freeze (2026-10-12): the preparation thread, at
 * its end, called vkGetPipelineCacheData on the ONE live cache (0.9-1 GB; twice: size, then data) while the game was being
 * played. The driver serialises under the cache's own lock; every pipeline creation and every library link of a draw takes
 * the same lock, so the render thread stood still for as long as the serialisation took, and the serialising thread ran BELOW
 * normal priority: on a PC whose CPUs are busy it is hardly scheduled, so seconds became a minute (a priority inversion
 * through the driver's lock). Now the live cache is serialised only (1) by the render thread itself while the loading barrier
 * holds a loading screen (no draw is waiting, the thread that holds the lock is the one that would wait for it, the file is
 * written by a thread of its own), and (2) on the exit path. The preparation's marker is written with the file, not before:
 * a run that dies before either leaves no marker and the next start prepares again (record reads and cache hits).
 * One call with a buffer sized from the file on disk instead of two (the size query serialises too); the two-call form is
 * the fallback. WT_VK_PCSAVE=prep = the old behaviour (the preparation thread saves at once): for the comparison only. */
static char g_prep_marker[300];
static volatile LONG g_pcsave_want;                /* the preparation finished: cache + marker to be written at the next safe point */
static volatile LONG64 g_gap_prev, g_gap_max;      /* nvn_vk_draw.c vk_present2: the longest time between two frames that reached the window since g_gap_max was cleared */
static int g_prep_limited;                         /* WT_VK_PREP_LIMIT (test): not the whole game: no marker */
static HANDLE g_pcw_thread;
typedef struct { void *data; size_t n; int marker, where, one_call, prio; LONG64 t_get, t_q; } PcWrite;
static void pcache_write(PcWrite *w) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    char tmp[176];
    LONG64 t0 = tk();
    int ok = 0;
    snprintf(tmp, sizeof tmp, "%s.tmp", g_pcache_path);
    FILE *fp = fopen(tmp, "wb");
    if (fp) { ok = fwrite(w->data, 1, w->n, fp) == w->n; fclose(fp); if (ok) ok = MoveFileExA(tmp, g_pcache_path, MOVEFILE_REPLACE_EXISTING) != 0; }
    LONG64 t1 = tk();
    if (w->where == 2) Sleep(300);                 /* the frame that was held behind the driver's lock has been presented by now */
    printf("nvn_vk: pipeline cache %s: %llu KB, %s; vkGetPipelineCacheData %.0f ms (%s), on a thread of priority %d; file written in %.0f ms%s; longest time between two presented frames while the cache was read out: %.0f ms (frame %lld, %s)\n",
           ok ? "saved" : "NOT SAVED (the file could not be written)", (unsigned long long)(w->n >> 10),
           w->where == 0 ? "on the exit path" : w->where == 1 ? "by the render thread inside a held loading screen" : "BY THE PREPARATION THREAD DURING PLAY (WT_VK_PCSAVE=prep: the behaviour before session 12)",
           (double)w->t_get * 1000.0 / (double)fq.QuadPart, w->one_call ? "one call" : "two calls: size, then data", w->prio, (double)(t1 - t0) * 1000.0 / (double)fq.QuadPart, w->where == 1 ? " by a thread of its own" : "",
           (double)g_gap_max * 1000.0 / (double)fq.QuadPart, (long long)nvn_front_frame_next(), g_in_fight ? "IN A FIGHT" : "no fight");
    if (ok && w->marker && !g_prep_limited && g_prep_marker[0]) {
        FILE *mf = fopen(g_prep_marker, "wb");
        if (mf) { fprintf(mf, "%d containers, %lld variations\n", g_prep_nfiles, (long long)g_prep_vars); fclose(mf); printf("nvn_vk_prep: marker %s written with the pipeline cache: the next start skips the preparation\n", g_prep_marker); }
    }
    fflush(stdout);
    free(w->data);
}
static DWORD WINAPI pcw_main(void *arg) { PcWrite *w = arg; pcache_write(w); free(w); return 0; }
/* TEST ONLY (with WT_VK_PCSAVE=prep): while the preparation thread reads the cache out, this thread (normal priority) makes
 * the library of a stage that already has one, again and again: a hit of the same pipeline cache, what a draw's link or a
 * worker does. Its longest call says whether the driver makes pipeline creation wait behind vkGetPipelineCacheData. */
static volatile LONG g_pcprobe_stop;
static LONG64 g_pcprobe_max, g_pcprobe_n, g_pcprobe_before;
static DWORD WINAPI pcprobe_main(void *arg) {
    VStage *src = NULL;
    (void)arg;
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < 4096 && !src; i++) for (VStage *v = g_vstage[i]; v; v = v->next) if (v->ok && v->stage == 1 && v->lib_state[0] == 2 && v->mod && !v->temp) { src = v; break; }
    LeaveCriticalSection(&g_sh_lock);
    if (!src) return 0;
    for (int round = 0; !g_pcprobe_stop || round < 20; round++) {
        static VStage t;
        int how;
        t = *src; memset(t.lib, 0, sizeof t.lib); memset(t.lib2, 0, sizeof t.lib2); memset((void *)t.lib_state, 0, sizeof t.lib_state); memset((void *)t.lib2_state, 0, sizeof t.lib2_state); t.temp = 1;
        LONG64 t0 = tk();
        stagelib_ensure(&t, 0, 0, &how);
        LONG64 dt = tk() - t0;
        if (t.lib[0]) vkDestroyPipeline(V.device, t.lib[0], NULL);
        if (round < 20) { if (dt > g_pcprobe_before) g_pcprobe_before = dt; if (round == 19) SetEvent((HANDLE)arg); }      /* 20 calls before the read-out begins */
        else { g_pcprobe_n++; if (dt > g_pcprobe_max) g_pcprobe_max = dt; }
        Sleep(2);
    }
    return 0;
}
/* where: 0 the exit path, 1 the render thread inside a held loading screen, 2 the preparation thread at once (old behaviour) */
static void pcache_save_at(int where, int marker) {
    size_t n = 0;
    VkResult r = VK_INCOMPLETE;
    void *data = NULL;
    int one = 0;
    if (!g_pcache) return;
    if (g_cpf_now) { static int said; if (!said++) { printf("nvn_vk: pipeline cache NOT saved: the driver faulted while making a pipeline from it in this run (issue 368)\n"); fflush(stdout); } return; }
    if (where == 0) {       /* session 14: the exit path rewrote the whole file (0.9 GB: 5-11 s with the window still there) even when nothing was added */
        const char *e = getenv("WT_VK_PCSAVE");
        WIN32_FILE_ATTRIBUTE_DATA fa0;
        LONG64 added = g_pc_dirty - g_pc_dirty_saved;
        int have_file = GetFileAttributesExA(g_pcache_path, GetFileExInfoStandard, &fa0) && (fa0.nFileSizeLow || fa0.nFileSizeHigh);
        if (have_file && !marker && added < 8 && !(e && !strcmp(e, "always"))) {      /* under 8 new entries: not worth 0.9 GB of writing (run s14prep1: 1 entry = 11 s of exit); they are made again next time, a few ms */
            printf("nvn_vk: pipeline cache NOT rewritten at exit: %lld creations were added since %s (under 8: not worth rewriting the file; WT_VK_PCSAVE=always writes it anyway)\n", (long long)added, g_pc_dirty_saved ? "the last save of this run" : "it was read at start");
            fflush(stdout);
            return;
        }
        printf("nvn_vk: pipeline cache: %lld creations since %s were not in it%s: written at exit\n", (long long)added, g_pc_dirty_saved ? "the last save" : "the start", marker ? " and the preparation's marker is due" : !have_file ? " and there is no file yet" : "");
    }
    g_pc_dirty_saved = g_pc_dirty;
    if (g_pcw_thread) { WaitForSingleObject(g_pcw_thread, where ? 0 : 60000); if (where && WaitForSingleObject(g_pcw_thread, 0) != WAIT_OBJECT_0) return; CloseHandle(g_pcw_thread); g_pcw_thread = NULL; }
    HANDLE probe = NULL, ready = NULL;
    if (where == 2) { ready = CreateEventA(NULL, TRUE, FALSE, NULL); g_pcprobe_stop = 0; probe = CreateThread(NULL, 0, pcprobe_main, ready, 0, NULL); WaitForSingleObject(ready, 3000); }
    g_gap_max = 0;
    LONG64 t0 = tk();
    if (where != 2) {                             /* one call: the buffer is sized from the file of the last save */
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExA(g_pcache_path, GetFileExInfoStandard, &fa) && (fa.nFileSizeLow || fa.nFileSizeHigh)) {
            n = (size_t)(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow);
            n += n / 8 + (64u << 20);
            if ((data = malloc(n)) != NULL) { r = vkGetPipelineCacheData(V.device, g_pcache, &n, data); if (r == VK_SUCCESS) one = 1; else { free(data); data = NULL; } }
        }
    }
    if (!data) {
        n = 0;
        if (vkGetPipelineCacheData(V.device, g_pcache, &n, NULL) != VK_SUCCESS || !n) return;
        if (!(data = malloc(n))) return;
        if (vkGetPipelineCacheData(V.device, g_pcache, &n, data) != VK_SUCCESS) { free(data); return; }
    }
    if (probe) {
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        g_pcprobe_stop = 1; WaitForSingleObject(probe, 30000); CloseHandle(probe); CloseHandle(ready);
        printf("nvn_vk: TEST probe: a stage library made again from the same cache by another thread (normal priority): longest call %.1f ms in the 20 calls BEFORE the read-out, %.1f ms in the %lld calls DURING it (read-out %.0f ms)\n",
               (double)g_pcprobe_before * 1000.0 / (double)fq.QuadPart, (double)g_pcprobe_max * 1000.0 / (double)fq.QuadPart, (long long)g_pcprobe_n, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
    }
    PcWrite *w = calloc(1, sizeof *w);
    w->data = data; w->n = n; w->marker = marker; w->where = where; w->one_call = one; w->prio = GetThreadPriority(GetCurrentThread()); w->t_get = tk() - t0;
    if (where == 1 && (g_pcw_thread = CreateThread(NULL, 0, pcw_main, w, 0, NULL)) != NULL) return;
    pcache_write(w); free(w);
}
static void pcache_save(void) { pcache_save_at(0, InterlockedExchange(&g_pcsave_want, 0)); }      /* the exit path (vkd_shutdown) */

/* ---------------------------------------------------------------- session 6: the shader container scan
 * The game keeps its Maxwell stages in "BNSH" containers (a file of their own, or embedded in an effect / shader-database
 * file) and creates a program from a variation only when something first draws with it (nvnProgramInitialize /
 * nvnProgramSetShaders with the six stage-code pointers of one variation's program).
 * Layout, read by upstream off Smash's code and checked against the memory of the running game (WT_VK_CSCAN_LOG=1 prints it):
 *   file header: "BNSH", byte-order mark 0xFEFF at +0x0C, offset of the file name at +0x10, offset of the first block at
 *                +0x16 (u16), file size at +0x1C;
 *   block "grsc": variation count at +0x1C (s32), pointer to the variation array at +0x20;
 *   variation (0x40 bytes): three program pointers (source / intermediate / binary) at +0, +8, +0x10; a program
 *                holds its six stage-code pointers at +8 .. +0x30;
 *   stage code: among its first words a pointer to the control section (magic 0x98761234) and one to the code section
 *                (magic 0x12345678), the two blocks nvnProgramSetShaders is given.
 * The pointers are absolute once the game has relocated the file; before that they are offsets from the file start: both
 * are accepted. The scan runs on the GUEST thread that hands over the first program of a container not seen before: every
 * variation becomes a background job (stages translated -> SPIR-V -> modules, as for a program handed over), and every
 * pair found gets the pipelines of the pass signatures other pairs of the SAME container were drawn with (now or in
 * earlier runs: pipes.bin), so a container's unseen variations are ready before the game first draws with them. */
typedef struct { uint64_t base, size, id; uint8_t head[32]; int nvar; uint64_t sigs; } Cont;
static Cont g_cont[1024];
static uint64_t g_cont_neg[1024];
static uint32_t g32(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static uint64_t g64(uint64_t a) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
static void cont_predict(PairRec *pr, int i) {     /* g_sh_lock held */
    if (pr->sigs >> i & 1) return;
    if (!D.has_vids && !pr->vs->vlay) return;      /* finding 116: layout not known yet (asked again when the pair is learnt again) */
    pr->sigs |= 1ull << i;
    PKey k = g_sig[i].k;
    k.vs = pr->vs->id; k.fs = pr->fs ? pr->fs->id : 0; k.sshade = pr->fs ? pr->sshade : 0;
    if (!D.has_vids) pkey_vlay_set(&k, pr->vs->vlay);
    uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
    if (pipe_find(&k, h)) return;
    Job *j = calloc(1, sizeof *j);
    j->kind = 1; j->pipe = pipe_new(&k, pr->vs, pr->fs, h, 0); j->pipe->predicted = 1;
    g_pred_made++; g_cs_pred++;
    job_push_bg(j);
}
static void cont_learn(PairRec *pr) {              /* g_sh_lock held: a pair of a container was drawn, or was just found by the scan */
    if (!pr->cont || !g_cpredict) return;
    Cont *c = &g_cont[pr->cont - 1];
    uint64_t fresh = pr->used & ~c->sigs;
    if (fresh) {
        c->sigs |= fresh;
        for (PairRec *q = g_pair_all; q; q = q->all) if (q->cont == pr->cont) for (int i = 0; i < g_nsig; i++) if (fresh >> i & 1) cont_predict(q, i);
    }
    for (int i = 0; i < g_nsig; i++) if (c->sigs >> i & 1) cont_predict(pr, i);
}
/* The container around a control section: the nearest "BNSH" header below it whose file size reaches it; 0 when none. */
/* Session 8: *neg_lo (when the search fails) = the lowest address for which this failure also holds: no header lies at a
 * step between it and `control`, and what lies below does not reach it. */
/* `budget` (ticks, 0 = none): the search gives up after that long, as a failure. Measured without it (runs s8a..s8d): the
 * search below ONE pool of the loading's last frames, where no header is found, took 346-407 ms on the render thread
 * (VirtualQuery over an area cut into very many regions, memory not touched before) = the frame of 362-441 ms at the
 * start of the fight. A search that finds its container takes 0.0-0.6 ms, 5.4 ms for the largest container seen. */
static LONG64 g_cs_gaveup;
static uint64_t cont_find(uint64_t control, uint64_t *size, uint64_t *neg_lo, LONG64 budget) {
    uint64_t step = g_cscan_step, a = control & ~(step - 1), stop = control > (g_cscan_reach << 20) ? control - (g_cscan_reach << 20) : 0x10000;
    LONG64 t0 = tk();
    unsigned nstep = 0;
    *neg_lo = 0;
    if ((control >> 28) == 0x710) return 0;        /* inside the game's own image (0x7100000000 + 256 MB): a program built into the exe, no container; the image is thousands of small regions for VirtualQuery (40 ms a search, measured) */
    for (int regions = 0; a >= stop && regions < 256; regions++) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) break;
        uint64_t lo = (uint64_t)(uintptr_t)mi.BaseAddress;
        if (lo < stop) lo = stop;
        if (budget && tk() - t0 > budget) { InterlockedIncrement64(&g_cs_gaveup); *neg_lo = a + step; return 0; }
        for (; a >= lo; a -= step) {
            if (budget && (++nstep & 255) == 0 && tk() - t0 > budget) { InterlockedIncrement64(&g_cs_gaveup); *neg_lo = a + step; return 0; }
            if (g32(a) == 0x48534E42u && (g32(a + 0xC) & 0xffff) == 0xFEFFu) {
                uint64_t sz = g32(a + 0x1C);
                if (sz < 0x60 || control >= a + sz) { *neg_lo = a + (sz < step ? step : sz); return 0; }
                *size = sz;
                return a;
            }
        }
    }
    *neg_lo = a + step;
    return 0;
}
/* Session 8. A search that finds nothing reads up to 64 MB of the game's memory, one word per 4 KB: 5-8 ms, and 346 ms
 * once on cold memory (measured, run s8a). When the fighters enter, the game makes ten and more programs in ONE frame whose
 * variation lies in no container the search can find (frame 2029 of s8a: 10 searches of 7-8 ms = the 70 ms hitch), and the
 * old negative cache knew only the exact address. A failed search now leaves the INTERVAL it proved empty; an address in it
 * fails at once, an address up to 1 MB above it only has the steps in between looked at. The intervals are dropped when the
 * game lays a pool over a container's code (nvn_front_pool_made: new containers are announced that way) and after 600 frames. */
typedef struct { uint64_t lo, hi; long long frame; } NegIv;
static NegIv g_negiv[16];
static int g_negiv_i;
static LONG64 g_cs_neg_hit, g_cs_neg_ext, g_cs_search;
static int cont_range_empty(uint64_t above, uint64_t control) {      /* 1: readable and no header at a step in (above, control] */
    uint64_t step = g_cscan_step, a = control & ~(step - 1);
    while (a > above) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
        uint64_t lo = (uint64_t)(uintptr_t)mi.BaseAddress;
        for (; a > above && a >= lo; a -= step) if (g32(a) == 0x48534E42u) return 0;
    }
    return 1;
}
static int cont_stage(uint64_t control, uint64_t data, SSrc *o) {      /* as nvnProgramSetShaders reads a stage (nvn_gl.c prog_set_shaders): 0 vertex, 1 fragment, 2 compute, -1 none, -2 a stage this back end does not take */
    static const int8_t stage_of_type[16] = {-1, 0, 3, 4, 2, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    uint32_t ctl[8];
    memset(o, 0, sizeof *o);
    int len = (int)g32(control + 0x6f8);
    if (len <= 0 || len > (4 << 20)) return -1;
    memcpy(ctl, (const void *)(uintptr_t)(control + 0x6f0), 32);
    if (g32(control + 0x714) == 5) {
        o->stage = 5; o->code = (const uint8_t *)(uintptr_t)data; o->code_len = len;
        for (int k = 0; k < 3; k++) o->local[k] = g32(control + 0x748 + (uint64_t)k * 4);
        o->smem = g32(control + 0x754); o->lmem = g32(control + 0x758);
        if (ctl[3] && ctl[4]) { o->cdata = o->code + ctl[4]; o->cdata_size = ctl[3]; }
        return 2;
    }
    if (g32(data) != 0x12345678u) return -1;
    int s = stage_of_type[(g32(data + 0x30) >> 10) & 15];
    if (s < 0) return -1;
    if (s > 1) return -2;
    o->stage = s; o->code = (const uint8_t *)(uintptr_t)(data + 0x30); o->code_len = len; o->rs = s == 1 && RS_ON;      /* as ssrc_of, or the preparation makes a translation the game never asks for */
    if (ctl[3] && ctl[4]) { o->cdata = o->code - 0x30 + ctl[4]; o->cdata_size = ctl[3]; }
    return s;
}
/* Walks the container at base (size bytes, all readable): one background job per variation. Returns the variation count;
 * `tag` = 1 + the container's index, for the pairs. */
/* obase (session 7): the container is a COPY at `base` of what lies at obase in the game's memory (walked on a worker, not
 * on the game's thread): a pointer into the original is moved into the copy. 0 = walked in place / a file. */
#define CW_RB(p) ((obase && (p) >= obase && (p) < obase + size) ? (p) - obase + base : (p))
static int cont_walk(uint64_t base, uint64_t size, int tag, int *njobs, uint64_t obase) {
    uint64_t end = base + size, blk = base + (g32(base + 0x14) >> 16), voff[3] = {0, 8, 0x10}, soff[6] = {8, 0x10, 0x18, 0x20, 0x28, 0x30};
    *njobs = 0;
    if (blk + 0x28 > end || g32(blk) != 0x63737267u) return -1;      /* "grsc" */
    int nvar = (int)g32(blk + 0x1C);
    uint64_t vars = g64(blk + 0x20);
    vars = CW_RB(vars);
    if (vars < size) vars += base;                 /* not relocated yet */
    if (nvar <= 0 || nvar > 200000 || vars < base || vars + (uint64_t)nvar * 0x40 > end) return -1;
    for (int v = 0; v < nvar; v++) {
        SSrc s[3];
        int has[3] = {0, 0, 0}, bad = 0;
        for (int pi = 2; pi >= 0 && !has[0] && !has[2]; pi--) {      /* binary program first */
            uint64_t prog = g64(vars + (uint64_t)v * 0x40 + voff[pi]);
            prog = CW_RB(prog);
            if (prog && prog < size) prog += base;
            if (prog < base || prog + 0x70 > end) continue;
            for (int st = 0; st < 6; st++) {
                uint64_t code = g64(prog + soff[st]), control = 0, data = 0;
                code = CW_RB(code);
                if (code && code < size) code += base;
                if (code < base || code + 0x40 > end) continue;
                /* stage code: {u64 GPU address (the game fills it), control pointer, code pointer, u32 code size, u32 control size} */
                control = g64(code + 8); data = g64(code + 16);
                control = CW_RB(control); data = CW_RB(data);
                if (control && control < size) control += base;
                if (data && data < size) data += base;
                if (control < base || control + 0x760 > end || g32(control) != 0x98761234u) control = 0;
                if (data < base || data + 0x40 > end) data = 0;
                if (g_cscan_log && v == 0) { printf("nvn_vk_cscan:   variation 0 program %d stage slot %d: code struct at +%llx: %016llx %016llx %016llx %016llx | control +%llx, data +%llx\n", pi, st, (unsigned long long)(code - base),
                                                    (unsigned long long)g64(code), (unsigned long long)g64(code + 8), (unsigned long long)g64(code + 16), (unsigned long long)g64(code + 24), (unsigned long long)(control ? control - base : 0), (unsigned long long)(data ? data - base : 0)); }
                if (!control || !data) continue;
                SSrc one;
                int k = cont_stage(control, data, &one);
                if (k == -2) bad = 1;
                if (k < 0) continue;
                if ((uint64_t)(uintptr_t)one.code + (uint64_t)one.code_len > end || (one.cdata && ((uint64_t)(uintptr_t)one.cdata < base || (uint64_t)(uintptr_t)one.cdata + one.cdata_size > end))) continue;
                one.serial = -(v + 1);
                s[k] = one; has[k] = 1;
            }
        }
        if (bad || (!has[0] && !has[2])) continue;
        if (g_prep_frag_only && (tag == -1 || tag == -2)) { if (!has[1]) continue; has[0] = has[2] = 0; }      /* live RS_ON flip: only fragment stages change translation */
        if (tag == -3) {                           /* session 10: the index only (which code belongs to which container file) */
            uint64_t hk[3] = {0, 0, 0};
            for (int i = 0; i < 3; i++) if (has[i]) { hk[i] = ssrc_hb(&s[i]); if (i < 2 && (!g_pix_lo || (uint64_t)(uintptr_t)s[i].code < g_pix_lo)) g_pix_lo = (uint64_t)(uintptr_t)s[i].code; }
            pix_add(fnv(0xcbf29ce484222325ULL, hk, sizeof hk), g_pix_cur);      /* the key is the VARIATION (all its stages): single stage codes are shared by many containers (first attempt, run s10n3: one program announced a container, whose variations announced others: 40 files in four frames) */
            (*njobs)++;
            continue;
        }
        size_t need = 0;
        for (int i = 0; i < 3; i++) if (has[i]) need += (size_t)s[i].code_len + s[i].cdata_size + 16;
        Job *j = calloc(1, sizeof *j + need);
        uint8_t *d = j->data;
        j->cont = tag < 0 ? 0 : tag;               /* tag -1 / -2 (session 10): a container of the preparation, read from the game's data: no pair bookkeeping, its own queue (-1 made into memory, -2 into the cache only); -4: a container file announced from the index (background queue, as the scan's) */
        j->prep = tag == -4 ? 3 : tag < 0 ? -tag : 0;
        for (int i = 0; i < 3; i++) if (has[i]) job_copy_src(j, &d, i, &s[i]);
        if (tag >= 0) InterlockedAdd64(&g_cs_bytes, (LONG64)need);
        EnterCriticalSection(&g_sh_lock);
        if (holdlog_on() && !g_offline) for (int i = 0; i < 2; i++) if (has[i]) ho_note(ssrc_hb(&s[i]), tag < 0 ? 2 : 1);
        if (tag < 0 && tag != -4) job_push_prep(j); else job_push_bg(j);
        LeaveCriticalSection(&g_sh_lock);
        (*njobs)++;
    }
    return nvar;
}
/* GUEST thread, nvnProgramSetShaders (front end), once per stage handed over: `control` = the guest address of its control
 * section. A container not met before is scanned whole. */
void nvn_vk_container_seen(uint64_t control, uint64_t prog) {
    if (!g_cscan || !g_m4_on || !control || !prog) return;
    if (g_cscan_log) { static LONG nl; if (InterlockedIncrement(&nl) <= 6) { printf("nvn_vk_cscan: control %llx, variation program %llx:", (unsigned long long)control, (unsigned long long)prog); for (int i = 0; i < 16; i++) printf(" %llx", (unsigned long long)g64(prog + (uint64_t)i * 8)); printf("\n"); } }
    int from_pool = control == prog;               /* nvn_front_pool_made: a container's code section was given a pool */
    control = prog;                                /* the address the container is looked for around */
    if (from_pool && g_pix_ready) {                /* session 10: the pool's first code, looked up in the index of the game's containers: no header search needed */
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((const void *)(uintptr_t)control, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && control + 0x30 + 1024 <= (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize) {
            uint64_t k = fnv(0xcbf29ce484222325ULL, (const void *)(uintptr_t)(control + 0x30), 1024);
            int hit = 0;
            for (int f = 0; f < 1024; f++) if (g_pix_pool[f] == k && k) {
                hit = 1;
                if (g_pix_announced[f]) continue;
                Job *j = calloc(1, sizeof *j);
                j->kind = 8; j->cont = f;
                EnterCriticalSection(&g_sh_lock);
                job_push(j);
                LeaveCriticalSection(&g_sh_lock);
            }
            InterlockedIncrement64(hit ? &g_pix_pool_hit : &g_pix_pool_miss);
            if (hit) return;
            {   /* session 11: which pools the index does not know (first 12) */
                static LONG nl;
                if (InterlockedIncrement(&nl) <= 12) {
                    const uint8_t *b = (const uint8_t *)(uintptr_t)control;
                    printf("nvn_vk_prep: pool at %llx NOT in the index (frame %lld, %s): region of %llu KB from %llx; first words %02x%02x%02x%02x %02x%02x%02x%02x, at +0x30: %02x%02x%02x%02x %02x%02x%02x%02x\n", (unsigned long long)control, (long long)nvn_front_frame_next(), g_in_fight ? "IN A FIGHT" : "no fight",
                           (unsigned long long)(mi.RegionSize >> 10), (unsigned long long)(uintptr_t)mi.BaseAddress, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[0x30], b[0x31], b[0x32], b[0x33], b[0x34], b[0x35], b[0x36], b[0x37]);
                }
            }
        }
    }
    unsigned ns = (unsigned)((control * 0x9E3779B97F4A7C15ull) >> 54);
    static int negiv_on = -1;
    if (negiv_on < 0) negiv_on = !(getenv("WT_VK_CSCAN_NEGIV") && !atoi(getenv("WT_VK_CSCAN_NEGIV")));      /* =0: every address searched, as before session 8 */
    long long frame = nvn_front_frame_next();
    int ext = -1;
    uint64_t ext_hi = 0;
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < g_ncont; i++) if (control - g_cont[i].base < g_cont[i].size) {
        if (!memcmp(g_cont[i].head, (const void *)(uintptr_t)g_cont[i].base, 32)) { LeaveCriticalSection(&g_sh_lock); return; }
        g_cont[i].size = 0;                        /* the memory holds something else now */
    }
    if (g_cont_neg[ns] == control) { LeaveCriticalSection(&g_sh_lock); return; }
    /* Session 10: near a fight a program handed over is NOT searched for its container when the index of the game's
     * containers exists. PINNED (runs s10ip Intel, s10n5 NVIDIA): the main thread's 100-300 ms inside nvnProgramSetShadersExt
     * in fight frames were this search (27-272 ms a call, "search" part of the nvn_setsh line; its 10 ms budget is only
     * looked at every 256 steps and a step can be a page fault on memory the system had trimmed). The index names the
     * container from the program's variation instead (job_prog), and its stages are in the cache from the preparation. */
    if (!from_pool && g_pix_ready && fight_recent()) { g_cs_skipped++; LeaveCriticalSection(&g_sh_lock); return; }
    if (from_pool) memset(g_negiv, 0, sizeof g_negiv);
    else if (negiv_on) for (int i = 0; i < 16; i++) {
        NegIv *v = &g_negiv[i];
        if (!v->hi || frame - v->frame >= 600) continue;
        if (control >= v->lo && control <= v->hi) { g_cs_neg_hit++; LeaveCriticalSection(&g_sh_lock); return; }
        if (control > v->hi && control - v->hi <= (1u << 20)) { ext = i; ext_hi = v->hi; }
    }
    LeaveCriticalSection(&g_sh_lock);
    LONG64 t0 = tk();
    if (ext >= 0 && cont_range_empty(ext_hi, control)) {      /* nothing new between the proved interval and this address: the same failure */
        EnterCriticalSection(&g_sh_lock);
        if (g_negiv[ext].hi == ext_hi) g_negiv[ext].hi = control;
        g_cs_neg_ext++;
        LeaveCriticalSection(&g_sh_lock);
        nvn_setsh_part[2] += tk() - t0; InterlockedAdd64(&g_cs_tk, tk() - t0);
        return;
    }
    uint64_t size = 0, neg_lo = 0, base = 0;
    {   /* the budget: 10 ms; 20 ms for a pool outside a fight (loading). WT_VK_CSCAN_BUDGET=<ms> (0 = none, as before session 8) */
        static int bms = -1; static LONG64 fqq;
        if (bms < 0) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); fqq = f.QuadPart; bms = getenv("WT_VK_CSCAN_BUDGET") ? atoi(getenv("WT_VK_CSCAN_BUDGET")) : 10; }
        base = cont_find(control, &size, &neg_lo, (LONG64)bms * (from_pool && !fight_recent() ? 2 : 1) * fqq / 1000);
    }
    InterlockedIncrement64(&g_cs_search);
    nvn_setsh_part[2] += tk() - t0;
    if (g_cscan_log && (control >> 28) != 0x710) {
        static LONG nl, nl2;
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        double ms = (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart;
        if (InterlockedIncrement(&nl) <= 40 || (ms > 2.0 && InterlockedIncrement(&nl2) <= 200)) { printf("nvn_vk_cscan: frame %lld: control %llx -> container %llx (%llu KB), %.1f ms%s\n", frame, (unsigned long long)control, (unsigned long long)base, (unsigned long long)(size >> 10), ms, from_pool ? " (pool)" : ""); fflush(stdout); }
    }
    if (!base) {
        EnterCriticalSection(&g_sh_lock);
        g_cont_neg[ns] = control;
        if (neg_lo && !from_pool) { NegIv *v = &g_negiv[g_negiv_i++ & 15]; v->lo = neg_lo < control ? neg_lo : control; v->hi = control; v->frame = frame; }
        LeaveCriticalSection(&g_sh_lock);
        InterlockedAdd64(&g_cs_tk, tk() - t0);
        return;
    }
    uint64_t id = fnv(0xcbf29ce484222325ULL, (const void *)(uintptr_t)base, 32);
    {   uint32_t no = g32(base + 0x10);            /* the file name */
        if (no && no + 2 < size) id = fnv(id, (const void *)(uintptr_t)(base + no), strnlen((const char *)(uintptr_t)(base + no), (size_t)(size - no) < 96 ? (size_t)(size - no) : 96)); }
    int idx = -1, known = 0;
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < g_ncont; i++) if (g_cont[i].id == id) { idx = i; known = g_cont[i].size != 0 || g_cont[i].nvar > 0; if (g_cont[i].base == base && g_cont[i].size) { LeaveCriticalSection(&g_sh_lock); return; } }
    if (idx < 0 && g_ncont < 1024) { idx = g_ncont++; memset(&g_cont[idx], 0, sizeof g_cont[idx]); g_cont[idx].id = id; }
    if (idx >= 0) { g_cont[idx].base = base; g_cont[idx].size = size; memcpy(g_cont[idx].head, (const void *)(uintptr_t)base, 32); }
    LeaveCriticalSection(&g_sh_lock);
    if (idx < 0 || known) return;                  /* the same file loaded again at another address: its pairs are known */
    if (!(getenv("WT_VK_CSCAN_INLINE") && atoi(getenv("WT_VK_CSCAN_INLINE")))) {
        /* Session 7: the walk (hashing and copying every variation: 20-70 ms for a fighter's effect container, measured as
         * "main: graphics call: nvnProgramSetShadersExt" in the frames where the fighters enter, runs s7fn2 / s7fi2 / s7gn2)
         * is done by a worker on a COPY of the container; the game's thread only pays the copy. WT_VK_CSCAN_INLINE=1 = as before. */
        Job *j = calloc(1, sizeof *j);
        void *copy = malloc((size_t)size);
        if (j && copy) {
            LONG64 tc = tk();
            memcpy(copy, (const void *)(uintptr_t)base, (size_t)size);
            nvn_setsh_part[3] += tk() - tc;
            j->kind = 4; j->cont = idx + 1; j->cbase = (uint64_t)(uintptr_t)copy; j->csize = size; j->cobase = base;
            g_cont[idx].nvar = 1;
            InterlockedIncrement64(&g_cs_scans); InterlockedAdd64(&g_cs_tk, tk() - t0);
            EnterCriticalSection(&g_sh_lock);
            job_push(j);
            LeaveCriticalSection(&g_sh_lock);
            return;
        }
        free(j); free(copy);
    }
    int njobs = 0, nvar = cont_walk(base, size, idx + 1, &njobs, 0);
    g_cont[idx].nvar = nvar > 0 ? nvar : 1;
    InterlockedIncrement64(&g_cs_scans); InterlockedAdd64(&g_cs_vars, nvar > 0 ? nvar : 0); InterlockedAdd64(&g_cs_jobs, njobs); InterlockedAdd64(&g_cs_tk, tk() - t0);
    if (g_cscan_log || nvar < 0) {
        uint32_t no = g32(base + 0x10);
        char name[64] = "";
        if (no && no + 2 < size) snprintf(name, sizeof name, "%.60s", (const char *)(uintptr_t)(base + no));
        printf("nvn_vk_cscan: container #%d \"%s\" at %llx, %llu KB, %d variations, %d queued (frame %lld, %s)%s\n", idx, name, (unsigned long long)base, (unsigned long long)(size >> 10), nvar, njobs, nvn_front_frame_next(),
               g_in_fight ? "IN A FIGHT" : "no fight", nvar < 0 ? ": NOT UNDERSTOOD (no grsc block or variation array out of the file)" : "");
        fflush(stdout);
    }
}
/* ---------------------------------------------------------------- Session 10: the PREPARATION, in the game, in the background
 * Whether a stage is ready must not depend on WHEN the game hands its container over (session 9: every hold left in a fight
 * came from one container handed over about 300 frames into the fight). With a library per stage (WT_VK_GPL=2) a stage
 * needs no partner and no pass, so every stage of every container of the game's data can be made ahead: this thread reads the
 * containers (the folder tools_vk/bnsh_extract.py writes from data.arc: ..\cache\vk_containers, or WT_VK_CONTAINERS), largest
 * first (the largest is the effect container every fight of the test hands over at "GO"), and queues each variation on g_pq.
 * The workers make stage + module + library exactly as for a program the game hands over, keyed by the same code hash, so
 * when the game does hand the container over every stage is found made. Workers on this queue run below normal priority
 * (lowest, and at most g_prep_fight_cap of them, in a fight); the game's own work always goes first; nobody waits for it.
 * At the end the driver's pipeline cache is written, so a later start pays file reads and cache hits only.
 * WT_VK_PREP=0 off, =1 on also without libraries (stages only); WT_VK_PREP_FIGHT=<n> workers in a fight (0 = pause). */
#include <psapi.h>
static int g_prep_nfiles, g_prep_read, g_prep_bad;
static volatile int g_prep_marked;
static LONG64 g_prep_t0, g_prep_t1, g_prep_vars, g_prep_fight_frames;
static HANDLE g_prep_thread;
static char g_prep_marker[300];
static void pcache_save(void);
static volatile int g_store_pct;
#include "nvn_vk_store.c"                          /* session 11: the container store made by the host from data.arc */
static int prepfile_cmp(const void *a, const void *b) { const PrepFile *x = a, *y = b; return x->size < y->size ? 1 : x->size > y->size ? -1 : strcmp(x->name, y->name); }
#define printf rpt_printf                  /* [Recomps#1] m4_report calls it inside its report: in order there, at once elsewhere */
static void prep_line(const char *what) {
    PROCESS_MEMORY_COUNTERS_EX pm;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    long long made = 0, libs = 0;
    memset(&pm, 0, sizeof pm); pm.cb = sizeof pm;
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm);
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < 4096; i++) for (VStage *v = g_vstage[i]; v; v = v->next) { if (v->ok) made++; for (int c = 0; c < 2; c++) { if (v->lib[c]) libs++; if (v->lib2[c]) libs++; } }
    long long q = (long long)g_pq_queued, d = (long long)g_pq_done;
    LeaveCriticalSection(&g_sh_lock);
    printf("nvn_vk_prep: %s: %d of %d containers read, %lld variations, %lld of %lld done by the workers, %.1f s after its start (frame %lld, %s); stage variants in memory %lld, stage libraries %lld; process memory: %llu MB private, %llu MB working set\n",
           what, g_prep_read, g_prep_nfiles, (long long)g_prep_vars, d, q, (double)((g_prep_t1 ? g_prep_t1 : tk()) - g_prep_t0) / (double)fq.QuadPart, (long long)nvn_front_frame_next(), g_in_fight ? "IN A FIGHT" : "no fight",
           made, libs, (unsigned long long)(pm.PrivateUsage >> 20), (unsigned long long)(pm.WorkingSetSize >> 20));
    fflush(stdout);
}
#undef printf
static int prep_list(const char *dir) {
    char pat[300];
    WIN32_FIND_DATAA fd;
    g_prep_nfiles = 0;
    for (int k = 0; k < 2; k++) {                  /* [witchtime] *.dat: B3's shader archives (dat_walk) */
        snprintf(pat, sizeof pat, k ? "%s/*.dat" : "%s/*.bnsh", dir);
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do { if (g_prep_nfiles < 1024 && strlen(fd.cFileName) < 40) { strcpy(g_prep_file[g_prep_nfiles].name, fd.cFileName); g_prep_file[g_prep_nfiles++].size = fd.nFileSizeLow; } } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    return g_prep_nfiles;
}
/* The forced-output variants (job_prep's need): an archive queued alone never meets its fragment stages, so the vertex
 * variant that declares the inputs the vertex code never writes was translated only when the game handed the program over,
 * racing the first draw (fresh cache, cutscene run: 5 holds of 13-27 ms, all autoshadereff.dat). autoshadereff.dat comes with
 * autoshadereffInfo.bxm (big-endian binary XML): a VertexShaderHolder's OutputLayout and a PixelShaderHolder's InputLayout;
 * the 3 holds whose fragment the log named were pairs of equal layouts. Equal layouts give 10,971 pairs; with the stage
 * records of a played cache they hold 45 (vertex code, forced outputs) variants, the 5 of the holds among them (a vertex
 * layout that merely covers the fragment's gives 146,197 pairs, the same 45). Each is queued as a pair job (job_prep), whose
 * plain stages are hits of the preparation's own table (g_prep_st): only the forced-output variants are new. WT_VK_PREP_PAIRS=0 off.
 * The file is untrusted: every offset is checked. Returns the pair jobs queued. */
static int dat_pairs(const uint8_t *b, uint64_t n, const SSrc *src, uint32_t cnt, const char *path, int *njobs) {
    char bp[400];
    size_t pl = strlen(path);
    if (!prep_pairs_on() || pl < 4 || pl + 8 >= sizeof bp) return 0;
    snprintf(bp, sizeof bp, "%.*sInfo.bxm", (int)(pl - 4), path);
    FILE *fp = fopen(bp, "rb");
    if (!fp) return 0;
    uint8_t *x = malloc(1 << 20);
    size_t xn = x ? fread(x, 1, (1 << 20) - 1, fp) : 0;
    fclose(fp);
    uint64_t a = (uint64_t)(uintptr_t)b;
    uint32_t no = g32(a + 0x10), nl = (uint64_t)no + 4 <= n ? g32(a + no) : 0;
    if (!x || xn < 16 || memcmp(x, "BXM", 4) || !nl || nl > 256 || (uint64_t)no + 4 + (uint64_t)cnt * nl > n) { free(x); return 0; }
    x[xn] = 0;
#define BE16(o) ((uint32_t)x[o] << 8 | x[(o) + 1])
    uint32_t nn = BE16(8), nd = BE16(10), dof = 16 + nn * 8, sof = dof + nd * 4;
    int *ent = calloc(nn, sizeof *ent);            /* per node: 1 + its entry in the archive, the sign its kind (vertex > 0) */
    uint32_t *lay = calloc(nn, sizeof *lay);
    int pairs = 0;
    for (uint32_t i = 0; ent && lay && sof < xn && i < nn; i++) {
        uint32_t ac = BE16(16 + i * 8 + 4), di = BE16(16 + i * 8 + 6), o;
        if (di + 1ull + ac > nd || (o = BE16(dof + di * 4)) >= xn - sof) continue;
        const char *nm = (const char *)x + sof + o, *sn = NULL, *ext = !strcmp(nm, "VertexShaderHolder") ? ".vso" : !strcmp(nm, "PixelShaderHolder") ? ".pso" : NULL;
        if (!ext) continue;
        const char *want = ext[1] == 'v' ? "OutputLayout" : "InputLayout";
        for (uint32_t k = 0; k < ac; k++) {
            uint32_t an = BE16(dof + (di + 1 + k) * 4), av = BE16(dof + (di + 1 + k) * 4 + 2);
            if (an >= xn - sof || av >= xn - sof) continue;
            if (!strcmp((const char *)x + sof + an, "ShaderName")) sn = (const char *)x + sof + av;
            else if (!strcmp((const char *)x + sof + an, want)) lay[i] = (uint32_t)strtoul((const char *)x + sof + av, NULL, 16);
        }
        char full[300];
        if (!sn || snprintf(full, sizeof full, "%s%s", sn, ext) >= (int)nl) continue;
        for (uint32_t e = 0; e < cnt; e++)
            if (src[e].code && !strncmp((const char *)(uintptr_t)(a + no + 4 + (uint64_t)e * nl), full, nl)) { ent[i] = (ext[1] == 'v' ? 1 : -1) * (int)(e + 1); break; }
    }
#undef BE16
    for (uint32_t v = 0; ent && lay && v < nn && !g_m4_quit; v++) {
        if (ent[v] <= 0 || src[ent[v] - 1].stage != 0) continue;
        for (uint32_t f = 0; f < nn; f++) {
            if (ent[f] >= 0 || lay[f] != lay[v] || src[-ent[f] - 1].stage != 1) continue;
            const SSrc *sv = &src[ent[v] - 1], *sf = &src[-ent[f] - 1];
            Job *j = calloc(1, sizeof *j + (size_t)sv->code_len + sv->cdata_size + sf->code_len + sf->cdata_size + 32);
            uint8_t *d = j->data;
            j->prep = 2; j->dat = 1;
            job_copy_src(j, &d, 0, sv);
            job_copy_src(j, &d, 1, sf);
            EnterCriticalSection(&g_sh_lock);
            while (g_pq_queued - g_pq_done > 600 && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);      /* as prep_main: not more than 600 copies of code waiting */
            job_push_prep(j);
            LeaveCriticalSection(&g_sh_lock);
            (*njobs)++; pairs++;
        }
    }
    free(ent); free(lay); free(x);
    printf("nvn_vk_prep: %s: %d (vertex, fragment) pairs of equal layouts queued for their forced-output variants (WT_VK_PREP_PAIRS=0: off)\n", bp, pairs);
    fflush(stdout);
    return pairs;
}
/* [witchtime] B3's shaders are not BNSH containers: root_000.pkz holds PlatinumGames DAT archives (shader.dat, shadereff*.dat,
 * ...; vks_build_pkz copies them to the store) whose .vso / .pso / .hso / .dso / .cso entries are each ONE stage as
 * nvnProgramSetShaders gets it: at +8 u32 control size, control offset, data size, data offset. The SSrc is built as
 * nvn_gl.c's prog_set_shaders_ + ssrc_of build it, so the hash is the game's own (7,812 of the 8,024 stages were in the
 * cache of a played run). The files hold no pairs: each stage is queued alone (j->dat; job_prep gives a vertex stage no lib2); the
 * pairs of autoshadereff.dat come from its Info.bxm (dat_pairs).
 * Returns the stages queued, -1 when the file is not a DAT archive. The file is untrusted: every offset is checked. */
static int dat_walk(const uint8_t *b, uint64_t n, int *njobs, const char *path) {
    static const int8_t stage_of_type[16] = {-1, 0, 3, 4, 2, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    uint64_t a = (uint64_t)(uintptr_t)b;
    if (n < 0x20 || g32(a) != 0x00544144u) return -1;
    uint32_t cnt = g32(a + 4), oo = g32(a + 8), so = g32(a + 0x14);
    if ((uint64_t)oo + cnt * 4ull > n || (uint64_t)so + cnt * 4ull > n) return -1;
    int nv = 0;
    SSrc *srcs = calloc(cnt ? cnt : 1, sizeof *srcs);      /* each entry's stage, for dat_pairs (the code points into b) */
    for (uint32_t i = 0; i < cnt && !g_m4_quit; i++) {
        uint32_t off = g32(a + oo + i * 4ull), sz = g32(a + so + i * 4ull);
        if (off > n || sz > n - off || sz < 0x18) continue;
        uint64_t f = a + off;
        uint32_t csz = g32(f + 8), coff = g32(f + 12), dsz = g32(f + 16), doff = g32(f + 20);
        if (coff > sz || csz > sz - coff || csz < 0x760 || doff > sz || dsz > sz - doff || dsz < 0x40 || g32(f + coff) != 0x98761234u) continue;
        uint64_t ctl = f + coff, data = f + doff;
        uint32_t len = g32(ctl + 0x6f8), csize = g32(ctl + 0x6fc), cofs = g32(ctl + 0x700), at;
        SSrc s;
        int slot, has_c;
        memset(&s, 0, sizeof s);
        if (g32(ctl + 0x714) == 5) {               /* compute: the code at control +0x708 (nvn_gl.c compute_code), no program header */
            if (g_prep_frag_only) continue;
            at = g32(ctl + 0x708);
            if (at >= (1u << 20)) at = 0;
            if (cofs >= at) cofs -= at;
            has_c = cofs != 0;
            s.stage = 5; slot = 2;
            for (int k = 0; k < 3; k++) s.local[k] = g32(ctl + 0x748 + k * 4ull);
            s.smem = g32(ctl + 0x754); s.lmem = g32(ctl + 0x758);
        } else {
            if (g32(data) != 0x12345678u || (s.stage = stage_of_type[(g32(data + 0x30) >> 10) & 15]) < 0) continue;
            if (g_prep_frag_only && s.stage != 1) continue;
            has_c = cofs >= 0x30;
            at = 0x30; cofs -= has_c ? 0x30 : cofs;      /* the constants' offset is from the data's start; kept relative to the code */
            slot = s.stage == 0 ? 0 : 1;
            if (s.stage == 4) memcpy(s.tess, (const void *)(uintptr_t)(ctl + 0x738), 16);
        }
        if (at > dsz || !len || len > dsz - at) continue;
        s.code = (const uint8_t *)(uintptr_t)(data + at); s.code_len = (int)len; s.rs = s.stage == 1 && RS_ON;      /* as ssrc_of */
        if (csize && has_c && cofs <= dsz - at && csize <= dsz - at - cofs) { s.cdata = s.code + cofs; s.cdata_size = csize; }
        Job *j = calloc(1, sizeof *j + (size_t)s.code_len + s.cdata_size + 16);
        uint8_t *d = j->data;
        j->prep = 2; j->dat = 1;
        job_copy_src(j, &d, slot, &s);
        EnterCriticalSection(&g_sh_lock);
        job_push_prep(j);
        LeaveCriticalSection(&g_sh_lock);
        (*njobs)++; nv++;
        if (srcs) srcs[i] = s;
    }
    if (!g_prep_frag_only && srcs) dat_pairs(b, n, srcs, cnt, path, njobs);
    free(srcs);
    return nv;
}
static DWORD WINAPI prep_main(void *arg) {
    /* session 11: the default store is the one the HOST writes (nvn_vk_store.c: 393 containers of effect / container files
     * + the layout archives' ones); the folder of the Python tool (..\cache\vk_containers) is used only when named. */
    const char *dir = getenv("WT_VK_CONTAINERS") ? getenv("WT_VK_CONTAINERS") : "../cache/vk_containers2";
    char path[400];
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    (void)arg;
    /* Session 12: the store belongs to ONE data.arc. `store_source.txt` in the store's folder holds the archive's size and
     * modification time; an archive that differs (a game update, another dump) makes the store stale: its *.bnsh files and
     * the preparation's marker are removed and the store is built again. A store without the file (made before session 12)
     * is taken as belonging to the archive that is there now and gets the file. */
    if (!g_prep_frag_only) {
    char stamp[96] = "", spath[400];
    int stale = 0;
    {   const char *rom = getenv("WT_ROMFS");
        char arc[400];
        WIN32_FILE_ATTRIBUTE_DATA fa;
        snprintf(arc, sizeof arc, "%s/root_000.pkz", rom && rom[0] ? rom : "../romfs");      /* [witchtime] the archive the shaders come from */
        if (GetFileAttributesExA(arc, GetFileExInfoStandard, &fa)) snprintf(stamp, sizeof stamp, "root_000.pkz size %llu time %08lx%08lx\n", (unsigned long long)(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow), (unsigned long)fa.ftLastWriteTime.dwHighDateTime, (unsigned long)fa.ftLastWriteTime.dwLowDateTime);
        snprintf(spath, sizeof spath, "%s/store_source.txt", dir);
        FILE *sf = fopen(spath, "rb");
        char was[96] = "";
        if (sf) { if (!fgets(was, sizeof was, sf)) was[0] = 0; fclose(sf); }
        if (stamp[0] && was[0] && strcmp(stamp, was)) {
            stale = 1;
            printf("nvn_vk_store: STALE: the container store in %s was made from another data.arc (%.60s now: %.60s): its files and the preparation's marker are removed, the store is built again\n", dir, was, stamp);
            if (prep_list(dir)) for (int i = 0; i < g_prep_nfiles; i++) { snprintf(path, sizeof path, "%s/%s", dir, g_prep_file[i].name); DeleteFileA(path); }
            DeleteFileA(g_prep_marker); g_prep_marked = 0;
            DeleteFileA(spath);
        }
    }
    snprintf(path, sizeof path, "%s/store_building.txt", dir);
    if (!prep_list(dir) || GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
        g_prep_state = 5;                          /* the store is being built: the progress overlay says so */
        vks_build_pkz(dir);
        prep_list(dir);
        stale = 1;
    }
    if (stamp[0] && g_prep_nfiles && (stale ||GetFileAttributesA(spath) == INVALID_FILE_ATTRIBUTES)) { FILE *sf = fopen(spath, "wb"); if (sf) { fputs(stamp, sf); fclose(sf); } }
    if (!g_prep_nfiles) {
        g_prep_state = 3;
        printf("nvn_vk_prep: NO PREPARATION: no *.bnsh / *.dat file in %s and none could be made from the game's data. A container the game hands over inside a fight will be translated and compiled at its draws.\n", dir);
        return 0;
    }
    g_prep_state = 0;
    qsort(g_prep_file, (size_t)g_prep_nfiles, sizeof g_prep_file[0], prepfile_cmp);
    snprintf(g_prep_dir, sizeof g_prep_dir, "%s", dir);
    {   /* the index: every stage code of every file -> its file (hashing only) */
        LONG64 ti = tk();
        long long bytes = 0;
        for (int i = 0; i < g_prep_nfiles && !g_m4_quit; i++) {
            snprintf(path, sizeof path, "%s/%s", dir, g_prep_file[i].name);
            FILE *fp = fopen(path, "rb");
            if (!fp) continue;
            size_t n = g_prep_file[i].size;
            uint8_t *raw = n >= 0x60 ? malloc(n + 128) : NULL, *buf = raw ? raw + 16 : NULL;
            /* the magic first: B3's store is all DAT archives (57 MB), none of them indexed, read here at every start for nothing */
            if (buf && fread(buf, 1, 4, fp) == 4 && g32((uint64_t)(uintptr_t)buf) == 0x48534E42u && fread(buf + 4, 1, n - 4, fp) == n - 4) {
                int nj = 0;
                g_pix_cur = i; g_pix_lo = 0;
                cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, -3, &nj, 0);
                if (g_pix_lo && g_pix_lo + 1024 <= (uint64_t)(uintptr_t)buf + n) g_pix_pool[i] = fnv(0xcbf29ce484222325ULL, (const void *)(uintptr_t)g_pix_lo, 1024);
                bytes += (long long)n;
                {   uint32_t no = g32((uint64_t)(uintptr_t)buf + 0x10);
                    char nm[48] = "";
                    if (no && no + 40 < n) snprintf(nm, sizeof nm, "%.40s", (const char *)buf + no);
                    g_prep_file[i].layout = strstr(nm, "ArchiveShader") != NULL;
                }
            }
            free(raw);
            fclose(fp);
        }
        for (int i = 0; i < g_prep_keep && i < 1024; i++) g_pix_announced[i] = 1;      /* made into memory by this thread anyway */
        g_pix_ready = 1;
        printf("nvn_vk_prep: index of the game's containers ready %.1f s after the start of the preparation (frame %lld): %d files, %lld MB, %lld (variation, file) entries, %lld of them a variation that another file holds too\n", (double)(tk() - ti) / (double)fq.QuadPart, (long long)nvn_front_frame_next(), g_prep_nfiles, bytes >> 20, (long long)g_pix_n, (long long)g_pix_shared);
        fflush(stdout);
    }
    } else if (!g_prep_nfiles) {
        g_prep_state = 3;
        return 0;
    }
    int todo = g_prep_marked && g_prep_nfiles > g_prep_keep ? g_prep_keep : g_prep_nfiles;      /* marked: an earlier run prepared everything; only the containers kept in memory */
    if (getenv("WT_VK_PREP_LIMIT") && atoi(getenv("WT_VK_PREP_LIMIT")) > 0 && atoi(getenv("WT_VK_PREP_LIMIT")) < todo) { todo = atoi(getenv("WT_VK_PREP_LIMIT")); g_prep_limited = 1; printf("nvn_vk_prep: TEST: only the first %d containers are prepared (WT_VK_PREP_LIMIT): no marker will be written\n", todo); }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    g_prep_t0 = tk();
    g_prep_state = 1;
    prep_line("start");
    LONG64 last = tk();
    /* session 11, the ORDER: (1) the files whose pool an earlier run saw laid INSIDE a fight (late_containers.txt), (2) the
     * layout archives' containers, smallest first (124 files, 9.6 MB: 12 of the 13 pools laid inside the first fight of run
     * s11n1 were of this kind: the fight's own screen layouts), (3) the others, largest first as before. Containers kept in
     * memory (WT_VK_PREP_KEEP, off) keep their old place: the first g_prep_keep of the size order. */
    static int ord[1024];
    int no = 0, nlate = 0, nlay = 0;
    {   FILE *lf = fopen(vkc_file("late_containers.txt"), "rb");
        char ln[80];
        while (lf && fgets(ln, sizeof ln, lf)) { ln[strcspn(ln, "\r\n")] = 0; for (int i = 0; i < g_prep_nfiles; i++) if (!strcmp(ln, g_prep_file[i].name)) g_prep_file[i].late = 1; }
        if (lf) fclose(lf);
    }
    for (int i = 0; i < g_prep_keep && i < g_prep_nfiles; i++) ord[no++] = i;
    for (int i = g_prep_keep > 0 ? g_prep_keep : 0; i < g_prep_nfiles; i++) if (g_prep_file[i].late) { ord[no++] = i; nlate++; }
    for (int i = g_prep_nfiles - 1; i >= (g_prep_keep > 0 ? g_prep_keep : 0); i--) if (!g_prep_file[i].late && g_prep_file[i].layout) { ord[no++] = i; nlay++; }
    for (int i = g_prep_keep > 0 ? g_prep_keep : 0; i < g_prep_nfiles; i++) if (!g_prep_file[i].late && !g_prep_file[i].layout) ord[no++] = i;
    printf("nvn_vk_prep: order: %d file(s) whose pool an earlier run saw laid inside a fight, then %d layout-archive containers (smallest first), then %d others (largest first)\n", nlate, nlay, no - nlate - nlay);
    for (int oi = 0; oi < todo && !g_m4_quit; oi++) {
        int i = ord[oi];
        snprintf(path, sizeof path, "%s/%s", dir, g_prep_file[i].name);
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        size_t n = g_prep_file[i].size;
        uint8_t *raw = n >= 0x60 ? malloc(n + 128) : NULL, *buf = raw ? raw + 16 : NULL;
        if (buf && fread(buf, 1, n, fp) != n) buf = NULL;
        if (buf && g32((uint64_t)(uintptr_t)buf) == 0x48534E42u) {
            int nj = 0, nv = cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, i < g_prep_keep ? -1 : -2, &nj, 0);
            if (nv < 0) g_prep_bad++; else g_prep_vars += nv;
        } else if (buf) {
            int nj = 0, nv = dat_walk(buf, (uint64_t)n, &nj, path);
            if (nv < 0) g_prep_bad++; else g_prep_vars += nv;
        }
        free(raw);                                  /* the jobs hold their own copy of the code */
        fclose(fp);
        g_prep_read = oi + 1;
        if (i == g_prep_keep - 1) {                /* the containers made into memory alone, so that their end is in the log */
            EnterCriticalSection(&g_sh_lock);
            while (g_pq_done < g_pq_queued && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 100);
            LeaveCriticalSection(&g_sh_lock);
            prep_line("the containers made into memory (the largest first) are done");
        }
        EnterCriticalSection(&g_sh_lock);          /* not more than 600 copies of code waiting */
        while (g_pq_queued - g_pq_done > 600 && !g_m4_quit) {
            SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
            if (tk() - last > 10 * fq.QuadPart) { last = tk(); LeaveCriticalSection(&g_sh_lock); prep_line("progress"); EnterCriticalSection(&g_sh_lock); }
        }
        LeaveCriticalSection(&g_sh_lock);
    }
    EnterCriticalSection(&g_sh_lock);
    while (g_pq_done < g_pq_queued && !g_m4_quit) {
        SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
        if (tk() - last > 10 * fq.QuadPart) { last = tk(); LeaveCriticalSection(&g_sh_lock); prep_line("progress"); EnterCriticalSection(&g_sh_lock); }
    }
    int whole = g_pq_done == g_pq_queued && g_prep_read == todo;
    LeaveCriticalSection(&g_sh_lock);
    {   /* TEST ONLY, WT_VK_PREP_END_AT=<frame>: the end below is held back until that game frame (to place it in a fight or a loading screen) */
        LONG64 at = getenv("WT_VK_PREP_END_AT") ? atoll(getenv("WT_VK_PREP_END_AT")) : 0;
        while (whole && at > 0 && nvn_front_frame_next() < at && !g_m4_quit) Sleep(5);
        while (whole && at < 0 && g_battle_frames < -at && !g_m4_quit) Sleep(1);      /* a negative value: that many battle frames after the first one */
        if (g_m4_quit && at) whole = 0;
    }
    g_prep_t1 = tk();
    printf("nvn_vk_prep: into the cache only: %lld stage variants (%lld read from a record of an earlier run, the others translated now), %lld stage libraries compiled and released, %lld met again in a later variation, %lld left to the game's own path (already handed over); worker time: %.0f s stages, %.0f s libraries; at most %d workers at a time (%d in a fight)\n",
           (long long)g_prep_stages, (long long)g_prep_fromrec, (long long)g_prep_libs, (long long)g_prep_dup, (long long)g_prep_had, (double)g_prep_tr_tk / (double)fq.QuadPart, (double)g_prep_lib_tk / (double)fq.QuadPart, g_prep_cap, g_prep_fight_cap);
    if (whole && g_prep_marked) { g_prep_state = 2; prep_line("FINISHED (the containers kept in memory; the rest was prepared by an earlier run)"); }
    else if (whole) {
        g_prep_state = 2;
        prep_line("FINISHED: every stage of every container of the game's data is made");
        /* session 12: NOT saved here any more (see pcache_save_at: this thread serialising the live cache during play was the
         * owner's freeze). The render thread writes cache and marker inside the next held loading screen, or the exit path does. */
        if (getenv("WT_VK_PCSAVE") && !strcmp(getenv("WT_VK_PCSAVE"), "prep")) pcache_save_at(2, 1);
        else InterlockedExchange(&g_pcsave_want, 1);
        printf("nvn_vk_prep: %d containers not understood; frames of a fight that passed while the preparation ran: %lld; %s\n", g_prep_bad, (long long)g_prep_fight_frames,
               g_pcsave_want ? "the pipeline cache and the marker are written inside the next held loading screen or at exit (not by this thread during play)" : "pipeline cache written by this thread at once (WT_VK_PCSAVE=prep)");
        fflush(stdout);
    } else prep_line("STOPPED before its end (the game is closing)");
    return 0;
}
/* WT_VK_SWEEP_LOG=1 (a measurement, off by default): WHEN do a container's bytes arrive in the game's memory? Every 2 s a
 * thread looks at the first words of every committed, writable 4 KB step of the process (ReadProcessMemory: memory given
 * back meanwhile is a failed call, not a fault) and prints each container header the first time it is seen at an address. */
static DWORD WINAPI sweep_main(void *arg) {
    static struct { uint64_t a; uint32_t size; } seen[4096];
    int nseen = 0;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    HANDLE me = GetCurrentProcess();
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (!g_m4_quit) {
        Sleep(2000);
        LONG64 t0 = tk();
        long long steps = 0, frame0 = nvn_front_frame_next();
        int fresh = 0;
        uint64_t a = 0x10000;
        MEMORY_BASIC_INFORMATION mi;
        while (a < 0x7ffffffe0000ull && VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) && !g_m4_quit) {
            uint64_t lo = (uint64_t)(uintptr_t)mi.BaseAddress, hi = lo + mi.RegionSize;
            if (mi.State == MEM_COMMIT && mi.Protect == PAGE_READWRITE && mi.Type != MEM_IMAGE && (lo >> 28) != 0x710)
                for (uint64_t p = (lo + 0xfff) & ~0xfffull; p + 0x40 <= hi; p += 0x1000) {
                    uint32_t hd[8];
                    SIZE_T got = 0;
                    steps++;
                    if (!ReadProcessMemory(me, (const void *)(uintptr_t)p, hd, 32, &got) || got != 32) break;
                    if (hd[0] != 0x48534E42u || (hd[3] & 0xffff) != 0xFEFFu || hd[7] < 0x60 || hd[7] > (64u << 20)) continue;
                    int k;
                    for (k = 0; k < nseen; k++) if (seen[k].a == p && seen[k].size == hd[7]) break;
                    if (k < nseen || nseen == 4096) continue;
                    seen[nseen].a = p; seen[nseen++].size = hd[7];
                    fresh++;
                    if (hd[7] >= (256u << 10)) printf("nvn_vk_sweep: a container of %u KB is in memory at %llx, first seen by the sweep that began at frame %lld (%s)\n", hd[7] >> 10, (unsigned long long)p, frame0, fight_recent() ? "near a fight" : "no fight");
                }
            a = hi;
        }
        if (fresh) { printf("nvn_vk_sweep: sweep from frame %lld: %d new container headers (%d so far), %lld steps of 4 KB read in %.0f ms\n", frame0, fresh, nseen, steps, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart); fflush(stdout); }
    }
    return 0;
}
static void prep_marker_fmt(char *out, size_t n, int rs) {
    /* session 14: VK_KEYS_VERSION = the version of what feeds the driver's keys besides the shader text: the library layout
     * (the one-layout sets: 66 buffers, 128 samplers) and the dynamic-state list. RAISE IT when either changes: every stage
     * library then misses in the driver's cache, and without a new marker name the old marker would suppress the preparation.
     * Version 1 keeps the marker name of sessions 10-13 (no "_k" part), so a PC prepared before today is not prepared again. */
#define VK_KEYS_VERSION 1
    char kv[16] = "";
    if (VK_KEYS_VERSION > 1) snprintf(kv, sizeof kv, "_k%d", VK_KEYS_VERSION);
    if (D.seq_all && V.props.vendorID == 0x1002) snprintf(kv + strlen(kv), sizeof kv - strlen(kv), "_sa%d", D.seq_all);      /* Polaris / Vega on Windows: other fragment stages, prepared again */
    if (D.gpl_opt) snprintf(kv + strlen(kv), sizeof kv - strlen(kv), "_opt");      /* issue 444: stage libraries that keep their optimisation information are other cache entries */
    snprintf(out, n, "%s/prepared_v%u_%s%s%s_s%d_%s_%04x_%04x_%08x.txt", vkc_dir(), MX_VK_VERSION, noearly_ahead() ? "int2ne" : "int2", prep_pairs_on() ? "p" : "" /* dat_pairs: a PC prepared without the pairs prepares once more (mostly record and cache hits) */, kv, rs ? 4 : 0 /* s4: issue 126, "rs3" (the dither's fetch in mx_tf); s1: v0.5.1 and v0.5.2 prepared the unscaled fragment stages; s2: their scaled stages were "rs1", these are "rs2" (mx_fcs_y): those players prepare once more */, D.has_gpl && gpl_sep() ? (!D.has_eds3 ? "lib_noeds3" : !D.dyn_a2c ? "lib_sa2c" : "lib") : "nolib" /* a pass without libraries (WT_VK_PREP=1, run s10n0) or with another dynamic-state set must not make a later run skip its own */, (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
}
static void prep_start(void) {
    const char *e = getenv("WT_VK_PREP");
    if (getenv("WT_VK_SWEEP_LOG") && atoi(getenv("WT_VK_SWEEP_LOG"))) CloseHandle(CreateThread(NULL, 0, sweep_main, NULL, 0, NULL));
    int on = !e || atoi(e) != 0;                   /* without libraries (RX 400/500 on Windows, #50) it still translates every stage ahead: only the driver's pipeline compile is left for a first use */
    if (getenv("WT_VK_PREP_FIGHT")) g_prep_fight_cap = atoi(getenv("WT_VK_PREP_FIGHT"));
    g_prep_cap = g_pw_nthread > 1 ? g_pw_nthread / 2 : 1;
    if (getenv("WT_VK_PREP_WORKERS") && atoi(getenv("WT_VK_PREP_WORKERS")) > 0) g_prep_cap = atoi(getenv("WT_VK_PREP_WORKERS"));
    if (getenv("WT_VK_PREP_KEEP")) g_prep_keep = atoi(getenv("WT_VK_PREP_KEEP"));
    prep_marker_fmt(g_prep_marker, sizeof g_prep_marker, RS_ON);
    if (on && GetFileAttributesA(g_prep_marker) != INVALID_FILE_ATTRIBUTES && !(e && atoi(e) == 2)) {
        printf("nvn_vk_prep: every container of the game's data was prepared for this GPU and driver by an earlier run (%s): only the %d container(s) kept in memory are made again, from their records (WT_VK_PREP=2 does everything again)\n", g_prep_marker, g_prep_keep > 0 ? g_prep_keep : 0);
        g_prep_marked = 1;
        if (!D.has_gpl && !g_predict && !g_m4_force_gfx)
            printf("nvn_vk: marked install without pipeline libraries: graphics programs defer stage loading to pipes.bin / look-ahead / draws (WT_VK_HANDOVER=1 = eager)\n");
        /* session 11: the thread still runs: it makes the INDEX (hashing, under a second), so that a container is announced
         * whole at its loading screen on every start; it queues nothing (before: no thread, so no index, on a marked start) */
    }
    if (!on || !g_m4_on) { printf("nvn_vk_prep: the preparation of every container is off (%s)\n", e && !atoi(e) ? "WT_VK_PREP=0" : "WT_VK_HANDOVER=0"); return; }
    g_prep_thread = CreateThread(NULL, 8 << 20, prep_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);      /* [issue 368] 8 MB, as pw_main's */
}
/* Live resolution_scale flip (rs_apply: RS_ON changed 0 <-> 1). Fragment stages change translation between 1.0 and scaled, so
 * without a marker for the new mode every first draw would translate and compile its stage library on the render thread.
 * Re-runs prep_main for fragment stages only (vertex/compute are identical), putting all scaled/unscaled fragment libraries
 * into the pipeline cache on the worker threads. Returns 1 when a new preparation pass was started. */
static int prep_rs_restart(void) {
    const char *e = getenv("WT_VK_PREP");
    int on = !e || atoi(e) != 0;
    if (!on || !g_m4_on || g_offline || g_prep_limited) return 0;
    char want[300];
    prep_marker_fmt(want, sizeof want, RS_ON);
    if (GetFileAttributesA(want) != INVALID_FILE_ATTRIBUTES) {
        snprintf(g_prep_marker, sizeof g_prep_marker, "%s", want);
        g_prep_marked = 1;
        printf("nvn_vk_prep: resolution scale mode (RS_ON=%d) already prepared (%s)\n", RS_ON, g_prep_marker);
        fflush(stdout);
        return 0;
    }
    if (g_prep_thread) {
        if (WaitForSingleObject(g_prep_thread, 0) != WAIT_OBJECT_0) {
            g_prep_urgent = 1;
            WakeAllConditionVariable(&g_jq_cv);
            WaitForSingleObject(g_prep_thread, INFINITE);
            g_prep_urgent = 0;
        }
        CloseHandle(g_prep_thread);
        g_prep_thread = NULL;
    }
    if (!g_prep_nfiles || g_prep_state == 3) return 0;
    EnterCriticalSection(&g_sh_lock);
    while (g_pq_running > 0 && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 100);
    if (g_m4_quit) { LeaveCriticalSection(&g_sh_lock); return 0; }
    InterlockedExchange(&g_pcsave_want, 0);
    memset(g_prep_st, 0, sizeof g_prep_st);
    g_pq_head = g_pq_tail = NULL;
    g_pq_queued = g_pq_done = 0;
    g_prep_read = 0; g_prep_vars = 0; g_prep_bad = 0;
    g_prep_stages = g_prep_fromrec = g_prep_dup = g_prep_had = g_prep_libs = g_prep_tr_tk = g_prep_lib_tk = 0;
    g_prep_marked = 0;
    g_prep_frag_only = 1;
    g_prep_state = 1;
    snprintf(g_prep_marker, sizeof g_prep_marker, "%s", want);
    LeaveCriticalSection(&g_sh_lock);
    g_prep_thread = CreateThread(NULL, 8 << 20, prep_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!g_prep_thread) { g_prep_state = 2; g_prep_frag_only = 0; }
    return g_prep_thread != NULL;
}
/* `witch-time-game --prepare-shaders [folder]` (boot.c): no game, no window, no Vulkan device. Every *.bnsh file of the folder
 * (tools_vk/bnsh_extract.py writes them from data.arc) is walked as the scan above walks a container in the game's memory
 * (file offsets instead of pointers) and its stages are translated on the workers: ..\cache\vk\stage and \spv are then
 * what a run finds when the game loads the container. Pipelines are NOT made here: they need the GPU and the pass a pair
 * is drawn in, which only a run knows (pipes.bin). */
int nvn_vk_prepare_shaders(const char *dir) {
    char pat[300], path[400];
    WIN32_FIND_DATAA fd;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk(), last = t0;
    int files = 0, bad = 0;
    long long vars = 0, jobs = 0;
    if (!dir) dir = "../cache/vk_containers";
    g_offline = 1; g_cpredict = 0;
    InitializeCriticalSection(&g_sh_lock); InitializeCriticalSection(&g_gpl_lock);
    InitializeConditionVariable(&g_sh_cv); InitializeConditionVariable(&g_jq_cv);
    CreateDirectoryA("../cache", NULL); CreateDirectoryA(vkc_dir(), NULL); CreateDirectoryA(vkc_file("spv"), NULL); CreateDirectoryA(vkc_file("stage"), NULL);
    {   HMODULE m = LoadLibraryA("wt_glslang.dll");
        g_glsl_to_spirv = m ? (void *)GetProcAddress(m, "wt_glsl_to_spirv") : NULL; g_spirv_free = m ? (void *)GetProcAddress(m, "wt_spirv_free") : NULL;
        if (!g_glsl_to_spirv || !g_spirv_free) { printf("prepare-shaders: wt_glslang.dll cannot be loaded (the build puts it beside the program)\n"); return 2; }
    }
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_pw_nthread = (int)si.dwNumberOfProcessors > 16 ? 16 : (int)si.dwNumberOfProcessors;
    g_pw_gate = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_pw_left = g_pw_nthread;
    for (int i = 0; i < g_pw_nthread; i++) g_pw_thread[i] = CreateThread(NULL, 8 << 20, pw_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);      /* [issue 368] 8 MB, as in prewarm_start */
    snprintf(pat, sizeof pat, "%s/*.bnsh", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { printf("prepare-shaders: no *.bnsh file in %s (run: python tools_vk/bnsh_extract.py)\n", dir); return 2; }
    do {
        snprintf(path, sizeof path, "%s/%s", dir, fd.cFileName);
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
        uint8_t *buf = n >= 0x60 ? _aligned_malloc((size_t)n + 64, 4096) : NULL;
        if (buf && fread(buf, 1, (size_t)n, fp) == (size_t)n && g32((uint64_t)(uintptr_t)buf) == 0x48534E42u) {
            int nj = 0, nv = cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, 0, &nj, 0);
            if (nv < 0) { bad++; printf("prepare-shaders: %s: not understood (no grsc block, or its variation array lies outside the file)\n", fd.cFileName); }
            else { vars += nv; jobs += nj; }
            files++;
        }
        if (buf) _aligned_free(buf);                /* the jobs hold their own copy of the code */
        fclose(fp);
        if (tk() - last > 2 * fq.QuadPart) { last = tk(); printf("prepare-shaders: %d containers read, %lld variations, %lld of %lld translated (%.0f s)\n", files, vars, (long long)g_bq_done, (long long)g_bq_queued, (double)(last - t0) / (double)fq.QuadPart); }
        EnterCriticalSection(&g_sh_lock);          /* not more than 4,000 copies of code waiting */
        while (g_bq_queued - g_bq_done > 4000) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
        LeaveCriticalSection(&g_sh_lock);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    EnterCriticalSection(&g_sh_lock);
    while (g_bq_done < g_bq_queued) {
        SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 500);
        if (tk() - last > 2 * fq.QuadPart) { last = tk(); printf("prepare-shaders: %d containers read, %lld variations, %lld of %lld translated (%.0f s)\n", files, vars, (long long)g_bq_done, (long long)g_bq_queued, (double)(last - t0) / (double)fq.QuadPart); }
    }
    g_m4_quit = 1;
    WakeAllConditionVariable(&g_jq_cv);
    LeaveCriticalSection(&g_sh_lock);
    WaitForMultipleObjects((DWORD)g_pw_nthread, g_pw_thread, TRUE, 60000);
    long long made = 0, failed = 0;
    for (int i = 0; i < 4096; i++) for (VStage *v = g_vstage[i]; v; v = v->next) { if (v->ok) made++; else failed++; }
    printf("prepare-shaders: done in %.0f s on %d threads: %d containers (%d not understood), %lld variations, %lld handed to the workers, %lld distinct stage variants ready in ../cache/vk (%lld could not be translated)\n",
           (double)(tk() - t0) / (double)fq.QuadPart, g_pw_nthread, files, bad, vars, jobs, made, failed);
    return bad || failed ? 1 : 0;
}
