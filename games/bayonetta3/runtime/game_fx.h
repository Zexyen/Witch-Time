#ifndef B3_GAME_FX_H
#define B3_GAME_FX_H
/* What the renderer knows of Bayonetta 3: affogato/runtime/nvn_vk_game_fx.h includes this first and fills in the rest. */

/* Issue 86: the fragment stages the option film_grain acts on, by the hash of their machine code (found by translating every
 * pixel shader of the game's archives: 4 of 5,485 have the grain, none shares these hashes). The four tonemap stages draw the
 * grain as colour * (1 + (0.5 - noise) * c4[13]), so 0 there removes it and keeps the vignette; the jitter (c4[12]) then moves
 * nothing. A mod's own shader is not recognised.
 * Issue 118: FX_DOWN, filterdownsample.pso and filterbloomwithdownsample.pso (shader.dat): the bloom's first step reads the
 * finished scene, where FSR runs (nvn_vk_fsr.c); the tonemaps are its fallback.
 * Issue 348: FX_RESOLVE, FilterShaderResolveWithHalf.pso: the one draw between the opaque and the transparent scene (nvn_vk_ao.c). */
#define game_stage_fx game_stage_fx
static int game_stage_fx(uint64_t h) {
    return h == 0x44931dbda608639dULL || h == 0x48c1d6be354413c1ULL || h == 0xe84083dddb26435cULL || h == 0xe3b5d8050915b977ULL ? FX_GRAIN
         : h == 0x1a41284bacd70a1cULL || h == 0xa6fbe1d9cb8d40e5ULL ? FX_DOWN : h == 0x89a1fad9a86ac3ceULL ? FX_RESOLVE : 0;
}
/* These full-screen filters spend most of their GPU time stepping through the short-shader dispatcher at 4K.
 * ResolveWithHalf has no branch around any of its quad snapshots; MergeFogs has only forward jumps and no quad shuffles. */
#define game_fs_in_order game_fs_in_order
static int game_fs_in_order(int code_len, uint64_t hash) {
    return (code_len == 1040 && hash == 0x89a1fad9a86ac3ceULL) || (code_len == 5968 && hash == 0x1e227fc7f1b56424ULL);
}

#define GAME_AO_RESOLVE 1
#define GAME_AO_POWER "3.3"                        /* the scene is linear light */
#define GAME_TESS_LONE_LANE 1                      /* #207: the clouds' displacement */
#define GAME_PIXEL_FRAGCOORD 1                     /* the clouds read the depth in blocks without it, so the player's outline did too (#478) */
#define GAME_RS_FLOOR 1.0f                         /* an upscaler's quality mode never draws the scene below 900p */
#define GAME_FINISH_WAIT 1                         /* every nvnQueueFinish waits for the GPU, as in every release */
#define GAME_VRC_MIN 512                           /* R2: promote 512B..4KB static meshes off the stream ring (-25% ring memcpy) */
#endif
