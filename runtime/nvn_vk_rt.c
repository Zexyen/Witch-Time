/* [witchtime] ray_tracing = path_tracing | hybrid (or WT_RAY_TRACING=1, EXPERIMENTAL, off by default):
 * hardware ray-traced ambient occlusion, shadows, multi-bounce diffuse GI, reflections and path tracing.
 * Included at the end of nvn_vk.c. Needs VK_KHR_acceleration_structure, VK_KHR_ray_query and VK_EXT_transform_feedback.
 *
 * Per-game pipeline classification (pre-pass, normal G-buffer decode, shadow maps, AO target, deferred light draws,
 * material draws, albedo textures and baked-light stripping) lives in runtime/nvn_vk_game_rt.h.
 * The camera is the scene pre-pass's own: its vertex stage's c3 block (rt_cam_from_c3), as nvn_vk_fsr.c reads it.
 *
 *  geometry: the pre-pass draws are noted (rt_record / rt_commit, as the motion vectors' velocity pass notes its draws)
 *            and drawn once more through the game's own vertex stage, translated with transform feedback outputs for
 *            view/world-space position and primary UV (rasteriser off). Captured triangles are split into tight 12 B/vert
 *            opaque buffers (k_rt_split) with HW backface culling and NaN dropping; static meshes are cached in world
 *            space across frames (H.st, WT_RT_STATIC_CACHE) and upgraded to PREFER_FAST_TRACE when steady.
 *  structure: per-bucket bottom-level structures (up to 3 static + 3 dynamic) plus per-shadow-map world-space caster
 *            bottom-level structures, built in one vkCmdBuildAccelerationStructuresKHR call and combined into one TLAS.
 *  occlusion: traced at the size of the game's occlusion image and blitted over it so the game's materials apply it.
 *            Pixels whose surface is not in the structure keep the game's value.
 *  shadows:  a shadowed light's fragment stage is translated again (Stage.rtsh, rt_shadow_text) so its shadow-map
 *            lookups read a mask traced per light at texture unit 31. Each shadow map's draws are captured in world
 *            space so off-screen casters count; a light that cannot be placed reads 2.0 and keeps its shadow map.
 *  bounce & path tracing: half-resolution multi-bounce diffuse GI with 1-ray RIS lamps_one(), Russian Roulette,
 *            emissive tile NEE (k_em), temporal accumulation and separable 7+7 bilateral blur; half-resolution glossy
 *            Fresnel reflections into the specular light image; and full-resolution path-traced direct light
 *            (WT_RT_PT, on by default in path_tracing mode) replacing the deferred diffuse light image.
 *  hand-placed lights: config/rt_lights.txt (WT_RT_LIGHTS) adds world-space point/spot lights per room when
 *            WT_RT_BAKE=0; press F7 in-game to open the live light editor (numpad moves/tunes lights, F7 saves).
 *  controls: F6 cycles modes live (path tracing -> hybrid -> AO -> shadows -> GI -> GI+reflections -> off); the
 *            window title shows the active mode. WT_RT_CMD=<file> supports scripted commands (bake, reload, shot,
 *            log, depth).
 *
 * TEST switches: WT_RT_AO=0, WT_RT_SHADOWS=0, WT_RT_GI=0, WT_RT_REFL=0, WT_RT_PT=0/1, WT_RT_ALT=<n> (WT_RT_ALT_HAND=1: only the hand lights toggle; WT_RT_ALT_SET=<name>=<v>: only that setting),
 *   WT_RT_SHADOW_RAYS (2), WT_RT_SHADOW_SOFT (0.03), WT_RT_GI_RAYS (2), WT_RT_GI_DIST (8), WT_RT_GI_STRENGTH (1),
 *   WT_RT_GI_CLAMP (8), WT_RT_GI_BLEND (0.05), WT_RT_GI_UNIT (0), WT_RT_GI_HIDDEN (1), WT_RT_PT_DIST (80),
 *   WT_RT_PT_BOUNCES (3), WT_RT_PT_SOFT (0.03), WT_RT_PT_ENV (0.12), WT_RT_EMIT (1), WT_RT_BAKE (1),
 *   WT_RT_STATIC_CACHE (1), WT_RT_AS_QUAL (0), WT_RT_LAMPLOG=1, WT_RT_LBDUMP=<run>, WT_RT_LIGHT_ONLY=<i>,
 *   WT_RT_GIDUMP=<run>, WT_RT_DUMP=<run>, WT_RT_RAYS (8), WT_RT_RADIUS (1), WT_RT_POWER (1), WT_RT_SKY_GROUND (1: the sky visibility's below-horizon reach, 0 = whole radius), WT_RT_SUN_TMIN (0.03), WT_RT_CHAR_SKY (0: characters keep the game's sky light), WT_RT_CHAR_SUN (0: characters keep the game's shadow),
 *   WT_RT_DEBUG (1: no AO fallback, 2: split screen, 3: build only, 4: normal agreement, 5: face normals,
 *   6: GI only, 7: eye-ray albedo, 8: RT lamp evaluation in place of game diffuse light). */

#define RT_PIPES_A_FRAME 4
#define RT_PIPES 14
#define RT_VF 8                                    /* floats a captured vertex: x y z, the draw's culling rule; u v, the material's slot, 0 */
#define RT_LIGHTS 128                              /* lights a frame for the passes */
#define RT_LF 40                                   /* floats a light (rt_light_note) */
#define RT_MATS 256                                /* colour textures a frame (slot 0: none) */
#define RT_KEEP 16                                 /* frames a CPU-written descriptor/instance list stays untouched while frames are in flight */
#define RT_INST 72                                 /* TLAS instances: up to 6 pre-pass buckets (3 static + 3 dynamic) and 64 shadow maps' casters */
static VkPhysicalDeviceAccelerationStructureFeaturesKHR g_rt_as;
static VkPhysicalDeviceRayQueryFeaturesKHR g_rt_rq;
static VkPhysicalDeviceTransformFeedbackFeaturesEXT g_rt_xfb;
static PFN_vkCmdBindTransformFeedbackBuffersEXT rt_BindXfb;
static PFN_vkCmdBeginTransformFeedbackEXT rt_BeginXfb;
static PFN_vkCmdEndTransformFeedbackEXT rt_EndXfb;
static PFN_vkCreateAccelerationStructureKHR rt_CreateAs;
static PFN_vkDestroyAccelerationStructureKHR rt_DestroyAs;
static PFN_vkGetAccelerationStructureBuildSizesKHR rt_AsSizes;
static PFN_vkCmdBuildAccelerationStructuresKHR rt_BuildAs;
static PFN_vkGetAccelerationStructureDeviceAddressKHR rt_AsAddr;
static PFN_vkGetBufferDeviceAddress rt_BufAddr;
static PFN_vkCmdDispatchBase rt_DispatchBase;
static PFN_vkCmdFillBuffer rt_FillBuf;

typedef struct { VkBuffer buf; VkDeviceMemory mem; void *map; uint64_t size, addr; } RtBuf;
typedef struct { uint32_t id; int state; VkPipeline p; } RtPipe;      /* state: 0 free, 1 made, -1 this stage cannot be captured */
static RtPipe g_rtp[4096], g_rtpu[4096];          /* shortcut: never emptied, as g_mvp; g_rtpu: [witchtime] the materials' texture coordinates only */
enum { RT_A, RT_B, RT_N };                         /* traced (occlusion, view distance); blurred */
typedef struct { RtBuf vb, as_buf; VkAccelerationStructureKHR as; uint64_t as_addr, scratch; uint32_t room, tris; } RtGeo;
struct RtLight;
typedef struct { MvDraw d; float m[16]; struct RtLight *l; uint64_t vkey, sig; uint8_t is_static; Tex *cut; uint32_t uvoff; } RtDraw;      /* [witchtime] cut: the alpha test's texture (GAME_RT_CUTOUT); uvoff: kind 3, the mesh's place in H.uvp */
/* [witchtime] a mesh's texture coordinates as its material draw's vertex stage gives them (GAME_RT_MAT_UV_ATTR), captured once into
 * H.uvp (8 bytes a vertex, in index-stream order); the pre-pass's triangles of the same mesh (rt_ib_key) read theirs from there.
 * state: 0 none, 1 queued this frame (H.uvl), 2 in H.uvp. shortcut: never evicted one by one; a full pool starts over (rt_uv_alloc). */
typedef struct { uint64_t key; uint32_t off, n, inst; int state; LONG64 frame; } RtUv;
static RtUv g_rtuv[8192];
#define RT_UVP_VERTS (8u << 20)
typedef struct { float m[64]; } RtCam;            /* column-vector row-major: [0..15] view, [16..31] (jittered) projection, [32..47] view-projection, [48..63] inverse view */
typedef struct { uint64_t key; Tex *t; LONG64 frame; } RtMat;      /* a mesh's colour texture, as its material draw had it bound */
static RtMat g_rtm[8192];
typedef struct { uint64_t sig; LONG64 frame; uint32_t streak; } RtSig;
static RtSig g_rtsig[4096];                        /* stability filter for static world-space geometry caching */
typedef struct { uint64_t addr, size, stamp, hash; LONG64 cool, used; int valid; } RtVbCache;
static RtVbCache g_rtvb[4096];                     /* write-stamp + dirty-cooldown cache for VR_WATCH vertex/index streams */
typedef struct { RtDraw *d; int n, cap; uint32_t verts; } RtList;
/* a shadow map: the view-projection it was drawn with (vertex UBO 0: row vectors), the map it is a copy of, and
 * its casters: what its own draws drew, in world space. drawn / alive: last frame drawn / referenced. */
typedef struct RtLight { Tex *t, *src; float vp[16]; float near_d; RtGeo geo; uint32_t verts, pend; int dirty, skip, steady, fast_trace, near_ok; LONG64 drawn, alive; } RtLight;
static RtLight g_rtl[64];
static struct {
    int ext, ok;                                   /* ext: device created with RT extensions; ok: 0 not set up, 1 ready, -1 cannot run */
    RtList main, cast, uvl; LONG64 cast_frame; int open; LONG64 frame;
    RtBuf uvp; uint32_t uvp_used, uv_gen; LONG64 uv_draws, uv_verts, uvl_frame, uv_resets; Tex *cut_pending; LONG64 cut_draws;      /* [witchtime] the materials' texture coordinates (RtUv); alpha-tested draws */
    RtGeo geo, bvis[2], bback; RtBuf pos_vis, pos_back, em_buf; uint32_t b_off[2], b_cnt[2]; int casters; uint32_t cast_tris;
    struct { RtGeo bvis[2], bback; RtBuf pos_vis, pos_back; uint32_t b_off[2], b_cnt[2], verts; uint64_t hash; int n, valid, steady, fast_trace, nslot; float split_cam[3]; Tex *slot[RT_MATS]; LONG64 hits, misses, upgrades; } st;
    uint64_t *cap_off; int *cap_ord, cap_cap;
    Tex *depth, *gbuf, *ao; LONG64 ao_frame, ran;
    uint32_t pipes_frame;
    RtBuf tlas_buf, scratch, inst; uint64_t tlas_scratch;
    VkAccelerationStructureKHR tlas;
    VkPipelineLayout cap_pl, pl, split_pl; VkDescriptorSetLayout cap_dl, dl, split_dl; VkPipeline pipe[RT_PIPES]; VkSampler smp, lin;
    FImg gi[4], rf[3], pt[3], em, gic, rfc, prev; int gic_new, pt_new, gw, gh, cw, ch, prev_levels; Tex *scene; LONG64 scene_frame, prev_frame, keep_tried, gi_last, gi_runs, rf_runs, pt_runs; int pt_was; float pvp[16];
    FImg img[RT_N]; int w, h;
    Tex *slot[RT_MATS]; int nslot; VkDescriptorSetLayout mdl; VkDescriptorPool mpool; VkDescriptorSet mset[RT_KEEP], mset_cur; int mset_idx; VkImageView mset_v[RT_MATS]; VkImageLayout mset_l[RT_MATS]; VkSampler rep; Tex *mat_pending; FImg grey; int mats_known;
    /* per-frame lights (rt_light_note), each RT_LF floats:
     *   [0..2]  position (view space), [3] reach
     *   [4..6]  direction (from lit point towards light back), [7] falloff start distance
     *   [8..10] colour * intensity, [11] spot outer cosine
     *   [12]    spot inner cosine 1, [13] kind (0 point, 1 spot, 2 ramp), [14] spot inner cosine 2, [15] shadow near bias (<0 unshadowed)
     *   [16..17] fade-in start / end, [18] ramp or projected texture slot (0 none), [19] projection scale / ramp symmetry
     *   [24..39] light clip-from-view mat4 (column-major, for projected texture lookup) */
    float lamp[RT_LIGHTS][RT_LF]; int nl, nl_skip; LONG64 nl_frame; uint64_t lb_off; int lb_n;
    FImg mask, none, zero, white; int mw, mh; float pvp_hist[16]; int hist_ok; LONG64 prev_frame_was, fwd_ran, fwd_runs;
    Tex *smask; LONG64 smask_frame, sun_ran, sun_runs, sun_late; float sun_vm[16], sun_dir[3], sun_col[3]; LONG64 sun_ok, sun_colf, scene_others, mat_frame, c5_frame; uint32_t c5[0xa00 / 4]; int c5_n; FImg sunimg;
    FImg e, es, nodata; LONG64 e_frame, es_frame, e_bound, e_late, e_runs, lb_frame; int ew, eh, n_hand, n_hand_at;      /* [witchtime] path tracing through the materials (rt_pt_e) */ int sw, sh; float sun_wdir[3], sun_dens;      /* [witchtime] forward: the sun's shadow mask (rt_sun) and the sun as a lamp */      /* white: no occlusion (GAME_RT_FORWARD); pvp_hist: the kept scene before the last (the bounce history's camera) */
    LONG64 built; uint32_t built_verts; int lights, lights_frame, marked, nolight; LONG64 tried; RtCam cam; LONG64 cam_frame;
    LONG64 runs, left_out, stale, over; int pipes, bad;
} H;

static RtLight *rt_light_of(Tex *t, int make) {
    int i;
    for (i = 0; i < 64 && g_rtl[i].t; i++) if (g_rtl[i].t == t) return &g_rtl[i];
    if (!make || i == 64) return NULL;
    g_rtl[i].t = t;
    return &g_rtl[i];
}
/* Helpers exposed to runtime/nvn_vk_game_rt.h */
static inline int rt_mat_add_tex(Tex *t) {
    if (!t || t->dead) return 0;
    for (int i = 1; i < H.nslot; i++) if (H.slot[i] == t) return i;
    if (H.nslot >= RT_MATS) return 0;
    H.slot[H.nslot] = t;
    return H.nslot++;
}
static inline int rt_recover_model_ubo0(const float *cm, int32_t mq[12]) {
    if (!R.ubo[0][0].addr || R.ubo[0][0].size < 128 || R.ubo[0][0].size > 8192) return 0;
    const float *q = (const float *)P(R.ubo[0][0].addr);
    if (fabsf(q[3]) > 1e-4f || fabsf(q[7]) > 1e-4f || fabsf(q[11]) > 1e-4f || fabsf(q[15] - 1.0f) > 1e-3f) return 0;
    for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++) {
        float v = cm[48 + r * 4] * q[c * 4] + cm[48 + r * 4 + 1] * q[c * 4 + 1] + cm[48 + r * 4 + 2] * q[c * 4 + 2] + cm[48 + r * 4 + 3] * q[c * 4 + 3];
        if (!(v > -1e5f && v < 1e5f)) return 0;
        mq[r * 4 + c] = (int32_t)lrintf(v * 1000.0f);
    }
    return 1;
}
static inline float rt_shadow_near_d(Tex *sm) {
    RtLight *sl = sm ? rt_light_of(sm, 0) : NULL;
    if (!sl) return -1.0f;
    if (!sl->near_ok) {
        double lvp[16], inv[16];
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) lvp[r * 4 + c] = sl->vp[c * 4 + r];
        fsr_inv4(lvp, inv);
        sl->near_d = 0.3f;
        if (fabs(inv[14]) > 1e-9 && fabs(inv[15]) > 1e-9) {
            double nr[3] = {inv[3] / inv[15] - inv[2] / inv[14], inv[7] / inv[15] - inv[6] / inv[14], inv[11] / inv[15] - inv[10] / inv[14]};
            sl->near_d = (float)sqrt(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
        }
        sl->near_ok = 1;
    }
    return sl->near_d;
}

#include "nvn_vk_game_rt.h"                        /* the game's folder: its deferred pass, G-buffer normal, light & material hooks */
#ifndef GAME_RT_FORWARD
#define GAME_RT_FORWARD 0                          /* [witchtime] 1: a forward renderer (no G-buffer, AO or light images): rt_forward composes into the scene colour */
#endif
#ifndef GAME_RT_CASTER_VP_UBO
#define GAME_RT_CASTER_VP_UBO 0                    /* [witchtime] the vertex constant block (R.ubo[0][n]) holding a shadow caster's light view-projection */
#endif
#ifndef GAME_RT_CASTER_VP_ROWS
#define GAME_RT_CASTER_VP_ROWS 0                   /* [witchtime] 1: that matrix is stored row by row (clip[r] = dot(q[r * 4 ..], position)); 0: Luigi's Mansion 3's row-vector layout */
#endif
#ifndef GAME_RT_MAT_UV_ATTR
#define GAME_RT_MAT_UV_ATTR (-1)                   /* [witchtime] forward: the material draws' vertex output with the texture coordinates (-1: none captured) */
#endif
#ifndef GAME_RT_CUTOUT
#define GAME_RT_CUTOUT 0                           /* [witchtime] 1: game_rt_cutout_tex gives alpha-tested pre-pass draws, traced through their texture's alpha */
#endif
#ifndef GAME_RT_MATERIAL_PATCH
#define GAME_RT_MATERIAL_PATCH 0                   /* [witchtime] 1: game_rt_material_patch puts our light into the game's material stages (rt_pt_e) */
static int game_rt_material_patch(char **glsl, unsigned tex_base, int *mode) { (void)glsl; (void)tex_base; (void)mode; return 0; }
#define GAME_RT_PATCH_VER 0
#endif
#ifndef GAME_RT_SIG_C3
#define GAME_RT_SIG_C3 1                           /* [witchtime] 0: c3 is only the camera, kept out of a static draw's signature */
#endif
#ifndef GAME_RT_AREA
static int game_rt_area(uint32_t a[2]) { a[0] = a[1] = 0; return 0; }      /* [witchtime] the game's phase and area hash (rt_lights.txt area=); none: area= rooms never light */
#endif

static float rt_env(const char *name, float def) {
    static struct { const char *k; float v; int set; } c[64]; static int n;      /* an unset name gives the caller's default each time (some follow the game, WT_RT_SUN_DENSITY) */
    {   /* TEST ONLY: WT_RT_ALT_SET=<name>=<value> with WT_RT_ALT=<n>: the "off" blocks keep ray tracing on and read <name> as <value>
         * (only names read every frame; those folded into rt_mode once, such as WT_RT_SHADOWS, do not change) */
        static char an[64]; static float av; static int alt = -1;
        if (alt < 0) { const char *e = getenv("WT_RT_ALT_SET"), *q = e ? strchr(e, '=') : NULL; const char *a = getenv("WT_RT_ALT"); alt = 0;
                       if (q && q > e && q - e < (int)sizeof an && a && atoi(a) > 0) { memcpy(an, e, (size_t)(q - e)); an[q - e] = 0; av = (float)atof(q + 1); alt = atoi(a); } }
        if (alt > 0 && (F.frame / alt) % 2 && !strcmp(name, an)) return av;
    }
    for (int i = 0; i < n; i++) if (c[i].k == name || !strcmp(c[i].k, name)) return c[i].set ? c[i].v : def;
    const char *e = getenv(name);
    int set = e && e[0];
    if (n < 64) { c[n].k = name; c[n].v = set ? (float)atof(e) : 0.0f; c[n].set = set; n++; }
    return set ? (float)atof(e) : def;
}
static int rt_on(void) { return H.ext && H.ok >= 0; }
/* [witchtime] The scene camera of this frame, from the pre-pass draw being recorded: its vertex stage's c3 (constant buffer
 * 3, R.ubo[0][0]: 64 floats as RtCam), the block nvn_vk_fsr.c reads for FSR (fsr_draw) and its motion vectors (MvCam).
 * 1 when it is a perspective camera (projection row 3 = 0, 0, -1, 0). The one place the camera comes from: a game whose
 * pre-pass keeps it elsewhere changes this function only. */
static int rt_cam_from_c3(RtCam *cam) {
    const Range *u = &R.ubo[0][0];
    if (!u->addr || u->size < sizeof cam->m) return 0;
    const float *q = (const float *)P(u->addr);
    if (!(q[28] == 0.0f && q[29] == 0.0f && q[30] < -0.5f && q[31] == 0.0f)) return 0;
    memcpy(cam->m, q, sizeof cam->m);
    return 1;
}
/* Active feature bitmask:
 *   bit 0: RTAO, bit 1: RT shadows, bit 2: RT bounce GI, bit 3: RT reflections (with GI),
 *   bit 4: path tracing (WT_RT_PT, with bits 2 & 3; direct light traced at full size in place of the diffuse light image).
 * F6 steps through path tracing, hybrid, occlusion, shadows, GI, GI + reflections, and off live. */
extern const char *display_title_note;             /* display.c */
extern volatile LONG pcmenu_rt_key;                /* pcmenu.c pcmenu_gate: F6 presses, read on the pad's thread */
static int g_rt_mode = -1, g_rt_alt, g_rt_alt_hand;
static int rt_alt_off(void) { return g_rt_alt > 0 && (F.frame / g_rt_alt) % 2; }
static int rt_mode(void) {
    if (g_rt_mode < 0) {
        g_rt_mode = (rt_env("WT_RT_AO", 1.0f) != 0.0f) | (rt_env("WT_RT_SHADOWS", 1.0f) != 0.0f) << 1 | (rt_env("WT_RT_GI", 1.0f) != 0.0f) << 2 | (rt_env("WT_RT_REFL", 1.0f) != 0.0f) << 3;
        if (rt_env("WT_RT_PT", gfx_options()->ray_tracing == 2 ? 0.0f : 1.0f) != 0.0f) g_rt_mode = 28;
        g_rt_alt = (int)rt_env("WT_RT_ALT", 0.0f);
        g_rt_alt_hand = rt_env("WT_RT_ALT_HAND", 0.0f) != 0.0f || getenv("WT_RT_ALT_SET");      /* TEST ONLY: the "off" blocks drop only the hand-placed lights (or change one setting, rt_env) */
    }
    return rt_alt_off() && !g_rt_alt_hand ? 0 : g_rt_mode;
}
static void rt_off(const char *why) { printf("nvn_vk_rt: ray tracing is off: %s\n", why); fflush(stdout); H.ok = -1; }

/* nvn_vk_draw.c vkd_device_info, before the features are read: asked for only when ray_tracing is on (nobody else's device changes) */
static void **rt_device_exts(const VkExtensionProperties *dext, uint32_t ndext, void **tail) {
    static const char *const k[4] = {"VK_KHR_deferred_host_operations", "VK_KHR_acceleration_structure", "VK_KHR_ray_query", "VK_EXT_transform_feedback"};
    if (!gfx_options()->ray_tracing) return tail;
    for (int i = 0; i < 4; i++) if (!has_name(dext, ndext, k[i])) { printf("nvn_vk_rt: ray tracing requested, but the GPU or its driver has no %s: ray tracing is off\n", k[i]); return tail; }
    for (int i = 0; i < 4; i++) D.exts[D.next++] = k[i];
    g_rt_as.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR; *tail = &g_rt_as; tail = &g_rt_as.pNext;
    g_rt_rq.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR; *tail = &g_rt_rq; tail = &g_rt_rq.pNext;
    g_rt_xfb.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT; *tail = &g_rt_xfb; tail = &g_rt_xfb.pNext;
    H.ext = 1;
    return tail;
}

/* a buffer with memory of its own: vmem_alloc's blocks are not allocated for device addresses */
static RtBuf rt_buf(uint64_t size, VkFlags usage, int host) {
    RtBuf b; memset(&b, 0, sizeof b);
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size; ci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT; ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VKC(vkCreateBuffer(V.device, &ci, NULL, &b.buf));
    VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.device, b.buf, &rq);
    VkFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t type = 0;
    while (type < D.mp.memoryTypeCount && !((rq.memoryTypeBits >> type & 1) && (D.mp.memoryTypes[type].propertyFlags & want) == want)) type++;
    if (type == D.mp.memoryTypeCount) vkd_fail("ray tracing: no memory type for a buffer of %llu MB", (unsigned long long)(size >> 20));
    VkMemoryAllocateFlagsInfo fi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO}; fi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.pNext = &fi; ai.allocationSize = rq.size; ai.memoryTypeIndex = type;
    VKC(vkAllocateMemory(V.device, &ai, NULL, &b.mem));
    VKC(vkBindBufferMemory(V.device, b.buf, b.mem, 0));
    if (host) VKC(vkMapMemory(V.device, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map));
    VkBufferDeviceAddressInfo di = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO}; di.buffer = b.buf;
    b.addr = rt_BufAddr(V.device, &di); b.size = size;
    return b;
}
static void rt_buf_free(RtBuf *b) { if (b->buf) { vkDestroyBuffer(V.device, b->buf, NULL); vkFreeMemory(V.device, b->mem, NULL); } memset(b, 0, sizeof *b); }

