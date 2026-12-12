/* runtime/mods_ini.h: config/mods.ini as tools/wtbuild/src/pchtxt.rs read_settings and norm_key read it (#253). The ini
 * text of pchtxt.rs's test settings_keys_and_build_ids gives the same switches here.
 *   clang -O2 -Wall -I runtime tests/mods_ini_test.c -o /tmp/mods_ini_test && /tmp/mods_ini_test */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mods_ini.h"

static int norm_is(const char *in, const char *want) {
    char out[256];
    mods_norm_key(in, strlen(in), out, sizeof out);
    if (strcmp(out, want)) printf("norm_key(\"%s\") = \"%s\", want \"%s\"\n", in, out, want);
    return !strcmp(out, want);
}

int main(void) {
    /* pchtxt.rs settings_keys_and_build_ids: c, cam off; "e/f.pchtxt :: #2", "g = a" on; h off; the rest not set */
    const char *ini = "\xef\xbb\xbf[mods]\ncam = off ; why\nb = on;x\nc=off\t#x\nx = maybe\n; y = off\n[other]\nd = off\n[ Mods ]\n"
                      "e/f.pchtxt  ::  #2 = Yes\ng = a = on\r\nh = 0\n";
    assert(mods_setting(ini, "cam") == 0);
    assert(mods_setting(ini, "c") == 0);
    assert(mods_setting(ini, "e/f.pchtxt :: #2") == 1);
    assert(mods_setting(ini, "g = a") == 1);
    assert(mods_setting(ini, "h") == 0);
    assert(mods_setting(ini, "b") == -1);         /* "on;x": no blank before ';' */
    assert(mods_setting(ini, "x") == -1);         /* maybe */
    assert(mods_setting(ini, "y") == -1);         /* a comment */
    assert(mods_setting(ini, "d") == -1);         /* [other] */
    assert(mods_setting(ini, "g") == -1);         /* the last '=' splits */
    /* norm_key, as pchtxt.rs's test has it */
    assert(norm_is("  Cam\\Exefs\\Main.pchtxt::Speed  ", "cam/exefs/main.pchtxt :: speed"));
    assert(norm_is("x  ::  #2", "x :: #2"));
    assert(norm_is("a :: b::c", "a :: b :: c"));
    /* the last line of a key wins; before any section counts; CR line ends; a key in other capitals */
    assert(mods_setting("a = on\r\n[mods]\r\nA = off\r\n", "a") == 0);
    assert(mods_setting("a = off\n[x]\n[mods]\na = on\n", "a") == 1);
    assert(mods_setting("Infinite-HP/exefs/HP.pchtxt :: Infinite HP = off", "infinite-hp/exefs/hp.pchtxt :: infinite hp") == 0);
    assert(mods_setting("", "a") == -1);
    /* a switch: its mod and file default on, its block as @enabled / @disabled */
    const char *keys[3] = {"m", "m/f.pchtxt", "m/f.pchtxt :: b"};
    assert(mods_switch_on("", keys, 1) == 1 && mods_switch_on("", keys, 0) == 0 && mods_switch_on(NULL, keys, 1) == 1);
    assert(mods_switch_on("m = off\n", keys, 1) == 0);
    assert(mods_switch_on("M/F.pchtxt = off\n", keys, 1) == 0);
    assert(mods_switch_on("m/f.pchtxt::B = on\n", keys, 0) == 1);
    assert(mods_switch_on("m = off\nm/f.pchtxt :: b = on\n", keys, 0) == 0);
    /* a key longer than any fixed buffer still matches whole */
    char long_ini[2100], long_key[2100];
    memset(long_key, 'k', 2000); long_key[2000] = 0;
    snprintf(long_ini, sizeof long_ini, "%s = off\n", long_key);
    assert(mods_setting(long_ini, long_key) == 0);
    long_key[1999] = 'j';
    assert(mods_setting(long_ini, long_key) == -1);
    /* writing: a line rewritten in place, a new one where it counts, line ends kept; what it writes reads back */
    static const struct { const char *in, *key; int on; const char *out; } w[] = {
        {NULL, "Infinite-HP", 0, "[mods]\nInfinite-HP = off\n"},
        {"", "a", 1, "[mods]\na = on\n"},
        {"[mods]\ninfinite-hp = on ; x\n[other]\nx = 1\n", "Infinite-HP", 0, "[mods]\nInfinite-HP = off\n[other]\nx = 1\n"},
        {"a = on\n[mods]\nA = off\n", "a", 1, "a = on\n[mods]\na = on\n"},
        {"[mods]\na = on\n\n[other]\nx = 1\n", "k", 0, "[mods]\na = on\nk = off\n\n[other]\nx = 1\n"},
        {"[other]\nx = 1", "k", 0, "[other]\nx = 1\n[mods]\nk = off\n"},
        {"[other]\nk = on\n", "k", 0, "[other]\nk = on\n[mods]\nk = off\n"},
        {"; mods\r\na = on\r\n[x]\r\n", "k", 1, "; mods\r\na = on\r\n[x]\r\n[mods]\r\nk = on\r\n"},
        {"[Mods]\n; only a comment\n", "k", 0, "[Mods]\n; only a comment\nk = off\n"},
        {"[mods]\n", "k", 0, "[mods]\nk = off\n"},
        {"Foo = on\n", "Foo", 0, "Foo = off\n[mods]\nFoo = off\n"},      /* text before any section: the data mods' reader skips it */
        {"\xef\xbb\xbf[prompts]\nxbox = X\n", "k", 0, "\xef\xbb\xbf[prompts]\nxbox = X\n[mods]\nk = off\n"},
        {"\xef\xbb\xbf", "k", 1, "\xef\xbb\xbf[mods]\nk = on\n"},
        {"[prompts]\rx = 1\r", "k", 0, "[prompts]\rx = 1\r[mods]\rk = off\r"},
        {"[mods]\ra = on", "k", 1, "[mods]\ra = on\rk = on\r"},
    };
    for (size_t i = 0; i < sizeof w / sizeof w[0]; i++) {
        char *o = mods_ini_set(w[i].in, w[i].key, w[i].on), nk[64];
        if (strcmp(o, w[i].out)) printf("mods_ini_set #%zu: got \"%s\"\n", i, o);
        assert(!strcmp(o, w[i].out));
        mods_norm_key(w[i].key, strlen(w[i].key), nk, sizeof nk);
        assert(mods_setting(o, nk) == w[i].on);
        free(o);
    }
    puts("mods_ini_test: ok");
    return 0;
}
