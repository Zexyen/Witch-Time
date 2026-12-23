/* [witchtime] The PC settings menu on the screen (Vulkan; included by nvn_vk.c after nvn_vk_draw.c). pcmenu.c draws the panel into
 * BGRA pixels on the CPU when its content changes; here they are copied over the presented picture (after the game's frame, the
 * bars and the first-run text: never into the game's textures), at the size of the window.
 *   - The GPU path (pcm_gpu_*): the panel and the first-start screen are composed on the GPU every frame: the ground pcmenu.c
 *     drew (once a version) is copied into a canvas of the panel's size, the moving parts (the wheels' rings and gears, the
 *     hands) are drawn over it as turned textured quads from pcmenu_gpu_scene, with the hubs and the words (layers pcmenu.c
 *     drew once a version) between, and the canvas is copied over the picture. The art is 16 textures uploaded once.
 *     While the panel opens or closes, the canvas starts instead from the game's picture under it (when it can be read:
 *     the swapchain images with TRANSFER_SRC, or the HDR picture) and the whole panel is sprites over it (the ground and a
 *     flat pearl as textures too), so the wedge can slide in and the rows step in. pcmenu.c then never draws a frame for
 *     the turning wheel; WT_PCMENU_CPU=1 keeps the CPU path (the fallback when the pipeline cannot be made; it has no
 *     opening or closing motion).
 *   - nvn_vk_pcmenu_job: a job of the render thread that pcmenu.c posts about 60 times a second while the menu holds the game:
 *     the work the menu asks for (a sampler flush for anisotropic filtering / texture detail, the present mode for vsync, the images and stages of a new resolution scale), the panel's pixels
 *     into a staging buffer when they changed, then the game's last picture presented again with the panel (vk_present2's
 *     extra present, as the held loading screens do).
 *   - pcm_vk_draw: in every present while the menu is open (also the game's own presents before it is held); one flag read
 *     while it is closed.
 *   - WT_PCMENU_SHOT=<folder> (test aid): every panel change saves the next presented picture, panel included, as
 *     pcmenu_<n>.bmp (needs swapchain images with TRANSFER_SRC; the log says when they have none). */
int pcmenu_is_open(void), pcmenu_visible(void), pcmenu_kind(void), pcmenu_settled(void);      /* kind: 1 the menu, 2 the hint, 3 the first-start screen */
int pcmenu_panel_size(int W, int H, int r[4], unsigned *gen);      /* pcmenu.c: 0 = closed; r = x, y, w, h in the window's pixels */
void pcmenu_panel_read(void *dst, int w, int h);
int pcmenu_take_work(void);                                         /* 1 flush the samplers, 2 present mode again, 4 resolution scale */
typedef struct {                                   /* as pcmenu.c */
    int art; float x, y, w, h, deg, alpha, ann0, ann1;
    float clip_top; int clip_right; float clip2_top; int clip2_right; float y0, y1;
} PcmSprite;
void pcmenu_gpu(int on); int pcmenu_gpu_scene(int W, int H, PcmSprite *out, int max, int *over_game);
void *pcmenu_art_pixels(int id, int *w, int *h); int pcmenu_layer_read(int which, void *dst, int w, int h);
#define PCM_NART 17                                /* pcmenu_art_pixels' ids: 16 pieces of art and a flat pearl (16) */
#define PCM_NTEX (PCM_NART + 3)                    /* then the hubs layer, the words layer and the ground, of the canvas's size */
#define PCM_NSPR 64
typedef struct { VkImage img; VMem mem; VkImageView view; VkDescriptorSet set; int w, h, ready; uint32_t mips; } PcmTex;      /* ready: it holds pixels the shaders may read */
static struct {
    int tried, on;                                 /* on: the GPU path; decided at the first upload */
    VkSampler smp; VkDescriptorSetLayout dl; VkPipelineLayout pl; VkDescriptorPool dp; VkShaderModule vs, fs; VkPipeline pipe;
    VkRenderPass rp; VkFramebuffer canvas_fb;      /* [issue 55] when D.use_rp */
    PcmTex tex[PCM_NTEX];                          /* the art (PCM_NART), then the hubs layer, the words layer and the ground, of the canvas's size */
    VkImage canvas; VMem canvas_mem; VkImageView canvas_view; int cw, ch;
    VkBuffer art_buf; VMem art_mem; uint64_t art_off[PCM_NART]; int art_staged, art_uploaded;      /* the art's staging: filled once, copied by a present, then freed */
    unsigned layers_gen;                           /* the panel version whose layers the layer textures hold */
    int have[2];                                   /* the staging buffer holds a hubs / words layer for this version */
    unsigned ground_gen;                           /* the panel version whose ground the ground texture holds (~0u: none) */
} g_gpu;
#define PCM_STG_N 2                                /* double-buffered staging so 1 Hz performance overlay updates do not drain the GPU */
typedef struct { VkBuffer buf; VMem mem; uint64_t size, serial; } PcmStg;
static struct { PcmStg stg[PCM_STG_N]; int cur; unsigned gen; int r[4], ready, panel; } g_pcm;      /* panel: whose pixels these are (pcmenu_kind) */
static struct { VkBuffer buf; VMem mem; uint64_t size; int w, h, pending, n, said; } g_pcm_shot;
#ifdef NSLOT
static void pcm_stg_wait(uint64_t serial) {
    if (!serial || serial <= R.done) return;
    for (int i = 0; i < NSLOT; i++)
        if (R.slot[i].pending && vkGetFenceStatus(V.device, R.slot[i].fence) == VK_SUCCESS)
            slot_wait(&R.slot[i]);
    if (serial > R.done) cmd_wait_all();
}
static uint64_t pcm_cmd_serial(void) { return R.serial + 1; }
#else
static void pcm_stg_wait(uint64_t serial) { if (serial) cmd_wait_all(); }
static uint64_t pcm_cmd_serial(void) { return 1; }
#endif