static const char k_rt_head[] =
    "#version 460\n#extension GL_EXT_ray_query : require\n#extension GL_EXT_nonuniform_qualifier : require\nlayout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(set = 0, binding = 0) uniform sampler2D dep;\nlayout(set = 0, binding = 1) uniform sampler2D gao;\nlayout(set = 0, binding = 2) uniform sampler2D ta;\n"
    "layout(set = 0, binding = 3, $) writeonly uniform image2D o0;\n"      /* $: rg16f, or the bounce light's rgba16f (rt_setup) */
    "layout(set = 0, binding = 4) uniform accelerationStructureEXT tlas;\nlayout(std430, set = 0, binding = 5) readonly buffer VB { vec4 vb[]; };\nlayout(set = 0, binding = 6) uniform " GAME_RT_GBUF_SAMPLER_TYPE " gb;\nlayout(set = 1, binding = 0) uniform sampler2D mats[256];\n"
    "layout(std430, set = 0, binding = 7) readonly buffer LB { vec4 lhdr; vec4 lt[]; };\n"      /* lhdr.x: how many; ten vec4 a light (rt_light_note) */
    "layout(std430, set = 0, binding = 8) buffer EM { uint em_cnt, em_p0, em_p1, em_p2; vec4 em[]; };\n"      /* compacted active emissive tiles from k_em */
    "layout(std430, set = 0, binding = 9) readonly buffer UVP { vec2 uvp[]; };\n"
    "layout(set = 0, binding = 10) uniform sampler2D pv;\n"      /* [witchtime] the kept opaque scene (rt_keep_scene), half size with mips (k_fwd_comp) */      /* [witchtime] the materials' texture coordinates (RtUv) */
    /* [witchtime] a captured triangle's texture coordinates at barycentrics w: its vertices' own (vb .w 1, 3), or its mesh's from the
     * materials' pool (.w 2: .x the mesh's first vertex there, .y this draw's first vertex in vb). f < 0: k_rt_split swapped b and c. */
    "vec2 rt_tc(int prim, vec2 w, float f) {\n  int i = prim * 6;\n  vec4 a = vb[i + 1];\n  vec2 t0 = a.xy, t1 = vb[i + 3].xy, t2 = vb[i + 5].xy;\n"
    "  if (a.w > 1.5 && a.w < 2.5) { int b = clamp(int(a.x + 0.5) + prim * 3 - int(a.y + 0.5), 0, uvp.length() - 3); t0 = uvp[b]; t1 = uvp[b + 1]; t2 = uvp[b + 2]; }\n"
    "  if (f < 0.0) w = w.yx;\n  return t0 * (1.0 - w.x - w.y) + t1 * w.x + t2 * w.y;\n}\n"
    /* [witchtime] a candidate hit counts unless its triangle is alpha-tested (vb .w 3) and the texture is clear there (GAME_RT_CUTOUT) */
    "bool rt_cut_ok(int prim, vec2 w) {\n  vec4 a = vb[prim * 6 + 1];\n  if (a.w < 2.5 || int(a.z) <= 0) return true;\n"
    "  return textureLod(mats[nonuniformEXT(int(a.z))], rt_tc(prim, w, vb[prim * 6].w), 0.0).a >= 0.5;\n}\n"
    /* pr: P00, P11, P02, P12; ab: P22, P23, frame, mode; sz: w, h, rays, 0; k: radius, power, 0, 0 */
    "layout(push_constant) uniform U { vec4 pr; vec4 ab; vec4 sz; @ } u;\n"
    "vec3 rt_decode_normal(vec2 uv) { " GAME_RT_DECODE_NORMAL_GLSL " }\n"
    /* Every ray starts through RT_TRACE: NaN/Inf fail the strict < / >= range tests in IEEE-754 so bad rays become zero-length. */
    "bool rt_bad(vec3 o, vec3 d, float t0, float t1) { float dd = dot(d, d); return !(dot(o, o) < 1e12 && dd > 0.25 && dd < 4.0 && t0 >= 0.0 && t1 >= t0 && t1 < 1e6); }\n"
    /* [witchtime] the opaque flag is taken off: opaque geometry commits by itself, a non-opaque bottom level (GAME_RT_CUTOUT) is alpha-tested */
    "#define RT_TRACE(q, fl, m, o, t0, d, t1) do { vec3 _ro = (o), _rd = (d); float _t0 = (t0), _t1 = (t1); bool _b = rt_bad(_ro, _rd, _t0, _t1); rayQueryInitializeEXT(q, tlas, (fl) & ~gl_RayFlagsOpaqueEXT, m, _b ? vec3(0.0) : _ro, _b ? 0.0 : _t0, _b ? vec3(0.0, 0.0, 1.0) : _rd, _b ? 0.0 : _t1);"
    " while (rayQueryProceedEXT(q)) { if (rayQueryGetIntersectionTypeEXT(q, false) == gl_RayQueryCandidateIntersectionTriangleEXT && rt_cut_ok(int(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false)) + rayQueryGetIntersectionPrimitiveIndexEXT(q, false), rayQueryGetIntersectionBarycentricsEXT(q, false))) rayQueryConfirmIntersectionEXT(q); } } while (false)\n"
    "#define RT_HIT_PRIM(q) (int(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true)) + rayQueryGetIntersectionPrimitiveIndexEXT(q, true))\n"
    "vec3 rt_jit = vec3(0.0);\n"      /* the path tracer's direct light: soft-shadow jitter offset inside the lamp radius */
    /* [witchtime] B3's lamps (game_rt_lamps, [20] its kind): the game's falloffs, a quadratic window, no inverse square */
    "vec3 b3_lamp(int i, vec3 P, vec3 n, out vec3 ov, out float od, out float otm, out float osh) {\n"
    "  vec4 lp = lt[i*10], ld = lt[i*10+1], lc = lt[i*10+2], lm = lt[i*10+3], lf = lt[i*10+4], lb = lt[i*10+5];\n"
    "  int k = int(lb.x + 0.5); vec3 c = lp.xyz; float R = lp.w, S = ld.w, a;\n"
    "  if (k == 3) { float s = clamp(dot(ld.xyz, P - lp.xyz) / max(lf.y, 1e-6), 0.0, 1.0); c += ld.xyz * s; R = mix(lm.z, lf.z, s); S = mix(ld.w, lf.w, s); }\n"
    "  vec3 v = c - P; float d = length(v);\n"
    "  if (!(d > 0.0) || d >= lp.w) return vec3(0.0);\n"
    "  vec3 L = v / d;\n"
    "  if (k == 1 || k == 3) { a = 1.0 - clamp((d - S) / max(R - S, 1e-4), 0.0, 1.0); a *= a; }\n"
    "  else if (k == 2) { float cn = clamp(clamp(dot(L, ld.xyz) - lc.w, 0.0, 1.0) * lm.x, 0.0, 1.0), ds = (1.0 - clamp(d / R, 0.0, 1.0)) * lf.x; a = cn * cn * ds * ds; L = ld.xyz; }\n"
    "  else if (k == 4) { vec3 b = vec3(dot(lt[i*10+6].xyz, v), dot(lt[i*10+7].xyz, v), dot(lt[i*10+8].xyz, v)); float mx = max(abs(b.x), max(abs(b.y), abs(b.z)));\n"
    "    if (mx > 1.0) return vec3(0.0); a = 1.0 - clamp((mx - lb.y) / max(1.0 - lb.y, 1e-4), 0.0, 1.0); a *= a; }\n"
    "  else { vec4 q = mat4(lt[i*10+6], lt[i*10+7], lt[i*10+8], lt[i*10+9]) * vec4(P, 1.0); vec3 x = q.xyz / q.w;\n"
    "    if (!(q.w > 0.0) || x.z <= 0.0 || abs(x.x) > 1.0 || abs(x.y) > 1.0) return vec3(0.0);\n"
    "    a = (1.0 - clamp((x.z - ld.w) / max(1.0 - ld.w, 1e-4), 0.0, 1.0)) * (1.0 - clamp((max(abs(x.x), abs(x.y)) - lb.y) / max(1.0 - lb.y, 1e-4), 0.0, 1.0)); a *= a; }\n"
    "  float nl = dot(n, L);\n"
    "  if (nl <= 0.0 || a <= 0.0) return vec3(0.0);\n"
    "  ov = v / d; od = d; otm = d - lm.w; osh = lm.w;\n"
    "  return lc.rgb * a * nl;\n}\n"
    "vec3 lamp_eval(int i, vec3 P, vec3 n, out vec3 ov, out float od, out float otm, out float osh) {\n"
    "  osh = -1.0; ov = vec3(0.0); od = 0.0; otm = 0.0;\n"
    "  vec4 lp = lt[i * 10];\n"
    "  if (lp.w < 0.0) { float cd = dot(n, lp.xyz); if (cd <= 0.0) return vec3(0.0); ov = lp.xyz; od = -lp.w; otm = od; osh = 0.0; return lt[i * 10 + 2].rgb * cd; }\n"      /* [witchtime] a directional light (the sun): xyz towards it, -w how far its shadow rays go */
    "  if (lt[i * 10 + 5].x > 0.5) return b3_lamp(i, P, n, ov, od, otm, osh);\n"      /* [witchtime] B3's own lamps (game_rt_lamps) */
    /* [witchtime] an ambient box (rt_rooms_add, kind 4): [6..8] view -> box-local rows, [4] its size and fade; constant light
     * inside, fading to 0 at the faces, half from below ([1] world up); unshadowed (osh stays -1) */
    "  if (lt[i * 10 + 3].y > 3.5) {\n"
    "    vec4 q = vec4(P, 1.0), lf = lt[i * 10 + 4]; vec3 b = vec3(dot(lt[i * 10 + 6], q), dot(lt[i * 10 + 7], q), dot(lt[i * 10 + 8], q));\n"
    "    float e = min(min(b.x, min(b.y, b.z)), min(lf.x - b.x, min(lf.y - b.y, lf.z - b.z)));\n"
    "    if (!(e > 0.0)) return vec3(0.0);\n"
    "    return lt[i * 10 + 2].rgb * (lf.w > 0.0 ? min(e / lf.w, 1.0) : 1.0) * (0.5 + 0.5 * dot(n, lt[i * 10 + 1].xyz));\n  }\n"
    "  vec3 v = lp.xyz - P;\n  float d2 = dot(v, v);\n  if (d2 >= lp.w * lp.w || d2 <= 0.0) return vec3(0.0);\n"
    "  float d = sqrt(d2), invd = 1.0 / d, wr = lt[i * 10 + 3].y > 2.5 ? lt[i * 10 + 4].w : 0.0;\n  v *= invd;\n"      /* [witchtime] wr: a probe's wrapped N.L (kind 3) */
    "  float ndv = (dot(n, v) + wr) / (1.0 + wr);\n  if (ndv <= 0.0) return vec3(0.0);\n"
    "  vec4 ld = lt[i * 10 + 1], lc = lt[i * 10 + 2], lm = lt[i * 10 + 3];\n"
    "  float c = 0.0;\n"
    "  if (lm.y > 0.5) { c = dot(v, ld.xyz); if (lm.y < 1.5 && c < lc.w) return vec3(0.0); }\n"
    "  vec4 lf = lt[i * 10 + 4];\n"
    "  float x = max(d - ld.w, 0.0), t = min(x / max(lp.w - ld.w, 1e-4), 1.0), t4 = t * t * t * t;\n"
    "  float a = ndv * (1.0 - t4) * (1.0 - t4) / (x * x + 1.0);\n"
    "  if (lf.y > lf.x) { float f = clamp((d - lf.x) / (lf.y - lf.x), 0.0, 1.0); f *= f; a *= f * f; }\n"
    "  if (lm.y > 1.5 && lm.y < 2.5) {\n"      /* [witchtime] not a probe (3) */
    "    if (c < 0.0) c *= 1.0 - 2.0 * lf.w;\n"
    "    a *= textureLod(mats[nonuniformEXT(int(lf.z))], vec2(clamp(1.0 - c, 0.002, 0.998), 0.5), 0.0).r;\n"
    "  } else if (lm.y > 0.5 && lm.y < 1.5) {\n"
    "    float da = lm.x - lm.z, db = lc.w - lm.x;\n"
    "    float A = da == 0.0 ? (c < lm.x ? 1e30 : 0.0) : max((lm.x - c) / da, 0.0), B = db == 0.0 ? 1e30 : (lc.w - c) / db;\n"
    "    float k = clamp(0.5 * (A + B), 0.0, 1.0);\n    a *= k * k;\n  }\n"
    "  if (a <= 0.0) return vec3(0.0);\n"
    "  vec3 col = lc.rgb * a;\n"
    "  if (max(col.r, max(col.g, col.b)) < 1e-4) return vec3(0.0);\n"
    "  if (lf.z > 0.5 && lm.y < 1.5) {\n"
    "    vec4 pc = mat4(lt[i * 10 + 6], lt[i * 10 + 7], lt[i * 10 + 8], lt[i * 10 + 9]) * vec4(P, 1.0);\n"
    "    vec2 pu = pc.xy / pc.w * lf.w * vec2(0.5, -0.5) + 0.5;\n"
    "    col *= pc.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0 ? textureLod(mats[nonuniformEXT(int(lf.z))], pu, 0.0).rgb : vec3(0.0);\n"
    "    if (max(col.r, max(col.g, col.b)) < 1e-4) return vec3(0.0);\n  }\n"
    "  ov = v; od = d; otm = d - lm.w; osh = lm.w;\n  return col;\n}\n"
    "vec3 lamps_range(vec3 P, vec3 n, int i0, int i1) {\n  vec3 s = vec3(0.0);\n  int nl = min(i1, int(clamp(lhdr.x, 0.0, 128.0)));\n"      /* [witchtime] lamps i0 .. i1 - 1 (k_pt_e: the hand-placed ones) */
    "  for (int i = max(i0, 0); i < nl; i++) {\n    vec3 v; float d, tm, sh;\n"
    "    vec3 col = lamp_eval(i, P, n, v, d, tm, sh);\n"
    "    if (col == vec3(0.0)) continue;\n"
    "    if (sh >= 0.0 && tm > 0.0) {\n      rayQueryEXT q;\n"
    "      RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x07u, P + n * 0.01, 0.0, normalize(v * d + rt_jit), tm);\n"
    "      if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) continue;\n    }\n"
    "    s += col;\n  }\n  return s;\n}\n"
    /* [witchtime] ta (half size, .a the view distance) at this pixel: the 2 x 2 texels weighted by bilinear and depth agreement */
    "vec3 rt_up(vec2 uv, float L) {\n  ivec2 hs = textureSize(ta, 0);\n  vec2 hp = uv * vec2(hs) - 0.5;\n  ivec2 b = ivec2(floor(hp));\n  vec2 f = hp - vec2(b);\n"
    "  vec3 g = vec3(0.0);\n  float ws = 0.0;\n"
    "  for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {\n"
    "    vec4 q = texelFetch(ta, clamp(b + ivec2(i, j), ivec2(0), hs - 1), 0);\n"
    "    float w = (i == 0 ? 1.0 - f.x : f.x) * (j == 0 ? 1.0 - f.y : f.y) * (q.a > 0.0 ? exp(-abs(q.a - L) / (0.03 * L)) : 0.0) + 1e-5;\n"
    "    g += q.rgb * w; ws += w;\n  }\n  g = max(g / ws, vec3(0.0));\n  return any(isnan(g)) || any(isinf(g)) ? vec3(0.0) : g;\n}\n"
    "vec3 lamps(vec3 P, vec3 n) {\n  vec3 s = vec3(0.0);\n  int nl = int(clamp(lhdr.x, 0.0, 128.0));\n"
    "  for (int i = 0; i < nl; i++) {\n    vec3 v; float d, tm, sh;\n"
    "    vec3 col = lamp_eval(i, P, n, v, d, tm, sh);\n"
    "    if (col == vec3(0.0)) continue;\n"
    "    if (sh >= 0.0 && tm > 0.0) {\n      rayQueryEXT q;\n"
    "      RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, P + n * 0.01, 0.0, normalize(v * d + rt_jit), tm);\n"
    "      if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) continue;\n    }\n"
    "    s += col;\n  }\n  return s;\n}\n"
    /* Secondary bounce/reflection lighting: unshadowed fill lights accumulated directly, shadowed lights reservoir-sampled to at most 1 shadow ray. */
    "vec3 lamps_one(vec3 P, vec3 n, float rng) {\n  vec3 unsh = vec3(0.0), bcol = vec3(0.0), bv = vec3(0.0);\n  float wsum = 0.0, bw = 0.0, btm = 0.0;\n"
    "  int nl = int(clamp(lhdr.x, 0.0, 128.0));\n"
    "  for (int i = 0; i < nl; i++) {\n    vec3 v; float d, tm, sh;\n"
    "    vec3 col = lamp_eval(i, P, n, v, d, tm, sh);\n"
    "    if (col == vec3(0.0)) continue;\n"
    "    if (sh < 0.0 || tm <= 0.0) { unsh += col; continue; }\n"
    "    float w = dot(col, vec3(0.3, 0.6, 0.1));\n    wsum += w;\n"
    "    if (fract(rng + float(i) * 0.6180339) * wsum < w) { bw = w; bcol = col; bv = v; btm = tm; }\n  }\n"
    "  if (bw > 0.0) {\n    rayQueryEXT q;\n"
    "    RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, P + n * 0.01, 0.0, bv, btm);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) unsh += bcol * (wsum / bw);\n  }\n  return unsh;\n}\n"
    "vec3 albedo(int prim, vec2 w, float f) {\n  int i = prim * 6;\n  vec4 ua = vb[i + 1];\n  int m = int(ua.z);\n  if (m <= 0) return vec3(0.5);\n  if (ua.w < 0.5) return textureLod(mats[nonuniformEXT(m)], vec2(0.5), 16.0).rgb;\n"
    "  return textureLod(mats[nonuniformEXT(m)], rt_tc(prim, w, f), 2.0).rgb;\n}\n";

static const char k_rt_trace[] =
    "  float d = textureLod(dep, uv, 0.0).r, g = textureLod(gao, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (d >= 1.0 || mode == 3 || (mode == 2 && uv.x < 0.5)) { imageStore(o0, p, vec4(g, 0.0, 0.0, 0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"                                                      /* view distance of a device depth (0 .. 1) */
    "  vec3 e = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0);\n"
    "  float el = length(e), want = L * el;\n  vec3 dir = e / el;\n"
    "  rayQueryEXT q;\n  RT_TRACE(q, gl_RayFlagsOpaqueEXT, 0x01u, vec3(0.0), max(0.0, want * 0.975 - 0.005), dir, want * 1.025 + 0.005);\n"
    "  float t = rayQueryGetIntersectionTEXT(q, true);\n"
    "  if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT || abs(t - want) > 0.02 * want + 0.002) {\n"
    "    imageStore(o0, p, vec4(mode == 1 ? 1.0 : g, -L, 0.0, 0.0)); return;\n  }\n"         /* the visible surface is not in the structure: the game's own value */
    "  int i = RT_HIT_PRIM(q) * 6;\n"
    "  bool dyn = u.k.w > 0.5 && RT_HIT_PRIM(q) >= int(u.k.w);\n"      /* [witchtime] k.w: the static triangles' count in the sky pass: past it a character (or another moving thing) */
    "  if (dyn && u.k.z <= 0.0) { imageStore(o0, p, vec4(1.0, L, 0.0, 0.0)); return; }\n"
    "  vec3 a = vb[i].xyz, b = vb[i + 2].xyz, c = vb[i + 4].xyz;\n"
    "  vec3 n = normalize(mat3(rayQueryGetIntersectionObjectToWorldEXT(q, true)) * cross(b - a, c - a));\n  if (dot(n, dir) > 0.0) n = -n;\n"
    "  vec3 o = dir * t + n * (0.002 * t + 0.0005);\n"
    "  vec3 ns = rt_decode_normal(uv);\n"
    "  if (mode == 4) { imageStore(o0, p, vec4(dot(ns, n), L, 0.0, 0.0)); return; }\n"      /* TEST: how well the two agree */
    "  if (dot(ns, n) > 0.3 && mode != 5) n = ns;\n"
    "  vec3 tx = normalize(abs(n.y) < 0.99 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0))), ty = cross(n, tx);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715))));\n"
    "  int N = int(u.sz.z);\n  float vis = 0.0;\n"
    "  for (int s = 0; s < N; s++) {\n"
    "    float r1 = fract(r0 + float(s) * 0.618034), r2 = (float(s) + fract(r0 * 7.0 + 0.5)) / float(N), ph = 6.2831853 * r1, sr = sqrt(r2);\n"
    "    vec3 rd = tx * cos(ph) * sr + ty * sin(ph) * sr + n * sqrt(1.0 - r2);\n"
    "    float tl = u.up.w > 0.0 && dot(rd, u.up.xyz) < 0.0 ? min(u.k.x, u.up.w) : u.k.x;\n"      /* [witchtime] up.w: below the horizon only near hits count (the game's light probe holds the ground) */
    "    rayQueryEXT a2;\n    RT_TRACE(a2, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x01u, o, 0.0, rd, tl);\n"
    "    if (rayQueryGetIntersectionTypeEXT(a2, true) == gl_RayQueryCommittedIntersectionNoneEXT) vis += 1.0;\n"
    "    else { float f = rayQueryGetIntersectionTEXT(a2, true) / tl; vis += f * f; }\n"
    "  }\n  float v = pow(vis / float(N), u.k.y);\n  imageStore(o0, p, vec4(dyn ? mix(1.0, v, u.k.z) : v, L, 0.0, 0.0));\n}\n";

static const char k_rt_blur[] =
    "  vec2 c = texelFetch(ta, p, 0).rg;\n  if (c.g <= 0.0) { imageStore(o0, p, vec4(c.r)); return; }\n"
    "  float s = 0.0, ws = 0.0;\n"
    "  for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) {\n"
    "    vec2 q = texelFetch(ta, clamp(p + ivec2(x, y), ivec2(0), ivec2(u.sz.xy) - 1), 0).rg;\n"
    "    float w = q.g > 0.0 ? exp(-abs(q.g - c.g) / (0.02 * c.g)) * exp(-float(x * x + y * y) / 4.5) : 0.0;\n"
    "    s += q.r * w; ws += w;\n  }\n  imageStore(o0, p, vec4(s / ws));\n}\n";

