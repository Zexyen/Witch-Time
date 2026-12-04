/* [witchtime] Android: main's own AArch64 code runs as it is, in place, instead of the C lifted from it (no 409-file
 * compile on the player's PC). The idea is nxnative's (github.com/seedds/nxnative: Switch games on Apple chips behind an
 * NSO rewriter); Android's kernel keeps x18 and has no say on svc-free code, so far less is rewritten here.
 *
 * What changes in the image (wt_native_init, after the relocations):
 *   - `mrs xN, tpidr_el0` (206 sites): bionic owns tpidr_el0; the site jumps to a stub that reads Ctx.tpidr.
 *   - exclusive loads and stores get acquire / release ordering (LDXR -> LDAXR, STXR -> STLXR: bit 15), as the lifted
 *     build's seq_cst accesses have (runtime.h DEF_ORD): the game ran on a Cortex-A57 without it.
 *   - the port's own edits (wt_native_patch, from the game's table file: game_tbl.c): words, calls that go to a host
 *     override (h_*), and instructions with a handler that runs in their place or before them.
 *   - calls out of main (imports, run-time host functions) land in thunks that enter the runtime.
 * Everything else of the runtime is as with lifted code: the registers are handed over in the same Ctx.
 *
 * Host <-> guest
 *   wt_nat_call(c, addr): host -> guest. Its host stack frame (NatFrame) is what TLS_SLOT_APP of bionic points to while
 *     the guest runs: the Ctx, the host's x18, "in guest", and where to continue when a host function returns elsewhere
 *     than to its caller (a landing pad: wt_native_resume). Fibers and a longjmp over host frames need nothing more:
 *     the frame is on the fiber's own host stack, and every return into the guest names its frame again.
 *   wt_nat_gate: guest -> host at a call (x16 = the address called, or a patch index). x0..x30, sp, q0..q15 to the Ctx,
 *     the host's stack and x18, call_indirect / the patch's function, and back.
 *   wt_nat_hook: guest -> host in the middle of a function: every register and the flags, both ways.
 *   x18: the game uses it as a temporary; Android's own libraries keep their shadow call stack in it. It is the host's
 *     whenever host code runs, a signal handler included (wt_nat_sig, installed below sigaction's own chain).
 *
 * shortcut: an exception or longjmp that leaves the innermost wt_nat_call (through a host callback) is not unwound; the
 * walk ends there, as it does at a host callback in the lifted build.
 * The SDK image's functions run in place too (sdk_patch below). */
#if defined(__ANDROID__) && defined(__aarch64__)
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include "runtime.h"
#include "hostrt.h"
#include "sdklift.h"
#include "native.h"

__attribute__((weak)) extern const WtNatPatch wt_native_patch[];
__attribute__((weak)) extern const int wt_native_patch_count;
__attribute__((weak)) extern const unsigned long long wt_native_text;     /* size of main's text */

_Static_assert(offsetof(Ctx, v) == 256 && offsetof(Ctx, N) == 768 && offsetof(Ctx, V) == 780 && offsetof(Ctx, tpidr) == 784, "the offsets the assembly below uses");

/* TLS_SLOT_APP (bionic: slot 2, "available for use by apps" since Android 10) */
#define SLOT 16
typedef struct { Ctx *c; uint64_t x18, in_guest, pc, prev; uint64_t x[12], d[8]; uint64_t pad; } NatFrame;
_Static_assert(sizeof(NatFrame) == 208 && offsetof(NatFrame, x) == 40 && offsetof(NatFrame, d) == 136, "the offsets the assembly below uses");

static int g_on;
int wt_native_on(void) { return g_on; }
static NatFrame *frame(void) { return ((NatFrame **)__builtin_thread_pointer())[SLOT / 8]; }
void wt_native_resume(uint64_t pc) { frame()->pc = pc; }

void wt_nat_gate(void);
void wt_nat_hook(void);
void wt_nat_sig(int, siginfo_t *, void *);

void wt_nat_call(Ctx *c, uint64_t addr);
/* call_indirect's part: 0 = not native, or not an instruction of main's text */
static void sdk_patch(void);
static void selftest(void);
static int g_sdk_done;
static uint64_t g_sdk_text;                /* size of the SDK image's text once it runs in place */
static ImportFn g_cut[1024];               /* host handlers of SDK functions the SDK's own code calls */
static int g_ncut;
int wt_native_enter(Ctx *c, uint64_t addr) {
    if (!g_on || (addr & 3)) return 0;
    if (!g_sdk_done) { sdk_patch(); selftest(); }      /* before the first guest instruction: every handler is registered by then */
    if (addr - GUEST_BASE >= wt_native_text && addr - SDK_BASE >= g_sdk_text) return 0;
    wt_nat_call(c, addr);
    return 1;
}
void wt_nat_dispatch(Ctx *c, uint64_t a) {
    if (a >> 32) call_indirect(c, a);
    else if (a >> 31) g_cut[a & 0x7fffffff](c);
    else wt_native_patch[a].fn(c, &wt_native_patch[a]);
}
uint64_t wt_nat_hook_c(Ctx *c, uint64_t k) { return wt_native_patch[k].fn(c, &wt_native_patch[k]); }

