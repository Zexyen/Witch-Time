/* [witchtime] Intel XeSS Super Resolution in place of FSR 3.1's own passes (nvn_vk_fsr.c fsr_run), with the PLAYER'S
 * copy of Intel's libxess.dll (the XeSS SDK's bin/libxess.dll, 2.0 or newer, or one from a game that has XeSS). No DLL
 * of Intel's is in this repository or in a release. The declarations below are written from the SDK's documented
 * interface (xess.h, xess_vk.h: the C ABI of the DLL), not copied from it.
 *
 * upscaler = xess | xess_quality | xess_balanced | xess_performance | xess_ultra_performance (16 .. 20): the same scales,
 * jitter, motion vectors and output image as the FSR 3.1 mode of the same rank (fsr_ratio), so when XeSS cannot run here
 * (no DLL, a GPU or driver it does not take, a failed call) fsr_run goes on with FSR 3.1's passes and nothing else changes.
 * Intel Arc runs XeSS's XMX model; other GPUs its DP4a model (slower, softer).
 * XeSS frame generation and XeLL are DirectX 12 only: they cannot run in this Vulkan renderer.
 *
 * The player puts libxess.dll beside witch-time(.exe) (the folder above this program's) or beside this program.
 * Windows only.
 *
 * NOT RUN YET in Witch Time (2026-12-07): ported from Hotel Luigi (#168), tuned there on one scene on an Arc B390. */
#ifdef _WIN32
#include <stdbool.h>
#include <wchar.h>

#pragma pack(push, 8)
typedef struct XsCtx_ *XsHandle;
typedef struct { uint32_t x, y; } Xs2d;
typedef struct { uint16_t major, minor, patch, reserved; } XsVersion;
typedef struct { VkImageView view; VkImage image; VkImageSubresourceRange range; VkFormat format; unsigned width, height; } XsImage;
typedef struct {
    XsImage color, velocity, depth, exposure, responsive, output;
    float jitter_x, jitter_y, exposure_scale; uint32_t reset, in_w, in_h;
    Xs2d color_base, mv_base, depth_base, responsive_base, reserved0, out_base;
} XsExec;
typedef struct {
    Xs2d out; int quality; uint32_t flags, creation_mask, visible_mask;
    VkDeviceMemory buf_heap; uint64_t buf_off; VkDeviceMemory tex_heap; uint64_t tex_off; VkPipelineCache cache;
} XsInit;
#pragma pack(pop)
enum { XS_OK = 0, XS_IN_PROGRESS = -9, XS_ULTRA_PERFORMANCE = 100, XS_PERFORMANCE, XS_BALANCED, XS_QUALITY, XS_ULTRA_QUALITY, XS_ULTRA_QUALITY_PLUS, XS_AA };
enum { XSF_INVERTED_DEPTH = 2, XSF_LDR_INPUT_COLOR = 64, XSF_AUTOEXPOSURE = 256 };
typedef void (*XsLogFn)(const char *msg, int level);

typedef struct XsCtx { XsHandle h; LONG64 frame; } XsCtx;
static struct {
    int ok, ext;                                   /* ok: 0 not tried, 1 ready, -1 not available (logged once); ext: the device was made with XeSS's extensions */
    wchar_t dir[MAX_PATH];
    HMODULE lib; XsVersion ver;
    int (*dev_exts)(VkInstance, VkPhysicalDevice, uint32_t *, const char *const **);
    int (*dev_feats)(VkInstance, VkPhysicalDevice, void **);
    int (*create)(VkInstance, VkPhysicalDevice, VkDevice, XsHandle *);
    int (*build)(XsHandle, VkPipelineCache, bool, uint32_t);
    int (*init)(XsHandle, const XsInit *);
    int (*exec)(XsHandle, VkCommandBuffer, const XsExec *);
    int (*destroy)(XsHandle);
    int (*vel_scale)(XsHandle, float, float);
    int (*log)(XsHandle, int, XsLogFn);
    int (*optimal)(XsHandle, const Xs2d *, int, Xs2d *, Xs2d *, Xs2d *);
    int (*driver_ok)(XsHandle);
    int (*version)(XsVersion *);
    int (*status)(XsHandle);                       /* xessGetPipelineBuildStatus (XeSS 1.3+): NULL = build blocking */
    XsCtx cur, old[8];                             /* old: replaced contexts, destroyed a few frames later (commands not yet run may use them) */
    int uw, uh, mode, flags, vw, vh;               /* what the context in use was made for; vw, vh: the velocity scale last set */
    int ready; LONG64 t0;                          /* ready: the context's pipelines are built and it is initialised; t0: when it was made */
    int msgs; LONG64 runs, made;
} XS;
/* feature structures XeSS asks for beyond the 1.1 - 1.3 ones this device already has whole (VK_EXT_mutable_descriptor_type's
 * on XeSS 2 and 3); room for any such structure: vkGetPhysicalDeviceFeatures2 fills them, and every supported one is enabled */