static const char k_rt_shadow[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (mode == 2 && uv.x < 0.5) { imageStore(o0, p, vec4(2.0)); return; }\n"
    "  if (d >= 1.0) { imageStore(o0, p, vec4(1.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec4 c = u.lm * vec4(P, 1.0);\n"
    "  if (c.w <= 0.0 || abs(c.x) > c.w || abs(c.y) > c.w || c.z > c.w) { imageStore(o0, p, vec4(1.0)); return; }\n"
    "  vec3 n = rt_decode_normal(uv);\n"
    "  vec3 o = P + n * (0.004 * L + 0.003), ld = normalize(u.lp.xyz - o);\n"
    "  if (dot(n, ld) <= 0.0) { imageStore(o0, p, vec4(0.0)); return; }\n"
    "  vec3 tx = normalize(abs(ld.y) < 0.99 ? cross(ld, vec3(0.0, 1.0, 0.0)) : cross(ld, vec3(1.0, 0.0, 0.0))), ty = cross(ld, tx);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715))));\n"
    "  int N = int(u.sz.z);\n  float vis = 0.0;\n"
    "  for (int s = 0; s < N; s++) {\n"
    "    float a = 6.2831853 * fract(r0 + float(s) * 0.618034), rr = u.sz.w * sqrt((float(s) + fract(r0 * 7.0 + 0.5)) / float(N));\n"
    "    vec3 t2 = u.lp.xyz + (tx * cos(a) + ty * sin(a)) * rr - o;\n    float d2 = length(t2), tm = d2 - u.lp.w;\n"
    "    if (tm <= 0.0) { vis += 1.0; continue; }\n"
    "    rayQueryEXT q;\n    RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, o, 0.0, t2 / d2, tm);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) vis += 1.0;\n"
    "    if (s == 1 && N > 2 && (vis == 0.0 || vis == 2.0)) { vis *= 0.5 * float(N); break; }\n"
    "  }\n  imageStore(o0, p, vec4(vis / float(N)));\n}\n";

static const char k_gi_trace[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  if (d >= 1.0) { imageStore(o0, p, vec4(0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "#ifndef RT_NO_DEBUG\n"
    "  if (int(u.ab.w) == 8) {\n"
    "    vec3 P8 = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "    vec3 n8 = rt_decode_normal(uv);\n"
    "    imageStore(o0, p, vec4(lamps(P8 + n8 * (0.004 * L + 0.003), n8), L)); return;\n  }\n"
    "  if (int(u.ab.w) == 7) {\n"
    "    vec3 e = normalize(vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0));\n"
    "    rayQueryEXT q0;\n    RT_TRACE(q0, gl_RayFlagsOpaqueEXT, 0x01u, vec3(0.0), 0.0, e, 1000.0);\n"
    "    vec3 c0 = vec3(1.0, 0.0, 1.0);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q0, true) != gl_RayQueryCommittedIntersectionNoneEXT) { int hp0 = RT_HIT_PRIM(q0); c0 = albedo(hp0, rayQueryGetIntersectionBarycentricsEXT(q0, true), vb[hp0 * 6].w); }\n"
    "    imageStore(o0, p, vec4(c0, L)); return;\n  }\n"
    "#endif\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec3 n = rt_decode_normal(uv);\n"
    "  vec3 o = P + n * (0.004 * L + 0.003);\n"
    "  vec3 tx = normalize(abs(n.y) < 0.99 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0))), ty = cross(n, tx);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715))));\n"
    "  int N = int(u.sz.z);\n  vec3 sum = vec3(0.0), avg = textureLod(gao, vec2(0.5), 20.0).rgb;\n"
    "  float cap = u.k.z * max(avg.r, max(avg.g, avg.b));\n"
    "  for (int s = 0; s < N; s++) {\n"
    "    float r1 = fract(r0 + float(s) * 0.618034), r2 = (float(s) + fract(r0 * 7.0 + 0.5)) / float(N), ph = 6.2831853 * r1, sr = sqrt(r2);\n"
    "    vec3 rd = tx * cos(ph) * sr + ty * sin(ph) * sr + n * sqrt(1.0 - r2);\n"
    "    vec3 ro = o, thr = vec3(1.0);\n"
    "    for (int bn = 0; bn < int(clamp(u.k.y, 0.0, 8.0)); bn++) {\n"
    "      rayQueryEXT q;\n      RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsCullBackFacingTrianglesEXT, 0x05u, ro, bn == 0 ? 0.12 : 0.0, rd, u.k.x);\n"
    "      if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) { if (bn > 0 || lhdr.w < 0.5) sum += thr * avg * lhdr.y; break; }\n"      /* [witchtime] lhdr.w: the materials keep their own sky (k_pt_e) */
    "      vec3 h = ro + rd * rayQueryGetIntersectionTEXT(q, true);\n      float hz = -h.z;\n"
    "      vec2 hu = vec2((u.pr.x * h.x / hz - u.pr.z) * 0.5 + 0.5, 0.5 - (u.pr.y * h.y / hz - u.pr.w) * 0.5);\n"
    "      if (hz > 0.05 && hu.x > 0.0 && hu.y > 0.0 && hu.x < 1.0 && hu.y < 1.0 && abs(u.ab.y / (u.ab.x + textureLod(dep, hu, 0.0).r) - hz) <= 0.03 * hz + 0.03) {\n"
    "        vec4 c = u.pm * vec4(h, 1.0);\n        vec2 pu = vec2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);\n"
    "        if (c.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0) sum += thr * min(max(textureLod(gao, pu, 3.0).rgb, vec3(0.0)), vec3(cap));\n"
    "        break;\n      }\n"
    "      if (u.sz.w <= 0.0) break;\n"
    "      int hprim = RT_HIT_PRIM(q), hp = hprim * 6;\n"
    "      vec4 ha = vb[hp];\n      vec3 hn = normalize(mat3(rayQueryGetIntersectionObjectToWorldEXT(q, true)) * cross(vb[hp + 2].xyz - ha.xyz, vb[hp + 4].xyz - ha.xyz));\n"
    "      if (dot(hn, rd) > 0.0) hn = -hn;\n"
    "      thr *= albedo(hprim, rayQueryGetIntersectionBarycentricsEXT(q, true), ha.w);\n"
    "      sum += min(thr * lamps_one(h + hn * 0.01, hn, fract(r1 * 19.3 + float(bn) * 0.71)) * u.sz.w, vec3(cap));\n"
    "      if (bn >= 1) { float p_rr = clamp(max(thr.r, max(thr.g, thr.b)), 0.15, 0.95); if (fract(r0 * 17.0 + float(s) * 0.43 + float(bn) * 0.29) > p_rr) break; thr /= p_rr; }\n"
    "      ro = h + hn * 0.01;\n"
    "      float b1 = fract(r1 * 3.7 + 0.31 * float(bn + 1)), b2 = fract(r2 * 5.3 + 0.17 * float(bn + 1)), bp = 6.2831853 * b1, bs = sqrt(b2);\n"
    "      vec3 bx = normalize(abs(hn.y) < 0.99 ? cross(hn, vec3(0.0, 1.0, 0.0)) : cross(hn, vec3(1.0, 0.0, 0.0))), by = cross(hn, bx);\n"
    "      rd = bx * cos(bp) * bs + by * sin(bp) * bs + hn * sqrt(1.0 - b2);\n"
    "    }\n"
    "  }\n"
    "  vec3 nee = vec3(0.0);\n"
    "  uint em_n = lhdr.z > 0.0 ? min(em_cnt, 144u) : 0u;\n"
    "  if (em_n > 0u) {\n    float wsum = 0.0, wp = 0.0, ed = 0.0;\n    vec3 ec = vec3(0.0), ev = vec3(0.0);\n"
    "    for (uint i = 0u; i < em_n; i++) {\n"
    "      vec3 v = em[i * 3u + 1u].xyz - o;\n      float d2 = dot(v, v);\n      if (d2 < 0.0025) continue;\n"
    "      float cr_d = dot(n, v);\n      if (cr_d <= 0.0) continue;\n"
    "      float dd = sqrt(d2), invd = 1.0 / dd;\n      v *= invd;\n      float cr = cr_d * invd;\n"
    "      vec4 e = em[i * 3u];\n"
    "      float ce = 0.5 + 0.5 * max(dot(em[i * 3u + 2u].xyz, -v), 0.0);\n"
    "      float g = e.a * cr * ce / max(d2, e.a), w = dot(e.rgb, vec3(0.3, 0.6, 0.1)) * g;\n      wsum += w;\n"
    "      if (fract(r0 * 31.0 + float(i) * 0.6180339) * wsum < w) { wp = w; ec = e.rgb * g; ev = v; ed = dd; }\n    }\n"
    "    if (wp > 0.0) {\n      rayQueryEXT q2;\n"
    "      RT_TRACE(q2, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, o, 0.0, ev, max(ed - 0.2, 0.0));\n"
    "      if (rayQueryGetIntersectionTypeEXT(q2, true) == gl_RayQueryCommittedIntersectionNoneEXT) nee = ec * (wsum / wp) * (lhdr.z / 3.14159265);\n    }\n  }\n"
    "  imageStore(o0, p, vec4(sum / float(N) + nee, L));\n}\n";

static const char k_em[] =
    "  ivec2 t = p;\n"
    "  vec3 avg = textureLod(gao, vec2(0.5), 20.0).rgb, s = vec3(0.0);\n  float cap = u.k.z * max(avg.r, max(avg.g, avg.b)), cnt = 0.0, best = 0.0;\n  vec2 bu = vec2(0.0);\n"
    "  for (int j = 0; j < 15; j++) for (int i = 0; i < 15; i++) {\n"
    "    vec2 q = (vec2(t) + (vec2(i, j) + 0.5) / 15.0) / vec2(16.0, 9.0);\n"
    "    vec3 c = textureLod(gao, q, 2.0).rgb;\n"
    "    if (u.k.w > 0.5) { vec2 h = 0.25 / vec2(240.0, 135.0);\n"
    "      c -= 0.5 * (textureLod(ta, q + vec2(-h.x, -h.y), 0.0).rgb + textureLod(ta, q + vec2(h.x, -h.y), 0.0).rgb + textureLod(ta, q + vec2(-h.x, h.y), 0.0).rgb + textureLod(ta, q + h, 0.0).rgb); }\n"
    "    else c -= vec3(cap);\n"
    "    c = max(c, vec3(0.0));\n    float l = dot(c, vec3(0.3, 0.6, 0.1));\n"
    "    if (l <= 0.0 || textureLod(dep, q, 0.0).r >= 1.0) continue;\n"
    "    s += c; cnt += 1.0;\n    if (l > best) { best = l; bu = q; }\n  }\n"
    "  if (cnt == 0.0) return;\n"
    "  float L = u.ab.y / (u.ab.x + textureLod(dep, bu, 0.0).r);\n"
    "  vec3 P = vec3((bu.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - bu.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec3 ne = rt_decode_normal(bu);\n"
    "  float area = cnt * (2.0 * L / (u.pr.x * 240.0)) * (2.0 * L / (u.pr.y * 135.0)) / max(dot(ne, -normalize(P)), 0.25);\n"
    "  uint ei = atomicAdd(em_cnt, 1u);\n  if (ei < 144u) { em[ei * 3u] = vec4(s / cnt, area); em[ei * 3u + 1u] = vec4(P, 1.0); em[ei * 3u + 2u] = vec4(ne, 0.0); }\n}\n";

static const char k_gi_temporal[] =
    "  vec4 cur = texelFetch(ta, p, 0);\n  if (any(isnan(cur)) || any(isinf(cur))) cur = vec4(0.0);\n  cur.rgb = min(max(cur.rgb, vec3(0.0)), vec3(4096.0));\n"
    "  float L = cur.a;\n  if (L <= 0.0 || u.k.w >= 1.0) { imageStore(o0, p, cur); return; }\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec4 c = u.pm * vec4(P, 1.0);\n  vec2 pu = vec2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);\n"
    "  if (c.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0) {\n"
    "    vec4 h = textureLod(gao, pu, 0.0);\n"
    "    if (!(any(isnan(h)) || any(isinf(h))) && abs(h.a - c.w) < 0.05 * c.w + 0.02) cur.rgb = mix(min(max(h.rgb, vec3(0.0)), vec3(4096.0)), cur.rgb, u.k.w);\n  }\n"
    "  imageStore(o0, p, cur);\n}\n";

static const char k_gi_blur[] =
    "  vec4 c = texelFetch(ta, p, 0);\n  if (c.a <= 0.0) { imageStore(o0, p, c); return; }\n"
    "  ivec2 dir = u.k.z > 0.5 ? ivec2(0, 2) : ivec2(2, 0), lim = ivec2(u.sz.xy) - 1;\n"
    "  float inv_d = 1.0 / (0.03 * c.a);\n"
    "  vec3 s = c.rgb;\n  float ws = 1.0;\n"
    "  for (int x = -3; x <= 3; x++) {\n"
    "    if (x == 0) continue;\n"
    "    vec4 q = texelFetch(ta, clamp(p + dir * x, ivec2(0), lim), 0);\n"
    "    float w = q.a > 0.0 ? exp(-abs(q.a - c.a) * inv_d - float(x * x) * 0.125) : 0.0;\n"
    "    s += q.rgb * w; ws += w;\n  }\n  imageStore(o0, p, vec4(s / ws, c.a));\n}\n";

static const char k_gi_comp[] =
    "  vec3 lb = textureLod(gao, uv, 0.0).rgb;\n  float d = textureLod(dep, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (d >= 1.0 || (mode == 2 && uv.x < 0.5)) { imageStore(o0, p, vec4(lb, 1.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  ivec2 hs = textureSize(ta, 0);\n  vec2 hp = uv * vec2(hs) - 0.5;\n  ivec2 b = ivec2(floor(hp));\n  vec2 f = hp - vec2(b);\n"
    "  vec3 g = vec3(0.0);\n  float ws = 0.0;\n"
    "  for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {\n"
    "    vec4 q = texelFetch(ta, clamp(b + ivec2(i, j), ivec2(0), hs - 1), 0);\n"
    "    float w = (i == 0 ? 1.0 - f.x : f.x) * (j == 0 ? 1.0 - f.y : f.y) * (q.a > 0.0 ? exp(-abs(q.a - L) / (0.03 * L)) : 0.0) + 1e-5;\n"
    "    g += q.rgb * w; ws += w;\n  }\n  g = max(g / ws, vec3(0.0)) * u.k.y;\n"
    "  vec3 outc = mode == 6 || mode == 8 ? g : lb + g;\n  if (any(isnan(outc)) || any(isinf(outc))) outc = vec3(0.0);\n"
    "  imageStore(o0, p, vec4(min(max(outc, vec3(0.0)), vec3(4096.0)), 1.0));\n}\n";

static const char k_pt_direct[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  if (d >= 1.0) { imageStore(o0, p, vec4(0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec3 n = rt_decode_normal(uv);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715)))), r1 = fract(r0 * 7.0 + 0.5), r2 = fract(r0 * 13.0 + 0.25);\n"
    "  float jz = 2.0 * r1 - 1.0, jr = sqrt(max(1.0 - jz * jz, 0.0)), ja = 6.2831853 * r0;\n"
    "  rt_jit = vec3(jr * cos(ja), jr * sin(ja), jz) * (u.k.x * pow(r2, 0.3333));\n"
    "  imageStore(o0, p, vec4(lamps(P + n * (0.004 * L + 0.003), n), L));\n}\n";

/* [witchtime] GAME_RT_FORWARD: occlusion and bounce light into the scene's colour (gao: the colour, ta: the blurred half-size
 * bounce light with its view distance in .a, gb: the occlusion at full size). There is no albedo or light image in a forward
 * scene, so the bounce is relative to the pixel's own light (the screen-space prototype's form, ~/Documents/b3-ray-tracing):
 * colour * g / (own light + bounce), bounded by the colour and free of the scene's exposure (1 in menus, 6..180 in cutscenes);
 * Where the eye ray finds a STATIC mesh (the environment: the first k.w triangles of vb) with a colour texture AND its texture
 * coordinates (the materials' pool or the alpha test's own), albedo x g instead (WT_RT_FWD_ALBEDO=0: never). Characters keep the
 * relative form: their unit 0 is not always the base colour (Bayonetta's suit came out green even with its own coordinates). Without them it stays relative: a whole atlas's average
 * painted Bayonetta's hair and suit green and yellow (Chapter 2). k: x occlusion strength, y bounce strength, z the albedo switch. WT_RT_DEBUG 6: the bounce light alone, 10: the occlusion on the colour's grey, 11: the albedo's hue at the
 * pixel's brightness (magenta: none known). */
static const char k_fwd_comp[] =
    "  vec4 a = textureLod(gao, uv, 0.0);\n  float d = textureLod(dep, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (any(isnan(a)) || any(isinf(a))) a = vec4(0.0, 0.0, 0.0, a.a == a.a ? a.a : 1.0);\n"
    "  if (d >= 1.0 || (mode == 2 && uv.x < 0.5)) { imageStore(o0, p, a); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 g = rt_up(uv, L);\n"
    "  float ao = clamp(textureLod(gb, uv, 0.0).r, 0.0, 1.0);\n  ao = mix(1.0, ao, u.k.x);\n"
    "  vec3 c = max(a.rgb, vec3(0.0));\n  float la = dot(c, vec3(0.3, 0.6, 0.1)), lg = dot(g, vec3(0.3, 0.6, 0.1));\n"
    "  vec3 tint = clamp(g / max(lg, 1e-6), vec3(0.6), vec3(1.6));\n"      /* how far the bounce may shift a pixel's hue: Chapter 2's red smoke turned Shinjuku pink */
    "  vec3 bounce = c * tint * (lg / max(la + lg, 1e-6));\n"
    "  if (u.k.z > 0.5 && (lg > 0.0 || mode == 11)) {\n"      /* the pixel's own material where the eye ray finds it in the structure: albedo x incoming light */
    "    vec3 e = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0);\n    float el = length(e), want = L * el;\n    e /= el;\n"
    "    rayQueryEXT q;\n    RT_TRACE(q, gl_RayFlagsOpaqueEXT, 0x01u, vec3(0.0), max(0.0, want * 0.975 - 0.005), e, want * 1.025 + 0.005);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) { int hp = RT_HIT_PRIM(q);\n"
    "      if (int(vb[hp * 6 + 1].z) > 0 && vb[hp * 6 + 1].w > 0.5 && hp < int(u.k.w)) { vec3 al = albedo(hp, rayQueryGetIntersectionBarycentricsEXT(q, true), vb[hp * 6].w); bounce = al * tint * lg;\n"
    "        if (mode == 11) { imageStore(o0, p, vec4(al / max(dot(al, vec3(0.3, 0.6, 0.1)), 1e-3) * la, a.a)); return; } } }\n"
    "    if (mode == 11) { imageStore(o0, p, vec4(vec3(la) * vec3(1.0, 0.0, 1.0), a.a)); return; }\n  }\n"
    /* glow: occlusion darkens only the opaque scene's share of the pixel (the kept scene, before blended effects) and at most an
     * ambient-sized amount (u.sz.z x the scene's mean): emitters (lava, screens, fire), hot speculars and effects keep their light */
    "  vec3 opq = c; float cap = 1e30;\n"
    "  if (u.sz.w > 0.5) { opq = min(max(textureLod(pv, uv, 0.0).rgb, vec3(0.0)), c); cap = u.sz.z * dot(textureLod(pv, vec2(0.5), 20.0).rgb, vec3(0.3, 0.6, 0.1)); }\n"
    "  vec3 outc = c - (1.0 - ao) * min(opq, vec3(cap)) + u.k.y * bounce;\n"
    "  if (mode == 6) outc = g;\n  else if (mode == 10) outc = vec3(la * ao);\n"
    "  if (any(isnan(outc)) || any(isinf(outc))) outc = c;\n"
    "  imageStore(o0, p, vec4(outc, a.a));\n}\n";

/* [witchtime] GAME_RT_FORWARD: the sun's shadow into the game's own screen-space shadow mask (gao: that mask, .x the sun's
 * visibility). k.xyz: towards the sun (view space), k.w: the cone's spread; pm[0]: x how far rays go, y 1: replace the game's
 * cascades (WT_RT_SUN_MIX=0), else the darker of both (off-screen casters the structure lacks keep the game's shadow). */
static const char k_sun[] =
    "  vec4 gm = textureLod(gao, uv, 0.0);\n  float d = textureLod(dep, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (d >= 1.0 || (mode == 2 && uv.x < 0.5)) { imageStore(o0, p, gm); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec3 n = rt_decode_normal(uv), ld = normalize(u.k.xyz);\n  float vis = 1.0;\n"
    "  if (u.pm[1].x > 0.5) {\n"      /* [witchtime] a character (past the static triangles, pm[1].x) keeps the game's mask: its close-up map and the skin's softening */
    "    float want = length(P);\n    rayQueryEXT q0;\n    RT_TRACE(q0, gl_RayFlagsOpaqueEXT, 0x01u, vec3(0.0), max(0.0, want * 0.975 - 0.005), P / want, want * 1.025 + 0.005);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q0, true) != gl_RayQueryCommittedIntersectionNoneEXT && abs(rayQueryGetIntersectionTEXT(q0, true) - want) <= 0.02 * want + 0.002 && RT_HIT_PRIM(q0) >= int(u.pm[1].x)) { imageStore(o0, p, gm); return; }\n"
    "  }\n"
    "  if (dot(n, ld) > 0.0) {\n"
    "    vec3 o = P + n * (0.004 * L + 0.003);\n"
    "    vec3 tx = normalize(abs(ld.y) < 0.99 ? cross(ld, vec3(0.0, 1.0, 0.0)) : cross(ld, vec3(1.0, 0.0, 0.0))), ty = cross(ld, tx);\n"
    "    float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715))));\n"
    "    int N = int(u.sz.z);\n    float hit = 0.0;\n"
    "    for (int s = 0; s < N; s++) {\n"
    "      float a = 6.2831853 * fract(r0 + float(s) * 0.618034), rr = u.k.w * sqrt((float(s) + fract(r0 * 7.0 + 0.5)) / float(N));\n"
    "      rayQueryEXT q;\n      RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x07u, o, min(max(u.pm[0].w, 0.0), 0.5 * u.pm[0].x), normalize(ld + (tx * cos(a) + ty * sin(a)) * rr), u.pm[0].x);\n"
    "      if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) hit += 1.0;\n    }\n"
    "    vis = 1.0 - hit / float(N);\n  }\n"
    "  vis = 1.0 - (1.0 - vis) * clamp(u.pm[0].z, 0.0, 1.0);\n"      /* as dark as the game's own (receiver: 1 - pcf x density) */
    "  imageStore(o0, p, vec4(u.pm[0].y > 0.5 ? vis : min(gm.x, vis), gm.yzw));\n}\n";

/* [witchtime] GAME_RT_FORWARD path tracing through the materials (game_rt_material_patch): before the materials draw, our
 * light at each pixel. Pass 0 -> E (unit 31): rgb = bounce light (ta, upsampled) + the hand-placed lights (lamps sz.z ..
 * sz.z + sz.w - 1, shadowed), a = the sky's visibility (pv: the long-radius occlusion); a < 0: no data, the material keeps the
 * game's value. Pass 1 (k.w) -> S (unit 30, lightmapped materials): the sun, N.L x the traced mask (gao .x) x colour / pi
 * (pm[0].xyz) towards k.xyz (view); S.a = pm[0].w, 1: our light replaces the lightmap, 0: it stays under our sky visibility. WT_RT_DEBUG 14: no sky (a = 0), 15: sky only (rgb = 0). */
static const char k_pt_e[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (d >= 1.0 || (mode == 2 && uv.x < 0.5)) { imageStore(o0, p, vec4(0.0, 0.0, 0.0, -1.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L, n = rt_decode_normal(uv);\n"
    "  if (u.k.w > 0.5) { float s = max(dot(n, normalize(u.k.xyz)), 0.0) * clamp(textureLod(gao, uv, 0.0).x, 0.0, 1.0); imageStore(o0, p, vec4(u.pm[0].xyz * s, u.pm[0].w)); return; }\n"
    "  vec3 g = rt_up(uv, L);\n  float lg = dot(g, vec3(0.3, 0.6, 0.1));\n  g = lg * clamp(g / max(lg, 1e-6), vec3(0.6), vec3(1.6));\n"      /* the bounce's hue, as k_fwd_comp: Chapter 2's red smoke tinted the facades */
    "  vec3 h = u.sz.w > 0.5 ? lamps_range(P + n * (0.004 * L + 0.003), n, int(u.sz.z), int(u.sz.z + u.sz.w)) : vec3(0.0);\n"
    "  float vis = clamp(textureLod(pv, uv, 0.0).r, 0.0, 1.0);\n"
    "  if (mode == 14) vis = 0.0;\n  if (mode == 15) { g = vec3(0.0); h = vec3(0.0); }\n"
    "  vec3 e = max(g + h, vec3(0.0));\n  if (any(isnan(e)) || any(isinf(e))) e = vec3(0.0);\n"
    "  imageStore(o0, p, vec4(e, vis));\n}\n";

static const char k_rf_trace[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  if (d >= 1.0) { imageStore(o0, p, vec4(0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec3 n = rt_decode_normal(uv);\n"
    "  vec3 e = normalize(P), o = P + n * (0.004 * L + 0.003);\n  float ce = max(dot(-e, n), 0.0);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715)))), ph = 6.2831853 * fract(r0 * 7.0 + 0.5);\n"
    "  vec3 rd = reflect(e, n);\n  vec3 tx = normalize(abs(rd.y) < 0.99 ? cross(rd, vec3(0.0, 1.0, 0.0)) : cross(rd, vec3(1.0, 0.0, 0.0))), ty = cross(rd, tx);\n"
    "  rd = normalize(rd + (tx * cos(ph) + ty * sin(ph)) * (u.sz.z * sqrt(r0)));\n"
    "  if (dot(rd, n) <= 0.0) { imageStore(o0, p, vec4(0.0, 0.0, 0.0, L)); return; }\n"
    "  float f5 = 1.0 - ce, fres = 0.04 + 0.96 * f5 * f5 * f5 * f5 * f5;\n"
    "  vec3 avg = textureLod(gao, vec2(0.5), 20.0).rgb, c = vec3(0.0);\n  float cap = u.k.z * max(avg.r, max(avg.g, avg.b));\n"
    "  rayQueryEXT q;\n  RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsCullBackFacingTrianglesEXT, 0x05u, o, 0.0, rd, u.k.x);\n"
    "  if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) {\n"
    "    vec3 h = o + rd * rayQueryGetIntersectionTEXT(q, true);\n    float hz = -h.z;\n"
    "    vec2 hu = vec2((u.pr.x * h.x / hz - u.pr.z) * 0.5 + 0.5, 0.5 - (u.pr.y * h.y / hz - u.pr.w) * 0.5);\n"
    "    bool shown = hz > 0.05 && hu.x > 0.0 && hu.y > 0.0 && hu.x < 1.0 && hu.y < 1.0 && abs(u.ab.y / (u.ab.x + textureLod(dep, hu, 0.0).r) - hz) <= 0.03 * hz + 0.03;\n"
    "    vec4 pc = u.pm * vec4(h, 1.0);\n    vec2 pu = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);\n"
    "    if (shown && pc.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0) c = max(textureLod(gao, pu, 1.0).rgb, vec3(0.0));\n"
    "    else if (u.sz.w > 0.0) {\n"
    "      int hprim = RT_HIT_PRIM(q), hp = hprim * 6;\n"
    "      vec4 ha = vb[hp];\n      vec3 hn = normalize(mat3(rayQueryGetIntersectionObjectToWorldEXT(q, true)) * cross(vb[hp + 2].xyz - ha.xyz, vb[hp + 4].xyz - ha.xyz));\n"
    "      if (dot(hn, rd) > 0.0) hn = -hn;\n"
    "      c = lamps_one(h + hn * 0.01, hn, fract(r0 * 19.3 + 0.37)) * albedo(hprim, rayQueryGetIntersectionBarycentricsEXT(q, true), ha.w) * u.sz.w;\n    }\n  }\n"
    "  imageStore(o0, p, vec4(min(c, vec3(cap)) * fres, L));\n}\n";

/* Split captured triangles (vb: 32 bytes/vert) into tight vec3 position buffers (12 bytes/vert):
 * pv holds camera-visible triangles (mask 0x01), pb holds camera-backfacing/cutaway triangles (mask 0x04).
 * Inactive triangles get NaN in vertex 0's X so the BLAS builder drops them in hardware without CPU readback. */
static const char k_rt_split[] =
    "#version 460\nlayout(local_size_x = 64) in;\n"
    "layout(std430, set = 0, binding = 0) readonly buffer VB { vec4 vb[]; };\n"
    "layout(std430, set = 0, binding = 1) writeonly buffer PV { float pv[]; };\n"
    "layout(std430, set = 0, binding = 2) writeonly buffer PB { float pb[]; };\n"
    "layout(push_constant) uniform U { uint base_tri; uint tris; uint cull_tris; uint pad; vec4 cam; } u;\n"
    "void main() {\n  uint tri = gl_GlobalInvocationID.x;\n  if (tri >= u.tris) return;\n"
    "  uint i = (u.base_tri + tri) * 6u, o = tri * 9u;\n"
    "  vec4 va = vb[i];\n  vec3 a = va.xyz, b = vb[i + 2u].xyz, c = vb[i + 4u].xyz;\n"
    "  if (va.w < 0.0) { vec3 t = b; b = c; c = t; }\n"
    "  float nan = uintBitsToFloat(0x7fc00000u);\n"
    "  if (tri >= u.cull_tris || dot(cross(b - a, c - a), a - u.cam.xyz) < 0.0) {\n"
    "    pv[o] = a.x; pv[o + 1u] = a.y; pv[o + 2u] = a.z; pv[o + 3u] = b.x; pv[o + 4u] = b.y; pv[o + 5u] = b.z; pv[o + 6u] = c.x; pv[o + 7u] = c.y; pv[o + 8u] = c.z;\n"
    "    if (tri < u.cull_tris) pb[o] = nan;\n  } else {\n"
    "    pv[o] = nan;\n"
    "    pb[o] = a.x; pb[o + 1u] = a.y; pb[o + 2u] = a.z; pb[o + 3u] = b.x; pb[o + 4u] = b.y; pb[o + 5u] = b.z; pb[o + 6u] = c.x; pb[o + 7u] = c.y; pb[o + 8u] = c.z;\n  }\n}\n";

/* WT_RT_BAKE (1): how much of the game's baked light (light probes, lightmaps) stays under RT GI.
 * 1: baked light gives way where RT GI is stronger; 0: baked light removed (use config/rt_lights.txt for unlit rooms). */
static float g_rt_bake = -1.0f; static int g_rt_bake_gen;      /* (WT_RT_CMD bake changes it while the game runs) */
static float rt_bake(void) { if (g_rt_bake < 0.0f) { g_rt_bake = rt_env("WT_RT_BAKE", 1.0f); if (g_rt_bake < 0.0f) g_rt_bake = 0.0f; } return g_rt_bake; }
static int rt_bake_gen(void) { return g_rt_bake_gen; }
static int rt_patch_ver(void) { return GAME_RT_PATCH_VER; }
static volatile LONG g_rt_patched;                 /* [witchtime] material stages translated with our light (kind 3) */
static int rt_has(const char *p, size_t n, const char *s) { size_t k = strlen(s); for (; n >= k; p++, n--) if (!memcmp(p, s, k)) return 1; return 0; }      /* portable memmem (Windows UCRT lacks memmem) */
/* nvn_vk_m4.c fragment-stage patcher (Stage.rtsh):
 *   kind == 1: shadowed light stage -> wrap Shadow texture calls with rt_sh() reading unit 31 mask
 *   kind == 2: material with vertex light probes in in_attr<GAME_RT_PROBE_ATTR> -> subtract unit 31 bounce light
 *   kind >= 0x40: material with lightmap at unit (kind - 0x40) -> subtract unit 31 bounce light (and force mask at unit+1 to 1 when k==0) */
static void rt_shadow_text(MxOut *out, unsigned tex_base, int kind, float k) {
    if (kind == 3) {                               /* [witchtime] a forward material: our light in place of the game's diffuse sky / lightmap (game_rt_material_patch) */
        int mode = 0;
        if (out->nsmp >= 62 || (out->tex_units >> 30 & 3) || !game_rt_material_patch(&out->glsl, tex_base, &mode)) return;
        for (int u = 31; u >= (mode == 2 ? 30 : 31); u--) {      /* E at unit 31, and for a lightmapped one S at unit 30 */
            out->smp[out->nsmp].unit = (uint8_t)u; out->smp[out->nsmp].shadow = 0; out->smp[out->nsmp].binding = (uint16_t)(tex_base + u);
            snprintf(out->smp[out->nsmp].type, sizeof out->smp[0].type, "sampler2D"); out->nsmp++;
        }
        InterlockedIncrement(&g_rt_patched);      /* (shader worker threads) */
        return;
    }
    char *m = strstr(out->glsl, "void main() {\n");
    if (!m || out->nsmp >= 64 || (out->tex_units >> 31 & 1)) return;
    FsrStr s = {0};
    if (kind == 2) {
        char decl[600], pa_in[24], pa_use[24];
        snprintf(pa_in, sizeof pa_in, "in_attr%d", GAME_RT_PROBE_ATTR);
        snprintf(pa_use, sizeof pa_use, "in_attr%d[", GAME_RT_PROBE_ATTR);
        size_t pa_len = strlen(pa_use);
        if (!strstr(m, pa_use)) return;
        snprintf(decl, sizeof decl, "layout(set = 1, binding = %u) uniform sampler2D rt_mask;\nvec4 rt_a12;\nvoid main() {\n rt_a12 = %s;\n"
                 " { ivec2 rs = textureSize(rt_mask, 0); rt_a12.rgb = max(%s.rgb * (rs.x > 1 ? %.6f : 1.0) - 2.0 * textureLod(rt_mask, gl_FragCoord.xy / vec2(2 * rs), 0.0).rgb, vec3(0.0)); }\n", tex_base + 31, pa_in, pa_in, k);
        fsr_put(&s, out->glsl, (size_t)(m - out->glsl)); fsr_put(&s, decl, strlen(decl));
        for (const char *q = m + 14; *q; ) {
            if (!strncmp(q, pa_use, pa_len)) { fsr_put(&s, "rt_a12[", 7); q += pa_len; }
            else { fsr_put(&s, q, 1); q++; }
        }
        free(out->glsl); out->glsl = s.p;
        out->smp[out->nsmp].unit = 31; out->smp[out->nsmp].shadow = 0; out->smp[out->nsmp].binding = (uint16_t)(tex_base + 31); snprintf(out->smp[out->nsmp].type, sizeof out->smp[0].type, "sampler2D");
        out->nsmp++;
        return;
    }
    char decl[1024], lm[40] = "Shadow", lm2[40] = "";
    if (kind >= 0x40) {
        snprintf(lm, sizeof lm, "mx_t%d_sampler2D", kind - 0x40);
        if (!strstr(m, lm)) return;
        snprintf(decl, sizeof decl, "layout(set = 1, binding = %u) uniform sampler2D rt_mask;\n"
                 "vec4 rt_sh(vec4 v) { ivec2 rs = textureSize(rt_mask, 0); v.rgb = max(v.rgb * (rs.x > 1 ? %.6f : 1.0) - 1.0 * textureLod(rt_mask, gl_FragCoord.xy / vec2(2 * rs), 0.0).rgb, vec3(0.0)); return v; }\n"
                 "uvec4 rt_mk(uvec4 v) { return textureSize(rt_mask, 0).x > 1 ? uvec4(0x3f800000u) : v; }\n", tex_base + 31, k);
        if (k == 0.0f) snprintf(lm2, sizeof lm2, "mx_t%d_usampler2D", kind - 0x40 + 1);
    } else
    snprintf(decl, sizeof decl, "layout(set = 1, binding = %u) uniform sampler2D rt_mask;\n"
             "float rt_m() { vec2 s = 1.0 / vec2(textureSize(rt_mask, 0)), c = gl_FragCoord.xy * s, h = 0.5 * s;\n"
             "  return 0.25 * (textureLod(rt_mask, c + vec2(-h.x, -h.y), 0.0).r + textureLod(rt_mask, c + vec2(h.x, -h.y), 0.0).r + textureLod(rt_mask, c + vec2(-h.x, h.y), 0.0).r + textureLod(rt_mask, c + h, 0.0).r); }\n"
             "float rt_sh(float s) { float m = rt_m(); return m > 1.5 ? s : m; }\nvec4 rt_sh(vec4 s) { float m = rt_m(); return m > 1.5 ? s : vec4(m); }\n", tex_base + 31);
    fsr_put(&s, out->glsl, (size_t)(m - out->glsl)); fsr_put(&s, decl, strlen(decl));
    for (const char *l = m; *l; ) {
        const char *e = strchr(l, '\n'); e = e ? e + 1 : l + strlen(l);
        const char *q = l;
        while (q < e) {
            const char *close = NULL, *wrap = "rt_sh(";
            if (!strncmp(q, "texture", 7) && (q == l || (!isalnum((unsigned char)q[-1]) && q[-1] != '_'))) {
                const char *b = q; int depth = 0;
                while (b < e && *b != '(') b++;
                for (; b < e; b++) { if (*b == '(') depth++; else if (*b == ')' && !--depth) { close = b + 1; break; } }
                if (close && lm2[0] && rt_has(q, (size_t)(close - q), lm2)) wrap = "rt_mk(";
                else if (close && !rt_has(q, (size_t)(close - q), lm)) close = NULL;
            }
            if (close) { fsr_put(&s, wrap, 6); fsr_put(&s, q, (size_t)(close - q)); fsr_put(&s, ")", 1); q = close; }
            else { fsr_put(&s, q, 1); q++; }
        }
        l = e;
    }
    free(out->glsl); out->glsl = s.p;
    out->smp[out->nsmp].unit = 31; out->smp[out->nsmp].shadow = 0; out->smp[out->nsmp].binding = (uint16_t)(tex_base + 31); snprintf(out->smp[out->nsmp].type, sizeof out->smp[0].type, "sampler2D");
    out->nsmp++;
}

static int rt_setup(void) {                        /* render thread, once */
    if (D.use_rp || !D.has_vids || !D.has_push) { rt_off("it needs dynamic rendering, VK_EXT_vertex_input_dynamic_state and VK_KHR_push_descriptor"); return 0; }
    if (!D.f12.shaderSampledImageArrayNonUniformIndexing || !D.f2.features.shaderSampledImageArrayDynamicIndexing) { rt_off("the device cannot pick a texture of an array per pixel (the materials' colours)"); return 0; }
    if (!g_rt_as.accelerationStructure || !g_rt_rq.rayQuery || !g_rt_xfb.transformFeedback || !D.f12.bufferDeviceAddress) { rt_off("the device has the extensions but not the features (acceleration structure, ray query, transform feedback, buffer device address)"); return 0; }
    if (!fmt_supported(VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT)) { rt_off("no RG16F storage images"); return 0; }
#define RTF(v, name) v = (void *)vkGetDeviceProcAddr(V.device, name); if (!v) { rt_off("the driver does not export " name); return 0; }
    RTF(rt_BindXfb, "vkCmdBindTransformFeedbackBuffersEXT") RTF(rt_BeginXfb, "vkCmdBeginTransformFeedbackEXT") RTF(rt_EndXfb, "vkCmdEndTransformFeedbackEXT")
    RTF(rt_CreateAs, "vkCreateAccelerationStructureKHR") RTF(rt_DestroyAs, "vkDestroyAccelerationStructureKHR") RTF(rt_AsSizes, "vkGetAccelerationStructureBuildSizesKHR")
    RTF(rt_BuildAs, "vkCmdBuildAccelerationStructuresKHR") RTF(rt_AsAddr, "vkGetAccelerationStructureDeviceAddressKHR") RTF(rt_BufAddr, "vkGetBufferDeviceAddress") RTF(rt_DispatchBase, "vkCmdDispatchBase") RTF(rt_FillBuf, "vkCmdFillBuffer")
#undef RTF
    {   /* capture: vertex constant buffers 1..17 and the inverse projection at 60 */
        VkDescriptorSetLayoutBinding lb[18];
        for (uint32_t n = 0; n < 18; n++) { VkDescriptorSetLayoutBinding b = {n < 17 ? n + 1 : 60u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL}; lb[n] = b; }
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = 18; li.pBindings = lb;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &H.cap_dl));
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1; pli.pSetLayouts = &H.cap_dl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &H.cap_pl));
    }
    {   static const VkDescriptorType ty[11] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                               VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
        VkDescriptorSetLayoutBinding lb[11];
        for (uint32_t i = 0; i < 11; i++) { VkDescriptorSetLayoutBinding b = {i, ty[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; lb[i] = b; }
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = 11; li.pBindings = lb;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &H.dl));
        VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
        VkDescriptorSetLayoutBinding mb = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, RT_MATS, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo mli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        mli.bindingCount = 1; mli.pBindings = &mb;
        VKC(vkCreateDescriptorSetLayout(V.device, &mli, NULL, &H.mdl));
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, RT_KEEP * RT_MATS};
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = RT_KEEP; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
        VKC(vkCreateDescriptorPool(V.device, &dpi, NULL, &H.mpool));
        VkDescriptorSetLayout ml[RT_KEEP], both[2] = {H.dl, H.mdl};
        for (int i = 0; i < RT_KEEP; i++) ml[i] = H.mdl;
        VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = H.mpool; dai.descriptorSetCount = RT_KEEP; dai.pSetLayouts = ml;
        VKC(vkAllocateDescriptorSets(V.device, &dai, H.mset));
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2; pli.pSetLayouts = both; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pc;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &H.pl));
    }
    {   /* k_rt_split: vb (0), pos_vis (1), pos_back (2), push constant (32 bytes) */
        VkDescriptorSetLayoutBinding lb[3];
        for (uint32_t i = 0; i < 3; i++) { VkDescriptorSetLayoutBinding b = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; lb[i] = b; }
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = 3; li.pBindings = lb;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &H.split_dl));
        VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1; pli.pSetLayouts = &H.split_dl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pc;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &H.split_pl));
    }
    for (int p = 0; p < RT_PIPES; p++) {
        static const char *const body[RT_PIPES] = {k_rt_trace, k_rt_blur, k_rt_shadow, k_gi_trace, k_gi_temporal, k_gi_blur, k_gi_comp, k_rf_trace, k_pt_direct, k_em, k_rt_split, k_fwd_comp, k_sun, k_pt_e};
        static const char *const what[RT_PIPES] = {"ray tracing, trace", "ray tracing, blur", "ray tracing, a light's shadow", "ray tracing, bounce light", "ray tracing, bounce light over time", "ray tracing, bounce light blur", "ray tracing, bounce light into the light image", "ray tracing, reflections", "path tracing, direct light", "ray tracing, the picture's lights", "ray tracing, triangle split", "ray tracing, into the scene colour", "ray tracing, the sun's shadow", "path tracing, our light for the materials"};
        VkShaderModule mod;
        if (p == 10) {
            mod = module_from_glsl(5, body[p], what[p], &g_spv_unused);
        } else {
            FsrStr src = {0};
            const char *mem = p == 2 ? "vec4 lp; mat4 lm;" : p >= 3 ? "vec4 k; mat4 pm;" : p == 0 ? "vec4 k; vec4 up;" : "vec4 k;", *fmt = p >= 3 ? "rgba16f" : "rg16f";
            const char *grd = "void main() {\n  ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n  if (p.x >= int(u.sz.x) || p.y >= int(u.sz.y)) return;\n  vec2 uv = (vec2(p) + 0.5) / u.sz.xy;\n";
            int no_dbg = rt_env("WT_RT_DEBUG", 0.0f) == 0.0f;
            for (const char *c = k_rt_head; *c; c++) {
                if (*c == '@') fsr_put(&src, mem, strlen(mem));
                else if (*c == '$') fsr_put(&src, fmt, strlen(fmt));
                else {
                    fsr_put(&src, c, 1);
                    if (no_dbg && *c == '\n' && c > k_rt_head && !strncmp(k_rt_head, "#version 460\n", (size_t)(c - k_rt_head + 1))) {
                        fsr_put(&src, "#define RT_NO_DEBUG 1\n", 22); no_dbg = 0;
                    }
                }
            }
            fsr_put(&src, grd, strlen(grd));
            fsr_put(&src, body[p], strlen(body[p]));
            mod = module_from_glsl(5, src.p, what[p], &g_spv_unused);
            free(src.p);
        }
        if (!mod) { rt_off("a pass did not compile (the line before names it)"); return 0; }
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = mod; ci.stage.pName = "main"; ci.layout = p == 10 ? H.split_pl : H.pl;
        if (p == 2) ci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
        VkResult r = vkCreateComputePipelines(V.device, g_pcache, 1, &ci, NULL, &H.pipe[p]);
        vkDestroyShaderModule(V.device, mod, NULL);
        if (r != VK_SUCCESS) { rt_off("vkCreateComputePipelines failed"); return 0; }
    }
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_NEAREST; si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VKC(vkCreateSampler(V.device, &si, NULL, &H.smp));
    si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR; si.maxLod = 16.0f;
    VKC(vkCreateSampler(V.device, &si, NULL, &H.lin));
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VKC(vkCreateSampler(V.device, &si, NULL, &H.rep));
    H.geo.vb = rt_buf(192ull << 20, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0);
    H.uvp = rt_buf((uint64_t)RT_UVP_VERTS * 8, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0);      /* [witchtime] 64 MB */
    H.inst = rt_buf(RT_KEEP * RT_INST * sizeof(VkAccelerationStructureInstanceKHR), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1);
    H.em_buf = rt_buf(16 + 144 * 48, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    H.ok = 1;
    printf("nvn_vk_rt: hardware ray tracing (%s, experimental) is set up\n", (rt_mode() & 16) ? "path tracing" : "hybrid");
    return 1;
}

/* capture pipeline of a vertex stage: the game's stage with view/world-space position and UV captured by transform feedback */
static VkPipeline rt_pipe(VStage *vs, int now, int uvonly) {
    RtPipe *rp = NULL, *tab = uvonly ? g_rtpu : g_rtp;
    for (unsigned i = vs->id & 4095, n = 0; n < 4096; i = (i + 1) & 4095, n++) {
        if (tab[i].state && tab[i].id == vs->id) return tab[i].p;
        if (!tab[i].state) { rp = &tab[i]; break; }
    }
    SSrc src;
    if (!rp || (!now && H.pipes_frame >= RT_PIPES_A_FRAME)) return NULL;
    H.pipes_frame++;
    rp->id = vs->id; rp->state = -1; H.bad++;
    if (vs->nsmp || vs->ssbos || vs->images || !ssrc_of(&src, R.prog[0], 0)) return NULL;      /* (a failed stage stays failed: state -1) */
    MxIn in; MxOut out;
    memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
    in.stage = 0; in.code = src.code; in.code_len = src.code_len; in.cdata = src.cdata; in.cdata_size = src.cdata ? src.cdata_size : 0;
    in.int_attrs = vs->key[0]; in.sint_attrs = vs->key[1]; in.int_tex = vs->key[2]; in.sint_tex = vs->key[3];
    in.target = 1; in.ssbo_base = 20; in.image_base = 32; in.wmask_binding = 38; in.loopdebug = vk_loopdebug();
    if (!mx_translate(&in, &out)) return NULL;
    int loc = 0;
    while (loc < 32 && (out.out_attr >> loc & 1)) loc++;
    char *m = strstr(out.glsl, "void main() {\n");
    VkShaderModule vm = NULL;
    if (m && loc < 31 && !out.nsmp && !out.ssbos && !out.images) {
        FsrStr s = {0};
        char tail[1100], uv_expr[32] = "0.0, 0.0", uv_full[96];
        int loc2 = loc + 1, uv_attr = GAME_RT_VS_UV_ATTR;
        while (loc2 < 32 && (out.out_attr >> loc2 & 1)) loc2++;
        if (uvonly) uv_attr = GAME_RT_MAT_UV_ATTR;
        if (uv_attr >= 0 && uv_attr < 32 && (out.out_attr >> uv_attr & 1)) snprintf(uv_expr, sizeof uv_expr, "out_attr%d.xy", uv_attr);
        fsr_put(&s, out.glsl, (size_t)(m - out.glsl)); fsr_put(&s, "void mx_body() {\n", 17); fsr_put(&s, m + 14, strlen(m + 14));
        /* [witchtime] rt_uv.w: 0 no texture coordinates, 1 the stage's own, 2 its mesh's in the materials' pool (rt_uvb, from rt_vst on),
         * 3 its own and alpha-tested (rt_cut) */
        if (uvonly && uv_expr[0] != 'o') { free(s.p); free(out.glsl); return NULL; }      /* no texture coordinates there: nothing to capture (state -1) */
        if (uvonly) { if (uv_expr[0] == 'o') snprintf(tail, sizeof tail, "layout(location = %d, xfb_buffer = 0, xfb_offset = 0, xfb_stride = 8) out vec2 rt_t;\nvoid main() {\n mx_body();\n rt_t = %s;\n}\n", loc, uv_expr); else tail[0] = 0; }
        else if (loc2 < 32) snprintf(tail, sizeof tail, "layout(std430, set = 0, binding = 60) readonly buffer RTU { mat4 rt_ip; float rt_cull; float rt_mat; float rt_uvb; float rt_vst; float rt_cut; };\n"
                 "layout(location = %d, xfb_buffer = 0, xfb_offset = 0, xfb_stride = 32) out vec4 rt_pos;\n"
                 "layout(location = %d, xfb_buffer = 0, xfb_offset = 16) out vec4 rt_uv;\n"
                 "void main() {\n mx_body();\n vec4 v = rt_ip * gl_Position;\n rt_pos = vec4(v.xyz / v.w, rt_cull);\n rt_uv = %s;\n"
                 " if (!(dot(rt_pos.xyz, rt_pos.xyz) < 1e12)) rt_pos.xyz = vec3(uintBitsToFloat(0x7fc00000u));\n}\n", loc, loc2,
                 uv_expr[0] == 'o' ? (snprintf(uv_full, sizeof uv_full, "vec4(%s, rt_mat, rt_cut > 0.5 ? 3.0 : 1.0)", uv_expr), uv_full)
                                   : "(rt_uvb >= 0.0 ? vec4(rt_uvb, rt_vst, rt_mat, 2.0) : vec4(0.0, 0.0, rt_mat, 0.0))");
        else tail[0] = 0;
        fsr_put(&s, tail, strlen(tail));
        vm = module_from_glsl(0, s.p, "ray tracing, a vertex stage", &g_spv_unused);
        free(s.p);
    }
    free(out.glsl);
    if (!vm) return NULL;
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    st.stage = VK_SHADER_STAGE_VERTEX_BIT; st.module = vm; st.pName = "main";
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.rasterizerDiscardEnable = VK_TRUE; rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f;
    VkDynamicState dyn[1] = {VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 1; ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ren = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &ren; gi.stageCount = 1; gi.pStages = &st; gi.pInputAssemblyState = &ia; gi.pRasterizationState = &rs; gi.pDynamicState = &ds; gi.layout = H.cap_pl;
    VkResult r = vkCreateGraphicsPipelines(V.device, g_pcache, 1, &gi, NULL, &rp->p);
    vkDestroyShaderModule(V.device, vm, NULL);
    if (r != VK_SUCCESS) { rp->p = NULL; return NULL; }
    rp->state = 1; H.bad--; H.pipes++;
    return rp->p;
}

/* [witchtime] 3: a forward material draw (rt_draw noted its colour texture) whose vertex stage gives texture coordinates for its
 * mesh: recorded for rt_uv_flush. Also from draws the GPU may cull (they are drawn again later, not now). */
static int rt_wants_mat(VStage *fs, int other_stages) {
    (void)fs;
    H.open = 0; H.cut_pending = NULL;
    return GAME_RT_FORWARD && GAME_RT_MAT_UV_ATTR >= 0 && rt_on() && (rt_mode() & 20) && H.mat_pending && !other_stages && H.frame == F.frame ? 3 : 0;
}
static int rt_wants(VStage *fs, int other_stages) {
    H.open = 0; H.cut_pending = NULL;
    if (!rt_on() || !rt_mode()) return 0;
    if (!R.depth.tex || R.depth.tex->dead || !((R.ds >> 1) & 1)) return rt_wants_mat(fs, other_stages);
    int kind = game_rt_draw_kind(fs, rt_mode());
    if (kind && other_stages) { H.left_out++; return 0; }
#if GAME_RT_CUTOUT
    if (kind == 1) H.cut_pending = game_rt_cutout_tex(fs);
#endif
    return kind ? kind : rt_wants_mat(fs, other_stages);
}
static uint64_t rt_fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    if (n >= 32) {
        uint64_t h0 = h, h1 = h ^ 0x9e3779b97f4a7c15ull, h2 = h ^ 0xbf58476d1ce4e5b9ull, h3 = h ^ 0x94d049bb133111ebull;
        while (n >= 32) {
            uint64_t v0, v1, v2, v3;
            memcpy(&v0, b, 8); memcpy(&v1, b + 8, 8); memcpy(&v2, b + 16, 8); memcpy(&v3, b + 24, 8);
            h0 = (h0 ^ v0) * 0x100000001b3ull; h1 = (h1 ^ v1) * 0x100000001b3ull;
            h2 = (h2 ^ v2) * 0x100000001b3ull; h3 = (h3 ^ v3) * 0x100000001b3ull;
            b += 32; n -= 32;
        }
        h = (h0 ^ (h1 * 0x9e3779b97f4a7c15ull) ^ (h2 * 0xbf58476d1ce4e5b9ull) ^ (h3 * 0x94d049bb133111ebull)) * 0x100000001b3ull;
    }
    while (n >= 8) { uint64_t v; memcpy(&v, b, 8); h ^= v; h *= 0x100000001b3ull; b += 8; n -= 8; }
    while (n--) { h ^= *b++; h *= 0x100000001b3ull; }
    return h;
}
static uint32_t rt_sig_bump(uint64_t sig) {
    RtSig *free_ = NULL;
    for (unsigned i = (unsigned)(sig ^ (sig >> 32)), n = 0; n < 16; i++, n++) {
        RtSig *s = &g_rtsig[i & 4095];
        if (s->sig == sig) {
            if (s->frame == F.frame - 1) { s->frame = F.frame; if (s->streak < 1000) s->streak++; }
            else if (s->frame != F.frame) { s->frame = F.frame; s->streak = 1; }
            return s->streak;
        }
        if (!free_ && (!s->sig || s->frame < F.frame - 16)) free_ = s;
    }
    if (free_) { free_->sig = sig; free_->frame = F.frame; free_->streak = 1; }
    return 1;
}
static int rt_watch_hash(uint64_t addr, uint64_t size, uint64_t *out_hash) {
    if (!addr || !size || size > (4ull << 20)) return 0;
    RtVbCache *e = NULL, *free_ = NULL;
    unsigned h0 = (unsigned)(((addr >> 4) ^ (size * 0x9e3779b1u)) * 2654435761u);
    for (unsigned n = 0; n < 16; n++) {
        RtVbCache *c = &g_rtvb[(h0 + n) & 4095];
        if (c->addr == addr && c->size == size) { e = c; break; }
        if (!free_ && (!c->addr || c->used < F.frame - 120)) free_ = c;
    }
    if (!e) {
        if (!free_) return 0;
        e = free_; memset(e, 0, sizeof *e); e->addr = addr; e->size = size;
    }
    e->used = F.frame;
    if (e->cool > F.frame) return 0;
    uint64_t st = nvn_front_mem_stamp(P(addr), size);
    if (e->valid && st && st == e->stamp) { *out_hash = e->hash; return 1; }
    uint64_t nh = rt_fnv(0xcbf29ce484222325ull, P(addr), size);
    if (e->valid && nh != e->hash) {
        e->hash = nh; e->stamp = st; e->cool = F.frame + 120;
        return 0;
    }
    e->hash = nh; e->stamp = st; e->valid = 1;
    *out_hash = nh;
    return 1;
}
static void rt_record(int kind, VStage *vs, const BufRef *bufs, uint32_t vnb, const VkVertexInputBindingDescription2EXT *vbd, uint32_t vna, const VkVertexInputAttributeDescription2EXT *vad,
                      const VkBuffer *vb, const VkDeviceSize *vo, VRes **vkept, int from_cb) {
    if (H.ok == 0 && !rt_setup()) return;
    RtList *ls = kind == 1 ? &H.main : kind == 3 ? &H.uvl : &H.cast;
    if (kind == 3) {
        if (H.uvl_frame != F.frame) { H.uvl_frame = F.frame; ls->n = 0; }
    } else if (kind == 1) {
        if (H.frame != F.frame) {
            H.frame = F.frame; ls->n = 0; ls->verts = 0; H.pipes_frame = 0; H.depth = R.depth.tex; H.gbuf = game_rt_gbuf_tex();
        }
        if (H.depth != R.depth.tex) return;
        if (H.cam_frame != F.frame && rt_cam_from_c3(&H.cam)) H.cam_frame = F.frame;      /* the pre-pass's first camera is the scene's (as fsr_mv_prepare) */
    } else {
        RtLight *l = rt_light_of(R.depth.tex, 1);
        if (!l) { H.left_out++; return; }
        H.cast_frame = F.frame;
    }
    if (from_cb || vnb > 17 || vna > 16 || g_dsh_topo != (int)VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) { H.left_out++; return; }
    VkPipeline p = rt_pipe(vs, kind == 2, kind == 3);
    if (!p) { H.left_out++; return; }
    if (ls->n == ls->cap) { ls->cap = ls->cap ? ls->cap * 2 : 256; ls->d = realloc(ls->d, (size_t)ls->cap * sizeof *ls->d); }
    RtDraw *rd = &ls->d[ls->n];
    MvDraw *e = &rd->d;
    e->gen = (uint32_t)R.ring_gen; e->p = p; e->nb = 0;
    const float *cm = H.cam.m;
    int cam_ok = kind == 1 && H.cam_frame == F.frame;
    int32_t mq[12];
    uint8_t is_st = cam_ok && game_rt_static_model(cm, mq) ? 1 : 0;
    uint64_t sig = 0xcbf29ce484222325ull;
    if (is_st) {
        uint64_t hdr[3] = {vs->id, ((uint64_t)g_dsh.cull << 32) | g_dsh.ff, ((uint64_t)vnb << 32) | vna};
        sig = rt_fnv(sig, hdr, sizeof hdr);
        sig = rt_fnv(sig, mq, sizeof mq);
        if (GAME_RT_SIG_C3 && R.ubo[0][0].addr && R.ubo[0][0].size > 128 && R.ubo[0][0].size <= 8192)
            sig = rt_fnv(sig, (const uint8_t *)P(R.ubo[0][0].addr) + 128, R.ubo[0][0].size - 128);
        if (vnb) sig = rt_fnv(sig, vbd, vnb * sizeof *vbd);
        if (vna) sig = rt_fnv(sig, vad, vna * sizeof *vad);
        for (uint32_t sm = R.vi_streams & 0xffffu; sm; sm &= sm - 1) {
            int si = __builtin_ctz(sm);
            if (!R.vbuf[si].addr || !R.vbuf[si].size) continue;
            uint64_t sh[2] = {(uint64_t)si, R.vbuf[si].size};
            sig = rt_fnv(sig, sh, sizeof sh);
            if (vkept[si]) {
                uint64_t kh[2] = {R.vbuf[si].addr, (uint64_t)(uintptr_t)vkept[si]->buf};
                sig = rt_fnv(sig, kh, sizeof kh);
            } else if (R.vbuf[si].size <= 4096) {
                sig = rt_fnv(sig, P(R.vbuf[si].addr), R.vbuf[si].size);
            } else {
                uint64_t vh;
                if (rt_watch_hash(R.vbuf[si].addr, R.vbuf[si].size, &vh)) sig = rt_fnv(sig, &vh, 8);
                else { is_st = 0; break; }
            }
        }
    }
    for (unsigned n = 1, ib = 0; n < 18; n++) {
        if (!(vs->cbufs >> n & 1)) continue;
        const BufRef *b = &bufs[ib++];
        if (!b->zero && b->buf != R.ring) { H.left_out++; return; }
        e->b[e->nb].binding = n; e->b[e->nb].buf = b->zero ? R.zero : b->buf; e->b[e->nb].off = b->zero ? 0 : b->off; e->b[e->nb].range = b->zero ? 65536 : b->size; e->nb++;
        if (is_st && n != 3) {
            uint64_t bn = ((uint64_t)n << 32) | (b->zero ? 0u : (uint32_t)b->size);
            sig = rt_fnv(sig, &bn, 8);
            if (!b->zero) {
                if (n == 2) sig = rt_fnv(sig, R.c2[0], sizeof R.c2[0]);
                else if (n >= 4) {
                    Range ru = R.ubo[0][n - 3];
                    if (!ru.addr || ru.size > 8192) is_st = 0;
                    else sig = rt_fnv(sig, P(ru.addr), ru.size);
                }
            }
        }
    }
    e->vnb = vnb; e->vna = vna;
    memcpy(e->vbd, vbd, vnb * sizeof *vbd); memcpy(e->vad, vad, vna * sizeof *vad); memcpy(e->vb, vb, vnb * sizeof *vb); memcpy(e->vo, vo, vnb * sizeof *vo);
    for (int i = 0; i < 16; i++) if (vkept[i] && vkept[i]->busy < R.serial + 256) vkept[i]->busy = R.serial + 256;
    e->cull = g_dsh.cull; e->ff = g_dsh.ff;
    e->pc[0] = (uint32_t)R.alpha_func; memcpy(&e->pc[1], &R.alpha_ref, 4); memcpy(&e->pc[2], &R.point_size, 4);
    if (is_st) sig = rt_fnv(sig, e->pc, 12);
    rd->sig = sig; rd->is_static = is_st; rd->cut = kind == 1 ? H.cut_pending : NULL; rd->uvoff = 0;
    if (rd->cut) H.cut_draws++;
    if (kind == 2) {                               /* caster: world from light's clip space, inverse of vertex UBO 0 */
        rd->l = rt_light_of(R.depth.tex, 0);
        const float *q = (const float *)P(R.ubo[0][GAME_RT_CASTER_VP_UBO].addr);
        double lvp[16], inv[16];
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) lvp[r * 4 + c] = GAME_RT_CASTER_VP_ROWS ? q[r * 4 + c] : q[c * 4 + r];
        fsr_inv4(lvp, inv);
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) rd->m[c * 4 + r] = (float)inv[r * 4 + c];
    }
    H.open = kind;
}
/* [witchtime] an indexed draw's mesh by its first index's byte address and its index count: the same in the pre-pass (direct
 * draws) and in the material pass (indirect records), and from frame to frame (unlike the rotating constant blocks); with the base
 * vertex, as meshes may share an index range */
static uint64_t rt_ib_key(uint64_t first_byte, uint32_t count, int32_t base) { uint64_t k = (first_byte * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)count << 40) ^ ((uint64_t)(uint32_t)base * 0xff51afd7ed558ccdull) ^ 0x5bd1e995ull; return k ? k : 1; }
static uint64_t rt_mesh_key(uint32_t count, uint32_t first, int32_t base) {
    for (uint32_t sm = R.vi_streams & 0xffffu; sm; sm &= sm - 1) {
        int i = __builtin_ctz(sm);
        if (R.vbuf[i].addr) return (R.vbuf[i].addr * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)count << 40) ^ ((uint64_t)first << 20) ^ (uint32_t)base;
    }
    return 0;
}
static RtMat *rt_mat_at(uint64_t key, int make) {
    RtMat *free_ = NULL;
    for (unsigned i = (unsigned)(key >> 44), n = 0; n < 16; i++, n++) {
        RtMat *m = &g_rtm[i & 8191];
        if (m->key == key) return m;
        if (!free_ && (!m->key || m->frame < F.frame - 600)) free_ = m;
    }
    return make ? free_ : NULL;
}
static int rt_mat_slot(uint64_t key) {
    RtMat *m = key ? rt_mat_at(key, 0) : NULL;
    if (!m || m->frame < F.frame - 60 || !m->t || m->t->dead) return 0;
    return rt_mat_add_tex(m->t);
}
static void rt_mats_set(void) {
    static VkDescriptorImageInfo ii[RT_MATS];
    H.mats_known = 0;
    int changed = !H.mset_cur;
    for (int i = 0; i < RT_MATS; i++) {
        Tex *t = i && i < H.nslot ? H.slot[i] : NULL;
        VTex *vt = t ? vt_get(t) : NULL;
        ii[i].sampler = H.rep; ii[i].imageView = H.grey.all; ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (vt && vt->samples == 1 && vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT && vt->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            EView e;
            eview_of(t, vt, NULL, &e);
            if (target_dim(e.target) == DIM_2D) { ii[i].imageView = vt_view(vt, &e, DIM_2D, 0); ii[i].imageLayout = vt->layout; H.mats_known++; }
        }
        if (ii[i].imageView != H.mset_v[i] || ii[i].imageLayout != H.mset_l[i]) changed = 1;
    }
    cmd_begin();
    if (!changed) return;
    H.mset_idx = (H.mset_idx + 1) % RT_KEEP;
    H.mset_cur = H.mset[H.mset_idx];
    for (int i = 0; i < RT_MATS; i++) { H.mset_v[i] = ii[i].imageView; H.mset_l[i] = ii[i].imageLayout; }
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = H.mset_cur; w.dstBinding = 0; w.descriptorCount = RT_MATS; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = ii;
    vkUpdateDescriptorSets(V.device, 1, &w, 0, NULL);
}
/* [witchtime] the materials' texture coordinates (RtUv, H.uvp) */
static RtUv *rt_uv_at(uint64_t key, int make) {
    RtUv *free_ = NULL;
    for (unsigned i = (unsigned)(key >> 40), n = 0; n < 16; i++, n++) {
        RtUv *u = &g_rtuv[i & 8191];
        if (u->key == key) return u;
        if (!free_ && (!u->key || (u->state == 1 && u->frame != F.frame))) free_ = u;      /* (a queued capture that never ran) */
    }
    return make ? free_ : NULL;
}
static void rt_uv_reset(void) {                    /* the pool is full: start over (the static meshes' captures point into it) */
    memset(g_rtuv, 0, sizeof g_rtuv);
    H.uvp_used = 0; H.uv_gen++; H.uv_resets++; H.uvl.n = 0; H.st.valid = 0;
}
static void rt_uv_queue(const RtDraw *tmpl, uint64_t key, int indexed, VkBuffer ib, VkDeviceSize iboff, VkIndexType it, uint32_t count, uint32_t inst, uint32_t first, int32_t base, uint32_t first_inst, VRes *ikept) {
    if (!inst) inst = 1;
    count -= count % 3;
    uint64_t nv = (uint64_t)count * inst;
    if (!count || !nv || nv > RT_UVP_VERTS / 8 || (indexed && ib != R.ring && !ikept) || H.uvl_frame != F.frame) return;
    RtUv *u = rt_uv_at(key, 1);
    if (!u || u->state == 2 || (u->state == 1 && u->frame == F.frame)) return;
    if (u->key == key && u->n == count && u->inst == inst && u->off + nv <= H.uvp_used) { u->state = 1; u->frame = F.frame; }      /* queued before and never flushed: its place again */
    else {
        if (H.uvp_used + nv > RT_UVP_VERTS) { rt_uv_reset(); if (!(u = rt_uv_at(key, 1))) return; }
        u->key = key; u->off = H.uvp_used; u->n = count; u->inst = inst; u->state = 1; u->frame = F.frame;
        H.uvp_used += (uint32_t)nv;
    }
    RtList *ls = &H.uvl;
    if (ls->n + 1 >= ls->cap) { ls->cap = ls->cap ? ls->cap * 2 : 256; ls->d = realloc(ls->d, (size_t)ls->cap * sizeof *ls->d); }
    RtDraw *rd = &ls->d[ls->n++];
    *rd = *tmpl;
    MvDraw *e = &rd->d;
    e->indexed = indexed; e->ib = ib; e->iboff = iboff; e->it = it; e->count = count; e->inst = inst; e->first = first; e->base = base; e->first_inst = first_inst;
    rd->vkey = key; rd->uvoff = u->off;
    if (ikept && ikept->busy < R.serial + 256) ikept->busy = R.serial + 256;
}
/* rt_forward, before the bounce light: the queued material draws once more through their vertex stage (texture coordinates only,
 * transform feedback into each mesh's place in H.uvp) */
