/* Graphics entry points: hands out a host function for every NVN name the game asks for.
 * Device information, memory pools and buffers are here; everything else is in nvn_gl.c (OpenGL).
 * A name that neither implements is MISSING: it is announced when the game fetches it, and calling it stops the game with
 * the function's name (WT_NVN_MISSING=warn: report the call, answer 0 and go on, for exploration). The audit of all names
 * is plan\phases\G1_nvn_audit.md (python nvn_audit.py). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"

#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define RET(v) (c->x[0] = (uint64_t)(v))

static void log_call(Ctx *c) {
    if (hostfn_current_calls() <= 3)
        trace_printf("     nvn %s  x0=%llx x1=%llx x2=%llx x3=%llx  from=%llx\n", hostfn_current_name(),
                     (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
                     (unsigned long long)c->x[3], (unsigned long long)c->x[30] - 4);
}
/* An entry point with no implementation. */
static int missing_warn_only(void) {
    static int mode = -1;
    if (mode < 0) { const char *e = getenv("WT_NVN_MISSING"); mode = e && !strcmp(e, "warn"); }
    return mode;
}
static void nvn_generic(Ctx *c) {
    log_call(c);
    printf("nvn: MISSING function %s was called (x0=%llx x1=%llx x2=%llx x3=%llx)%c", hostfn_current_name(), (unsigned long long)c->x[0], (unsigned long long)c->x[1],
           (unsigned long long)c->x[2], (unsigned long long)c->x[3], 10);
    fflush(stdout);
    if (!missing_warn_only()) {
        printf("nvn: stopping: %s has no implementation (WT_NVN_MISSING=warn to continue with a zero answer)%c", hostfn_current_name(), 10);
        fflush(stdout);
        report_and_exit(6);
    }
    RET(0);
}
/* nvnDeviceGetInteger(device, pname, int *out): device capabilities.
 * [Recomps#1] 2026-10-17: the answers come from the player's own sdk. Its NVN code answers most pnames with a fixed
 * number; `wtbuild tables` (tools/wtbuild/src/tables.rs) reads those out of targets/exefs/sdk.elf into gen/nvn_devinfo.h (generated on the
 * player's PC, never published), and they are used first. This file only holds what the sdk does not answer with a
 * fixed number (it reads its live device object for them) plus, as documented fallback, the publicly sourced values of
 * the parameters the game asks for. Every other pname answers 0 and is counted (print_devinfo_summary, and a trace line
 * on its first query). Our main can ask for 35 pnames (its call sites with a constant pname); in every run so far it
 * asked for 26 (marked "asked"). Upstream's table (0x62 values "from an NVN device-info dump of a development unit",
 * indexed by the enum order of a non-public header) is no longer used (2026-10-16). Sources:
 *   HW   a Tegra X1 (Maxwell GM20B) property published in open source: deko3d (devkitPro, zlib licence) include/deko3d.h,
 *        or the yuzu-lineage emulators (GPL-3.0; Citron src/video_core/engines/maxwell_3d.cpp)
 *   SPEC a published API rule (Khronos Vulkan specification)
 *   RT   a property of this runtime, which is the NVN device here: the value only has to agree with how the runtime
 *        treats the object (the reason is given)
 *   OPEN not sourced yet (notes/release-audit.md section 5) */
