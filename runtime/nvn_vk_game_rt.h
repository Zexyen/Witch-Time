/* Game-specific hardware ray tracing / path tracing hooks (included by runtime/nvn_vk_rt.c).
 *
 * A deferred-rendered game fills these in to tell runtime/nvn_vk_rt.c how to recognize its
 * pre-pass, G-buffer normals, shadow maps, ambient occlusion target, deferred light draws,
 * material draws, albedo textures, and baked-lighting inputs.
 *
 * The camera is not a hook: nvn_vk_rt.c takes it from the pre-pass draw's c3 block (rt_cam_from_c3).
 *
 * [witchtime] This is the inert stand-in (as Affogato's games/standin): it recognizes none of Bayonetta 3's
 * passes, so ray tracing stays off in effect until these hooks are filled in for it. */

/* GLSL sampler type for the normal G-buffer (binding 6 in k_rt_head): e.g. "usampler2D" or "sampler2D". */
#define GAME_RT_GBUF_SAMPLER_TYPE "sampler2D"

/* GLSL body of `vec3 rt_decode_normal(vec2 uv)` decoding a view-space unit normal from `gb`. */
#define GAME_RT_DECODE_NORMAL_GLSL "return normalize(textureLod(gb, uv, 0.0).xyz * 2.0 - 1.0);"

/* Vertex-stage output attribute carrying primary material UVs for XFB capture (-1 = none).
 * Example: 9 for games whose vertex stages emit primary UVs in out_attr9.xy. */
#define GAME_RT_VS_UV_ATTR (-1)

/* Fragment input attribute carrying baked vertex light probes (used when game_rt_material_bake_kind returns 2). */
#define GAME_RT_PROBE_ATTR 12

/* 1 if the game's world coordinates are Z-up (F7 light editor movement), 0 for Y-up. */
#define GAME_RT_Z_UP 0

/* Forward declarations of helpers provided by runtime/nvn_vk_rt.c for use inside these hooks. */
static int rt_mat_add_tex(Tex *t);
static int rt_recover_model_ubo0(const float *cm, int32_t mq[12]);
static float rt_shadow_near_d(Tex *sm);

/* Classify a depth-writing draw for XFB geometry capture (called from rt_wants):
 *   1 = scene pre-pass draw (captured into primary view/world-space BLASes)
 *   2 = shadow-map caster draw (captured in world space via inverse of vertex UBO 0)
 *   0 = ignore */
static int game_rt_draw_kind(VStage *fs, int mode) {
    (void)fs; (void)mode;
    return 0;
}

/* Return the normal G-buffer colour target of the current pre-pass draw (latched as H.gbuf). */
static Tex *game_rt_gbuf_tex(void) {
    return NULL;
}

/* Recover a quantized 3x4 world-space Model matrix (in mm) for static BLAS caching.
 * Return 1 if this pre-pass draw has a valid static model transform (call rt_recover_model_ubo0
 * if vertex UBO 0 holds transpose(View * Model)), or 0 to treat the draw as dynamic. */
static int game_rt_static_model(const float *cm, int32_t mq[12]) {
    (void)cm; (void)mq;
    return 0;
}

/* Return 1 if a depth-only pass targeting `depth` is a shadow map (vertex UBO 0 holds light VP). */
static int game_rt_is_shadow_map(Tex *depth) {
    (void)depth;
    return 0;
}

/* Detect a static shadow-map copy pass (col0 receives a copy of a previously rendered shadow map).
 * Return 1 and set *out_src to the source shadow map texture, or 0. */
static int game_rt_is_shadow_copy(VStage *fs, Tex *col0, Tex **out_src) {
    (void)fs; (void)col0; (void)out_src;
    return 0;
}

/* Return the shadow-map texture bound to a shadowed light fragment stage, or NULL. */
static Tex *game_rt_shadow_map_tex(VStage *fs) {
    (void)fs;
    return NULL;
}

/* If this draw is the game's ambient occlusion pass, return its target texture (latched as H.ao). */
static Tex *game_rt_find_ao_target(VStage *fs, Tex *col0, Tex *depth) {
    (void)fs; (void)col0; (void)depth;
    return NULL;
}

/* Return 1 if `col0` has the format of the game's deferred light accumulation targets. */
static int game_rt_is_light_target(Tex *col0) {
    (void)col0;
    return 0;
}

/* Parse a deferred light draw into `l[RT_LF]` (see runtime/nvn_vk_rt.c lamp layout).
 * Use rt_mat_add_tex(t) for ramp/projection textures and rt_shadow_near_d(sm) for shadow near bias.
 * Return 1 if parsed, 0 to skip. */
static int game_rt_parse_light(VStage *fs, float *l) {
    (void)fs; (void)l;
    return 0;
}

/* Return 1 if this draw is a deferred material draw (after AO, writing scene colour with scene depth). */
static int game_rt_is_material_draw(VStage *fs, Tex *col0) {
    (void)fs; (void)col0;
    return 0;
}

/* Classify baked lighting on a material stage so RT GI can displace it:
 *   2            = vertex light probes in in_attr<GAME_RT_PROBE_ATTR>
 *   0x40 + unit  = lightmap texture at sampler `unit` (optional mask at `unit + 1` when WT_RT_BAKE=0)
 *   0            = none */
static int game_rt_material_bake_kind(VStage *fs) {
    (void)fs;
    return 0;
}

/* Return the albedo colour texture bound to a material draw (recorded per mesh for RT bounce colour), or NULL. */
static Tex *game_rt_material_albedo(VStage *fs) {
    (void)fs;
    return NULL;
}

/* Validate the diffuse light target sampled at WT_RT_GI_UNIT and the specular light target at unit 1. */
static int game_rt_is_gi_target(Tex *lt, Tex *depth) {
    return lt && depth && lt->b.width == depth->b.width && game_rt_is_light_target(lt);
}
static int game_rt_is_refl_target(Tex *st, Tex *lt) {
    return st && lt && st != lt && st->b.width == lt->b.width && st->b.height == lt->b.height && game_rt_is_light_target(st);
}