__asm__(
".text\n.p2align 2\n"
/* ---- void wt_nat_call(Ctx *c, uint64_t addr) */
".globl wt_nat_call\n.type wt_nat_call,%function\nwt_nat_call:\n"
"  sub sp, sp, #208\n"
"  stp x19, x20, [sp, #40]\n  stp x21, x22, [sp, #56]\n  stp x23, x24, [sp, #72]\n  stp x25, x26, [sp, #88]\n"
"  stp x27, x28, [sp, #104]\n  stp x29, x30, [sp, #120]\n"
"  stp d8, d9, [sp, #136]\n  stp d10, d11, [sp, #152]\n  stp d12, d13, [sp, #168]\n  stp d14, d15, [sp, #184]\n"
"  mrs x9, tpidr_el0\n  ldr x10, [x9, #16]\n  str x10, [sp, #32]\n"
"  str x0, [sp, #0]\n  str x18, [sp, #8]\n  mov w10, #1\n  str x10, [sp, #16]\n  str xzr, [sp, #24]\n"
"  mov x10, sp\n  str x10, [x9, #16]\n"
"  mov x16, x1\n  mov x17, x0\n"
"  ldp q0, q1, [x17, #256]\n  ldp q2, q3, [x17, #288]\n  ldp q4, q5, [x17, #320]\n  ldp q6, q7, [x17, #352]\n"
/* d8-d15 are the guest's as x19-x28 are, in and out: the host code of a hook has others in the registers, and a gate nested
 * in an earlier guest call left that callee's in the Ctx, which the outer gate would hand back (the main loop's s8 = 1.0,
 * the step of a menu's frame, came back as another number: menus at twice the speed) */
"  ldp q8, q9, [x17, #384]\n  ldp q10, q11, [x17, #416]\n  ldp q12, q13, [x17, #448]\n  ldp q14, q15, [x17, #480]\n"
"  ldr x9, [x17, #248]\n  mov sp, x9\n"
"  ldp x0, x1, [x17, #0]\n  ldp x2, x3, [x17, #16]\n  ldp x4, x5, [x17, #32]\n  ldp x6, x7, [x17, #48]\n"
"  ldp x8, x9, [x17, #64]\n  ldp x10, x11, [x17, #80]\n  ldp x12, x13, [x17, #96]\n  ldp x14, x15, [x17, #112]\n"
"  ldp x19, x20, [x17, #152]\n  ldp x21, x22, [x17, #168]\n  ldp x23, x24, [x17, #184]\n  ldp x25, x26, [x17, #200]\n"
"  ldp x27, x28, [x17, #216]\n  ldr x29, [x17, #232]\n"
"  blr x16\n"
"  mrs x16, tpidr_el0\n  ldr x16, [x16, #16]\n  ldr x17, [x16]\n"
"  stp x0, x1, [x17, #0]\n  stp x2, x3, [x17, #16]\n  stp x4, x5, [x17, #32]\n  stp x6, x7, [x17, #48]\n"
"  stp x8, x9, [x17, #64]\n  stp x10, x11, [x17, #80]\n  stp x12, x13, [x17, #96]\n  stp x14, x15, [x17, #112]\n"
"  stp x18, x19, [x17, #144]\n  stp x20, x21, [x17, #160]\n  stp x22, x23, [x17, #176]\n  stp x24, x25, [x17, #192]\n"
"  stp x26, x27, [x17, #208]\n  stp x28, x29, [x17, #224]\n"
"  mov x0, sp\n  str x0, [x17, #248]\n"
"  stp q0, q1, [x17, #256]\n  stp q2, q3, [x17, #288]\n  stp q4, q5, [x17, #320]\n  stp q6, q7, [x17, #352]\n"
"  stp q8, q9, [x17, #384]\n  stp q10, q11, [x17, #416]\n  stp q12, q13, [x17, #448]\n  stp q14, q15, [x17, #480]\n"
"  ldr x18, [x16, #8]\n  mov sp, x16\n  str xzr, [sp, #16]\n"
"  mrs x9, tpidr_el0\n  ldr x10, [sp, #32]\n  str x10, [x9, #16]\n"
"  ldp x19, x20, [sp, #40]\n  ldp x21, x22, [sp, #56]\n  ldp x23, x24, [sp, #72]\n  ldp x25, x26, [sp, #88]\n"
"  ldp x27, x28, [sp, #104]\n  ldp x29, x30, [sp, #120]\n"
"  ldp d8, d9, [sp, #136]\n  ldp d10, d11, [sp, #152]\n  ldp d12, d13, [sp, #168]\n  ldp d14, d15, [sp, #184]\n"
"  add sp, sp, #208\n  ret\n"
/* ---- guest -> host at a call: x16 = address or patch index, x17 free, x30 = where the guest continues */
".globl wt_nat_gate\n.type wt_nat_gate,%function\nwt_nat_gate:\n"
"  mrs x17, tpidr_el0\n  ldr x17, [x17, #16]\n"
"  str x0, [x17, #24]\n  ldr x0, [x17]\n"
"  stp x1, x2, [x0, #8]\n  stp x3, x4, [x0, #24]\n  stp x5, x6, [x0, #40]\n  stp x7, x8, [x0, #56]\n"
"  stp x9, x10, [x0, #72]\n  stp x11, x12, [x0, #88]\n  stp x13, x14, [x0, #104]\n  str x15, [x0, #120]\n"
"  stp x18, x19, [x0, #144]\n  stp x20, x21, [x0, #160]\n  stp x22, x23, [x0, #176]\n  stp x24, x25, [x0, #192]\n"
"  stp x26, x27, [x0, #208]\n  stp x28, x29, [x0, #224]\n  str x30, [x0, #240]\n"
"  mov x1, sp\n  str x1, [x0, #248]\n"
"  ldr x1, [x17, #24]\n  str x1, [x0]\n"
"  stp q0, q1, [x0, #256]\n  stp q2, q3, [x0, #288]\n  stp q4, q5, [x0, #320]\n  stp q6, q7, [x0, #352]\n"
"  stp q8, q9, [x0, #384]\n  stp q10, q11, [x0, #416]\n  stp q12, q13, [x0, #448]\n  stp q14, q15, [x0, #480]\n"
"  mov x19, x17\n  mov x20, x30\n  mov x21, x0\n"
"  ldr x18, [x19, #8]\n  str xzr, [x19, #16]\n  str xzr, [x19, #24]\n  mov sp, x19\n"
"  mov x1, x16\n  bl wt_nat_dispatch\n"
"  mrs x9, tpidr_el0\n  str x19, [x9, #16]\n  str x18, [x19, #8]\n  mov w9, #1\n  str x9, [x19, #16]\n"
"  ldr x16, [x19, #24]\n  cmp x16, #0\n  csel x16, x20, x16, eq\n"
"  mov x17, x21\n"
"  ldp q0, q1, [x17, #256]\n  ldp q2, q3, [x17, #288]\n  ldp q4, q5, [x17, #320]\n  ldp q6, q7, [x17, #352]\n"
"  ldp q8, q9, [x17, #384]\n  ldp q10, q11, [x17, #416]\n  ldp q12, q13, [x17, #448]\n  ldp q14, q15, [x17, #480]\n"
"  ldr x9, [x17, #248]\n  mov sp, x9\n"
"  ldp x0, x1, [x17, #0]\n  ldp x2, x3, [x17, #16]\n  ldp x4, x5, [x17, #32]\n  ldp x6, x7, [x17, #48]\n"
"  ldp x8, x9, [x17, #64]\n  ldp x10, x11, [x17, #80]\n  ldp x12, x13, [x17, #96]\n  ldp x14, x15, [x17, #112]\n"
"  ldp x19, x20, [x17, #152]\n  ldp x21, x22, [x17, #168]\n  ldp x23, x24, [x17, #184]\n  ldp x25, x26, [x17, #200]\n"
"  ldp x27, x28, [x17, #216]\n  ldp x29, x30, [x17, #232]\n"
"  br x16\n"
/* ---- guest -> host in the middle of a function, from a site's stub: x16 = patch index, x30 = the stub, and the
 * site's x16, x17, x30 at [sp], [sp+8], [sp+16] of a 32-byte push. Returns to the stub with x16 = the hook's value
 * (0: go on, else the site's other exit) and the three at [sp] again, of the stack pointer the hook left. */
".globl wt_nat_hook\n.type wt_nat_hook,%function\nwt_nat_hook:\n"
"  mrs x17, tpidr_el0\n  ldr x17, [x17, #16]\n"
"  str x0, [x17, #24]\n  ldr x0, [x17]\n"
"  stp x1, x2, [x0, #8]\n  stp x3, x4, [x0, #24]\n  stp x5, x6, [x0, #40]\n  stp x7, x8, [x0, #56]\n"
"  stp x9, x10, [x0, #72]\n  stp x11, x12, [x0, #88]\n  stp x13, x14, [x0, #104]\n  str x15, [x0, #120]\n"
"  ldp x1, x2, [sp]\n  stp x1, x2, [x0, #128]\n"
"  stp x18, x19, [x0, #144]\n  stp x20, x21, [x0, #160]\n  stp x22, x23, [x0, #176]\n  stp x24, x25, [x0, #192]\n"
"  stp x26, x27, [x0, #208]\n  stp x28, x29, [x0, #224]\n"
"  ldr x1, [sp, #16]\n  str x1, [x0, #240]\n"
"  add x1, sp, #32\n  str x1, [x0, #248]\n"
"  ldr x1, [x17, #24]\n  str x1, [x0]\n"
"  stp q0, q1, [x0, #256]\n  stp q2, q3, [x0, #288]\n  stp q4, q5, [x0, #320]\n  stp q6, q7, [x0, #352]\n"
"  stp q8, q9, [x0, #384]\n  stp q10, q11, [x0, #416]\n  stp q12, q13, [x0, #448]\n  stp q14, q15, [x0, #480]\n"
"  stp q16, q17, [x0, #512]\n  stp q18, q19, [x0, #544]\n  stp q20, q21, [x0, #576]\n  stp q22, q23, [x0, #608]\n"
"  stp q24, q25, [x0, #640]\n  stp q26, q27, [x0, #672]\n  stp q28, q29, [x0, #704]\n  stp q30, q31, [x0, #736]\n"
"  mrs x1, nzcv\n  lsr w2, w1, #31\n  ubfx w3, w1, #30, #1\n  str w2, [x0, #768]\n  str w3, [x0, #772]\n"
"  ubfx w2, w1, #29, #1\n  ubfx w3, w1, #28, #1\n  str w2, [x0, #776]\n  str w3, [x0, #780]\n"
"  mov x19, x17\n  mov x20, x30\n  mov x21, x0\n"
"  ldr x18, [x19, #8]\n  str xzr, [x19, #16]\n  mov sp, x19\n"
"  mov x1, x16\n  bl wt_nat_hook_c\n"
"  mov x16, x0\n"
"  mrs x9, tpidr_el0\n  str x19, [x9, #16]\n  str x18, [x19, #8]\n  mov w9, #1\n  str x9, [x19, #16]\n"
"  mov x17, x21\n  mov x30, x20\n"
"  ldr w1, [x17, #768]\n  ldr w2, [x17, #772]\n  ldr w3, [x17, #776]\n  ldr w4, [x17, #780]\n"
"  lsl w1, w1, #31\n  orr w1, w1, w2, lsl #30\n  orr w1, w1, w3, lsl #29\n  orr w1, w1, w4, lsl #28\n  msr nzcv, x1\n"
"  ldr x1, [x17, #248]\n  sub x1, x1, #32\n  mov sp, x1\n"
"  ldp x1, x2, [x17, #128]\n  stp x1, x2, [sp]\n  ldr x1, [x17, #240]\n  str x1, [sp, #16]\n"
"  ldp q0, q1, [x17, #256]\n  ldp q2, q3, [x17, #288]\n  ldp q4, q5, [x17, #320]\n  ldp q6, q7, [x17, #352]\n"
"  ldp q8, q9, [x17, #384]\n  ldp q10, q11, [x17, #416]\n  ldp q12, q13, [x17, #448]\n  ldp q14, q15, [x17, #480]\n"
"  ldp q16, q17, [x17, #512]\n  ldp q18, q19, [x17, #544]\n  ldp q20, q21, [x17, #576]\n  ldp q22, q23, [x17, #608]\n"
"  ldp q24, q25, [x17, #640]\n  ldp q26, q27, [x17, #672]\n  ldp q28, q29, [x17, #704]\n  ldp q30, q31, [x17, #736]\n"
"  ldp x0, x1, [x17, #0]\n  ldp x2, x3, [x17, #16]\n  ldp x4, x5, [x17, #32]\n  ldp x6, x7, [x17, #48]\n"
"  ldp x8, x9, [x17, #64]\n  ldp x10, x11, [x17, #80]\n  ldp x12, x13, [x17, #96]\n  ldp x14, x15, [x17, #112]\n"
"  ldr x18, [x17, #144]\n"
"  ldp x19, x20, [x17, #152]\n  ldp x21, x22, [x17, #168]\n  ldp x23, x24, [x17, #184]\n  ldp x25, x26, [x17, #200]\n"
"  ldp x27, x28, [x17, #216]\n  ldr x29, [x17, #232]\n"
"  ret\n"
/* ---- the self-test's guest function (selftest below): x1 = setjmp, x2 = longjmp as main calls them. setjmp, then a
 * callee-saved register changed and longjmp(7): returns x0 = 7 and x1 = the register as it was at setjmp */
".globl wt_nat_selftest_code\n.type wt_nat_selftest_code,%function\nwt_nat_selftest_code:\n"
"  stp x29, x30, [sp, #-0x180]!\n  stp x19, x20, [sp, #16]\n  stp x21, x22, [sp, #32]\n"
"  mov x20, x1\n  mov x21, x2\n  mov x19, #0x1111\n"
"  add x0, sp, #48\n  blr x20\n  cbnz w0, 2f\n"
"  mov x19, #0x2222\n  add x0, sp, #48\n  mov w1, #7\n  blr x21\n  brk #1\n"
"2: mov x1, x19\n  ldp x19, x20, [sp, #16]\n  ldp x21, x22, [sp, #32]\n  ldp x29, x30, [sp], #0x180\n  ret\n"
/* ---- a signal that interrupted guest code: the host's x18 first, and "in host" for the handler's time */
".globl wt_nat_sig\n.type wt_nat_sig,%function\nwt_nat_sig:\n"
"  mrs x16, tpidr_el0\n  ldr x16, [x16, #16]\n  cbz x16, 1f\n"
"  ldr x17, [x16, #16]\n  cbz x17, 1f\n"
"  ldr x18, [x16, #8]\n"
"  stp x29, x30, [sp, #-32]!\n  str x19, [sp, #16]\n  mov x19, x16\n"
"  str xzr, [x19, #16]\n"
"  bl wt_nat_sig_c\n"
"  mov w9, #1\n  str x9, [x19, #16]\n"
"  ldr x19, [sp, #16]\n  ldp x29, x30, [sp], #32\n  ret\n"
"1: b wt_nat_sig_c\n"
);

