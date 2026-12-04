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
/* the draw that reads the finished opaque scene: rt_forward composes into it first */
static int game_rt_is_composite(VStage *fs) { (void)fs; return R.prog[1] && stage_fx(&R.prog[1]->st[1]) == FX_RESOLVE; }
