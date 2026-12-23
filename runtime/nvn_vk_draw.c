/* NVN on Vulkan, the drawing part (session 2; design: plan\phases\V1_vulkan.md). Included at the end of nvn_vk.c: it uses
 * that file's device (V), loader functions and error helpers. Render thread only.
 *
 * What is here: device features, a block allocator, the stream ring (guest memory -> one mapped buffer, at most one copy
 * of a range per batch), images and views made at first use from the front end's texture source, samplers, translated
 * stages -> SPIR-V (wt_glslang.dll, cached in ..\cache\vk\spv) -> pipelines made synchronously, state tracking with
 * dynamic state, dynamic rendering, clears, draws, buffer->texture and texture->texture copies, present by blit, the
 * screenshot of the window texture, fences. Anything else stops with its name (nvn_vk_missing).
 *
 * Debug: WT_VK_DEBUG=1 turns on the checks that stand in for the validation layer that is not installed (image used
 * after destroy, barrier inside a pass, a view of an image in an unexpected layout) and prints every new pipeline. */
#include <stdarg.h>
#include <math.h>
#include "tex_decode.h"
void rpt_begin(void); void rpt_end(void); int rpt_printf(const char *fmt, ...);     /* hostrt.c: [Recomps#1] the reports in one write each */
static int have_targets_live(void);
static void cbrb_flush_cmd(void);
static void cbrb_land(int si);

#define VKD(X) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) \
    X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetDepthBias) \
    X(vkCmdSetBlendConstants) X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdSetStencilReference) X(vkCmdSetLineWidth) X(vkCmdSetCullMode) X(vkCmdSetFrontFace) \
    X(vkCmdSetPrimitiveTopology) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetDepthCompareOp) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp) \
    X(vkCmdSetDepthBiasEnable) X(vkCmdSetDepthBoundsTestEnable) X(vkCmdSetDepthBounds) X(vkCmdSetPrimitiveRestartEnable) X(vkCmdSetRasterizerDiscardEnable) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) \
    X(vkCmdClearAttachments) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdResolveImage) X(vkCmdClearDepthStencilImage) X(vkGetFenceStatus) X(vkCmdUpdateBuffer) \
    X(vkCreateComputePipelines) X(vkCmdDispatch) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkResetQueryPool) X(vkCreatePipelineCache) X(vkGetPipelineCacheData) X(vkDestroyPipelineCache) X(vkCmdCopyBuffer) \
    X(vkCreateDescriptorUpdateTemplate) X(vkUpdateDescriptorSetWithTemplate) X(vkDestroyDescriptorUpdateTemplate)
#define X(n) static PFN_##n n;
VKD(X)
#undef X
static PFN_vkCmdSetVertexInputEXT vkCmdSetVertexInputEXT;
static PFN_vkCmdDrawIndexedIndirectCount vkCmdDrawIndexedIndirectCount_; static PFN_vkCmdDrawIndirectCount vkCmdDrawIndirectCount_;      /* [witchtime] issues 132, 133: g_gpucount */
static PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR;
#include "nvn_vk_rec.c"                            /* [witchtime] issue 257, TEST (WT_VK_REC=1): the per-draw commands on a recording thread */
static PFN_vkGetPhysicalDeviceFeatures2 vkGetPhysicalDeviceFeatures2;
static PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2;
static PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties;
static PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties;
static PFN_vkGetPhysicalDeviceMemoryProperties2 vkGetPhysicalDeviceMemoryProperties2;
static PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
#define VKC(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) vk_fatal(#call, r_); } while (0)

static struct {
    VkPhysicalDeviceFeatures2 f2; VkPhysicalDeviceVulkan11Features f11; VkPhysicalDeviceVulkan12Features f12; VkPhysicalDeviceVulkan13Features f13;
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vids; VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc; VkPhysicalDeviceProvokingVertexFeaturesEXT pv;
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT iu8; VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT plr; VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT vad;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3;
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl;
    VkPhysicalDeviceFaultFeaturesEXT fault;        /* [issue 140] fault_dump */
    struct { VkStructureType sType; void *pNext; VkBool32 f[15]; } port;      /* [witchtime] VkPhysicalDevicePortabilitySubsetFeaturesKHR (vulkan_beta.h), macOS */
    const char *exts[40]; uint32_t next;
    int has_vids, has_cbc, has_pv, has_iu8, has_plr, has_vad, has_push, has_eds3, has_fault, debug;
    int has_gpl, ext_gpl, ext_so, has_budget;
    int use_rp;                                    /* [issue 55] VkRenderPass / VkFramebuffer instead of dynamic rendering (Intel Windows < 101.5000; WT_VK_RENDERPASS=0/1) */
    int intel_old;                                 /* [issue 55] Intel Windows igvk64.dll below 101.5000 (Vulkan 1.3.215, e.g. UHD 620 101.2127, Iris Xe 101.3111) */
    int intel_igpu;                                /* [issues 330, 332] Intel's Windows driver on an integrated GPU, any version */
    int sg_known; uint32_t sg_stages, sg_ops;      /* [witchtime] the stages and ops with subgroup operations (nvn_vk_m4.c vk_lone_lane / cs_no_wave) */
    int dyn_a2c;                                   /* [issue 50] alpha to coverage is dynamic state (else part of the pipeline key) */
    VkPhysicalDeviceDriverProperties drv;
    int no_switch;                                 /* [witchtime] MxIn.no_switch: Qualcomm (WT_VK_NOSWITCH=0/1 forces it) */
    int fs_test;                                   /* [witchtime] TEST: WT_VK_FSTEST=<n>: MxIn.fs_test */
    int no_wave;                                   /* [witchtime] MxIn.no_wave (WT_VK_NOWAVE=0/1) */
    int seq_all;                                   /* [witchtime] MxIn.seq_all (WT_VK_SEQALL=0/1; test) */
    int cb_ubo;                                    /* [witchtime] MxIn.cb_ubo: the graphics stages' constant buffers as uniform buffers (Adreno; WT_VK_CBUBO=0/1 forces it) */
#define CB_DT (D.cb_ubo ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
    int no_fc;                                     /* [witchtime] MxIn.no_fc: the driver has no shaderSignedZeroInfNanPreserveFloat32 (WT_VK_NOFC=0/1 forces it) */
    int gpl_opt;                                   /* [issue 444] link pipelines again with link-time optimisation: AMD's LLPC driver on Windows (WT_VK_GPL_OPT=0/1 forces it) */
    int nan_exact;                                 /* [witchtime] MxIn.nan_exact: not AMD / NVIDIA / Intel (WT_VK_NANEXACT=0/1 forces it) */
    VkPhysicalDeviceMemoryProperties mp;
} D;
static uint32_t g_ckn;                             /* ckpt, below: read at a submission */
static int g_ck_rec;                               /* WT_VK_CHECKPOINTS on any driver: records + ckpt_stuck (2 = self-test) */
static int g_ck_on;                                /* [issue 26] WT_VK_CHECKPOINTS (ckpt, after nvn_vk_m4.c) */
static int g_ck_amd;                               /* WT_VK_CHECKPOINTS with VK_AMD_buffer_marker (ckpt_markers) */
static void vkd_fail(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); printf("nvn_vk: FATAL: "); vprintf(fmt, ap); printf("\n"); va_end(ap); fflush(stdout); ExitProcess(6);
}
#define DBG_ASSERT(c, ...) do { if (D.debug && !(c)) vkd_fail(__VA_ARGS__); } while (0)
/* Session 11: the pipeline-library mode. WT_VK_GPL wins (0 = whole pipelines, the path before session 9; 1 = a library per
 * stage pair, a measurement mode; 2 = a library per stage + preparation + barrier); without it VK_GPL_DEFAULT. */
#ifndef VK_GPL_DEFAULT
#define VK_GPL_DEFAULT 2                           /* session 11: on by default where the driver has the extension (validation run s11v3 and the first-run table of V1_vulkan.md "Session 11"); -DVK_GPL_DEFAULT=0 or WT_VK_GPL=0 for the old path */
#endif
static int vk_gpl_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("WT_VK_GPL"); m = e && e[0] ? atoi(e) : VK_GPL_DEFAULT; } return m; }

/* ---------------------------------------------------------------- device features */
static void dlss_device_exts(const VkExtensionProperties *dext, uint32_t ndext);      /* nvn_vk_dlss.c */
static void **fsr4_device_exts(const VkExtensionProperties *dext, uint32_t ndext, void **tail);      /* nvn_vk_fsr4.c */
static void **xess_device_exts(const VkExtensionProperties *dext, uint32_t ndext, void **tail);      /* nvn_vk_xess.c */
static void vkd_device_info(VkDeviceCreateInfo *di, const VkExtensionProperties *dext, uint32_t ndext) {
    void **tail;
    vkGetPhysicalDeviceFeatures2 = vk_sym("vkGetPhysicalDeviceFeatures2");
    vkGetPhysicalDeviceProperties2 = vk_sym("vkGetPhysicalDeviceProperties2");
    vkGetPhysicalDeviceFormatProperties = vk_sym("vkGetPhysicalDeviceFormatProperties");
    vkGetPhysicalDeviceMemoryProperties = vk_sym("vkGetPhysicalDeviceMemoryProperties");
    vkGetPhysicalDeviceMemoryProperties2 = vk_sym("vkGetPhysicalDeviceMemoryProperties2");
    vkGetDeviceProcAddr = vk_sym("vkGetDeviceProcAddr");
    D.debug = getenv("WT_VK_DEBUG") && atoi(getenv("WT_VK_DEBUG"));
    {   /* driver identity and subgroup stages, queried first so driver-specific workarounds (issue 55, issue 50) can use them */
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        VkPhysicalDeviceVulkan11Properties p11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES};
        D.drv.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES; p2.pNext = &D.drv; D.drv.pNext = &p11;
        vkGetPhysicalDeviceProperties2(V.gpu, &p2);
        D.drv.pNext = NULL;
        D.sg_stages = p11.subgroupSupportedStages; D.sg_ops = p11.subgroupSupportedOperations; D.sg_known = 1;
        if (!(D.sg_stages & VK_SHADER_STAGE_VERTEX_BIT) || !(D.sg_stages & VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT))
            printf("nvn_vk: subgroup operations in stages 0x%x only: a vertex or tessellation stage without them is translated as a warp of one lane\n", (unsigned)D.sg_stages);
    }
    /* [issue 55] Intel's Windows Vulkan driver (igvk64.dll) below 101.5000 (driverVersion packs major = >> 14, minor = & 0x3fff;
     * UHD 620 101.2127 and Iris Xe 101.3111) crashes reading +0x68 inside vkCmdBeginRendering on the first pass after a
     * depth-only pass in the same command buffer. Fall back to VkRenderPass / VkFramebuffer there (WT_VK_RENDERPASS=0/1). */
    int intel_win = D.drv.driverID == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS;
    uint32_t intel_maj = V.props.driverVersion >> 14, intel_min = V.props.driverVersion & 0x3fffu;
    int intel_old = intel_win && (intel_maj < 101 || (intel_maj == 101 && intel_min < 5000));
    D.intel_old = intel_old;
    const char *rpe = getenv("WT_VK_RENDERPASS");
    D.use_rp = rpe && rpe[0] ? atoi(rpe) != 0 : intel_old;
    D.f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2; D.f11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    D.f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES; D.f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    D.f2.pNext = &D.f11; D.f11.pNext = &D.f12; D.f12.pNext = &D.f13; tail = &D.f13.pNext;
    D.exts[D.next++] = "VK_KHR_swapchain";
    if (has_name(dext, ndext, "VK_KHR_portability_subset")) {      /* macOS (MoltenVK): a device that has it must be given it */
        /* its features are off unless asked for, like any other: view swizzles, comparison samplers set per use and the
         * samplers' LOD bias among them (the validation layer named all three in the first scenes) */
        D.exts[D.next++] = "VK_KHR_portability_subset";
        D.port.sType = (VkStructureType)1000163000; *tail = &D.port; tail = &D.port.pNext;
    }
#define EXT(flag, name, st, stype) if (has_name(dext, ndext, name)) { D.flag = 1; D.exts[D.next++] = name; D.st.sType = stype; *tail = &D.st; tail = &D.st.pNext; }
    /* [witchtime] Qualcomm's driver (Adreno 740) feeds some attributes of a dynamic vertex input as (0, 0, 0, 1): the title's
     * text and the stage meshes vanish. Intel's old Windows drivers (< 101.5000, Vulkan 1.3.215, issue 55) also miscompile
     * dynamic vertex input. There the vertex layout is part of each pipeline (WT_VK_VIDS=1 uses the extension) */
    int vids_want = getenv("WT_VK_VIDS") ? atoi(getenv("WT_VK_VIDS")) != 0 : (V.props.vendorID != 0x5143 && !intel_old);
    if (vids_want) { EXT(has_vids, "VK_EXT_vertex_input_dynamic_state", vids, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT) }      /* WT_VK_VIDS=0, TEST: as a GPU without it (finding 116) */
    EXT(has_cbc, "VK_EXT_custom_border_color", cbc, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT)
    EXT(has_pv, "VK_EXT_provoking_vertex", pv, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT)
    EXT(has_iu8, "VK_EXT_index_type_uint8", iu8, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT)
    EXT(has_plr, "VK_EXT_primitive_topology_list_restart", plr, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT)
    EXT(has_vad, "VK_EXT_vertex_attribute_divisor", vad, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT)
    /* [issue 330] Intel integrated GPUs on Windows (igvk64.dll, e.g. 11th Gen UHD 8086:9a78 on 101.7092) leave opaque
     * 3D frame trails/ghosting with VK_EXT_extended_dynamic_state3 enabled; WT_VK_EDS3=0 alone fixes it. Keep blend /
     * write-mask / polygon / multisample state in the pipeline key there (WT_VK_EDS3=1 forces the extension back on). */
    int intel_igpu = intel_win && V.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    D.intel_igpu = intel_igpu;
    const char *eds3e = getenv("WT_VK_EDS3");
    int eds3_want = eds3e && eds3e[0] ? atoi(eds3e) != 0 : !intel_igpu;
    if (eds3_want) { EXT(has_eds3, "VK_EXT_extended_dynamic_state3", eds3, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT) }
    /* session 9: graphics pipeline libraries (nvn_vk_m4.c "graphics pipeline libraries"): stages are compiled at loading
     * without the pass formats, a draw only LINKS. Mode 2 (stage libraries) also works without extended dynamic state 3
     * (blend / write-mask / multisample state moves into the fragment output library, depth clamp into the vertex library). */
    D.ext_gpl = has_name(dext, ndext, "VK_EXT_graphics_pipeline_library") && has_name(dext, ndext, "VK_KHR_pipeline_library"); D.ext_so = has_name(dext, ndext, "VK_EXT_shader_object");
    int gpl_m = vk_gpl_mode();
    if (D.ext_gpl && !D.use_rp && (gpl_m >= 2 || (gpl_m == 1 && eds3_want))) { D.exts[D.next++] = "VK_KHR_pipeline_library"; EXT(has_gpl, "VK_EXT_graphics_pipeline_library", gpl, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT) }
    EXT(has_fault, "VK_EXT_device_fault", fault, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT)      /* [issue 140] a lost device says what faulted (fault_dump) */
#undef EXT
    {   /* [issue 26] WT_VK_CHECKPOINTS=1: draw / dispatch records on any driver (ckpt, ckpt_stuck); NVIDIA's diagnostic checkpoints where the driver has them */
        const char *e = getenv("WT_VK_CHECKPOINTS");
        g_ck_rec = e ? atoi(e) : 0;
        g_ck_on = g_ck_rec && has_name(dext, ndext, "VK_NV_device_diagnostic_checkpoints");
        if (g_ck_on) D.exts[D.next++] = "VK_NV_device_diagnostic_checkpoints";
        g_ck_amd = g_ck_rec && !g_ck_on && has_name(dext, ndext, "VK_AMD_buffer_marker");      /* phase-jump GPU hang: RADV and AMD have no checkpoints, these markers instead */
        if (g_ck_amd) D.exts[D.next++] = "VK_AMD_buffer_marker";
        if (e && atoi(e)) printf("nvn_vk: WT_VK_CHECKPOINTS=1: %s\n", g_ck_on ? "a checkpoint before every draw and dispatch (VK_NV_device_diagnostic_checkpoints); a lost device prints the last ones the GPU passed" :
                                 g_ck_amd ? "a buffer marker before every draw and dispatch (VK_AMD_buffer_marker): a wait for the GPU of over 0.5 s and a lost device print the last marker the GPU started and the last one all work before had finished (\"nvn_vk_markers:\"), and the submissions in flight (\"nvn_vk_stuck:\")" :
                                 "the driver has no VK_NV_device_diagnostic_checkpoints: records only; a wait for the GPU of over 0.5 s prints the submissions in flight and the draws of the first unfinished one (\"nvn_vk_stuck:\"; WT_VK_SPLIT=1 makes about one submission per pass)");
    }
    dlss_device_exts(dext, ndext);                 /* [witchtime] issue 190 (nvn_vk_dlss.c) */
    tail = fsr4_device_exts(dext, ndext, tail);    /* [witchtime] FSR 4 (nvn_vk_fsr4.c) */
    tail = xess_device_exts(dext, ndext, tail);    /* [witchtime] XeSS (nvn_vk_xess.c) */
    if (has_name(dext, ndext, "VK_EXT_memory_budget")) { D.has_budget = 1; D.exts[D.next++] = "VK_EXT_memory_budget"; }      /* [issue 153] vmem_report */
    if (has_name(dext, ndext, "VK_KHR_push_descriptor") && !(getenv("WT_VK_PUSH") && !atoi(getenv("WT_VK_PUSH")))) { D.has_push = 1; D.exts[D.next++] = "VK_KHR_push_descriptor"; }
    vkGetPhysicalDeviceFeatures2(V.gpu, &D.f2);                    /* every supported feature of these structures is enabled */
    if (!D.f13.dynamicRendering) D.use_rp = 1;
    D.has_vids = D.has_vids && D.vids.vertexInputDynamicState; D.has_cbc = D.has_cbc && D.cbc.customBorderColors && D.cbc.customBorderColorWithoutFormat;
    D.has_pv = D.has_pv && D.pv.provokingVertexLast; D.has_iu8 = D.has_iu8 && D.iu8.indexTypeUint8; D.has_plr = D.has_plr && D.plr.primitiveTopologyListRestart;
    D.has_fault = D.has_fault && D.fault.deviceFault; D.fault.deviceFaultVendorBinary = VK_FALSE;      /* (the binary dump is not read: not asked for) */
    /* session 4: blend / mask / polygon / multisample state out of the pipeline key, only when the GPU has ALL of these (else all stay in the key) */
    D.has_eds3 = D.has_eds3 && D.eds3.extendedDynamicState3ColorBlendEnable && D.eds3.extendedDynamicState3ColorBlendEquation && D.eds3.extendedDynamicState3ColorWriteMask && D.eds3.extendedDynamicState3PolygonMode &&
                 D.eds3.extendedDynamicState3AlphaToCoverageEnable && D.eds3.extendedDynamicState3SampleMask && (D.eds3.extendedDynamicState3DepthClampEnable || !D.f2.features.depthClamp);
    printf("nvn_vk: extended dynamic state 3 (blend enable / equation / write mask, polygon mode, alpha to coverage, sample mask, depth clamp dynamic = not in the pipeline key): %s%s\n",
           D.has_eds3 ? "yes" : "no",
           D.has_eds3 ? "" : eds3e && eds3e[0] && !atoi(eds3e) ? " (WT_VK_EDS3=0)" : !eds3_want && intel_igpu ? " (disabled by default on Intel integrated Windows drivers, issue 330; WT_VK_EDS3=1 enables it)" : "");
    D.has_gpl = D.has_gpl && D.gpl.graphicsPipelineLibrary && D.has_vids && !D.use_rp && (D.has_eds3 || gpl_m >= 2);
    printf("nvn_vk: driver support for pipelines without a hold: VK_EXT_graphics_pipeline_library %s, VK_EXT_shader_object %s, extended dynamic state 3 (all seven states) %s, vertex input dynamic state %s | pipeline libraries in use: %s\n",
           D.ext_gpl ? "yes" : "NO", D.ext_so ? "yes" : "NO", D.has_eds3 ? "yes" : "NO", D.has_vids ? "yes" : "NO", D.has_gpl ? "YES" : "no");
    {   /* [issue 50] the driver and its branch. AMD's Windows driver for RDNA 2 and older (driverInfo "(AMD proprietary shader compiler)";
         * Polaris and Vega get no other) applies alpha to coverage while the dynamic state says off: an RX 580 drew a dithered,
         * washed-out world without Bayonetta's body, and RX 470 / 570 / 580 / 590 did the same in another recomp until it took alpha
         * to coverage out of the dynamic state. Here it goes into the pipeline key (and fragment output library) on that branch, as on a GPU
         * without extended dynamic state 3. WT_VK_DYN_A2C=0 / 1 forces either way. */
        const char *e = getenv("WT_VK_DYN_A2C");
        int amd_sc = D.drv.driverID == VK_DRIVER_ID_AMD_PROPRIETARY && strstr(D.drv.driverInfo, "shader compiler") != NULL;
        D.dyn_a2c = D.has_eds3 && (e && e[0] ? atoi(e) != 0 : !(amd_sc || intel_old));
        printf("nvn_vk: driver: %s, %s (id %d); alpha to coverage: %s\n", D.drv.driverName, D.drv.driverInfo, (int)D.drv.driverID,
               !D.has_eds3 ? "in the pipeline key" : D.dyn_a2c ? "dynamic state" : e && e[0] ? "in the pipeline key (WT_VK_DYN_A2C=0)" : amd_sc ? "in the pipeline key: AMD's driver for RDNA 2 and older applies it while the dynamic state says off (issue 50)" : "in the pipeline key: Intel Windows driver below 101.5000 (issue 55)");
    }
    printf("nvn_vk: render passes: %s%s\n", D.use_rp ? "VkRenderPass / VkFramebuffer" : "dynamic rendering (vkCmdBeginRendering)",
           rpe && rpe[0] ? (D.use_rp ? " (WT_VK_RENDERPASS=1)" : " (WT_VK_RENDERPASS=0)") : !D.f13.dynamicRendering ? " (device lacks dynamicRendering)" : intel_old ? " (Intel Windows driver below 101.5000: avoids igvk64.dll crash in vkCmdBeginRendering, issue 55; WT_VK_RENDERPASS=0 forces dynamic rendering)" : "");
    /* session 11: ONE line that says which path draws and why */
    {   const char *e = getenv("WT_VK_GPL");
        int m = vk_gpl_mode();
        printf("nvn_vk_path: %s: %s (WT_VK_GPL %s; default %d; WT_VK_GPL=0 is the switch back to whole pipelines)\n",
               D.has_gpl && m >= 2 ? (D.has_eds3 ? "STAGE LIBRARIES + preparation + loading barrier (a draw links, nothing is compiled in a fight)" : "STAGE LIBRARIES (static blend/depth-clamp) + preparation + loading barrier (a draw links, nothing is compiled in a fight)") : D.has_gpl ? "PAIR LIBRARIES (WT_VK_GPL=1, a measurement mode)" : "WHOLE PIPELINES (made by the workers from the list of earlier runs; a first use can hold a frame)",
               D.use_rp ? "VkRenderPass fallback uses whole pipelines" : !m ? (e ? "turned off by WT_VK_GPL=0" : "off by default in this build") : D.has_gpl ? (e ? "asked for by WT_VK_GPL" : D.has_eds3 ? "the default: the driver has VK_EXT_graphics_pipeline_library, extended dynamic state 3 and dynamic vertex input" : "the default: the driver has VK_EXT_graphics_pipeline_library and dynamic vertex input (without extended dynamic state 3)") :
               !D.ext_gpl ? "the driver has NO VK_EXT_graphics_pipeline_library: fallen back" : !D.has_vids ? "the driver lacks dynamic vertex input: fallen back" : "WT_VK_GPL=1 requires extended dynamic state 3: fallen back", e ? e : "not set", VK_GPL_DEFAULT);
    }
    if (getenv("WT_VK_NOINT64")) D.f2.features.shaderInt64 = 0;      /* [witchtime] TEST ONLY: the translation for a GPU without it (Adreno), on any GPU */
    if (!D.f13.synchronization2) vkd_fail("the device lacks synchronization2");
    if (!D.has_vids)                               /* finding 116: AMD Polaris (RX 400/500) on Windows, older drivers */
        printf("nvn_vk: NO VK_EXT_vertex_input_dynamic_state%s: the vertex layout of a draw is part of its pipeline (numbered in ../cache/vk/vlayouts.bin); attribute divisors above 1: %s\n",
               getenv("WT_VK_VIDS") && !atoi(getenv("WT_VK_VIDS")) ? " (WT_VK_VIDS=0, a test)" : V.props.vendorID == 0x5143 ? " (not used on Qualcomm: its driver drops attributes; WT_VK_VIDS=1 uses it)" : intel_old ? " (not used on Intel Windows drivers below 101.5000, issue 55; WT_VK_VIDS=1 uses it)" : " on this GPU", D.has_vad && D.vad.vertexAttributeInstanceRateDivisor ? "yes" : "NO");
    D.nan_exact = V.props.vendorID != 0x1002 && V.props.vendorID != 0x10de && V.props.vendorID != 0x8086;
    if (getenv("WT_VK_NANEXACT")) D.nan_exact = atoi(getenv("WT_VK_NANEXACT")) != 0;
    D.no_switch = V.props.vendorID == 0x5143;
    D.cb_ubo = 0;                                  /* off: no gain measured on Turnip (an Adreno 740), WT_VK_CBUBO=1 tries it */
    if (getenv("WT_VK_CBUBO")) D.cb_ubo = atoi(getenv("WT_VK_CBUBO")) != 0;
    /* 2: stages with loops too. Turnip: the default (a Shibuya street on an Adreno 740: 17 -> 30 fps; the dispatcher keeps every register live across its loop) */
    /* AMD's frozen Windows driver for Polaris / Vega (2.0.279) gets the wave loop's quad neighbours wrong along triangle
     * edges (a dotted mesh over characters, issue 161 and Hotel Luigi #131): forward-jump fragment stages run in order there.
     * RDNA 2 on the newer driver is confirmed fine the usual way (issue 66). */
    int amd_frozen = D.drv.driverID == VK_DRIVER_ID_AMD_PROPRIETARY && V.props.vendorID == 0x1002 && V.props.driverVersion == 0x00800117;
    D.seq_all = getenv("WT_VK_SEQALL") ? atoi(getenv("WT_VK_SEQALL")) : strstr(V.props.deviceName, "Turnip") != NULL || amd_frozen;
    if (amd_frozen && D.seq_all) printf("nvn_vk: fragment stages with forward jumps only run in order (no wave loop): %s\n", getenv("WT_VK_SEQALL") ? "WT_VK_SEQALL" : "AMD's Polaris / Vega Windows driver 2.0.279 (issue 161; WT_VK_SEQALL=0 = the usual way)");
    /* [issue 444] AMD's LLPC driver on Windows: a pipeline linked from libraries without link-time optimisation writes the colour of
     * demoted pixels when the stage uses derivatives (GPUOpen-Drivers/AMD-Gfx-Drivers#126): neon blocks along edges on an RX 7900 XTX. */
    int amd_llpc = D.drv.driverID == VK_DRIVER_ID_AMD_PROPRIETARY && strstr(D.drv.driverInfo, "LLPC") != NULL;
    D.gpl_opt = D.has_gpl && (getenv("WT_VK_GPL_OPT") ? atoi(getenv("WT_VK_GPL_OPT")) != 0 : amd_llpc);
    if (D.gpl_opt) printf("nvn_vk: linked pipelines are linked again with optimisation: %s\n", getenv("WT_VK_GPL_OPT") ? "WT_VK_GPL_OPT" : "AMD's LLPC driver draws discarded pixels otherwise (issue 444; WT_VK_GPL_OPT=0 = off)");
    D.fs_test = getenv("WT_VK_FSTEST") ? atoi(getenv("WT_VK_FSTEST")) : 0;
    D.no_wave = getenv("WT_VK_NOWAVE") && atoi(getenv("WT_VK_NOWAVE"));
    if (V.props.limits.maxUniformBufferRange < 65536 || 256 /* RING_ALIGN */ % (V.props.limits.minUniformBufferOffsetAlignment ? V.props.limits.minUniformBufferOffsetAlignment : 1)) D.cb_ubo = 0;
    printf("nvn_vk: constant buffers of the graphics stages: %s\n", D.cb_ubo ? "uniform buffers" : "storage buffers");
    if (getenv("WT_VK_NOSWITCH")) D.no_switch = atoi(getenv("WT_VK_NOSWITCH")) != 0;
    if (!D.f2.features.textureCompressionBC) nvn_vk_missing("a GPU without BC texture compression");
    printf("nvn_vk: texture compression: BC %d, ETC2 %d, ASTC LDR %d\n", (int)D.f2.features.textureCompressionBC, (int)D.f2.features.textureCompressionETC2, (int)D.f2.features.textureCompressionASTC_LDR);
    {   /* [witchtime] the subgroups the translated shaders' warp operations (SHFL / VOTE / lane masks) run in */
        PFN_vkGetPhysicalDeviceProperties2 gp2 = vk_sym("vkGetPhysicalDeviceProperties2");
        VkPhysicalDeviceFloatControlsProperties fc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES};
        VkPhysicalDeviceSubgroupProperties sg = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, &fc};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sg};
        if (gp2) { gp2(V.gpu, &p2); printf("nvn_vk: subgroups: size %u, stages 0x%x (fragment %d, compute %d), operations 0x%x (ballot %d, shuffle %d, vote %d), quad operations in all stages %d\n", sg.subgroupSize, (unsigned)sg.supportedStages, !!(sg.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT), !!(sg.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT), (unsigned)sg.supportedOperations, !!(sg.supportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT), !!(sg.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT), !!(sg.supportedOperations & VK_SUBGROUP_FEATURE_VOTE_BIT), (int)sg.quadOperationsInAllStages); }
        D.no_fc = gp2 && !fc.shaderSignedZeroInfNanPreserveFloat32;
        if (getenv("WT_VK_NOFC")) D.no_fc = atoi(getenv("WT_VK_NOFC")) != 0;
        printf("nvn_vk: float controls: 32-bit SignedZeroInfNanPreserve offered %d, in the shaders %d\n", (int)fc.shaderSignedZeroInfNanPreserveFloat32, !D.no_fc);
    }
    di->enabledExtensionCount = D.next; di->ppEnabledExtensionNames = D.exts; di->pNext = &D.f2;
    printf("nvn_vk: features: vertex input dynamic %d, custom border colour %d, provoking vertex last %d, 8-bit indices %d, list restart %d, ASTC %d, depth clamp %d, wide lines %d, robust buffers %d\n",
           D.has_vids, D.has_cbc, D.has_pv, D.has_iu8, D.has_plr, (int)D.f2.features.textureCompressionASTC_LDR, (int)D.f2.features.depthClamp, (int)D.f2.features.wideLines, (int)D.f2.features.robustBufferAccess);
}

/* ---------------------------------------------------------------- memory: 64 MB blocks per memory type and class, first fit */
typedef struct { int block; uint64_t off, size; void *map; VkDeviceMemory mem; } VMem;
typedef struct { VkDeviceMemory mem; uint64_t size; void *map; uint32_t type; int cls, nfree, used, sys; struct { uint64_t off, size; } fr[512]; } VBlock;
static VBlock *g_blk[2048];
static int g_nblk;
static LONG64 g_mem_total, g_mem_leak, g_mem_sys, g_mem_used;      /* allocated in blocks; lost to full free lists; of the total in system memory; handed out */
static uint32_t g_vram_full;      /* [issue 22] bit per memory type: a new block of it failed with VK_ERROR_OUT_OF_DEVICE_MEMORY; cleared when a block is freed */
/* [issue 153] a new block of `size` would pass the driver's budget for this type's heap (VK_EXT_memory_budget). Windows
 * drivers refuse nothing there: a 4 GB card went on to 3810 MB without one failed call, and Windows moved memory by itself.
 * WT_VK_BUDGET=0: not looked at; WT_VK_BUDGET=N, TEST: a budget of N MB. */
static int vmem_over_budget(uint32_t type, uint64_t size) {
    static LONG64 test = -1;
    if (test < 0) { const char *e = getenv("WT_VK_BUDGET"); test = e ? (LONG64)atoi(e) << 20 : 1; }
    if (!test || !D.has_budget) return 0;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT bu = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 m2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &bu};
    vkGetPhysicalDeviceMemoryProperties2(V.gpu, &m2);
    uint32_t h = D.mp.memoryTypes[type].heapIndex;
    uint64_t budget = test > 1 ? (uint64_t)test : bu.heapBudget[h];
    return budget && bu.heapUsage[h] + size > budget;      /* (a driver that reports no budget: 0) */
}
static VMem vmem_alloc(VkMemoryRequirements rq, VkFlags want, int cls) {
    VMem m = {-1, 0, 0, NULL, NULL};
    uint32_t type = 32, t0, alt = 32;
    for (uint32_t i = 0; i < D.mp.memoryTypeCount && type == 32; i++) if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & want) == want) type = i;
    if (type == 32) vkd_fail("no memory type for flags 0x%x (bits 0x%x)", (unsigned)want, (unsigned)rq.memoryTypeBits);
    /* [issue 22] when video memory is full, system memory the GPU reads over the bus: slower, but the game goes on (a GPU without
     * ASTC holds the decoded RGBA8 textures, 16-25 times the size of the 8x8 / 10x10 blocks: 6.7 GB in a fight) */
    for (uint32_t i = 0; i < D.mp.memoryTypeCount && alt == 32 && (D.mp.memoryHeaps[D.mp.memoryTypes[type].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT); i++)
        if ( (rq.memoryTypeBits >> i & 1) && !(D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) &&
            (D.mp.memoryTypes[i].propertyFlags & want & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == (want & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) alt = i;
    t0 = type;
    uint64_t al = rq.alignment < 256 ? 256 : rq.alignment;
    for (int pass = 0; pass < 2; pass++) {
        for (int b = 0; b < g_nblk; b++) {
            VBlock *k = g_blk[b];
            if (!k || (k->type != t0 && !(g_vram_full >> t0 & 1 && k->type == alt)) || k->cls != cls) continue;
            for (int i = 0; i < k->nfree; i++) {
                uint64_t start = (k->fr[i].off + al - 1) / al * al, end = k->fr[i].off + k->fr[i].size;
                if (start + rq.size > end) continue;
                uint64_t head = start - k->fr[i].off, tail = end - (start + rq.size);
                if (head && tail) { if (k->nfree == 512) continue; memmove(&k->fr[i + 2], &k->fr[i + 1], sizeof k->fr[0] * (size_t)(k->nfree - i - 1)); k->nfree++; k->fr[i].size = head; k->fr[i + 1].off = start + rq.size; k->fr[i + 1].size = tail; }
                else if (head) k->fr[i].size = head;
                else if (tail) { k->fr[i].off = start + rq.size; k->fr[i].size = tail; }
                else { memmove(&k->fr[i], &k->fr[i + 1], sizeof k->fr[0] * (size_t)(k->nfree - i - 1)); k->nfree--; }
                m.block = b; m.off = start; m.size = rq.size; m.mem = k->mem; m.map = k->map ? (uint8_t *)k->map + start : NULL; k->used++; g_mem_used += (LONG64)rq.size;
                return m;
            }
        }
        if (pass) break;
        int b = 0;
        while (b < g_nblk && g_blk[b]) b++;
        if (b == 2048) vkd_fail("out of memory blocks");
        VBlock *k = calloc(1, sizeof *k);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        k->size = rq.size > (16u << 20) ? rq.size : (64u << 20); k->type = type; k->cls = rq.size > (16u << 20) ? 100 + b : cls;      /* large: a block of its own */
        ai.allocationSize = k->size; ai.memoryTypeIndex = type;
        static LONG64 cap = -1;      /* WT_VK_VRAM_MB=N, TEST: video memory as full past N MB (a smaller card) */
        if (cap < 0) { const char *e = getenv("WT_VK_VRAM_MB"); cap = e ? (LONG64)atoi(e) << 20 : 0; }
        int over = alt != 32 && !(g_vram_full >> type & 1) && vmem_over_budget(type, k->size);      /* [issue 153] */
        VkResult r = alt != 32 && (over || g_vram_full >> type & 1 || (cap && g_mem_total - g_mem_sys + (LONG64)k->size > cap)) ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vkAllocateMemory(V.device, &ai, NULL, &k->mem);
        if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY && alt != 32) {
            static int said;      /* (a freed block clears the state: not a line for every turn) */
            if (!(g_vram_full >> type & 1) && said++ < 20)
                printf("nvn_vk: video memory full (a %llu MB block of memory type %u %s; %lld MB allocated, %lld MB of it in system memory): new blocks go to memory type %u in system memory until a block is freed\n",
                       (unsigned long long)(k->size >> 20), type, over ? "would pass the driver's budget (WT_VK_BUDGET=0: not looked at)" : "failed", (long long)(g_mem_total >> 20), (long long)(g_mem_sys >> 20), alt);
            g_vram_full |= 1u << type;
            type = k->type = ai.memoryTypeIndex = alt;
            r = vkAllocateMemory(V.device, &ai, NULL, &k->mem);
            if (r == VK_SUCCESS) { k->sys = 1; g_mem_sys += (LONG64)k->size; }
        }
        if (r != VK_SUCCESS) vkd_fail("vkAllocateMemory of %llu MB (type %u): %s; %lld MB allocated so far", (unsigned long long)(k->size >> 20), type, vk_result_name(r), (long long)(g_mem_total >> 20));
        if (D.mp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) VKC(vkMapMemory(V.device, k->mem, 0, VK_WHOLE_SIZE, 0, &k->map));
        k->nfree = 1; k->fr[0].off = 0; k->fr[0].size = k->size;
        g_blk[b] = k; if (b == g_nblk) g_nblk++;
        g_mem_total += (LONG64)k->size;
        cls = k->cls;
    }
    vkd_fail("allocation of %llu bytes failed in a fresh block", (unsigned long long)rq.size);
    return m;
}
static void vmem_free(VMem m) {
    if (m.block < 0) return;
    VBlock *k = g_blk[m.block];
    g_mem_used -= (LONG64)m.size;
    if (--k->used == 0 && k->cls >= 100) { vkFreeMemory(V.device, k->mem, NULL); g_mem_total -= (LONG64)k->size; g_vram_full = 0; if (k->sys) g_mem_sys -= (LONG64)k->size; free(k); g_blk[m.block] = NULL; return; }
    int i = 0;
    while (i < k->nfree && k->fr[i].off < m.off) i++;
    if (i > 0 && k->fr[i - 1].off + k->fr[i - 1].size == m.off) { k->fr[i - 1].size += m.size; if (i < k->nfree && k->fr[i].off == m.off + m.size) { k->fr[i - 1].size += k->fr[i].size; memmove(&k->fr[i], &k->fr[i + 1], sizeof k->fr[0] * (size_t)(k->nfree - i - 1)); k->nfree--; } return; }
    if (i < k->nfree && k->fr[i].off == m.off + m.size) { k->fr[i].off = m.off; k->fr[i].size += m.size; return; }
    if (k->nfree == 512) { g_mem_leak += (LONG64)m.size; return; }
    memmove(&k->fr[i + 1], &k->fr[i], sizeof k->fr[0] * (size_t)(k->nfree - i)); k->nfree++;
    k->fr[i].off = m.off; k->fr[i].size = m.size;
}
/* [issue 153] what the blocks hold, per class (0 images, 1-4 buffers, "own" = one allocation above 16 MB each), and what the
 * driver says of the video memory heap (VK_EXT_memory_budget: every process's use counts against the budget) */
static void vmem_report(long long frame) {
    static const char *nm[6] = {"images", "buffers", "staging", "copies", "kept vertex", "own"};
    LONG64 tot[6] = {0}, fre[6] = {0}; int n[6] = {0}, empty[6] = {0};
    for (int b = 0; b < g_nblk; b++) {
        VBlock *k = g_blk[b]; if (!k) continue;
        int c = k->cls >= 100 ? 5 : k->cls > 4 ? 4 : k->cls;
        n[c]++; tot[c] += (LONG64)k->size; empty[c] += !k->used;
        for (int i = 0; i < k->nfree; i++) fre[c] += (LONG64)k->fr[i].size;
    }
    printf("nvn_vk_mem: frame %lld: %lld MB in blocks, %lld MB handed out, %lld KB lost to full free lists |", frame, (long long)(g_mem_total >> 20), (long long)(g_mem_used >> 20), (long long)(g_mem_leak >> 10));
    for (int c = 0; c < 6; c++) if (n[c]) printf(" %s: %d blocks %lld MB (%lld MB free, %d empty)", nm[c], n[c], (long long)(tot[c] >> 20), (long long)(fre[c] >> 20), empty[c]);
    if (D.has_budget) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT bu = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 m2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &bu};
        vkGetPhysicalDeviceMemoryProperties2(V.gpu, &m2);
        for (uint32_t i = 0; i < m2.memoryProperties.memoryHeapCount; i++)
            printf(" | heap %u (%s, %llu MB): this process %llu MB of a budget of %llu MB", (unsigned)i, m2.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? "video" : "system",
                   (unsigned long long)(m2.memoryProperties.memoryHeaps[i].size >> 20), (unsigned long long)(bu.heapUsage[i] >> 20), (unsigned long long)(bu.heapBudget[i] >> 20));
    } else printf(" | the driver has no VK_EXT_memory_budget");
    printf("\n");
}
/* How fast the CPU writes into video memory it maps (device local + host visible: all of it with resizable BAR), in GB/s:
 * a memcpy of 16 MB into memory type t, the best of three; 0: not measured. Over a narrow link that is slow: Hotel Luigi
 * measured an RTX 5070 Ti on PCIe 4.0 x4 (an external GPU) at 0.85 GB/s, 16.4 ms a frame of vertex streams in such
 * memory, 1.7 ms with the ring in system memory and copied by the GPU (WT_VK_RING_DEV). */
static double bar_write_gbs(uint32_t t) {
    const size_t n = 16u << 20;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkDeviceMemory m = VK_NULL_HANDLE;
    void *p = NULL, *src = malloc(n);
    double best = 0;
    ai.allocationSize = n; ai.memoryTypeIndex = t;
    if (src && vkAllocateMemory(V.device, &ai, NULL, &m) == VK_SUCCESS && vkMapMemory(V.device, m, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS) {
        LARGE_INTEGER fq, t0, t1; QueryPerformanceFrequency(&fq);
        memset(src, 0x5a, n);
        memcpy(p, src, n);                         /* the first touch of the mapping */
        for (int r = 0; r < 3; r++) {
            QueryPerformanceCounter(&t0); memcpy(p, src, n); QueryPerformanceCounter(&t1);
            double sec = (double)(t1.QuadPart - t0.QuadPart) / (double)fq.QuadPart, g = sec > 0 ? (double)n / sec / 1e9 : 0;
            if (g > best) best = g;
        }
    }
    if (m) vkFreeMemory(V.device, m, NULL);        /* (unmaps it) */
    free(src);
    return best;
}
/* 1: the CPU writes into the device's mapped video memory (a type of >= 2 GB, resizable BAR) at under 3 GB/s, so what it
 * fills every frame (the stream ring, the compute buffers) goes in system memory and the GPU copies it over. Measured
 * once; WT_VK_BARSLOW=0 / 1 says it instead. A desktop slot (PCIe x16) writes several times faster. */
static int bar_slow(void) {
    static int slow = -1;
    if (slow >= 0) return slow;
    const char *e = getenv("WT_VK_BARSLOW");
    if (e) { slow = atoi(e) != 0; printf("nvn_vk: WT_VK_BARSLOW=%d\n", slow); return slow; }
    if (!D.mp.memoryTypeCount) return 0;          /* (not read yet: asked again later) */
    slow = 0;
    if (V.props.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) return slow;      /* (an integrated GPU's memory is the system's) */
    VkFlags dl = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
        if ((D.mp.memoryTypes[i].propertyFlags & dl) == dl && D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >= (2ull << 30)) {
            double w = bar_write_gbs(i);
            slow = w > 0 && w < 3.0;
            printf("nvn_vk: the CPU writes into mapped video memory (type %u) at %.2f GB/s: %s\n", i, w,
                   slow ? "slow (a narrow link, as an external GPU's): the per-frame buffers stay in system memory and the GPU copies them (WT_VK_BARSLOW=0: in video memory)" : "fast enough");
            break;
        }
    return slow;
}
static VkBuffer vbuf_new(uint64_t size, VkFlags usage, VMem *mem) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkBuffer b;
    VkMemoryRequirements rq;
    bi.size = size; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VKC(vkCreateBuffer(V.device, &bi, NULL, &b));
    vkGetBufferMemoryRequirements(V.device, b, &rq);
    VkFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    {   /* Round "four players" (P3): WT_VK_BUFMEM (default 2: on unless bar_slow; 1 on; 0 off) puts the buffers the GPU reads vertices
         * from (the stream ring) into a memory type that is DEVICE_LOCAL as well as host visible, when the device has one
         * whose heap is at least 2 GB (the whole video memory mapped; a 256 MB window is not enough for the ring). Without
         * it the first host-visible type is taken, which on a discrete GPU is system memory the GPU reads over the bus at
         * every draw. Nothing but 4-byte words per compute dispatch is read back from the ring by the CPU. */
        static int mode = -1;
        if (mode < 0) { const char *e = getenv("WT_VK_BUFMEM"); mode = e ? atoi(e) : 2; }      /* default on since run p15t_ica_bufmem / ica_final (state hash identical, 0 flashes, GPU 12.5 -> 9.7 ms); =0: as before; 2 (default): on unless the CPU writes into that memory slowly (bar_slow) */
        if (mode == 2 && (usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) && bar_slow()) {
            printf("nvn_vk: the stream ring stays in system memory: the CPU writes slowly into mapped video memory (WT_VK_BUFMEM=1: there all the same)\n");
            mode = 0;
        }
        if (mode >= 1 && (usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) {
            VkFlags dl = want | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
                if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & dl) == dl && D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >= (2ull << 30)) {
                    want = dl;
                    printf("nvn_vk: WT_VK_BUFMEM=1: a %llu MB buffer (usage 0x%x) in memory type %u (device local + host visible, heap %llu MB)\n", (unsigned long long)(size >> 20), (unsigned)usage, i,
                           (unsigned long long)(D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >> 20));
                    break;
                }
            if (want != dl) printf("nvn_vk: WT_VK_BUFMEM=1: no device-local host-visible memory type with a heap of 2 GB: a %llu MB buffer stays in system memory\n", (unsigned long long)(size >> 20));
        }
    }
    if (usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT) {      /* [Recomps#1] a read-back buffer: the CPU reads it, so host-cached memory
                                                             * when there is one (uncached write-combined memory reads at a few hundred MB/s) */
        VkFlags hc = want | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
            if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & hc) == hc) { want = hc; break; }
    }
    *mem = vmem_alloc(rq, want, 1);
    VKC(vkBindBufferMemory(V.device, b, mem->mem, mem->off));
    return b;
}

/* ---------------------------------------------------------------- command buffers in flight */
#define NSLOT 16
#define BUFSET_PAGE 128
#define BUFSET_PAGES 16
typedef struct {
    VkCommandBuffer cmd, up; VkFence fence;         /* up: finding 140, copies submitted before cmd */
    VkDescriptorPool pool[16]; int npool, ipool, pending, up_rec, up_ovl; uint64_t serial; LONG64 ts_frame;
    uint32_t ck0, ck1;                              /* WT_VK_CHECKPOINTS: its records are the markers ck0 + 1 .. ck1 */
    uint32_t bc0, bc1;                              /* [issue 398] WT_VK_BREADCRUMB: GPU breadcrumb range (bc0 + 1 .. bc1) */
    VkDescriptorPool buf_pool[BUFSET_PAGES]; VkDescriptorSet buf_set[BUFSET_PAGES * BUFSET_PAGE];
    unsigned buf_used, buf_count; int buf_full;
} Slot;
typedef struct VTex VTex;
static struct {
    Slot slot[NSLOT]; int cur, recording; uint64_t serial, done;      /* serial: number of the last submission; done: every submission up to here has finished */
    VkCommandBuffer cmd;
    /* stream ring */
    VkBuffer ring, ring_dev, ring_gpu; VMem ring_mem, ring_dev_mem; uint64_t ring_pos, ring_sub_pos, ring_size; uint32_t gen, ring_gen, tex_mem_gen, vrc_gen;      /* ring_gpu: what the GPU reads (ring_dev, the VRAM mirror, or ring); ring_sub_pos: ring bytes from here not mirrored yet */
    struct { uint64_t addr, size, off; uint32_t gen; } acache[8192];
    uint16_t acache_used[8192]; int acache_n; uint64_t acache_lo, acache_hi;
    VkBuffer zero; VMem zero_mem;
    VkBuffer wmbuf; VkDeviceMemory wm_devmem; void *wm_map; uint64_t wm_pos, wm_size;      /* [issue 251] dedicated BAR VRAM write-mask ring when R.ring is in host memory */
    /* pass */
    int in_pass, pass_w, pass_h, pass_has_depth;
    int pass_rs; float pass_sx, pass_sy;           /* track O: the pass draws into scaled images (pass_w, pass_h are the images'; sx, sy = image / game) */
    uint32_t pass_draws, pass_flags; int pass_first_vs, pass_first_fs, pass_last_vs, pass_last_fs; uint64_t pass_last_vs_hb, pass_last_fs_hb;      /* [issue 398] breadcrumb summary for the open pass */
    /* NVN state as left by the commands executed so far */
    TexPool *tpool; SamplerPool *spool;
    Prog *prog[6];
    Range ubo[6][16], ssbo[6][32], vbuf[32];
    uint64_t nvn_tex[6][32], c2[6][112];
    uint32_t tex_int[6], tex_sint[6];
    uint32_t patch;                                /* [witchtime] nvnCommandBufferSetPatchSize */
    uint32_t vattr[32]; int nattr;
    struct { uint32_t stride, divisor; } vstream[32];
    uint64_t ds; uint32_t chanmask, sample_mask;
    int sref[2], svmask[2], swmask[2];
    float alpha_ref; int alpha_func;
    uint8_t blend[8][8], blend_on, logic, poly[4], ms[24];
    float viewport[4], drange[2], blendc[4], point_size, line_width, polyoff[3];
    int scissor[4], have_viewport, have_scissor, rast_discard, depth_clamp, restart, render_off;
    int dbounds_on; float dbounds[2];             /* [witchtime] nvnCommandBufferSetDepthBounds */
    uint64_t nvn_img[6][8]; int pass_stores;      /* [witchtime] image handles bound per stage (nvnCommandBufferBindImage); the open pass has storage image writes */
    int null_w, null_h;                            /* [witchtime] size of a pass without render targets (from the viewport of its draw) */
    int ncol; TargetRef col[8], depth; int have_targets;
    int64_t row_stride, image_stride;
    int dyn_dirty, vi_dirty, dyn3_dirty, dyn3_samples;      /* dyn3: the extended-dynamic-state-3 group (blend, masks, polygon mode, multisample) */
    uint32_t vi_ver, vi_attr_ver, vi_ints, vi_sints, vi_streams;
    void *pipe_bound;
    LONG64 frame_draws, frame_skipped, frame_clears, pipelines, modules, uploads, upload_bytes, images, images_live, views, ring_wraps, ring_waits, ring_wait_ticks, feedback, flushes, sets;
    LONG64 sets_reused, tset_collisions, dummy_kind;
    LONG64 dispatches, cb_bytes, cb_syncs, cb_draws, cb_made, cb_waits, cb_wait_ticks, cb_guest_words, cb_conflict_words, readbacks;
} R;

/* [Recomps#1] NVN counter type 1 (SAMPLES_PASSED) as Vulkan occlusion queries. NVN counts from ResetCounter to each
 * ReportCounter across any number of passes, and the GPU writes the NVNcounterData {count, timestamp} when it reaches the
 * report. A Vulkan query must begin and end inside one render pass instance, so while the counter runs every render pass
 * gets its own query (begun after vkCmdBeginRendering, ended before vkCmdEndRendering, and ended / begun again around a
 * report inside a pass). Each command-buffer slot keeps the counter events in recording order (query, reset, report); when
 * its fence has signalled (slot_wait, in submission order), the events are replayed on the host: query results are added
 * to the running count, a reset clears it, a report writes it to guest memory. So nothing waits for the GPU at a report,
 * and a report is in guest memory before any sync that follows it on the queue is seen as signalled. */
#define OQ_MAX 512
#define OQ_EV_MAX 1024
enum { OQ_EV_RESET = -1, OQ_EV_REPORT = -2 };
typedef struct { int q; uint64_t addr; } OqEv;
static VkQueryPool g_oq_pool;
static int g_oq_on, g_oq_open = -1;               /* the counter runs; the query open in the current pass (-1 none) */
static int g_oq_used[NSLOT];                      /* queries of each slot used since its reset */
static OqEv g_oq_ev[NSLOT][OQ_EV_MAX];
static int g_oq_nev[NSLOT];
static uint64_t g_oq_run;                         /* the counter as the GPU has reached it */
static LONG64 g_oq_queries, g_oq_reports, g_oq_lost;
static int g_oq_enabled = -1;                      /* [issue 398] WT_VK_OQ=0 disables GPU occlusion queries (SAMPLES_PASSED writes 0; Intel Gen9 test) */
static int oq_enabled(void) {
    if (g_oq_enabled < 0) {
        const char *e = getenv("WT_VK_OQ");
        g_oq_enabled = !(e && !atoi(e));
        if (!g_oq_enabled) printf("nvn_vk: occlusion queries (SAMPLES_PASSED) disabled (WT_VK_OQ=0)\n");
    }
    return g_oq_enabled;
}
static int oq_event(int q, uint64_t addr) {
    if (g_oq_nev[R.cur] == OQ_EV_MAX) { g_oq_lost++; return 0; }
    OqEv *e = &g_oq_ev[R.cur][g_oq_nev[R.cur]++];
    e->q = q; e->addr = addr;
    return 1;
}
static void oq_begin(void) {
    if (!oq_enabled() || !g_oq_on || g_oq_open >= 0 || !R.in_pass) return;
    if (!g_oq_pool) {
        VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qi.queryType = VK_QUERY_TYPE_OCCLUSION; qi.queryCount = NSLOT * OQ_MAX;
        if (!D.f12.hostQueryReset) { nvn_vk_missing("SAMPLES_PASSED counters on a GPU without hostQueryReset"); return; }
        VKC(vkCreateQueryPool(V.device, &qi, NULL, &g_oq_pool)); vkResetQueryPool(V.device, g_oq_pool, 0, NSLOT * OQ_MAX);
    }
    if (g_oq_used[R.cur] == OQ_MAX || !oq_event(g_oq_used[R.cur], 0)) { g_oq_lost++; return; }
    g_oq_open = g_oq_used[R.cur]++;
    vkCmdBeginQuery(R.cmd, g_oq_pool, (uint32_t)(R.cur * OQ_MAX + g_oq_open), D.f2.features.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    g_oq_queries++;
}
static void oq_end(void) {
    if (g_oq_open < 0) return;
    vkCmdEndQuery(R.cmd, g_oq_pool, (uint32_t)(R.cur * OQ_MAX + g_oq_open));
    g_oq_open = -1;
}
static uint64_t vk_now_ns(void);
static void oq_poll(void);
static void ring_inval_all(void);
static void ring_inval_range(uint64_t addr, uint64_t size);
static void oq_land(int si) {                     /* slot_wait: the slot's GPU work has finished */
    int n = g_oq_used[si];
    static uint64_t r[OQ_MAX];
    if (!g_oq_nev[si]) return;
    if (n) {
        /* [issue 327] The slot's fence has already signalled in slot_wait. Read without WAIT_BIT first so a lost
         * device or unwritten query on old Intel Windows drivers (igvk64.dll < 101.5000) does not busy-spin 5+ s
         * in vkGetQueryPoolResults; retry with WAIT_BIT only on VK_NOT_READY when not on old Intel, and never
         * swallow VK_ERROR_DEVICE_LOST. */
        VkResult qr = vkGetQueryPoolResults(V.device, g_oq_pool, (uint32_t)(si * OQ_MAX), (uint32_t)n, sizeof r[0] * (size_t)n, r, 8, VK_QUERY_RESULT_64_BIT);
        if (qr == VK_NOT_READY && !D.intel_old)
            qr = vkGetQueryPoolResults(V.device, g_oq_pool, (uint32_t)(si * OQ_MAX), (uint32_t)n, sizeof r[0] * (size_t)n, r, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        if (qr == VK_ERROR_DEVICE_LOST) vk_fatal("vkGetQueryPoolResults", qr);
        if (qr != VK_SUCCESS) {
            static int oq_nr_logged;
            if (qr == VK_NOT_READY && D.intel_old && oq_nr_logged++ < 5)
                printf("nvn_vk: oq_land: %d occlusion queries returned VK_NOT_READY after fence on old Intel (zeroed)\n", n);
            memset(r, 0, sizeof r[0] * (size_t)n);
        }
    }
    for (int i = 0; i < g_oq_nev[si]; i++) {
        OqEv *e = &g_oq_ev[si][i];
        if (e->q >= 0) g_oq_run += r[e->q];
        else if (e->q == OQ_EV_RESET) g_oq_run = 0;
        else if (e->addr) { uint64_t d[2] = {g_oq_run, vk_now_ns()}; memcpy((void *)(uintptr_t)e->addr, d, 16); ring_inval_range(e->addr, 16); }
    }
    g_oq_nev[si] = 0;
}
/* [Recomps#1] findings 118-119: texels the game reads on the CPU. On the Switch the GPU writes a texture's memory and the CPU can map
 * its pool and read it: Bayonetta 2 downsamples its linear depth into a pitch-linear (flag 0x10) 1280x720 R32F texture every frame
 * and reads it (game 0x710098919c) to size its shadow cascades, and a 32x32 RGBA8 one (its first texel: the scene brightness for the auto-exposure, game 0x7100ebb0dc). Our images live in Vulkan
 * only, so the game read zeros (character shadows collapsed to 0-1 unit, the exposure stayed at its minimum). After a copy or downsample INTO a pitch-linear texture
 * (lr_record, above exec) its level 0 is copied into a host buffer in the same command buffer (a scaled image through a game-size
 * temporary first); the texels land in the texture's guest memory when that command buffer has finished: slot_wait, in submission
 * order, so before any sync that follows it is seen as signalled (as the counter reports above), or earlier through oq_poll.
 * Never waits for the GPU. WT_VK_LINREAD=0: off (as before finding 118); =2: synchronous (the finding's first test). */
#ifndef VK_LINREAD_DEFAULT
#define VK_LINREAD_DEFAULT 1
#endif
#define LR_MAX 16
typedef struct { Tex *t; uint8_t *dst; VkBuffer buf; VMem mem; uint64_t size; int w, h, bpb; int64_t stride; } LrEv;
static LrEv g_lr_ev[NSLOT][LR_MAX];
static int g_lr_nev[NSLOT];
static struct { VkBuffer buf; VMem mem; uint64_t size; } g_lr_free[16];      /* host buffers whose texels have landed, for the next read-back of that size */
static int g_lr_nfree;
static LONG64 g_lr_recorded, g_lr_landed, g_lr_bytes, g_lr_dropped, g_lr_skipped, g_lr_full, g_lr_land_tk;
static LONG64 tk(void);
static void lr_land(int si) {                     /* slot_wait: the slot's GPU work has finished */
    if (!g_lr_nev[si]) return;
    LONG64 t0 = tk();
    for (int i = 0; i < g_lr_nev[si]; i++) {
        LrEv *e = &g_lr_ev[si][i];
        if (e->t && !e->t->dead && e->dst) {      /* vk_drop clears t when the game finalizes the texture: its memory may be in use again */
            const uint8_t *src = e->mem.map;
            for (int y = 0; y < e->h; y++) memcpy(e->dst + (size_t)y * (size_t)e->stride, src + (size_t)y * (size_t)e->stride, (size_t)e->w * (size_t)e->bpb);
            g_lr_landed++; g_lr_bytes += (LONG64)e->w * e->bpb * e->h;
            ring_inval_range((uint64_t)(uintptr_t)e->dst, (uint64_t)e->stride * (uint64_t)e->h);      /* guest memory changed: overlapping ranges are streamed again */
        } else g_lr_dropped++;
        if (g_lr_nfree < 16) { g_lr_free[g_lr_nfree].buf = e->buf; g_lr_free[g_lr_nfree].mem = e->mem; g_lr_free[g_lr_nfree++].size = e->size; }
        else { vkDestroyBuffer(V.device, e->buf, NULL); vmem_free(e->mem); }
    }
    g_lr_nev[si] = 0;
    g_lr_land_tk += tk() - t0;
}
static void lr_forget(Tex *t) {                    /* vk_drop: the texture is finalized; its pending read-backs must not land */
    for (int si = 0; si < NSLOT; si++) for (int i = 0; i < g_lr_nev[si]; i++) if (g_lr_ev[si][i].t == t) g_lr_ev[si][i].t = NULL;
}
static void oq_slot_reset(int si) {               /* cmd_begin, after the slot's fence: the slot's queries are reset in its new command buffer */
    if (g_oq_pool && g_oq_used[si]) vkCmdResetQueryPool(R.slot[si].cmd, g_oq_pool, (uint32_t)(si * OQ_MAX), (uint32_t)g_oq_used[si]);      /* the ones used: oq_land reads no others */
    g_oq_used[si] = 0; g_oq_nev[si] = 0;
}
static int framelog_on(void);                      /* [witchtime] TEST ONLY: WT_VK_FRAMELOG (below) */
/* [witchtime] TEST ONLY: WT_VK_PRIMLOG=<first>,<last>: per frame in the range, the draws and the vertices / indices submitted
 * (direct draws; the instances counted): a model's level of detail shows in the index count (lod_bias) */
long long nvn_front_frame_next(void);
static void primlog_add(int indexed, uint64_t n) {
    static long long a = -2, b, fr = -1; static uint64_t cnt[2], draws;
    if (a == -2) { const char *e = getenv("WT_VK_PRIMLOG"); a = -1; if (e) { a = atoll(e); b = strchr(e, ',') ? atoll(strchr(e, ',') + 1) : a; } }
    if (a < 0) return;
    long long f = nvn_front_frame_next();
    if (f != fr) { if (fr >= a && fr <= b) printf("primlog: TEST: frame %lld: %llu draws, %llu vertices, %llu indices\n", fr, (unsigned long long)draws, (unsigned long long)cnt[0], (unsigned long long)cnt[1]); fr = f; cnt[0] = cnt[1] = draws = 0; }
    cnt[indexed] += n; draws++;
}
static int g_dump_on;                            /* [Recomps#1] TEST ONLY: WT_VK_DUMPTEX (dump_pass_end, defined above save_bmp_vk) */
static void dump_each(void);                       /* [witchtime] TEST ONLY: WT_VK_DUMPEACH=1: in the dumped frame every draw is a pass of its own */
static void dump_pass_end(void);
static void dump_pass_begin(int w, int h);
static void dump_tex_op(Tex *s, Tex *d, const char *what);
static void storage_barrier(void) {                /* [witchtime] shader writes to storage images are seen by everything after */
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
#ifndef _WIN32
#include <dlfcn.h>
#endif
/* [witchtime] TEST ONLY: WT_VK_PASSWHY=1: the passes ended, counted by the return address of pass_end's caller (exit: the top 16;
 * addr2line -f -e build/witch-time-game <address> names the site) */
static struct { void *ra; LONG64 n; } g_pw[64];
static int g_pw_on = -1;
static void passwhy_note(void *ra) {
    if (g_pw_on < 0) g_pw_on = getenv("WT_VK_PASSWHY") != NULL;
    if (!g_pw_on) return;
    for (int i = 0; i < 64; i++) { if (g_pw[i].ra == ra) { g_pw[i].n++; return; } if (!g_pw[i].ra) { g_pw[i].ra = ra; g_pw[i].n = 1; return; } }
}
static void passwhy_report(void) {
    if (g_pw_on <= 0) return;
    for (int k = 0; k < 16; k++) {
        int best = -1;
        for (int i = 0; i < 64; i++) if (g_pw[i].ra && (best < 0 || g_pw[i].n > g_pw[best].n)) best = i;
        if (best < 0 || !g_pw[best].n) break;
        uintptr_t off = (uintptr_t)g_pw[best].ra;
#ifndef _WIN32
        { Dl_info di; if (dladdr(g_pw[best].ra, &di) && di.dli_fbase) off -= (uintptr_t)di.dli_fbase; }
#endif
        printf("nvn_vk_passwhy: TEST: %lld passes ended from +0x%llx\n", (long long)g_pw[best].n, (unsigned long long)off); g_pw[best].n = 0;
    }
}
/* [issue 398] Vendor-independent GPU breadcrumbs (WT_VK_BREADCRUMB=0/1; default ON on D.intel_old and with WT_VK_CHECKPOINTS=1).
 * On drivers without VK_EXT_device_fault or VK_NV_device_diagnostic_checkpoints (e.g. Intel Windows igvk64.dll), a
 * synchronous VK_ERROR_DEVICE_LOST in vkQueueSubmit previously printed nothing about what the GPU was executing.
 * Each pass boundary, dispatch, blit and command-buffer boundary writes its monotonic sequence id to its own 4-byte slot
 * in a HOST_VISIBLE | HOST_COHERENT ring buffer via vkCmdUpdateBuffer (outside render passes; distinct offsets avoid WAW
 * hazards without extra barriers). On VK_ERROR_DEVICE_LOST, bc_dump() scans the ring to report the exact last command
 * the GPU retired and the window of recorded passes/dispatches around it. */
#define BC_RING 4096
enum { BC_NONE, BC_CMD_BEGIN, BC_PASS_BEGIN, BC_PASS_END, BC_DISP_BEGIN, BC_DISP_END, BC_BLIT, BC_CMD_END };
typedef struct {
    uint32_t id;
    uint8_t kind;
    long long frame;
    uint64_t serial;
    int a, b, c, d;
    uint32_t u0, u1, u2;
    uint64_t h0, h1;
} BcRec;
static int g_bc_on = -1, g_bc_sub_slot = -1, g_bc_iso, g_bc_iso_en = -1, g_depth_split = -1;
static int bc_iso_mode(void) {                     /* [issue 398] opt-in diagnostic: 1 = isolate post-depth passes, 2 = + fence wait */
    if (g_bc_iso_en < 0) {
        const char *e = getenv("WT_VK_BC_ISO");
        g_bc_iso_en = e && e[0] ? atoi(e) : 0;
        if (g_bc_iso_en > 0) printf("nvn_vk: isolating post-depth-prepass passes into separate submissions (WT_VK_BC_ISO=%d%s; issue 398)\n",
                                    g_bc_iso_en, g_bc_iso_en >= 2 ? " + fence wait" : "");
    }
    return g_bc_iso_en;
}
static int depth_split_draws(void) {               /* [issue 398] split large depth-only passes mid-pass on D.intel_old */
    if (g_depth_split < 0) {
        const char *e = getenv("WT_VK_DEPTH_SPLIT");
        g_depth_split = e && e[0] ? atoi(e) : (D.intel_old ? 64 : 0);
        if (g_depth_split > 0) printf("nvn_vk: splitting depth-only pre-passes every %d draws (WT_VK_DEPTH_SPLIT=%d; issue 398)\n", g_depth_split, g_depth_split);
    }
    return g_depth_split;
}
static VkBuffer g_bc_buf;
static VMem g_bc_mem;
static uint32_t g_bc_seq;
static BcRec g_bc_rec[BC_RING];
static void bc_init_check(void) {
    if (g_bc_on >= 0) return;
    const char *e = getenv("WT_VK_BREADCRUMB");
    g_bc_on = e && e[0] ? atoi(e) : (D.intel_old || g_ck_rec != 0 ? 1 : 0);
    if (g_bc_on > 0) {
        g_bc_buf = vbuf_new((uint64_t)BC_RING * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_bc_mem);
        if (!g_bc_mem.map) { vkDestroyBuffer(V.device, g_bc_buf, NULL); vmem_free(g_bc_mem); g_bc_buf = VK_NULL_HANDLE; g_bc_on = 0; return; }
        memset(g_bc_mem.map, 0, (size_t)BC_RING * 4u);
        printf("nvn_vk: GPU breadcrumbs enabled (mode %d%s, %u-slot coherent ring; %s)\n", g_bc_on,
               g_bc_on >= 2 ? " host-flushed" : "", (unsigned)BC_RING,
               e && e[0] ? "WT_VK_BREADCRUMB" : D.intel_old ? "default on old Intel Windows, issue 398; WT_VK_BREADCRUMB=0 off" : "WT_VK_CHECKPOINTS=1");
    }
}
static void bc_mark(uint8_t kind, int a, int b, int c, int d, uint32_t u0, uint32_t u1, uint32_t u2, uint64_t h0, uint64_t h1) {
    if (g_bc_on <= 0 || !g_bc_buf || !R.recording || !R.cmd || R.in_pass) return;
    uint32_t id = ++g_bc_seq;
    if (!id) id = ++g_bc_seq;                       /* never 0: 0 means unwritten */
    uint32_t idx = id & (BC_RING - 1);
    BcRec *r = &g_bc_rec[idx];
    r->id = id; r->kind = kind; r->frame = nvn_front_frame_next(); r->serial = R.serial + 1;
    r->a = a; r->b = b; r->c = c; r->d = d; r->u0 = u0; r->u1 = u1; r->u2 = u2; r->h0 = h0; r->h1 = h1;
    if (g_bc_on >= 2 || (kind == BC_CMD_END && D.intel_old)) {
        /* [issue 398] Mode 2 (or CMD_END on D.intel_old): wait for prior work and flush the breadcrumb out of GPU L3
         * to host-visible RAM so CMD_END cannot race ahead of a faulting draw or HiZ layout transition. */
        VkMemoryBarrier mb0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb0, 0, NULL, 0, NULL);
        vkCmdUpdateBuffer(R.cmd, g_bc_buf, (VkDeviceSize)idx * 4u, 4u, &id);
        VkMemoryBarrier mb1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb1, 0, NULL, 0, NULL);
    } else {
        vkCmdUpdateBuffer(R.cmd, g_bc_buf, (VkDeviceSize)idx * 4u, 4u, &id);
    }
}
static void bc_print_rec(const char *tag, uint32_t id) {
    if (!id || id > g_bc_seq || g_bc_seq - id >= BC_RING) { printf("  %s #%u (overwritten)\n", tag, id); return; }
    const BcRec *r = &g_bc_rec[id & (BC_RING - 1)];
    if (r->id != id) { printf("  %s #%u (stale)\n", tag, id); return; }
    switch (r->kind) {
    case BC_CMD_BEGIN:  printf("  %s #%u f%lld sub%llu CMD_BEGIN slot=%d\n", tag, id, r->frame, (unsigned long long)r->serial, r->a); break;
    case BC_PASS_BEGIN: printf("  %s #%u f%lld sub%llu PASS_BEGIN %dx%d ncol=%d cfmt=%d dfmt=%u fb=%u\n", tag, id, r->frame, (unsigned long long)r->serial, r->a, r->b, r->c, r->d, r->u0, r->u1); break;
    case BC_PASS_END:   printf("  %s #%u f%lld sub%llu PASS_END draws=%u first=#%d/#%d last=#%d(%016llx)/#%d(%016llx) flags=0x%x\n", tag, id, r->frame, (unsigned long long)r->serial, r->u0, (int)r->u1, (int)r->u2, r->a, (unsigned long long)r->h0, r->b, (unsigned long long)r->h1, (unsigned)r->c); break;
    case BC_DISP_BEGIN: printf("  %s #%u f%lld sub%llu DISP_BEGIN cs=#%d(%016llx) groups=%ux%ux%u live=%d kept=%d wmask=0x%x\n", tag, id, r->frame, (unsigned long long)r->serial, r->a, (unsigned long long)r->h0, r->u0, r->u1, r->u2, r->b, r->c, (unsigned)r->d); break;
    case BC_DISP_END:   printf("  %s #%u f%lld sub%llu DISP_END cs=#%d(%016llx)\n", tag, id, r->frame, (unsigned long long)r->serial, r->a, (unsigned long long)r->h0); break;
    case BC_BLIT:       printf("  %s #%u f%lld sub%llu BLIT fmt %d->%d %dx%d->%ux%u kind=%u\n", tag, id, r->frame, (unsigned long long)r->serial, r->a, r->b, r->c, r->d, r->u0, r->u1, r->u2); break;
    case BC_CMD_END:    printf("  %s #%u f%lld sub%llu CMD_END slot=%d draws=%u up=%d\n", tag, id, r->frame, (unsigned long long)r->serial, r->a, r->u0, r->b); break;
    default:            printf("  %s #%u f%lld sub%llu kind=%u\n", tag, id, r->frame, (unsigned long long)r->serial, (unsigned)r->kind); break;
    }
}
static void bc_dump(void) {
    if (g_bc_on <= 0 || !g_bc_mem.map || !g_bc_seq) return;
    const volatile uint32_t *m = (const volatile uint32_t *)g_bc_mem.map;
    uint32_t span = g_bc_seq < BC_RING ? g_bc_seq : BC_RING;
    uint32_t last_gpu = 0;
    for (uint32_t k = 0; k < span; k++) {
        uint32_t id = g_bc_seq - k;
        if (m[id & (BC_RING - 1)] == id) { last_gpu = id; break; }
    }
    printf("nvn_vk_bc: GPU last retired breadcrumb #%u of #%u (R.serial=%llu, R.done=%llu, recording=%d, submitting_slot=%d)\n",
           last_gpu, g_bc_seq, (unsigned long long)R.serial, (unsigned long long)R.done, R.recording, g_bc_sub_slot);
    for (int i = 0; i < NSLOT; i++) {
        const Slot *s = &R.slot[i];
        if (!s->pending && i != g_bc_sub_slot) continue;
        VkResult fs = s->fence ? vkGetFenceStatus(V.device, s->fence) : VK_SUCCESS;
        uint32_t slot_done_id = 0;
        if (s->bc1 > s->bc0) {
            uint32_t c = s->bc1 - s->bc0;
            if (c > BC_RING) c = BC_RING;
            for (uint32_t k = 0; k < c; k++) {
                uint32_t id = s->bc1 - k;
                if (m[id & (BC_RING - 1)] == id) { slot_done_id = id; break; }
            }
        }
        printf("  slot %2d%s: serial=%llu frame=%lld fence=%s bc=#%u..#%u gpu_reached=#%u up=%d\n",
               i, i == g_bc_sub_slot ? " (SUBMITTING)" : "", (unsigned long long)(i == g_bc_sub_slot ? R.serial + 1 : s->serial),
               (long long)s->ts_frame, vk_result_name(fs), s->bc0 + 1, s->bc1, slot_done_id, s->up_rec);
    }
    if (last_gpu) {
        uint32_t from = last_gpu > 6 ? last_gpu - 6 : 1;
        uint32_t to = last_gpu + 96 < g_bc_seq ? last_gpu + 96 : g_bc_seq;
        printf("nvn_vk_bc: window around last retired #%u (flags: 1=stores 2=tess 4=dclamp 8=cb 16=img 32=ssbow):\n", last_gpu);
        for (uint32_t id = from; id <= to; id++) {
            const char *tag = id == last_gpu ? "RETIRED->" : id == last_gpu + 1 ? "STUCK->  " : id < last_gpu ? "before   " : "after    ";
            bc_print_rec(tag, id);
        }
    } else {
        uint32_t from = g_bc_seq > 32 ? g_bc_seq - 32 : 1;
        printf("nvn_vk_bc: no breadcrumb retired in ring; last %u recorded:\n", g_bc_seq - from + 1);
        for (uint32_t id = from; id <= g_bc_seq; id++) bc_print_rec("rec      ", id);
    }
    if (g_bc_sub_slot >= 0) {
        const Slot *s = &R.slot[g_bc_sub_slot];
        if (s->bc1 > s->bc0 && (!last_gpu || s->bc0 + 1 > last_gpu + 96)) {
            uint32_t from = s->bc1 > s->bc0 + 16 ? s->bc1 - 15 : s->bc0 + 1;
            printf("nvn_vk_bc: tail of submitting slot %d (#%u..#%u):\n", g_bc_sub_slot, from, s->bc1);
            for (uint32_t id = from; id <= s->bc1; id++) bc_print_rec("sub      ", id);
        }
    }
    fflush(stdout);
}
__attribute__((noinline)) static void pass_end(void) {
    if (R.in_pass) {
        uint32_t pflags = R.pass_flags | (R.pass_stores ? 1u : 0u);
        int had_depth = R.pass_has_depth, pw = R.pass_w;
        passwhy_note(__builtin_return_address(0));
        oq_end();
        if (D.use_rp) vkCmdEndRenderPass(R.cmd); else vkCmdEndRendering(R.cmd);
        R.in_pass = 0; R.pass_has_depth = 0;
        if (g_dump_on) dump_pass_end();
        if (R.pass_stores) { R.pass_stores = 0; storage_barrier(); }
        bc_mark(BC_PASS_END, R.pass_last_vs, R.pass_last_fs, (int)pflags, 0, R.pass_draws, (uint32_t)R.pass_first_vs, (uint32_t)R.pass_first_fs, R.pass_last_vs_hb, R.pass_last_fs_hb);
        if (!R.ncol && had_depth && R.pass_draws >= 20 && pw < 1600 && !depth_split_draws() && bc_iso_mode() > 0) g_bc_iso = 8;      /* [issue 398] isolate passes after the depth pre-pass */
    }
}
static LONG64 g_tm[12];                          /* ticks: 0 wait for a submission, 1 copy-back, 2 dispatch, 3 batch replay, 4 present, 5 pipelines, 6 modules, 7 copy-back wait at batch start, 8 draw preparation */
static LONG64 tk(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
/* Session 5, WT_VK_GPUTIME=1: two timestamp queries per command buffer (written at its first and after its last command),
 * read when the buffer has finished; "nvn_vk_gpu:" line every 300 frames. The span of a buffer includes the time the GPU
 * gave to other processes while it ran. */
static int g_ts_on = -1;
static VkQueryPool g_ts_pool;
static double g_ts_ns;
static LONG64 g_ts_n;
/* Session 9: the same per FRAME (the frame a buffer was recorded for), with the time between two presents and whether the frame
 * was a battle frame (compute dispatches and more than 120 draws): median / p99 of the battle frames at exit ("nvn_vk_gpu_fight:"). */
#define FRSTAT_N 40000
static float g_fr_gpu[FRSTAT_N], g_fr_wall[FRSTAT_N];
static uint8_t g_fr_fight[FRSTAT_N];
static LONG64 g_cur_frame, g_battle_frames;
/* [Recomps#1] finding 145, TEST ONLY: WT_VK_CUTC_ALT=1: its pieces are off in every other 300-frame stretch (the ones whose
 * "frames X..X+300" lines have X / 300 odd), to compare on and off with the same load on the PC */
int nvn_vk_cutc_live(void) {
    static int alt = -1;
    if (alt < 0) alt = getenv("WT_VK_CUTC_ALT") && atoi(getenv("WT_VK_CUTC_ALT"));
    return !alt || ((g_cur_frame - 1) / 300) % 2 == 0;
}
/* Round 16 (P3 section 15), all test / switch code:
 * WT_VK_PASSTIME=1 (with WT_VK_GPUTIME=1): a timestamp at the start of every pass (and of every run of compute
 *   dispatches, and of the present blit); the time to the next mark of the same command buffer is that segment's GPU time.
 *   Summed per kind of pass over the frames with fighters: "nvn_vk_pass:" lines at exit.
 * WT_VK_SPLIT=<n>: the command buffer is given to the GPU at the first pass change after n draws instead of once per
 *   batch (the whole frame), so the GPU works on the frame's first passes while the render thread still records the rest.
 *   0 = one submission per batch as before.
 * "nvn_vk_timeline:" line (every 300 frames, frames with fighters): when, after the start of the batch replay, the first
 *   and the last submission of the frame were made, when the present job began, and the game's waits for a fence. */
#define PT_MAX 240
#define PT_KINDS 128
#define PT_HEAVY_MS 8.0                      /* [issue 251] a command buffer longer than this is counted a second time, apart: a heavy effect of a second is lost in the run's average */
typedef struct { int w, h, ncol, cf, depth, win, what; } PtKind;      /* what: 0 pass, 1 compute dispatches, 2 present blit */
static int g_pt_on = -1, g_pt_nkind, g_split = -1;
static int g_split_dense, g_hostcount, g_count_kick;
static LONG64 g_count_empty, g_count_direct, g_count_frame_empty;
static VkQueryPool g_pt_pool;
static PtKind g_pt_kind[PT_KINDS];
static double g_pt_ns[PT_KINDS], g_pt_hns[PT_KINDS], g_pt_maxns[PT_KINDS];      /* [issue 251] hns: the part in heavy command buffers; maxns: the longest segment */
static LONG64 g_pt_hbuf;
static LONG64 g_pt_cnt[PT_KINDS], g_pt_draws[PT_KINDS], g_pt_frames, g_cmd_draws, g_splits;
static struct { int n, fight, last_what; uint8_t kind[PT_MAX]; LONG64 d0; } g_pt_slot[NSLOT];
/* Round 16, the owner's "something in our shaders": every frame with fighters in which a pipeline (a program pair in a
 * pass signature) is drawn for the FIRST time is counted with what that cost; WT_VK_FIRSTLOG=1 prints a line per such
 * frame ("nvn_vk_first:"); the sums are printed at exit in any case. linked = made at this draw by a link of ready stage
 * libraries; made = compiled at the draw or waited for; newsig = the pass signature (render-target formats) was new. */
static LONG64 g_fu_fr_n, g_fu_fr_linked, g_fu_fr_made, g_fu_fr_tk, g_fu_fr_newsig;
static LONG64 g_fu_frames, g_fu_total, g_fu_linked, g_fu_made, g_fu_newsig, g_fu_tk, g_fu_slow, g_fu_fight_frames, g_fu_fight_slow, g_fu_slow_tex;
#define VK_SPLIT_DEFAULT 0
static LONG64 g_tl_t0, g_tl_first, g_tl_last, g_tl_sum[8], g_tl_n;      /* sums: 0 first submission, 1 last submission, 2 present job, 3 fence waits (count), 4 fence wait ticks, 5 end of a fence wait after the batch start */
void nvn_front_done_moved(void);                   /* nvn_gl.c (finding 138): R.done moved, a game thread may wait for it */
/* [witchtime] Has the GPU finished this submission? Turnip on the phone's kernel interface (kgsl) takes over a millisecond
 * to answer vkGetFenceStatus, and a replay asks dozens of times: there every command buffer ends by writing its number into
 * a small mapped buffer, and the answer is one read. WT_VK_DONEBUF=0/1 forces it. */
static VkBuffer g_done_buf; static VMem g_done_mem; static int g_done_on = -1;
static int slot_done(Slot *s) {
    if (g_done_on > 0) return ((volatile uint64_t *)g_done_mem.map)[s - R.slot] == s->serial;
    return vkGetFenceStatus(V.device, s->fence) == VK_SUCCESS;
}
/* WT_VK_CHECKPOINTS=1 on a driver without NVIDIA's checkpoints or VK_EXT_device_fault (Intel: the GPU hangs, Windows
 * resets it 2 s later and nothing says where): a wait that lasts over 0.5 s reports, while the device still answers,
 * which submissions are finished and the draws of the first that is not (ckpt_stuck). =2 is the self-test: no 0.5 s. */
static void ckpt_stuck(void);
static VkResult ck_wait(Slot *s, uint64_t ns) {
    uint64_t first = g_ck_rec > 1 ? 0 : 500000000ull;
    if (!g_ck_rec || ns <= first) return vkWaitForFences(V.device, 1, &s->fence, VK_TRUE, ns);
    VkResult r = vkWaitForFences(V.device, 1, &s->fence, VK_TRUE, first);
    if (r != VK_TIMEOUT) return r;
    ckpt_stuck();
    return vkWaitForFences(V.device, 1, &s->fence, VK_TRUE, ns - first);
}
static void slot_wait(Slot *s) {
    if (!s->pending) return;
    for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial < s->serial) slot_wait(&R.slot[i]);   /* [Recomps#1] in submission order (oq_land) */
    LONG64 t0 = tk();
    VkResult r = ck_wait(s, 20000000000ull);
    g_tm[0] += tk() - t0;
    if (r != VK_SUCCESS) { if (r == VK_ERROR_DEVICE_LOST) { fault_dump(); bc_dump(); } ckpt_dump(); vkd_fail(r == VK_TIMEOUT ? "a submitted command buffer did not finish within 20 s (%s): the GPU is stuck" : "the wait for a submitted command buffer ended with %s (no 20 s passed): the GPU hung or faulted and the driver or the system reset it", vk_result_name(r)); }      /* [issue 163] a lost device ends the wait at once: "within 20 s" was read as a 20 s wait */
    VKC(vkResetFences(V.device, 1, &s->fence));
    if (g_bc_on > 0 && s->bc1 > s->bc0 && g_bc_seq - s->bc1 < BC_RING && g_bc_mem.map) {      /* [issue 398] catch silent WDDM reset where fence signals without executing the command buffer */
        const volatile uint32_t *m = (const volatile uint32_t *)g_bc_mem.map;
        if (m[s->bc1 & (BC_RING - 1)] != s->bc1) {
            printf("nvn_vk_bc: submission %llu (slot %d, frame %lld) fence signalled but CMD_END #%u did not retire (silent GPU reset)\n",
                   (unsigned long long)s->serial, (int)(s - R.slot), (long long)s->ts_frame, s->bc1);
            bc_dump();
            vkd_fail("submission %llu fence signalled without retiring its GPU commands (silent GPU reset)", (unsigned long long)s->serial);
        }
    }
    if (g_ts_on > 0) {                             /* WT_VK_GPUTIME=1: the GPU's own clock at the first and the last command of this buffer */
        uint64_t ts[2] = {0, 0};
        if (vkGetQueryPoolResults(V.device, g_ts_pool, (uint32_t)(s - R.slot) * 2, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] >= ts[0]) { double ns = (double)(ts[1] - ts[0]) * (double)V.props.limits.timestampPeriod; g_ts_ns += ns; g_ts_n++; if (s->ts_frame >= 0 && s->ts_frame < FRSTAT_N) g_fr_gpu[s->ts_frame] += (float)(ns / 1e6); }
        int si = (int)(s - R.slot);
        if (g_pt_on > 0 && g_pt_slot[si].n) {      /* WT_VK_PASSTIME: the segments of this command buffer */
            static uint64_t pt[PT_MAX];
            int n = g_pt_slot[si].n;
            static int pd_any = -1; if (pd_any < 0) pd_any = getenv("WT_VK_PASSDUMP") != NULL;      /* the dump is of any frame (no compute dispatch is counted on some paths: no "fight") */
            int heavy = ts[1] >= ts[0] && (double)(ts[1] - ts[0]) * (double)V.props.limits.timestampPeriod > PT_HEAVY_MS * 1e6;
            if (ts[1] && vkGetQueryPoolResults(V.device, g_pt_pool, (uint32_t)si * PT_MAX, (uint32_t)n, sizeof pt[0] * (size_t)n, pt, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && (g_pt_slot[si].fight || pd_any)) {
                g_pt_hbuf += heavy;
                for (int i = 0; i < n; i++) {
                    uint64_t end = i + 1 < n ? pt[i + 1] : ts[1];
                    {   static long long df = -2;      /* [witchtime] TEST ONLY: WT_VK_PASSDUMP=<frame>: every segment of that frame's command buffers, in order */
                        if (df == -2) df = getenv("WT_VK_PASSDUMP") ? atoll(getenv("WT_VK_PASSDUMP")) : -1;
                        const PtKind *q = &g_pt_kind[g_pt_slot[si].kind[i]];
                        if (df >= 0 && s->ts_frame >= df && s->ts_frame < df + 4 && end >= pt[i]) printf("passdump: f%lld %3d %7.3f ms  %s %dx%d %d colour (0x%x)%s%s\n", (long long)s->ts_frame, i, (double)(end - pt[i]) * (double)V.props.limits.timestampPeriod / 1e6,
                                                                                  q->what == 1 ? "compute" : q->what == 2 ? "present blit" : "pass", q->w, q->h, q->ncol, q->cf, q->depth ? " + depth" : "", q->win ? " WINDOW" : "");
                    }
                    if (end >= pt[i]) {
                        double ns = (double)(end - pt[i]) * (double)V.props.limits.timestampPeriod; int kk = g_pt_slot[si].kind[i];
                        g_pt_ns[kk] += ns; g_pt_cnt[kk]++;
                        if (heavy) g_pt_hns[kk] += ns;
                        if (ns > g_pt_maxns[kk]) g_pt_maxns[kk] = ns;
                    }
                }
            }
            g_pt_slot[si].n = 0;
        }
    }
    oq_land((int)(s - R.slot));                    /* [Recomps#1] counter reports of this command buffer */
    lr_land((int)(s - R.slot));                    /* [Recomps#1] finding 118: texels the game reads on the CPU */
    cbrb_land((int)(s - R.slot));                  /* [issue 440] compute buffers the game reads on the CPU */
    s->pending = 0;
    if (s->serial > R.done) { MemoryBarrier(); R.done = s->serial; nvn_front_done_moved(); }      /* finding 138: a game thread waiting for this fence goes on; the barrier: it sees oq_land / lr_land's writes first (aarch64) */
}
static void garbage_collect(void);
static uint32_t g_tset_gen = 1;                   /* texture descriptor sets live as long as the command buffer whose pools they come from */
static int g_tset_used, g_tset_list_used;
/* [Recomps#1] finding 93: the dynamic state last recorded into the current command buffer. The game binds its state objects
 * (depth-stencil, blend, polygon ...) before most draws even when they do not change, and every bind re-sent the whole
 * dynamic state (about 30 commands). A value now goes into the command buffer only when it differs from what the command
 * buffer already holds. Every pipeline of the draws declares the same dynamic states (pipe_dyn_list), so a pipeline bind
 * keeps them; the shadow is forgotten where a command buffer begins and where our own stencil clear sets state of its own.
 * WT_VK_DYNSHADOW=0: everything sent at every change as before. */
typedef struct { VkViewport vp; VkRect2D sc; float lw, bias[3], blendc[4]; uint32_t scm[2], swm[2], sref[2], cull, ff, dte, dwe, dop, ste, sop[2][4], dbe, rd, dbt; float dbr[2]; } DynSh;
typedef struct { VkBool32 en[8]; VkColorBlendEquationEXT eq[8]; VkColorComponentFlags wm[8]; uint32_t poly, a2c, smask, samples, dclamp; } DynSh3;
static DynSh g_dsh;
static DynSh3 g_dsh3;
static int g_dsh_ok, g_dsh3_ok, g_dsh_topo = -1, g_dsh_rst = -1, g_dsh_on = -1;
static int g_dsh_vi_ok, g_dsh_vb_ok, g_dsh_ib_ok, g_dsh_pc_ok;
static uint32_t g_dsh_vi_ver, g_dsh_vi_pres, g_dsh_vnb, g_dsh_pc[5];
static VkBuffer g_dsh_vb[17], g_dsh_ib;
static VkDeviceSize g_dsh_vo[17], g_dsh_iboff;
static VkIndexType g_dsh_it;
static VkDescriptorSet g_dsh_tset;
static VkPipelineLayout g_dsh_tset_lay, g_dsh_pc_lay;
static LONG64 g_dsh_sent, g_dsh_kept;              /* state commands recorded / left out (printed with nvn_vk_perf) */
static void dsh_forget(void) {
    g_dsh_ok = g_dsh3_ok = 0; g_dsh_topo = g_dsh_rst = -1;
    g_dsh_vi_ok = g_dsh_vb_ok = g_dsh_ib_ok = g_dsh_pc_ok = 0;
    g_dsh_tset = VK_NULL_HANDLE; g_dsh_tset_lay = VK_NULL_HANDLE; g_dsh_pc_lay = VK_NULL_HANDLE;
}
static int dsh_on(void) { if (g_dsh_on < 0) g_dsh_on = !(getenv("WT_VK_DYNSHADOW") && !atoi(getenv("WT_VK_DYNSHADOW"))); return g_dsh_on; }
static int g_cb_lazy_bar;                        /* [witchtime] cb_defer_pending: the next command buffer starts with a full barrier */
static uint64_t g_gpu_writes, g_gpu_writes_cmd;    /* [witchtime] g_gpu_writes (below) when the command buffer being recorded began */
static int g_gce_n; static void gce_flush(void);   /* [witchtime] counts of indirect draws the GPU applies without drawIndirectCount (gce_add, below) */
static int ring_dev_sync(void);
static void cmd_begin(void) {
    if (R.recording) return;
    g_gpu_writes_cmd = g_gpu_writes;
    dsh_forget();
    g_tset_gen++; g_tset_used = 0; g_tset_list_used = 0;
    R.cur = (R.cur + 1) % NSLOT;
    Slot *s = &R.slot[R.cur];
    slot_wait(s);
    s->buf_used = 0;                               /* only now may the next recording overwrite these descriptors */
    for (int i = 0; i < s->npool; i++) VKC(vkResetDescriptorPool(V.device, s->pool[i], 0));
    s->ipool = 0;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKC(vkResetCommandBuffer(s->cmd, 0));
    VKC(vkBeginCommandBuffer(s->cmd, &bi));
    R.cmd = s->cmd; R.recording = 1; R.in_pass = 0; R.pipe_bound = NULL; R.dyn_dirty = R.vi_dirty = 1;
    s->bc0 = g_bc_seq; s->bc1 = g_bc_seq;
    bc_mark(BC_CMD_BEGIN, R.cur, 0, 0, 0, 0, 0, 0, 0, 0);
    if (g_cb_lazy_bar) {                           /* [witchtime] issues 132, 133: the last batch may still run on the GPU (cb_defer_pending): its reads and writes come before this batch's */
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        g_cb_lazy_bar = 0;
    }
    oq_slot_reset(R.cur);                                 /* [Recomps#1] occlusion queries of this slot */
    if (g_ts_on < 0) {
        g_ts_on = getenv("WT_VK_GPUTIME") && atoi(getenv("WT_VK_GPUTIME")) && V.props.limits.timestampComputeAndGraphics;
        if (g_ts_on) { VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = NSLOT * 2; VKC(vkCreateQueryPool(V.device, &qi, NULL, &g_ts_pool)); }
    }
    s->ts_frame = g_cur_frame;
    if (g_ts_on > 0) { vkCmdResetQueryPool(s->cmd, g_ts_pool, (uint32_t)R.cur * 2, 2); vkCmdWriteTimestamp(s->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_ts_pool, (uint32_t)R.cur * 2); }
    if (g_pt_on < 0) {
        g_pt_on = g_ts_on > 0 && getenv("WT_VK_PASSTIME") && atoi(getenv("WT_VK_PASSTIME"));
        if (g_pt_on) { VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = NSLOT * PT_MAX; VKC(vkCreateQueryPool(V.device, &qi, NULL, &g_pt_pool)); }
    }
    if (g_pt_on > 0) { vkCmdResetQueryPool(s->cmd, g_pt_pool, (uint32_t)R.cur * PT_MAX, PT_MAX); g_pt_slot[R.cur].n = 0; g_pt_slot[R.cur].last_what = -1; }
    g_cmd_draws = 0;
    garbage_collect();
}
static volatile LONG g_in_fight;
/* WT_VK_PASSTIME: a mark in the command buffer being recorded (see the comment at PT_MAX). */
static void pt_mark(int w, int h, int ncol, int cf, int depth, int win, int what) {
    if (g_pt_on <= 0 || !R.recording) return;
    int si = R.cur, k;
    if (g_pt_slot[si].n) g_pt_draws[g_pt_slot[si].kind[g_pt_slot[si].n - 1]] += g_cmd_draws - g_pt_slot[si].d0;
    g_pt_slot[si].d0 = g_cmd_draws;
    if (g_pt_slot[si].n == PT_MAX) return;
    for (k = 0; k < g_pt_nkind; k++) { PtKind *q = &g_pt_kind[k]; if (q->w == w && q->h == h && q->ncol == ncol && q->cf == cf && q->depth == depth && q->win == win && q->what == what) break; }
    if (k == g_pt_nkind) { if (k == PT_KINDS) k = PT_KINDS - 1; else { PtKind q = {w, h, ncol, cf, depth, win, what}; g_pt_kind[k] = q; g_pt_nkind++; } }
    vkCmdWriteTimestamp(R.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pt_pool, (uint32_t)(si * PT_MAX + g_pt_slot[si].n));
    g_pt_slot[si].kind[g_pt_slot[si].n++] = (uint8_t)k; g_pt_slot[si].fight = g_in_fight; g_pt_slot[si].last_what = what;
}
/* Ends the command buffer being recorded and gives it to the queue. Returns its number (the last one when nothing was recorded). */
static uint64_t cmd_submit(VkSemaphore wait, VkSemaphore signal) {
    if (!R.recording) { if (!wait && !signal) return R.serial; cmd_begin(); }
    pass_end();
    cbrb_flush_cmd();                              /* [issue 440] copy registered CPU-readback compute buffers before submit */
    Slot *s = &R.slot[R.cur];
    /* The CPU may read an indirect count only after this submission's fence has completed.
     * Make the shader's writes visible to the host as well as to later GPU draws. */
    if (g_hostcount && g_gpu_writes != g_gpu_writes_cmd) {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(s->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    if (g_ts_on > 0) vkCmdWriteTimestamp(s->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_ts_pool, (uint32_t)R.cur * 2 + 1);
    if (g_done_on < 0) {
        const char *e = getenv("WT_VK_DONEBUF");
        g_done_on = e ? atoi(e) != 0 : strstr(V.props.deviceName, "Turnip") != NULL;
        if (g_done_on) { g_done_buf = vbuf_new(NSLOT * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_done_mem); if (!g_done_mem.map) g_done_on = 0; else memset(g_done_mem.map, 0, NSLOT * 8); }
    }
    if (g_done_on > 0) { uint64_t v = R.serial + 1; vkCmdUpdateBuffer(s->cmd, g_done_buf, (VkDeviceSize)R.cur * 8, 8, &v); }      /* slot_done */
    if (g_pt_on > 0 && g_pt_slot[R.cur].n) g_pt_draws[g_pt_slot[R.cur].kind[g_pt_slot[R.cur].n - 1]] += g_cmd_draws - g_pt_slot[R.cur].d0;
    if (g_tl_t0) { LONG64 now = tk(); if (!g_tl_first) g_tl_first = now; g_tl_last = now; }
    bc_mark(BC_CMD_END, R.cur, s->up_rec, 0, 0, (uint32_t)g_cmd_draws, 0, 0, 0, 0);
    s->bc1 = g_bc_seq;
    VKC(vkEndCommandBuffer(s->cmd));
    ring_dev_sync();                               /* before gce_flush: its first barrier (all writes before it) orders the mirror's copy */
    if (g_gce_n) gce_flush();
    if (g_bc_on > 0 && s->bc1 && g_bc_rec[s->bc1 & (BC_RING - 1)].id == s->bc1) g_bc_rec[s->bc1 & (BC_RING - 1)].b = s->up_rec;
    VkCommandBuffer cbs[2];
    uint32_t ncb = 0;
    if (s->up_rec) {                               /* [Recomps#1] finding 140: the copies into vertex buffers kept on the GPU, before the draws that read them */
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        int any = s->up_ovl || R.ring_dev;         /* up_ovl: GPU copies into the ring (gcp_patch); ring_dev: the mirror's copy (ring_dev_sync); both read by any stage */
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = any ? VK_ACCESS_MEMORY_READ_BIT : VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
        vkCmdPipelineBarrier(s->up, VK_PIPELINE_STAGE_TRANSFER_BIT, any ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        s->up_ovl = 0;
        VKC(vkEndCommandBuffer(s->up));
        cbs[ncb++] = s->up; s->up_rec = 0;
    }
    cbs[ncb++] = s->cmd;
    VkFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo sb = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    if (wait) { sb.waitSemaphoreCount = 1; sb.pWaitSemaphores = &wait; sb.pWaitDstStageMask = &stage; }
    if (signal) { sb.signalSemaphoreCount = 1; sb.pSignalSemaphores = &signal; }
    sb.commandBufferCount = ncb; sb.pCommandBuffers = cbs;
    g_bc_sub_slot = R.cur;
    VKC(vkQueueSubmit(V.queue, 1, &sb, s->fence));
    g_bc_sub_slot = -1;
    s->pending = 1; s->serial = ++R.serial;
    { static uint32_t sub; s->ck0 = sub; s->ck1 = sub = g_ckn; }      /* WT_VK_CHECKPOINTS: this submission's records */
    R.recording = 0; R.cmd = NULL; R.flushes++;
    return R.serial;
}
static void gcp_settle_done(void);
static void cmd_wait_all(void) { cmd_submit(NULL, NULL); for (int i = 0; i < NSLOT; i++) slot_wait(&R.slot[i]); R.done = R.serial; gcp_settle_done(); nvn_front_done_moved(); }

/* ---------------------------------------------------------------- stream ring */
#define RING_ALIGN 256
static void cb_ring_wrap(void);
static uint64_t g_vrc_lo = ~0ull, g_vrc_hi;
static void ring_inval_all(void) {
    R.gen++; R.tex_mem_gen++; R.vrc_gen++;
    R.acache_n = 0; R.acache_lo = ~0ull; R.acache_hi = 0;
}
static int ring_range_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("WT_VK_RING_RANGE"); on = e ? atoi(e) : 1; }
    return on;
}
static void ring_inval_range(uint64_t addr, uint64_t size) {
    if (!ring_range_on() || !addr || !size) { ring_inval_all(); return; }
    uint64_t end = addr + size;
    if (addr < R.acache_hi && end > R.acache_lo) {
        for (int k = 0; k < R.acache_n; k++) {
            unsigned idx = R.acache_used[k];
            if (R.acache[idx].gen == R.gen && R.acache[idx].size && R.acache[idx].addr < end && addr < R.acache[idx].addr + R.acache[idx].size) {
                R.acache[idx].addr = 0; R.acache[idx].size = 0;
            }
        }
    }
    if (nvn_front_tex_cluster_hit(addr, size)) R.tex_mem_gen++;
    if (addr < g_vrc_hi && end > g_vrc_lo) R.vrc_gen++;
}
/* A fenced ring: the ring is RING_NSEG segments, and each remembers the last submission that may read its bytes (set when
 * the ring moves on out of it). Moving into a segment waits only for that submission, not for the whole GPU: a wrap used
 * to submit the half-recorded command buffer and wait for all 8 slots (player logs: a wrap every 30-150 frames). No range
 * crosses a segment boundary (one that would starts the next segment instead), so after a change every cached holder of
 * a ring offset (the range cache, c2_ref, FSR's noted draws, keyed by R.gen or R.ring_gen) names the current segment
 * only. The offsets a draw or dispatch keeps in its locals (BufRef arrays, the index buffer, MvPrep), and FSR's draw
 * noted after a change in its own preparation, may name segments left during that command and be recorded after a submit
 * (cb_sync): those segments stay held (g_ring_held) and are stamped again at the first change in a later command, when
 * the command has ended and the noted draw is forgotten. WT_VK_RINGFENCE=0: every wrap waits for the whole GPU, as before. */
#define RING_NSEG 4
static uint64_t g_seg_serial[RING_NSEG];
static int g_ring_seg, g_ring_fence = 1;
static unsigned g_ring_held, g_ring_exec, g_exec_n;      /* segments left during the command of the last change (g_ring_exec); g_exec_n counts exec() */
static int cb_masks_in(uint64_t lo, uint64_t hi);
static void ring_enter(int s) {                    /* the ring moves into segment s, from its start */
    uint64_t seg = R.ring_size / RING_NSEG, need = g_seg_serial[s];
    LONG64 t0 = tk();
    int waited = 0;                                /* a slot had not finished: fences already signalled are no wait for the GPU */
    if (!R.wmbuf && cb_masks_in((uint64_t)s * seg, (uint64_t)(s + 1) * seg)) { cmd_wait_all(); cb_ring_wrap(); waited = 1; }      /* write masks not read yet lie there */
    else if (need > R.done) {
        if (need > R.serial) cmd_submit(NULL, NULL);      /* the command buffer being recorded reads it */
        if (need > R.serial) need = R.serial;
        for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= need) { waited |= !slot_done(&R.slot[i]); slot_wait(&R.slot[i]); }
        if (R.done < need) R.done = need;
    }
    if (waited) { R.ring_waits++; R.ring_wait_ticks += tk() - t0; }
    if (g_ring_exec != g_exec_n) {                 /* the command of the last change has ended: what it held was recorded up to here */
        for (int k = 0; k < RING_NSEG; k++) if (g_ring_held >> k & 1) g_seg_serial[k] = R.serial + 1;
        g_ring_held = 0;
    }
    g_seg_serial[g_ring_seg] = R.serial + 1;       /* what was recorded up to here: the command buffer being recorded, or the next one */
    g_ring_held = (g_ring_held | 1u << g_ring_seg) & ~(1u << s); g_ring_exec = g_exec_n; g_ring_seg = s;      /* (a command that laps the whole ring overwrites its own bytes in any case) */
    R.ring_gen++; ring_inval_all();
    if (!s) R.ring_wraps++;
}
/* WT_VK_RING_DEV (default on, =0 off): a discrete GPU whose ring stayed in system memory (no resizable BAR) reads every
 * draw's streams and UBOs over the bus, once per pass. The bytes written since the last copy go to a device-local mirror
 * once per submission, in `up` (before the command buffer that reads them). The fenced ring needs nothing more: a segment
 * is written again only after its readers have finished, and the copy is submitted after the write. */
static VkCommandBuffer up_cmd(void);
static int ring_dev_sync(void) {                   /* 1: a copy was recorded */
    if (!R.ring_dev || R.ring_pos <= R.ring_sub_pos) return 0;
    VkBufferCopy c = {R.ring_sub_pos, R.ring_sub_pos, R.ring_pos - R.ring_sub_pos};
    vkCmdCopyBuffer(up_cmd(), R.ring, R.ring_dev, 1, &c);
    R.ring_sub_pos = R.ring_pos;
    return 1;
}
static uint64_t ring_raw(const void *p, uint64_t n) {
    R.ring_pos = (R.ring_pos + RING_ALIGN - 1) & ~(uint64_t)(RING_ALIGN - 1);
    if (n > R.ring_size / 4) vkd_fail("a range of %llu bytes does not fit the stream ring (%llu MB)", (unsigned long long)n, (unsigned long long)(R.ring_size >> 20));
    if (g_ring_fence) {
        uint64_t seg = R.ring_size / RING_NSEG;
        if ((R.ring_pos + (n ? n : 1) - 1) / seg != (uint64_t)g_ring_seg) {      /* past this segment (a 0-byte range at its very end too) */
            int s = (g_ring_seg + 1) % RING_NSEG;
            ring_dev_sync();                       /* this segment's bytes, in the submission ring_enter stamps it with */
            ring_enter(s); R.ring_pos = R.ring_sub_pos = (uint64_t)s * seg;
        }
    } else if (R.ring_pos + n > R.ring_size) {     /* everything that reads the ring has finished */
        LONG64 t0 = tk();
        cmd_wait_all(); cb_ring_wrap(); R.ring_pos = R.ring_sub_pos = 0; R.ring_gen++; ring_inval_all(); R.ring_wraps++;
        R.ring_waits++; R.ring_wait_ticks += tk() - t0;
    }
    uint64_t off = R.ring_pos;
    if (p) memcpy((uint8_t *)R.ring_mem.map + off, p, (size_t)n);
    R.ring_pos += n;
    return off;
}
static uint64_t ring_raw_host(const void *p, uint64_t n) {      /* a slice only copies read from R.ring (texture uploads, vrc_fill): not mirrored */
    ring_dev_sync();
    uint64_t off = ring_raw(p, n);
    if (R.ring_dev) R.ring_sub_pos = R.ring_pos;
    return off;
}
static LONG64 g_rp_asked, g_rp_hits, g_rp_bytes;     /* finding 138: the range cache of ring_put ("nvn_vk_ring:" line) */
static int g_ngcp;                                 /* [witchtime] issues 132, 133: GPU buffer copies not in guest memory yet (gcp_add) */
static void gcp_patch(uint64_t addr, uint64_t size, uint64_t off);
static uint64_t ring_put(uint64_t addr, uint64_t size) {
    unsigned h = (unsigned)(((addr >> 4) ^ (size * 0x9E3779B1u)) * 2654435761u) >> 19;
    int tomb = -1;
    g_rp_asked++;
    for (int probe = 0; probe < 8; probe++) {
        unsigned i = (h + (unsigned)probe) & 8191;
        if (R.acache[i].gen == R.gen) {
            if (R.acache[i].addr == addr && R.acache[i].size == size) { g_rp_hits++; return R.acache[i].off; }
            if (!R.acache[i].size && tomb < 0) tomb = (int)i;
            continue;
        }
        h = tomb >= 0 ? (unsigned)tomb : i;
        break;
    }
    if (tomb >= 0 && R.acache[h & 8191].gen == R.gen && R.acache[h & 8191].size) h = (unsigned)tomb;
    uint64_t off = ring_raw(P(addr), size);
    if (g_ngcp) gcp_patch(addr, size, off);
    g_rp_bytes += (LONG64)size;
    h &= 8191;
    if (R.acache[h].gen != R.gen) {
        if (R.acache_n < 8192) R.acache_used[R.acache_n++] = (uint16_t)h;
        else { ring_inval_all(); R.acache_used[R.acache_n++] = (uint16_t)h; }
    }
    R.acache[h].addr = addr; R.acache[h].size = size; R.acache[h].off = off; R.acache[h].gen = R.gen;
    if (addr < R.acache_lo) R.acache_lo = addr;
    if (addr + size > R.acache_hi) R.acache_hi = addr + size;
    return off;
}

/* ---------------------------------------------------------------- formats */
static VkFormat comp_fmt(int comps, int i) {
    static const int b8[4] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}, b16[4] = {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM},
                     b32[4] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT};
    static const struct { uint8_t w, o; } m[12] = {{8, 0}, {8, 1}, {8, 4}, {8, 5}, {16, 6}, {16, 0}, {16, 1}, {16, 4}, {16, 5}, {32, 2}, {32, 0}, {32, 1}};      /* offsets: UNORM 0 SNORM 1 USCALED 2 SSCALED 3 UINT 4 SINT 5 SFLOAT 6; 32-bit: UINT 0 SINT 1 SFLOAT 2 */
    return (VkFormat)((m[i].w == 8 ? b8 : m[i].w == 16 ? b16 : b32)[comps - 1] + m[i].o);
}
static int fmt_supported(VkFormat f, VkFlags need) { VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(V.gpu, f, &p); return (p.optimalTilingFeatures & need) == need; }
/* NVN texture format -> Vulkan. *expand = 1 + component kind when a 3-component format is stored with 4; *decode = 1 when the texels are decoded to RGBA8 on the CPU. */
static VkFormat tex_vkfmt(int nf, int *expand, int *decode) {
    static int d24 = -1, d24s8, astc;
    if (d24 < 0) { d24 = fmt_supported(VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT); d24s8 = fmt_supported(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT); astc = D.f2.features.textureCompressionASTC_LDR != 0;
        if (getenv("WT_VK_TEST") && (atoi(getenv("WT_VK_TEST")) & 16)) { astc = 0; printf("nvn_vk: TEST (WT_VK_TEST bit 16): ASTC decoded by the CPU, as on a GPU without it\n"); }      /* [witchtime] */
        if (getenv("WT_VK_TEST") && (atoi(getenv("WT_VK_TEST")) & 8)) { d24 = d24s8 = 0; printf("nvn_vk: TEST (WT_VK_TEST bit 8): 24-bit depth formats not used: D32_SFLOAT / D32_SFLOAT_S8 as on a GPU without them\n"); } }      /* session 14: the missing stage pieces on NVIDIA only */
    *expand = 0; *decode = 0;
    if ((nf >= 0x01 && nf <= 0x30) || (nf >= 0x6D && nf <= 0x78)) {
        int comps = nf >= 0x6D ? 4 : (nf - 1) / 12 + 1, i = nf >= 0x6D ? nf - 0x6D : (nf - 1) % 12;
        if (comps == 3) { *expand = 1 + i; comps = 4; }
        return comp_fmt(comps, i);
    }
    if (nf >= 0x79 && nf <= 0x94) {
        if (astc) return (VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * ((nf - 0x79) % 14) + (nf >= 0x87));
        *decode = 1;
        /* [issue 22] decoded, then BC3 (tex_encode_bc3): RGBA8 is 16-25 times the 8x8 / 10x10 blocks, 6.7 GB in a fight;
         * BC3 is a quarter of it. WT_VK_ASTC_BC=0: RGBA8 as before */
        static int bc = -1;
        if (bc < 0) bc = !(getenv("WT_VK_ASTC_BC") && !atoi(getenv("WT_VK_ASTC_BC")));
        if (bc) return nf >= 0x87 ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
        return nf >= 0x87 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    }
    switch (nf) {
    case 0x31: return VK_FORMAT_S8_UINT; case 0x32: return VK_FORMAT_D16_UNORM; case 0x33: return d24 ? VK_FORMAT_X8_D24_UNORM_PACK32 : VK_FORMAT_D32_SFLOAT; case 0x34: return VK_FORMAT_D32_SFLOAT;
    case 0x35: { static int f32 = -1; if (f32 < 0) { const char *e = getenv("WT_VK_D32S8"); f32 = e && atoi(e) != 0; if (f32) printf("nvn_vk: forcing D32_SFLOAT_S8_UINT for NVN 0x35 (WT_VK_D32S8=1)\n"); } return (!f32 && d24s8) ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT; } case 0x36: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case 0x37: case 0x38: return VK_FORMAT_R8G8B8A8_SRGB; case 0x39: return VK_FORMAT_R4G4B4A4_UNORM_PACK16; case 0x3A: case 0x3B: return VK_FORMAT_R5G5B5A1_UNORM_PACK16;
    case 0x3C: return VK_FORMAT_R5G6B5_UNORM_PACK16; case 0x3D: return VK_FORMAT_A2B10G10R10_UNORM_PACK32; case 0x3E: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case 0x3F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32; case 0x40: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case 0x41: return VK_FORMAT_BC1_RGB_UNORM_BLOCK; case 0x42: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK; case 0x43: return VK_FORMAT_BC2_UNORM_BLOCK; case 0x44: return VK_FORMAT_BC3_UNORM_BLOCK;
    case 0x45: return VK_FORMAT_BC1_RGB_SRGB_BLOCK; case 0x46: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK; case 0x47: return VK_FORMAT_BC2_SRGB_BLOCK; case 0x48: return VK_FORMAT_BC3_SRGB_BLOCK;
    case 0x49: return VK_FORMAT_BC4_UNORM_BLOCK; case 0x4A: return VK_FORMAT_BC4_SNORM_BLOCK; case 0x4B: return VK_FORMAT_BC5_UNORM_BLOCK; case 0x4C: return VK_FORMAT_BC5_SNORM_BLOCK;
    case 0x4D: return VK_FORMAT_BC7_UNORM_BLOCK; case 0x4E: return VK_FORMAT_BC7_SRGB_BLOCK; case 0x4F: return VK_FORMAT_BC6H_SFLOAT_BLOCK; case 0x50: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case 0x95: return VK_FORMAT_B5G6R5_UNORM_PACK16; case 0x99: case 0x9A: return VK_FORMAT_B8G8R8A8_UNORM; case 0x9B: case 0x9C: return VK_FORMAT_B8G8R8A8_SRGB;
    }
    return VK_FORMAT_UNDEFINED;
}
static VkFlags fmt_aspect(VkFormat f) {
    switch (f) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT: return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}
static VkFormat vertex_vkfmt_compute(int nf) {
    if ((nf >= 0x01 && nf <= 0x30) || (nf >= 0x6D && nf <= 0x78)) return comp_fmt(nf >= 0x6D ? 4 : (nf - 1) / 12 + 1, nf >= 0x6D ? nf - 0x6D : (nf - 1) % 12);
    if (nf >= 0x51 && nf <= 0x68) {
        int comps = (nf - 0x51) / 6 + 1, t = (nf - 0x51) % 6;
        if (t >= 4) return VK_FORMAT_UNDEFINED;                       /* 32-bit scaled: Vulkan has none */
        return (VkFormat)(comp_fmt(comps, t < 2 ? 0 : 5) + 2 + (t & 1));
    }
    switch (nf) {
    case 0x3D: return VK_FORMAT_A2B10G10R10_UNORM_PACK32; case 0x3E: return VK_FORMAT_A2B10G10R10_UINT_PACK32; case 0x69: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case 0x6A: return VK_FORMAT_A2B10G10R10_SINT_PACK32; case 0x6B: return VK_FORMAT_A2B10G10R10_USCALED_PACK32; case 0x6C: return VK_FORMAT_A2B10G10R10_SSCALED_PACK32;
    }
    return VK_FORMAT_UNDEFINED;
}
static VkFormat vertex_vkfmt(int nf) {
    static VkFormat lut[256];
    static int init;
    if (!init) { for (int i = 0; i < 256; i++) lut[i] = vertex_vkfmt_compute(i); init = 1; }
    return (unsigned)nf < 256u ? lut[nf] : VK_FORMAT_UNDEFINED;
}
/* The vertex input of a draw as Vulkan describes it (the draw, and the look-ahead of nvn_vk_m4.c). Attribute i reads
 * location i; a stream an attribute names that has a buffer (bit set in `present`) gets a binding of its own, in the order
 * first met; an attribute without one reads (0, 0, 0, 1) from a constant binding placed last (integer inputs the integer
 * copy at offset 16). bstream[b]: the stream of binding b, -1 for the constant one. *badfmt: a format Vulkan has no
 * equivalent for (its attribute reads the constant), 0 when none. vstream: {stride, divisor} of each stream. */
static void vin_describe(int nattr, const uint32_t *vattr, const uint32_t *vstream, uint32_t present, uint32_t ints, uint32_t sints,
                         VkVertexInputBindingDescription2EXT *bd, uint32_t *pnb, VkVertexInputAttributeDescription2EXT *ad, uint32_t *pna, int *bstream, int *badfmt) {
    uint32_t nb = 0, na = 0, bmap[32], need_const = 0;
    memset(bmap, 0xff, sizeof bmap);
    *badfmt = 0;
    for (int i = 0; i < 16; i++) {
        uint32_t a = i < nattr ? vattr[i] : 0;
        int nf = (int)(a & 0xff), stream = (int)((a >> 8) & 31);
        VkFormat f = nf ? vertex_vkfmt(nf) : VK_FORMAT_UNDEFINED;
        if (nf && !f && !*badfmt) *badfmt = nf;
        memset(&ad[na], 0, sizeof ad[na]);
        ad[na].sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT; ad[na].location = (uint32_t)i;
        if (f && stream < 16 && (present >> stream & 1)) {
            if (bmap[stream] == 0xffffffffu) {
                bmap[stream] = nb;
                memset(&bd[nb], 0, sizeof bd[nb]);
                bd[nb].sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT; bd[nb].binding = nb; bd[nb].stride = vstream[stream * 2];
                bd[nb].inputRate = vstream[stream * 2 + 1] ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX; bd[nb].divisor = vstream[stream * 2 + 1] ? vstream[stream * 2 + 1] : 1;
                bstream[nb] = stream; nb++;
            }
            ad[na].binding = bmap[stream]; ad[na].format = f; ad[na].offset = a >> 14; na++;
        } else {                                   /* not supplied: (0, 0, 0, 1), as OpenGL's current attribute value; integer inputs take the integer copy */
            ad[na].binding = 16; ad[na].format = (ints >> i & 1) ? ((sints >> i & 1) ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT) : VK_FORMAT_R32G32B32A32_SFLOAT; ad[na].offset = (ints >> i & 1) ? 16 : 0;
            need_const = 1; na++;
        }
    }
    if (need_const) {
        memset(&bd[nb], 0, sizeof bd[nb]);
        bd[nb].sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT; bd[nb].binding = nb; bd[nb].stride = 0; bd[nb].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE; bd[nb].divisor = 1;
        for (uint32_t i = 0; i < na; i++) if (ad[i].binding == 16) ad[i].binding = nb;
        bstream[nb] = -1; nb++;
    }
    *pnb = nb; *pna = na;
}

/* ---------------------------------------------------------------- images */
static volatile LONG g_hdr_var;                    /* [witchtime] HDR with the scene's bright parts above white: peak / white in eighths, bit 30 = hdr_gamma srgb; 0 = none (hdr_var) */
static Tex *g_hdr_tm;                              /* the target of the frame's tone map draw (draw_prepare), whose values above white the HDR pass adds (hdr_tm_view) */
static LONG64 g_hdr_tm_frame;
typedef struct VView { EView e; int vtype, attach; VkImageView view; struct VView *next; } VView;
struct VTex {
    uint32_t magic; Tex *t; VkImage img; VMem mem; VkFormat fmt; VkImageLayout layout; VkFlags aspect;
    int w, h, d, levels, layers, samples, expand, decode, bc7, is3d, feedback, bpb, bw, bh;
    int storage;                                   /* [witchtime] made with VK_IMAGE_USAGE_STORAGE_BIT */
    int can_color;                                 /* [issue 398] made with VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT */
    int drawn;                                     /* [witchtime] issue 259: has been the colour target of a pass */
    uint32_t touch_gen, attach_gen;                /* bumped on layout change / upload / write; matches g_attach_gen while bound as target */
    int fl; VkFormat fl_twin;                      /* [witchtime] made with a view format list: its own format and fl_twin (Turnip, see vt_get2) */
    int rs; float sx, sy;                          /* track O: rs = 1 when the image is scaled from the game's texture, smaller or larger (w, h are the image's; sx, sy = image / game; PR #8) */
    int post;                                      /* [witchtime] issue 118: of the picture's scale (after FSR), not the scene's (rs_size) */
    VkFormat gfmt;                                 /* [witchtime] from Moon River #152: the game's 8-bit format of a target made in 16 bits (rt16_on), else 0; bpb stays the game's */
    uint32_t put_gen;                              /* [witchtime] bumped on CPU upload (vt_put / write_region) */
    struct VTex *hud_up;                           /* [witchtime] GPU-upscaled twin image for HUD/UI draws */
    uint32_t hud_up_gen;                           /* put_gen the hud_up twin was built from */
    VView *views; VTex *next, *prev;
};
/* [witchtime] from Moon River #152, color_depth = 16: the game's 8-bit screen-class colour targets (RGBA8 / BGRA8: in B3 the
 * 1600x900 window texture, which FXAA draws the tone-mapped scene into and the HUD goes over, and the 800x448 and 480x270
 * targets; the scene itself is R11G11B10F already) are made in R16G16B16A16_UNORM, which clamps to 0..1 as the 8-bit formats do
 * and holds every k / 255 exactly (65535 = 255 x 257), so what the game writes reads back the same; only blends and filtered
 * reads keep the fractions 8 bits rounded away. The picture is dithered once at the present (hdr_pass). What the game reads or
 * writes with the CPU still goes through 8 bits (an 8-bit temporary and a blit: rs_temp, vt->gfmt). Latched at the first image.
 * Frame generation takes the window texture: its pictures are RGBA16F then (fg_make), AMD's interface has no 16-bit UNORM format.
 * The upscalers never see these: they run on the float scene (nvn_vk_fsr.c fsr_hdr). */
static int g_rt16 = -1;
static LONG64 g_rt16_images, g_rt16_bytes, g_rt16_demoted;
static Tex *g_rt16_keep[64];                       /* textures that went back to 8 bits (rt16_demote) */
static int g_rt16_nkeep;
static int rt16_kept(const Tex *t) { for (int i = 0; i < g_rt16_nkeep; i++) if (g_rt16_keep[i] == t) return 1; return 0; }
static void rt16_keep_forget(const Tex *t) { for (int i = 0; i < g_rt16_nkeep; i++) if (g_rt16_keep[i] == t) { g_rt16_keep[i] = g_rt16_keep[--g_rt16_nkeep]; return; } }
static int rt16_on(void) {
    if (g_rt16 < 0) {
        const GfxOptions *o = gfx_options();
        const VkFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                             VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        const char *why = !o->color_depth16 || fmt_supported(VK_FORMAT_R16G16B16A16_UNORM, need) ? NULL : "the GPU (it cannot draw, blend, filter and blit 16-bit UNORM colour)";
        g_rt16 = o->color_depth16 && !why;
        if (o->color_depth16) { printf("nvn_vk_rt16: color_depth = 16: %s%s\n", why ? "stays 8 bits because of " : "the game's 8-bit screen targets are made in 16 bits a colour", why ? why : ""); fflush(stdout); }
    }
    return g_rt16;
}
/* ---- Track O: internal resolution scale (graphics.ini resolution_scale; WT_VK_SCALE wins; plan\phases\O1_options.md, session 7).
 * A texture of the screen class (2D, one layer, attachable, the game's size exactly 1920x1080 >> k, k = 0..6) gets an image
 * of round(size * scale); everything the game says in ITS pixels about such an image is converted where it is used:
 * viewport, scissor, clear rectangles, copy / blit / resolve / downsample regions, uploads and read-backs (through a
 * temporary image of the game's size), the crop of the present. The size table of the shaders (c2) and the regions the game
 * reads keep the game's sizes. Fragment stages are translated with MxIn.screen_scale (another hash: ssrc_hb). At 1.0 none
 * of this runs: every branch is behind RS_ON or VTex.rs / R.pass_rs, which are then 0. */
static float g_rs = -1.0f;
static uint32_t g_rs_flips;                         /* [witchtime] how often the scale left or reached 1.0 while the game ran (rs_apply) */
static LONG64 g_rs_images, g_rs_stages, g_rs_fcs, g_rs_tf, g_rs_up, g_rs_down, g_rs_blits;
static LONG64 g_rs_bytes;                          /* PR #8 review: device memory taken by the scaled images made (reported at exit: what a scale above 1.0 costs) */
#define RS_MAX 3.0f                                /* PR #8 (stephenjayakar): the upper limit of resolution_scale / WT_VK_SCALE (was 1.0; the PR's 4.0 capped at 2.0).
                                                      [Recomps#1] 3.0: Bayonetta 2 renders at 1280x720, so 3.0 = 3840x2160 (4K), the same pixel count as
                                                      Smash's 2.0 (1920x1080 base) that the cap of 2.0 was measured for */
/* [witchtime] issue 118, FSR quality modes: the scene is drawn at a scale of its own (render) and FSR brings it to the picture's
 * (rs_scale, resolution_scale). The images after FSR (the window's, the tonemap's target: VTex.post) keep the picture's scale.
 * The upscaler mode is latched here with both scales, so a change applies with rs_apply (the PC panel's A_SCALE rows). */
static float g_rs_r = -1.0f;                        /* render scale: rs_scale() / FSR's ratio, never below 1.0 (fs5548 and fs1693 store kept
                                                       images at the game's pixels: a raster smaller than the game's leaves texels out) */
static int g_rs_mode;                               /* gfx_options()->upscaler as latched: 0 off, 1 FSR native, 2 .. 5 quality .. ultra performance; 6 .. 10 DLSS, 11 .. 15 FSR 4, 16 .. 20 XeSS, 21 .. 25 FSR 1, 26 .. 30 TAA / TAAU in the same order */
static float fsr_ratio(int mode);                   /* nvn_vk_fsr.c */
static float rs_scale(void) {
    if (g_rs < 0) {
        const char *e = getenv("WT_VK_SCALE");
        float v = e && atof(e) > 0 ? (float)atof(e) : gfx_options()->scale;
        if (v < 0.25f) v = 0.25f;
        /* PR #8 (stephenjayakar): above 1.0 = supersampling (the present reduces the picture in 2:1 steps, rs_reduce). The PR
         * allowed up to 4.0; capped at 2.0 here (review 2026-10-16): 2.0 is the 4K case that was measured, the screen-class
         * targets' memory grows with the square of the scale and a failed vkAllocateMemory is fatal (vmem_alloc -> vkd_fail) */
        if (v > RS_MAX) v = RS_MAX;
        g_rs_mode = gfx_options()->upscaler;
        float r = v / fsr_ratio(g_rs_mode);
        g_rs_r = r >= 1.0f ? r : v < 1.0f ? v : 1.0f;
        MemoryBarrier();                            /* the workers read RS_ON: both scales before g_rs says they are made */
        g_rs = v;
    }
    return g_rs;
}
static float rs_render_scale(void) { rs_scale(); return g_rs_r; }
/* [witchtime] aspect ratios (RECOMPS_ASPECT, game_shim_eh.c; docs/STATUS.md "Aspect ratios"): the game's window takes the
 * screen's shape, but its scene targets keep 16:9 sizes (1600x896 ...) and are stretched into it: such a target (of the
 * 16:9 class, not of the window's) is made this much wider again (narrower than 16:9: narrower, a foldable's inner screen
 * drew 1.5 times the columns it shows), so the scene has the window's pixels across */
__declspec(dllimport) extern volatile float game_aspect;      /* game_shim_eh.c: the shape in use; it changes while the game runs (a foldable) */
static float rs_aspect(void) {
    float a = game_aspect;
    if (a < 0.0f) { const char *e = getenv("RECOMPS_ASPECT"); a = e ? (float)atof(e) : 0.0f; }      /* before the game's first use */
    return !(a >= 0.25f && a <= 8.0f) || fabsf(a - 16.0f / 9.0f) < 0.001f ? 0.0f : a;
}
static float rs_xstretch(void) { float a = rs_aspect(); return a > 0.0f ? a * 9.0f / 16.0f : 1.0f; }
#define RS_ON (rs_scale() != 1.0f || rs_render_scale() != 1.0f || rs_xstretch() != 1.0f)
#include "rs_pyramid.h"
/* [Recomps#1] the screen size the classes derive from is the game's window texture (Bayonetta 2: 1280x720, the size it
 * renders at; Smash: 1920x1080): nvn_gl.c win_initialize tells it (nvn_vk_rs_base); 1280x720 before that. With Smash's
 * fixed 1920x1080 no image of ours was ever scaled (finding 82). */
static int g_rs_bw = 1280, g_rs_bh = 720;
void nvn_vk_rs_base(int w, int h) {
    if (w <= 0 || h <= 0 || (w == g_rs_bw && h == g_rs_bh)) return;
    printf("nvn_vk_scale: screen size %dx%d (the game's window texture; was %dx%d)\n", w, h, g_rs_bw, g_rs_bh);
    g_rs_bw = w; g_rs_bh = h;
}
/* [witchtime] B3 draws its scene into 1600x896 targets (1440x816 when its dynamic resolution steps down) with chains of halves
 * down to 45x25, besides its 1600x900 window: a target of the window's shape (within 1.5 %), 40 x 22 or larger, is of the
 * screen class too (shadow maps and other square or odd targets are not). Uploaded textures (packaged) are never scaled. */
/* [witchtime] fixed-size scene buffers of B3 that are not of the window's shape: 520x360 is the volumetric pass of the clouds
 * of erasure (tessellated patches into two RGBA16F targets + D16, a 3-layer RGBA16F array; sampled by a full-screen pass):
 * at 4K it stayed 520x360. Arrays of these sizes are scaled too (all the attachments of their passes together). */
static int rs_extra_class(int w, int h) { return w == 520 && h == 360; }
/* [issue 207] At a scale these are drawn in the scene's pixels (1440 / 520 times the scene's scale): the clouds are cut out around
 * what stands before them in this pass, and at 520x360 times the scale that edge stepped in blocks 2.8 pixels wide around the
 * player. 7.7 times the pixels of the pass. Not at 1.0 (nothing is scaled there): the console's look.
 * WT_VK_CLOUD_SCALE=<cap>: at most that scale for these (a weak GPU; the pass is tessellated): 4K A/B at equal load before the
 * factor, 1.0 against 2.4: 78-81 % against 75-77 % of frames at 60. */
static float rs_extra_scale(float base) {
    static float cap = -1;
    if (cap < 0) { const char *e = getenv("WT_VK_CLOUD_SCALE"); cap = e ? (float)atof(e) : 1e9f; }
    float v = base >= 1.0f ? base * (1440.0f / 520.0f) : base;      /* below 1.0 the player asked for less work */
    if (v > cap) v = cap;
    return v < 1.0f && base >= 1.0f ? 1.0f : v;
}
/* [witchtime] console_mode = handheld (Android's default): the scene targets are 896x496 and its halves, 56:31, which is
 * 1.6 % wider than 16:9 and so outside the test below: they stayed at the game's size at any scale */
static int rs_handheld(int w, int h) { return w >= 40 && h >= 22 && w * 31 == h * 56; }
static int rs_window_class(int w, int h) {
    for (int k = 0; k < 7; k++) if (w == g_rs_bw >> k && h == g_rs_bh >> k) return 1;
    if (w < 40 || h < 22) return 0;
    /* the shape of the picture, which the window textures have unless they are made for a wider one (game_shim_eh.c aspect_max) */
    double a = (double)w / h, b = rs_aspect() > 0.0f ? (double)rs_aspect() : 16.0 / 9.0;
    return (a > b * 0.985 && a < b * 1.015) || (rs_handheld(w, h) && rs_aspect() == 0.0f);
}
static int rs_169_class(int w, int h) {                  /* [witchtime] a scene target of 16:9 in a window of another shape (rs_xstretch) */
    double a = (double)w / h, b = 16.0 / 9.0;
    return !rs_window_class(w, h) && w >= 40 && h >= 22 && ((a > b * 0.985 && a < b * 1.015) || rs_handheld(w, h));
}
static int rs_screen_class(int w, int h) { return rs_extra_class(w, h) || rs_window_class(w, h) || rs_169_class(w, h); }
/* [witchtime] issue 118: the image size of a screen-class texture of game size gw x gh, of the picture's scale (post) or the scene's */
static void rs_size(int gw, int gh, int post, int *w, int *h) {
    float base = post ? rs_scale() : rs_render_scale();
    float sc = rs_extra_class(gw, gh) ? rs_extra_scale(base) : base, xs = rs_169_class(gw, gh) ? rs_xstretch() : 1.0f;
    *w = (int)((float)gw * sc * xs + 0.5f); *h = (int)((float)gh * sc + 0.5f);
    if (*w < 1) *w = 1; if (*h < 1) *h = 1;
}
/* A coordinate of the game's grid on a scaled image (nearest image texel edge, inside 0..max). */
static int rs_edge(int v, float s, int max) { double r = floor((double)v * s + 0.5); return r < 0 ? 0 : r > max ? max : (int)r; }      /* [Recomps#1] clamped before the conversion (finding 83: rs_rect) */
/* Session 9: the textures of the game's window (nvn_gl.c win_initialize keeps the list; also noted here at every present).
 * WT_VK_UI_NATIVE=1 (resolution scale, experiment): a window texture is NOT scaled, so what the game draws straight into it
 * (its last full-screen pass and the 2D interface after it) is drawn at the game's 1920x1080. */
int nvn_front_tex_is_window(const Tex *t);
static Tex *g_wintex[8];
static LONG64 g_rs_mixed, g_rs_twoscale;           /* g_rs_twoscale: [witchtime] issue 118, passes with attachments of both scales (pass_begin) */
static int wintex_is(const Tex *t) { if (nvn_front_tex_is_window(t)) return 1; for (int i = 0; i < 8; i++) if (g_wintex[i] == t) return 1; return 0; }
static void wintex_note(Tex *t) { if (!t || wintex_is(t)) return; for (int i = 0; i < 8; i++) if (!g_wintex[i]) { g_wintex[i] = t; return; } }
/* [witchtime] Textures that stay at the game's size: a scaled image the game binds as a storage image (B3: fragment programs
 * #1693 / #5548 write 800x448, 720x408 and 512x288 targets with SUST at gl_FragCoord in the game's pixels) is dropped and made
 * again at its size the first time (resolve_image); its contents are written by the shader. So are the levels below #5548's
 * (rs_keep_level). */
static Tex *g_rs_keep[256];
static int g_rs_nkeep;
static LONG64 g_rs_demoted;
static int g_rs_demoting;                          /* vk_drop called by the demotion below (not a finalize) */
/* [witchtime] issue 126: the mist (the clouds of erasure's patches, drawn into the 520x360 class) fades against the scene with
 * the minimum of #5548's half-size depth image, which stays at the game's size. At a scale its cut-out around characters and
 * buildings steps in 2 game pixels (4.8 of the picture's at 2160p), and #5548 takes 2x2 texels of the scaled depth for each,
 * a part of the footprint: over an object that fades through the dither the minimum misses it in a grid of dots. #5548's own
 * colour target holds the same linear depth for every pixel of the scaled scene (red), so those draws sample it instead, with
 * a sampler that returns the minimum of its 2x2 texels (the dither's pixels are the image's). Not at 1.0 (nothing is kept).
 * WT_VK_MISTDEPTH=0: off; =alt (TEST): on in odd frames only, an A/B in two frames of one run. */
static Tex *g_rs_fine_kept, *g_rs_fine_full;       /* the kept image and the colour target of the draw that stored it */
static LONG64 g_rs_fine_draws;
static int rs_fine_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("WT_VK_MISTDEPTH"); on = !e ? 1 : !strcmp(e, "alt") ? 2 : atoi(e) != 0; }
    return on == 2 ? (int)(nvn_front_frame_next() & 1) : on;
}
static Tex *g_rs_post[64];                         /* [witchtime] issue 118: tonemap targets made at the picture's scale (rs_promote) */
static int g_rs_npost;
static int rs_post_has(const Tex *t) { for (int i = 0; i < g_rs_npost; i++) if (g_rs_post[i] == t) return 1; return 0; }
static void rs_post_forget(const Tex *t) { for (int i = 0; i < g_rs_npost; i++) if (g_rs_post[i] == t) { g_rs_post[i] = g_rs_post[--g_rs_npost]; return; } }
static int rs_keep_has(const Tex *t) { for (int i = 0; i < g_rs_nkeep; i++) if (g_rs_keep[i] == t) return 1; return 0; }
static void rs_keep_forget(const Tex *t) { for (int i = 0; i < g_rs_nkeep; i++) if (g_rs_keep[i] == t) { g_rs_keep[i] = g_rs_keep[--g_rs_nkeep]; return; } }
static int rs_ui_native(void) { static int on = -1; if (on < 0) on = getenv("WT_VK_UI_NATIVE") && atoi(getenv("WT_VK_UI_NATIVE")); return on; }
static VTex *g_vtex_all;
static struct { VTex *vt; uint64_t serial; } *g_garbage;
static int g_ngarbage, g_garbage_cap;
static VkFlags layout_access(VkImageLayout l) {
    switch (l) {
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return VK_ACCESS_TRANSFER_WRITE_BIT; case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return VK_ACCESS_TRANSFER_READ_BIT;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return VK_ACCESS_SHADER_READ_BIT; case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_GENERAL: return VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    default: return 0;
    }
}
/* The stages that use an image in layout l (is_dst: the stages after the change wait), not every command: a layout change
 * no longer waits for draws and dispatches that have nothing to do with the image. UNDEFINED stays every command: our own
 * images are made UNDEFINED again to drop what they hold (the reduce chain, the HDR picture, the flash and menu canvases)
 * while last frame's commands may still read them. GENERAL (storage, compute) and anything else: every command. */
static VkPipelineStageFlags layout_stage(VkImageLayout l, int is_dst) {
    VkPipelineStageFlags sh = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                              (D.f2.features.geometryShader ? VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT : 0) |
                              (D.f2.features.tessellationShader ? VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT : 0);
    switch (l) {
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return VK_PIPELINE_STAGE_TRANSFER_BIT;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | sh;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return sh;
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: return is_dst ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    default: return VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    }
}
static void image_barrier(VkImage img, VkFlags aspect, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    DBG_ASSERT(!R.in_pass, "debug: an image layout change inside a render pass");
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = img;
    b.subresourceRange.aspectMask = aspect; b.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS; b.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    b.srcAccessMask = layout_access(from); b.dstAccessMask = layout_access(to); b.oldLayout = from; b.newLayout = to;
    vkCmdPipelineBarrier(R.cmd, layout_stage(from, 0), layout_stage(to, 1), 0, 0, NULL, 0, NULL, 1, &b);
}
static void vt_layout(VTex *vt, VkImageLayout to) {
    if (vt->layout == to) return;
    pass_end();
    if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT && vt->layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL &&
        to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && R.recording && g_cmd_draws > 0 && bc_iso_mode() > 0) {      /* [issue 398] finish the depth pre-pass before its depth->sample HiZ resolve */
        int slot = R.cur;
        cmd_submit(NULL, NULL); g_splits++;
        if (bc_iso_mode() >= 2 && R.slot[slot].pending) slot_wait(&R.slot[slot]);
        g_bc_iso = 4;
    }
    cmd_begin();
    image_barrier(vt->img, vt->aspect, vt->layout, to);
    vt->layout = to;
    vt->touch_gen++;
}
/* [issue 55] VkRenderPass / VkFramebuffer fallback cache (D.use_rp): Intel Windows drivers < 101.5000 crash inside
 * vkCmdBeginRendering on the first pass after a depth-only pass in the same command buffer.
 * - rp_get is thread-safe (g_rp_lock): called from the render thread, M4 pipeline workers, and the FSR velocity pipeline thread.
 * - fb_get / fb_invalidate_vtex are render-thread only: framebuffers referencing a VTex's views are destroyed in vt_destroy
 *   (after the GPU has finished using that VTex) right before its VkImageViews are destroyed. */
typedef struct {
    int32_t cfmt[8], dfmt;                         /* VkFormat; 0 (VK_FORMAT_UNDEFINED) = unused slot / no depth */
    uint8_t clayout[8], dlayout;                   /* 0 = COLOR/DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 1 = GENERAL */
    uint8_t ncolor, samples, load_dont_care, pad;
} RpKey;
typedef struct RpEntry { RpKey k; VkRenderPass rp; struct RpEntry *next; } RpEntry;
typedef struct { VkRenderPass rp; uint32_t w, h, nviews; VkImageView views[9]; } FbKey;
typedef struct FbEntry { FbKey k; VkFramebuffer fb; unsigned bucket; struct FbEntry *next, *prev, *all_next, *all_prev; } FbEntry;
static RpEntry *g_rp[256];
static CRITICAL_SECTION g_rp_lock;
static int g_rp_lock_init;
static LONG64 g_rp_made, g_fb_made, g_fb_live;
static FbEntry *g_fb[1024], *g_fb_all;
static uint64_t rp_hash(const void *p, size_t n) {
    const uint8_t *b = p; uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ULL;
    return h;
}
/* [witchtime] from Moon River #152: a view of a 16-bit target (vt->gfmt) in another 8-bit format of the game: the image's own
 * format (no 8-bit view of a 64-bit texel exists); *swap: the other channel order (BGRA <-> RGBA), which a sampled view swizzles
 * back. Not seen in B3. */
static VkFormat rt16_view_fmt(const VTex *vt, VkFormat f, int *swap) {
    *swap = (f == VK_FORMAT_R8G8B8A8_UNORM && vt->gfmt == VK_FORMAT_B8G8R8A8_UNORM) || (f == VK_FORMAT_B8G8R8A8_UNORM && vt->gfmt == VK_FORMAT_R8G8B8A8_UNORM);
    if (f != vt->gfmt && !*swap) { static int said; if (said++ < 4) { printf("nvn_vk_rt16: a view of Vulkan format %d of a 16-bit target (game format %d): the target's own format is used\n", (int)f, (int)vt->gfmt); fflush(stdout); } }
    return vt->fmt;
}
static VkFormat target_vkfmt(const TargetRef *r, const VTex *vt) {
    VkFormat f = vt->fmt;
    if ((r->view.set & 0x84) == 0x84 && r->view.format && r->view.format != r->tex->b.format &&
        vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT && !vt->decode && !vt->expand) {
        int ex, dec, swap;
        VkFormat f2 = tex_vkfmt(r->view.format, &ex, &dec);
        if (f2 && !ex && !dec && fmt_aspect(f2) == VK_IMAGE_ASPECT_COLOR_BIT) f = vt->gfmt ? rt16_view_fmt(vt, f2, &swap) : f2;
    }
    if (vt->fl && f != vt->fmt && f != vt->fl_twin) f = vt->fmt;
    return f;
}
static VkRenderPass rp_get(const RpKey *k0) {
    RpKey k = *k0;
    if (k.ncolor > 8) k.ncolor = 8;
    if (!k.samples) k.samples = 1;
    k.pad = 0;
    for (int i = 0; i < 8; i++) if (i >= k.ncolor || !k.cfmt[i]) { k.cfmt[i] = 0; k.clayout[i] = 0; }
    if (!k.dfmt) k.dlayout = 0;
    unsigned b = (unsigned)(rp_hash(&k, sizeof k) & 255);
    EnterCriticalSection(&g_rp_lock);
    for (RpEntry *e = g_rp[b]; e; e = e->next) if (!memcmp(&e->k, &k, sizeof k)) { VkRenderPass r = e->rp; LeaveCriticalSection(&g_rp_lock); return r; }
    VkAttachmentDescription atts[9];
    VkAttachmentReference cref[8], dref;
    uint32_t natt = 0;
    int has_color = 0, has_depth = k.dfmt != 0;
    for (int i = 0; i < k.ncolor; i++) {
        if (k.cfmt[i]) {
            VkImageLayout lay = k.clayout[i] ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            VkAttachmentDescription *a = &atts[natt];
            memset(a, 0, sizeof *a);
            a->format = (VkFormat)k.cfmt[i]; a->samples = (VkSampleCountFlagBits)k.samples;
            a->loadOp = k.load_dont_care ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
            a->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            a->stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; a->stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            a->initialLayout = lay; a->finalLayout = lay;
            cref[i].attachment = natt; cref[i].layout = lay;
            natt++; has_color = 1;
        } else {
            cref[i].attachment = VK_ATTACHMENT_UNUSED; cref[i].layout = VK_IMAGE_LAYOUT_UNDEFINED;
        }
    }
    if (has_depth) {
        VkImageLayout lay = k.dlayout ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkFlags asp = fmt_aspect((VkFormat)k.dfmt);
        VkAttachmentDescription *a = &atts[natt];
        memset(a, 0, sizeof *a);
        a->format = (VkFormat)k.dfmt; a->samples = (VkSampleCountFlagBits)k.samples;
        a->loadOp = (asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a->storeOp = (asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a->stencilLoadOp = (asp & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a->stencilStoreOp = (asp & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a->initialLayout = lay; a->finalLayout = lay;
        dref.attachment = natt; dref.layout = lay;
        natt++;
    }
    VkSubpassDescription sub;
    memset(&sub, 0, sizeof sub);
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = k.ncolor; sub.pColorAttachments = k.ncolor ? cref : NULL;
    sub.pDepthStencilAttachment = has_depth ? &dref : NULL;
    VkSubpassDependency dep[2];
    uint32_t ndep = 0;
    if (natt) {
        /* [issue 327] Always include FRAGMENT_SHADER / SHADER_READ in pDependencies regardless of GENERAL vs OPTIMAL
         * attachment layouts: pipelines are compiled against the OPTIMAL VkRenderPass (nvn_vk_m4.c), and Vulkan
         * render-pass compatibility (VUID-vkCmdDraw*-renderPass-02684) requires identical subpass dependencies. */
        VkPipelineStageFlags stg = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        VkAccessFlags acc = VK_ACCESS_SHADER_READ_BIT;
        if (has_color) { stg |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; acc |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; }
        if (has_depth) { stg |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT; acc |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; }
        dep[ndep++] = (VkSubpassDependency){VK_SUBPASS_EXTERNAL, 0, stg, stg, acc, acc, 0};
        dep[ndep++] = (VkSubpassDependency){0, VK_SUBPASS_EXTERNAL, stg, stg, acc, acc, 0};
    }
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = natt; ci.pAttachments = natt ? atts : NULL;
    ci.subpassCount = 1; ci.pSubpasses = &sub;
    ci.dependencyCount = ndep; ci.pDependencies = ndep ? dep : NULL;
    VkRenderPass rp = VK_NULL_HANDLE;
    VKC(vkCreateRenderPass(V.device, &ci, NULL, &rp));
    RpEntry *e = calloc(1, sizeof *e);
    e->k = k; e->rp = rp; e->next = g_rp[b]; g_rp[b] = e;
    g_rp_made++;
    LeaveCriticalSection(&g_rp_lock);
    return rp;
}
static VkFramebuffer fb_get(VkRenderPass rp, const VkImageView *views, uint32_t nviews, uint32_t w, uint32_t h) {
    FbKey k;
    memset(&k, 0, sizeof k);
    k.rp = rp; k.w = w; k.h = h; k.nviews = nviews;
    for (uint32_t i = 0; i < nviews; i++) k.views[i] = views[i];
    unsigned b = (unsigned)(rp_hash(&k, sizeof k) & 1023);
    for (FbEntry *e = g_fb[b]; e; e = e->next) if (!memcmp(&e->k, &k, sizeof k)) return e->fb;
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    ci.renderPass = rp; ci.attachmentCount = nviews; ci.pAttachments = nviews ? views : NULL;
    ci.width = w; ci.height = h; ci.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE;
    VKC(vkCreateFramebuffer(V.device, &ci, NULL, &fb));
    FbEntry *e = calloc(1, sizeof *e);
    e->k = k; e->fb = fb; e->bucket = b;
    e->next = g_fb[b]; if (g_fb[b]) g_fb[b]->prev = e; g_fb[b] = e;
    e->all_next = g_fb_all; if (g_fb_all) g_fb_all->all_prev = e; g_fb_all = e;
    g_fb_made++; g_fb_live++;
    return fb;
}
static void fb_remove(FbEntry *e) {
    if (e->prev) e->prev->next = e->next; else g_fb[e->bucket] = e->next;
    if (e->next) e->next->prev = e->prev;
    if (e->all_prev) e->all_prev->all_next = e->all_next; else g_fb_all = e->all_next;
    if (e->all_next) e->all_next->all_prev = e->all_prev;
    vkDestroyFramebuffer(V.device, e->fb, NULL);
    free(e);
    g_fb_live--;
}
static void fb_invalidate_vtex(VTex *vt) {
    if (!g_fb_live) return;
    int has_att = 0;
    for (VView *v = vt->views; v; v = v->next) if (v->attach == 1 || v->vtype == -2) { has_att = 1; break; }
    if (!has_att) return;
    for (FbEntry *e = g_fb_all, *next; e; e = next) {
        next = e->all_next;
        int hit = 0;
        for (uint32_t i = 0; i < e->k.nviews && !hit; i++)
            for (VView *v = vt->views; v; v = v->next)
                if (v->view == e->k.views[i]) { hit = 1; break; }
        if (hit) fb_remove(e);
    }
}
static void rp_shutdown(void) {
    LONG64 rem = g_fb_live;
    while (g_fb_all) fb_remove(g_fb_all);
    for (int i = 0; i < 256; i++) for (RpEntry *e = g_rp[i], *n; e; e = n) { n = e->next; vkDestroyRenderPass(V.device, e->rp, NULL); free(e); g_rp[i] = NULL; }
    if (D.use_rp || g_rp_made || g_fb_made)
        printf("nvn_vk: render pass fallback: %lld VkRenderPass, %lld VkFramebuffer created (%lld live at shutdown)\n", (long long)g_rp_made, (long long)g_fb_made, (long long)rem);
    g_rp_made = g_fb_made = g_fb_live = 0;
    if (g_rp_lock_init) { DeleteCriticalSection(&g_rp_lock); g_rp_lock_init = 0; }
}
static void vt_check(VTex *vt) { if (vt->magic != 0x56544558) vkd_fail("an image is used after it was destroyed (texture record %p)", (void *)vt); }
static void vt_destroy(VTex *vt) {
    if (g_fb_live) fb_invalidate_vtex(vt);
    for (VView *v = vt->views, *n; v; v = n) { n = v->next; vkDestroyImageView(V.device, v->view, NULL); free(v); }
    vkDestroyImage(V.device, vt->img, NULL);
    vmem_free(vt->mem);
    if (vt->prev) vt->prev->next = vt->next; else g_vtex_all = vt->next;
    if (vt->next) vt->next->prev = vt->prev;
    vt->magic = 0xDEADDEAD; R.images_live--;
    free(vt);
}
static void garbage_collect(void) {
    int n = 0;
    LONG64 t0 = g_ngarbage ? tk() : 0;
    for (int i = 0; i < g_ngarbage; i++) if (g_garbage[i].serial <= R.done) vt_destroy(g_garbage[i].vt); else g_garbage[n++] = g_garbage[i];
    if (t0 && g_ngarbage - n >= 50) {              /* session 8: what destroying many images at once costs (the end of a screen) */
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        double ms = (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart;
        static int nl;
        if (ms > 10.0 && nl++ < 40) printf("nvn_vk_tex: frame %lld: %d images destroyed in %.1f ms\n", (long long)nvn_front_frame_next(), g_ngarbage - n, ms);
    }
    g_ngarbage = n;
}
static void vt_garbage(VTex *vt) {                  /* the command buffer being recorded may still name it */
    if (g_ngarbage == g_garbage_cap) { g_garbage_cap = g_garbage_cap ? g_garbage_cap * 2 : 256; g_garbage = realloc(g_garbage, sizeof *g_garbage * (size_t)g_garbage_cap); }
    g_garbage[g_ngarbage].vt = vt; g_garbage[g_ngarbage++].serial = R.serial + 1;
}
static void vk_drop(int kind, void *host) {
    if (kind != K_TEX) return;
    Tex *t = host;
    lr_forget(t);                                  /* [Recomps#1] finding 118 */
    if (g_rs_nkeep && !g_rs_demoting) rs_keep_forget(t);      /* [witchtime] finalized: a later texture at this address starts over */
    if (g_rs_npost && !g_rs_demoting) rs_post_forget(t);      /* [witchtime] issue 118: the same for a tonemap target */
    if (g_rt16_nkeep && !g_rs_demoting) rt16_keep_forget(t);      /* [witchtime] from Moon River #152 */
    if (!g_rs_demoting && (t == g_rs_fine_kept || t == g_rs_fine_full)) g_rs_fine_kept = g_rs_fine_full = NULL;      /* [witchtime] issue 126 */
    if (g_hdr_tm == t && !g_rs_demoting) g_hdr_tm = NULL;
    VTex *vt = t->vk;
    if (!vt) return;
    t->vk = NULL;
    for (int i = 0; i < 8; i++) if (R.col[i].tex == t) { pass_end(); R.col[i].tex = NULL; }
    if (R.depth.tex == t) { pass_end(); R.depth.tex = NULL; }
    if (vt->hud_up) { vt_garbage(vt->hud_up); vt->hud_up = NULL; }
    vt_garbage(vt);
}
static void rs_demote(Tex *t) {                     /* [witchtime] made again at the game's size at its next use (g_rs_keep) */
    g_rs_keep[g_rs_nkeep++] = t; g_rs_demoted++;
    g_rs_demoting = 1; vk_drop(K_TEX, t); g_rs_demoting = 0;
}
static int lvl_(int v, int l) { v >>= l; return v > 0 ? v : 1; }
/* Track O. A temporary image of w x h (one level, one layer, the format of `like`) for an upload into, or a read-back from,
 * an image that is smaller than the game's texture. The command buffer is being recorded; the image goes when it has finished. */
static VTex *rs_temp(VTex *like, int w, int h) {
    VTex *vt = calloc(1, sizeof *vt);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements rq;
    vt->magic = 0x56544558; vt->fmt = like->gfmt ? like->gfmt : like->fmt; vt->aspect = like->aspect; vt->w = w; vt->h = h; vt->d = 1; vt->levels = 1; vt->layers = 1; vt->samples = 1;      /* (from Moon River #152: the game's 8 bits) */
    vt->bpb = like->bpb; vt->bw = like->bw; vt->bh = like->bh;
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = vt->fmt; ci.extent.width = (uint32_t)w; ci.extent.height = (uint32_t)h; ci.extent.depth = 1; ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKC(vkCreateImage(V.device, &ci, NULL, &vt->img));
    vkGetImageMemoryRequirements(V.device, vt->img, &rq);
    vt->mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VKC(vkBindImageMemory(V.device, vt->img, vt->mem.mem, vt->mem.off));
    vt->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    vt->next = g_vtex_all; if (g_vtex_all) g_vtex_all->prev = vt; g_vtex_all = vt;
    R.images_live++;
    vt_garbage(vt);
    return vt;
}
/* PR #8 (stephenjayakar): track O, scale above 1 (supersampling): the present's reduction chain. One linear blit samples 2x2
 * texels per window pixel only when the picture is at most twice the window's size: a larger picture (2.0 in a window smaller
 * than the screen) would lose the samples between and alias. So the picture is first halved, each step a linear blit of
 * exactly 2:1 (the mean of 2x2 texels), until it is at most twice the window; then the usual blit. The images stay from frame
 * to frame; one of another size goes to the garbage list (the frames in flight may still read it). */
static VTex *g_rs_chain[6], *g_rs_chain_fg[6];      /* _fg: the generated picture's ([witchtime] from Moon River #152: RGBA16F beside a 16-bit frame, which would remake each step twice a frame) */
static VTex *rs_chain_image(VTex **slot, VTex *like, int w, int h) {
    VTex *vt = *slot;
    if (vt && vt->w == w && vt->h == h && vt->fmt == like->fmt) return vt;
    if (vt) vt_garbage(vt);
    vt = calloc(1, sizeof *vt);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements rq;
    vt->magic = 0x56544558; vt->fmt = like->fmt; vt->aspect = VK_IMAGE_ASPECT_COLOR_BIT; vt->w = w; vt->h = h; vt->d = 1; vt->levels = 1; vt->layers = 1; vt->samples = 1;
    vt->bpb = like->bpb; vt->bw = like->bw; vt->bh = like->bh;
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = vt->fmt; ci.extent.width = (uint32_t)w; ci.extent.height = (uint32_t)h; ci.extent.depth = 1; ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKC(vkCreateImage(V.device, &ci, NULL, &vt->img));
    vkGetImageMemoryRequirements(V.device, vt->img, &rq);
    vt->mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VKC(vkBindImageMemory(V.device, vt->img, vt->mem.mem, vt->mem.off));
    vt->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    vt->next = g_vtex_all; if (g_vtex_all) g_vtex_all->prev = vt; g_vtex_all = vt;
    R.images_live++;
    return *slot = vt;
}
/* PR #8 (stephenjayakar): halves the rectangle s4 (x, y, w, h) of *src while it is more than twice dw x dh; *src and s4 then
 * name the last step. The command buffer is being recorded, no pass is open, *src is in TRANSFER_SRC_OPTIMAL. */
static LONG64 g_rs_reduce_steps, g_rs_reduce_skipped;
static void rs_reduce(VTex **chain, VTex **src, int s4[4], int dw, int dh) {
    if (s4[2] <= 2 * dw && s4[3] <= 2 * dh) return;
    /* PR #8 review: the steps are linear blits between images of the window texture's format: without blit and linear-filter
     * support for that format the picture goes to the window with the single present blit, as before (counted at exit) */
    if (!fmt_supported((*src)->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) { g_rs_reduce_skipped++; return; }
    for (int i = 0; i < 6 && (s4[2] > 2 * dw || s4[3] > 2 * dh); i++) {
        int nw = s4[2] > 2 * dw ? (s4[2] + 1) / 2 : s4[2], nh = s4[3] > 2 * dh ? (s4[3] + 1) / 2 : s4[3];
        VTex *d = rs_chain_image(&chain[i], *src, nw, nh);
        VkImageBlit b;
        image_barrier(d->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        memset(&b, 0, sizeof b);
        b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = 1; b.dstSubresource = b.srcSubresource;
        b.srcOffsets[0].x = s4[0]; b.srcOffsets[0].y = s4[1]; b.srcOffsets[1].x = s4[0] + s4[2]; b.srcOffsets[1].y = s4[1] + s4[3]; b.srcOffsets[1].z = 1;
        b.dstOffsets[1].x = nw; b.dstOffsets[1].y = nh; b.dstOffsets[1].z = 1;
        vkCmdBlitImage(R.cmd, (*src)->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
        image_barrier(d->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        d->layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        *src = d; s4[0] = s4[1] = 0; s4[2] = nw; s4[3] = nh;
        g_rs_reduce_steps++;
    }
}
static VkFilter rs_filter(VTex *vt) { return vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT && fmt_supported(vt->fmt, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; }
/* Texels of the game's grid (w x h at `off` of the stream ring, for the rectangle x, y of one level) into a scaled image:
 * through a temporary image of the game's size and a filtered blit. The command buffer is being recorded, no pass is open. */
static void rs_upload(VTex *vt, int level, int layer, uint64_t off, uint32_t rowlen, uint32_t rows, int x, int y, int w, int h) {
    int lw = lvl_(vt->w, level), lh = lvl_(vt->h, level);
    VkBufferImageCopy c;
    VkImageBlit b;
    if (w <= 0 || h <= 0) return;
    if (!fmt_supported(vt->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) { nvn_vk_missing("resolution scale: an upload into a scaled texture whose format cannot be blitted"); return; }
    VTex *tmp = rs_temp(vt, w, h);
    memset(&c, 0, sizeof c); memset(&b, 0, sizeof b);
    c.bufferOffset = off; c.bufferRowLength = rowlen; c.bufferImageHeight = rows;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1;
    c.imageExtent.width = (uint32_t)w; c.imageExtent.height = (uint32_t)h; c.imageExtent.depth = 1;
    vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(R.cmd, R.ring, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = 1;
    b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.dstSubresource.mipLevel = (uint32_t)level; b.dstSubresource.baseArrayLayer = (uint32_t)layer; b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = w; b.srcOffsets[1].y = h; b.srcOffsets[1].z = 1;
    b.dstOffsets[0].x = rs_edge(x, vt->sx, lw); b.dstOffsets[0].y = rs_edge(y, vt->sy, lh); b.dstOffsets[1].x = rs_edge(x + w, vt->sx, lw); b.dstOffsets[1].y = rs_edge(y + h, vt->sy, lh); b.dstOffsets[1].z = 1;
    if (b.dstOffsets[1].x <= b.dstOffsets[0].x || b.dstOffsets[1].y <= b.dstOffsets[0].y) return;
    vkCmdBlitImage(R.cmd, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, rs_filter(vt));
    g_rs_up++;
}
static VTex *g_put_vt;
static uint32_t g_fmt_hist[256];                   /* images made per NVN format (printed with the totals) */
static void vt_put(Tex *t, int level, int layer, int w, int h, int d, const void *data, size_t size, int rgba8, int64_t row_stride) {
    VTex *vt = g_put_vt;
    uint8_t *tmp = NULL;
    (void)t;
    if (level >= vt->levels) return;
    if (vt->expand && !rgba8) {                    /* 3 components -> 4, the fourth is one */
        static const uint8_t csize[12] = {1, 1, 1, 1, 2, 2, 2, 2, 2, 4, 4, 4};
        static const uint32_t one[12] = {255, 127, 1, 1, 0x3C00, 65535, 32767, 1, 1, 0x3F800000, 1, 1};
        int cs = csize[vt->expand - 1];
        size_t n = (size_t)w * h * d, stride = row_stride ? (size_t)row_stride : (size_t)w * 3 * cs;
        tmp = malloc(n * 4 * cs);
        for (size_t y = 0; y < (size_t)h * d; y++)
            for (size_t x = 0; x < (size_t)w; x++) { uint8_t *o = tmp + (y * w + x) * 4 * cs; memcpy(o, (const uint8_t *)data + y * stride + x * 3 * cs, 3 * (size_t)cs); memcpy(o + 3 * cs, &one[vt->expand - 1], (size_t)cs); }
        data = tmp; size = n * 4 * cs; row_stride = 0;
    }
    uint64_t off = ring_raw_host(data, size);      /* may submit what was recorded so far */
    free(tmp);
    pass_end(); cmd_begin();
    if (vt->rs || vt->gfmt) {                      /* track O: the texture's own memory holds the game's size ([witchtime] from Moon River #152: and its 8 bits) */
        if (!vt->is3d && (uint32_t)layer < (uint32_t)vt->layers) rs_upload(vt, level, layer, off, row_stride && vt->bpb ? (uint32_t)(row_stride / vt->bpb) : 0, 0, 0, 0, w, h);
        R.upload_bytes += (LONG64)size;
        return;
    }
    vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.bufferOffset = off;
    if (row_stride && vt->bpb) c.bufferRowLength = (uint32_t)(row_stride / vt->bpb);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.mipLevel = (uint32_t)level; c.imageSubresource.baseArrayLayer = vt->is3d ? 0 : (uint32_t)layer; c.imageSubresource.layerCount = 1;
    c.imageExtent.width = (uint32_t)w; c.imageExtent.height = (uint32_t)h; c.imageExtent.depth = (uint32_t)(vt->is3d ? d : 1);
    if (!vt->is3d && (uint32_t)layer >= (uint32_t)vt->layers) return;
    vkCmdCopyBufferToImage(R.cmd, R.ring, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    vt->put_gen++;
    R.upload_bytes += (LONG64)size;
}
/* The image of a texture: made at first use, and holding what the guest memory holds (unless the GPU wrote it). */
/* Session 8: textures made and read AHEAD of their first draw (tex_ahead, below), and what is still made at a draw. */
static LONG64 g_ta_n, g_ta_bytes, g_ta_tk, g_ta_max_tk, g_late_n, g_late_tk, g_late_fight_n, g_late_fight_tk, g_up_fr_tk, g_up_fr_bytes;
static int g_up_fr_n, g_ta_inside;
static volatile LONG g_in_fight;                   /* nvn_vk_m4.c (included further down) */
/* track O: a texture of the game's size gw x gh is a target of the screen class; kind: its Fmt's */
static int rs_wants(Tex *t, const VTex *vt, int gw, int gh, int kind) {
    const TexBuilder *b = &t->b;
    return RS_ON && (((b->target == 1 || b->target == 5) && vt->layers == 1) || (b->target == 4 && rs_extra_class(gw, gh))) && !vt->decode && !b->packaged && rs_screen_class(gw, gh) && !(rs_ui_native() && wintex_is(t)) && !rs_keep_has(t) &&
           (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT || (kind != 4 && fmt_supported(vt->fmt, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)));
}
/* [witchtime] from Moon River #152 (rt16_on): a screen-class colour target of the game (8-bit UNORM, COMPRESSIBLE, not
 * pitch-linear, 2D, one level, layer and sample; in B3 the window texture and the 800x448 and 480x270 targets) is made in 16
 * bits. vt: as made in the game's format. */
static int rt16_wants(const Tex *t, const VTex *vt) {
    const TexBuilder *b = &t->b;
    return (vt->fmt == VK_FORMAT_R8G8B8A8_UNORM || vt->fmt == VK_FORMAT_B8G8R8A8_UNORM) && (b->flags & 0x8) && !(b->flags & 0x10) && b->target == 1 && vt->layers == 1 && vt->levels == 1 &&
           vt->samples == 1 && !b->packaged && !vt->decode && !vt->expand && rs_screen_class(b->width, b->height) && !rt16_kept(t);
}
static VTex *vt_get2(Tex *t, int sync) {
    VTex *vt = t->vk;
    LONG64 tu0 = 0, ub0 = R.upload_bytes;
    int clear_last = 0;                            /* TEST ONLY: WT_VK_CLEARLAST (finding 130) */
    if (!vt) {
        tu0 = tk();
        TexBuilder *b = &t->b;
        Fmt f;
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        vt = calloc(1, sizeof *vt);
        vt->magic = 0x56544558; vt->t = t;
        vt->fmt = tex_vkfmt(b->format, &vt->expand, &vt->decode);
        if (!vt->fmt || !nvn_front_fmt(b->format, &f)) { static char msg[80]; snprintf(msg, sizeof msg, "texture format 0x%x", b->format); nvn_vk_missing(msg); vt->fmt = VK_FORMAT_R8G8B8A8_UNORM; nvn_front_fmt(0x25, &f); }
        int bc3 = vt->decode && (vt->fmt == VK_FORMAT_BC3_UNORM_BLOCK || vt->fmt == VK_FORMAT_BC3_SRGB_BLOCK);
        if (bc3) {
            int m = nvn_front_tex_bc7(t);
            if (m == 3 && fmt_supported(VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) { vt->bc7 = 1; vt->fmt = vt->fmt == VK_FORMAT_BC3_SRGB_BLOCK ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK; }      /* #54: blocks of the same size */
            else if (m == 1) { bc3 = 0; vt->fmt = vt->fmt == VK_FORMAT_BC3_SRGB_BLOCK ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; }      /* #215: pack-miss (mod) ASTC textures stay lossless RGBA8 */
        }
        vt->bpb = bc3 ? 16 : vt->decode ? 4 : vt->expand ? f.bpb / 3 * 4 : f.bpb; vt->bw = bc3 ? 4 : vt->decode ? 1 : f.bw; vt->bh = bc3 ? 4 : vt->decode ? 1 : f.bh;
        vt->aspect = fmt_aspect(vt->fmt);
        vt->w = b->width > 0 ? b->width : 1; vt->h = b->height > 0 ? b->height : 1; vt->d = b->depth > 0 ? b->depth : 1;
        vt->levels = nvn_front_tex_levels(t); vt->layers = nvn_front_tex_layers(t); vt->samples = b->samples > 1 ? b->samples : 1; vt->is3d = b->target == 2;
        if (b->target == 0 || b->target == 3) { ci.imageType = VK_IMAGE_TYPE_1D; vt->h = 1; if (b->target == 3) vt->layers = b->height > 0 && b->depth <= 1 ? b->height : vt->layers; }
        else ci.imageType = vt->is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        if (rs_wants(t, vt, vt->w, vt->h, f.kind)) {      /* track O: a screen-class target */
            int gw = vt->w, gh = vt->h, lv = 1;
            vt->post = (gw == g_rs_bw && gh == g_rs_bh) || rs_post_has(t);      /* [witchtime] issue 118: the window's size (window textures, UI captures, a movie's Y plane) and the tonemap's targets */
            rs_size(gw, gh, vt->post, &vt->w, &vt->h);
            vt->rs = 1; vt->sx = (float)vt->w / (float)gw; vt->sy = (float)vt->h / (float)gh;
            while ((vt->w >> lv) || (vt->h >> lv)) lv++;
            if (vt->levels > lv) vt->levels = lv;
            g_rs_images++;
        }
        {   /* [witchtime] TEST ONLY: WT_VK_RTLOG=1: each distinct 2D image of an attachable format (game size, format, layers, scaled) once */
            static int on = -1; static uint64_t seen[512]; static int nseen;
            if (on < 0) on = getenv("WT_VK_RTLOG") != NULL;
            if (on && (b->target == 1 || b->target == 5 || b->target == 4) && !vt->decode && (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT || fmt_supported(vt->fmt, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))) {
                uint64_t key = (uint64_t)b->width << 40 | (uint64_t)b->height << 24 | (uint64_t)b->format << 8 | (uint64_t)vt->layers ^ (uint64_t)b->flags << 56, k;
                for (k = 0; k < (uint64_t)nseen && seen[k] != key; k++) {}
                if (k == (uint64_t)nseen && nseen < 512) { seen[nseen++] = key; printf("nvn_vk_rt: TEST: image %dx%d format 0x%x target %d layers %d levels %d samples %d flags 0x%x -> %s (frame %lld)\n", b->width, b->height, b->format, b->target, vt->layers, vt->levels, vt->samples, (unsigned)b->flags, vt->rs ? "scaled" : "game size", nvn_front_frame_next()); }
            }
        }
        if (rt16_wants(t, vt) && rt16_on()) {      /* [witchtime] from Moon River #152 */
            vt->gfmt = vt->fmt; vt->fmt = VK_FORMAT_R16G16B16A16_UNORM;
            if (!vt->rs) vt->sx = vt->sy = 1.0f;   /* the uploads and read-backs go through rs_upload / rs_temp at 1:1 */
            g_rt16_images++; g_rt16_bytes += (LONG64)vt->w * vt->h * 8;
        }
        ci.format = vt->fmt; ci.extent.width = (uint32_t)vt->w; ci.extent.height = (uint32_t)vt->h; ci.extent.depth = (uint32_t)(vt->is3d ? vt->d : 1);
        ci.mipLevels = (uint32_t)vt->levels; ci.arrayLayers = (uint32_t)(vt->is3d ? 1 : vt->layers); ci.samples = (VkSampleCountFlagBits)vt->samples; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        int can_color = vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT && f.kind != 4 && !vt->decode && fmt_supported(vt->fmt, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
        vt->can_color = can_color;
        if (can_color) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (can_color && vt->samples == 1 && fmt_supported(vt->fmt, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) { ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT; vt->storage = 1; }      /* [witchtime] SULD / SUST */
        if (vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT) ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        /* [witchtime] Turnip keeps no framebuffer compression (UBWC) on a mutable image whose view formats are not listed
         * (tu_image.cc): every render target of ours lost it. They list their own format and its sRGB / UNORM twin; a view
         * asked for in any other format gets the image's own (vt_view says so). 720p Shibuya street, an Adreno 740: 4 % more
         * frames. WT_VK_FMTLIST=0: no list. */
        static int fl_on = -1; VkFormat flf[2]; VkImageFormatListCreateInfo fl = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
        if (fl_on < 0) { const char *fe = getenv("WT_VK_FMTLIST"); fl_on = fe ? atoi(fe) != 0 : strstr(V.props.deviceName, "Turnip") != NULL; }
        if (fl_on && can_color) {
            static const VkFormat tw[][2] = {{VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB}, {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB}};
            flf[0] = vt->fmt; flf[1] = VK_FORMAT_UNDEFINED;
            for (int k = 0; k < 2; k++) { if (tw[k][0] == vt->fmt) flf[1] = tw[k][1]; if (tw[k][1] == vt->fmt) flf[1] = tw[k][0]; }
            fl.viewFormatCount = flf[1] ? 2 : 1; fl.pViewFormats = flf; ci.pNext = &fl; vt->fl = 1; vt->fl_twin = flf[1];
        }
        if (ci.imageType == VK_IMAGE_TYPE_2D && vt->w == vt->h && vt->layers >= 6 && vt->samples == 1) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult r = vkCreateImage(V.device, &ci, NULL, &vt->img);
        if (r != VK_SUCCESS) vkd_fail("vkCreateImage (NVN format 0x%x -> %d, target %d, %dx%dx%d, %d levels, %d layers, %d samples): %s", b->format, (int)vt->fmt, b->target, vt->w, vt->h, vt->d, vt->levels, vt->layers, vt->samples, vk_result_name(r));
        VkMemoryRequirements rq;
        vkGetImageMemoryRequirements(V.device, vt->img, &rq);
        if (vt->rs) g_rs_bytes += (LONG64)rq.size;      /* PR #8 review: what the scaled images take (0 at scale 1.0: vt->rs is never set) */
        vt->mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        VKC(vkBindImageMemory(V.device, vt->img, vt->mem.mem, vt->mem.off));
        vt->layout = VK_IMAGE_LAYOUT_UNDEFINED;
        vt->next = g_vtex_all; if (g_vtex_all) g_vtex_all->prev = vt; g_vtex_all = vt;
        t->vk = vt;
        R.images++; R.images_live++; nvn_front_count(5, 1);
        g_fmt_hist[b->format & 255]++;
        if (can_color || vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) {      /* an image nothing was written to reads as zero (the OpenGL driver's behaviour, which the comparison saw) */
            VkImageSubresourceRange sr = {vt->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
            vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            if (vt->samples == 1) {
                if (can_color) { VkClearColorValue z; memset(&z, 0, sizeof z); vkCmdClearColorImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr); }
                else { VkClearDepthStencilValue z = {0.0f, 0}; vkCmdClearDepthStencilImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr); }
                /* [Recomps#1] finding 130: the clear and the texels copied in next (vt_put, rs_upload, a copy into the image) are
                 * two transfer writes in the same layout, which vt_layout does not separate: without this barrier the order is
                 * undefined. NVIDIA ran them in order; on an AMD RX 6950 XT the clear won: the game's RGBA8 textures (the
                 * tutorial's combo icons, the letters of the button icons, the colour of the health bars) read as zero, while
                 * block-compressed ones (never cleared: not renderable) drew. WT_VK_CLEARLAST=1 (test) clears such an image
                 * again after its first upload: the picture an unordered clear gives, on any GPU. */
                if (getenv("WT_VK_CLEARLAST") && atoi(getenv("WT_VK_CLEARLAST")) && can_color) clear_last = 1;
                else image_barrier(vt->img, vt->aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            }
        }
    }
    vt_check(vt);
    if (sync && nvn_front_tex_changed(t, R.tex_mem_gen)) {
        if (!tu0) tu0 = tk();
        g_put_vt = vt;
        cmd_begin();
        LARGE_INTEGER fru0, fru1, fruf; QueryPerformanceCounter(&fru0);
        if (!nvn_front_tex_read(t, vt->bc7 ? 3 : vt->decode && vt->bw == 4 ? 2 : vt->decode, vt_put)) { static int n; if (n++ < 20) printf("nvn_vk: texture %dx%d format 0x%x: its memory is not readable; not uploaded\n", t->b.width, t->b.height, t->b.format); }
        R.uploads++;
        if (framelog_on()) printf("FRU f%lld upload %p fmt 0x%x %dx%d levels %d decode %d mem %p draw %lld %.2f ms\n", nvn_front_frame_next(), (void *)t, t->b.format, t->b.width, t->b.height, t->b.levels, vt->decode, (void *)t->mem, (long long)R.frame_draws,
                                  (QueryPerformanceCounter(&fru1), QueryPerformanceFrequency(&fruf), (double)(fru1.QuadPart - fru0.QuadPart) * 1000.0 / (double)fruf.QuadPart));      /* TEST ONLY: WT_VK_FRAMELOG */
    }
    if (clear_last) {                              /* TEST ONLY (WT_VK_CLEARLAST, above): the creation clear lands after the upload */
        VkImageSubresourceRange sr = {vt->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        VkClearColorValue z; memset(&z, 0, sizeof z);
        pass_end(); cmd_begin(); vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        image_barrier(vt->img, vt->aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdClearColorImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr);
    }
    if (tu0 && !g_ta_inside) {                     /* made or read again at its use (a draw, a copy, a target): the frame pays */
        LONG64 d = tk() - tu0;
        g_up_fr_tk += d; g_up_fr_n++; g_up_fr_bytes += R.upload_bytes - ub0;
        g_late_n++; g_late_tk += d;
        if (g_in_fight) { g_late_fight_n++; g_late_fight_tk += d; }
    }
    return vt;
}
static VTex *vt_get(Tex *t) { return vt_get2(t, 1); }
/* [witchtime] The scale changed while the game runs (nvn_vk_pcmenu_job): render thread, between two commands of the game, perhaps
 * in a frame. Every target of the screen class gets an image of the new size with the old texels blitted over (the game does
 * not draw them all again: a paused scene is a picture it drew once); R.col and R.depth name textures, so the next pass takes
 * the new images. When the scale leaves or reaches 1.0 the fragment stages change translation (g_rs_flips): each is looked up
 * again at its next draw, held like the first run at a scale when it was never made. */
/* [witchtime] So also a new shape of the screen (a foldable: game_shim_eh.c game_aspect), which changes the stretch of the 16:9
 * targets and which targets have the window's shape: the game makes its scene targets again for it, the others (the interface's)
 * were left at the old one, the HUD drawn through them off its place. Images already of their new size are left as they are. */
static float g_rs_shape = -1.0f;                   /* the shape (rs_aspect) the images were made for */
static void prep_rs_flip(void);
/* [witchtime] from Moon River #152: t's image made again (in 16 bits or 8, as rt16_wants and rt16_on say now), the texels
 * blitted over. A command buffer is being recorded, no pass is open. */
static void vt_blit_all(VTex *from, VTex *to) {   /* level 0, layer 0 of `from` onto all of `to`, the formats converted; left in their transfer layouts */
    VkImageBlit b;
    memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = from->w; b.srcOffsets[1].y = from->h; b.srcOffsets[1].z = 1; b.dstOffsets[1].x = to->w; b.dstOffsets[1].y = to->h; b.dstOffsets[1].z = 1;
    vt_layout(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vt_layout(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdBlitImage(R.cmd, from->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
}
static VTex *rt16_remake(Tex *t, VTex *vt) {
    t->vk = NULL;
    VTex *nv = vt_get2(t, 0);
    vt_blit_all(vt, nv);
    vt_garbage(vt);
    return nv;
}
/* [witchtime] from Moon River #152: a 16-bit target the game uses as 16 bits cannot stand for (a storage image, a view in another
 * format) goes back to its 8 bits for the rest of its life, its texels kept. May end the pass. Not seen in B3. Returns its image now. */
static VTex *rt16_demote(Tex *t, const char *why) {
    VTex *vt = t->vk;
    if (!vt || !vt->gfmt || g_rt16_nkeep >= 64) return vt;
    g_rt16_keep[g_rt16_nkeep++] = t; g_rt16_demoted++;
    pass_end(); cmd_begin();
    vt = rt16_remake(t, vt);
    if (g_rt16_demoted <= 8) { printf("nvn_vk_rt16: a %dx%d target goes back to 8 bits: %s\n", t->b.width, t->b.height, why); fflush(stdout); }
    return vt;
}
/* [witchtime] from Moon River #152: 1 when a view of NVN format nfmt of a 16-bit target cannot be its image's format: any other
 * than the game's own, but for the other channel order of a sampled view (vt_view swizzles it back) */
static int rt16_view_bad(const VTex *vt, int nfmt, int sampled) {
    int ex, dec;
    if (!vt->gfmt || !nfmt || !vt->t || nfmt == vt->t->b.format) return 0;
    VkFormat f = tex_vkfmt(nfmt, &ex, &dec);
    int swap = (f == VK_FORMAT_R8G8B8A8_UNORM && vt->gfmt == VK_FORMAT_B8G8R8A8_UNORM) || (f == VK_FORMAT_B8G8R8A8_UNORM && vt->gfmt == VK_FORMAT_R8G8B8A8_UNORM);
    return f != vt->gfmt && !(swap && sampled);
}
/* TEST ONLY ([witchtime] from Moon River #152): WT_COLOR_DEPTH=alt: the screen targets flip between 16 bits (frames 0..29 of
 * every 60) and 8 bits (30..59), their texels blitted over as rs_apply does: an A/B of the same scene in one run (render thread,
 * after a present). */
static void rt16_alt(LONG64 frame) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("WT_COLOR_DEPTH"); on = e && !strcmp(e, "alt") && rt16_on(); }
    if (!on || frame % 30) return;
    int want = (frame / 30) % 2 == 0, n = 0;
    if (g_rt16 == want) return;
    g_rt16 = want;
    pass_end(); cmd_begin();
    for (VTex *vt = g_vtex_all, *next; vt; vt = next) {
        Tex *t = vt->t;
        next = vt->next;
        if (!t || t->dead || t->vk != vt || (want ? vt->gfmt || !rt16_wants(t, vt) : !vt->gfmt)) continue;
        rt16_remake(t, vt);
        n++;
    }
    cmd_wait_all();
    garbage_collect();
    printf("nvn_vk_rt16: TEST: frame %lld: %d screen targets now %d bits\n", (long long)frame, n, want ? 16 : 8);
}
static void rs_apply(void) {
    float was = rs_scale(), was_r = rs_render_scale(), shape = rs_aspect();
    int n = 0, was_on = RS_ON, only_shape;
    LONG64 t0 = tk();
    LARGE_INTEGER fq;
    g_rs = -1;
    only_shape = rs_scale() == was && rs_render_scale() == was_r;
    if (only_shape && shape == g_rs_shape) return;      /* (the upscaler mode is latched again either way) */
    g_rs_shape = shape;
    if (was_on != RS_ON) g_rs_flips++;
    for (VTex *vt = g_vtex_all, *next; vt; vt = next) {      /* a new image goes to the head of the list: not met here */
        Tex *t = vt->t;
        Fmt f;
        next = vt->next;
        if (!t || t->dead || t->vk != vt || !nvn_front_fmt(t->b.format, &f) || !(vt->rs || rs_wants(t, vt, t->b.width, t->b.height, f.kind))) continue;
        if (only_shape && vt->rs) { int w, h; rs_size(t->b.width, t->b.height, vt->post, &w, &h); if (w == vt->w && h == vt->h) continue; }
        t->vk = NULL;
        VTex *nv = vt_get2(t, 0);
        if (vt->samples == 1 && fmt_supported(vt->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) {      /* else it stays cleared until the game draws it */
            vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vt_layout(nv, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            for (int l = 0; l < vt->levels && l < nv->levels; l++) {
                VkImageBlit b;
                memset(&b, 0, sizeof b);
                b.srcSubresource.aspectMask = vt->aspect; b.srcSubresource.mipLevel = (uint32_t)l; b.srcSubresource.layerCount = (uint32_t)vt->layers; b.dstSubresource = b.srcSubresource;
                b.srcOffsets[1].x = lvl_(vt->w, l); b.srcOffsets[1].y = lvl_(vt->h, l); b.srcOffsets[1].z = 1;
                b.dstOffsets[1].x = lvl_(nv->w, l); b.dstOffsets[1].y = lvl_(nv->h, l); b.dstOffsets[1].z = 1;
                vkCmdBlitImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, nv->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, rs_filter(vt));
            }
        }
        vt_garbage(vt);
        n++;
    }
    cmd_wait_all();
    garbage_collect();
    QueryPerformanceFrequency(&fq);
    printf("nvn_vk_scale: internal resolution scale %.3f -> %.3f (the scene's %.3f -> %.3f), screen shape %.4f, while the game runs: %d images made again in %.1f ms\n", (double)was, (double)rs_scale(), (double)was_r, (double)rs_render_scale(), (double)shape, n, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
    if (was_on != RS_ON) prep_rs_flip();
}
/* Session 8, render thread, after every present. A texture used to get its image, and its texels read out of the game's
 * memory (hash, de-swizzle, copy into the stream ring), at the first draw that sampled it: the first frame of a fight paid
 * 37-50 ms for the stage's and the fighters' textures (runs s7fn2 / s7gn2, frames 1804-1823). Here every block-compressed
 * texture the game has made (nvnTextureInitialize) and not yet drawn with is given its image two frames after the render
 * thread first saw it, under a time budget per frame (4 ms outside a fight, 1 ms in one; one texture is always taken, so a
 * very large one can exceed it): the loading screen absorbs the work. Only compressed formats: they cannot be render
 * targets, so nothing the GPU is about to write is touched; if the game fills the memory later, the draw sees the change
 * (nvn_front_tex_changed) and reads it again, as before. WT_VK_TEXAHEAD=0 = as before (everything at the first draw). */
static int fight_recent(void);                     /* nvn_vk_m4.c */
static void present_progress(float frac);          /* session 11: the held loading screen presented again with the progress bar (defined above vk_present) */
static LONG64 g_ovl_presents, g_ovl_frames;        /* extra presents of a held loading screen; normal frames drawn with the thin bar */
static int holdlog_on(void);
static void tex_ahead(LONG64 frame) {
    static int on = -1;
    static Tex *done_head;
    static LONG64 fq;
    if (on < 0) { const char *e = getenv("WT_VK_TEXAHEAD"); LARGE_INTEGER f; QueryPerformanceFrequency(&f); fq = f.QuadPart; on = !(e && !atoi(e)); }
    if (!on) return;
    Tex *head = nvn_front_tex_first();
    if (head == done_head) return;
    int fr = fight_recent();
    LONG64 t0 = tk(), budget = fq * (fr ? 1 : 4) / 1000;
    int pending = 0, taken = 0;
    g_ta_inside = 1;
    for (Tex *t = head; t && t != done_head; t = t->all_next) {
        Fmt f;
        if (t->ahead_seen < 0) continue;
        if (t->vk || t->dead) { t->ahead_seen = -1; nvn_front_tex_prep_drop(t); continue; }
        if (!t->ahead_seen) { t->ahead_seen = frame + 1; pending++; continue; }
        if (frame + 1 - t->ahead_seen < 2) { pending++; continue; }
        if (t->gpu_written || (!t->mem && !t->b.packaged) || t->b.samples > 1 || t->b.width <= 0 || t->b.height <= 0 || !nvn_front_fmt(t->b.format, &f) || f.kind != 4) { t->ahead_seen = -1; continue; }
        VTex probe;
        VkFormat vf = tex_vkfmt(t->b.format, &probe.expand, &probe.decode);
        size_t prep = 0;
        if (probe.decode && (vf == VK_FORMAT_BC3_UNORM_BLOCK || vf == VK_FORMAT_BC3_SRGB_BLOCK)) {      /* #45: decoded on threads of its own; made here when that is done */
            int r = nvn_front_tex_prep(t, &prep);
            if (!r) { pending++; continue; }
        }
        if (taken && tk() - t0 > budget) { pending++; continue; }
        if (fr) {
            /* in and around a fight (a frame of the last 600 had fighters) only what is certainly cheap: at most 512 KB, no
             * decoding on the CPU, no wrap of the stream ring (a wrap waits for the GPU). Measured without this rule (runs s8b
             * frame 3549, s8d 4297, s8f 3840: the result screen's textures arriving while the fight ends, in frames without
             * a dispatch): 15-22 ms after one present and a frame of 34-35 ms. The others wait for a frame far from a fight,
             * or are made at their use as before. */
            if (probe.decode && !prep) { pending++; continue; }
            if ((!prep && t->data_size > (512u << 10)) || R.ring_pos + 2 * (uint64_t)(prep ? prep : t->data_size) + (1u << 20) > R.ring_size) { pending++; continue; }
        }
        LONG64 b0 = R.upload_bytes;
        vt_get(t);
        nvn_front_tex_prep_drop(t);
        t->ahead_seen = -1; taken++;
        g_ta_n++; g_ta_bytes += R.upload_bytes - b0;
    }
    g_ta_inside = 0;
    LONG64 d = tk() - t0;
    g_ta_tk += d; if (d > g_ta_max_tk) g_ta_max_tk = d;
    if (d * 1000 > 6 * fq && holdlog_on()) { static int nl; if (nl++ < 100) printf("nvn_vk_tex: frame %lld (%s): %d textures made ahead after the present in %.1f ms\n", (long long)frame, fr ? "in or near a fight" : "far from a fight", taken, (double)d * 1000.0 / (double)fq); }
    if (!pending) done_head = head;
}
/* tex_view_obj's rules: the effective view of `t` through `v`. */
static void eview_of(Tex *t, VTex *vt, const View *v, EView *e) {
    EView base;
    memset(&base, 0, sizeof base);
    base.target = t->b.target; base.format = t->b.format; base.nlvl = vt->levels; base.nlay = nvn_front_tex_layers(t); base.dsmode = t->b.dsmode;
    memcpy(base.swz, t->b.swz, 4);
    *e = base;
    if (!v || !(v->set & 0x80)) return;
    if (v->set & 1) { e->lvl0 = v->lvl0; e->nlvl = v->nlvl; }
    if (v->set & 2) { e->lay0 = v->lay0; e->nlay = v->nlay; }
    if ((v->set & 4) && v->format) e->format = v->format;
    if (v->set & 8) memcpy(e->swz, v->swz, 4);
    if (v->set & 16) e->dsmode = v->dsmode;
    if (v->set & 32) e->target = v->target;
    if (e->lvl0 < 0 || e->lvl0 >= base.nlvl) e->lvl0 = 0;
    if (e->nlvl <= 0 || e->lvl0 + e->nlvl > base.nlvl) e->nlvl = base.nlvl - e->lvl0;
    if (e->lay0 < 0 || e->lay0 >= base.nlay) e->lay0 = 0;
    if (e->nlay <= 0 || e->lay0 + e->nlay > base.nlay) e->nlay = base.nlay - e->lay0;
    if (t->b.target == 2 || t->b.samples > 1) { e->target = base.target; e->lay0 = 0; e->nlay = base.nlay; }
    if ((e->target == 1 || e->target == 7 || e->target == 0) && e->nlay > 1) e->nlay = 1;
    if (e->target == 8 && e->nlay != 6) e->target = e->nlay == 1 ? 1 : 4;
    if (e->target == 9 && e->nlay % 6) e->target = 4;
}
enum { DIM_1D, DIM_2D, DIM_3D, DIM_CUBE, DIM_1DA, DIM_2DA, DIM_CUBEA };
static const VkImageViewType k_vtype[7] = {VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY};
static int target_dim(int target) { static const int m[10] = {DIM_1D, DIM_2D, DIM_3D, DIM_1DA, DIM_2DA, DIM_2D, DIM_2DA, DIM_2D, DIM_CUBE, DIM_CUBEA}; return target >= 0 && target < 10 ? m[target] : DIM_2D; }
/* dim < 0: an attachment view (one level, one layer, both aspects, no swizzle). */
static VkImageView vt_view(VTex *vt, const EView *e, int dim, int attach) {
    for (VView *n = vt->views; n; n = n->next) if (n->vtype == dim && n->attach == attach && !memcmp(&n->e, e, sizeof *e)) return n->view;
    VView *n = calloc(1, sizeof *n);
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    static const VkComponentSwizzle sw[6] = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
    int ex, dec;
    n->e = *e; n->vtype = dim; n->attach = attach;
    int swap = 0;                                  /* [witchtime] from Moon River #152: a 16-bit target read in the other channel order */
    ci.image = vt->img; ci.format = vt->fmt;
    if (vt->t && e->format != vt->t->b.format && vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT && !vt->decode && !vt->expand) { VkFormat f = tex_vkfmt(e->format, &ex, &dec); if (f && !ex && !dec && fmt_aspect(f) == VK_IMAGE_ASPECT_COLOR_BIT) ci.format = vt->gfmt ? rt16_view_fmt(vt, f, &swap) : f; }
    if (attach >= 2) ci.format = (VkFormat)(attach - 2);      /* [witchtime] a storage view in the shader's typed format (resolve_image) */
    if (vt->fl && ci.format != vt->fmt && ci.format != vt->fl_twin) {      /* [witchtime] not in the image's list: the image's own format (see vt_get2) */
        static int n; if (n++ < 20) printf("nvn_vk: a view in format %d of a render target made in format %d (%dx%d, attach %d) is made in the target's own: its view formats are listed (WT_VK_FMTLIST=0 lists none)\n", (int)ci.format, (int)vt->fmt, vt->w, vt->h, attach);
        ci.format = vt->fmt;
    }
    if (attach == 1) {
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D; ci.subresourceRange.aspectMask = vt->aspect;
        ci.subresourceRange.baseMipLevel = (uint32_t)e->lvl0; ci.subresourceRange.levelCount = 1; ci.subresourceRange.baseArrayLayer = (uint32_t)(vt->is3d ? 0 : e->lay0); ci.subresourceRange.layerCount = 1;
        if (vt->is3d) nvn_vk_missing("a 3D texture as render target");
    } else {
        int lay = e->nlay;
        if (dim == DIM_1D || dim == DIM_2D || dim == DIM_3D) lay = 1; else if (dim == DIM_CUBE) lay = 6; else if (dim == DIM_CUBEA) lay -= lay % 6;
        ci.viewType = k_vtype[dim];
        ci.subresourceRange.aspectMask = vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : (vt->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) && (e->dsmode == 1 || vt->aspect == VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        ci.subresourceRange.baseMipLevel = (uint32_t)e->lvl0; ci.subresourceRange.levelCount = (uint32_t)e->nlvl; ci.subresourceRange.baseArrayLayer = (uint32_t)(vt->is3d ? 0 : e->lay0); ci.subresourceRange.layerCount = (uint32_t)(vt->is3d ? 1 : lay);
        int z[4];
        for (int i = 0; i < 4; i++) { z[i] = e->swz[i] < 6 ? e->swz[i] : 0; if (swap && (z[i] == 2 || z[i] == 4)) z[i] ^= 6; }      /* R (2) <-> B (4) */
        ci.components.r = sw[z[0]]; ci.components.g = sw[z[1]]; ci.components.b = sw[z[2]]; ci.components.a = sw[z[3]];
    }
    VkResult r = vkCreateImageView(V.device, &ci, NULL, &n->view);
    if (r != VK_SUCCESS) vkd_fail("vkCreateImageView (type %d, format %d of image format %d, levels %d+%d, layers %d+%d of %d, attach %d): %s", (int)ci.viewType, (int)ci.format, (int)vt->fmt, e->lvl0, e->nlvl, e->lay0, e->nlay, vt->layers, attach, vk_result_name(r));
    n->next = vt->views; vt->views = n; R.views++;
    return n->view;
}

/* ---------------------------------------------------------------- samplers (shared by value, never deleted before shutdown) */
static struct { SamplerParams p; VkSampler s; } g_smp[2048];
static int16_t g_smp_ht[4096];                     /* 0 = empty, i + 1 = g_smp[i] */
static int g_nsmp;
static uint32_t g_smp_gen = 1;
static void sampler_table_reset(void) { g_nsmp = 0; memset(g_smp_ht, 0, sizeof g_smp_ht); g_smp_gen++; }
static VkSampler g_smp_old[4096];                 /* [witchtime] samplers of an earlier anisotropic filtering (the PC menu flushed the table), kept to shutdown */
static int g_nsmp_old;
static VkSampler g_smp_default;
static uint64_t sampler_hash(const SamplerParams *p) {
    uint64_t w[6], h = 0xcbf29ce484222325ULL;
    memcpy(w, p, sizeof w);
    for (int k = 0; k < 6; k++) { h = (h ^ w[k]) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    return h;
}
static VkSampler sampler_get(const SamplerParams *p) {
    static const VkSamplerAddressMode wrap[8] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
                                                 VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    unsigned slot = (unsigned)sampler_hash(p) & 4095;
    for (int probe = 0; probe < 4096; probe++) {
        int16_t e = g_smp_ht[(slot + (unsigned)probe) & 4095];
        if (!e) { slot = (slot + (unsigned)probe) & 4095; break; }
        if (!memcmp(&g_smp[e - 1].p, p, sizeof *p)) return g_smp[e - 1].s;
    }
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSamplerCustomBorderColorCreateInfoEXT cb = {VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    VkSamplerReductionModeCreateInfo red = {VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO};
    int minf = p->min < 6 ? p->min : 1;          /* nearest, linear, nearest-mip-nearest, linear-mip-nearest, nearest-mip-linear, linear-mip-linear */
    ci.minFilter = (minf & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; ci.magFilter = p->mag ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = minf >= 4 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wrap[p->ws & 7]; ci.addressModeV = wrap[p->wt & 7]; ci.addressModeW = wrap[p->wr & 7];
    ci.mipLodBias = p->bias; ci.minLod = p->lodmin < 0 ? 0 : p->lodmin; ci.maxLod = p->lodmax;
    if (minf < 2) { ci.minLod = 0; ci.maxLod = 0.25f; }      /* no mip maps: level 0 only (the Vulkan specification's own mapping of GL_NEAREST / GL_LINEAR) */
    else if (gfx_options()->texture_lod_bias != 0.0f) {      /* [witchtime] texture_lod_bias (graphics.ini): finer (below 0) or coarser mip levels */
        float lim = V.props.limits.maxSamplerLodBias, b = ci.mipLodBias + gfx_options()->texture_lod_bias;
        ci.mipLodBias = b < -lim ? -lim : b > lim ? lim : b;
    }
    if (ci.maxLod < ci.minLod) ci.maxLod = ci.minLod;
    float aniso = p->aniso;
    {   /* track O: anisotropic_filtering in graphics.ini = at least that on samplers that filter linearly between mip levels (not shadow-compare samplers) */
        static LONG64 raised;
        float want = (float)gfx_options()->aniso;
        if (want > aniso && minf >= 4 && p->cmode != 1) { aniso = want; raised++; if (raised == 1 || raised % 100 == 0) printf("nvn_vk: anisotropic_filtering=%d: %lld samplers raised so far (this one from %.0f)\n", gfx_options()->aniso, (long long)raised, p->aniso); }
    }
    if (aniso > 1.0f && D.f2.features.samplerAnisotropy) { ci.anisotropyEnable = VK_TRUE; ci.maxAnisotropy = aniso > V.props.limits.maxSamplerAnisotropy ? V.props.limits.maxSamplerAnisotropy : aniso; }
    if (p->cmode == 1) { ci.compareEnable = VK_TRUE; ci.compareOp = (VkCompareOp)(p->cfunc ? (p->cfunc - 1) & 7 : 7); }
    {   /* the OpenGL path can only use four border colours (bindless handles: sampler_gl); the same rounding here */
        float b[4] = {p->border[0], p->border[1], p->border[2], p->border[3]}, mx = b[0] > b[1] ? b[0] : b[1];
        int rgb, al;
        if (b[2] > mx) mx = b[2];
        rgb = mx >= 0.5f; al = b[3] >= 0.5f;
        if (p->border_kind) { int32_t bi[4]; memcpy(bi, p->border, 16); rgb = bi[0] || bi[1] || bi[2]; al = bi[3] != 0; }
        if (!rgb) ci.borderColor = p->border_kind ? (al ? VK_BORDER_COLOR_INT_OPAQUE_BLACK : VK_BORDER_COLOR_INT_TRANSPARENT_BLACK) : (al ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK);
        else if (al) ci.borderColor = p->border_kind ? VK_BORDER_COLOR_INT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        else {
            int uses = (p->ws & 7) == 5 || (p->wt & 7) == 5 || (p->wr & 7) == 5;
            if (uses && !D.has_cbc) nvn_vk_missing("a sampler border colour (1, 1, 1, 0) on a GPU without VK_EXT_custom_border_color");
            if (D.has_cbc) {
                ci.borderColor = p->border_kind ? VK_BORDER_COLOR_INT_CUSTOM_EXT : VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
                if (p->border_kind) { cb.customBorderColor.int32[0] = cb.customBorderColor.int32[1] = cb.customBorderColor.int32[2] = 1; }
                else { cb.customBorderColor.float32[0] = cb.customBorderColor.float32[1] = cb.customBorderColor.float32[2] = 1.0f; }
                cb.pNext = ci.pNext; ci.pNext = &cb;
            }
        }
    }
    if (p->reduction == 1 || p->reduction == 2) {
        if (!D.f12.samplerFilterMinmax) nvn_vk_missing("a min / max reduction sampler on a GPU without samplerFilterMinmax");
        else { red.reductionMode = p->reduction == 1 ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX; red.pNext = ci.pNext; ci.pNext = &red; }
    }
    if (p->lod_snap != 0.0f) nvn_vk_missing("a sampler with LOD snap");
    VkSampler s;
    VKC(vkCreateSampler(V.device, &ci, NULL, &s));
    if (g_nsmp == 2048) vkd_fail("more than 2048 distinct samplers");
    g_smp[g_nsmp].p = *p; g_smp[g_nsmp].s = s;
    g_smp_ht[slot] = (int16_t)(++g_nsmp);
    return s;
}

/* [Recomps#1] TEST ONLY (shadow flicker): WT_VK_GLSLDUMP=<folder>: every translated stage as p<serial>_<vs|fs|cs>_<variant hash>.glsl
 * (the variant hash is the one in cache\vk\stage\<s>_<hash>.st and in the "THE DRIVER REFUSED" lines, finding 124) */
static void glsl_dump(int serial, int s, uint64_t h, const char *glsl) {
    const char *dir = getenv("WT_VK_GLSLDUMP");
    char path[MAX_PATH];
    if (!dir || !glsl) return;
    CreateDirectoryA(dir, NULL);
    snprintf(path, sizeof path, "%s/p%05d_%s_%016llx.glsl", dir, serial, s == 5 ? "cs" : s ? "fs" : "vs", (unsigned long long)h);
    FILE *f = fopen(path, "wb");
    if (f) { fputs(glsl, f); fclose(f); }
}
#include "nvn_vk_m4.c"                             /* session 4: stages, pipelines, workers (M4) */
/* [issue 26] WT_VK_CHECKPOINTS=1: a GPU that hangs (VK_ERROR_DEVICE_LOST after the 20 s fence wait) on NVIDIA's Windows driver,
 * where this machine has none. Before every draw and dispatch a checkpoint (VK_NV_device_diagnostic_checkpoints) whose marker is
 * the number of a record of the frame and the stages (hb: the hash of the machine code and constants, the same on any machine);
 * when the device is lost, the last markers the GPU passed per pipeline stage and the record after them are printed: the draw
 * that never finished is at or just after them. */
static PFN_vkCmdSetCheckpointNV vkCmdSetCheckpointNV_;
static PFN_vkGetQueueCheckpointDataNV vkGetQueueCheckpointDataNV_;
#define CK_N 8192
typedef struct { long long frame; uint32_t draw; uint8_t kind; uint64_t hb[3]; } CkRec;
static CkRec g_ck[CK_N];
static uint32_t g_ckn;                             /* records made; marker = 1 + the record's number */
/* Phase-jump GPU hang (RX 9070 XT, RADV): a job in the first scene frame after a debug jump outlived amdgpu's 2 s gfx timeout,
 * and RADV has neither NVIDIA's checkpoints nor a fault address for a timeout. With VK_AMD_buffer_marker every record also
 * writes its marker into system memory twice: [0] when the command processor reaches it (top of pipe), [1] once all work
 * before it has finished (bottom of pipe). The job that never ends is the record named by [1], or just after it. */
static PFN_vkCmdWriteBufferMarkerAMD vkCmdWriteBufferMarkerAMD_;
static VkBuffer g_ckm_buf; static VMem g_ckm_mem;
static void ckpt(int kind, const VStage *a, const VStage *b, const VStage *c) {
    if (!g_ck_rec || !R.cmd) return;
    uint32_t i = g_ckn++ % CK_N;
    g_ck[i].frame = nvn_front_frame_next(); g_ck[i].draw = (uint32_t)R.frame_draws; g_ck[i].kind = (uint8_t)kind;
    g_ck[i].hb[0] = a ? a->hb : 0; g_ck[i].hb[1] = b ? b->hb : 0; g_ck[i].hb[2] = c ? c->hb : 0;
    if (vkCmdSetCheckpointNV_) vkCmdSetCheckpointNV_(R.cmd, (void *)(uintptr_t)g_ckn);
    if (g_ckm_mem.map) {
        vkCmdWriteBufferMarkerAMD_(R.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_ckm_buf, 0, g_ckn);
        vkCmdWriteBufferMarkerAMD_(R.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_ckm_buf, 4, g_ckn);
    }
}
static void ckpt_print(const char *what, uint32_t m) {
    if (!m || m > g_ckn || g_ckn - m >= CK_N) { printf("  %s: marker %u (no record)\n", what, m); return; }
    const CkRec *k = &g_ck[(m - 1) % CK_N];
    printf("  %s: marker %u of %u: frame %lld, draw %u of the frame, %s, stages hb %016llx %016llx %016llx\n", what, m, g_ckn, k->frame, k->draw,
           k->kind == 3 ? "before an FSR pass (stages hb = the pass: 0 motion vectors, 1 prepare inputs, 2 luma pyramid, 3 shading change pyramid, 4 shading change, 5 reactivity, 6 luma instability, 7 accumulate, then its blit)" :
           k->kind == 2 ? "END of that draw or dispatch" : k->kind ? "before a compute dispatch" : k->hb[2] ? "before a draw (vertex, fragment, tessellation evaluation)" : "before a draw (vertex, fragment)", (unsigned long long)k->hb[0], (unsigned long long)k->hb[1], (unsigned long long)k->hb[2]);
}
static void ckpt_markers(const char *when) {
    if (!g_ckm_mem.map) return;
    uint32_t top = ((volatile uint32_t *)g_ckm_mem.map)[0], done = ((volatile uint32_t *)g_ckm_mem.map)[1];
    printf("nvn_vk_markers: %s: the GPU reached marker %u and finished all work before marker %u (VK_AMD_buffer_marker; %u records made)\n", when, top, done, g_ckn);
    if (!done) { fflush(stdout); return; }
    if (g_ckn - done < CK_N && g_ck[(done - 1) % CK_N].kind == 2) { ckpt_print("STOPPED AFTER the end of this draw or dispatch, in the commands that follow it, before", done); ckpt_print("the next marker", done + 1); }
    else ckpt_print("STOPPED IN this draw or dispatch (everything before it finished)", done);
    for (uint32_t m = done + 1, n = 0; m <= top && n < 8; m++) if (g_ckn - m < CK_N && g_ck[(m - 1) % CK_N].kind != 2) { ckpt_print("started after it", m); n++; }
    fflush(stdout);
}
static void ckpt_stuck(void) {
    static uint64_t told; static int tests;
    const Slot *stuck = NULL;
    uint64_t prev = 0;
    for (;;) {                                      /* in submission order: the GPU works through them one after the other */
        const Slot *s = NULL;
        for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial > prev && (!s || R.slot[i].serial < s->serial)) s = &R.slot[i];
        if (!s) break;
        prev = s->serial;
        VkResult r = vkGetFenceStatus(V.device, s->fence);
        if (r == VK_SUCCESS) continue;
        if (!stuck) { if (s->serial == told || (g_ck_rec > 1 && tests++ >= 2)) return; stuck = s; told = s->serial; printf("nvn_vk_stuck: a wait for the GPU lasts over %s; submissions in flight that are not finished, the oldest first (the GPU is in the first one):\n", g_ck_rec > 1 ? "0 s (WT_VK_CHECKPOINTS=2: self-test, the GPU is fine)" : "0.5 s"); }
        printf("  submission %llu: %s, %u draw / dispatch records (markers %u..%u)\n", (unsigned long long)s->serial, r == VK_NOT_READY ? "NOT finished" : vk_result_name(r), (s->ck1 - s->ck0 + 1) / 2, s->ck0 + 1, s->ck1);
    }
    if (!stuck) return;
    ckpt_markers(g_ck_rec > 1 ? "self-test" : "a wait of 0.5 s");
    uint32_t n = 0;
    for (uint32_t m = stuck->ck0 + 1; m - 1 != stuck->ck1 && n < 400; m++)
        if (g_ckn - m >= CK_N || g_ck[(m - 1) % CK_N].kind != 2) { ckpt_print("in the first unfinished submission", m); n++; }
    if (n == 400) printf("  (400 lines shown; WT_VK_SPLIT=1 makes about one submission per pass)\n");
    fflush(stdout);
}
static void ckpt_dump(void) {
    ckpt_markers("the device is lost or stuck");
    if (!g_ck_on || !vkGetQueueCheckpointDataNV_) return;
    VkCheckpointDataNV d[32];
    uint32_t n = 0;
    vkGetQueueCheckpointDataNV_(V.queue, &n, NULL);
    if (n > 32) n = 32;
    for (uint32_t i = 0; i < n; i++) { d[i].sType = VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV; d[i].pNext = NULL; }
    vkGetQueueCheckpointDataNV_(V.queue, &n, d);
    printf("nvn_vk_checkpoints: the device is lost or stuck; %u checkpoint(s) the GPU passed last (pipeline stage: marker):\n", n);
    uint32_t lo = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t m = (uint32_t)(uintptr_t)d[i].pCheckpointMarker;
        char what[64]; snprintf(what, sizeof what, "passed at pipeline stage 0x%x", (unsigned)d[i].stage);
        ckpt_print(what, m);
        if (m && (!lo || m < lo)) lo = m;
    }
    /* Markers stand before each draw / dispatch and at its end (kind 2). Everything before the oldest marker passed has finished
     * (#26: the next draw was blamed). A "before" marker: the GPU is in that draw; an "end" marker: in the commands after it
     * (copies, clears, barriers, a pass change) or at the start of the next one. */
    if (lo && lo <= g_ckn && g_ckn - lo < CK_N) {
        if (g_ck[(lo - 1) % CK_N].kind != 2) ckpt_print("STOPPED IN this draw or dispatch (the oldest marker passed is the one before it)", lo);
        else { ckpt_print("STOPPED AFTER the end of this draw or dispatch, in the commands that follow it, before", lo); ckpt_print("the next marker", lo + 1); }
    }
    fflush(stdout);
}
/* [issue 140] vk_fatal on VK_ERROR_DEVICE_LOST: the driver's own account (VK_EXT_device_fault: NVIDIA since 552.93, RADV),
 * the kind of fault and the GPU address, with no switch to set first. */
static void fault_dump(void) {
    if (!V.device) return;
    PFN_vkGetDeviceFaultInfoEXT get = D.has_fault ? (PFN_vkGetDeviceFaultInfoEXT)vkGetDeviceProcAddr(V.device, "vkGetDeviceFaultInfoEXT") : NULL;
    VkDeviceFaultCountsEXT n = {VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    if (!get || get(V.device, &n, NULL) != VK_SUCCESS) { printf("nvn_vk_fault: no fault report (%s)\n", D.has_fault ? "the driver gave none" : "the driver has no VK_EXT_device_fault"); fflush(stdout); return; }
    VkDeviceFaultAddressInfoEXT a[16]; VkDeviceFaultVendorInfoEXT v[16];
    VkDeviceFaultInfoEXT fi = {VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
    if (n.addressInfoCount > 16) n.addressInfoCount = 16;
    if (n.vendorInfoCount > 16) n.vendorInfoCount = 16;
    n.vendorBinarySize = 0; fi.pAddressInfos = a; fi.pVendorInfos = v;
    VkResult r = get(V.device, &n, &fi);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) { printf("nvn_vk_fault: no fault report (%s)\n", vk_result_name(r)); fflush(stdout); return; }
    static const char *k[7] = {"none", "READ of an invalid address", "WRITE to an invalid address", "EXECUTE of an invalid address", "instruction pointer unknown", "instruction pointer invalid", "instruction pointer of the fault"};
    printf("nvn_vk_fault: the driver's report of the lost device: \"%s\", %u address(es), %u vendor record(s)\n", fi.description, n.addressInfoCount, n.vendorInfoCount);
    for (uint32_t i = 0; i < n.addressInfoCount; i++)
        printf("  %s: GPU address 0x%llx (within 0x%llx)\n", (unsigned)a[i].addressType < 7 ? k[a[i].addressType] : "?", (unsigned long long)a[i].reportedAddress, (unsigned long long)a[i].addressPrecision);
    for (uint32_t i = 0; i < n.vendorInfoCount; i++)
        printf("  vendor: \"%s\", code 0x%llx, data 0x%llx\n", v[i].description, (unsigned long long)v[i].vendorFaultCode, (unsigned long long)v[i].vendorFaultData);
    fflush(stdout);
}
#if 0   /* SUPERSEDED by nvn_vk_m4.c (session 3's stages and pipelines made at the draw); kept only until someone deletes the block */
/* ---------------------------------------------------------------- stages: machine code -> Vulkan GLSL -> SPIR-V -> module */
typedef struct { uint8_t unit, dim, shadow; uint16_t binding; } VSmp;
typedef struct VStage {
    uint64_t h; int stage, code_len, ok; uint32_t key[4], fo, in_attr, out_attr, id, cbufs, ssbos, ssbo_w, images, dep, tex_units; int uses_alpha, nsmp;
    VkPipeline cp; VkPipelineLayout cl; VkDescriptorSetLayout cdl[2];      /* compute stage: its pipeline */
    uint32_t local[3];
    VSmp smp[64];
    VkShaderModule mod; struct VStage *next;
} VStage;
/* M4 (design section 5): what a stage needs to become a module again without the translator and glslang, in
 * ..\cache\vk\stage\<stage>_<hash of machine code, constants, variant, translator version>.st */
#define MX_VK_VERSION 6u                           /* part of the stage hash: change it when mx_translate's Vulkan text changes */
typedef struct { uint32_t magic; int32_t stage, code_len; uint32_t key[4], fo; uint64_t spv; uint32_t cbufs, ssbos, ssbo_w, images, dep, tex_units, in_attr, out_attr; int32_t uses_alpha, nsmp; VSmp smp[64]; } StageRec;
static CRITICAL_SECTION g_sh_lock;                 /* the stage and pipeline tables while the start-up workers run */
static VkPipelineCache g_pcache;
static LONG64 g_pw_stages, g_pw_pipes, g_pw_failed, g_pipe_miss;
static VStage *g_vstage[4096];
static uint32_t g_vstage_ids;
static int (*g_glsl_to_spirv)(int, const char *, uint32_t **, size_t *, char *, size_t);
static void (*g_spirv_free)(uint32_t *);
static uint64_t fnv(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ULL; return h; }
static uint64_t g_spv_unused;
static VkShaderModule module_from_spv(uint64_t h) {              /* any thread; NULL when the file is not there */
    char path[128];
    VkShaderModule mod = NULL;
    snprintf(path, sizeof path, "../cache/vk/spv/%016llx.spv", (unsigned long long)h);
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint32_t *words = n > 20 && n % 4 == 0 ? malloc((size_t)n) : NULL;
    if (words && fread(words, 1, (size_t)n, fp) == (size_t)n && words[0] == 0x07230203) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = (size_t)n; ci.pCode = words;
        if (vkCreateShaderModule(V.device, &ci, NULL, &mod) != VK_SUCCESS) mod = NULL;
    }
    free(words); fclose(fp);
    return mod;
}
static void stage_rec_path(char *path, size_t n, int s, uint64_t h) { snprintf(path, n, "../cache/vk/stage/%d_%016llx.st", s, (unsigned long long)h); }
/* A stage from its record on disk (the caller holds g_sh_lock when workers run). NULL when there is none. */
static VStage *vstage_from_rec(int s, uint64_t h) {
    char path[128];
    StageRec r;
    stage_rec_path(path, sizeof path, s, h);
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    size_t got = fread(&r, 1, sizeof r, fp);
    fclose(fp);
    if (got != sizeof r || r.magic != 0x52545356 + MX_VK_VERSION || r.stage != s || r.nsmp < 0 || r.nsmp > 64) return NULL;
    VkShaderModule mod = module_from_spv(r.spv);
    if (!mod) return NULL;
    VStage *v = calloc(1, sizeof *v);
    v->h = h; v->stage = s; v->code_len = r.code_len; memcpy(v->key, r.key, 16); v->fo = r.fo; v->id = ++g_vstage_ids;
    v->cbufs = r.cbufs; v->ssbos = r.ssbos; v->ssbo_w = r.ssbo_w; v->images = r.images; v->dep = r.dep; v->tex_units = r.tex_units; v->in_attr = r.in_attr; v->out_attr = r.out_attr;
    v->uses_alpha = r.uses_alpha; v->nsmp = r.nsmp; memcpy(v->smp, r.smp, sizeof v->smp);
    v->mod = mod; v->ok = 1;
    v->next = g_vstage[h & 4095]; g_vstage[h & 4095] = v;
    InterlockedIncrement64(&R.modules);
    return v;
}
static VkShaderModule module_from_glsl(int stage, const char *glsl, const char *what, uint64_t *spv_hash) {
    char path[128], log[2000];
    uint32_t *words = NULL;
    size_t count = 0;
    int from_dll = 0;
    VkShaderModule mod = NULL;
    LONG64 t_mod = tk();
    uint64_t h = fnv(0xcbf29ce484222325ULL ^ (uint64_t)stage ^ 0x5601, glsl, strlen(glsl));
    *spv_hash = h;
    snprintf(path, sizeof path, "../cache/vk/spv/%016llx.spv", (unsigned long long)h);
    FILE *fp = fopen(path, "rb");
    if (fp) {
        fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
        if (n > 20 && n % 4 == 0) { words = malloc((size_t)n); count = (size_t)n / 4; if (fread(words, 1, (size_t)n, fp) != (size_t)n || words[0] != 0x07230203) { free(words); words = NULL; } }
        fclose(fp);
    }
    if (!words) {
        if (!g_glsl_to_spirv) {
            HMODULE m = LoadLibraryA("wt_glslang.dll");
            g_glsl_to_spirv = m ? (void *)GetProcAddress(m, "wt_glsl_to_spirv") : NULL; g_spirv_free = m ? (void *)GetProcAddress(m, "wt_spirv_free") : NULL;
            if (!g_glsl_to_spirv || !g_spirv_free) vkd_fail("wt_glslang.dll cannot be loaded (the build puts it beside the program)");
        }
        if (!g_glsl_to_spirv(stage, glsl, &words, &count, log, sizeof log)) { printf("nvn_vk: %s: glslang rejected the translated text: %s\n", what, log); fflush(stdout); return NULL; }
        from_dll = 1;
        CreateDirectoryA("../cache", NULL); CreateDirectoryA("../cache/vk", NULL); CreateDirectoryA("../cache/vk/spv", NULL);   /* [Recomps#1] the parent first: CreateDirectory makes one level (no cache was ever written) */
        fp = fopen(path, "wb");
        if (fp) { fwrite(words, 4, count, fp); fclose(fp); }
    }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = count * 4; ci.pCode = words;
    VKC(vkCreateShaderModule(V.device, &ci, NULL, &mod));
    if (from_dll) g_spirv_free(words); else free(words);
    InterlockedIncrement64(&R.modules);
    g_tm[6] += tk() - t_mod;
    return mod;
}
static VStage *vstage_get(Prog *p, int s, const uint32_t *key, uint32_t fo) {
    Stage *st = &p->st[s];
    VStage *v = st->vk;
    if (!st->code) return NULL;
    uint32_t dep_a = v && s == 0 ? v->dep : 0;
    if (v && ((key[0] ^ v->key[0]) & dep_a) == 0 && ((key[1] ^ v->key[1]) & dep_a) == 0 && ((key[2] ^ v->key[2]) & v->tex_units) == 0 && ((key[3] ^ v->key[3]) & v->tex_units) == 0 && v->fo == fo) return v->ok ? v : NULL;
    const uint8_t *cdata = st->ctl[3] && st->ctl[4] ? st->code - (s == 5 ? 0 : 0x30) + st->ctl[4] : NULL;       /* a compute stage has no program header */
    uint64_t h = fnv(0xcbf29ce484222325ULL ^ (uint64_t)s, st->code, (size_t)st->code_len);
    if (s == 5) { h = fnv(h, st->local, sizeof st->local); h = fnv(h, &st->smem_bytes, 4); h = fnv(h, &st->lmem_bytes, 4); }
    if (cdata) h = fnv(h ^ st->ctl[3], cdata, st->ctl[3]);
    h = fnv(h, key, 16); h = fnv(h, &fo, 4);
    { uint32_t ver = MX_VK_VERSION; h = fnv(h, &ver, 4); }
    for (v = g_vstage[h & 4095]; v; v = v->next) if (v->h == h && v->stage == s && v->code_len == st->code_len && v->fo == fo && !memcmp(v->key, key, 16)) { st->vk = v; memcpy(v->local, st->local, sizeof v->local); return v->ok ? v : NULL; }
    {   LONG64 t_mod = tk();
        v = vstage_from_rec(s, h);                 /* met in an earlier run: no translator, no glslang */
        g_tm[6] += tk() - t_mod;
        if (v) { st->vk = v; memcpy(v->local, st->local, sizeof v->local); return v; }
    }
    MxIn in;
    MxOut out;
    char what[64];
    memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
    in.stage = s; in.code = st->code; in.code_len = st->code_len; in.cdata = cdata; in.cdata_size = cdata ? st->ctl[3] : 0;
    in.int_attrs = key[0]; in.sint_attrs = key[1]; in.int_tex = key[2]; in.sint_tex = key[3]; in.force_out = fo;
    in.target = 1; in.no_int64 = !D.f2.features.shaderInt64; in.binding_base = 40u * (unsigned)s; in.ssbo_base = 40u * (unsigned)s + 20; in.tex_base = 40u * (unsigned)s; in.image_base = 40u * (unsigned)s + 32; in.wmask_binding = 40u * (unsigned)s + 38;
    if (s == 5) {                                  /* compute has a layout of its own (design, section 4): the bindings of stage 0 */
        in.binding_base = 0; in.ssbo_base = 20; in.tex_base = 0; in.image_base = 32; in.wmask_binding = 38; in.track_writes = 1;
        memcpy(in.local_size, st->local, sizeof in.local_size); in.smem_bytes = st->smem_bytes; in.lmem_bytes = st->lmem_bytes;
    }
    v = calloc(1, sizeof *v);
    v->h = h; v->stage = s; v->code_len = st->code_len; memcpy(v->key, key, 16); v->fo = fo; v->id = ++g_vstage_ids;
    v->next = g_vstage[h & 4095]; g_vstage[h & 4095] = v;
    st->vk = v;
    snprintf(what, sizeof what, "program #%d %s stage", p->serial, s == 5 ? "compute" : s ? "fragment" : "vertex");
    in.lone_lane = vk_lone_lane(s);
    if (!mx_translate(&in, &out)) { printf("nvn_vk: %s: machine code not translated: %s\n", what, out.why); fflush(stdout); return NULL; }
    uint64_t spv_hash = 0;
    glsl_dump(p->serial, s, 0, out.glsl);                 /* [Recomps#1] TEST ONLY: WT_VK_GLSLDUMP */
    v->mod = module_from_glsl(s, out.glsl, what, &spv_hash);
    memcpy(v->local, st->local, sizeof v->local);
    v->cbufs = out.cbufs; v->ssbos = out.ssbos; v->ssbo_w = out.ssbo_written; v->images = out.images; v->in_attr = out.in_attr; v->out_attr = out.out_attr; v->dep = s == 0 ? out.int_dep : 0; v->tex_units = out.tex_units; v->uses_alpha = out.uses_alpha; v->nsmp = out.nsmp;
    if (s == 0) v->dep = out.int_dep; else v->tex_units = out.tex_units | out.int_dep;
    v->tex_units = out.tex_units;
    for (int i = 0; i < out.nsmp && i < 64; i++) {
        const char *ty = out.smp[i].type;
        int arr = strstr(ty, "Array") != NULL, dim = strstr(ty, "Cube") ? (arr ? DIM_CUBEA : DIM_CUBE) : strstr(ty, "3D") ? DIM_3D : strstr(ty, "1D") ? (arr ? DIM_1DA : DIM_1D) : (arr ? DIM_2DA : DIM_2D);
        if (strstr(ty, "MS") || strstr(ty, "Rect") || strstr(ty, "Buffer")) { static char msg[96]; snprintf(msg, sizeof msg, "a shader sampler of type %s", ty); nvn_vk_missing(msg); }
        v->smp[i].unit = out.smp[i].unit; v->smp[i].dim = (uint8_t)dim; v->smp[i].shadow = out.smp[i].shadow; v->smp[i].binding = out.smp[i].binding;
    }
    free(out.glsl);
    v->ok = v->mod != NULL;
    if (v->ok) {
        char path[128];
        StageRec r;
        memset(&r, 0, sizeof r);
        r.magic = 0x52545356 + MX_VK_VERSION; r.stage = s; r.code_len = v->code_len; memcpy(r.key, v->key, 16); r.fo = v->fo; r.spv = spv_hash;
        r.cbufs = v->cbufs; r.ssbos = v->ssbos; r.ssbo_w = v->ssbo_w; r.images = v->images; r.dep = v->dep; r.tex_units = v->tex_units; r.in_attr = v->in_attr; r.out_attr = v->out_attr;
        r.uses_alpha = v->uses_alpha; r.nsmp = v->nsmp; memcpy(r.smp, v->smp, sizeof r.smp);
        CreateDirectoryA("../cache", NULL); CreateDirectoryA("../cache/vk", NULL); CreateDirectoryA("../cache/vk/stage", NULL);   /* [Recomps#1] the parent first: CreateDirectory makes one level (no cache was ever written) */
        stage_rec_path(path, sizeof path, s, v->h);
        FILE *fp = fopen(path, "wb");
        if (fp) { fwrite(&r, 1, sizeof r, fp); fclose(fp); }
    }
    return v->ok ? v : NULL;
}

/* ---------------------------------------------------------------- pipelines (made at the draw that first needs them: session 2; workers are M4) */
typedef struct { uint32_t vs, fs, chanmask, sample_mask; int32_t cfmt[8], dfmt; uint8_t topo_class, ncolor, samples, poly, a2c, dclamp, logic, sshade, blend_on, pad[3]; uint8_t blend[8][8]; } PKey;
typedef struct Pipe { PKey k; VkPipeline p; VkPipelineLayout layout; VkDescriptorSetLayout dl[2]; int nb[2], push0; VStage *vs, *fs; struct Pipe *next; } Pipe;
static Pipe *g_pipes[1024];
static void pkey_targets(PKey *k);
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
    VkFlags sf = s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
    for (unsigned n = 1; n < 18; n++) if (v->cbufs >> n & 1) { VkDescriptorSetLayoutBinding b = {40u * (unsigned)s + n, CB_DT, 1, sf, NULL}; b0[(*n0)++] = b; }
    for (unsigned k = 0; k < 16; k++) if (v->ssbos >> k & 1) { VkDescriptorSetLayoutBinding b = {40u * (unsigned)s + 20 + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, sf, NULL}; b0[(*n0)++] = b; }
    for (int i = 0; i < v->nsmp; i++) { VkDescriptorSetLayoutBinding b = {v->smp[i].binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, sf, NULL}; b1[(*n1)++] = b; }
}
/* Makes the pipeline of a key (any thread: the device calls are thread-safe, the pipeline cache is synchronised by the driver). */
static Pipe *pipe_make(const PKey *k, VStage *vs, VStage *fs, double *took) {
    Pipe *p = calloc(1, sizeof *p);
    LARGE_INTEGER t0, t1, fq;
    QueryPerformanceCounter(&t0);
    p->k = *k; p->vs = vs; p->fs = fs;
    VkDescriptorSetLayoutBinding b0[80], b1[140];
    layout_bindings(vs, 0, b0, &p->nb[0], b1, &p->nb[1]);
    if (fs) layout_bindings(fs, 1, b0, &p->nb[0], b1, &p->nb[1]);
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = (uint32_t)p->nb[i]; li.pBindings = i ? b1 : b0;
        if (i == 0 && D.has_push && p->nb[0] > 0 && p->nb[0] <= 32) { li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; p->push0 = 1; }      /* 32: the smallest maxPushDescriptors a device may have; > 0 avoids empty push-descriptor layouts on Intel Gen9 */
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &p->dl[i]));
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2; pl.pSetLayouts = p->dl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc;
    VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &p->layout));

    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs->mod; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs ? fs->mod : NULL; st[1].pName = "main";
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = k->topo_class == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : k->topo_class == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
    pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = k->poly == 0 ? VK_POLYGON_MODE_POINT : k->poly == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; rs.depthClampEnable = k->dclamp; rs.lineWidth = 1.0f;
    if (D.has_pv) rs.pNext = &pv;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkSampleMask smask = k->sample_mask;
    ms.rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1); ms.alphaToCoverageEnable = k->a2c; ms.pSampleMask = &smask;
    if (k->sshade == 1 && D.f2.features.sampleRateShading) { ms.sampleShadingEnable = VK_TRUE; ms.minSampleShading = 1.0f; }
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkPipelineColorBlendAttachmentState ba[8];
    memset(ba, 0, sizeof ba);
    for (int i = 0; i < k->ncolor; i++) {
        const uint8_t *b = k->blend[i];
        ba[i].blendEnable = k->blend_on >> i & 1; ba[i].colorWriteMask = (k->chanmask >> (i * 4)) & 15;
        ba[i].srcColorBlendFactor = blend_factor(b[0]); ba[i].dstColorBlendFactor = blend_factor(b[1]); ba[i].srcAlphaBlendFactor = blend_factor(b[2]); ba[i].dstAlphaBlendFactor = blend_factor(b[3]);
        ba[i].colorBlendOp = blend_op(b[4]); ba[i].alphaBlendOp = blend_op(b[5]);
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = k->ncolor; cb.pAttachments = ba;
    if (k->logic != 3 && D.f2.features.logicOp) { cb.logicOpEnable = VK_TRUE; cb.logicOp = (VkLogicOp)(k->logic & 15); }
    VkDynamicState dyn[22] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
        VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 20 + dyn_depth_bounds(dyn + 20); dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkFormat cf[8];
    for (int i = 0; i < 8; i++) cf[i] = (VkFormat)k->cfmt[i];
    ri.colorAttachmentCount = k->ncolor; ri.pColorAttachmentFormats = cf;
    if (fmt_aspect((VkFormat)k->dfmt) & VK_IMAGE_ASPECT_DEPTH_BIT) ri.depthAttachmentFormat = (VkFormat)k->dfmt;
    if (k->dfmt && (fmt_aspect((VkFormat)k->dfmt) & VK_IMAGE_ASPECT_STENCIL_BIT)) ri.stencilAttachmentFormat = (VkFormat)k->dfmt;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &ri; gi.stageCount = fs ? 2 : 1; gi.pStages = st; gi.pInputAssemblyState = &ia; gi.pViewportState = &vp; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds; gi.pColorBlendState = &cb; gi.pDynamicState = &dy; gi.layout = p->layout;
    VkResult r = vkCreateGraphicsPipelines(V.device, g_pcache, 1, &gi, NULL, &p->p);
    if (r != VK_SUCCESS) vkd_fail("vkCreateGraphicsPipelines (vertex stage %u, fragment stage %u, %d colour targets, depth format %d): %s", k->vs, k->fs, k->ncolor, k->dfmt, vk_result_name(r));
    QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&fq);
    *took = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart;
    InterlockedIncrement64(&R.pipelines);
    return p;
}
/* ..\cache\vk\pipes.bin: every pipeline key this PC ever needed, with its stages named by their hashes (design section 5:
 * "pipes.txt"). Read at start by the workers; a key missing at a draw is made there and appended (once per key per PC). */
typedef struct { uint32_t magic, compute; uint64_t vs_h, fs_h; PKey k; } PipeRec;
#define PIPEREC_MAGIC (0x31455049u + MX_VK_VERSION)
static void piperec_append(const PKey *k, VStage *vs, VStage *fs, int compute) {
    PipeRec r;
    memset(&r, 0, sizeof r);
    r.magic = PIPEREC_MAGIC; r.compute = (uint32_t)compute; r.vs_h = vs->h; r.fs_h = fs ? fs->h : 0;
    if (k) { r.k = *k; r.k.vs = r.k.fs = 0; }
    CreateDirectoryA("../cache", NULL); CreateDirectoryA("../cache/vk", NULL);   /* [Recomps#1] the parent first: CreateDirectory makes one level (no cache was ever written) */
    FILE *fp = fopen("../cache/vk/pipes.bin", "ab");
    if (fp) { fwrite(&r, 1, sizeof r, fp); fclose(fp); }
}
static Pipe *pipe_get(const PKey *k, VStage *vs, VStage *fs) {
    uint64_t h = fnv(0xcbf29ce484222325ULL, k, sizeof *k);
    for (Pipe *p = g_pipes[h & 1023]; p; p = p->next) if (!memcmp(&p->k, k, sizeof *k)) return p;
    double ms = 0;
    LONG64 t0 = tk();
    Pipe *p = pipe_make(k, vs, fs, &ms);           /* never met on this PC: made here, the frame is late once (counted) */
    g_tm[5] += tk() - t0;
    g_pipe_miss++;
    if (D.debug) printf("nvn_vk: pipeline miss %lld: stages %u/%u, class %d, %d colour (format %d), depth %d, samples %d: %.1f ms\n", (long long)g_pipe_miss, k->vs, k->fs, k->topo_class, k->ncolor, k->cfmt[0], k->dfmt, k->samples, ms);
    p->next = g_pipes[h & 1023]; g_pipes[h & 1023] = p;
    piperec_append(k, vs, fs, 0);
    return p;
}

#endif
/* ---------------------------------------------------------------- passes */
static int target_level(const TargetRef *r) { return (r->view.set & 0x81) == 0x81 ? r->view.lvl0 : 0; }
static VkImageView target_view(const TargetRef *r, VTex *vt) {
    EView e;
    eview_of(r->tex, vt, &r->view, &e);
    memset(e.swz, 0, 4); e.nlvl = 1; e.nlay = 1; e.format = r->tex->b.format; e.target = 1; e.dsmode = 0;
    if ((r->view.set & 0x84) == 0x84 && r->view.format) e.format = r->view.format;
    return vt_view(vt, &e, -1, 1);
}
static void fl_pass(int w, int h, int fmt, int win, int ncol, int depth);      /* nvn_vk_flash.c (session 13) */
static void fg_draw(VStage *fs);                  /* [witchtime] nvn_vk_fg.c (issue 119) */
static void fsr_draw(VStage *fs); static void fsr_mv_streams(int from_cb, VStage *vs); static void fsr_present(void); static void fsr_shutdown(void); static int fsr1_present(VTex *src, const int s4[4], VkImage tgt, const VkImageBlit *dst_blit, int restore_transfer_src);      /* [witchtime] nvn_vk_fsr.c (issue 118) */
static int hud_up_active(void); static VkImageView hud_up_view(int s, Tex *t, VTex *vt, const View *view, int dim, int is_movie); static void hud_up_shutdown(void);      /* [witchtime] nvn_vk_hudup.c */
static VkImageView fsr_dither_view(int s, unsigned u, Tex *t, VTex *vt, const View *view); static VkImageView fsr_up_view(int s, Tex *t, VTex *vt, const View *view);
static int g_vk_test;                              /* session 13, TEST ONLY: WT_VK_TEST (see the dynamic state) */
static int g_dp_potential;                         /* [witchtime] issues 132, 133: draw_prepare for an indirect draw whose count or records the GPU decides */
static int g_dp_fs_stores;                         /* [witchtime] issue 147: the draw just prepared has a fragment stage that stores into images */
static uint32_t g_tex_batch_gen = 1, g_attach_gen = 1;
static int pass_begin(void) {
    VkRenderingAttachmentInfo ca[8], da;
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    VkFormat cfmt[8] = {0}, dfmt = VK_FORMAT_UNDEFINED;
    uint8_t clayout[8] = {0}, dlayout = 0;
    int w = 0, h = 0, samples = 1, has_depth = 0;
    if (R.in_pass) return 1;
    if (g_split < 0) { const char *e = getenv("WT_VK_SPLIT"); g_split = e ? atoi(e) : (strstr(V.props.deviceName, "Turnip") || D.intel_old) ? 20 : VK_SPLIT_DEFAULT; g_split_dense = !e && !g_split; }      /* Turnip / old Intel Windows (issue 327): split submissions between passes */
    if (g_split > 0 && R.recording && g_cmd_draws >= g_split) {      /* round 16: the GPU starts on what is recorded so far (a pass has just ended: nothing is cut in two) */
        int slot = R.cur;
        cmd_submit(NULL, NULL); g_splits++;
        if (g_bc_iso > 0 && bc_iso_mode() >= 2 && R.slot[slot].pending) slot_wait(&R.slot[slot]);
    } else if (g_bc_iso > 0 && R.recording && g_cmd_draws > 0) {      /* [issue 398] isolate each pass right after the depth pre-pass */
        int slot = R.cur;
        cmd_submit(NULL, NULL); g_splits++; g_bc_iso--;
        if (bc_iso_mode() >= 2 && R.slot[slot].pending) slot_wait(&R.slot[slot]);
    }
    cmd_begin();
    if (RS_ON && g_rs_nkeep) {                     /* [witchtime] issue 402: a storage-image target kept at game size paired with a scaled attachment (e.g. 800x448 colour demoted by #3649/#3652/#3812/#3921, depth 0x35 still scaled): demote the pass's scaled peers so they match at every scale */
        int kept = 0;
        for (int i = 0; i < R.ncol; i++) if (R.col[i].tex && !R.col[i].tex->dead && rs_keep_has(R.col[i].tex)) kept = 1;
        if (R.depth.tex && !R.depth.tex->dead && rs_keep_has(R.depth.tex)) kept = 1;
        if (kept) {
            Tex *ct[8], *dt = R.depth.tex;
            for (int i = 0; i < R.ncol; i++) ct[i] = R.col[i].tex;
            for (int i = 0; i < R.ncol; i++) if (ct[i] && !ct[i]->dead && !rs_keep_has(ct[i]) && g_rs_nkeep < 256 && vt_get(ct[i])->rs) {
                rs_demote(ct[i]);
                for (int j = 0; j < R.ncol; j++) if (ct[j] == ct[i]) R.col[j].tex = ct[i];
                if (dt == ct[i]) R.depth.tex = dt;
                R.dyn_dirty = 1;
            }
            if (dt && !dt->dead && !rs_keep_has(dt) && g_rs_nkeep < 256 && vt_get(dt)->rs) {
                rs_demote(dt);
                R.depth.tex = dt;
                for (int j = 0; j < R.ncol; j++) if (ct[j] == dt) R.col[j].tex = dt;
                R.dyn_dirty = 1;
            }
        }
    }
    R.pass_rs = 0;
    memset(ca, 0, sizeof ca); memset(&da, 0, sizeof da);
    for (int i = 0; i < R.ncol; i++) {
        Tex *t = R.col[i].tex;
        ca[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO; ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (!t || t->dead) continue;
        VTex *vt = vt_get(t);
        if (vt->gfmt && (R.col[i].view.set & 0x84) == 0x84 && rt16_view_bad(vt, R.col[i].view.format, 0)) vt = rt16_demote(t, "the game draws into it through a view of another format");      /* [witchtime] from Moon River #152 */
        if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { nvn_vk_missing("a depth format bound as colour target"); continue; }
        if (!vt->can_color) { static int nc_log; if (nc_log++ < 8) printf("nvn_vk: skipping non-attachable colour target fmt 0x%x (vk %d)\n", t->b.format, (int)vt->fmt); continue; }
        t->gpu_written = 1; vt->drawn = 1; vt->attach_gen = g_attach_gen;
        vt_layout(vt, vt->feedback ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        ca[i].imageView = target_view(&R.col[i], vt); ca[i].imageLayout = vt->layout;
        cfmt[i] = target_vkfmt(&R.col[i], vt); clayout[i] = vt->layout == VK_IMAGE_LAYOUT_GENERAL ? 1 : 0; samples = vt->samples;
        int lw = lvl_(vt->w, target_level(&R.col[i])), lh = lvl_(vt->h, target_level(&R.col[i]));
        if (!w) { w = lw; h = lh; if (vt->rs) { R.pass_rs = 1; R.pass_sx = vt->sx; R.pass_sy = vt->sy; } }
        else { if (lw < w) w = lw; if (lh < h) h = lh; }
    }
    if (R.depth.tex && !R.depth.tex->dead) {
        VTex *vt = vt_get(R.depth.tex);
        R.depth.tex->gpu_written = 1; vt->attach_gen = g_attach_gen;
        if (vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT) nvn_vk_missing("a colour format bound as depth target");
        else if (RS_ON && rs_ui_native() && vt->rs && !R.pass_rs && w && (lvl_(vt->w, target_level(&R.depth)) != w || lvl_(vt->h, target_level(&R.depth)) != h)) g_rs_mixed++;      /* session 9 (WT_VK_UI_NATIVE): an unscaled colour target with a scaled depth target: the pass runs WITHOUT depth (counted, reported at exit); PR #8 review: != (not <), above 1.0 the scaled depth is LARGER than the colour */
        else {
            vt_layout(vt, vt->feedback ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            da.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO; da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            da.imageView = target_view(&R.depth, vt); da.imageLayout = vt->layout;
            if (vt->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ri.pDepthAttachment = &da;
            if (vt->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ri.pStencilAttachment = &da;
            dfmt = vt->fmt; dlayout = vt->layout == VK_IMAGE_LAYOUT_GENERAL ? 1 : 0; samples = vt->samples; has_depth = 1;
            int lw = lvl_(vt->w, target_level(&R.depth)), lh = lvl_(vt->h, target_level(&R.depth));
            if (!w) { w = lw; h = lh; if (vt->rs) { R.pass_rs = 1; R.pass_sx = vt->sx; R.pass_sy = vt->sy; } }
            else { if (lw < w) w = lw; if (lh < h) h = lh; }
        }
    }
    if (w && rs_render_scale() != rs_scale()) {      /* [witchtime] issue 118: attachments of the two scales in one pass (none known): the area all of them hold, counted */
        int mw = w, mh = h, cls = -1, mixed = 0;
        for (int i = 0; i <= R.ncol; i++) {
            TargetRef *r = i < R.ncol ? &R.col[i] : &R.depth;
            if (i < R.ncol ? !ca[i].imageView : !(ri.pDepthAttachment || ri.pStencilAttachment)) continue;
            VTex *v = r->tex->vk;
            int lw = lvl_(v->w, target_level(r)), lh = lvl_(v->h, target_level(r));
            if (lw < mw) mw = lw; if (lh < mh) mh = lh;
            if (v->rs) { if (cls < 0) cls = v->post; else if (cls != v->post) mixed = 1; }      /* by class: the smaller one may come first */
        }
        if (mixed) {
            if (g_rs_twoscale++ == 0) printf("nvn_vk_scale: a pass has attachments of both scales (colour %dx%d format 0x%x, depth %dx%d): drawn in %dx%d\n", R.ncol && R.col[0].tex ? R.col[0].tex->b.width : 0,
                                             R.ncol && R.col[0].tex ? R.col[0].tex->b.height : 0, R.ncol && R.col[0].tex ? (int)R.col[0].tex->b.format : 0, R.depth.tex ? R.depth.tex->b.width : 0, R.depth.tex ? R.depth.tex->b.height : 0, mw, mh);
            w = mw; h = mh;
        }
    }
    if (!w && !R.have_targets && R.null_w > 0 && R.null_h > 0) { w = R.null_w; h = R.null_h; }      /* [witchtime] no attachments (draw_prepare) */
    if (!w) return 0;
    {   /* [Recomps#1] WT_VK_PASSLOG=1: every distinct pass layout once (game sizes, image sizes, scaled or not, formats) */
        static int on = -1, n;
        static uint64_t seen[256];
        if (on < 0) on = getenv("WT_VK_PASSLOG") && atoi(getenv("WT_VK_PASSLOG"));
        if (on && n < 256) {
            Tex *c0 = R.ncol ? R.col[0].tex : NULL, *d0 = R.depth.tex;
            VTex *vc = c0 && !c0->dead ? vt_get(c0) : NULL, *vd = d0 && !d0->dead ? vt_get(d0) : NULL;
            uint64_t key = ((uint64_t)(c0 ? c0->b.width : 0) << 48) ^ ((uint64_t)(c0 ? c0->b.height : 0) << 32) ^ ((uint64_t)(d0 ? d0->b.width : 0) << 16) ^ (uint64_t)(d0 ? d0->b.height : 0)
                         ^ ((uint64_t)(vc && vc->rs) << 63) ^ ((uint64_t)(vd && vd->rs) << 62) ^ ((uint64_t)R.ncol << 58) ^ ((uint64_t)(c0 ? c0->b.format : 0) * 0x9E3779B97F4A7C15ull);
            int i;
            for (i = 0; i < n && seen[i] != key; i++) ;
            if (i == n) {
                seen[n++] = key;
                printf("nvn_vk_pass: %d colour: %dx%d fmt 0x%x levels %d image %dx%d %s | depth: %dx%d fmt 0x%x image %dx%d %s | render area %dx%d%s\n", R.ncol,
                       c0 ? c0->b.width : 0, c0 ? c0->b.height : 0, c0 ? c0->b.format : 0, c0 ? c0->b.levels : 0, vc ? vc->w : 0, vc ? vc->h : 0, vc ? (vc->rs ? "SCALED" : "native") : "-",
                       d0 ? d0->b.width : 0, d0 ? d0->b.height : 0, d0 ? d0->b.format : 0, vd ? vd->w : 0, vd ? vd->h : 0, vd ? (vd->rs ? "SCALED" : "native") : "-", w, h,
                       ri.pDepthAttachment || ri.pStencilAttachment ? "" : " (no depth attachment)");
            }
        }
    }
    { Tex *c0 = R.ncol ? R.col[0].tex : NULL; fl_pass(w, h, c0 ? (int)c0->b.format : 0, c0 && wintex_is(c0), R.ncol, ri.pDepthAttachment != NULL); }      /* session 13: the flash detector's pass list */
    {   /* session 9, WT_VK_UILOG=<n>: every pass begun in the n-th battle frame ("nvn_vk_ui:" lines): its targets, whether the
         * colour target is a texture of the window, and the draws of the frame so far (the next line's number minus this one = its draws) */
        static int uil = -2, np;
        if (uil == -2) uil = getenv("WT_VK_UILOG") ? atoi(getenv("WT_VK_UILOG")) : -1;
        if (uil > 0 && g_battle_frames == uil) {
            Tex *c0 = R.ncol ? R.col[0].tex : NULL, *dt = R.depth.tex && !R.depth.tex->dead ? R.depth.tex : NULL;
            printf("nvn_vk_ui: pass %d: %d colour, first %dx%d format 0x%x level %d%s%s | depth %dx%d format 0x%x%s | image size of the pass %dx%d | %lld draws so far, %lld dispatches so far\n", np++, R.ncol,
                   c0 ? c0->b.width : 0, c0 ? c0->b.height : 0, c0 ? (int)c0->b.format : 0, c0 ? target_level(&R.col[0]) : 0, c0 && wintex_is(c0) ? " WINDOW TEXTURE" : "", c0 && c0->vk && ((VTex *)c0->vk)->rs ? " (scaled)" : "",
                   dt ? dt->b.width : 0, dt ? dt->b.height : 0, dt ? (int)dt->b.format : 0, dt && dt->vk && ((VTex *)dt->vk)->rs ? " (scaled)" : "", w, h, (long long)R.frame_draws, (long long)R.dispatches);
        }
    }
    {   /* WT_VK_RTLOG=1 (track O, resolution scale survey): every distinct render-target size a pass is begun with, with
         * the colour / depth formats and how many passes used it (printed at exit: "nvn_vk_rt:" lines) */
        static int on = -1;
        if (on < 0) on = getenv("WT_VK_RTLOG") && atoi(getenv("WT_VK_RTLOG"));
        if (on) {
            int cf = R.ncol && R.col[0].tex ? (int)R.col[0].tex->b.format : 0, df = R.depth.tex ? (int)R.depth.tex->b.format : 0, lv = R.ncol && R.col[0].tex ? target_level(&R.col[0]) : R.depth.tex ? target_level(&R.depth) : 0, i;
            for (i = 0; i < g_rtlog_n; i++) if (g_rtlog[i].w == w && g_rtlog[i].h == h && g_rtlog[i].ncol == R.ncol && g_rtlog[i].cf == cf && g_rtlog[i].df == df && g_rtlog[i].lv == lv) break;
            if (i == g_rtlog_n && g_rtlog_n < 256) { g_rtlog[i].w = w; g_rtlog[i].h = h; g_rtlog[i].ncol = R.ncol; g_rtlog[i].cf = cf; g_rtlog[i].df = df; g_rtlog[i].lv = lv; g_rtlog[i].first = nvn_front_frame_next(); g_rtlog_n++; }
            if (i < 256) { g_rtlog[i].n++; if (g_in_fight) g_rtlog[i].fight++; }
        }
    }
    cmd_begin();                                   /* vt_get may have submitted (ring wrap) */
    ri.renderArea.extent.width = (uint32_t)w; ri.renderArea.extent.height = (uint32_t)h; ri.layerCount = 1; ri.colorAttachmentCount = (uint32_t)R.ncol; ri.pColorAttachments = ca;
    if (g_pt_on > 0) { Tex *c0 = R.ncol ? R.col[0].tex : NULL; pt_mark(w, h, R.ncol, c0 ? (int)c0->b.format : 0, ri.pDepthAttachment != NULL, c0 && wintex_is(c0), 0); }
    {
        uint32_t fb_any = 0;
        for (int i = 0; i < R.ncol; i++) fb_any |= clayout[i];
        fb_any |= dlayout;
        bc_mark(BC_PASS_BEGIN, w, h, R.ncol, (int)cfmt[0], (uint32_t)dfmt, fb_any, 0, 0, 0);
    }
    if (D.use_rp) {
        RpKey rk;
        VkImageView views[9];
        uint32_t nviews = 0;
        memset(&rk, 0, sizeof rk);
        rk.ncolor = (uint8_t)R.ncol; rk.samples = (uint8_t)samples;
        for (int i = 0; i < R.ncol; i++) if (ca[i].imageView) { rk.cfmt[i] = (int32_t)cfmt[i]; rk.clayout[i] = clayout[i]; views[nviews++] = ca[i].imageView; }
        if (has_depth) { rk.dfmt = (int32_t)dfmt; rk.dlayout = dlayout; views[nviews++] = da.imageView; }
        VkRenderPass rp = rp_get(&rk);
        VkFramebuffer fb = fb_get(rp, views, nviews, (uint32_t)w, (uint32_t)h);
        VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = rp; rbi.framebuffer = fb; rbi.renderArea.extent.width = (uint32_t)w; rbi.renderArea.extent.height = (uint32_t)h;
        vkCmdBeginRenderPass(R.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    } else vkCmdBeginRendering(R.cmd, &ri);
    R.in_pass = 1; R.pass_w = w; R.pass_h = h; R.pass_has_depth = has_depth;
    R.pass_draws = 0; R.pass_flags = 0; R.pass_first_vs = R.pass_first_fs = R.pass_last_vs = R.pass_last_fs = -1; R.pass_last_vs_hb = R.pass_last_fs_hb = 0;
    if (g_dump_on) dump_pass_begin(w, h);
    oq_begin();                                           /* [Recomps#1] SAMPLES_PASSED counter running */
    return 1;
}

/* ---------------------------------------------------------------- draws */
static VkDescriptorSet set_alloc(VkDescriptorSetLayout layout) {
    Slot *s = &R.slot[R.cur];
    VkDescriptorSet set;
    for (;;) {
        if (s->ipool < s->npool) {
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = s->pool[s->ipool]; ai.descriptorSetCount = 1; ai.pSetLayouts = &layout;
            VkResult r = vkAllocateDescriptorSets(V.device, &ai, &set);
            if (r == VK_SUCCESS) { R.sets++; return set; }
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) vk_fatal("vkAllocateDescriptorSets", r);
            s->ipool++;
            continue;
        }
        if (s->npool == 16) vkd_fail("more than 16 descriptor pools in one command buffer");
        VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32768}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16384}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32768}};
        VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 8192; pi.poolSizeCount = D.cb_ubo ? 4 : 3; pi.pPoolSizes = ps;
        VKC(vkCreateDescriptorPool(V.device, &pi, NULL, &s->pool[s->npool++]));
    }
}
/* The stage libraries share one buffer layout. Keep a bounded arena of its sets per in-flight slot:
 * each draw rewrites every binding its shaders use, and gets a different set until the fence completes.
 * Only the allocations survive reuse, never a cached assumption about the buffers or their contents. */
static VkDescriptorSet draw_buf_set(VkDescriptorSetLayout layout) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("WT_VK_BUFSET_REUSE"); on = !e || atoi(e); }
    if (on && layout == g_udl[0]) {
        Slot *s = &R.slot[R.cur];
        if (s->buf_used < s->buf_count) return s->buf_set[s->buf_used++];
        if (!s->buf_full && s->buf_count < BUFSET_PAGES * BUFSET_PAGE) {
            VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, g_ubuf_storage * BUFSET_PAGE},
                                          {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, g_ubuf_uniform * BUFSET_PAGE}};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            VkDescriptorPool pool;
            pi.maxSets = BUFSET_PAGE; pi.poolSizeCount = g_ubuf_uniform ? 2 : 1; pi.pPoolSizes = ps;
            VkResult r = vkCreateDescriptorPool(V.device, &pi, NULL, &pool);
            if (r == VK_SUCCESS) {
                VkDescriptorSetLayout layouts[BUFSET_PAGE];
                for (unsigned i = 0; i < BUFSET_PAGE; i++) layouts[i] = layout;
                VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                ai.descriptorPool = pool; ai.descriptorSetCount = BUFSET_PAGE; ai.pSetLayouts = layouts;
                r = vkAllocateDescriptorSets(V.device, &ai, s->buf_set + s->buf_count);
                if (r == VK_SUCCESS) {
                    s->buf_pool[s->buf_count / BUFSET_PAGE] = pool; s->buf_count += BUFSET_PAGE;
                    R.sets += BUFSET_PAGE;
                    return s->buf_set[s->buf_used++];
                }
                vkDestroyDescriptorPool(V.device, pool, NULL);
            }
            if (r != VK_ERROR_OUT_OF_HOST_MEMORY && r != VK_ERROR_OUT_OF_DEVICE_MEMORY &&
                r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) vk_fatal("draw buffer descriptor pool", r);
            s->buf_full = 1;                       /* use the ordinary per-recording allocator for overflow */
        }
    }
    return set_alloc(layout);
}
/* [Recomps#1] finding 145 (cut C of finding 142): set 0's buffers (a draw's 5-10 storage buffers in the universal layout: 66
 * bindings, more than a device must allow to push) are written through an update template per list of bindings (the buffers
 * a stage pair declares, in draw_prepare's order: 39 lists in the fight) instead of one VkWriteDescriptorSet per buffer for
 * vkUpdateDescriptorSets: the descriptor step 10 % cheaper a draw at 120 fps. WT_VK_SETTMPL=0: vkUpdateDescriptorSets as
 * before. (Allocating set 0 64 at a time was measured too: the allocation 36 % cheaper, the update and the binds after it
 * as much dearer, the sets no longer warm in the cache: not kept.) */
#define UT_N 1024
/* In the storage-buffer path a graphics draw's resolved ranges are already the descriptor
 * template data. The extra flag is used by motion-vector capture and the non-template paths. */
typedef struct { VkBuffer buf; VkDeviceSize off, size; int zero; } BufRef;
_Static_assert(offsetof(BufRef, off) == offsetof(VkDescriptorBufferInfo, offset) &&
               offsetof(BufRef, size) == offsetof(VkDescriptorBufferInfo, range), "buffer template layout");
static struct { VkDescriptorSetLayout dl; uint64_t a, b; VkDescriptorUpdateTemplate t; } g_ut[UT_N];
static int g_ut_on = -1, g_ut_n;
static VkDescriptorUpdateTemplate set0_template(VkDescriptorSetLayout dl, const VStage *vs, const VStage *fs) {
    if (g_ut_on < 0) g_ut_on = !(getenv("WT_VK_SETTMPL") && !atoi(getenv("WT_VK_SETTMPL")));
    if (!g_ut_on || !nvn_vk_cutc_live()) return VK_NULL_HANDLE;
    uint64_t a = (uint64_t)(vs->cbufs & 0x3fffe) | (uint64_t)(vs->ssbos & 0xffff) << 32, b = fs ? (uint64_t)(fs->cbufs & 0x3fffe) | (uint64_t)(fs->ssbos & 0xffff) << 32 | 1ull << 63 : 0;
    unsigned h = (unsigned)(((a * 0x9E3779B97F4A7C15ull) ^ (b * 0xC2B2AE3D27D4EB4Full) ^ (uint64_t)(uintptr_t)dl) >> 40) & (UT_N - 1);
    for (int probe = 0; probe < 32; probe++, h = (h + 1) & (UT_N - 1)) {
        if (g_ut[h].t && g_ut[h].dl == dl && g_ut[h].a == a && g_ut[h].b == b) return g_ut[h].t;
        if (g_ut[h].t) continue;
        VkDescriptorUpdateTemplateEntry e[68];
        uint32_t ne = 0;
        for (int s = 0; s < (fs ? 2 : 1); s++) {
            const VStage *v = s ? fs : vs;
            for (unsigned n = 1; n < 34; n++) {
                unsigned bit = n < 18 ? v->cbufs >> n & 1 : v->ssbos >> (n - 18) & 1;
                if (!bit) continue;
                e[ne].dstBinding = 40u * (unsigned)s + (n < 18 ? n : 20 + n - 18); e[ne].dstArrayElement = 0; e[ne].descriptorCount = 1;
                size_t stride = D.cb_ubo ? sizeof(VkDescriptorBufferInfo) : sizeof(BufRef);
                e[ne].descriptorType = n < 18 ? CB_DT : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; e[ne].offset = ne * stride; e[ne].stride = stride;
                ne++;
            }
        }
        if (!ne) return VK_NULL_HANDLE;
        VkDescriptorUpdateTemplateCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
        ci.descriptorUpdateEntryCount = ne; ci.pDescriptorUpdateEntries = e; ci.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET; ci.descriptorSetLayout = dl;
        if (vkCreateDescriptorUpdateTemplate(V.device, &ci, NULL, &g_ut[h].t) != VK_SUCCESS) { g_ut[h].t = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
        g_ut[h].dl = dl; g_ut[h].a = a; g_ut[h].b = b; g_ut_n++;
        return g_ut[h].t;
    }
    return VK_NULL_HANDLE;                         /* a crowded table: vkUpdateDescriptorSets */
}
static struct { uint64_t key; VkDescriptorSet set; uint32_t gen; VkDescriptorSetLayout dl; int n, off; } g_tset[4096];      /* texture sets of the command buffer being recorded */
static struct { VTex *d2, *d1, *d3; VkImageView v[7]; } g_dummy;
static struct { VkImageView view; VkSampler smp; VkImageLayout layout; } g_dtex[160], g_tset_list[32768];      /* g_tset_list: the lists of the cached sets, for the full comparison */
static int g_ndtex;
static int g_ptm_on = -1;                          /* [Recomps#1] WT_VK_PREPTIME (draw_prepare) */
const LONG64 *nvn_front_ww_times(void);            /* nvn_gl.c */
static LONG64 g_ptr[4], g_ptr_n;                   /* its split of resolve_sampler: handle, image, view + layout, sampler; samplers resolved */
static int shlog_on(void);                         /* [Recomps#1] TEST ONLY: WT_VK_SHLOG (above exec) */
static int drawlog_on(void);                       /* [Recomps#1] TEST ONLY: WT_VK_DRAWLOG (below) */
static int framelog_on(void) {                     /* [witchtime] TEST ONLY: WT_VK_FRAMELOG=<first>,<last>: texture uploads of those frames (FRU lines) */
    static long long a = -2, b;
    if (a == -2) { const char *e = getenv("WT_VK_FRAMELOG"); a = -1; if (e) { a = atoll(e); b = strchr(e, ',') ? atoll(strchr(e, ',') + 1) : a; } }
    long long f = nvn_front_frame_next();
    return a >= 0 && f >= a && f <= b;
}
/* The colour target of a draw from a kept image is the next level of the depth pyramid (rs_pyramid.h): dropped before the draw
 * fills it. vk_drop lets go of the target, and the next pass makes it again. */
/* [witchtime] issue 118: the target of a tonemap that reads FSR's output (nvn_vk_fsr.c fsr_draw), made again at the picture's scale
 * before the draw fills it; kept there (vt_get2, rs_apply). Shortcut: a read-back of it pending in this frame is dropped with the
 * old image (vk_drop), none is known; the list holds 64 (one target per dynamic-resolution set). */
static void rs_promote(Tex *c) {
    if (c->dead || rs_post_has(c) || !c->vk || !((VTex *)c->vk)->rs) return;
    if (g_rs_npost == 64) { static int said; if (!said++) printf("nvn_vk_scale: a 65th tonemap target stays at the scene's scale\n"); return; }
    g_rs_post[g_rs_npost++] = c;
    g_rs_demoting = 1; vk_drop(K_TEX, c); g_rs_demoting = 0;
    R.col[0].tex = c; R.dyn_dirty = 1;
    printf("nvn_vk_scale: tonemap target %dx%d at the picture's scale (%d listed)\n", c->b.width, c->b.height, g_rs_npost);
}
static void rs_keep_level(Tex *c) {
    if (c->dead || !vt_get(c)->rs || g_rs_nkeep >= 256) return;
    rs_demote(c);
    R.col[0].tex = c; R.dyn_dirty = 1;
}
/* The image view and sampler of one declared sampler of stage s. May end the pass (upload, layout change). */
/* [witchtime] aspect ratios: the movies (1600x900 VP9) are drawn by one UI quad, 1280 x 720, into the window texture, which
 * samples the frame's Y plane (R8, the game's 16:9 screen size: 1600x900) and UV plane. Wider or taller than 16:9 the UI's
 * projection (game_shim_eh.c h_ui_ortho) puts it in a centred 16:9 box (pillar- or letterboxed); the rest of the window texture
 * is cleared to black, as on a TV. The game's subtitles are drawn after it by the interface (its 16:9 area). */
static int g_movie_y, g_movie_draw, g_movie_box[4], g_movie_area[4];      /* box: x, y, w, h in the pass's pixels; area: the game's window crop (its viewport) the box is centred in */
/* [witchtime] aspect ratios: the game's screen filters (the Clouds of Erasure's tint, a fight's opening) are effect quads in front
 * of the camera, sized for a 16:9 view, drawn into the half-size target bloom reads: under the wider camera they stopped at the
 * middle 16:9 with a hard edge. Their fragment stages read the screen by gl_FragCoord, so the draw's viewport is simply as
 * much wider. Known by the game's own code (FNV-1a of the vertex stages), which no translator version changes; world effects
 * use the same stages, in the full-size target. The Practice loading screen's haze (vs 9f4eba97, x -8 to 1288, a gradient) is one
 * in the UI's flat projection, which also leaves it short (h_ui_ortho). That stage is the game's general effect quad, so it is
 * taken only under a flat camera (cb3_flat): the world's strips, and those into a 128 x 128 target, are not.
 * Narrower than 16:9 the camera is taller (Vert+) and the viewport as much taller.
 * shortcut: a world effect by the other two stages drawn as a strip into a
 * half-size target would move too, none seen (the frames logged have only the filters there), and in handheld a whole scene can be
 * under that height (the PC runs docked). */
static int cb3_flat(void) {      /* the last row of the camera, c3[32..47] of that vertex stage: floats, as the matrix has -0 in it */
    const Range *u = &R.ubo[0][0];
    if (!u->addr || u->size < 0xc0) return 0;
    const float *c = (const float *)P(u->addr);
    return c[44] == 0.0f && c[45] == 0.0f && c[46] == 0.0f && c[47] == 1.0f;
}
static uint32_t stage_fnv(Stage *st) {
    if (!st->code_fnv) { uint32_t h = 2166136261u; for (int i = 0; i < st->code_len; i++) h = (h ^ st->code[i]) * 16777619u; st->code_fnv = h | 1u; }
    return st->code_fnv;
}
static int g_filter_draw;
/* [witchtime] The game's dither (objects near the camera fade through a screen-door pattern): the fragment stage samples a
 * small tiled texture at gl_FragCoord / its size and discards against it. On a scaled image gl_FragCoord is given in the
 * game's pixels (mx_fcs), so at a ratio that is not a whole number (21:9: 1600 game pixels over 2100) neighbouring pixels
 * read the pattern unevenly and it shows as a coarser grid of crosses. A draw whose fragment stage samples no screen-class
 * image (scaled, or kept at the game's size: those are read by screen position) and samples a small texture (64 x 64 or
 * less: a pattern) gets the image's own pixels instead (mx_fcs 1): the pattern is even, at the image's resolution.
 * [issue 259] A colour array the game draws into is a screen image too, scaled or not: the cloud pass of a stage whose size
 * is not in rs_extra_class (Chapter 6's boss: 800x420x3) is read at gl_FragCoord / the scene's size by the sky's draws, which
 * also sample a 32x32 cube: with the image's own pixels the clouds were cut off at 1 / scale of the picture, streaks beyond.
 * [issue 423] Any colour target above 64x64 that the game draws into counts as a screen image (e.g. the 533x448 2D radial-blur
 * target in ev6102), and only the 64x64 2D pattern at unit 14 triggers g_fs_small (not 4x4 dummy arrays, 32x32 cubes, or
 * material masks on other units, which gave screen-space effect draws like fs #5577/#5624/#1694 mx_fcs 1 at scales above 1.0). */
static int g_fs_screen, g_fs_small;
/* #257: nvn_front_handle for the handle bound at a unit, with the pools set now. The answer is kept while the pools and
 * the handle stay as they were (nvn_front_pool_gen): a bind asks, and the draws that follow, most of which bind nothing
 * new, read it here. Asking the pools for every sampler of every draw (a ride: 17,000 a frame, each entry out of the
 * cache after the frame's ring copies) was 8 % of the render thread. WT_VK_TEXMEMO=0: asked every time; =2 (test): both,
 * compared. Render thread only. */
typedef struct {
    TexPool *tp; SamplerPool *sp; uint64_t nh; LONG64 gen1;
    Tex *t; View view; SamplerParams smp; int r;
    VkSampler vk_smp; uint32_t smp_gen;
    uint32_t dims[4]; uint8_t isint, c2_ok;
    VTex *res_vt; VkImageView res_view;
    uint32_t res_batch, res_attach, res_vt_touch, res_tex_gen;
    uint8_t res_dim, res_ok, res_fs_screen, res_fs_small, res_is64;
} TexMemo;
#define TEX_HC_N 4096
static TexMemo g_tex_hc[TEX_HC_N];
static int g_texmemo_on = -1;
static inline TexMemo *tex_hc_slot(uint64_t nh) { return &g_tex_hc[(unsigned)((nh * 0x9E3779B97F4A7C15ull) >> 52)]; }
static int tex_lookup_h(uint64_t nh, Tex **t, View *view, SamplerParams *sp, TexMemo **out_m) {
    if (g_texmemo_on < 0) { const char *e = getenv("WT_VK_TEXMEMO"); g_texmemo_on = e ? atoi(e) : 1; }
    LONG64 gen1 = nvn_front_pool_gen() + 1;
    int r;
    TexMemo *m = tex_hc_slot(nh);
    if (out_m) *out_m = m;
    *t = NULL;
    if (g_texmemo_on && m->gen1 == gen1 && m->tp == R.tpool && m->sp == R.spool && m->nh == nh) {
        r = m->r; *view = m->view; *sp = m->smp;
        if ((r & 1) && !m->t->dead) *t = m->t; else r &= ~1;
        if (g_texmemo_on == 2) {
            Tex *t2 = NULL; View v2 = *view; SamplerParams s2 = *sp;
            int r2 = nvn_front_handle(R.tpool, R.spool, nh, &t2, &v2, &s2);
            static int said;
            if ((r2 != r || t2 != *t || ((r & 1) && memcmp(&v2, view, sizeof v2)) || ((r & 2) && memcmp(&s2, sp, sizeof s2))) && !said++) printf("nvn_vk_texmemo: FAILED: handle %llx: kept %d %p, the pools say %d %p\n", (unsigned long long)nh, r, (void *)*t, r2, (void *)t2);
        }
        return r;
    }
    r = nvn_front_handle(R.tpool, R.spool, nh, t, view, sp);
    m->gen1 = gen1; m->tp = R.tpool; m->sp = R.spool; m->nh = nh; m->t = *t; m->r = r;
    m->smp_gen = 0; m->c2_ok = 0; m->res_ok = 0;
    if (r & 1) m->view = *view;
    if (r & 2) m->smp = *sp;
    return r;
}
static int tex_lookup(int s, unsigned u, Tex **t, View *view, SamplerParams *sp) { return tex_lookup_h(R.nvn_tex[s][u], t, view, sp, NULL); }
static void resolve_sampler(int s, VStage *v, int i) {
    unsigned u = v->smp[i].unit;
    int dim = v->smp[i].dim;
    if (g_texmemo_on < 0) { const char *e = getenv("WT_VK_TEXMEMO"); g_texmemo_on = e ? atoi(e) : 1; }
    uint64_t nh = u < 32 ? R.nvn_tex[s][u] : 0;
    TexMemo *m = u < 32 ? tex_hc_slot(nh) : NULL;
    LONG64 gen1 = nvn_front_pool_gen() + 1;
    if (m && g_texmemo_on == 1 && m->res_ok && m->res_dim == dim &&
        m->gen1 == gen1 && m->tp == R.tpool && m->sp == R.spool && m->nh == nh &&
        m->res_batch == g_tex_batch_gen &&
        m->smp_gen == g_smp_gen && m->res_tex_gen == R.tex_mem_gen &&
        !(s == 1 && u == 14 && m->res_is64) &&
        !m->t->dead && m->t->vk == m->res_vt &&
        m->res_vt->attach_gen != g_attach_gen &&
        m->res_vt->touch_gen == m->res_vt_touch && m->res_vt->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
        !(s == 5 && m->res_vt->rs) &&
        !(s == 1 && hud_up_active() && R.ncol == 1 && R.col[0].tex && wintex_is(R.col[0].tex)) &&
        !drawlog_on() && !shlog_on()) {
        g_dtex[g_ndtex].view = m->res_view; g_dtex[g_ndtex].smp = m->vk_smp; g_dtex[g_ndtex].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (s == 1) { g_fs_screen |= m->res_fs_screen; if (u == 14) g_fs_small |= m->res_fs_small; }
        g_ndtex++; g_ptr_n++;
        return;
    }
    Tex *t = NULL;
    View view;
    SamplerParams sp;
    LONG64 rt0 = g_ptm_on > 0 ? tk() : 0;
    int r = u < 32 ? tex_lookup_h(nh, &t, &view, &sp, &m) : 0;
    if (g_ptm_on > 0) { LONG64 x = tk(); g_ptr[0] += x - rt0; rt0 = x; }
    int is_movie = (r & 1) && t->b.format == 0x1 && t->b.target == 1 && t->b.height == g_rs_bh && t->b.width * 9 == t->b.height * 16;
    if (is_movie && s == 1) g_movie_y = 1;      /* [witchtime] a movie's Y plane */
    g_dtex[g_ndtex].view = g_dummy.v[dim]; g_dtex[g_ndtex].smp = g_smp_default; g_dtex[g_ndtex].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (r & 1) {
        Tex *c = s == 1 && R.ncol == 1 ? R.col[0].tex : NULL;
        int rs_special = is_movie;
        if (c && rs_pyramid_next(t->b.format, t->b.width, t->b.height, v->in_attr, c->b.format, c->b.width, c->b.height) && RS_ON && rs_keep_has(t)) { rs_keep_level(c); rs_special = 1; }
        VTex *vt = vt_get(t);
        if (vt->gfmt && (view.set & 0x84) == 0x84 && rt16_view_bad(vt, view.format, 1)) vt = rt16_demote(t, "the game reads it through a view of another format");      /* [witchtime] from Moon River #152 (may end the pass) */
        if (s == 1 && t == g_rs_fine_kept && rs_fine_on() && R.ncol && R.col[0].tex && rs_extra_class(R.col[0].tex->b.width, R.col[0].tex->b.height)) {      /* [witchtime] issue 126: the mist reads the scaled depth */
            Tex *f = g_rs_fine_full;
            VTex *fv = f && !f->dead ? vt_get(f) : NULL;
            if (fv && fv->rs && fv->samples == 1 && D.f12.samplerFilterMinmax && fmt_supported(fv->fmt, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT)) {
                t = f; vt = fv; view.set = 0; g_rs_fine_draws++; rs_special = 1;
                sp.reduction = 1; sp.min = sp.mag = 1;      /* the minimum of the 2x2 texels at the sample, level 0 */
            }
        }
        VkImageView dither = fsr_dither_view(s, u, t, vt, &view);      /* [witchtime] issue 118: this frame's phase of the dither while FSR runs (may end the pass) */
        if (!dither) dither = fsr_up_view(s, t, vt, &view);           /* [witchtime] issue 118: FSR's output for a tonemap at the picture's scale (may end the pass) */
        VkImageView hudup = dither ? NULL : hud_up_view(s, t, vt, &view, dim, is_movie);      /* [witchtime] GPU-upscaled HUD/UI texture (may end the pass) */
        if (hudup) rs_special = 1;
        if (g_ptm_on > 0) { LONG64 x = tk(); g_ptr[1] += x - rt0; rt0 = x; }
        int fs_scr = (vt->rs || rs_keep_has(t) || (vt->drawn && (t->b.width > 64 || t->b.height > 64))) ? 1 : 0;
        int fs_sml = (!fs_scr && t->b.target == 1 && t->b.width == 64 && t->b.height == 64) ? 1 : 0;
        if (s == 1) { g_fs_screen |= fs_scr; if (u == 14) g_fs_small |= fs_sml; }      /* [witchtime] the dither */
        EView e;
        int attached = R.depth.tex == t;
        for (int k = 0; k < R.ncol; k++) attached |= R.col[k].tex == t;
        eview_of(t, vt, &view, &e);
        int have = target_dim(e.target);
        int ok = have == dim || (dim == DIM_2D && (have == DIM_2DA || have == DIM_CUBE || have == DIM_CUBEA)) || (dim == DIM_2DA && (have == DIM_2D || have == DIM_CUBE || have == DIM_CUBEA)) ||
                 (dim == DIM_CUBE && have == DIM_CUBEA) || (dim == DIM_CUBEA && have == DIM_CUBE) || (dim == DIM_1D && have == DIM_1DA) || (dim == DIM_1DA && have == DIM_1D) ||
                 ((dim == DIM_CUBE || dim == DIM_CUBEA) && (have == DIM_2DA) && e.nlay >= 6 && vt->w == vt->h);
        if (ok && vt->samples == 1) {
            if (attached && have_targets_live()) { if (!vt->feedback) { vt->feedback = 1; R.feedback++; pass_end(); } vt_layout(vt, VK_IMAGE_LAYOUT_GENERAL); }
            else vt_layout(vt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            g_dtex[g_ndtex].view = vt_view(vt, &e, dim, 0); g_dtex[g_ndtex].layout = vt->layout;
            if (dither && dim == DIM_2D) { g_dtex[g_ndtex].view = dither; g_dtex[g_ndtex].layout = VK_IMAGE_LAYOUT_GENERAL; }
            if (hudup) { g_dtex[g_ndtex].view = hudup; g_dtex[g_ndtex].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; }
        } else { static int n; R.dummy_kind++;
            if (n < 3) printf("nvn_vk: (detail of the next line) frame %lld, program #%d, texture format 0x%x, %d x %d x %d, %d levels, draws so far with a dummy for a view-kind mismatch: %lld\n", (long long)nvn_front_frame_next(), R.prog[s] ? R.prog[s]->serial : -1, t->b.format, t->b.width, t->b.height, t->b.depth, nvn_front_tex_levels(t), (long long)R.dummy_kind);
            if (n++ < 20) printf("nvn_vk: texture unit %u of the %s stage: the shader declares view kind %d, the texture is kind %d (target %d, %d samples): a dummy is bound\n", u, s ? "fragment" : "vertex", dim, have, e.target, vt->samples); }
        if (g_ptm_on > 0) { LONG64 x = tk(); g_ptr[2] += x - rt0; rt0 = x; }
        if (s == 5 && vt->rs) {   /* [witchtime] TEST ONLY: WT_VK_RTLOG=1: a compute stage samples a scaled image (once per program and size) */
            static int on = -1; static uint64_t seen[1024]; static int nseen;
            if (on < 0) on = getenv("WT_VK_RTLOG") != NULL;
            uint64_t key = (uint64_t)(R.prog[s] ? R.prog[s]->serial : 0) << 32 ^ (uint64_t)t->b.width << 16 ^ (uint64_t)t->b.height, q;
            for (q = 0; on && q < (uint64_t)nseen && seen[q] != key; q++) {}
            if (on && q == (uint64_t)nseen && nseen < 1024) { seen[nseen++] = key; printf("nvn_vk_rt: TEST: stage 5 program #%d samples a SCALED %dx%d format 0x%x (unit %u)\n", R.prog[s] ? R.prog[s]->serial : -1, t->b.width, t->b.height, t->b.format, u); }
        }
        if ((r & 2) && sp.cmode != 1 && (sp.mag || sp.min & 1 || sp.min >= 4)) {          /* filters linearly (sampler_get: min 6+ is linear) */
            /* [witchtime] a format the GPU cannot filter (Adreno: D16) is sampled NEAREST: linear filtering of it is undefined
             * (validation: VUID-vkCmdDraw-magFilter-04553), and the Adreno driver loses the device */
            static signed char lin[256];
            int ok = vt->fmt < 256 ? lin[vt->fmt] : 0;
            if (!ok) { ok = fmt_supported(vt->fmt, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? 1 : -1; if (vt->fmt < 256) lin[vt->fmt] = (signed char)ok; }
            if (ok < 0) { sp.mag = 0; sp.min = sp.min >= 2 && sp.min < 6 ? 2 : 0; }
        }
        if (r & 2) {
            if (m && !rs_special && m->smp_gen == g_smp_gen) g_dtex[g_ndtex].smp = m->vk_smp;
            else {
                VkSampler vsmp = sampler_get(&sp);
                g_dtex[g_ndtex].smp = vsmp;
                if (m && !rs_special) { m->vk_smp = vsmp; m->smp_gen = g_smp_gen; }
            }
        } else if (m && !rs_special) { m->vk_smp = g_smp_default; m->smp_gen = g_smp_gen; }
        if (m && g_texmemo_on && ok && vt->samples == 1 && !attached && !dither && !rs_special &&
            vt->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
            !(t == g_rs_fine_kept || rs_keep_has(t) || (vt->drawn && g_rs_mode >= 1))) {
            if (g_texmemo_on == 2 && m->res_ok && m->res_dim == dim &&
                m->res_batch == g_tex_batch_gen &&
                m->smp_gen == g_smp_gen && m->res_tex_gen == R.tex_mem_gen &&
                !(s == 1 && u == 14 && m->res_is64) && !(s == 5 && vt->rs) &&
                m->t == t && m->res_vt == vt && vt->attach_gen != g_attach_gen && m->res_vt_touch == vt->touch_gen) {
                static int said;
                if ((m->res_view != g_dtex[g_ndtex].view || m->vk_smp != g_dtex[g_ndtex].smp || m->res_fs_screen != fs_scr || m->res_fs_small != fs_sml) && !said++)
                    printf("nvn_vk_texmemo: FAILED: resolved sampler mismatch stage %d unit %u\n", s, u);
            }
            m->res_vt = vt; m->res_view = g_dtex[g_ndtex].view;
            m->res_batch = g_tex_batch_gen; m->res_attach = g_attach_gen;
            m->res_vt_touch = vt->touch_gen; m->res_tex_gen = R.tex_mem_gen;
            m->res_dim = (uint8_t)dim; m->res_fs_screen = (uint8_t)fs_scr; m->res_fs_small = (uint8_t)fs_sml;
            m->res_is64 = (uint8_t)(t->b.width == 64 && t->b.height == 64);
            m->res_ok = 1;
        }
        if (drawlog_on()) printf("DLT s%d u%u tex=%p fmt=0x%x %dx%dx%d lv=%d tgt=%d view(fmt=0x%x lvl0=%d nlvl=%d swz=%d%d%d%d) dim=%d have=%d ok=%d rs=%d smp=%d min=%u mag=%u wrap=%u,%u,%u lod=%g..%g bias=%g aniso=%g cmode=%u border=%g,%g,%g,%g\n",
                               s, u, (void *)t, t->b.format, t->b.width, t->b.height, t->b.depth, nvn_front_tex_levels(t), t->b.target, e.format, e.lvl0, e.nlvl, e.swz[0], e.swz[1], e.swz[2], e.swz[3], dim, have, ok, vt->rs,
                               (r & 2) != 0, sp.min, sp.mag, sp.ws, sp.wt, sp.wr, sp.lodmin, sp.lodmax, sp.bias, sp.aniso, sp.cmode, sp.border[0], sp.border[1], sp.border[2], sp.border[3]);      /* TEST ONLY: WT_VK_DRAWLOG */
        if (t->b.width == 1024 && t->b.height == 2048 && shlog_on()) {      /* [Recomps#1] TEST ONLY: WT_VK_SHLOG */
            static long long fr; static int nf;
            if (fr != nvn_front_frame_next()) { fr = nvn_front_frame_next(); nf = 0; }
            if (nf++ < 6) printf("SHS %lld stage=%d prog=#%d unit=%u tex=%p fmt=0x%x view_fmt=0x%x dim=%d shadow=%d smp=%d cmode=%d cfunc=%d layout=%d attached=%d gpu_written=%d\n", fr, s, R.prog[s] ? R.prog[s]->serial : -1, u, (void *)t, t->b.format,
                                 e.format, dim, v->smp[i].shadow, (r & 2) != 0, (r & 2) ? (int)sp.cmode : -1, (r & 2) ? (int)sp.cfunc : -1, (int)vt->layout, attached, t->gpu_written);
        }
        if (g_ptm_on > 0) { LONG64 x = tk(); g_ptr[3] += x - rt0; rt0 = x; }
    }
    g_ndtex++; g_ptr_n++;
}
static int have_targets_live(void);
/* [Recomps#1] TEST ONLY (finding 130): WT_VK_DRAWLOG=<first>,<last>: in those frames (nvn_front_frame_next) every draw prints
 * a "DLD" line (programs, blend, depth-stencil, alpha test, uniform ranges, target) after "DLT" lines of its textures. */
static int drawlog_on(void) {
    static long long a = -2, b;
    if (a == -2) { const char *e = getenv("WT_VK_DRAWLOG"); a = -1; if (e) { a = atoll(e); b = strchr(e, ',') ? atoll(strchr(e, ',') + 1) : a; } }
    if (a < 0) return 0;
    long long f = nvn_front_frame_next();
    return f >= a && f <= b;
}
/* Track O: a rectangle of the game's pixels (scissor, clear) on the scaled images of the pass: every image pixel the
 * rectangle touches (floor of the first edge, ceiling of the last). */
/* [Recomps#1] finding 83: in double and clamped before the conversion to int. Bayonetta 2 clears its depth with the scissor
 * 0,0,2147483647,2147483647; (float)2147483647 * 1.5 converted to int overflowed (INT_MIN on x64), the rectangle came out
 * empty, the depth was never cleared to 1.0 and every depth-tested draw of the 3D scene failed at a scale above 1.0. */
static int rs_dint(double v) { return v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? (int)-2147483647 - 1 : (int)v; }
static void rs_rect(int *x, int *y, int *w, int *h) {
    double x0 = floor((double)*x * R.pass_sx), y0 = floor((double)*y * R.pass_sy);
    double x1 = ceil(((double)*x + *w) * R.pass_sx - 0.001), y1 = ceil(((double)*y + *h) * R.pass_sy - 0.001);
    *x = rs_dint(x0); *y = rs_dint(y0); *w = x1 > x0 ? rs_dint(x1 - x0) : 0; *h = y1 > y0 ? rs_dint(y1 - y0) : 0;
}
static void set_dynamic_state(void) {
    DynSh n;
    uint64_t d = R.ds;
    memset(&n, 0, sizeof n);
    float x = R.have_viewport ? R.viewport[0] : 0, y = R.have_viewport ? R.viewport[1] : 0, w = R.have_viewport ? R.viewport[2] : (float)R.pass_w, h = R.have_viewport ? R.viewport[3] : (float)R.pass_h;
    if (R.pass_rs && R.have_viewport) { x *= R.pass_sx; w *= R.pass_sx; y *= R.pass_sy; h *= R.pass_sy; }      /* track O: the game's rectangle on the scaled image */
    if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || w < 0.0f || h < 0.0f) { x = 0.0f; y = 0.0f; w = (float)R.pass_w; h = (float)R.pass_h; }
    {   float mw = (float)V.props.limits.maxViewportDimensions[0], mh = (float)V.props.limits.maxViewportDimensions[1];
        float blo = V.props.limits.viewportBoundsRange[0], bhi = V.props.limits.viewportBoundsRange[1];
        if (mw > 0.0f && w > mw) w = mw;
        if (mh > 0.0f && h > mh) h = mh;
        if (blo < bhi) {
            if (x < blo) x = blo; if (x + w > bhi) x = bhi - w;
            if (y < blo) y = blo; if (y + h > bhi) y = bhi - h;
        }
    }
    n.vp.x = x; n.vp.y = y + h; n.vp.width = w; n.vp.height = -h; n.vp.minDepth = R.drange[0]; n.vp.maxDepth = R.drange[1];      /* NVN upper-left origin: clip y = +1 is row y (design, section 3) */
    if (!isfinite(n.vp.minDepth) || n.vp.minDepth < 0) n.vp.minDepth = 0; if (n.vp.minDepth > 1) n.vp.minDepth = 1;
    if (!isfinite(n.vp.maxDepth) || n.vp.maxDepth > 1) n.vp.maxDepth = 1; if (n.vp.maxDepth < 0) n.vp.maxDepth = 0;
    int sx = R.have_scissor ? R.scissor[0] : 0, sy = R.have_scissor ? R.scissor[1] : 0, sw = R.have_scissor ? R.scissor[2] : R.pass_w, sh = R.have_scissor ? R.scissor[3] : R.pass_h;
    if (R.pass_rs && R.have_scissor) rs_rect(&sx, &sy, &sw, &sh);
    if (sx < 0) { sw += sx; sx = 0; } if (sy < 0) { sh += sy; sy = 0; }
    if (sx > R.pass_w) sx = R.pass_w; if (sy > R.pass_h) sy = R.pass_h;
    if (sw > R.pass_w - sx) sw = R.pass_w - sx; if (sh > R.pass_h - sy) sh = R.pass_h - sy;
    n.sc.offset.x = sx; n.sc.offset.y = sy; n.sc.extent.width = (uint32_t)(sw > 0 ? sw : 0); n.sc.extent.height = (uint32_t)(sh > 0 ? sh : 0);
    if (g_filter_draw) {      /* [witchtime] the screen filter (stage_fnv): as much wider, or narrower than 16:9 as much taller (the taller camera) */
        float k = rs_xstretch();
        if (k > 1.0f) { n.vp.x -= n.vp.width * (k - 1.0f) * 0.5f; n.vp.width *= k; }
        else { k = 1.0f / k; n.vp.y -= n.vp.height * (k - 1.0f) * 0.5f; n.vp.height *= k; }
    }
    if (g_movie_draw && R.pass_w > 0 && R.pass_h > 0) {      /* [witchtime] the movie in a centred 16:9 box (resolve_sampler) */
        /* of the game's window crop, its viewport: the window texture is larger (handheld: a 720-high crop of a 900-high texture;
         * a live shape: made for the widest) */
        int ax = (int)(n.vp.x + 0.5f), aw = (int)((n.vp.width < 0 ? -n.vp.width : n.vp.width) + 0.5f), ah = (int)((n.vp.height < 0 ? -n.vp.height : n.vp.height) + 0.5f);
        int ay = (int)((n.vp.height < 0 ? n.vp.y + n.vp.height : n.vp.y) + 0.5f);
        if (ax < 0) { aw += ax; ax = 0; } if (ay < 0) { ah += ay; ay = 0; }
        if (aw > R.pass_w - ax) aw = R.pass_w - ax; if (ah > R.pass_h - ay) ah = R.pass_h - ay;
        if (aw <= 0 || ah <= 0) { ax = ay = 0; aw = R.pass_w; ah = R.pass_h; }
        int bw = aw, bh = ah;
        if ((double)aw * 9 > (double)ah * 16) bw = (int)((double)ah * 16 / 9 + 0.5); else bh = (int)((double)aw * 9 / 16 + 0.5);
        g_movie_box[0] = ax + (aw - bw) / 2; g_movie_box[1] = ay + (ah - bh) / 2; g_movie_box[2] = bw; g_movie_box[3] = bh;
        g_movie_area[0] = ax; g_movie_area[1] = ay; g_movie_area[2] = aw; g_movie_area[3] = ah;
        n.sc.offset.x = g_movie_box[0]; n.sc.offset.y = g_movie_box[1]; n.sc.extent.width = (uint32_t)bw; n.sc.extent.height = (uint32_t)bh;
    }
    if (R.pass_rs && D.f2.features.wideLines) { float lw = R.line_width * R.pass_sx; n.lw = lw < V.props.limits.lineWidthRange[0] ? V.props.limits.lineWidthRange[0] : lw; }
    else n.lw = D.f2.features.wideLines ? R.line_width : 1.0f;
    {   /* session 13, TEST ONLY (the missing stage pieces on zelda_temple): WT_VK_TEST bits: 1 no culling, 2 depth clamp always on, 4 no depth bias */
        static int tst = -1;
        if (tst < 0) tst = getenv("WT_VK_TEST") ? atoi(getenv("WT_VK_TEST")) : 0;
        g_vk_test = tst;
    }
    if (!(g_vk_test & 4)) { n.bias[0] = R.polyoff[1]; n.bias[1] = D.f2.features.depthBiasClamp ? R.polyoff[2] : 0.0f; n.bias[2] = R.polyoff[0]; }
    memcpy(n.blendc, R.blendc, sizeof n.blendc);
    n.scm[0] = (uint32_t)R.svmask[0]; n.scm[1] = (uint32_t)R.svmask[1]; n.swm[0] = (uint32_t)R.swmask[0]; n.swm[1] = (uint32_t)R.swmask[1]; n.sref[0] = (uint32_t)R.sref[0]; n.sref[1] = (uint32_t)R.sref[1];
    n.cull = (g_vk_test & 1) ? VK_CULL_MODE_NONE : (uint32_t)(R.poly[0] & 3);
    n.ff = R.poly[1] ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    n.dte = (uint32_t)(d & 1); n.dwe = (uint32_t)((d >> 1) & 1);
    { unsigned f = (unsigned)(d >> 4) & 15; VkCompareOp op = (VkCompareOp)(f >= 1 && f <= 8 ? f - 1 : 7);
      if ((g_vk_test & 32) && op == VK_COMPARE_OP_EQUAL) op = VK_COMPARE_OP_ALWAYS;      /* session 14, TEST: WT_VK_TEST bit 32: a depth test "equal" passes always (is the missing wall an equal-depth pass after a depth pre-pass?) */
      if ((g_vk_test & 128) && op == VK_COMPARE_OP_EQUAL) op = VK_COMPARE_OP_LESS_OR_EQUAL;      /* round 17, TEST: bit 128 / 256: "equal" becomes less-or-equal / greater-or-equal */
      if ((g_vk_test & 256) && op == VK_COMPARE_OP_EQUAL) op = VK_COMPARE_OP_GREATER_OR_EQUAL;
      if ((g_vk_test & 64) && (d & 1)) { static LONG64 nop[8]; if (nop[op & 7]++ == 0) printf("nvn_vk: TEST: depth compare op %d in use (0 never, 1 less, 2 equal, 3 less-or-equal, 4 greater, 5 not equal, 6 greater-or-equal, 7 always), depth write %d\n", (int)op, (int)((d >> 1) & 1)); }
      n.dop = (uint32_t)op; }
    n.ste = (uint32_t)((d >> 2) & 1);
    if (!R.depth.tex) n.dte = n.dwe = n.ste = 0;   /* [witchtime] no depth/stencil attachment: the tests do nothing (Vulkan), and the Adreno driver loses the device on them */
    {   static const uint8_t op[9] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT,
                                      VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
#define SOP(sh) ((uint32_t)op[((d >> (sh)) & 15) < 9 ? ((d >> (sh)) & 15) : 1])
#define SFN(sh) ((uint32_t)((((d >> (sh)) & 15) >= 1 && ((d >> (sh)) & 15) <= 8) ? ((d >> (sh)) & 15) - 1 : 7))
        n.sop[0][0] = SOP(16); n.sop[0][1] = SOP(24); n.sop[0][2] = SOP(20); n.sop[0][3] = SFN(8);       /* (fail, pass, depth fail, compare); NVN order: stencil fail, depth fail, depth pass */
        n.sop[1][0] = SOP(28); n.sop[1][1] = SOP(36); n.sop[1][2] = SOP(32); n.sop[1][3] = SFN(12);
#undef SOP
#undef SFN
    }
    n.dbe = (uint32_t)((R.poly[3] >> (R.poly[2] < 3 ? R.poly[2] : 2)) & 1);          /* offset enable bits: point, line, fill; the polygon mode picks one */
    n.rd = (uint32_t)R.rast_discard;
    n.dbt = D.f2.features.depthBounds && R.dbounds_on; n.dbr[0] = R.dbounds[0]; n.dbr[1] = R.dbounds[1];      /* [witchtime] values in [0, 1], set by OP_DEPTHBOUNDS */
    int all = !g_dsh_ok || !dsh_on(), sent = 0;
    const DynSh *o = &g_dsh;
#define DIFF(f) (all || memcmp(&n.f, &o->f, sizeof n.f))
    if (DIFF(vp)) { vkCmdSetViewport(R.cmd, 0, 1, &n.vp); sent++; }
    if (DIFF(sc)) { vkCmdSetScissor(R.cmd, 0, 1, &n.sc); sent++; }
    if (DIFF(lw)) { vkCmdSetLineWidth(R.cmd, n.lw); sent++; }
    if (DIFF(bias)) { vkCmdSetDepthBias(R.cmd, n.bias[0], n.bias[1], n.bias[2]); sent++; }
    if (DIFF(blendc)) { vkCmdSetBlendConstants(R.cmd, n.blendc); sent++; }
    if (all || n.scm[0] != o->scm[0]) { vkCmdSetStencilCompareMask(R.cmd, VK_STENCIL_FACE_FRONT_BIT, n.scm[0]); sent++; }
    if (all || n.scm[1] != o->scm[1]) { vkCmdSetStencilCompareMask(R.cmd, VK_STENCIL_FACE_BACK_BIT, n.scm[1]); sent++; }
    if (all || n.swm[0] != o->swm[0]) { vkCmdSetStencilWriteMask(R.cmd, VK_STENCIL_FACE_FRONT_BIT, n.swm[0]); sent++; }
    if (all || n.swm[1] != o->swm[1]) { vkCmdSetStencilWriteMask(R.cmd, VK_STENCIL_FACE_BACK_BIT, n.swm[1]); sent++; }
    if (all || n.sref[0] != o->sref[0]) { vkCmdSetStencilReference(R.cmd, VK_STENCIL_FACE_FRONT_BIT, n.sref[0]); sent++; }
    if (all || n.sref[1] != o->sref[1]) { vkCmdSetStencilReference(R.cmd, VK_STENCIL_FACE_BACK_BIT, n.sref[1]); sent++; }
    if (DIFF(cull)) { vkCmdSetCullMode(R.cmd, n.cull); sent++; }
    if (DIFF(ff)) { vkCmdSetFrontFace(R.cmd, (VkFrontFace)n.ff); sent++; }
    if (DIFF(dte)) { vkCmdSetDepthTestEnable(R.cmd, n.dte); sent++; }
    if (DIFF(dwe)) { vkCmdSetDepthWriteEnable(R.cmd, n.dwe); sent++; }
    if (DIFF(dop)) { vkCmdSetDepthCompareOp(R.cmd, (VkCompareOp)n.dop); sent++; }
    if (DIFF(ste)) { vkCmdSetStencilTestEnable(R.cmd, n.ste); sent++; }
    if (all || memcmp(n.sop[0], o->sop[0], sizeof n.sop[0])) { vkCmdSetStencilOp(R.cmd, VK_STENCIL_FACE_FRONT_BIT, (VkStencilOp)n.sop[0][0], (VkStencilOp)n.sop[0][1], (VkStencilOp)n.sop[0][2], (VkCompareOp)n.sop[0][3]); sent++; }
    if (all || memcmp(n.sop[1], o->sop[1], sizeof n.sop[1])) { vkCmdSetStencilOp(R.cmd, VK_STENCIL_FACE_BACK_BIT, (VkStencilOp)n.sop[1][0], (VkStencilOp)n.sop[1][1], (VkStencilOp)n.sop[1][2], (VkCompareOp)n.sop[1][3]); sent++; }
    if (DIFF(dbe)) { vkCmdSetDepthBiasEnable(R.cmd, n.dbe); sent++; }
    if (DIFF(rd)) { vkCmdSetRasterizerDiscardEnable(R.cmd, n.rd); sent++; }
    if (D.f2.features.depthBounds && DIFF(dbt)) { vkCmdSetDepthBoundsTestEnable(R.cmd, n.dbt); sent++; }
    if (D.f2.features.depthBounds && DIFF(dbr)) { vkCmdSetDepthBounds(R.cmd, n.dbr[0], n.dbr[1]); sent++; }
#undef DIFF
    g_dsh = n; g_dsh_ok = 1;
    g_dsh_sent += sent; g_dsh_kept += 23 - sent;
}
static int have_targets_live(void) { return R.in_pass || R.have_targets; }
/* Session 4: the state that left the pipeline key (VK_EXT_extended_dynamic_state3). Set after a pipeline is bound, whenever
 * one of the values changed, the pass changed, or a pipeline of our own (static state) was bound in between. */
static void set_dynamic_state3(int samples) {
    DynSh3 n;
    memset(&n, 0, sizeof n);
    uint32_t cnt = V.props.limits.maxColorAttachments < 8 ? V.props.limits.maxColorAttachments : 8;
    for (int i = 0; i < 8; i++) {
        const uint8_t *b = R.blend[i];
        n.en[i] = R.blend_on >> i & 1; n.wm[i] = (R.chanmask >> (i * 4)) & 15;
        n.eq[i].srcColorBlendFactor = blend_factor(b[0]); n.eq[i].dstColorBlendFactor = blend_factor(b[1]); n.eq[i].colorBlendOp = blend_op(b[4]);
        n.eq[i].srcAlphaBlendFactor = blend_factor(b[2]); n.eq[i].dstAlphaBlendFactor = blend_factor(b[3]); n.eq[i].alphaBlendOp = blend_op(b[5]);
    }
    n.poly = R.poly[2] == 0 ? VK_POLYGON_MODE_POINT : R.poly[2] == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    {   static int fa2c = -1;                      /* TEST ONLY: WT_VK_TEST bit 1024: alpha to coverage on for every draw, as AMD's Polaris driver does (issue 50) */
        if (fa2c < 0) fa2c = getenv("WT_VK_TEST") && (atoi(getenv("WT_VK_TEST")) & 1024);
        n.a2c = R.ms[1] != 0 || fa2c; }
    n.smask = R.sample_mask; n.samples = (uint32_t)(samples ? samples : 1);
    n.dclamp = R.depth_clamp != 0 || (g_vk_test & 2);
    int all = !g_dsh3_ok || !dsh_on(), sent = 0;
    const DynSh3 *o = &g_dsh3;
    if (all || memcmp(n.en, o->en, sizeof n.en)) { vkCmdSetColorBlendEnableEXT(R.cmd, 0, cnt, n.en); sent++; }
    if (all || memcmp(n.eq, o->eq, sizeof n.eq)) { vkCmdSetColorBlendEquationEXT(R.cmd, 0, cnt, n.eq); sent++; }
    if (all || memcmp(n.wm, o->wm, sizeof n.wm)) { vkCmdSetColorWriteMaskEXT(R.cmd, 0, cnt, n.wm); sent++; }
    if (all || n.poly != o->poly) { vkCmdSetPolygonModeEXT(R.cmd, (VkPolygonMode)n.poly); sent++; }
    if (D.dyn_a2c && (all || n.a2c != o->a2c)) { vkCmdSetAlphaToCoverageEnableEXT(R.cmd, n.a2c); sent++; }
    if (all || n.smask != o->smask || n.samples != o->samples) { VkSampleMask m = n.smask; vkCmdSetSampleMaskEXT(R.cmd, (VkSampleCountFlagBits)n.samples, &m); sent++; }
    if (D.f2.features.depthClamp && (all || n.dclamp != o->dclamp)) { vkCmdSetDepthClampEnableEXT(R.cmd, n.dclamp); sent++; }
    g_dsh3 = n; g_dsh3_ok = 1;
    g_dsh_sent += sent; g_dsh_kept += 7 - sent;
    R.dyn3_samples = samples;
}

/* ---------------------------------------------------------------- compute (M3; design section 3, "DispatchCompute" and "Storage buffers written by compute")
 * A storage buffer a compute stage may write gets a Vulkan buffer of its own (CB: host-visible memory, filled from guest
 * memory at its first dispatch of the batch). Later commands of the SAME batch whose range lies inside it bind that buffer
 * (the fighter's vertex buffers: no round trip). At the end of the batch the command buffer is submitted and the CBs become
 * "pending"; when that submission has finished the ranges a dispatch REALLY wrote (mx_wm, one word per dispatch in the
 * stream ring) are copied back to guest memory (cb_land): at the latest before the next batch reads guest memory, earlier
 * when the render thread is idle or a sync is waited for. The OpenGL path copies back before the next draw; what guest
 * memory holds once the batch is done is the same. Anything that reads guest memory through a range that only partly lies
 * in a CB forces the copy-back at once (cb_sync: submit, wait; counted). */
typedef struct { uint64_t addr, size, cap, busy; VkBuffer buf; VMem mem; int state, dirty; uint8_t *snap; uint64_t snap_cap; int stale, age; uint64_t kserial, ww, wserial; VkBuffer stg; VMem stg_mem; uint64_t stg_cap, lserial; uint32_t wchk; uint8_t wrote, touch, read, rb_dirty; } CB;  /* state: 0 free, 1 live in this batch, 2 pending (batch submitted), 3 kept (WT_VK_CBKEEP); snap: guest memory as it was when the CB was filled; stale: the buffer holds what compute wrote and guest memory does not; kserial: the submission that ended the last batch that used it; wserial: the one holding the last command that wrote it (cb_kept_ready); read: bound for GPU read since last write/barrier (WAR guard); rb_dirty: written since last CPU-readback copy */
static int g_cb_merge = -1;                        /* WT_VK_CBMERGE=0: the whole range is copied back as before session 5 */
/* Round 16 (P3 section 15), WT_VK_CBKEEP=1 (0 = before: every buffer is filled from guest memory at its first dispatch of
 * a batch, twice, and merged back after the batch): a compute-written buffer STAYS on the GPU side between batches.
 * When the batch that used it has finished it becomes "kept": nothing is copied back. The next batch's dispatch into
 * the SAME range (address and size) takes the kept buffer as it is: no copy in either. Its bytes go back to guest memory
 * ("landing") only when something needs them there: a read of an overlapping range by a draw or a dispatch that is not
 * served by the buffer itself, a new compute buffer over a different extent, a command that reads or writes guest memory
 * (buffer copies, texel copies), or when two batches have passed without a dispatch into it. What a draw reads is the
 * same bytes as before as long as the GAME does not write the range itself between two dispatches (it would be
 * overwritten by the old copy-back as well, one batch later) and does not read compute's output from guest memory.
 * The game writing the range is not left to luck: the game's heap is write-watched (nvn_gl.c, ww_newest); before a
 * kept buffer is taken again the watch is asked, and when a page of the range was written by the CPU since the buffer
 * was filled, the buffer lands with the word-by-word merge of session 5 (a word the game changed stays the game's) and is
 * filled from guest memory again: what the old path did every batch, now only when there was a write (counted). Memory
 * that is not write-watched: no such check (counted as "unwatched").
 * WT_VK_CBKEEP=2 (test): the same, and the whole pages inside every kept range are made inaccessible; any access by
 * any thread is counted and logged ("nvn_vk_cbguard:": address, read or write, thread, host code address), the pages
 * are opened again and the access goes on. Counts in the "nvn_vk_cbkeep:" line every 600 frames.
 * WT_VK_CBMEM=1: the buffers are made in device-local host-visible memory (as WT_VK_BUFMEM does for the ring). */
#define VK_CBKEEP_DEFAULT 1                        /* since runs p16_s_* / p16_g_* / p16t_*: state hash identical on four stages, same-frame pictures identical on two, 0 trapped accesses */
#define CB_N 1024                                  /* [witchtime] compute buffers of one batch (was 256: a fight of a later chapter wrote more) */
#define GCP_N 32
#define CBRB_MAX 64
#define CBRB_EV_MAX 32
#define CBRB_AUTO_LIMIT (256u << 10)
typedef struct { CB *cb; uint64_t addr, size, cap; VkBuffer buf; VMem mem; } CbRbEv;
static SRWLOCK g_cbrb_lock = SRWLOCK_INIT;
static struct { uint64_t addr, size; } g_cbrb_ranges[CBRB_MAX];
static int g_cbrb_nranges;
static struct { uint64_t addr, size; } g_cb_pub[CB_N];
static int g_cb_pub_hi;
static struct { uint64_t dst, size; } g_gcp_pub[GCP_N];
static int g_gcp_pub_n;
static CbRbEv g_cbrb_ev[NSLOT][CBRB_EV_MAX];
static int g_cbrb_nev[NSLOT];
static struct { VkBuffer buf; VMem mem; uint64_t cap; } g_cbrb_free[16];
static int g_cbrb_nfree;
static LONG64 g_cbrb_recorded, g_cbrb_landed, g_cbrb_bytes, g_cbrb_syncs, g_cbrb_reg_total;
static void cb_pub_set(int idx, uint64_t addr, uint64_t size);
static void cb_pub_clear(int idx);
static void gcp_pub_sync(void);
static int cbrb_overlaps(uint64_t addr, uint64_t size);
static void cbrb_discard(uint64_t addr, uint64_t size);
static void cbrb_register(uint64_t addr, uint64_t size);
static int g_cb_keep = -1, g_cb_nkept, g_cb_dl = -1;
static uint64_t g_kept_lo = ~0ull, g_kept_hi, g_live_lo = ~0ull, g_live_hi;      /* g_live_*: bounds of the buffers live in this batch (cb_inside / cb_overlap are not asked for a range outside them) */
static LONG64 g_ck_hits, g_ck_fills, g_ck_fill_bytes, g_ck_land[5], g_ck_land_bytes, g_ck_guard_fail, g_ck_unwatched, g_ck_gwords, g_ck_conflicts, g_ck_land_tk, g_ck_land_max;     /* landings by cause: 0 not dispatched into for two batches, 1 a read of an overlapping range, 2 a new compute buffer over another extent, 3 a guest-memory command, 4 the game wrote a page of the range */
uint64_t nvn_front_mem_newest(const void *p, size_t n);      /* nvn_gl.c */
static SRWLOCK g_cg_lock = SRWLOCK_INIT;
static struct { uintptr_t lo, hi; DWORD old; } g_cg[CB_N];
static volatile LONG64 g_cg_reads, g_cg_writes, g_cg_render;
static uintptr_t g_cg_span_lo = ~(uintptr_t)0, g_cg_span_hi;
static DWORD g_cg_render_tid;
static LONG CALLBACK cg_veh(EXCEPTION_POINTERS *x) {
    if (x->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || x->ExceptionRecord->NumberParameters < 2 || x->ExceptionRecord->ExceptionInformation[0] > 1) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t a = (uintptr_t)x->ExceptionRecord->ExceptionInformation[1];
    int wr = x->ExceptionRecord->ExceptionInformation[0] == 1;
    LONG res = EXCEPTION_CONTINUE_SEARCH;
    if (a < g_cg_span_lo || a >= g_cg_span_hi) return res;
    AcquireSRWLockExclusive(&g_cg_lock);
    for (int i = 0; i < CB_N; i++) {
        if (!g_cg[i].hi || a < g_cg[i].lo || a >= g_cg[i].hi) continue;
        DWORD old;
        VirtualProtect((void *)g_cg[i].lo, g_cg[i].hi - g_cg[i].lo, g_cg[i].old, &old);
        if (wr) InterlockedIncrement64(&g_cg_writes); else InterlockedIncrement64(&g_cg_reads);
        if (GetCurrentThreadId() == g_cg_render_tid) InterlockedIncrement64(&g_cg_render);
        { static volatile LONG n; if (InterlockedIncrement(&n) <= 60) printf("nvn_vk_cbguard: %s of %llx (kept compute range pages %llx..%llx) by thread %lu%s, host code %p\n", wr ? "WRITE" : "READ", (unsigned long long)a, (unsigned long long)g_cg[i].lo, (unsigned long long)g_cg[i].hi,
                                                                 (unsigned long)GetCurrentThreadId(), GetCurrentThreadId() == g_cg_render_tid ? " (the render thread)" : "", (void *)x->ExceptionRecord->ExceptionAddress); }
        g_cg[i].lo = g_cg[i].hi = 0;
        res = EXCEPTION_CONTINUE_EXECUTION;
        break;
    }
    if (res == EXCEPTION_CONTINUE_SEARCH) {       /* opened by the render thread between the fault and here */
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((void *)a, &mi, sizeof mi) && mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))) res = EXCEPTION_CONTINUE_EXECUTION;
    }
    ReleaseSRWLockExclusive(&g_cg_lock);
    return res;
}
/* [witchtime] TEST ONLY: WT_VK_WATCHFS=<fragment stage hash>,<storage index>: the storage range that stage reads at its first
 * draw is watched: its page is made read-only and every write INTO the range is logged with the guest function that made it
 * (the page is opened at the fault and closed again at the next draw). To find who fills a buffer the shaders read. */
Ctx *current_guest_ctx(void);                      /* hostrt.c */
static uintptr_t g_wf_lo, g_wf_hi, g_wf_plo, g_wf_phi;
static volatile LONG g_wf_open;
static LONG CALLBACK wf_veh(EXCEPTION_POINTERS *x) {
    if (x->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || x->ExceptionRecord->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t a = (uintptr_t)x->ExceptionRecord->ExceptionInformation[1];
    if (!g_wf_phi || a < g_wf_plo || a >= g_wf_phi) return EXCEPTION_CONTINUE_SEARCH;
    DWORD old;
    VirtualProtect((void *)g_wf_plo, g_wf_phi - g_wf_plo, PAGE_READWRITE, &old);
    if (a >= g_wf_lo && a < g_wf_hi) {
        static volatile LONG n;
        Ctx *c = current_guest_ctx();
        if (InterlockedIncrement(&n) <= 40) printf("nvn_vk_watch: write of %llx (range %llx+%llx) by thread %lu, guest fn %llx, lr %llx, host code %p\n", (unsigned long long)a, (unsigned long long)g_wf_lo,
                                                   (unsigned long long)(g_wf_hi - g_wf_lo), (unsigned long)GetCurrentThreadId(), c ? (unsigned long long)c->fn : 0ull, c ? (unsigned long long)c->x[30] : 0ull, (void *)x->ExceptionRecord->ExceptionAddress);
    }
    InterlockedExchange(&g_wf_open, 1);
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void watch_fs(VStage *fs) {                 /* render thread, at a draw */
    static uint64_t want = 1; static int k;
    if (want == 1) { const char *e = getenv("WT_VK_WATCHFS"); want = 0; if (e) { want = strtoull(e, NULL, 16); k = strchr(e, ',') ? atoi(strchr(e, ',') + 1) : 0; } }
    if (!want) return;
    if (!g_wf_phi && fs && fs->h == want && R.ssbo[1][k].addr) {
        g_wf_lo = (uintptr_t)R.ssbo[1][k].addr; g_wf_hi = g_wf_lo + (uintptr_t)R.ssbo[1][k].size;
        g_wf_plo = g_wf_lo & ~(uintptr_t)4095; g_wf_phi = (g_wf_hi + 4095) & ~(uintptr_t)4095;
        AddVectoredExceptionHandler(1, wf_veh);
        printf("nvn_vk_watch: watching %llx+%llx (storage %d of fragment stage %016llx), now %08x %08x %08x %08x\n", (unsigned long long)g_wf_lo, (unsigned long long)(g_wf_hi - g_wf_lo), k,
               (unsigned long long)want, ((uint32_t *)g_wf_lo)[0], ((uint32_t *)g_wf_lo)[1], ((uint32_t *)g_wf_lo)[2], ((uint32_t *)g_wf_lo)[3]);
        g_wf_open = 1;
    }
    if (g_wf_phi && InterlockedExchange(&g_wf_open, 0)) { DWORD old; VirtualProtect((void *)g_wf_plo, g_wf_phi - g_wf_plo, PAGE_READONLY, &old); }
}
static int cb_keep_mode(void) {
    if (g_cb_keep < 0) {
        const char *e = getenv("WT_VK_CBKEEP");
        g_cb_keep = e ? atoi(e) : VK_CBKEEP_DEFAULT;
        if (getenv("WT_COMPUTE_CMP") && atoi(getenv("WT_COMPUTE_CMP"))) g_cb_keep = 0;      /* that comparison reads compute's output from guest memory after every batch */
        if (g_cb_keep == 2) { AddVectoredExceptionHandler(1, cg_veh); printf("nvn_vk: WT_VK_CBKEEP=2: accesses to kept compute ranges are trapped and logged (test)\n"); }
        g_cg_render_tid = GetCurrentThreadId();
    }
    return g_cb_keep;
}
static void cg_guard(int i, uint64_t addr, uint64_t size) {
    uintptr_t lo = ((uintptr_t)addr + 4095) & ~(uintptr_t)4095, hi = (uintptr_t)(addr + size) & ~(uintptr_t)4095;
    if (hi <= lo) return;
    AcquireSRWLockExclusive(&g_cg_lock);
    if (!g_cg[i].hi) {
        DWORD old = 0;
        if (lo < g_cg_span_lo) g_cg_span_lo = lo;
        if (hi > g_cg_span_hi) g_cg_span_hi = hi;
        if (VirtualProtect((void *)lo, hi - lo, PAGE_NOACCESS, &old)) { g_cg[i].lo = lo; g_cg[i].hi = hi; g_cg[i].old = old; } else g_ck_guard_fail++;
    }
    ReleaseSRWLockExclusive(&g_cg_lock);
}
static void cg_unguard(int i) {
    if (g_cb_keep != 2) return;
    AcquireSRWLockExclusive(&g_cg_lock);
    if (g_cg[i].hi) { DWORD old; VirtualProtect((void *)g_cg[i].lo, g_cg[i].hi - g_cg[i].lo, g_cg[i].old, &old); g_cg[i].lo = g_cg[i].hi = 0; }
    ReleaseSRWLockExclusive(&g_cg_lock);
}
typedef struct { uint64_t wm_off; uint32_t written; int16_t cb[16]; } CDisp;
static CB g_cb[CB_N];
static CDisp g_cdisp[2048];
static int g_ncdisp, g_cb_live, g_cb_pending, g_cb_cached = -1;
static int g_live_idx[CB_N], g_live_n, g_live_disjoint = 1; /* [witchtime] the entries made live in this batch (cb_live_add) */
static uint64_t g_live_end[CB_N];                     /* #257: where each entry ended when it was added: the walks skip an entry that cannot hold or meet the range without reading its buffer */
static uint64_t g_live_key[CB_N], g_live_max;         /* #156: the list is sorted by the address each entry was added with; the largest size added since it was empty */
static int g_kept_indexed;                            /* 1 while g_kept_idx holds every state==3 buffer (cb_kept_index) */
static uint64_t g_cb_serial;                       /* the submission the pending CBs wait for */
/* [witchtime] issue 286 / issue 257: 1 when the buffer's memory is not host-cached (write-combined device memory,
 * WT_VK_CBMEM=1, or pure DEVICE_LOCAL memory without a host mapping, WT_VK_CBMEM=2 / non-ReBAR discrete NVIDIA):
 * CPU reads of the buffer go through a GPU staging copy. */
static int cb_slow_cpu_read(const CB *c) {
    if (!c->mem.map) return 1;
    return g_cb_cached > 0 && c->mem.block >= 0 && !(D.mp.memoryTypes[g_blk[c->mem.block]->type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
}
static void cb_stg_ensure(CB *c) {
    if (c->stg_cap >= c->size) return;
    if (c->stg) { vkDestroyBuffer(V.device, c->stg, NULL); vmem_free(c->stg_mem); c->stg = NULL; }      /* only ever named by a landing that has finished */
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryRequirements rq;
    c->stg_cap = (c->size + 4095) & ~(uint64_t)4095;
    bi.size = c->stg_cap; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VKC(vkCreateBuffer(V.device, &bi, NULL, &c->stg));
    vkGetBufferMemoryRequirements(V.device, c->stg, &rq);
    VkFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    int found = 0;
    for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++) if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & want) == want) found = 1;
    if (!found) want &= ~(VkFlags)VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    c->stg_mem = vmem_alloc(rq, want, 2);
    VKC(vkBindBufferMemory(V.device, c->stg, c->stg_mem.mem, c->stg_mem.off));
}
static void cb_copy_barrier_pre(void) {            /* [witchtime] issue 286: GPU writes to a compute buffer finish before the staging copy reads it */
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void cb_copy_barrier_post(void) {           /* [witchtime] issue 286: staging copy writes are visible to the host after the fence */
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
/* WT_VK_CBKEEP: the buffer's bytes go to guest memory. With the snapshot of the fill (WT_VK_CBMERGE, the default) only
 * the words compute changed since the fill are written, and a word the game changed since then stays the game's. */
static void cb_keep_back(CB *c, const uint8_t *src) {      /* src: the bytes in ordinary memory already (the copy of an asynchronous landing), or NULL = the buffer itself */
    if (!c->dirty && !c->stale) return;
    if (!c->snap) memcpy(P(c->addr), src ? src : (const uint8_t *)c->mem.map, (size_t)c->size);
    else if (src) {
        uint64_t *g = P(c->addr);
        const uint64_t *s = (const uint64_t *)c->snap, *m = (const uint64_t *)src;
        size_t nw = (size_t)(c->size / 8), tail = (size_t)(c->size & 7);
        for (size_t k = 0; k < nw; k++) {
            uint64_t sv = s[k], mv = m[k];
            if (mv == sv) { if (g[k] != sv) g_ck_gwords++; continue; }
            if (g[k] == sv) g[k] = mv; else { g_ck_gwords++; g_ck_conflicts++; }
        }
        for (size_t b = nw * 8; b < nw * 8 + tail; b++) if (((uint8_t *)g)[b] == c->snap[b]) ((uint8_t *)g)[b] = ((const uint8_t *)m)[b];      /* [witchtime] the last bytes as the words: a byte the game changed stays its own */
    } else {
        /* the buffer may be write-combined device memory (WT_VK_CBMEM): read word by word it costs about 1 us per word
         * (run p16t_bf_after: 12.8 ms of the render thread for one landing); it is read ONCE, in one block, into ordinary
         * memory, and compared there */
        static uint8_t *tmp; static uint64_t tmp_cap;
        if (tmp_cap < c->size) { free(tmp); tmp_cap = (c->size + 65535) & ~(uint64_t)65535; tmp = malloc((size_t)tmp_cap); }
        memcpy(tmp, c->mem.map, (size_t)c->size);
        uint64_t *g = P(c->addr);
        const uint64_t *s = (const uint64_t *)c->snap, *m = (const uint64_t *)tmp;
        size_t nw = (size_t)(c->size / 8), tail = (size_t)(c->size & 7);
        for (size_t k = 0; k < nw; k++) {
            uint64_t sv = s[k], mv = m[k];
            if (mv == sv) { if (g[k] != sv) g_ck_gwords++; continue; }
            if (g[k] == sv) g[k] = mv; else { g_ck_gwords++; g_ck_conflicts++; }
        }
        for (size_t b = nw * 8; b < nw * 8 + tail; b++) if (((uint8_t *)g)[b] == c->snap[b]) ((uint8_t *)g)[b] = ((const uint8_t *)m)[b];      /* [witchtime] the last bytes as the words: a byte the game changed stays its own */
    }
    R.cb_bytes += (LONG64)c->size; g_ck_land_bytes += (LONG64)c->size;
}
static void cb_masks(void) {                       /* every recorded dispatch has run: which buffers did each one write? */
    const uint8_t *wmb = R.wmbuf ? (const uint8_t *)R.wm_map : (const uint8_t *)R.ring_mem.map;
    for (int i = 0; i < g_ncdisp; i++) {
        uint32_t wm;
        memcpy(&wm, wmb + g_cdisp[i].wm_off, 4);
        wm &= g_cdisp[i].written;
        for (int k = 0; k < 16; k++) if ((wm >> k & 1) && g_cdisp[i].cb[k] >= 0) g_cb[g_cdisp[i].cb[k]].dirty = 1;
    }
    g_ncdisp = 0;
}
static uint32_t g_cb_epoch;
/* midbatch: the command being prepared may still name a freed CB's buffer (it is recorded into the next submission), so
 * that buffer is not given out again before that submission has finished. */
static void cb_land(int midbatch) {                /* the GPU has finished everything that wrote a CB */
    LONG64 t0 = tk();
    cb_masks();
    int ncopy = 0;
    for (int i = 0; i < CB_N; i++) {               /* [witchtime] issue 286: non-host-cached buffers come back in one GPU copy into host-cached staging */
        CB *c = &g_cb[i];
        if (!c->state || c->state >= 3) continue;
        if (g_cb_keep > 0 && c->state == 2) continue;
        int need = g_cb_keep > 0 ? (c->dirty || c->stale) : c->dirty;
        if (!need || !cb_slow_cpu_read(c)) continue;
        cb_stg_ensure(c);
        if (!ncopy) { pass_end(); cmd_begin(); cb_copy_barrier_pre(); }
        VkBufferCopy r = {0, 0, c->size};
        vkCmdCopyBuffer(R.cmd, c->buf, c->stg, 1, &r);
        ncopy++;
    }
    if (ncopy) {
        cb_copy_barrier_post();
        uint64_t sr = cmd_submit(NULL, NULL);
        for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= sr) slot_wait(&R.slot[i]);
        if (R.done < sr) R.done = sr;
    }
    for (int i = 0; i < CB_N; i++) {
        CB *c = &g_cb[i];
        if (!c->state || c->state >= 3) continue;
        if (g_cb_keep > 0 && c->state == 2) {      /* WT_VK_CBKEEP: the batch is over: the buffer stays, nothing is copied */
            c->stale |= c->dirty; c->dirty = 0; c->state = 3; c->age = 0; g_cb_nkept++; g_kept_indexed = 0;
            if (c->addr < g_kept_lo) g_kept_lo = c->addr;
            if (c->addr + c->size > g_kept_hi) g_kept_hi = c->addr + c->size;
            if (g_cb_keep == 2 && !cbrb_overlaps(c->addr, c->size)) cg_guard(i, c->addr, c->size);
            continue;
        }
        int staged = cb_slow_cpu_read(c);
        const uint8_t *src = staged ? (const uint8_t *)c->stg_mem.map : (const uint8_t *)c->mem.map;
        if (g_cb_keep > 0) { cg_unguard(i); cb_keep_back(c, staged ? (const uint8_t *)c->stg_mem.map : NULL); c->stale = 0; }
        else if (c->dirty && !c->snap) { memcpy(P(c->addr), src, (size_t)c->size); R.cb_bytes += (LONG64)c->size; }
        else if (c->dirty) {
            /* Session 5: the copy-back is DEFERRED (up to the next batch), so the guest may have written into the range since
             * the CB was filled. Only what compute changed goes back: a word the guest changed meanwhile (guest != snapshot)
             * is kept and counted; when compute changed that word too it is a real conflict (counted apart; the guest's later
             * write stays, as on the OpenGL path where the copy-back comes before it). */
            uint64_t *g = P(c->addr);
            const uint64_t *s = (const uint64_t *)c->snap, *m = (const uint64_t *)src;
            size_t nw = (size_t)(c->size / 8), tail = (size_t)(c->size & 7);
            LONG64 gw = 0, cf = 0;
            for (size_t k = 0; k < nw; k++) {
                uint64_t sv = s[k], mv = m[k];
                if (mv == sv) { if (g[k] != sv) gw++; continue; }
                if (g[k] == sv) g[k] = mv; else { gw++; cf++; }
            }
            for (size_t b = nw * 8; b < nw * 8 + tail; b++) if (((uint8_t *)g)[b] == c->snap[b]) ((uint8_t *)g)[b] = ((const uint8_t *)m)[b];      /* [witchtime] the last bytes as the words: a byte the game changed stays its own */
            R.cb_bytes += (LONG64)c->size; R.cb_guest_words += gw; R.cb_conflict_words += cf;
            if (gw) { static int n; if (n++ < 10) printf("nvn_vk: copy-back of %llx+%llu: the guest wrote %lld words of the range while it was pending (%lld of them also written by compute); merged\n", (unsigned long long)c->addr, (unsigned long long)c->size, (long long)gw, (long long)cf); }
        }
        c->state = c->dirty = 0; c->touch = c->read = c->rb_dirty = 0;
        cbrb_discard(c->addr, c->size); cb_pub_clear(i);
        c->busy = midbatch ? R.serial + 1 : 0;
    }
    g_cb_live = g_cb_pending = 0; g_live_n = 0; g_live_disjoint = 1; g_live_lo = ~0ull; g_live_hi = 0;      /* no entry is live (state 1) any more */
    nvn_front_ccmp_landed();                       /* WT_COMPUTE_CMP: what the dispatches wrote is in guest memory now */
    g_cb_epoch++;
    g_tm[1] += tk() - t0;
    ring_inval_all();                              /* guest memory changed: ranges are streamed again */
}
static void cb_ring_wrap(void) { if (g_cb_pending) cb_land(0); else cb_masks(); }      /* after cmd_wait_all: the mask words in the ring are about to be reused */
static int cb_masks_in(uint64_t lo, uint64_t hi) { for (int i = 0; i < g_ncdisp; i++) if (g_cdisp[i].wm_off >= lo && g_cdisp[i].wm_off < hi) return 1; return 0; }      /* ring_enter: a mask word not read yet lies in [lo, hi) */
/* [witchtime] issues 132, 133: at a batch start the last batch's buffers become kept WITHOUT waiting for the GPU. cb_sync
 * waited there for the whole last frame (a third of the render thread in a GPU-heavy frame), while in keep mode nothing is
 * copied: the wait was only for the dispatches' write masks, so each buffer now counts as written (stale: a landing merges
 * the words compute changed, the same bytes). The CPU reads a kept buffer's memory only after cb_kept_ready (wserial: the
 * submission that wrote it last). The next command buffer starts with a full barrier (g_cb_lazy_bar): the last batch may
 * still be reading what this one writes. A last batch that has already finished lands as before. WT_VK_CBLAZY=0: off. */
#define CBLAZY_DEFAULT 1
static void gcp_src_changes(const CB *c); static int cb_overlap(uint64_t addr, uint64_t size);      /* below */
static int g_cb_lazy = -1;
static LONG64 g_cb_lazy_n, g_cb_ready_waits, g_ck_discarded;
static int cb_defer_pending(void) {
    if (g_cb_lazy < 0) g_cb_lazy = getenv("WT_VK_CBLAZY") ? atoi(getenv("WT_VK_CBLAZY")) : CBLAZY_DEFAULT;
    if (!g_cb_lazy || g_cb_keep != 1 || g_cb_merge <= 0 || g_cb_live || !g_cb_pending) return 0;      /* merge: a buffer counted as written gives back only the bytes compute changed */
    if (R.done < g_cb_serial) for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= g_cb_serial && slot_done(&R.slot[i])) slot_wait(&R.slot[i]);
    if (R.done >= g_cb_serial) return 0;           /* finished already: cb_sync lands it with the exact masks, without a wait */
    for (int i = 0; i < CB_N; i++) {
        CB *c = &g_cb[i];
        if (c->state != 2) continue;
        c->stale = 1; c->dirty = 0; c->state = 3; c->age = 0; g_cb_nkept++; g_kept_indexed = 0;      /* kserial: the submission that ended its batch (cb_batch_end) */
        if (c->addr < g_kept_lo) g_kept_lo = c->addr;
        if (c->addr + c->size > g_kept_hi) g_kept_hi = c->addr + c->size;
    }
    g_ncdisp = 0;                                  /* their write masks are not read */
    g_cb_pending = 0; g_live_n = 0; g_live_disjoint = 1; g_cb_epoch++; g_cb_lazy_n++;
    g_cb_lazy_bar = 1;                             /* the next command buffer begins with a full barrier; one being recorded gets it now */
    if (R.recording) {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        pass_end();
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        g_cb_lazy_bar = 0;
    }
    return 1;
}
static void cb_kept_ready(CB *c) {                 /* the GPU has finished what wrote a kept buffer before the CPU reads its memory */
    if (R.done >= c->wserial) return;              /* always so when the batch start waited */
    if (drawlog_on()) printf("DLG f%lld kept_ready WAIT CB %llx+%llx for %llu (done %llu, serial %llu) from %p\n", nvn_front_frame_next(), (unsigned long long)c->addr, (unsigned long long)c->size, (unsigned long long)c->wserial, (unsigned long long)R.done, (unsigned long long)R.serial, __builtin_return_address(0));
    for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= c->wserial) slot_wait(&R.slot[i]);
    if (R.done < c->wserial) R.done = c->wserial;  /* wserial was submitted (its batch has ended) and every slot up to it has finished */
    g_cb_ready_waits++;
}
static void cb_kept_discard(uint64_t addr, uint64_t size);      /* below cb_kept_index */
static int cb_kept_wrote(CB *k);                  /* below cb_guest_wrote */
/* [witchtime] issues 132, 133: buffer copies the GPU makes. nvnCommandBufferCopyBufferToBuffer runs on the GPU in order; the
 * replay copied on the CPU, so a source in a compute buffer the GPU had not finished made the frame wait for it. B3 copies the
 * exposure its last frame's luminance pass wrote (32 bytes) into four views' constants at the start of every frame: a wait
 * for most of the last frame, every frame. Such a copy (from a kept buffer, at most 4 KB) is now an OVERLAY: guest memory
 * keeps its bytes for now; every copy of the destination into the ring (ring_put) is patched on the GPU from the source buffer,
 * in the slot's `up` command buffer after a barrier; and the bytes reach guest memory once the source's writer has finished
 * (gcp_settle_upto, oldest first, only the bytes nobody changed since, as the copy-back merge). Any other CPU read or write of
 * the destination, any change of the source buffer and the game's fence waits settle first, waiting if they must. Kept
 * vertex buffers do not take an overlaid range (vrc_cb_touch). WT_VK_GPUCOPY=0: off.
 * Issue 156: B3 dispatches into that luminance buffer again every frame, and "the source changes" meant a wait for the last
 * frame whenever the GPU was behind (a frame then cost replay plus GPU: 25 fps in the Chapter 1 ride on an RX 6800 XT). Now
 * the bytes move on the GPU instead (gcp_src_rewritten): the slot's `up` buffer, which runs before the dispatch, copies them
 * into a slot of a small side buffer, and the overlay reads that slot from this submission on. WT_VK_GPUCOPY_SIDE=0: off. */
#define GCP_SIDE 4096                              /* bytes per side slot = the largest overlay (gcp_add) */
typedef struct { uint64_t dst, size, soff, wserial, sserial; int src, side; uint8_t *snap; } GCopy;      /* side: slot of the side buffer, written by submission sserial; -1 none */
static GCopy g_gcp[GCP_N];
static int g_gpucopy = -1, g_gcp_busy, g_gcp_sideon = -1;
static LONG64 g_gcp_made, g_gcp_patches, g_gcp_waits, g_gcp_dropped, g_gcp_sides;
static VkBuffer g_gcp_sbuf;
static VMem g_gcp_smem;
static uint32_t g_gcp_sused;                       /* one bit per side slot */
static VkCommandBuffer up_cmd(void);
static int gcp_hits(int i, uint64_t addr, uint64_t size) { return addr < g_gcp[i].dst + g_gcp[i].size && g_gcp[i].dst < addr + size; }
static int gcp_sided(const GCopy *o) { return o->side >= 0 && R.serial >= o->sserial; }      /* the copy into its side slot was submitted: the source buffer no longer holds its bytes */
static volatile uint64_t g_gcp_min = ~0ull;         /* the oldest writer among the copies not settled (nvn_vk_sync_done, any thread) */
static void gcp_min(void) { uint64_t m = ~0ull; for (int i = 0; i < g_ngcp; i++) if (g_gcp[i].wserial < m) m = g_gcp[i].wserial; g_gcp_min = m; }
static void gcp_remove(int i) { free(g_gcp[i].snap); if (g_gcp[i].side >= 0) g_gcp_sused &= ~(1u << g_gcp[i].side); memmove(&g_gcp[i], &g_gcp[i + 1], (size_t)(g_ngcp - i - 1) * sizeof g_gcp[0]); g_ngcp--; gcp_min(); gcp_pub_sync(); }
static void gcp_settle_upto(int last, int wait) {  /* overlays 0..last reach guest memory, oldest first; wait 0: only while their source's writer has finished */
    if (g_gcp_busy) return;                        /* a wait below can come back here (slot_wait does not, cb_poll does) */
    g_gcp_busy = 1;
    for (; g_ngcp && last >= 0; last--) {
        GCopy *o = &g_gcp[0];
        int sided = gcp_sided(o);                  /* else the source buffer still holds the bytes (a side copy not submitted yet has not run) */
        if (!sided && !g_cb[o->src].mem.map) {     /* [witchtime] issue 257: pure DEVICE_LOCAL source: wait for its side copy in `up` */
            if (!wait) break;
            if (o->side >= 0 && R.recording && R.serial < o->sserial) cmd_submit(NULL, NULL);
            sided = gcp_sided(o);
        }
        uint64_t need = sided ? o->sserial : o->wserial;
        if (R.done < need) {
            if (!wait) break;
            for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= need) slot_wait(&R.slot[i]);
            if (R.done < need) R.done = need;      /* submitted (its batch has ended) and every slot up to it has finished */
            g_gcp_waits++;
        }
        uint8_t *g = P(o->dst), tmp[GCP_SIDE];
        const uint8_t *m = NULL;
        if (sided) {
            memcpy(tmp, (const uint8_t *)g_gcp_smem.map + (uint64_t)o->side * GCP_SIDE, (size_t)o->size);
            m = tmp;
        } else if (g_cb[o->src].mem.map) {
            m = (const uint8_t *)g_cb[o->src].mem.map + o->soff;
            if (cb_slow_cpu_read(&g_cb[o->src])) { memcpy(tmp, m, (size_t)o->size); m = tmp; }      /* [witchtime] issue 286: one block read instead of byte by byte from uncached memory */
        } else {                                   /* defensive fallback if an unmapped source was ever not sided */
            CB *sc = &g_cb[o->src];
            cb_stg_ensure(sc);
            pass_end(); cmd_begin(); cb_copy_barrier_pre();
            VkBufferCopy cr = {o->soff, 0, o->size};
            vkCmdCopyBuffer(R.cmd, sc->buf, sc->stg, 1, &cr);
            cb_copy_barrier_post();
            uint64_t sr = cmd_submit(NULL, NULL);
            for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= sr) slot_wait(&R.slot[i]);
            if (R.done < sr) R.done = sr;
            memcpy(tmp, sc->stg_mem.map, (size_t)o->size);
            m = tmp;
        }
        for (uint64_t k = 0; k < o->size; k++) if (g[k] == o->snap[k]) g[k] = m[k];      /* a byte the game changed since stays the game's */
        ring_inval_range(o->dst, o->size);         /* guest memory changed: overlapping ranges are streamed again */
        gcp_remove(0);
    }
    g_gcp_busy = 0;
}
static void gcp_settle_done(void) { if (g_ngcp) gcp_settle_upto(g_ngcp - 1, 0); }
static void gcp_touch(uint64_t addr, uint64_t size) {      /* the CPU reads or writes the range: what GPU copies put there gets there first */
    int last = -1;
    for (int i = 0; i < g_ngcp; i++) if (gcp_hits(i, addr, size)) last = i;
    if (last >= 0) gcp_settle_upto(last, 1);
}
static void gcp_overwritten(uint64_t addr, uint64_t size) {      /* the CPU writes every byte of the range: copies that only went there are dropped */
    for (int i = g_ngcp - 1; i >= 0; i--) if (g_gcp[i].dst >= addr && g_gcp[i].dst + g_gcp[i].size <= addr + size) { gcp_remove(i); g_gcp_dropped++; }
    gcp_touch(addr, size);
}
static void gcp_src_changes(const CB *c) {         /* the source buffer is about to change or go: what was copied from it settles */
    int last = -1, idx = (int)(c - g_cb);
    for (int i = 0; i < g_ngcp; i++) if (g_gcp[i].src == idx && !gcp_sided(&g_gcp[i])) last = i;
    if (last >= 0) gcp_settle_upto(last, 1);
}
static void gcp_up_barrier(Slot *sl, VkCommandBuffer up) {      /* once per `up` buffer: the source's writer is in an earlier submission */
    if (sl->up_ovl) return;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(up, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    sl->up_ovl = 1;
}
/* Issue 156: compute is about to write a kept buffer again (cb_new). Overlays the GPU has not finished keep their bytes
 * without a wait: copied into side slots by `up`, which runs before this command buffer's dispatch. What cannot move
 * (switch off, no free slot, a writer not submitted) settles with the wait, as before. */
static void gcp_src_rewritten(const CB *c) {
    int idx = (int)(c - g_cb), n = 0;
    gcp_settle_done();                             /* what the GPU has finished needs no slot */
    if (g_gcp_sideon < 0) g_gcp_sideon = !(getenv("WT_VK_GPUCOPY_SIDE") && !atoi(getenv("WT_VK_GPUCOPY_SIDE")));
    for (int i = 0; i < g_ngcp; i++) if (g_gcp[i].src == idx && g_gcp[i].side < 0) n++;
    if (!n) return;
    if (!g_gcp_sideon || c->wserial > R.serial || n > GCP_N - __builtin_popcount(g_gcp_sused)) { gcp_src_changes(c); return; }
    if (!g_gcp_sbuf) g_gcp_sbuf = vbuf_new((uint64_t)GCP_N * GCP_SIDE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_gcp_smem);
    VkCommandBuffer up = up_cmd();
    gcp_up_barrier(&R.slot[R.cur], up);
    for (int i = 0; i < g_ngcp; i++) {
        GCopy *o = &g_gcp[i];
        if (o->src != idx || o->side >= 0) continue;
        o->side = __builtin_ctz(~g_gcp_sused); g_gcp_sused |= 1u << o->side;
        o->sserial = R.serial + 1;                 /* the number the command buffer being recorded gets at its submission */
        VkBufferCopy r = {o->soff, (uint64_t)o->side * GCP_SIDE, o->size};
        vkCmdCopyBuffer(up, c->buf, g_gcp_sbuf, 1, &r);
        g_gcp_sides++;
    }
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};      /* gcp_patch reads the slots later in this `up`; host reads them at gcp_settle_upto */
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(up, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
static int gcp_add(uint64_t src, uint64_t dst, uint64_t size) {      /* 1 = the copy is an overlay (and nothing else is to be done) */
    if (g_gpucopy < 0) g_gpucopy = !(getenv("WT_VK_GPUCOPY") && !atoi(getenv("WT_VK_GPUCOPY")));
    if (!g_gpucopy || !size || size > 4096 || g_ngcp == GCP_N || !g_cb_nkept || g_cb_keep != 1 || (src < dst + size && dst < src + size)) return 0;
    CB *s = NULL;
    for (int i = 0; i < CB_N && !s; i++) if (g_cb[i].state == 3 && src >= g_cb[i].addr && src + size <= g_cb[i].addr + g_cb[i].size) s = &g_cb[i];
    if (!s || R.done >= s->wserial || cb_kept_wrote(s)) return 0;      /* no kept buffer holds the source, the GPU has finished it, or the game wrote into it (landed with the merge): the CPU copies at once */
    for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= s->wserial && slot_done(&R.slot[i])) slot_wait(&R.slot[i]);
    if (R.done >= s->wserial) return 0;
    if (g_cb_live && cb_overlap(dst, size)) return 0;      /* the destination is a compute buffer's of this batch */
    for (int i = 0; i < CB_N; i++) if (g_cb[i].state >= 3 && dst < g_cb[i].addr + g_cb[i].size && g_cb[i].addr < dst + size) return 0;      /* or a kept one's */
    for (int i = 0; i < g_ngcp; i++) if (gcp_hits(i, src, size)) return 0;      /* the source is another copy's destination */
    if (!s->mem.map) {                             /* [witchtime] issue 257: pure DEVICE_LOCAL source: copy into a host-visible side slot now so settling never stalls on a second read-back */
        if (g_gcp_sideon < 0) g_gcp_sideon = !(getenv("WT_VK_GPUCOPY_SIDE") && !atoi(getenv("WT_VK_GPUCOPY_SIDE")));
        if (!g_gcp_sideon || s->wserial > R.serial || __builtin_popcount(g_gcp_sused) >= GCP_N) return 0;
    }
    GCopy *o = &g_gcp[g_ngcp++];
    o->dst = dst; o->size = size; o->src = (int)(s - g_cb); o->soff = src - s->addr; o->wserial = s->wserial; o->side = -1; o->sserial = 0;
    o->snap = malloc((size_t)size); memcpy(o->snap, P(dst), (size_t)size);
    if (!s->mem.map) {
        if (!g_gcp_sbuf) g_gcp_sbuf = vbuf_new((uint64_t)GCP_N * GCP_SIDE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_gcp_smem);
        VkCommandBuffer up = up_cmd();
        gcp_up_barrier(&R.slot[R.cur], up);
        o->side = __builtin_ctz(~g_gcp_sused); g_gcp_sused |= 1u << o->side;
        o->sserial = R.serial + 1;
        VkBufferCopy r = {o->soff, (uint64_t)o->side * GCP_SIDE, o->size};
        vkCmdCopyBuffer(up, s->buf, g_gcp_sbuf, 1, &r);
        s->touch = 1; s->read = 1;                 /* named by `up` of this batch */
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(up, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        g_gcp_sides++;
    }
    gcp_min();
    gcp_pub_sync();
    g_gcp_made++;
    ring_inval_range(dst, size);                   /* the range is streamed again, now with the patch */
    return 1;
}
static void gcp_patch(uint64_t addr, uint64_t size, uint64_t off) {      /* ring_put copied [addr, +size) to the ring at off: the GPU copies go over it */
    for (int i = 0, synced = 0; i < g_ngcp; i++) {
        if (!gcp_hits(i, addr, size)) continue;
        GCopy *o = &g_gcp[i];
        uint64_t x0 = o->dst > addr ? o->dst : addr, x1 = o->dst + o->size < addr + size ? o->dst + o->size : addr + size;
        if (!synced++ && ring_dev_sync()) {        /* the mirror's copy of these bytes first, the patch over it */
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(up_cmd(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        }
        VkCommandBuffer up = up_cmd();
        Slot *sl = &R.slot[R.cur];
        gcp_up_barrier(sl, up);
        if (o->side >= 0) {                        /* its bytes are in the side slot: written earlier in this `up` or by an earlier submission */
            VkBufferCopy r = {(uint64_t)o->side * GCP_SIDE + (x0 - o->dst), off + (x0 - addr), x1 - x0};
            vkCmdCopyBuffer(up, g_gcp_sbuf, R.ring_gpu, 1, &r);
            g_gcp_patches++;
            continue;
        }
        VkBufferCopy r = {o->soff + (x0 - o->dst), off + (x0 - addr), x1 - x0};
        vkCmdCopyBuffer(up, g_cb[o->src].buf, R.ring_gpu, 1, &r);
        g_cb[o->src].touch = 1; g_cb[o->src].read = 1;  /* named by a command of this batch: not given out before it has run (cb_kept_land, cb_kept_discard) */
        g_gcp_patches++;
    }
}
/* Round 16, WT_VK_CBASYNC (default 1; 0 = every landing reads the buffer itself): a kept buffer that was not dispatched
 * into for two batches lands WITHOUT the CPU reading device memory (write-combined: 19-20 ms for the largest buffer,
 * runs p16t_bf_d / ica_d): the GPU copies it into a buffer in ordinary host memory (state 4, "landing"), and when that
 * submission has finished the bytes are merged into guest memory from there. Until then the entry counts as kept: a
 * read of an overlapping range, a new compute buffer over it or a guest-memory command first makes the copy finish
 * (submit if it is still being recorded, wait) and lands it: what guest memory holds when anything looks is the same. */
static int g_cb_async = -1;
static LONG64 g_ck_async, g_ck_async_forced, g_ck_dropped, g_ck_drawn;
static uint32_t g_cb_batch = 1;                    /* counts batches (vk_submit) */
static void cb_land_start(CB *c) {
    cb_stg_ensure(c);
    pass_end(); cmd_begin();
    cb_copy_barrier_pre();
    VkBufferCopy r = {0, 0, c->size};
    vkCmdCopyBuffer(R.cmd, c->buf, c->stg, 1, &r);
    cb_copy_barrier_post();
    c->state = 4; c->lserial = R.serial + 1;       /* the number the command buffer being recorded gets at its submission */
    g_ck_async++;
}
static void cb_land_wait(CB *c) {
    if (R.recording && c->lserial > R.serial) cmd_submit(NULL, NULL);
    if (R.done < c->lserial) {
        for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= c->lserial) slot_wait(&R.slot[i]);
        if (R.done < c->lserial) R.done = c->lserial;
    }
}
static void cb_land_finish(CB *c) {                /* state 4 and its copy has finished */
    if (g_ngcp) gcp_src_changes(c);
    LONG64 t0 = tk();
    cg_unguard((int)(c - g_cb));
    cb_keep_back(c, (const uint8_t *)c->stg_mem.map);
    uint64_t busy = c->touch ? R.serial + 2 : c->kserial;      /* touch: a draw of this batch names the buffer (buf_ref): it may be in the command buffer after the one being recorded */
    if (c->lserial > busy) busy = c->lserial;
    c->state = 0; c->stale = c->dirty = 0; c->busy = busy; c->touch = c->read = c->rb_dirty = 0;
    cbrb_discard(c->addr, c->size); cb_pub_clear((int)(c - g_cb));
    if (--g_cb_nkept == 0) { g_kept_lo = ~0ull; g_kept_hi = 0; }
    ring_inval_range(c->addr, c->size);
    { LONG64 dt = tk() - t0; g_tm[1] += dt; g_ck_land_tk += dt; if (dt > g_ck_land_max) g_ck_land_max = dt; }
}
static void cb_land_force(CB *c, int cause) {      /* the bytes are needed in guest memory now */
    if (drawlog_on()) printf("DLG f%lld land_force cause %d CB %llx+%llx%s\n", nvn_front_frame_next(), cause, (unsigned long long)c->addr, (unsigned long long)c->size, R.done < c->lserial ? " WAIT" : "");
    cb_land_wait(c);
    g_ck_async_forced++; g_ck_land[cause]++;
    cb_land_finish(c);
}
/* WT_VK_CBKEEP: a kept buffer's bytes go to guest memory and the entry is free (see the comment at g_cb_keep). The batch
 * that used it last has finished (it became "kept" only then, or cb_kept_ready waits for it); its Vulkan buffer is not
 * given out again before the submission that ended that batch has finished (busy). */
static void cb_kept_land(CB *c, int cause) {
    if ((c->dirty || c->stale) && cb_slow_cpu_read(c)) {      /* [witchtime] issue 286: GPU copies into host-cached staging instead of a CPU read of device memory */
        if (drawlog_on()) printf("DLG f%lld kept_land (gpu copy) cause %d CB %llx+%llx stale %d\n", nvn_front_frame_next(), cause, (unsigned long long)c->addr, (unsigned long long)c->size, c->stale);
        cb_land_start(c);
        cb_land_wait(c);
        g_ck_land[cause]++;
        cb_land_finish(c);
        return;
    }
    LONG64 t0 = tk();
    if (g_ngcp) gcp_src_changes(c);
    cb_kept_ready(c);
    if (drawlog_on()) printf("DLG f%lld kept_land cause %d CB %llx+%llx stale %d\n", nvn_front_frame_next(), cause, (unsigned long long)c->addr, (unsigned long long)c->size, c->stale);
    cg_unguard((int)(c - g_cb));
    cb_keep_back(c, NULL);
    c->state = 0; c->stale = c->dirty = 0; c->busy = c->touch ? R.serial + 2 : c->kserial; c->touch = c->read = c->rb_dirty = 0;      /* touch: a draw of this batch names the buffer (buf_ref): it may be in the command buffer after the one being recorded */
    cbrb_discard(c->addr, c->size); cb_pub_clear((int)(c - g_cb));
    g_ck_land[cause]++;
    if (--g_cb_nkept == 0) { g_kept_lo = ~0ull; g_kept_hi = 0; }
    ring_inval_range(c->addr, c->size);            /* guest memory changed */
    { LONG64 dt = tk() - t0; g_tm[1] += dt; g_ck_land_tk += dt; if (dt > g_ck_land_max) g_ck_land_max = dt; }
}
static void cb_landing_poll(void) {                /* at the start of a batch: landings whose copy has finished; never waits */
    int open = 0;
    for (int i = 0; i < CB_N; i++) if (g_cb[i].state == 4 && R.done < g_cb[i].lserial) open = 1;
    if (open) for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && slot_done(&R.slot[i])) slot_wait(&R.slot[i]);
    for (int i = 0; i < CB_N; i++) if (g_cb[i].state == 4 && R.done >= g_cb[i].lserial) cb_land_finish(&g_cb[i]);
}
/* The kept and landing buffers as they are at the START of the batch (cb_kept_index, from vk_submit): during a batch the
 * set only shrinks (a buffer becomes kept only when a batch has finished), so a walk over this list sees every one. With
 * a landing in flight the count stays above zero for the whole batch, and every range a draw names was compared with
 * all 256 entries (runs p16_e_bfe / p16t_bf_g: draw preparation 4.1 -> 5.5-6.5 ms); now with the few of the list, inside
 * bounds that are exact at the start of the batch. */
static int16_t g_kept_idx[CB_N];
static int g_kept_n, g_kept_disjoint = 1;
static uint64_t g_kept_key[CB_N], g_kept_end[CB_N], g_kept_max;      /* #156: sorted by address, as the live list (cb_live_from); the largest size in it */
static int g_cb_hi, g_cb_bound = -1;
static int cb_kept_from(uint64_t addr, uint64_t size) {      /* the first entry that can hold or overlap a range starting at addr; walk while g_kept_key[n] < addr + size */
    (void)size;
    if (g_kept_disjoint) {
        int lo = 0, hi = g_kept_n;
        while (lo < hi) { int m = (lo + hi) / 2; if (g_kept_key[m] <= addr) lo = m + 1; else hi = m; }
        return lo > 0 ? lo - 1 : 0;
    }
    uint64_t from = addr > g_kept_max ? addr - g_kept_max : 0;
    int lo = 0, hi = g_kept_n;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_kept_key[m] < from) lo = m + 1; else hi = m; }
    return lo;
}
/* #45: the pages of the buffers buf_ref walks, hashed: a page with no bit is in none of them. Most ranges a draw names
 * touch no compute buffer, and the walks cost 16 ms a frame on the chapter 3 ride (20,000 ranges, 170 kept buffers). A
 * bit that is no longer true only costs the walk. */
#define CB_PF_BITS (1u << 18)
static uint64_t g_cb_pf[CB_PF_BITS / 64];
static void cb_pf_set(uint64_t addr, uint64_t size) {
    if (!size) return;
    for (uint64_t p = addr >> 12, e = (addr + size - 1) >> 12; p <= e; p++) { unsigned h = (unsigned)(p * 2654435761u) >> 14; g_cb_pf[h >> 6] |= 1ull << (h & 63); }
}
static int cb_pf_any(uint64_t addr, uint64_t size) {
    uint64_t p = addr >> 12, e = (addr + size - 1) >> 12;
    if (!size || e - p > 16) return 1;
    for (; p <= e; p++) { unsigned h = (unsigned)(p * 2654435761u) >> 14; if (g_cb_pf[h >> 6] >> (h & 63) & 1) return 1; }
    return 0;
}
/* #156: every walk asks the filter, not only buf_ref's: the demon rides have 600 live buffers, and the walks of the vertex
 * streams' and indirect draws' ranges were half of the render thread (15 of its 27 ms at 2,400 draws). 1 = no live or kept
 * buffer has a page of the range. WT_VK_CBPF: 0 off, 2 test: nothing is skipped and a walk's hit the filter denies is reported. */
static int g_cb_pf_mode = -1;
static int cb_pf_skip(uint64_t addr, uint64_t size) {
    if (g_cb_pf_mode < 0) { const char *e = getenv("WT_VK_CBPF"); g_cb_pf_mode = e ? atoi(e) : 1; }
    return g_cb_pf_mode == 1 && !cb_pf_any(addr, size);
}
static void cb_pf_hit(uint64_t addr, uint64_t size, const char *who) {      /* a walk found a buffer */
    static int said;
    if (g_cb_pf_mode == 2 && !cb_pf_any(addr, size) && !said++) printf("nvn_vk_cbpf: FAILED: %s: range %llx +%llx is in a buffer the filter denies\n", who, (unsigned long long)addr, (unsigned long long)size);
}
static void cb_kept_index(void) {
    g_kept_n = 0; g_kept_lo = ~0ull; g_kept_hi = 0; g_kept_max = 0; g_kept_disjoint = 1; g_kept_indexed = 1;
    memset(g_cb_pf, 0, sizeof g_cb_pf);
    for (int n = 0; n < g_live_n; n++) { CB *c = &g_cb[g_live_idx[n]]; if (c->state == 1) cb_pf_set(c->addr, c->size); }
    if (!g_cb_nkept) return;
    for (int i = 0; i < g_cb_hi; i++) {
        if (g_cb[i].state < 3) continue;
        cb_pf_set(g_cb[i].addr, g_cb[i].size);
        g_kept_idx[g_kept_n] = (int16_t)i;
        g_kept_key[g_kept_n] = g_cb[i].addr;
        g_kept_end[g_kept_n] = g_cb[i].addr + g_cb[i].size;
        g_kept_n++;
        if (g_cb[i].addr < g_kept_lo) g_kept_lo = g_cb[i].addr;
        if (g_cb[i].addr + g_cb[i].size > g_kept_hi) g_kept_hi = g_cb[i].addr + g_cb[i].size;
        if (g_cb[i].size > g_kept_max) g_kept_max = g_cb[i].size;
    }
    /* inline shell sort (no qsort callback / random g_cb[] chasing) */
    static const int gaps[] = {701, 301, 132, 57, 23, 10, 4, 1};
    for (int gi = 0; gi < 8; gi++) {
        int gap = gaps[gi];
        for (int i = gap; i < g_kept_n; i++) {
            uint64_t tk = g_kept_key[i], te = g_kept_end[i];
            int16_t ti = g_kept_idx[i];
            int j = i;
            while (j >= gap && g_kept_key[j - gap] > tk) {
                g_kept_key[j] = g_kept_key[j - gap];
                g_kept_end[j] = g_kept_end[j - gap];
                g_kept_idx[j] = g_kept_idx[j - gap];
                j -= gap;
            }
            g_kept_key[j] = tk; g_kept_end[j] = te; g_kept_idx[j] = ti;
        }
    }
    for (int n = 1; n < g_kept_n; n++) if (g_kept_end[n - 1] > g_kept_key[n]) { g_kept_disjoint = 0; break; }
}
/* [witchtime] issues 132, 133: a guest-memory command overwrites every byte of a kept (or landing) buffer: what compute left
 * there is never read again, so the entry is dropped instead of landed. B3 clears its culling counts at the start of each frame
 * that way; landing them first made the frame wait for the GPU. WT_VK_CBDISCARD=0: off. */
static int g_cb_discard = -1;
static void cb_kept_discard(uint64_t addr, uint64_t size) {
    if (g_cb_discard < 0) g_cb_discard = !(getenv("WT_VK_CBDISCARD") && !atoi(getenv("WT_VK_CBDISCARD")));
    if (!g_cb_discard || !g_cb_nkept || addr >= g_kept_hi || addr + size <= g_kept_lo) return;
    for (int n = cb_kept_from(addr, size); n < g_kept_n && g_kept_key[n] < addr + size && g_cb_nkept; n++) {      /* the kept and landing buffers as at the batch start (the set only shrinks) */
        int i = g_kept_idx[n];
        CB *c = &g_cb[i];
        if (c->state < 3 || c->addr < addr || c->addr + c->size > addr + size) continue;
        if (g_ngcp) gcp_src_changes(c);
        uint64_t busy = c->touch ? R.serial + 2 : c->kserial;      /* touch: a draw of this batch names it; a landing's copy (state 4) still reads it */
        if (c->state == 4 && c->lserial > busy) busy = c->lserial;
        cg_unguard(i);
        c->state = 0; c->stale = c->dirty = 0; c->touch = c->read = c->rb_dirty = 0; c->busy = busy; g_ck_discarded++;
        cbrb_discard(c->addr, c->size); cb_pub_clear(i);
        if (--g_cb_nkept == 0) { g_kept_lo = ~0ull; g_kept_hi = 0; }
    }
}
static void cb_kept_range_nopf(uint64_t addr, uint64_t size, int cause) {
    int ncopy = 0, need4 = 0, from = cb_kept_from(addr, size);
    for (int n = from; n < g_kept_n && g_kept_key[n] < addr + size && g_cb_nkept; n++) {
        CB *c = &g_cb[g_kept_idx[n]];
        if (c->state < 3 || !(addr < c->addr + c->size && c->addr < addr + size)) continue;
        cb_pf_hit(addr, size, "cb_kept_range");
        if (c->state == 4) { need4 = 1; continue; }
        if ((c->dirty || c->stale) && cb_slow_cpu_read(c)) {
            cb_stg_ensure(c);
            if (!ncopy) { pass_end(); cmd_begin(); cb_copy_barrier_pre(); }
            VkBufferCopy r = {0, 0, c->size};
            vkCmdCopyBuffer(R.cmd, c->buf, c->stg, 1, &r);
            c->state = 4; c->lserial = R.serial + 1;
            g_ck_async++; ncopy++;
        } else cb_kept_land(c, cause);
    }
    if (!ncopy && !need4) return;
    uint64_t qser = 0;
    if (ncopy) { cb_copy_barrier_post(); qser = R.serial + 1; }
    for (int n = from; n < g_kept_n && g_kept_key[n] < addr + size && g_cb_nkept; n++) {
        CB *c = &g_cb[g_kept_idx[n]];
        if (c->state != 4 || !(addr < c->addr + c->size && c->addr < addr + size)) continue;
        if (c->lserial != qser) cb_land_force(c, cause);
        else { cb_land_wait(c); g_ck_land[cause]++; cb_land_finish(c); }
    }
}
static void cb_kept_range(uint64_t addr, uint64_t size, int cause) {
    if (!g_cb_nkept || addr >= g_kept_hi || addr + size <= g_kept_lo || cb_pf_skip(addr, size)) return;
    cb_kept_range_nopf(addr, size, cause);
}
/* WT_VK_CBKEEP, the write check (WT_VK_CBWW=0: off). The whole pages inside the range are asked of the write watch
 * (a stamp newer than the one of the fill = the CPU wrote one of them); the bytes of the range on its first and last,
 * shared, page are compared with the snapshot of the fill (guest memory there is untouched by us since the fill). */
static int g_cb_ww = -1;
static uint64_t cb_ww_query(CB *k) {
    uintptr_t a = (uintptr_t)k->addr, e = a + (uintptr_t)k->size, lo = (a + 4095) & ~(uintptr_t)4095, hi = e & ~(uintptr_t)4095;
    if (g_cb_merge <= 0) return nvn_front_mem_newest((void *)a, (size_t)k->size);
    return hi > lo ? nvn_front_mem_newest((void *)lo, hi - lo) : 1;
}
static int cb_guest_wrote(CB *k) {
    uintptr_t a = (uintptr_t)k->addr, e = a + (uintptr_t)k->size, lo = (a + 4095) & ~(uintptr_t)4095, hi = e & ~(uintptr_t)4095;
    if (k->snap) {
        if (hi <= lo) return memcmp((void *)a, k->snap, (size_t)k->size) != 0;
        if (lo > a && memcmp((void *)a, k->snap, lo - a)) return 1;
        if (e > hi && memcmp((void *)hi, k->snap + (hi - a), e - hi)) return 1;
    }
    uint64_t nw = cb_ww_query(k);
    if (!nw) { g_ck_unwatched++; return 0; }
    return nw > k->ww;
}
static int cb_kept_wrote(CB *k) {                  /* [witchtime] asked once per batch, as buf_ref and indirect_src ask */
    if (k->wchk != g_cb_batch) { k->wchk = g_cb_batch; k->wrote = (uint8_t)(g_cb_ww > 0 && cb_guest_wrote(k)); }
    return k->wrote;
}
static void cb_kept_all(int cause) {
    int ncopy = 0, need4 = 0;
    for (int i = 0; i < g_cb_hi && g_cb_nkept; i++) {
        CB *c = &g_cb[i];
        if (c->state < 3) continue;
        if (c->state == 4) { need4 = 1; continue; }
        if ((c->dirty || c->stale) && cb_slow_cpu_read(c)) {
            cb_stg_ensure(c);
            if (!ncopy) { pass_end(); cmd_begin(); cb_copy_barrier_pre(); }
            VkBufferCopy r = {0, 0, c->size};
            vkCmdCopyBuffer(R.cmd, c->buf, c->stg, 1, &r);
            c->state = 4; c->lserial = R.serial + 1;
            g_ck_async++; ncopy++;
        } else cb_kept_land(c, cause);
    }
    if (!ncopy && !need4) return;
    uint64_t qser = 0;
    if (ncopy) { cb_copy_barrier_post(); qser = R.serial + 1; }
    for (int i = 0; i < g_cb_hi && g_cb_nkept; i++) {
        CB *c = &g_cb[i];
        if (c->state != 4) continue;
        if (c->lserial != qser) cb_land_force(c, cause);
        else { cb_land_wait(c); g_ck_land[cause]++; cb_land_finish(c); }
    }
}
static void cb_kept_age(void) {                    /* at the start of a batch */
    static int lim = -1;
    if (lim < 0) lim = getenv("WT_VK_CBAGE") && atoi(getenv("WT_VK_CBAGE")) > 0 ? atoi(getenv("WT_VK_CBAGE")) : 2;      /* batches a kept buffer may stay without a dispatch into it */
    if (g_cb_async < 0) g_cb_async = !(getenv("WT_VK_CBASYNC") && !atoi(getenv("WT_VK_CBASYNC")));
    cb_landing_poll();
    oq_poll();                                     /* [Recomps#1] */
    int ncopy = 0;
    for (int i = 0; i < g_cb_hi && g_cb_nkept; i++) {
        CB *c = &g_cb[i];
        if (c->state == 3 && c->touch) { c->touch = 0; c->read = 1; c->age = 0; c->kserial = R.serial + 1; continue; }      /* drawn from in the last batch: every command of that batch is in a submission up to this number; keep read=1 for cross-batch WAR */
        if (c->state != 3 || ++c->age <= lim) continue;
        if (!c->stale) {                           /* compute never wrote it: guest memory holds the same bytes: nothing to copy */
            cg_unguard(i);
            c->state = 0; c->dirty = c->rb_dirty = 0; c->busy = c->kserial; g_ck_dropped++;
            cbrb_discard(c->addr, c->size); cb_pub_clear(i);
            if (--g_cb_nkept == 0) { g_kept_lo = ~0ull; g_kept_hi = 0; }
        } else if (g_cb_async) {
            g_ck_land[0]++;
            cb_stg_ensure(c);
            if (!ncopy) { pass_end(); cmd_begin(); cb_copy_barrier_pre(); }
            VkBufferCopy r = {0, 0, c->size};
            vkCmdCopyBuffer(R.cmd, c->buf, c->stg, 1, &r);
            c->state = 4; c->lserial = R.serial + 1;
            g_ck_async++; ncopy++;
        } else cb_kept_land(c, 0);
    }
    if (ncopy) cb_copy_barrier_post();
}
/* [Recomps#1] counter reports of finished command buffers land now (the GPU has written them); never waits */
static void oq_poll(void) {
    int any = 0;
    for (int i = 0; i < NSLOT; i++) if ((g_oq_nev[i] || g_lr_nev[i] || g_cbrb_nev[i]) && R.slot[i].pending) any = 1;      /* finding 118 / issue 440: texel & compute read-backs too */
    if (any) for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && slot_done(&R.slot[i])) slot_wait(&R.slot[i]);
}
static void cb_poll(void) {                        /* pending CBs whose submission has finished are copied back; never waits */
    oq_poll();
    if (g_cb_pending) {
        if (R.done < g_cb_serial) for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && slot_done(&R.slot[i])) slot_wait(&R.slot[i]);
        if (R.done >= g_cb_serial) cb_land(0);
    }
    gcp_settle_done();                             /* [witchtime] also with nothing pending: a fence wait that waited (vk_sync_wait) answers with the GPU copies settled */
}
/* [Recomps#1] the host clock in ns, the timestamp nvn_gl.c's now_ns() writes for counter reports */
static uint64_t vk_now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)(t.QuadPart / f.QuadPart) * 1000000000ull + (uint64_t)(t.QuadPart % f.QuadPart) * 1000000000ull / (uint64_t)f.QuadPart;
}
static void cb_sync(void) {                        /* guest memory must hold what compute wrote, now */
    int mid = g_cb_live != 0;
    if (!g_cb_live && !g_cb_pending) return;
    if (g_cb_live) { g_cb_serial = cmd_submit(NULL, NULL); R.cb_syncs++; }
    if (R.done < g_cb_serial) {
        LARGE_INTEGER t0, t1;
        if (drawlog_on()) printf("DLG f%lld cb_sync WAIT for %llu (done %llu, live %d, pending %d) from %p\n", nvn_front_frame_next(), (unsigned long long)g_cb_serial, (unsigned long long)R.done, g_cb_live, g_cb_pending, __builtin_return_address(0));
        QueryPerformanceCounter(&t0);
        for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= g_cb_serial) slot_wait(&R.slot[i]);
        if (R.done < g_cb_serial) R.done = g_cb_serial;
        QueryPerformanceCounter(&t1);
        R.cb_waits++; R.cb_wait_ticks += t1.QuadPart - t0.QuadPart;
    }
    cb_land(mid);
}
/* [witchtime] the entries made live (state 1) in this batch, in order; an entry that left state 1 since is skipped where the list
 * is read. buf_ref asks cb_inside / cb_overlap for about 15,000 ranges a frame in Tokyo, and the walk up to g_cb_hi (several
 * hundred entries once the table holds kept buffers) was the largest part of buf_ref; live entries are a few dozen. Live
 * entries do not overlap (cb_new lands an overlapping one first), so the order does not change what is found. */
/* #156: the first place in the list whose key is addr or more. A buffer that holds or overlaps [addr, addr + size) starts
 * above addr - g_live_max and below addr + size: the walks look only there (the rides have 600 live buffers, and a walk
 * of them all for each range that passes the page filter was a fifth of the render thread). An entry whose slot was
 * taken again keeps its old key; the walks test the buffer's own fields, as before, so it can only cost a compare. */
static int cb_live_from(uint64_t addr) {
    int lo = 0, hi = g_live_n;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_live_key[m] < addr) lo = m + 1; else hi = m; }
    return lo;
}
static int cb_live_upper(uint64_t addr) {
    int lo = 0, hi = g_live_n;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_live_key[m] <= addr) lo = m + 1; else hi = m; }
    return lo;
}
static void cb_live_add(CB *c) {
    if (g_live_n == CB_N) {                        /* full of entries that left state 1: keep the live ones */
        int n = 0;
        for (int i = 0; i < g_live_n; i++) if (g_cb[g_live_idx[i]].state == 1) { g_live_idx[n] = g_live_idx[i]; g_live_end[n] = g_live_end[i]; g_live_key[n++] = g_live_key[i]; }
        g_live_n = n;
        g_live_disjoint = 1;
        for (int i = 1; i < g_live_n; i++) if (g_live_end[i - 1] > g_live_key[i]) g_live_disjoint = 0;
    }
    if (!g_live_n) { g_live_max = 0; g_live_disjoint = 1; }
    int at = cb_live_from(c->addr);
    memmove(&g_live_idx[at + 1], &g_live_idx[at], (size_t)(g_live_n - at) * sizeof g_live_idx[0]);
    memmove(&g_live_key[at + 1], &g_live_key[at], (size_t)(g_live_n - at) * sizeof g_live_key[0]);
    memmove(&g_live_end[at + 1], &g_live_end[at], (size_t)(g_live_n - at) * sizeof g_live_end[0]);
    g_live_idx[at] = (int)(c - g_cb); g_live_key[at] = c->addr; g_live_end[at] = c->addr + c->size; g_live_n++;
    if (c->size > g_live_max) g_live_max = c->size;
    if ((at > 0 && g_live_end[at - 1] > g_live_key[at]) || (at + 1 < g_live_n && g_live_end[at] > g_live_key[at + 1])) g_live_disjoint = 0;
    cb_pf_set(c->addr, c->size);
}
static void cb_batch_end(void) {
    if (!g_cb_live) return;
    g_cb_serial = cmd_submit(NULL, NULL);
    for (int n = 0; n < g_live_n; n++) { CB *c = &g_cb[g_live_idx[n]]; if (c->state == 1) { c->state = 2; c->kserial = g_cb_serial; c->touch = 0; if (!c->wserial || c->wserial > g_cb_serial) c->wserial = g_cb_serial; } }
    g_live_n = 0; g_live_disjoint = 1;
    g_cb_pending = g_cb_live; g_cb_live = 0; g_live_lo = ~0ull; g_live_hi = 0;
}
/* g_cb_hi = one past the highest entry cb_new has ever handed out (it never goes down): the walks for kept buffers stop
 * there. The searches for live ones read g_live_idx (above). */
static CB *cb_inside(uint64_t addr, uint64_t size) {
    static CB *last;                               /* #156: the indirect draws of a pass read their counts from one buffer */
    int hit = last && last->state == 1 && addr >= last->addr && addr + size <= last->addr + last->size;
    if (hit && g_cb_pf_mode != 2) return last;
    if (g_cb_pf_mode == 2) {                       /* test: the whole list finds a holder when, and only when, the walk below does */
        static int said; int all = 0, walk = 0;
        for (int n = 0; n < g_live_n; n++) { CB *c = &g_cb[g_live_idx[n]]; if (c->state == 1 && addr >= c->addr && addr + size <= c->addr + c->size) all = 1; }
        if (g_live_disjoint) {
            int n = cb_live_upper(addr) - 1;
            if (n >= 0 && g_live_end[n] >= addr + size) { CB *c = &g_cb[g_live_idx[n]]; if (c->state == 1 && addr >= c->addr && addr + size <= c->addr + c->size) walk = 1; }
        } else {
            for (int n = cb_live_from(addr > g_live_max ? addr - g_live_max : 0); n < g_live_n && g_live_key[n] <= addr; n++) { CB *c = &g_cb[g_live_idx[n]]; if (g_live_end[n] >= addr + size && c->state == 1 && addr >= c->addr && addr + size <= c->addr + c->size) walk = 1; }
        }
        if (all != walk && !said++) printf("nvn_vk_cbpf: FAILED: cb_inside: range %llx +%llx: the sorted walk says %d, the whole list %d\n", (unsigned long long)addr, (unsigned long long)size, walk, all);
    }
    if (cb_pf_skip(addr, size)) return NULL;
    if (g_live_disjoint) {
        int n = cb_live_upper(addr) - 1;
        if (n >= 0 && g_live_end[n] >= addr + size) {
            CB *c = &g_cb[g_live_idx[n]];
            if (c->state == 1 && addr >= c->addr && addr + size <= c->addr + c->size) {
                cb_pf_hit(addr, size, "cb_inside");
                if (hit && c != last) { static int said; if (!said++) printf("nvn_vk_cbpf: FAILED: cb_inside: range %llx +%llx is in two live buffers\n", (unsigned long long)addr, (unsigned long long)size); }
                return last = c;
            }
        }
        return NULL;
    }
    for (int n = cb_live_from(addr > g_live_max ? addr - g_live_max : 0); n < g_live_n && g_live_key[n] <= addr; n++) {      /* #257: a buffer that holds the range starts at or below it */
        if (g_live_end[n] < addr + size) continue;      /* an entry keeps the extent it was added with (cb_live_from) */
        CB *c = &g_cb[g_live_idx[n]];
        if (c->state != 1 || addr < c->addr || addr + size > c->addr + c->size) continue;
        cb_pf_hit(addr, size, "cb_inside");
        if (hit && c != last) { static int said; if (!said++) printf("nvn_vk_cbpf: FAILED: cb_inside: range %llx +%llx is in two live buffers\n", (unsigned long long)addr, (unsigned long long)size); }
        return last = c;
    }
    return NULL;
}
static void cb_live_check(uint64_t addr, uint64_t size, int found, const char *who) {      /* WT_VK_CBPF=2 (test): the walk of the whole list finds the same */
    static int said;
    int all = 0;
    for (int n = 0; n < g_live_n; n++) { CB *c = &g_cb[g_live_idx[n]]; if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) all = 1; }
    if (all != found && !said++) printf("nvn_vk_cbpf: FAILED: %s: range %llx +%llx: the sorted walk says %d, the whole list %d\n", who, (unsigned long long)addr, (unsigned long long)size, found, all);
}
static int cb_overlap(uint64_t addr, uint64_t size) {
    if (g_cb_pf_mode == 2) {
        int f = 0;
        if (g_live_disjoint) {
            int hi = cb_live_upper(addr);
            if (hi > 0 && g_live_end[hi - 1] > addr) { CB *c = &g_cb[g_live_idx[hi - 1]]; if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) f = 1; }
            if (!f && hi < g_live_n && g_live_key[hi] < addr + size) { CB *c = &g_cb[g_live_idx[hi]]; if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) f = 1; }
        } else {
            for (int n = cb_live_from(addr > g_live_max ? addr - g_live_max : 0); n < g_live_n && g_live_key[n] < addr + size; n++) { CB *c = &g_cb[g_live_idx[n]]; if (g_live_end[n] > addr && c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) f = 1; }
        }
        cb_live_check(addr, size, f, "cb_overlap");
    }
    if (cb_pf_skip(addr, size)) return 0;
    if (g_live_disjoint) {
        int hi = cb_live_upper(addr);
        if (hi > 0 && g_live_end[hi - 1] > addr) { CB *c = &g_cb[g_live_idx[hi - 1]]; if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) { cb_pf_hit(addr, size, "cb_overlap"); return 1; } }
        if (hi < g_live_n && g_live_key[hi] < addr + size) { CB *c = &g_cb[g_live_idx[hi]]; if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) { cb_pf_hit(addr, size, "cb_overlap"); return 1; } }
        return 0;
    }
    for (int n = cb_live_from(addr > g_live_max ? addr - g_live_max : 0); n < g_live_n && g_live_key[n] < addr + size; n++) { if (g_live_end[n] <= addr) continue; CB *c = &g_cb[g_live_idx[n]]; if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) { cb_pf_hit(addr, size, "cb_overlap"); return 1; } }
    return 0;
}
/* [witchtime] 1 = the range overlaps a compute buffer of this batch (state 1) or one the GPU may still write from the batch
 * before (state 2): guest memory there is not what compute made yet (cb_sync). Kept buffers (state 3, 4): cb_kept_range. */
static int cb_sync_needed(uint64_t addr, uint64_t size) {
    if (g_cb_live && cb_overlap(addr, size)) return 1;
    if (g_cb_pending)
        for (int i = 0; i < g_cb_hi; i++) if (g_cb[i].state == 2 && addr < g_cb[i].addr + g_cb[i].size && g_cb[i].addr < addr + size) return 1;
    return 0;
}
/* [witchtime] guest memory the CPU is about to read (indirect draw / dispatch records) holds what compute wrote into it */
static void cpu_read_sync(uint64_t addr, uint64_t size) {
    if (g_ngcp) gcp_touch(addr, size);
    if (g_cb_live && cb_overlap(addr, size)) cb_sync();
    if (g_cb_nkept) cb_kept_range(addr, size, 3);
}
/* [issue 440] Compute buffers the game reads on the CPU via nvnBufferInvalidateMappedRange / nvnMemoryPoolInvalidateMappedRange.
 * Under WT_VK_CBKEEP=1, a buffer written every frame and never read by a GPU draw stays kept on the GPU indefinitely, so the
 * CPU reads stale memory (e.g. Bayonetta 3's EffectOutputAliveCounter 512-byte buffer, killing world-transition particles
 * right after the swap). The first invalidate of a small active compute buffer lands synchronously and registers its range;
 * afterwards, cmd_submit copies dirty registered buffers into host-cached staging and slot_wait merges them into guest
 * memory and snap before advancing R.done, with zero per-frame render-thread stalls. */
static int cbrb_auto_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("WT_VK_CBRB") && !atoi(getenv("WT_VK_CBRB")));
    return on;
}
static void cb_pub_set(int idx, uint64_t addr, uint64_t size) {
    AcquireSRWLockExclusive(&g_cbrb_lock);
    g_cb_pub[idx].addr = addr; g_cb_pub[idx].size = size;
    if (idx + 1 > g_cb_pub_hi) g_cb_pub_hi = idx + 1;
    ReleaseSRWLockExclusive(&g_cbrb_lock);
}
static void cb_pub_clear(int idx) {
    AcquireSRWLockExclusive(&g_cbrb_lock);
    g_cb_pub[idx].addr = 0; g_cb_pub[idx].size = 0;
    ReleaseSRWLockExclusive(&g_cbrb_lock);
}
static void gcp_pub_sync(void) {
    AcquireSRWLockExclusive(&g_cbrb_lock);
    for (int i = 0; i < g_ngcp; i++) { g_gcp_pub[i].dst = g_gcp[i].dst; g_gcp_pub[i].size = g_gcp[i].size; }
    g_gcp_pub_n = g_ngcp;
    ReleaseSRWLockExclusive(&g_cbrb_lock);
}
static int cbrb_overlaps(uint64_t addr, uint64_t size) {
    if (!__atomic_load_n(&g_cbrb_nranges, __ATOMIC_RELAXED)) return 0;
    int hit = 0;
    AcquireSRWLockShared(&g_cbrb_lock);
    for (int i = 0; i < g_cbrb_nranges; i++)
        if (addr < g_cbrb_ranges[i].addr + g_cbrb_ranges[i].size && g_cbrb_ranges[i].addr < addr + size) { hit = 1; break; }
    ReleaseSRWLockShared(&g_cbrb_lock);
    return hit;
}
static void cbrb_register(uint64_t addr, uint64_t size) {
    int added = 0;
    AcquireSRWLockExclusive(&g_cbrb_lock);
    int covered = 0;
    for (int i = 0; i < g_cbrb_nranges; i++)
        if (addr >= g_cbrb_ranges[i].addr && addr + size <= g_cbrb_ranges[i].addr + g_cbrb_ranges[i].size) { covered = 1; break; }
    if (!covered && g_cbrb_nranges < CBRB_MAX) {
        g_cbrb_ranges[g_cbrb_nranges].addr = addr;
        g_cbrb_ranges[g_cbrb_nranges].size = size;
        g_cbrb_nranges++;
        g_cbrb_reg_total++;
        added = 1;
    }
    ReleaseSRWLockExclusive(&g_cbrb_lock);
    if (added) printf("nvn_vk_cbkeep: registered CPU-readback compute range %llx+%llx (InvalidateMappedRange)\n",
                      (unsigned long long)addr, (unsigned long long)size);
}
void nvn_vk_cb_rb_drop(uint64_t addr, uint64_t size) {      /* any thread: buffer/pool finalized */
    if (!size || !__atomic_load_n(&g_cbrb_nranges, __ATOMIC_RELAXED)) return;
    AcquireSRWLockExclusive(&g_cbrb_lock);
    int out = 0;
    for (int i = 0; i < g_cbrb_nranges; i++) {
        if (addr < g_cbrb_ranges[i].addr + g_cbrb_ranges[i].size && g_cbrb_ranges[i].addr < addr + size) continue;
        g_cbrb_ranges[out++] = g_cbrb_ranges[i];
    }
    g_cbrb_nranges = out;
    ReleaseSRWLockExclusive(&g_cbrb_lock);
}
static void cbrb_discard(uint64_t addr, uint64_t size) {
    for (int si = 0; si < NSLOT; si++)
        for (int i = 0; i < g_cbrb_nev[si]; i++) {
            CbRbEv *e = &g_cbrb_ev[si][i];
            if (e->addr && addr < e->addr + e->size && e->addr < addr + size) e->addr = 0;
        }
}
int nvn_vk_cb_invalidate_needed(uint64_t addr, uint64_t size) {      /* guest thread: lock-safe fast filter */
    if (*(volatile int *)&g_cb_keep <= 0 || !size) return 0;
    if (size > ~0ull - addr) size = ~0ull - addr;
    int need = 0;
    AcquireSRWLockShared(&g_cbrb_lock);
    for (int i = 0; i < g_gcp_pub_n; i++)
        if (addr < g_gcp_pub[i].dst + g_gcp_pub[i].size && g_gcp_pub[i].dst < addr + size) { need = 1; goto out; }
    for (int i = 0; i < g_cb_pub_hi; i++) {
        uint64_t c0 = g_cb_pub[i].addr, cs = g_cb_pub[i].size;
        if (!cs || !(addr < c0 + cs && c0 < addr + size)) continue;
        int covered = 0;
        for (int k = 0; k < g_cbrb_nranges; k++)
            if (c0 >= g_cbrb_ranges[k].addr && c0 + cs <= g_cbrb_ranges[k].addr + g_cbrb_ranges[k].size) { covered = 1; break; }
        if (!covered) { need = 1; goto out; }
    }
out:
    ReleaseSRWLockShared(&g_cbrb_lock);
    return need;
}
static void cbrb_flush_cmd(void) {
    if (!__atomic_load_n(&g_cbrb_nranges, __ATOMIC_RELAXED) || !g_cb_live) return;
    int si = R.cur, ncopy = 0;
    for (int n = 0; n < g_live_n; n++) {
        CB *c = &g_cb[g_live_idx[n]];
        if (c->state != 1 || !c->rb_dirty) continue;
        c->rb_dirty = 0;
        if (c->size > CBRB_AUTO_LIMIT || g_cbrb_nev[si] >= CBRB_EV_MAX) { nvn_vk_cb_rb_drop(c->addr, c->size); continue; }
        CbRbEv *e = &g_cbrb_ev[si][g_cbrb_nev[si]];
        int k;
        for (k = 0; k < g_cbrb_nfree && g_cbrb_free[k].cap < c->size; k++) {}
        if (k < g_cbrb_nfree) {
            e->buf = g_cbrb_free[k].buf; e->mem = g_cbrb_free[k].mem; e->cap = g_cbrb_free[k].cap;
            g_cbrb_free[k] = g_cbrb_free[--g_cbrb_nfree];
        } else {
            VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            VkMemoryRequirements rq;
            e->cap = (c->size + 4095) & ~(uint64_t)4095;
            bi.size = e->cap; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            VKC(vkCreateBuffer(V.device, &bi, NULL, &e->buf));
            vkGetBufferMemoryRequirements(V.device, e->buf, &rq);
            VkFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
            int found = 0;
            for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++) if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & want) == want) found = 1;
            if (!found) want &= ~(VkFlags)VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
            e->mem = vmem_alloc(rq, want, 2);
            VKC(vkBindBufferMemory(V.device, e->buf, e->mem.mem, e->mem.off));
        }
        if (!ncopy) cb_copy_barrier_pre();
        VkBufferCopy r = {0, 0, c->size};
        vkCmdCopyBuffer(R.cmd, c->buf, e->buf, 1, &r);
        e->cb = c; e->addr = c->addr; e->size = c->size;
        g_cbrb_nev[si]++; g_cbrb_recorded++; ncopy++;
    }
    if (ncopy) cb_copy_barrier_post();
}
static void cbrb_land(int si) {
    if (!g_cbrb_nev[si]) return;
    for (int i = 0; i < g_cbrb_nev[si]; i++) {
        CbRbEv *e = &g_cbrb_ev[si][i];
        CB *c = e->cb;
        if (e->addr && c && c->state >= 1 && c->addr == e->addr && c->size == e->size) {
            const uint8_t *src = (const uint8_t *)e->mem.map;
            if (g_cb_keep == 2) cg_unguard((int)(c - g_cb));
            if (c->snap) {
                uint64_t *g = P(e->addr), *s = (uint64_t *)c->snap;
                const uint64_t *m = (const uint64_t *)src;
                size_t nw = (size_t)(e->size / 8), tail = (size_t)(e->size & 7);
                int cpu_wrote = 0, any_written = 0;
                for (size_t k = 0; k < nw; k++) {
                    uint64_t sv = s[k], mv = m[k];
                    if (g[k] == sv) { if (mv != sv) { g[k] = mv; s[k] = mv; any_written = 1; } }
                    else cpu_wrote = 1;
                }
                for (size_t b = nw * 8; b < nw * 8 + tail; b++) {
                    if (((uint8_t *)g)[b] == c->snap[b]) {
                        if (src[b] != c->snap[b]) { ((uint8_t *)g)[b] = src[b]; c->snap[b] = src[b]; any_written = 1; }
                    } else cpu_wrote = 1;
                }
                if (any_written && !cpu_wrote && g_cb_ww > 0) c->ww = cb_ww_query(c);
            } else {
                memcpy(P(e->addr), src, (size_t)e->size);
                if (g_cb_ww > 0) c->ww = cb_ww_query(c);
            }
            ring_inval_range(e->addr, e->size);
            g_cbrb_landed++; g_cbrb_bytes += (LONG64)e->size;
        }
        if (g_cbrb_nfree < 16) { g_cbrb_free[g_cbrb_nfree].buf = e->buf; g_cbrb_free[g_cbrb_nfree].mem = e->mem; g_cbrb_free[g_cbrb_nfree++].cap = e->cap; }
        else { vkDestroyBuffer(V.device, e->buf, NULL); vmem_free(e->mem); }
    }
    g_cbrb_nev[si] = 0;
}
static void vk_invalidate_range(void *arg) {
    InvalJob *j = arg;
    uint64_t addr = j->addr, size = j->size;
    if (!V.alive || !size) return;
    if (size > ~0ull - addr) size = ~0ull - addr;
    int hit_cb = 0;
    for (int i = 0; i < g_cb_hi; i++) {
        CB *c = &g_cb[i];
        if (!c->state || !(addr < c->addr + c->size && c->addr < addr + size)) continue;
        hit_cb = 1;
        if (c->size <= CBRB_AUTO_LIMIT && cbrb_auto_on()) cbrb_register(c->addr, c->size);
    }
    if (g_ngcp) gcp_touch(addr, size);
    if (hit_cb) {
        g_cbrb_syncs++;
        if (cb_sync_needed(addr, size)) cb_sync();
        if (g_cb_nkept) cb_kept_range(addr, size, 3);
    }
}
/* [witchtime] Where the CPU reads indirect draw / dispatch records. GPU-driven culling writes them with compute: a CB of this
 * batch that holds the whole range is read through its mapping once the GPU has run what is recorded so far (submit + wait:
 * about 0.3 ms), a kept CB through its mapping as it is; neither lands (landing every CB and streaming every range again
 * afterwards cost 515 ms a frame in chapter 1). Anything else: from guest memory once compute output there has landed. */
static uint64_t g_gpu_writes, g_gpu_writes_seen;   /* [witchtime] dispatches / storing draws recorded; the count at the last wait of indirect_src */
static const uint8_t *cb_read_block(CB *c, uint64_t off, uint64_t size) {      /* [witchtime] issue 286 / issue 257: one block read from uncached device memory (or a GPU copy into staging for pure DEVICE_LOCAL) */
    if (c->mem.map && !cb_slow_cpu_read(c)) return (const uint8_t *)c->mem.map + off;
    static uint8_t *buf[2]; static uint64_t cap[2]; static int turn;
    int s = turn ^= 1;                             /* two slots: OP_DRAW_INDIRECT can hold `rec` across a second call for `cnt` */
    if (cap[s] < size) { free(buf[s]); cap[s] = (size + 4095) & ~(uint64_t)4095; buf[s] = malloc((size_t)cap[s]); }
    if (c->mem.map) {
        memcpy(buf[s], (const uint8_t *)c->mem.map + off, (size_t)size);
        return buf[s];
    }
    cb_stg_ensure(c);
    pass_end(); cmd_begin(); cb_copy_barrier_pre();
    VkBufferCopy r = {off, 0, size};
    vkCmdCopyBuffer(R.cmd, c->buf, c->stg, 1, &r);
    cb_copy_barrier_post();
    uint64_t sr = cmd_submit(NULL, NULL);
    for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= sr) slot_wait(&R.slot[i]);
    if (R.done < sr) R.done = sr;
    R.cb_waits++; g_gpu_writes_seen = g_gpu_writes;
    memcpy(buf[s], c->stg_mem.map, (size_t)size);
    return buf[s];
}
static const uint8_t *indirect_src(uint64_t addr, uint64_t size) {
    CB *c = g_cb_live ? cb_inside(addr, size) : NULL;
    if (c && !c->mem.map) {
        if (drawlog_on()) printf("DLI f%lld src %llx+%llx live CB %llx+%llx, STAGE WAIT (serial %llu, done %llu)\n", nvn_front_frame_next(), (unsigned long long)addr, (unsigned long long)size, (unsigned long long)c->addr, (unsigned long long)c->size, (unsigned long long)R.serial, (unsigned long long)R.done);
        return cb_read_block(c, addr - c->addr, size);
    }
    if (c && c->mem.map && g_gpu_writes == g_gpu_writes_seen) { if (drawlog_on()) printf("DLI f%lld src %llx+%llx live CB %llx+%llx, no wait\n", nvn_front_frame_next(), (unsigned long long)addr, (unsigned long long)size, (unsigned long long)c->addr, (unsigned long long)c->size); return cb_read_block(c, addr - c->addr, size); }      /* nothing written since the last wait */
    if (c && c->mem.map) {
        if (drawlog_on()) printf("DLI f%lld src %llx+%llx live CB %llx+%llx, WAIT (serial %llu, done %llu)\n", nvn_front_frame_next(), (unsigned long long)addr, (unsigned long long)size, (unsigned long long)c->addr, (unsigned long long)c->size, (unsigned long long)R.serial, (unsigned long long)R.done);
        if (R.recording) {                         /* the shader writes are made visible to the host before the wait */
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            pass_end();
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        }
        uint64_t sr = cmd_submit(NULL, NULL);
        for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= sr) slot_wait(&R.slot[i]);
        if (R.done < sr) R.done = sr;
        R.cb_waits++; g_gpu_writes_seen = g_gpu_writes;
        return cb_read_block(c, addr - c->addr, size);
    }
    if (!c && g_cb_nkept && addr < g_kept_hi && addr + size > g_kept_lo && !cb_pf_skip(addr, size))
        for (int n = cb_kept_from(addr, size); n < g_kept_n && g_kept_key[n] < addr + size; n++) {
            CB *k = &g_cb[g_kept_idx[n]];
            if (k->state != 3 || addr < k->addr || addr + size > k->addr + k->size) continue;
            if (k->wchk != g_cb_batch) { k->wchk = g_cb_batch; k->wrote = (uint8_t)(g_cb_ww > 0 && cb_guest_wrote(k)); }
            if (k->wrote) break;
            if (drawlog_on()) printf("DLI f%lld src %llx+%llx kept CB %llx+%llx\n", nvn_front_frame_next(), (unsigned long long)addr, (unsigned long long)size, (unsigned long long)k->addr, (unsigned long long)k->size);
            if (k->mem.map) cb_kept_ready(k);
            return cb_read_block(k, addr - k->addr, size);
        }
    if (drawlog_on()) printf("DLI f%lld src %llx+%llx guest memory%s\n", nvn_front_frame_next(), (unsigned long long)addr, (unsigned long long)size, g_cb_live && cb_overlap(addr, size) ? " (overlaps a live CB: cb_sync)" : "");
    cpu_read_sync(addr, size);
    return P(addr);
}
/* [witchtime] issues 132, 133: B3 culls on the GPU. Each object is an indirect draw of at most one record kept in guest memory,
 * and a compute dispatch of the same batch writes its count (0 or 1) into a buffer the CPU cleared at the start of the frame.
 * Reading that count on the CPU (indirect_src) made the render thread wait for everything the GPU had queued, the previous
 * frame included: the replay and the GPU took turns. Now such a draw goes to the GPU whole: the records are copied into the
 * ring (the CPU knows them) and vkCmdDraw(Indexed)IndirectCount reads the count from the compute buffer itself; a culled
 * object costs its draw preparation instead of a wait. Records compute wrote stay on the CPU path. WT_VK_GPUCOUNT=0: off. */
#define GPUCOUNT_DEFAULT 1
static int g_gpucount = -1;
static int gce_init(void); static int gce_room(CB *pc, unsigned n); static int gce_add(CB *pc, uint64_t param, uint64_t roff, unsigned n, unsigned sz);
static LONG64 g_gc_calls, g_gc_draws, g_gc_fallback, g_gr_calls, g_gr_noext;
static int gpucount_on(void) {
    if (g_gpucount < 0) {
        const char *e = getenv("WT_VK_GPUCOUNT");
        /* [issue 55] Intel Windows igvk64.dll below 101.5000 (e.g. UHD 620 101.2127) hangs the GPU in
         * vkCmdDrawIndexedIndirectCount when battle frames batch many GPU-counted indirect draws.
         * [issue 332] Current drivers on integrated GPUs (UHD 11th gen 8086:9a78, 101.7092) lose the device about 2 s into
         * the scene after the first fight; of the old-driver switches only WT_VK_GPUCOUNT=0 stops it. */
        int want = e && e[0] ? atoi(e) : (D.intel_old || D.intel_igpu ? 0 : GPUCOUNT_DEFAULT);
        g_gpucount = want == 1 && vkCmdDrawIndexedIndirectCount_ && vkCmdDrawIndirectCount_ && D.f2.features.drawIndirectFirstInstance;
        if (want && !g_gpucount && D.f2.features.drawIndirectFirstInstance && gce_init()) g_gpucount = 2;      /* no drawIndirectCount (MoltenVK), or WT_VK_GPUCOUNT=2 */
        printf("nvn_vk: indirect draws whose count or records compute wrote: %s\n", g_gpucount == 2 ? "records read by the GPU (vkCmdDraw(Indexed)Indirect), a count applied by a compute pass before the command buffer (no drawIndirectCount, or WT_VK_GPUCOUNT=2)" : g_gpucount ? "read by the GPU (vkCmdDraw(Indexed)Indirect(Count))" : !want ? (e && e[0] ? "read on the CPU (WT_VK_GPUCOUNT=0)" : D.intel_old ? "read on the CPU (Intel Windows driver below 101.5000, issue 55; WT_VK_GPUCOUNT=1 enables it)" : "read on the CPU (Intel integrated Windows driver, issue 332; WT_VK_GPUCOUNT=1 enables it)") : "read on the CPU (the device lacks drawIndirectCount and what its stand-in needs: drawIndirectFirstInstance, VK_KHR_push_descriptor)");
    }
    return g_gpucount;
}
static CB *gpu_written_buffer(uint64_t addr, uint64_t size) {
    if (!gpucount_on() || !g_cb_live || g_gpu_writes == g_gpu_writes_seen) return NULL;
    CB *c = cb_inside(addr, size);
    return c && !((addr - c->addr) & 3) ? c : NULL;  /* Vulkan reads records and counts at offsets that are multiples of 4 */
}
static int gpu_written(uint64_t addr, uint64_t size) { return gpu_written_buffer(addr, size) != NULL; }
/* [witchtime] issues 120, 156: an indirect draw of up to n > 1 records the game wrote, with a count compute wrote (the title, cutscenes
 * and the demon rides have one a frame): the GPU reads the count as for n == 1, so the render thread no longer waits for the
 * GPU there (that wait put the whole GPU frame inside the replay: frame time = replay + GPU). The records past the count are never
 * drawn but their indices are bound, so each must lie inside the index buffer. WT_VK_GPUCOUNT_MULTI=0: off. */
static const uint8_t *indirect_src(uint64_t addr, uint64_t size); static int index_extent(uint64_t ib, uint64_t *size);
static int recs_bounded(uint64_t recs, unsigned n, unsigned stride, unsigned sz, unsigned elements, uint64_t ib, unsigned t) {
    static int on = -1;
    if (on < 0) on = getenv("WT_VK_GPUCOUNT_MULTI") ? atoi(getenv("WT_VK_GPUCOUNT_MULTI")) : 1;
    if (!on || !D.f2.features.multiDrawIndirect) return 0;      /* a maximum above 1 needs the feature */
    if (!elements) return 1;
    uint64_t ext = 0;
    if (!index_extent(ib, &ext)) return 0;
    const uint8_t *rec = indirect_src(recs, (uint64_t)(n - 1) * stride + sz);
    for (unsigned k = 0; k < n; k++) {
        uint32_t d[5]; memcpy(d, rec + (uint64_t)k * stride, sz);
        if (d[0] && d[1] && (((uint64_t)d[2] + d[0]) << t) > ext) return 0;
    }
    return 1;
}
/* The bound of an index buffer whose indices compute chooses: the NVN buffer the index address is in (nvn_stub.c), from it to
 * the buffer's end. A few addresses a frame; each answer is kept and checked against the buffer object (lock-free). */
int nvn_stub_buffer_of(uint64_t addr, uint64_t *key, uint64_t *base, uint64_t *size); int nvn_stub_buffer_still(uint64_t key, uint64_t base, uint64_t size);
static int index_extent(uint64_t ib, uint64_t *size) {
    static struct { uint64_t ib, key, base, size; } c[16];
    static int next;
    for (int i = 0; i < 16; i++)
        if (c[i].ib == ib && c[i].size && nvn_stub_buffer_still(c[i].key, c[i].base, c[i].size)) { *size = c[i].base + c[i].size - ib; return 1; }
    uint64_t key, base, sz;
    if (!nvn_stub_buffer_of(ib, &key, &base, &sz) || base + sz - ib > R.ring_size / 4) return 0;
    int i = next++ & 15;
    c[i].ib = ib; c[i].key = key; c[i].base = base; c[i].size = sz;
    *size = base + sz - ib;
    return 1;
}
/* [witchtime] TEST ONLY (with WT_VK_DRAWLOG): a storage range of a draw / dispatch and its first words as the GPU will see them */
static void drawlog_ssbo(const char *who, int k, Range r, int written) {
    CB *c = g_cb_live && r.addr ? cb_inside(r.addr, r.size) : NULL;
    const uint32_t *w = c && c->mem.map ? (const uint32_t *)((const uint8_t *)c->mem.map + (r.addr - c->addr)) : r.addr ? (const uint32_t *)P(r.addr) : NULL;
    printf("  %s s%d %llx+%llx%s%s", who, k, (unsigned long long)r.addr, (unsigned long long)r.size, written ? " W" : "", c ? " (live CB)" : "");
    if (w && r.size >= 16) printf(" = %08x %08x %08x %08x", w[0], w[1], w[2], w[3]);
    printf("\n");
}
static LONG64 g_cb_evicted;                       /* [witchtime] kept buffers landed early for want of a slot */
static CB *cb_new(uint64_t addr, uint64_t size) {
    CB *c = NULL, *empty = NULL, *victim = NULL;
    if (cb_keep_mode() && g_cb_nkept) {            /* WT_VK_CBKEEP: the buffer of the last dispatch into this very range, as the GPU left it */
        CB *found = NULL;
        if (g_kept_indexed) {
            int lo = 0, hi = g_kept_n;
            while (lo < hi) { int m = (lo + hi) / 2; if (g_kept_key[m] < addr) lo = m + 1; else hi = m; }
            for (int n = lo; n < g_kept_n && g_kept_key[n] == addr; n++) {
                CB *k = &g_cb[g_kept_idx[n]];
                if (k->state == 3 && k->addr == addr && k->size == size) { found = k; break; }
            }
        } else {
            for (int i = 0; i < g_cb_hi; i++) {
                CB *k = &g_cb[i];
                if (k->state == 3 && k->addr == addr && k->size == size) { found = k; break; }
            }
        }
        if (found) {
            if (g_cb_ww && cb_guest_wrote(found)) cb_kept_land(found, 4);      /* the game wrote into the range: merged back, then filled again below */
            else {
                if (g_ngcp) gcp_src_rewritten(found);      /* [witchtime] the GPU writes it again: copies from it keep their bytes (issue 156: on the GPU, no wait) */
                if (found->touch || found->kserial > R.done) found->read = 1;      /* [issue 398] earlier draws in this or a prior batch may still read found->buf */
                found->state = 1; found->dirty = 0; found->touch = 0; g_cb_live++; g_ck_hits++; cb_live_add(found);
                if (--g_cb_nkept == 0) { g_kept_lo = ~0ull; g_kept_hi = 0; }
                if (addr < g_live_lo) g_live_lo = addr;
                if (addr + size > g_live_hi) g_live_hi = addr + size;
                return found;
            }
        }
        cb_kept_range(addr, size, 2);
    }
    for (int pass = 0; pass < 2 && !c && !empty && !victim; pass++) {
        if (pass) {                                /* [witchtime] every slot holds a kept buffer (a fight of a later chapter: 660 ranges): the least
                                                    * recently used one not named in this batch lands, and its slot is taken once the GPU is past it */
            CB *old = NULL;
            for (int i = 0; i < g_cb_hi; i++) { CB *k = &g_cb[i]; if (k->state == 3 && !k->touch && (!old || k->kserial < old->kserial)) old = k; }
            if (!old) break;
            cb_kept_land(old, 2);
            g_cb_evicted++;
            if (old->busy > R.done) {
                for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && R.slot[i].serial <= old->busy) slot_wait(&R.slot[i]);
                if (old->busy > R.done) old->busy = R.done;      /* submitted and finished (the slots above), or never submitted */
            }
        }
        for (int i = 0; i < g_cb_hi && !c; i++) {
            CB *k = &g_cb[i];
            if (k->state || k->busy > R.done) continue;
            if (!k->buf) { if (!empty) empty = k; }
            else if (k->cap >= size && k->cap <= size * 2 + 4096) c = k;
            else if (!victim) victim = k;
        }
        if (!c && !empty && g_cb_hi < CB_N) empty = &g_cb[g_cb_hi];
    }
    if (!c) {
        c = empty ? empty : victim;
        if (!c) vkd_fail("more than 1024 storage buffers written by compute in one batch");
        if (c->buf) { vkDestroyBuffer(V.device, c->buf, NULL); vmem_free(c->mem); c->buf = NULL; }      /* free and not busy: nothing in flight names it */
        if (g_cb_cached < 0) {                     /* read back by the CPU: cached host memory when the device has it */
            g_cb_cached = 0;
            for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++) if ((D.mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) g_cb_cached = 1;
        }
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        VkMemoryRequirements rq;
        c->cap = (size + 4095) & ~(uint64_t)4095;
        bi.size = c->cap; bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VKC(vkCreateBuffer(V.device, &bi, NULL, &c->buf));
        vkGetBufferMemoryRequirements(V.device, c->buf, &rq);
        VkFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | (g_cb_cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0);
        int found = 0;
        for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++) if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & want) == want) found = 1;
        if (!found) want &= ~(VkFlags)VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        /* [issue 251] also the default on a discrete AMD GPU: the particle update (compute program #7835, a 192-byte record per
         * particle in an 18 MB buffer) took 16.5 ms in one dispatch on an RX 9070 XT (RADV) with the buffer in host memory, 0.16 ms
         * in device memory.
         * [witchtime] issue 286 / issue 257: default 1 on a discrete NVIDIA GPU: shader stores into host-cached memory cross
         * PCIe and stall NVIDIA's GPU and interrupt handler (~15 ms GPU/frame). With resizable BAR (>= 2 GB device-local
         * host-visible heap), buffers use that memory (g_cb_dl = 1); without resizable BAR (e.g. a 256 MB BAR), buffers use
         * pure DEVICE_LOCAL VRAM (g_cb_dl = 2) with GPU staging copies for fills and landings. Other GPUs keep host memory by
         * default; WT_VK_CBMEM=0 keeps host memory, =1 tries ReBAR then pure DEVICE_LOCAL, =2 forces pure DEVICE_LOCAL. */
        if (g_cb_dl < 0) {
            const char *e = getenv("WT_VK_CBMEM");
            int want_dl = e ? atoi(e) : ((V.props.vendorID == 0x10de || V.props.vendorID == 0x1002) && V.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
            int slow = !e && want_dl == 1 && bar_slow();
            if (slow) want_dl = 2;                 /* the CPU writes slowly into mapped video memory: staging copies instead */
            g_cb_dl = 0;
            if (want_dl == 1) {
                VkFlags dl = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
                for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
                    if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & dl) == dl && D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >= (2ull << 30)) {
                        g_cb_dl = 1;
                        printf("nvn_vk: compute buffers in device-local host-visible memory (type %u, heap %llu MB; %s)\n", i,
                               (unsigned long long)(D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >> 20),
                               e ? "WT_VK_CBMEM=1" : "default on a discrete NVIDIA or AMD GPU; WT_VK_CBMEM=0: host memory");
                        break;
                    }
            }
            if (!g_cb_dl && (want_dl == 1 || want_dl == 2)) {
                for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
                    if ((rq.memoryTypeBits >> i & 1) &&
                        (D.mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
                        g_cb_dl = 2;
                        printf("nvn_vk: compute buffers in device-local memory via staging copies (type %u, heap %llu MB; %s)\n", i,
                               (unsigned long long)(D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >> 20),
                               e ? (want_dl == 2 ? "WT_VK_CBMEM=2" : "WT_VK_CBMEM=1, no >= 2 GB BAR") : slow ? "the CPU writes slowly into mapped video memory (WT_VK_BARSLOW=0: in it); WT_VK_CBMEM=0: host memory" : "default on a discrete NVIDIA or AMD GPU without resizable BAR; WT_VK_CBMEM=0: host memory");
                        break;
                    }
                if (!g_cb_dl) printf("nvn_vk: compute buffers stay in host memory (no suitable device-local memory type; %s)\n",
                                     e ? "WT_VK_CBMEM" : "discrete NVIDIA or AMD default");
            } else if (e && !g_cb_dl) {
                printf("nvn_vk: compute buffers in host memory (WT_VK_CBMEM=%d)\n", want_dl);
            }
        }
        if (g_cb_dl == 1) {                        /* round 16: where the GPU writes and reads them without the bus (the CPU reads them only through staging) */
            VkFlags dl = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
                if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & dl) == dl && D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >= (2ull << 30)) { want = dl; break; }
        } else if (g_cb_dl == 2) {                 /* [witchtime] issue 257: pure DEVICE_LOCAL (keep non-device-local bits so vmem_alloc's VRAM-full fallback still works) */
            for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
                if ((rq.memoryTypeBits >> i & 1) &&
                    (D.mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
                    uint32_t keep = 0;
                    for (uint32_t j = 0; j < D.mp.memoryTypeCount; j++)
                        if ((rq.memoryTypeBits >> j & 1) && !(D.mp.memoryTypes[j].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) keep |= 1u << j;
                    rq.memoryTypeBits = (1u << i) | keep;
                    want = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
                    break;
                }
        }
        c->mem = vmem_alloc(rq, want, want & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? 3 : 2);
        VKC(vkBindBufferMemory(V.device, c->buf, c->mem.mem, c->mem.off));
        R.cb_made++;
    }
    c->addr = addr; c->size = size; c->state = 1; c->dirty = 0; c->touch = 0; c->read = 0; c->rb_dirty = 0; cb_live_add(c);
    cb_pub_set((int)(c - g_cb), addr, size);
    if (addr < g_live_lo) g_live_lo = addr;
    if (addr + size > g_live_hi) g_live_hi = addr + size;
    if ((int)(c - g_cb) + 1 > g_cb_hi) g_cb_hi = (int)(c - g_cb) + 1;
    if (g_cb_merge < 0) g_cb_merge = !(getenv("WT_VK_CBMERGE") && !atoi(getenv("WT_VK_CBMERGE")));
    if (g_cb_ww < 0) g_cb_ww = !(getenv("WT_VK_CBWW") && !atoi(getenv("WT_VK_CBWW")));
    if (g_ngcp) gcp_touch(addr, size);             /* [witchtime] a GPU copy into the range gets there first */
    if (g_cb_keep > 0 && g_cb_ww) c->ww = cb_ww_query(c);      /* BEFORE the copy: a write between this question and the copy is in the copy and is also seen at the next question (the buffer is then filled once more) */
    if (g_cb_merge) {                              /* the snapshot the copy-back is compared with (cb_land) */
        if (c->snap_cap < size) { free(c->snap); c->snap_cap = (size + 4095) & ~(uint64_t)4095; c->snap = malloc((size_t)c->snap_cap); }
        memcpy(c->snap, P(addr), (size_t)size);
        if (c->mem.map) memcpy(c->mem.map, c->snap, (size_t)size);
    } else if (c->mem.map) {
        memcpy(c->mem.map, P(addr), (size_t)size);
    }
    if (!c->mem.map) {                             /* [witchtime] issue 257: pure DEVICE_LOCAL fill through the buffer's host-cached staging buffer */
        cb_stg_ensure(c);
        memcpy(c->stg_mem.map, g_cb_merge ? c->snap : (const uint8_t *)P(addr), (size_t)size);
        pass_end(); cmd_begin();
        VkBufferCopy r = {0, 0, size};
        vkCmdCopyBuffer(R.cmd, c->stg, c->buf, 1, &r);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    c->stale = 0; g_ck_fills++; g_ck_fill_bytes += (LONG64)size;
    g_cb_live++;
    return c;
}
/* Where a command reads the guest range from: a CB of this batch that contains it, else the stream ring. align: the offset
 * alignment the use needs (storage descriptors), 1 = none. Returns 1 when a CB is bound. */
static int buf_ref(uint64_t addr, uint64_t size, uint64_t align, BufRef *b) {
    b->zero = 0; b->size = size;
    if (g_cb_pf_mode < 0) cb_pf_skip(addr, size);
    int pf = g_cb_pf_mode;                         /* WT_VK_CBPF: 0 off, 2 test: every range the filter passes is checked against the walks */
    if (pf && !cb_pf_any(addr, size)) {
        if (pf == 2) {
            static int said;
            for (int n = 0; n < g_live_n; n++) { CB *c = &g_cb[g_live_idx[n]]; if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size && !said++) printf("nvn_vk_cbpf: FAILED: range %llx +%llx is in live buffer %llx +%llx\n", (unsigned long long)addr, (unsigned long long)size, (unsigned long long)c->addr, (unsigned long long)c->size); }
            for (int n = 0; n < g_kept_n; n++) { CB *c = &g_cb[g_kept_idx[n]]; if (c->state >= 3 && addr < c->addr + c->size && c->addr < addr + size && !said++) printf("nvn_vk_cbpf: FAILED: range %llx +%llx is in kept buffer %llx +%llx\n", (unsigned long long)addr, (unsigned long long)size, (unsigned long long)c->addr, (unsigned long long)c->size); }
        }
        b->off = ring_put(addr, size); b->buf = R.ring_gpu;      /* in this order: a ring wrap submits */
        return 0;
    }
    if (g_cb_bound < 0) g_cb_bound = !(getenv("WT_VK_CBBOUND") && !atoi(getenv("WT_VK_CBBOUND")));      /* round 16, default 1 (=0: cb_inside / cb_overlap are asked for every range as before): a range outside the bounds of the live buffers cannot be inside or overlap one. Proof of the picture: run p16_h_bf5 (old path + this) = p16_d_bfd (this off), all pixels, three frames. NOTE for picture tests on battle_field: the picture has two forms that alternate with the PRESENTED frame number (17-19 % of the pixels, small differences): compare shots whose "saved at presented frame" numbers have the same parity. */
    if (g_cb_live && (!g_cb_bound || (addr < g_live_hi && addr + size > g_live_lo))) {
        if (g_live_disjoint && g_cb_pf_mode != 2) {
            int hi = cb_live_upper(addr);
            if (hi > 0 && g_live_end[hi - 1] > addr) {
                CB *c = &g_cb[g_live_idx[hi - 1]];
                if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) {
                    if (addr >= c->addr && addr + size <= c->addr + c->size && (addr - c->addr) % align == 0) { b->buf = c->buf; b->off = addr - c->addr; c->read = 1; return 1; }
                    cb_sync();
                    goto buf_ref_kept;
                }
            }
            if (hi < g_live_n && g_live_key[hi] < addr + size) {
                CB *c = &g_cb[g_live_idx[hi]];
                if (c->state == 1 && addr < c->addr + c->size && c->addr < addr + size) cb_sync();
            }
        } else {
            CB *c = cb_inside(addr, size);
            if (c && (addr - c->addr) % align == 0) { b->buf = c->buf; b->off = addr - c->addr; c->read = 1; return 1; }
            if (cb_overlap(addr, size)) cb_sync();
        }
    }
buf_ref_kept:
    if (g_cb_nkept && addr < g_kept_hi && addr + size > g_kept_lo) {
        /* WT_VK_CBKEEP: guest memory would be read. A kept buffer that CONTAINS the range holds exactly the bytes the old
         * path would have copied back and streamed (unless the game wrote into the range since: asked once per batch):
         * it is bound as it is (WT_VK_CBDRAW=0: it lands first and the range is streamed; landing reads device
         * memory, up to 19 ms: runs p16_e_bfe / p16t_bf_d; WT_VK_CBDRAWWAIT=1: waits for the writer before binding
         * directly, separating the wait from direct binding). Any other overlap: the buffer lands first. */
        static int on = -1, dwait = -1;
        if (on < 0) on = !(getenv("WT_VK_CBDRAW") && !atoi(getenv("WT_VK_CBDRAW")));
        if (dwait < 0) { const char *e = getenv("WT_VK_CBDRAWWAIT"); dwait = e && atoi(e) != 0; if (dwait) printf("nvn_vk: WT_VK_CBDRAWWAIT=1: waiting for kept compute buffer writers before direct draw bind\n"); }
        if (on) for (int n = cb_kept_from(addr, size); n < g_kept_n && g_kept_key[n] < addr + size; n++) {
            CB *k = &g_cb[g_kept_idx[n]];
            if (k->state != 3 || addr < k->addr || addr + size > k->addr + k->size || (addr - k->addr) % align) continue;
            if (k->wchk != g_cb_batch) { k->wchk = g_cb_batch; k->wrote = (uint8_t)(g_cb_ww > 0 && cb_guest_wrote(k)); }
            if (k->wrote) break;
            if (dwait) cb_kept_ready(k);
            b->buf = k->buf; b->off = addr - k->addr; k->touch = 1; k->read = 1; g_ck_drawn++;
            return 1;
        }
        cb_kept_range_nopf(addr, size, 1);
    }
    b->off = ring_put(addr, size); b->buf = R.ring_gpu;      /* in this order: a ring wrap submits */
    return 0;
}
/* ---------------------------------------------------------------- [Recomps#1] finding 140: vertex buffers kept on the GPU
 * A draw's vertex streams went into the stream ring once per batch (the ring's range cache lives for one batch): 25-36 MB a
 * frame in a fight, 98 % of it the same bytes as the copy before (meshes nobody changes), 1-2.8 ms of the render thread a
 * frame at 120 fps. Now a stream of at least WT_VK_VRC_MIN bytes (4096) whose pages nobody wrote for two frames gets a
 * buffer of its own in video memory, filled once by the GPU from the ring (in the slot's command buffer `up`, submitted just
 * before the one being recorded, with a barrier at its end), and draws read it there while none of its pages is written.
 * Whether a page was written is asked once per batch, where the ring would have copied the stream again: write-watch
 * (nvn_gl.c), one question per 4 MB region for all the buffers in it, and the stamps of a buffer's own pages only when its
 * region had a write. A written stream goes back to the ring (its buffer is freed once the GPU is done with it) until it is
 * calm again; memory that is not write-watched stays on the ring. A buffer not drawn for 600 frames is freed.
 * WT_VK_VRC=0: every stream from the ring as before; =2 (test): the kept buffers in the ring's own memory type, filled by
 * the CPU, the path taken when the CPU can map video memory (resizable BAR, integrated GPUs); WT_VK_VRC_MB: the most memory
 * kept (512). A stream that overlaps a compute buffer goes to buf_ref (vrc_cb_touch); not used for a draw tagged by WT_DRAWTAG. */
uint64_t nvn_front_mem_region(const void *p, size_t n, int ask); uint64_t nvn_front_mem_stamp(const void *p, size_t n); uint64_t nvn_front_mem_now(void);      /* nvn_gl.c */
int nvn_front_draw_tag(void);
typedef struct { uint64_t addr, size, stamp, busy; LONG64 seen, used; VkBuffer buf; VMem mem; uint32_t gen; uint8_t state; } VRes;
enum { VR_FREE, VR_WATCH, VR_KEPT, VR_RING };       /* VR_WATCH: from the ring, its pages watched; VR_KEPT: from its own buffer; VR_RING: not write-watched */
#define VRC_N 16384
#define VRC_REG 4096
static VRes *g_vrc;
static struct { uint64_t key; uint32_t gen; int each; } g_vreg[VRC_REG];      /* key: region + 1; each: Windows cannot be asked about the region as a whole (the edge of an allocation): its buffers ask for themselves */
static struct { VkBuffer buf; VMem mem; uint64_t busy; } *g_vgar;
static int g_vrc_on = -1, g_vrc_direct, g_vrc_n, g_vrc_kept, g_nvgar, g_vgar_cap;
static uint64_t g_vrc_min, g_vrc_cap, g_vrc_bytes;
static LONG64 g_vrc_frame = -1, g_vrc_next, g_vs[16];
/* g_vs: 0/1 streams from kept buffers / the bytes the ring would have copied for them, 2/3 from the ring (watched), 4/5 from the ring (below the minimum), 6/7 from the
 * ring (not write-watched), 8 regions asked, 9 buffers asked page by page, 10 found written, 11/12 buffers / bytes made,
 * 13 freed after a write, 14 freed unused, 15 refused (memory cap, full table) */
static void vrc_init(void) {
    const char *e = getenv("WT_VK_VRC");
    g_vrc_on = e ? atoi(e) : 1;
    e = getenv("WT_VK_VRC_MIN"); g_vrc_min = e ? strtoull(e, NULL, 10) : 4096;
    e = getenv("WT_VK_VRC_MB"); g_vrc_cap = (e ? strtoull(e, NULL, 10) : 512) << 20;
    if (g_vrc_on <= 0) { g_vrc_on = 0; printf("nvn_vk_vrc: vertex buffers kept on the GPU: OFF (WT_VK_VRC=0), every stream from the stream ring\n"); return; }
    g_vrc_direct = g_vrc_on == 2 || (D.mp.memoryTypes[g_blk[R.ring_mem.block]->type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    g_vrc = calloc(VRC_N, sizeof *g_vrc);
    printf("nvn_vk_vrc: vertex buffers kept on the GPU (finding 140): streams of %llu bytes and more, at most %llu MB, %s; WT_VK_VRC=0 = all from the stream ring\n",
           (unsigned long long)g_vrc_min, (unsigned long long)(g_vrc_cap >> 20), g_vrc_on == 2 ? "in the stream ring's memory type, filled by the CPU (WT_VK_VRC=2, a test)" :
           g_vrc_direct ? "in video memory the CPU can map (the stream ring's type), filled by the CPU" : "in video memory, filled by the GPU from the stream ring");
}
static VRes *vrc_find(uint64_t addr, uint64_t size) {      /* inserts a new key (VR_WATCH, never checked) */
    unsigned h = (unsigned)(((addr >> 4) ^ (size * 0x9E3779B1u)) * 2654435761u) >> 18;
    for (int probe = 0; probe < 32; probe++) {
        VRes *e = &g_vrc[(h + (unsigned)probe) & (VRC_N - 1)];
        if (e->state == VR_FREE) {
            if (g_vrc_n >= VRC_N * 3 / 4) return NULL;
            memset(e, 0, sizeof *e); e->addr = addr; e->size = size; e->state = VR_WATCH; e->seen = g_cur_frame; g_vrc_n++;
            if (addr < g_vrc_lo) g_vrc_lo = addr;
            if (addr + size > g_vrc_hi) g_vrc_hi = addr + size;
            return e;
        }
        if (e->addr == addr && e->size == size) return e;
    }
    return NULL;
}
static void vrc_drop(VRes *e) {                    /* the buffer is freed once the GPU no longer reads it (vrc_collect) */
    if (g_nvgar == g_vgar_cap) { g_vgar_cap = g_vgar_cap ? g_vgar_cap * 2 : 256; g_vgar = realloc(g_vgar, sizeof *g_vgar * (size_t)g_vgar_cap); }
    g_vgar[g_nvgar].buf = e->buf; g_vgar[g_nvgar].mem = e->mem; g_vgar[g_nvgar++].busy = e->busy;
    g_vrc_bytes -= e->size; g_vrc_kept--;
    e->buf = VK_NULL_HANDLE; e->state = VR_WATCH;
}
static void vrc_collect(void) {
    int n = 0;
    for (int i = 0; i < g_nvgar; i++) if (g_vgar[i].busy <= R.done) { vkDestroyBuffer(V.device, g_vgar[i].buf, NULL); vmem_free(g_vgar[i].mem); } else g_vgar[n++] = g_vgar[i];
    g_nvgar = n;
}
static void vrc_frame(void) {                      /* once a frame: frees; every 60 frames: buffers not drawn for 600 frames, the table */
    g_vrc_frame = g_cur_frame;
    if (g_nvgar) vrc_collect();
    if (g_cur_frame < g_vrc_next) return;
    g_vrc_next = g_cur_frame + 60;
    for (int i = 0; i < VRC_N; i++) if (g_vrc[i].state == VR_KEPT && g_cur_frame - g_vrc[i].used > 600) { vrc_drop(&g_vrc[i]); g_vs[14]++; }
    if (g_vrc_n > VRC_N / 2) {                     /* keys not used for 600 frames are forgotten */
        VRes *old = g_vrc;
        g_vrc = calloc(VRC_N, sizeof *g_vrc); g_vrc_n = 0; g_vrc_lo = ~0ull; g_vrc_hi = 0;
        for (int i = 0; i < VRC_N; i++) {
            VRes *o = &old[i], *e;
            if (o->state == VR_FREE || (o->state != VR_KEPT && g_cur_frame - o->used > 600)) continue;
            if ((e = vrc_find(o->addr, o->size))) *e = *o; else if (o->state == VR_KEPT) vrc_drop(o);
        }
        free(old);
    }
}
/* 1 = a page of the stream was written since its stamp, 0 = not, -1 = the memory is not write-watched */
static int vrc_written(VRes *e) {
    uint64_t lo = e->addr, hi = e->addr + e->size - 1;
    int pages = 0;
    for (uint64_t r = lo >> 22; r <= hi >> 22 && pages < 2; r++) {
        unsigned h = (unsigned)((r * 0x9E3779B97F4A7C15ull) >> 52), i = 0;
        int probe;
        for (probe = 0; probe < 64; probe++) {
            i = (h + (unsigned)probe) & (VRC_REG - 1);
            if (g_vreg[i].key == r + 1) break;
            if (!g_vreg[i].key) { g_vreg[i].key = r + 1; break; }
        }
        if (probe == 64 || g_vreg[i].each) { pages = 2; break; }
        if (g_vreg[i].gen != R.vrc_gen) {          /* the region's first question in this batch */
            g_vs[8]++;
            if (!nvn_front_mem_region((void *)(uintptr_t)(r << 22), (size_t)4 << 20, 1)) { g_vreg[i].each = 1; pages = 2; break; }
            g_vreg[i].gen = R.vrc_gen;
        }
        if (nvn_front_mem_region((void *)(uintptr_t)(r << 22), (size_t)4 << 20, 0) > e->stamp) pages = 1;      /* the table: also what other questions found since */
    }
    if (!pages) return 0;
    g_vs[9]++;
    if (pages == 2) { uint64_t s = nvn_front_mem_newest(P(e->addr), (size_t)e->size); return !s ? -1 : s > e->stamp; }
    return nvn_front_mem_stamp(P(e->addr), (size_t)e->size) > e->stamp;
}
static VkCommandBuffer up_cmd(void) {              /* the copies of the slot being recorded, submitted before its command buffer */
    if (!R.recording) cmd_begin();
    Slot *s = &R.slot[R.cur];
    if (!s->up_rec) {
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VKC(vkResetCommandBuffer(s->up, 0));
        VKC(vkBeginCommandBuffer(s->up, &bi));
        s->up_rec = 1;
    }
    return s->up;
}
/* [witchtime] macOS: MoltenVK has no drawIndirectCount (Metal has no such draw), so every frame of a fight the render thread
 * read B3's culling counts on the CPU: a submit and a wait for all the GPU had queued in the middle of the replay
 * (indirect_src; 2.4 ms of a 9 ms frame at frame_rate = 120 on an M5 Pro). The stand-in: the draw's records go into the ring
 * as for the real call and are drawn with vkCmdDraw(Indexed)Indirect; a request (the record's instance count word in the
 * ring, the count's word in the compute buffer, the record's number) is kept per command buffer, and one compute dispatch in
 * the command buffer submitted just before it (up_cmd) zeroes the instance count of every record at or past its count.
 * What writes a count must therefore be in an earlier command buffer: a count draw after a dispatch or a storing draw of
 * the same command buffer submits first (as the CPU read did, without its wait). One compute buffer per command buffer;
 * another one submits. WT_VK_GPUCOUNT=2 takes this path on a device that has the real call (to compare the two). */
#define GCE_MAX 8192
static struct { VkPipeline pipe; VkPipelineLayout pl; VkDescriptorSetLayout dl; VkBuffer req[NSLOT], cnt; VMem reqm[NSLOT]; int ok; } GE;
static LONG64 g_gce_flushes, g_gce_reqs, g_gce_splits;
static int gce_init(void) {
    static const char src[] =
        "#version 450\n"
        "layout(local_size_x = 64) in;\n"
        "layout(set = 0, binding = 0) buffer Ring { uint r[]; };\n"
        "layout(set = 0, binding = 1) readonly buffer Cnt { uint c[]; };\n"
        "layout(set = 0, binding = 2) readonly buffer Req { uint q[]; };\n"
        "layout(push_constant) uniform PC { uint n; };\n"
        "void main() {\n"
        "    uint i = gl_GlobalInvocationID.x;\n"
        "    if (i < n && c[q[3u * i + 1u]] <= q[3u * i + 2u]) r[q[3u * i]] = 0u;\n"
        "}\n";
    if (GE.ok) return GE.ok > 0;
    GE.ok = -1;
    if (!D.has_push) return 0;
    VkDescriptorSetLayoutBinding lb[3];
    for (uint32_t i = 0; i < 3; i++) { VkDescriptorSetLayoutBinding b = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; lb[i] = b; }
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = 3; li.pBindings = lb;
    VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &GE.dl));
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1; pli.pSetLayouts = &GE.dl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
    VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &GE.pl));
    uint64_t h;
    VkShaderModule mod = module_from_glsl(5, src, "the stand-in for drawIndirectCount", &h);
    if (!mod) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = mod; ci.stage.pName = "main"; ci.layout = GE.pl;
    VkResult r = vkCreateComputePipelines(V.device, g_pcache, 1, &ci, NULL, &GE.pipe);
    vkDestroyShaderModule(V.device, mod, NULL);
    if (r != VK_SUCCESS) return 0;
    for (int i = 0; i < NSLOT; i++) GE.req[i] = vbuf_new((uint64_t)GCE_MAX * 12, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &GE.reqm[i]);
    GE.ok = 1;
    return 1;
}
static int gce_room(CB *pc, unsigned n) { return !g_gce_n || (pc && GE.cnt == pc->buf && g_gce_n + (int)n <= GCE_MAX); }
static int gce_add(CB *pc, uint64_t param, uint64_t roff, unsigned n, unsigned sz) {      /* the draw of n records at roff in the ring takes its count from param; 0: it does not fit this command buffer */
    if (!R.recording || (g_gce_n && GE.cnt != pc->buf) || g_gce_n + (int)n > GCE_MAX || (roff & 3) || ((param - pc->addr) & 3)) { g_gce_splits++; return 0; }
    uint32_t *q = (uint32_t *)GE.reqm[R.cur].map + (size_t)g_gce_n * 3;
    for (unsigned k = 0; k < n; k++) { *q++ = (uint32_t)((roff + (uint64_t)k * sz + 4) >> 2); *q++ = (uint32_t)((param - pc->addr) >> 2); *q++ = k; }
    GE.cnt = pc->buf; g_gce_n += (int)n;
    return 1;
}
static void gce_flush(void) {                       /* cmd_submit: the requests of the command buffer that ends */
    VkCommandBuffer up = up_cmd();
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(up, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    VkDescriptorBufferInfo bi[3] = {{R.ring_gpu, 0, VK_WHOLE_SIZE}, {GE.cnt, 0, VK_WHOLE_SIZE}, {GE.req[R.cur], 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[3];
    for (uint32_t i = 0; i < 3; i++) { VkWriteDescriptorSet x = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstBinding = i; x.descriptorCount = 1; x.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; x.pBufferInfo = &bi[i]; w[i] = x; }
    uint32_t n = (uint32_t)g_gce_n;
    vkCmdBindPipeline(up, VK_PIPELINE_BIND_POINT_COMPUTE, GE.pipe);
    vkCmdPushDescriptorSetKHR(up, VK_PIPELINE_BIND_POINT_COMPUTE, GE.pl, 0, 3, w);
    vkCmdPushConstants(up, GE.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &n);
    vkCmdDispatch(up, (n + 63) / 64, 1, 1);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(up, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    g_gce_flushes++; g_gce_reqs += n; g_gce_n = 0;
}
static void vrc_fill(VRes *e) {
    if (g_vrc_bytes + e->size > g_vrc_cap) { g_vs[15]++; return; }
    uint64_t now = nvn_front_mem_now();            /* after the questions, before the copy: a page written from here on gets a newer stamp */
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryRequirements rq;
    VkFlags want = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    bi.size = e->size; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | (g_vrc_direct ? 0 : VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VKC(vkCreateBuffer(V.device, &bi, NULL, &e->buf));
    vkGetBufferMemoryRequirements(V.device, e->buf, &rq);
    if (g_vrc_direct) {
        uint32_t t = g_blk[R.ring_mem.block]->type;
        want = D.mp.memoryTypes[t].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (rq.memoryTypeBits >> t & 1) rq.memoryTypeBits = 1u << t;
    } else
        for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)      /* video memory the CPU cannot map (not the 256 MB window) */
            if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { rq.memoryTypeBits = 1u << i; break; }
    e->mem = vmem_alloc(rq, want, 4);
    VKC(vkBindBufferMemory(V.device, e->buf, e->mem.mem, e->mem.off));
    if (g_vrc_direct) memcpy(e->mem.map, P(e->addr), (size_t)e->size);
    else {
        uint64_t off = ring_raw_host(P(e->addr), e->size);      /* first: a ring wrap submits */
        VkBufferCopy c = {off, 0, e->size};
        vkCmdCopyBuffer(up_cmd(), R.ring, e->buf, 1, &c);
    }
    e->busy = R.serial + 1;                        /* the submission the copy goes with */
    e->stamp = now; e->state = VR_KEPT;
    g_vrc_bytes += e->size; g_vrc_kept++; g_vs[11]++; g_vs[12] += (LONG64)e->size;
}
static int vrc_use(void) {
    if (g_vrc_on < 0) vrc_init();
    return g_vrc_on > 0 && !nvn_front_draw_tag();
}
/* [witchtime] 1 = the range overlaps a compute buffer of this batch or a kept one: buf_ref decides (it binds, syncs or lands it).
 * Any other vertex stream is guest memory only the CPU wrote (a landing writes it like the game does: write-watched), so
 * the kept vertex buffers serve it also while compute buffers are live (B3 dispatches every frame: before, every stream
 * went through the ring then, about 64 MB a frame in Tokyo). */
static int vrc_cb_touch(uint64_t addr, uint64_t size) {
    for (int i = 0; i < g_ngcp; i++) if (gcp_hits(i, addr, size)) return 1;      /* [witchtime] a GPU copy goes there: the ring, patched */
    if (cb_pf_skip(addr, size)) return 0;
    if (g_cb_live && addr < g_live_hi && addr + size > g_live_lo && cb_overlap(addr, size)) return 1;
    if (g_cb_nkept && addr < g_kept_hi && addr + size > g_kept_lo)
        for (int n = cb_kept_from(addr, size); n < g_kept_n && g_kept_key[n] < addr + size; n++) {
            CB *k = &g_cb[g_kept_idx[n]];
            if (k->state >= 3 && addr < k->addr + k->size && k->addr < addr + size) { cb_pf_hit(addr, size, "vrc_cb_touch"); return 1; }
        }
        if (g_cb_pf_mode == 2) for (int n = 0; n < g_kept_n; n++) {      /* test: the whole list finds nothing either */
            CB *k = &g_cb[g_kept_idx[n]]; static int said;
            if (k->state >= 3 && addr < k->addr + k->size && k->addr < addr + size && !said++) printf("nvn_vk_cbpf: FAILED: vrc_cb_touch: range %llx +%llx is in a kept buffer the sorted walk missed\n", (unsigned long long)addr, (unsigned long long)size);
        }
    return 0;
}
/* The vertex stream [addr, addr + size) of a draw: its kept buffer, else the ring. Returns the kept entry (NULL: the ring). */
static VRes *vrc_ref(uint64_t addr, uint64_t size, BufRef *b) {
    int first = 0;
    if (g_vrc_frame != g_cur_frame) vrc_frame();
    VRes *e = size >= g_vrc_min ? vrc_find(addr, size) : NULL;
    if (!e) { if (size < g_vrc_min) { g_vs[4]++; g_vs[5] += (LONG64)size; } else g_vs[15]++; }
    else if (e->state == VR_RING) { e->used = g_cur_frame; e = NULL; g_vs[6]++; g_vs[7] += (LONG64)size; }
    else {
        e->used = g_cur_frame;
        first = e->gen != R.vrc_gen;
        if (first) {                               /* its first use in this batch, where the ring would copy it again */
            int w = vrc_written(e);
            e->gen = R.vrc_gen;
            if (w < 0) { if (e->state == VR_KEPT) vrc_drop(e); e->state = VR_RING; }
            else if (w) {
                if (e->stamp) g_vs[10]++;
                if (e->state == VR_KEPT) { vrc_drop(e); g_vs[13]++; }
                e->seen = g_cur_frame; e->stamp = nvn_front_mem_now();
            } else if (e->state == VR_WATCH && g_cur_frame - e->seen >= 2) vrc_fill(e);
        }
        if (e->state == VR_RING) { e = NULL; g_vs[6]++; g_vs[7] += (LONG64)size; }
        else if (e->state != VR_KEPT) { e = NULL; g_vs[2]++; g_vs[3] += (LONG64)size; }
    }
    b->zero = 0; b->size = size;
    if (!e) { b->off = ring_put(addr, size); b->buf = R.ring_gpu; return NULL; }
    b->off = 0; b->buf = e->buf;
    g_vs[0]++; if (first) g_vs[1] += (LONG64)size;      /* bytes: what the ring would have copied (once per batch) */
    return e;
}
static void compute_pipe_make(VStage *v);
/* [witchtime] the Vulkan format of a typed image qualifier (GL internal format, mx_translate.c img_qualifier) and its bytes per texel */
static VkFormat img_vkfmt(uint16_t gl, int *bytes) {
    static const struct { uint16_t gl; uint16_t vk; uint8_t b; } t[] = {
        {0x8814, VK_FORMAT_R32G32B32A32_SFLOAT, 16}, {0x881A, VK_FORMAT_R16G16B16A16_SFLOAT, 8}, {0x8230, VK_FORMAT_R32G32_SFLOAT, 8}, {0x822F, VK_FORMAT_R16G16_SFLOAT, 4},
        {0x8C3A, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4}, {0x822E, VK_FORMAT_R32_SFLOAT, 4}, {0x822D, VK_FORMAT_R16_SFLOAT, 2}, {0x805B, VK_FORMAT_R16G16B16A16_UNORM, 8},
        {0x8059, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4}, {0x8058, VK_FORMAT_R8G8B8A8_UNORM, 4}, {0x822C, VK_FORMAT_R16G16_UNORM, 4}, {0x822B, VK_FORMAT_R8G8_UNORM, 2},
        {0x822A, VK_FORMAT_R16_UNORM, 2}, {0x8229, VK_FORMAT_R8_UNORM, 1}, {0x8F97, VK_FORMAT_R8G8B8A8_SNORM, 4}, {0x8D70, VK_FORMAT_R32G32B32A32_UINT, 16},
        {0x8D76, VK_FORMAT_R16G16B16A16_UINT, 8}, {0x8D7C, VK_FORMAT_R8G8B8A8_UINT, 4}, {0x823C, VK_FORMAT_R32G32_UINT, 8}, {0x823A, VK_FORMAT_R16G16_UINT, 4},
        {0x8238, VK_FORMAT_R8G8_UINT, 2}, {0x8236, VK_FORMAT_R32_UINT, 4}, {0x8234, VK_FORMAT_R16_UINT, 2}, {0x8232, VK_FORMAT_R8_UINT, 1},
        {0x8D82, VK_FORMAT_R32G32B32A32_SINT, 16}, {0x8D88, VK_FORMAT_R16G16B16A16_SINT, 8}, {0x8D8E, VK_FORMAT_R8G8B8A8_SINT, 4}, {0x823B, VK_FORMAT_R32G32_SINT, 8},
        {0x8239, VK_FORMAT_R16G16_SINT, 4}, {0x8237, VK_FORMAT_R8G8_SINT, 2}, {0x8235, VK_FORMAT_R32_SINT, 4}, {0x8233, VK_FORMAT_R16_SINT, 2}, {0x8231, VK_FORMAT_R8_SINT, 1}};
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) if (t[k].gl == gl) { *bytes = t[k].b; return (VkFormat)t[k].vk; }
    *bytes = 0;
    return VK_FORMAT_UNDEFINED;
}
/* [witchtime] Storage image k of stage s (the handle nvnCommandBufferBindImage bound; it names a texture pool entry like a texture
 * handle): its view (one level, identity swizzle, the shader's typed format if it has one) goes into g_dtex as {view, no
 * sampler, GENERAL}. May end the pass (layout change). Returns 0 when it cannot be bound (logged, the draw / dispatch is left out). */
static int resolve_image(int s, VStage *v, int k) {
    static const int dimof[6] = {DIM_1D, -1, DIM_1DA, DIM_2D, DIM_2DA, DIM_3D};
    Tex *t = NULL;
    View view;
    memset(&view, 0, sizeof view);
    if (!(nvn_front_handle(R.tpool, NULL, R.nvn_img[s][k], &t, &view, NULL) & 1)) { nvn_vk_missing("a storage image whose handle names no texture (nvnCommandBufferBindImage)"); return 0; }
    VTex *vt = vt_get(t);
    if (vt && vt->rs && g_rs_nkeep < 256) {        /* [witchtime] a storage image stays at the game's size (g_rs_keep) */
        rs_demote(t);
        vt = vt_get(t);
    }
    if (vt && vt->gfmt) {                          /* [witchtime] from Moon River #152: as a storage image a target keeps the game's 8 bits */
        vt = rt16_demote(t, "the game binds it as a storage image");
        if (vt->gfmt) { nvn_vk_missing("a storage image access to a 16-bit target (color_depth = 16)"); return 0; }
    }
    if (s == 1 && R.ncol == 1 && R.col[0].tex && rs_keep_has(t)) {      /* [witchtime] issue 126: this draw's colour target is the same picture at twice the size (#5548: the depth of every pixel) */
        Tex *c = R.col[0].tex;
        if (c->b.format != t->b.format && c->b.width == 2 * t->b.width && c->b.height == 2 * t->b.height) { g_rs_fine_kept = t; g_rs_fine_full = c; }
    }
    int dim = v->img_type[k] < 6 ? dimof[v->img_type[k]] : -1, qb = 0;
    if (!vt || !vt->storage || dim < 0) { nvn_vk_missing("a storage image of a format, kind or sample count that cannot be a Vulkan storage image (or a buffer image)"); return 0; }
    EView e;
    eview_of(t, vt, &view, &e);
    e.nlvl = 1; e.swz[0] = 2; e.swz[1] = 3; e.swz[2] = 4; e.swz[3] = 5;
    if (dim == DIM_1D || dim == DIM_2D || dim == DIM_3D) e.nlay = 1;
    VkFormat qf = v->img_fmt[k] ? img_vkfmt(v->img_fmt[k], &qb) : VK_FORMAT_UNDEFINED;
    if (qf && qb != vt->bpb) { nvn_vk_missing("a typed storage image access whose texel size differs from the texture's"); return 0; }
    {   /* [witchtime] TEST ONLY: WT_VK_RTLOG=1: the storage images of each stage, once per (program, image size) */
        static int on = -1; static uint64_t seen[1024]; static int nseen;
        if (on < 0) on = getenv("WT_VK_RTLOG") != NULL;
        uint64_t key = (uint64_t)(R.prog[s] ? R.prog[s]->serial : 0) << 32 ^ (uint64_t)t->b.width << 16 ^ (uint64_t)t->b.height ^ (uint64_t)s << 60, q;
        for (q = 0; on && q < (uint64_t)nseen && seen[q] != key; q++) {}
        if (on && q == (uint64_t)nseen && nseen < 1024) { seen[nseen++] = key; printf("nvn_vk_rt: TEST: stage %d program #%d storage image %d: %dx%d format 0x%x -> %s\n", s, R.prog[s] ? R.prog[s]->serial : -1, k, t->b.width, t->b.height, t->b.format, vt->rs ? "SCALED" : "game size"); }
    }
    VkImageView iv = vt_view(vt, &e, dim, qf ? 2 + (int)qf : 0);
    vt_layout(vt, VK_IMAGE_LAYOUT_GENERAL);
    g_dtex[g_ndtex].view = iv; g_dtex[g_ndtex].smp = VK_NULL_HANDLE; g_dtex[g_ndtex].layout = VK_IMAGE_LAYOUT_GENERAL; g_ndtex++;
    return 1;
}
static void compute_dispatch_run(Prog *p, Stage *st, VStage *v, uint32_t gx, uint32_t gy, uint32_t gz);
static void compute_dispatch(uint32_t gx, uint32_t gy, uint32_t gz) {
    Prog *p = R.prog[5];
    static int nlog;
    R.dispatches++;
    if (!p) { if (nlog++ < 10) printf("nvn_vk: DispatchCompute with no compute program bound\n"); return; }
    Stage *st = &p->st[5];
    if (!st->code) { nvn_vk_missing("nvnCommandBufferDispatchCompute of a program that has no machine code (assembly text only)"); return; }
    uint32_t key[4] = {0, 0, R.tex_int[5], R.tex_sint[5]};
    VStage *v = vstage_get(p, 5, key, 0);
    if (!v) { nvn_vk_missing("nvnCommandBufferDispatchCompute: the compute stage could not be translated or compiled (the log names the program)"); return; }
    if (v->nsmp > 32) { nvn_vk_missing("a compute program with more than 32 samplers"); return; }
    if (!gx || !gy || !gz) return;
    int cp_how = 0;
    if (v->cp_state != 2) { LONG64 t0 = tk(); cp_how = compute_pipe_ensure(v); if (cp_how) { hold_note(cp_how == 1 ? H_PIPE_DRAW : H_PIPE_WAIT, tk() - t0); g_tm[5] += tk() - t0; } }
    if (!v->cp_recorded) { v->cp_recorded = 1; piperec_append(NULL, v, NULL, 1); }
    if (cp_how == 1 && v->cp) {
        g_pipe_miss++;
        printf("nvn_vk: compute program #%d: pipeline made at its first dispatch (%d bytes of machine code, work group %u x %u x %u, constant buffers 0x%x, storage 0x%x written 0x%x, %d samplers)\n", p->serial, st->code_len,
               st->local[0], st->local[1], st->local[2], v->cbufs, v->ssbos, v->ssbo_w, v->nsmp);
    }
    if (!v->cp) {                                  /* [issue 368] the driver faulted on it (compute_pipe_make) */
        static int nskip;
        if (nskip++ < 10) printf("nvn_vk: compute program #%d: dispatch left out, its pipeline faulted in the driver (issue 368)\n", p->serial);
        return;
    }
    compute_dispatch_run(p, st, v, gx, gy, gz);
}
static uint32_t cs_req_subgroup32(void) {          /* [issue 398] WT_VK_SUBGROUP32=1: request 32-lane compute subgroups when supported */
    static volatile LONG state; static uint32_t req;
    if (state != 2) {
        if (InterlockedCompareExchange(&state, 1, 0) == 0) {
            const char *e = getenv("WT_VK_SUBGROUP32");
            uint32_t r = 0;
            if (e && atoi(e) != 0) {
                VkPhysicalDeviceVulkan13Properties p13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
                VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p13};
                vkGetPhysicalDeviceProperties2(V.gpu, &p2);
                if (D.f13.subgroupSizeControl && (p13.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) &&
                    p13.minSubgroupSize <= 32 && p13.maxSubgroupSize >= 32) r = 32;
                printf("nvn_vk: WT_VK_SUBGROUP32=1: compute subgroup size %u..%u, control %d, stages 0x%x -> %s\n",
                       p13.minSubgroupSize, p13.maxSubgroupSize, (int)D.f13.subgroupSizeControl, (unsigned)p13.requiredSubgroupSizeStages,
                       r ? "requiring 32 lanes" : "not supported by driver");
            }
            req = r;
            InterlockedExchange(&state, 2);
        } else while (state != 2) SwitchToThread();
    }
    return req;
}
static int cb_prebar_mode(void) {                  /* [issue 398] WAR + 3D->GPGPU barrier before compute/storing writes: 0 off, 1 when a written CB was read, 2 always before compute writes (default on D.intel_old) */
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("WT_VK_CBPREBAR");
        m = e && e[0] ? atoi(e) : (D.intel_old ? 2 : 1);
        if (e && e[0]) printf("nvn_vk: compute pre-write barrier: %s (WT_VK_CBPREBAR=%d)\n", m == 2 ? "always before compute writes" : m == 1 ? "when written CB was read" : "off", m);
    }
    return m;
}
static void compute_pipe_make(VStage *v) {         /* any thread */
    int faults = cpf_count(v->h);
    if (faults >= 2) { v->cp = NULL; return; }     /* [issue 368] the driver faulted on it twice: left out (cpf_load says so once) */
    {
        VkDescriptorSetLayoutBinding b0[40], b1[64];
        int n0 = 0, n1 = 0;
        for (unsigned n = 0; n < 18; n++) if (v->cbufs >> n & 1) { VkDescriptorSetLayoutBinding b = {n, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; b0[n0++] = b; }
        for (unsigned k = 0; k < 16; k++) if (v->ssbos >> k & 1) { VkDescriptorSetLayoutBinding b = {20 + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; b0[n0++] = b; }
        if (v->ssbo_w) { VkDescriptorSetLayoutBinding b = {38, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; b0[n0++] = b; }
        for (int i = 0; i < v->nsmp; i++) { VkDescriptorSetLayoutBinding b = {v->smp[i].binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; b1[n1++] = b; }
        for (unsigned k = 0; k < 8; k++) if (v->images >> k & 1) { VkDescriptorSetLayoutBinding b = {32 + k, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; b1[n1++] = b; }      /* [witchtime] */
        for (int i = 0; i < 2; i++) {
            VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            li.bindingCount = (uint32_t)(i ? n1 : n0); li.pBindings = i ? b1 : b0;
            VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &v->cdl[i]));
        }
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 2; pl.pSetLayouts = v->cdl;
        VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &v->cl));
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = v->mod; ci.stage.pName = "main"; ci.layout = v->cl;
        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO};
        if ((sg.requiredSubgroupSize = cs_req_subgroup32()) != 0) ci.stage.pNext = &sg;
        VkPipeline cp = NULL;
        /* [issue 368] an Intel driver faults in here on one stage: the last of these lines before a HOST EXCEPTION names it */
        printf("nvn_vk: compute stage %u (variant %016llx, %d bytes): pipeline asked of the driver%s\n", v->id, (unsigned long long)v->h, v->code_len, faults ? " without its optimisation" : ""); fflush(stdout);
        FbRec fb = {0, 0}, fb_st = {0, 0};
        FbInfo fbi = {(VkStructureType)1000192000, NULL, &fb, 1, &fb_st};
        ci.pNext = &fbi;
        LONG64 t_mk = tk();
        VkResult r = cpf_make(0, v->h, &ci, &cp);
        if (r == VK_CPF_FAULT) { v->cp = NULL; return; }      /* [issue 368] the driver faulted on it */
        if (r != VK_SUCCESS) vkd_fail("vkCreateComputePipelines (compute stage %u): %s", v->id, vk_result_name(r));
        pc_dirty_note(v->h, &fb, t_mk);
        v->cp = cp;
        InterlockedIncrement64(&R.pipelines);
    }
}
/* [witchtime] TEST ONLY (a GPU fault hunt): WT_VK_SKIP=<serial>,<serial>,... leaves out the compute dispatches and draws
 * of those programs; "cs" in the list leaves out every compute dispatch, "draw" every draw */
static int test_skip(int serial, int compute) {
    static int on = -1;
    static char list[512];
    if (on < 0) { const char *e = getenv("WT_VK_SKIP"); on = e != NULL; snprintf(list, sizeof list, ",%s,", e ? e : ""); }
    if (!on) return 0;                             /* two calls a draw: no text made for a switch that is off */
    char me[16];
    snprintf(me, sizeof me, ",%d,", serial);
    return strstr(list, me) || strstr(list, compute ? ",cs," : ",draw,");
}
static uint64_t wm_alloc(void) {                   /* [issue 251] 16-byte zeroed write-mask slot: in R.wmbuf (BAR VRAM) when R.ring is in host memory, else R.ring */
    if (!R.wmbuf) { static const uint32_t zero[4]; return ring_raw_host(zero, 16); }      /* bound as R.ring: the CPU reads it back */
    uint64_t al = V.props.limits.minStorageBufferOffsetAlignment;
    if (al < 16) al = 16;
    R.wm_pos = (R.wm_pos + al - 1) & ~(al - 1);
    if (R.wm_pos + 16 > R.wm_size) { cmd_wait_all(); cb_ring_wrap(); R.wm_pos = 0; }
    uint64_t off = R.wm_pos;
    memset((uint8_t *)R.wm_map + off, 0, 16);
    R.wm_pos += 16;
    return off;
}
static void compute_dispatch_run(Prog *p, Stage *st, VStage *v, uint32_t gx, uint32_t gy, uint32_t gz) {
    static BufRef bufs[40];
    int nbuf = 0;
    int16_t wcb[16];
    uint64_t al = V.props.limits.minStorageBufferOffsetAlignment ? V.props.limits.minStorageBufferOffsetAlignment : 1;
    if (test_skip(p->serial, 1)) return;
    pass_end();
    /* textures, then buffers (both may submit: upload, ring wrap, copy-back), then the mask word, then the commands */
    g_ndtex = 0;
    for (int i = 0; i < v->nsmp; i++) resolve_sampler(5, v, i);
    for (int k = 0; k < 8; k++) if ((v->images >> k & 1) && !resolve_image(5, v, k)) return;      /* [witchtime] */
    if (g_ncdisp == 2048 || g_cb_pending) cb_sync();
    uint64_t wm_off = 0;
    for (int attempt = 0; ; attempt++) {           /* a copy-back in here (cb_sync) frees the CBs chosen before it: everything is then chosen again */
        uint32_t epoch = g_cb_epoch;
        nbuf = 0;
        memset(wcb, 0xff, sizeof wcb);
        for (unsigned n = 0; n < 18; n++) {
            if (!(v->cbufs >> n & 1)) continue;
            BufRef *b = &bufs[nbuf++];
            b->zero = 0; b->buf = R.ring_gpu;
            if (n == 2) { b->off = ring_raw(R.c2[5], sizeof R.c2[5]); b->size = sizeof R.c2[5]; }
            else if (n == 1 && st->ctl[3] && st->ctl[4]) { b->size = st->ctl[3]; b->off = ring_put((uint64_t)(uintptr_t)(st->code + st->ctl[4]), b->size); }
            else if (n >= 3 && R.ubo[5][n - 3].addr && R.ubo[5][n - 3].size) buf_ref(R.ubo[5][n - 3].addr, R.ubo[5][n - 3].size, al, b);
            else b->zero = 1;                      /* c0 outside the storage descriptors, or nothing bound: zeros (OpenGL: nothing bound) */
        }
        for (unsigned k = 0; k < 16; k++) {
            if (!(v->ssbos >> k & 1)) continue;
            BufRef *b = &bufs[nbuf++];
            Range r = R.ssbo[5][k];
            b->zero = !(r.addr && r.size); b->buf = R.ring_gpu;
            if (b->zero) continue;
            if (!(v->ssbo_w >> k & 1)) { buf_ref(r.addr, r.size, al, b); continue; }
            CB *c = g_cb_live ? cb_inside(r.addr, r.size) : NULL;
            if (c && (r.addr - c->addr) % al) c = NULL;
            if (!c) { if (g_cb_live && cb_overlap(r.addr, r.size)) cb_sync(); c = cb_new(r.addr, r.size); }
            b->buf = c->buf; b->off = r.addr - c->addr; b->size = r.size; wcb[k] = (int16_t)(c - g_cb);
        }
        if (v->ssbo_w) wm_off = wm_alloc();
        if (epoch == g_cb_epoch) break;
        if (attempt == 3) vkd_fail("compute program #%d: its buffers cannot be bound without a copy-back in between", p->serial);
    }
    nvn_front_ccmp_dispatch(R.ubo[5], R.ssbo[5], v->ssbo_w, st->code, st->code_len, gx, gy, gz);      /* WT_COMPUTE_CMP */
    if (drawlog_on()) {                            /* [witchtime] TEST ONLY: WT_VK_DRAWLOG */
        printf("DLC f%lld cs=#%d groups %u %u %u images 0x%x\n", nvn_front_frame_next(), p->serial, gx, gy, gz, v->images);
        for (unsigned k = 0; k < 16; k++) if (v->ssbos >> k & 1) drawlog_ssbo("cs", (int)k, R.ssbo[5][k], (int)(v->ssbo_w >> k & 1));
    }
    cmd_begin();
    if (g_pt_on > 0) pt_mark(p->serial, 0, 0, 0, 0, 0, 1);      /* [issue 251] every dispatch a segment, a kind per program: one program was the whole cost of a burst */
    static VkWriteDescriptorSet w[80];
    static VkDescriptorBufferInfo bi[40];
    static VkDescriptorImageInfo ii[64];
    VkDescriptorSet sets[2];
    int nw = 0, ib = 0;
    sets[0] = set_alloc(v->cdl[0]); sets[1] = set_alloc(v->cdl[1]);
    memset(w, 0, sizeof w);
    for (unsigned n = 0; n < 34; n++) {
        unsigned bit = n < 18 ? v->cbufs >> n & 1 : v->ssbos >> (n - 18) & 1;
        if (!bit) continue;
        BufRef *b = &bufs[ib];
        bi[ib].buffer = b->zero ? R.zero : b->buf; bi[ib].offset = b->zero ? 0 : b->off; bi[ib].range = b->zero ? 65536 : b->size;
        w[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[nw].dstSet = sets[0]; w[nw].dstBinding = n < 18 ? n : 20 + n - 18; w[nw].descriptorCount = 1;
        w[nw].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[nw].pBufferInfo = &bi[ib]; nw++; ib++;
    }
    if (v->ssbo_w) {
        bi[ib].buffer = R.wmbuf ? R.wmbuf : R.ring; bi[ib].offset = wm_off; bi[ib].range = 16;
        w[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[nw].dstSet = sets[0]; w[nw].dstBinding = 38; w[nw].descriptorCount = 1;
        w[nw].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[nw].pBufferInfo = &bi[ib]; nw++; ib++;
    }
    for (int i = 0; i < v->nsmp; i++) {
        ii[i].sampler = g_dtex[i].smp; ii[i].imageView = g_dtex[i].view; ii[i].imageLayout = g_dtex[i].layout;
        w[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[nw].dstSet = sets[1]; w[nw].dstBinding = v->smp[i].binding; w[nw].descriptorCount = 1;
        w[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[nw].pImageInfo = &ii[i]; nw++;
    }
    for (int k = 0, i = v->nsmp; k < 8; k++) {     /* [witchtime] storage images, after the samplers in g_dtex */
        if (!(v->images >> k & 1)) continue;
        ii[i].sampler = VK_NULL_HANDLE; ii[i].imageView = g_dtex[i].view; ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        w[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[nw].dstSet = sets[1]; w[nw].dstBinding = 32 + (unsigned)k; w[nw].descriptorCount = 1;
        w[nw].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; w[nw].pImageInfo = &ii[i]; nw++; i++;
    }
    if (nw) vkUpdateDescriptorSets(V.device, (uint32_t)nw, w, 0, NULL);
    {   /* [issue 398] WAR & 3D->GPGPU barrier before overwriting a CB that earlier draws/copies read
         * (same-batch live CBs, promoted kept CBs with touch, or cross-batch reads when g_cb_pending == 0). */
        int pm = cb_prebar_mode();
        int need_pre = (pm >= 2 && (v->ssbo_w || v->images));
        if (!need_pre && pm >= 1 && v->ssbo_w)
            for (int k = 0; k < 16; k++) if (wcb[k] >= 0 && g_cb[wcb[k]].read) { need_pre = 1; break; }
        if (need_pre) {
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            for (int n = 0; n < g_live_n; n++) g_cb[g_live_idx[n]].read = 0;
        }
    }
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v->cp);
    vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v->cl, 0, 2, sets, 0, NULL);
    bc_mark(BC_DISP_BEGIN, p->serial, g_cb_live, g_cb_nkept, (int)v->ssbo_w, gx, gy, gz, v->hb, 0);
    ckpt(1, v, NULL, NULL);                        /* [issue 26] */
    vkCmdDispatch(R.cmd, gx, gy, gz);
    ckpt(2, NULL, NULL, NULL);
    bc_mark(BC_DISP_END, p->serial, 0, 0, 0, 0, 0, 0, v->hb, 0);
    g_gpu_writes++;                                /* [witchtime] indirect_src waits again */
    if (v->images) storage_barrier();              /* [witchtime] */
    if (v->ssbo_w) {                               /* what the dispatch wrote is read by later dispatches and draws of this command buffer */
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | (gpucount_on() ? VK_ACCESS_INDIRECT_COMMAND_READ_BIT : 0);      /* [witchtime] gpucount_on: indirect draws read records and counts a dispatch wrote */
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        CDisp *d = &g_cdisp[g_ncdisp++];
        d->wm_off = wm_off; d->written = v->ssbo_w; memcpy(d->cb, wcb, sizeof wcb);
        for (int k = 0; k < 16; k++) if (wcb[k] >= 0) { CB *c_ = &g_cb[wcb[k]]; c_->wserial = R.serial + 1; if (cbrb_overlaps(c_->addr, c_->size)) c_->rb_dirty = 1; }      /* the command buffer being recorded */
    }
}
/* Everything of a draw up to the draw call. topo: NVN primitive. Returns 0 when the draw cannot be done (counted as skipped). */
static uint64_t g_dt_voff[16]; static VkBuffer g_dt_vb[16]; int nvn_front_draw_tag(void);      /* round 17, test (WT_DRAWTAG): see dt_vk */
/* [Recomps#1] WT_VK_PREPTIME=1, TEST ONLY: draw preparation split into its steps (printed with nvn_vk_perf every 300 frames) */
static LONG64 g_ptm[12], g_ptm_t, g_ptm_n, g_set0_upd;      /* g_ptm[11]: allocation of set 0 */
#define PT(i) do { if (g_ptm_on > 0) { LONG64 pt_ = tk(); g_ptm[i] += pt_ - g_ptm_t; g_ptm_t = pt_; } } while (0)
/* [Recomps#1] finding 145 (cut C of finding 142): a stage's size table (c2, 896 bytes: what TXQ answers, written at
 * nvnCommandBufferBindTextures) went into the stream ring for every draw; it is copied again only when it changed (g_c2_ver,
 * OP_TEXTURES) or the ring may have moved on (R.gen). WT_VK_C2KEEP=0: a copy per draw as before. */
static struct { uint64_t off; uint32_t gen, ver; int ok; } g_c2k[6];
static uint32_t g_c2_ver[6];
static int g_c2k_on = -1;
static LONG64 g_c2k_n[2];                          /* WT_VK_PREPTIME: copies, copies left out */
static uint64_t c2_ref(int s) {
    if (g_c2k_on < 0) g_c2k_on = !(getenv("WT_VK_C2KEEP") && !atoi(getenv("WT_VK_C2KEEP")));
    if (g_c2k_on && g_c2k[s].ok && g_c2k[s].gen == R.ring_gen && g_c2k[s].ver == g_c2_ver[s] && nvn_vk_cutc_live()) { g_c2k_n[1]++; return g_c2k[s].off; }
    uint64_t off = ring_raw(R.c2[s], sizeof R.c2[s]);      /* a ring wrap moves R.ring_gen on: read after */
    g_c2k[s].off = off; g_c2k[s].gen = R.ring_gen; g_c2k[s].ver = g_c2_ver[s]; g_c2k[s].ok = 1; g_c2k_n[0]++;
    return off;
}
static LONG64 g_tess_draws, g_tess_pipes;          /* [witchtime] */
/* [witchtime] motion vectors (nvn_vk_fsr.c, the velocity pass): a pre-pass draw noted for a second draw into FSR's motion vectors */
typedef struct { void *pipe; uint32_t prev, n14, n3; uint64_t p14, p3; } MvPrep;
static int fsr_mv_prepare(VStage *vs, int tess, MvPrep *o);
static void fsr_mv_record(const MvPrep *q, VStage *vs, const BufRef *bufs, uint32_t vnb, const VkVertexInputBindingDescription2EXT *vbd, uint32_t vna, const VkVertexInputAttributeDescription2EXT *vad,
                          const VkBuffer *vb, const VkDeviceSize *vo, VRes **vkept, int from_cb);
static void fsr_mv_commit(int indexed, VkBuffer ib, VkDeviceSize iboff, VkIndexType it, uint32_t count, uint32_t inst, uint32_t first, int32_t base, uint32_t first_inst, VRes *ikept);
/* [witchtime] The compute buffers a storing draw writes. Their wserial was the batch's last submission (cb_batch_end), so the
 * landing of such a buffer in the next frame (the game wrote into its range: B3's light lists, two of 130 KB a frame in
 * Shibuya) waited for the whole previous frame on the GPU. The draw is in the command buffer being recorded once its
 * preparation has ended (nothing between that and the draw call submits): that one is named. */
static CB *g_dw_cb[32]; static int g_dw_n;
static int draw_prepare(unsigned prim) {
    if (R.in_pass && !R.ncol && R.pass_has_depth && R.pass_w < 1600) {      /* [issue 398] split large depth-only pre-passes mid-pass on D.intel_old */
        int ds = depth_split_draws();
        if (ds > 0 && (int)R.pass_draws >= ds) {
            pass_end();
            if (R.recording) {
                int slot = R.cur;
                cmd_submit(NULL, NULL); g_splits++;
                if (bc_iso_mode() >= 2 && R.slot[slot].pending) slot_wait(&R.slot[slot]);
            }
        }
    }
    g_dw_n = 0;
    g_dp_fs_stores = 0;
    if (g_ptm_on < 0) g_ptm_on = getenv("WT_VK_PREPTIME") && atoi(getenv("WT_VK_PREPTIME"));
    if (g_ptm_on > 0) { g_ptm_t = tk(); g_ptm_n++; }
    static const int8_t topo[7] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, -1, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN};
    static const uint8_t tclass[7] = {0, 1, 1, 1, 2, 2, 2};
    /* [witchtime] a draw without render targets (B3's luminance reduction: fragment shaders that only store to buffers) runs in a pass
     * with no attachments, as large as its viewport */
    if (!R.have_targets && !R.render_off) { R.null_w = (int)(R.viewport[0] + R.viewport[2] + 0.5f); R.null_h = (int)(R.viewport[1] + R.viewport[3] + 0.5f); }
    if ((!R.have_targets && (R.null_w <= 0 || R.null_h <= 0)) || R.render_off) { if (drawlog_on()) printf("DLS f%lld skipped: %s (vs #%d fs #%d, viewport %g,%g %gx%g)\n", nvn_front_frame_next(), R.render_off ? "rendering switched off (SetRenderEnable)" : "no render targets", R.prog[0] ? R.prog[0]->serial : -1, R.prog[1] ? R.prog[1]->serial : -1, (double)R.viewport[0], (double)R.viewport[1], (double)R.viewport[2], (double)R.viewport[3]); return 0; }      /* [witchtime] TEST ONLY log */
    int tess = R.prog[3] || R.prog[4];             /* [witchtime] NVN primitive 14 = patches, with a control and an evaluation stage */
    if (tess && prim == 4 && R.patch == 3) prim = 14;  /* triangles with patch size 3 and both tessellation stages: the same vertices as 3-vertex patches (Hotel Luigi #126) */
    if (tess ? prim != 14 || !R.prog[3] || !R.prog[4] || !R.patch || R.patch > V.props.limits.maxTessellationPatchSize : prim > 6 || topo[prim] < 0) {
        static char msg[192];
        if (tess) snprintf(msg, sizeof msg, "a draw with NVN primitive type %u and a tessellation stage (without the other one, or not patches): programs #%d / #%d / #%d (vertex / control / evaluation), patch size %u",
                           prim, R.prog[0] ? R.prog[0]->serial : -1, R.prog[3] ? R.prog[3]->serial : -1, R.prog[4] ? R.prog[4]->serial : -1, R.patch);
        else snprintf(msg, sizeof msg, "a draw with NVN primitive type %u", prim);
        nvn_vk_missing(msg); return 0; }
    VkPrimitiveTopology vtopo = tess ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : (VkPrimitiveTopology)topo[prim];
    /* TEST ONLY: WT_VK_TESS_ALT=1 leaves the tessellated draws out on odd frames, =2 draws them there with a magenta fragment
     * stage (with WT_SHOT_BURST=<period>,2: pictures with and without / marked) */
    static int g_tess_alt = -1;
    if (g_tess_alt < 0) g_tess_alt = getenv("WT_VK_TESS_ALT") ? atoi(getenv("WT_VK_TESS_ALT")) : 0;
    int tess_mark = tess && g_tess_alt == 2 && (nvn_front_frame_next() & 1);
    if (tess && g_tess_alt == 1 && (nvn_front_frame_next() & 1)) return 0;
    if (test_skip(R.prog[0] ? R.prog[0]->serial : -1, 0) || (R.prog[1] && test_skip(R.prog[1]->serial, 0))) return 0;
    if (!R.prog[0]) { if (drawlog_on()) printf("DLS f%lld skipped: no vertex program (fragment #%d)\n", nvn_front_frame_next(), R.prog[1] ? R.prog[1]->serial : -1); return 0; }      /* [witchtime] TEST ONLY log */
    if (R.prog[2]) { nvn_vk_missing("a draw with a geometry stage"); return 0; }
    if (R.vi_attr_ver != R.vi_ver) {
        uint32_t ints = 0, sints = 0, streams = 0;
        for (int i = 0; i < 16 && i < R.nattr; i++) {
            uint32_t a = R.vattr[i];
            int nf = (int)(a & 0xff), k = nf >= 0x6D ? nf - 0x6D : (nf - 1) % 12;
            if (nf) streams |= 1u << ((a >> 8) & 31);
            if (((nf >= 1 && nf <= 0x30) || (nf >= 0x6D && nf <= 0x78)) && (k == 2 || k == 3 || k == 7 || k == 8 || k == 10 || k == 11)) { ints |= 1u << i; if (k == 3 || k == 8 || k == 11) sints |= 1u << i; }
            if (nf == 0x3E) ints |= 1u << i;
            if (nf == 0x6A) { ints |= 1u << i; sints |= 1u << i; }
        }
        R.vi_ints = ints; R.vi_sints = sints; R.vi_streams = streams; R.vi_attr_ver = R.vi_ver;
    }
    uint32_t ints = R.vi_ints, sints = R.vi_sints;
    uint32_t key0[4] = {ints, sints, R.tex_int[0], R.tex_sint[0]}, key1[4] = {0, 0, R.tex_int[1], R.tex_sint[1]};
    int depth_only = !R.prog[1];
    /* fragment inputs the vertex code never writes are declared by a vertex variant of their own, left at (0, 0, 0, 1). Session 4:
     * the variant the program used last is asked for first (session 3 asked for the plain one at every draw of such a pair,
     * which hashed the machine code each time). */
    VStage *cur = R.prog[0]->st[0].vk, *cur1 = depth_only ? NULL : R.prog[1]->st[1].vk;
    int no_early = (R.alpha_func > 0 && R.alpha_func < 8) || R.ms[1] != 0;
    VStage *fs = depth_only ? NULL : vstage_get(R.prog[1], 1, key1, no_early && cur1 && cur1->fo == MX_FO_NO_EARLY ? MX_FO_NO_EARLY : 0);
    VStage *vs = vstage_get(R.prog[0], 0, key0, cur ? cur->fo : 0);
    /* mx_translate: early fragment tests with frag0 / alpha test are right only while neither the alpha function (0 off, 8 always,
     * mx_alpha_ok) nor alpha-to-coverage (R.ms[1]) can discard: a draw where either can discard takes the variant translated without them */
    if (fs && fs->early == 2 && no_early) fs = vstage_get(R.prog[1], 1, key1, MX_FO_NO_EARLY);
    VStage *tcs = NULL, *tes = NULL;
    if (tess_mark && fs) {                         /* TEST ONLY (WT_VK_TESS_ALT=2) */
        static VStage *mag;
        if (!mag) { mag = calloc(1, sizeof *mag); mag->id = ++g_vstage_ids; mag->ok = 1; mag->stage = -1;
                    mag->mod = module_from_glsl(1, "#version 460\nlayout(location = 0) out vec4 c;\nvoid main() { c = vec4(1.0, 0.0, 1.0, 1.0); }\n", "test: magenta fragment stage", &g_spv_unused); }
        if (mag->mod) fs = mag;
    }
    if (tess) {                                    /* [witchtime] each stage declares the inputs of the next one that it never writes (forced outputs) */
        uint32_t key3[4] = {0, 0, R.tex_int[3], R.tex_sint[3]}, key4[4] = {0, 0, R.tex_int[4], R.tex_sint[4]};
        VStage *c3 = R.prog[3]->st[3].vk, *c4 = R.prog[4]->st[4].vk;
        tes = vstage_get(R.prog[4], 4, key4, c4 ? c4->fo : 0);
        if (tes) { uint32_t need = fs ? fs->in_attr & ~(tes->out_attr & ~tes->fo) : 0; if (need != tes->fo) tes = vstage_get(R.prog[4], 4, key4, need); }
        tcs = vstage_get(R.prog[3], 3, key3, c3 ? c3->fo : 0);
        if (tcs && tes) { uint32_t need = tes->in_attr & ~(tcs->out_attr & ~tcs->fo); if (need != tcs->fo) tcs = vstage_get(R.prog[3], 3, key3, need); }
    }
    VStage *vnext = tess ? tcs : fs;               /* what reads the vertex stage's outputs */
    if (vs) { uint32_t need = vnext ? vnext->in_attr & ~(vs->out_attr & ~vs->fo) : 0; if (need != vs->fo) vs = vstage_get(R.prog[0], 0, key0, need); }
    if (g_skip_flag) { g_skip_flag = 0; if (!vs || (!depth_only && !fs) || (tess && (!tcs || !tes))) return 0; }      /* shader_wait = skip: the draw is left out (counted in vstage_get) */
    if (!vs || (!depth_only && !fs) || (tess && (!tcs || !tes))) { nvn_vk_missing("a draw whose vertex, fragment or tessellation stage could not be translated or compiled (the log names the stage)"); return 0; }
    VStage *sv[4]; int sx[4], nsv = 0;             /* [witchtime] the draw's stages and their NVN stage numbers, in one order for every list below */
    sv[nsv] = vs; sx[nsv++] = 0;
    if (fs) { sv[nsv] = fs; sx[nsv++] = 1; }
    if (tess) { sv[nsv] = tcs; sx[nsv++] = 3; sv[nsv] = tes; sx[nsv++] = 4; }

    PT(0);
    if (g_hdr_var && R.ncol && R.prog[1] && stage_fx(&R.prog[1]->st[1]) == FX_GRAIN && R.col[0].tex &&
        (g_hdr_tm_frame != nvn_front_frame_next() || !g_hdr_tm || R.col[0].tex->b.width >= g_hdr_tm->b.width)) { g_hdr_tm = R.col[0].tex; g_hdr_tm_frame = nvn_front_frame_next(); }      /* [witchtime] HDR: hdr_tm_view; the widest of the frame (not a screen inside the scene) */
    if (!g_dp_potential) fg_draw(fs);              /* [witchtime] issue 119: the window texture before its second draw of a scene frame = the picture without the HUD (may end the pass) */
    if (!g_dp_potential) fsr_draw(fs);             /* [witchtime] issue 118: FSR before the first draw that reads the finished scene (may end the pass); not from a draw the GPU may cull (g_dp_potential) */
    /* 1. textures (may upload, change layouts, end the pass) */
    g_ndtex = 0;
    g_movie_y = 0; g_fs_screen = g_fs_small = 0;
    for (int j = 0; j < nsv; j++) for (int i = 0; i < sv[j]->nsmp; i++) resolve_sampler(sx[j], sv[j], i);
    {   int m = g_movie_y && rs_aspect() > 0.0f && R.ncol > 0 && R.col[0].tex && wintex_is(R.col[0].tex);      /* [witchtime] a movie in a window texture not of 16:9 */
        if (m != g_movie_draw) { g_movie_draw = m; R.dyn_dirty = 1; } }
    {   int m = rs_xstretch() != 1.0f && prim == 5 && R.prog[1] && R.have_viewport && R.viewport[3] <= 460.0f && (stage_fnv(&R.prog[0]->st[0]) == 0xad7d2a1fu || R.prog[0]->st[0].code_fnv == 0x044ea2e3u || (R.prog[0]->st[0].code_fnv == 0x9f4eba97u && cb3_flat()));      /* [witchtime] the screen filters (above): strips into the half-size targets (the game's size: R.pass_h grows with the scale) */
        if (m != g_filter_draw) { g_filter_draw = m; R.dyn_dirty = 1; } }
    watch_fs(fs);                                  /* [witchtime] TEST ONLY: WT_VK_WATCHFS */
    int stores = 0;                                /* [witchtime] storage images, after the samplers in g_dtex */
    for (int j = 0; j < nsv; j++) { uint32_t im = sv[j]->images; while (im) { int k = __builtin_ctz(im); im &= im - 1; if (!resolve_image(sx[j], sv[j], k)) return 0; stores = 1; } }
    PT(1);
    /* 2. buffers: every range the draw reads, into the ring (may wrap the ring = submit) */
    static BufRef bufs[160];                       /* [witchtime] up to four stages (tessellation) */
    int nbuf = 0, need_war = 0;
    uint64_t sal = V.props.limits.minStorageBufferOffsetAlignment ? V.props.limits.minStorageBufferOffsetAlignment : 1;
    /* vertex streams: only the ones an attribute names (a stale binding of another mesh is not read, and is not copied) */
    uint64_t voff[16];
    VkBuffer vbufs[16];
    VRes *vkept[16];                               /* finding 140: the streams read from kept buffers */
    uint32_t streams = R.vi_streams & 0xffffu, present = 0, vkept_mask = 0;
    int from_cb = 0, vrc = vrc_use();
    int img_stores = stores;
    for (int attempt = 0; ; attempt++) {           /* [issue 398] if cb_sync runs mid-draw, re-resolve CB/ring bindings cleanly (as compute_dispatch_run) */
        uint32_t epoch = g_cb_epoch;
        nbuf = 0; g_dw_n = 0; stores = img_stores; need_war = 0; from_cb = 0; present = 0; vkept_mask = 0;
        for (int j = 0; j < nsv; j++) {
            int s = sx[j];
            VStage *v = sv[j];
            Stage *st = &R.prog[s]->st[s];
            for (uint32_t cm = v->cbufs & 0x3fffeu; cm; cm &= cm - 1) {
                unsigned n = (unsigned)__builtin_ctz(cm);
                BufRef *b = &bufs[nbuf++];
                b->zero = 0; b->buf = R.ring_gpu;
                if (n == 2) { b->off = c2_ref(s); b->size = sizeof R.c2[s]; }
                else if (n == 1 && st->ctl[3] && st->ctl[4]) { b->size = st->ctl[3]; b->off = ring_put((uint64_t)(uintptr_t)(st->code - 0x30 + st->ctl[4]), b->size); }
                else if (n >= 3 && R.ubo[s][n - 3].addr && R.ubo[s][n - 3].size) buf_ref(R.ubo[s][n - 3].addr, R.ubo[s][n - 3].size, D.cb_ubo ? RING_ALIGN : sal, b);      /* (a uniform buffer's offset: RING_ALIGN is a multiple of the device's alignment) */
                else { b->zero = 1; b->buf = R.zero; b->off = 0; b->size = 65536; }
            }
            for (uint32_t sm = v->ssbos & 0xffffu; sm; sm &= sm - 1) {
                unsigned k = (unsigned)__builtin_ctz(sm);
                BufRef *b = &bufs[nbuf++];
                b->zero = !(R.ssbo[s][k].addr && R.ssbo[s][k].size); b->buf = R.ring_gpu;
                if (b->zero) { b->buf = R.zero; b->off = 0; b->size = 65536; }
                if (!b->zero && (v->ssbo_w >> k & 1)) {   /* [witchtime] the draw stores to it: a compute buffer (CB) of this batch, copied back like a dispatch's */
                    Range r = R.ssbo[s][k];
                    CB *c = g_cb_live ? cb_inside(r.addr, r.size) : NULL;
                    if (c && (r.addr - c->addr) % sal) c = NULL;
                    if (!c) { if (g_cb_live && cb_overlap(r.addr, r.size)) cb_sync(); c = cb_new(r.addr, r.size); }
                    if (c->read) need_war = 1;
                    b->buf = c->buf; b->off = r.addr - c->addr; b->size = r.size; c->dirty = 1; stores = 1; c->wserial = ~0ull; if (g_dw_n < 32) g_dw_cb[g_dw_n++] = c;      /* the draw may land in a later submission (a ring wrap in its preparation): draw_prepare names it at its end, else cb_batch_end clamps it */
                } else if (!b->zero) buf_ref(R.ssbo[s][k].addr, R.ssbo[s][k].size, sal, b);
            }
        }
        PT(2);
        for (uint32_t sm = streams; sm; sm &= sm - 1) {
            int i = __builtin_ctz(sm);
            if (!R.vbuf[i].addr || !R.vbuf[i].size) continue;
            BufRef b;
            VRes *vk = NULL;
            if (vrc && !vrc_cb_touch(R.vbuf[i].addr, R.vbuf[i].size)) vk = vrc_ref(R.vbuf[i].addr, R.vbuf[i].size, &b);
            else from_cb |= buf_ref(R.vbuf[i].addr, R.vbuf[i].size, 1, &b);
            voff[i] = b.off; vbufs[i] = b.buf; vkept[i] = vk;
            if (vk) vkept_mask |= 1u << i;
            present |= 1u << i;
        }
        if (epoch == g_cb_epoch || attempt == 3) break;
    }
    MvPrep mvq;                                    /* [witchtime] motion vectors: the pre-pass's object constants kept; last frame's into the ring for the velocity pass */
    int mv = fsr_mv_prepare(vs, tess, &mvq);
    static int war_draw = -1;                      /* it ends the pass: Shibuya's depth pre-pass, which stores to light lists the pass also reads, became ~17 passes a frame (+88 % GPU there, the v0.24 Steam Deck slowdown). v0.19 ran without it; old Intel Windows needs it (issue 398). WT_VK_DRAWWAR=1/0 forces */
    if (war_draw < 0) { const char *e = getenv("WT_VK_DRAWWAR"); war_draw = e && e[0] ? atoi(e) != 0 : D.intel_old; if (e && e[0]) printf("nvn_vk: storing-draw WAR barrier: %s (WT_VK_DRAWWAR)\n", war_draw ? "on" : "off"); }
    if (need_war && war_draw && cb_prebar_mode() > 0) {      /* [issue 398] WAR barrier before a storing draw overwrites a CB that earlier commands read */
        pass_end(); cmd_begin();
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        for (int i = 0; i < g_dw_n; i++) g_dw_cb[i]->read = 0;
    }
    if (nvn_front_draw_tag()) { for (int i = 0; i < 16; i++) { g_dt_voff[i] = (present >> i & 1) ? voff[i] : ~0ull; g_dt_vb[i] = (present >> i & 1) ? vbufs[i] : R.ring_gpu; } }      /* round 17, test (WT_DRAWTAG) */
    R.cb_draws += from_cb;
    fsr_mv_streams(from_cb, vs);                   /* [witchtime] TEST ONLY (WT_FSR_MVLOG) */
    PT(3);
    /* the vertex input, described before the pipeline: without VK_EXT_vertex_input_dynamic_state its layout is part of the key */
    static VkVertexInputBindingDescription2EXT g_vin_bd[17];
    static VkVertexInputAttributeDescription2EXT g_vin_ad[16];
    static uint32_t g_vin_nb, g_vin_na, g_vin_ver, g_vin_pres;
    static int g_vin_bs[17], g_vin_bad;
    if (!dsh_on() || g_vin_ver != R.vi_ver || g_vin_pres != present) {
        vin_describe(R.nattr, R.vattr, (const uint32_t *)R.vstream, present, ints, sints, g_vin_bd, &g_vin_nb, g_vin_ad, &g_vin_na, g_vin_bs, &g_vin_bad);
        g_vin_ver = R.vi_ver; g_vin_pres = present;
    }
    VkVertexInputBindingDescription2EXT *vbd = g_vin_bd;
    VkVertexInputAttributeDescription2EXT *vad = g_vin_ad;
    uint32_t vnb = g_vin_nb, vna = g_vin_na;
    int *vbs = g_vin_bs, badfmt = g_vin_bad;
    if (badfmt) { static char msg[64]; snprintf(msg, sizeof msg, "vertex attribute format 0x%x", badfmt); nvn_vk_missing(msg); }
    /* 3. pass and pipeline */
    if (!pass_begin()) return 0;
    PT(4);
    PKey k;
    memset(&k, 0, sizeof k);
    k.vs = vs->id; k.fs = fs ? fs->id : 0; k.topo_class = tess ? 3 : tclass[prim]; k.logic = R.logic; k.sshade = fs ? (uint8_t)R.prog[1]->sample_shading : 0;
    if (!D.has_eds3) {                             /* without extended dynamic state 3 this state is part of the key */
        k.chanmask = R.chanmask; k.sample_mask = R.sample_mask; k.poly = R.poly[2] < 3 ? R.poly[2] : 2;
        k.a2c = R.ms[1] != 0; k.dclamp = R.depth_clamp && D.f2.features.depthClamp; k.blend_on = R.blend_on;
        memcpy(k.blend, R.blend, sizeof k.blend);
    }
    if (!D.dyn_a2c) k.a2c = R.ms[1] != 0;          /* [issue 50] */
    if (!D.has_vids) { uint32_t n = vlay_number(vbd, vnb, vad, vna); pkey_vlay_set(&k, n); vs->vlay = n; }      /* finding 116 */
    pkey_targets(&k);
    Pipe *p = tess ? tess_pipe_get(&k, vs, tcs, tes, fs, R.patch) : pipe_get(&k, vs, fs);
    if (!p) return 0;                              /* shader_wait = skip: the pipeline is being made by a worker, the draw is left out (counted in pipe_get) */
    if (!p->p) { g_fail_draws++; return 0; }       /* finding 120: the driver refused this pipeline: the draw is left out */
    if (tess) {                                    /* [witchtime] tessellated draws: counted; each pipeline named at its first use */
        g_tess_draws++;
        {   static long long lo = -1, hi = -1, n;      /* the runs of frames that have tessellated draws, one line each */
            long long f = nvn_front_frame_next();
            if (lo >= 0 && f > hi + 1) { printf("nvn_vk: tessellated draws in frames %lld..%lld: %lld\n", lo, hi, n); lo = -1; }
            if (lo < 0) { lo = f; n = 0; }
            hi = f; n++; }
        if (!p->used) { p->used = 1; printf("nvn_vk: tessellated pipeline %lld at frame %lld: programs #%d / #%d / #%d / #%d (vertex / control / evaluation / fragment), patch size %u\n",
                                            (long long)++g_tess_pipes, (long long)nvn_front_frame_next(), R.prog[0]->serial, R.prog[3]->serial, R.prog[4]->serial, fs ? R.prog[1]->serial : -1, R.patch); }
    }
    if (!R.pipe_bound) R.dyn3_dirty = 1;          /* a new command buffer, or a pipeline of our own with static state was bound */
    if (R.pipe_bound != p) { vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->p); R.pipe_bound = p; }
    PT(5);
    if (R.dyn_dirty) { set_dynamic_state(); R.dyn_dirty = 0; }
    if (g_movie_draw) {                            /* [witchtime] the bars beside (or above and below) the movie: black */
        const int *b = g_movie_box, *A = g_movie_area;
        VkClearRect cr[2]; int nr = 0;
        VkClearAttachment ca; memset(&ca, 0, sizeof ca); memset(cr, 0, sizeof cr);
        ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ca.colorAttachment = 0; ca.clearValue.color.float32[3] = 1.0f;
        /* a row or column over the box: the quad's edge is exact (h_ui_ortho), the box rounded, and these clears come before the draw */
        for (int i = 0; i < 2; i++) { cr[i].rect.offset.x = A[0]; cr[i].rect.offset.y = A[1]; cr[i].rect.extent.width = (uint32_t)A[2]; cr[i].rect.extent.height = (uint32_t)A[3]; }
        if (b[0] > A[0]) { cr[0].rect.extent.width = (uint32_t)(b[0] - A[0]) + 1;
                           cr[1].rect.offset.x = b[0] + b[2] - 1; cr[1].rect.extent.width = (uint32_t)(A[0] + A[2] - b[0] - b[2] + 1); nr = 2; }
        else if (b[1] > A[1]) { cr[0].rect.extent.height = (uint32_t)(b[1] - A[1]) + 1;
                                cr[1].rect.offset.y = b[1] + b[3] - 1; cr[1].rect.extent.height = (uint32_t)(A[1] + A[3] - b[1] - b[3] + 1); nr = 2; }
        for (int i = 0; i < nr; i++) cr[i].layerCount = 1;
        if (nr && cr[1].rect.extent.width && cr[1].rect.extent.height) vkCmdClearAttachments(R.cmd, 1, &ca, (uint32_t)nr, cr);
    }
    if (D.has_eds3 && (R.dyn3_dirty || R.dyn3_samples != k.samples)) { set_dynamic_state3(k.samples); R.dyn3_dirty = 0; }
    {   int rst = R.restart && ((D.has_plr && !(g_vk_test & 16)) || prim == 3 || prim == 5 || prim == 6);      /* WT_VK_TEST bit 16 (session 14, test): no restart in list topologies */
        if ((int)vtopo != g_dsh_topo || !dsh_on()) { vkCmdSetPrimitiveTopology(R.cmd, vtopo); g_dsh_topo = (int)vtopo; g_dsh_sent++; } else g_dsh_kept++;
        if (rst != g_dsh_rst || !dsh_on()) { vkCmdSetPrimitiveRestartEnable(R.cmd, rst); g_dsh_rst = rst; g_dsh_sent++; } else g_dsh_kept++; }
    PT(6);
    /* 4. vertex input (described above; without the extension the bound pipeline holds the layout) */
    {
        VkBuffer vb[17];
        VkDeviceSize vo[17];
        for (uint32_t b = 0; b < vnb; b++) { if (vbs[b] < 0) { vb[b] = R.zero; vo[b] = 65536; } else { vb[b] = vbufs[vbs[b]]; vo[b] = voff[vbs[b]]; } }
        if (D.has_vids) {
            if (!dsh_on() || !g_dsh_vi_ok || g_dsh_vi_ver != R.vi_ver || g_dsh_vi_pres != present) {
                vkCmdSetVertexInputEXT(R.cmd, vnb, vbd, vna, vad);
                g_dsh_vi_ver = R.vi_ver; g_dsh_vi_pres = present; g_dsh_vi_ok = 1; g_dsh_sent++;
            } else g_dsh_kept++;
        }
        if (vnb) {
            if (!dsh_on() || !g_dsh_vb_ok || g_dsh_vnb != vnb || memcmp(g_dsh_vb, vb, sizeof vb[0] * vnb) || memcmp(g_dsh_vo, vo, sizeof vo[0] * vnb)) {
                vkCmdBindVertexBuffers(R.cmd, 0, vnb, vb, vo);
                g_dsh_vnb = vnb; memcpy(g_dsh_vb, vb, sizeof vb[0] * vnb); memcpy(g_dsh_vo, vo, sizeof vo[0] * vnb); g_dsh_vb_ok = 1; g_dsh_sent++;
            } else g_dsh_kept++;
        }
        for (uint32_t km = vkept_mask; km; km &= km - 1) vkept[__builtin_ctz(km)]->busy = R.serial + 1;      /* finding 140: freed only after this command buffer */
        if (mv) { for (int i = 0; i < 16; i++) if (!(vkept_mask >> i & 1)) vkept[i] = NULL; fsr_mv_record(&mvq, vs, bufs, vnb, vbd, vna, vad, vb, vo, vkept, from_cb); }
    }
    PT(7);
    /* 5. descriptors */
    {
        static VkWriteDescriptorSet w[320];
        static VkDescriptorBufferInfo bi[160];
        static VkDescriptorImageInfo ii[160];
        /* M4: buffers change with every draw: pushed into the command buffer (no set, no pool) when the device can; the
         * textures of a draw repeat: one set per distinct list (layout, views, samplers, image layouts) per command buffer */
        VkDescriptorSet sets[2] = {NULL, NULL};
        int nw = 0, ib = 0, it = 0;
        if (!p->push0 && nbuf) sets[0] = draw_buf_set(p->dl[0]);
        PT(11);
        VkDescriptorUpdateTemplate ut = sets[0] && !tess ? set0_template(p->dl[0], vs, fs) : VK_NULL_HANDLE;      /* finding 145: then only bi[] is filled */
        /* [Recomps#1] finding 93: each write is filled whole below (no memset of all 194 entries of the universal layout, 12 KB per draw) */
        if (!ut || D.cb_ubo) for (int j = 0; j < nsv; j++) {
            int s = sx[j];
            VStage *v = sv[j];
            for (uint32_t cm = v->cbufs & 0x3fffeu; cm; cm &= cm - 1) {
                unsigned n = (unsigned)__builtin_ctz(cm);
                BufRef *b = &bufs[ib];
                bi[ib].buffer = b->zero ? R.zero : b->buf; bi[ib].offset = b->zero ? 0 : b->off; bi[ib].range = b->zero ? 65536 : b->size;
                if (D.cb_ubo && bi[ib].range > 65536) bi[ib].range = 65536;
                if (!ut) w[nw] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, sets[0], 40u * (unsigned)s + n, 0, 1, CB_DT, NULL, &bi[ib], NULL};
                nw++; ib++;
            }
            for (uint32_t sm = v->ssbos & 0xffffu; sm; sm &= sm - 1) {
                unsigned k = (unsigned)__builtin_ctz(sm);
                BufRef *b = &bufs[ib];
                bi[ib].buffer = b->zero ? R.zero : b->buf; bi[ib].offset = b->zero ? 0 : b->off; bi[ib].range = b->zero ? 65536 : b->size;
                if (!ut) w[nw] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, sets[0], 40u * (unsigned)s + 20 + k, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[ib], NULL};
                nw++; ib++;
            }
        }
        if (p->push0) { if (nw) { if (p->layout != g_dsh_tset_lay) g_dsh_tset = VK_NULL_HANDLE; vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, (uint32_t)nw, w); } }
        else if (sets[0]) {
            LONG64 u0 = g_ptm_on > 0 ? tk() : 0;
            if (ut) vkUpdateDescriptorSetWithTemplate(V.device, sets[0], ut, D.cb_ubo ? (const void *)bi : (const void *)bufs); else vkUpdateDescriptorSets(V.device, (uint32_t)nw, w, 0, NULL);
            if (g_ptm_on > 0) g_set0_upd += tk() - u0;
            if (p->layout != g_dsh_tset_lay) g_dsh_tset = VK_NULL_HANDLE;
        }
        PT(8);
        if (g_ndtex) {                             /* the universal layout declares textures even for stages that use none */
            /* #257: a word at a time (TSK): the key lives as long as its command buffer and a hit is confirmed below, so only its speed counts (a byte at a time was 6 % of the render thread's own time in a ride) */
#define TSK(v) (key = (key ^ (uint64_t)(v)) * 0x9E3779B97F4A7C15ull, key ^= key >> 29)
            uint64_t key = 0xcbf29ce484222325ULL;
            unsigned slot;
            TSK((uintptr_t)p->dl[1]);
            if (p->dl[1] == g_udl[1]) for (int j = 0; j < nsv; j++) {
                VStage *v = sv[j];
                if (!v->tbind_ok) {
                    uint64_t bh = 0xcbf29ce484222325ULL;
                    for (int i = 0; i < v->nsmp; i++) { bh = (bh ^ (uint64_t)v->smp[i].binding) * 0x9E3779B97F4A7C15ull; bh ^= bh >> 29; }
                    bh = (bh ^ (uint64_t)v->images) * 0x9E3779B97F4A7C15ull; bh ^= bh >> 29;
                    v->tbind_hash = bh; v->tbind_ok = 1;
                }
                TSK(v->tbind_hash);
            }      /* session 9: one layout for every pipeline: the binding numbers tell the lists apart */
            for (int i = 0; i < g_ndtex; i++) { TSK((uintptr_t)g_dtex[i].view); TSK((uintptr_t)g_dtex[i].smp); TSK(g_dtex[i].layout); }
#undef TSK
            if (!key) key = 1;
            for (slot = (unsigned)key & 4095; g_tset[slot].gen == g_tset_gen && g_tset[slot].key != key; slot = (slot + 1) & 4095) {}
            /* session 4: a hash hit is confirmed by comparing the whole list (layout, views, samplers, image layouts); a
             * different list with the same hash gets a set of its own and is counted */
            int hit = g_tset[slot].gen == g_tset_gen && g_tset[slot].key == key;
            if (hit && (g_tset[slot].dl != p->dl[1] || g_tset[slot].n != g_ndtex || memcmp(&g_tset_list[g_tset[slot].off], g_dtex, sizeof g_dtex[0] * (size_t)g_ndtex))) { hit = 0; R.tset_collisions++; slot = 4096; }
            if (hit) { sets[1] = g_tset[slot].set; R.sets_reused++; }
            else {
                int n1 = 0;
                sets[1] = set_alloc(p->dl[1]);
                for (int j = 0; j < nsv; j++) {
                    VStage *v = sv[j];
                    for (int i = 0; i < v->nsmp; i++) {
                        ii[it].sampler = g_dtex[it].smp; ii[it].imageView = g_dtex[it].view; ii[it].imageLayout = g_dtex[it].layout;
                        memset(&w[n1], 0, sizeof w[n1]);
                        w[n1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[n1].dstSet = sets[1]; w[n1].dstBinding = v->smp[i].binding; w[n1].descriptorCount = 1;
                        w[n1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[n1].pImageInfo = &ii[it]; n1++; it++;
                    }
                }
                for (int j = 0; j < nsv; j++) {      /* [witchtime] storage images */
                    int s = sx[j];
                    VStage *v = sv[j];
                    for (unsigned k = 0; k < 8; k++) {
                        if (!(v->images >> k & 1)) continue;
                        ii[it].sampler = VK_NULL_HANDLE; ii[it].imageView = g_dtex[it].view; ii[it].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                        memset(&w[n1], 0, sizeof w[n1]);
                        w[n1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[n1].dstSet = sets[1]; w[n1].dstBinding = 40u * (unsigned)s + 32 + k; w[n1].descriptorCount = 1;
                        w[n1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; w[n1].pImageInfo = &ii[it]; n1++; it++;
                    }
                }
                vkUpdateDescriptorSets(V.device, (uint32_t)n1, w, 0, NULL);
                if (slot < 4096 && g_tset_used < 3000 && g_tset_list_used + g_ndtex <= (int)(sizeof g_tset_list / sizeof g_tset_list[0])) {
                    g_tset[slot].key = key; g_tset[slot].set = sets[1]; g_tset[slot].gen = g_tset_gen; g_tset[slot].dl = p->dl[1]; g_tset[slot].n = g_ndtex; g_tset[slot].off = g_tset_list_used;
                    memcpy(&g_tset_list[g_tset_list_used], g_dtex, sizeof g_dtex[0] * (size_t)g_ndtex);
                    g_tset_list_used += g_ndtex; g_tset_used++;
                }
            }
            if (!dsh_on() || sets[1] != g_dsh_tset || p->layout != g_dsh_tset_lay) {
                uint32_t first = sets[0] ? 0 : 1;
                vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, first, 2 - first, sets + first, 0, NULL);
                sets[0] = VK_NULL_HANDLE;          /* both changed: one command binds both */
                g_dsh_tset = sets[1]; g_dsh_tset_lay = p->layout; g_dsh_sent++;
            } else g_dsh_kept++;
        }
        if (sets[0]) vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 1, sets, 0, NULL);
        PT(9);
    }
    {   uint32_t pc[5] = {(uint32_t)R.alpha_func, 0, 0, 0, 0};
        memcpy(&pc[1], &R.alpha_ref, 4); memcpy(&pc[2], &R.point_size, 4);
        if (RS_ON) {                               /* track O: mx_fcs = game pixels per image pixel of this pass (fragment stages translated with screen_scale); points shrink with the image */
            int own = g_fs_small && !g_fs_screen;      /* [witchtime] a pattern, no screen image: the image's own pixels (the dither, above) */
            float fcs = R.pass_rs && !own ? 1.0f / R.pass_sx : 1.0f, fcy = R.pass_rs && !own ? 1.0f / R.pass_sy : 1.0f, ps = R.pass_rs ? R.point_size * R.pass_sx : R.point_size;
            memcpy(&pc[3], &fcs, 4); memcpy(&pc[4], &fcy, 4); memcpy(&pc[2], &ps, 4);
        }
        if (!dsh_on() || !g_dsh_pc_ok || g_dsh_pc_lay != p->layout || memcmp(g_dsh_pc, pc, 20)) {
            vkCmdPushConstants(R.cmd, p->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20, pc);
            memcpy(g_dsh_pc, pc, 20); g_dsh_pc_lay = p->layout; g_dsh_pc_ok = 1; g_dsh_sent++;
        } else g_dsh_kept++;
    }
    PT(10);
    if (drawlog_on()) {                            /* TEST ONLY: WT_VK_DRAWLOG */
        static long long n, fr;
        if (fr != nvn_front_frame_next()) { fr = nvn_front_frame_next(); n = 0; }
        printf("DLD f%lld #%lld prim=%u vs=#%d fs=#%d vsrc=%016llx fsrc=%016llx nattr=%d vattr=", fr, n++, prim, R.prog[0] ? R.prog[0]->serial : -1, R.prog[1] ? R.prog[1]->serial : -1,
               (unsigned long long)vs->h, fs ? (unsigned long long)fs->h : 0ull, R.nattr);
        for (int i = 0; i < R.nattr && i < 16; i++) printf("%x:%u%s", R.vattr[i] & 0xff, (R.vattr[i] >> 14) & 0xffff, i + 1 < R.nattr ? "," : "");
        printf(" ds=%llx blend_on=%x b0=%u,%u,%u,%u,%u,%u logic=%u chanmask=%x alpha=%d,%g poly=%u,%u,%u,%u pass=%dx%d rs=%d ncol=%d ct=%p cfmt=0x%x depth=%d dfmt=0x%x vp=%g,%g,%g,%g sc=%d,%d,%d,%d(%d) ubo=",
               (unsigned long long)R.ds, R.blend_on, R.blend[0][0], R.blend[0][1], R.blend[0][2], R.blend[0][3], R.blend[0][4], R.blend[0][5], R.logic, R.chanmask, R.alpha_func, R.alpha_ref,
               R.poly[0], R.poly[1], R.poly[2], R.poly[3], R.pass_w, R.pass_h, R.pass_rs, R.ncol, R.ncol ? (void *)R.col[0].tex : NULL, R.ncol && R.col[0].tex ? R.col[0].tex->b.format : 0, R.depth.tex != NULL, R.depth.tex ? R.depth.tex->b.format : 0,
               R.viewport[0], R.viewport[1], R.viewport[2], R.viewport[3], R.scissor[0], R.scissor[1], R.scissor[2], R.scissor[3], R.have_scissor);
        for (int s = 0; s < (fs ? 2 : 1); s++) { VStage *v = s ? fs : vs; printf("  %s stage: ssbos 0x%x written 0x%x cbufs 0x%x images 0x%x from_rec %d\n", s ? "fs" : "vs", v->ssbos, v->ssbo_w, v->cbufs, v->images, v->from_rec); for (unsigned k = 0; k < 16; k++) if (v->ssbos >> k & 1) drawlog_ssbo(s ? "fs" : "vs", (int)k, R.ssbo[s][k], (int)(v->ssbo_w >> k & 1)); }      /* [witchtime] */
        for (int s = 0; s < (fs ? 2 : 1); s++) { VStage *v = s ? fs : vs; Stage *st = &R.prog[s]->st[s];
            for (int k = 1; k < 18; k++) if (v->cbufs >> k & 1) {
                if (k == 1) printf("%c1:code+%x ", s ? 'f' : 'v', st->ctl[3]);
                else if (k == 2) printf("%c2:c2 ", s ? 'f' : 'v');
                else printf("%c%d:%llx+%llx ", s ? 'f' : 'v', k, (unsigned long long)R.ubo[s][k - 3].addr, (unsigned long long)R.ubo[s][k - 3].size); } }
        printf("\n");
        if (getenv("WT_VK_DLUBO")) {     /* [witchtime] TEST ONLY: WT_VK_DLUBO=<bank>,<bytes>: that vertex stage bank as floats, as the CPU left it */
            int k = 0, n = 0; sscanf(getenv("WT_VK_DLUBO"), "%d,%d", &k, &n);
            if (k >= 3 && R.ubo[0][k - 3].addr && (vs->cbufs >> k & 1)) { const float *w = (const float *)P(R.ubo[0][k - 3].addr); printf("DLU c%d:", k); for (int i = 0; i < n / 4; i++) printf("%s%g", i % 14 ? " " : "\n  ", w[i]); printf("\n"); }
        }
        static int full = -1;                      /* [witchtime] TEST ONLY: WT_DRAWLOG_FULL=1: the fragment stage's constant buffers as the CPU left them */
        if (full < 0) full = getenv("WT_DRAWLOG_FULL") != NULL;
        for (int k = 3; full && fs && k < 18; k++) if (fs->cbufs >> k & 1 && R.ubo[1][k - 3].addr) {
            const float *f = (const float *)(uintptr_t)R.ubo[1][k - 3].addr;
            unsigned n = (unsigned)(R.ubo[1][k - 3].size / 4); if (n > 96) n = 96;
            printf("  DLU f%d:", k);
            for (unsigned i = 0; i < n; i++) printf(" %g", f[i]);
            printf("\n");
        }
    }
    if (stores) { R.pass_stores = 1; g_gpu_writes++; }      /* [witchtime] pass_end makes the writes visible; indirect_src waits again */
    g_dp_fs_stores = fs && fs->images && !fs->ssbo_w;      /* [witchtime] issue 147 (rs_store_low): a stage that also writes buffers would write them twice */
    {
        int vs_s = R.prog[0] ? R.prog[0]->serial : -1, fs_s = R.prog[1] ? R.prog[1]->serial : -1;
        if (!R.pass_draws) { R.pass_first_vs = vs_s; R.pass_first_fs = fs_s; }
        R.pass_draws++; R.pass_last_vs = vs_s; R.pass_last_fs = fs_s; R.pass_last_vs_hb = vs->hb; R.pass_last_fs_hb = fs ? fs->hb : 0;
        if (tess) R.pass_flags |= 2u;
        if (R.depth_clamp) R.pass_flags |= 4u;
        if (from_cb) R.pass_flags |= 8u;
        if (img_stores) R.pass_flags |= 16u;
        if (g_dw_n) R.pass_flags |= 32u;
    }
    ckpt(0, vs, fs, tes);                          /* [issue 26] */
    for (int i = 0; i < g_dw_n; i++) if (g_dw_cb[i]->state == 1 && R.recording) { g_dw_cb[i]->wserial = R.serial + 1; if (cbrb_overlaps(g_dw_cb[i]->addr, g_dw_cb[i]->size)) g_dw_cb[i]->rb_dirty = 1; }
    return 1;
}

/* The pass formats of a target set as the pipeline key holds them (also used by the look-ahead of nvn_vk_m4.c on targets
 * that are not bound yet). Returns 0 when one of the images does not exist yet. */
static int pkey_targets_of(PKey *k, int ncol, const TargetRef *col, const TargetRef *depth) {
    int all = 1;
    k->ncolor = (uint8_t)ncol; k->samples = 1;
    for (int i = 0; i < ncol; i++) {
        if (!col[i].tex || col[i].tex->dead) continue;
        VTex *vt = col[i].tex->vk;
        if (!vt) { all = 0; continue; }
        if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) continue;
        k->cfmt[i] = (int32_t)target_vkfmt(&col[i], vt); k->samples = (uint8_t)vt->samples;
    }
    if (depth->tex && !depth->tex->dead) { VTex *vt = depth->tex->vk; if (!vt) all = 0; else if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { k->dfmt = (int32_t)vt->fmt; k->samples = (uint8_t)vt->samples; } }
    return all;
}
static void pkey_targets(PKey *k) { pkey_targets_of(k, R.ncol, R.col, &R.depth); if (R.in_pass && !R.pass_has_depth) k->dfmt = 0; }
#if 0   /* session 3's form */
static void pkey_targets(PKey *k) {
    k->ncolor = (uint8_t)R.ncol; k->samples = 1;
    for (int i = 0; i < R.ncol; i++) if (R.col[i].tex && R.col[i].tex->vk) { VTex *vt = R.col[i].tex->vk; int ex, dec; VkFormat f = vt->fmt; if ((R.col[i].view.set & 0x84) == 0x84 && R.col[i].view.format) { VkFormat f2 = tex_vkfmt(R.col[i].view.format, &ex, &dec); if (f2 && !ex && !dec) f = f2; } k->cfmt[i] = (int32_t)f; k->samples = (uint8_t)vt->samples; }
    if (R.depth.tex && R.depth.tex->vk) { VTex *vt = R.depth.tex->vk; k->dfmt = (int32_t)vt->fmt; k->samples = (uint8_t)vt->samples; }
}
#endif
/* ClearDepthStencil with a stencil mask that is not all bits: Vulkan's clears have no mask, so one triangle over the
 * rectangle replaces the masked bits (no colour, no depth). The pass is active. */
static void stencil_clear_masked(uint32_t mask, uint32_t value, int sx, int sy, int sw, int sh) {
    static VStage *vs;
    PKey k;
    if (!vs) {
        vs = calloc(1, sizeof *vs);
        vs->id = ++g_vstage_ids; vs->ok = 1; vs->stage = -1;
        vs->mod = module_from_glsl(0, "#version 460\nvoid main() { gl_Position = vec4(vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0, 0.0, 1.0); }\n", "internal stencil clear", &g_spv_unused);
        if (!vs->mod) vkd_fail("the internal stencil-clear vertex shader does not compile");
        vs->next = g_vstage[0]; g_vstage[0] = vs;
    }
    memset(&k, 0, sizeof k);
    k.vs = vs->id; k.sample_mask = 0xffffffffu; k.topo_class = 2; k.poly = 2; k.logic = 3;
    pkey_targets(&k);
    Pipe *p = pipe_get(&k, vs, NULL);
    if (!p || !p->p) return;                       /* finding 120: no pipeline (the driver refused it): the masked clear is left out */
    VkViewport vp = {0, 0, (float)R.pass_w, (float)R.pass_h, 0, 1};
    VkRect2D sc = {{sx, sy}, {(uint32_t)sw, (uint32_t)sh}};
    float zero4[4] = {0, 0, 0, 0};
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->p);
    if (D.has_eds3) {                              /* session 4: what the key held (no colour written, no blending, fill, every sample) is dynamic state now */
        VkBool32 en[8] = {0};
        VkColorBlendEquationEXT eq[8];
        VkColorComponentFlags wm[8] = {0};
        VkSampleMask all = 0xffffffffu;
        uint32_t n = V.props.limits.maxColorAttachments < 8 ? V.props.limits.maxColorAttachments : 8;
        for (int i = 0; i < 8; i++) { eq[i].srcColorBlendFactor = eq[i].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; eq[i].dstColorBlendFactor = eq[i].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO; eq[i].colorBlendOp = eq[i].alphaBlendOp = VK_BLEND_OP_ADD; }
        vkCmdSetColorBlendEnableEXT(R.cmd, 0, n, en); vkCmdSetColorBlendEquationEXT(R.cmd, 0, n, eq); vkCmdSetColorWriteMaskEXT(R.cmd, 0, n, wm);
        vkCmdSetPolygonModeEXT(R.cmd, VK_POLYGON_MODE_FILL); if (D.dyn_a2c) vkCmdSetAlphaToCoverageEnableEXT(R.cmd, VK_FALSE); vkCmdSetSampleMaskEXT(R.cmd, (VkSampleCountFlagBits)(k.samples ? k.samples : 1), &all);
        if (D.f2.features.depthClamp) vkCmdSetDepthClampEnableEXT(R.cmd, VK_FALSE);
        R.dyn3_dirty = 1;
    }
    vkCmdSetViewport(R.cmd, 0, 1, &vp); vkCmdSetScissor(R.cmd, 0, 1, &sc); vkCmdSetLineWidth(R.cmd, 1.0f); vkCmdSetDepthBias(R.cmd, 0, 0, 0); vkCmdSetBlendConstants(R.cmd, zero4);
    vkCmdSetStencilCompareMask(R.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff); vkCmdSetStencilWriteMask(R.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, mask); vkCmdSetStencilReference(R.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, value);
    vkCmdSetCullMode(R.cmd, VK_CULL_MODE_NONE); vkCmdSetFrontFace(R.cmd, VK_FRONT_FACE_COUNTER_CLOCKWISE); vkCmdSetPrimitiveTopology(R.cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    vkCmdSetDepthTestEnable(R.cmd, VK_FALSE); vkCmdSetDepthWriteEnable(R.cmd, VK_FALSE); vkCmdSetDepthCompareOp(R.cmd, VK_COMPARE_OP_ALWAYS); vkCmdSetStencilTestEnable(R.cmd, VK_TRUE);
    vkCmdSetStencilOp(R.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS);
    vkCmdSetDepthBiasEnable(R.cmd, VK_FALSE); vkCmdSetPrimitiveRestartEnable(R.cmd, VK_FALSE); vkCmdSetRasterizerDiscardEnable(R.cmd, VK_FALSE);
    if (D.f2.features.depthBounds) { vkCmdSetDepthBoundsTestEnable(R.cmd, VK_FALSE); vkCmdSetDepthBounds(R.cmd, 0.0f, 1.0f); }
    if (D.has_vids) vkCmdSetVertexInputEXT(R.cmd, 0, NULL, 0, NULL);      /* without the extension: layout 0 of the key, no vertex input */
    vkCmdDraw(R.cmd, 3, 1, 0, 0);
    R.pipe_bound = NULL; R.dyn_dirty = 1;
    dsh_forget();
}

/* ---------------------------------------------------------------- copies */
/* CopyBufferToTexture and WriteTexels: texels from memory into a region of one level. The image is not synchronised
 * with the texture's own memory first (the OpenGL path does not either). */
static void write_region(Tex *t, const View *vp, const int *r, const void *data, int64_t row_stride, int64_t image_stride) {
    View v;
    memset(&v, 0, sizeof v);
    if (vp) v = *vp;
    VTex *vt = vt_get2(t, 0);
    if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT || vt->decode || vt->expand) { nvn_vk_missing("CopyBufferToTexture / WriteTexels into a depth, ASTC-decoded or 3-component texture"); return; }
    int level = (v.set & 0x81) == 0x81 ? v.lvl0 : 0, layer = (v.set & 0x82) == 0x82 ? v.lay0 : 0, depth = r[5] > 0 ? r[5] : 1;
    if (t->b.target != 2 && t->b.target != 4 && t->b.target != 9 && t->b.target != 8) layer = 0; else if (t->b.target != 2) layer += r[2];
    uint64_t rowlen = row_stride && vt->bw == 1 ? (uint64_t)(row_stride / vt->bpb) : 0, rows = image_stride && row_stride && vt->bw == 1 ? (uint64_t)(image_stride / row_stride) : 0;
    uint64_t bw = ((uint64_t)(rowlen ? rowlen : (uint64_t)r[3]) + vt->bw - 1) / vt->bw, bh = ((uint64_t)(rows ? rows : (uint64_t)r[4]) + vt->bh - 1) / vt->bh, size = bw * bh * vt->bpb * (uint64_t)depth;
    uint64_t off = ring_raw_host(data, size);
    pass_end(); cmd_begin();
    if (vt->rs || vt->gfmt) { rs_upload(vt, level, layer, off, (uint32_t)rowlen, (uint32_t)rows, r[0], r[1], r[3], r[4]); t->gpu_written = 1; t->uploaded = 1; return; }      /* track O; [witchtime] from Moon River #152: 8 bits */
    vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.bufferOffset = off; c.bufferRowLength = (uint32_t)rowlen; c.bufferImageHeight = (uint32_t)rows;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.mipLevel = (uint32_t)level; c.imageSubresource.baseArrayLayer = vt->is3d ? 0 : (uint32_t)layer; c.imageSubresource.layerCount = 1;
    c.imageOffset.x = r[0]; c.imageOffset.y = r[1]; c.imageOffset.z = vt->is3d ? r[2] : 0;
    c.imageExtent.width = (uint32_t)r[3]; c.imageExtent.height = (uint32_t)r[4]; c.imageExtent.depth = (uint32_t)(vt->is3d ? depth : 1);
    vkCmdCopyBufferToImage(R.cmd, R.ring, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    vt->put_gen++;
    t->gpu_written = 1; t->uploaded = 1;
}
static void copy_buf_tex(const Cmd *m) {
    Tex *t = P(m->a[1]);
    View v;
    int r[6];
    if (!t || t->dead || !m->a[0]) return;
    memcpy(&v, BLOB(m), sizeof v); memcpy(r, BLOB(m) + 24, 24);
    write_region(t, &v, r, P(m->a[0]), (int64_t)m->a[5], (int64_t)m->a[6]);     /* PR #14 (xtlg511): the strides of its own command buffer (nvn_gl.c cmd_copy_buf_tex) */
}
static void vk_write_texels(void *arg) {
    WriteJob *j = arg;
    if (V.alive && j->tex && !j->tex->dead) write_region(j->tex, j->has_view ? &j->view : NULL, j->region, j->data, j->row_stride, 0);
}
/* Session 5. CopyTextureToBuffer, ReadTexels, the movie maker's present: a region of one level to host memory, as the
 * OpenGL path's glGetTextureSubImage (tight rows, or the given row / image strides). Synchronous: the command buffer is
 * submitted and waited for (these calls are rare: album, replays, screenshots). Returns the bytes written, 0 when it stopped. */
static size_t read_region(Tex *t, const View *vp, const int *r, void *out, int64_t row_stride, int64_t image_stride) {
    VTex *vt = vt_get(t);
    if (vt->decode || vt->expand || vt->samples > 1) { nvn_vk_missing("ReadTexels / CopyTextureToBuffer of an ASTC-decoded, 3-component or multisample texture"); return 0; }
    if (vt->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) { nvn_vk_missing("ReadTexels / CopyTextureToBuffer of a combined depth-stencil texture"); return 0; }
    int level = vp && (vp->set & 0x81) == 0x81 ? vp->lvl0 : 0, layer = vp && (vp->set & 0x82) == 0x82 ? vp->lay0 : 0, depth = r[5] > 0 ? r[5] : 1;
    uint64_t rowlen = row_stride && vt->bw == 1 ? (uint64_t)(row_stride / vt->bpb) : 0, rows = image_stride && row_stride && vt->bw == 1 ? (uint64_t)(image_stride / row_stride) : 0;
    uint64_t bw = ((uint64_t)(rowlen ? rowlen : (uint64_t)r[3]) + vt->bw - 1) / vt->bw, bh = ((uint64_t)(rows ? rows : (uint64_t)r[4]) + vt->bh - 1) / vt->bh, size = bw * bh * vt->bpb * (uint64_t)depth;
    if (!size) return 0;
    VMem mem;
    VkBuffer buf = vbuf_new(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &mem);
    VkBufferImageCopy c;
    pass_end(); cmd_begin();
    VkImageLayout was = vt->layout;
    vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    memset(&c, 0, sizeof c);
    c.bufferRowLength = (uint32_t)rowlen; c.bufferImageHeight = (uint32_t)rows;
    c.imageSubresource.aspectMask = vt->aspect; c.imageSubresource.mipLevel = (uint32_t)level; c.imageSubresource.baseArrayLayer = vt->is3d ? 0 : (uint32_t)(layer + r[2]); c.imageSubresource.layerCount = vt->is3d ? 1 : (uint32_t)depth;
    c.imageOffset.x = r[0]; c.imageOffset.y = r[1]; c.imageOffset.z = vt->is3d ? r[2] : 0;
    c.imageExtent.width = (uint32_t)r[3]; c.imageExtent.height = (uint32_t)r[4]; c.imageExtent.depth = (uint32_t)(vt->is3d ? depth : 1);
    if (vt->rs || vt->gfmt) {                      /* track O: the game reads ITS rectangle: the image's part of it is blitted up to a temporary image of that size ([witchtime] from Moon River #152: of 8 bits) */
        int lw = lvl_(vt->w, level), lh = lvl_(vt->h, level);
        VkImageBlit b;
        if (r[3] <= 0 || r[4] <= 0 || !fmt_supported(vt->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
            nvn_vk_missing("resolution scale: ReadTexels / CopyTextureToBuffer of a scaled texture whose format cannot be blitted");
            if (was != VK_IMAGE_LAYOUT_UNDEFINED) vt_layout(vt, was);
            vkDestroyBuffer(V.device, buf, NULL); vmem_free(mem);
            return 0;
        }
        VTex *tmp = rs_temp(vt, r[3], r[4]);
        memset(&b, 0, sizeof b);
        b.srcSubresource.aspectMask = vt->aspect; b.srcSubresource.mipLevel = (uint32_t)level; b.srcSubresource.baseArrayLayer = (uint32_t)(layer + r[2]); b.srcSubresource.layerCount = 1;
        b.dstSubresource.aspectMask = vt->aspect; b.dstSubresource.layerCount = 1;
        b.srcOffsets[0].x = rs_edge(r[0], vt->sx, lw); b.srcOffsets[0].y = rs_edge(r[1], vt->sy, lh); b.srcOffsets[1].x = rs_edge(r[0] + r[3], vt->sx, lw); b.srcOffsets[1].y = rs_edge(r[1] + r[4], vt->sy, lh); b.srcOffsets[1].z = 1;
        if (b.srcOffsets[1].x <= b.srcOffsets[0].x) b.srcOffsets[1].x = b.srcOffsets[0].x + 1; if (b.srcOffsets[1].y <= b.srcOffsets[0].y) b.srcOffsets[1].y = b.srcOffsets[0].y + 1;
        if (b.srcOffsets[1].x > lw) { b.srcOffsets[0].x = lw - 1; b.srcOffsets[1].x = lw; } if (b.srcOffsets[1].y > lh) { b.srcOffsets[0].y = lh - 1; b.srcOffsets[1].y = lh; }
        b.dstOffsets[1].x = r[3]; b.dstOffsets[1].y = r[4]; b.dstOffsets[1].z = 1;
        vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdBlitImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, rs_filter(vt));
        vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        c.imageSubresource.mipLevel = 0; c.imageSubresource.baseArrayLayer = 0; c.imageSubresource.layerCount = 1; c.imageOffset.x = c.imageOffset.y = c.imageOffset.z = 0;
        vkCmdCopyImageToBuffer(R.cmd, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &c);
        g_rs_down++;
    } else
    vkCmdCopyImageToBuffer(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &c);
    if (was != VK_IMAGE_LAYOUT_UNDEFINED) vt_layout(vt, was);
    LONG64 rt0 = tk();
    cmd_wait_all();
    LONG64 rt1 = tk();
    memcpy(out, mem.map, (size_t)size);
    {   /* [Recomps#1] the first large read-backs, timed: GPU wait vs copy (finding 81) */
        static LONG said;
        if (size >= (1u << 20) && InterlockedIncrement(&said) <= 4) { LARGE_INTEGER f; QueryPerformanceFrequency(&f);
            printf("nvn_vk: read-back of %llu KB: GPU wait %.2f ms, copy %.2f ms\n",(unsigned long long)(size >> 10), (double)(rt1 - rt0) * 1000.0 / (double)f.QuadPart, (double)(tk() - rt1) * 1000.0 / (double)f.QuadPart); }
    }
    vkDestroyBuffer(V.device, buf, NULL); vmem_free(mem);
    R.readbacks++;
    return (size_t)size;
}
static void vk_read_texels(void *arg) {
    ReadJob *j = arg;
    if (!V.alive || !j->tex || j->tex->dead) return;
    if (j->to_pool) { nvn_vk_missing("nvnTextureInvalidateTexels (rendered texels written back into the texture's pool memory)"); return; }
    cb_sync();
    read_region(j->tex, j->has_view ? &j->view : NULL, j->region, j->out, j->row_stride, j->image_stride);
}
/* [issue 398] Scaled/flipped depth blit fallback when the GPU lacks BLIT_SRC or BLIT_DST for the depth format
 * (e.g. D32_SFLOAT_S8_UINT on Intel UHD 620/630/770: VUID-vkCmdBlitImage-dstImage-02000). Copies the depth aspect
 * through temporary R32_UINT / R16_UINT colour images via transfers + nearest blit, with zero GPU stalls. */
static VTex *tmp_color_image(VkFormat fmt, int bpb, int w, int h) {
    VTex *vt = calloc(1, sizeof *vt);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements rq;
    vt->magic = 0x56544558; vt->fmt = fmt; vt->aspect = VK_IMAGE_ASPECT_COLOR_BIT; vt->w = w; vt->h = h; vt->d = 1; vt->levels = 1; vt->layers = 1; vt->samples = 1;
    vt->bpb = bpb; vt->bw = 1; vt->bh = 1;
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent.width = (uint32_t)w; ci.extent.height = (uint32_t)h; ci.extent.depth = 1; ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKC(vkCreateImage(V.device, &ci, NULL, &vt->img));
    vkGetImageMemoryRequirements(V.device, vt->img, &rq);
    vt->mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VKC(vkBindImageMemory(V.device, vt->img, vt->mem.mem, vt->mem.off));
    vt->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    vt->next = g_vtex_all; if (g_vtex_all) g_vtex_all->prev = vt; g_vtex_all = vt;
    R.images_live++;
    vt_garbage(vt);
    return vt;
}
static int blit_depth_via_color(VTex *vs, VTex *vd, const VkImageBlit *b) {
    int dbpp = vs->fmt == VK_FORMAT_D16_UNORM ? 2 : (vs->fmt == VK_FORMAT_D32_SFLOAT || vs->fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) ? 4 : 0;
    if (!dbpp || vs->fmt != vd->fmt || vs->is3d || vd->is3d) return 0;
    VkFormat cfmt = dbpp == 2 ? VK_FORMAT_R16_UINT : VK_FORMAT_R32_UINT;
    if (!fmt_supported(cfmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) return 0;
    int sx0 = b->srcOffsets[0].x < b->srcOffsets[1].x ? b->srcOffsets[0].x : b->srcOffsets[1].x;
    int sy0 = b->srcOffsets[0].y < b->srcOffsets[1].y ? b->srcOffsets[0].y : b->srcOffsets[1].y;
    int sw = abs(b->srcOffsets[1].x - b->srcOffsets[0].x), sh = abs(b->srcOffsets[1].y - b->srcOffsets[0].y);
    int dx0 = b->dstOffsets[0].x < b->dstOffsets[1].x ? b->dstOffsets[0].x : b->dstOffsets[1].x;
    int dy0 = b->dstOffsets[0].y < b->dstOffsets[1].y ? b->dstOffsets[0].y : b->dstOffsets[1].y;
    int dw = abs(b->dstOffsets[1].x - b->dstOffsets[0].x), dh = abs(b->dstOffsets[1].y - b->dstOffsets[0].y);
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return 1;
    uint64_t sb = ((uint64_t)sw * (uint64_t)sh * (uint64_t)dbpp + 255ull) & ~255ull;
    uint64_t db = (uint64_t)dw * (uint64_t)dh * (uint64_t)dbpp;
    if (sb + db > R.ring_size / 4) return 0;
    uint64_t boff = ring_raw_host(NULL, sb + db);      /* before cmd_begin / tmp_color_image: a ring wrap submits */
    pass_end(); cmd_begin();
    bc_mark(BC_BLIT, (int)vs->fmt, (int)vd->fmt, sw, sh, (uint32_t)dw, (uint32_t)dh, 3, 0, 0);
    vt_layout(vs, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VTex *ts = tmp_color_image(cfmt, dbpp, sw, sh), *td = tmp_color_image(cfmt, dbpp, dw, dh);
    VkBufferImageCopy c = {0};
    c.bufferOffset = boff;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; c.imageSubresource.mipLevel = b->srcSubresource.mipLevel;
    c.imageSubresource.baseArrayLayer = b->srcSubresource.baseArrayLayer; c.imageSubresource.layerCount = 1;
    c.imageOffset.x = sx0; c.imageOffset.y = sy0; c.imageExtent.width = (uint32_t)sw; c.imageExtent.height = (uint32_t)sh; c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(R.cmd, vs->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, R.ring, 1, &c);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vt_layout(ts, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.mipLevel = 0; c.imageSubresource.baseArrayLayer = 0;
    c.imageOffset.x = 0; c.imageOffset.y = 0;
    vkCmdCopyBufferToImage(R.cmd, R.ring, ts->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    vt_layout(ts, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vt_layout(td, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit cb = {0};
    cb.srcSubresource.aspectMask = cb.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    cb.srcSubresource.layerCount = cb.dstSubresource.layerCount = 1;
    int fx = (b->srcOffsets[1].x < b->srcOffsets[0].x) ^ (b->dstOffsets[1].x < b->dstOffsets[0].x);
    int fy = (b->srcOffsets[1].y < b->srcOffsets[0].y) ^ (b->dstOffsets[1].y < b->dstOffsets[0].y);
    cb.srcOffsets[0].x = 0; cb.srcOffsets[0].y = 0; cb.srcOffsets[1].x = sw; cb.srcOffsets[1].y = sh; cb.srcOffsets[1].z = 1;
    cb.dstOffsets[0].x = fx ? dw : 0; cb.dstOffsets[0].y = fy ? dh : 0; cb.dstOffsets[1].x = fx ? 0 : dw; cb.dstOffsets[1].y = fy ? 0 : dh; cb.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, ts->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, td->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cb, VK_FILTER_NEAREST);
    vt_layout(td, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    c.bufferOffset = boff + sb; c.imageExtent.width = (uint32_t)dw; c.imageExtent.height = (uint32_t)dh;
    vkCmdCopyImageToBuffer(R.cmd, td->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, R.ring, 1, &c);
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vt_layout(vd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; c.imageSubresource.mipLevel = b->dstSubresource.mipLevel;
    c.imageSubresource.baseArrayLayer = b->dstSubresource.baseArrayLayer;
    c.imageOffset.x = dx0; c.imageOffset.y = dy0;
    vkCmdCopyBufferToImage(R.cmd, R.ring, vd->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    return 1;
}
static void blit_tex(Tex *s, const View *sv, const int *sr, Tex *d, const View *dv, const int *dr, int linear) {
    VTex *vs = vt_get(s), *vd = vt_get(d);
    VkImageBlit b;
    d->gpu_written = 1;
    if (vs == vd) { nvn_vk_missing("CopyTextureToTexture within one texture"); return; }
    pass_end(); cmd_begin();
    vt_layout(vs, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vt_layout(vd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = vs->aspect; b.srcSubresource.mipLevel = sv && (sv->set & 0x81) == 0x81 ? (uint32_t)sv->lvl0 : 0; b.srcSubresource.baseArrayLayer = sv && (sv->set & 0x82) == 0x82 && !vs->is3d ? (uint32_t)sv->lay0 : 0; b.srcSubresource.layerCount = 1;
    b.dstSubresource.aspectMask = vd->aspect; b.dstSubresource.mipLevel = dv && (dv->set & 0x81) == 0x81 ? (uint32_t)dv->lvl0 : 0; b.dstSubresource.baseArrayLayer = dv && (dv->set & 0x82) == 0x82 && !vd->is3d ? (uint32_t)dv->lay0 : 0; b.dstSubresource.layerCount = 1;
    b.srcOffsets[0].x = sr[0]; b.srcOffsets[0].y = sr[1]; b.srcOffsets[1].x = sr[0] + sr[3]; b.srcOffsets[1].y = sr[1] + sr[4]; b.srcOffsets[1].z = 1;
    b.dstOffsets[0].x = dr[0]; b.dstOffsets[0].y = dr[1]; b.dstOffsets[1].x = dr[0] + dr[3]; b.dstOffsets[1].y = dr[1] + dr[4]; b.dstOffsets[1].z = 1;
    int rs_sw = sr[3], rs_sh = sr[4], rs_dw = dr[3], rs_dh = dr[4];
    if (vs->rs || vd->rs) {                        /* track O: the game's rectangles on the scaled images */
        if (vs->rs) {
            int lw = lvl_(vs->w, (int)b.srcSubresource.mipLevel), lh = lvl_(vs->h, (int)b.srcSubresource.mipLevel);
            b.srcOffsets[0].x = rs_edge(sr[0], vs->sx, lw); b.srcOffsets[0].y = rs_edge(sr[1], vs->sy, lh); b.srcOffsets[1].x = rs_edge(sr[0] + sr[3], vs->sx, lw); b.srcOffsets[1].y = rs_edge(sr[1] + sr[4], vs->sy, lh);
            rs_sw = b.srcOffsets[1].x - b.srcOffsets[0].x; rs_sh = b.srcOffsets[1].y - b.srcOffsets[0].y;
        }
        if (vd->rs) {
            int lw = lvl_(vd->w, (int)b.dstSubresource.mipLevel), lh = lvl_(vd->h, (int)b.dstSubresource.mipLevel);
            b.dstOffsets[0].x = rs_edge(dr[0], vd->sx, lw); b.dstOffsets[0].y = rs_edge(dr[1], vd->sy, lh); b.dstOffsets[1].x = rs_edge(dr[0] + dr[3], vd->sx, lw); b.dstOffsets[1].y = rs_edge(dr[1] + dr[4], vd->sy, lh);
            rs_dw = b.dstOffsets[1].x - b.dstOffsets[0].x; rs_dh = b.dstOffsets[1].y - b.dstOffsets[0].y;
        }
        if (!rs_sw || !rs_sh || !rs_dw || !rs_dh) return;
        g_rs_blits++;
    }
    if (vs->aspect != vd->aspect) { nvn_vk_missing("CopyTextureToTexture between a colour and a depth format"); return; }
    if (vs->samples > 1 && vd->samples == 1 && vs->aspect == VK_IMAGE_ASPECT_COLOR_BIT && rs_sw == rs_dw && rs_sh == rs_dh && (vs->fmt == vd->fmt || vs->fmt == vd->gfmt)) {
        VkImageResolve rv;
        memset(&rv, 0, sizeof rv);
        rv.srcSubresource = b.srcSubresource; rv.dstSubresource = b.dstSubresource; rv.srcOffset = b.srcOffsets[0]; rv.dstOffset = b.dstOffsets[0];
        rv.extent.width = (uint32_t)rs_sw; rv.extent.height = (uint32_t)rs_sh; rv.extent.depth = 1;
        if (vs->fmt != vd->fmt) {                  /* [witchtime] from Moon River #152: into a 16-bit target through an 8-bit image (a resolve keeps the format), then a blit */
            VTex *tmp = rs_temp(vd, rs_sw, rs_sh);
            VkImageBlit tb = b;
            memset(&rv.dstSubresource, 0, sizeof rv.dstSubresource); rv.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; rv.dstSubresource.layerCount = 1; memset(&rv.dstOffset, 0, sizeof rv.dstOffset);
            vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdResolveImage(R.cmd, vs->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rv);
            vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            tb.srcSubresource = rv.dstSubresource; memset(tb.srcOffsets, 0, sizeof tb.srcOffsets); tb.srcOffsets[1].x = rs_sw; tb.srcOffsets[1].y = rs_sh; tb.srcOffsets[1].z = 1;
            vkCmdBlitImage(R.cmd, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vd->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &tb, VK_FILTER_NEAREST);
            return;
        }
        vkCmdResolveImage(R.cmd, vs->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vd->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rv);
        return;
    }
    if (vs->samples > 1 || vd->samples > 1) { nvn_vk_missing("a scaled or depth copy of a multisample texture"); return; }
    {   /* a 1:1 unflipped 2D copy within one format is a vkCmdCopyImage: D32_SFLOAT_S8_UINT (NVN 0x35 on AMD) has
         * TRANSFER_SRC / DST but no BLIT_DST, where a blit is invalid (Moon River issue 28, via Hotel Luigi) */
        int slw = lvl_(vs->w, (int)b.srcSubresource.mipLevel), slh = lvl_(vs->h, (int)b.srcSubresource.mipLevel);
        int dlw = lvl_(vd->w, (int)b.dstSubresource.mipLevel), dlh = lvl_(vd->h, (int)b.dstSubresource.mipLevel);
        if (vs->fmt == vd->fmt && vs->bw == 1 && vs->bh == 1 &&
            !vs->is3d && !vd->is3d && s->b.target != 0 && s->b.target != 3 && d->b.target != 0 && d->b.target != 3 &&
            rs_sw > 0 && rs_sh > 0 && rs_sw == rs_dw && rs_sh == rs_dh &&
            b.srcOffsets[0].x >= 0 && b.srcOffsets[0].y >= 0 && b.srcOffsets[1].x <= slw && b.srcOffsets[1].y <= slh &&
            b.dstOffsets[0].x >= 0 && b.dstOffsets[0].y >= 0 && b.dstOffsets[1].x <= dlw && b.dstOffsets[1].y <= dlh &&
            fmt_supported(vs->fmt, VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) {
            VkImageCopy cp;
            memset(&cp, 0, sizeof cp);
            cp.srcSubresource = b.srcSubresource; cp.dstSubresource = b.dstSubresource;
            cp.srcOffset = b.srcOffsets[0]; cp.dstOffset = b.dstOffsets[0];
            cp.extent.width = (uint32_t)rs_sw; cp.extent.height = (uint32_t)rs_sh; cp.extent.depth = 1;
            bc_mark(BC_BLIT, (int)vs->fmt, (int)vd->fmt, rs_sw, rs_sh, (uint32_t)rs_dw, (uint32_t)rs_dh, 1, 0, 0);
            vkCmdCopyImage(R.cmd, vs->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vd->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
            return;
        }
    }
    if (!fmt_supported(vs->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !fmt_supported(vd->fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
        if ((vs->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && blit_depth_via_color(vs, vd, &b)) {
            static int dbl_log;
            if (dbl_log++ < 4) printf("nvn_vk: scaled depth copy routed via integer colour blit (format %d lacks BLIT_SRC/BLIT_DST)\n", (int)vs->fmt);
            return;
        }
        static int ubl_log;
        if (ubl_log++ < 8) printf("nvn_vk: skipping unsupported vkCmdBlitImage (src fmt %d -> dst fmt %d)\n", (int)vs->fmt, (int)vd->fmt);
        return;
    }
    /* glBlitFramebuffer with FRAMEBUFFER_SRGB off copies the stored values; vkCmdBlitImage converts between an sRGB and a
     * linear format. Same class on both sides = the same values. */
    bc_mark(BC_BLIT, (int)vs->fmt, (int)vd->fmt, rs_sw, rs_sh, (uint32_t)rs_dw, (uint32_t)rs_dh, 2, 0, 0);
    vkCmdBlitImage(R.cmd, vs->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vd->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, linear && vs->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}

/* ---------------------------------------------------------------- replay */
/* Round 17, TEST ONLY (nvn_dt.h, WT_DRAWTAG=1 with WT_SHOT_FIGHT): the draws of the tagged game frame. "DT vk" = the
 * same line the OpenGL back end prints (command data, hashes of guest memory); "DTV" = what THIS back end bound: the hash
 * of the bytes in the Vulkan buffer at the bound offset when the draw was recorded (ring = the stream ring's copy; cb = a
 * compute buffer, whose content at that moment is not what the GPU will read), and the state values set for the draw. */
#include "nvn_dt.h"
int nvn_front_draw_tag(void); int nvn_front_draw_tag_next(void); void nvn_front_draw_tag_clear(void);      /* nvn_gl.c */
static uint64_t g_dt_voff[16];
static VkBuffer g_dt_vb[16];
static void *dt_host(uint64_t a) { return P(a); }
static const uint8_t *dt_map(VkBuffer b) { if (b == R.ring || b == R.ring_gpu) return R.ring_mem.map; for (int i = 0; i < CB_N; i++) if (g_cb[i].state && g_cb[i].buf == b) return g_cb[i].mem.map; return NULL; }
static void dt_vk(int fight, int idx, int ok, const Cmd *m, int indexed, const BufRef *ib) {
    const uint64_t *a = m->a;
    unsigned t = (unsigned)a[1] < 3 ? (unsigned)a[1] : 1;
    if (indexed) dt_line("vk", fight, idx, ok, (unsigned)a[0], (int)t, (int)a[2], a[3], (long long)(int32_t)a[4], (unsigned)a[5], (unsigned)a[6], R.prog, R.nattr, R.vattr, R.vbuf, (const uint32_t *)R.vstream, R.ubo, R.ssbo, dt_host);
    else dt_line("vk", fight, idx, ok, (unsigned)a[0], -1, (int)a[2], 0, (long long)a[1], (unsigned)a[3], (unsigned)a[4], R.prog, R.nattr, R.vattr, R.vbuf, (const uint32_t *)R.vstream, R.ubo, R.ssbo, dt_host);
    printf("DTV %d %d", fight, idx);
    if (indexed && ib) {
        const uint8_t *map = dt_map(ib->buf);
        printf(" ib_bound=%s@%llu:%016llx", ib->buf == R.ring_gpu ? "ring" : "cb", (unsigned long long)ib->off, (unsigned long long)(map ? dt_fnv(map + ib->off, (size_t)ib->size) : 0));
    }
    if (ok) for (int i = 0; i < 16; i++) {
        if (g_dt_voff[i] == ~0ull) continue;
        const uint8_t *map = dt_map(g_dt_vb[i]);
        printf(" s%d_bound=%s@%llu:%016llx", i, g_dt_vb[i] == R.ring_gpu ? "ring" : "cb", (unsigned long long)g_dt_voff[i], (unsigned long long)(map ? dt_fnv(map + g_dt_voff[i], (size_t)R.vbuf[i].size) : 0));
    }
    printf(" | vkfmt");
    for (int i = 0; i < 16 && i < R.nattr; i++) if (R.vattr[i] & 0xff) {
        VkFormat f = vertex_vkfmt((int)(R.vattr[i] & 0xff));
        VkFormatProperties fp; memset(&fp, 0, sizeof fp);
        if (f) vkGetPhysicalDeviceFormatProperties(V.gpu, f, &fp);
        printf(" %d:%d%s", i, (int)f, (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) ? "" : "(NOT a vertex format on this GPU)");
    }
    printf(" | ds=%llx poly=%u,%u,%u,%u polyoff=%g,%g,%g viewport=%g,%g,%g,%g(%d) scissor=%d,%d,%d,%d(%d) drange=%g,%g dclamp=%d restart=%d discard=%d pass=%dx%d ncol=%d depth=%d chanmask=%x blend_on=%x ring_gen=%u\n",
           (unsigned long long)R.ds, R.poly[0], R.poly[1], R.poly[2], R.poly[3], R.polyoff[0], R.polyoff[1], R.polyoff[2], R.viewport[0], R.viewport[1], R.viewport[2], R.viewport[3], R.have_viewport,
           R.scissor[0], R.scissor[1], R.scissor[2], R.scissor[3], R.have_scissor, R.drange[0], R.drange[1], R.depth_clamp, R.restart, R.rast_discard, R.pass_w, R.pass_h, R.ncol, R.depth.tex != NULL, R.chanmask, R.blend_on, R.gen);
}
/* [Recomps#1] TEST ONLY (shadow flicker): WT_VK_SHLOG=<from>,<to>: in presented frames from..to, every draw whose depth
 * target is Bayonetta 2's shadow map (1024x2048, no colour target) as an "SHL" line, recorded or not, with its state, and
 * every sampling of a 1024x2048 texture as an "SHS" line (at most 6 per frame). */
static int g_shl_from = -2, g_shl_to;
static int shlog_on(void) {
    if (g_shl_from == -2) { const char *e = getenv("WT_VK_SHLOG"); g_shl_from = -1; if (e) sscanf(e, "%d,%d", &g_shl_from, &g_shl_to); }
    long long f = nvn_front_frame_next();
    return g_shl_from >= 0 && f >= g_shl_from && f <= g_shl_to;
}
static void shlog_draw(int ok, const Cmd *m, int indexed) {
    Tex *d = R.depth.tex;
    if (!d || d->dead || d->b.width != 1024 || d->b.height != 2048 || R.ncol || !shlog_on()) return;
    const uint64_t *a = m->a;
    printf("SHL %lld ok=%d %s prim=%u count=%d inst=%d vs=#%d fs=#%d targets=%d off=%d ds=%llx poly=%u,%u,%u,%u polyoff=%g,%g,%g vp=%g,%g,%g,%g(%d) sc=%d,%d,%d,%d(%d) drange=%g,%g clamp=%d dtex=%p\n",
           nvn_front_frame_next(), ok, indexed ? "elements" : "arrays", (unsigned)a[0], indexed ? (int)a[2] : (int)a[2], indexed ? (int)a[6] : (int)a[4],
           R.prog[0] ? R.prog[0]->serial : -1, R.prog[1] ? R.prog[1]->serial : -1, R.have_targets, R.render_off, (unsigned long long)R.ds, R.poly[0], R.poly[1], R.poly[2], R.poly[3],
           R.polyoff[0], R.polyoff[1], R.polyoff[2], R.viewport[0], R.viewport[1], R.viewport[2], R.viewport[3], R.have_viewport,
           R.scissor[0], R.scissor[1], R.scissor[2], R.scissor[3], R.have_scissor, R.drange[0], R.drange[1], R.depth_clamp, (void *)d);
    const Range *u = &R.ubo[0][10];                    /* constant buffer 13 of the vertex stage: c13[0] = the fragment stage's range, c13[4..19] = the light matrix */
    if (u->addr && u->size >= 80) {
        const float *c = (const float *)P(u->addr);
        {   /* WT_VK_SHWATCH=<frame>: from that frame on, the hardware write-watch (watch.c) is armed once on this draw's light
             * matrix row (c13[4..5]): the game reuses the slot a few frames later and the report names the guest code that writes it */
            static int wf = -2;
            if (wf == -2) wf = getenv("WT_VK_SHWATCH") ? atoi(getenv("WT_VK_SHWATCH")) : -1;
            if (wf >= 0 && nvn_front_frame_next() >= wf) {
                if (getenv("WT_VK_SHWATCH_PAT")) {      /* "<f> <f> ...[@index]": the reads of a game value instead (shadow parameters) */
                    float pat[16]; int n = 0, at = 0; const char *q = getenv("WT_VK_SHWATCH_PAT"), *atp = strchr(q, '@');
                    while (n < 16 && *q && *q != '@') { char *e2; pat[n] = strtof(q, &e2); if (e2 == q) break; n++; q = e2; while (*q == ' ' || *q == ',') q++; }
                    int which = 0; if (atp) { at = atoi(atp + 1); const char *hp = strchr(atp, '#'); if (hp) which = atoi(hp + 1); }      /* "...@<index>#<match>" */
                    void watch_find_and_arm(const float *pat, int n, int at, int which); watch_find_and_arm(pat, n, at, which);
                } else { void watch_arm_at(uint64_t addr, int len); watch_arm_at(u->addr + 16, 8); }
                wf = -1;
            }
        }
        printf("SHC %lld ubo13=%llx+%llu c0=%g m=", nvn_front_frame_next(), (unsigned long long)u->addr, (unsigned long long)u->size, c[0]);
        for (int k = 4; k < 20; k++) printf("%s%.5g", k > 4 ? "," : "", c[k]);
        const Range *b = &R.ubo[0][2];                 /* constant buffer 5: the bone matrices (3 x 4 floats each); bone 0's translation in light clip space */
        if (b->addr && b->size >= 48) {
            const float *t = (const float *)P(b->addr);
            float X = t[3], Y = t[7], Z = t[11], cx = c[4] * X + c[5] * Y + c[6] * Z + c[7], cy = c[8] * X + c[9] * Y + c[10] * Z + c[11], cz = c[12] * X + c[13] * Y + c[14] * Z + c[15];
            printf(" bone0=%.4g,%.4g,%.4g clip=%.3f,%.3f,%.3f ubo5=%llx", X, Y, Z, cx, cy, cz, (unsigned long long)b->addr);
            {   /* WT_VK_SHMGR=<hex address>: 8 floats of the game's shadow manager there (finding 118: the frustum ratios at +0x824) */
                static uint64_t mg[2] = {1, 0};
                if (mg[0] == 1) { const char *e = getenv("WT_VK_SHMGR"), *c2 = e ? strchr(e, ',') : NULL; mg[0] = e ? strtoull(e, NULL, 16) : 0; mg[1] = c2 ? strtoull(c2 + 1, NULL, 16) : 0; }
                for (int k = 0; k < 2; k++) if (mg[k]) { const float *f = (const float *)(uintptr_t)mg[k]; printf(" mgr%d=%g,%g,%g,%g,%g,%g,%g,%g", k, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]); }
            }
        }
        printf("\n");
    }
}
/* [Recomps#1] finding 118: after a copy or downsample INTO a pitch-linear texture (flag 0x10), its level 0 goes to a host
 * buffer in the command buffer being recorded; lr_land (at the slot's fence) writes it into the texture's guest memory, row by
 * row at the texture's stride. See the comment above lr_land. */
static void lr_record(Tex *d) {
    static int mode = -1, said;
    if (mode < 0) { const char *e = getenv("WT_VK_LINREAD"); mode = e ? atoi(e) : VK_LINREAD_DEFAULT; printf("nvn_vk: texels the game reads on the CPU (pitch-linear copy targets): %s (WT_VK_LINREAD=%d)\n", mode == 1 ? "read back without waiting" : mode == 2 ? "read back, waiting for the GPU (test)" : "NOT read back", mode); }
    if (!mode || !d || d->dead || !(d->b.flags & 0x10) || !d->mem || d->b.width <= 0 || d->b.height <= 0 || (d->b.target != 1 && d->b.target != 7)) return;
    VTex *vt = vt_get(d);
    int w = d->b.width, h = d->b.height, bpb = vt->bpb;
    int64_t stride = d->b.stride >= (int64_t)w * bpb ? d->b.stride : (int64_t)w * bpb;
    if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT || vt->decode || vt->expand || vt->samples > 1 || vt->bw != 1 || vt->bh != 1 || vt->layers != 1 || stride % bpb ||
        (vt->rs && !fmt_supported(vt->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT))) { if (g_lr_skipped++ < 4) printf("nvn_vk: pitch-linear copy target %dx%d format 0x%x not read back (kind of image)\n", w, h, d->b.format); return; }
    if (said++ < 4) printf("nvn_vk: pitch-linear copy target %dx%d format 0x%x stride %lld%s: read back into the game's memory\n", w, h, d->b.format, (long long)stride, vt->rs ? " (scaled image, reduced to the game's size)" : "");
    if (mode == 2) { int r[6] = {0, 0, 0, w, h, 1}; read_region(d, NULL, r, d->mem, stride, 0); g_lr_recorded++; g_lr_landed++; ring_inval_all(); return; }
    pass_end(); cmd_begin();
    if (g_lr_nev[R.cur] == LR_MAX) { g_lr_full++; return; }
    uint64_t size = (uint64_t)stride * (uint64_t)(h - 1) + (uint64_t)w * (uint64_t)bpb;
    LrEv *e = &g_lr_ev[R.cur][g_lr_nev[R.cur]];
    int k;
    for (k = 0; k < g_lr_nfree && g_lr_free[k].size != size; k++) ;
    if (k < g_lr_nfree) { e->buf = g_lr_free[k].buf; e->mem = g_lr_free[k].mem; g_lr_free[k] = g_lr_free[--g_lr_nfree]; }
    else e->buf = vbuf_new(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &e->mem);
    e->t = d; e->dst = (uint8_t *)d->mem; e->size = size; e->w = w; e->h = h; e->bpb = bpb; e->stride = stride;
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.bufferRowLength = (uint32_t)(stride / bpb);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1;
    c.imageExtent.width = (uint32_t)w; c.imageExtent.height = (uint32_t)h; c.imageExtent.depth = 1;
    VkImageLayout was = vt->layout;
    vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (vt->rs) {                                  /* track O: the game's memory holds the game's size: the scaled image is reduced to it first (as read_region) */
        VTex *tmp = rs_temp(vt, w, h);
        VkImageBlit b;
        memset(&b, 0, sizeof b);
        b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
        b.srcOffsets[1].x = vt->w; b.srcOffsets[1].y = vt->h; b.srcOffsets[1].z = 1;
        b.dstOffsets[1].x = w; b.dstOffsets[1].y = h; b.dstOffsets[1].z = 1;
        vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdBlitImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, rs_filter(vt));
        vt_layout(tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(R.cmd, tmp->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->buf, 1, &c);
    } else
        vkCmdCopyImageToBuffer(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->buf, 1, &c);
    {   /* the copy's writes made visible to the host: a fence alone does not (Vulkan specification, "Fences") */
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    if (was != VK_IMAGE_LAYOUT_UNDEFINED) vt_layout(vt, was);
    g_lr_nev[R.cur]++; g_lr_recorded++;
}
static void replay(uint64_t handle, int depth);
/* [Recomps#1] finding 138: submissions that have finished are seen (landed, R.done) during a long replay too, every
 * 256 commands: the game's fence waits are answered on its own thread from R.done (nvn_vk_sync_done). Without it R.done moved
 * only between jobs (oq_poll), so a fence that finished during a 4-7 ms replay looked unfinished until the replay's end. */
static void sync_ran(SyncObj *o);
static int g_poll_ops, g_fastsync_vk = -1;
static LONG64 g_sp_calls, g_sp_landed, g_sp_tk;      /* "nvn_vk_ring:" line */
static void slot_poll(void) {
    LONG64 t0 = tk();
    g_sp_calls++;
    for (;;) {
        Slot *o = NULL;
        for (int i = 0; i < NSLOT; i++) if (R.slot[i].pending && (!o || R.slot[i].serial < o->serial)) o = &R.slot[i];
        if (!o || !slot_done(o)) break;
        slot_wait(o); g_sp_landed++;
    }
    if (g_ngcp) { int n0 = g_ngcp; gcp_settle_done(); if (g_ngcp != n0) nvn_front_done_moved(); }      /* [witchtime] a fence waited for on the game's thread (nvn_vk_sync_done) */
    g_sp_tk += tk() - t0;
}
static volatile LONG64 g_sd_n[2];                 /* fences answered as finished here; of those, with buffers live or kept or GPU copies in flight */
int nvn_vk_sync_done(const SyncObj *o) {          /* any thread: the fence's submission and all before it have finished and landed */
    uint64_t want = (uint64_t)(uintptr_t)*(void *volatile *)&o->s;
    if (!want) return 0;
    /* [witchtime] Any buffer in flight or kept used to send the wait to the job, which runs after the batch being replayed:
     * with compute in every frame the game stood at its fence until the NEXT frame's replay had ended, and only then
     * finished and sent the frame after it (an Adreno 740, a Shibuya street: 12.5 ms of replay + 6 ms of the game, in
     * turns: 54 fps; like this 59). What the fence's own frame left behind still does:
     *   - pending buffers are the batch before's, written at or before this fence: not in guest memory yet;
     *   - a GPU copy whose writer is at or before this fence has not settled (slot_poll settles them during a replay).
     * Live buffers belong to the batch being replayed, which was submitted after a fence that has run; kept ones are
     * landed when they are needed, by no fence (the job did not land them either when the fence had finished). */
    static int job = -1; if (job < 0) job = getenv("WT_VK_SYNCJOB") != NULL;      /* TEST: as before, anything live, kept or in flight sends the wait to the job */
    int busy = *(volatile int *)&g_cb_live || *(volatile int *)&g_cb_nkept || *(volatile int *)&g_ngcp;
    if (job && busy) return 0;
    if (*(volatile int *)&g_cb_pending) return 0;
    if (*(volatile int *)&g_ngcp && *(volatile uint64_t *)&g_gcp_min <= want - 1) return 0;
    int done = want - 1 <= *(volatile uint64_t *)&R.done;
    if (done) { InterlockedIncrement64(&g_sd_n[0]); if (busy) InterlockedIncrement64(&g_sd_n[1]); }
    MemoryBarrier();                               /* what the game reads next was landed before R.done moved */
    return done;
}
/* [witchtime] issue 147: below a scale of 1.0 a scaled pass has fewer pixels than the game's. fs5548 (the 1/2 min/max depth
 * level) and fs1693 (a half-size colour) store into images kept at the game's size, each at the game pixel its fragment
 * rounds to, so whole columns and rows are never stored: every fifth one at 0.8, a fixed grid of zeros that the tile light
 * culling (fs2263) and a blur chain read. Such a draw runs once more in a pass without attachments as large as its viewport,
 * in the game's pixels (mx_fcs 1): every texel gets its store; its colour outputs go nowhere, the first draw wrote them.
 * Not for a stage that writes buffers too; a sample counter running is paused for it. WT_VK_STOREFULL=0: off. */
static TargetRef g_sf_col[8], g_sf_dep;
static int g_sf_ncol, g_sf_have, g_sf_oq, g_sf_on = -1;
static LONG64 g_sf_draws;
static void attach_mark_targets(void) {
    g_attach_gen++;
    if (!g_attach_gen) g_attach_gen = 1;
    for (int i = 0; i < R.ncol; i++) if (R.col[i].tex && R.col[i].tex->vk) ((VTex *)R.col[i].tex->vk)->attach_gen = g_attach_gen;
    if (R.depth.tex && R.depth.tex->vk) ((VTex *)R.depth.tex->vk)->attach_gen = g_attach_gen;
}
static int rs_store_low(void) {
    if (!g_dp_fs_stores || !RS_ON || !R.in_pass || !R.pass_rs || (R.pass_sx >= 1.0f && R.pass_sy >= 1.0f)) return 0;
    if (g_sf_on < 0) g_sf_on = !(getenv("WT_VK_STOREFULL") && !atoi(getenv("WT_VK_STOREFULL")));
    if (!g_sf_on) return 0;
    pass_end();
    memcpy(g_sf_col, R.col, sizeof g_sf_col); g_sf_dep = R.depth; g_sf_ncol = R.ncol; g_sf_have = R.have_targets;
    memset(R.col, 0, sizeof R.col); memset(&R.depth, 0, sizeof R.depth); R.ncol = 0; R.have_targets = 0; R.dyn_dirty = 1; attach_mark_targets();
    g_sf_oq = g_oq_on; g_oq_on = 0;
    return 1;
}
static void rs_store_done(int drawn) {             /* the targets of the game's pass again; its next draw begins it anew */
    pass_end();
    memcpy(R.col, g_sf_col, sizeof R.col); R.depth = g_sf_dep; R.ncol = g_sf_ncol; R.have_targets = g_sf_have; R.dyn_dirty = 1; attach_mark_targets();
    g_oq_on = g_sf_oq;
    g_sf_draws += drawn;
}
static unsigned g_tm_draw;                         /* the preparation of every 8th draw is timed (and counted 8 times): two clock reads a draw were 6 % of a replay on a phone */
static void exec(const Cmd *m, int depth) {
    const uint8_t *blob = BLOB(m);
    const uint64_t *a = m->a;
    g_exec_n++;                                    /* ring_enter: a command's locals are recorded before the next one starts */
    if (++g_poll_ops >= 256) {                     /* finding 138 (WT_FASTSYNC=0: as before) */
        g_poll_ops = 0;
        if (g_fastsync_vk < 0) g_fastsync_vk = !(getenv("WT_FASTSYNC") && !atoi(getenv("WT_FASTSYNC")));
        if (g_fastsync_vk) slot_poll();
    }
    switch (m->op) {
    case OP_NOP: case OP_DEBUG: case OP_DISCARD: case OP_CONSDILATE: case OP_SUBPIXEL: break;
    case OP_TEXPOOL: R.tpool = P(a[0]); break;
    case OP_SMPPOOL: R.spool = P(a[0]); break;
    case OP_PROGRAM:
        for (int s = 0; s < 6; s++) if (a[1] & (1u << s)) { Prog *p = P(a[0]); R.prog[s] = p && !p->dead && p->st[s].state ? p : NULL; }
        break;
    case OP_UBO: case OP_SSBO: {
        int stage = (int)a[0] % 6, first = (int)a[1], count = (int)a[2], max = m->op == OP_UBO ? 16 : 32;
        Range *dst = m->op == OP_UBO ? R.ubo[stage] : R.ssbo[stage];
        for (int i = 0; i < count && first + i < max; i++) memcpy(&dst[first + i], blob + i * 16, 16);
        break;
    }
    case OP_TEXTURES: {
        int stage = (int)a[0] % 6, first = (int)a[1], count = (int)a[2];
        if (g_texmemo_on < 0) { const char *e = getenv("WT_VK_TEXMEMO"); g_texmemo_on = e ? atoi(e) : 1; }
        LONG64 gen1 = nvn_front_pool_gen() + 1;
        for (int i = 0; i < count && first + i < 32; i++) {
            uint64_t h;
            unsigned u = (unsigned)(first + i);
            uint32_t dims[4] = {0, 0, 0, 0};
            int isint = 0;
            memcpy(&h, blob + i * 8, 8);
            R.nvn_tex[stage][u] = h;
            TexMemo *tm = tex_hc_slot(h);
            if (g_texmemo_on == 1 && tm->c2_ok && tm->gen1 == gen1 && tm->tp == R.tpool && tm->sp == R.spool && tm->nh == h && (!(tm->r & 1) || !tm->t->dead)) {
                memcpy(dims, tm->dims, 16); isint = tm->isint;
            } else {
                Tex *t; View v; SamplerParams sp;
                if (tex_lookup_h(h, &t, &v, &sp, &tm) & 1) {      /* what TXQ reports, and whether the shader must use an integer sampler (resolve_handle's rules) */
                    int glevels = nvn_front_tex_levels(t), l0 = (v.set & 0x81) == 0x81 ? v.lvl0 : 0, nl = (v.set & 0x81) == 0x81 && v.nlvl > 0 ? v.nlvl : glevels - l0, is3d = t->b.target == 2;
                    int layers = (v.set & 0x82) == 0x82 && v.nlay > 0 ? v.nlay : nvn_front_tex_layers(t), nf = (v.set & 0x84) == 0x84 && v.format ? v.format : t->b.format, k = nf >= 0x6D ? nf - 0x6D : (nf - 1) % 12;
                    dims[0] = (uint32_t)lvl_(t->b.width, l0); dims[1] = (uint32_t)lvl_(t->b.height, l0);
                    dims[2] = is3d ? (uint32_t)lvl_(t->b.depth, l0) : (uint32_t)(t->b.target == 9 ? layers / 6 : layers);
                    dims[3] = (uint32_t)(nl > 0 ? nl : 1) | ((uint32_t)is3d << 16);
                    if (((nf >= 1 && nf <= 0x30) || (nf >= 0x6D && nf <= 0x78)) && (k == 2 || k == 3 || k == 7 || k == 8 || k == 10 || k == 11)) isint = k == 3 || k == 8 || k == 11 ? 2 : 1;
                    if (nf == 0x3E) isint = 1;
                }
                memcpy(tm->dims, dims, 16); tm->isint = (uint8_t)isint; tm->c2_ok = 1;
            }
            if (memcmp(&R.c2[stage][48 + 2 * u], dims, 16)) { memcpy(&R.c2[stage][48 + 2 * u], dims, 16); g_c2_ver[stage]++; }      /* finding 145: c2_ref copies it again */
            R.tex_int[stage] = (R.tex_int[stage] & ~(1u << u)) | ((uint32_t)(isint != 0) << u);
            R.tex_sint[stage] = (R.tex_sint[stage] & ~(1u << u)) | ((uint32_t)(isint == 2) << u);
        }
        break;
    }
    case OP_VBUF: for (int i = 0; i < (int)a[1] && (int)a[0] + i < 32; i++) memcpy(&R.vbuf[a[0] + i], blob + i * 16, 16); break;
    case OP_VATTR: {
        int n = (int)a[0] < 32 ? (int)a[0] : 32;
        if (n != R.nattr || (n && memcmp(R.vattr, blob, (size_t)n * 4))) { R.nattr = n; if (n) memcpy(R.vattr, blob, (size_t)n * 4); R.vi_ver++; }
        break;
    }
    case OP_VSTREAM: {
        int n = (int)a[0] < 32 ? (int)a[0] : 32;
        if (n && memcmp(R.vstream, blob, (size_t)n * 8)) { memcpy(R.vstream, blob, (size_t)n * 8); R.vi_ver++; }
        break;
    }
    case OP_BLEND: { const uint8_t *b = (const uint8_t *)&a[0]; if (b[7]) nvn_vk_missing("an advanced blend equation (nvnBlendStateSetAdvancedMode)"); memcpy(R.blend[b[0] & 7], b + 1, 6); R.dyn3_dirty = 1; break; }
    case OP_COLOR: { const uint8_t *b = (const uint8_t *)&a[0]; R.blend_on = b[0]; R.logic = b[1]; R.alpha_func = b[2]; R.dyn3_dirty = 1; if (b[1] != 3 && !D.f2.features.logicOp) nvn_vk_missing("a logic op on a GPU without logicOp"); break; }
    case OP_CHANMASK: R.chanmask = (uint32_t)a[0]; R.dyn3_dirty = 1; break;
    case OP_MULTISAMPLE: { const uint8_t *b = (const uint8_t *)&a[0]; memcpy(R.ms, b, 24); R.dyn3_dirty = 1; if (b[3] || b[5]) nvn_vk_missing("a multisample state with coverage-to-colour, coverage modulation, sample locations or raster samples"); break; }
    case OP_POLYGON: memcpy(R.poly, &a[0], 4); R.dyn_dirty = 1; R.dyn3_dirty = 1; break;
    case OP_DEPTHSTENCIL: R.ds = a[0]; R.dyn_dirty = 1; break;
    case OP_VIEWPORTS: if (a[0] == 0 && a[1] > 0) { memcpy(R.viewport, blob, 16); R.have_viewport = 1; R.dyn_dirty = 1; } break;
    case OP_SCISSORS: if (a[0] == 0 && a[1] > 0) { memcpy(R.scissor, blob, 16); if (R.scissor[2] < 0) R.scissor[2] = 0; if (R.scissor[3] < 0) R.scissor[3] = 0; R.have_scissor = 1; R.dyn_dirty = 1; } break;
    case OP_DEPTHRANGES: if (a[0] == 0 && a[1] > 0) { memcpy(R.drange, blob, 8); R.dyn_dirty = 1; } break;
    case OP_TARGETS: {
        const TargetRef *col = (const TargetRef *)blob, *dep = col + 8;
        int n = (int)a[0] < 8 ? (int)a[0] : 8;
        pass_end();
        for (int i = 0; i < R.ncol; i++) if (R.col[i].tex && R.col[i].tex->vk) ((VTex *)R.col[i].tex->vk)->feedback = 0;
        if (R.depth.tex && R.depth.tex->vk) ((VTex *)R.depth.tex->vk)->feedback = 0;
        memset(R.col, 0, sizeof R.col); memset(&R.depth, 0, sizeof R.depth);
        R.ncol = 0; R.have_targets = 0;
        for (int i = 0; i < n; i++) if (col[i].tex && !col[i].tex->dead) { R.col[i] = col[i]; R.ncol = i + 1; R.have_targets = 1; }
        if (dep->tex && !dep->tex->dead) { R.depth = *dep; R.have_targets = 1; }
        R.dyn_dirty = 1; attach_mark_targets();     /* default viewport / scissor follow the target size */
        break;
    }
    case OP_STENCIL_REF: case OP_STENCIL_VMASK: case OP_STENCIL_MASK: {
        int *dst = m->op == OP_STENCIL_REF ? R.sref : m->op == OP_STENCIL_VMASK ? R.svmask : R.swmask;
        if (a[0] & 1) dst[0] = (int)a[1];
        if (a[0] & 2) dst[1] = (int)a[1];
        R.dyn_dirty = 1;
        break;
    }
    case OP_BLENDCOLOR: memcpy(R.blendc, blob, 16); R.dyn_dirty = 1; break;
    case OP_ALPHAREF: memcpy(&R.alpha_ref, &a[0], 4); break;
    case OP_POINTSIZE: memcpy(&R.point_size, &a[0], 4); break;
    case OP_LINEWIDTH: memcpy(&R.line_width, &a[0], 4); R.dyn_dirty = 1; break;
    case OP_POLYOFFSET: memcpy(R.polyoff, &a[0], 12); R.dyn_dirty = 1; break;
    case OP_SAMPLEMASK: R.sample_mask = (uint32_t)a[0]; R.dyn3_dirty = 1; break;
    case OP_RASTDISCARD: R.rast_discard = a[0] & 1; R.dyn_dirty = 1; break;
    case OP_DEPTHCLAMP: R.depth_clamp = a[0] & 1; R.dyn3_dirty = 1; if ((a[0] & 1) && !D.f2.features.depthClamp) nvn_vk_missing("depth clamp on a GPU without depthClamp"); break;
    case OP_PRIMRESTART: R.restart = a[0] & 1; break;
    case OP_PATCHSIZE: R.patch = (uint32_t)a[0]; break;
    case OP_IMAGES: {                              /* [witchtime] (stage, first, count) + handles: resolved at the draw / dispatch (resolve_image) */
        int stage = (int)a[0] % 6, first = (int)a[1], count = (int)a[2];
        for (int i = 0; i < count && first + i < 8; i++) if (first + i >= 0) memcpy(&R.nvn_img[stage][first + i], blob + i * 8, 8);
        break;
    }
    case OP_FENCE: if (a[0]) { SyncObj *o = P(a[0]); if (!o->dead) { o->s = (void *)(uintptr_t)(cmd_submit(NULL, NULL) + 1); sync_ran(o); } } break;      /* sync_ran: finding 138 */
    case OP_WAITSYNC: break;                       /* one queue: what was submitted before has run before */
    /* [Recomps#1] counters and reports, as the OpenGL back end writes them (nvn_gl.c OP_COUNTER_*): an NVNcounterData
     * {counter, timestamp} at the report address, written when the list is replayed. Type 0 = TIMESTAMP (counter 0, as
     * OpenGL), type 1 = SAMPLES_PASSED (occlusion queries, oq_* above); the other statistics types are not wired up yet. */
    case OP_COUNTER_RESET:
    case OP_COUNTER_REPORT: {
        static volatile LONG said[32];
        unsigned type = (unsigned)a[0];
        if (type < 32 && !InterlockedExchange(&said[type], 1)) printf("nvn_vk: nvnCommandBuffer%sCounter type %u (first use)\n", m->op == OP_COUNTER_RESET ? "Reset" : "Report", type);
        if (type > 1) { static char msg[80]; snprintf(msg, sizeof msg, "nvnCommandBuffer%sCounter of counter type %u (needs a GPU query)", m->op == OP_COUNTER_RESET ? "Reset" : "Report", type); nvn_vk_missing(msg); break; }
        if (type == 1) {
            if (!oq_enabled()) {
                if (m->op == OP_COUNTER_REPORT && a[1]) { uint64_t d[2] = {0, vk_now_ns()}; cb_sync(); if (g_ngcp) gcp_overwritten(a[1], 16); memcpy(P(a[1]), d, 16); ring_inval_range(a[1], 16); }
                break;
            }
            if (!R.recording) cmd_begin();
            int in_pass = R.in_pass;
            oq_end();
            if (m->op == OP_COUNTER_RESET) { oq_event(OQ_EV_RESET, 0); g_oq_on = 1; }
            else { oq_event(OQ_EV_REPORT, a[1]); g_oq_reports++; }
            if (in_pass) oq_begin();                                            /* counting goes on in this pass */
            break;
        }
        if (m->op == OP_COUNTER_REPORT && a[1]) { uint64_t d[2] = {0, vk_now_ns()}; cb_sync(); if (g_ngcp) gcp_overwritten(a[1], 16); memcpy(P(a[1]), d, 16); ring_inval_range(a[1], 16); }
        break;
    }
    case OP_REPORT_VALUE: if (drawlog_on()) printf("DLW f%lld report %llx\n", nvn_front_frame_next(), (unsigned long long)a[1]);      /* [witchtime] TEST ONLY */
        if (a[1]) { uint64_t d[2] = {(uint32_t)a[0], vk_now_ns()}; cb_sync(); if (g_ngcp) gcp_overwritten(a[1], 16); memcpy(P(a[1]), d, 16); ring_inval_range(a[1], 16); } break;
    case OP_CONSRASTER: if (a[0] & 1) nvn_vk_missing("conservative rasterisation (nvnCommandBufferSetConservativeRasterEnable)"); break;
    case OP_DEPTHBOUNDS: {                         /* [witchtime] a0 bit 0 enable, a1 = near, far (two floats): fragments pass where the stored depth is inside */
        float v[2]; memcpy(v, &a[1], 8);
        if ((a[0] & 1) && !D.f2.features.depthBounds) { nvn_vk_missing("the depth bounds test on a GPU without the depthBounds feature"); break; }
        R.dbounds_on = (int)(a[0] & 1);
        R.dbounds[0] = v[0] < 0 ? 0 : v[0] > 1 ? 1 : v[0]; R.dbounds[1] = v[1] < 0 ? 0 : v[1] > 1 ? 1 : v[1];
        R.dyn_dirty = 1;
        break;
    }
    case OP_RENDER_ENABLE: if (!a[1]) R.render_off = !(a[0] & 1); else nvn_vk_missing("conditional rendering (nvnCommandBufferSetRenderEnableConditional)"); break;
    case OP_ROWSTRIDE: R.row_stride = (int64_t)a[0]; break;      /* PR #14 (xtlg511): no longer read by the copies (they carry their own strides); kept as state */
    case OP_IMAGESTRIDE: R.image_stride = (int64_t)a[0]; break;
    case OP_BARRIER: if (a[0] & 0x10) { nvn_front_barrier_texmem(); g_tex_batch_gen++; } break;      /* ordering bits: every draw is recorded in order; feedback is handled at the draw */
    case OP_DISPATCH: { LONG64 t0 = tk(); compute_dispatch((uint32_t)a[0], (uint32_t)a[1], (uint32_t)a[2]); g_tm[2] += tk() - t0; break; }
    case OP_DISPATCH_INDIRECT: {               /* [witchtime] a0 = address of three group counts, read once compute output there has landed (cpu_read_sync) */
        uint32_t g[3] = {0, 0, 0};
        if (a[0]) memcpy(g, indirect_src(a[0], 12), 12);
        LONG64 t0 = tk(); compute_dispatch(g[0], g[1], g[2]); g_tm[2] += tk() - t0;
        break;
    }
    case OP_COPY_BUF_BUF: if (drawlog_on()) printf("DLW f%lld copy %llx -> %llx +%llx\n", nvn_front_frame_next(), (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2]);      /* [witchtime] TEST ONLY */
        if (g_ngcp) gcp_touch(a[0], a[2]);         /* [witchtime] a source another GPU copy wrote */
        if (a[0] && a[1] && gcp_add(a[0], a[1], a[2])) break;      /* [witchtime] issues 132, 133: from a buffer the GPU has not finished: a GPU copy */
        if (g_ngcp) gcp_overwritten(a[1], a[2]);
        if (cb_sync_needed(a[0], a[2]) || cb_sync_needed(a[1], a[2])) cb_sync();      /* guest memory is read / written: what compute wrote there must be there (as OpenGL's compute_flush) */
        if (g_cb_nkept) { cb_kept_range(a[0], a[2], 3); if (a[0] && a[1]) cb_kept_discard(a[1], a[2]); cb_kept_range(a[1], a[2], 3); } if (a[0] && a[1]) { cbrb_discard(a[1], a[2]); memmove(P(a[1]), P(a[0]), (size_t)a[2]); ring_inval_range(a[1], a[2]); } break;
    case OP_UPDATE_UBO: if (drawlog_on()) printf("DLW f%lld update %llx +%llx\n", nvn_front_frame_next(), (unsigned long long)(a[0] + a[2]), (unsigned long long)a[3]);      /* [witchtime] TEST ONLY */
        if (g_ngcp && a[0]) gcp_overwritten(a[0] + a[2], a[3]);
        if (cb_sync_needed(a[0] + a[2], a[3])) cb_sync();
        if (g_cb_nkept) { if (a[0]) cb_kept_discard(a[0] + a[2], a[3]); cb_kept_range(a[0] + a[2], a[3], 3); } if (a[0]) { cbrb_discard(a[0] + a[2], a[3]); memcpy((uint8_t *)P(a[0]) + a[2], blob, (size_t)a[3]); ring_inval_range(a[0] + a[2], a[3]); } break;
    case OP_CLEAR_BUF: if (drawlog_on()) printf("DLW f%lld clear %llx +%llx = %08x\n", nvn_front_frame_next(), (unsigned long long)a[0], (unsigned long long)a[1], (unsigned)a[2]);      /* [witchtime] TEST ONLY */
        if (g_ngcp && a[0]) gcp_overwritten(a[0], a[1] & ~(uint64_t)3);      /* the loop below writes whole words */
        if (cb_sync_needed(a[0], a[1])) cb_sync();
        if (g_cb_nkept) { if (a[0]) cb_kept_discard(a[0], a[1] & ~(uint64_t)3); cb_kept_range(a[0], a[1], 3); } if (a[0]) { uint32_t v = (uint32_t)a[2]; cbrb_discard(a[0], a[1] & ~(uint64_t)3); for (uint64_t i = 0; i + 4 <= a[1]; i += 4) memcpy((uint8_t *)P(a[0]) + i, &v, 4); ring_inval_range(a[0], a[1]); } break;
    case OP_CLEARCOLOR: {
        unsigned i = (unsigned)a[0] & 7, mask = (unsigned)a[2] & 15;
        if (!R.have_targets || R.render_off || (int)i >= R.ncol || !R.col[i].tex) break;
        if (!pass_begin()) break;
        if (mask != 15) {                          /* a partial channel mask only matters for channels the format has */
            Fmt f; int comps = 4, nf = R.col[i].tex->b.format;
            if (nf >= 1 && nf <= 0x30) comps = (nf - 1) / 12 + 1;
            if (!nvn_front_fmt(nf, &f) || (mask & ((1u << comps) - 1)) != (1u << comps) - 1) { if (mask) nvn_vk_missing("ClearColor with a partial channel mask"); break; }
        }
        VkClearAttachment ca;
        VkClearRect cr;
        int sx = R.have_scissor ? R.scissor[0] : 0, sy = R.have_scissor ? R.scissor[1] : 0, sw = R.have_scissor ? R.scissor[2] : R.pass_w, sh = R.have_scissor ? R.scissor[3] : R.pass_h;
        if (R.pass_rs && R.have_scissor) rs_rect(&sx, &sy, &sw, &sh);
        if (sx < 0) { sw += sx; sx = 0; } if (sy < 0) { sh += sy; sy = 0; }
        if (sw > R.pass_w - sx) sw = R.pass_w - sx; if (sh > R.pass_h - sy) sh = R.pass_h - sy;
        if (sw <= 0 || sh <= 0) break;
        memset(&ca, 0, sizeof ca); memset(&cr, 0, sizeof cr);
        ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ca.colorAttachment = i; memcpy(&ca.clearValue.color, blob, 16);
        cr.rect.offset.x = sx; cr.rect.offset.y = sy; cr.rect.extent.width = (uint32_t)sw; cr.rect.extent.height = (uint32_t)sh; cr.layerCount = 1;
        vkCmdClearAttachments(R.cmd, 1, &ca, 1, &cr);
        R.frame_clears++; nvn_front_count(2, 1);
        break;
    }
    case OP_CLEARDS: {
        if (!R.have_targets || R.render_off || !R.depth.tex || !((a[0] & 1) || (uint32_t)a[2])) break;
        if (!pass_begin()) break;
        VTex *vt = R.depth.tex->vk;
        VkClearAttachment ca;
        VkClearRect cr;
        int sx = R.have_scissor ? R.scissor[0] : 0, sy = R.have_scissor ? R.scissor[1] : 0, sw = R.have_scissor ? R.scissor[2] : R.pass_w, sh = R.have_scissor ? R.scissor[3] : R.pass_h;
        if (R.pass_rs && R.have_scissor) rs_rect(&sx, &sy, &sw, &sh);
        if (sx < 0) { sw += sx; sx = 0; } if (sy < 0) { sh += sy; sy = 0; }
        if (sw > R.pass_w - sx) sw = R.pass_w - sx; if (sh > R.pass_h - sy) sh = R.pass_h - sy;
        if (sw <= 0 || sh <= 0 || !vt) break;
        memset(&ca, 0, sizeof ca); memset(&cr, 0, sizeof cr);
        ca.aspectMask = ((a[0] & 1) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | ((uint32_t)a[2] ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if ((ca.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) && (vt->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) && ((uint32_t)a[2] & 0xff) != 0xff) {
            stencil_clear_masked((uint32_t)a[2] & 0xff, (uint32_t)a[1], sx, sy, sw, sh);
            ca.aspectMask &= ~(VkFlags)VK_IMAGE_ASPECT_STENCIL_BIT;
        }
        ca.aspectMask &= vt->aspect;
        if (!ca.aspectMask) break;
        memcpy(&ca.clearValue.depthStencil.depth, &a[3], 4); ca.clearValue.depthStencil.stencil = (uint32_t)a[1];
        cr.rect.offset.x = sx; cr.rect.offset.y = sy; cr.rect.extent.width = (uint32_t)sw; cr.rect.extent.height = (uint32_t)sh; cr.layerCount = 1;
        vkCmdClearAttachments(R.cmd, 1, &ca, 1, &cr);
        R.frame_clears++; nvn_front_count(2, 1);
        break;
    }
    case OP_DRAW_ARRAYS:
        { int tmd = !(g_tm_draw++ & 7); LONG64 t0 = tmd ? tk() : 0; int ok = draw_prepare((unsigned)a[0]); if (tmd) g_tm[8] += (tk() - t0) * 8; { int dtag = nvn_front_draw_tag(); if (dtag) dt_vk(dtag, nvn_front_draw_tag_next(), ok, m, 0, NULL); } shlog_draw(ok, m, 0); if (!ok) { R.frame_skipped++; nvn_front_count(1, 1); break; } }
        vkCmdDraw(R.cmd, (uint32_t)a[2], (uint32_t)a[4], (uint32_t)a[1], (uint32_t)a[3]);
        if (drawlog_on()) printf("DLI f%lld arrays first %u count %u instances %u base instance %u\n", nvn_front_frame_next(), (unsigned)a[1], (unsigned)a[2], (unsigned)a[4], (unsigned)a[3]);
        if (g_dump_on) dump_each();
        fsr_mv_commit(0, NULL, 0, VK_INDEX_TYPE_UINT16, (uint32_t)a[2], (uint32_t)a[4], (uint32_t)a[1], 0, (uint32_t)a[3], NULL);
        ckpt(2, NULL, NULL, NULL);
        primlog_add(0, a[2] * (a[4] ? a[4] : 1));
        R.frame_draws++; g_cmd_draws++; nvn_front_count(0, 1);
        if (rs_store_low()) { int ok = draw_prepare((unsigned)a[0]); if (ok) { vkCmdDraw(R.cmd, (uint32_t)a[2], (uint32_t)a[4], (uint32_t)a[1], (uint32_t)a[3]); g_cmd_draws++; } rs_store_done(ok); }      /* [witchtime] issue 147 */
        break;
    case OP_DRAW_ELEMENTS: {
        static int vrc_ib = -1;
        if (vrc_ib < 0) { const char *e = getenv("WT_VK_VRC_IB"); vrc_ib = e ? atoi(e) : 1; }
        unsigned t = (unsigned)a[1] < 3 ? (unsigned)a[1] : 1;
        int count = (int)a[2];
        if (count <= 0 || !a[3]) { int dtag = nvn_front_draw_tag(); if (dtag) dt_vk(dtag, nvn_front_draw_tag_next(), 0, m, 0, NULL); R.frame_skipped++; nvn_front_count(1, 1); break; }
        if (t == 0 && !D.has_iu8) { nvn_vk_missing("8-bit indices on a GPU without VK_EXT_index_type_uint8"); break; }
        BufRef ib;
        VRes *ikept = NULL;
        uint64_t ib_bytes = (uint64_t)count << t;
        if (vrc_ib && vrc_use() && !vrc_cb_touch(a[3], ib_bytes)) ikept = vrc_ref(a[3], ib_bytes, &ib);
        else buf_ref(a[3], ib_bytes, (uint64_t)1 << t, &ib);    /* before the draw is prepared: a ring wrap submits */
        if (ikept) ikept->busy = R.serial + 2;
        { int tmd = !(g_tm_draw++ & 7); LONG64 t0 = tmd ? tk() : 0; int ok = draw_prepare((unsigned)a[0]); if (tmd) g_tm[8] += (tk() - t0) * 8; { int dtag = nvn_front_draw_tag(); if (dtag) dt_vk(dtag, nvn_front_draw_tag_next(), ok, m, 1, &ib); } shlog_draw(ok, m, 1); if (!ok) { R.frame_skipped++; nvn_front_count(1, 1); break; } }
        if (ikept) ikept->busy = R.serial + 1;
        VkIndexType it = t == 0 ? VK_INDEX_TYPE_UINT8_EXT : t == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        if (!dsh_on() || !g_dsh_ib_ok || g_dsh_ib != ib.buf || g_dsh_iboff != ib.off || g_dsh_it != it) {
            vkCmdBindIndexBuffer(R.cmd, ib.buf, ib.off, it);
            g_dsh_ib = ib.buf; g_dsh_iboff = ib.off; g_dsh_it = it; g_dsh_ib_ok = 1; g_dsh_sent++;
        } else g_dsh_kept++;
        vkCmdDrawIndexed(R.cmd, (uint32_t)count, (uint32_t)a[6], 0, (int32_t)a[4], (uint32_t)a[5]);
        if (drawlog_on()) printf("DLI f%lld elements type %u count %d instances %u base vertex %d base instance %u index @%llx\n", nvn_front_frame_next(), t, count, (unsigned)a[6], (int)a[4], (unsigned)a[5], (unsigned long long)a[3]);
        if (g_dump_on) dump_each();
        fsr_mv_commit(1, ib.buf, ib.off, it, (uint32_t)count, (uint32_t)a[6], 0, (int32_t)a[4], (uint32_t)a[5], ikept);
        ckpt(2, NULL, NULL, NULL);
        primlog_add(1, (uint64_t)count * (a[6] ? a[6] : 1));
        R.frame_draws++; g_cmd_draws++; nvn_front_count(0, 1);
        if (rs_store_low()) {                      /* [witchtime] issue 147; the indices again: the draw's preparation may have wrapped the ring */
            buf_ref(a[3], ib_bytes, (uint64_t)1 << t, &ib);
            int ok = draw_prepare((unsigned)a[0]);
            if (ok) { vkCmdBindIndexBuffer(R.cmd, ib.buf, ib.off, it); g_dsh_ib = ib.buf; g_dsh_iboff = ib.off; g_dsh_it = it; g_dsh_ib_ok = 1; vkCmdDrawIndexed(R.cmd, (uint32_t)count, (uint32_t)a[6], 0, (int32_t)a[4], (uint32_t)a[5]); g_cmd_draws++; }
            rs_store_done(ok);
        }
        break;
    }
    case OP_DRAW_INDIRECT: {                   /* [witchtime] a0 mode, a1 index type, a2 index buffer, a3 records, a4 draws (or the maximum), a5 stride,
                                                * a6 bit 0 elements, bit 1 count read from memory (blob = its address). The records are read on the CPU
                                                * once the compute work that wrote them has landed (cpu_read_sync), one Vulkan draw each, as nvn_gl.c.
                                                * A count or records compute wrote in this batch are read by the GPU itself (gpucount_on). */
        unsigned t = (unsigned)a[1] < 3 ? (unsigned)a[1] : 1, n = (unsigned)a[4], stride = (unsigned)a[5], elements = (unsigned)(a[6] & 1), sz = elements ? 20 : 16;
        uint64_t param = 0;
        if (!stride) stride = sz;
        if (a[6] & 2) memcpy(&param, blob, 8);
        if (!a[3] || !n || (elements && !a[2])) break;
        if (elements && t == 0 && !D.has_iu8) { nvn_vk_missing("8-bit indices on a GPU without VK_EXT_index_type_uint8"); break; }
        uint64_t span = (uint64_t)(n - 1) * stride + sz, ext = 0;
        CB *countbuf = (a[6] & 2) && param ? gpu_written_buffer(param, 4) : NULL;
        int gcount = countbuf != NULL, have_count = 0;
        uint32_t count_value = 0;
        VkFlags host = VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (g_hostcount && gcount && g_gpucount == 1 && countbuf->mem.map && countbuf->mem.block >= 0 &&
            (D.mp.memoryTypes[g_blk[countbuf->mem.block]->type].propertyFlags & host) == host) {
            if (g_count_kick && R.recording && countbuf->wserial == R.serial + 1) {
                cmd_submit(NULL, NULL); g_count_kick = 0;
            }
            if (countbuf->wserial && countbuf->wserial <= R.done) {
                memcpy(&count_value, (const uint8_t *)countbuf->mem.map + (param - countbuf->addr), 4);
                if (!count_value) { g_count_empty++; g_count_frame_empty++; break; }
                /* Preserve the original multi-draw command (and its draw IDs) when more than
                 * one record is allowed. A nonempty single record is an ordinary draw. */
                if (n == 1) { have_count = 1; gcount = 0; g_count_direct++; }
            }
        }
        int grecs = gpu_written(a[3], span) && (n == 1 || (D.f2.features.multiDrawIndirect && !(stride & 3) && stride >= sz)) && (!elements || index_extent(a[2], &ext));      /* the records compute wrote: the GPU reads them, the whole index buffer bound */
        if (g_gpucount == 2 && grecs && gcount) grecs = 0;      /* the stand-in changes the records in the ring: records compute wrote with a count compute wrote stay on the CPU (the line after next) */
        if (gpu_written(a[3], span) && !grecs) g_gr_noext++;
        if (gcount && !grecs && (cb_overlap(a[3], span) || (n != 1 && !recs_bounded(a[3], n, stride, sz, elements, a[2], t)))) gcount = 0;      /* compute wrote the records and the CPU reads them (it waits): the count with them; or a record past the count names indices outside the buffer */
        if (gcount && g_gpucount == 2 && n > GCE_MAX) gcount = 0;
        if (gcount && g_gpucount == 2 && R.recording && (g_gpu_writes != g_gpu_writes_cmd || !gce_room(cb_inside(param, 4), n))) cmd_submit(NULL, NULL);      /* the stand-in reads the counts before this command buffer: what wrote them goes in one before it (no wait) */
        if ((a[6] & 2) && !gcount) { uint32_t cnt = count_value; if (!have_count && param) memcpy(&cnt, indirect_src(param, 4), 4); if (cnt < n) n = cnt; if (!n) break; span = (uint64_t)(n - 1) * stride + sz; }
        const uint8_t *rec = grecs ? NULL : indirect_src(a[3], span);
        uint64_t lo = ~0ull, hi = 0;
        if (grecs) { lo = 0; hi = ext >> t; }      /* firstIndex is relative to the index address: the buffer from there on */
        else for (unsigned k = 0; k < n && elements; k++) {          /* the index range all records use (with the count on the GPU: all n of them) */
            uint32_t d[5]; memcpy(d, rec + (uint64_t)k * stride, sz);
            if (d[0] && d[1]) { if (d[2] < lo) lo = d[2]; if ((uint64_t)d[2] + d[0] > hi) hi = (uint64_t)d[2] + d[0]; }
        }
        if (drawlog_on()) printf("DLI f%lld draw indirect mode %u elements %u type %u ib %llx recs %llx max %u n %u stride %u count %s, records %s, idx %llu..%llu (%llu bytes)\n", nvn_front_frame_next(), (unsigned)a[0], elements, t, (unsigned long long)a[2], (unsigned long long)a[3], (unsigned)a[4], n, stride, gcount ? "ON THE GPU" : (a[6] & 2) ? "from memory" : "fixed", grecs ? "ON THE GPU" : "on the CPU", (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)((hi - lo) << t));
        if (elements && hi <= lo) break;
        if (!elements && !grecs) { int any = 0; for (unsigned k = 0; k < n && !any; k++) { uint32_t d[4]; memcpy(d, rec + (uint64_t)k * stride, 16); any = d[0] && d[1]; } if (!any && gcount) break; }
        BufRef ib;
        VRes *ikept = NULL;
        if (elements) {
            static int vrc_ib = -1;
            if (vrc_ib < 0) { const char *e = getenv("WT_VK_VRC_IB"); vrc_ib = e ? atoi(e) : 1; }
            uint64_t ib_addr = a[2] + (lo << t), ib_bytes = (hi - lo) << t;
            if (vrc_ib && vrc_use() && !vrc_cb_touch(ib_addr, ib_bytes)) ikept = vrc_ref(ib_addr, ib_bytes, &ib);
            else buf_ref(ib_addr, ib_bytes, (uint64_t)1 << t, &ib);      /* before the draw is prepared: a ring wrap submits */
            if (ikept) ikept->busy = R.serial + 2;
        }
        uint64_t roff = 0;
        if (gcount && !grecs) {                    /* the records as Vulkan reads them, first index relative to the bound range, empty ones zeroed */
            roff = ring_raw(NULL, (uint64_t)n * sz);
            uint8_t *dst = (uint8_t *)R.ring_mem.map + roff;
            for (unsigned k = 0; k < n; k++) {
                uint32_t d[5]; memcpy(d, rec + (uint64_t)k * stride, sz);
                if (!d[0] || !d[1]) memset(d, 0, sizeof d);
                else if (elements) d[2] -= (uint32_t)lo;
                memcpy(dst + (uint64_t)k * sz, d, sz);
            }
        }
        if ((gcount || grecs) && R.pass_stores) pass_end();      /* a store earlier in this pass may be what the GPU reads: storage_barrier covers INDIRECT_COMMAND_READ */
        g_dp_potential = gcount || grecs || have_count;
        int tmd = !(g_tm_draw++ & 7); LONG64 t0 = tmd ? tk() : 0; int ok = draw_prepare((unsigned)a[0]); if (tmd) g_tm[8] += (tk() - t0) * 8;
        g_dp_potential = 0;
        if (!ok) { R.frame_skipped += n; nvn_front_count(1, n); break; }
        if (ikept) ikept->busy = R.serial + 1;
        if (elements) {
            VkIndexType it = t == 0 ? VK_INDEX_TYPE_UINT8_EXT : t == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            if (!dsh_on() || !g_dsh_ib_ok || g_dsh_ib != ib.buf || g_dsh_iboff != ib.off || g_dsh_it != it) {
                vkCmdBindIndexBuffer(R.cmd, ib.buf, ib.off, it);
                g_dsh_ib = ib.buf; g_dsh_iboff = ib.off; g_dsh_it = it; g_dsh_ib_ok = 1; g_dsh_sent++;
            } else g_dsh_kept++;
        }
        CB *pc = gcount && g_cb_live ? cb_inside(param, 4) : NULL, *rc = grecs && g_cb_live ? cb_inside(a[3], span) : NULL;      /* still live: draw_prepare may have landed them (cb_sync); then guest memory has the bytes */
        if (g_gpucount == 2 && gcount && pc) {     /* a store of this very draw (draw_prepare) comes after its count is read */
            if (!gce_add(pc, param, roff, n, sz)) { R.frame_skipped += n; nvn_front_count(1, n); break; }      /* cannot happen: there was room before draw_prepare */
            if (elements) vkCmdDrawIndexedIndirect(R.cmd, R.ring_gpu, roff, n, sz); else vkCmdDrawIndirect(R.cmd, R.ring_gpu, roff, n, sz);
            g_gc_calls++; g_gc_draws += n; R.frame_draws += n; g_cmd_draws += n; nvn_front_count(0, n);
            ckpt(2, NULL, NULL, NULL);
            break;
        }
        if ((!gcount || pc) && (!grecs || rc) && (gcount || grecs)) {
            VkBuffer rb = grecs ? rc->buf : R.ring_gpu;
            uint64_t ro = grecs ? a[3] - rc->addr : roff, rs = grecs ? stride : sz;
            if (gcount) { if (elements) vkCmdDrawIndexedIndirectCount_(R.cmd, rb, ro, pc->buf, param - pc->addr, n, (uint32_t)rs); else vkCmdDrawIndirectCount_(R.cmd, rb, ro, pc->buf, param - pc->addr, n, (uint32_t)rs); }
            else if (elements) vkCmdDrawIndexedIndirect(R.cmd, rb, ro, n, (uint32_t)rs);
            else vkCmdDrawIndirect(R.cmd, rb, ro, n, (uint32_t)rs);
            if (grecs) g_gr_calls++; else g_gc_calls++;
            g_gc_draws += n; R.frame_draws += n; g_cmd_draws += n; nvn_front_count(0, n);
            ckpt(2, NULL, NULL, NULL);
            break;
        }
        if (gcount || grecs) {                     /* landed meanwhile: from guest memory after all */
            g_gc_fallback++;
            if (gcount) { uint32_t cnt = 0; memcpy(&cnt, indirect_src(param, 4), 4); if (cnt < n) n = cnt; }
            if (grecs) rec = n ? indirect_src(a[3], (uint64_t)(n - 1) * stride + sz) : NULL;
        }
        for (unsigned k = 0; k < n; k++) {
            uint32_t d[5];                     /* arrays: count, instances, first, base instance; elements: count, instances, first index, base vertex, base instance */
            memcpy(d, rec + (uint64_t)k * stride, sz);
            if (!d[0] || !d[1]) continue;
            if (elements && (d[2] < lo || (uint64_t)d[2] + d[0] > hi)) continue;      /* outside the bound range (only after a fallback of the whole-buffer binding) */
            if (elements) vkCmdDrawIndexed(R.cmd, d[0], d[1], (uint32_t)(d[2] - lo), (int32_t)d[3], d[4]);
            else vkCmdDraw(R.cmd, d[0], d[1], d[2], d[3]);
            if (drawlog_on()) printf("DLI f%lld indirect %u of %u: %u %u %u %u %u\n", nvn_front_frame_next(), k, n, d[0], d[1], d[2], d[3], elements ? d[4] : 0);
            R.frame_draws++; g_cmd_draws++; nvn_front_count(0, 1);
        }
        if (g_dump_on) dump_each();
        ckpt(2, NULL, NULL, NULL);                 /* [issue 26] the end of the indirect draws (one "before" marker for all of them) */
        break;
    }
    case OP_COPY_BUF_TEX: cb_sync(); if (g_cb_nkept) cb_kept_all(3); if (g_ngcp) gcp_settle_upto(g_ngcp - 1, 1); copy_buf_tex(m); break;      /* [witchtime] reads guest memory: every GPU copy there first */
    case OP_COPY_TEX_BUF: {                        /* a0 texture, a3 buffer address, a5 / a6 the strides of its command buffer; blob: view, region (as nvn_gl.c) */
        Tex *t = P(a[0]);
        View v;
        int r[6];
        if (!t || t->dead || !a[3]) break;
        memcpy(&v, blob, sizeof v); memcpy(r, blob + 24, 24);
        cb_sync();
        if (g_cb_nkept) cb_kept_all(3);
        if (g_ngcp) gcp_settle_upto(g_ngcp - 1, 1);      /* [witchtime] writes guest memory: every GPU copy there first */
        read_region(t, &v, r, P(a[3]), (int64_t)a[5], (int64_t)a[6]);     /* PR #14 (xtlg511): the strides of its own command buffer */
        ring_inval_all();                         /* guest memory changed: ranges are streamed again */
        break;
    }
    case OP_COPY_TEX_TEX: {
        Tex *s = P(a[0]), *d = P(a[3]);
        View sv, dv;
        int sr[6], dr[6];
        if (!s || !d || s->dead || d->dead) break;
        memcpy(&sv, blob, sizeof sv); memcpy(sr, blob + 24, 24); memcpy(&dv, blob + 48, sizeof dv); memcpy(dr, blob + 72, 24);
        if (a[6] & 4) { dr[0] += dr[3]; dr[3] = -dr[3]; }
        if (a[6] & 8) { dr[1] += dr[4]; dr[4] = -dr[4]; }
        blit_tex(s, &sv, sr, d, &dv, dr, (int)(a[6] & 1));
        lr_record(d);                                  /* [Recomps#1] finding 118: texels the game reads on the CPU */
        if (g_dump_on) dump_tex_op(s, d, "copy");
        break;
    }
    case OP_DOWNSAMPLE: {
        Tex *s = P(a[0]), *d = P(a[1]);
        if (!s || !d || s->dead || d->dead) break;
        int sr[6] = {0, 0, 0, s->b.width, s->b.height, 1}, dr[6] = {0, 0, 0, d->b.width, d->b.height, 1};
        blit_tex(s, NULL, sr, d, NULL, dr, 0);
        lr_record(d);                                  /* [Recomps#1] finding 118: texels the game reads on the CPU */
        if (g_dump_on) dump_tex_op(s, d, "downsample");
        break;
    }
    case OP_CLEARTEX: {                            /* a0 texture, a4 channel mask, a5 0 float / 1 int / 2 uint, a6 whole level; blob: view, region, colour (as nvn_gl.c) */
        Tex *t = P(a[0]);
        View v;
        int r[6];
        Fmt f;
        if (!t || t->dead) break;
        memcpy(&v, blob, sizeof v); memcpy(r, blob + 24, 24);
        int level = (v.set & 0x81) == 0x81 ? v.lvl0 : 0, layer = (v.set & 0x82) == 0x82 ? v.lay0 : 0;
        int whole = a[6] || (r[0] == 0 && r[1] == 0 && r[2] == 0 && r[3] >= lvl_(t->b.width, level) && r[4] >= lvl_(t->b.height, level));
        pass_end();
        VTex *vt = vt_get(t);
        int comps = t->b.format >= 1 && t->b.format <= 0x30 ? (t->b.format - 1) / 12 + 1 : 4;
        if (vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT || !nvn_front_fmt(t->b.format, &f) || f.kind == 4 || vt->decode || vt->expand) { nvn_vk_missing("nvnCommandBufferClearTexture of a depth, compressed or 3-component texture"); break; }
        if (!whole || ((unsigned)a[4] & ((1u << comps) - 1)) != (1u << comps) - 1) { nvn_vk_missing("nvnCommandBufferClearTexture of a part of a level or with a partial channel mask"); break; }
        cmd_begin();
        vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)level, 1, (uint32_t)(vt->is3d ? 0 : layer), 1};
        VkClearColorValue cv;
        memcpy(&cv, blob + 48, 16);
        vkCmdClearColorImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &sr);
        t->gpu_written = 1; t->uploaded = 1;
        if (g_dump_on) dump_tex_op(NULL, t, "cleartex");
        break;
    }
    case OP_CALL: for (int i = 0; i < (int)a[0]; i++) { uint64_t h; memcpy(&h, blob + i * 8, 8); if (depth < 8) replay(h, depth + 1); } break;
    default: { static char msg[OP_COUNT][64]; snprintf(msg[m->op % OP_COUNT], 64, "nvnCommandBuffer%s", nvn_front_op_name(m->op)); nvn_vk_missing(msg[m->op % OP_COUNT]); break; }
    }
}
static void replay(uint64_t handle, int depth) {
    size_t len = 0;
    uint8_t *data = nvn_front_list(handle, &len);
    if (!data) { static int n; n++; if (n <= 10 || !(n & (n - 1))) printf("nvn_vk: command handle %llx is unknown or expired (%d so far; depth %d)\n", (unsigned long long)handle, n, depth); return; }
    for (size_t off = 0; off + sizeof(Cmd) <= len;) {
        const Cmd *m = (const Cmd *)(data + off);
        if (m->size < sizeof(Cmd)) break;
        exec(m, depth);
        off += m->size;
    }
}

/* ---------------------------------------------------------------- the RBackend members */
static void prewarm_wait(void);
static void vk_submit(void *arg) {
    SubmitJob *j = arg;
    if (!V.alive) return;                          /* after the shutdown at exit: the device is gone */
    prewarm_wait();
    LONG64 t0 = tk();
    if (!cb_defer_pending()) cb_sync();            /* what the last batch's dispatches wrote is in guest memory before this batch reads it (keep mode: cb_defer_pending) */
    gcp_settle_done();
    g_cb_batch++;
    if (g_cb_nkept) cb_kept_age();
    else oq_poll();                                /* [Recomps#1] finding 118: finished read-backs (and counter reports) land at every batch start too, not only when kept compute buffers age */
    cb_kept_index();
    LONG64 t1 = tk();
    if (g_in_fight) { g_tl_t0 = t0; g_tl_first = g_tl_last = 0; } else g_tl_t0 = 0;
    nvn_front_batch_begin();
    g_tex_batch_gen++;
    ring_inval_all();                              /* guest memory may have changed since the last batch */
    { void nvn_front_tex_prefetch(uint32_t gen); nvn_front_tex_prefetch(R.tex_mem_gen); }      /* nvn_gl.c: the texture clusters' write-watch questions to its helper thread */
    if (g_scan_on) { LONG64 ts = tk(); Scan s; scan_begin(&s); for (int i = 0; i < j->count; i++) scan_list(j->handles[i], 0, &s); g_tm[9] += tk() - ts; }      /* session 4: what this batch will need goes to the workers before it is replayed */
    { void nvn_front_racechk(const uint64_t *handles, int count, int phase); nvn_front_racechk(j->handles, j->count, 1);      /* round 18, TEST (WT_RACECHK) */
      for (int i = 0; i < j->count; i++) replay(j->handles[i], 0);
      nvn_front_racechk(j->handles, j->count, 2); }
    cb_batch_end();
    g_tm[7] += t1 - t0; g_tm[3] += tk() - t1;
    nvn_front_count(3, 1);
}
static void vk_submit_async(void *arg) { SubmitJob *j = arg; j->handles = (const uint64_t *)(j + 1); vk_submit(j); }
static void vk_idle(void) { if (V.alive) { cb_poll(); nvn_front_take_dead(vk_drop); } }
static void vk_housekeeping(void *arg) { (void)arg; if (V.alive) nvn_front_take_dead(vk_drop); }
static void vk_flush(void *arg) { (void)arg; if (V.alive) cmd_submit(NULL, NULL); }
static void vk_finish(void *arg) { (void)arg; if (V.alive) cmd_wait_all(); }
static void sync_ran(SyncObj *o) { if (InterlockedIncrement(&o->ran) > o->posted) o->unsafe = 1; nvn_front_done_moved(); }      /* finding 138: after s (nvn_gl.c sync_fast_done reads ran, then s); a game thread waiting for it looks again */
static void vk_fence(void *arg) { SyncJob *j = arg; if (j->o->dead || !V.alive) return; j->o->s = (void *)(uintptr_t)(cmd_submit(NULL, NULL) + 1); sync_ran(j->o); }
static void vk_sync_wait(void *arg) {
    SyncJob *j = arg;
    uint64_t want = (uint64_t)(uintptr_t)j->o->s;
    if (!V.alive) { j->result = 0; return; }                /* the shutdown at exit took the device: a game thread's wait during report_and_exit is not a failure */
    if (!want) { j->result = 3; return; }                   /* never fenced */
    want--;
    gcp_settle_done();                             /* [witchtime] the game reads what GPU copies wrote once its fence is signalled */
    if (want <= R.done) { j->result = 0; return; }
    for (int i = 0; i < NSLOT; i++) {
        Slot *s = &R.slot[i];
        if (!s->pending || s->serial != want) continue;
        LONG64 tw0 = tk();
        VkResult r = ck_wait(s, j->timeout);
        if (g_tl_t0 && j->timeout && !j->flags) { LONG64 now = tk(); g_tl_sum[3]++; g_tl_sum[4] += now - tw0; g_tl_sum[5] += now - g_tl_t0; }
        if (r == VK_SUCCESS) { slot_wait(s); j->result = 1; cb_poll(); }      /* [Recomps#1] slot_wait: older slots and counter reports land first */ else j->result = r == VK_TIMEOUT ? 2 : 3;
        return;
    }
    j->result = 0;                                  /* its command buffer was reused: finished long ago */
}
static void vk_server_wait(void *arg) { SyncJob *j = arg; j->timeout = ~0ull; if (!V.alive) { j->result = 1; return; } if (j->o->s) vk_sync_wait(j); j->result = j->o->s != NULL; }
static void vk_sync_drop(void *arg) { SyncObj *o = arg; o->s = NULL; }
static void vk_reset_status(void *arg) { *(int *)arg = 0; }       /* NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR: a lost device ends the process with its own message */
static void vk_no_grid(void *arg) { nvn_vk_missing("nvnMultisampleStateGetSampleLocationsGrid"); ((int *)arg)[0] = ((int *)arg)[1] = 1; }

/* [Recomps#1] TEST ONLY (resolution scale, finding 83): WT_VK_DUMPTEX=<frame>,<game w>x<h>,<NVN format hex, 0 = any>[,<max>]
 * In presented frame <frame>, every image of a texture of that game size and format is copied out (level 0, layer 0, the
 * depth aspect of a depth format) after each pass that had it as a target and after each copy / downsample / clear into it;
 * the copies are written at that frame's present to WT_VK_DUMPDIR (default "dump") as d<seq>.raw (rows top first, the
 * image's own size: scaled when the texture is) with index.tsv: one line per pass of the frame (dumped or not), so two runs
 * can be compared pass by pass (scripts/dumptex_compare.py). The frame is waited for once at its present. */
typedef struct { VkBuffer buf; VMem mem; int seq, w, h, bpb, vkfmt, gw, gh, nfmt; } DumpRec;
static DumpRec g_dumps[512];
static int g_dump_n = 1;                          /* [Recomps#1] TEST: WT_VK_DUMPN=<n>: n consecutive frames (index_<frame>.tsv each) */
static int g_ndump, g_dump_frame = -1, g_dump_w, g_dump_h, g_dump_fmt, g_dump_max = 400, g_dump_seq, g_dump_pass;
static FILE *g_dump_idx;
static char g_dump_dir[MAX_PATH] = "dump";
static struct { Tex *t[9]; int n, w, h, rs, ncol, draws0; } g_dp;
static void dump_init(void) {
    const char *e = getenv("WT_VK_DUMPTEX"), *d = getenv("WT_VK_DUMPDIR");
    if (!e) return;
    if (sscanf(e, "%d,%dx%d,%x,%d", &g_dump_frame, &g_dump_w, &g_dump_h, &g_dump_fmt, &g_dump_max) < 4) { printf("nvn_vk_dump: WT_VK_DUMPTEX=%s not understood (<frame>,<w>x<h>,<fmt hex>[,<max>])\n", e); return; }
    if (d) snprintf(g_dump_dir, sizeof g_dump_dir, "%s", d);
    if (getenv("WT_VK_DUMPN")) g_dump_n = atoi(getenv("WT_VK_DUMPN")) > 1 ? atoi(getenv("WT_VK_DUMPN")) : 1;
    if (g_dump_max > 512) g_dump_max = 512;
    CreateDirectoryA(g_dump_dir, NULL);
    g_dump_on = 1;
    printf("nvn_vk_dump: TEST: frame %d, textures %dx%d format 0x%x, into %s\n", g_dump_frame, g_dump_w, g_dump_h, g_dump_fmt, g_dump_dir);
}
static int dump_active(void) { return g_dump_on && nvn_front_frame_next() == g_dump_frame; }
static void dump_each(void) { static int on = -1; if (on < 0) on = getenv("WT_VK_DUMPEACH") != NULL; if (on && dump_active()) pass_end(); }
static int dump_match(Tex *t) { return t && !t->dead && t->b.width == g_dump_w && t->b.height == g_dump_h && (!g_dump_fmt || t->b.format == g_dump_fmt); }
static int dump_one(Tex *t) {                      /* no pass is open; returns the dump's number, -1 when none */
    VTex *vt = t->vk;
    if (!vt || g_ndump >= g_dump_max || vt->samples > 1) return -1;
    VkFlags asp = vt->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : vt->aspect;
    int bpb = asp == VK_IMAGE_ASPECT_DEPTH_BIT ? (vt->fmt == VK_FORMAT_D16_UNORM ? 2 : 4) : vt->gfmt ? 8 : vt->bpb;      /* ([witchtime] from Moon River #152: a 16-bit target, vkfmt says so) */
    if (asp == VK_IMAGE_ASPECT_COLOR_BIT && (vt->bw != 1 || vt->bh != 1)) return -1;
    DumpRec *r = &g_dumps[g_ndump];
    uint64_t size = (uint64_t)vt->w * vt->h * bpb;
    r->buf = vbuf_new(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &r->mem);
    r->seq = g_dump_seq++; r->w = vt->w; r->h = vt->h; r->bpb = bpb; r->vkfmt = (int)vt->fmt; r->gw = t->b.width; r->gh = t->b.height; r->nfmt = t->b.format;
    cmd_begin();
    VkImageLayout was = vt->layout;
    vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = asp; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)vt->w; c.imageExtent.height = (uint32_t)vt->h; c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, r->buf, 1, &c);
    if (was != VK_IMAGE_LAYOUT_UNDEFINED) vt_layout(vt, was);
    g_ndump++;
    return r->seq;
}
static void dump_idx_open(void) {
    if (g_dump_idx) return;
    char p[MAX_PATH + 32]; if (g_dump_n > 1) snprintf(p, sizeof p, "%s/index_%d.tsv", g_dump_dir, g_dump_frame); else snprintf(p, sizeof p, "%s/index.tsv", g_dump_dir);
    g_dump_idx = fopen(p, "w");
    if (g_dump_idx) fprintf(g_dump_idx, "pass\tkind\tdraws\tpass_w\tpass_h\tscaled\ttargets\tdumps\n");
}
static void dump_pass_begin(int w, int h) {
    if (!dump_active()) return;
    g_dp.n = 0; g_dp.w = w; g_dp.h = h; g_dp.rs = R.pass_rs; g_dp.ncol = R.ncol; g_dp.draws0 = (int)R.frame_draws;
    for (int i = 0; i < R.ncol; i++) g_dp.t[g_dp.n++] = R.col[i].tex;
    g_dp.t[g_dp.n++] = R.depth.tex;
}
static void dump_desc(char *s, size_t n, Tex *t, const char *role) {
    VTex *vt = t && !t->dead ? t->vk : NULL;
    size_t l = strlen(s);
    if (!t) return;
    snprintf(s + l, n - l, "%s%s:%dx%d/0x%x>%dx%d%s", l ? " " : "", role, t->b.width, t->b.height, t->b.format, vt ? vt->w : 0, vt ? vt->h : 0, vt && vt->rs ? "S" : "");
}
static void dump_pass_end(void) {
    if (!dump_active() || !g_dp.n) return;
    char tg[600] = "", dd[200] = "";
    dump_idx_open();
    for (int i = 0; i < g_dp.n; i++) {
        Tex *t = g_dp.t[i];
        char role[8]; snprintf(role, sizeof role, i < g_dp.ncol ? "c%d" : "d", i);
        dump_desc(tg, sizeof tg, t, role);
        if (dump_match(t)) { int q = dump_one(t); if (q >= 0) { size_t l = strlen(dd); snprintf(dd + l, sizeof dd - l, "%s%s=%d", l ? " " : "", role, q); } }
    }
    if (g_dump_idx) fprintf(g_dump_idx, "%d\tpass\t%d-%lld\t%d\t%d\t%d\t%s\t%s\tscissor %d %d,%d,%d,%d viewport %d %g,%g,%g,%g\n", g_dump_pass, g_dp.draws0, (long long)R.frame_draws, g_dp.w, g_dp.h, g_dp.rs, tg, dd,
                            R.have_scissor, R.scissor[0], R.scissor[1], R.scissor[2], R.scissor[3], R.have_viewport, (double)R.viewport[0], (double)R.viewport[1], (double)R.viewport[2], (double)R.viewport[3]);
    g_dump_pass++; g_dp.n = 0;
}
static void dump_tex_op(Tex *s, Tex *d, const char *what) {
    if (!dump_active()) return;
    char tg[600] = "", dd[64] = "";
    dump_idx_open();
    dump_desc(tg, sizeof tg, s, "src"); dump_desc(tg, sizeof tg, d, "dst");
    pass_end();
    if (dump_match(d)) { int q = dump_one(d); if (q >= 0) snprintf(dd, sizeof dd, "dst=%d", q); }
    if (g_dump_idx) fprintf(g_dump_idx, "%d\t%s\t%lld\t0\t0\t0\t%s\t%s\n", g_dump_pass, what, (long long)R.frame_draws, tg, dd);
    g_dump_pass++;
}
static void dump_flush(void) {                     /* at the dump frame's present: wait, write */
    if (!g_ndump && !g_dump_idx) return;
    pass_end();
    cmd_wait_all();
    for (int i = 0; i < g_ndump; i++) {
        DumpRec *r = &g_dumps[i];
        char p[MAX_PATH + 16]; snprintf(p, sizeof p, "%s/d%03d.raw", g_dump_dir, r->seq);
        FILE *f = fopen(p, "wb");
        if (f) { fwrite(r->mem.map, 1, (size_t)r->w * r->h * r->bpb, f); fclose(f); }
        if (g_dump_idx) fprintf(g_dump_idx, "#dump\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t0x%x\n", r->seq, r->w, r->h, r->bpb, r->vkfmt, r->gw, r->gh, r->nfmt);
        vkDestroyBuffer(V.device, r->buf, NULL); vmem_free(r->mem);
    }
    printf("nvn_vk_dump: TEST: frame %d: %d passes / copies listed, %d images written to %s\n", g_dump_frame, g_dump_pass, g_ndump, g_dump_dir);
    if (g_dump_idx) fclose(g_dump_idx);
    g_dump_idx = NULL; g_ndump = 0; g_dump_on = 0;
    if (--g_dump_n > 0) { g_dump_frame++; g_dump_pass = 0; g_dump_on = 1; }      /* WT_VK_DUMPN: the next frame too (shadow flicker) */
}
/* The window texture as a 24-bit BMP, the file save_bmp of the OpenGL path writes (row 0 of the texture is the top row). */
typedef struct { char path[MAX_PATH]; uint8_t *px; int w, h, bgr; } BmpJob;
static volatile LONG g_bmp_pending;
static DWORD WINAPI bmp_write_thread(LPVOID arg) {      /* [Recomps#1] encode and write one screenshot (save_bmp_vk) */
    BmpJob *j = arg;
    int w = j->w, h = j->h, bgr = j->bgr;
    {   /* TEST: WT_SHOT_SCALE=<k>: every k-th pixel of every k-th row (small pictures of many frames in a row) */
        static int k = -1;
        if (k < 0) k = getenv("WT_SHOT_SCALE") ? atoi(getenv("WT_SHOT_SCALE")) : 1;
        if (k > 1) {
            int w2 = w / k, h2 = h / k;
            for (int y = 0; y < h2; y++) for (int x = 0; x < w2; x++) memcpy(j->px + ((size_t)y * w2 + x) * 4, j->px + ((size_t)y * k * w + (size_t)x * k) * 4, 4);
            w = w2; h = h2;
        }
    }
    uint8_t head[54] = {'B', 'M'}, *rowb;
    uint32_t row = ((uint32_t)w * 3 + 3) & ~3u, size = 54 + row * (uint32_t)h, v;
    FILE *f = fopen(j->path, "wb");
    if (f) {
        memcpy(head + 2, &size, 4); v = 54; memcpy(head + 10, &v, 4); v = 40; memcpy(head + 14, &v, 4); memcpy(head + 18, &w, 4); memcpy(head + 22, &h, 4); head[26] = 1; head[28] = 24;
        fwrite(head, 1, 54, f);
        rowb = calloc(1, row);
        for (int y = h - 1; y >= 0; y--) {
            const uint8_t *s = j->px + (size_t)y * w * 4;
            for (int x = 0; x < w; x++) { rowb[x * 3] = s[x * 4 + (bgr ? 0 : 2)]; rowb[x * 3 + 1] = s[x * 4 + 1]; rowb[x * 3 + 2] = s[x * 4 + (bgr ? 2 : 0)]; }
            fwrite(rowb, 1, row, f);
        }
        free(rowb); fclose(f);
        printf("nvn_gl: saved %s (%dx%d)\n", j->path, w, h);      /* the front end's line, word for word: tests/ref/port_capture.py and the shot tools look for it */
    }
    free(j->px); free(j);
    InterlockedDecrement(&g_bmp_pending);
    return 0;
}
static void save_bmp_vk(const char *path, VTex *vt) {
    VMem mem;
    VkFormat gf = vt->gfmt ? vt->gfmt : vt->fmt;   /* [witchtime] from Moon River #152: a 16-bit target is read back through its 8-bit format (read_region) */
    int w = vt->w, h = vt->h, bgr = gf == VK_FORMAT_B8G8R8A8_UNORM || gf == VK_FORMAT_B8G8R8A8_SRGB;
    if (vt->rs && getenv("WT_VK_SHOT_NATIVE") && atoi(getenv("WT_VK_SHOT_NATIVE"))) {      /* track O: the scaled image itself, texel for texel (the default below is the game's size, filtered up as the window shows it) */
        VMem m2;
        uint64_t size = (uint64_t)w * h * 4;
        VkBuffer buf = vbuf_new(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &m2);
        VkBufferImageCopy c;
        if (vt->bpb != 4 || vt->gfmt || vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { vkDestroyBuffer(V.device, buf, NULL); vmem_free(m2); return; }
        pass_end(); cmd_begin();
        VkImageLayout was = vt->layout;
        vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        memset(&c, 0, sizeof c);
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)w; c.imageExtent.height = (uint32_t)h; c.imageExtent.depth = 1;
        vkCmdCopyImageToBuffer(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &c);
        if (was != VK_IMAGE_LAYOUT_UNDEFINED) vt_layout(vt, was);
        cmd_wait_all();
        FILE *f = fopen(path, "wb");
        if (f) {
            uint8_t head[54] = {'B', 'M'};
            uint32_t row = ((uint32_t)w * 3 + 3) & ~3u, fsize = 54 + row * (uint32_t)h, v;
            uint8_t *rowb = calloc(1, row);
            memcpy(head + 2, &fsize, 4); v = 54; memcpy(head + 10, &v, 4); v = 40; memcpy(head + 14, &v, 4); memcpy(head + 18, &w, 4); memcpy(head + 22, &h, 4); head[26] = 1; head[28] = 24;
            fwrite(head, 1, 54, f);
            for (int y = h - 1; y >= 0; y--) {
                const uint8_t *s = (const uint8_t *)m2.map + (size_t)y * w * 4;
                for (int x = 0; x < w; x++) { rowb[x * 3] = s[x * 4 + (bgr ? 0 : 2)]; rowb[x * 3 + 1] = s[x * 4 + 1]; rowb[x * 3 + 2] = s[x * 4 + (bgr ? 2 : 0)]; }
                fwrite(rowb, 1, row, f);
            }
            free(rowb); fclose(f);
            printf("nvn_gl: saved %s (%dx%d)\n", path, w, h);
        }
        vkDestroyBuffer(V.device, buf, NULL); vmem_free(m2);
        return;
    }
    if (vt->rs) { w = vt->t->b.width; h = vt->t->b.height; }      /* track O: read_region takes the game's rectangle */
    if (vt->bpb != 4 || vt->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { printf("nvn_vk: screenshot: the window texture's format %d is not an 8-bit RGBA one; not saved\n", (int)vt->fmt); return; }
    /* session 5: through read_region, the path of ReadTexels / CopyTextureToBuffer (so every screenshot exercises it) */
    int rr[6] = {0, 0, 0, w, h, 1};
    uint8_t *px = malloc((size_t)w * h * 4);
    (void)mem;
    if (!px || !read_region(vt->t, NULL, rr, px, 0, 0)) { free(px); return; }
    /* [Recomps#1] the BMP is encoded and written by a worker thread: on the render thread it took ~19 ms of the frame, so
     * every saved frame was a 38 ms frame in the statistics (finding 81). Only the read-back above stays here. */
    BmpJob *j = malloc(sizeof *j);
    if (!j) { free(px); return; }
    snprintf(j->path, sizeof j->path, "%s", path); j->px = px; j->w = w; j->h = h; j->bgr = bgr;
    InterlockedIncrement(&g_bmp_pending);
    HANDLE th = CreateThread(NULL, 0, bmp_write_thread, j, 0, NULL);
    if (th) CloseHandle(th); else bmp_write_thread(j);
}
static VkSemaphore g_sem[NSLOT][2];
static VkSemaphore g_sem_img[16];                  /* session 11: the "rendering finished" semaphore, one per swapchain image */
static int g_isem;
/* Session 11, the PROGRESS BAR: our own overlay, drawn over the swapchain image after the blit of the game's picture (never
 * into the game's textures, so pictures saved by WT_SHOT* do not have it). A bar at the bottom of the window:
 *   - while the loading barrier holds a loading screen: the same picture is presented again about ten times a second with
 *     the bar growing (jobs done of jobs queued when the hold began), so the screen is not a still picture;
 *   - while the container store is read from data.arc (first start) and while the preparation runs: a thinner bar on every
 *     presented frame, NOT near a fight.
 * WT_VK_PROGRESS=0 turns it off. The image: 8x8, two layers (bar colour, track colour), cleared once; drawn by two blits.
 * The first-start screen (screen = 1) is pcmenu.c's draw_prep, copied over the frame by pcm_vk_draw: nothing is drawn here. */
static struct { VkImage img; VMem mem; int made, on; float frac; int thick; void *bar_arg; int screen; } g_ovl = {.on = -1};
static void xfer_wait(void) {                  /* a transfer write before another into the same pixels (sync validation: WRITE_AFTER_WRITE) */
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(R.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void overlay_draw(VkImage dst) {                /* dst: the swapchain image, or in HDR the 8-bit picture (finding 147) */
    if (g_ovl.on < 0) g_ovl.on = !(getenv("WT_VK_PROGRESS") && !atoi(getenv("WT_VK_PROGRESS")));
    if ((!g_ovl.on && !g_ovl.screen) || g_ovl.thick <= 0) return;
    if (g_ovl.screen) return;                                  /* the first-start screen, bar included, is the panel (pcm_vk_draw) */
    if (g_ovl.thick < 8) g_ovl_frames++;
    VkImageSubresourceRange sr2 = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (!g_ovl.made) {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        VkMemoryRequirements rq;
        VkClearColorValue c0 = {{0.92f, 0.92f, 0.92f, 1.0f}}, c1 = {{0.06f, 0.06f, 0.06f, 1.0f}};
        ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_B8G8R8A8_UNORM; ci.extent.width = 8; ci.extent.height = 8; ci.extent.depth = 1; ci.mipLevels = 1; ci.arrayLayers = 2;
        ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VKC(vkCreateImage(V.device, &ci, NULL, &g_ovl.img));
        vkGetImageMemoryRequirements(V.device, g_ovl.img, &rq);
        g_ovl.mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        VKC(vkBindImageMemory(V.device, g_ovl.img, g_ovl.mem.mem, g_ovl.mem.off));
        image_barrier(g_ovl.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdClearColorImage(R.cmd, g_ovl.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c0, 1, &sr2);
        sr2.baseArrayLayer = 1;
        vkCmdClearColorImage(R.cmd, g_ovl.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c1, 1, &sr2);
        image_barrier(g_ovl.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        g_ovl.made = 1;
    }
    int W = (int)V.extent.width, H = (int)V.extent.height, th = g_ovl.thick * H / 720, x0 = W / 10, x1 = W - W / 10, y1 = H - H / 40, y0;
    float f = g_ovl.frac < 0 ? 0 : g_ovl.frac > 1 ? 1 : g_ovl.frac;
    if (th < 2) th = 2;
    y0 = y1 - th;
    if (x1 - x0 < 8 || y0 < 0) return;
    for (int pass = 0; pass < 2; pass++) {          /* the track, then the bar over it */
        VkImageBlit b;
        int xe = pass ? x0 + (int)((float)(x1 - x0) * f) : x1;
        if (xe <= x0) continue;
        xfer_wait();                                /* over the presented frame, then the bar over the track */
        memset(&b, 0, sizeof b);
        b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = 1; b.srcSubresource.baseArrayLayer = pass ? 0 : 1;
        b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.dstSubresource.layerCount = 1;
        b.srcOffsets[1].x = 8; b.srcOffsets[1].y = 8; b.srcOffsets[1].z = 1;
        b.dstOffsets[0].x = pass ? x0 : x0 - 2; b.dstOffsets[0].y = pass ? y0 : y0 - 2; b.dstOffsets[1].x = pass ? xe : x1 + 2; b.dstOffsets[1].y = pass ? y1 : y1 + 2; b.dstOffsets[1].z = 1;
        vkCmdBlitImage(R.cmd, g_ovl.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    }
}

/* [Recomps#1] finding 147: HDR output. With Windows HDR on, the 8-bit sRGB swapchain was composed by Windows, and players
 * saw the game "very dim, dull colours". Now, while Windows HDR is on for the window's monitor (hdr = auto) or always
 * (hdr = on), the swapchain is HDR10 (A2B10G10R10, PQ, BT.2020) or scRGB (hdr_format = scrgb: 16-bit float, linear).
 * vk_present2 blits the frame, the bars and the overlay into an 8-bit picture of the window's size exactly as it does into
 * an SDR swapchain image, and one triangle over the window writes that picture into the swapchain image: its values to
 * light (gamma 2.2, or the sRGB curve with hdr_gamma = srgb) times the game's white (hdr_paper_white; auto = Windows' SDR
 * content brightness of that monitor), then BT.2020 + PQ (HDR10) or as they are (scRGB: 1.0 = 80 nits). The monitor is
 * asked once a second on a thread of its own (QueryDisplayConfig): a change of Windows' HDR switch, or a move to a monitor
 * where it differs, makes the swapchain again; a change of the brightness slider reaches the next frame.
 * [witchtime] Linux: the same swapchains on Wayland; whether HDR is on, the desktop's white and the monitor's peak are SDL's
 * window properties (the colour management protocol), read at every present. X11 offers no HDR swapchain: SDR.
 * [witchtime] The scene's bright parts above white (hdr_peak above the white): the four tone map stages write them
 * (nvn_vk_m4.c hdr_stage_text) into the game's own R11G11B10F target. Everything after it is as it was: FXAA draws that
 * target into the 8-bit window texture, which cuts it off at white, the HUD goes over it, and the present blits it into the
 * 8-bit picture. The pass below then reads the tone map's target of this frame next to the picture and adds what it holds
 * above white, where the picture still shows the scene: where the two differ (the HUD, a menu, the PC panel) nothing is
 * added. So menus, the HUD and movies stay at or below white, and no image of the game changes its format.
 * shortcut: R11G11B10F has 6 bits of mantissa (5 for blue): steps of 1.5 % above white. A floating-point target of the
 * tone map (as rs_promote remakes it) if a glow shows bands. */
static struct {
    VkImage img; VMem mem; VkImageView view; VkFormat fmt; uint32_t w, h;          /* the 8-bit picture ([witchtime] from Moon River #152: 16 bits with color_depth = 16) */
    VkSampler smp; VkDescriptorSetLayout dl; VkPipelineLayout pl; VkDescriptorPool dp; VkDescriptorSet set[8]; unsigned iset;      /* a set per present, 8 in turn: the frames in flight read theirs */
    LONG64 frame; float rect[4];                   /* [witchtime] the present's frame and where its blit put the game's picture in the window (w 0: nowhere) */
    VkShaderModule vs, fs; VkPipeline pipe; VkFormat pipe_fmt;
    VkFramebuffer fbs[16];                         /* [issue 55] swapchain framebuffers when D.use_rp */
    int broken, said_none, mode_said; float white_said, peak_said;
    int deband, deband_alt, deb_broken;            /* [witchtime] this present debands (deband_want); WT_DEBAND=alt; the pass refused in SDR (the deband off, HDR still tried) */
} g_hdr = {.mode_said = -1};
/* [witchtime] from Moon River #75, deband = on (the default; off on Android) | off: dark skies, fog and glows show blocky
 * colour bands (compressed textures, 8-bit targets; the scene is RGBA8 already). The pass above smooths them at the present:
 * in SDR vk_present2 then blits into the 8-bit picture too, and the pass writes it into the swapchain image. Moon River's
 * tuning (Bayonetta 2's Chapter XIII sky): radius 32 px at 2160 lines, threshold 0.02 (5 of 255); about 0.2 ms at
 * 3440x1440 on an RX 9070 XT. WT_DEBAND = 0 | 1 | alt (every other 30 frames, an A/B in one run) wins. */
#define DEBAND_RADIUS_2160 32.0f
#define DEBAND_THRESHOLD 0.02f
static int g_present_pic;                          /* this present goes through the 8-bit picture (HDR or the deband): nvn_vk_pcmenu.c reads it under the panel */
static int deband_want(LONG64 frame) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("WT_DEBAND"); env = !e ? -1 : !strcmp(e, "alt") ? 2 : atoi(e) != 0; g_hdr.deband_alt = env == 2; if (e) { printf("nvn_vk: WT_DEBAND=%s\n", e); fflush(stdout); } }
    if (env == 2) return (frame / 30) % 2 == 0;
    return env >= 0 ? env : !gfx_options()->no_deband;
}
static volatile LONG g_hdr_on = -1, g_hdr_white_mn = 80000;      /* the window's monitor: Windows HDR on 1 / off 0 / not asked yet -1; its SDR white in thousandths of a nit */
static volatile LONG g_hdr_peak_mn;                /* [witchtime] its peak brightness in thousandths of a nit; 0 = not known */
static float hdr_white(void) { float w = gfx_options()->hdr_paper_white; return w > 0 ? w : (float)g_hdr_white_mn / 1000.0f; }
static float hdr_peak(void) {                      /* never below the white */
    float w = hdr_white(), p = gfx_options()->hdr_peak > 0 ? gfx_options()->hdr_peak : g_hdr_peak_mn > 0 ? (float)g_hdr_peak_mn / 1000.0f : 1000.0f;      /* shortcut: Windows is not asked for the monitor's peak (IDXGIOutput6::GetDesc1), hdr_peak says it */
    return p > w ? p : w;
}
/* What the tone map stages are made for (g_hdr_var; render thread, at a present): 0 = nothing above white (SDR, or a peak
 * within an eighth of the white). */
static LONG hdr_var(void) {
    if (!V.hdr) return 0;
    LONG e = (LONG)(hdr_peak() / hdr_white() * 8.0f + 0.5f);
    return e <= 8 ? 0 : (e > 1000 ? 1000 : e) | (gfx_options()->hdr_srgb ? 1 << 30 : 0);
}
#ifdef _WIN32
typedef struct { UINT32 type, size; LUID adapter; UINT32 id; } HdrDcHead;      /* DISPLAYCONFIG_DEVICE_INFO_HEADER and the answers used (wingdi.h; declared here for any SDK) */
typedef struct { HdrDcHead h; WCHAR gdi[32]; } HdrDcSource;                                                    /* type 1: the source's GDI name (\\.\DISPLAY1) */
typedef struct { HdrDcHead h; UINT32 flags, tech; UINT16 mfg, product; UINT32 conn; WCHAR name[64], path[128]; } HdrDcTarget;      /* type 2: the monitor's name */
typedef struct { HdrDcHead h; UINT32 value, encoding, bits; } HdrDcColor;       /* type 9: value bit 1 advanced colour on, bit 2 wide colour enforced (SDR with colour management) */
typedef struct { HdrDcHead h; UINT32 value, encoding, bits, mode; } HdrDcColor2;      /* type 15 (Windows 11 24H2): mode 2 = HDR */
typedef struct { HdrDcHead h; UINT32 level; } HdrDcWhite;                       /* type 11: the SDR white level, 1000 = 80 nits */
typedef struct { LUID sa; UINT32 sid, smode, sflags; LUID ta; UINT32 tid, tmode, tech, rot, scale, rn, rd, scan; BOOL avail; UINT32 tflags, flags; } HdrPath;      /* DISPLAYCONFIG_PATH_INFO */
typedef struct { UINT32 type, id; LUID adapter; BYTE info[48]; } HdrMode;      /* DISPLAYCONFIG_MODE_INFO */
static LONG (WINAPI *g_dc_sizes)(UINT32, UINT32 *, UINT32 *);
static LONG (WINAPI *g_dc_query)(UINT32, UINT32 *, HdrPath *, UINT32 *, HdrMode *, void *);
static LONG (WINAPI *g_dc_info)(HdrDcHead *);
static int hdr_dc(HdrDcHead *h, UINT32 type, UINT32 size, LUID a, UINT32 id) { h->type = type; h->size = size; h->adapter = a; h->id = id; return g_dc_info(h) == ERROR_SUCCESS; }
static void hdr_query(void) {                      /* the render thread the first time, then the watch thread */
    if (!g_dc_info) {
        HMODULE u = GetModuleHandleA("user32.dll");
        g_dc_sizes = u ? (void *)GetProcAddress(u, "GetDisplayConfigBufferSizes") : NULL; g_dc_query = u ? (void *)GetProcAddress(u, "QueryDisplayConfig") : NULL;
        g_dc_info = u ? (void *)GetProcAddress(u, "DisplayConfigGetDeviceInfo") : NULL;
        if (!g_dc_sizes || !g_dc_query || !g_dc_info) { g_dc_info = NULL; InterlockedExchange(&g_hdr_on, 0); return; }
    }
    MONITORINFOEXW mi;
    memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
    HMONITOR mon = MonitorFromWindow(V.hwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon || !GetMonitorInfoW(mon, (MONITORINFO *)&mi)) return;
    UINT32 np = 0, nm = 0;
    if (g_dc_sizes(2 /* QDC_ONLY_ACTIVE_PATHS */, &np, &nm) != ERROR_SUCCESS || !np) return;
    HdrPath *p = calloc(np, sizeof *p);
    HdrMode *m = calloc(nm + 1, sizeof *m);
    int found = 0, on = 0;
    LONG white = 80000;
    WCHAR name[64] = L"?";
    if (p && m && g_dc_query(2, &np, p, &nm, m, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < np && !found; i++) {
            HdrDcSource s; HdrDcColor2 c2; HdrDcColor c; HdrDcWhite w; HdrDcTarget t;
            memset(&s, 0, sizeof s); memset(&c2, 0, sizeof c2); memset(&c, 0, sizeof c); memset(&w, 0, sizeof w); memset(&t, 0, sizeof t);
            if (!hdr_dc(&s.h, 1, sizeof s, p[i].sa, p[i].sid) || wcscmp(s.gdi, mi.szDevice)) continue;
            found = 1;
            if (hdr_dc(&c2.h, 15, sizeof c2, p[i].ta, p[i].tid)) on = c2.mode == 2;
            else if (hdr_dc(&c.h, 9, sizeof c, p[i].ta, p[i].tid)) on = (c.value & 2) && !(c.value & 4);
            if (hdr_dc(&w.h, 11, sizeof w, p[i].ta, p[i].tid) && w.level >= 1000 && w.level <= 100000) white = (LONG)w.level * 80;
            if (hdr_dc(&t.h, 2, sizeof t, p[i].ta, p[i].tid) && t.name[0]) memcpy(name, t.name, sizeof name);
        }
    }
    free(p); free(m);
    if (!found) return;                            /* the monitor is not among the active paths (a moment of a display change): asked again in a second */
    name[63] = 0;
    LONG was = InterlockedExchange(&g_hdr_on, on), was_w = InterlockedExchange(&g_hdr_white_mn, white);
    if (was != on || (on && (was_w - white > 500 || white - was_w > 500))) {
        if (on) printf("nvn_vk_hdr: monitor '%ls': Windows HDR is on, SDR content brightness %.0f nits\n", name, (double)white / 1000.0);
        else printf("nvn_vk_hdr: monitor '%ls': Windows HDR is off\n", name);
        fflush(stdout);
    }
}
static DWORD WINAPI hdr_watch(LPVOID arg) { (void)arg; for (;;) { Sleep(1000); hdr_query(); } return 0; }
#else
static void hdr_query(void) {                      /* [witchtime] Linux, the render thread at every present: SDL's window properties */
    SDL_PropertiesID p = SDL_GetWindowProperties((SDL_Window *)V.hwnd);
    LONG on = SDL_GetBooleanProperty(p, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    /* [#180] The desktop shows 203 nits of a PQ or scRGB picture (their reference white, color-management-v1) at its own
     * brightness of SDR programs, so that is the white, and the monitor's peak in the picture's nits is 203 x the headroom.
     * SDL's SDR white is the reference of the desktop's preferred description (80 on KDE), not of ours: white at 80 was
     * 0.39 of the desktop's white. */
    LONG white = 203000;
    LONG peak = on ? (LONG)((float)white * SDL_GetFloatProperty(p, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f)) : 0;
    LONG was = InterlockedExchange(&g_hdr_on, on), was_p = InterlockedExchange(&g_hdr_peak_mn, peak);
    InterlockedExchange(&g_hdr_white_mn, white);
    if (was != on || (on && (was_p - peak > 500 || peak - was_p > 500))) {
        if (on) printf("nvn_vk_hdr: the desktop's HDR is on for the window: the monitor's peak is %.2f times the desktop's white (white 203 nits in the picture, peak %.0f)\n", (double)peak / (double)white, (double)peak / 1000.0);
        else printf("nvn_vk_hdr: the desktop's HDR is off for the window (or the session is not Wayland)\n");
        fflush(stdout);
    }
}
#endif
/* What the next swapchain is: 0 SDR, 1 HDR10, 2 scRGB (render thread). */
static int hdr_mode_want(void) {
    const GfxOptions *o = gfx_options();
    if (o->hdr == 1 || g_hdr.broken) return 0;
    int mode = o->hdr_scrgb ? 2 : 1;
    if (!(mode == 2 ? V.scrgb : V.hdr10).format) {
        if (!g_hdr.said_none) { g_hdr.said_none = 1; printf("nvn_vk_hdr: the driver offers no %s swapchain for this window: the picture goes out as SDR\n", mode == 2 ? "scRGB" : "HDR10"); fflush(stdout); }
        return 0;
    }
#ifdef _WIN32
    if (g_hdr_on < 0) {                            /* the first time: asked here, then once a second on a thread of its own */
        hdr_query();
        if (g_hdr_on < 0) InterlockedExchange(&g_hdr_on, 0);
        HANDLE th = CreateThread(NULL, 0, hdr_watch, NULL, 0, NULL);
        if (th) { SetThreadPriority(th, THREAD_PRIORITY_LOWEST); CloseHandle(th); }
    }
    return o->hdr == 2 || g_hdr_on == 1 ? mode : 0;
#else
    hdr_query();
    return o->hdr == 2 || g_hdr_on == 1 ? mode : 0;
#endif
}
/* swapchain_create (make = 1): says what the new swapchain is (its images' views are made by hdr_pass at their first use:
 * nvn_vk_init makes the first swapchain before vkd_init has these functions); swapchain_destroy and the shutdown (0, the
 * device idle): the views and the 8-bit picture go. */
static void hdr_views(int make) {
    for (int i = 0; i < 16; i++) {
        if (g_hdr.fbs[i]) { vkDestroyFramebuffer(V.device, g_hdr.fbs[i], NULL); g_hdr.fbs[i] = NULL; }
        if (V.views[i]) { vkDestroyImageView(V.device, V.views[i], NULL); V.views[i] = NULL; }
    }
    if (!make) {
        if (g_hdr.img) { vkDestroyImageView(V.device, g_hdr.view, NULL); vkDestroyImage(V.device, g_hdr.img, NULL); vmem_free(g_hdr.mem); g_hdr.img = NULL; g_hdr.view = NULL; }
        return;
    }
    if (V.hdr != g_hdr.mode_said) {
        if (V.hdr || g_hdr.mode_said > 0) printf("nvn_vk_hdr: the picture goes out as %s, %ux%u\n", V.hdr == 2 ? "scRGB (16-bit floating point, linear)" : V.hdr ? "HDR10 (10 bits, PQ, BT.2020)" : "SDR (8 bits, sRGB)",
                                                 V.extent.width, V.extent.height);
        g_hdr.mode_said = V.hdr; fflush(stdout);
    }
}
/* The 8-bit picture vk_present2 blits into in HDR: the format of the window texture's colour class (the SDR swapchain's),
 * read by the pass through a UNORM view (the stored values). Made at the first HDR frame (or SDR frame with the deband)
 * after a swapchain was made. */
static VkImage hdr_picture(VkFormat fmt) {
    if (g_hdr.img && (g_hdr.fmt != fmt || g_hdr.w != V.extent.width || g_hdr.h != V.extent.height)) {      /* not expected: those changes make the swapchain again */
        vkDeviceWaitIdle(V.device);
        vkDestroyImageView(V.device, g_hdr.view, NULL); vkDestroyImage(V.device, g_hdr.img, NULL); vmem_free(g_hdr.mem); g_hdr.img = NULL; g_hdr.view = NULL;
    }
    if (!g_hdr.img) {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        VkMemoryRequirements rq;
        ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt;
        ci.extent.width = V.extent.width; ci.extent.height = V.extent.height; ci.extent.depth = 1; ci.mipLevels = 1; ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;      /* SRC: the panel's opening reads it (pcm_gpu_draw) */
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VKC(vkCreateImage(V.device, &ci, NULL, &g_hdr.img));
        vkGetImageMemoryRequirements(V.device, g_hdr.img, &rq);
        g_hdr.mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        VKC(vkBindImageMemory(V.device, g_hdr.img, g_hdr.mem.mem, g_hdr.mem.off));
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = g_hdr.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt == VK_FORMAT_R16G16B16A16_UNORM ? fmt : fmt == VK_FORMAT_R8G8B8A8_UNORM || fmt == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;      /* (Android's RGBA: the deband in SDR writes it into an RGBA swapchain) */
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
        VKC(vkCreateImageView(V.device, &vi, NULL, &g_hdr.view));
        g_hdr.fmt = fmt; g_hdr.w = V.extent.width; g_hdr.h = V.extent.height;
    }
    return g_hdr.img;
}
static const char k_hdr_vs[] = "#version 460\nvoid main() { gl_Position = vec4(vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0, 0.0, 1.0); }\n";
static const char k_hdr_fs[] =
    "#version 460\n"
    "layout(set = 0, binding = 0) uniform sampler2D u_pic;\n"
    "layout(set = 0, binding = 1) uniform sampler2D u_tm;\n"      /* [witchtime] the tone map's target (hdr_tm_view); pc.tm 0: none */
    "layout(push_constant) uniform PC { float scale; int pq; int srgb; float top; vec4 rect; float deb_r; float deb_t; int sdr; uint frame; int tm; int dith; } pc;\n"
    "layout(location = 0) out vec4 o_col;\n"
    "uint pcg(uint v) { uint s = v * 747796405u + 2891336453u; uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u; return (w >> 22u) ^ w; }\n"
    /* [witchtime] the deband (deb_r 0: off): two rounds of 4 taps at a random angle and distance (up to deb_r, then 2 deb_r);
     * where every tap is within deb_t (deb_t / 2 in the second round) of the pixel, the pixel becomes their average. Edges
     * and texture differ by more and are kept (the second round only runs where the first smoothed); flat colours stay exact. */
    "bool deband(inout vec3 c, vec2 fc) {\n"
    "    vec2 isz = 1.0 / vec2(textureSize(u_pic, 0));\n"
    "    vec2 lo = pc.rect.z > 0.0 ? pc.rect.xy + 0.5 : vec2(0.5), hi = pc.rect.z > 0.0 ? pc.rect.xy + pc.rect.zw - 0.5 : vec2(textureSize(u_pic, 0)) - 0.5;\n"      /* taps stay inside the game's picture (not into the bars) */
    "    uint seed = pcg(uint(fc.x) + pcg(uint(fc.y)));\n"
    "    bool changed = false;\n"
    "    for (int i = 1; i <= 2; i++) {\n"
    "        seed = pcg(seed); float a = float(seed) * (6.283185307 / 4294967296.0);\n"
    "        seed = pcg(seed); float d = float(seed) * (1.0 / 4294967296.0) * pc.deb_r * float(i);\n"
    "        vec2 o = d * vec2(cos(a), sin(a));\n"
    "        vec3 t0 = textureLod(u_pic, clamp(fc + o, lo, hi) * isz, 0.0).rgb, t1 = textureLod(u_pic, clamp(fc - o, lo, hi) * isz, 0.0).rgb;\n"
    "        vec3 t2 = textureLod(u_pic, clamp(fc + vec2(-o.y, o.x), lo, hi) * isz, 0.0).rgb, t3 = textureLod(u_pic, clamp(fc + vec2(o.y, -o.x), lo, hi) * isz, 0.0).rgb;\n"
    "        vec3 m = max(max(abs(t0 - c), abs(t1 - c)), max(abs(t2 - c), abs(t3 - c)));\n"
    "        if (max(m.r, max(m.g, m.b)) >= pc.deb_t / float(i)) break;\n"      /* detail: the wider round would find more (and costs 4 taps) */
    "        c = (t0 + t1 + t2 + t3) * 0.25; changed = true;\n"
    "    }\n"
    "    return changed;\n"
    "}\n"
    "float dither_u(vec2 fc) { return float(pcg(pcg(uint(fc.x) + pcg(uint(fc.y) + pc.frame * 7919u)))) * (1.0 / 4294967296.0); }\n"
    "void main() {\n"
    "    vec3 c = texelFetch(u_pic, ivec2(gl_FragCoord.xy), 0).rgb;\n"
    "    vec2 rp = gl_FragCoord.xy - pc.rect.xy;\n"
    "    bool db = pc.deb_r > 0.0 && (pc.rect.z <= 0.0 || (rp == clamp(rp, vec2(0.0), pc.rect.zw))) && deband(c, gl_FragCoord.xy);\n"      /* the bars stay exact */
    "    if (pc.sdr != 0) {\n"                     /* SDR: the stored values; a debanded pixel dithered to 8 bits (its mean kept) */
    "        if (db || pc.dith != 0) c = floor(c * 255.0 + dither_u(gl_FragCoord.xy) * 0.998 + 0.001) * (1.0 / 255.0);\n"      /* (from Moon River #152: an exact k / 255 of a 16-bit picture stays k) */
    "        o_col = vec4(pc.sdr == 2 ? mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045))) : c, 1.0);\n"      /* 2: an sRGB view encodes it back */
    "        return;\n"
    "    }\n"
    "    vec2 uv = (gl_FragCoord.xy - pc.rect.xy) / max(pc.rect.zw, vec2(1.0));\n"
    "    if (pc.tm != 0 && pc.rect.z > 0.0 && uv == clamp(uv, 0.0, 1.0)) {\n"
    "        vec3 t = min(textureLod(u_tm, uv, 0.0).rgb, 64.0);\n"      /* (an infinity of the 11-bit format) */
    "        vec3 d = abs(c - min(t, 1.0));\n"                         /* the picture against the scene the tone map drew */
    "        c += max(t - 1.0, 0.0) * (1.0 - smoothstep(0.06, 0.25, max(d.r, max(d.g, d.b))));\n"
    "    }\n"
    "    vec3 l = pc.srgb != 0 ? mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045))) : pow(c, vec3(2.2));\n"
    "    l = min(l * pc.scale, vec3(pc.top));\n"   /* HDR10: nits / 10000; scRGB: nits / 80; top: the peak (what the HUD adds over a bright scene ends there) */
    "    if (pc.pq != 0) {\n"                      /* BT.709 -> BT.2020, then the PQ curve (SMPTE ST 2084) */
    "        l = mat3(0.6274040, 0.0690970, 0.0163916, 0.3292820, 0.9195400, 0.0880132, 0.0433136, 0.0113612, 0.8955950) * l;\n"
    "        vec3 p = pow(clamp(l, 0.0, 1.0), vec3(0.1593017578125));\n"
    "        l = pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), vec3(78.84375));\n"
    "        if (db || pc.dith != 0) l += (dither_u(gl_FragCoord.xy) - 0.5) * (1.0 / 1023.0);\n"      /* 10 bits */
    "    }\n"
    "    o_col = vec4(l, 1.0);\n"
    "}\n";
static VkPipeline hdr_pipeline(VkFormat cf) {
    if (g_hdr.pipe && g_hdr.pipe_fmt == cf) return g_hdr.pipe;
    if (!g_hdr.pl) {
        g_hdr.vs = module_from_glsl(0, k_hdr_vs, "HDR output, vertex stage", &g_spv_unused);
        g_hdr.fs = module_from_glsl(1, k_hdr_fs, "HDR output, fragment stage", &g_spv_unused);
        if (!g_hdr.vs || !g_hdr.fs) return NULL;
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;      /* (the picture is fetched by texel; the tone map's target is of another size) */
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VKC(vkCreateSampler(V.device, &si, NULL, &g_hdr.smp));
        VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 2; li.pBindings = b;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &g_hdr.dl));
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 56};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1; pli.pSetLayouts = &g_hdr.dl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &g_hdr.pl));
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16};
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 8; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
        VKC(vkCreateDescriptorPool(V.device, &dpi, NULL, &g_hdr.dp));
        VkDescriptorSetLayout dls[8];
        for (int i = 0; i < 8; i++) dls[i] = g_hdr.dl;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = g_hdr.dp; ai.descriptorSetCount = 8; ai.pSetLayouts = dls;
        VKC(vkAllocateDescriptorSets(V.device, &ai, g_hdr.set));
    }
    if (g_hdr.pipe) { vkDestroyPipeline(V.device, g_hdr.pipe, NULL); g_hdr.pipe = NULL; }      /* another swapchain format: the device was idle (swapchain_destroy) */
    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = g_hdr.vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = g_hdr.fs; st[1].pName = "main";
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
    memset(&ba, 0, sizeof ba); ba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1; cb.pAttachments = &ba;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2; ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ren = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ren.colorAttachmentCount = 1; ren.pColorAttachmentFormats = &cf;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    if (D.use_rp) { RpKey rk; memset(&rk, 0, sizeof rk); rk.ncolor = 1; rk.cfmt[0] = (int32_t)cf; rk.samples = 1; rk.load_dont_care = 1; gi.renderPass = rp_get(&rk); }
    else gi.pNext = &ren;
    gi.stageCount = 2; gi.pStages = st; gi.pVertexInputState = &vin; gi.pInputAssemblyState = &ia; gi.pViewportState = &vps;
    gi.pRasterizationState = &rs; gi.pMultisampleState = &ms; gi.pColorBlendState = &cb; gi.pDynamicState = &ds; gi.layout = g_hdr.pl;
    VkResult r = vkCreateGraphicsPipelines(V.device, NULL, 1, &gi, NULL, &g_hdr.pipe);
    if (r != VK_SUCCESS) { printf("nvn_vk_hdr: THE DRIVER REFUSED the HDR pass's pipeline (%s): %s\n", vk_result_name(r), V.hdr ? "the picture goes out as SDR" : "the deband is off for this run"); fflush(stdout); g_hdr.pipe = NULL; return NULL; }
    g_hdr.pipe_fmt = cf;
    return g_hdr.pipe;
}
/* [witchtime] The tone map's target of the frame being presented as a sampled image; NULL: none (no tone map draw in this
 * frame, the game's picture is not in the window, or the target cannot hold more than white). No pass is open. */
static VkImageView hdr_tm_view(void) {
    Tex *t = g_hdr_tm;
    VTex *vt = t && !t->dead ? t->vk : NULL;
    EView e;
    if (!g_hdr_var || !vt || g_hdr_tm_frame != g_hdr.frame || g_hdr.rect[2] <= 0 || vt->samples != 1 || (vt->fmt != VK_FORMAT_B10G11R11_UFLOAT_PACK32 && vt->fmt != VK_FORMAT_R16G16B16A16_SFLOAT)) return NULL;
    eview_of(t, vt, NULL, &e); e.lvl0 = 0; e.nlvl = 1; e.dsmode = 0; e.swz[0] = 2; e.swz[1] = 3; e.swz[2] = 4; e.swz[3] = 5;
    vt_layout(vt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return vt_view(vt, &e, DIM_2D, 0);
}
/* TEST ONLY: WT_HDR_SHOT=<frame>[,<frame>]: the swapchain image of that presented frame (or two: with WT_DEBAND=alt, an A/B), as the HDR pass wrote it, into
 * <WT_SHOT_DIR>/hdr_<frame>_<w>x<h>_<VkFormat>.raw (rows top first). Needs a swapchain that can be read (g_sc_src). */
static struct { VkBuffer buf; VMem mem; uint64_t size; char path[300]; } g_hdr_shot;
static void hdr_shot_copy(uint32_t index) {        /* the swapchain image is in COLOR_ATTACHMENT_OPTIMAL, and is again after */
    static LONG64 want = -2, want2 = -1;
    if (want == -2) { const char *e = getenv("WT_HDR_SHOT"); want = e ? atoll(e) : -1; if (e && strchr(e, ',')) want2 = atoll(strchr(e, ',') + 1); }
    if ((g_hdr.frame != want && g_hdr.frame != want2) || !g_sc_src || g_hdr_shot.buf) return;
    VkBufferImageCopy c;
    const char *dir = getenv("WT_SHOT_DIR");
    int bpp = V.hdr == 2 ? 8 : 4;      /* (also SDR with the deband: 8-bit) */
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = V.extent.width; c.imageExtent.height = V.extent.height; c.imageExtent.depth = 1;
    g_hdr_shot.size = (uint64_t)V.extent.width * V.extent.height * (uint64_t)bpp;
    g_hdr_shot.buf = vbuf_new(g_hdr_shot.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_hdr_shot.mem);
    snprintf(g_hdr_shot.path, sizeof g_hdr_shot.path, "%s%shdr_%lld_%ux%u_%d.raw", dir ? dir : "", dir ? "/" : "", (long long)g_hdr.frame, V.extent.width, V.extent.height, (int)(V.hdr == 2 ? V.scrgb.format : V.hdr ? V.hdr10.format : V.format.format));
    image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(R.cmd, V.images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_hdr_shot.buf, 1, &c);
    image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}
static void hdr_shot_write(void) {                 /* at the next present */
    if (!g_hdr_shot.buf) return;
    cmd_wait_all();
    FILE *f = fopen(g_hdr_shot.path, "wb");
    if (f) { fwrite(g_hdr_shot.mem.map, 1, (size_t)g_hdr_shot.size, f); fclose(f); printf("nvn_vk_hdr: TEST: %s written\n", g_hdr_shot.path); }
    vkDestroyBuffer(V.device, g_hdr_shot.buf, NULL); vmem_free(g_hdr_shot.mem); g_hdr_shot.buf = NULL; g_hdr_shot.size = 0;
}
/* vk_present2 in HDR or with the deband: the 8-bit picture (TRANSFER_DST, written this frame) into the swapchain image, left in PRESENT_SRC. */
static void hdr_pass(uint32_t index, VkImage pic) {
    const GfxOptions *o = gfx_options();
    VkImageView tm = hdr_tm_view();
    image_barrier(pic, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkFormat sf = V.hdr == 2 ? V.scrgb.format : V.hdr ? V.hdr10.format : V.format.format;      /* (SDR with the deband) */
    VkPipeline p = hdr_pipeline(sf);
    if (p && index < 16 && !V.views[index]) {      /* this swapchain image's view, at its first use */
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = V.images[index]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = sf;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
        VKC(vkCreateImageView(V.device, &vi, NULL, &V.views[index]));
    }
    if (p && index < 16 && V.views[index]) {
        VkDescriptorSet set = g_hdr.set[g_hdr.iset++ & 7];
        {   VkDescriptorImageInfo ii[2] = {{g_hdr.smp, g_hdr.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {g_hdr.smp, tm ? tm : g_hdr.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
            VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            for (int i = 0; i < 2; i++) { w[i].dstSet = set; w[i].dstBinding = (uint32_t)i; w[i].descriptorCount = 1; w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[i].pImageInfo = &ii[i]; }
            vkUpdateDescriptorSets(V.device, 2, w, 0, NULL);
        }
        float white = hdr_white(), peak = hdr_peak();
        if (V.hdr && (white != g_hdr.white_said || peak != g_hdr.peak_said)) {
            g_hdr.white_said = white; g_hdr.peak_said = peak;
            printf("nvn_vk_hdr: the game's white is %.0f nits (%s), its values read with %s; the scene's bright parts go up to %.0f nits (%s)\n", (double)white,
                   o->hdr_paper_white > 0 ? "hdr_paper_white" : "auto: the desktop's brightness of SDR programs", o->hdr_srgb ? "the sRGB curve" : "gamma 2.2",
                   (double)peak, o->hdr_peak > 0 ? "hdr_peak" : g_hdr_peak_mn > 0 ? "auto: the monitor's peak" : "auto: 1000");
            fflush(stdout);
        }
        struct { float scale; int32_t pq, srgb; float top, rect[4]; float deb_r, deb_t; int32_t sdr; uint32_t frame; int32_t tm, dith; } pc = {V.hdr == 2 ? white / 80.0f : white / 10000.0f, V.hdr != 2, o->hdr_srgb, V.hdr == 2 ? peak / 80.0f : peak / 10000.0f,
                                                                           {g_hdr.rect[0], g_hdr.rect[1], g_hdr.rect[2], g_hdr.rect[3]},
                                                                           0.0f, DEBAND_THRESHOLD, V.hdr ? 0 : sf == VK_FORMAT_B8G8R8A8_SRGB || sf == VK_FORMAT_R8G8B8A8_SRGB ? 2 : 1, (uint32_t)g_hdr.frame, tm != NULL, g_hdr.fmt == VK_FORMAT_R16G16B16A16_UNORM};
        if (g_hdr.deband) {      /* the radius follows the game's picture on the screen (its height, else the window's) */
            float h = g_hdr.rect[3] > 0.0f ? g_hdr.rect[3] : (float)V.extent.height;
            pc.deb_r = DEBAND_RADIUS_2160 * h / 2160.0f; if (pc.deb_r < 2.0f) pc.deb_r = 2.0f;
        }
        VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = V.views[index]; ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ca.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea.extent = V.extent; ri.layerCount = 1; ri.colorAttachmentCount = 1; ri.pColorAttachments = &ca;
        VkViewport vp = {0, 0, (float)V.extent.width, (float)V.extent.height, 0, 1};
        VkRect2D sc = {{0, 0}, V.extent};
        if (D.use_rp) {
            RpKey rk; memset(&rk, 0, sizeof rk); rk.ncolor = 1; rk.cfmt[0] = (int32_t)sf; rk.samples = 1; rk.load_dont_care = 1;
            VkRenderPass rp = rp_get(&rk);
            if (!g_hdr.fbs[index]) {
                VkFramebufferCreateInfo fbi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                fbi.renderPass = rp; fbi.attachmentCount = 1; fbi.pAttachments = &V.views[index];
                fbi.width = V.extent.width; fbi.height = V.extent.height; fbi.layers = 1;
                VKC(vkCreateFramebuffer(V.device, &fbi, NULL, &g_hdr.fbs[index]));
            }
            VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            rbi.renderPass = rp; rbi.framebuffer = g_hdr.fbs[index]; rbi.renderArea.extent = V.extent;
            vkCmdBeginRenderPass(R.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        } else vkCmdBeginRendering(R.cmd, &ri);
        vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdSetViewport(R.cmd, 0, 1, &vp); vkCmdSetScissor(R.cmd, 0, 1, &sc);
        vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_hdr.pl, 0, 1, &set, 0, NULL);
        vkCmdPushConstants(R.cmd, g_hdr.pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        vkCmdDraw(R.cmd, 3, 1, 0, 0);
        if (D.use_rp) vkCmdEndRenderPass(R.cmd); else vkCmdEndRendering(R.cmd);
        R.pipe_bound = NULL; R.dyn_dirty = 1; R.dyn3_dirty = 1;
        dsh_forget();
        hdr_shot_copy(index);
    } else {                                       /* no pipeline: this frame black, the next swapchain SDR (hdr_mode_want); in SDR the deband off */
        VkClearColorValue z;
        VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        memset(&z, 0, sizeof z); z.float32[3] = 1.0f;
        if (V.hdr) g_hdr.broken = 1; else g_hdr.deb_broken = 1;
        image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdClearColorImage(R.cmd, V.images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr);
        image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
    image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}
static void vk_present2(void *arg, int progress);
static PresentJob g_pcm_last; static void pcm_vk_draw(VkImage tgt); static void pcm_vk_free(void); static void pcm_upload(int wait); int pcmenu_kind(void);      /* [witchtime] the PC menu (nvn_vk_pcmenu.c) */
void pcmenu_prep_show(int pct, long long done, long long total, int eta, int reading, const char *info);      /* pcmenu.c: the first-start screen */
void pcmenu_prep_hide(void);
/* Session 14: THE KEPT PRESENT. vk_present2 has blitted and submitted the frame; when display.c says the frame is to be shown
 * at the next tick, vkQueuePresentKHR is not called there: what it needs is kept here and the vsync thread posts
 * nvn_vk_present_flush_job at the tick (render thread, between two other jobs). An out-of-date swapchain found here is
 * made again at the next present (not in the middle of a frame's commands). */
int display_present_defer(void); int display_present_due(void); void display_present_flushed(void); void display_present_done(int fight); void display_present_time_ms(double ms);      /* display.c */
/* [witchtime] issue 119, frame generation (nvn_vk_fg.c): two kept presents. [0] is the one kept for the tick (with frame
 * generation: the generated picture, gen = 1); [1] is the real frame of that game frame, which goes to the window half a
 * frame after [0] did (fg_arm starts the timer; its thread posts nvn_vk_fg_flush_job). Always [0] before [1]. */
static struct { int on, suboptimal, fight, gen; VkSwapchainKHR sc; uint32_t index; VkSemaphore rend; } g_pend[2];
static int g_pend_recreate;
static volatile LONG64 g_gap_prev, g_gap_max, g_wd_beat;
static void fg_arm(void); static VTex *fg_make(Tex *t, VTex *vt, LONG64 now); static int fg_extrapolate(void);      /* nvn_vk_fg.c */
static void present_flush_one(int k) {
    if (!g_pend[k].on) return;
    g_pend[k].on = 0;
    if (!k) display_present_flushed();
    if (g_pend[k].sc != V.swapchain || !V.swapchain) return;      /* the swapchain was made again meanwhile: the image went with it */
    VkPresentInfoKHR pr = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pr.waitSemaphoreCount = 1; pr.pWaitSemaphores = &g_pend[k].rend; pr.swapchainCount = 1; pr.pSwapchains = &g_pend[k].sc; pr.pImageIndices = &g_pend[k].index;
    LONG64 qp0 = tk();
    VkResult r = vkQueuePresentKHR(V.queue, &pr);
    if (!k) {
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        display_present_time_ms((double)(tk() - qp0) * 1000.0 / (double)fq.QuadPart);
        display_present_done(g_pend[k].fight);
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR || swap_suboptimal(r) || g_pend[k].suboptimal) g_pend_recreate = 1;
    else vk_ok("vkQueuePresentKHR", r);
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) { LONG64 nowt = tk(); if (g_gap_prev && nowt - g_gap_prev > g_gap_max) g_gap_max = nowt - g_gap_prev; g_gap_prev = nowt; g_wd_beat = nowt; }
    if (g_pend[k].gen) fg_arm();
}
static void present_flush(void) { present_flush_one(0); present_flush_one(1); }      /* everything kept, in order */
#ifdef __ANDROID__
/* [witchtime] Android gives the app a new window when it comes back from the background (Home and back, a fold that turned the
 * screen off), and the surface made from the old one is lost for good: every present failed from then on, a black screen with
 * the game running behind it (AYN Thor, Home and back in Shibuya). No window now: the frame is not presented; another window:
 * the swapchain and the surface are made again from it. A surface lost under the same window is made again too. */
static int surface_current(void) {
    void *w = vk_window_now();
    if (!w) return 0;
    if (w == V.anw && V.surface && !V.surface_lost) return 1;
    V.surface_lost = 0;
    cmd_wait_all(); swapchain_destroy();
    if (V.surface) vkDestroySurfaceKHR(V.instance, V.surface, NULL);
    V.surface = VK_NULL_HANDLE; V.anw = NULL;
    VkResult r = V.loader ? vk_android_surface(w) : SDL_Vulkan_CreateSurface((SDL_Window *)V.hwnd, V.instance, NULL, &V.surface) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
    VkBool32 can = VK_FALSE;
    if (r == VK_SUCCESS) { V.anw = w; vkGetPhysicalDeviceSurfaceSupportKHR(V.gpu, V.family, V.surface, &can); }
    printf("nvn_vk: Android gave the app another window: %s\n", r != VK_SUCCESS ? vk_result_name(r) : can ? "its surface is made" : "the queue cannot present to its surface"); fflush(stdout);
    return r == VK_SUCCESS && can;
}
#endif
void nvn_vk_present_flush_job(void *arg) { (void)arg; if (V.alive) present_flush_one(0); }      /* the tick */
void nvn_vk_fg_flush_job(void *arg) { (void)arg; if (V.alive && !g_pend[0].on) present_flush_one(1); }      /* half a frame after the generated picture (one still kept for its tick: the frame waits for it, the tick starts the timer again) */
#include "nvn_vk_flash.c"                         /* session 13: the white-flash detector (fl_pass, fl_capture, fl_shutdown) */
/* nvn_vk_m4.c m4_barrier, render thread, g_sh_lock NOT held: the held loading screen once more, with the bar at `frac` */
static void present_progress(float frac) { if (!g_ovl.bar_arg) return; g_ovl.frac = frac; g_ovl.thick = 8; vk_present2(g_ovl.bar_arg, 1); g_ovl.thick = 0; }
/* Session 14, THE FIRST-RUN PREPARATION (the owner's order: "all at the first launch, then never again, with a percentage").
 * graphics.ini shader_prepare = first_run (default) | background | off; WT_VK_PREPARE=<the same words> wins.
 * At the game's FIRST present of a start without the preparation's marker (first start on this GPU + driver + version of
 * ours, or new game data: prep_main removed the marker), the render thread keeps that present and shows a screen of its
 * own ten times a second (dark picture, "PREPARING SHADERS NN %", stages done / known so far, time left, the bar) while
 * the preparation runs with EVERY worker at normal priority (g_prep_urgent): the container store, every stage of every
 * container, every stage library into the driver's pipeline cache. The game's main thread stands in its present. At the
 * end the pipeline cache and the marker are written here (a thread of its own writes the file), then the game goes on.
 * The window closed meanwhile: the hold ends at once, the exit path saves the pipeline cache (what was added), no marker:
 * the next start shows the screen again and finds the stage records and the cache of the part already done.
 * NOT covered (said in the log line at the end): pipelines of pairs never drawn on this PC are still linked at their first
 * loading screen or draw (a link is 0.011 ms on NVIDIA, up to 3.9 ms on Intel). */
extern volatile LONG g_display_close;              /* display.c */
static int prep_prepare_mode(void) {
    const char *e = getenv("WT_VK_PREPARE");
    return e ? (!_stricmp(e, "background") ? 1 : !_stricmp(e, "off") ? 2 : 0) : gfx_options()->shader_prepare;
}
static void prep_hold_loop(LONG64 frame, const char *label) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk(), tlog = t0;
    int stopped = 0;
    printf("nvn_vk_prep: %s: no marker %s for this GPU, driver and version (first start here, a new driver, resolution scale mode, or new game data): the game is held at frame %lld until shaders are prepared; %d workers at normal priority\n", label, g_prep_marker, (long long)frame, g_pw_nthread);
    fflush(stdout);
    g_ovl.screen = 1;
    char info[96];
    snprintf(info, sizeof info, "Vulkan  \xC2\xB7  %s  \xC2\xB7  %s", V.props.deviceName, D.drv.driverName);
    for (;;) {
        int st = g_prep_state;
        if (st == 2 || st == 3) break;
        if (g_display_close || g_m4_quit) { stopped = 1; break; }
        g_prep_urgent = 1;
        WakeAllConditionVariable(&g_jq_cv);
        LONG64 dn = g_pq_done, qd = g_pq_queued, left_files = g_prep_nfiles - g_prep_read;
        double el = (double)(tk() - t0) / (double)fq.QuadPart, f;
        /* the store (reading data.arc) is the first tenth; then jobs done of jobs known + about 90 a file not read yet */
        if (st == 5 || !g_prep_nfiles) f = 0.10 * (double)g_store_pct / 100.0;
        else f = 0.10 + 0.90 * (qd > 0 ? (double)dn / (double)(qd + left_files * 90) : 0.0);
        if (f > 0.999) f = 0.999;
        int pct = (int)(f * 100.0), eta = f > 0.03 && el > 3 ? (int)(el * (1.0 - f) / f) : -1;
        pcmenu_prep_show(pct, (long long)dn, (long long)(qd + left_files * 90), eta, st == 5 || !g_prep_nfiles, info);
        pcm_upload(1);                                 /* its pixels into the staging buffer (render thread, as here) */
        present_progress((float)f);
        if (tk() - tlog > 10 * fq.QuadPart) { tlog = tk(); printf("nvn_vk_prep: first-run screen: %d %%, %lld of about %lld stages, %.0f s so far, about %d s left\n", pct, (long long)dn, (long long)(qd + left_files * 90), el, eta); fflush(stdout); }
        Sleep(100);
    }
    g_prep_urgent = 0;
    g_ovl.screen = 0;
    pcmenu_prep_hide();
    double el = (double)(tk() - t0) / (double)fq.QuadPart;
    if (stopped) printf("nvn_vk_prep: %s STOPPED after %.1f s (the window was closed): the pipeline cache is saved on the exit path, no marker: the next start goes on from the stage records and the cache\n", label, el);
    else {
        printf("nvn_vk_prep: %s FINISHED in %.1f s on %d workers (state %d): %lld stage jobs; the pipeline cache and the marker are written now; pipelines of pairs never drawn on this PC are NOT made here (linked at their first loading screen)\n", label, el, g_pw_nthread, g_prep_state, (long long)g_pq_done);
        if (g_pcw_thread) { WaitForSingleObject(g_pcw_thread, 60000); CloseHandle(g_pcw_thread); g_pcw_thread = NULL; }
        if (InterlockedExchange(&g_pcsave_want, 0)) pcache_save_at(1, 1);
    }
    fflush(stdout);
}
static void prep_first_hold(LONG64 frame) {
    static int done;
    if (done) return;
    int mode = prep_prepare_mode();
    if (mode || !g_prep_thread || g_prep_marked || g_prep_limited || !g_ovl.bar_arg) { done = 1; if (frame < 3) printf("nvn_vk_prep: first-run screen not shown: %s\n", mode == 1 ? "shader_prepare = background" : mode == 2 ? "shader_prepare = off" : !g_prep_thread ? "the preparation is off" : g_prep_marked ? "the marker of an earlier run is there: everything was prepared for this GPU, driver and version; straight to the game" : "test limit"); return; }
    if (g_prep_state == 2 || g_prep_state == 3) { done = 1; return; }
    done = 1;
    prep_hold_loop(frame, "FIRST-RUN PREPARATION");
}
static void prep_rs_flip(void) {
    int mode = prep_prepare_mode();
    if (mode == 2 || !g_pcm_last.win) return;      /* shader_prepare = off, or before the first present (prep_first_hold handles it) */
    if (!prep_rs_restart()) return;
    if (mode == 0) {
        void *prev = g_ovl.bar_arg;
        g_ovl.bar_arg = &g_pcm_last;
        prep_hold_loop(nvn_front_frame_next(), "RESOLUTION-SCALE PREPARATION");
        g_ovl.bar_arg = prev;
    }
}
static void vk_present(void *arg) { vk_present2(arg, 0); }
#ifdef __ANDROID__
/* TEST ONLY (WT_VK_RTPROF=1): 6,000 samples of the render thread's pc on its CPU time (about 4 ms apart: the kernel's tick),
 * from frame 1800. Then, in the log: `rtprof: lib` per library, `sym` per exported name, `own` per 16-byte place of this
 * library, `via` for a sample in another library: the innermost return address inside this one. Resolve the offsets with
 * llvm-symbolizer against the unstripped libwitchtime.so. (simpleperf hung an AYN Thor's compositor: this needs no tool.) */
#include <dlfcn.h>
#include <signal.h>
#include <time.h>
#include <ucontext.h>
#include <sys/syscall.h>
#define RTP_N 6000
static uint64_t g_rtp[RTP_N]; static volatile LONG g_rtp_n; static int g_rtp_state = -1; static timer_t g_rtp_timer;
static uint64_t g_rtp_ra[RTP_N], g_rtp_lo, g_rtp_hi;      /* the innermost return address inside this library (lr, then the frame chain) */
static void rtp_sig(int sig, siginfo_t *si, void *uc_) { (void)sig; (void)si; LONG i = InterlockedIncrement(&g_rtp_n) - 1; if (i >= RTP_N) return;
    ucontext_t *uc = uc_; uint64_t pc = uc->uc_mcontext.pc, lr = uc->uc_mcontext.regs[30], fp = uc->uc_mcontext.regs[29], sp = uc->uc_mcontext.sp, ra = 0;
    g_rtp[i] = pc;
    if (pc >= g_rtp_lo && pc < g_rtp_hi) ra = pc; else if (lr >= g_rtp_lo && lr < g_rtp_hi) ra = lr;
    for (int k = 0; !ra && k < 12 && fp >= sp && fp - sp < (1u << 20) && !(fp & 7); k++) { const uint64_t *f = (const uint64_t *)(uintptr_t)fp; if (f[1] >= g_rtp_lo && f[1] < g_rtp_hi) ra = f[1]; if (f[0] <= fp) break; fp = f[0]; }
    g_rtp_ra[i] = ra; }
static int rtp_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static void rtp_tick(void) {
    if (g_rtp_state < 0) g_rtp_state = getenv("WT_VK_RTPROF") != NULL ? 0 : 3;
    if (g_rtp_state == 0 && nvn_front_frame_next() > 1800) {
        { Dl_info me0; dladdr((void *)rtp_tick, &me0); g_rtp_lo = (uint64_t)(uintptr_t)me0.dli_fbase; g_rtp_hi = g_rtp_lo + (12u << 20); }
        struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = rtp_sig; sa.sa_flags = SA_SIGINFO | SA_RESTART; sigaction(SIGPROF, &sa, NULL);
        struct sigevent sev; memset(&sev, 0, sizeof sev); sev.sigev_notify = SIGEV_THREAD_ID; sev.sigev_signo = SIGPROF; sev.sigev_notify_thread_id = (int)syscall(SYS_gettid);
        struct itimerspec its = {{0, 250000}, {0, 250000}};
        { sigset_t ss; sigemptyset(&ss); sigaddset(&ss, SIGPROF); pthread_sigmask(SIG_UNBLOCK, &ss, NULL); }
        if (!timer_create(CLOCK_THREAD_CPUTIME_ID, &sev, &g_rtp_timer) && !timer_settime(g_rtp_timer, 0, &its, NULL)) { g_rtp_state = 1; printf("rtprof: started at frame %lld\n", nvn_front_frame_next()); } else { g_rtp_state = 3; printf("rtprof: no timer\n"); }
    }
    if (g_rtp_state == 1 && g_rtp_n >= RTP_N) {
        struct itimerspec off; memset(&off, 0, sizeof off); timer_settime(g_rtp_timer, 0, &off, NULL); g_rtp_state = 2;
        Dl_info me; dladdr((void *)rtp_tick, &me);
        struct { const void *base; char name[40]; long n; } lib[24]; int nl = 0; long self = 0;
        static uint64_t own[RTP_N]; int no = 0;
        for (int i = 0; i < RTP_N; i++) {
            Dl_info di; memset(&di, 0, sizeof di); dladdr((void *)(uintptr_t)g_rtp[i], &di);
            int k; for (k = 0; k < nl && lib[k].base != di.dli_fbase; k++) {}
            if (k == nl && nl < 24) { lib[nl].base = di.dli_fbase; const char *nm = di.dli_fname ? strrchr(di.dli_fname, '/') : NULL; snprintf(lib[nl].name, sizeof lib[nl].name, "%s", nm ? nm + 1 : di.dli_fname ? di.dli_fname : "?"); lib[nl].n = 0; nl++; }
            if (k < 24) lib[k].n++;
            if (di.dli_fbase != me.dli_fbase) { static struct { char nm[48]; long n; } sy[96]; static int ns; const char *q = di.dli_sname ? di.dli_sname : "(no name)"; char key[48]; snprintf(key, sizeof key, "%.12s:%.34s", k < 24 ? lib[k].name : "?", q);
                int z; for (z = 0; z < ns && strcmp(sy[z].nm, key); z++) {} if (z == ns && ns < 96) { snprintf(sy[ns].nm, sizeof sy[ns].nm, "%s", key); sy[ns].n = 0; ns++; } if (z < 96) sy[z].n++;
                if (i == RTP_N - 1) for (z = 0; z < ns; z++) if (sy[z].n >= 20) printf("rtprof: sym %s %ld\n", sy[z].nm, sy[z].n); }
            if (di.dli_fbase != me.dli_fbase && g_rtp_ra[i]) printf("rtprof: via %c %llx\n", k < 24 ? lib[k].name[3] : '?', (unsigned long long)(g_rtp_ra[i] - g_rtp_lo));
            if (di.dli_fbase == me.dli_fbase) { self++; own[no++] = (g_rtp[i] - (uint64_t)(uintptr_t)me.dli_fbase) & ~(uint64_t)15; }
        }
        for (int k = 0; k < nl; k++) printf("rtprof: lib %s %ld\n", lib[k].name, lib[k].n);
        qsort(own, (size_t)no, 8, rtp_cmp);
        for (int i = 0; i < no;) { int j = i; while (j < no && own[j] == own[i]) j++; if (j - i >= 4) printf("rtprof: own %llx %d\n", (unsigned long long)own[i], j - i); i = j; }
        printf("rtprof: done, %d samples of %ld in this library\n", RTP_N, self);
    }
}
#else
static void rtp_tick(void) {}
#endif
static void vk_present2(void *arg, int progress) {
    rtp_tick();
    PresentJob *j = arg;
    static int shot = -2, every, shot_from, shot_to;
    if (!V.alive) return;
    if (!progress) {      /* [witchtime] a new shape of the screen (rs_apply): between two frames, as the PC menu's scale change */
        if (g_rs_shape < 0.0f) g_rs_shape = rs_aspect();
        else if (rs_aspect() != g_rs_shape) { pass_end(); cmd_wait_all(); rs_apply(); }
    }
    LONG64 t_present = tk();
    LONG64 tp[8] = {0, 0, 0, 0, 0, 0, 0, 0};      /* round 17: the present job timed in parts ("nvn_vk_presentlong:"): after the barrier, before / after the kept present of the last frame, after the acquire, after the blit's submission, after the present call, after the front end's frame end */
    Tex *t = j->win && j->index >= 0 && j->index < j->win->count ? j->win->tex[j->index] : NULL;
    VTex *vt = t && !t->dead ? t->vk : NULL;
    LONG64 frame = nvn_front_frame_next();
    {   /* session 12, TEST ONLY: WT_VK_WD_TEST=<frame>[,<seconds>] holds the render thread at that frame (default 12 s), to see the watchdog's report */
        static int wt = -2, ws = 12;
        if (wt == -2) { const char *e = getenv("WT_VK_WD_TEST"); wt = e ? atoi(e) : -1; if (e && strchr(e, ',')) ws = atoi(strchr(e, ',') + 1); }
        if (wt > 0 && frame == wt && !progress) { printf("nvn_vk_watchdog: TEST: the render thread is held %d s at frame %lld (WT_VK_WD_TEST)\n", ws, (long long)frame); fflush(stdout); wt = -1; Sleep((DWORD)ws * 1000); }
    }
    if (progress) goto swap;
    fsr_present();                                 /* [witchtime] issue 118 */
    if (g_tl_t0 && g_tl_first) { LONG64 now = tk(); g_tl_sum[0] += g_tl_first - g_tl_t0; g_tl_sum[1] += g_tl_last - g_tl_t0; g_tl_sum[2] += now - g_tl_t0; g_tl_n++; g_tl_first = 0; }
    if (g_pt_on > 0 && g_in_fight) g_pt_frames++;
    if (j->win) for (int i = 0; i < j->win->count && i < 8; i++) wintex_note(j->win->tex[i]);
    g_pcm_last = *j;                               /* [witchtime] shown again under the PC menu while it holds the game */
    g_ovl.bar_arg = arg;
    g_wd_where = 1;
    m4_barrier(frame, R.frame_draws);
    prep_first_hold(frame);                        /* session 14: the first-run preparation screen (returns at once on every later present) */
    g_wd_where = 0;
    g_ovl.bar_arg = NULL;
    tp[0] = tk();
    /* the thin bar of a normal frame: the store being read, or the preparation running, and no fight near */
    g_ovl.thick = 0;
    if ((g_prep_state == 5 || g_prep_state == 1) && !fight_recent()) {
        g_ovl.thick = 4;
        g_ovl.frac = g_prep_state == 5 ? (float)g_store_pct / 100.0f : g_prep_nfiles ? (float)g_pq_done / (float)(g_pq_queued > 0 ? g_pq_queued + (LONG64)(g_prep_nfiles - g_prep_read) * 90 : 1) : 0;      /* about 90 variations a file */
    }
    g_render_tid = GetCurrentThreadId();
    if (g_skip_fr_n) { g_skip_frames++; printf("nvn_vk_skipf: frame %lld (%s): %lld draws left out (shader_wait = skip)\n", (long long)frame, g_in_fight ? "fight" : "no fight", (long long)g_skip_fr_n); g_skip_fr_n = 0; }
    if (shot == -2) { shot = getenv("WT_SHOT") ? atoi(getenv("WT_SHOT")) : -1; every = getenv("WT_SHOT_EVERY") ? atoi(getenv("WT_SHOT_EVERY")) : 0; shot_from = getenv("WT_SHOT_FROM") ? atoi(getenv("WT_SHOT_FROM")) : 0; shot_to = getenv("WT_SHOT_TO") ? atoi(getenv("WT_SHOT_TO")) : 0x7fffffff; }
    pass_end();
#ifdef __ANDROID__
    if (g_vk_probe[0] && frame >= 60) { unlink(g_vk_probe); g_vk_probe[0] = 0; }      /* [witchtime] the driver works: vk_own_loader */
#endif
    if (g_dump_on && frame == g_dump_frame) dump_flush();      /* [Recomps#1] TEST ONLY: WT_VK_DUMPTEX */
    { int step = nvn_front_take_step_shot(); if (step && vt) { char path[300]; const char *dir = getenv("WT_SHOT_DIR"); snprintf(path, sizeof path, "%s%sstep_%03d.bmp", dir ? dir : "", dir ? "/" : "", step - 1); save_bmp_vk(path, vt); } }
    nvn_front_draw_tag_clear();
    if (j->shot_fight && vt) { char path[300]; const char *dir = getenv("WT_SHOT_DIR"); snprintf(path, sizeof path, "%s%sfight_%05d.bmp", dir ? dir : "", dir ? "/" : "", j->shot_fight); save_bmp_vk(path, vt); printf("shot: fight frame %d saved at presented frame %lld (Vulkan)\n", j->shot_fight, (long long)frame); }      /* session 13, WT_SHOT_FIGHT */
    if (vt && (frame == shot || (every > 0 && frame >= shot_from && frame <= shot_to && frame % every == 0))) {
        char path[300];
        const char *dir = getenv("WT_SHOT_DIR");
        snprintf(path, sizeof path, "%s%sframe_%lld.bmp", dir ? dir : "", dir ? "/" : "", (long long)frame);
        save_bmp_vk(path, vt);
    }
    {   /* round 18, TEST: WT_SHOT_BURST=<period>,<length>[,<from>]: of the presented frames with a fight in them (counted
         * here), <length> consecutive ones every <period> are saved as burst_<fight present>_<presented frame>.bmp */
        static int bper = -2, blen, bfrom;
        static LONG64 ffn;
        if (bper == -2) { const char *e = getenv("WT_SHOT_BURST"); bper = -1; if (e) sscanf(e, "%d,%d,%d", &bper, &blen, &bfrom); }
        if (bper > 0 && g_in_fight) {
            ffn++;
            if (vt && ffn >= bfrom && ffn % bper < blen) { char path[300]; const char *dir = getenv("WT_SHOT_DIR"); snprintf(path, sizeof path, "%s%sburst_%06lld_%lld.bmp", dir ? dir : "", dir ? "/" : "", (long long)ffn, (long long)frame); save_bmp_vk(path, vt); }
        }
    }
    {   /* round 18: WT_VK_CAPKEY=1 (F9) or =<virtual key code>: when the key goes down the next 12 presented frames are
         * saved as cap_<press>_<presented frame>.bmp in WT_SHOT_DIR, and with WT_DRAWTAG=1 the draws of those frames are
         * printed (DT / DTV lines, tag = the presented frame modulo 100000 + 100000). For the player who SEES a picture fault
         * that scripted runs do not show: press while it is on screen. One GetAsyncKeyState per frame, only with the variable. */
        static int ck = -2, left, was_down;
        static LONG64 press;
        if (ck == -2) { const char *e = getenv("WT_VK_CAPKEY"); ck = e ? (atoi(e) > 1 ? atoi(e) : 0x78) : 0; if (ck) printf("nvn_vk_capture: key 0x%x saves 12 consecutive frames (WT_VK_CAPKEY)\n", ck); }
        if (ck) {
            int down = (GetAsyncKeyState(ck) & 0x8000) != 0;
            if (down && !was_down && !left) { left = 12; press++; printf("nvn_vk_capture: press %lld at presented frame %lld (%s): 12 frames follow\n", (long long)press, (long long)frame, g_in_fight ? "fight" : "no fight"); }
            was_down = down;
            if (left && vt) {
                char path[300]; const char *dir = getenv("WT_SHOT_DIR");
                snprintf(path, sizeof path, "%s%scap_%02lld_%lld.bmp", dir ? dir : "", dir ? "/" : "", (long long)press, (long long)frame);
                save_bmp_vk(path, vt);
                if (--left) { extern volatile LONG g_drawtag_next; InterlockedExchange(&g_drawtag_next, (LONG)((frame + 1) % 100000) + 100000); }
            }
        }
    }
    {   /* session 9, WT_SHOT_BATTLE=<n>: one picture at the n-th battle frame (dispatches and more than 120 draws), i.e. at the
         * same moment of the fight whatever the loading took: battle_<n>.bmp in WT_SHOT_DIR */
        static int bshot = -2;
        if (bshot == -2) bshot = getenv("WT_SHOT_BATTLE") ? atoi(getenv("WT_SHOT_BATTLE")) : -1;
        if (vt && bshot > 0 && g_battle_frames == bshot) {
            char path[300];
            const char *dir = getenv("WT_SHOT_DIR");
            snprintf(path, sizeof path, "%s%sbattle_%d.bmp", dir ? dir : "", dir ? "/" : "", bshot);
            save_bmp_vk(path, vt);
            printf("nvn_vk: picture of battle frame %d saved at frame %lld: %s\n", bshot, (long long)frame, path);
            bshot = -1;
        }
    }
swap: ;
    pass_end();
    tp[1] = tk();
    present_flush();
    tp[2] = tk();                               /* session 14: a present still kept for its tick goes out before the next one is made */
    if (g_pend_recreate) { g_pend_recreate = 0; cmd_wait_all(); swapchain_destroy(); InterlockedIncrement64(&g_vk_recreated); }
    /* an extra present of a held loading screen: everything submitted so far is waited for first, so that the semaphore pair
     * taken below has no pending operation (validation run s11v2: VUID-vkAcquireNextImageKHR-semaphore-01779, three times,
     * all at such presents: with one submission a present the pair came round before its command buffer had been waited for) */
    if (progress) cmd_wait_all();
    /* The swapchain has the window texture's colour class: a blit between them then keeps the stored values (the OpenGL
     * path blits with FRAMEBUFFER_SRGB off). */
    int srgb = vt && (vt->fmt == VK_FORMAT_R8G8B8A8_SRGB || vt->fmt == VK_FORMAT_B8G8R8A8_SRGB);
    int bgra = V.format.format == VK_FORMAT_B8G8R8A8_UNORM || V.format.format == VK_FORMAT_B8G8R8A8_SRGB;     /* [witchtime] the surface's order (nvn_vk.c): Android offers RGBA only */
    VkFormat want = bgra ? (srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM) : (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM);
    if (want != V.format.format) { cmd_wait_all(); swapchain_destroy(); V.format.format = want; printf("nvn_vk: swapchain format %d (the window texture's colour class)\n", (int)want); }
    hdr_shot_write();                              /* TEST ONLY: WT_HDR_SHOT */
    if (V.swapchain && (hdr_mode_want() != V.hdr || swapchain_resized())) { cmd_wait_all(); swapchain_destroy(); InterlockedIncrement64(&g_vk_recreated); }      /* [Recomps#1] finding 147: Windows' HDR switch changed for this monitor; [witchtime] or the Wayland window's size (nvn_vk.c swapchain_resized) */
    /* [witchtime] issue 119: with a generated picture (fg_make) the rest runs twice: interpolated modes (FSR/DLSS) show
     * the generated picture first and hold the real frame for half a frame later (g_pend[1]); Motion Warp extrapolates
     * N+0.5 so the real frame shows first (0 added latency) and the warped picture follows half a frame later. */
    VTex *vt_real = vt, *gen = !progress && vt && vt->samples == 1 ? fg_make(t, vt, t_present) : NULL;
    int fg_after = gen && fg_extrapolate();
    for (int fgp = gen ? 0 : 1; fgp < 2; fgp++) {
    int is_real = !gen || (fg_after ? fgp == 0 : fgp == 1);
    VTex *vt = is_real ? vt_real : gen;
    uint32_t index = 0;
    VkResult r = VK_SUCCESS;
    /* one pair of semaphores per present, NSLOT in turn: a semaphore handed to vkAcquireNextImageKHR must not still be waited
     * for by an earlier submission (validation layer: VUID-vkAcquireNextImageKHR-semaphore-01779) */
    g_isem = (g_isem + 1) % NSLOT;
    if (!g_sem[g_isem][0]) { VkSemaphoreCreateInfo smi = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VKC(vkCreateSemaphore(V.device, &smi, NULL, &g_sem[g_isem][0])); VKC(vkCreateSemaphore(V.device, &smi, NULL, &g_sem[g_isem][1])); }
    VkSemaphore acq = g_sem[g_isem][0], rend = g_sem[g_isem][1];
#ifdef __ANDROID__
    int ok = surface_current() && (V.swapchain || swapchain_create());
#else
    int ok = V.swapchain || swapchain_create();
#endif
    InterlockedIncrement64(&g_wd_try);
    if (ok) {
        g_wd_where = 2;
        r = vkAcquireNextImageKHR(V.device, V.swapchain, 1000000000ull, acq, NULL, &index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { cmd_wait_all(); swapchain_destroy(); InterlockedIncrement64(&g_vk_recreated); ok = swapchain_create(); if (ok) r = vkAcquireNextImageKHR(V.device, V.swapchain, 1000000000ull, acq, NULL, &index); }
        if (ok && r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
#ifdef __ANDROID__
            if (r == VK_ERROR_SURFACE_LOST_KHR) V.surface_lost = 1;      /* surface_current makes it again */
#endif
            vk_ok("vkAcquireNextImageKHR", r); ok = 0;
        }
    }
    tp[7] = tk();
    if (!ok) { InterlockedIncrement64(&g_vk_skipped); cmd_submit(NULL, NULL); }
    else {
        int suboptimal = swap_suboptimal(r);
        VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        {   /* session 11: the semaphore a present waits for is one PER SWAPCHAIN IMAGE (validation run s11v3, twice in 9,783
             * frames: VUID-vkQueueSubmit-pSignalSemaphores-00067, "may still be in use by the swapchain", when the driver
             * hands out the same image many times in a row and the ring of 8 comes round); the acquire semaphore stays in the ring */
            if (index < 16) {
                if (!g_sem_img[index]) { VkSemaphoreCreateInfo smi2 = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VKC(vkCreateSemaphore(V.device, &smi2, NULL, &g_sem_img[index])); }
                rend = g_sem_img[index];
            }
        }
        if (!progress && pcmenu_kind() == 2) pcm_upload(1);      /* [witchtime] issue #339: upload 1 Hz perf overlay / hint updates before recording the present */
        cmd_begin();
        int fl_layout = vt ? (int)vt->layout : -1, fl_s4[4] = {0, 0, vt ? vt->w : 0, vt ? vt->h : 0};
        if (vt) vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        cmd_begin();
        g_hdr.frame = frame; g_hdr.rect[2] = 0; g_hdr.rect[3] = 0;
        g_hdr.deband = deband_want(frame);
        g_present_pic = V.hdr || ((g_hdr.deband || g_hdr.deband_alt || rt16_on()) && !g_hdr.broken && !g_hdr.deb_broken);      /* [witchtime] SDR with the deband too; alt's off half as well (deb_r 0), so WT_HDR_SHOT=a,b gets both; from Moon River #152: or with 16-bit targets (dithered once there) */
        VkImage tgt = g_present_pic ? hdr_picture(rt16_on() && (want == VK_FORMAT_B8G8R8A8_UNORM || want == VK_FORMAT_R8G8B8A8_UNORM) ? VK_FORMAT_R16G16B16A16_UNORM : want) : V.images[index];      /* [Recomps#1] finding 147: in HDR the 8-bit picture, which hdr_pass writes into the swapchain image */
        image_barrier(tgt, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (vt && vt->samples == 1 && !(progress && g_ovl.screen)) {      /* the first-run screen is ours: a dark picture, not the game's frame */
            VkImageBlit b;
            int s4[4] = {0, 0, vt->w, vt->h};
            if (j->win->crop[2] > 0 && j->win->crop[3] > 0) memcpy(s4, j->win->crop, sizeof s4);
            if (vt->rs && j->win->crop[2] > 0 && j->win->crop[3] > 0) {      /* track O: the crop is in the game's pixels */
                int x1 = rs_edge(s4[0] + s4[2], vt->sx, vt->w), y1 = rs_edge(s4[1] + s4[3], vt->sy, vt->h);
                s4[0] = rs_edge(s4[0], vt->sx, vt->w); s4[1] = rs_edge(s4[1], vt->sy, vt->h); s4[2] = x1 - s4[0]; s4[3] = y1 - s4[1];
            }
            memcpy(fl_s4, s4, sizeof fl_s4);           /* PR #8: taken BEFORE rs_reduce: fl_capture reads this rectangle of vt itself, not of a reduction step */
            VTex *src = vt;
            if (vt->rs && vt->sx > 1.0f) rs_reduce(is_real ? g_rs_chain : g_rs_chain_fg, &src, s4, (int)V.extent.width, (int)V.extent.height);      /* PR #8 (stephenjayakar): track O, supersampling: halved in 2:1 steps to at most twice the window */
            memset(&b, 0, sizeof b);
            b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = 1; b.dstSubresource = b.srcSubresource;
            b.srcOffsets[0].x = s4[0]; b.srcOffsets[0].y = s4[1]; b.srcOffsets[1].x = s4[0] + s4[2]; b.srcOffsets[1].y = s4[1] + s4[3]; b.srcOffsets[1].z = 1;
            b.dstOffsets[1].x = (int32_t)V.extent.width; b.dstOffsets[1].y = (int32_t)V.extent.height; b.dstOffsets[1].z = 1;
            {   /* [Recomps#1] aspect = keep (graphics.ini, the default): in a window of another shape (an ultrawide monitor in
                 * borderless or fullscreen mode) the picture keeps its shape, centred, with black bars at the sides or at the
                 * top and bottom; stretch = it fills the window, as before. The shape is the game's crop (fl_s4, before rs_reduce). */
                int W = (int)V.extent.width, H = (int)V.extent.height, pw = fl_s4[2], ph = fl_s4[3];
                if (!gfx_options()->aspect_stretch && pw > 0 && ph > 0 && W > 0 && H > 0) {
                    long long ww = (long long)W * ph, hh = (long long)H * pw;      /* W/H against pw/ph, in integers */
                    int x0 = 0, y0 = 0, w = W, h = H;
                    if (ww > hh + ph) { w = (int)((long long)H * pw / ph); x0 = (W - w) / 2; }          /* wider: bars left and right */
                    else if (hh > ww + pw) { h = (int)((long long)W * ph / pw); y0 = (H - h) / 2; }     /* taller: bars top and bottom */
                    if (x0 > 0 || y0 > 0) {
                        VkClearColorValue z; memset(&z, 0, sizeof z); z.float32[3] = 1.0f;
                        vkCmdClearColorImage(R.cmd, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr);
                        xfer_wait();      /* the clear before the blit into the same image */
                        b.dstOffsets[0].x = x0; b.dstOffsets[0].y = y0; b.dstOffsets[1].x = x0 + w; b.dstOffsets[1].y = y0 + h;
                    }
                }
            }
            g_hdr.rect[0] = (float)b.dstOffsets[0].x; g_hdr.rect[1] = (float)b.dstOffsets[0].y; g_hdr.rect[2] = (float)(b.dstOffsets[1].x - b.dstOffsets[0].x); g_hdr.rect[3] = (float)(b.dstOffsets[1].y - b.dstOffsets[0].y);
            if (g_pt_on > 0) pt_mark((int)V.extent.width, (int)V.extent.height, 0, 0, 0, 1, 2);
            if (!fsr1_present(src, s4, tgt, &b, src == vt))
                vkCmdBlitImage(R.cmd, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);      /* PR #8: src = vt, or the last reduction step */
        } else { VkClearColorValue z; memset(&z, 0, sizeof z); z.float32[3] = 1.0f; vkCmdClearColorImage(R.cmd, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr); }
        if (is_real) fl_capture(vt, fl_s4, frame, fl_layout);      /* session 13: 16x9 copy of what is presented, for the flash detector */
        overlay_draw(tgt);
        pcm_vk_draw(tgt);                             /* [witchtime] the PC menu's panel (nvn_vk_pcmenu.c); nothing while it is closed */
        if (g_present_pic) hdr_pass(index, tgt);      /* [Recomps#1] finding 147: leaves the swapchain image in PRESENT_SRC */
        else image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        InterlockedExchange(&g_hdr_var, hdr_var());   /* [witchtime] the tone map stages of the next frame */
        tp[3] = tk();
        cmd_submit(acq, rend);
        tp[4] = tk();
        VkPresentInfoKHR pr = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pr.waitSemaphoreCount = 1; pr.pWaitSemaphores = &rend; pr.swapchainCount = 1; pr.pSwapchains = &V.swapchain; pr.pImageIndices = &index;
        g_wd_where = 4;
        if (gen && fgp) {                             /* [witchtime] issue 119: the real frame, after its generated picture */
            g_pend[1].sc = V.swapchain; g_pend[1].index = index; g_pend[1].rend = rend; g_pend[1].suboptimal = suboptimal; g_pend[1].fight = g_in_fight; g_pend[1].gen = 0; g_pend[1].on = 1;
            r = VK_SUCCESS;
        } else if (!progress && display_present_defer()) {      /* session 14: the finished frame goes to the window AT THE TICK (display.c): kept here, presented by present_flush */
            g_pend[0].sc = V.swapchain; g_pend[0].index = index; g_pend[0].rend = rend; g_pend[0].suboptimal = suboptimal; g_pend[0].fight = g_in_fight; g_pend[0].gen = gen != NULL; g_pend[0].on = 1;
            if (display_present_due()) present_flush_one(0);
            r = VK_SUCCESS;
        } else {
        LONG64 qp0 = tk();
        r = vkQueuePresentKHR(V.queue, &pr);
        if (!progress) {
            LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
            display_present_time_ms((double)(tk() - qp0) * 1000.0 / (double)fq.QuadPart);
            display_present_done(g_in_fight);
        }
        if (r == VK_ERROR_OUT_OF_DATE_KHR || swap_suboptimal(r) || suboptimal) { cmd_wait_all(); swapchain_destroy(); InterlockedIncrement64(&g_vk_recreated); }
        else vk_ok("vkQueuePresentKHR", r);
        if (gen) fg_arm();
        }
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) { LONG64 nowt = tk(); if (g_gap_prev && nowt - g_gap_prev > g_gap_max) g_gap_max = nowt - g_gap_prev; g_gap_prev = nowt; g_wd_beat = nowt; }      /* session 12: the watchdog's heartbeat = a frame reached the window */
        if (!progress && fgp) InterlockedIncrement64(&g_vk_frames);
    }
    }      /* (the generated picture, then the frame) */
    g_wd_where = 0;
    if (progress) { g_ovl_presents++; return; }
    tp[5] = tk();
    g_tm[4] += tp[5] - t_present;
    nvn_front_frame_end(R.frame_draws, R.frame_skipped, R.frame_clears);
    tp[6] = tk();
    { static LONG64 disp_prev; g_in_fight = R.dispatches != disp_prev; disp_prev = R.dispatches; if (g_in_fight) { g_fight_last = frame; if (g_prep_state == 1) g_prep_fight_frames++; } }      /* a frame with compute dispatches (skinning): fighters are on screen */
    {   /* session 9: per-frame record for the "nvn_vk_gpu_fight:" line */
        static LONG64 t_prev;
        LONG64 t_now = tk();
        int battle = g_in_fight && R.frame_draws > 120;      /* the fight draws 126..450 a frame (entrance over 205), loading screens 38..45 */
        if (battle) g_battle_frames++;
        {   /* how long the way to the fight took (menus are scripted by polls, so two runs differ by their loading) */
            static LONG64 t_first, t_load; static int said;
            LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
            if (!t_first) t_first = t_now;
            if (!battle && R.frame_draws <= 60 && frame > 600) { if (!t_load) t_load = t_now; } else if (!battle && R.frame_draws > 60) t_load = 0;      /* t_load: the start of the run of loading-screen frames before the battle */
            if (battle && !said) { said = 1; printf("nvn_vk: first battle frame is frame %lld, %.1f s after the first present; the loading screen before it lasted %.1f s\n", (long long)frame, (double)(t_now - t_first) / (double)fq.QuadPart, t_load ? (double)(t_now - t_load) / (double)fq.QuadPart : 0.0); }
        }
        if (frame >= 0 && frame < FRSTAT_N) {
            LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
            g_fr_fight[frame] = (uint8_t)battle;
            g_fr_wall[frame] = t_prev ? (float)((double)(t_now - t_prev) * 1000.0 / (double)fq.QuadPart) : 0.0f;
            if (battle && g_battle_frames > 30) {  /* round 16: first draws of a pipeline in this frame against the frame's time */
                static int fl = -1;
                double wall = (double)g_fr_wall[frame], k = 1000.0 / (double)fq.QuadPart;
                if (fl < 0) fl = getenv("WT_VK_FIRSTLOG") && atoi(getenv("WT_VK_FIRSTLOG"));
                g_fu_fight_frames++; if (wall > 20.0) g_fu_fight_slow++;
                if (g_fu_fr_n) {
                    g_fu_frames++; g_fu_total += g_fu_fr_n; g_fu_linked += g_fu_fr_linked; g_fu_made += g_fu_fr_made; g_fu_newsig += g_fu_fr_newsig; g_fu_tk += g_fu_fr_tk;
                    if (wall > 20.0) { g_fu_slow++; if (g_up_fr_n) g_fu_slow_tex++; }
                    if (fl) printf("nvn_vk_first: frame %lld: %lld pipelines drawn for the first time (%lld linked at the draw from ready stage libraries, %lld compiled or waited for, %lld in a pass signature never seen), %.3f ms making them | textures made or read at their use in this frame: %d (%.2f ms, %.0f KB) | %.1f ms since the previous present%s\n",
                                   (long long)frame, (long long)g_fu_fr_n, (long long)g_fu_fr_linked, (long long)g_fu_fr_made, (long long)g_fu_fr_newsig, (double)g_fu_fr_tk * k, g_up_fr_n, (double)g_up_fr_tk * k, (double)g_up_fr_bytes / 1024.0, wall, wall > 20.0 ? "  OVER 20 ms" : "");
                }
            }
            g_fu_fr_n = g_fu_fr_linked = g_fu_fr_made = g_fu_fr_tk = g_fu_fr_newsig = 0;
        }
        t_prev = t_now;
        g_cur_frame = frame + 1;
    }
    {   /* session 8: what this frame paid for textures made or read at their use (hold log), then the textures made ahead */
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        if (holdlog_on() && g_up_fr_tk * 1000 > 3 * fq.QuadPart) { static int nl; if (nl++ < 300) printf("nvn_vk_upl: frame %lld (%s): %d textures made or read at their use, %.1f MB, %.1f ms\n", (long long)frame, g_in_fight ? "fight" : "no fight", g_up_fr_n, (double)g_up_fr_bytes / 1048576.0, (double)g_up_fr_tk * 1000.0 / (double)fq.QuadPart); }
        g_up_fr_tk = g_up_fr_bytes = 0; g_up_fr_n = 0;
        tex_ahead(frame);
        rt16_alt(frame);                           /* TEST ONLY ([witchtime] from Moon River #152) */
    }
    rpt_begin();                                 /* [Recomps#1] to rpt_end below: the reports of this frame in one write */
#define printf rpt_printf
    if (frame % 300 == 0) {                      /* where the render thread's time went, per frame, in the last 300 frames */
        static LONG64 last[12], last_sets, last_flush, last_reused, last_disp;
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        double k = 1000.0 / (double)fq.QuadPart / 300.0;
        if (g_ts_on > 0) { static double ts_last; static LONG64 n_last; printf("nvn_vk_gpu: frames %lld..%lld: GPU time %.2f ms per frame (first to last command of %lld command buffers finished in the window)\n", (long long)frame - 300, (long long)frame, (g_ts_ns - ts_last) / 1e6 / 300.0, (long long)(g_ts_n - n_last)); ts_last = g_ts_ns; n_last = g_ts_n; }
        printf("nvn_vk_perf: frames %lld..%lld ms/frame: batch replay %.2f (of it: dispatch %.2f, draw preparation %.2f, pipelines %.2f, shader modules %.2f), wait for the GPU %.2f, copy-back %.2f (waiting at batch start %.2f), present %.2f | per frame: %.1f dispatches, %.0f descriptor sets allocated, %.0f reused, %.1f submissions | pipelines not made ahead so far: %lld | holds so far: %lld, %.1f ms, longest %.1f ms\n",
               (long long)frame - 300, (long long)frame, (double)(g_tm[3] - last[3]) * k, (double)(g_tm[2] - last[2]) * k, (double)(g_tm[8] - last[8]) * k, (double)(g_tm[5] - last[5]) * k, (double)(g_tm[6] - last[6]) * k,
               (double)(g_tm[0] - last[0]) * k, (double)(g_tm[1] - last[1]) * k, (double)(g_tm[7] - last[7]) * k, (double)(g_tm[4] - last[4]) * k, (double)(R.dispatches - last_disp) / 300.0, (double)(R.sets - last_sets) / 300.0, (double)(R.sets_reused - last_reused) / 300.0, (double)(R.flushes - last_flush) / 300.0, (long long)g_pipe_miss,
               (long long)(g_hold_n[0] + g_hold_n[1] + g_hold_n[2] + g_hold_n[3]), (double)(g_hold_tk[0] + g_hold_tk[1] + g_hold_tk[2] + g_hold_tk[3]) * k * 300.0, (double)g_hold_max * k * 300.0);
        if (g_ptm_on > 0) {
            static LONG64 lpt[12], lpn;
            double d[11];
            for (int i = 0; i < 11; i++) { d[i] = (double)(g_ptm[i] - lpt[i]) * k; lpt[i] = g_ptm[i]; }
            printf("nvn_vk_preptime: frames %lld..%lld ms/frame over %.0f draws/frame: stages %.2f, textures %.2f, uniform/storage buffers %.2f, vertex buffers %.2f, pass %.2f, pipeline %.2f, dynamic state %.2f, vertex input %.2f, buffer descriptors %.2f, texture set %.2f, push constants %.2f\n",
                   (long long)frame - 300, (long long)frame, (double)(g_ptm_n - lpn) / 300.0, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9], d[10]);
            lpn = g_ptm_n;
            static LONG64 lpr[4], lprn, lds, ldk;
            printf("nvn_vk_preptime: frames %lld..%lld textures: %.0f samplers/frame, ms/frame: handle %.2f, image %.2f, view and layout %.2f, sampler %.2f (%d samplers made) | dynamic state commands per frame: %.0f recorded, %.0f left out (WT_VK_DYNSHADOW=%d)\n",
                   (long long)frame - 300, (long long)frame, (double)(g_ptr_n - lprn) / 300.0, (double)(g_ptr[0] - lpr[0]) * k, (double)(g_ptr[1] - lpr[1]) * k, (double)(g_ptr[2] - lpr[2]) * k, (double)(g_ptr[3] - lpr[3]) * k, g_nsmp,
                   (double)(g_dsh_sent - lds) / 300.0, (double)(g_dsh_kept - ldk) / 300.0, dsh_on());
            memcpy(lpr, g_ptr, sizeof lpr); lprn = g_ptr_n; lds = g_dsh_sent; ldk = g_dsh_kept;
            {   const LONG64 *ww = nvn_front_ww_times(); static LONG64 lw[10];
                printf("nvn_vk_preptime: frames %lld..%lld write-watch questions: %.1f/frame over %.0f pages/frame, ms/frame: GetWriteWatch %.2f, stamp table %.2f | "
                       "textures per frame (finding 145): cluster questions %.1f (written pages found %.1f), own questions %.1f; unchanged by their blocks' stamps %.1f, walked %.1f\n",
                       (long long)frame - 300, (long long)frame, (double)(ww[2] - lw[2]) / 300.0, (double)(ww[3] - lw[3]) / 300.0, (double)(ww[0] - lw[0]) * k, (double)(ww[1] - lw[1]) * k,
                       (double)(ww[4] - lw[4]) / 300.0, (double)(ww[8] - lw[8]) / 300.0, (double)(ww[7] - lw[7]) / 300.0, (double)(ww[5] - lw[5]) / 300.0, (double)(ww[6] - lw[6]) / 300.0);
                memcpy(lw, ww, sizeof lw); }
            {   static LONG64 l[7], l2[2];      /* 5, 6: allocate, update; l2: finding 145's size tables */
                printf("nvn_vk_preptime: frames %lld..%lld buffer sets (set 0) ms/frame: allocate %.2f, update %.2f (their bind and the writes: buffer descriptors) | "
                       "per frame (finding 145): size tables (c2) copied %.0f, kept %.0f; %d update templates\n",
                       (long long)frame - 300, (long long)frame, (double)(g_ptm[11] - l[5]) * k, (double)(g_set0_upd - l[6]) * k,
                       (double)(g_c2k_n[0] - l2[0]) / 300.0, (double)(g_c2k_n[1] - l2[1]) / 300.0, g_ut_n);
                l[5] = g_ptm[11]; l[6] = g_set0_upd; l2[0] = g_c2k_n[0]; l2[1] = g_c2k_n[1];
            }
        }
        {   /* finding 138: the ring's range cache; the polls for finished submissions during a replay (slot_poll) */
            static LONG64 la, lh, lb, lc, ll, lt; static uint32_t lg;
            printf("nvn_vk_ring: frames %lld..%lld per frame: %.0f ranges asked, %.0f from the cache, %.0f KB copied, %.1f cache resets | polls for finished submissions during a replay %.1f (%.3f ms), %.2f submissions landed by them\n",
                   (long long)frame - 300, (long long)frame, (double)(g_rp_asked - la) / 300.0, (double)(g_rp_hits - lh) / 300.0, (double)(g_rp_bytes - lb) / 1024.0 / 300.0, (double)(uint32_t)(R.gen - lg) / 300.0,
                   (double)(g_sp_calls - lc) / 300.0, (double)(g_sp_tk - lt) * 1000.0 / (double)fq.QuadPart / 300.0, (double)(g_sp_landed - ll) / 300.0);
            la = g_rp_asked; lh = g_rp_hits; lb = g_rp_bytes; lg = R.gen; lc = g_sp_calls; ll = g_sp_landed; lt = g_sp_tk;
        }
        if (g_vrc_on > 0) {   /* finding 140: the vertex buffers kept on the GPU */
            static LONG64 l[16];
            double d[16], mb = 1048576.0 * 300.0;
            for (int i = 0; i < 16; i++) { d[i] = (double)(g_vs[i] - l[i]); l[i] = g_vs[i]; }
            printf("nvn_vk_vrc: frames %lld..%lld per frame: streams %.0f from kept buffers (%.2f MB the ring would have copied), %.0f from the ring (%.2f MB asked: watched %.0f / %.2f MB, below %llu bytes %.0f / %.2f MB, not write-watched %.0f / %.2f MB) | "
                   "regions asked %.1f, buffers asked page by page %.1f, found written %.2f | made %.2f (%.3f MB), freed after a write %.2f, unused %.2f, refused %.2f | kept %d buffers, %.1f MB\n",
                   (long long)frame - 300, (long long)frame, d[0] / 300.0, d[1] / mb, (d[2] + d[4] + d[6]) / 300.0, (d[3] + d[5] + d[7]) / mb, d[2] / 300.0, d[3] / mb, (unsigned long long)g_vrc_min,
                   d[4] / 300.0, d[5] / mb, d[6] / 300.0, d[7] / mb, d[8] / 300.0, d[9] / 300.0, d[10] / 300.0, d[11] / 300.0, d[12] / mb, d[13] / 300.0, d[14] / 300.0, d[15] / 300.0,
                   g_vrc_kept, (double)g_vrc_bytes / 1048576.0);
        }
        if (g_tl_n) {
            double q = 1000.0 / (double)fq.QuadPart / (double)g_tl_n;
            printf("nvn_vk_timeline: frames %lld..%lld, %lld frames with fighters, ms after the start of the batch replay: first submission to the GPU %.2f, last (the frame is complete on the GPU's queue) %.2f, present job begins %.2f | per frame %.2f submissions between passes (WT_VK_SPLIT=%d) | the game's fence waits that had to wait: %.2f per frame, %.2f ms each, ending %.2f ms after the batch start\n",
                   (long long)frame - 300, (long long)frame, (long long)g_tl_n, (double)g_tl_sum[0] * q, (double)g_tl_sum[1] * q, (double)g_tl_sum[2] * q, (double)g_splits / (double)g_tl_n, g_split,
                   (double)g_tl_sum[3] / (double)g_tl_n, g_tl_sum[3] ? (double)g_tl_sum[4] * 1000.0 / (double)fq.QuadPart / (double)g_tl_sum[3] : 0.0, g_tl_sum[3] ? (double)g_tl_sum[5] * 1000.0 / (double)fq.QuadPart / (double)g_tl_sum[3] : 0.0);
            memset(g_tl_sum, 0, sizeof g_tl_sum); g_tl_n = 0; g_splits = 0;
        }
        if (g_cb_keep > 0) {
            static LONG64 lh, lf, lfb, ll[5], llb;
            printf("nvn_vk_cbkeep: frames %lld..%lld per frame: %.1f dispatch targets taken from a kept buffer (no copy), %.1f filled from guest memory (%.0f KB), landings: %.2f unused for two batches, %.2f read of an overlapping range, %.2f other extent, %.2f guest-memory command, %.2f the game wrote into the range (%.0f KB copied back; all landings so far %.1f ms of the render thread, the longest %.2f ms; so far %lld through a GPU copy, %lld of them made to finish early, %lld dropped unwritten; %lld ranges read by a draw or dispatch straight from a kept buffer) | kept now %d | write check %s: so far %lld takes of a range that is not write-watched, %lld words the game had changed at a landing (%lld also changed by compute) | WT_VK_CBKEEP=%d: trapped accesses so far: %lld reads, %lld writes (%lld of them by the render thread), %lld ranges that could not be protected\n",
                   (long long)frame - 300, (long long)frame, (double)(g_ck_hits - lh) / 300.0, (double)(g_ck_fills - lf) / 300.0, (double)(g_ck_fill_bytes - lfb) / 300.0 / 1024.0, (double)(g_ck_land[0] - ll[0]) / 300.0, (double)(g_ck_land[1] - ll[1]) / 300.0,
                   (double)(g_ck_land[2] - ll[2]) / 300.0, (double)(g_ck_land[3] - ll[3]) / 300.0, (double)(g_ck_land[4] - ll[4]) / 300.0, (double)(g_ck_land_bytes - llb) / 300.0 / 1024.0, (double)g_ck_land_tk * 1000.0 / (double)fq.QuadPart, (double)g_ck_land_max * 1000.0 / (double)fq.QuadPart, (long long)g_ck_async, (long long)g_ck_async_forced, (long long)g_ck_dropped, (long long)g_ck_drawn, g_cb_nkept, g_cb_ww > 0 ? "on" : "off", (long long)g_ck_unwatched, (long long)g_ck_gwords, (long long)g_ck_conflicts,
                   g_cb_keep, (long long)g_cg_reads, (long long)g_cg_writes, (long long)g_cg_render, (long long)g_ck_guard_fail);
            lh = g_ck_hits; lf = g_ck_fills; lfb = g_ck_fill_bytes; memcpy(ll, g_ck_land, sizeof ll); llb = g_ck_land_bytes;
        }
        { static LONG64 l0, l1; LONG64 n0 = g_sd_n[0], n1 = g_sd_n[1];
          if (n1 != l1) printf("nvn_vk_sync: frames %lld..%lld per frame: %.2f fence reads answered as finished without the job, %.2f of them with compute buffers live or kept or GPU copies in flight (WT_VK_SYNCJOB=1: those wait for the job, as before)\n",
                               (long long)frame - 300, (long long)frame, (double)(n0 - l0) / 300.0, (double)(n1 - l1) / 300.0);
          l0 = n0; l1 = n1; }
        if (g_rc_on > 0) { static LONG64 r0, r1, r2; printf("nvn_vk_rec: TEST: frames %lld..%lld per frame: %.0f commands through the queue, %.0f waits for it to empty before another call (%.0f of them found it not empty)\n", (long long)frame - 300, (long long)frame, (double)(g_rc_n - r0) / 300.0, (double)(g_rc_flushes - r1) / 300.0, (double)(g_rc_waits - r2) / 300.0); r0 = g_rc_n; r1 = g_rc_flushes; r2 = g_rc_waits; }
        if (g_gpucount > 0) {                      /* [witchtime] issues 132, 133 */
            static LONG64 lc, ld, lf;
            static LONG64 lz, lr, lx, lom, lop, low, lod, los;
            static LONG64 lg, ln;
            printf("nvn_vk_overlap: frames %lld..%lld per frame: %.1f indirect draws read by the GPU (%.1f commands with a count compute wrote, %.2f with records compute wrote; %.2f such records read on the CPU, no index bound), %.2f fell back to the CPU | %.2f batch starts without a wait for the GPU, %.2f reads of a kept buffer that waited for its writer, %.2f kept buffers dropped as overwritten | GPU copies: %.2f made, %.2f ring patches, %.2f settled with a wait, %.2f overwritten, %.2f moved to a side slot\n", (long long)frame - 300, (long long)frame, (double)(g_gc_draws - ld) / 300.0, (double)(g_gc_calls - lc) / 300.0, (double)(g_gr_calls - lg) / 300.0, (double)(g_gr_noext - ln) / 300.0, (double)(g_gc_fallback - lf) / 300.0,
                   (double)(g_cb_lazy_n - lz) / 300.0, (double)(g_cb_ready_waits - lr) / 300.0, (double)(g_ck_discarded - lx) / 300.0, (double)(g_gcp_made - lom) / 300.0, (double)(g_gcp_patches - lop) / 300.0, (double)(g_gcp_waits - low) / 300.0, (double)(g_gcp_dropped - lod) / 300.0, (double)(g_gcp_sides - los) / 300.0);
            lc = g_gc_calls; ld = g_gc_draws; lf = g_gc_fallback; lg = g_gr_calls; ln = g_gr_noext; lz = g_cb_lazy_n; lr = g_cb_ready_waits; lx = g_ck_discarded; lom = g_gcp_made; lop = g_gcp_patches; low = g_gcp_waits; lod = g_gcp_dropped; los = g_gcp_sides;
        }
        {   /* Round 16: the long report every 3000 frames cost the present job 17.5-18.4 ms (runs p16t_bf_g, p16t_zt_g,
             * and the owner's logged sessions: frame 3001 late each time): it now waits for a frame without fighters.
             * WT_VK_REPORT_FIGHT=1: at the frame, as before. */
            static int due, infight = -1;
            if (infight < 0) infight = getenv("WT_VK_REPORT_FIGHT") && atoi(getenv("WT_VK_REPORT_FIGHT"));
            if (frame % 3000 == 0) due = 1;
            if (due && (infight || !g_in_fight)) { m4_report(); due = 0; }
        }
        memcpy(last, g_tm, sizeof last); last_sets = R.sets; last_flush = R.flushes; last_reused = R.sets_reused; last_disp = R.dispatches;
    }
    if (frame % 600 == 0) {
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        printf("nvn_vk: totals at frame %lld: %lld images made (%lld live, %lld views), %lld uploads (%lld MB), %lld shader modules, %lld pipelines, %lld descriptor sets, %lld command buffers, %lld ring wraps (%lld waits for the GPU, %.1f ms), %lld feedback passes, %lld MB device memory (%lld MB of it in system memory)\n",
               (long long)frame, (long long)R.images, (long long)R.images_live, (long long)R.views, (long long)R.uploads, (long long)(R.upload_bytes >> 20), (long long)R.modules, (long long)R.pipelines, (long long)R.sets,
               (long long)R.flushes, (long long)R.ring_wraps, (long long)R.ring_waits, (double)R.ring_wait_ticks * 1000.0 / (double)fq.QuadPart, (long long)R.feedback, (long long)(g_mem_total >> 20), (long long)(g_mem_sys >> 20));
    }
    if (frame % 600 == 0) vmem_report((long long)frame);
    if (frame % 600 == 0 && R.dispatches) {
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        printf("nvn_vk: compute at frame %lld: %lld dispatches, %lld KB copied back to guest memory, draws using a vertex buffer written by compute in the same batch: %lld, copy-backs forced inside a batch: %lld, waits for the GPU before a copy-back: %lld (%.1f ms in all), %lld buffers made; words the guest wrote into a range pending copy-back: %lld (also written by compute: %lld)\n",
               (long long)frame, (long long)R.dispatches, (long long)(R.cb_bytes >> 10), (long long)R.cb_draws, (long long)R.cb_syncs, (long long)R.cb_waits, (double)R.cb_wait_ticks * 1000.0 / (double)fq.QuadPart, (long long)R.cb_made,
               (long long)R.cb_guest_words, (long long)R.cb_conflict_words);
    }
    if (frame % 600 == 0) { printf("nvn_vk: images made per NVN texture format (format:count):"); for (int i = 0; i < 256; i++) if (g_fmt_hist[i]) printf(" 0x%x:%u", i, g_fmt_hist[i]); printf("\n"); }
#undef printf
    rpt_end();
    /* Dense, high-rate frames benefit from feeding the first passes to the GPU earlier.
     * Count known-empty objects as requests for the threshold so culling cannot toggle it. */
    int dense = R.frame_draws + g_count_frame_empty >= 1200 && gfx_pace_rate() > 120;
    if (g_split_dense) g_split = dense ? 180 : 0;
    g_count_kick = dense && g_hostcount;
    g_count_frame_empty = 0;
    R.frame_draws = R.frame_skipped = R.frame_clears = 0;
    {   /* Round 17: a present job that took long, in parts (default: 4 ms and more, at most 400 lines a run;
         * WT_VK_PRESENTLOG=<ms>, 0 = off). tp[3] is 0 when no swapchain image could be acquired. */
        static int lim = -1, nl;
        LONG64 t_end = tk();
        if (lim < 0) { const char *e = getenv("WT_VK_PRESENTLOG"); lim = e ? atoi(e) : 4; }
        if (lim > 0 && tp[3] && nl < 400) {
            LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
            double k = 1000.0 / (double)fq.QuadPart;
            if ((double)(t_end - t_present) * k >= (double)lim) {
                nl++;
                printf("nvn_vk_presentlong: frame %lld (%s): present job %.2f ms = barrier and first-run hold %.2f + pictures %.2f + the kept present of the frame before (queue-present) %.2f + acquire %.2f + blit recorded %.2f + its submission %.2f + defer or queue-present %.2f + front end frame end (frame marks, hitch table, log flush, list collect) %.2f + our reports and look-ahead %.2f\n",
                       (long long)frame, g_in_fight ? "fight" : "no fight", (double)(t_end - t_present) * k, (double)(tp[0] - t_present) * k, (double)(tp[1] - tp[0]) * k, (double)(tp[2] - tp[1]) * k,
                       (double)(tp[7] - tp[2]) * k, (double)(tp[3] - tp[7]) * k, (double)(tp[4] - tp[3]) * k, (double)(tp[5] - tp[4]) * k, (double)(tp[6] - tp[5]) * k, (double)(t_end - tp[6]) * k);
            }
        }
    }
}
/* L1 round 2 (pipe, test): save the picture of a window texture without presenting it (WT_SHOT_FIGHT with WT_L1_PIPE) */
void nvn_vk_shot_job(void *arg) {
    PresentJob *j = arg;
    Tex *t = j->win && j->index >= 0 && j->index < j->win->count ? j->win->tex[j->index] : NULL;
    VTex *vt = t && !t->dead ? t->vk : NULL;
    if (j->shot_fight && vt) { char path[300]; const char *dir = getenv("WT_SHOT_DIR"); snprintf(path, sizeof path, "%s%sfight_%05d.bmp", dir ? dir : "", dir ? "/" : "", j->shot_fight); save_bmp_vk(path, vt); printf("shot: fight frame %d saved from window texture %d (pipe, not presented again)%c", j->shot_fight, j->index, 10); }
}
const RBackend rb_vk = {"vk", vk_submit, vk_submit_async, vk_present, vk_fence, vk_sync_wait, vk_server_wait, vk_sync_drop, vk_flush, vk_finish, vk_write_texels, vk_read_texels, vk_invalidate_range, vk_housekeeping,
                        vk_reset_status, vk_no_grid, vk_idle};

/* ---------------------------------------------------------------- start and end */
static VTex *dummy_image(VkImageType type, uint32_t layers, VkFlags flags) {
    VTex *vt = calloc(1, sizeof *vt);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements rq;
    VkClearColorValue z;
    VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
    vt->magic = 0x56544558; vt->fmt = VK_FORMAT_R8G8B8A8_UNORM; vt->aspect = VK_IMAGE_ASPECT_COLOR_BIT; vt->w = vt->h = vt->d = 1; vt->levels = 1; vt->layers = (int)layers; vt->samples = 1;
    ci.imageType = type; ci.format = vt->fmt; ci.extent.width = ci.extent.height = ci.extent.depth = 1; ci.mipLevels = 1; ci.arrayLayers = layers; ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.flags = flags;
    VKC(vkCreateImage(V.device, &ci, NULL, &vt->img));
    vkGetImageMemoryRequirements(V.device, vt->img, &rq);
    vt->mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VKC(vkBindImageMemory(V.device, vt->img, vt->mem.mem, vt->mem.off));
    vt_layout(vt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    memset(&z, 0, sizeof z);
    vkCmdClearColorImage(R.cmd, vt->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr);
    vt_layout(vt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vt->next = g_vtex_all; if (g_vtex_all) g_vtex_all->prev = vt; g_vtex_all = vt;
    return vt;
}
static VkImageView dummy_view(VTex *vt, VkImageViewType type, uint32_t layers) {
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VView *n = calloc(1, sizeof *n);
    ci.image = vt->img; ci.viewType = type; ci.format = vt->fmt; ci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ci.subresourceRange.levelCount = 1; ci.subresourceRange.layerCount = layers;
    VKC(vkCreateImageView(V.device, &ci, NULL, &n->view));
    n->vtype = 100 + (int)type; n->next = vt->views; vt->views = n;
    return n->view;
}
/* ---------------------------------------------------------------- M4: pipelines made before they are needed (design section 5, step 1)
 * At start the worker threads read ..\cache\vk\pipes.bin and make every pipeline listed there (stages from their records and
 * SPIR-V files, pipelines through the driver's pipeline cache kept in ..\cache\vk\pipelines_<gpu>.bin). The render thread
 * waits for them before it replays its first batch, so the tables are never shared with a running worker. */
#if 0   /* SUPERSEDED by nvn_vk_m4.c (session 3's start-up workers) */
static HANDLE g_pw_thread[16];
static int g_pw_nthread, g_pw_n, g_pw_waited;
static PipeRec *g_pw_rec;
static volatile LONG g_pw_next;
static LONG64 g_pw_t0, g_pw_t1;
static char g_pcache_path[160];
static VStage *pw_stage(int s, uint64_t h) {      /* g_sh_lock held */
    for (VStage *v = g_vstage[h & 4095]; v; v = v->next) if (v->h == h && v->stage == s) return v;
    VStage *v = vstage_from_rec(s, h);
    if (v) InterlockedIncrement64(&g_pw_stages);
    return v;
}
static DWORD WINAPI pw_main(void *arg) {
    (void)arg;
    for (;;) {
        LONG i = InterlockedIncrement(&g_pw_next) - 1;
        if (i >= g_pw_n) break;
        PipeRec *r = &g_pw_rec[i];
        EnterCriticalSection(&g_sh_lock);
        VStage *vs = pw_stage(r->compute ? 5 : 0, r->vs_h), *fs = r->fs_h ? pw_stage(1, r->fs_h) : NULL;
        LeaveCriticalSection(&g_sh_lock);
        if (!vs || (r->fs_h && !fs)) { InterlockedIncrement64(&g_pw_failed); continue; }      /* a stage record or SPIR-V file is gone: made at the draw as on a first run */
        if (r->compute) { compute_pipe_make(vs); if (vs->cp) InterlockedIncrement64(&g_pw_pipes); continue; }
        double ms;
        r->k.vs = vs->id; r->k.fs = fs ? fs->id : 0;
        Pipe *p = pipe_make(&r->k, vs, fs, &ms);
        uint64_t h = fnv(0xcbf29ce484222325ULL, &r->k, sizeof r->k);
        EnterCriticalSection(&g_sh_lock);
        p->next = g_pipes[h & 1023]; g_pipes[h & 1023] = p;
        LeaveCriticalSection(&g_sh_lock);
        InterlockedIncrement64(&g_pw_pipes);
    }
    InterlockedExchange64(&g_pw_t1, tk());
    return 0;
}
static int piperec_cmp(const void *a, const void *b) { return memcmp(a, b, sizeof(PipeRec)); }
static void prewarm_start(void) {
    InitializeCriticalSection(&g_sh_lock);
    {   /* the driver's pipeline cache, ours on disk: keyed by GPU and driver version (the driver checks its own header too) */
        VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        void *data = NULL;
        snprintf(g_pcache_path, sizeof g_pcache_path, "../cache/vk/pipelines_%04x_%04x_%08x.bin", (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
        FILE *fp = fopen(g_pcache_path, "rb");
        if (fp) { fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET); if (n > 0 && (data = malloc((size_t)n)) && fread(data, 1, (size_t)n, fp) == (size_t)n) { ci.initialDataSize = (size_t)n; ci.pInitialData = data; } fclose(fp); }
        if (vkCreatePipelineCache(V.device, &ci, NULL, &g_pcache) != VK_SUCCESS) { ci.initialDataSize = 0; ci.pInitialData = NULL; VKC(vkCreatePipelineCache(V.device, &ci, NULL, &g_pcache)); }
        printf("nvn_vk: pipeline cache %s: %llu KB read\n", g_pcache_path, (unsigned long long)(ci.initialDataSize >> 10));
        free(data);
    }
    if (getenv("WT_VK_PREWARM") && !atoi(getenv("WT_VK_PREWARM"))) { printf("nvn_vk: WT_VK_PREWARM=0: no pipeline is made ahead\n"); return; }
    FILE *fp = fopen("../cache/vk/pipes.bin", "rb");
    if (!fp) { printf("nvn_vk: no ../cache/vk/pipes.bin: a first run on this PC, every pipeline is made at the draw that first needs it\n"); return; }
    fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
    g_pw_rec = malloc((size_t)n + 1);
    g_pw_n = (int)(fread(g_pw_rec, sizeof(PipeRec), (size_t)n / sizeof(PipeRec), fp));
    fclose(fp);
    int kept = 0;
    qsort(g_pw_rec, (size_t)g_pw_n, sizeof(PipeRec), piperec_cmp);
    for (int i = 0; i < g_pw_n; i++) if (g_pw_rec[i].magic == PIPEREC_MAGIC && (!kept || memcmp(&g_pw_rec[kept - 1], &g_pw_rec[i], sizeof(PipeRec)))) g_pw_rec[kept++] = g_pw_rec[i];
    g_pw_n = kept;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_pw_nthread = (int)si.dwNumberOfProcessors - 2;
    if (g_pw_nthread < 1) g_pw_nthread = 1;
    if (g_pw_nthread > 16) g_pw_nthread = 16;
    if (getenv("WT_VK_WORKERS") && atoi(getenv("WT_VK_WORKERS")) > 0 && atoi(getenv("WT_VK_WORKERS")) <= 16) g_pw_nthread = atoi(getenv("WT_VK_WORKERS"));
    g_pw_t0 = tk();
    for (int i = 0; i < g_pw_nthread; i++) g_pw_thread[i] = CreateThread(NULL, 0, pw_main, NULL, 0, NULL);
    printf("nvn_vk: %d pipelines listed in ../cache/vk/pipes.bin: %d worker threads make them now\n", g_pw_n, g_pw_nthread);
}
static void prewarm_wait(void) {                   /* render thread, before its first batch */
    if (g_pw_waited) return;
    g_pw_waited = 1;
    if (!g_pw_nthread) return;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk();
    WaitForMultipleObjects((DWORD)g_pw_nthread, g_pw_thread, TRUE, INFINITE);
    for (int i = 0; i < g_pw_nthread; i++) CloseHandle(g_pw_thread[i]);
    printf("nvn_vk: pipelines made ahead: %lld of %d listed (%lld stages from their records, %lld entries without their stage files) in %.0f ms on %d threads; the first batch waited %.0f ms for them\n",
           (long long)g_pw_pipes, g_pw_n, (long long)g_pw_stages, (long long)g_pw_failed, (double)(g_pw_t1 - g_pw_t0) * 1000.0 / (double)fq.QuadPart, g_pw_nthread, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
    fflush(stdout);
    free(g_pw_rec); g_pw_rec = NULL;
}
static void pcache_save(void) {
    size_t n = 0;
    if (!g_pcache || vkGetPipelineCacheData(V.device, g_pcache, &n, NULL) != VK_SUCCESS || !n) return;
    void *data = malloc(n);
    if (data && vkGetPipelineCacheData(V.device, g_pcache, &n, data) == VK_SUCCESS) {
        char tmp[176];
        snprintf(tmp, sizeof tmp, "%s.tmp", g_pcache_path);
        FILE *fp = fopen(tmp, "wb");
        if (fp) { fwrite(data, 1, n, fp); fclose(fp); MoveFileExA(tmp, g_pcache_path, MOVEFILE_REPLACE_EXISTING); printf("nvn_vk: pipeline cache saved: %llu KB\n", (unsigned long long)(n >> 10)); }
    }
    free(data);
}
#endif
#include "nvn_vk_wd.c"                             /* session 12: the freeze watchdog (wd_start / wd_stop) */
static void vkd_init(void) {
#define X(n) n = (PFN_##n)vkGetDeviceProcAddr(V.device, #n); if (!n) vkd_fail("the device has no " #n);
    VKD(X)
#undef X
    InitializeCriticalSection(&g_rp_lock); g_rp_lock_init = 1;
    vkCmdSetVertexInputEXT = (PFN_vkCmdSetVertexInputEXT)vkGetDeviceProcAddr(V.device, "vkCmdSetVertexInputEXT");
    if (D.f12.drawIndirectCount) {                 /* [witchtime] issues 132, 133: indirect draws whose count compute writes (g_gpucount) */
        vkCmdDrawIndexedIndirectCount_ = (PFN_vkCmdDrawIndexedIndirectCount)vkGetDeviceProcAddr(V.device, "vkCmdDrawIndexedIndirectCount");
        vkCmdDrawIndirectCount_ = (PFN_vkCmdDrawIndirectCount)vkGetDeviceProcAddr(V.device, "vkCmdDrawIndirectCount");
    }
    if (g_ck_on) { vkCmdSetCheckpointNV_ = (PFN_vkCmdSetCheckpointNV)vkGetDeviceProcAddr(V.device, "vkCmdSetCheckpointNV"); vkGetQueueCheckpointDataNV_ = (PFN_vkGetQueueCheckpointDataNV)vkGetDeviceProcAddr(V.device, "vkGetQueueCheckpointDataNV"); }      /* [issue 26] */
    if (D.has_push) { vkCmdPushDescriptorSetKHR = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(V.device, "vkCmdPushDescriptorSetKHR"); if (!vkCmdPushDescriptorSetKHR) D.has_push = 0; }
    if (D.has_eds3) {
#define X3(n) n = (PFN_##n)vkGetDeviceProcAddr(V.device, #n); if (!n) vkd_fail("the device has VK_EXT_extended_dynamic_state3 but no " #n);
        X3(vkCmdSetColorBlendEnableEXT) X3(vkCmdSetColorBlendEquationEXT) X3(vkCmdSetColorWriteMaskEXT) X3(vkCmdSetPolygonModeEXT) X3(vkCmdSetAlphaToCoverageEnableEXT) X3(vkCmdSetSampleMaskEXT)
        if (D.f2.features.depthClamp) { X3(vkCmdSetDepthClampEnableEXT) }
#undef X3
    }
    printf("nvn_vk: descriptors: buffers (set 0) %s, textures (set 1) one set per distinct binding list per command buffer\n", D.has_push ? "pushed (VK_KHR_push_descriptor)" : "one allocated set per draw");
    vkGetPhysicalDeviceMemoryProperties(V.gpu, &D.mp);
    if (g_ck_amd && (vkCmdWriteBufferMarkerAMD_ = (PFN_vkCmdWriteBufferMarkerAMD)vkGetDeviceProcAddr(V.device, "vkCmdWriteBufferMarkerAMD")) != NULL) {      /* ckpt: system memory (TRANSFER_DST only), still readable after a GPU reset */
        g_ckm_buf = vbuf_new(8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_ckm_mem);
        if (g_ckm_mem.map) memset(g_ckm_mem.map, 0, 8);
    }
    { const char *e = getenv("WT_VK_HOSTCOUNT"); g_hostcount = e ? atoi(e) != 0 : gfx_pace_rate() > 120; }      /* every GPU (#317 had it on the RX 9070 on Windows only); =0: off */
    for (int i = 0; i < NSLOT; i++) {
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        ai.commandPool = V.pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
        VKC(vkAllocateCommandBuffers(V.device, &ai, &R.slot[i].cmd));
        VKC(vkAllocateCommandBuffers(V.device, &ai, &R.slot[i].up));      /* finding 140 */
        VKC(vkCreateFence(V.device, &fi, NULL, &R.slot[i].fence));
    }
    { const char *e = getenv("WT_VK_RINGMB"); R.ring_size = (uint64_t)(e && atoi(e) >= 64 ? atoi(e) : 256) << 20; }      /* TEST ONLY: a small ring wraps often; a range is at most a quarter of it and Shibuya streams 16 MB ones */
    { const char *e = getenv("WT_VK_RINGFENCE"); g_ring_fence = !(e && !atoi(e)); }
    R.ring = vbuf_new(R.ring_size, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &R.ring_mem);      /* [witchtime] indirect: records (gpucount_on); transfer dst: GPU copies (gcp_patch) */
    if (!(D.mp.memoryTypes[g_blk[R.ring_mem.block]->type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        /* [issue 251] on non-ReBAR GPUs R.ring is in host system memory over PCIe; keep the tiny 2 MB compute write-mask ring in
         * DEVICE_LOCAL | HOST_VISIBLE BAR memory (direct allocation so it takes 2 MB, not a 64 MB vmem block) so compute
         * shaders never atomicOr across PCIe. */
        VkBufferCreateInfo wbi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        VkMemoryRequirements wrq;
        wbi.size = 2ull << 20; wbi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; wbi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(V.device, &wbi, NULL, &R.wmbuf) == VK_SUCCESS) {
            vkGetBufferMemoryRequirements(V.device, R.wmbuf, &wrq);
            VkFlags dl = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            uint32_t mt = 32;
            for (uint32_t i = 0; i < D.mp.memoryTypeCount; i++)
                if ((wrq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & dl) == dl && D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >= (16ull << 20)) { mt = i; break; }
            VkMemoryAllocateInfo wai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, wrq.size, mt};
            if (mt < 32 && vkAllocateMemory(V.device, &wai, NULL, &R.wm_devmem) == VK_SUCCESS &&
                vkBindBufferMemory(V.device, R.wmbuf, R.wm_devmem, 0) == VK_SUCCESS &&
                vkMapMemory(V.device, R.wm_devmem, 0, VK_WHOLE_SIZE, 0, &R.wm_map) == VK_SUCCESS) {
                R.wm_size = wbi.size; R.wm_pos = 0;
                printf("nvn_vk: compute write-mask ring (%llu MB) in device-local host-visible memory (type %u, heap %llu MB)\n",
                       (unsigned long long)(R.wm_size >> 20), mt, (unsigned long long)(D.mp.memoryHeaps[D.mp.memoryTypes[mt].heapIndex].size >> 20));
            } else {
                if (R.wm_devmem) { vkFreeMemory(V.device, R.wm_devmem, NULL); R.wm_devmem = VK_NULL_HANDLE; }
                vkDestroyBuffer(V.device, R.wmbuf, NULL); R.wmbuf = VK_NULL_HANDLE; R.wm_map = NULL;
            }
        }
    }
    R.ring_gpu = R.ring;
    {   /* WT_VK_RING_DEV (ring_dev_sync): the mirror in video memory the CPU cannot map, on a discrete GPU with 3 GB of it to spare */
        const char *e = getenv("WT_VK_RING_DEV");
        int ring_dl = (D.mp.memoryTypes[g_blk[R.ring_mem.block]->type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        VkMemoryRequirements rq;
        VkBuffer db = VK_NULL_HANDLE;
        bi.size = R.ring_size; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;      /* the ring's, for WT_VK_CBUBO too */
        if ((e ? atoi(e) : !ring_dl && V.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) > 0 && vkCreateBuffer(V.device, &bi, NULL, &db) == VK_SUCCESS) {
            uint32_t dt = 32;
            vkGetBufferMemoryRequirements(V.device, db, &rq);
            for (uint32_t i = 0; i < D.mp.memoryTypeCount && dt == 32; i++)
                if ((rq.memoryTypeBits >> i & 1) && (D.mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT &&
                    D.mp.memoryHeaps[D.mp.memoryTypes[i].heapIndex].size >= (3ull << 30)) dt = i;
            if (dt < 32 && !vmem_over_budget(dt, rq.size)) {
                rq.memoryTypeBits = 1u << dt;
                R.ring_dev_mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 1);
                VKC(vkBindBufferMemory(V.device, db, R.ring_dev_mem.mem, R.ring_dev_mem.off));
                R.ring_dev = R.ring_gpu = db;
                printf("nvn_vk: WT_VK_RING_DEV: the stream ring is mirrored in video memory (%llu MB, memory type %u, heap %llu MB; WT_VK_RING_DEV=0: read from system memory)\n",
                       (unsigned long long)(R.ring_size >> 20), dt, (unsigned long long)(D.mp.memoryHeaps[D.mp.memoryTypes[dt].heapIndex].size >> 20));
            } else vkDestroyBuffer(V.device, db, NULL);
        }
    }
    R.zero = vbuf_new(65536 + 64, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &R.zero_mem);
    memset(R.zero_mem.map, 0, 65536 + 64);
    { float f1 = 1.0f; uint32_t i1 = 1; memcpy((uint8_t *)R.zero_mem.map + 65536 + 12, &f1, 4); memcpy((uint8_t *)R.zero_mem.map + 65536 + 28, &i1, 4); }
    R.gen = 1; R.point_size = 1.0f; R.line_width = 1.0f; R.drange[1] = 1.0f; R.sample_mask = 0xffffffffu; R.chanmask = 0xffffffffu; R.logic = 3; R.poly[2] = 2; R.poly[1] = 1;
    R.svmask[0] = R.svmask[1] = R.swmask[0] = R.swmask[1] = 0xff; R.ds = 0x10 * 2;
    R.vi_ver = 1; R.ring_gen = 1; R.tex_mem_gen = 1; R.vrc_gen = 1; R.acache_lo = ~0ull;
    for (int i = 0; i < 8; i++) { R.blend[i][0] = 2; R.blend[i][1] = 1; R.blend[i][2] = 2; R.blend[i][3] = 1; R.blend[i][4] = 1; R.blend[i][5] = 1; }
    if (nvn_front_clip_modes() != (1 | 1 << 8)) nvn_vk_missing("a window origin other than upper left or a depth range other than 0..1 (nvnDeviceSetWindowOriginMode / SetDepthMode)");
    bc_init_check();
    cmd_begin();
    g_dummy.d2 = dummy_image(VK_IMAGE_TYPE_2D, 6, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT); g_dummy.d1 = dummy_image(VK_IMAGE_TYPE_1D, 1, 0); g_dummy.d3 = dummy_image(VK_IMAGE_TYPE_3D, 1, 0);
    g_dummy.v[DIM_1D] = dummy_view(g_dummy.d1, VK_IMAGE_VIEW_TYPE_1D, 1); g_dummy.v[DIM_1DA] = dummy_view(g_dummy.d1, VK_IMAGE_VIEW_TYPE_1D_ARRAY, 1);
    g_dummy.v[DIM_2D] = dummy_view(g_dummy.d2, VK_IMAGE_VIEW_TYPE_2D, 1); g_dummy.v[DIM_2DA] = dummy_view(g_dummy.d2, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 1);
    g_dummy.v[DIM_CUBE] = dummy_view(g_dummy.d2, VK_IMAGE_VIEW_TYPE_CUBE, 6); g_dummy.v[DIM_CUBEA] = D.f2.features.imageCubeArray ? dummy_view(g_dummy.d2, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, 6) : g_dummy.v[DIM_CUBE];
    g_dummy.v[DIM_3D] = dummy_view(g_dummy.d3, VK_IMAGE_VIEW_TYPE_3D, 1);
    {   /* a texture bound without a sampler: the texture's own OpenGL parameters (nearest, nearest mip, repeat) */
        VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        ci.maxLod = 1000.0f; ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        VKC(vkCreateSampler(V.device, &ci, NULL, &g_smp_default));
    }
    cmd_wait_all();
    CreateDirectoryA("../cache", NULL); CreateDirectoryA("../cache/vk", NULL);   /* [Recomps#1] the parent first: CreateDirectory makes one level (no cache was ever written) */
    prewarm_start();
    wd_start();
    printf("nvn_vk: drawing part ready: %d command buffers in flight, stream ring %llu MB (%s), %u memory types; debug checks %s\n", NSLOT, (unsigned long long)(R.ring_size >> 20), g_ring_fence ? "4 fenced segments, WT_VK_RINGFENCE=0: a wrap waits for the GPU" : "a wrap waits for the GPU", (unsigned)D.mp.memoryTypeCount, D.debug ? "on" : "off (WT_VK_DEBUG=1)");
    dump_init();                                   /* [Recomps#1] TEST ONLY: WT_VK_DUMPTEX */
    if (RS_ON) printf("nvn_vk_scale: internal resolution scale %.3f (%s): screen-class targets are made at %d x %d instead of %d x %d (until the game's window says otherwise); fragment stages are another translation\n",
                      (double)rs_scale(), getenv("WT_VK_SCALE") ? "WT_VK_SCALE" : "graphics.ini", (int)((float)g_rs_bw * rs_scale() + 0.5f), (int)((float)g_rs_bh * rs_scale() + 0.5f), g_rs_bw, g_rs_bh);
    if (rs_scale() > 1.0f) {                       /* PR #8 review: above 1.0 the scaled targets take scale^2 times their memory; a failed allocation is fatal */
        VkDeviceSize heap = 0;
        for (uint32_t i = 0; i < D.mp.memoryHeapCount; i++) if ((D.mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && D.mp.memoryHeaps[i].size > heap) heap = D.mp.memoryHeaps[i].size;
        printf("nvn_vk_scale: supersampling (scale above 1.0, at most %.1f): the screen-class targets take %.1f times their memory at 1.0 (the device's largest local heap: %llu MB; what they took is printed at exit); a GPU with little memory may stop at an allocation\n",
               (double)RS_MAX, (double)(rs_scale() * rs_scale()), (unsigned long long)(heap >> 20));
    }
    fflush(stdout);
}
static int frstat_cmp(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
/* Session 9: battle frames only (dispatches and more than 120 draws: the fight and the result screen's fighters); the first 30 are left out (their buffers were recorded
 * while the stage was still being set up). GPU ms = sum of the spans of the frame's command buffers (WT_VK_GPUTIME=1). */
/* [witchtime] TEST ONLY: WT_GPUTIMES=<file> (with WT_VK_GPUTIME=1): at exit a line per frame "<frame> <GPU ms>" (the spans of the
 * frame's command buffers), for wtbuild perf-bench (tools/wtbuild/src/perf_bench.rs) */
static void gputimes_dump(void) {
    const char *e = getenv("WT_GPUTIMES");
    if (!e || g_ts_on <= 0) return;
    FILE *f = fopen(e, "w");
    if (!f) return;
    for (int i = 0; i < FRSTAT_N && i <= g_cur_frame; i++) if (g_fr_gpu[i] > 0) fprintf(f, "%d %.3f\n", i, (double)g_fr_gpu[i]);
    fclose(f);
}
static void frstat_report(void) {
    gputimes_dump(); passwhy_report();
    static float g[FRSTAT_N], w[FRSTAT_N];
    int n = 0, seen = 0, slow = 0;
    double wsum = 0, gsum = 0;
    for (int f = 0; f < FRSTAT_N; f++) {
        if (!g_fr_fight[f] || seen++ < 30) continue;
        g[n] = g_fr_gpu[f]; w[n] = g_fr_wall[f]; wsum += w[n]; gsum += g[n]; if (w[n] > 33.4f) slow++; n++;
    }
    if (n < 100) return;
    qsort(g, (size_t)n, sizeof g[0], frstat_cmp); qsort(w, (size_t)n, sizeof w[0], frstat_cmp);
    printf("nvn_vk_gpu_fight: %d battle frames: GPU ms per frame median %.2f, p99 %.2f, max %.2f, mean %.2f%s | time between presents: median %.2f ms, p99 %.2f, max %.2f, %d frames over 33.4 ms | %.1f frames per second over the battle\n",
           n, (double)g[n / 2], (double)g[n * 99 / 100], (double)g[n - 1], gsum / n, g_ts_on > 0 ? "" : " (WT_VK_GPUTIME not set: no GPU times)",
           (double)w[n / 2], (double)w[n * 99 / 100], (double)w[n - 1], slow, wsum > 0 ? 1000.0 * n / wsum : 0.0);
    {   LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        printf("nvn_vk_first: %lld battle frames, %lld of them over 20 ms between presents | frames in which a pipeline was drawn for the first time: %lld (%lld pipelines: %lld linked at the draw from ready stage libraries, %lld compiled or waited for, %lld in a pass signature never seen; %.2f ms in all making them) | of those frames over 20 ms: %lld (%lld of them also made or read a texture at its use)\n",
               (long long)g_fu_fight_frames, (long long)g_fu_fight_slow, (long long)g_fu_frames, (long long)g_fu_total, (long long)g_fu_linked, (long long)g_fu_made, (long long)g_fu_newsig, (double)g_fu_tk * 1000.0 / (double)fq.QuadPart, (long long)g_fu_slow, (long long)g_fu_slow_tex);
    }
    if (g_pt_on > 0 && g_pt_frames) {             /* WT_VK_PASSTIME */
        double tot = 0, cmp = 0;
        for (int k = 0; k < g_pt_nkind; k++) { tot += g_pt_ns[k]; if (g_pt_kind[k].what == 1) cmp += g_pt_ns[k]; }
        printf("nvn_vk_pass: %lld frames with fighters, %.2f ms of GPU time per frame in marked segments; per kind (in the order of first use):\n", (long long)g_pt_frames, tot / 1e6 / (double)g_pt_frames);
        for (int k = 0; k < g_pt_nkind; k++) {
            PtKind *q = &g_pt_kind[k];
            char name[160];
            if (q->what == 1) snprintf(name, sizeof name, "compute program #%d", q->w);
            else if (q->what == 2) snprintf(name, sizeof name, "present blit to the window %dx%d (and what follows it)", q->w, q->h);
            else snprintf(name, sizeof name, "pass %dx%d, %d colour (format 0x%x)%s%s", q->w, q->h, q->ncol, q->cf, q->depth ? " + depth" : "", q->win ? ", WINDOW TEXTURE" : "");
            printf("nvn_vk_pass:   %6.3f ms per frame (%4.1f %%), %5.1f segments and %6.1f draws per frame: %s\n", g_pt_ns[k] / 1e6 / (double)g_pt_frames, tot > 0 ? 100.0 * g_pt_ns[k] / tot : 0.0, (double)g_pt_cnt[k] / (double)g_pt_frames, (double)g_pt_draws[k] / (double)g_pt_frames, name);
            printf("nvn_vk_pass:     longest segment %.3f ms", g_pt_maxns[k] / 1e6);
            if (g_pt_hbuf) printf("; in the %lld command buffers over %.0f ms: %.3f ms per such buffer", (long long)g_pt_hbuf, PT_HEAVY_MS, g_pt_hns[k] / 1e6 / (double)g_pt_hbuf);
            printf("\n");
        }
        printf("nvn_vk_pass: compute dispatches in all: %.3f ms per frame\n", cmp / 1e6 / (double)g_pt_frames);
    }
}
static void vkd_shutdown(void) {
    if (g_hostcount) printf("nvn_vk: completed indirect counts: %lld empty, %lld nonempty read without waiting\n", (long long)g_count_empty, (long long)g_count_direct);
    wd_stop();
    if (!R.ring) return;
    nvn_front_tex_prep_report();
    {   LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        double k = 1000.0 / (double)fq.QuadPart;
        printf("nvn_vk_tex: textures made ahead of their first use: %lld (%.0f MB, %.0f ms in all, at most %.1f ms after one present); made or read at their use: %lld times, %.0f ms (of them in fight frames: %lld, %.0f ms)\n",
               (long long)g_ta_n, (double)g_ta_bytes / 1048576.0, (double)g_ta_tk * k, (double)g_ta_max_tk * k, (long long)g_late_n, (double)g_late_tk * k, (long long)g_late_fight_n, (double)g_late_fight_tk * k);
    }
    frstat_report();
    if (g_rs_twoscale) printf("nvn_vk_scale: %lld passes had attachments of both scales (the scene's %.3f, the picture's %.3f): each drawn in the area all of them hold\n", (long long)g_rs_twoscale, (double)rs_render_scale(), (double)rs_scale());
    if (RS_ON && rs_ui_native()) printf("nvn_vk_scale: WT_VK_UI_NATIVE=1: the window's textures are kept at the game's size; passes with such a colour target and a SCALED depth target (drawn without depth): %lld\n", (long long)g_rs_mixed);
    if (RS_ON && g_rs_demoted) printf("nvn_vk_scale: %lld textures kept at the game's size: storage images and the depth levels made from them (g_rs_keep)\n", (long long)g_rs_demoted);      /* [witchtime] */
    if (RS_ON && g_rs_fine_draws) printf("nvn_vk_scale: %lld texture reads of the mist's draws given the scaled depth instead of the half-size one kept at the game's size (issue 126; WT_VK_MISTDEPTH=0 off)\n", (long long)g_rs_fine_draws);      /* [witchtime] */
    if (RS_ON && g_sf_draws) printf("nvn_vk_scale: %lld draws below 1.0 that store into kept images drawn again at the game's size (issue 147; WT_VK_STOREFULL=0 off)\n", (long long)g_sf_draws);      /* [witchtime] */
    if (RS_ON) printf("nvn_vk_scale: resolution scale %.3f: %lld images made scaled, %lld fragment stages translated in this run for it (%lld of them read the pixel position, %lld fetch texels by integer position), %lld uploads into and %lld read-backs from a scaled image, %lld copies / blits touching one\n",
                      (double)rs_scale(), (long long)g_rs_images, (long long)g_rs_stages, (long long)g_rs_fcs, (long long)g_rs_tf, (long long)g_rs_up, (long long)g_rs_down, (long long)g_rs_blits);
    if (RS_ON) printf("nvn_vk_scale: the scaled images made took %.0f MB of device memory in all\n", (double)g_rs_bytes / 1048576.0);      /* PR #8 review */
    if (g_rt16_images) printf("nvn_vk_rt16: %lld images made in 16 bits a colour (%.0f MB), %lld of them went back to 8 bits\n", (long long)g_rt16_images, (double)g_rt16_bytes / 1048576.0, (long long)g_rt16_demoted);      /* [witchtime] from Moon River #152 */
    if (g_rs_pre_queued) printf("nvn_vk_scale: scaled translations made ahead (for another scale or aspect ratio; WT_VK_RS_PREP=0 off): %lld made, %lld in the cache already, %lld not reached (of %lld fragment stages)\n",
                                (long long)g_rs_pre_made, (long long)g_rs_pre_had, (long long)(g_rs_pre_queued - g_rs_pre_made - g_rs_pre_had), (long long)g_rs_pre_queued);      /* [witchtime] */
    if (RS_ON && rs_scale() > 1.0f) printf("nvn_vk_scale: supersampling: %lld 2:1 reduction steps at the present (rs_reduce, PR #8), %lld presents without them (format cannot be blitted linearly)\n", (long long)g_rs_reduce_steps, (long long)g_rs_reduce_skipped);
    m4_stop();
    pcache_save();
    if (g_pcache) { vkDestroyPipelineCache(V.device, g_pcache, NULL); g_pcache = NULL; }
    cmd_wait_all();                                /* [witchtime] what is recorded and not submitted yet goes out while its images exist: MoltenVK encodes at
                                                    * the submit and read a destroyed image when the panel's shutdown submitted it later (a stop while loading) */
    R.done = ~0ull; nvn_front_done_moved(); garbage_collect();
    while (g_vtex_all) { VTex *vt = g_vtex_all; if (vt->t) vt->t->vk = NULL; vt_destroy(vt); }
    for (int i = 0; i < 1024; i++) for (Pipe *p = g_pipes[i], *n; p; p = n) { n = p->next; vkDestroyPipeline(V.device, p->p, NULL); if (p->p_fast) vkDestroyPipeline(V.device, p->p_fast, NULL); if (!p->libbed) { vkDestroyPipelineLayout(V.device, p->layout, NULL); vkDestroyDescriptorSetLayout(V.device, p->dl[0], NULL); vkDestroyDescriptorSetLayout(V.device, p->dl[1], NULL); } free(p); }
    for (int i = 0; i < 64; i++) for (Pipe *p = g_tpipes[i], *n; p; p = n) { n = p->next; vkDestroyPipeline(V.device, p->p, NULL); vkDestroyPipelineLayout(V.device, p->layout, NULL); vkDestroyDescriptorSetLayout(V.device, p->dl[0], NULL); vkDestroyDescriptorSetLayout(V.device, p->dl[1], NULL); free(p); }      /* [witchtime] tessellated pipelines */
    gpl_destroy();
    for (int i = 0; i < NSLOT; i++) for (int k = 0; k < 2; k++) if (g_sem[i][k]) { vkDestroySemaphore(V.device, g_sem[i][k], NULL); g_sem[i][k] = NULL; }
    for (int i = 0; i < 16; i++) if (g_sem_img[i]) { vkDestroySemaphore(V.device, g_sem_img[i], NULL); g_sem_img[i] = NULL; }
    fl_shutdown();
    fsr_shutdown();                                /* [witchtime] issue 118 (its images went with g_vtex_all) */
    hud_up_shutdown();                             /* [witchtime] HUD upscaler (its images went with g_vtex_all) */
    hdr_views(0);                                  /* [Recomps#1] finding 147: the HDR pass */
    if (g_hdr.pipe) vkDestroyPipeline(V.device, g_hdr.pipe, NULL);
    if (g_hdr.pl) { vkDestroyPipelineLayout(V.device, g_hdr.pl, NULL); vkDestroyDescriptorSetLayout(V.device, g_hdr.dl, NULL); vkDestroyDescriptorPool(V.device, g_hdr.dp, NULL); vkDestroySampler(V.device, g_hdr.smp, NULL); }
    if (g_hdr.vs) vkDestroyShaderModule(V.device, g_hdr.vs, NULL);
    if (g_hdr.fs) vkDestroyShaderModule(V.device, g_hdr.fs, NULL);
    g_hdr.pipe = NULL; g_hdr.pl = NULL; g_hdr.vs = g_hdr.fs = NULL;
    if (g_ovl.made) { vkDestroyImage(V.device, g_ovl.img, NULL); g_ovl.made = 0; }      /* the progress bar's image; its memory goes with the blocks */
    for (int i = 0; i < CB_N; i++) if (g_cb[i].buf) { vkDestroyBuffer(V.device, g_cb[i].buf, NULL); g_cb[i].buf = NULL; g_cb[i].state = 0; }
    for (int i = 0; i < CB_N; i++) if (g_cb[i].stg) { vkDestroyBuffer(V.device, g_cb[i].stg, NULL); g_cb[i].stg = NULL; g_cb[i].stg_cap = 0; }
    for (int i = 0; i < g_lr_nfree; i++) vkDestroyBuffer(V.device, g_lr_free[i].buf, NULL);
    g_lr_nfree = 0;
    for (int si = 0; si < NSLOT; si++) {
        for (int i = 0; i < g_cbrb_nev[si]; i++) { vkDestroyBuffer(V.device, g_cbrb_ev[si][i].buf, NULL); vmem_free(g_cbrb_ev[si][i].mem); }
        g_cbrb_nev[si] = 0;
    }
    for (int i = 0; i < g_cbrb_nfree; i++) { vkDestroyBuffer(V.device, g_cbrb_free[i].buf, NULL); vmem_free(g_cbrb_free[i].mem); }
    g_cbrb_nfree = 0;
    AcquireSRWLockExclusive(&g_cbrb_lock);
    g_cbrb_nranges = 0; g_cb_pub_hi = 0; g_gcp_pub_n = 0;
    ReleaseSRWLockExclusive(&g_cbrb_lock);
    if (g_cbrb_recorded || g_cbrb_syncs)
        printf("nvn_vk: compute read-backs (InvalidateMappedRange): %lld registered, %lld sync landings, %lld slot read-backs landed (%lld KB)\n",
               (long long)g_cbrb_reg_total, (long long)g_cbrb_syncs, (long long)g_cbrb_landed, (long long)(g_cbrb_bytes >> 10));
    for (int i = 0; g_vrc && i < VRC_N; i++) if (g_vrc[i].state == VR_KEPT) vrc_drop(&g_vrc[i]);      /* (no table before the first stream: a stop while loading) */
    vrc_collect();
    if (g_oq_queries || g_oq_reports || g_oq_lost)
        printf("nvn_vk: SAMPLES_PASSED: %lld queries, %lld reports, %lld lost, running total %llu\n",
               (long long)g_oq_queries, (long long)g_oq_reports, (long long)g_oq_lost, (unsigned long long)g_oq_run);
    if (g_oq_pool) { vkDestroyQueryPool(V.device, g_oq_pool, NULL); g_oq_pool = NULL; }
    g_cb_live = g_cb_pending = g_ncdisp = 0;
    for (int i = 0; i < g_warm_nvs; i++) { vkDestroyShaderModule(V.device, g_warm_vs[i]->mod, NULL); free(g_warm_vs[i]); }      /* [witchtime] warm_main's vertex stages */
    g_warm_nvs = 0;
    for (int i = 0; i < 4096; i++) for (VStage *v = g_vstage[i], *n; v; v = n) {
        n = v->next;
        if (v->cp) vkDestroyPipeline(V.device, v->cp, NULL);
        if (v->cl) { vkDestroyPipelineLayout(V.device, v->cl, NULL); vkDestroyDescriptorSetLayout(V.device, v->cdl[0], NULL); vkDestroyDescriptorSetLayout(V.device, v->cdl[1], NULL); }      /* [issue 368] also when the driver faulted making cp */
        if (v->mod) vkDestroyShaderModule(V.device, v->mod, NULL);
        free(v);
    }
    for (int i = 0; i < g_nsmp; i++) vkDestroySampler(V.device, g_smp[i].s, NULL);
    for (int i = 0; i < g_nsmp_old; i++) vkDestroySampler(V.device, g_smp_old[i], NULL);
    pcm_vk_free();
    rp_shutdown();
    vkDestroySampler(V.device, g_smp_default, NULL);
    for (int i = 0; i < UT_N; i++) if (g_ut[i].t) { vkDestroyDescriptorUpdateTemplate(V.device, g_ut[i].t, NULL); g_ut[i].t = VK_NULL_HANDLE; }      /* finding 145 */
    if (g_ts_pool) { vkDestroyQueryPool(V.device, g_ts_pool, NULL); g_ts_pool = NULL; g_ts_on = 0; }
    for (int i = 0; i < NSLOT; i++) {
        Slot *s = &R.slot[i];
        for (int k = 0; k < s->npool; k++) vkDestroyDescriptorPool(V.device, s->pool[k], NULL);
        for (unsigned k = 0; k < s->buf_count / BUFSET_PAGE; k++) vkDestroyDescriptorPool(V.device, s->buf_pool[k], NULL);
        s->buf_used = s->buf_count = s->buf_full = 0;
        vkDestroyFence(V.device, s->fence, NULL);
    }
    if (R.ring_dev) { vkDestroyBuffer(V.device, R.ring_dev, NULL); R.ring_dev = R.ring_gpu = VK_NULL_HANDLE; }
    vkDestroyBuffer(V.device, R.ring, NULL); vkDestroyBuffer(V.device, R.zero, NULL);
    if (R.wmbuf) { vkDestroyBuffer(V.device, R.wmbuf, NULL); vkFreeMemory(V.device, R.wm_devmem, NULL); R.wmbuf = VK_NULL_HANDLE; R.wm_devmem = VK_NULL_HANDLE; R.wm_map = NULL; }
    if (GE.ok > 0) { for (int i = 0; i < NSLOT; i++) vkDestroyBuffer(V.device, GE.req[i], NULL); vkDestroyPipeline(V.device, GE.pipe, NULL); vkDestroyPipelineLayout(V.device, GE.pl, NULL); vkDestroyDescriptorSetLayout(V.device, GE.dl, NULL); printf("nvn_vk: the stand-in for drawIndirectCount: %lld compute passes for %lld records, %lld draws it could not take\n", (long long)g_gce_flushes, (long long)g_gce_reqs, (long long)g_gce_splits); memset(&GE, 0, sizeof GE); }
    if (g_gcp_sbuf) { vkDestroyBuffer(V.device, g_gcp_sbuf, NULL); g_gcp_sbuf = NULL; }
    if (g_bc_buf) { vkDestroyBuffer(V.device, g_bc_buf, NULL); g_bc_buf = VK_NULL_HANDLE; g_bc_mem.map = NULL; }
    if (g_done_buf) { vkDestroyBuffer(V.device, g_done_buf, NULL); g_done_buf = VK_NULL_HANDLE; g_done_mem.map = NULL; }
    for (int b = 0; b < g_nblk; b++) if (g_blk[b]) { vkFreeMemory(V.device, g_blk[b]->mem, NULL); free(g_blk[b]); g_blk[b] = NULL; }
    R.ring = NULL;
    printf("nvn_vk: tessellated draws: %lld, with %lld pipelines\n", (long long)g_tess_draws, (long long)g_tess_pipes);
    printf("nvn_vk: compute buffers: %lld kept ones landed early for want of a slot (table of %d)\n", (long long)g_cb_evicted, CB_N);
    { extern unsigned tex_astc_hdr_blocks, tex_astc_bad_blocks; printf("tex_decode: ASTC blocks decoded on the CPU with HDR endpoints: %u; invalid (transparent black): %u\n", tex_astc_hdr_blocks, tex_astc_bad_blocks); }
    printf("nvn_vk: drawing part shut down: %lld images, %lld pipelines, %lld shader modules, %d samplers destroyed; %lld bytes of block space lost to fragmentation records\n", (long long)R.images, (long long)R.pipelines, (long long)R.modules, g_nsmp, (long long)g_mem_leak);
}
