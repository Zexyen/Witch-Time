/* [witchtime] issue 348, from Moon River #90 (its nvn_vk_ao.c): ambient occlusion = off (the default) | on. The game draws
 * none: shader.dat holds the engine's own chain (saomain.pso and friends), but main never names it. Included at the end of
 * nvn_vk.c after nvn_vk_fsr.c: it uses FSR's scene tracking (F.depth, F.c3) and its helpers (fsr_img, fsr_barrier).
 *
 * Where: a scene frame is the depth pre-pass, the opaque draws into the scene's HDR colour, ONE full-screen draw of
 * FilterShaderResolveWithHalf.pso (stage_fx FX_RESOLVE) that lays the fog buffers over it into a second colour, then the
 * transparent draws into that. fsr_draw calls ao_run right before that draw: under the fog, never on particles, glass or
 * the HUD. A frame without that draw gets no AO. Three compute passes:
 *  - gen, at half size (at most 1080 lines: a third above 2160): GTAO (XeGTAO's form, 2 sides a slice) on the
 *    view positions made from the depth (D3D projection, 0 near, not reversed: L = B / (d + A), c3[26], c3[27]), normals
 *    from the depth (the nearer of each pair of neighbours); out: visibility, the view distance and its slope.
 *    With a temporal upscaler: 2 slices, their angle and steps from a 4 x 4 noise that turns every frame (it averages them).
 *    Without one (off, FSR 1): 6 slices x 8 steps at fixed angles, each of the 12 directions with its own step distances, the
 *    same for every texel and frame: a surface's AO depends on the depth around it only, so nothing crawls or trails;
 *  - blur, at half size, twice (img -> img2 -> img): a depth-aware 5 x 5 average, the neighbours' distances compared with
 *    the centre's plane (its slope);
 *  - apply, at the scene's size: bilinear from the 4 nearest half-size texels, each weighted by how well its depth (and
 *    slope) matches the pixel's, faded out between 60 and 100 m, multiplied into the scene's RGB in place (a storage image).
 * The scene here is linear HDR light before exposure (Moon River's is display-referred), so the visibility goes in as
 * AO_POWER below, not Moon River's 1.5. Radius 1 m by default; ambient_occlusion_strength and _radius (graphics.ini, F1)
 * scale it live. Thickness 3 (gen): no dark halo on the ground or a wall behind a character.
 * WT_AO = 0 | 1 | show (the AO term as the picture) | alt (on and off every 30 frames, an A/B in one run) wins over the option. */

static struct { int ok; VkDescriptorSetLayout dl[3]; VkPipelineLayout pl[3]; VkPipeline pipe[3]; FImg img, img2; LONG64 runs, skipped; } A;      /* ok: 0 not made, 1 ready, -1 failed */

static int ao_want(void) {                         /* 0 off, 1 on, 2 the AO term as the picture */
    static int env = -2;
    if (env == -2) { const char *e = getenv("WT_AO"); env = !e ? -1 : !strcmp(e, "alt") ? 3 : !strcmp(e, "show") ? 2 : atoi(e) != 0; if (e) { printf("nvn_vk_ao: WT_AO=%s\n", e); fflush(stdout); } }
    if (env == 3) return (F.frame / 30) % 2 == 0;
    return env >= 0 ? env : gfx_options()->ambient_occlusion != 0;
}

/* push constants of all passes: pj = P00, P11, P02, P12; ab = A, B, the half size's divisor, the noise's turn (-1: no noise);
 * sz = the scene's w, h, the AO image's w, h; k = radius (m), falloff (m), largest radius (scene pixels), mode;
 * x = strength (0..1, ambient_occlusion_strength), the thickness factor (below), unused */
#define AO_HEAD \
    "#version 450\n#extension GL_EXT_samplerless_texture_functions : require\nlayout(local_size_x = 8, local_size_y = 8) in;\n" \
    "layout(push_constant) uniform PC { vec4 pj; vec4 ab; vec4 sz; vec4 k; vec4 x; } pc;\n" \
    "layout(set = 0, binding = 0) uniform texture2D depth_tex;\n" \
    "float lin(ivec2 f) { f = clamp(f, ivec2(0), ivec2(pc.sz.xy) - 1); return pc.ab.y / min(texelFetch(depth_tex, f, 0).r + pc.ab.x, -1e-7); }\n"