/* ---- the GPU path ---- */
/* One pipeline draws every sprite: a quad of half size h about the centre c, turned by rot (cos, sin), its texture
 * premultiplied, at the opacity alpha, over the canvas (ONE, ONE_MINUS_SRC_ALPHA, as pcmenu.c's put_pre); the fragment
 * stage keeps the ring ann (inner and outer radius, in pixels; none when the outer is 0), the side of the slanted edge
 * (clip.x + y * tan 22, the same integer edge as art_blit's; clip.y: 0 all, 1 left of it, -1 right of it), the side of a
 * second such edge (clip2), and the band of rows band.x <= y < band.y (none when band.y <= band.x). */
static const char k_pcm_vs[] =
    "#version 460\n"
    "layout(push_constant) uniform PC { vec2 c; vec2 h; vec2 rot; vec2 view; vec2 ann; vec2 clip; vec2 clip2; vec2 band; float alpha; float pad; } pc;\n"
    "layout(location = 0) out vec2 v_uv;\n"
    "void main() {\n"
    "    const vec2 k[6] = vec2[](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(1.0, 1.0));\n"
    "    vec2 l = k[gl_VertexIndex] * pc.h;\n"
    "    vec2 p = pc.c + vec2(l.x * pc.rot.x - l.y * pc.rot.y, l.x * pc.rot.y + l.y * pc.rot.x);\n"
    "    v_uv = k[gl_VertexIndex] * 0.5 + 0.5;\n"
    "    gl_Position = vec4(p / pc.view * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
static const char k_pcm_fs[] =
    "#version 460\n"
    "layout(set = 0, binding = 0) uniform sampler2D u_pic;\n"
    "layout(push_constant) uniform PC { vec2 c; vec2 h; vec2 rot; vec2 view; vec2 ann; vec2 clip; vec2 clip2; vec2 band; float alpha; float pad; } pc;\n"
    "layout(location = 0) in vec2 v_uv;\n"
    "layout(location = 0) out vec4 o_col;\n"
    "void main() {\n"
    "    vec2 d = gl_FragCoord.xy - pc.c;\n"
    "    if (pc.ann.y > 0.0) { float rr = dot(d, d); if (rr < pc.ann.x * pc.ann.x || rr > pc.ann.y * pc.ann.y) discard; }\n"
    "    float x = floor(gl_FragCoord.x), y = floor(gl_FragCoord.y);\n"
    "    if (pc.band.y > pc.band.x && (y < pc.band.x || y >= pc.band.y)) discard;\n"
    "    if (pc.clip.y != 0.0) { float e = floor(pc.clip.x + y * 0.4040); if (pc.clip.y > 0.0 ? x >= e : x < e) discard; }\n"
    "    if (pc.clip2.y != 0.0) { float e = floor(pc.clip2.x + y * 0.4040); if (pc.clip2.y > 0.0 ? x >= e : x < e) discard; }\n"
    "    o_col = texture(u_pic, v_uv) * pc.alpha;\n"
    "}\n";