#include "nvn_devinfo.h"                                /* gen/: nvn_devinfo_sdk[pname], -1 = no fixed answer in the sdk */
static const int g_devinfo[0x58] = {
    /* [witchtime] API version, when the sdk table has no answer (B3's sdk 13.3.2): Bayonetta 3 accepts major 55 and minor 12
     * or more ([game] 0x7100d176c8: cmp w8, #0x37 / cmp w8, #0xc, b.lt), the NVN its headers were built with */
    [0x00] = 55, [0x01] = 12,
    /* the sdk answers from its live device object: */
    [0x38] = 32,      /* asked. HW: stride alignment of a linear texture, DK_IMAGE_LINEAR_STRIDE_ALIGNMENT 32 */
    [0x3b] = 1,       /* asked. OPEN: one of the 16 feature queries the game folds into a bit mask (bit 4); 1 = supported (the
                         sdk returns !device[0x1ab1]); the game is tested with 1 */
    [0x18] = 0,       /* RT: shader scratch memory per warp, times the warps of the GPU: this runtime runs no guest shader code
                         and needs no scratch memory, so the game sizes none (a path no run has reached) */
    /* fixed answers in the sdk too (it wins); kept as the documented values: */
    [0x04] = 256,     /* asked. HW: constant (uniform) buffer alignment, DK_UNIFORM_BUF_ALIGNMENT 0x100 */
    [0x0a] = 16,      /* asked. HW: alignment of a counter report: 64-bit value + 64-bit timestamp (Citron Maxwell3D::StampQueryResult
                         writes both); RT: OP_COUNTER_REPORT / OP_REPORT_VALUE write those 16 bytes */
    [0x0d] = 4,       /* SPEC: indirect draw / dispatch data alignment, 32-bit words (vkCmdDrawIndirect: offset a multiple of 4) */
    [0x0f] = 32,      /* asked. HW: size of a texture descriptor, DkImageDescriptor 32 bytes; RT: entries are kept host-side, the pool's
                         memory is only reserved */
    [0x10] = 32,      /* asked. HW: size of a sampler descriptor, DkSamplerDescriptor 32 bytes; RT as 0x0f */
    [0x11] = 256,     /* asked. RT: texture descriptors the driver keeps for itself at the start of a pool; this runtime keeps none
                         (tpool_register accepts every id), so any count works: 256 */
    [0x12] = 256,     /* asked. RT: the same for sampler descriptors */
    [0x14] = 8,       /* asked. RT: alignment of command-buffer control memory, which this runtime only counts
                         (cmd_add_control_memory): 8 = a 64-bit word */
    [0x24] = 1 << 20, /* asked. HW: texture pool entries: the texture id is the low 20 bits of a handle (dkMakeImageHandle);
                         RT: resolve_handle splits handles the same way */
    [0x25] = 1 << 12, /* asked. HW: sampler pool entries: the sampler id is the 12 bits above it (dkMakeSamplerHandle) */
    [0x35] = 4,       /* SPEC: as 0x0d (the game asks for both when a buffer holds indirect data) */
};
static volatile LONG g_devinfo_queries[256];
static void nvn_get_integer(Ctx *c) {
    uint32_t pname = (uint32_t)A1;
    int value = pname < NVN_DEVINFO_SDK_COUNT && nvn_devinfo_sdk[pname] >= 0 ? nvn_devinfo_sdk[pname]
              : pname < sizeof g_devinfo / sizeof g_devinfo[0] ? g_devinfo[pname] : 0;
    if (pname < 256 && InterlockedIncrement(&g_devinfo_queries[pname]) == 1)
        trace_printf("     nvnDeviceGetInteger pname=0x%x -> %d  from=%llx\n", pname, value, (unsigned long long)c->x[30] - 4);
    if (A2) wr32(A2, (uint32_t)value);
}
void print_devinfo_summary(FILE *out) {
    fprintf(out, "\nnvnDeviceGetInteger parameters queried (pname:count):");
    for (int i = 0; i < 256; i++) if (g_devinfo_queries[i]) fprintf(out, " %x:%ld", i, (long)g_devinfo_queries[i]);
    fprintf(out, "\n");
}

/* ---- memory pools and buffers: the game supplies the memory, so mapping must work for real.
 * Guest objects are opaque; what each one refers to is kept in a side table keyed by address. */
typedef struct NvnObj { uint64_t key, memory, size, pool, offset, flags; struct NvnObj *next; } NvnObj;
/* [witchtime] 65536 chains, picked by the product's high bits (were 4096 by its low 12 bits, which only the key's own
 * bits 3..14 reach: 40,000 buffers that lie at a regular stride shared a few hundred chains, and nobj walked them) */
