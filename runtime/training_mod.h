/* [witchtime] Built-in mod: infinite enemy HP in the training room (issue #214, docs/RE_NOTES.md section 11).
 *
 * Activated by config/mods.ini ([mods] training-infinite-hp = on, toggled in the launcher's Mods menu) or
 * WT_TRAINING_INF_HP=1, off by default. Only active while the current phase is 0x9a0 and its sub-phase is
 * "p9a0_training" (hash 0x58722612) — never in p9a0_DemonRodin_Battle, p9a0_shop, or any story / side /
 * Witch Trial chapter.
 *
 * Uses EmBase's own minimum-HP floor (+0xddc8, checked by EmBase::applyDamage 0x71000d0750, EmBase::subHp
 * 0x7100083618, and 0x71000d3da4) set to max_hp / 2 (or max_hp when max_hp < 4) so even massive single hits
 * cannot kill an enemy or trigger the 1-HP execution state while old_hp - new_hp stays positive for gauge/score
 * gain, and refills hp (+0x16b0) to max_hp (+0x16b4) each frame. Clears the floor and stops refilling when
 * p9a0_training requests a despawn (vtable[808]/[824] -> +0x23830 / +0x23834 / +0x160a0 bit 15) so cycling
 * between Stratus, Floccus, and No Enemy works normally. */
#pragma once
#include <stdint.h>

#define WT_MOD_TRAINING_INF_HP_KEY "training-infinite-hp"

#define WT_PHASE_TRAINING          0x9a0u
#define WT_SUBPHASE_TRAINING_HASH  0x58722612u /* crc32("p9a0_training") & 0x7fffffff */

#define WT_ADDR_PHASE              0x7104d72f0cull /* +0x00 u32 phase, +0x04 u32 sub-phase hash */
#define WT_ADDR_SCENE              0x71024c1dc0ull /* +0x70 head node, +0x78 sentinel node (node: +0 ent, +0x10 next) */
#define WT_ADDR_EMBASE_RTTI_GOT    0x710249c3c8ull /* GOT slot -> EmBase::TypeInfo (0x71024b9e40) */

#define WT_ENT_FLAGS_OFF           44ull       /* u8: bits 0..1 set = dead / destroying (vtable[936], 0x71005a1900) */
#define WT_ENT_OBJ_OFF             96ull       /* Behavior* */
#define WT_VT_GET_RTTI_OFF         248ull      /* vtable[+0xf8]: getTypeInfo() -> TypeInfo* */

#define WT_EM_HP_OFF               0x16b0ull   /* s32 hp (5808) */
#define WT_EM_MAX_HP_OFF           0x16b4ull   /* s32 max_hp (5812) */
#define WT_EM_MIN_HP_OFF           0xddc8ull   /* s32 min_hp floor (56776) */
#define WT_EM_DESPAWN_FLAGS_OFF    0x160a0ull  /* u32: bit 15 (0x8000) set on forced despawn */
#define WT_EM_DESPAWN_REQ1_OFF     0x23830ull  /* u32: set to 1 by vtable[808] (0x7100069c18) */
#define WT_EM_DESPAWN_REQ2_OFF     0x23834ull  /* u32: set to 1 by vtable[824] (0x7100069c40) */

static inline int wt_is_training_room(uint32_t phase, uint32_t subphase_hash) {
    return phase == WT_PHASE_TRAINING && subphase_hash == WT_SUBPHASE_TRAINING_HASH;
}

static inline int wt_training_ascii_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return *a == 0 && *b == 0;
}

/* Matches tools/wtbuild/src/pchtxt.rs truthy values for config/mods.ini (default off when missing/other). */
static inline int wt_training_mod_val_on(const char *v) {
    if (!v) return 0;
    while (*v == ' ' || *v == '\t') v++;
    char buf[16];
    int n = 0;
    while (v[n] && v[n] != ' ' && v[n] != '\t' && v[n] != '\r' && v[n] != '\n' && n < (int)(sizeof buf - 1)) {
        buf[n] = v[n];
        n++;
    }
    buf[n] = 0;
    return wt_training_ascii_eq_ci(buf, "on") || wt_training_ascii_eq_ci(buf, "1") ||
           wt_training_ascii_eq_ci(buf, "yes") || wt_training_ascii_eq_ci(buf, "true") ||
           wt_training_ascii_eq_ci(buf, "enabled");
}

/* Updates one EmBase enemy's HP and minimum-HP floor for a training-room frame.
 * Returns 1 if the enemy is protected (active), 0 if left alone (dead or despawning). */
static inline int wt_training_enemy_step(int32_t *hp, int32_t max_hp, int32_t *min_hp,
                                         uint32_t despawn_req1, uint32_t despawn_req2,
                                         uint32_t despawn_flags, uint8_t ent_flags) {
    if (ent_flags & 3u) return 0;
    if (despawn_req1 || despawn_req2 || (despawn_flags & 0x8000u)) {
        if (*min_hp != 0) *min_hp = 0;
        return 0;
    }
    if (*hp <= 0 || max_hp <= 0) return 0;
    int32_t floor_hp = max_hp >= 4 ? (max_hp / 2) : max_hp;
    if (*min_hp < floor_hp) *min_hp = floor_hp;
    if (*hp < max_hp) *hp = max_hp;
    return 1;
}