static void rt_uv_flush(void) {
    RtList *ls = &H.uvl;
    if (H.uvl_frame != F.frame || !ls->n) { ls->n = 0; return; }
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x12a, 0, 0, 1);              /* WT_VK_PASSTIME: 0x12a the materials' texture coordinates */
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent.width = ri.renderArea.extent.height = 1; ri.layerCount = 1;
    vkCmdBeginRendering(R.cmd, &ri);
    rc_flush();
    VkPipeline bound = NULL;
    for (int i = 0; i < ls->n; i++) {
        const MvDraw *e = &ls->d[i].d;
        RtUv *u = rt_uv_at(ls->d[i].vkey, 0);
        if (!u || u->state != 1 || u->off != ls->d[i].uvoff) continue;
        if (e->gen != (uint32_t)R.ring_gen) { u->state = 0; u->key = 0; H.stale++; continue; }      /* (its place in the pool stays used until a reset) */
        VkWriteDescriptorSet wr[20]; VkDescriptorBufferInfo bi[20];
        int k;
        for (k = 0; k < e->nb; k++) {
            bi[k].buffer = e->b[k].buf; bi[k].offset = e->b[k].off; bi[k].range = e->b[k].range;
            wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, NULL, e->b[k].binding, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[k], NULL};
        }
        if (e->p != bound) { vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, e->p); bound = e->p; }
        vkCmdSetVertexInputEXT(R.cmd, e->vnb, e->vbd, e->vna, e->vad);
        if (e->vnb) vkCmdBindVertexBuffers(R.cmd, 0, e->vnb, e->vb, e->vo);
        if (k) vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, H.cap_pl, 0, (uint32_t)k, wr);
        vkCmdPushConstants(R.cmd, H.cap_pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 12, e->pc);
        VkDeviceSize o = (VkDeviceSize)u->off * 8, size = (VkDeviceSize)e->count * e->inst * 8;
        VkBuffer dst = H.uvp.buf;
        rt_BindXfb(R.cmd, 0, 1, &dst, &o, &size);
        rt_BeginXfb(R.cmd, 0, 0, NULL, NULL);
        if (e->indexed) { vkCmdBindIndexBuffer(R.cmd, e->ib, e->iboff, e->it); vkCmdDrawIndexed(R.cmd, e->count, e->inst, e->first, e->base, e->first_inst); }
        else vkCmdDraw(R.cmd, e->count, e->inst, e->first, e->first_inst);
        rt_EndXfb(R.cmd, 0, 0, NULL, NULL);
        u->state = 2; H.uv_draws++; H.uv_verts += (LONG64)e->count * e->inst;
    }
    vkCmdEndRendering(R.cmd);
    rc_flush();
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    R.pipe_bound = NULL; dsh_forget(); R.dyn_dirty = R.vi_dirty = R.dyn3_dirty = 1;
    ls->n = 0;
}

/* [witchtime] nvn_vk_draw.c OP_DRAW_INDIRECT, after draw_prepare: a material draw's colour texture for each record the CPU
 * has (the count may be the GPU's: a record the GPU skips only costs a slot). B3's opaque pass is all such draws. */
static void rt_note_indirect(const uint8_t *rec, unsigned n, unsigned stride, unsigned sz, int elements, uint64_t ib, unsigned t, VkBuffer ibuf, VkDeviceSize iboff, uint32_t lo, VRes *ikept) {
    Tex *tex = H.mat_pending;
    int open = H.open == 3;
    H.mat_pending = NULL; H.open = 0;
    if (!tex || !rec || !elements) return;
    VkIndexType it = t == 0 ? VK_INDEX_TYPE_UINT8_EXT : t == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    static RtDraw tmpl;                            /* rt_record's entry (the list's next one), copied: the queue writes over that place */
    if (open && H.uvl.n < H.uvl.cap) tmpl = H.uvl.d[H.uvl.n]; else open = 0;
    for (unsigned k = 0; k < n; k++) {
        uint32_t d[5]; memcpy(d, rec + (uint64_t)k * stride, sz);
        if (!d[0]) continue;
        uint64_t key = rt_ib_key(ib + ((uint64_t)d[2] << t), d[0], (int32_t)d[3]);
        RtMat *m = rt_mat_at(key, 1);
        if (m) { m->key = key; m->t = tex; m->frame = F.frame; }
        if (open && d[1] && d[2] >= lo) rt_uv_queue(&tmpl, key, 1, ibuf, iboff, it, d[0], d[1], d[2] - lo, (int32_t)d[3], d[4], ikept);      /* (the index buffer is bound from the records' lowest index) */
    }
}
static void rt_commit(int indexed, VkBuffer ib, VkDeviceSize iboff, VkIndexType it, uint32_t count, uint32_t inst, uint32_t first, int32_t base, uint32_t first_inst, VRes *ikept, uint64_t ib_addr) {
    uint64_t key = !(H.mat_pending || H.open == 1 || H.open == 3) ? 0 : indexed && ib_addr ? rt_ib_key(ib_addr + ((uint64_t)first << (it == VK_INDEX_TYPE_UINT8_EXT ? 0 : it == VK_INDEX_TYPE_UINT16 ? 1 : 2)), count, base) : rt_mesh_key(count, first, base);
    if (H.mat_pending) {
        RtMat *m = key ? rt_mat_at(key, 1) : NULL;
        if (m) { m->key = key; m->t = H.mat_pending; m->frame = F.frame; }
        H.mat_pending = NULL;
    }
    if (!H.open) return;
    if (H.open == 3) { H.open = 0; if (key && H.uvl.n < H.uvl.cap) { RtDraw t = H.uvl.d[H.uvl.n]; rt_uv_queue(&t, key, indexed, ib, iboff, it, count, inst, first, base, first_inst, ikept); } return; }
    RtList *ls = H.open == 1 ? &H.main : &H.cast;
    H.open = 0;
    if (!inst) inst = 1;
    count -= count % 3;
    uint64_t nv = (uint64_t)count * inst;
    if (!count || (indexed && ib != R.ring && !ikept)) { H.left_out++; return; }
    if (((uint64_t)ls->verts + nv) * (RT_VF * 4) > (ls == &H.main ? H.geo.vb.size : 256ull << 20)) { H.over++; return; }
    if (ikept && ikept->busy < R.serial + 256) ikept->busy = R.serial + 256;
    RtDraw *rd = &ls->d[ls->n];
    rd->vkey = key;
    if (ls == &H.main && rd->is_static) {
        if (indexed && !ikept) {
            uint64_t ib_bytes = (uint64_t)count << (it == VK_INDEX_TYPE_UINT8_EXT ? 0 : it == VK_INDEX_TYPE_UINT16 ? 1 : 2);
            if (!ib_addr) {
                rd->is_static = 0;
            } else {
                uint64_t di[4] = {ib_bytes, ((uint64_t)indexed << 32) | (uint32_t)it, ((uint64_t)count << 32) | inst, ((uint64_t)first << 32) | (uint32_t)base};
                rd->sig = rt_fnv(rd->sig, di, sizeof di);
                rd->sig = rt_fnv(rd->sig, &first_inst, 4);
                if (ib_bytes <= 4096) rd->sig = rt_fnv(rd->sig, P(ib_addr), ib_bytes);
                else {
                    uint64_t ih;
                    if (rt_watch_hash(ib_addr, ib_bytes, &ih)) rd->sig = rt_fnv(rd->sig, &ih, 8);
                    else rd->is_static = 0;
                }
            }
        } else {
            uint64_t di[5] = {(uint64_t)(uintptr_t)ib, iboff, ((uint64_t)indexed << 32) | (uint32_t)it, ((uint64_t)count << 32) | inst, ((uint64_t)first << 32) | (uint32_t)base};
            rd->sig = rt_fnv(rd->sig, di, sizeof di);
            rd->sig = rt_fnv(rd->sig, &first_inst, 4);
        }
        if (rd->is_static) {
            uint32_t sk = rt_sig_bump(rd->sig);
            if (sk < 24) rd->is_static = 0;
        }
    }
    MvDraw *e = &ls->d[ls->n++].d;
    e->indexed = indexed; e->ib = ib; e->iboff = iboff; e->it = it; e->count = count; e->inst = inst; e->first = first; e->base = base; e->first_inst = first_inst;
    ls->verts += (uint32_t)nv;
}

