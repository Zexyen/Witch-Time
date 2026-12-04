/* [witchtime] Bayonetta 3's hooks for hardware ray tracing / path tracing (included by runtime/nvn_vk_rt.c).
 *
 * Affogato's hook header, filled in for B3. B3 is a FORWARD renderer, not a deferred one like Luigi's Mansion 3:
 *   depth pre-pass (D24S8 0x35, no colour, direct draws: c3 camera + c14 bone palette in the vertex stage)
 *   -> linear depth, tile light culling, two sun shadow cascades (2048x2048 D16, c8), the screen-space sun shadow (RG8)
 *   -> sky and opaque materials into colour A (B10G11R11 or RGBA16F; indirect draws whose count the GPU writes)
 *   -> ONE full-screen FilterShaderResolveWithHalf draw (stage_fx FX_RESOLVE) that reads A and writes colour B
 *   -> transparents and effects into B.
 * There is no G-buffer, no occlusion image and no light image, so GAME_RT_FORWARD switches nvn_vk_rt.c to its forward path:
 * the normal is rebuilt from the depth, and occlusion and bounce light are composed into A right before the resolve draw
 * (rt_forward), under the fog and never on particles, glass or the HUD. The camera is the pre-pass's c3 (rt_cam_from_c3).
 * Facts and evidence: docs/STATUS.md "Ray tracing and path tracing". */

#define GAME_RT_FORWARD 1                          /* forward path in nvn_vk_rt.c (rt_forward) */
#define GAME_RT_MATERIAL_PATCH 1                   /* path tracing through the materials: our light replaces their diffuse sky and lightmap */
#include "nvn_vk_game_rt_patch.h"                  /* game_rt_material_patch (checked offline by tools/ptcheck.c) */
#define GAME_RT_CASTER_VP_UBO 5                    /* a shadow caster's light view-projection: c8 (R.ubo[0][5]) */
#define GAME_RT_CASTER_VP_ROWS 1                   /* stored by rows: gl_Position.x = dot(c8[0..3], (world, 1)) (the casters' vertex stages) */
#define GAME_RT_SIG_C3 0                           /* c3 holds only the camera (no model matrix): not part of a static draw's signature */

/* GLSL sampler type for the "normal G-buffer" (binding 6 in k_rt_head): here the scene's depth itself. */
#define GAME_RT_GBUF_SAMPLER_TYPE "sampler2D"

/* GLSL body of `vec3 rt_decode_normal(vec2 uv)`: a view-space normal from the depth in `gb`, the smaller step on each axis
 * (no normal across an edge, as issue 348's occlusion), facing the camera. u.pr / u.ab: the projection terms of k_rt_head. */
#define GAME_RT_DECODE_NORMAL_GLSL \
    "vec2 s = 1.0 / vec2(textureSize(gb, 0)); vec2 o[5] = vec2[5](uv, uv - vec2(s.x, 0.0), uv + vec2(s.x, 0.0), uv - vec2(0.0, s.y), uv + vec2(0.0, s.y)); vec3 q[5];" \
    " for (int i = 0; i < 5; i++) { float d = textureLod(gb, o[i], 0.0).r; q[i] = vec3((o[i].x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - o[i].y * 2.0 + u.pr.w) / u.pr.y, -1.0) * (u.ab.y / (u.ab.x + d)); }" \
    " vec3 l = q[0] - q[1], r = q[2] - q[0], t = q[0] - q[3], b = q[4] - q[0];" \
    " vec3 n = cross(abs(l.z) < abs(r.z) ? l : r, abs(t.z) < abs(b.z) ? t : b); float nl = length(n);" \
    " if (!(nl > 0.0)) return -normalize(q[0]); n /= nl; return dot(n, q[0]) > 0.0 ? -n : n;"

/* The alpha-tested (B) and dithered (D) ZMap pre-pass stages write UV0 x c4[0..1] to out_attr1.xy; the others write none. */
#define GAME_RT_VS_UV_ATTR 1
/* The opaque materials' vertex stages (VS_PBS_*) write (UV0 x c4[0..1], UV1) to out_attr0: captured once per mesh (rt_uv_flush) for the
 * pre-pass's triangles of the same mesh. The scroll (c6[0..1], added in the pixel stage) is left out. */
#define GAME_RT_MAT_UV_ATTR 0
/* alpha-tested pre-pass draws (ZMap_PS_B*: discard where unit 0's alpha < c1[0]) are traced through that texture's alpha (0.5) */
#define GAME_RT_CUTOUT 1

