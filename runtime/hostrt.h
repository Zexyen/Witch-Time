/* Host runtime interface for the fully lifted game. */
#ifndef RECOMP_HOSTRT_H
#define RECOMP_HOSTRT_H

#include <stdio.h>
#include <stdarg.h>
#include "runtime.h"

#define GUEST_BASE 0x7100000000ULL
#ifdef __ANDROID__
/* Android's libraries, allocator regions and CFI shadow take 0x70..0x7f (39-bit address space): the placeholders go
 * below them. Only main's image (GUEST_BASE) and the SDK's (SDK_BASE) must be at the console's addresses */
#define IMPORT_BASE 0x1300000000ULL
#define HOSTFN_BASE 0x1400000000ULL
#else
#define IMPORT_BASE 0x7300000000ULL      /* placeholder addresses for symbols of other modules */
#define HOSTFN_BASE 0x7400000000ULL      /* placeholder addresses for host functions handed out at run time */
#endif
#define IMPORT_SLOT 256ULL

typedef void (*ImportFn)(Ctx *c);
typedef struct { const char *name; ImportFn fn; } ImportDef;

uint64_t hostfn_address(const char *name, ImportFn fn);
const char *hostfn_current_name(void);
unsigned long long hostfn_current_calls(void);
void print_hostfn_summary(FILE *out);
void report_and_exit(int code);
void runtime_init(const char *elf, const char *trace_path);
void *import_data(const char *name);
/* Make an imported data symbol resolve to host memory (call before runtime_init). */
void import_set_address(const char *name, void *addr);
typedef struct { const char *name; const unsigned char *bytes; unsigned size; } SdkData;
extern const SdkData sdk_data[];
extern const int sdk_data_count;
void register_imports(const ImportDef *defs, int count);
ImportFn import_lookup(const char *name);    /* registered handler of an imported function, or NULL */
ImportFn import_lookup_any(const char *name); /* import_lookup, else a handler registered under a name main does not import */
void call_guest(Ctx *c, uint64_t addr);
void set_current_guest_ctx(Ctx *c);
uint64_t guest_function_of(uint64_t host_rip);
void print_import_summary(FILE *out);
void trace_printf(const char *fmt, ...);
/* [Recomps#1] reports in one write (hostrt.c): printf calls between rpt_begin and rpt_end, in code that maps printf to
 * rpt_printf, are written to stdout in one call at the outermost rpt_end */
void rpt_begin(void);
void rpt_end(void);
int rpt_printf(const char *fmt, ...);
/* nncxxrt.c (P3): regions of game-managed memory, and changes to guest memory, for the per-thread record of readable memory. */
void cxxrt_guest_region(uint64_t base, uint64_t size);
// PR #2 (jfb112697): shared prototype so a caller left with the old (void) form fails to build; size 0 = release of the region at base
void cxxrt_mem_changed(uint64_t base, uint64_t size);

#endif