static const char k_ao_gen[] = AO_HEAD
    "layout(set = 0, binding = 1, rgba16f) writeonly uniform image2D ao_out;\n"
    "const float PI = 3.14159265;\n"
    "vec3 vpos(ivec2 f, float L) {\n"           /* row 0 is NDC y = +1 (the viewport is flipped) */
    "  vec2 uv = (vec2(f) + 0.5) / pc.sz.xy;\n  vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);\n"
    "  return vec3((ndc + pc.pj.zw) * L / pc.pj.xy, -L);\n}\n"
    "vec3 tap(ivec2 f) { f = clamp(f, ivec2(0), ivec2(pc.sz.xy) - 1); return vpos(f, lin(f)); }\n"
    "float facos(float x) { float a = abs(x), r = (-0.156583 * a + PI * 0.5) * sqrt(max(1.0 - a, 0.0)); return x >= 0.0 ? r : PI - r; }\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n"
    "  if (p.x >= int(pc.sz.z) || p.y >= int(pc.sz.w)) return;\n"
    "  int dv = int(pc.ab.z);\n  ivec2 f = p * dv;\n"
    "  float L = lin(f);\n"
    "  if (L > 100.0) { imageStore(ao_out, p, vec4(1.0, min(L, 6e4), 0.0, 0.0)); return; }\n"
    "  vec3 c = vpos(f, L);\n"
    "  ivec2 e = ivec2(pc.sz.xy) - 1, ox = ivec2(dv, 0), oy = ivec2(0, dv);\n"      /* at the edges the other side, mirrored: a neighbour clamped onto the centre gives no normal (NaN) */
    "  vec3 l = tap(f.x >= dv ? f - ox : f + ox), r = tap(f.x + dv <= e.x ? f + ox : f - ox), u = tap(f.y >= dv ? f - oy : f + oy), b = tap(f.y + dv <= e.y ? f + oy : f - oy);\n"
    "  vec3 dl = f.x >= dv ? c - l : l - c, dr = f.x + dv <= e.x ? r - c : c - r;\n"      /* rightward and downward differences, a mirrored one turned round */
    "  vec3 du = f.y >= dv ? c - u : u - c, db = f.y + dv <= e.y ? b - c : c - b;\n"
    "  vec3 dx = abs(dl.z) < abs(dr.z) ? dl : dr, dy = abs(du.z) < abs(db.z) ? du : db;\n"
    "  vec3 V = normalize(-c);\n"
    "  vec3 cr = cross(dx, dy);\n  vec3 n = dot(cr, cr) > 1e-20 ? normalize(cr) : V;\n  if (dot(n, V) < 0.0) n = -n;\n"
    "  vec2 g = clamp(vec2(-dx.z, -dy.z), -L, L);\n"            /* the view distance's slope, a texel of this image to the right and down (the nearer side's); bounded: a strand against the sky (~1e6 m there) would overflow the half float to Inf, and 0 * Inf is a NaN (black) in blur and apply */
    "  float rpx = min(pc.k.x * 0.5 * pc.sz.y * pc.pj.y / L, pc.k.z);\n"      /* the radius on the screen, in scene pixels */
    "  if (rpx < 1.5 * float(dv)) { imageStore(ao_out, p, vec4(1.0, L, g)); return; }\n"
    "  float fmul = -1.0 / pc.k.y, fadd = (pc.k.x - pc.k.y) / pc.k.y + 1.0;\n"
    "  bool det = pc.ab.w < 0.0;\n"      /* no noise (no temporal upscaler) */
    "  const float RK[12] = float[12](0.0, 7.0, 3.0, 10.0, 5.0, 1.0, 8.0, 4.0, 11.0, 6.0, 2.0, 9.0);\n"      /* without noise the 12 directions (+o of slices 0..5, then -o) each step at their own distances, in a golden-ratio order round the circle: no ring at one radius, and neither neighbouring nor opposite directions reach alike */
    "  int ns = det ? 6 : 2, nm = det ? 8 : 4, ix = (p.x + int(pc.ab.w)) & 3, iy = p.y & 3;\n"      /* without noise 8 steps: with 4 a thin occluder close up (a zip's teeth) left dotted copies of itself at the steps' distances */
    "  float n1 = det ? 0.5 : float(((ix * 2 + iy * 3) & 3) * 4 + ((ix + iy * 2) & 3)) / 16.0;\n"      /* 4 x 4 interleaved: the slice's angle */
    "  float n2 = fract(n1 * 7.0 + 0.5);\n"   /* and the steps' */
    "  float vis = 0.0;\n"
    "  for (int s = 0; s < ns; s++) {\n"
    "    float phi = (float(s) + n1) * PI / float(ns);\n"
    "    float r0 = det ? (RK[s] + 0.5) / 12.0 : n2, r1 = det ? (RK[s + 6] + 0.5) / 12.0 : n2;\n"
    "    vec2 o = vec2(cos(phi), sin(phi));\n"     /* on the screen, y down */
    "    vec3 dir = vec3(o.x, -o.y, 0.0);\n"       /* the same in view space, y up */
    "    vec3 ortho = dir - dot(dir, V) * V;\n    vec3 axis = normalize(cross(dir, V));\n"
    "    vec3 pn = n - axis * dot(n, axis);\n    float pnl = length(pn);\n"
    "    float cn = clamp(dot(pn, V) / max(pnl, 1e-6), -1.0, 1.0);\n"
    "    float ang = sign(dot(ortho, pn)) * facos(cn);\n"
    "    float lo0 = cos(ang + PI * 0.5), lo1 = cos(ang - PI * 0.5);\n"
    "    float h0 = lo0, h1 = lo1;\n"
    "    for (int j = 0; j < nm; j++) {\n"
    "      float t0 = (float(j) + r0) / float(nm), t1 = (float(j) + r1) / float(nm); t0 *= t0; t1 *= t1;\n"
    "      vec3 s0 = tap(f + ivec2(round(max(t0 * rpx, float(dv)) * o))) - c, s1 = tap(f - ivec2(round(max(t1 * rpx, float(dv)) * o))) - c;\n"
    "      float d0 = length(s0), d1 = length(s1);\n"
    "      float u0 = length(vec3(s0.xy, s0.z * pc.x.y)), u1 = length(vec3(s1.xy, s1.z * pc.x.y));\n"      /* thickness (XeGTAO's thin-occluder term): a step towards or away from the eye counts x.y times, so a character in front of a wall or the ground falls off before it shades it (the halo) */
    "      float c0 = dot(s0 / max(d0, 1e-6), V), c1 = dot(s1 / max(d1, 1e-6), V);\n"
    "      h0 = max(h0, mix(lo0, c0, clamp(u0 * fmul + fadd, 0.0, 1.0)));\n"
    "      h1 = max(h1, mix(lo1, c1, clamp(u1 * fmul + fadd, 0.0, 1.0)));\n"
    "    }\n"
    "    float a1 = facos(h0), a0 = -facos(h1);\n"
    "    float i0 = (cn + 2.0 * a0 * sin(ang) - cos(2.0 * a0 - ang)) * 0.25;\n"
    "    float i1 = (cn + 2.0 * a1 * sin(ang) - cos(2.0 * a1 - ang)) * 0.25;\n"
    "    vis += pnl * (i0 + i1);\n"
    "  }\n"
    "  imageStore(ao_out, p, vec4(clamp(vis / float(ns), 0.0, 1.0), L, g));\n"
    "}\n";