#define GAME_RT_PROBE_ATTR 12                      /* unused (no baked-light displacement on B3) */
#define GAME_RT_Z_UP 0                             /* Y up */

static int rt_mat_add_tex(Tex *t);
static int rt_recover_model_ubo0(const float *cm, int32_t mq[12]);
static float rt_shadow_near_d(Tex *sm);
static int fsr_scene_depth(void);                  /* nvn_vk_fsr.c: the depth image has the scene's 16:9 size */

/* the sun's cascades: a 2048x2048 D16 target, two 1024 viewports side by side, re-drawn every frame, the light's
 * view-projection in c8 (vertex stage; c7[7] is a per-object depth bias, ignored) */
static int game_rt_is_shadow_map(Tex *depth) { return depth && !depth->dead && depth->b.format == 0x32 && depth->b.width == 2048 && depth->b.height == 2048; }

/* 1: a draw of the scene's depth pre-pass (depth write is checked by rt_wants): no colour, the scene's D24S8 depth, and a
 * perspective camera in c3; menus' small depths fail fsr_scene_depth. 2: a sun shadow caster (both cascades: off-screen casters
 * for the sun's shadow rays), with shadows or path tracing on. */
static int game_rt_draw_kind(VStage *fs, int mode) {
    (void)fs;
    const Range *u = &R.ubo[0][0];
    if (!R.ncol && (mode & 18) && game_rt_is_shadow_map(R.depth.tex) && R.ubo[0][5].addr && R.ubo[0][5].size >= 64) return 2;
    if (R.ncol || !R.depth.tex || R.depth.tex->b.format != 0x35 || !fsr_scene_depth() || !u->addr || u->size < 256) return 0;
    const float *q = (const float *)P(u->addr);
    return q[28] == 0.0f && q[29] == 0.0f && q[30] < -0.5f && q[31] == 0.0f ? 1 : 0;
}

/* the alpha test's texture of a pre-pass draw: a 2D texture its fragment stage samples at unit 0 (the plain ZMap stages sample none) */
static Tex *game_rt_cutout_tex(VStage *fs) {
    for (int i = 0; fs && i < fs->nsmp; i++) {
        if (fs->smp[i].unit || fs->smp[i].shadow || fs->smp[i].dim != DIM_2D) continue;
        Tex *t = NULL; View v; SamplerParams sp;
        if ((tex_lookup(1, 0, &t, &v, &sp) & 1) && t && !t->dead && t->b.width >= 4 && t->b.height >= 4 && target_dim(t->b.target) == DIM_2D) return t;
    }
    return NULL;
}

/* no G-buffer: the depth stands in for it (GAME_RT_DECODE_NORMAL_GLSL) */
static Tex *game_rt_gbuf_tex(void) { return R.depth.tex; }

/* c3 is only the camera; the model is in c14, whose contents the signature hashes (rt_record). No model to give. */
static int game_rt_static_model(const float *cm, int32_t mq[12]) { (void)cm; memset(mq, 0, 12 * sizeof mq[0]); return 1; }

/* deferred-only hooks: B3 has none of these passes */
static int game_rt_is_shadow_copy(VStage *fs, Tex *col0, Tex **out_src) { (void)fs; (void)col0; (void)out_src; return 0; }
static Tex *game_rt_shadow_map_tex(VStage *fs) { (void)fs; return NULL; }
static Tex *game_rt_find_ao_target(VStage *fs, Tex *col0, Tex *depth) { (void)fs; (void)col0; (void)depth; return NULL; }
static int game_rt_is_light_target(Tex *col0) { (void)col0; return 0; }
static int game_rt_parse_light(VStage *fs, float *l) { (void)fs; (void)l; return 0; }
/* an opaque material draw into the scene (forward: game_rt_is_scene_draw already holds): no blending */
static int game_rt_is_material_draw(VStage *fs, Tex *col0) { (void)fs; (void)col0; return !R.blend_on; }
static int game_rt_material_bake_kind(VStage *fs) { (void)fs; return 0; }
/* the base colour: unit 0, a 2D texture in an sRGB format (Luigi's Mansion 3's rule). Of the 145 unit-0 textures in the Chapter 1
 * water ride's opaque pass, 52 are RGBA8 (0x25): masks and normal maps of other material families, which gave Bayonetta's suit
 * green and cyan bounce light. Unit 0 as 3D is Vanish's noise. */
