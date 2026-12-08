/* runtime/mx_translate.c, [issue 26]: a step back in a graphics stage is counted (the stage leaves the dispatcher after
 * MX_LOOP_MAX of them), a compute stage is left alone; MxIn.loopdebug sets the limit. Nothing returns or discards inside the
 * dispatcher: EXIT and the limit set pc = 0 and the loop ends; KIL only sets a flag (the pixel runs on, as on Maxwell) and its
 * discard comes after the loop; a stage without a dispatcher discards at the KIL. Hand-made stages:
 * NOP, @P0 BRA back to the NOP, EXIT; a fragment stage with @P1 KIL in that loop; and one with @P1 KIL, NOP, EXIT.
 * [issue 257] A fragment stage with a step back and no shuffle runs its blocks in order, each looped stretch in a for (;;);
 * vertex and compute stages keep the dispatcher. "old" as the first argument sets WT_MX_LOOPS=0 and checks the dispatcher
 * text those fragment stages had before.
 *   clang -O2 -Wall -I runtime tests/mx_loop_guard_test.c runtime/mx_translate.c -o build/mx_loop_guard_test
 *   build/mx_loop_guard_test && build/mx_loop_guard_test old */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mx_translate.h"

static int g_no_switch, g_seq_all;
static char *translate(int stage, const uint8_t *code, int len, unsigned loopdebug) {
    MxIn in; MxOut out;
    memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
    in.stage = stage; in.code = code; in.code_len = len; in.target = 1; in.loopdebug = loopdebug; in.no_switch = g_no_switch; in.seq_all = g_seq_all;
    mx_translate(&in, &out);
    if (!out.glsl) printf("stage %d not translated: %s %s\n", stage, out.op, out.why);
    return out.glsl;
}