/* filter: 0 all draws, 1 static only, 2 dynamic only. Returns vertices written, or ~0u if a pre-pass draw went stale (ring wrap). */
static uint32_t rt_capture(RtList *ls, VkBuffer dst, uint32_t at, const float *ip, int filter, uint32_t *b_off, uint32_t *b_cnt) {
    uint32_t at0 = at;
    if (ls->n + 1 > H.cap_cap) {
        H.cap_cap = ls->n + 256;
        H.cap_off = realloc(H.cap_off, (size_t)H.cap_cap * sizeof *H.cap_off);
        H.cap_ord = realloc(H.cap_ord, (size_t)H.cap_cap * sizeof *H.cap_ord);
    }
    uint64_t *off = H.cap_off;
    int *ord = H.cap_ord;
    int bn[2] = {0, 0}, sel_n = 0;
    /* RTU of a draw: [0..15] to view or world, [16] its culling rule, [17] its colour texture's slot, [18] [witchtime] its mesh's
     * place in H.uvp (-1 none), [19] its first vertex in vb, [20] 1: alpha-tested (GAME_RT_CUTOUT: bucket 1, the two-sided one) */
    for (int i = 0; i < ls->n; i++) {
        if (filter == 1 && !ls->d[i].is_static) continue;
        if (filter == 2 && ls->d[i].is_static) continue;
        const MvDraw *e = &ls->d[i].d;
        int f = e->cull == VK_CULL_MODE_BACK_BIT ? 1 : e->cull == VK_CULL_MODE_FRONT_BIT ? -1 : 0;
        if (e->ff != VK_FRONT_FACE_COUNTER_CLOCKWISE) f = -f;
        if (ip) bn[f != 0 && !ls->d[i].cut ? 0 : 1]++;
        else { float u[24] = {0}; memcpy(u, ls->d[i].m, 64); u[18] = -1.0f; off[i] = ring_raw(u, sizeof u); }
        sel_n++;
    }
    if (ip) {
        if (!sel_n) { b_off[0] = b_off[1] = at0 / 3; b_cnt[0] = b_cnt[1] = 0; return 0; }
        int bp[2] = {0, bn[0]};
        int bstart[2] = {0, bn[0]};
        for (int i = 0; i < ls->n; i++) {
            if (filter == 1 && !ls->d[i].is_static) continue;
            if (filter == 2 && ls->d[i].is_static) continue;
            const MvDraw *e = &ls->d[i].d;
            int f = e->cull == VK_CULL_MODE_BACK_BIT ? 1 : e->cull == VK_CULL_MODE_FRONT_BIT ? -1 : 0;
            if (e->ff != VK_FRONT_FACE_COUNTER_CLOCKWISE) f = -f;
            int bk = f != 0 && !ls->d[i].cut ? 0 : 1;
            ord[bp[bk]++] = i;
        }
        for (int bk = 0; bk < 2; bk++) {           /* insertion sort by pipeline within bucket */
            for (int j = bstart[bk] + 1; j < bp[bk]; j++) {
                int idx = ord[j], k = j - 1;
                VkPipeline pk = ls->d[idx].d.p;
                while (k >= bstart[bk] && ls->d[ord[k]].d.p > pk) { ord[k + 1] = ord[k]; k--; }
                ord[k + 1] = idx;
            }
            uint32_t vcnt = 0;
            for (int j = bstart[bk]; j < bp[bk]; j++) vcnt += ls->d[ord[j]].d.count * ls->d[ord[j]].d.inst;
            b_off[bk] = (bk ? b_off[bk - 1] + b_cnt[bk - 1] : at0 / 3);
            b_cnt[bk] = vcnt / 3;
        }
        for (int oi = 0, st = (int)at0; oi < sel_n; oi++) {      /* [witchtime] in capture order: each draw's first vertex in vb */
            const RtDraw *d = &ls->d[ord[oi]];
            const MvDraw *e = &d->d;
            int f = e->cull == VK_CULL_MODE_BACK_BIT ? 1 : e->cull == VK_CULL_MODE_FRONT_BIT ? -1 : 0;
            if (e->ff != VK_FRONT_FACE_COUNTER_CLOCKWISE) f = -f;
            const RtUv *uv = !d->cut && d->vkey ? rt_uv_at(d->vkey, 0) : NULL;
            float u[24] = {0};
            memcpy(u, ip, 64); u[16] = (float)f;
            u[17] = (float)(d->cut ? rt_mat_add_tex(d->cut) : rt_mat_slot(d->vkey));
            u[18] = uv && uv->state == 2 && uv->n == e->count && uv->inst == e->inst ? (float)uv->off : -1.0f;
            u[19] = (float)st; u[20] = d->cut ? 1.0f : 0.0f;
            off[ord[oi]] = ring_raw(u, sizeof u);
            st += (int)(e->count * e->inst);
        }
        for (int i = 0; i < ls->n; i++) {          /* (after ring_raw: a wrap there makes the recorded draws stale too) */
            if (filter == 1 && !ls->d[i].is_static) continue;
            if (filter == 2 && ls->d[i].is_static) continue;
            if (ls->d[i].d.gen != (uint32_t)R.ring_gen) { H.stale++; cmd_begin(); return ~0u; }
        }
    } else {
        if (!sel_n) return 0;
        for (int i = 0; i < ls->n; i++) ord[i] = i;
    }
    cmd_begin();
    if (ip) fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent.width = ri.renderArea.extent.height = 1; ri.layerCount = 1;
    vkCmdBeginRendering(R.cmd, &ri);
    VkPipeline bound = NULL;
    int xfb_active = 0;
    RtLight *xfb_l = NULL;
    rc_flush();
    if (ip && sel_n) {
        VkDeviceSize o = (VkDeviceSize)at * (RT_VF * 4), size = H.geo.vb.size - o;
        rt_BindXfb(R.cmd, 0, 1, &dst, &o, &size);
        rt_BeginXfb(R.cmd, 0, 0, NULL, NULL);
        xfb_active = 1;
    }
    for (int oi = 0; oi < sel_n; oi++) {
        int i = ord[oi];
        const MvDraw *e = &ls->d[i].d;
        VkWriteDescriptorSet wr[20]; VkDescriptorBufferInfo bi[20];
        int k;
        RtLight *l = ip ? NULL : ls->d[i].l;
        if (e->gen != (uint32_t)R.ring_gen) { H.left_out++; continue; }
        if (l) {
            if (l->skip) continue;
            if (l != xfb_l) {
                if (xfb_active) { rt_EndXfb(R.cmd, 0, 0, NULL, NULL); xfb_active = 0; }
                dst = l->geo.vb.buf;
                VkDeviceSize o = (VkDeviceSize)l->verts * (RT_VF * 4), size = l->geo.vb.size - o;
                rt_BindXfb(R.cmd, 0, 1, &dst, &o, &size);
                rt_BeginXfb(R.cmd, 0, 0, NULL, NULL);
                xfb_active = 1; xfb_l = l;
            }
            l->verts += e->count * e->inst;
        }
        for (k = 0; k < e->nb; k++) {
            bi[k].buffer = e->b[k].buf; bi[k].offset = e->b[k].off; bi[k].range = e->b[k].range;
            wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, NULL, e->b[k].binding, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[k], NULL};
        }
        bi[k].buffer = R.ring; bi[k].offset = off[i]; bi[k].range = 96;
        wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, NULL, 60, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[k], NULL}; k++;
        if (e->p != bound) { vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, e->p); bound = e->p; }
        vkCmdSetVertexInputEXT(R.cmd, e->vnb, e->vbd, e->vna, e->vad);
        if (e->vnb) vkCmdBindVertexBuffers(R.cmd, 0, e->vnb, e->vb, e->vo);
        vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, H.cap_pl, 0, (uint32_t)k, wr);
        vkCmdPushConstants(R.cmd, H.cap_pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 12, e->pc);
        if (e->indexed) vkCmdBindIndexBuffer(R.cmd, e->ib, e->iboff, e->it);
        if (e->indexed) vkCmdDrawIndexed(R.cmd, e->count, e->inst, e->first, e->base, e->first_inst);
        else vkCmdDraw(R.cmd, e->count, e->inst, e->first, e->first_inst);
        at += e->count * e->inst;
    }
    if (xfb_active) { rc_flush(); rt_EndXfb(R.cmd, 0, 0, NULL, NULL); }
    vkCmdEndRendering(R.cmd);
    R.pipe_bound = NULL; dsh_forget(); R.dyn_dirty = R.vi_dirty = R.dyn3_dirty = 1;
    return at - at0;
}

static void rt_as_fill(VkAccelerationStructureBuildGeometryInfoKHR *b, VkAccelerationStructureGeometryKHR *g, int top) {
    int q = (int)rt_env("WT_RT_AS_QUAL", 0.0f);
    memset(b, 0, sizeof *b);
    b->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR; b->type = top ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    b->flags = (top || q == 0) ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : q == 2 ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR : 0;
    b->mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; b->geometryCount = 1; b->pGeometries = g;
}
static void rt_as_room(RtBuf *buf, VkAccelerationStructureKHR *as, uint64_t *addr, const VkAccelerationStructureBuildSizesInfoKHR *sz, int top) {
    cmd_wait_all(); cmd_begin();
    if (*as) rt_DestroyAs(V.device, *as, NULL);
    rt_buf_free(buf);
    *buf = rt_buf(sz->accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0);
    VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = buf->buf; ci.size = sz->accelerationStructureSize; ci.type = top ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    VKC(rt_CreateAs(V.device, &ci, NULL, as));
    VkAccelerationStructureDeviceAddressInfoKHR ai = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR}; ai.accelerationStructure = *as;
    *addr = rt_AsAddr(V.device, &ai);
}
static void rt_scratch_room(uint64_t need) {
    if (need <= H.scratch.size) return;
    cmd_wait_all(); cmd_begin();
    rt_buf_free(&H.scratch);
    H.scratch = rt_buf(need + need / 2, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0);
}
static void rt_build_barrier(void) {
    rc_flush();
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
}
static void rt_split_dispatch(RtBuf *pvis, RtBuf *pback, uint32_t base_tri, uint32_t tris, uint32_t cull_tris, const float *cam) {
    uint64_t need = (uint64_t)tris * 36;
    if (need > pvis->size) {
        uint64_t sz = need + need / 2;
        if (sz < (4ull << 20)) sz = 4ull << 20;
        cmd_wait_all(); cmd_begin();
        rt_buf_free(pvis); rt_buf_free(pback);
        *pvis = rt_buf(sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 0);
        *pback = rt_buf(sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 0);
    }
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    VkDescriptorBufferInfo bi[3] = {{H.geo.vb.buf, 0, VK_WHOLE_SIZE}, {pvis->buf, 0, VK_WHOLE_SIZE}, {pback->buf, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet wr[3];
    for (uint32_t k = 0; k < 3; k++) wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, NULL, k, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[k], NULL};
    struct { uint32_t base_tri, tris, cull_tris, pad; float cam[4]; } pc = {base_tri, tris, cull_tris, 0, {cam ? cam[0] : 0.0f, cam ? cam[1] : 0.0f, cam ? cam[2] : 0.0f, 0.0f}};
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pipe[10]);
    vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.split_pl, 0, 3, wr);
    vkCmdPushConstants(R.cmd, H.split_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(R.cmd, (tris + 63) / 64, 1, 1);
    dsh_forget();
}
static void rt_blas_queue(VkAccelerationStructureGeometryKHR *ge, VkAccelerationStructureBuildGeometryInfoKHR *b, VkAccelerationStructureBuildRangeInfoKHR *r, const VkAccelerationStructureBuildRangeInfoKHR **pr,
                          RtGeo **g, uint32_t *pn, uint64_t *pscratch, RtGeo *q, uint64_t vaddr, uint32_t stride, uint32_t t, int fast_trace, int dual_size, int cutout) {
    if (!t) { q->tris = 0; return; }
    uint32_t n = *pn;
    memset(&ge[n], 0, sizeof ge[n]);
    ge[n].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR; ge[n].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; ge[n].flags = cutout ? 0 : VK_GEOMETRY_OPAQUE_BIT_KHR;      /* [witchtime] cutout: RT_TRACE alpha-tests its candidates */
    ge[n].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR; ge[n].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    ge[n].geometry.triangles.vertexData.deviceAddress = vaddr; ge[n].geometry.triangles.vertexStride = stride; ge[n].geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    rt_as_fill(&b[n], &ge[n], 0);
    if (fast_trace > 0) b[n].flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    else if (fast_trace == 0) b[n].flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    if (t > q->room) {
        uint32_t room = t + t / 2;
        VkAccelerationStructureBuildSizesInfoKHR sz = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        ge[n].geometry.triangles.maxVertex = room * 3 - 1;
        rt_AsSizes(V.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b[n], &room, &sz);
        if (dual_size) {
            VkAccelerationStructureBuildGeometryInfoKHR b2 = b[n];
            VkAccelerationStructureBuildSizesInfoKHR sz2 = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            b2.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
            rt_AsSizes(V.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b2, &room, &sz2);
            if (sz2.accelerationStructureSize > sz.accelerationStructureSize) sz.accelerationStructureSize = sz2.accelerationStructureSize;
            if (sz2.buildScratchSize > sz.buildScratchSize) sz.buildScratchSize = sz2.buildScratchSize;
        }
        rt_as_room(&q->as_buf, &q->as, &q->as_addr, &sz, 0);
        q->room = room; q->scratch = (sz.buildScratchSize + 255) & ~255ull;
    }
    ge[n].geometry.triangles.maxVertex = t * 3 - 1;
    r[n] = (VkAccelerationStructureBuildRangeInfoKHR){t, 0, 0, 0}; pr[n] = &r[n];
    q->tris = t; g[n] = q; *pscratch += q->scratch; *pn = n + 1;
}
/* Build all dirty bottom levels in one call: dynamic pre-pass buckets, static cache, and dirty shadow casters. */
static void rt_blas_all(uint32_t dyn_tris, int st_action, const float *cam_pos) {
    static VkAccelerationStructureGeometryKHR ge[RT_INST];
    static VkAccelerationStructureBuildGeometryInfoKHR b[RT_INST];
    static VkAccelerationStructureBuildRangeInfoKHR r[RT_INST];
    static const VkAccelerationStructureBuildRangeInfoKHR *pr[RT_INST];
    RtGeo *g[RT_INST];
    uint32_t n = 0;
    uint64_t scratch = 0;
    if (dyn_tris) {
        rt_split_dispatch(&H.pos_vis, &H.pos_back, H.st.valid ? H.st.verts / 3 : 0, dyn_tris, H.b_cnt[0], NULL);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.bvis[0], H.pos_vis.addr, 12, H.b_cnt[0], -1, 0, 0);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.bvis[1], H.pos_vis.addr + (uint64_t)H.b_cnt[0] * 36, 12, H.b_cnt[1], -1, 0, GAME_RT_CUTOUT);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.bback, H.pos_back.addr, 12, H.b_cnt[0], -1, 0, 0);
    } else {
        H.bvis[0].tris = H.bvis[1].tris = H.bback.tris = 0;
    }
    if (!H.st.valid) {
        H.st.bvis[0].tris = H.st.bvis[1].tris = H.st.bback.tris = 0;
    } else if (st_action == 1) {
        uint32_t st_tris = H.st.verts / 3;
        rt_split_dispatch(&H.st.pos_vis, &H.st.pos_back, 0, st_tris, H.st.b_cnt[0], cam_pos);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[0], H.st.pos_vis.addr, 12, H.st.b_cnt[0], 0, 1, 0);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[1], H.st.pos_vis.addr + (uint64_t)H.st.b_cnt[0] * 36, 12, H.st.b_cnt[1], 0, 1, GAME_RT_CUTOUT);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bback, H.st.pos_back.addr, 12, H.st.b_cnt[0], 0, 1, 0);
        memcpy(H.st.split_cam, cam_pos, 12);
    } else if (st_action == 2) {
        if (H.st.b_cnt[0]) {
            rt_split_dispatch(&H.st.pos_vis, &H.st.pos_back, 0, H.st.b_cnt[0], H.st.b_cnt[0], cam_pos);
            rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[0], H.st.pos_vis.addr, 12, H.st.b_cnt[0], 0, 1, 0);
            rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bback, H.st.pos_back.addr, 12, H.st.b_cnt[0], 0, 1, 0);
        }
        memcpy(H.st.split_cam, cam_pos, 12);
    } else if (st_action == 3) {
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[0], H.st.pos_vis.addr, 12, H.st.b_cnt[0], 1, 1, 0);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[1], H.st.pos_vis.addr + (uint64_t)H.st.b_cnt[0] * 36, 12, H.st.b_cnt[1], 1, 1, GAME_RT_CUTOUT);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bback, H.st.pos_back.addr, 12, H.st.b_cnt[0], 1, 1, 0);
    }
    int cast_upg = 0;
    for (int i = 0; i < 64 && g_rtl[i].t; i++) {
        RtLight *l = &g_rtl[i];
        if (l->dirty) {
            uint32_t t = l->verts / 3;
            l->dirty = 0; l->steady = 0; l->fast_trace = 0;
            if (t) rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &l->geo, l->geo.vb.addr, RT_VF * 4, t, 0, 1, 0);
        } else if (!l->fast_trace && l->geo.as && l->geo.tris && l->alive >= F.frame - 1 && (rt_mode() & 18)) {
            if (++l->steady >= 3 && !cast_upg) {
                l->fast_trace = 1; cast_upg = 1;
                rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &l->geo, l->geo.vb.addr, RT_VF * 4, l->geo.tris, 1, 1, 0);
            }
        }
    }
    if (!n) return;
    rt_scratch_room(scratch + 256);
    uint64_t at = (H.scratch.addr + 255) & ~255ull;
    for (uint32_t i = 0; i < n; i++) { b[i].dstAccelerationStructure = g[i]->as; b[i].scratchData.deviceAddress = at; at += g[i]->scratch; }
    rt_build_barrier();
    rt_BuildAs(R.cmd, n, b, pr);
}
static void rt_tlas(void) {
    VkAccelerationStructureGeometryKHR gi = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    VkAccelerationStructureBuildGeometryInfoKHR b;
    uint64_t slot = (uint64_t)(F.frame % RT_KEEP) * RT_INST * sizeof(VkAccelerationStructureInstanceKHR);
    VkAccelerationStructureInstanceKHR *in = (VkAccelerationStructureInstanceKHR *)((uint8_t *)H.inst.map + slot);
    uint32_t n = 0;
    memset(in, 0, RT_INST * sizeof *in);
    static const uint32_t bk_flags[2] = {0, VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR};
    if (H.st.valid) {
        for (int s = 0; s < 3; s++) {
            int back = s == 2, bk = back ? 0 : s;
            const RtGeo *q = back ? &H.st.bback : &H.st.bvis[bk];
            if (!q->as || !q->tris) continue;
            memcpy(in[n].transform.matrix, H.cam.m, 48);      /* world to view */
            in[n].instanceCustomIndex = H.st.b_off[bk];
            in[n].mask = back ? 4u : 1u;
            in[n].flags = bk_flags[bk];
            in[n].accelerationStructureReference = q->as_addr;
            n++;
        }
    }
    for (int s = 0; s < 3; s++) {
        int back = s == 2, bk = back ? 0 : s;
        const RtGeo *q = back ? &H.bback : &H.bvis[bk];
        if (!q->as || !q->tris) continue;
        in[n].transform.matrix[0][0] = in[n].transform.matrix[1][1] = in[n].transform.matrix[2][2] = 1.0f;
        in[n].instanceCustomIndex = H.b_off[bk];
        in[n].mask = back ? 4u : 1u;
        in[n].flags = bk_flags[bk];
        in[n].accelerationStructureReference = q->as_addr;
        n++;
    }
    H.casters = 0; H.cast_tris = 0;
    for (int i = 0; i < 64 && g_rtl[i].t && n < RT_INST; i++) {
        RtLight *l = &g_rtl[i];
        if (!l->geo.as || !l->geo.tris || l->alive < F.frame - 1 || !(rt_mode() & 18)) continue;
        memcpy(in[n].transform.matrix, H.cam.m, 48);
        in[n].mask = 2; in[n].flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR; in[n].accelerationStructureReference = l->geo.as_addr; n++;
        H.casters++; H.cast_tris += l->geo.tris;
    }
    gi.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    gi.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR; gi.geometry.instances.data.deviceAddress = H.inst.addr + slot;
    rt_as_fill(&b, &gi, 1);
    if (!H.tlas) {
        uint32_t room = RT_INST;
        VkAccelerationStructureBuildSizesInfoKHR sz = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        rt_AsSizes(V.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b, &room, &sz);
        uint64_t unused;
        rt_as_room(&H.tlas_buf, &H.tlas, &unused, &sz, 1);
        H.tlas_scratch = sz.buildScratchSize;
    }
    rt_scratch_room(H.tlas_scratch + 256);
    VkAccelerationStructureBuildRangeInfoKHR r = {n, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR *pr = &r;
    b.dstAccelerationStructure = H.tlas; b.scratchData.deviceAddress = (H.scratch.addr + 255) & ~255ull;
    rt_build_barrier();
    rt_BuildAs(R.cmd, 1, &b, &pr);
    fsr_barrier(VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT);
}
static void rt_cast_flush(void) {
    if (!H.cast.n) return;
    for (int i = 0; i < 64 && g_rtl[i].t; i++) { g_rtl[i].pend = 0; g_rtl[i].skip = 0; }
    for (int i = 0; i < H.cast.n; i++) {
        RtLight *l = H.cast.d[i].l;
        if (l->drawn != H.cast_frame) { l->drawn = H.cast_frame; l->verts = 0; }
        l->pend += H.cast.d[i].d.count * H.cast.d[i].d.inst;
    }
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11d, 0, 0, 1);              /* WT_VK_PASSTIME: 0x11a AS, 0x11b AO, 0x11c shadows, 0x11d casters */
    for (int i = 0; i < 64 && g_rtl[i].t; i++) {
        RtLight *l = &g_rtl[i];
        uint64_t need = ((uint64_t)l->verts + l->pend) * (RT_VF * 4);
        if (!l->pend || need <= l->geo.vb.size) continue;
        if (l->verts) { l->skip = 1; H.over++; continue; }
        cmd_wait_all(); cmd_begin();
        rt_buf_free(&l->geo.vb);
        l->geo.vb = rt_buf(need + need / 2, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 0);
    }
    rt_capture(&H.cast, NULL, 0, NULL, 0, NULL, NULL);
    for (int i = 0; i < 64 && g_rtl[i].t; i++) if (g_rtl[i].pend && !g_rtl[i].skip) { g_rtl[i].dirty = 1; g_rtl[i].alive = H.cast_frame; }
    H.cast.n = 0; H.cast.verts = 0;
}

static VkImageView g_rt_ta, g_rt_pv; static VkSampler g_rt_s1;      /* g_rt_pv: [witchtime] binding 10 (k_fwd_comp), else a stand-in */
static void rt_dispatch(int p, VkImageView dep, VkImageLayout dl, VkImageView gao, VkImageLayout gl, VkImageView gb, VkImageLayout gbl, VkImageView out, int ow, int oh, const float *k, uint32_t kn, const uint32_t *rect) {
    VkWriteDescriptorSet w[11];
    VkDescriptorImageInfo pi = {H.lin, g_rt_pv ? g_rt_pv : H.white.vt ? H.white.all : out, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo ui = {H.uvp.buf ? H.uvp.buf : H.geo.vb.buf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo li = {H.lb_n ? R.ring : H.geo.vb.buf, H.lb_n ? H.lb_off : 0, H.lb_n ? 16 + (uint64_t)H.lb_n * RT_LF * 4 : 16};
    VkImageView ta = g_rt_ta ? g_rt_ta : H.img[RT_A].vt ? H.img[RT_A].all : out;
    VkDescriptorImageInfo ii[5] = {{H.smp, dep, dl}, {g_rt_s1 ? g_rt_s1 : H.smp, gao, gl}, {H.smp, ta, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, out, VK_IMAGE_LAYOUT_GENERAL}, {H.smp, gb, gbl}};
    VkDescriptorBufferInfo bi = {H.geo.vb.buf, 0, VK_WHOLE_SIZE}, ei = {H.em_buf.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSetAccelerationStructureKHR as = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as.accelerationStructureCount = 1; as.pAccelerationStructures = &H.tlas;
    memset(w, 0, sizeof w);
    for (uint32_t i = 0; i < 11; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstBinding = i; w[i].descriptorCount = 1;
        w[i].descriptorType = i < 3 || i == 6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : i == 4 ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (i < 4) w[i].pImageInfo = &ii[i]; else if (i == 4) w[i].pNext = &as; else if (i == 5) w[i].pBufferInfo = &bi; else if (i == 6) w[i].pImageInfo = &ii[4]; else if (i == 7) w[i].pBufferInfo = &li; else if (i == 8) w[i].pBufferInfo = &ei; else if (i == 9) w[i].pBufferInfo = &ui; else { w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[i].pImageInfo = &pi; }
    }
    if (p == 1) { ii[0] = ii[2]; ii[1] = ii[2]; }
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pipe[p]);
    vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pl, 0, 11, w);
    if (H.mset_cur) vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pl, 1, 1, &H.mset_cur, 0, NULL);
    vkCmdPushConstants(R.cmd, H.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, kn, k);
    if (rect) { rc_flush(); rt_DispatchBase(R.cmd, rect[0], rect[1], 0, rect[2], rect[3], 1); }
    else vkCmdDispatch(R.cmd, (uint32_t)(ow + 7) / 8, (uint32_t)(oh + 7) / 8, 1);
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    dsh_forget();      /* RADV shares one push-constant store across compute and graphics: force the next draw to re-push its constants */
}