static Tex *game_rt_material_albedo(VStage *fs) {
    /* not the base colour: Hair, Bayo and HMSkin stages (all 380 of them read c12, which offsets their unit 0: Bayonetta's hair-suit
     * came out green; no Pbs, Skin2x, Sand, Fbr or Wtr stage reads c12), and constant-colour materials (c4[1] != 0: c4[16..18] is used) */
    if (fs->cbufs >> 12 & 1) return NULL;
    {   const Range *c4 = &R.ubo[1][1];
        if (c4->addr && c4->size >= 8 && ((const float *)P(c4->addr))[1] != 0.0f) return NULL; }
    for (int i = 0; i < fs->nsmp; i++) {
        if (fs->smp[i].unit || fs->smp[i].shadow || fs->smp[i].dim != DIM_2D) continue;
        Tex *t = NULL; View v; SamplerParams sp;
        if ((tex_lookup(1, 0, &t, &v, &sp) & 1) && t && !t->dead && t->b.width >= 8 && t->b.height >= 8 && target_dim(t->b.target) == DIM_2D) {
            int f = t->b.format;
            return f == 0x37 || f == 0x38 || (f >= 0x45 && f <= 0x48) || f == 0x4e || (f >= 0x87 && f <= 0x94) || f == 0x9b || f == 0x9c ? t : NULL;
        }
    }
    return NULL;
}
static int game_rt_is_gi_target(Tex *lt, Tex *depth) { (void)lt; (void)depth; return 0; }
static int game_rt_is_refl_target(Tex *st, Tex *lt) { (void)st; (void)lt; return 0; }

/* ---- forward path (GAME_RT_FORWARD) */

/* a draw into the scene's opaque colour: one HDR colour target of the depth's size, with the pre-pass's depth (sky, materials) */
static int game_rt_is_scene_draw(Tex *col0, Tex *depth) {
    VTex *vc = col0 && !col0->dead ? col0->vk : NULL;
    return R.ncol == 1 && vc && depth && R.depth.tex == depth && col0->b.width == depth->b.width && col0->b.height == depth->b.height && fsr_hdr(vc) && vc->samples == 1;
}
/* the sun's screen-space shadow: shadowreceiver_lv0..4 and the inset ones write .x = the sun's visibility into an RG8 image
 * of the scene's size, which every opaque material samples at unit 11 */
static int game_rt_is_sun_receiver(VStage *fs) { (void)fs; return R.prog[1] && stage_fx(&R.prog[1]->st[1]) == FX_SUNRECV && R.col[0].tex && R.col[0].tex->b.format == 0xd; }
/* towards the sun in view space: the receiver's fragment c13 holds the cascades' view-to-light matrices at [132..147] (rows,
 * orthographic): row 2 is the light's depth axis. Its sign is taken so the sun is above the horizon (world Y up); cam: c3. */
static int game_rt_sun_dir(const float *cam, float *d) {
    const Range *u = &R.ubo[1][10];
    if (!u->addr || u->size < 148 * 4) return 0;
    const float *c = (const float *)P(u->addr) + 140;
    float l = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (!(l > 1e-8f && l < 1e8f)) return 0;
    for (int i = 0; i < 3; i++) d[i] = -c[i] / l;
    if (cam[52] * d[0] + cam[53] * d[1] + cam[54] * d[2] < 0.0f) for (int i = 0; i < 3; i++) d[i] = -d[i];
    return 1;
}
/* how dark the game makes the sun's shadow: shadowreceiver_lv* writes .x = 1 - pcf x dot(c13[260..263], the cascade's weights),
 * so a fully shadowed pixel keeps 1 - density (the materials then add c5[31]); the largest of the four */
static float game_rt_sun_density(void) {
    const Range *u = &R.ubo[1][10];
    if (!u->addr || u->size < 264 * 4) return 1.0f;
    const float *c = (const float *)P(u->addr) + 260;
    float d = 0.0f;
    for (int i = 0; i < 4; i++) if (c[i] > d && c[i] <= 1.0f) d = c[i];
    return d > 0.0f ? d : 1.0f;
}
/* the sun's colour and its world direction (towards it) at an opaque material draw: fragment c5 (R.ubo[1][2]) [0..2] and [4..6].
 * WT_RT_LAMPLOG=1 prints the block's first and 72.. floats every 600 frames (both are read as the direct light's colour by
 * different material families). */
