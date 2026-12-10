/* [witchtime] #253: config/mods.ini as tools/wtbuild/src/pchtxt.rs read_settings and norm_key read it, for the code mods
 * compiled in as switches (nnfs.c mod_switches_init): sections [mods] and none (text before any section counts), keys
 * as norm_key makes them, the last '=' splits key from value, the value up to a blank before ; or #, on/off words, the
 * last line of a key wins. tests/mods_ini_test.c checks it against pchtxt.rs's own test. */
#pragma once
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* pchtxt.rs norm_key: trimmed, '\' as '/', blanks around "::" as " :: ", lower case. out holds 2 * n + 1 bytes for
 * all of it ("::" at most doubles); a shorter one cuts the key there.
 * The build only makes switches of ASCII mod, file and block names (pchtxt.rs split), so ASCII lower case is enough. */
static void mods_norm_key(const char *s, size_t n, char *out, size_t on) {
    size_t o = 0;
    while (n && isspace((unsigned char)*s)) { s++; n--; }
    while (n && isspace((unsigned char)s[n - 1])) n--;
    for (size_t i = 0; i < n && o + 5 < on; ) {
        size_t j = i;
        while (j < n && isspace((unsigned char)s[j])) j++;
        if (j + 1 < n && s[j] == ':' && s[j + 1] == ':') {
            for (j += 2; j < n && isspace((unsigned char)s[j]); j++) {}
            memcpy(out + o, " :: ", 4); o += 4; i = j;
        } else {
            out[o++] = s[i] == '\\' ? '/' : (char)tolower((unsigned char)s[i]); i++;
        }
    }
    out[o] = 0;
}

/* the value mods.ini gives key (norm_key form): 1 on, 0 off, -1 not set */
static int mods_setting(const char *ini, const char *key) {
    int v = -1, sect = 1;
    if (!strncmp(ini, "\xef\xbb\xbf", 3)) ini += 3;
    for (const char *l = ini; *l; ) {
        size_t n = strcspn(l, "\r\n");
        const char *e = l + n;
        while (n && isspace((unsigned char)*l)) { l++; n--; }
        while (n && isspace((unsigned char)l[n - 1])) n--;
        if (n >= 2 && l[0] == '[' && l[n - 1] == ']') {
            char s[64];
            mods_norm_key(l + 1, n - 2, s, sizeof s);
            sect = !s[0] || !strcmp(s, "mods");
        } else if (sect && n && *l != ';' && *l != '#') {
            const char *eq = NULL;
            for (size_t i = 0; i < n; i++) if (l[i] == '=') eq = l + i;   /* the last '=', as rsplit_once */
            char *k = eq ? malloc(2 * (size_t)(eq - l) + 6) : NULL;
            if (k) {
                char val[32];
                mods_norm_key(l, (size_t)(eq - l), k, 2 * (size_t)(eq - l) + 6);
                const char *p = eq + 1, *end = l + n;
                for (const char *q = p; q + 1 < end; q++)
                    if (isspace((unsigned char)*q) && (q[1] == ';' || q[1] == '#')) { end = q; break; }
                mods_norm_key(p, (size_t)(end - p), val, sizeof val);
                if (!strcmp(k, key)) {
                    static const char *const offs[] = {"off", "0", "no", "false", "disabled"}, *const ons[] = {"on", "1", "yes", "true", "enabled"};
                    for (int i = 0; i < 5; i++) {
                        if (!strcmp(val, offs[i])) v = 0;
                        if (!strcmp(val, ons[i])) v = 1;
                    }
                }
                free(k);
            }
        }
        l = *e ? e + 1 : e;
    }
    return v;
}

/* a switch is on when its mod, its file and its block are (pchtxt.rs Switches::on): keys = mod, file, block; a key not
 * listed: mod and file on, the block as its @enabled / @disabled line (def). ini NULL: nothing listed. */