#define NOBJ_N 65536
#define NOBJ_HASH(key) ((unsigned)((uint32_t)(((key) >> 3) * 2654435761u) >> 16))
static NvnObj *g_objs[NOBJ_N];
static SRWLOCK g_objs_lock = SRWLOCK_INIT;
static NvnObj *g_objs_free;                                             /* [witchtime] dropped entries, reused (never freed: see nobj) */
/* [witchtime] Lookups take no lock: B3's main thread and three job threads ask for buffers' pools, flags and addresses all the
 * time (nvnBufferGetMemoryPool / nvnMemoryPoolGetFlags / nvnBufferGetAddress from 7100d0b7d0), thousands at once in the frame a
 * scene comes back after a pause (85-90 ms in Tokyo, the threads waiting for each other at this lock). An entry is published
 * with a release store at its chain's head; a dropped one is unlinked and kept for reuse, never freed, so a reader on a chain
 * never touches freed memory. A reader that misses (a reused entry led it to another chain) takes the locked path, which
 * looks again before it inserts. */
static NvnObj *nobj(uint64_t key) {
    unsigned h = NOBJ_HASH(key);
    int steps = 0;
    for (NvnObj *o = __atomic_load_n(&g_objs[h], __ATOMIC_ACQUIRE); o && steps < 256; o = __atomic_load_n(&o->next, __ATOMIC_ACQUIRE), steps++)      /* the bound: entries reused while this walks */
        if (__atomic_load_n(&o->key, __ATOMIC_RELAXED) == key) return o;
    AcquireSRWLockExclusive(&g_objs_lock);
    NvnObj *o = g_objs[h];
    while (o && o->key != key) o = o->next;
    if (!o) {
        if (g_objs_free) { o = g_objs_free; g_objs_free = o->next; } else o = malloc(sizeof *o);
        o->memory = o->size = o->pool = o->offset = o->flags = 0; o->next = g_objs[h];
        __atomic_store_n(&o->key, key, __ATOMIC_RELAXED);
        __atomic_store_n(&g_objs[h], o, __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_objs_lock);
    return o;
}
static void nobj_drop(uint64_t key) {                                   /* the object is finalized: forget what it referred to */
    unsigned h = NOBJ_HASH(key);
    AcquireSRWLockExclusive(&g_objs_lock);
    for (NvnObj **pp = &g_objs[h]; *pp; pp = &(*pp)->next)
        if ((*pp)->key == key) { NvnObj *o = *pp; __atomic_store_n(pp, o->next, __ATOMIC_RELEASE); o->next = g_objs_free; g_objs_free = o; break; }
    ReleaseSRWLockExclusive(&g_objs_lock);
}
/* [witchtime] issues 132, 133: the NVN buffer that holds a GPU address: the bound of an index buffer whose indices a compute
 * dispatch chooses (draw records written on the GPU). A locked walk over every object (tens of thousands, about 0.5 ms):
 * nvn_vk_draw.c keeps the answer and checks it with nvn_stub_buffer_still. 1 = found (*key: the buffer object). */
int nvn_stub_buffer_of(uint64_t addr, uint64_t *key, uint64_t *base, uint64_t *size) {
    NvnObj *best = NULL;
    AcquireSRWLockExclusive(&g_objs_lock);
    for (int h = 0; h < NOBJ_N; h++)
        for (NvnObj *o = g_objs[h]; o; o = o->next)
            if (o->pool && o->size && addr >= o->memory && addr - o->memory < o->size && (!best || o->size < best->size)) best = o;      /* a buffer names its pool; the smallest that holds the address */
    if (best) { *key = best->key; *base = best->memory; *size = best->size; }
    ReleaseSRWLockExclusive(&g_objs_lock);
    return best != NULL;
}
int nvn_stub_buffer_still(uint64_t key, uint64_t base, uint64_t size) {      /* the buffer object still exists with this range (lock-free, as nobj, never inserts) */
    unsigned h = NOBJ_HASH(key);
    int steps = 0;
    for (NvnObj *o = __atomic_load_n(&g_objs[h], __ATOMIC_ACQUIRE); o && steps < 256; o = __atomic_load_n(&o->next, __ATOMIC_ACQUIRE), steps++)
        if (__atomic_load_n(&o->key, __ATOMIC_RELAXED) == key) return o->pool && o->memory == base && o->size == size;
    return 0;
}
void nvn_label_set(uint64_t obj, const char *text);                    /* nvn_gl.c */
void nvn_label_drop(uint64_t obj);
void nvn_gl_memory_written(uint64_t addr, uint64_t size);
void nvn_gl_memory_invalidate(uint64_t addr, uint64_t size);
void nvn_gl_memory_drop(uint64_t addr, uint64_t size);
static uint64_t g_device;
static void builder_defaults(Ctx *c) { NvnObj *b = nobj(A0); b->memory = b->size = b->pool = b->offset = b->flags = 0; }      /* nvnMemoryPoolBuilderSetDefaults / nvnBufferBuilderSetDefaults */
static void builder_set_device(Ctx *c) { if (A1) g_device = A1; }      /* (builder, device): there is one device */
static void builder_get_device(Ctx *c) { RET(g_device); }
static void pool_builder_get_memory(Ctx *c) { RET(nobj(A0)->memory); }
static void pool_builder_get_size(Ctx *c) { RET(nobj(A0)->size); }
static void pool_builder_get_flags(Ctx *c) { RET(nobj(A0)->flags); }
static void pool_finalize(Ctx *c) { NvnObj *o = nobj(A0); if (o->memory && o->size) nvn_gl_memory_drop(o->memory, o->size); nvn_label_drop(A0); nobj_drop(A0); }
static void obj_set_label(Ctx *c) { nvn_label_set(A0, A1 ? (const char *)(uintptr_t)A1 : ""); }
/* FlushMappedRange(object, offset, size): the CPU wrote this range and the GPU must see it. Pool memory is ordinary host memory here,
 * so what has to be told is the backend, which keeps copies of textures. */
static void obj_flush_range(Ctx *c) { NvnObj *o = nobj(A0); if (o->memory) nvn_gl_memory_written(o->memory + A1, A2); }
/* InvalidateMappedRange(object, offset, size): the CPU is about to read what the GPU wrote into this range. */
static void obj_invalidate_range(Ctx *c) {
    NvnObj *o = nobj(A0);
    uint64_t off = A1, sz = A2;
    if (!o->memory || !sz) return;
    if (o->size) {
        if (off >= o->size) return;
        if (sz > o->size - off) sz = o->size - off;
    }
    nvn_gl_memory_invalidate(o->memory + off, sz);
}
static void buffer_builder_get_pool(Ctx *c) { RET(nobj(A0)->pool); }
static void buffer_builder_get_offset(Ctx *c) { RET(nobj(A0)->offset); }
static void buffer_builder_get_size(Ctx *c) { RET(nobj(A0)->size); }
static void buffer_get_pool(Ctx *c) { RET(nobj(A0)->pool); }
static void buffer_get_offset(Ctx *c) { RET(nobj(A0)->offset); }
static void buffer_finalize(Ctx *c) { NvnObj *o = nobj(A0); if (o->memory && o->size) nvn_gl_memory_drop(o->memory, o->size); nvn_label_drop(A0); nobj_drop(A0); }
static void obj_debug_id(Ctx *c) { RET(A0); }
static void pool_builder_storage(Ctx *c) { log_call(c); NvnObj *b = nobj(A0); b->memory = A1; b->size = A2; }   /* (builder, memory, size) */
static void pool_builder_flags(Ctx *c) { nobj(A0)->flags = A1; }                                               /* (builder, flags) */
void nvn_front_pool_made(uint64_t memory, uint64_t size);      /* nvn_gl.c: V1 session 6, a pool laid over the code section of a shader container announces the container */
static void pool_initialize(Ctx *c) { log_call(c); NvnObj *p = nobj(A0), *b = nobj(A1); p->memory = b->memory; p->size = b->size; p->flags = b->flags; nvn_front_pool_made((uint64_t)p->memory, (uint64_t)p->size); RET(1); }
static void pool_flags(Ctx *c) { RET(nobj(A0)->flags); }
/* nvnMemoryPoolMapVirtual(pool, numRequests, const NVNmappingRequest *requests) [sdk 0x41ec70]: takes the NVN lock and calls the
 * pool's method +0x60. Which class a pool is, is decided at nvnMemoryPoolInitialize by flag bit 9 (0x200, "virtual")
 * [0x41eae0 .. 0x41eb00 -> 0x41eda0]:
 *   ordinary pool (class [0xc13f30]): method +0x60 = [0x42acd0] = `return 0`: that is the whole function there.
 *   virtual pool (class [0xc13fc0]): [0x42b490] turns each 0x28-byte request {+0 physical pool, +8 offset in it, +0x10 offset in
 *     this pool, +0x18 size, +0x20 storage class} into an entry {nvmap handle of the physical pool (its method +0x50), class &
 *     ~0x100, both offsets and the size in pages of the device's page size} and gives them, at most (pool +0x50) at a time, to
 *     NvRmGpuAddressSpaceAllocationRemap: the GPU address range of the virtual pool then shows the physical pool's pages
 *     (a request without a pool unmaps). 1 when every batch succeeded.
 * NOT IMPLEMENTED for a virtual pool: here a pool is the game's own host memory and every texture reads its texels through one
 * contiguous pointer (nvn_gl.c Tex.mem); a virtual pool has no memory of its own (its builder must pass none [0x42b208]) and its
 * pages alias pages of other pools, which needs either operating-system aliasing of memory the game allocated (not possible
 * for memory that was not created as a section) or a page table consulted by every texture read / write-back in nvn_gl.c.
 * So the name stays without a handler (MISSING: a call stops with the function's name), also for ordinary pools, where the
 * answer would be 0. */
/* For nvn_gl.c: where a memory pool's storage is. */
int nvn_pool_range(uint64_t pool, uint64_t *mem, uint64_t *size) {
    NvnObj *p = nobj(pool);
    *mem = p->memory; *size = p->size;
    return p->memory != 0;
}
static void pool_map(Ctx *c) { log_call(c); RET(nobj(A0)->memory); }
static void pool_size(Ctx *c) { log_call(c); RET(nobj(A0)->size); }
static void buffer_builder_storage(Ctx *c) {                         /* (builder, pool, offset, size) */
    log_call(c);
    NvnObj *b = nobj(A0);
    b->pool = A1; b->offset = A2; b->size = c->x[3];
}
static void buffer_initialize(Ctx *c) {                              /* (buffer, builder) */
    log_call(c);
    NvnObj *buf = nobj(A0), *b = nobj(A1);
    buf->memory = nobj(b->pool)->memory + b->offset;
    buf->size = b->size; buf->pool = b->pool; buf->offset = b->offset;
    RET(1);
}
static void buffer_map(Ctx *c) { log_call(c); RET(nobj(A0)->memory); }
static void buffer_address(Ctx *c) { log_call(c); RET(nobj(A0)->memory); }   /* GPU address: the same value for now */
static void buffer_size(Ctx *c) { log_call(c); RET(nobj(A0)->size); }

ImportFn nvn_gl_pick(const char *name);     /* nvn_gl.c: the OpenGL backend */
static ImportFn pick(const char *name);
static void nvn_get_proc(Ctx *c) {                                   /* (device, const char *name) */
    const char *name = (const char *)(uintptr_t)A1;
    RET(hostfn_address(name, pick(name)));
}
static void nvn_bootstrap(Ctx *c) {                                  /* nvnBootstrapLoader(const char *name) */
    const char *name = (const char *)(uintptr_t)A0;
    RET(hostfn_address(name, pick(name)));
}

static ImportFn pick(const char *name) {
    size_t n = strlen(name);
    if (strcmp(name, "nvnDeviceGetProcAddress") == 0) return nvn_get_proc;
    if (strcmp(name, "nvnDeviceGetInteger") == 0) return nvn_get_integer;
    static const struct { const char *name; ImportFn fn; } special[] = {
        {"nvnMemoryPoolBuilderSetStorage", pool_builder_storage}, {"nvnMemoryPoolInitialize", pool_initialize},
        {"nvnMemoryPoolMap", pool_map}, {"nvnMemoryPoolGetSize", pool_size},
        {"nvnBufferBuilderSetStorage", buffer_builder_storage}, {"nvnBufferInitialize", buffer_initialize},
        {"nvnBufferMap", buffer_map}, {"nvnBufferGetAddress", buffer_address}, {"nvnBufferGetSize", buffer_size},
        {"nvnMemoryPoolGetBufferAddress", pool_map},         /* GPU address of the pool: same as its memory for now */
        {"nvnMemoryPoolBuilderSetFlags", pool_builder_flags}, {"nvnMemoryPoolGetFlags", pool_flags},
        {"nvnMemoryPoolBuilderSetDefaults", builder_defaults}, {"nvnMemoryPoolBuilderSetDevice", builder_set_device}, {"nvnMemoryPoolBuilderGetDevice", builder_get_device},
        {"nvnMemoryPoolBuilderGetMemory", pool_builder_get_memory}, {"nvnMemoryPoolBuilderGetSize", pool_builder_get_size}, {"nvnMemoryPoolBuilderGetFlags", pool_builder_get_flags},
        {"nvnMemoryPoolFinalize", pool_finalize}, {"nvnMemoryPoolSetDebugLabel", obj_set_label}, {"nvnMemoryPoolFlushMappedRange", obj_flush_range}, {"nvnMemoryPoolInvalidateMappedRange", obj_invalidate_range},
        {"nvnBufferBuilderSetDefaults", builder_defaults}, {"nvnBufferBuilderSetDevice", builder_set_device}, {"nvnBufferBuilderGetDevice", builder_get_device},
        {"nvnBufferBuilderGetMemoryPool", buffer_builder_get_pool}, {"nvnBufferBuilderGetMemoryOffset", buffer_builder_get_offset}, {"nvnBufferBuilderGetSize", buffer_builder_get_size},
        {"nvnBufferGetMemoryPool", buffer_get_pool}, {"nvnBufferGetMemoryOffset", buffer_get_offset}, {"nvnBufferFinalize", buffer_finalize},
        {"nvnBufferSetDebugLabel", obj_set_label}, {"nvnBufferFlushMappedRange", obj_flush_range}, {"nvnBufferInvalidateMappedRange", obj_invalidate_range}, {"nvnBufferGetDebugID", obj_debug_id},
    };
    for (size_t i = 0; i < sizeof special / sizeof special[0]; i++)
        if (strcmp(name, special[i].name) == 0) return special[i].fn;
    ImportFn gl = nvn_gl_pick(name);
    if (gl) return gl;
    (void)n;
    printf("nvn: MISSING at fetch: the game obtained %s, which has no implementation (calling it stops the game)%c", name, 10);
    fflush(stdout);
    return nvn_generic;
}

static void keep(Ctx *c) { (void)c; }
static const ImportDef nvn_imports[] = {
    {"nvnBootstrapLoader", nvn_bootstrap},
    {"_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", keep},
    {"_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", keep},
    {"_ZN2nv18InitializeGraphicsEPvm", keep},
};

void register_nvn_imports(void) {
    register_imports(nvn_imports, (int)(sizeof nvn_imports / sizeof nvn_imports[0]));
}