static int game_rt_sun_colour(float *rgb, float *wdir) {
    const Range *u = &R.ubo[1][2];
    if (!u->addr || u->size < 84 * 4) return 0;
    const float *c = (const float *)P(u->addr);
    {   static LONG64 said = -1;
        if (F.frame % 600 == 0 && said != F.frame && getenv("WT_RT_LAMPLOG")) { said = F.frame;
            printf("nvn_vk_rt: TEST: c5 at frame %lld: [0..7] %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g [72..83] %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g\n", (long long)F.frame,
                   c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[72], c[73], c[74], c[75], c[76], c[77], c[78], c[79], c[80], c[81], c[82], c[83]); }
    }
    for (int i = 0; i < 3; i++) if (!(c[i] >= 0.0f && c[i] < 1e5f)) return 0;
    if (c[0] + c[1] + c[2] <= 0.0f) return 0;
    memcpy(rgb, c, 12);
    {   float l = sqrtf(c[4] * c[4] + c[5] * c[5] + c[6] * c[6]);
        if (l > 0.5f && l < 2.0f) for (int i = 0; i < 3; i++) wdir[i] = c[4 + i] / l; else wdir[0] = wdir[1] = wdir[2] = 0.0f; }
    return 1;
}
/* ---- the game's own lights: fragment c5 of an opaque material (R.ubo[1][2], 0xa00 bytes), c5[67] records of 64 bytes from
 * byte 0x190 (at most 32: the culling clamps to 32 and the tile mask is one u32). World space; colours fp16 in the sun's units
 * (the materials multiply by c1[8] = 1/pi, as the sun). Record words w0..w15 (.lo/.hi: the u32's low/high fp16):
 *   w0 .lo R, bits 16..19 type (0 sphere, 1 spot, 2 capsule, 3 box, 4 projector, 5 directional, 6 off); w1 .lo G; w2 .lo B,
 *   .hi light channel; w3 .lo falloff start S; w4..w6 f32 position; w7 f32 sphere range R / spot cos outer / capsule R /
 *   box M[2][2] / projector near fade; w8..w11 .hi axis / segment / box rows / projector, .lo spot range, 1/(dist scale), cone
 *   width, capsule R/S at the end. Falloffs as the game's (b3_lamp in k_rt_head): a quadratic window, no inverse square.
 * Packed as RT_LF lamps in VIEW space (m = H.cam.m): [0..2] point, [3] reach, [4..6] axis / segment, [7] S, [8..10] colour / pi,
 * [11] spot cos outer, [12] spot 1 / cone width, [14] capsule R at start, [15] shadow bias (shadow rays: the game has none),
 * [16] spot 1 / w9.lo, [17] capsule seg.seg, [18] capsule R at end, [19] capsule S at end, [20] B3 kind (1 sphere, 2 spot,
 * 3 capsule, 4 box, 5 projector), [21] box / projector edge S, [22] channel, [24..39] box rows / projector clip-from-view.
 * Type 5 takes lamp_eval's directional form. Decode from docs/STATUS.md "Ray tracing and path tracing"; c5[67] as the count is
 * read from the materials' loop gate (0u < c5[67u]), checked live with WT_RT_LAMPLOG. */