/* ---------------------------------------------------------------- signals */
typedef struct { void *handler; unsigned long flags; void *restorer; unsigned long mask; } KSigaction;
static KSigaction g_old[65];

void wt_nat_sig_c(int sig, siginfo_t *si, void *ucv) {
    KSigaction *o = &g_old[sig];
    if (o->handler == (void *)SIG_IGN) return;
    if (o->handler == (void *)SIG_DFL) {                 /* the instruction faults again, without us */
        syscall(__NR_rt_sigaction, sig, o, NULL, 8);
        return;
    }
    void *h = o->handler;
    if (o->flags & SA_RESETHAND) o->handler = (void *)SIG_DFL;
    if (o->flags & SA_SIGINFO) ((void (*)(int, siginfo_t *, void *))h)(sig, si, ucv);
    else ((void (*)(int))h)(sig);
}

/* Below bionic's sigaction (and ART's chain behind it, both compiled with the shadow call stack): the kernel calls
 * wt_nat_sig, which hands on to what was installed. Call again after a sigaction() that reached the kernel. */
static void sig_install(void) {
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGUSR1, SIGUSR2, 35 /* debuggerd's dump */ };
    for (unsigned i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
        KSigaction cur, sa;
        if (syscall(__NR_rt_sigaction, sigs[i], NULL, &cur, 8) || cur.handler == (void *)wt_nat_sig) continue;
        g_old[sigs[i]] = cur;
        sa = cur;
        sa.handler = (void *)wt_nat_sig;
        sa.flags = (cur.flags | SA_SIGINFO) & ~(unsigned long)SA_RESETHAND;
        syscall(__NR_rt_sigaction, sigs[i], &sa, NULL, 8);
    }
}