static struct { VkStructureType sType; void *pNext; VkBool32 f[62]; } g_xess_feat[6];

static void xess_off(const char *why, int r) {
    if (XS.ok >= 0) { if (r) printf("nvn_vk_xess: XeSS is off, FSR 3.1 takes its place: %s (XeSS result %d)\n", why, r); else printf("nvn_vk_xess: XeSS is off, FSR 3.1 takes its place: %s\n", why); }
    XS.ok = -1;
}
static int xess_file(const wchar_t *dir) { wchar_t p[MAX_PATH + 16]; _snwprintf(p, MAX_PATH + 16, L"%ls\\libxess.dll", dir); p[MAX_PATH + 15] = 0; return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static int xess_find(void) {                       /* the player's libxess.dll: beside the launcher (the folder above), else beside this program */
    wchar_t exe[MAX_PATH], up[MAX_PATH];
    if (XS.dir[0]) return 1;
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return 0;
    wchar_t *s = wcsrchr(exe, L'\\');
    if (!s) return 0;
    *s = 0;
    wcscpy(up, exe);
    s = wcsrchr(up, L'\\');
    if (s) { *s = 0; if (xess_file(up)) { wcscpy(XS.dir, up); return 1; } }
    if (xess_file(exe)) { wcscpy(XS.dir, exe); return 1; }
    return 0;
}
static const char *xess_load(void) {               /* libxess.dll and its functions; NULL when loaded, else why not */
    wchar_t p[MAX_PATH + 16];
    if (XS.lib) return XS.exec ? NULL : "libxess.dll lacks a function of XeSS's Vulkan interface";
    if (!xess_find()) return "no libxess.dll beside witch-time.exe (Get XeSS in the launcher's Upscaling settings, or copy bin/libxess.dll of Intel's XeSS SDK, or one from a game that has XeSS, there; then start again)";
    _snwprintf(p, MAX_PATH + 16, L"%ls\\libxess.dll", XS.dir); p[MAX_PATH + 15] = 0;
    XS.lib = LoadLibraryExW(p, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!XS.lib) { printf("nvn_vk_xess: LoadLibrary of libxess.dll: error %lu\n", (unsigned long)GetLastError()); return "libxess.dll did not load"; }
#define XSYM(f, name) *(FARPROC *)&XS.f = GetProcAddress(XS.lib, name)
    XSYM(dev_exts, "xessVKGetRequiredDeviceExtensions"); XSYM(dev_feats, "xessVKGetRequiredDeviceFeatures"); XSYM(create, "xessVKCreateContext");
    XSYM(build, "xessVKBuildPipelines"); XSYM(init, "xessVKInit"); XSYM(destroy, "xessDestroyContext"); XSYM(vel_scale, "xessSetVelocityScale");
    XSYM(log, "xessSetLoggingCallback"); XSYM(optimal, "xessGetOptimalInputResolution"); XSYM(driver_ok, "xessIsOptimalDriver"); XSYM(version, "xessGetVersion"); XSYM(status, "xessGetPipelineBuildStatus");
    int (*ex)(XsHandle, VkCommandBuffer, const XsExec *); *(FARPROC *)&ex = GetProcAddress(XS.lib, "xessVKExecute");
#undef XSYM
    if (!XS.dev_exts || !XS.dev_feats || !XS.create || !XS.build || !XS.init || !XS.destroy || !XS.vel_scale || !XS.version || !ex)
        return "libxess.dll lacks a function of XeSS's Vulkan interface (XeSS 1.2 or newer has them)";
    XS.exec = ex;
    XS.version(&XS.ver);
    return NULL;
}
static int xess_chain_has(VkStructureType t) {
    for (VkBaseOutStructure *b = (VkBaseOutStructure *)&D.f2; b; b = b->pNext) if (b->sType == t) return 1;
    return 0;
}
/* nvn_vk_draw.c vkd_device_info, before the features are read: the extensions and feature structures XeSS asks for, only
 * with the player's libxess.dll in place (nobody else's device changes). Returns the end of the feature chain. */
static void **xess_device_exts(const VkExtensionProperties *dext, uint32_t ndext, void **tail) {
    uint32_t n = 0, added = 0, nf = 0; const char *const *names = NULL; void *chain = NULL;
    if (!xess_find()) return tail;
    { const char *why = xess_load(); if (why) { xess_off(why, 0); return tail; } }
    int r = XS.dev_exts(V.instance, V.gpu, &n, &names);
    if (r != XS_OK) { xess_off("XeSS takes no device of this GPU (its required extensions)", r); return tail; }
    for (uint32_t i = 0; i < n && names; i++) {
        int have = 0;
        for (uint32_t k = 0; k < D.next; k++) if (!strcmp(D.exts[k], names[i])) have = 1;
        if (have) continue;
        if (!has_name(dext, ndext, names[i])) { printf("nvn_vk_xess: the driver lacks %s, which XeSS asks for\n", names[i]); xess_off("the driver lacks an extension XeSS needs", 0); return tail; }
        if (D.next + 2 >= sizeof D.exts / sizeof D.exts[0]) { xess_off("no room for XeSS's extensions", 0); return tail; }      /* (two more follow in vkd_device_info, unchecked: memory budget, push descriptor) */
        D.exts[D.next++] = names[i]; added++;
    }
    /* XeSS's own list of feature structures (it makes one when given none): the ones beyond ours get a structure each */
    r = XS.dev_feats(V.instance, V.gpu, &chain);
    for (VkBaseOutStructure *b = r == XS_OK ? chain : NULL; b; b = b->pNext) {
        VkStructureType t = b->sType;
        if (t == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 || t == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES ||
            t == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES || t == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES || xess_chain_has(t)) continue;
        if (nf >= sizeof g_xess_feat / sizeof g_xess_feat[0]) break;
        g_xess_feat[nf].sType = t; *tail = &g_xess_feat[nf]; tail = &g_xess_feat[nf].pNext; nf++;
    }
    XS.ext = 1;
    printf("nvn_vk_xess: libxess.dll %u.%u.%u found in %ls: the device is made with %u more extension(s) and %u more feature structure(s) for XeSS\n",
           XS.ver.major, XS.ver.minor, XS.ver.patch, XS.dir, added, nf);
    return tail;
}
static void xess_msg(const char *m, int level) { if (level >= 2 && XS.msgs++ < 32) printf("nvn_vk_xess: Intel's %s: %s\n", level >= 3 ? "error" : "warning", m); }
static int xess_setup(void) {                      /* render thread, once */
    if (XS.ok < 0) return 0;
    { const char *why = xess_load(); if (why) { xess_off(why, 0); return 0; } }
    if (!XS.ext) { xess_off("the device was made before libxess.dll was found", 0); return 0; }
    XS.ok = 1;
    printf("nvn_vk_xess: XeSS %u.%u.%u ready (the player's libxess.dll in %ls)\n", XS.ver.major, XS.ver.minor, XS.ver.patch, XS.dir);
    return 1;
}
static void xess_retire(void) {                    /* the context in use goes to the list of the replaced */
    if (!XS.cur.h) return;
    int k = 0;
    for (int i = 0; i < 8; i++) { if (!XS.old[i].h) { k = i; break; } if (XS.old[i].frame < XS.old[k].frame) k = i; }
    if (XS.old[k].h) { vkDeviceWaitIdle(V.device); XS.destroy(XS.old[k].h); }      /* full: the oldest goes now */
    XS.old[k] = XS.cur; XS.old[k].frame = F.frame; XS.cur.h = NULL;
}
static XsImage xess_img(VkImageView view, const VTex *vt, VkImageAspectFlags aspect, int w, int h) {
    XsImage x; memset(&x, 0, sizeof x);
    x.view = view; x.image = vt->img; x.format = vt->fmt; x.width = (unsigned)w; x.height = (unsigned)h;
    x.range.aspectMask = aspect; x.range.levelCount = 1; x.range.layerCount = 1;
    return x;
}
/* fsr_run, after the motion vectors (FI_MV) and with the scene's colour and depth read-only: XeSS writes FI_OUT.
 * Returns 0 when it did not (fsr_run then runs FSR 3.1's passes). */
static int xess_run(VTex *vc, VTex *vd, int w, int h, int uw, int uh, int reset) {
    /* our ranks (native, 1.5, 1.7, 2, 3 : 1) as XeSS 1.3+'s qualities of those scales */
    static const int k_quality[5] = {XS_AA, XS_ULTRA_QUALITY, XS_QUALITY, XS_BALANCED, XS_ULTRA_PERFORMANCE};
    static int jsign = -1, mvsign;
    if (XS.ok < 0 || (XS.ok == 0 && !xess_setup())) return 0;
    VTex *mv = F.img[FI_MV].vt, *out = F.img[FI_OUT].vt;
    if (jsign < 0) { const char *e = getenv("WT_XESS_JSIGN"); jsign = e ? atoi(e) & 3 : 0; e = getenv("WT_XESS_MVSIGN"); mvsign = e && atoi(e); }
    /* HDR colour as it is (exposure 1): XeSS's own exposure (XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE) posterised Hotel Luigi's
     * lobby lights into bands on XeSS 2.0.2 (Arc B390). Depth 0 near (not inverted), vectors at the scene's size without jitter. */
    int hdr = fsr_hdr(vc), flags = hdr ? 0 : XSF_LDR_INPUT_COLOR;
    { static int fo = -2; if (fo == -2) { const char *e = getenv("WT_XESS_FLAGS"); fo = e && e[0] ? atoi(e) : -1; } if (fo >= 0) flags = fo; }      /* TEST: XeSS's init flags as given */
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    int q = k_quality[(g_rs_mode - 1) % 5];
    /* one context per output size and mode: the game's resolution levels go in as the frame's input size. Its pipelines
     * are built in the background (seconds the first time, before the driver has them cached): FSR 3.1 draws meanwhile */
    if (!XS.cur.h || XS.uw != uw || XS.uh != uh || XS.mode != g_rs_mode || XS.flags != flags) {
        XS.t0 = tk();
        xess_retire();
        XsHandle x = NULL;
        int r = XS.create(V.instance, V.gpu, V.device, &x);
        if (r != XS_OK || !x) { xess_off("the XeSS context was not created (XeSS takes no such GPU or driver)", r); return 0; }
        if (XS.log) XS.log(x, 2, xess_msg);
        if (XS.driver_ok && XS.driver_ok(x) != XS_OK && !XS.made) printf("nvn_vk_xess: Intel says this graphics driver is older than XeSS wants: update it for the best XeSS\n");
        r = XS.build(x, VK_NULL_HANDLE, XS.status == NULL, (uint32_t)flags);
        if (r != XS_OK) { XS.destroy(x); xess_off("XeSS's pipelines were not built", r); return 0; }
        XS.cur.h = x; XS.uw = uw; XS.uh = uh; XS.mode = g_rs_mode; XS.flags = flags; XS.vw = XS.vh = 0; XS.ready = 0;
    }
    if (!XS.ready) {
        LONG64 t1 = tk();
        int r = XS.status ? XS.status(XS.cur.h) : XS_OK;
        if (r == XS_IN_PROGRESS) return 0;         /* FSR 3.1 this frame */
        if (r == XS_OK) {
            XsInit in; memset(&in, 0, sizeof in);
            in.out.x = (uint32_t)uw; in.out.y = (uint32_t)uh; in.quality = q; in.flags = (uint32_t)flags;
            r = XS.init(XS.cur.h, &in);
        }
        if (r != XS_OK) { xess_off("the XeSS context did not start", r); return 0; }
        Xs2d o = {(uint32_t)uw, (uint32_t)uh}, best = {0, 0}, lo = {0, 0}, hi = {0, 0};
        if (XS.optimal) XS.optimal(XS.cur.h, &o, q, &best, &lo, &hi);
        XS.ready = 1; reset = 1;
        printf("nvn_vk_xess: context %lld ready: to %dx%d, quality %d, %s colour; XeSS's input %ux%u (from %ux%u to %ux%u), ours %dx%d; %.0f ms after it was made (initialising %.1f ms)\n",
               (long long)++XS.made, uw, uh, q, hdr ? "HDR" : "SDR", best.x, best.y, lo.x, lo.y, hi.x, hi.y, w, h,
               (double)(tk() - XS.t0) * 1000.0 / (double)fq.QuadPart, (double)(tk() - t1) * 1000.0 / (double)fq.QuadPart);
    }
    if (XS.vw != w || XS.vh != h) {                /* ours are in UV, to the previous position; XeSS takes pixels of the input */
        XS.vel_scale(XS.cur.h, mvsign ? -(float)w : (float)w, mvsign ? -(float)h : (float)h);
        XS.vw = w; XS.vh = h;
    }
    vt_layout(mv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);      /* XeSS: inputs read-only, the output general (as FI_OUT is) */
    XsExec e; memset(&e, 0, sizeof e);
    e.color = xess_img(F.col_view, vc, VK_IMAGE_ASPECT_COLOR_BIT, w, h);
    e.depth = xess_img(F.depth_view, vd, VK_IMAGE_ASPECT_DEPTH_BIT, w, h);
    e.velocity = xess_img(F.img[FI_MV].lvl[0], mv, VK_IMAGE_ASPECT_COLOR_BIT, w, h);
    e.output = xess_img(F.img[FI_OUT].lvl[0], out, VK_IMAGE_ASPECT_COLOR_BIT, uw, uh);
    e.jitter_x = jsign & 1 ? -F.k.jitterOffset[0] : F.k.jitterOffset[0];      /* pixels, as FSR and DLSS take them */
    e.jitter_y = jsign & 2 ? -F.k.jitterOffset[1] : F.k.jitterOffset[1];
    e.exposure_scale = 1.0f; e.reset = reset != 0; e.in_w = (uint32_t)w; e.in_h = (uint32_t)h;
    rc_flush();                                    /* XeSS records into the command buffer itself */
    int r = XS.exec(XS.cur.h, R.cmd, &e);
    R.pipe_bound = NULL; dsh_forget(); R.dyn_dirty = R.vi_dirty = R.dyn3_dirty = 1;      /* XeSS leaves bindings of its own in the command buffer */
    vt_layout(mv, VK_IMAGE_LAYOUT_GENERAL);
    if (r != XS_OK) { xess_off("an XeSS frame failed", r); return 0; }
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    if (XS.runs++ == 0) printf("nvn_vk_xess: first XeSS frame, %dx%d to %dx%d, jitter %.3f, %.3f px\n", w, h, uw, uh, (double)e.jitter_x, (double)e.jitter_y);
    return 1;
}
static void xess_present(void) {                   /* fsr_present: replaced contexts whose frames are done; the one in use when XeSS was turned off */
    if (XS.ok != 1) return;
    if (XS.cur.h && (g_rs_mode < 16 || g_rs_mode > 20)) xess_retire();
    for (int i = 0; i < 8; i++) if (XS.old[i].h && F.frame - XS.old[i].frame > 4) { XS.destroy(XS.old[i].h); XS.old[i].h = NULL; }
}
static void xess_shutdown(void) {                  /* fsr_shutdown: the GPU is idle */
    if (XS.ok != 1) return;
    if (XS.cur.h) XS.destroy(XS.cur.h);
    for (int i = 0; i < 8; i++) if (XS.old[i].h) XS.destroy(XS.old[i].h);
    XS.ok = 0; XS.cur.h = NULL; memset(XS.old, 0, sizeof XS.old);      /* (the DLL stays loaded: its handle and functions are kept) */
}
#else
static void **xess_device_exts(const VkExtensionProperties *dext, uint32_t ndext, void **tail) { (void)dext; (void)ndext; return tail; }
static int xess_run(VTex *vc, VTex *vd, int w, int h, int uw, int uh, int reset) {
    static int said; (void)vc; (void)vd; (void)w; (void)h; (void)uw; (void)uh; (void)reset;
    if (!said++) printf("nvn_vk_xess: XeSS is off, FSR 3.1 takes its place: this build has XeSS on Windows only\n");
    return 0;
}
static void xess_present(void) {}
static void xess_shutdown(void) {}
#endif