static VkImageView rt_view(Tex *t, VTex *vt) {
    EView e;
    eview_of(t, vt, NULL, &e); e.lvl0 = 0; e.nlvl = 1; e.dsmode = 0; e.swz[0] = 2; e.swz[1] = 3; e.swz[2] = 4; e.swz[3] = 5;
    return vt_view(vt, &e, DIM_2D, 0);
}
static void rt_frame(void) {
    H.built = -1;
    if (H.cam_frame != F.frame || !H.main.n || !H.main.verts) return;      /* no camera this frame (rt_cam_from_c3) */
    const float *m = H.cam.m;                      /* [0..15] view, [16..31] jittered projection, [48..63] inverse view */
    double pm[16], inv[16]; float ip[16], w_ip[16];
    for (int i = 0; i < 16; i++) pm[i] = m[16 + i];
    fsr_inv4(pm, inv);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) {
        ip[c * 4 + r] = (float)inv[r * 4 + c];
        double v = 0;
        for (int k = 0; k < 4; k++) v += (double)m[48 + r * 4 + k] * inv[k * 4 + c];
        w_ip[c * 4 + r] = (float)v;
    }
    float cam_pos[3] = {m[51], m[55], m[59]};
    rt_cast_flush();
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11a, 0, 0, 1);
    if (!H.none.vt) {
        fsr_img(&H.none, VK_FORMAT_R16G16_SFLOAT, 1, 1, 1, 1);
        fsr_img(&H.grey, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 1);
        VkClearColorValue cv; cv.float32[0] = cv.float32[1] = 2.0f; cv.float32[2] = cv.float32[3] = 0.0f;
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(R.cmd, H.none.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        cv.float32[0] = cv.float32[1] = cv.float32[2] = 0.5f; cv.float32[3] = 1.0f;
        vkCmdClearColorImage(R.cmd, H.grey.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        fsr_img(&H.zero, VK_FORMAT_R16G16_SFLOAT, 1, 1, 1, 1);
        cv.float32[0] = cv.float32[1] = 0.0f;
        vkCmdClearColorImage(R.cmd, H.zero.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        fsr_img(&H.white, VK_FORMAT_R16G16_SFLOAT, 1, 1, 1, 1);
        cv.float32[0] = cv.float32[1] = 1.0f;
        vkCmdClearColorImage(R.cmd, H.white.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        fsr_img(&H.nodata, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 1);      /* [witchtime] a patched material reads a < 0: the game's own value */
        cv.float32[0] = cv.float32[1] = cv.float32[2] = 0.0f; cv.float32[3] = -1.0f;
        vkCmdClearColorImage(R.cmd, H.nodata.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
    }
    int use_st = rt_env("WT_RT_STATIC_CACHE", 1.0f) != 0.0f;
    uint64_t st_h1 = 0, st_h2 = 0; int st_n = 0; uint32_t st_v = 0;
    for (int i = 0; use_st && i < H.main.n; i++) {
        RtDraw *rd = &H.main.d[i];
        if (!rd->is_static) continue;
        RtMat *mm = rd->vkey ? rt_mat_at(rd->vkey, 0) : NULL;
        Tex *mt = (mm && mm->frame >= F.frame - 60 && mm->t && !mm->t->dead) ? mm->t : NULL;
        const RtUv *uv = rd->vkey ? rt_uv_at(rd->vkey, 0) : NULL;      /* [witchtime] its texture coordinates and alpha test: captured again when they change */
        uint64_t x = rd->sig ^ ((uint64_t)(uintptr_t)mt * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)(uintptr_t)rd->cut * 0xc2b2ae3d27d4eb4full) ^ (uv && uv->state == 2 ? ((uint64_t)uv->off + 1) << 20 : 0);
        x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33;
        st_h1 ^= x; st_h2 += x; st_n++; st_v += rd->d.count * rd->d.inst;
    }
    uint64_t st_hash = st_h1 ^ (st_h2 * 0x9e3779b97f4a7c15ull);
    int st_hit = use_st && H.st.valid && st_n > 0 && st_n == H.st.n && st_v == H.st.verts && st_hash == H.st.hash;
    for (int i = 1; st_hit && i < H.st.nslot; i++) if (!H.st.slot[i] || H.st.slot[i]->dead) st_hit = 0;
    int st_action = 0, st_nslot_next = 1;
    uint32_t st_verts_next = H.st.valid ? H.st.verts : 0;
    if (st_hit) {
        memcpy(H.slot, H.st.slot, (size_t)H.st.nslot * sizeof H.slot[0]);
        H.nslot = H.st.nslot;
        H.st.hits++;
        float dx = cam_pos[0] - H.st.split_cam[0], dy = cam_pos[1] - H.st.split_cam[1], dz = cam_pos[2] - H.st.split_cam[2];
        if (dx * dx + dy * dy + dz * dz > 0.15f * 0.15f) { H.st.steady = 0; H.st.fast_trace = 0; st_action = 2; }
        else { H.st.steady++; if (H.st.steady >= 3 && !H.st.fast_trace) { H.st.fast_trace = 1; H.st.upgrades++; st_action = 3; } }
    } else {
        H.nslot = 1;
        if (use_st && st_n > 0) {
            uint32_t sv = rt_capture(&H.main, H.geo.vb.buf, 0, w_ip, 1, H.st.b_off, H.st.b_cnt);
            if (sv == ~0u) { H.st.valid = 0; return; }
            st_verts_next = sv; st_nslot_next = H.nslot; st_action = 1;
        } else {
            H.st.valid = 0; H.st.verts = 0; H.st.b_cnt[0] = H.st.b_cnt[1] = 0; st_verts_next = 0;
        }
    }
    uint32_t dyn_verts = rt_capture(&H.main, H.geo.vb.buf, st_verts_next, ip, (st_hit || st_action == 1) ? 2 : 0, H.b_off, H.b_cnt);
    if (dyn_verts == ~0u) { if (st_action == 1) H.st.valid = 0; return; }
    if (st_action == 1) {
        H.st.verts = st_verts_next; H.st.n = st_n; H.st.hash = st_hash; H.st.nslot = st_nslot_next;
        memcpy(H.st.slot, H.slot, (size_t)st_nslot_next * sizeof H.slot[0]);
        H.st.valid = 1; H.st.steady = 0; H.st.fast_trace = 0; H.st.misses++;
    }
    uint32_t tot_verts = (H.st.valid ? H.st.verts : 0) + dyn_verts;
    if (!tot_verts && !H.bvis[0].as && !H.bvis[1].as && !H.st.bvis[0].as && !H.st.bvis[1].as) return;
    if (tot_verts) H.built_verts = tot_verts;
    pt_mark(1, 1, 0, 0x11f, 0, 0, 1);
    rt_blas_all(dyn_verts / 3, st_action, cam_pos);
    pt_mark(1, 1, 0, 0x120, 0, 0, 1);
    rt_tlas();
    rt_mats_set();                                 /* [witchtime] every pass alpha-tests through the colour textures (RT_TRACE) */
    H.built = F.frame;
}

static void rt_run(float radius) {                 /* [witchtime] radius <= 0: WT_RT_RADIUS (rt_pt_e asks for the sky's, longer) */
    H.ran = F.frame;
    if (H.built != F.frame) return;
    const float *m = H.cam.m;
    uint32_t verts = H.built_verts;
    VTex *vd = vt_get(H.depth), *va = vt_get(GAME_RT_FORWARD ? H.depth : H.ao), *vg = H.gbuf && !H.gbuf->dead ? vt_get(H.gbuf) : NULL;      /* [witchtime] forward: the scene's size, no occlusion image of the game's */
    if (!vd || !va || !vg || (!GAME_RT_FORWARD && !fmt_supported(va->fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT))) return;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11b, 0, 0, 1);
    if (va->w != H.w || va->h != H.h) {
        for (int i = 0; i < RT_N; i++) { if (H.img[i].vt) vt_garbage(H.img[i].vt); fsr_img(&H.img[i], VK_FORMAT_R16G16_SFLOAT, va->w, va->h, 1, 1); }
        H.w = va->w; H.h = va->h;
    }
    float k[20] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("WT_RT_DEBUG", 0.0f), (float)H.w, (float)H.h, rt_env("WT_RT_RAYS", GAME_RT_FORWARD ? 4.0f : 8.0f), 0.0f,      /* [witchtime] forward: at the scene's full size, 4 rays (3.2 ms with 8 at 1600x896 on an RX 9070 XT) */
                   radius > 0.0f ? radius : rt_env("WT_RT_RADIUS", 1.0f), rt_env("WT_RT_POWER", 1.0f),
                   radius > 0.0f ? rt_env("WT_RT_CHAR_SKY", 0.0f) : 0.0f, radius > 0.0f && H.st.valid ? (float)(H.st.verts / 3) : 0.0f,      /* [14..15] the sky pass: how much of our sky visibility characters take (0: the game's own sky light), the static triangles' count */
                   m[GAME_RT_Z_UP ? 2 : 1], m[GAME_RT_Z_UP ? 6 : 5], m[GAME_RT_Z_UP ? 10 : 9], radius > 0.0f ? rt_env("WT_RT_SKY_GROUND", 1.0f) : 0.0f};      /* [16..18] world up in view space; [19] the sky's below-horizon reach (0: the whole radius) */
    VkImageView dv = rt_view(H.depth, vd), av = GAME_RT_FORWARD ? H.white.all : rt_view(H.ao, va), gv = rt_view(H.gbuf, vg);      /* forward: where the surface is not in the structure, no occlusion */
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); if (!GAME_RT_FORWARD) vt_layout(va, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkImageLayout al = GAME_RT_FORWARD ? VK_IMAGE_LAYOUT_GENERAL : va->layout;
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    rt_dispatch(0, dv, vd->layout, av, al, gv, vg->layout, H.img[RT_A].lvl[0], H.w, H.h, k, 80, NULL);
    rt_dispatch(1, dv, vd->layout, av, al, gv, vg->layout, H.img[RT_B].lvl[0], H.w, H.h, k, 64, NULL);
    {   static LONG64 at = -2;
        if (at == -2) at = getenv("WT_RT_DUMP") ? atoll(getenv("WT_RT_DUMP")) : -1;
        if (at >= 0 && H.runs >= at) {
            VMem dm[RT_N]; VkBuffer db[RT_N];
            VkBufferImageCopy c; memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)H.w; c.imageExtent.height = (uint32_t)H.h; c.imageExtent.depth = 1;
            for (int i = 0; i < RT_N; i++) { db[i] = vbuf_new((uint64_t)H.w * H.h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm[i]); vkCmdCopyImageToBuffer(R.cmd, H.img[i].vt->img, VK_IMAGE_LAYOUT_GENERAL, db[i], 1, &c); }
            VMem vm; VkBuffer vbh = vbuf_new((uint64_t)verts * (RT_VF * 4) + 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &vm);
            VkBufferCopy bc = {0, 0, (uint64_t)verts * (RT_VF * 4)};
            if (verts) { vkCmdCopyBuffer(R.cmd, H.geo.vb.buf, vbh, 1, &bc); }
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            cmd_wait_all();
            {   char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_verts.bin", getenv("WT_SHOT_DIR") ? getenv("WT_SHOT_DIR") : ".");
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(vm.map, RT_VF * 4, verts, f); fclose(f); }
                vkDestroyBuffer(V.device, vbh, NULL); vmem_free(vm); }
            for (int i = 0; i < RT_N; i++) {
                char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_%s_%dx%d.bin", getenv("WT_SHOT_DIR") ? getenv("WT_SHOT_DIR") : ".", i ? "blur" : "trace", H.w, H.h);
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(dm[i].map, 4, (size_t)H.w * H.h, f); fclose(f); }
                vkDestroyBuffer(V.device, db[i], NULL); vmem_free(dm[i]);
            }
            printf("nvn_vk_rt: TEST: run %lld dumped (%dx%d, %u triangles), projection rows:", (long long)H.runs, H.w, H.h, verts / 3);
            for (int i = 16; i < 32; i++) printf(" %.5f", (double)m[i]);
            printf("\n");
            at = -1; cmd_begin();
        }
    }
    if (!GAME_RT_FORWARD) {                       /* forward: rt_forward reads H.img[RT_B] */
        vt_layout(va, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit b; memset(&b, 0, sizeof b);
        b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
        b.srcOffsets[1].x = b.dstOffsets[1].x = H.w; b.srcOffsets[1].y = b.dstOffsets[1].y = H.h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
        vkCmdBlitImage(R.cmd, H.img[RT_B].vt->img, VK_IMAGE_LAYOUT_GENERAL, va->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    }
    if (H.runs++ == 0) printf("nvn_vk_rt: first occlusion run: %d draws, %u triangles, occlusion image %dx%d, projection %.3f %.3f, depth terms %.5f %.5f\n", H.main.n, verts / 3, H.w, H.h, (double)m[16], (double)m[21], (double)m[26], (double)m[27]);
}

static void rt_light_note(VStage *fs) {
    if (H.nl_frame != F.frame) { H.nl_frame = F.frame; H.nl = 0; H.nl_skip = 0; }
    if (H.nl == RT_LIGHTS) { H.nl_skip++; return; }
    float *l = H.lamp[H.nl];
    memset(l, 0, RT_LF * 4);
    l[15] = -1.0f;
    if (!game_rt_parse_light(fs, l) || !(l[3] > 0.0f) || !(l[3] < 1e4f)) { H.nl_skip++; return; }
    H.nl++;
}

/* Hand-placed world-space lights (WT_RT_LIGHTS, else config/rt_lights.txt; format and parser in rt_lights.h), active when
 * WT_RT_BAKE=0, [witchtime] or always on a forward renderer (B3 has no baked light to take away: they add to the game's).
 * F7 opens the live in-game editor over pcmenu_debug_list and saves back on close. */
#include "rt_lights.h"
static RtRoom g_rt_room[RT_ROOMS]; static int g_rt_nroom = -1, g_rt_own;
enum { RTE_F7, RTE_FWD, RTE_BACK, RTE_LEFT, RTE_RIGHT, RTE_UP, RTE_DOWN, RTE_BRIGHT, RTE_DIM, RTE_FAR, RTE_NEAR, RTE_NEW, RTE_DEL, RTE_NEXT, RTE_SPOT, RTE_COLOUR, RTE_WIDE, RTE_NARROW, RTE_SNAP };
extern volatile LONG pcmenu_rt_edit;
void pcmenu_debug_list(const char *title, const char *const *rows, int n, int sel, const char *foot);
static struct { int on, room, sel, col, dirty; LONG prev; ULONGLONG t, blink; char note[72]; } E = {0, -1};
static char g_rt_path[512], *g_rt_tail;
static struct { WIN32_FILE_ATTRIBUTE_DATA seen, last; int primed; } g_rt_watch;      /* [witchtime] rt_lights_watch */
static void rt_snap_ask(const char *dir);
static void rt_rooms_load(void) {
    const char *path = getenv("WT_RT_LIGHTS");
    if (path && path[0]) snprintf(g_rt_path, sizeof g_rt_path, "%s", path);
    else gfx_config_file(g_rt_path, "rt_lights.txt");      /* [witchtime] next to graphics.ini: the working folder is the run folder, never config\ */
    FILE *f = fopen(g_rt_path, "r");
    g_rt_nroom = 0;
    if (!f) { if (path && path[0]) printf("nvn_vk_rt: WT_RT_LIGHTS: %s cannot be read\n", path); return; }
    int nl = rt_rooms_parse(f, g_rt_room, &g_rt_nroom, &g_rt_tail);
    fclose(f);
    printf("nvn_vk_rt: %d lights placed by hand in %d rooms (%s); they count %s\n", nl, g_rt_nroom, g_rt_path, GAME_RT_FORWARD ? "in path tracing" : rt_bake() == 0.0f ? "now (WT_RT_BAKE=0)" : "only with WT_RT_BAKE=0");
}
static void rt_rooms_reload(void) {                /* WT_RT_CMD reload, and the file changed on disk (rt_lights_watch) */
    for (int k = 0; k < g_rt_nroom; k++) free(g_rt_room[k].pre);
    free(g_rt_tail); g_rt_tail = NULL; g_rt_nroom = -1; E.room = -1;
    rt_rooms_load();
}
static int rt_rooms_save(void) {
    static int bak;
    char b[sizeof g_rt_path + 8];
    if (!bak) { FILE *o = fopen(g_rt_path, "r"); snprintf(b, sizeof b, "%s.bak", g_rt_path); if (o) { fclose(o); if (!MoveFileExA(g_rt_path, b, MOVEFILE_REPLACE_EXISTING)) return 0; } bak = 1; }      /* [witchtime] MoveFileExA: a config\ path on Linux too (plat_path) */
    FILE *f = fopen(g_rt_path, "w");
    if (!f) return 0;
    rt_rooms_write(f, g_rt_room, g_rt_nroom, g_rt_tail);
    if (fclose(f)) return 0;
    if (GetFileAttributesExA(g_rt_path, GetFileExInfoStandard, &g_rt_watch.seen)) g_rt_watch.last = g_rt_watch.seen;      /* [witchtime] our own save is no change to reload */
    return 1;
}
/* [witchtime] The light page (or any editor) saved the file: reload it once its write time and size held for one poll (every
 * 30 frames), never over the F7 editor's unsaved changes. A missing file counts as an empty one. */
static void rt_lights_watch(void) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (F.frame % 30 || g_rt_nroom < 0) return;
    if (!GetFileAttributesExA(g_rt_path, GetFileExInfoStandard, &a)) memset(&a, 0, sizeof a);
    if (!g_rt_watch.primed) { g_rt_watch.seen = g_rt_watch.last = a; g_rt_watch.primed = 1; return; }
#define RT_SAME(x, y) (!memcmp(&(x).ftLastWriteTime, &(y).ftLastWriteTime, sizeof (x).ftLastWriteTime) && (x).nFileSizeLow == (y).nFileSizeLow && (x).nFileSizeHigh == (y).nFileSizeHigh)
    int settled = RT_SAME(a, g_rt_watch.last), seen = RT_SAME(a, g_rt_watch.seen);
#undef RT_SAME
    g_rt_watch.last = a;
    if (!settled || seen) return;
    g_rt_watch.seen = a;
    if (E.dirty) { printf("nvn_vk_rt: %s changed on disk; the light editor (F7) has unsaved changes, kept them\n", g_rt_path); return; }
    rt_rooms_reload();
    printf("nvn_vk_rt: %s changed on disk: reloaded\n", g_rt_path);
}
static void rt_lamp_log(void) {
    const float *m = H.cam.m;
    printf("nvn_vk_rt: frame %lld: the camera is at %.2f %.2f %.2f (world), looking along %.2f %.2f %.2f; %d lamps of the game's\n", (long long)F.frame, m[51], m[55], m[59], -m[50], -m[54], -m[58], H.nl_frame == F.frame ? g_rt_own : 0);
    for (int i = 0; H.nl_frame == F.frame && i < g_rt_own; i++) {
        const float *l = H.lamp[i];
        printf("nvn_vk_rt: lamp %d at %.2f %.2f %.2f (world), reach %.1f, colour %.2f %.2f %.2f, %s%s\n", i, m[48] * l[0] + m[49] * l[1] + m[50] * l[2] + m[51], m[52] * l[0] + m[53] * l[1] + m[54] * l[2] + m[55],
               m[56] * l[0] + m[57] * l[1] + m[58] * l[2] + m[59], l[3], l[8], l[9], l[10], l[13] > 1.5f ? "ramp" : l[13] > 0.5f ? "spot" : "point", l[15] >= 0.0f ? ", shadows" : "");
    }
}
static void rt_rooms_add(const float *m) {
    if (g_rt_nroom < 0) rt_rooms_load();
    if (H.nl_frame != F.frame) { H.nl_frame = F.frame; H.nl = 0; H.nl_skip = 0; }
    int own = H.nl;
    g_rt_own = own;
    if (getenv("WT_RT_LAMPLOG") && H.gi_runs % 600 == 0) rt_lamp_log();
    if (!GAME_RT_FORWARD && rt_bake() != 0.0f) return;      /* [witchtime] forward: no baked light to remove, the lights add to the game's */
    uint32_t area[2]; int have = game_rt_area(area); float cp[3] = {m[51], m[55], m[59]};
    for (int k = 0; k < g_rt_nroom; k++) {
        RtRoom *r = &g_rt_room[k];
        if (!rt_room_where(r, have, area, cp)) continue;      /* [witchtime] area= and box= first, then the anchors */
        for (int i = 0; i < own * r->na && !r->any && r->seen != F.frame; i++) {
            const float *l = H.lamp[i % own], *an = r->anchor[i / own];
            float dx = m[48] * l[0] + m[49] * l[1] + m[50] * l[2] + m[51] - an[0], dy = m[52] * l[0] + m[53] * l[1] + m[54] * l[2] + m[55] - an[1], dz = m[56] * l[0] + m[57] * l[1] + m[58] * l[2] + m[59] - an[2];
            if (dx * dx + dy * dy + dz * dz < 0.25f) r->seen = F.frame;
        }
        if (!r->any && r->seen < F.frame - 30) continue;
        r->lit = F.frame;
        for (int i = 0; i < r->n && H.nl < RT_LIGHTS; i++) {
            const float *a = r->l[i]; float *l = H.lamp[H.nl++];
            memset(l, 0, RT_LF * 4);
            for (int j = 0; j < 3; j++) l[j] = m[j * 4] * a[0] + m[j * 4 + 1] * a[1] + m[j * 4 + 2] * a[2] + m[j * 4 + 3];
            l[3] = a[6]; memcpy(&l[8], &a[3], 12); l[15] = 0.1f; l[7] = a[14];      /* [witchtime] [7]: start= */
            if (E.on && k == E.room && i == E.sel && GetTickCount64() < E.blink && GetTickCount64() / 125 % 2) for (int j = 8; j < 11; j++) l[j] *= 0.1f;
            if (a[12] > 3.5f) {                    /* [witchtime] an ambient box (lamp_eval): its centre, half diagonal, world up and size in view space, the rows of view -> box-local */
                float c[3], s2 = 0.0f;
                for (int j = 0; j < 3; j++) { c[j] = 0.5f * (a[j] + a[8 + j]); l[16 + j] = a[8 + j] - a[j]; s2 += l[16 + j] * l[16 + j]; }
                for (int j = 0; j < 3; j++) {
                    l[j] = m[j * 4] * c[0] + m[j * 4 + 1] * c[1] + m[j * 4 + 2] * c[2] + m[j * 4 + 3]; l[4 + j] = m[j * 4 + (GAME_RT_Z_UP ? 2 : 1)];
                    for (int q = 0; q < 3; q++) l[24 + j * 4 + q] = m[48 + j * 4 + q];
                    l[27 + j * 4] = m[51 + j * 4] - a[j];
                }
                l[3] = 0.5f * sqrtf(s2) + 1e-3f; l[13] = 4.0f; l[15] = -1.0f; l[19] = a[15];
            } else if (a[12] > 2.5f) { l[13] = 3.0f; l[15] = -1.0f; l[19] = a[15]; }      /* [witchtime] a probe: no shadow ray, N.L wrapped by [19] */
            /* shortcut: soft= ([13]) is read and kept but not yet traced (the shadow jitter is one radius for all lamps, u.k.x); a per-lamp radius when the path tracer's direct light takes it */
            if (a[7] > 0.5f) {
                float d[3] = {a[0] - a[8], a[1] - a[9], a[2] - a[10]}, n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (n > 1e-6f) for (int j = 0; j < 3; j++) l[4 + j] = (m[j * 4] * d[0] + m[j * 4 + 1] * d[1] + m[j * 4 + 2] * d[2]) / n;
                l[11] = a[11]; l[12] = 0.5f * (1.0f + a[11]); l[14] = l[12] - 1.0f; l[13] = 1.0f;
            }
        }
    }
}