#define B3H(w) half_to_f32((uint16_t)((w) >> 16))
#define B3L(w) half_to_f32((uint16_t)(w))
static int game_rt_lamps(const float *c5, int n_floats, const float *m, float (*lamps)[RT_LF], int max, int *types) {
    const uint32_t *u = (const uint32_t *)c5;
    if (n_floats < 101) return 0;
    int cnt = u[67] > 32 ? 32 : (int)u[67], n = 0;
    if (100 + 16 * cnt > n_floats) cnt = (n_floats - 100) / 16;
    for (int i = 0; i < cnt && n < max; i++) {
        const uint32_t *w = u + 100 + 16 * i; const float *f = (const float *)w;
        int type = (int)(w[0] >> 16 & 15);
        float col[3] = {B3L(w[0]), B3L(w[1]), B3L(w[2])}, p[3] = {f[4], f[5], f[6]};
        float ax[3] = {B3H(w[8]), B3H(w[9]), B3H(w[10])};
        if (types) types[type]++;
        if (type == 6 || !(col[0] + col[1] + col[2] > 0.0f) || !(col[0] + col[1] + col[2] < 1e5f) || !(fabsf(p[0]) + fabsf(p[1]) + fabsf(p[2]) < 1e6f)) continue;
        float *l = lamps[n]; memset(l, 0, RT_LF * 4);
        for (int j = 0; j < 3; j++) {
            l[j] = m[j * 4] * p[0] + m[j * 4 + 1] * p[1] + m[j * 4 + 2] * p[2] + m[j * 4 + 3];
            l[4 + j] = m[j * 4] * ax[0] + m[j * 4 + 1] * ax[1] + m[j * 4 + 2] * ax[2];
            l[8 + j] = col[j] * 0.31830989f;
        }
        l[15] = 0.05f; l[22] = (float)(w[2] >> 16);
        if (type == 5) {                           /* directional: the cutscenes' character key / fill lights (Chapter 2: 250 and 100, one
                                                      * at a time); they would light the whole world's bounce, and the sun is its own lamp */
            if (!getenv("WT_RT_DIRLAMPS")) continue;
            float a = sqrtf(l[4] * l[4] + l[5] * l[5] + l[6] * l[6]);
            if (!(a > 0.5f && a < 2.0f)) continue;
            for (int j = 0; j < 3; j++) l[j] = l[4 + j] / a;
            l[3] = -1000.0f; l[15] = 0.0f; n++; continue;
        }
        if (type == 1) {
            l[3] = B3L(w[8]); l[11] = f[7]; l[12] = 1.0f / B3L(w[10]); l[16] = 1.0f / B3L(w[9]); l[20] = 2;
        } else if (type == 2) {
            l[7] = B3L(w[3]); l[14] = f[7]; l[17] = B3H(w[11]); l[18] = B3L(w[8]); l[19] = B3L(w[9]); l[20] = 3;
            l[3] = fmaxf(l[14], l[18]) + sqrtf(fmaxf(l[17], 0.0f));
        } else if (type == 3) {
            float M[3][3] = {{ax[0], ax[1], ax[2]}, {B3H(w[11]), B3L(w[8]), B3L(w[9])}, {B3L(w[10]), B3L(w[11]), f[7]}}, e = 0.0f;
            for (int k = 0; k < 3; k++) {
                float r2 = 0.0f;
                for (int j = 0; j < 3; j++) { l[24 + 4 * k + j] = M[k][0] * m[j * 4] + M[k][1] * m[j * 4 + 1] + M[k][2] * m[j * 4 + 2]; r2 += M[k][j] * M[k][j]; }
                e += r2 > 0.0f ? 1.0f / r2 : 1e6f;
            }
            l[21] = B3L(w[3]); l[3] = sqrtf(e); l[20] = 4;
        } else if (type == 4) {
            float Mp[4][4];
            for (int r = 0; r < 4; r++) { Mp[r][0] = B3H(w[8 + r]); Mp[r][1] = B3L(w[8 + r]); Mp[r][2] = B3H(w[12 + r]); Mp[r][3] = B3L(w[12 + r]); }
            for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) {
                float s = 0.0f;
                for (int k = 0; k < 4; k++) s += Mp[r][k] * m[48 + k * 4 + c];
                l[24 + c * 4 + r] = s;
            }
            l[7] = f[7]; l[21] = B3L(w[3]); l[3] = 1000.0f; l[20] = 5;
        } else {
            l[3] = f[7]; l[7] = B3L(w[3]); l[20] = 1;
            if (!(l[3] > l[7] && l[3] < 1e4f)) continue;
        }
        if (!(l[3] > 0.0f && l[3] <= 1e4f)) continue;
        n++;
    }
    return n;
}

/* the draw that reads the finished opaque scene: rt_forward composes into it first */
static int game_rt_is_composite(VStage *fs) { (void)fs; return R.prog[1] && stage_fx(&R.prog[1]->st[1]) == FX_RESOLVE; }

/* config/rt_lights.txt's area= (nvn_vk_rt.c rt_rooms_add): the phase and its sub-phase's hash (crc32 of the name & 0x7fffffff),
 * read from the game's memory where the training mod reads them (game_shim_eh.c). Aligned u32s on the render thread: at worst
 * a frame late at a phase change. */
#include "training_mod.h"
#define GAME_RT_AREA 1
static int game_rt_area(uint32_t a[2]) { a[0] = *(volatile uint32_t *)(uintptr_t)WT_ADDR_PHASE; a[1] = *(volatile uint32_t *)(uintptr_t)(WT_ADDR_PHASE + 4); return 1; }