#define AO_POWER "3.3"      /* on linear light: XeGTAO uses 2.2; 1.5 on Moon River's gamma 2.2 picture is 3.3 on light, the look tuned there */
/* the same depth within the noise of the view distance's slope: tol is 3 % of the distance (a surface seen edge on
 * moves more than that in a texel, the slope takes it out) */
#define AO_W "float dw(float e, float L) { return exp(-e / (0.03 * L + 1e-3)); }\n"
static const char k_ao_blur[] = AO_HEAD AO_W
    "layout(set = 0, binding = 1) uniform texture2D ao_tex;\n"
    "layout(set = 0, binding = 2, rgba16f) writeonly uniform image2D ao_out;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_GlobalInvocationID.xy), hs = ivec2(pc.sz.zw) - 1;\n"
    "  if (p.x > hs.x || p.y > hs.y) return;\n"
    "  vec4 c = texelFetch(ao_tex, p, 0);\n"
    "  if (c.y > 100.0) { imageStore(ao_out, p, c); return; }\n"
    "  const float k[5] = float[5](1.0, 2.0, 2.0, 2.0, 1.0);\n"      /* 5 taps, the ends half: each of the 4 noise phases a row the same weight, and centred */
    "  float sum = 0.0, ws = 0.0;\n"
    "  for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) {\n"
    "    vec2 t = texelFetch(ao_tex, clamp(p + ivec2(i, j), ivec2(0), hs), 0).xy;\n"
    "    float w = k[i + 2] * k[j + 2] * dw(abs(t.y - (c.y + float(i) * c.z + float(j) * c.w)), c.y);\n"
    "    sum += w * t.x; ws += w;\n"
    "  }\n"
    "  imageStore(ao_out, p, vec4(mix(1.0, sum / ws, min(ws / 16.0, 1.0)), c.yzw));\n"      /* a texel with few of its own depth around (a hair, a strand thinner than the blur; ws >= 4: the centre) keeps its noise: it fades to none */
    "}\n";
