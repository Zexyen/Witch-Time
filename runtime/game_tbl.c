/* [witchtime] Android: the game's table file (build/game.tbl, made on the phone by wtbuild from the player's dump) read
 * into the app's game library (game_tables.c) before the runtime starts, and the handlers of the port's edits of main
 * run in place (native.c). Lines:
 *   layout <NAME> <hex>, sdka <name> <hex>     the values of gen/image_layout.h and gen/nvn_sdk_addrs.h
 *   devinfo <int> ...                           gen/nvn_devinfo.h
 *   data <hex bytes> <name>                     gen/sdkdata.c
 *   text <hex>, sym <hex value> <defined> <name>    main's text size and dynamic symbols, in order
 *   p <pc> <kind> <old word> <other exit> <a> <b> <c> <d> <name>    tools/wtbuild/src/lifter/eh.rs native_record
 * A file the runtime cannot take stops the start with the line named: half a table would run the game wrongly. */
#if defined(__ANDROID__) && defined(__aarch64__)
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "hostrt.h"
#include "native.h"
#pragma STDC FP_CONTRACT OFF      /* the counters' float steps as the lifted statements compute them */

static uint64_t hk_call(Ctx *c, const WtNatPatch *p) { ((void (*)(Ctx *))p->sym)(c); return 0; }
static uint64_t hk_callstore(Ctx *c, const WtNatPatch *p) { call_indirect(c, (uint64_t)p->a); wr64((uint64_t)p->b, c->x[p->c]); return 0; }
static uint64_t hk_set32(Ctx *c, const WtNatPatch *p) { c->x[p->a] = (uint64_t)((uint32_t (*)(void))p->sym)(); return 0; }
static uint64_t hk_pre(Ctx *c, const WtNatPatch *p) { ((void (*)(Ctx *, int, int))p->sym)(c, (int)p->a, (int)p->b); return 0; }
static uint64_t hk_guard2(Ctx *c, const WtNatPatch *p) { return !c->x[p->a] || !c->x[p->b]; }
static uint64_t hk_guardmat(Ctx *c, const WtNatPatch *p) { (void)p; return !c->x[27] || c->x[24] >= ((uint64_t)rd32(c->x[19] + 104ULL) << 4); }
/* ADD / SUB / ADDS / SUBS of an immediate (32-bit), the immediate made the frames due */
static uint64_t hk_fpsci(Ctx *c, const WtNatPatch *p) {
    uint32_t w = p->old, rd = w & 31, rn = w >> 5 & 31, sub = w >> 30 & 1, flags = w >> 29 & 1;
    uint32_t k = ((uint32_t (*)(Ctx *, uint64_t, uint64_t, uint32_t, int, int))p->sym)(c, (uint64_t)p->d, c->x[p->a] + (uint64_t)p->c, (uint32_t)c->x[p->b],
                                                                                 p->e < 0 ? -p->e : p->e, p->e < 0 ? -1 : 1);
    uint32_t x = (uint32_t)c->x[rn], y = sub ? ~k : k;
    uint64_t r = (uint64_t)x + y + sub;
    uint32_t res = (uint32_t)r;
    if (flags) { c->N = res >> 31; c->Z = !res; c->C = (uint32_t)(r >> 32); c->V = (~(x ^ y) & (x ^ res)) >> 31; }
    if (!(flags && rd == 31)) c->x[rd] = res;            /* CMP / CMN write no register */
    return 0;
}
/* FADD / FSUB of two single registers, the +/- 1.0 (or the amount) scaled by this update's frames */
static uint64_t fps_float(Ctx *c, const WtNatPatch *p, unsigned one, float f) {
    uint32_t w = p->old, rd = w & 31, rn = w >> 5 & 31, rm = w >> 16 & 31;
    float a = c->v[rn].f[0], b = c->v[rm].f[0];
    if (rn == one) a = a * f; else b = b * f;
    float t = w >> 12 & 1 ? a - b : a + b;
    memset(&c->v[rd], 0, sizeof c->v[rd]);
    c->v[rd].f[0] = t;
    return 0;
}
static uint64_t hk_fpscf(Ctx *c, const WtNatPatch *p) {
    return fps_float(c, p, (unsigned)p->b >> 8, (float)((int (*)(Ctx *, uint64_t, uint64_t, float, int))p->sym)(c, (uint64_t)p->d, c->x[p->a] + (uint64_t)p->c, c->v[p->b & 255].f[0], p->e));
}
static uint64_t hk_fpsfs(Ctx *c, const WtNatPatch *p) {
    return fps_float(c, p, (unsigned)p->b, ((float (*)(Ctx *, uint64_t, uint64_t))p->sym)(c, (uint64_t)p->d, c->x[p->a] + (uint64_t)p->c));
}

