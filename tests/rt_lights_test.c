/* runtime/rt_lights.h: config/rt_lights.txt's parser and writer (areas, boxes, probes, ambient boxes, the text kept after the
 * numbers), the area hash, and both ways of Hotel Luigi compatibility (its parser is copied below as it is in HL).
 *   clang -O2 -Wall -I runtime tests/rt_lights_test.c -lm -o /tmp/rt_lights_test && /tmp/rt_lights_test */
#include <assert.h>
#include "rt_lights.h"

static FILE *text(const char *s) { FILE *f = tmpfile(); assert(f); fputs(s, f); rewind(f); return f; }
static int near(float a, float b) { return fabsf(a - b) < 1e-3f; }

/* Hotel Luigi's rt_rooms_load loop (feat/hardware-ray-tracing): what it takes of a file of ours */
static int hl_parse(FILE *f, int *rooms, int per_room[]) {
    char line[256]; int nl = 0; float v[11]; char nm[32];
    *rooms = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, " room %31s %f %f %f", nm, &v[0], &v[1], &v[2]) == 4 || (sscanf(line, " room %31s none", nm) == 1 && strstr(line, "none"))) per_room[(*rooms)++] = 0;
        else if (*rooms && sscanf(line, " point %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 7) { per_room[*rooms - 1]++; nl++; }
        else if (*rooms && sscanf(line, " spot %f %f %f %f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10]) == 11) { per_room[*rooms - 1]++; nl++; }
    }
    return nl;
}

static const char *b3_file =
    "# lights for the training room\n"
    "room train none area=p9a0_training box=10,0,-5,-10,8,5  # comment kept\n"
    "point 1 2 3  300 280 250  12 soft=0.5 start=1.5 name=key\n"
    "spot 0 5 0  0 0 0  30  100 100 100  20 name=top\n"
    "probe 2 1 0  20 20 30  8 wrap=0.25\n"
    "ambient 4 0 4  -4 3 -4  5 5 6 fade=0.5 name=fill\n"
    "\n"
    "room shibuya none area=0x7DDDCC76\n"
    "probe 0 0 0  1 1 1  4\n"
    "ambient 0 0 0  1 1 1  1 1 1\n"
    "room ph none area=p120\n"
    "room lamp_room 26.00 47.56 14.98  1 2 3 area=nothing_here\n"
    "point 29.6 42.5 15.0  3.0 2.3 1.5  14\n"
    "room nonesuch 1 2 3\n"
    "# the end\n";

int main(void) {
    /* the game's hash: zlib CRC-32, masked */
    assert(rt_crc32("123456789") == 0xcbf43926u);
    assert((rt_crc32("p9a0_training") & 0x7fffffffu) == 0x58722612u);

    RtRoom *rooms = calloc(RT_ROOMS, sizeof *rooms); int n; char *tail;
    FILE *f = text(b3_file);
    int nl = rt_rooms_parse(f, rooms, &n, &tail);
    fclose(f);
    assert(n == 5 && nl == 7);

    const RtRoom *r = &rooms[0];
    assert(!strcmp(r->name, "train") && r->any && r->na == 0 && r->n == 4);
    assert(r->area_kind == 2 && r->area == 0x58722612u);
    assert(r->has_box && near(r->box[0], -10) && near(r->box[2], -5) && near(r->box[3], 10) && near(r->box[4], 8) && near(r->box[5], 5));
    assert(!strcmp(r->tail, " area=p9a0_training box=10,0,-5,-10,8,5  # comment kept"));
    assert(r->pre && !strcmp(r->pre, "# lights for the training room\n"));
    const float *l = r->l[0];      /* point: soft and start from the options */
    assert(near(l[0], 1) && near(l[3], 300) && near(l[6], 12) && l[7] == 0 && l[12] == 0 && near(l[13], 0.5f) && near(l[14], 1.5f));
    assert(!strcmp(r->ltail[0], " soft=0.5 start=1.5 name=key"));
    l = r->l[1];                   /* spot */
    assert(l[7] == 1 && near(l[9], 0) && near(l[11], cosf(30 * 3.14159265f / 180)) && near(l[3], 100) && near(l[6], 20));
    l = r->l[2];                   /* probe */
    assert(l[12] == 3 && near(l[6], 8) && near(l[15], 0.25f));
    l = r->l[3];                   /* ambient: min / max sorted, fade */
    assert(l[12] == 4 && near(l[0], -4) && near(l[2], -4) && near(l[8], 4) && near(l[9], 3) && near(l[10], 4) && near(l[3], 5) && near(l[5], 6) && near(l[15], 0.5f));
    assert(near(rooms[1].l[0][15], 0.5f) && near(rooms[1].l[1][15], 1.0f));      /* the defaults: wrap 0.5, fade 1 */
    assert(rooms[1].area_kind == 2 && rooms[1].area == 0x7dddcc76u);
    assert(rooms[2].area_kind == 1 && rooms[2].area == 0x120u && rooms[2].n == 0);
    assert(rooms[3].na == 2 && !rooms[3].any && near(rooms[3].anchor[1][2], 3) && !strcmp(rooms[3].tail, " area=nothing_here"));
    assert(rooms[4].na == 1 && !rooms[4].any);      /* "none" inside a name is not the word */
    assert(tail && !strcmp(tail, "# the end\n"));

    /* activity: area (hash or phase) and box; a room states nothing -> always */
    uint32_t train[2] = {0x9a0u, 0x58722612u}, other[2] = {0x120u, 0x7dddcc76u};
    float in[3] = {0, 4, 0}, out[3] = {0, 9, 0};
    assert(rt_room_where(&rooms[0], 1, train, in) && !rt_room_where(&rooms[0], 1, train, out) && !rt_room_where(&rooms[0], 1, other, in));
    assert(!rt_room_where(&rooms[0], 0, train, in));      /* no area from the game: area= rooms stay dark */
    assert(rt_room_where(&rooms[1], 1, other, in) && !rt_room_where(&rooms[1], 1, train, in));
    assert(rt_room_where(&rooms[2], 1, other, in) && !rt_room_where(&rooms[2], 1, train, in));
    assert(rt_room_where(&rooms[4], 0, train, out));

    /* the writer keeps what F7 does not edit; a second read gives the same rooms */
    f = tmpfile(); assert(f);
    rt_rooms_write(f, rooms, n, tail);
    rewind(f);
    char all[4096]; size_t len = fread(all, 1, sizeof all - 1, f); all[len] = 0;
    assert(strstr(all, "room train none area=p9a0_training box=10,0,-5,-10,8,5  # comment kept\n"));
    assert(strstr(all, "point 1.00 2.00 3.00  300.00 280.00 250.00  12.0 soft=0.5 start=1.5 name=key\n"));
    assert(strstr(all, "probe 2.00 1.00 0.00  20.00 20.00 30.00  8.0 wrap=0.25\n"));
    assert(strstr(all, "ambient -4.00 0.00 -4.00  4.00 3.00 4.00  5.00 5.00 6.00 fade=0.5 name=fill\n"));
    assert(strstr(all, "room lamp_room  26.00 47.56 14.98  1.00 2.00 3.00 area=nothing_here\n"));
    assert(strstr(all, "# lights for the training room\nroom train"));
    rewind(f);
    RtRoom *again = calloc(RT_ROOMS, sizeof *again); int n2; char *tail2;
    assert(rt_rooms_parse(f, again, &n2, &tail2) == nl && n2 == n);
    for (int k = 0; k < n; k++) {
        assert(!strcmp(again[k].name, rooms[k].name) && again[k].n == rooms[k].n && again[k].area == rooms[k].area && again[k].area_kind == rooms[k].area_kind && !strcmp(again[k].tail, rooms[k].tail));
        for (int i = 0; i < rooms[k].n; i++) {
            assert(!strcmp(again[k].ltail[i], rooms[k].ltail[i]));
            for (int j = 0; j < 16; j++) assert(fabsf(again[k].l[i][j] - rooms[k].l[i][j]) < 0.01f);
        }
    }
    fclose(f);

    /* Hotel Luigi reads our file: every room, its point and spot lights in the right rooms, probe / ambient left as text */
    int hr, per[16];
    f = text(b3_file);
    assert(hl_parse(f, &hr, per) == 3 && hr == 5 && per[0] == 2 && per[1] == 0 && per[3] == 1);
    fclose(f);

    /* we read Hotel Luigi's file (an excerpt of its config/rt_lights.txt) */
    f = text("# Lights placed by hand for path tracing without the baked light\n"
             "#   room <name> <x y z of one of the game's fixed lamps there>\n\n"
             "room restaurant_entrance 26.00 47.56 14.98\n"
             "spot 27.2 47.2 13.7  28.6 42.0 11.8  75  5.0 4.5 3.8  14\n"
             "point 29.6 42.5 15.0  3.0 2.3 1.5  14\n\n"
             "room L008 -0.12 16.44 9.78\n"
             "point 0.04 2.04 1.95  6.56 6.28 5.71  9.0\n");
    RtRoom *hl = calloc(RT_ROOMS, sizeof *hl); int hn; char *ht;
    assert(rt_rooms_parse(f, hl, &hn, &ht) == 3 && hn == 2 && hl[0].na == 1 && hl[0].n == 2 && hl[1].n == 1 && !hl[0].area_kind && !hl[0].has_box && !hl[0].tail[0]);
    assert(near(hl[0].l[0][6], 14) && hl[0].l[0][7] == 1 && near(hl[1].l[0][3], 6.56f) && !ht);
    fclose(f);

    printf("rt_lights: all checks passed\n");
    return 0;
}