static const char k_ao_apply[] = AO_HEAD AO_W
    "layout(set = 0, binding = 1) uniform texture2D ao_tex;\n"
    "layout(set = 0, binding = 2, r11f_g11f_b10f) uniform image2D scene;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n"
    "  if (p.x >= int(pc.sz.x) || p.y >= int(pc.sz.y)) return;\n"
    "  float L = lin(p);\n"
    "  float m = 1.0;\n"
    "  if (L < 100.0) {\n"
    "    vec2 hp = vec2(p) / pc.ab.z;\n"      /* in AO texels: texel q was made at pixel q * div */
    "    ivec2 q = ivec2(floor(hp)), hs = ivec2(pc.sz.zw) - 1;\n"
    "    vec2 fr = hp - vec2(q);\n"
    "    float sum = 0.02, ws = 0.02;\n"      /* and "no AO" a little: a pixel none of the 4 matches (a detail thinner than a texel) gets none */
    "    for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {\n"      /* bilinear, each of the 4 by how well its depth (carried here by its slope) matches the pixel's */
    "      ivec2 t = clamp(q + ivec2(i, j), ivec2(0), hs);\n"
    "      vec4 s = texelFetch(ao_tex, t, 0);\n"
    "      float e = abs(L - (s.y + (hp.x - float(t.x)) * s.z + (hp.y - float(t.y)) * s.w));\n"
    "      float w = (i == 1 ? fr.x : 1.0 - fr.x) * (j == 1 ? fr.y : 1.0 - fr.y) + 1e-3;\n"
    "      w *= dw(e, L);\n"
    "      sum += w * s.x; ws += w;\n"
    "    }\n"
    "    float vis = sum / ws;\n"
    "    m = mix(1.0, pow(vis, " AO_POWER "), pc.x.x * (1.0 - smoothstep(60.0, 100.0, L)));\n"
    "  }\n"
    "  if (pc.k.w > 1.5) { imageStore(scene, p, vec4(vec3(m), 1.0)); return; }\n"
    "  if (m > 0.999) return;\n"
    "  imageStore(scene, p, vec4(imageLoad(scene, p).rgb * m, 1.0));\n"
    "}\n";