static const struct { const char *kind; int nat, flags; uint64_t (*fn)(Ctx *, const WtNatPatch *); const char *sym; } g_kinds[] = {
    { "word", NAT_WORD, 0, NULL, NULL }, { "tpidr", NAT_TPIDR, 0, NULL, NULL },
    { "call", NAT_CALL, 0, hk_call, "" }, { "callstore", NAT_CALL, 0, hk_callstore, NULL },
    { "set32", NAT_HOOK, 0, hk_set32, "" }, { "pre", NAT_HOOK, NAT_THEN, hk_pre, "" },
    { "guard2", NAT_HOOK, NAT_THEN, hk_guard2, NULL }, { "guardmat", NAT_HOOK, NAT_THEN, hk_guardmat, NULL },
    { "fpsci", NAT_HOOK, 0, hk_fpsci, "fps_ci" }, { "fpscf", NAT_HOOK, 0, hk_fpscf, "fps_cf" }, { "fpsfs", NAT_HOOK, 0, hk_fpsfs, "fps_fs" },
};

static void bad(const char *path, int line, const char *why, const char *text) {
    fprintf(stderr, "witch-time: %s line %d: %s: %s\n", path, line, why, text);
    printf("game tables: %s line %d: %s: %s\n", path, line, why, text);
    exit(3);
}

int wt_game_tables_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    void *game = dlopen("game.so", RTLD_NOW | RTLD_NOLOAD);
    if (!game) game = RTLD_DEFAULT;
    WtNatPatch *patches = dlsym(game, "wt_native_patch");
    SdkData *data = dlsym(game, "sdk_data");
    int *npatch = dlsym(game, "wt_native_patch_count"), *ndata = dlsym(game, "sdk_data_count");
    if (!patches || !data || !npatch || !ndata) { fclose(f); return 0; }     /* a game library of lifted code: it has its own tables */
    DynSym *syms = (DynSym *)&dyn_syms[0];
    int nsym = 0, n = 0;
    static char buf[1 << 16];
    for (int line = 1; fgets(buf, sizeof buf, f); line++) {
        buf[strcspn(buf, "\r\n")] = 0;
        char key[32], name[512], sym[600];
        unsigned long long v, w[8];
        int used = 0;
        if (!buf[0] || buf[0] == '#') continue;
        if (sscanf(buf, "layout %500s %llx", name, &v) == 2 || sscanf(buf, "sdka %500s %llx", name, &v) == 2) {
            snprintf(sym, sizeof sym, "wt_%s_%s", buf[0] == 'l' ? "layout" : "sdka", name);
            unsigned long long *p = dlsym(game, sym);
            if (!p) bad(path, line, "a value this app does not know (update the app)", buf);
            *p = v;
        } else if (!strncmp(buf, "devinfo ", 8)) {
            static int info[512];
            int k = 0;
            for (char *t = strtok(buf + 8, " "); t && k < 512; t = strtok(NULL, " ")) info[k++] = atoi(t);
            *(const int **)dlsym(game, "wt_nvn_devinfo_sdk") = info;
            *(int *)dlsym(game, "wt_nvn_devinfo_count") = k;
        } else if (sscanf(buf, "data %n", &used) == 0 && used) {
            char *hex = buf + used, *sp = strchr(hex, ' ');
            if (!sp || *ndata == 64) bad(path, line, "not a data line", buf);
            size_t size = (size_t)(sp - hex) / 2;
            unsigned char *b = malloc(size ? size : 1);
            for (size_t i = 0; i < size; i++) { unsigned x; sscanf(hex + i * 2, "%2x", &x); b[i] = (unsigned char)x; }
            data[(*ndata)++] = (SdkData){ strdup(sp + 1), b, (unsigned)size };
        } else if (sscanf(buf, "text %llx", &v) == 1) {
            *(unsigned long long *)dlsym(game, "wt_native_text") = v;
        } else if (sscanf(buf, "sym %llx %d %n", &v, &used, &n) == 2) {
            if (nsym == 4096) bad(path, line, "too many symbols", buf);
            syms[nsym++] = (DynSym){ strdup(buf + n), v, used };
        } else if (sscanf(buf, "p %llx %31s %llx %llx %llx %llx %llx %llx %500s", &w[0], key, &w[1], &w[2], &w[3], &w[4], &w[5], &w[6], name) == 9) {
            unsigned k = 0;
            while (k < sizeof g_kinds / sizeof g_kinds[0] && strcmp(g_kinds[k].kind, key)) k++;
            if (k == sizeof g_kinds / sizeof g_kinds[0] || *npatch == 2048) bad(path, line, "a patch this app does not know (update the app)", buf);
            WtNatPatch *p = &patches[(*npatch)++];
            *p = (WtNatPatch){ .pc = w[0], .kind = (uint32_t)g_kinds[k].nat, .old = (uint32_t)w[1], .flags = (uint32_t)g_kinds[k].flags, .fn = g_kinds[k].fn, .alt = w[2],
                               .a = (int64_t)w[3], .b = (int64_t)w[4], .c = (int64_t)w[5], .d = (int64_t)w[6] };
            if (g_kinds[k].sym) {                        /* "": the line names the function; the frame counters carry their step there */
                p->sym = dlsym(game, g_kinds[k].sym[0] ? g_kinds[k].sym : name);
                if (g_kinds[k].sym[0]) p->e = atoi(name);
                if (!p->sym) bad(path, line, "a function this app's game library does not have (update the app)", buf);
            }
        } else bad(path, line, "not a line of a game table", buf);
    }
    fclose(f);
    *(int *)&dyn_sym_count = nsym;
    return 1;
}
#else
int wt_game_tables_load(const char *path) { (void)path; return 0; }
#endif