/* ---------------------------------------------------------------- the image */
#define NAT_AREA 0x7105b00000ULL          /* stubs: after main's image and the Options page, in reach of a B from the text */
static uint32_t *g_area, *g_at, *g_end, *g_tramp_gate, *g_tramp_hook;

static void die(const char *what, uint64_t a) {
    printf("\nnative: %s (%llx)\n", what, (unsigned long long)a);
    fflush(stdout);
    report_and_exit(3);
}
static uint32_t br(uint32_t op, const uint32_t *from, uint64_t to) {       /* B (0x14000000) / BL (0x94000000) */
    int64_t d = (int64_t)(to - (uint64_t)(uintptr_t)from);
    if (d & 3 || d < -(1 << 27) || d >= (1 << 27)) die("a branch does not reach its stub", (uint64_t)(uintptr_t)from);
    return op | ((uint32_t)(d >> 2) & 0x3ffffff);
}
static uint32_t *tramp(void (*to)(void)) {                /* ldr x17, .+8; br x17; .quad to */
    uint32_t *p = g_at;
    p[0] = 0x58000051; p[1] = 0xd61f0220;
    memcpy(p + 2, &to, 8);
    g_at += 4;
    return p;
}
static void index_to_x16(uint32_t k) {
    *g_at++ = 0x52800010 | (k & 0xffff) << 5;             /* movz w16, #lo */
    *g_at++ = 0x72a00010 | (k >> 16) << 5;                /* movk w16, #hi, lsl #16 */
}

