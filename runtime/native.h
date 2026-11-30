/* [witchtime] main's own code run in place (native.c; Android). The patches are the game library's: the `p` lines of
 * the game's table file (game_tbl.c, written by tools/wtbuild/src/lifter/eh.rs native_table). A game library of lifted
 * code has none (wt_tables.c). */
#ifndef WT_NATIVE_H
#define WT_NATIVE_H
#include "runtime.h"

enum {
    NAT_WORD,                 /* a: the word to run instead */
    NAT_TPIDR,                /* mrs xN, tpidr_el0; a: N */
    NAT_CALL,                 /* a B or BL: fn runs instead of the callee */
    NAT_HOOK,                 /* fn runs instead of the instruction, or before it (NAT_THEN); it returns 0 to go on, else the site leaves by alt */
};
#define NAT_THEN 1            /* flags: the instruction itself runs after fn returned 0 */
typedef struct WtNatPatch {
    uint64_t pc;
    uint32_t kind, old, flags; /* old: the word the patch was made for */
    int e;
    uint64_t (*fn)(Ctx *, const struct WtNatPatch *);
    uint64_t alt;             /* NAT_HOOK: 1 = return to x30, else the address of the other exit */
    int64_t a, b, c, d;       /* fn's own (game_tbl.c) */
    void *sym;                /* the function of the game library fn calls */
} WtNatPatch;

int wt_native_on(void);
void wt_native_init(void);                       /* after main's image is mapped and relocated */
int wt_native_enter(Ctx *c, uint64_t addr);      /* run the guest function at addr, as a lifted f_<addr>(c); 0 = not native, or not in main's text */
int wt_native_sdk_root(const char *name);        /* native, and a function of lifter/sdklift_roots.txt: it runs in the SDK image */
void wt_native_import_to(const char *name, uint64_t addr);   /* main's import of that name is the code at addr */
void wt_native_resume(uint64_t pc);              /* the host function running now returns to pc instead of its caller */
int wt_game_tables_load(const char *path);       /* game_tbl.c: the game's table file into the game library; 0 = no such file */
#endif