static int ao_setup(void) {
    if (!D.has_push) { printf("nvn_vk_ao: ambient occlusion is off: the device has no VK_KHR_push_descriptor\n"); return 0; }
    static const VkDescriptorType k[3][3] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                                             {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}};
    const char *src[3] = {k_ao_gen, k_ao_blur, k_ao_apply}, *name[3] = {"ambient occlusion", "ambient occlusion: blur", "ambient occlusion: apply"};
    for (int p = 0; p < 3; p++) {
        int nb = p ? 3 : 2;
        VkDescriptorSetLayoutBinding lb[3];
        for (int i = 0; i < nb; i++) { VkDescriptorSetLayoutBinding b = {(uint32_t)i, k[p][i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; lb[i] = b; }
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = (uint32_t)nb; li.pBindings = lb;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &A.dl[p]));
        VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 80};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1; pli.pSetLayouts = &A.dl[p]; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &A.pl[p]));
        uint64_t h;
        VkShaderModule mod = module_from_glsl(5, src[p], name[p], &h);
        if (!mod) { printf("nvn_vk_ao: ambient occlusion is off: a pass did not compile\n"); return 0; }
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = mod; ci.stage.pName = "main"; ci.layout = A.pl[p];
        VkResult r = vkCreateComputePipelines(V.device, g_pcache, 1, &ci, NULL, &A.pipe[p]);
        vkDestroyShaderModule(V.device, mod, NULL);
        if (r != VK_SUCCESS) { printf("nvn_vk_ao: ambient occlusion is off: vkCreateComputePipelines failed\n"); return 0; }
    }
    printf("nvn_vk_ao: ambient occlusion ready\n");
    return 1;
}

static void ao_dispatch(int p, int n, const VkImageView *view, const VkImageLayout *lay, const VkDescriptorType *type, const float *pc, uint32_t gx, uint32_t gy) {
    VkWriteDescriptorSet w[3]; VkDescriptorImageInfo ii[3];
    for (int i = 0; i < n; i++) {
        memset(&w[i], 0, sizeof w[i]); memset(&ii[i], 0, sizeof ii[i]);
        ii[i].imageView = view[i]; ii[i].imageLayout = lay[i];
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstBinding = (uint32_t)i; w[i].descriptorCount = 1; w[i].descriptorType = type[i]; w[i].pImageInfo = &ii[i];
    }
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, A.pipe[p]);
    vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, A.pl[p], 0, (uint32_t)n, w);
    vkCmdPushConstants(R.cmd, A.pl[p], VK_SHADER_STAGE_COMPUTE_BIT, 0, 80, pc);
    ckpt(3, NULL, NULL, NULL);
    vkCmdDispatch(R.cmd, gx, gy, 1);
    ckpt(2, NULL, NULL, NULL);
}