int main(int argc, char **argv) {
    int old = argc > 1 && !strcmp(argv[1], "old");
    if (old) putenv("WT_MX_LOOPS=0");
    uint8_t code[0x50 + 32];                       /* a zeroed program header, then one group of three instructions */
    uint64_t w[4] = {0,
        0x50b0000000000f00ull | 7ull << 16,                            /* NOP */
        0xe24000000000000full | (uint64_t)(-16 & 0xffffff) << 20,      /* @P0 BRA to the NOP */
        0xe30000000000000full | 7ull << 16};                           /* EXIT */
    memset(code, 0, sizeof code);
    memcpy(code + 0x50, w, sizeof w);
    char *v = translate(0, code, sizeof code, 0), *c = translate(5, code + 0x50, sizeof w, 0), *d = translate(0, code, sizeof code, 10);
    int ok = v && c && d && strstr(v, "uint mx_back = 0u;") && strstr(v, "if (++mx_back > 4096u) { pc = 0u; continue; }") && !strstr(c, "mx_back") &&
             strstr(d, "if (++mx_back > 10u)") && strstr(v, "while (pc != 0u) { switch (pc) {") && strstr(v, "default: pc = 0u; continue;");
    uint64_t f[4] = {0,
        0xe33000000000000full | 1ull << 16,                            /* @P1 KIL */
        0xe24000000000000full | (uint64_t)(-16 & 0xffffff) << 20,      /* @P0 BRA to the KIL */
        0xe30000000000000full | 7ull << 16};                           /* EXIT */
    memcpy(code + 0x50, f, sizeof f);
    const char *end_mark = old ? "default: pc = 0u; continue;" : " pc = 0u; } while (false);\n if (pc < 1u || pc >= ";      /* the last block's end and the for's */
    char *k = translate(1, code, sizeof code, 0), *loop_end = k ? strstr(k, end_mark) : NULL;
    ok = ok && k && strstr(k, "if (++mx_back > 4096u) { pc = 0u; continue; }") &&
         (old ? strstr(k, "while (pc != 0u) { switch (pc) {") != NULL : strstr(k, " for (;;) {\n do { if (pc != 1u) continue;") && strstr(k, "pc = 1u; continue; }") && !strstr(k, "switch (pc)"));
    ok = ok && loop_end && strstr(k, "if (p1) { if (true) mx_kill = true; }") && !strstr(k, "mx_kill = true; pc = 0u") && strstr(loop_end, "if (mx_kill) discard;");
    for (const char *t = k; ok && (t = strstr(t, "discard")) && t < loop_end; t++) ok = 0;        /* no discard inside the loop */
    for (const char *t = k; ok && (t = strstr(t, "return;")) && t < loop_end; t++) ok = 0;        /* nor a return */
    /* [issue 92] only forward jumps: blocks in order, no dispatcher, no counter; a colour pass's depth test for equality needs the invariant position */
    uint64_t j[4] = {0,
        0x50b0000000000f00ull | 7ull << 16,                            /* NOP */
        0xe24000000000000full,                                         /* @P0 BRA to the EXIT */
        0xe30000000000000full | 7ull << 16};                           /* EXIT */
    memcpy(code + 0x50, j, sizeof j);
    char *s = translate(0, code, sizeof code, 0);
    int fwd = s && strstr(s, "do { if (pc != 3u) continue;") && strstr(s, "pc = 0u; } while (false);") && !strstr(s, "switch (pc)") && !strstr(s, "mx_back") && strstr(s, "invariant gl_Position;");
    char *sf = translate(1, code, sizeof code, 0);                 /* a fragment stage keeps the dispatcher */
    fwd = fwd && sf && strstr(sf, "while (pc != 0u) { switch (pc) {") && !strstr(sf, "do { if (pc");
    if (!fwd && s) puts(s);
    ok = ok && fwd;
    /* [issue 100] a long chain of forward jumps in a fragment stage runs in order, with a SHFL too (issue 107) */
    uint8_t chain[0x50 + 24 * 8];
    uint64_t l[24];
    for (int n = 0; n < 24; n++) l[n] = n % 4 ? 0xe24000000000000full : 0;         /* @P0 BRA to the next instruction */
    l[23] = 0xe30000000000000full | 7ull << 16;                                    /* EXIT */
    memset(chain, 0, sizeof chain);
    memcpy(chain + 0x50, l, sizeof l);
    char *lf = translate(1, chain, sizeof chain, 0);
    l[1] = 0xef10000000000000ull | 7ull << 16 | 2 | 1ull << 8 | 1ull << 20 | 3ull << 28 | 3ull << 30 | 0x1c03ull << 34;      /* SHFL.XOR R2, R1, 1, 0x1c03 */
    memcpy(chain + 0x50, l, sizeof l);
    char *ls = translate(1, chain, sizeof chain, 0);
    int lng = lf && strstr(lf, "do { if (pc != 2u) continue;") && !strstr(lf, "switch (pc)") && ls && strstr(ls, "do { if (pc") && !strstr(ls, "while (subgroupAny(pc != 0u)) {");
    if (!lng && lf) puts(lf);
    ok = ok && lng;
    uint64_t g[4] = {0,
        0xe33000000000000full | 1ull << 16,                            /* @P1 KIL */
        0x50b0000000000f00ull | 7ull << 16,                            /* NOP */
        0xe30000000000000full | 7ull << 16};                           /* EXIT */
    memcpy(code + 0x50, g, sizeof g);
    char *n = translate(1, code, sizeof code, 0);
    ok = ok && n && strstr(n, "if (p1) { if (true) discard; }") && !strstr(n, "mx_kill = true") && !strstr(n, "while (");
    if (!ok && k) puts(k);
    if (!ok && n) puts(n);
    /* [issue 163 / issue 251] a compute BAR without back-edges runs its blocks in order with barrier() at top level
     * right before the resume block (no switch, no for-loop unroll); WT_MX_CSSEQ=0 keeps the issue 163 fixed-count loop;
     * with a step back in the stage the loop around the dispatcher goes round while a shared word says someone stopped at a BAR
     * (issues 240, 244), no barrier inside the switch */
    uint64_t bar = 0xf0a8000000000000ull | 1ull << 39 | 1ull << 43 | 1ull << 44 | 7ull << 16;
    uint64_t b1[4] = {0, bar, 0x50b0000000000f00ull | 7ull << 16, 0xe30000000000000full | 7ull << 16};                          /* BAR, NOP, EXIT */
    uint64_t b2[4] = {0, bar, 0xe24000000000000full | (uint64_t)(-16 & 0xffffff) << 20, 0xe30000000000000full | 7ull << 16};    /* BAR, @P0 BRA to it, EXIT */
    char *cb = translate(5, (const uint8_t *)b1, sizeof b1, 0), *cl = translate(5, (const uint8_t *)b2, sizeof b2, 0);
    const char *b_first = cb ? strstr(cb, "barrier();") : NULL, *b_blk2 = cb ? strstr(cb, "do { if (pc != 2u) continue;") : NULL;
    int bok = cb && !strstr(cb, "switch (pc)") && !strstr(cb, "mx_bar") && b_first && b_blk2 && b_first < b_blk2 && !strstr(b_first + 1, "barrier();") &&
              strstr(cb, "{ pc = 2u; continue; }") && cl && strstr(cl, "shared uint mx_barw[2];") && strstr(cl, "{ mx_bar = true; pc = 2u; continue; }") &&
              strstr(cl, "for (uint mx_b = 0u; ; mx_b++) {") && strstr(cl, "if (!mx_again) break;");
    const char *cl_sw = cl ? strstr(cl, "switch (pc)") : NULL, *cl_end = cl_sw ? strstr(cl_sw, "default:") : NULL, *cl_bar = cl_sw ? strstr(cl_sw, "barrier();") : NULL;
    bok = bok && cl_end && cl_bar && cl_bar > cl_end;
    putenv("WT_MX_CSSEQ=0");
    char *cb_old = translate(5, (const uint8_t *)b1, sizeof b1, 0);
    putenv("WT_MX_CSSEQ=1");
    const char *sw = cb_old ? strstr(cb_old, "switch (pc)") : NULL, *first = cb_old ? strstr(cb_old, "barrier();") : NULL;
    bok = bok && sw && first && first < sw && !strstr(first + 1, "barrier();") && strstr(cb_old, "for (uint mx_b = 0u; mx_b <= 1u; mx_b++) {") &&
          strstr(cb_old, "{ mx_bar = true; pc = 2u; continue; }") && strstr(cb_old, "case 2u:") && strstr(cb_old, "while (pc != 0u && !mx_bar)");
    if (!bok && cb) puts(cb);
    if (!bok && cl) puts(cl);
    if (!bok && cb_old) puts(cb_old);
    ok = ok && bok;
    /* [issue 251] compute track_writes accumulates mx_wml in mx_stg and flushes once at exit via mx_wm_flush() */
    {
        uint64_t stg_w[4] = {0,
            0xeed8000000000000ull | 4ull << 48 | 1ull << 8,                 /* STG r0, [r1] */
            0x50b0000000000f00ull | 7ull << 16,                             /* NOP */
            0xe30000000000000full | 7ull << 16};                            /* EXIT */
        MxIn win; MxOut wout, wout_nw;
        memset(&win, 0, sizeof win); memset(&wout, 0, sizeof wout); memset(&wout_nw, 0, sizeof wout_nw);
        win.stage = 5; win.code = (const uint8_t *)stg_w; win.code_len = sizeof stg_w; win.target = 1; win.track_writes = 1; win.wmask_binding = 38;
        mx_translate(&win, &wout);
        win.no_wave = 1;
        mx_translate(&win, &wout_nw);
        int wok = wout.glsl && strstr(wout.glsl, "uint mx_wml = 0u;") && strstr(wout.glsl, "subgroupOr(mx_wml)") &&
                  strstr(wout.glsl, "mx_wm_flush();") &&
                  wout_nw.glsl && !strstr(wout_nw.glsl, "subgroupOr") && strstr(wout_nw.glsl, "atomicOr(mx_wm, mx_wml)") &&
                  strstr(wout_nw.glsl, "mx_wm_flush();");
        if (!wok) { if (wout.glsl) puts(wout.glsl); if (wout_nw.glsl) puts(wout_nw.glsl); }
        ok = ok && wok;
    }
    /* [issue 257] a loop inside a loop is a for inside a for; a loop after another one is a for of its own */
    if (!old) {
        uint8_t nest[0x50 + 12 * 8];
        uint64_t q[12] = {0,
            0x50b0000000000f00ull | 7ull << 16,                            /* 1: NOP (the outer loop's first block) */
            0x50b0000000000f00ull | 7ull << 16,                            /* 2: NOP (the inner loop's block) */
            0xe24000000000000full | (uint64_t)(-16 & 0xffffff) << 20,      /* 3: @P0 BRA to 2 */
            0,
            0xe24000000000000full | (uint64_t)(-40 & 0xffffff) << 20,      /* 5: @P0 BRA to 1 */
            0x50b0000000000f00ull | 7ull << 16,                            /* 6: NOP (a second loop) */
            0xe24000000000000full | (uint64_t)(-16 & 0xffffff) << 20,      /* 7: @P0 BRA to 6 */
            0,
            0xe30000000000000full | 7ull << 16, 0, 0};                     /* 9: EXIT */
        memset(nest, 0, sizeof nest);
        memcpy(nest + 0x50, q, sizeof q);
        char *t = translate(1, nest, sizeof nest, 0);
        /* (a word after a jump that is no target starts no block: 2, 3 and 5 are one block, and so are 6, 7 and 9) */
        const char *o1 = t ? strstr(t, " for (;;) {\n do { if (pc != 1u) continue;") : NULL, *i1 = o1 ? strstr(o1, " for (;;) {\n do { if (pc != 2u) continue;") : NULL,
                   *ic = i1 ? strstr(i1, " if (pc < 2u || pc >= 6u) break; }\n if (pc < 1u || pc >= 6u) break; }") : NULL,
                   *s2 = ic ? strstr(ic, " for (;;) {\n do { if (pc != 6u) continue;") : NULL, *sc = s2 ? strstr(s2, " pc = 0u; } while (false);\n if (pc < 6u || pc >= 12u) break; }") : NULL;
        int nok = sc && !strstr(t, "switch (pc)");
        if (!nok && t) puts(t);
        ok = ok && nok;

        /* A1: fragment stage with a loop and SHFL outside the loop runs in order (snapshots before qlead blocks,
         * no subgroupAny / switch); SHFL inside the loop stays on the wave-uniform dispatcher. */
        uint64_t shfl_op = 0xef10000000000000ull | 7ull << 16 | 2 | 1ull << 8 | 1ull << 20 | 3ull << 28 | 3ull << 30 | 0x1c03ull << 34; /* SHFL.XOR R2, R1, 1, 0x1c03 */
        uint8_t sbuf[0x50 + 8 * 8];
        uint64_t so[8] = {0,
            shfl_op,                                                        /* 1: SHFL outside loop */
            0x50b0000000000f00ull | 7ull << 16,                             /* 2: NOP (loop header) */
            0xe24000000000000full | (uint64_t)(-16 & 0xffffff) << 20,       /* 3: @P0 BRA to 2 */
            0,
            0xe30000000000000full | 7ull << 16, 0, 0};                      /* 5: EXIT */
        memset(sbuf, 0, sizeof sbuf);
        memcpy(sbuf + 0x50, so, sizeof so);
        char *sout = translate(1, sbuf, sizeof sbuf, 0);
        int sok = sout && !strstr(sout, "subgroupAny") && !strstr(sout, "switch (pc)") &&
                  strstr(sout, "mq_r1 = mx_quad3(r1);") && strstr(sout, " for (;;) {\n do { if (pc != 2u) continue;");
        if (!sok && sout) puts(sout);
        ok = ok && sok;

        uint64_t si[8] = {0,
            shfl_op,                                                        /* 1: SHFL inside loop */
            0xe24000000000000full | (uint64_t)(-16 & 0xffffff) << 20,       /* 2: @P0 BRA to 1 */
            0xe30000000000000full | 7ull << 16,                             /* 3: EXIT */
            0, 0, 0, 0};
        memset(sbuf, 0, sizeof sbuf);
        memcpy(sbuf + 0x50, si, sizeof si);
        char *sin = translate(1, sbuf, sizeof sbuf, 0);
        int siok = sin && strstr(sin, "while (subgroupAny(pc != 0u)) {") && strstr(sin, "switch (pc)");
        if (!siok && sin) puts(sin);
        ok = ok && siok;

        /* A2: default Vulkan fragment stage elides mx_alpha_ok discard (early_tests = 2); MX_FO_NO_EARLY restores it */
        uint8_t af[0x50 + 4 * 8];
        uint64_t aw[4] = {0, 0x50b0000000000f00ull | 7ull << 16, 0xe30000000000000full | 7ull << 16, 0};
        memset(af, 0, sizeof af);
        af[0x48] = 0x0f; /* omap: frag0 RGBA */
        memcpy(af + 0x50, aw, sizeof aw);
        MxIn ain; MxOut aout, aout_ne;
        memset(&ain, 0, sizeof ain); memset(&aout, 0, sizeof aout); memset(&aout_ne, 0, sizeof aout_ne);
        ain.stage = 1; ain.code = af; ain.code_len = sizeof af; ain.target = 1;
        mx_translate(&ain, &aout);
        ain.force_out = MX_FO_NO_EARLY;
        mx_translate(&ain, &aout_ne);
        int aok = aout.glsl && aout.early_tests == 2 && !strstr(aout.glsl, "mx_alpha_ok") && !strstr(aout.glsl, "discard") &&
                  aout_ne.glsl && aout_ne.early_tests == 0 && strstr(aout_ne.glsl, "if (!mx_alpha_ok(frag0.a)) discard;");
        if (!aok) { if (aout.glsl) puts(aout.glsl); if (aout_ne.glsl) puts(aout_ne.glsl); }
        ok = ok && aok;
    }
    g_no_switch = 1;                               /* [witchtime] Qualcomm's if-chain leaves the same way (a fragment stage with a step back has it only with WT_MX_LOOPS=0) */
    memcpy(code + 0x50, old ? f : w, sizeof f);
    char *nn = translate(old ? 1 : 0, code, sizeof code, 0), *chain_end = nn ? strstr(nn, " pc = 0u;\n }\n") : NULL;
    int nsw = chain_end && !strstr(nn, "switch (pc)") && strstr(nn, "while (pc != 0u) {\n") && strstr(nn, "if (pc == 1u) {") && (!old || strstr(chain_end, "if (mx_kill) discard;"));
    for (const char *t = nn; nsw && (t = strstr(t, "discard")) && t < chain_end; t++) nsw = 0;
    for (const char *t = nn; nsw && (t = strstr(t, "return;")) && t < chain_end; t++) nsw = 0;
    uint64_t sg[4] = {0,
        0xeed8000000000000ull | 4ull << 48 | 1ull << 8,                 /* STG r0, [r1]: no switch in mx_ldg / mx_stg either */
        0x50b0000000000f00ull | 7ull << 16,                            /* NOP */
        0xe30000000000000full | 7ull << 16};                           /* EXIT */
    char *q = translate(5, (const uint8_t *)sg, sizeof sg, 0);
    nsw = nsw && q && strstr(q, "void mx_stg(uint ad, uint v)") && !strstr(q, "switch");
    char *ql = translate(5, (const uint8_t *)b2, sizeof b2, 0), *ql_end = ql ? strstr(ql, " pc = 0u;\n }\n") : NULL;      /* [issues 240, 244] looping BAR too */
    nsw = nsw && ql_end && !strstr(ql, "switch (pc)") && strstr(ql, "while (pc != 0u && !mx_bar) {\n") && strstr(ql, "if (pc == 2u) {") &&
          strstr(ql, "{ mx_bar = true; pc = 2u; continue; }") && strstr(ql_end, "barrier();") && strstr(ql_end, "if (!mx_again) break;");
    if (!nsw && ql) puts(ql);
    g_no_switch = 0;
    char *qs = translate(5, (const uint8_t *)sg, sizeof sg, 0);
    nsw = nsw && qs && strstr(qs, "void mx_stg(uint ad, uint v)") && strstr(qs, "switch (ad >> 27)");
    if (!nsw && nn) puts(nn);
    ok = ok && nsw;
    g_seq_all = 1;                                 /* [witchtime] MxIn.seq_all: a short fragment stage with only forward jumps runs in order too */
    memcpy(code + 0x50, j, sizeof j);
    char *sa = translate(1, code, sizeof code, 0);
    g_seq_all = 0;
    int saok = sa && strstr(sa, "do { if (pc != 3u) continue;") && !strstr(sa, "switch (pc)");
    if (!saok && sa) puts(sa);
    ok = ok && saok;
    printf("mx_loop_guard_test: %s\n", ok ? "ok" : "FAILED");
    return !ok;
}