/* mrs xN, tpidr_el0 / tpidrro_el0 at site: a jump to mrs xN, tpidr_el0; ldr xN, [xN, #SLOT]; ldr xN, [xN]; ldr xN, [xN, #tpidr] */
static void tpidr_stub(uint32_t *site, uint32_t r) {
    uint32_t *s = g_at;
    *g_at++ = 0xd53bd040 | r;
    *g_at++ = 0xf9400000 | (SLOT / 8) << 10 | r << 5 | r;
    *g_at++ = 0xf9400000 | r << 5 | r;
    *g_at++ = 0xf9400000 | (uint32_t)(offsetof(Ctx, tpidr) / 8) << 10 | r << 5 | r;
    *g_at = br(0x14000000, g_at, (uint64_t)(uintptr_t)site + 4); g_at++;
    *site = br(0x14000000, site, (uint64_t)(uintptr_t)s);
}
static int excl(uint32_t w) {                             /* LDXR / STXR / LDXP / STXP (o2 = 0), not CASP (Rt2 = 31 with o1 = 1) */
    return (w & 0x3f808000) == 0x08000000 && !((w & 0x00200000) && (w & 0x7c00) == 0x7c00);
}

/* ---------------------------------------------------------------- the SDK image
 * The functions of the player's sdk the port uses (lifter/sdklift_roots.txt) run in place as main does, where the
 * other systems run C lifted from them. What tools/wtbuild/src/sdklift.rs decides per call when it lifts is decided
 * here per function: one with a host handler that is not a root has its first instruction replaced by a jump to the
 * handler (a "cut"); the functions the SDK imports (malloc and the like) are the game's own. Nothing else of the SDK is
 * meant to run: its system calls and writes of the thread pointer are made traps. */