static void rt_edit(void) {
    static const float pal[5][3] = {{1.0f, 0.85f, 0.65f}, {1.0f, 1.0f, 1.0f}, {0.65f, 0.8f, 1.0f}, {0.7f, 1.0f, 0.7f}, {1.0f, 0.6f, 0.3f}};
    LONG held = pcmenu_rt_edit, hit = held & ~E.prev;
    ULONGLONG now = GetTickCount64();
    float dt = E.t && now - E.t < 100 ? (float)(now - E.t) / 1000.0f : 0.0f;
#define HELD(k) (float)((held >> (k)) & 1)
    E.prev = held; E.t = now;
    if (hit & 1 << RTE_F7) {
        E.note[0] = 0;
        if (!E.on) E.on = 1;
        else if (E.dirty && !rt_rooms_save()) snprintf(E.note, sizeof E.note, "cannot write %.50s", g_rt_path);
        else { if (E.dirty) printf("nvn_vk_rt: light editor: saved %s\n", g_rt_path); E.on = E.dirty = 0; pcmenu_debug_list("", NULL, -1, 0, NULL); }
    }
    if (hit & 1 << RTE_SNAP) rt_snap_ask(NULL);      /* [witchtime] F8: a snapshot for the light page, editor open or not */
    if (!E.on) return;
    if (g_rt_nroom < 0) rt_rooms_load();
    const float *m = H.cam.m;
    uint32_t area[2]; int have = game_rt_area(area);
    int up_ax = GAME_RT_Z_UP ? 2 : 1;
    float cp[3] = {m[51], m[55], m[59]}, fw[3] = {-m[50], -m[54], -m[58]};
    float fh[3] = {fw[0], GAME_RT_Z_UP ? fw[1] : 0.0f, GAME_RT_Z_UP ? 0.0f : fw[2]};
    float rh[3] = {m[48], GAME_RT_Z_UP ? m[52] : 0.0f, GAME_RT_Z_UP ? 0.0f : m[56]}, bd = 3e38f;
    float nh = sqrtf(fh[0] * fh[0] + fh[1] * fh[1] + fh[2] * fh[2]), nr = sqrtf(rh[0] * rh[0] + rh[1] * rh[1] + rh[2] * rh[2]);
    if (nh > 1e-3f) { fh[0] /= nh; fh[1] /= nh; fh[2] /= nh; }
    if (nr > 1e-3f) { rh[0] /= nr; rh[1] /= nr; rh[2] /= nr; }
    int best = -1;
    for (int k = 0; k < g_rt_nroom; k++) {
        const RtRoom *r = &g_rt_room[k];
        float d = r->area_kind ? -1.0f : r->any || !r->na ? 1e30f : (r->anchor[0][0] - cp[0]) * (r->anchor[0][0] - cp[0]) + (r->anchor[0][1] - cp[1]) * (r->anchor[0][1] - cp[1]) + (r->anchor[0][2] - cp[2]) * (r->anchor[0][2] - cp[2]);
        if (rt_room_where(r, have, area, cp) && (r->any || r->seen >= F.frame - 30) && d < bd) { bd = d; best = k; }      /* [witchtime] this area's room first, the nearest anchor second */
    }
    if (best != E.room) { E.room = best; E.sel = 0; E.blink = now + 1000; }
    RtRoom *r = best >= 0 ? &g_rt_room[best] : NULL;
    if ((hit & 1 << RTE_NEW) && have && (!r || !r->area_kind)) {      /* [witchtime] B3 has no lamps to tie a room to: a room for this area */
        if (g_rt_nroom == RT_ROOMS) { snprintf(E.note, sizeof E.note, "256 rooms is the most the file holds"); r = NULL; }
        else {
            r = &g_rt_room[g_rt_nroom]; memset(r, 0, sizeof *r); snprintf(r->name, sizeof r->name, "area_%x", (unsigned)area[1]); snprintf(r->tail, sizeof r->tail, " area=0x%x", (unsigned)area[1]);
            r->any = 1; r->area_kind = 2; r->area = area[1]; r->seen = r->lit = -1000; E.room = g_rt_nroom++; E.sel = 0;
        }
    } else if ((hit & 1 << RTE_NEW) && !r) {
        float an[3], ad = 3e38f, w[3];
        for (int i = 0; H.nl_frame == F.frame && i < g_rt_own; i++) {
            const float *l = H.lamp[i];
            if (l[13] > 0.5f) continue;
            for (int j = 0; j < 3; j++) w[j] = m[48 + j * 4] * l[0] + m[49 + j * 4] * l[1] + m[50 + j * 4] * l[2] + m[51 + j * 4];
            float d = (w[0] - cp[0]) * (w[0] - cp[0]) + (w[1] - cp[1]) * (w[1] - cp[1]) + (w[2] - cp[2]) * (w[2] - cp[2]);
            if (d < ad) { ad = d; memcpy(an, w, 12); }
        }
        if (ad < 3e38f && g_rt_nroom < RT_ROOMS) {
            r = &g_rt_room[g_rt_nroom]; memset(r, 0, sizeof *r); snprintf(r->name, sizeof r->name, "room%d", g_rt_nroom + 1);
            memcpy(r->anchor[0], an, 12); r->na = 1; r->seen = F.frame; E.room = g_rt_nroom++; E.sel = 0;
        } else snprintf(E.note, sizeof E.note, g_rt_nroom == RT_ROOMS ? "256 rooms is the most the file holds" : "no lamp of the game's here to tie a room to");
    }
    if (r && (hit & 1 << RTE_NEW)) {
        if (r->n == 16) snprintf(E.note, sizeof E.note, "16 lights is the most a room holds");
        else {
            float *l = r->l[r->n]; memset(l, 0, sizeof r->l[0]); r->ltail[r->n][0] = 0;
            for (int j = 0; j < 3; j++) { l[j] = cp[j] + 3.0f * fw[j]; l[3 + j] = 2.0f * pal[E.col][j]; }
            l[6] = 10.0f; E.sel = r->n++; E.blink = now + 1000; E.dirty = 1;
        }
    }
    if (r && E.sel < r->n && (hit & 1 << RTE_DEL)) {
        memmove(r->l[E.sel], r->l[E.sel + 1], (size_t)(r->n - E.sel - 1) * sizeof r->l[0]);
        memmove(r->ltail[E.sel], r->ltail[E.sel + 1], (size_t)(r->n - E.sel - 1) * sizeof r->ltail[0]);
        if (E.sel >= --r->n && E.sel) E.sel--;
        E.blink = now + 1000; E.dirty = 1;
    }
    if (r && r->n && (hit & 1 << RTE_NEXT)) { E.sel = (E.sel + 1) % r->n; E.blink = now + 1000; }
    float *l = r && E.sel < r->n ? r->l[E.sel] : NULL;
    if (l) {
        float g = exp2f(dt * (HELD(RTE_BRIGHT) - HELD(RTE_DIM))), a = acosf(l[11]) + 0.5f * dt * (HELD(RTE_WIDE) - HELD(RTE_NARROW));
        for (int j = 0; j < 3; j++) {
            float mv = 1.5f * dt * ((HELD(RTE_FWD) - HELD(RTE_BACK)) * fh[j] + (HELD(RTE_RIGHT) - HELD(RTE_LEFT)) * rh[j] + (j == up_ax) * (HELD(RTE_UP) - HELD(RTE_DOWN)));
            l[j] += mv; l[8 + j] += mv; l[3 + j] *= g;
        }
        l[6] = fminf(fmaxf(l[6] * exp2f(0.7f * dt * (HELD(RTE_FAR) - HELD(RTE_NEAR))), 0.5f), 100.0f);
        if (l[7] > 0.5f) l[11] = cosf(fminf(fmaxf(a, 0.09f), 1.55f));
        if ((hit & 1 << RTE_SPOT) && l[12] < 2.5f) {      /* [witchtime] probes and ambient boxes stay what they are */
            l[7] = l[7] > 0.5f ? 0.0f : 1.0f;
            for (int j = 0; j < 3; j++) l[8 + j] = l[j] + 5.0f * fw[j];
            if (l[11] <= 0.0f) l[11] = 0.5f;
        }
        if (hit & 1 << RTE_COLOUR) { float b = fmaxf(l[3], fmaxf(l[4], l[5])); E.col = (E.col + 1) % 5; for (int j = 0; j < 3; j++) l[3 + j] = b * pal[E.col][j]; }
        if (held & ~(1L << RTE_F7 | 1L << RTE_NEXT | 1L << RTE_SNAP)) E.dirty = 1;
    }
#undef HELD
    {   static char row[18][72]; const char *rp[18]; char title[96]; int n = 0;
        for (int i = 0; r && i < r->n; i++, n++) {
            const float *a = r->l[i];
            int c = snprintf(row[n], sizeof row[n], "%d %s  %.1f %.1f %.1f   colour %.2f %.2f %.2f   reach %.0f", i + 1, a[12] > 3.5f ? "box  " : a[12] > 2.5f ? "probe" : a[7] > 0.5f ? "spot " : "point", a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
            if (a[7] > 0.5f && c > 0 && c < (int)sizeof row[n]) snprintf(row[n] + c, sizeof row[n] - c, "   cone %.0f", acosf(a[11]) * 180.0f / 3.14159265f);
        }
        if (!r || !r->n) snprintf(row[n++], sizeof row[0], "%s", r ? "Numpad 0 adds a light 3 m ahead of the camera" : have ? "Numpad 0 makes a room for this area" : "Numpad 0 makes a room here, tied to the game's nearest lamp");
        if (E.note[0]) snprintf(row[n++], sizeof row[0], "%s", E.note);
        for (int i = 0; i < n; i++) rp[i] = row[i];
        if (!GAME_RT_FORWARD && rt_bake() != 0.0f) snprintf(title, sizeof title, "Light editor: the lights show only with WT_RT_BAKE=0");
        else if (r) snprintf(title, sizeof title, "Light editor: %s%s", r->name, GAME_RT_FORWARD && !(rt_mode() & 16) ? " (they count in path tracing)" : "");      /* [witchtime] hybrid: only where bounce light lands */
        else snprintf(title, sizeof title, "Light editor: no room here");
        pcmenu_debug_list(title, rp, n, r && r->n ? E.sel : -1, "Numpad: 8 2 4 6 move, 9 3 up/down, + - bright, * / reach, 0 new, . delete, 5 next, 7 spot, 1 colour, PgUp PgDn cone, F7 save, F8 snapshot");
    }
}

static void rt_keep_scene(void) {
    VTex *vs = vt_get(H.scene);
    H.prev_frame = -1;
    if (!vs || !fmt_supported(vs->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x127, 0, 0, 1);
    int w = vs->w / 2, h = vs->h / 2;
    if (!H.prev.vt || w != H.gw || h != H.gh) {
        if (H.prev.vt) { vt_garbage(H.prev.vt); for (int i = 0; i < 4; i++) vt_garbage(H.gi[i].vt); for (int i = 0; i < 3; i++) vt_garbage(H.rf[i].vt); }
        H.prev_levels = 1; while ((w >> H.prev_levels) || (h >> H.prev_levels)) H.prev_levels++;
        fsr_img(&H.prev, VK_FORMAT_R16G16B16A16_SFLOAT, w, h, H.prev_levels, 1);
        for (int i = 0; i < 4; i++) fsr_img(&H.gi[i], VK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, 1);
        for (int i = 0; i < 3; i++) fsr_img(&H.rf[i], VK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, 1);
        H.gw = w; H.gh = h; H.gi_last = -2;
    }
    vt_layout(vs, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageBlit b; memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = vs->w; b.srcOffsets[1].y = vs->h; b.dstOffsets[1].x = w; b.dstOffsets[1].y = h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, vs->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, H.prev.vt->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    for (int l = 1; l < H.prev_levels; l++) {
        fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        b.srcSubresource.mipLevel = (uint32_t)l - 1; b.dstSubresource.mipLevel = (uint32_t)l;
        b.srcOffsets[1].x = w >> (l - 1) ? w >> (l - 1) : 1; b.srcOffsets[1].y = h >> (l - 1) ? h >> (l - 1) : 1; b.dstOffsets[1].x = w >> l ? w >> l : 1; b.dstOffsets[1].y = h >> l ? h >> l : 1;
        vkCmdBlitImage(R.cmd, H.prev.vt->img, VK_IMAGE_LAYOUT_GENERAL, H.prev.vt->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    }
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    H.hist_ok = H.prev_frame_was == F.frame - 1; memcpy(H.pvp_hist, H.pvp, sizeof H.pvp_hist);
    memcpy(H.pvp, &H.cam.m[32], sizeof H.pvp);
    H.prev_frame = F.frame; H.prev_frame_was = F.frame;
}
/* [witchtime] this frame's lamps into the ring for the passes (LB): the game's (game_rt_lamps), the hand-placed ones
 * (rt_rooms_add, once a frame) and the sun. lhdr = {count, sky after a miss, emissive, 1: the materials keep their own sky} */
static int rt_pt_patch(void);
static void rt_gi(VStage *fs, int early);
static void rt_lamps_upload(void) {
    static float up[4 + RT_LIGHTS * RT_LF];
    if (H.lb_frame != F.frame) {
        H.lb_frame = F.frame;
        if (H.nl_frame != F.frame) {               /* before this frame's first material (rt_pt_e): last frame's lights in this frame's view */
            H.nl = GAME_RT_FORWARD && H.c5_frame >= F.frame - 2 ? game_rt_lamps((const float *)H.c5, H.c5_n, H.cam.m, H.lamp, RT_LIGHTS, NULL) : 0; H.nl_frame = F.frame; }
        H.n_hand_at = H.nl;
        if (!(g_rt_alt_hand && rt_alt_off() && !getenv("WT_RT_ALT_SET"))) rt_rooms_add(H.cam.m);
        H.n_hand = H.nl - H.n_hand_at;
        float hdr[4] = {(float)H.nl, (rt_mode() & 16) ? rt_env("WT_RT_PT_ENV", 0.12f) * (GAME_RT_FORWARD ? 1.0f : 1.0f - (rt_bake() < 1.0f ? rt_bake() : 1.0f)) : 0.0f, rt_env("WT_RT_EMIT", 1.0f), rt_pt_patch() && H.e_bound >= F.frame - 1 ? 1.0f : 0.0f};      /* [witchtime] forward: no baked light to give way to, the sky term is the scene's average */
        memcpy(up, hdr, 16); memcpy(up + 4, H.lamp, sizeof H.lamp);
        { int only = (int)rt_env("WT_RT_LIGHT_ONLY", -1.0f); if (only >= 0 && only < H.nl) { up[0] = 1.0f; memcpy(up + 4, H.lamp[only], RT_LF * 4); } }
        if (GAME_RT_FORWARD && H.sun_ok == F.frame && H.sun_colf >= F.frame - 2 && up[0] < RT_LIGHTS && rt_env("WT_RT_SUN_GI", 1.0f) > 0.0f) {      /* [witchtime] the sun: a directional lamp (lamp_eval); its colour (350 in Shinjuku) / pi: Lambert */
            float *l = up + 4 + (int)up[0] * RT_LF, g = rt_env("WT_RT_SUN_GI", 1.0f) * 0.31830989f;
            memset(l, 0, RT_LF * 4);
            l[0] = H.sun_dir[0]; l[1] = H.sun_dir[1]; l[2] = H.sun_dir[2]; l[3] = -rt_env("WT_RT_SUN_DIST", 1000.0f);
            l[8] = H.sun_col[0] * g; l[9] = H.sun_col[1] * g; l[10] = H.sun_col[2] * g; l[15] = 0.0f;
            up[0] += 1.0f;
        }
    }
    H.lb_n = RT_LIGHTS; H.lb_off = ring_raw(up, sizeof up);
    cmd_begin();
}
static void rt_gi(VStage *fs, int early) {      /* [witchtime] early: before the materials (rt_pt_e), from last frame's kept scene */
    if (H.built != F.frame || !H.prev.vt || H.prev_frame != F.frame - (early ? 1 : !GAME_RT_FORWARD)) return;      /* forward: the scene was kept this frame, before its composition (rt_forward) */
    Tex *lt = NULL; View view; SamplerParams sp;
    unsigned un = (unsigned)rt_env("WT_RT_GI_UNIT", 0.0f);
    (void)fs;
    if (early) lt = H.depth;                      /* sizes only */
    else if (GAME_RT_FORWARD) lt = H.scene;       /* sizes only: the bounce light goes into the scene colour (rt_forward), not a light image */
    else if (un >= 32 || !(nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][un], &lt, &view, &sp) & 1) || !lt || lt->dead || !game_rt_is_gi_target(lt, H.depth)) return;
    VTex *vl = vt_get(lt), *vd = vt_get(H.depth), *vg = H.gbuf && !H.gbuf->dead ? vt_get(H.gbuf) : NULL;
    if (!vl || !vd || !vg || vl->w / 2 != H.gw || vl->h / 2 != H.gh || (!early && !fmt_supported(vl->fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT))) return;
    const float *m = H.cam.m;
    pass_end(); cmd_begin();
    rt_mats_set();
    rt_lamps_upload();
    pt_mark(1, 1, 0, 0x11e, 0, 0, 1);
    if (!H.gic.vt || vl->w != H.cw || vl->h != H.ch) {
        if (H.gic.vt) vt_garbage(H.gic.vt);      /* [witchtime] rt_forward makes H.gic alone (occlusion only): the others may not exist */
        if (H.rfc.vt) vt_garbage(H.rfc.vt);
        for (int i = 0; i < 3; i++) if (H.pt[i].vt) vt_garbage(H.pt[i].vt);
        fsr_img(&H.gic, VK_FORMAT_R16G16B16A16_SFLOAT, vl->w, vl->h, 1, 1); H.cw = vl->w; H.ch = vl->h; H.gic_new = 1; H.pt_new = 1;
        fsr_img(&H.rfc, VK_FORMAT_R16G16B16A16_SFLOAT, vl->w, vl->h, 1, 1);
        for (int i = 0; i < 3; i++) fsr_img(&H.pt[i], VK_FORMAT_R16G16B16A16_SFLOAT, vl->w, vl->h, 1, 1);
    }
    int reset = H.gi_last != F.frame - 1, pt = (rt_mode() & 16) && (GAME_RT_FORWARD || H.nl_frame == F.frame);      /* [witchtime] forward: path tracing = more bounces and the sky, lamps or not */
    if (GAME_RT_FORWARD && !early && !H.hist_ok) reset = 1;
    if (pt != H.pt_was) { reset = 1; H.pt_was = pt; }
    H.gi_last = F.frame;
    float k[32] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("WT_RT_DEBUG", 0.0f), (float)H.gw, (float)H.gh, rt_env("WT_RT_GI_RAYS", 2.0f), rt_env("WT_RT_GI_HIDDEN", 1.0f),
                   pt ? rt_env("WT_RT_PT_DIST", 80.0f) : rt_env("WT_RT_GI_DIST", 8.0f), pt ? rt_env("WT_RT_PT_BOUNCES", 3.0f) : 1.0f, rt_env("WT_RT_GI_CLAMP", GAME_RT_FORWARD ? 2.0f : 8.0f), reset ? 1.0f : rt_env("WT_RT_GI_BLEND", 0.05f)};
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { double v = 0; for (int i = 0; i < 4; i++) v += (double)H.pvp[r * 4 + i] * m[48 + i * 4 + c]; k[16 + c * 4 + r] = (float)v; }
    VkImageView dv = rt_view(H.depth, vd), gv = rt_view(H.gbuf, vg), lv = rt_view(lt, vl);
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vl, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    int cur = 1 + (int)(F.frame & 1), old = 3 - cur;
    g_rt_s1 = H.lin;
    pt_mark(1, 1, 0, 0x121, 0, 0, 1);
    {   float ke[32];
        if (!H.em.vt) fsr_img(&H.em, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 1);
        rc_flush(); rt_FillBuf(R.cmd, H.em_buf.buf, 0, 16, 0);
        fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        memcpy(ke, k, sizeof ke); ke[8] = 16.0f; ke[9] = 9.0f;
        ke[15] = rt_bake() == 0.0f && !reset && !H.gic_new ? 1.0f : 0.0f; H.gic_new = 0;
        g_rt_ta = H.gic.all;
        rt_dispatch(9, dv, vd->layout, H.prev.all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.em.lvl[0], 16, 9, ke, 128, NULL);
        g_rt_ta = VK_NULL_HANDLE; }
    pt_mark(1, 1, 0, 0x122, 0, 0, 1);
    rt_dispatch(3, dv, vd->layout, H.prev.all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.gi[0].lvl[0], H.gw, H.gh, k, 128, NULL);
    {   static LONG64 at = -2;
        if (at == -2) at = getenv("WT_RT_GIDUMP") ? atoll(getenv("WT_RT_GIDUMP")) : -1;
        if (at >= 0 && H.gi_runs >= at) {
            VMem dm; VkBuffer db = vbuf_new((uint64_t)H.gw * H.gh * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm);
            VkBufferImageCopy c; memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)H.gw; c.imageExtent.height = (uint32_t)H.gh; c.imageExtent.depth = 1;
            vkCmdCopyImageToBuffer(R.cmd, H.gi[0].vt->img, VK_IMAGE_LAYOUT_GENERAL, db, 1, &c);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            cmd_wait_all();
            char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_gi_%dx%d.bin", getenv("WT_SHOT_DIR") ? getenv("WT_SHOT_DIR") : ".", H.gw, H.gh);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(dm.map, 8, (size_t)H.gw * H.gh, f); fclose(f); }
            vkDestroyBuffer(V.device, db, NULL); vmem_free(dm);
            printf("nvn_vk_rt: TEST: bounce light run %lld dumped (%dx%d); %d colour textures in %d slots, %d ready\n", (long long)H.gi_runs, H.gw, H.gh, H.nslot - 1, RT_MATS, H.mats_known);
            at = -1; cmd_begin();
        }
    }
    pt_mark(1, 1, 0, 0x123, 0, 0, 1);
    if (GAME_RT_FORWARD && !early)                 /* the history was traced with last frame's camera (k_gi_trace used this frame's: the kept scene is this frame's); early: last frame's kept scene, H.pvp is right for both */
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { double v = 0; for (int i = 0; i < 4; i++) v += (double)H.pvp_hist[r * 4 + i] * m[48 + i * 4 + c]; k[16 + c * 4 + r] = (float)v; }
    g_rt_ta = H.gi[0].all;
    rt_dispatch(4, dv, vd->layout, H.gi[old].all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.gi[cur].lvl[0], H.gw, H.gh, k, 128, NULL);
    {   float k14 = k[14];
        g_rt_s1 = VK_NULL_HANDLE; g_rt_ta = H.gi[cur].all; k[14] = 0.0f;
        rt_dispatch(5, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.gi[0].lvl[0], H.gw, H.gh, k, 128, NULL);
        g_rt_ta = H.gi[0].all; k[14] = 1.0f;
        rt_dispatch(5, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.gi[3].lvl[0], H.gw, H.gh, k, 128, NULL);
        k[14] = k14; }
    if (GAME_RT_FORWARD) {                         /* H.gi[3]: the blurred bounce light, composed by rt_forward */
        g_rt_ta = VK_NULL_HANDLE; g_rt_s1 = VK_NULL_HANDLE; H.lb_n = 0;
        if (H.gi_runs++ % 600 == 0) printf("nvn_vk_rt: bounce light run %lld: %dx%d traced (%s), %d colour textures; the camera is at %.2f %.2f %.2f\n", (long long)H.gi_runs, H.gw, H.gh, pt ? "path tracing" : "one bounce", H.mats_known, m[51], m[55], m[59]);
        return;
    }
    k[8] = (float)vl->w; k[9] = (float)vl->h; k[13] = rt_env("WT_RT_GI_STRENGTH", 1.0f);
    VkImageView base = lv; VkImageLayout basel = vl->layout;
    if (pt) {
        pt_mark(1, 1, 0, 0x124, 0, 0, 1);
        k[12] = rt_env("WT_RT_PT_SOFT", 0.03f);
        g_rt_ta = VK_NULL_HANDLE;
        rt_dispatch(8, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.pt[0].lvl[0], vl->w, vl->h, k, 128, NULL);
        base = H.pt[0].all; basel = VK_IMAGE_LAYOUT_GENERAL; H.pt_runs++;
    }
    pt_mark(1, 1, 0, 0x125, 0, 0, 1);
    g_rt_ta = H.gi[3].all;
    rt_dispatch(6, dv, vd->layout, base, basel, gv, vg->layout, H.gic.lvl[0], vl->w, vl->h, k, 128, NULL);
    g_rt_ta = VK_NULL_HANDLE;
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    {   static LONG64 at = -2;
        if (at == -2) at = getenv("WT_RT_LBDUMP") ? atoll(getenv("WT_RT_LBDUMP")) : -1;
        if (at >= 0 && H.gi_runs >= at && vl->fmt == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
            VMem dm[2]; VkBuffer db[2];
            VkBufferImageCopy c; memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)vl->w; c.imageExtent.height = (uint32_t)vl->h; c.imageExtent.depth = 1;
            db[0] = vbuf_new((uint64_t)vl->w * vl->h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm[0]); db[1] = vbuf_new((uint64_t)vl->w * vl->h * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm[1]);
            vt_layout(vl, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            vkCmdCopyImageToBuffer(R.cmd, vl->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db[0], 1, &c);
            vkCmdCopyImageToBuffer(R.cmd, H.gic.vt->img, VK_IMAGE_LAYOUT_GENERAL, db[1], 1, &c);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            cmd_wait_all();
            for (int i = 0; i < 2; i++) {
                char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_lb_%s_%dx%d.bin", getenv("WT_SHOT_DIR") ? getenv("WT_SHOT_DIR") : ".", i ? "ours" : "game", vl->w, vl->h);
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(dm[i].map, i ? 8 : 4, (size_t)vl->w * vl->h, f); fclose(f); }
                vkDestroyBuffer(V.device, db[i], NULL); vmem_free(dm[i]);
            }
            printf("nvn_vk_rt: TEST: light images of bounce light run %lld dumped (%dx%d), %d lights\n", (long long)H.gi_runs, vl->w, vl->h, H.nl);
            for (int i = 0; i < H.nl; i++) printf("nvn_vk_rt: TEST: light %d: place %.2f %.2f %.2f reach %.2f start %.2f colour %.3f %.3f %.3f cone %.9g %.9g %.9g kind %g shadow from %.2f fade in %.2f %.2f texture slot %g\n", i,
                                                  H.lamp[i][0], H.lamp[i][1], H.lamp[i][2], H.lamp[i][3], H.lamp[i][7], H.lamp[i][8], H.lamp[i][9], H.lamp[i][10], H.lamp[i][14], H.lamp[i][12], H.lamp[i][11], H.lamp[i][13], H.lamp[i][15], H.lamp[i][16], H.lamp[i][17], H.lamp[i][18]);
            for (int i = 0; i < H.nl; i++) if (H.lamp[i][18] > 0.5f) { Tex *t = H.slot[(int)H.lamp[i][18]]; VTex *vt = t && !t->dead ? t->vk : NULL;
                printf("nvn_vk_rt: TEST: light %d projects format 0x%x %dx%d target %d, image %s layout %d samples %d, scale %.3f, matrix", i, t->b.format, t->b.width, t->b.height, t->b.target, vt ? "made" : "NOT MADE", vt ? (int)vt->layout : -1, vt ? vt->samples : 0, H.lamp[i][19]);
                for (int k = 24; k < 40; k++) printf(" %.3f", H.lamp[i][k]); printf("\n"); }
            at = -1; cmd_begin();
        }
    }
    vt_layout(vl, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b; memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = b.dstOffsets[1].x = vl->w; b.srcOffsets[1].y = b.dstOffsets[1].y = vl->h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, H.gic.vt->img, VK_IMAGE_LAYOUT_GENERAL, vl->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    {   Tex *st = NULL; VTex *vsp;
        if ((rt_mode() & 8) && un == 0 && (nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][1], &st, &view, &sp) & 1) && st && !st->dead && game_rt_is_refl_target(st, lt) &&
            (vsp = vt_get(st)) != NULL && vsp->w == vl->w && vsp->h == vl->h && vsp->fmt == vl->fmt) {
            k[8] = (float)H.gw; k[9] = (float)H.gh; k[10] = rt_env("WT_RT_REFL_SPREAD", 0.03f); k[12] = rt_env("WT_RT_REFL_DIST", 30.0f); k[13] = rt_env("WT_RT_REFL_STRENGTH", 2.0f);
            k[15] = reset ? 1.0f : rt_env("WT_RT_REFL_BLEND", 0.15f);
            VkImageView sv = rt_view(st, vsp);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            pt_mark(1, 1, 0, 0x126, 0, 0, 1);
            vt_layout(vsp, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            g_rt_s1 = H.lin;
            rt_dispatch(7, dv, vd->layout, H.prev.all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.rf[0].lvl[0], H.gw, H.gh, k, 128, NULL);
            g_rt_ta = H.rf[0].all;
            rt_dispatch(4, dv, vd->layout, H.rf[old].all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.rf[cur].lvl[0], H.gw, H.gh, k, 128, NULL);
            g_rt_s1 = VK_NULL_HANDLE; g_rt_ta = H.rf[cur].all;
            k[7] = k[7] == 6.0f || k[7] == 8.0f ? 0.0f : k[7];
            k[8] = (float)vsp->w; k[9] = (float)vsp->h;
            rt_dispatch(6, dv, vd->layout, sv, vsp->layout, gv, vg->layout, H.rfc.lvl[0], vsp->w, vsp->h, k, 128, NULL);
            g_rt_ta = VK_NULL_HANDLE;
            vt_layout(vsp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdBlitImage(R.cmd, H.rfc.vt->img, VK_IMAGE_LAYOUT_GENERAL, vsp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
            H.rf_runs++;
        }
    }
    H.lb_n = 0;
    if (H.gi_runs % 600 == 0) printf("nvn_vk_rt: the camera is at %.2f %.2f %.2f (world), looking along %.2f %.2f %.2f\n", m[51], m[55], m[59], -m[50], -m[54], -m[58]);
    if (H.gi_runs++ % 600 == 0) printf("nvn_vk_rt: reflections: %lld runs so far (WT_RT_REFL); path-traced direct light: %lld runs (WT_RT_PT), %d lamps this frame, %d light draws not read\n", (long long)H.rf_runs, (long long)H.pt_runs, H.nl_frame == F.frame ? H.nl : 0, H.nl_skip);
    if (H.gi_runs % 600 == 1) printf("nvn_vk_rt: bounce light run %lld: %dx%d traced, added to the light image at unit %u (%dx%d); lights read this frame %d, light draws not read %d; colour textures %d\n", (long long)H.gi_runs, H.gw, H.gh, un, vl->w, vl->h, H.nl_frame == F.frame ? H.nl : 0, H.nl_skip, H.mats_known);
}

static RtLight *rt_light_keep(VStage *fs) {
    Tex *sm = game_rt_shadow_map_tex(fs);
    RtLight *l = sm ? rt_light_of(sm, 0) : NULL, *sl = l && l->src ? rt_light_of(l->src, 0) : NULL;
    if (l) l->alive = F.frame;
    if (sl) sl->alive = F.frame;
    return l;
}
static void rt_light(VStage *fs) {
    RtLight *l = rt_light_keep(fs);
    VTex *vc = vt_get(R.col[0].tex), *vd = vt_get(H.depth), *vg = H.gbuf && !H.gbuf->dead ? vt_get(H.gbuf) : NULL;
    if (!l || !vc || !vd || !vg) { H.nolight++; return; }
    double lvp[16], inv[16];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) lvp[r * 4 + c] = l->vp[c * 4 + r];
    fsr_inv4(lvp, inv);
    if (fabs(inv[14]) < 1e-9 || fabs(inv[15]) < 1e-9) { H.nolight++; return; }
    double eye[3] = {inv[2] / inv[14], inv[6] / inv[14], inv[10] / inv[14]};
    double nr[3] = {inv[3] / inv[15] - eye[0], inv[7] / inv[15] - eye[1], inv[11] / inv[15] - eye[2]};
    const float *m = H.cam.m;
    float k[32] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("WT_RT_DEBUG", 0.0f), (float)vc->w, (float)vc->h, rt_env("WT_RT_SHADOW_RAYS", 2.0f), rt_env("WT_RT_SHADOW_SOFT", 0.03f)};
    for (int r = 0; r < 3; r++) k[12 + r] = (float)(m[r * 4] * eye[0] + m[r * 4 + 1] * eye[1] + m[r * 4 + 2] * eye[2] + m[r * 4 + 3]);
    k[15] = (float)sqrt(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { double v = 0; for (int i = 0; i < 4; i++) v += lvp[r * 4 + i] * m[48 + i * 4 + c]; k[16 + c * 4 + r] = (float)v; }
    uint32_t gx = (uint32_t)(vc->w + 7) / 8, gy = (uint32_t)(vc->h + 7) / 8;
    uint32_t rect[4] = {0, 0, gx, gy};
    {   double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9; int all = 0;
        for (int i = 0; i < 8 && !all; i++) {
            double cl[4] = {i & 1 ? 1.0 : -1.0, i & 2 ? 1.0 : -1.0, i & 4 ? 1.0 : 0.0, 1.0}, wd[4], v[3];
            for (int r = 0; r < 4; r++) wd[r] = inv[r * 4] * cl[0] + inv[r * 4 + 1] * cl[1] + inv[r * 4 + 2] * cl[2] + inv[r * 4 + 3];
            if (fabs(wd[3]) < 1e-12) { all = 1; break; }
            for (int r = 0; r < 3; r++) v[r] = (m[r * 4] * wd[0] + m[r * 4 + 1] * wd[1] + m[r * 4 + 2] * wd[2]) / wd[3] + m[r * 4 + 3];
            if (-v[2] < 0.1) { all = 1; break; }
            double sx = ((m[16] * v[0] / -v[2] - m[18]) * 0.5 + 0.5) * vc->w, sy = (0.5 - (m[21] * v[1] / -v[2] - m[22]) * 0.5) * vc->h;
            if (sx < x0) x0 = sx; if (sx > x1) x1 = sx; if (sy < y0) y0 = sy; if (sy > y1) y1 = sy;
        }
        if (!all) {
            if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > vc->w) x1 = vc->w; if (y1 > vc->h) y1 = vc->h;
            if (x1 <= x0 || y1 <= y0) { H.lights_frame++; return; }
            rect[0] = (uint32_t)x0 / 8; rect[1] = (uint32_t)y0 / 8; rect[2] = ((uint32_t)x1 + 7) / 8 - rect[0]; rect[3] = ((uint32_t)y1 + 7) / 8 - rect[1];
            if (!rect[2]) rect[2] = 1; if (!rect[3]) rect[3] = 1;
        }
    }
    int full_rect = rect[0] == 0 && rect[1] == 0 && rect[2] >= gx && rect[3] >= gy;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11c, 0, 0, 1);
    if (!H.mask.vt || vc->w != H.mw || vc->h != H.mh) { if (H.mask.vt) vt_garbage(H.mask.vt); fsr_img(&H.mask, VK_FORMAT_R16G16_SFLOAT, vc->w, vc->h, 1, 1); H.mw = vc->w; H.mh = vc->h; }
    if (vd->layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL && vd->layout != VK_IMAGE_LAYOUT_GENERAL) vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (vg->layout != VK_IMAGE_LAYOUT_GENERAL) vt_layout(vg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    if (!full_rect) {
        VkClearColorValue cv; cv.float32[0] = cv.float32[1] = 1.0f; cv.float32[2] = cv.float32[3] = 0.0f;
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        fsr_barrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdClearColorImage(R.cmd, H.mask.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    }
    VkImageView dv = rt_view(H.depth, vd), gv = rt_view(H.gbuf, vg);
    rt_dispatch(2, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.mask.lvl[0], vc->w, vc->h, k, 128, full_rect ? NULL : rect);
    g_rt_mask_view = H.mask.all;
    H.lights_frame++;
}

/* [witchtime] GAME_RT_FORWARD, at the draw that reads the finished opaque scene (game_rt_is_composite): occlusion (rt_run, no
 * blit) and bounce light (rt_gi, from the scene kept a moment before, so no frame of lag) are composed into the scene colour
 * H.scene with k_fwd_comp and copied back. Path tracing (bit 16) is the bounce light with WT_RT_PT_BOUNCES bounces, the sky
 * and occlusion: a forward scene has no direct-light image to replace. */
static void rt_forward(VStage *fs) {
    int mode = rt_mode(), ao = (mode & 1) || (mode & 16), gi = (mode & 4) != 0;
    VTex *vc = vt_get(H.scene), *vd = vt_get(H.depth);
    if (H.built != F.frame || !vc || !vd || vc->w != vd->w || vc->h != vd->h || !fmt_supported(vc->fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT)) return;
    rt_uv_flush();                                 /* this frame's new meshes' texture coordinates (their material draws are done) */
    if (rt_pt_patch() && H.e_bound == F.frame) {    /* the materials took our light: no occlusion or bounce on top (it would count twice); keep the scene for next frame's bounce */
        if (H.prev_frame != F.frame) rt_keep_scene();
        return;
    }
    if (ao) rt_run(0.0f);
    if ((gi || ao) && H.prev_frame != F.frame) rt_keep_scene();      /* (the occlusion's glow rule reads it too) */
    if (gi && H.gi_last != F.frame) rt_gi(fs, 0);      /* (rt_pt_e's early run already traced this frame's bounce) */
    int have_gi = gi && H.gi_last == F.frame;
    if (!(ao && H.runs) && !have_gi) return;
    const float *m = H.cam.m;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x128, 0, 0, 1);              /* WT_VK_PASSTIME: 0x128 the composition */
    if (!H.gic.vt || vc->w != H.cw || vc->h != H.ch) {
        if (H.gic.vt) vt_garbage(H.gic.vt);
        fsr_img(&H.gic, VK_FORMAT_R16G16B16A16_SFLOAT, vc->w, vc->h, 1, 1); H.cw = vc->w; H.ch = vc->h; H.gic_new = 1;
    }
    float k[32] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("WT_RT_DEBUG", 0.0f), (float)vc->w, (float)vc->h, 0.0f, 0.0f,
                   ao && H.ran == F.frame && H.w == vc->w && H.h == vc->h ? rt_env("WT_RT_AO_STRENGTH", 1.0f) : 0.0f, have_gi ? rt_env("WT_RT_GI_STRENGTH", 1.0f) : 0.0f, rt_env("WT_RT_FWD_ALBEDO", 1.0f), H.st.valid ? (float)(H.st.verts / 3) : 0.0f};      /* k.w: the static meshes' triangles come first in vb */
    VkImageView dv = rt_view(H.depth, vd), cv = rt_view(H.scene, vc);
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vc, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    if (!H.mset_cur) rt_mats_set();               /* k_fwd_comp uses set 1 (albedo()): bound even before the first bounce light run */
    g_rt_ta = have_gi ? H.gi[3].all : H.zero.all;
    int kept = H.prev_frame == F.frame && H.prev.vt;      /* the opaque scene of this frame (rt_keep_scene): the glow rule of k_fwd_comp */
    k[10] = rt_env("WT_RT_AO_CAP", 2.5f); k[11] = kept ? 1.0f : 0.0f; g_rt_pv = kept ? H.prev.all : VK_NULL_HANDLE;
    rt_dispatch(11, dv, vd->layout, cv, vc->layout, k[12] > 0.0f ? H.img[RT_B].all : H.white.all, VK_IMAGE_LAYOUT_GENERAL, H.gic.lvl[0], vc->w, vc->h, k, 128, NULL);
    g_rt_ta = VK_NULL_HANDLE; g_rt_pv = VK_NULL_HANDLE;
    vt_layout(vc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b; memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = b.dstOffsets[1].x = vc->w; b.srcOffsets[1].y = b.dstOffsets[1].y = vc->h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, H.gic.vt->img, VK_IMAGE_LAYOUT_GENERAL, vc->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    if (H.fwd_runs++ % 600 == 0) printf("nvn_vk_rt: composed into the scene colour %dx%d (format %d): occlusion %s, bounce light %s, frame %lld; draws into other targets of its kind so far %lld\n", vc->w, vc->h, (int)vc->fmt,
                                        k[12] > 0.0f ? "on" : "off", have_gi ? "on" : "off", (long long)F.frame, (long long)H.scene_others);
}

/* [witchtime] GAME_RT_FORWARD: the sun's shadow traced into the game's screen-space mask (H.smask), after the game's receivers
 * wrote it and before the materials read it (the first draw after them that is not one the GPU may cull) */
static void rt_sun(void) {
    H.sun_ran = F.frame;
    VTex *vm = vt_get(H.smask), *vd = vt_get(H.depth);
    if (H.built != F.frame || H.sun_ok != F.frame || !vm || !vd || !fmt_supported(vm->fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT)) return;
    const float *m = H.cam.m;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x129, 0, 0, 1);              /* WT_VK_PASSTIME: 0x129 the sun's shadow */
    if (!H.sunimg.vt || vm->w != H.sw || vm->h != H.sh) { if (H.sunimg.vt) vt_garbage(H.sunimg.vt); fsr_img(&H.sunimg, VK_FORMAT_R16G16B16A16_SFLOAT, vm->w, vm->h, 1, 1); H.sw = vm->w; H.sh = vm->h; }
    float k[32] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("WT_RT_DEBUG", 0.0f), (float)vm->w, (float)vm->h, rt_env("WT_RT_SUN_RAYS", 2.0f), 0.0f,
                   H.sun_dir[0], H.sun_dir[1], H.sun_dir[2], rt_env("WT_RT_SUN_SOFT", 0.02f), rt_env("WT_RT_SUN_DIST", 1000.0f), rt_env("WT_RT_SUN_MIX", 1.0f) == 0.0f ? 1.0f : 0.0f,
                   rt_env("WT_RT_SUN_DENSITY", H.sun_dens > 0.0f ? H.sun_dens : 1.0f), rt_env("WT_RT_SUN_TMIN", 0.03f)};      /* [18] = pm[0].z: the game's own shadow density; [19] = pm[0].w: hits nearer than this do not shadow (glasses on a cheek) */
    k[20] = rt_env("WT_RT_CHAR_SUN", 0.0f) == 0.0f && H.st.valid ? (float)(H.st.verts / 3) : 0.0f;      /* pm[1].x: characters keep the game's shadow (WT_RT_CHAR_SUN=1: traced on them too) */
    VkImageView dv = rt_view(H.depth, vd), mv = rt_view(H.smask, vm);
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vm, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    rt_dispatch(12, dv, vd->layout, mv, vm->layout, dv, vd->layout, H.sunimg.lvl[0], vm->w, vm->h, k, 128, NULL);
    vt_layout(vm, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b; memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = b.dstOffsets[1].x = vm->w; b.srcOffsets[1].y = b.dstOffsets[1].y = vm->h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, H.sunimg.vt->img, VK_IMAGE_LAYOUT_GENERAL, vm->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    if (H.sun_runs++ % 600 == 0) printf("nvn_vk_rt: sun shadow run %lld: mask %dx%d (format %d), towards the sun %.3f %.3f %.3f (world), colour %.3f %.3f %.3f, density %.2f (the materials' direction %.3f %.3f %.3f); %lld frames whose materials read the mask first\n", (long long)H.sun_runs, vm->w, vm->h, (int)vm->fmt,
                                        m[48] * H.sun_dir[0] + m[49] * H.sun_dir[1] + m[50] * H.sun_dir[2], m[52] * H.sun_dir[0] + m[53] * H.sun_dir[1] + m[54] * H.sun_dir[2], m[56] * H.sun_dir[0] + m[57] * H.sun_dir[1] + m[58] * H.sun_dir[2],
                                        H.sun_col[0], H.sun_col[1], H.sun_col[2], H.sun_dens, H.sun_wdir[0], H.sun_wdir[1], H.sun_wdir[2], (long long)H.sun_late);
}

/* [witchtime] path tracing through the materials: on when the game has the patch (GAME_RT_MATERIAL_PATCH), path tracing is the
 * mode, and WT_RT_PT_PATCH is not 0 */
static int rt_pt_patch(void) { return GAME_RT_MATERIAL_PATCH && GAME_RT_FORWARD && (rt_mode() & 16) && rt_env("WT_RT_PT_PATCH", 1.0f) > 0.0f; }
/* our light for the patched materials, before they draw: E (unit 31) right after the structure is built (rt_frame), from the
 * long-radius sky visibility (rt_run) and the bounce light traced against last frame's kept scene (rt_gi early) plus the
 * hand-placed lights; S (unit 30: the sun for lightmapped materials) once the traced sun mask exists (rt_sun) */