/* render thread, from fsr_draw: the resolve is about to read the opaque scene (col, depth: its colour and depth) */
static void ao_run(Tex *col, Tex *depth, int mode) {
    F.ao_frame = F.frame;                          /* once a frame, also when it bails */
    const float *q = F.c3;
    if (q[26] > -0.5f || q[27] >= 0.0f || q[16] == 0.0f || q[21] == 0.0f) { A.skipped++; return; }      /* not the perspective projection this is made for */
    VTex *vc = vt_get(col), *vd = vt_get(depth);
    int w = vc->w, h = vc->h;
    if (vc->fmt != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !D.f2.features.shaderStorageImageExtendedFormats || !(vc->storage & 1) || vc->samples != 1 || vd->samples != 1 || vd->w != w || vd->h != h || !(vd->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        static int said; if (!said++) printf("nvn_vk_ao: the scene (%dx%d, format %d, storage %d; depth %dx%d) is not one AO can draw on: skipped\n", w, h, (int)vc->fmt, vc->storage, vd->w, vd->h);
        A.skipped++; return;
    }
    if (A.ok == 0) A.ok = ao_setup() ? 1 : -1;
    if (A.ok < 0) return;
    int div = (h + 1079) / 1080; if (div < 2) div = 2;      /* the AO image: at most 1080 lines */
    int hw = (w + div - 1) / div, hh = (h + div - 1) / div;
    pass_end();
    cmd_begin();
    if (!A.img.vt || A.img.vt->w < hw || A.img.vt->h < hh) {      /* only grows: the game's resolution levels change the scene's size every few seconds */
        if (A.img.vt) { vt_garbage(A.img.vt); vt_garbage(A.img2.vt); }
        fsr_img(&A.img, VK_FORMAT_R16G16B16A16_SFLOAT, hw, hh, 1, 1);
        fsr_img(&A.img2, VK_FORMAT_R16G16B16A16_SFLOAT, hw, hh, 1, 1);
        printf("nvn_vk_ao: AO image %dx%d (scene %dx%d)\n", hw, hh, w, h);
    }
    pt_mark(w, h, 0, 0x119, 0, 0, 1);              /* WT_VK_PASSTIME: AO as a kind of its own, "format 0x119" */
    EView e;
    eview_of(depth, vd, NULL, &e); e.lvl0 = 0; e.nlvl = 1; e.dsmode = 0; e.swz[0] = 2; e.swz[1] = 3; e.swz[2] = 4; e.swz[3] = 5;
    VkImageView dview = vt_view(vd, &e, DIM_2D, 0);
    eview_of(col, vc, NULL, &e); e.lvl0 = 0; e.nlvl = 1; e.swz[0] = 2; e.swz[1] = 3; e.swz[2] = 4; e.swz[3] = 5;
    VkImageView cview = vt_view(vc, &e, DIM_2D, 0);
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vt_layout(vc, VK_IMAGE_LAYOUT_GENERAL);
    fsr_barrier(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,      /* the scene already in GENERAL (no layout change, no barrier); last frame's read of the AO image */
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    const GfxOptions *o = gfx_options();
    float rad = o->ao_radius > 0.0f ? o->ao_radius : 1.0f;
    float pc[20] = {q[16], q[21], q[18], q[22],  q[26], q[27], (float)div, (float)(fsr_temporal() ? F.frame & 3 : -1),  (float)w, (float)h, (float)hw, (float)hh,
                    rad, 0.6f * rad, 0.08f * (float)h, (float)mode,      /* the radius (1 m by default), falloff over its last 60 %, at most 8 % of the picture's height */
                    o->ao_strength, 3.0f, 0.0f, 0.0f};      /* thickness 3: Chapter VIII's cutscene, the ground around the characters' feet (1, none: a dark blot a metre wide) */
    {   VkImageView v[2] = {dview, A.img.all}; VkImageLayout l[2] = {vd->layout, VK_IMAGE_LAYOUT_GENERAL}; VkDescriptorType t[2] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        ao_dispatch(0, 2, v, l, t, pc, (uint32_t)(hw + 7) / 8, (uint32_t)(hh + 7) / 8); }
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    {   VkImageView v[3] = {dview, A.img.all, A.img2.all}; VkImageLayout l[3] = {vd->layout, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorType t[3] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        ao_dispatch(1, 3, v, l, t, pc, (uint32_t)(hw + 7) / 8, (uint32_t)(hh + 7) / 8); }
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    {   VkImageView v[3] = {dview, A.img2.all, A.img.all}; VkImageLayout l[3] = {vd->layout, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorType t[3] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        ao_dispatch(1, 3, v, l, t, pc, (uint32_t)(hw + 7) / 8, (uint32_t)(hh + 7) / 8); }      /* the blur again, back into img: one pass left a fine dither on curved skin (Moon River #90: under Bayonetta's glasses), 0.02 ms at 4K */
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    {   VkImageView v[3] = {dview, A.img.all, cview}; VkImageLayout l[3] = {vd->layout, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorType t[3] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        ao_dispatch(2, 3, v, l, t, pc, (uint32_t)(w + 7) / 8, (uint32_t)(h + 7) / 8); }
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    R.pipe_bound = NULL; dsh_forget(); R.dyn_dirty = R.vi_dirty = R.dyn3_dirty = 1;      /* a pipeline and dynamic state of our own */
    if (!A.runs++) printf("nvn_vk_ao: first AO pass, frame %lld, scene %dx%d, AO %dx%d\n", (long long)F.frame, w, h, hw, hh);
}

/* fsr_shutdown: the image already went with the rest (g_vtex_all) */
static void ao_shutdown(void) {
    for (int p = 0; p < 3; p++) {
        if (A.pipe[p]) vkDestroyPipeline(V.device, A.pipe[p], NULL);
        if (A.pl[p]) vkDestroyPipelineLayout(V.device, A.pl[p], NULL);
        if (A.dl[p]) vkDestroyDescriptorSetLayout(V.device, A.dl[p], NULL);
    }
    if (A.runs || A.skipped) printf("nvn_vk_ao: %lld AO passes, %lld frames skipped\n", (long long)A.runs, (long long)A.skipped);
    memset(&A, 0, sizeof A);
}