static const char g_roots[] = {
#embed "../lifter/sdklift_roots.txt"
    , 0 };
static int roots_have(const char *word, const char *name) {           /* a line `name` (word = "") or `<word> name` */
    size_t n = strlen(name), wn = strlen(word);
    for (const char *l = g_roots; *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : l + strlen(l)) {
        if (strncmp(l, word, wn)) continue;
        const char *a = l + wn;
        if (!strncmp(a, name, n) && (a[n] == '\n' || a[n] == '\r' || a[n] == 0 || a[n] == ' ' || a[n] == '#')) return 1;
    }
    return 0;
}
int wt_native_sdk_root(const char *name) { return g_on && roots_have("", name); }

/* an import of main is the SDK's own function at addr (sdk_install): its thunk jumps there */
void wt_native_import_to(const char *name, uint64_t addr) {
    for (int i = 0; i < dyn_sym_count; i++) {
        if (dyn_syms[i].defined || strcmp(dyn_syms[i].name, name)) continue;
        uint32_t *t = (uint32_t *)(uintptr_t)(IMPORT_BASE + (uint64_t)i * IMPORT_SLOT);
        t[0] = 0x58000051; t[1] = 0xd61f0220;             /* ldr x17, .+8; br x17 */
        memcpy(t + 2, &addr, 8);
        __builtin___clear_cache((char *)t, (char *)(t + 4));
    }
}

/* WT_NATIVE_SELFTEST=1: a host function that returns elsewhere than to its caller (wt_native_resume: longjmp, and a
 * landing pad the unwinder enters the same way), on a context and stack of its own, before the game's first instruction */
void wt_nat_selftest_code(void);
static void selftest(void) {
    if (!getenv("WT_NATIVE_SELFTEST")) return;
    Ctx *t = calloc(1, sizeof *t);
    t->x[31] = ((uint64_t)(uintptr_t)malloc(1 << 16) + (1 << 16)) & ~15ULL;
    for (int i = 0; i < dyn_sym_count; i++) {
        if (dyn_syms[i].defined) continue;
        if (!strcmp(dyn_syms[i].name, "setjmp")) t->x[1] = IMPORT_BASE + (uint64_t)i * IMPORT_SLOT;
        if (!strcmp(dyn_syms[i].name, "longjmp")) t->x[2] = IMPORT_BASE + (uint64_t)i * IMPORT_SLOT;
    }
    if (t->x[1] && t->x[2]) wt_nat_call(t, (uint64_t)(uintptr_t)wt_nat_selftest_code);
    int ok = t->x[0] == 7 && t->x[1] == 0x1111;
    printf("native: self-test (setjmp, then longjmp out of a host call: the value and the registers kept): %s (x0 %llx, x19 %llx)\n", ok ? "passed" : "FAILED",
           (unsigned long long)t->x[0], (unsigned long long)t->x[1]);
    if (!ok) die("the self-test failed", t->x[0]);
}

