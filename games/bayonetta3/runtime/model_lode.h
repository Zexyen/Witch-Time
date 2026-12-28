/* Whether a model's LODE (its cutscene level) can stand in for LOD0 in play (issue 476). */
#pragma once
#include <stdint.h>
#include <string.h>

/* wmb = a .wmb file (WMB3) as the game keeps it in memory. Returns 1 when a mesh has under half of its LOD0 indices in LODE.
 * LODE is made for cutscenes, so a mesh only used in play can be a single triangle there: Luka's GameCoat has 23610 indices
 * in LOD0 and 3 in LODE. Tiny meshes don't count, as nobody would see them missing. */
static int lode_drops_mesh(const uint8_t *wmb, int lode) {
    enum { MESHES = 256, TINY = 100 };
    uint32_t h[20], count[2][MESHES] = {{0}};      /* LOD0, LODE */
    memcpy(h, wmb, sizeof h);
    if (h[0] != 0x33424d57) return 0;      /* "WMB3" */
    for (uint32_t i = 0; i < h[19]; i++) {
        int32_t lod[5];      /* name, level, first batch, parts' offset, parts */
        memcpy(lod, wmb + h[18] + sizeof lod * i, sizeof lod);
        if (lod[1] != 0 && lod[1] != lode) continue;
        for (int32_t k = 0; k < lod[4]; k++) {
            int32_t mesh, indices;
            memcpy(&mesh, wmb + lod[3] + 24 * k + 4, 4);
            memcpy(&indices, wmb + h[16] + 28 * (lod[2] + k) + 20, 4);
            if (mesh >= 0 && mesh < MESHES) count[lod[1] == lode][mesh] += indices;
        }
    }
    for (int m = 0; m < MESHES; m++) if (count[0][m] >= TINY && count[1][m] < count[0][m] / 2) return 1;
    return 0;
}