static int mods_switch_on(const char *ini, const char *const keys[3], int def) {
    for (int part = 0; part < 3; part++) {
        int s = ini ? mods_setting(ini, keys[part]) : -1;
        if (!(s >= 0 ? s : part < 2 ? 1 : def)) return 0;
    }
    return 1;
}

/* ini with key set to on or off (a new string, free it; NULL when out of memory): every line of key in a section that
 * counts is rewritten as "key = on|off" (the launcher's ini_set does the same); else a new line after the last line with
 * text in a section that counts, or at the end (under a new [mods] when the file ends in another section). ini NULL: no
 * file yet. The file's line ends are kept (CRLF when it has any). */
static char *mods_ini_set(const char *ini, const char *key, int on) {
    if (!ini) ini = "";
    const char *val = on ? "on" : "off", *nl = strstr(ini, "\r\n") ? "\r\n" : "\n";
    size_t kl = strlen(key), len = strlen(ini), at = (size_t)-1, o = 0;
    char *want = malloc(2 * kl + 6), *out = malloc(len + kl + 32);   /* a rewritten line can be longer: grown below */
    if (!want || !out) { free(want); free(out); return NULL; }
    size_t cap = len + kl + 32;
    mods_norm_key(key, kl, want, 2 * kl + 6);
    int sect = 1, done = 0;
    for (size_t s = 0; s < len; ) {
        size_t e = s + strcspn(ini + s, "\n");               /* e: the '\n' or the end */
        size_t ce = e > s && ini[e - 1] == '\r' ? e - 1 : e;  /* the line's text ends here */
        const char *l = ini + s;
        size_t n = ce - s;
        while (n && isspace((unsigned char)*l)) { l++; n--; }
        while (n && isspace((unsigned char)l[n - 1])) n--;
        int rewrite = 0, text = 0;
        if (n >= 2 && l[0] == '[' && l[n - 1] == ']') {
            char sn[64];
            mods_norm_key(l + 1, n - 2, sn, sizeof sn);
            sect = !sn[0] || !strcmp(sn, "mods");
        } else if (sect && n && *l != ';' && *l != '#') {
            text = 1;
            const char *eq = NULL;
            for (size_t i = 0; i < n; i++) if (l[i] == '=') eq = l + i;
            char *k = eq ? malloc(2 * (size_t)(eq - l) + 6) : NULL;
            if (eq && !k) { free(want); free(out); return NULL; }
            if (k) {
                mods_norm_key(l, (size_t)(eq - l), k, 2 * (size_t)(eq - l) + 6);
                rewrite = !strcmp(k, want);
                free(k);
            }
        }
        size_t need = o + (rewrite ? kl + 8 : ce - s) + (e - ce) + 1 + kl + 32;
        if (need > cap) {
            char *g = realloc(out, need * 2);
            if (!g) { free(want); free(out); return NULL; }
            out = g; cap = need * 2;
        }
        if (rewrite) { o += (size_t)sprintf(out + o, "%s = %s", key, val); done = 1; }
        else { memcpy(out + o, ini + s, ce - s); o += ce - s; }
        memcpy(out + o, ini + ce, e - ce + (e < len)); o += e - ce + (e < len);   /* the line's own end */
        if (text) at = o;
        s = e < len ? e + 1 : len;
    }
    out[o] = 0;
    free(want);
    if (done) return out;
    size_t p = at != (size_t)-1 ? at : o;
    char *r = malloc(o + kl + 32 + 2 * strlen(nl));
    if (!r) { free(out); return NULL; }
    memcpy(r, out, p);
    size_t q = p;
    if (p && out[p - 1] != '\n') q += (size_t)sprintf(r + q, "%s", nl);     /* the last line had no end */
    if (at == (size_t)-1 && !sect) q += (size_t)sprintf(r + q, "[mods]%s", nl);
    q += (size_t)sprintf(r + q, "%s = %s%s", key, val, nl);
    memcpy(r + q, out + p, o - p + 1);
    free(out);
    return r;
}