static void sdk_patch(void) {
    g_sdk_done = 1;
    const SdkLayout *L = sdk_layout();
    if (!L) return;
    uint32_t *text = (uint32_t *)(uintptr_t)SDK_BASE;
    uint8_t *img = (uint8_t *)text;
    size_t area = 1 << 20;
    uint64_t at = (SDK_BASE + SDK_IMAGE_SIZE + 0x1ffff) & ~0xffffULL;
    g_area = mmap((void *)(uintptr_t)at, area, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (g_area != (void *)(uintptr_t)at) die("cannot map the SDK's stub area", at);
    g_at = g_area; g_end = g_area + area / 4;
    g_tramp_gate = tramp(wt_nat_gate);
    int n[4] = {0};
    for (size_t i = 0; i < L->text / 4; i++) {
        uint32_t w = text[i], m = w & 0xffffffe0;
        if (g_at + 8 > g_end) die("the SDK's stub area is full", SDK_BASE + i * 4);
        if (m == 0xd53bd040 || m == 0xd53bd060) { tpidr_stub(&text[i], w & 31); n[0]++; }
        else if ((w & 0xffe0001f) == 0xd4000001 || m == 0xd51bd040) { text[i] = 0xd4200000 | (w & 0x1fffe0); n[1]++; }   /* brk, with the call's number */
        else if (excl(w)) { text[i] = w | 0x8000; n[2]++; }
    }
    for (uint64_t i = 0; i < L->nsym; i++) {
        uint8_t *sy = img + L->symtab + i * 24;
        const char *name = (const char *)img + L->strtab + *(uint32_t *)sy;
        uint64_t value = *(uint64_t *)(sy + 8);
        if (!*(uint16_t *)(sy + 6) || (sy[4] & 15) != 2 || value >= L->text || roots_have("", name)) continue;
        ImportFn h = sdk_host_handler(name);
        uint32_t *site = &text[value / 4];
        if (!h || (*site & 0xfc000000) == 0x14000000) continue;   /* no handler, or its other name was cut already (or it is a jump: left) */
        int root = 0;                                             /* another name of a root (a C1 / C2 pair) */
        for (uint64_t k = 0; k < L->nsym && !root; k++) {
            uint8_t *o = img + L->symtab + k * 24;
            root = *(uint16_t *)(o + 6) && *(uint64_t *)(o + 8) == value && roots_have("", (const char *)img + L->strtab + *(uint32_t *)o);
        }
        if (root || g_ncut == 1024 || g_at + 8 > g_end) continue;
        uint32_t *st = g_at;
        g_cut[g_ncut] = h;
        index_to_x16(0x80000000u | (uint32_t)g_ncut++);
        *g_at = br(0x14000000, g_at, (uint64_t)(uintptr_t)g_tramp_gate); g_at++;
        *site = br(0x14000000, site, (uint64_t)(uintptr_t)st);
    }
    const uint64_t tables[2][2] = {{L->rela, L->relasz}, {L->jmprel, L->pltrelsz}};
    for (int t = 0; t < 2; t++)
        for (uint64_t i = 0; i < tables[t][1] / 24; i++) {            /* what the SDK imports: the game's own function, else a host handler */
            uint64_t *r = (uint64_t *)(img + tables[t][0] + i * 24);
            uint8_t *sy = img + L->symtab + (r[1] >> 32) * 24;
            if ((uint32_t)r[1] == 0x403 || *(uint16_t *)(sy + 6)) continue;
            const char *name = (const char *)img + L->strtab + *(uint32_t *)sy;
            uint64_t v = 0;
            for (int k = 0; k < dyn_sym_count && !v; k++) if (dyn_syms[k].defined && !strcmp(dyn_syms[k].name, name)) v = GUEST_BASE + dyn_syms[k].value;
            ImportFn h = v ? NULL : sdk_host_handler(name);
            if (h) v = hostfn_address(name, h);
            wr64(SDK_BASE + r[0], v);
            n[3] += v != 0;
        }
    if (mprotect(text, (L->text + 0xfff) & ~0xfffULL, PROT_READ | PROT_EXEC) || mprotect(g_area, area, PROT_READ | PROT_EXEC)) die("cannot make the SDK's text executable", SDK_BASE);
    __builtin___clear_cache((char *)text, (char *)text + L->text);
    __builtin___clear_cache((char *)g_area, (char *)g_area + area);
    g_sdk_text = L->text;
    printf("native: the SDK's own code runs in place: %d thread pointer reads, %d system calls made traps, %d exclusive accesses ordered, %d functions go to their host handler, %d imports bound\n",
           n[0], n[1], n[2], g_ncut, n[3]);
}

void wt_native_init(void) {
    if (!&wt_native_patch_count || !wt_native_patch_count) return;
    const char *off = getenv("WT_NATIVE_SKIP");           /* TEST: a kind of patch left out ("c" calls, "h" hooks, "x" exclusives) */
    uint32_t *text = (uint32_t *)(uintptr_t)GUEST_BASE;
    size_t ntext = (size_t)(wt_native_text / 4), area = ((size_t)wt_native_patch_count * 48 + 0xffff) & ~(size_t)0xffff;
    g_area = mmap((void *)(uintptr_t)NAT_AREA, area, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (g_area != (void *)(uintptr_t)NAT_AREA) die("cannot map the stub area", NAT_AREA);
    g_at = g_area; g_end = g_area + area / 4;
    g_tramp_gate = tramp(wt_nat_gate);
    g_tramp_hook = tramp(wt_nat_hook);
    if (mprotect(text, GUEST_RO_END, PROT_READ | PROT_WRITE)) die("cannot open main's text", GUEST_BASE);
    int n[4] = {0};
    for (int k = 0; k < wt_native_patch_count; k++) {
        const WtNatPatch *p = &wt_native_patch[k];
        uint32_t *site = (uint32_t *)(uintptr_t)p->pc, *s = g_at;
        if (p->pc - GUEST_BASE >= wt_native_text || *site != p->old) die("a patch does not find the instruction it was made for", p->pc);
        if (g_at + 12 > g_end) die("the stub area is full", p->pc);
        n[p->kind]++;
        switch (p->kind) {
        case NAT_WORD: *site = (uint32_t)p->a; break;
        case NAT_TPIDR: tpidr_stub(site, (uint32_t)p->a); break;
        case NAT_CALL:                                    /* a B or BL: the same to a stub that enters the gate */
            if (off && strchr(off, 'c')) break;
            index_to_x16((uint32_t)k);
            *g_at = br(0x14000000, g_at, (uint64_t)(uintptr_t)g_tramp_gate); g_at++;
            *site = br(p->old & 0xfc000000, site, (uint64_t)(uintptr_t)s);
            break;
        case NAT_HOOK:
            if (off && strchr(off, 'h')) break;
            *g_at++ = 0xa9be47f0;                         /* stp x16, x17, [sp, #-32]! */
            *g_at++ = 0xf9000bfe;                         /* str x30, [sp, #16] */
            index_to_x16((uint32_t)k);
            *g_at = br(0x94000000, g_at, (uint64_t)(uintptr_t)g_tramp_hook); g_at++;
            *g_at++ = 0xf9400bfe;                         /* ldr x30, [sp, #16] */
            *g_at++ = 0xb5000070;                         /* cbnz x16, .+12 */
            *g_at++ = 0xa8c247f0;                         /* ldp x16, x17, [sp], #32 */
            if (p->flags & NAT_THEN) *g_at++ = p->old;    /* the instruction itself (one that means the same anywhere) */
            *g_at = br(0x14000000, g_at, p->pc + 4); g_at++;
            *g_at++ = 0xa8c247f0;
            if (p->alt == 1) *g_at++ = 0xd65f03c0;        /* ret */
            else { *g_at = br(0x14000000, g_at, p->alt ? p->alt : p->pc + 4); g_at++; }
            *site = br(0x14000000, site, (uint64_t)(uintptr_t)s);
            break;
        default: die("a patch of an unknown kind", p->pc);
        }
    }
    int nexcl = 0;
    if (!(off && strchr(off, 'x')))
        for (size_t i = 0; i < ntext; i++) if (excl(text[i])) { text[i] |= 0x8000; nexcl++; }
    if (mprotect(text, GUEST_RO_END, PROT_READ | PROT_EXEC) || mprotect(g_area, area, PROT_READ | PROT_EXEC)) die("cannot make main's text executable", GUEST_BASE);
    __builtin___clear_cache((char *)text, (char *)text + GUEST_RO_END);
    __builtin___clear_cache((char *)g_area, (char *)g_area + area);

    /* calls out of main: adr x16, .; ldr x17, .+8; br x17; .quad wt_nat_gate in the slot of every imported function
     * (a data symbol's slot stays data), and adr x16, .; b <the same> in each of the run-time host function slots */
    int imports = 0;
    void (*gate)(void) = wt_nat_gate;
    for (int i = 0; i < dyn_sym_count; i++) {
        if (dyn_syms[i].defined || (rd8(GUEST_BASE + MAIN_SYMTAB + (uint64_t)i * 24 + 4) & 15) == 1 /* STT_OBJECT */) continue;
        uint32_t *t = (uint32_t *)(uintptr_t)(IMPORT_BASE + (uint64_t)i * IMPORT_SLOT);
        t[0] = 0x10000010; t[1] = 0x58000051; t[2] = 0xd61f0220;
        memcpy(t + 3, &gate, 8);
        imports++;
    }
    size_t isz = ((size_t)dyn_sym_count * IMPORT_SLOT + 0xfff) & ~(size_t)0xfff;
    if (mprotect((void *)(uintptr_t)IMPORT_BASE, isz, PROT_READ | PROT_WRITE | PROT_EXEC)) die("cannot make the import slots executable", IMPORT_BASE);
    __builtin___clear_cache((char *)(uintptr_t)IMPORT_BASE, (char *)(uintptr_t)IMPORT_BASE + isz);
    size_t hsz = 4096 * 16 + 0x1000;
    uint32_t *h = mmap((void *)(uintptr_t)HOSTFN_BASE, hsz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (h != (void *)(uintptr_t)HOSTFN_BASE) die("cannot map the host function slots", HOSTFN_BASE);
    uint32_t *ht = h + 4096 * 4;
    ht[0] = 0x58000051; ht[1] = 0xd61f0220;
    memcpy(ht + 2, &gate, 8);
    for (int i = 0; i < 4096; i++) { h[i * 4] = 0x10000010; h[i * 4 + 1] = br(0x14000000, &h[i * 4 + 1], (uint64_t)(uintptr_t)ht); }
    mprotect(h, hsz, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)h, (char *)h + hsz);
    sig_install();
    g_on = 1;
    printf("native: main's own code runs in place: %d words, %d thread pointer reads, %d calls to host overrides, %d statements, %d exclusive accesses ordered, %d import thunks\n",
           n[NAT_WORD], n[NAT_TPIDR], n[NAT_CALL], n[NAT_HOOK], nexcl, imports);
}
#else
#include <stdint.h>
int wt_native_on(void) { return 0; }
int wt_native_enter(void *c, uint64_t addr) { (void)c; (void)addr; return 0; }
int wt_native_sdk_root(const char *name) { (void)name; return 0; }
void wt_native_import_to(const char *name, uint64_t addr) { (void)name; (void)addr; }
void wt_native_init(void) {}
void wt_native_resume(uint64_t pc) { (void)pc; }
#endif