static void rt_pt_e(VStage *fs, int pass) {
    VTex *vd = vt_get(H.depth), *vm = pass && H.smask && !H.smask->dead ? vt_get(H.smask) : NULL;
    if (H.built != F.frame || !vd || !H.nodata.vt || (pass && (!vm || H.e_frame != F.frame))) return;
    int w = vd->w, h = vd->h, vis_ok = 0, gi_ok = 0;
    if (!pass) {
        rt_run(rt_env("WT_RT_PT_SKY_RADIUS", 12.0f)); vis_ok = H.ran == F.frame && H.runs && H.w == w && H.h == h;
        rt_gi(fs, 1); gi_ok = H.gi_last == F.frame;
    }
    pass_end(); cmd_begin();
    rt_mats_set();
    rt_lamps_upload();
    pt_mark(1, 1, 0, pass ? 0x12c : 0x12b, 0, 0, 1);      /* WT_VK_PASSTIME: 0x12b E, 0x12c S */
    if (!H.e.vt || w != H.ew || h != H.eh) {
        if (H.e.vt) { vt_garbage(H.e.vt); vt_garbage(H.es.vt); }
        fsr_img(&H.e, VK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, 1); fsr_img(&H.es, VK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, 1); H.ew = w; H.eh = h;
    }
    const float *m = H.cam.m;
    float k[32] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("WT_RT_DEBUG", 0.0f), (float)w, (float)h, (float)H.n_hand_at, (float)H.n_hand,
                   H.sun_dir[0], H.sun_dir[1], H.sun_dir[2], (float)pass, H.sun_col[0] * 0.31830989f, H.sun_col[1] * 0.31830989f, H.sun_col[2] * 0.31830989f, rt_env("WT_RT_PT_BAKE", 0.0f)};      /* pm[0].w: 1 our light replaces the lightmaps (S.a, the patch's rt_eB) */
    VkImageView dv = rt_view(H.depth, vd), mv = vm ? rt_view(H.smask, vm) : H.white.all;
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (vm) vt_layout(vm, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    g_rt_ta = gi_ok ? H.gi[3].all : H.zero.all;
    g_rt_pv = vis_ok ? H.img[RT_B].all : H.white.all;      /* the sky's visibility at binding 10: gb is the depth the normals come from */
    rt_dispatch(13, dv, vd->layout, mv, vm ? vm->layout : VK_IMAGE_LAYOUT_GENERAL, dv, vd->layout, pass ? H.es.lvl[0] : H.e.lvl[0], w, h, k, 128, NULL);
    g_rt_ta = VK_NULL_HANDLE; g_rt_pv = VK_NULL_HANDLE; H.lb_n = 0;
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    if (pass) { H.es_frame = F.frame; return; }
    H.e_frame = F.frame;
    if (H.e_runs++ % 600 == 0) printf("nvn_vk_rt: path tracing through the materials, run %lld: our light %dx%d (sky visibility %s, bounce %s, %d hand-placed lights); stages marked %d, translated with our light %ld, frames with E late %lld\n",
                                      (long long)H.e_runs, w, h, vis_ok ? "traced" : "none", gi_ok ? "traced" : "none", H.n_hand, H.marked, (long)g_rt_patched, (long long)H.e_late);
}

static void rt_draw(VStage *fs, int potential) {
    g_rt_mask_view = g_rt_aux_view = VK_NULL_HANDLE; H.mat_pending = NULL;
    if (!rt_on()) return;
    Tex *c = R.ncol >= 1 ? R.col[0].tex : NULL;
    int shadow_map = !R.ncol && R.depth.tex && game_rt_is_shadow_map(R.depth.tex);
    if (H.cast.n && !potential && (H.cast_frame != F.frame || (!shadow_map && H.cast.n >= 64))) rt_cast_flush();
    if (shadow_map) {
        RtLight *l = R.ubo[0][GAME_RT_CASTER_VP_UBO].addr && R.ubo[0][GAME_RT_CASTER_VP_UBO].size >= 64 ? rt_light_of(R.depth.tex, 1) : NULL;
        if (l) { const void *srcp = P(R.ubo[0][GAME_RT_CASTER_VP_UBO].addr); if (memcmp(l->vp, srcp, 64)) { memcpy(l->vp, srcp, 64); l->near_ok = 0; } }
        return;
    }
    if (!fs) return;
    if (GAME_RT_FORWARD) {                         /* [witchtime] no deferred passes: the scene colour is noted (also from draws the GPU may cull), the composition runs once before the resolve */
        int took = 0;                              /* the drawn variant carries our unit 31 (a refused patch leaves the game's units alone) */
        if (fs && !(fs->tex_units >> 30 & 3)) for (int i = 0; i < fs->nsmp; i++) if (fs->smp[i].unit == 31) { took = 1; break; }
        if (took && R.prog[1] && R.prog[1]->st[1].rtsh == 3 && H.nodata.vt) {      /* a patched material: our light (E, S) or "no data" (the game's value) */
            int live = rt_pt_patch() && H.e.vt && H.e_frame >= F.frame - 1 && !R.blend_on && H.fwd_ran != F.frame && H.frame == F.frame && game_rt_is_scene_draw(c, H.depth) && H.ew == ((VTex *)c->vk)->w && H.eh == ((VTex *)c->vk)->h;      /* (image pixels: the scale) */
            g_rt_mask_view = live ? H.e.all : H.nodata.all; g_rt_aux_view = live && H.es_frame >= F.frame - 1 ? H.es.all : H.nodata.all; g_rt_mask_smp = H.smp;
            if (live) { if (H.e_bound != F.frame && H.e_frame != F.frame) H.e_late++; H.e_bound = F.frame; }
        }
        if (H.frame != F.frame || !H.depth || H.depth->dead) return;
        int recv = c && R.ncol == 1 && game_rt_is_sun_receiver(fs);
        if (recv && H.smask_frame != F.frame) {   /* the sun's mask and its direction from the receiver's cascades */
            H.smask = c; H.smask_frame = F.frame; H.sun_dens = game_rt_sun_density();
            const float *m = H.cam.m, *w = H.sun_wdir;
            if (H.sun_colf >= F.frame - 2 && (w[0] != 0.0f || w[1] != 0.0f || w[2] != 0.0f)) {      /* the materials' own direction (last frame's), into this frame's view */
                for (int i = 0; i < 3; i++) H.sun_dir[i] = m[i * 4] * w[0] + m[i * 4 + 1] * w[1] + m[i * 4 + 2] * w[2];
                H.sun_ok = F.frame;
            } else if (game_rt_sun_dir(H.cam.m, H.sun_dir)) H.sun_ok = F.frame;
        }
        if (H.fwd_ran != F.frame && game_rt_is_scene_draw(c, H.depth)) {
            if (H.scene_frame != F.frame && !R.blend_on) { H.scene = c; H.scene_frame = F.frame; }      /* the first opaque one: effects draw into other targets of its size with its depth (Chapter 2's red smoke) */
            else if (c != H.scene) H.scene_others++;
            if (game_rt_is_material_draw(fs, c)) {
                H.mat_frame = F.frame;
                if (rt_pt_patch() && R.prog[1] && !R.prog[1]->st[1].rtsh) { R.prog[1]->st[1].rtsh = 3; R.prog[1]->st[1].vk = NULL; H.marked++; }      /* translated again with our light (rt_shadow_text kind 3); this draw keeps the old one */
                H.mat_pending = game_rt_material_albedo(fs);      /* recorded by rt_commit / rt_note_indirect */
                if (potential && H.smask_frame == F.frame && H.sun_ran != F.frame && (rt_mode() & 18)) { H.sun_late++; H.sun_ran = F.frame; }      /* the mask is read by a draw rt_sun cannot run before (a direct one gets rt_sun below) */
                if (H.sun_colf != F.frame && game_rt_sun_colour(H.sun_col, H.sun_wdir)) H.sun_colf = F.frame;
                if (H.c5_frame != F.frame && R.ubo[1][2].addr && R.ubo[1][2].size >= 0x190 && H.cam_frame == F.frame) {      /* the game's lights, once a frame */
                    H.c5_n = (int)(R.ubo[1][2].size < sizeof H.c5 ? R.ubo[1][2].size : sizeof H.c5) / 4;
                    memcpy(H.c5, P(R.ubo[1][2].addr), (size_t)H.c5_n * 4); H.c5_frame = F.frame;
                    int types[16] = {0};
                    H.nl = game_rt_lamps((const float *)H.c5, H.c5_n, H.cam.m, H.lamp, RT_LIGHTS, types); H.nl_frame = F.frame; H.nl_skip = 0;
                    if (F.frame % 600 == 0 && getenv("WT_RT_LAMPLOG")) {
                        const float *m = H.cam.m;
                        printf("nvn_vk_rt: TEST: frame %lld: the game's lights: c5[67] = %u, %d lamps; types sphere %d spot %d capsule %d box %d projector %d directional %d off %d other %d\n", (long long)F.frame, H.c5[67], H.nl,
                               types[0], types[1], types[2], types[3], types[4], types[5], types[6], types[7] + types[8] + types[9] + types[10] + types[11] + types[12] + types[13] + types[14] + types[15]);
                        for (int i = 0; i < H.nl && i < 8; i++) { const float *l = H.lamp[i];
                            printf("nvn_vk_rt: TEST: lamp %d kind %.0f at %.2f %.2f %.2f (world) reach %.2f start %.2f colour %.2f %.2f %.2f\n", i, l[20], m[48] * l[0] + m[49] * l[1] + m[50] * l[2] + m[51], m[52] * l[0] + m[53] * l[1] + m[54] * l[2] + m[55],
                                   m[56] * l[0] + m[57] * l[1] + m[58] * l[2] + m[59], l[3], l[7], l[8], l[9], l[10]); }
                    }
                }
            }
        }
        if (potential) return;
        if (H.tried != F.frame && fsr_reads_vt(fs, H.depth, H.depth->vk)) { H.tried = F.frame; rt_frame(); if (rt_pt_patch()) rt_pt_e(fs, 0); }
        if ((rt_mode() & 21) && R.blend_on && c == H.scene && H.mat_frame == F.frame && H.prev_frame != F.frame && H.fwd_ran != F.frame && H.built == F.frame)
            rt_keep_scene();                       /* the first blended draw into the scene after its materials: the bounce light sees opaque surfaces only (Chapter 2's red smoke tinted everything) */
        if ((rt_mode() & 18) && H.smask_frame == F.frame && H.sun_ran != F.frame && !recv && c != H.smask) { rt_sun(); if (rt_pt_patch() && H.sun_runs) rt_pt_e(fs, 1); }      /* forward: path tracing traces the sun too; S after it */
        if (H.fwd_ran != F.frame && H.scene_frame == F.frame && H.scene && !H.scene->dead && H.scene->vk && c != H.scene && game_rt_is_composite(fs) && fsr_reads_vt(fs, H.scene, H.scene->vk)) {
            H.fwd_ran = F.frame; rt_forward(fs);
        }
        return;
    }
    if (R.ncol == 1 && !R.depth.tex && c) {
        Tex *src_t = NULL;
        if (game_rt_is_shadow_copy(fs, c, &src_t) && src_t) {
            RtLight *src = rt_light_of(src_t, 0);
            if (src) {
                RtLight *dst = rt_light_of(c, 1);
                src->alive = F.frame;
                if (dst) { if (memcmp(dst->vp, src->vp, 64)) { memcpy(dst->vp, src->vp, 64); dst->near_ok = 0; } dst->src = src_t; }
            }
            return;
        }
    }
    int kind = H.none.vt && R.prog[1] ? R.prog[1]->st[1].rtsh : 0, patched = kind == 1;
    if (patched) { g_rt_mask_view = H.none.all; g_rt_mask_smp = H.lin; }
    if (kind >= 2) { g_rt_mask_view = H.zero.all; g_rt_mask_smp = H.lin; }
    if (potential || H.frame != F.frame || !H.depth || H.depth->dead) return;
    if (H.tried != F.frame && fsr_reads_vt(fs, H.depth, H.depth->vk)) { H.tried = F.frame; rt_frame(); }
    if (R.ncol == 1 && !R.depth.tex && c && H.ao_frame != F.frame) {
        Tex *ao_t = game_rt_find_ao_target(fs, c, H.depth);
        if (ao_t) { H.ao = ao_t; H.ao_frame = F.frame; return; }
    }
    int is_lt = c && game_rt_is_light_target(c) && R.depth.tex == H.depth;
    if (is_lt && H.ao_frame != F.frame && (rt_mode() & 4) && R.blend_on && H.gbuf && !H.gbuf->dead && fsr_reads_vt(fs, H.gbuf, H.gbuf->vk)) rt_light_note(fs);
    if (is_lt && H.built == F.frame && (rt_mode() & 18)) {
        int sh = 0;
        for (int i = 0; i < fs->nsmp; i++) sh |= fs->smp[i].shadow;
        if (rt_mode() & 16) { if (sh && H.ao_frame != F.frame && H.gbuf && fsr_reads_vt(fs, H.gbuf, H.gbuf->vk)) rt_light_keep(fs); sh = 0; }
        if (sh && patched) { rt_light(fs); return; }
        if (sh && H.none.vt && H.gbuf && fsr_reads_vt(fs, H.gbuf, H.gbuf->vk)) { R.prog[1]->st[1].rtsh = 1; R.prog[1]->st[1].vk = NULL; H.marked++; return; }
    }
    if (H.ao_frame == F.frame && c && R.depth.tex == H.depth && (rt_mode() & 4) && game_rt_is_material_draw(fs, c)) {
        if (!kind && H.none.vt) {
            int bk = game_rt_material_bake_kind(fs);
            if (bk) { R.prog[1]->st[1].rtsh = bk; R.prog[1]->st[1].vk = NULL; H.marked++; }
        }
        Tex *alb = game_rt_material_albedo(fs);
        if (alb) H.mat_pending = alb;
    }
    if (H.ran != F.frame && H.ao_frame == F.frame && R.depth.tex == H.depth && H.ao && !H.ao->dead && H.ao->vk && c && fsr_reads_vt(fs, H.ao, H.ao->vk)) {
        H.ran = F.frame; H.scene = c; H.scene_frame = F.frame;
        if (rt_mode() & 1) rt_run(0.0f);
        if (rt_mode() & 4) rt_gi(fs, 0);
    }
    if (kind >= 2 && H.gi_last == F.frame && c == H.scene && (rt_mode() & 4) && !((int)rt_env("WT_RT_DEBUG", 0.0f) == 2)) g_rt_mask_view = H.gi[3].all;
    if (H.ran == F.frame && H.scene_frame == F.frame && c == H.scene) return;
    if ((rt_mode() & 4) && H.scene_frame == F.frame && H.prev_frame != F.frame && H.keep_tried != F.frame && c && !c->dead && c->vk && !H.scene->dead && H.scene->vk && c->vk != H.scene->vk &&
        fsr_reads_vt(fs, H.scene, H.scene->vk)) { H.keep_tried = F.frame; rt_keep_scene(); }
}

/* TEST/scripting: WT_RT_CMD=<file>, read and truncated each frame (bake <v>, reload, shot <path>, log, depth <path>, snap [dir]) */
static void rt_depth_dump(const char *path) {
    VTex *vd = H.depth && !H.depth->dead && H.built == F.frame ? vt_get(H.depth) : NULL;
    if (!vd) { printf("nvn_vk_rt: WT_RT_CMD depth: no depth this frame\n"); return; }
    VMem dm; VkBuffer db = vbuf_new((uint64_t)vd->w * vd->h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm);
    VkBufferImageCopy c; memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)vd->w; c.imageExtent.height = (uint32_t)vd->h; c.imageExtent.depth = 1;
    pass_end(); cmd_begin();
    vt_layout(vd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(R.cmd, vd->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db, 1, &c);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    cmd_wait_all();
    char tp[320]; snprintf(tp, sizeof tp, "%s.txt", path);
    FILE *f = fopen(path, "wb"), *t = fopen(tp, "w");
    if (f) { fwrite(dm.map, 4, (size_t)vd->w * vd->h, f); fclose(f); }
    if (t) { fprintf(t, "%d %d %s\n", vd->w, vd->h, vd->fmt == VK_FORMAT_D24_UNORM_S8_UINT ? "d24" : "f32"); for (int i = 0; i < 64; i++) fprintf(t, "%.9g%c", (double)H.cam.m[i], i % 16 == 15 ? '\n' : ' '); fclose(t); }
    vkDestroyBuffer(V.device, db, NULL); vmem_free(dm);
    cmd_begin();
}
/* [witchtime] F8 / WT_RT_CMD "snap [dir]": what the light page (tools/rt-light-editor) needs of this view, into <data>/rt_snap
 * (WT_RT_SNAP_DIR): snap_<frame>.depth (+ .depth.txt), .c5 (the materials' constant block of this frame, raw), .bmp (the
 * presented picture) and .json, written last, once the picture's thread is done, so a page that sees the JSON finds the
 * other files complete. Waits up to 120 frames for a traced frame with a material draw (none in menus and movies). */
static struct { int want, wait, split; char dir[MAX_PATH], stem[MAX_PATH + 32], js[20000]; } g_rt_snap;
static void rt_snap_ask(const char *dir) {
    const char *e = getenv("WT_RT_SNAP_DIR");
    if (g_rt_snap.want || g_rt_snap.wait) { printf("nvn_vk_rt: snapshot: the last one is still being written\n"); return; }
    if (dir && dir[0]) snprintf(g_rt_snap.dir, sizeof g_rt_snap.dir, "%s", dir);
    else if (e && e[0]) snprintf(g_rt_snap.dir, sizeof g_rt_snap.dir, "%s", e);
    else gfx_config_file(g_rt_snap.dir, "..\\rt_snap");      /* next to config\ */
    CreateDirectoryA(g_rt_snap.dir, NULL);
    g_rt_snap.want = 120;
}
static int rt_json_str(char *o, size_t n, const char *s) {      /* a JSON string: quotes, \ and control characters escaped */
    size_t k = 0;
    if (n < 3) return 0;
    o[k++] = '"';
    for (; *s && k + 8 < n; s++) {
        if (*s == '"' || *s == '\\') { o[k++] = '\\'; o[k++] = *s; }
        else if ((unsigned char)*s < 0x20) k += (size_t)snprintf(o + k, n - k, "\\u%04x", (unsigned char)*s);
        else o[k++] = *s;
    }
    o[k++] = '"'; o[k] = 0;
    return (int)k;
}
static void rt_snap_tick(void) {
    char p[MAX_PATH + 48], q[MAX_PATH * 2 + 8];
    if (g_rt_snap.want) {
        VTex *vd = H.depth && !H.depth->dead && H.built == F.frame ? vt_get(H.depth) : NULL;
        if (!vd || H.c5_frame != F.frame) {
            if (!--g_rt_snap.want) printf("nvn_vk_rt: snapshot: not taken, %s for 120 frames\n", !vd ? "no traced frame (a menu, a movie, or ray tracing off)" : "no material draw (the game's constants)");
            return;
        }
        g_rt_snap.want = 0;
        const char *base = "snap_";
        snprintf(g_rt_snap.stem, sizeof g_rt_snap.stem, "%s/%s%06lld", g_rt_snap.dir, base, (long long)F.frame);
        snprintf(p, sizeof p, "%s.depth", g_rt_snap.stem); rt_depth_dump(p);
        snprintf(p, sizeof p, "%s.c5", g_rt_snap.stem);
        FILE *f = fopen(p, "wb");
        if (f) { fwrite(H.c5, 4, (size_t)H.c5_n, f); fclose(f); }
        snprintf(g_rt_shot, sizeof g_rt_shot, "%s.bmp", g_rt_snap.stem);      /* saved by the next present (vk_present2), on the picture thread */
        uint32_t area[2] = {0, 0}; int have = game_rt_area(area), sun = H.sun_colf == F.frame;
        char *js = g_rt_snap.js; size_t cap = sizeof g_rt_snap.js; int n = 0;
#define J(...) (n += snprintf((size_t)n < cap ? js + n : NULL, (size_t)n < cap ? cap - (size_t)n : 0, __VA_ARGS__))
        J("{\n \"version\": 1,\n \"game\": \"witch-time\",\n \"frame\": %lld,\n", (long long)F.frame);
        if (have) J(" \"phase\": %u, \"subphase_hash\": %u, \"subphase\": null,\n", area[0], area[1]);
        else J(" \"phase\": null, \"subphase_hash\": null, \"subphase\": null,\n");
        J(" \"up\": \"%s\",\n \"camera\": [", GAME_RT_Z_UP ? "z" : "y");
        for (int i = 0; i < 64; i++) J("%s%.9g", i ? (i % 16 ? ", " : ",\n  ") : "\n  ", (double)H.cam.m[i]);
        J("],\n");
        g_rt_snap.split = n;                       /* "screen" goes here once the picture is written (its size) */
        J(" \"depth\": {\"file\": \"%s%06lld.depth\", \"w\": %d, \"h\": %d, \"format\": \"%s\"},\n", base, (long long)F.frame, vd->w, vd->h, vd->fmt == VK_FORMAT_D24_UNORM_S8_UINT ? "d24" : "f32");
        if (sun) J(" \"sun\": {\"colour\": [%.9g, %.9g, %.9g], \"dir\": [%.9g, %.9g, %.9g], \"density\": %.9g},\n", (double)H.sun_col[0], (double)H.sun_col[1], (double)H.sun_col[2],
                   (double)H.sun_wdir[0], (double)H.sun_wdir[1], (double)H.sun_wdir[2], (double)H.sun_dens);
        else J(" \"sun\": null,\n");
        J(" \"c5\": \"%s%06lld.c5\",\n \"rooms_active\": [", base, (long long)F.frame);
        for (int k = 0, c = 0; k < g_rt_nroom; k++) if (g_rt_room[k].lit == F.frame) { rt_json_str(q, sizeof q, g_rt_room[k].name); J("%s%s", c++ ? ", " : "", q); }
        rt_json_str(q, sizeof q, g_rt_path);
        J("],\n \"mode\": %d,\n \"lights_file\": %s\n}\n", rt_mode(), q);
#undef J
        if ((size_t)n >= cap) { printf("nvn_vk_rt: snapshot: the JSON does not fit (%d rooms lit)\n", g_rt_nroom); return; }
        g_rt_snap.wait = 600;
        return;
    }
    if (!g_rt_snap.wait) return;
    if ((g_rt_shot[0] || g_bmp_pending) && --g_rt_snap.wait) return;      /* the picture: taken at the next present, written by its thread */
    int w = 0, h = 0;
    snprintf(p, sizeof p, "%s.bmp", g_rt_snap.stem);
    FILE *f = g_rt_snap.wait ? fopen(p, "rb") : NULL;
    uint8_t hd[26];
    if (f) { if (fread(hd, 1, 26, f) == 26 && hd[0] == 'B' && hd[1] == 'M') { memcpy(&w, hd + 18, 4); memcpy(&h, hd + 22, 4); } fclose(f); }
    g_rt_snap.wait = 0;
    snprintf(p, sizeof p, "%s.json", g_rt_snap.stem);
    if (!(f = fopen(p, "w"))) { printf("nvn_vk_rt: snapshot: cannot write %s\n", p); return; }
    fwrite(g_rt_snap.js, 1, (size_t)g_rt_snap.split, f);
    if (w > 0) fprintf(f, " \"screen\": {\"file\": \"%s.bmp\", \"w\": %d, \"h\": %d},\n", strrchr(g_rt_snap.stem, '/') + 1, w, h < 0 ? -h : h);
    else fprintf(f, " \"screen\": null,\n");
    fputs(g_rt_snap.js + g_rt_snap.split, f);
    fclose(f);
    printf("nvn_vk_rt: snapshot: %s%s\n", p, w > 0 ? "" : " (no picture: it was not saved)"); fflush(stdout);
}
static void rt_cmd(void) {
    static const char *path; static int looked;
    if (!looked) { looked = 1; path = getenv("WT_RT_CMD"); }
    FILE *f = path ? fopen(path, "r") : NULL;
    if (!f) return;
    char buf[2048], a[300]; float v;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (!n) return;
    buf[n] = 0;
    if ((f = fopen(path, "w"))) fclose(f);
    for (char *l = buf, *e; *l; l = e) {
        if ((e = strchr(l, '\n'))) *e++ = 0; else e = l + strlen(l);
        if (sscanf(l, "bake %f", &v) == 1) { g_rt_bake = v > 0.0f ? v : 0.0f; g_rt_bake_gen++; }
        else if (!strcmp(l, "reload")) rt_rooms_reload();
        else if (!strcmp(l, "snap")) rt_snap_ask(NULL);
        else if (sscanf(l, "snap %299s", a) == 1) rt_snap_ask(a);
        else if (sscanf(l, "shot %299s", a) == 1) snprintf(g_rt_shot, sizeof g_rt_shot, "%s", a);
        else if (!strcmp(l, "log")) rt_lamp_log();
        else if (sscanf(l, "depth %299s", a) == 1) rt_depth_dump(a);
        else if (!*l) continue;
        printf("nvn_vk_rt: WT_RT_CMD: %s\n", l);
    }
    fflush(stdout);
}

static void rt_present(void) {                     /* a frame ends (before fsr_present counts it) */
    H.lights = H.lights_frame; H.lights_frame = 0;
    if (rt_on()) {
        static char name[96];
        rt_mode();
        if (InterlockedExchange(&pcmenu_rt_key, 0)) g_rt_mode = g_rt_mode == 28 ? 15 : g_rt_mode == 15 ? 1 : g_rt_mode == 1 ? 2 : g_rt_mode == 2 ? 4 : g_rt_mode == 4 ? (GAME_RT_FORWARD ? 0 : 12) : g_rt_mode == 12 ? 0 : 28;
        else if (name[0]) goto named;
        if (g_rt_mode & 16) snprintf(name, sizeof name, " - ray tracing: path tracing");
        else snprintf(name, sizeof name, " - ray tracing:%s%s%s%s%s", g_rt_mode & 1 ? " occlusion" : "", g_rt_mode & 2 ? " shadows" : "", g_rt_mode & 4 ? " bounce light" : "", (g_rt_mode & 12) == 12 && !GAME_RT_FORWARD ? " reflections" : "", g_rt_mode & 7 ? "" : " OFF");      /* [witchtime] forward: no reflections (no roughness on the screen) */
        printf("nvn_vk_rt: frame %lld:%s\n", (long long)F.frame, name + 2); fflush(stdout);
        named: display_title_note = name;
        rt_edit();
        rt_cmd();
        rt_lights_watch();                         /* [witchtime] the light page saved the file */
        rt_snap_tick();
        {   /* [witchtime] TEST ONLY: WT_RT_ALT=<n> with WT_RT_PAIRS=<dir>: the last frame of an "on" block and the first of the "off"
             * one after it, every WT_RT_PAIRS_EVERY (10) blocks: before / after pictures one frame apart (vk_present2 saves g_rt_shot) */
            static const char *pd; static int looked, every;
            if (!looked) { looked = 1; pd = getenv("WT_RT_PAIRS"); every = (int)rt_env("WT_RT_PAIRS_EVERY", 10.0f); if (every < 1) every = 1; }
            LONG64 per = 2 * (LONG64)g_rt_alt, ph = per > 0 ? F.frame % per : -1;
            if (pd && per > 0 && (F.frame / per) % every == 0 && (ph == g_rt_alt - 1 || ph == g_rt_alt))
                snprintf(g_rt_shot, sizeof g_rt_shot, "%s/f%06lld_%s.bmp", pd, (long long)(ph == g_rt_alt ? F.frame - 1 : F.frame), ph == g_rt_alt ? "off" : "on");
        }
    }
    if (rt_on() && H.ok == 1 && F.frame % 600 == 599) {
        printf("nvn_vk_rt: shadows: %d lights traced last frame, %d light stages take the mask, %d light draws without a known light in the window; casters: %d shadow maps' in the top level, %u triangles\n", H.lights, H.marked, H.nolight, H.casters, H.cast_tris); H.nolight = 0;
        printf("nvn_vk_rt: %lld runs in %lld frames; last frame %d draws, %u triangles (static %u [%d draws], dyn %u; cache hits %lld misses %lld upgrades %lld); capture pipelines %d (%d stages cannot be captured); draws left out %lld, over the buffer %lld, frames kept for a ring wrap %lld\n",
               (long long)H.runs, (long long)F.frame + 1, H.main.n, H.main.verts / 3, H.st.valid ? H.st.verts / 3 : 0u, H.st.valid ? H.st.n : 0, H.b_cnt[0] + H.b_cnt[1], (long long)H.st.hits, (long long)H.st.misses, (long long)H.st.upgrades, H.pipes, H.bad, (long long)H.left_out, (long long)H.over, (long long)H.stale);
        H.left_out = H.over = 0;
        if (GAME_RT_FORWARD) printf("nvn_vk_rt: materials' texture coordinates: %lld draws captured, %lld vertices, the pool %u of %u vertices used (%lld starts over); alpha-tested pre-pass draws %lld\n",
                                    (long long)H.uv_draws, (long long)H.uv_verts, H.uvp_used, RT_UVP_VERTS, (long long)H.uv_resets, (long long)H.cut_draws);
    }
}
static void rt_shutdown(void) {                    /* the GPU is idle (its images went with g_vtex_all) */
    if (H.ok != 1) return;
    for (int i = 0; i < 4096; i++) if (g_rtp[i].p) vkDestroyPipeline(V.device, g_rtp[i].p, NULL);
    memset(g_rtp, 0, sizeof g_rtp);
    if (H.tlas) rt_DestroyAs(V.device, H.tlas, NULL);
    if (H.geo.as) rt_DestroyAs(V.device, H.geo.as, NULL);
    for (int i = 0; i < 2; i++) { if (H.bvis[i].as) rt_DestroyAs(V.device, H.bvis[i].as, NULL); rt_buf_free(&H.bvis[i].as_buf); }
    if (H.bback.as) rt_DestroyAs(V.device, H.bback.as, NULL); rt_buf_free(&H.bback.as_buf);
    for (int i = 0; i < 2; i++) { if (H.st.bvis[i].as) rt_DestroyAs(V.device, H.st.bvis[i].as, NULL); rt_buf_free(&H.st.bvis[i].as_buf); }
    if (H.st.bback.as) rt_DestroyAs(V.device, H.st.bback.as, NULL); rt_buf_free(&H.st.bback.as_buf);
    for (int i = 0; i < 64; i++) { if (g_rtl[i].geo.as) rt_DestroyAs(V.device, g_rtl[i].geo.as, NULL); rt_buf_free(&g_rtl[i].geo.vb); rt_buf_free(&g_rtl[i].geo.as_buf); }
    memset(g_rtl, 0, sizeof g_rtl);
    rt_buf_free(&H.geo.vb); rt_buf_free(&H.geo.as_buf); rt_buf_free(&H.pos_vis); rt_buf_free(&H.pos_back); rt_buf_free(&H.st.pos_vis); rt_buf_free(&H.st.pos_back); rt_buf_free(&H.em_buf); rt_buf_free(&H.tlas_buf); rt_buf_free(&H.scratch); rt_buf_free(&H.inst);
    for (int p = 0; p < RT_PIPES; p++) vkDestroyPipeline(V.device, H.pipe[p], NULL);
    vkDestroyPipelineLayout(V.device, H.pl, NULL); vkDestroyPipelineLayout(V.device, H.cap_pl, NULL); vkDestroyPipelineLayout(V.device, H.split_pl, NULL);
    vkDestroyDescriptorSetLayout(V.device, H.dl, NULL); vkDestroyDescriptorSetLayout(V.device, H.cap_dl, NULL); vkDestroyDescriptorSetLayout(V.device, H.split_dl, NULL);
    vkDestroySampler(V.device, H.smp, NULL); vkDestroySampler(V.device, H.lin, NULL); vkDestroySampler(V.device, H.rep, NULL);
    vkDestroyDescriptorPool(V.device, H.mpool, NULL); vkDestroyDescriptorSetLayout(V.device, H.mdl, NULL);
    free(H.main.d); free(H.cast.d); free(H.cap_off); free(H.cap_ord);
    memset(&H, 0, sizeof H);
}
