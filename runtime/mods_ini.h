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
 * counts is rewritten as "key = on|off"; unless one of them is under a [mods] header, a line also goes under the last
 * [mods] (after its last line), or at the end under a new [mods], as the launcher's ini_set writes it: the data mods'
 * reader (nnfs.c rom_mods_init) reads [mods] only. ini NULL: no file yet. A BOM and the file's line ends (CRLF, CR, LF)
 * are kept. */
static char *mods_ini_set(const char *ini, const char *key, int on) {
    if (!ini) ini = "";
    const char *val = on ? "on" : "off", *nl = strstr(ini, "\r\n") ? "\r\n" : strchr(ini, '\r') ? "\r" : "\n";
    size_t kl = strlen(key), len = strlen(ini), at = (size_t)-1, o = 0, s = 0;
    size_t cap = len + kl + 64;
    char *want = malloc(2 * kl + 6), *out = malloc(cap);
    if (!want || !out) { free(want); free(out); return NULL; }
    mods_norm_key(key, kl, want, 2 * kl + 6);
    if (!strncmp(ini, "\xef\xbb\xbf", 3)) { memcpy(out, ini, 3); o = s = 3; }
    int sect = 1, in_mods = 0, done_mods = 0;               /* in_mods: under a [mods] header (not text before any section) */
    while (s < len) {
        size_t e = s + strcspn(ini + s, "\r\n");             /* the line's text ends here */
        size_t end = e < len ? (ini[e] == '\r' && ini[e + 1] == '\n' ? 2 : 1) : 0;
        const char *l = ini + s;
        size_t n = e - s;
        while (n && isspace((unsigned char)*l)) { l++; n--; }
        while (n && isspace((unsigned char)l[n - 1])) n--;
        int rewrite = 0;
        if (n >= 2 && l[0] == '[' && l[n - 1] == ']') {
            char sn[64];
            mods_norm_key(l + 1, n - 2, sn, sizeof sn);
            sect = !sn[0] || !strcmp(sn, "mods");
            in_mods = !strcmp(sn, "mods");
        } else if (sect && n && *l != ';' && *l != '#') {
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
        size_t need = o + (rewrite ? kl + 8 : e - s) + end + 1;
        if (need > cap) {
            char *g = realloc(out, need * 2);
            if (!g) { free(want); free(out); return NULL; }
            out = g; cap = need * 2;
        }
        if (rewrite) { o += (size_t)sprintf(out + o, "%s = %s", key, val); done_mods |= in_mods; }
        else { memcpy(out + o, ini + s, e - s); o += e - s; }
        memcpy(out + o, ini + e, end); o += end;
        if (in_mods && (n || at == (size_t)-1)) at = o;      /* after [mods]'s header, then after each of its lines */
        s = e + end;
    }
    out[o] = 0;
    free(want);
    if (done_mods) return out;
    size_t p = at != (size_t)-1 ? at : o;
    char *r = malloc(o + kl + 32 + 3 * strlen(nl));
    if (!r) { free(out); return NULL; }
    memcpy(r, out, p);
    size_t q = p;
    if (p > (out[0] == '\xef' ? 3u : 0u) && out[p - 1] != '\n' && out[p - 1] != '\r') q += (size_t)sprintf(r + q, "%s", nl);   /* the line before had no end */
    if (at == (size_t)-1) q += (size_t)sprintf(r + q, "[mods]%s", nl);
    q += (size_t)sprintf(r + q, "%s = %s%s", key, val, nl);
    memcpy(r + q, out + p, o - p + 1);
    free(out);
    return r;
}