typedef struct { float c[2], h[2], rot[2], view[2], ann[2], clip[2], clip2[2], band[2], alpha, pad; } PcmPush;
static void pcm_tex_free(PcmTex *t) {
    if (t->view) vkDestroyImageView(V.device, t->view, NULL);
    if (t->img) { vkDestroyImage(V.device, t->img, NULL); vmem_free(t->mem); }
    t->img = NULL; t->view = NULL; t->w = t->h = t->ready = 0; t->mips = 0;
}
/* a BGRA8 image with its view; the descriptor set of a texture is written to it (the set is not in use: the device was waited for) */
static void pcm_image_new_mips(int w, int h, uint32_t mips, VkFlags usage, VkImage *img, VMem *mem, VkImageView *view) {
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements rq;
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_B8G8R8A8_UNORM;
    ci.extent.width = (uint32_t)w; ci.extent.height = (uint32_t)h; ci.extent.depth = 1; ci.mipLevels = mips; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKC(vkCreateImage(V.device, &ci, NULL, img));
    vkGetImageMemoryRequirements(V.device, *img, &rq);
    *mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VKC(vkBindImageMemory(V.device, *img, mem->mem, mem->off));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = *img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_B8G8R8A8_UNORM;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = mips; vi.subresourceRange.layerCount = 1;
    VKC(vkCreateImageView(V.device, &vi, NULL, view));
}
static void pcm_image_new(int w, int h, VkFlags usage, VkImage *img, VMem *mem, VkImageView *view) {
    pcm_image_new_mips(w, h, 1, usage, img, mem, view);
}
static void pcm_tex_new(PcmTex *t, int w, int h, int gen_mips) {
    pcm_tex_free(t);
    uint32_t mips = 1;
    if (gen_mips && (w > 1 || h > 1)) for (int s = w > h ? w : h; s > 1; s >>= 1) mips++;
    VkFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (mips > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    pcm_image_new_mips(w, h, mips, usage, &t->img, &t->mem, &t->view);
    t->w = w; t->h = h; t->mips = mips;
    VkDescriptorImageInfo ii = {g_gpu.smp, t->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = t->set; wr.dstBinding = 0; wr.descriptorCount = 1; wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.device, 1, &wr, 0, NULL);
}
static void pcm_mip_barrier(VkImage img, uint32_t mip, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.subresourceRange.baseMipLevel = mip; b.subresourceRange.levelCount = 1; b.subresourceRange.layerCount = 1;
    b.srcAccessMask = layout_access(from); b.dstAccessMask = layout_access(to); b.oldLayout = from; b.newLayout = to;
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static VkPipeline pcm_gpu_pipeline(void) {
    if (g_gpu.pipe) return g_gpu.pipe;
    g_gpu.vs = module_from_glsl(0, k_pcm_vs, "PC menu panel, vertex stage", &g_spv_unused);
    g_gpu.fs = module_from_glsl(1, k_pcm_fs, "PC menu panel, fragment stage", &g_spv_unused);
    if (!g_gpu.vs || !g_gpu.fs) return NULL;
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR; si.maxLod = VK_LOD_CLAMP_NONE;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    VKC(vkCreateSampler(V.device, &si, NULL, &g_gpu.smp));
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1; li.pBindings = &b;
    VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &g_gpu.dl));
    VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PcmPush)};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1; pli.pSetLayouts = &g_gpu.dl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
    VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &g_gpu.pl));
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, PCM_NTEX};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = PCM_NTEX; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
    VKC(vkCreateDescriptorPool(V.device, &dpi, NULL, &g_gpu.dp));
    for (int i = 0; i < PCM_NTEX; i++) {
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = g_gpu.dp; ai.descriptorSetCount = 1; ai.pSetLayouts = &g_gpu.dl;
        VKC(vkAllocateDescriptorSets(V.device, &ai, &g_gpu.tex[i].set));
    }
    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = g_gpu.vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = g_gpu.fs; st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1; vps.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba;
    memset(&ba, 0, sizeof ba);
    ba.blendEnable = VK_TRUE; ba.colorWriteMask = 0xf;
    ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE; ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; ba.colorBlendOp = VK_BLEND_OP_ADD;
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; ba.alphaBlendOp = VK_BLEND_OP_ADD;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1; cb.pAttachments = &ba;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2; ds.pDynamicStates = dyn;
    VkFormat cf = VK_FORMAT_B8G8R8A8_UNORM;
    VkPipelineRenderingCreateInfo ren = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ren.colorAttachmentCount = 1; ren.pColorAttachmentFormats = &cf;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    if (D.use_rp) {
        if (!g_gpu.rp) {
            VkAttachmentDescription att = {0, cf, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription sub; memset(&sub, 0, sizeof sub);
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sub.colorAttachmentCount = 1; sub.pColorAttachments = &ref;
            VkRenderPassCreateInfo rpi = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            rpi.attachmentCount = 1; rpi.pAttachments = &att; rpi.subpassCount = 1; rpi.pSubpasses = &sub;
            VKC(vkCreateRenderPass(V.device, &rpi, NULL, &g_gpu.rp));
        }
        gi.renderPass = g_gpu.rp;
    } else gi.pNext = &ren;
    gi.stageCount = 2; gi.pStages = st; gi.pVertexInputState = &vin; gi.pInputAssemblyState = &ia; gi.pViewportState = &vps;
    gi.pRasterizationState = &rs; gi.pMultisampleState = &ms; gi.pColorBlendState = &cb; gi.pDynamicState = &ds; gi.layout = g_gpu.pl;
    VkResult r = vkCreateGraphicsPipelines(V.device, NULL, 1, &gi, NULL, &g_gpu.pipe);
    if (r != VK_SUCCESS) { printf("pcmenu: THE DRIVER REFUSED the panel's pipeline (%s): the panel is composed on the CPU\n", vk_result_name(r)); fflush(stdout); g_gpu.pipe = NULL; return NULL; }
    return g_gpu.pipe;
}
/* the art into a staging buffer and its textures (render thread, once); the next present copies it across */
static void pcm_gpu_art_stage(void) {
    void *px[PCM_NART];
    int w[PCM_NART], h[PCM_NART];
    uint64_t total = 0;
    g_gpu.art_staged = 1;
    for (int i = 0; i < PCM_NART; i++) {
        px[i] = pcmenu_art_pixels(i, &w[i], &h[i]);
        if (!px[i]) { w[i] = h[i] = 0; continue; }
        g_gpu.art_off[i] = total; total += (uint64_t)w[i] * h[i] * 4;
    }
    if (!total) return;
    g_gpu.art_buf = vbuf_new(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &g_gpu.art_mem);
    for (int i = 0; i < PCM_NART; i++) {
        if (!px[i]) continue;
        memcpy((uint8_t *)g_gpu.art_mem.map + g_gpu.art_off[i], px[i], (size_t)w[i] * h[i] * 4);
        free(px[i]);
        pcm_tex_new(&g_gpu.tex[i], w[i], h[i], 1);
    }
}
/* the canvas and the layer textures at the panel's size (render thread; 0 x 0: gone) */
static void pcm_gpu_canvas(int w, int h) {
    if (g_gpu.canvas && g_gpu.cw == w && g_gpu.ch == h) return;
    cmd_wait_all();                                /* a present may still draw with them */
    if (g_gpu.canvas_fb) { vkDestroyFramebuffer(V.device, g_gpu.canvas_fb, NULL); g_gpu.canvas_fb = NULL; }
    if (g_gpu.canvas) { vkDestroyImageView(V.device, g_gpu.canvas_view, NULL); vkDestroyImage(V.device, g_gpu.canvas, NULL); vmem_free(g_gpu.canvas_mem); g_gpu.canvas = NULL; g_gpu.canvas_view = NULL; }
    for (int k = 0; k < 3; k++) pcm_tex_free(&g_gpu.tex[PCM_NART + k]);
    g_gpu.cw = w; g_gpu.ch = h; g_gpu.layers_gen = g_gpu.ground_gen = ~0u;
    if (!w || !h) return;
    pcm_image_new(w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &g_gpu.canvas, &g_gpu.canvas_mem, &g_gpu.canvas_view);
    for (int k = 0; k < 3; k++) pcm_tex_new(&g_gpu.tex[PCM_NART + k], w, h, 0);
}
static void pcm_tex_upload(PcmTex *t, VkBuffer buf, uint64_t off) {      /* the staging buffer's pixels into the texture, in the present's commands */
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.bufferOffset = off;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1;
    c.imageExtent.width = (uint32_t)t->w; c.imageExtent.height = (uint32_t)t->h; c.imageExtent.depth = 1;
    image_barrier(t->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(R.cmd, buf, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    if (t->mips > 1) {
        int mw = t->w, mh = t->h;
        for (uint32_t m = 1; m < t->mips; m++) {
            int nw = mw > 1 ? mw / 2 : 1, nh = mh > 1 ? mh / 2 : 1;
            pcm_mip_barrier(t->img, m - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1}, {{0, 0, 0}, {mw, mh, 1}},
                              {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1}, {{0, 0, 0}, {nw, nh, 1}}};
            vkCmdBlitImage(R.cmd, t->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
            pcm_mip_barrier(t->img, m - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            mw = nw; mh = nh;
        }
        pcm_mip_barrier(t->img, t->mips - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    } else {
        image_barrier(t->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    t->ready = 1;
}
/* [witchtime] from Moon River #152: the picture is 16 bits (color_depth = 16): the 8-bit canvas and staging go over it and back by
 * blits (a copy needs texels of one size) */
static int pcm_tgt16(VkImage tgt) { return tgt == g_hdr.img && g_hdr.fmt == VK_FORMAT_R16G16B16A16_UNORM; }
static void pcm_copy(VkImage src, VkImage dst, const VkImageCopy *ic, int blit) {      /* both in TRANSFER_SRC / TRANSFER_DST */
    if (!blit) { vkCmdCopyImage(R.cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, ic); return; }
    VkImageBlit b;
    memset(&b, 0, sizeof b);
    b.srcSubresource = ic->srcSubresource; b.dstSubresource = ic->dstSubresource;
    b.srcOffsets[0] = ic->srcOffset; b.srcOffsets[1].x = ic->srcOffset.x + (int32_t)ic->extent.width; b.srcOffsets[1].y = ic->srcOffset.y + (int32_t)ic->extent.height; b.srcOffsets[1].z = 1;
    b.dstOffsets[0] = ic->dstOffset; b.dstOffsets[1].x = ic->dstOffset.x + (int32_t)ic->extent.width; b.dstOffsets[1].y = ic->dstOffset.y + (int32_t)ic->extent.height; b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
}
/* the panel composed on the canvas and copied over the picture at r (in the present's commands, tgt in TRANSFER_DST) */
static void pcm_gpu_draw(VkImage tgt, const int r[4]) {
    PcmStg *st = &g_pcm.stg[g_pcm.cur];
    uint64_t one = (uint64_t)r[2] * (uint64_t)r[3] * 4;
    if (!g_gpu.art_uploaded && g_gpu.art_buf) { for (int i = 0; i < PCM_NART; i++) if (g_gpu.tex[i].img) pcm_tex_upload(&g_gpu.tex[i], g_gpu.art_buf, g_gpu.art_off[i]); g_gpu.art_uploaded = 1; }
    if (g_gpu.layers_gen != g_pcm.gen) {
        for (int k = 0; k < 2; k++) { PcmTex *t = &g_gpu.tex[PCM_NART + k]; t->ready = 0; if (g_gpu.have[k]) pcm_tex_upload(t, st->buf, one * (1 + k)); }
        g_gpu.layers_gen = g_pcm.gen;
    }
    PcmSprite sp[PCM_NSPR];
    int over = g_present_pic || g_sc_src;          /* the picture under the panel can be read (HDR or the deband: the 8-bit picture): the opening and the closing play over it */
    int n = pcmenu_gpu_scene(r[2], r[3], sp, PCM_NSPR, &over);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1;
    c.imageExtent.width = (uint32_t)r[2]; c.imageExtent.height = (uint32_t)r[3]; c.imageExtent.depth = 1;
    VkImageCopy ic;
    memset(&ic, 0, sizeof ic);
    ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ic.srcSubresource.layerCount = 1; ic.dstSubresource = ic.srcSubresource;
    ic.extent = c.imageExtent;
    image_barrier(g_gpu.canvas, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (over) {                                    /* the game's picture under the panel, and the ground as a texture */
        if (g_gpu.ground_gen != g_pcm.gen) { pcm_tex_upload(&g_gpu.tex[PCM_NART + 2], st->buf, 0); g_gpu.ground_gen = g_pcm.gen; }
        xfer_wait();                               /* after the blit of the game's picture */
        image_barrier(tgt, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        ic.srcOffset.x = r[0]; ic.srcOffset.y = r[1];
        pcm_copy(tgt, g_gpu.canvas, &ic, pcm_tgt16(tgt));
        image_barrier(tgt, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        ic.srcOffset.x = ic.srcOffset.y = 0;
    } else vkCmdCopyBufferToImage(R.cmd, st->buf, g_gpu.canvas, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);      /* the ground */
    st->serial = pcm_cmd_serial();
    image_barrier(g_gpu.canvas, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = g_gpu.canvas_view; ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent.width = (uint32_t)r[2]; ri.renderArea.extent.height = (uint32_t)r[3]; ri.layerCount = 1; ri.colorAttachmentCount = 1; ri.pColorAttachments = &ca;
    VkViewport vp = {0, 0, (float)r[2], (float)r[3], 0, 1};
    VkRect2D sc = {{0, 0}, {(uint32_t)r[2], (uint32_t)r[3]}};
    if (D.use_rp) {
        if (!g_gpu.canvas_fb) {
            VkFramebufferCreateInfo fbi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fbi.renderPass = g_gpu.rp; fbi.attachmentCount = 1; fbi.pAttachments = &g_gpu.canvas_view;
            fbi.width = (uint32_t)g_gpu.cw; fbi.height = (uint32_t)g_gpu.ch; fbi.layers = 1;
            VKC(vkCreateFramebuffer(V.device, &fbi, NULL, &g_gpu.canvas_fb));
        }
        VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = g_gpu.rp; rbi.framebuffer = g_gpu.canvas_fb; rbi.renderArea.extent.width = (uint32_t)r[2]; rbi.renderArea.extent.height = (uint32_t)r[3];
        vkCmdBeginRenderPass(R.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    } else vkCmdBeginRendering(R.cmd, &ri);
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gpu.pipe);
    vkCmdSetViewport(R.cmd, 0, 1, &vp); vkCmdSetScissor(R.cmd, 0, 1, &sc);
    for (int i = 0; i < n; i++) {
        const PcmSprite *s = &sp[i];
        PcmTex *t = s->art >= 0 && s->art < PCM_NART ? &g_gpu.tex[s->art] : s->art == -1 ? &g_gpu.tex[PCM_NART] : s->art == -2 ? &g_gpu.tex[PCM_NART + 1]
                  : s->art == -3 ? &g_gpu.tex[PCM_NART + 2] : s->art == -4 ? &g_gpu.tex[PCM_NART - 1] : NULL;
        if (!t || !t->ready) continue;
        float a = s->deg * 3.14159265f / 180;
        PcmPush pc = {{s->x + s->w / 2, s->y + s->h / 2}, {s->w / 2, s->h / 2}, {cosf(a), sinf(a)}, {(float)r[2], (float)r[3]},
                      {s->ann1 > 0 ? s->ann0 * s->w / 2 : 0, s->ann1 > 0 ? s->ann1 * s->w / 2 : 0}, {s->clip_top, s->clip_top > -1e8f ? (s->clip_right ? -1.0f : 1.0f) : 0},
                      {s->clip2_top, s->clip2_top > -1e8f ? (s->clip2_right ? -1.0f : 1.0f) : 0}, {s->y0, s->y1}, s->alpha, 0};      /* (NOCLIP: -1e9) */
        vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gpu.pl, 0, 1, &t->set, 0, NULL);
        vkCmdPushConstants(R.cmd, g_gpu.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        vkCmdDraw(R.cmd, 6, 1, 0, 0);
    }
    if (D.use_rp) vkCmdEndRenderPass(R.cmd); else vkCmdEndRendering(R.cmd);
    R.pipe_bound = NULL; R.dyn_dirty = 1; R.dyn3_dirty = 1;
    dsh_forget();
    image_barrier(g_gpu.canvas, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    ic.dstOffset.x = r[0]; ic.dstOffset.y = r[1];
    xfer_wait();                                   /* over the blit of the game's picture */
    pcm_copy(g_gpu.canvas, tgt, &ic, pcm_tgt16(tgt));
}
static void pcm_shot_write(void) {                 /* the picture copied by the last present (the GPU has finished: cmd_wait_all) */
    if (g_pcm_shot.pending != 1) return;           /* (-1: a picture asked for, not yet copied by a present) */
    g_pcm_shot.pending = 0;
    char path[300];
    snprintf(path, sizeof path, "%s/pcmenu_%03d.bmp", getenv("WT_PCMENU_SHOT"), g_pcm_shot.n++);
    BmpJob *j = malloc(sizeof *j);
    uint8_t *px = malloc((size_t)g_pcm_shot.w * g_pcm_shot.h * 4);
    if (!j || !px) { free(j); free(px); return; }
    memcpy(px, g_pcm_shot.mem.map, (size_t)g_pcm_shot.w * g_pcm_shot.h * 4);
    snprintf(j->path, sizeof j->path, "%s", path); j->px = px; j->w = g_pcm_shot.w; j->h = g_pcm_shot.h; j->bgr = 1;
    InterlockedIncrement(&g_bmp_pending);
    bmp_write_thread(j);
}
void nvn_vk_pcmenu_job(void *arg) {
    (void)arg;
    if (!V.alive) return;
    int work = pcmenu_take_work();
    if (work || g_pcm_shot.pending) cmd_wait_all();
    pcm_shot_write();
    if (work & 1) {      /* anisotropic filtering, texture_lod_bias: new samplers from now on; the old ones may still be named by cached descriptor sets */
        if (g_nsmp_old + g_nsmp <= (int)(sizeof g_smp_old / sizeof g_smp_old[0])) {
            for (int i = 0; i < g_nsmp; i++) g_smp_old[g_nsmp_old++] = g_smp[i].s;
            printf("pcmenu: %d samplers made again from now on (anisotropic_filtering %d, texture_lod_bias %.2f)\n", g_nsmp, gfx_options()->aniso, gfx_options()->texture_lod_bias);
            sampler_table_reset();
        } else printf("pcmenu: too many samplers kept already: anisotropic_filtering applies to new samplers only (all at the next start)\n");
    }
    if (work & 2) { present_mode_pick(); if (V.swapchain) swapchain_destroy(); InterlockedIncrement64(&g_vk_recreated); }
    if (work & 4) rs_apply();
    pcm_upload(!work && !g_pcm_shot.pending);
    if (g_pcm_last.win && pcmenu_is_open()) vk_present2(&g_pcm_last, 1);      /* (the hint alone rides on the game's presents) */
}
/* the panel's pixels into the staging buffer when they changed (render thread; also the first-start screen, prep_first_hold) */
static void pcm_upload(int wait) {
    int r[4];
    unsigned gen;
    int cur_kind = pcmenu_kind();
    if (!g_gpu.tried && cur_kind && cur_kind != 2) {  /* the GPU path, unless it cannot be made (kind 2 is copied directly) */
        g_gpu.tried = 1;
        const char *e = getenv("WT_PCMENU_CPU");
        g_gpu.on = !(e && atoi(e)) && pcm_gpu_pipeline() != NULL;
        pcmenu_gpu(g_gpu.on);
        printf("pcmenu: the panel is composed on the %s\n", g_gpu.on ? "GPU" : "CPU"); fflush(stdout);
    }
    if (g_gpu.art_buf && g_gpu.art_uploaded) {     /* the art reached its textures: the staging goes */
        if (wait) cmd_wait_all();
        vkDestroyBuffer(V.device, g_gpu.art_buf, NULL); vmem_free(g_gpu.art_mem); g_gpu.art_buf = VK_NULL_HANDLE;
    }
    if (!cur_kind || !V.extent.width || !V.extent.height) return;
    int kind = pcmenu_panel_size((int)V.extent.width, (int)V.extent.height, r, &gen);
    if (kind && (gen != g_pcm.gen || !g_pcm.ready || g_pcm.panel != kind)) {
        int use_gpu = g_gpu.on && kind != 2;       /* kind 2 (hint / perf overlay) copies straight to tgt; never touch g_gpu.canvas */
        int next = kind == 2 ? (g_pcm.cur ^ 1) : 0;
        PcmStg *st = &g_pcm.stg[next];
        uint64_t one = (uint64_t)r[2] * (uint64_t)r[3] * 4, need = use_gpu ? 3 * one : one;
        if (wait) pcm_stg_wait(st->serial);                             /* only wait if THIS staging slot is still in flight */
        if (need > st->size) {
            if (st->buf) { vkDestroyBuffer(V.device, st->buf, NULL); vmem_free(st->mem); }
            st->buf = vbuf_new(need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &st->mem); st->size = need; st->serial = 0;
        }
        pcmenu_panel_read(st->mem.map, r[2], r[3]);
        if (use_gpu) {                            /* the layers after the ground; the canvas and the layer textures at the panel's size */
            g_gpu.have[0] = pcmenu_layer_read(1, (uint8_t *)st->mem.map + one, r[2], r[3]);
            g_gpu.have[1] = pcmenu_layer_read(2, (uint8_t *)st->mem.map + 2 * one, r[2], r[3]);
            if (!g_gpu.art_staged) pcm_gpu_art_stage();
            pcm_gpu_canvas(r[2], r[3]);
        }
        g_pcm.cur = next;
        memcpy(g_pcm.r, r, sizeof r); g_pcm.gen = gen; g_pcm.ready = 1; g_pcm.panel = kind;
        if (kind != 2 && getenv("WT_PCMENU_SHOT")) g_pcm_shot.pending = -1;       /* the next present */
    }
}
static void pcm_vk_draw(VkImage tgt) {
    if (!g_pcm.ready || g_pcm.panel != pcmenu_kind()) return;      /* (not another screen's pixels before the next job) */
    int W = (int)V.extent.width, H = (int)V.extent.height, *r = g_pcm.r;
    if (r[0] < 0 || r[1] < 0 || r[0] + r[2] > W || r[1] + r[3] > H) return;      /* made for another window size: the next job makes it again */
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1;
    c.imageOffset.x = r[0]; c.imageOffset.y = r[1]; c.imageExtent.width = (uint32_t)r[2]; c.imageExtent.height = (uint32_t)r[3]; c.imageExtent.depth = 1;
    if (g_gpu.on && g_pcm.panel != 2 && g_gpu.canvas && g_gpu.cw == r[2] && g_gpu.ch == r[3]) pcm_gpu_draw(tgt, r);      /* (the hint is copied as drawn) */
    else {
        PcmStg *st = &g_pcm.stg[g_pcm.cur];
        xfer_wait();                               /* over the blit of the game's picture */
        if (pcm_tgt16(tgt)) {                      /* [witchtime] from Moon River #152: through an 8-bit image of the panel's size; shortcut: one a frame (the perf overlay), keep one if it shows in a profile */
            VTex *tmp = tmp_color_image(VK_FORMAT_B8G8R8A8_UNORM, 4, r[2], r[3]);
            VkImageCopy ic;
            memset(&ic, 0, sizeof ic);
            ic.srcSubresource = c.imageSubresource; ic.dstSubresource = c.imageSubresource; ic.dstOffset = c.imageOffset; ic.extent = c.imageExtent;
            c.imageOffset.x = c.imageOffset.y = 0;
            vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdCopyBufferToImage(R.cmd, st->buf, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
            vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            pcm_copy(tmp->img, tgt, &ic, 1);
            c.imageOffset = ic.dstOffset;
        } else vkCmdCopyBufferToImage(R.cmd, st->buf, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        st->serial = pcm_cmd_serial();
    }
    if (g_pcm_shot.pending == -1 && pcmenu_settled()) {      /* (the menu: once it has opened, not its slide's first frame) */
        g_pcm_shot.pending = 0;
        if (V.hdr || !g_sc_src || pcm_tgt16(tgt)) { if (!g_pcm_shot.said++) printf("pcmenu: WT_PCMENU_SHOT: the swapchain images cannot be read (no TRANSFER_SRC, HDR or a 16-bit picture): no picture\n"); return; }
        uint64_t need = (uint64_t)W * H * 4;
        if (need > g_pcm_shot.size) {
            if (g_pcm_shot.buf) { vkDestroyBuffer(V.device, g_pcm_shot.buf, NULL); vmem_free(g_pcm_shot.mem); }
            g_pcm_shot.buf = vbuf_new(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_pcm_shot.mem); g_pcm_shot.size = need;
        }
        image_barrier(tgt, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        c.imageOffset.x = c.imageOffset.y = 0; c.imageExtent.width = (uint32_t)W; c.imageExtent.height = (uint32_t)H;
        vkCmdCopyImageToBuffer(R.cmd, tgt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_pcm_shot.buf, 1, &c);
        image_barrier(tgt, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        g_pcm_shot.w = W; g_pcm_shot.h = H; g_pcm_shot.pending = 1;      /* written by the next job, after its wait */
    }
}
static void pcm_vk_free(void) {                    /* the shutdown, the device idle */
    for (int i = 0; i < PCM_STG_N; i++) if (g_pcm.stg[i].buf) {
        vkDestroyBuffer(V.device, g_pcm.stg[i].buf, NULL); vmem_free(g_pcm.stg[i].mem);
        g_pcm.stg[i].buf = VK_NULL_HANDLE; g_pcm.stg[i].size = g_pcm.stg[i].serial = 0;
    }
    if (g_pcm_shot.buf) { vkDestroyBuffer(V.device, g_pcm_shot.buf, NULL); vmem_free(g_pcm_shot.mem); g_pcm_shot.buf = VK_NULL_HANDLE; }
    if (g_gpu.art_buf) { vkDestroyBuffer(V.device, g_gpu.art_buf, NULL); vmem_free(g_gpu.art_mem); g_gpu.art_buf = VK_NULL_HANDLE; }
    for (int i = 0; i < PCM_NTEX; i++) pcm_tex_free(&g_gpu.tex[i]);
    pcm_gpu_canvas(0, 0);
    if (g_gpu.pipe) vkDestroyPipeline(V.device, g_gpu.pipe, NULL);
    if (g_gpu.rp) vkDestroyRenderPass(V.device, g_gpu.rp, NULL);
    if (g_gpu.pl) vkDestroyPipelineLayout(V.device, g_gpu.pl, NULL);
    if (g_gpu.dp) vkDestroyDescriptorPool(V.device, g_gpu.dp, NULL);
    if (g_gpu.dl) vkDestroyDescriptorSetLayout(V.device, g_gpu.dl, NULL);
    if (g_gpu.smp) vkDestroySampler(V.device, g_gpu.smp, NULL);
    if (g_gpu.vs) vkDestroyShaderModule(V.device, g_gpu.vs, NULL);
    if (g_gpu.fs) vkDestroyShaderModule(V.device, g_gpu.fs, NULL);
    g_gpu.pipe = NULL; g_gpu.rp = NULL; g_gpu.pl = NULL; g_gpu.dp = NULL; g_gpu.dl = NULL; g_gpu.smp = NULL; g_gpu.vs = g_gpu.fs = NULL;
}
