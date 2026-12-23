/* [witchtime] GPU neural/edge-aware HUD & UI texture upscaler, backported from Moon-River #107
 * (ported from AC2Recomp / Zexyen/ps2-port-engine upscale.comp: 12-tap alpha-safe directional EASU
 * + zero-bias trained 8->12->4 PReLU luma residual + alpha-weighted 2x mipmap generation).
 *
 * Triggered lazily on the first draw of an eligible non-render-target 2D texture into the window
 * texture (`wintex_is(R.col[0].tex)`). The game keeps its original texture and dimensions; only
 * the Vulkan sampled image view is substituted at draw time, cached on VTex and rebuilt if the
 * texture is re-uploaded (`vt->put_gen`).
 *
 * Controlled by graphics.ini `hud_upscale = off | 2x | 4x` (live in the F1 PC settings menu),
 * with `WT_HUD_UPSCALE=off|2x|4x` (or `WT_VK_HUD_UPSCALE`) winning when set.
 */

typedef struct {
    uint32_t src_w, src_h;
    uint32_t dst_w, dst_h;
    uint32_t wrap_x, wrap_y;
    float gain;
} HudUpPC;

static struct {
    int env_checked, env_set, env_mode;
    int last_mode;                                 /* last active scale (0, 2, 4) for live transitions */
    int ok;                                        /* 0 uninit, 1 ready, -1 failed */
    int use_push;                                  /* 1: VK_KHR_push_descriptor, 0: per-slot descriptor pools */
    int gain_set;
    float gain_override;
    VkDescriptorSetLayout dl;
    VkPipelineLayout pl;
    VkPipeline pipe_up;
    VkPipeline pipe_mip;
    VkDescriptorPool pool[NSLOT];                  /* fallback pools when !D.has_push */
    uint64_t pool_serial[NSLOT];
    VTex *scratch;
    LONG64 upscaled_n;
    LONG64 upscaled_bytes;
} g_hudup;

static int hud_up_scale(void) {
    if (!g_hudup.env_checked) {
        g_hudup.env_checked = 1;
        const char *e = getenv("WT_HUD_UPSCALE");
        if (!e || !*e) e = getenv("WT_VK_HUD_UPSCALE");
        if (e && *e) {
            g_hudup.env_set = 1;
            g_hudup.env_mode = (!_stricmp(e, "4x") || !strcmp(e, "4") || !_stricmp(e, "on") || !strcmp(e, "1")) ? 4
                             : (!_stricmp(e, "2x") || !strcmp(e, "2")) ? 2 : 0;
        }
        const char *ge = getenv("WT_HUD_UPSCALE_GAIN");
        if (ge && *ge) { g_hudup.gain_set = 1; g_hudup.gain_override = (float)atof(ge); }
    }
    return g_hudup.env_set ? g_hudup.env_mode : gfx_options()->hud_upscale;
}

static void hud_up_release_all(void) {
    for (VTex *vt = g_vtex_all; vt; vt = vt->next) {
        if (vt->hud_up) { vt_garbage(vt->hud_up); vt->hud_up = NULL; vt->hud_up_gen = 0; }
    }
    if (g_hudup.scratch) { vt_garbage(g_hudup.scratch); g_hudup.scratch = NULL; }
    g_hudup.upscaled_bytes = 0;
}

static int hud_up_active(void) {
    int m = hud_up_scale();
    if (m != g_hudup.last_mode) {
        if (g_hudup.last_mode > 1 && m <= 1) hud_up_release_all();
        else if (g_hudup.last_mode >= 4 && m == 2 && g_hudup.scratch) {
            vt_garbage(g_hudup.scratch);
            g_hudup.scratch = NULL;
        }
        g_hudup.last_mode = m;
    }
    return m > 1;
}

static VkFormat hud_up_unorm_fmt(VkFormat f, int *is_srgb) {
    *is_srgb = 0;
    switch (f) {
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
    case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
    case VK_FORMAT_R5G6B5_UNORM_PACK16:
    case VK_FORMAT_B5G6R5_UNORM_PACK16:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
    case VK_FORMAT_BC2_UNORM_BLOCK:
    case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC7_UNORM_BLOCK:
        return f;
    case VK_FORMAT_R8G8B8A8_SRGB: *is_srgb = 1; return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: *is_srgb = 1; return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_BC1_RGB_SRGB_BLOCK: *is_srgb = 1; return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: *is_srgb = 1; return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case VK_FORMAT_BC2_SRGB_BLOCK: *is_srgb = 1; return VK_FORMAT_BC2_UNORM_BLOCK;
    case VK_FORMAT_BC3_SRGB_BLOCK: *is_srgb = 1; return VK_FORMAT_BC3_UNORM_BLOCK;
    case VK_FORMAT_BC7_SRGB_BLOCK: *is_srgb = 1; return VK_FORMAT_BC7_UNORM_BLOCK;
    default:
        return VK_FORMAT_UNDEFINED;
    }
}

