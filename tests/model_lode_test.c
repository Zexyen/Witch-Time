/* games/bayonetta3/runtime/model_lode.h on a small .wmb with Luka's three meshes (issue 476). */
#include <assert.h>
#include <stdio.h>
#include "model_lode.h"

static uint32_t f[256];
/* two levels of three parts each, one a mesh: the indices of LOD0, then those of LODE */
static const uint8_t *model(const uint32_t n[6]) {
    enum { BATCHES = 80, LODS = 260, PARTS = 300 };
    memset(f, 0, sizeof f);
    f[0] = 0x33424d57; f[16] = BATCHES; f[17] = 6; f[18] = LODS; f[19] = 2;
    for (uint32_t l = 0; l < 2; l++) {
        uint32_t lod[5] = {0, l ? 5 : 0, 3 * l, PARTS + 72 * l, 3};
        memcpy(f + (LODS + 20 * l) / 4, lod, sizeof lod);
        for (uint32_t m = 0; m < 3; m++) {
            f[(PARTS + 72 * l + 24 * m + 4) / 4] = m;
            f[(BATCHES + 28 * (3 * l + m) + 20) / 4] = n[3 * l + m];
        }
    }
    return (const uint8_t *)f;
}

int main(void) {
    assert(lode_drops_mesh(model((uint32_t[]){30000, 24000, 23610, 60000, 48000, 3}), 5));       /* Luka's GameCoat */
    assert(lode_drops_mesh(model((uint32_t[]){30000, 24000, 23610, 60000, 48000, 0}), 5));       /* not there at all */
    assert(!lode_drops_mesh(model((uint32_t[]){30000, 24000, 23610, 60000, 48000, 47000}), 5));  /* a finer one */
    assert(!lode_drops_mesh(model((uint32_t[]){30000, 24000, 23610, 30000, 24000, 18000}), 5));  /* a bit lighter */
    assert(!lode_drops_mesh(model((uint32_t[]){30000, 24000, 24, 60000, 48000, 0}), 5));         /* too small to see */
    model((uint32_t[]){30000, 24000, 23610, 60000, 48000, 3}); f[0] = 0;
    assert(!lode_drops_mesh((const uint8_t *)f, 5));                                             /* not a WMB3 */
    puts("model_lode_test: all checks passed");
    return 0;
}