static int hud_up_init(void) {
    static const char src_up[] =
        "#version 450\n"
        "layout(local_size_x = 8, local_size_y = 8) in;\n"
        "layout(set = 0, binding = 0) uniform sampler2D src_img;\n"
        "layout(set = 0, binding = 1, rgba8) uniform writeonly image2D dst_img;\n"
        "layout(push_constant) uniform Params {\n"
        "    uint src_w, src_h, dst_w, dst_h, wrap_x, wrap_y;\n"
        "    float gain;\n"
        "} p;\n"
        "const vec4 kW1a[12] = vec4[](\n"
        "    vec4(+0.06623, +0.11355, +0.11102, +0.24264),\n"
        "    vec4(+0.18126, +0.11511, -0.00990, +0.00431),\n"
        "    vec4(-0.04239, -0.20581, +0.07097, -0.18588),\n"
        "    vec4(+0.16837, +0.04007, -0.14945, +0.05457),\n"
        "    vec4(-0.32901, -0.20067, -0.10840, -0.16078),\n"
        "    vec4(-0.06343, +0.07950, -0.08611, -0.11315),\n"
        "    vec4(-0.09172, +0.10873, +0.05116, +0.12298),\n"
        "    vec4(-0.00073, -0.12675, -0.05451, +0.24366),\n"
        "    vec4(-0.07200, +0.08983, -0.08699, +0.08504),\n"
        "    vec4(-0.08329, -0.14659, -0.26609, +0.06392),\n"
        "    vec4(+0.01358, -0.19941, +0.06751, +0.09241),\n"
        "    vec4(-0.02583, +0.01877, +0.08495, +0.02650)\n"
        ");\n"
        "const vec4 kW1b[12] = vec4[](\n"
        "    vec4(+0.20841, -0.02478, -0.13905, -0.03977),\n"
        "    vec4(-0.07558, -0.14471, +0.15605, +0.00019),\n"
        "    vec4(-0.06838, +0.03124, -0.17528, +0.03823),\n"
        "    vec4(+0.12727, -0.03152, +0.01199, +0.05010),\n"
        "    vec4(+0.09076, -0.06809, +0.09693, -0.08224),\n"
        "    vec4(+0.10696, -0.31067, -0.21909, -0.10843),\n"
        "    vec4(+0.27276, +0.00782, +0.14500, +0.00941),\n"
        "    vec4(+0.16404, +0.03642, +0.10906, +0.12122),\n"
        "    vec4(-0.13726, -0.09853, -0.16598, -0.28930),\n"
        "    vec4(-0.17937, -0.07657, +0.11380, -0.12895),\n"
        "    vec4(-0.01423, +0.04238, -0.11156, -0.13998),\n"
        "    vec4(+0.13468, +0.14602, +0.07971, -0.16753)\n"
        ");\n"
        "const float kA1[12] = float[](\n"
        "    -0.51391, -1.91932, +1.98172, -1.89258, -0.76997, -0.59762,\n"
        "    +1.56479, -0.77487, -0.93371, -0.72404, -1.62645, -1.59404\n"
        ");\n"
        "const vec4 kW2[12] = vec4[](\n"
        "    vec4(+0.20464, +0.16671, -0.21069, -0.18857),\n"
        "    vec4(+0.05153, -0.15385, +0.24400, -0.06974),\n"
        "    vec4(+0.07527, +0.21818, +0.08637, +0.25516),\n"
        "    vec4(-0.02345, +0.23282, -0.05421, -0.11297),\n"
        "    vec4(-0.23552, -0.02720, -0.05169, +0.38823),\n"
        "    vec4(+0.06272, +0.34536, -0.24366, -0.10189),\n"
        "    vec4(-0.26631, -0.12398, -0.20188, -0.05353),\n"
        "    vec4(-0.22382, -0.13358, +0.18819, +0.16023),\n"
        "    vec4(+0.31502, -0.09818, -0.04747, -0.23150),\n"
        "    vec4(-0.06198, -0.24525, +0.31317, -0.06362),\n"
        "    vec4(-0.14671, +0.20061, -0.11645, +0.06970),\n"
        "    vec4(-0.04034, -0.14528, -0.05928, +0.22784)\n"
        ");\n"
        "int WrapCoord(int c, int size, uint repeat) {\n"
        "    if (repeat != 0u) return ((c % size) + size) % size;\n"
        "    return clamp(c, 0, size - 1);\n"
        "}\n"
        "vec4 FetchSrc(int x, int y) {\n"
        "    return texelFetch(src_img, ivec2(WrapCoord(x, int(p.src_w), p.wrap_x),\n"
        "                                     WrapCoord(y, int(p.src_h), p.wrap_y)), 0);\n"
        "}\n"
        "float Luma(vec3 rgb) { return dot(rgb, vec3(0.299, 0.587, 0.114)); }\n"
        "float EdgeSignal(vec4 c) { return Luma(c.rgb) * 0.8 + c.a * 0.2; }\n"
        "void AccumEdge(inout vec2 dir, inout float len, float wq, float tb, float td, float te, float tf, float th) {\n"
        "    const float dx = tf - td;\n"
        "    float lx = max(abs(tf - te), abs(te - td));\n"
        "    lx = lx > 1e-5 ? clamp(abs(dx) / lx, 0.0, 1.0) : 0.0;\n"
        "    lx *= lx;\n"
        "    const float dy = th - tb;\n"
        "    float ly = max(abs(th - te), abs(te - tb));\n"
        "    ly = ly > 1e-5 ? clamp(abs(dy) / ly, 0.0, 1.0) : 0.0;\n"
        "    ly *= ly;\n"
        "    dir += vec2(dx, dy) * wq;\n"
        "    len += (lx + ly) * wq;\n"
        "}\n"
        "void AccumTap(inout vec3 acc_rgb, inout float acc_w_rgb, inout float acc_a, inout float acc_w_a,\n"
        "              vec4 tap, vec2 off, vec2 f, vec2 dir, vec2 len2, float lob, float clp, bool all_a_zero) {\n"
        "    const vec2 v = off - f;\n"
        "    vec2 a = vec2(v.x * dir.x + v.y * dir.y, -v.x * dir.y + v.y * dir.x) * len2;\n"
        "    const float d2 = min(dot(a, a), clp);\n"
        "    float wb = (2.0 / 5.0) * d2 - 1.0;\n"
        "    float wa = lob * d2 - 1.0;\n"
        "    wb *= wb;\n"
        "    wa *= wa;\n"
        "    wb = (25.0 / 16.0) * wb - (25.0 / 16.0 - 1.0);\n"
        "    const float w = wb * wa;\n"
        "    const float aw = all_a_zero ? 1.0 : max(tap.a, 1e-3);\n"
        "    acc_rgb += tap.rgb * (w * aw);\n"
        "    acc_w_rgb += w * aw;\n"
        "    acc_a += tap.a * w;\n"
        "    acc_w_a += w;\n"
        "}\n"
        "void main() {\n"
        "    const ivec2 dst = ivec2(gl_GlobalInvocationID.xy);\n"
        "    if (dst.x >= int(p.dst_w) || dst.y >= int(p.dst_h)) return;\n"
        "    const vec2 pos = (vec2(dst) + 0.5) * 0.5 - 0.5;\n"
        "    const ivec2 ip = ivec2(floor(pos));\n"
        "    const vec2 f = pos - vec2(ip);\n"
        "    const vec4 b = FetchSrc(ip.x,     ip.y - 1);\n"
        "    const vec4 c = FetchSrc(ip.x + 1, ip.y - 1);\n"
        "    const vec4 e = FetchSrc(ip.x - 1, ip.y);\n"
        "    const vec4 tf = FetchSrc(ip.x,    ip.y);\n"
        "    const vec4 g = FetchSrc(ip.x + 1, ip.y);\n"
        "    const vec4 h = FetchSrc(ip.x + 2, ip.y);\n"
        "    const vec4 i = FetchSrc(ip.x - 1, ip.y + 1);\n"
        "    const vec4 j = FetchSrc(ip.x,     ip.y + 1);\n"
        "    const vec4 k = FetchSrc(ip.x + 1, ip.y + 1);\n"
        "    const vec4 l = FetchSrc(ip.x + 2, ip.y + 1);\n"
        "    const vec4 n = FetchSrc(ip.x,     ip.y + 2);\n"
        "    const vec4 o = FetchSrc(ip.x + 1, ip.y + 2);\n"
        "    const float bL = EdgeSignal(b), cL = EdgeSignal(c);\n"
        "    const float eL = EdgeSignal(e), fL = EdgeSignal(tf), gL = EdgeSignal(g), hL = EdgeSignal(h);\n"
        "    const float iL = EdgeSignal(i), jL = EdgeSignal(j), kL = EdgeSignal(k), lL = EdgeSignal(l);\n"
        "    const float nL = EdgeSignal(n), oL = EdgeSignal(o);\n"
        "    vec2 dir = vec2(0.0);\n"
        "    float len = 0.0;\n"
        "    AccumEdge(dir, len, (1.0 - f.x) * (1.0 - f.y), bL, eL, fL, gL, jL);\n"
        "    AccumEdge(dir, len,        f.x  * (1.0 - f.y), cL, fL, gL, hL, kL);\n"
        "    AccumEdge(dir, len, (1.0 - f.x) *        f.y , fL, iL, jL, kL, nL);\n"
        "    AccumEdge(dir, len,        f.x  *        f.y , gL, jL, kL, lL, oL);\n"
        "    const float dir_r = dot(dir, dir);\n"
        "    if (dir_r < (1.0 / 32768.0)) dir = vec2(1.0, 0.0);\n"
        "    else dir *= inversesqrt(dir_r);\n"
        "    len *= 0.5;\n"
        "    len *= len;\n"
        "    const float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));\n"
        "    const vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n"
        "    const float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;\n"
        "    const float clp = 1.0 / lob;\n"
        "    const bool all_a_zero = (tf.a + g.a + j.a + k.a) < 1e-4;\n"
        "    vec3 acc_rgb = vec3(0.0);\n"
        "    float acc_w_rgb = 0.0, acc_a = 0.0, acc_w_a = 0.0;\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, b,  vec2( 0.0, -1.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, c,  vec2( 1.0, -1.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, e,  vec2(-1.0,  0.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, tf, vec2( 0.0,  0.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, g,  vec2( 1.0,  0.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, h,  vec2( 2.0,  0.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, i,  vec2(-1.0,  1.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, j,  vec2( 0.0,  1.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, k,  vec2( 1.0,  1.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, l,  vec2( 2.0,  1.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, n,  vec2( 0.0,  2.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    AccumTap(acc_rgb, acc_w_rgb, acc_a, acc_w_a, o,  vec2( 1.0,  2.0), f, dir, len2, lob, clp, all_a_zero);\n"
        "    vec3 rgb = abs(acc_w_rgb) > 1e-6 ? acc_rgb / acc_w_rgb : tf.rgb;\n"
        "    float alpha = abs(acc_w_a) > 1e-6 ? acc_a / acc_w_a : tf.a;\n"
        "    const vec3 min4 = min(min(tf.rgb, g.rgb), min(j.rgb, k.rgb));\n"
        "    const vec3 max4 = max(max(tf.rgb, g.rgb), max(j.rgb, k.rgb));\n"
        "    rgb = clamp(rgb, min4, max4);\n"
        "    alpha = clamp(alpha, min(min(tf.a, g.a), min(j.a, k.a)), max(max(tf.a, g.a), max(j.a, k.a)));\n"
        "    if (p.gain > 0.0) {\n"
        "        const ivec2 sc = dst >> 1;\n"
        "        const vec3 c00 = FetchSrc(sc.x - 1, sc.y - 1).rgb;\n"
        "        const vec3 c01 = FetchSrc(sc.x,     sc.y - 1).rgb;\n"
        "        const vec3 c02 = FetchSrc(sc.x + 1, sc.y - 1).rgb;\n"
        "        const vec3 c10 = FetchSrc(sc.x - 1, sc.y    ).rgb;\n"
        "        const vec3 c11 = FetchSrc(sc.x,     sc.y    ).rgb;\n"
        "        const vec3 c12 = FetchSrc(sc.x + 1, sc.y    ).rgb;\n"
        "        const vec3 c20 = FetchSrc(sc.x - 1, sc.y + 1).rgb;\n"
        "        const vec3 c21 = FetchSrc(sc.x,     sc.y + 1).rgb;\n"
        "        const vec3 c22 = FetchSrc(sc.x + 1, sc.y + 1).rgb;\n"
        "        const float y00 = Luma(c00), y01 = Luma(c01), y02 = Luma(c02);\n"
        "        const float y10 = Luma(c10), y11 = Luma(c11), y12 = Luma(c12);\n"
        "        const float y20 = Luma(c20), y21 = Luma(c21), y22 = Luma(c22);\n"
        "        const float y_min = min(min(min(y00, y01), min(y02, y10)), min(min(y11, y12), min(y20, min(y21, y22))));\n"
        "        const float y_max = max(max(max(y00, y01), max(y02, y10)), max(max(y11, y12), max(y20, max(y21, y22))));\n"
        "        const float gate = smoothstep(0.04, 0.16, y_max - y_min);\n"
        "        if (gate > 0.0) {\n"
        "            const vec4 pa = vec4(y00, y01, y02, y10) - y11;\n"
        "            const vec4 pb = vec4(y12, y20, y21, y22) - y11;\n"
        "            const int q = (dst.x & 1) | ((dst.y & 1) << 1);\n"
        "            float res = 0.0;\n"
        "            for (int m = 0; m < 12; ++m) {\n"
        "                const float z = dot(pa, kW1a[m]) + dot(pb, kW1b[m]);\n"
        "                const float act = z > 0.0 ? z : kA1[m] * z;\n"
        "                res += act * kW2[m][q];\n"
        "            }\n"
        "            const vec3 min3 = min(min(min(c00, c01), min(c02, c10)), min(min(c11, c12), min(c20, min(c21, c22))));\n"
        "            const vec3 max3 = max(max(max(c00, c01), max(c02, c10)), max(max(c11, c12), max(c20, max(c21, c22))));\n"
        "            rgb = clamp(rgb + vec3(res * p.gain * gate), min3, max3);\n"
        "        }\n"
        "    }\n"
        "    imageStore(dst_img, dst, vec4(rgb, alpha));\n"
        "}\n";
    static const char src_mip[] =
        "#version 450\n"
        "layout(local_size_x = 8, local_size_y = 8) in;\n"
        "layout(set = 0, binding = 0) uniform sampler2D src_img;\n"
        "layout(set = 0, binding = 1, rgba8) uniform writeonly image2D dst_img;\n"
        "layout(push_constant) uniform Params {\n"
        "    uint src_w, src_h, dst_w, dst_h, wrap_x, wrap_y;\n"
        "    float gain;\n"
        "} p;\n"
        "void main() {\n"
        "    const uvec2 at = gl_GlobalInvocationID.xy;\n"
        "    if (at.x >= p.dst_w || at.y >= p.dst_h) return;\n"
        "    vec3 weighted = vec3(0.0), plain = vec3(0.0);\n"
        "    float alpha = 0.0;\n"
        "    for (uint dy = 0u; dy < 2u; ++dy) {\n"
        "        for (uint dx = 0u; dx < 2u; ++dx) {\n"
        "            const ivec2 q = ivec2(int(min(at.x * 2u + dx, p.src_w - 1u)),\n"
        "                                  int(min(at.y * 2u + dy, p.src_h - 1u)));\n"
        "            const vec4 c = texelFetch(src_img, q, 0);\n"
        "            weighted += c.rgb * c.a;\n"
        "            plain += c.rgb;\n"
        "            alpha += c.a;\n"
        "        }\n"
        "    }\n"
        "    const vec3 rgb = alpha > 0.0 ? weighted / alpha : plain * 0.25;\n"
        "    imageStore(dst_img, ivec2(at), vec4(rgb, alpha * 0.25));\n"
        "}\n";
    if (g_hudup.ok) return g_hudup.ok > 0;
    g_hudup.ok = -1;
    if (!fmt_supported(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) return 0;

    g_hudup.use_push = D.has_push ? 1 : 0;
    VkDescriptorSetLayoutBinding lb[2];
    memset(lb, 0, sizeof lb);
    lb[0].binding = 0; lb[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; lb[0].descriptorCount = 1; lb[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    lb[1].binding = 1; lb[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; lb[1].descriptorCount = 1; lb[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    if (g_hudup.use_push) li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 2; li.pBindings = lb;
    VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &g_hudup.dl));

    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(HudUpPC)};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1; pli.pSetLayouts = &g_hudup.dl;
    pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
    VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &g_hudup.pl));

    if (!g_hudup.use_push) {
        VkDescriptorPoolSize ps[2] = {
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
        };
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 1024; dpi.poolSizeCount = 2; dpi.pPoolSizes = ps;
        for (int i = 0; i < NSLOT; i++) {
            VKC(vkCreateDescriptorPool(V.device, &dpi, NULL, &g_hudup.pool[i]));
            g_hudup.pool_serial[i] = ~0ull;
        }
    }

    uint64_t h1 = 0, h2 = 0;
    VkShaderModule m_up = module_from_glsl(5, src_up, "HUD texture upscaler", &h1);
    VkShaderModule m_mip = m_up ? module_from_glsl(5, src_mip, "HUD texture mipgen", &h2) : NULL;
    if (!m_up || !m_mip) {
        if (m_up) vkDestroyShaderModule(V.device, m_up, NULL);
        if (m_mip) vkDestroyShaderModule(V.device, m_mip, NULL);
        return 0;
    }

    VkComputePipelineCreateInfo ci[2];
    memset(ci, 0, sizeof ci);
    ci[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci[0].stage.module = m_up; ci[0].stage.pName = "main"; ci[0].layout = g_hudup.pl;
    ci[1] = ci[0]; ci[1].stage.module = m_mip;
    VkPipeline pipes[2] = {NULL, NULL};
    VkResult r = vkCreateComputePipelines(V.device, g_pcache, 2, ci, NULL, pipes);
    vkDestroyShaderModule(V.device, m_up, NULL);
    vkDestroyShaderModule(V.device, m_mip, NULL);
    if (r != VK_SUCCESS) return 0;
    g_hudup.pipe_up = pipes[0];
    g_hudup.pipe_mip = pipes[1];
    g_hudup.ok = 1;
    printf("nvn_vk_hudup: HUD neural/EASU upscaler ready (%dx, %s descriptors)\n",
           hud_up_scale(), g_hudup.use_push ? "push" : "pooled");
    return 1;
}

static VTex *hud_up_new_image(int w, int h, int levels) {
    VTex *vt = calloc(1, sizeof *vt);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements rq;
    vt->magic = 0x56544558;
    vt->fmt = VK_FORMAT_R8G8B8A8_UNORM;
    vt->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    vt->w = w; vt->h = h; vt->d = 1;
    vt->levels = levels; vt->layers = 1; vt->samples = 1;
    vt->bpb = 4; vt->bw = 1; vt->bh = 1;
    vt->storage = 1;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ci.extent.width = (uint32_t)w; ci.extent.height = (uint32_t)h; ci.extent.depth = 1;
    ci.mipLevels = (uint32_t)levels; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKC(vkCreateImage(V.device, &ci, NULL, &vt->img));
    vkGetImageMemoryRequirements(V.device, vt->img, &rq);
    vt->mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VKC(vkBindImageMemory(V.device, vt->img, vt->mem.mem, vt->mem.off));
    vt->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    vt->next = g_vtex_all; if (g_vtex_all) g_vtex_all->prev = vt; g_vtex_all = vt;
    R.images++; R.images_live++;
    g_hudup.upscaled_bytes += (LONG64)rq.size;
    return vt;
}

static void hud_up_mip_barrier(VkImage img, uint32_t level, uint32_t count, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    DBG_ASSERT(!R.in_pass, "debug: hud_up barrier inside render pass");
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.baseMipLevel = level;
    b.subresourceRange.levelCount = count;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = 1;
    b.srcAccessMask = layout_access(from);
    b.dstAccessMask = layout_access(to);
    b.oldLayout = from;
    b.newLayout = to;
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

static int hud_up_dispatch(VkPipeline pipe, VkImageView src_view, VkImageView dst_view, const HudUpPC *pc) {
    VkDescriptorImageInfo si = {g_smp_default, src_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo di = {NULL, dst_view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2];
    memset(w, 0, sizeof w);
    w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[0].dstBinding = 0; w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[0].pImageInfo = &si;
    w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[1].dstBinding = 1; w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; w[1].pImageInfo = &di;
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    if (g_hudup.use_push) {
        vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_hudup.pl, 0, 2, w);
    } else {
        int slot = R.cur;
        if (g_hudup.pool_serial[slot] != R.serial) {
            VKC(vkResetDescriptorPool(V.device, g_hudup.pool[slot], 0));
            g_hudup.pool_serial[slot] = R.serial;
        }
        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = g_hudup.pool[slot]; ai.descriptorSetCount = 1; ai.pSetLayouts = &g_hudup.dl;
        if (vkAllocateDescriptorSets(V.device, &ai, &ds) != VK_SUCCESS) return 0;
        w[0].dstSet = ds; w[1].dstSet = ds;
        vkUpdateDescriptorSets(V.device, 2, w, 0, NULL);
        vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_hudup.pl, 0, 1, &ds, 0, NULL);
    }
    vkCmdPushConstants(R.cmd, g_hudup.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof *pc, pc);
    g_dsh_pc_ok = 0;                               /* [issue 450] the draws' push constants share these bytes: the next draw sends its own again */
    vkCmdDispatch(R.cmd, (pc->dst_w + 7u) / 8u, (pc->dst_h + 7u) / 8u, 1u);
    return 1;
}

static VkImageView hud_up_mip_view(VTex *vt, int level, VkFormat fmt) {
    EView e;
    memset(&e, 0, sizeof e);
    e.target = 1; e.lvl0 = level; e.nlvl = 1; e.lay0 = 0; e.nlay = 1;
    e.swz[0] = 2; e.swz[1] = 3; e.swz[2] = 4; e.swz[3] = 5;
    return vt_view(vt, &e, DIM_2D, 2 + (int)fmt);
}

static VkImageView hud_up_view(int s, Tex *t, VTex *vt, const View *view, int dim, int is_movie) {
    if (!hud_up_active()) return NULL;
    int want = hud_up_scale();
    if (want <= 1 || s != 1 || dim != DIM_2D || is_movie) return NULL;
    if (R.ncol != 1 || !R.col[0].tex || !wintex_is(R.col[0].tex)) return NULL;
    if (vt->rs || vt->drawn || (t->gpu_written && !t->uploaded) || vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) return NULL;
    if (vt->samples != 1 || vt->layers != 1 || vt->is3d) return NULL;
    if (vt->w < 16 || vt->h < 16) return NULL;

    int is_srgb = 0;
    VkFormat src_unorm = hud_up_unorm_fmt(vt->fmt, &is_srgb);
    if (src_unorm == VK_FORMAT_UNDEFINED) return NULL;

    EView e;
    eview_of(t, vt, view, &e);
    if (e.lvl0 != 0 || e.lay0 != 0 || e.nlay != 1) return NULL;

    int maxd = V.props.limits.maxImageDimension2D ? (int)V.props.limits.maxImageDimension2D : 4096;
    if (maxd > 4096) maxd = 4096;
    int sc = 0;
    if (want >= 4 && vt->w * 4 <= maxd && vt->h * 4 <= maxd) sc = 4;
    else if (vt->w * 2 <= maxd && vt->h * 2 <= maxd) sc = 2;
    if (!sc) return NULL;

    if (!hud_up_init()) return NULL;

    int dw = vt->w * sc, dh = vt->h * sc;
    int up_levels = 1;
    while ((dw >> up_levels) > 0 || (dh >> up_levels) > 0) up_levels++;

    if (!vt->hud_up || vt->hud_up->w != dw || vt->hud_up->h != dh || vt->hud_up_gen != vt->put_gen) {
        if (vt->hud_up && (vt->hud_up->w != dw || vt->hud_up->h != dh)) {
            vt_garbage(vt->hud_up);
            vt->hud_up = NULL;
        }
        if (!vt->hud_up) vt->hud_up = hud_up_new_image(dw, dh, up_levels);
        VTex *up = vt->hud_up;

        pass_end();
        cmd_begin();
        vt_layout(vt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        VkImageView src_v = hud_up_mip_view(vt, 0, src_unorm);
        VkImageView dst0_v = hud_up_mip_view(up, 0, VK_FORMAT_R8G8B8A8_UNORM);
        float g1 = g_hudup.gain_set ? g_hudup.gain_override : 1.0f;
        float g2 = g_hudup.gain_set ? g_hudup.gain_override * 0.75f : 0.75f;
        int dispatched = 1;

        if (sc == 2) {
            hud_up_mip_barrier(up->img, 0, (uint32_t)up_levels, up->layout, VK_IMAGE_LAYOUT_GENERAL);
            HudUpPC pc = {(uint32_t)vt->w, (uint32_t)vt->h, (uint32_t)dw, (uint32_t)dh, 0u, 0u, g1};
            dispatched = hud_up_dispatch(g_hudup.pipe_up, src_v, dst0_v, &pc);
        } else {
            int mw = vt->w * 2, mh = vt->h * 2;
            if (!g_hudup.scratch || g_hudup.scratch->w < mw || g_hudup.scratch->h < mh) {
                int sw = mw > (g_hudup.scratch ? g_hudup.scratch->w : 0) ? mw : g_hudup.scratch->w;
                int sh = mh > (g_hudup.scratch ? g_hudup.scratch->h : 0) ? mh : g_hudup.scratch->h;
                if (g_hudup.scratch) vt_garbage(g_hudup.scratch);
                g_hudup.scratch = hud_up_new_image(sw, sh, 1);
            }
            VTex *sc_img = g_hudup.scratch;
            VkImageView sc_v = hud_up_mip_view(sc_img, 0, VK_FORMAT_R8G8B8A8_UNORM);
            hud_up_mip_barrier(sc_img->img, 0, 1, sc_img->layout, VK_IMAGE_LAYOUT_GENERAL);
            HudUpPC pc1 = {(uint32_t)vt->w, (uint32_t)vt->h, (uint32_t)mw, (uint32_t)mh, 0u, 0u, g1};
            dispatched = hud_up_dispatch(g_hudup.pipe_up, src_v, sc_v, &pc1);
            hud_up_mip_barrier(sc_img->img, 0, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            sc_img->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            hud_up_mip_barrier(up->img, 0, (uint32_t)up_levels, up->layout, VK_IMAGE_LAYOUT_GENERAL);
            HudUpPC pc2 = {(uint32_t)mw, (uint32_t)mh, (uint32_t)dw, (uint32_t)dh, 0u, 0u, g2};
            if (dispatched) dispatched = hud_up_dispatch(g_hudup.pipe_up, sc_v, dst0_v, &pc2);
        }

        hud_up_mip_barrier(up->img, 0, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        int lw = dw, lh = dh;
        for (int mip = 1; mip < up_levels; mip++) {
            int nw = lw > 1 ? lw / 2 : 1;
            int nh = lh > 1 ? lh / 2 : 1;
            if (dispatched) {
                VkImageView pv = hud_up_mip_view(up, mip - 1, VK_FORMAT_R8G8B8A8_UNORM);
                VkImageView cv = hud_up_mip_view(up, mip, VK_FORMAT_R8G8B8A8_UNORM);
                HudUpPC mpc = {(uint32_t)lw, (uint32_t)lh, (uint32_t)nw, (uint32_t)nh, 0u, 0u, 0.0f};
                dispatched = hud_up_dispatch(g_hudup.pipe_mip, pv, cv, &mpc);
            }
            hud_up_mip_barrier(up->img, (uint32_t)mip, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            lw = nw; lh = nh;
        }
        up->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (!dispatched) { vt_garbage(vt->hud_up); vt->hud_up = NULL; return NULL; }
        vt->hud_up_gen = vt->put_gen;
        g_hudup.upscaled_n++;
        if (g_hudup.upscaled_n <= 32)
            printf("nvn_vk_hudup: upscaled tex %p fmt 0x%x %dx%d -> %dx%d (%dx, %d mips, srgb=%d)\n",
                   (void *)t, (int)t->b.format, vt->w, vt->h, dw, dh, sc, up_levels, is_srgb);
    }

    EView ue = e;
    ue.lvl0 = 0; ue.nlvl = vt->hud_up->levels; ue.lay0 = 0; ue.nlay = 1;
    VkFormat out_fmt = is_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    return vt_view(vt->hud_up, &ue, DIM_2D, 2 + (int)out_fmt);
}

static void hud_up_shutdown(void) {
    if (g_hudup.upscaled_n)
        printf("nvn_vk_hudup: %lld HUD textures upscaled (%.1f MB device memory)\n",
               (long long)g_hudup.upscaled_n, (double)g_hudup.upscaled_bytes / 1048576.0);
    for (int i = 0; i < NSLOT; i++) if (g_hudup.pool[i]) vkDestroyDescriptorPool(V.device, g_hudup.pool[i], NULL);
    if (g_hudup.pipe_up) vkDestroyPipeline(V.device, g_hudup.pipe_up, NULL);
    if (g_hudup.pipe_mip) vkDestroyPipeline(V.device, g_hudup.pipe_mip, NULL);
    if (g_hudup.pl) vkDestroyPipelineLayout(V.device, g_hudup.pl, NULL);
    if (g_hudup.dl) vkDestroyDescriptorSetLayout(V.device, g_hudup.dl, NULL);
    memset(&g_hudup, 0, sizeof g_hudup);
}
