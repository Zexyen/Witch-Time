/* runtime/training_mod.h: training-room detection, mods.ini parsing, and enemy HP floor/refill policy.
 *   clang -O2 -Wall -I runtime tests/training_mod_test.c -o /tmp/training_mod_test && /tmp/training_mod_test */
#include <assert.h>
#include <stdio.h>
#include "training_mod.h"

int main(void) {
    /* Only p9a0_training matches; other p9a0 sub-phases (Rodin, Gates of Hell, Ch 1 intro) and other phases do not. */
    assert(wt_is_training_room(0x9a0u, 0x58722612u) == 1);
    assert(wt_is_training_room(0x9a0u, 0x7a507082u) == 0); /* p9a0_DemonRodin_Battle */
    assert(wt_is_training_room(0x9a0u, 0x12fe1475u) == 0); /* p9a0_shop */
    assert(wt_is_training_room(0x9a0u, 0x0a340766u) == 0); /* p9a0_ch01_start */
    assert(wt_is_training_room(0x120u, 0x58722612u) == 0);
    assert(wt_is_training_room(0x9c0u, 0x58722612u) == 0); /* Witch Trials */

    /* mods.ini truthy parsing (default off). */
    assert(wt_training_mod_val_on("on") == 1);
    assert(wt_training_mod_val_on("ON") == 1);
    assert(wt_training_mod_val_on(" 1 ") == 1);
    assert(wt_training_mod_val_on("Yes") == 1);
    assert(wt_training_mod_val_on("TRUE") == 1);
    assert(wt_training_mod_val_on("enabled") == 1);
    assert(wt_training_mod_val_on("off") == 0);
    assert(wt_training_mod_val_on("0") == 0);
    assert(wt_training_mod_val_on("false") == 0);
    assert(wt_training_mod_val_on("") == 0);
    assert(wt_training_mod_val_on(NULL) == 0);

    /* Healthy enemy: sets min_hp floor to max_hp / 2 and keeps hp at max_hp. */
    int32_t hp = 1000, min_hp = 0;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 0, 0, 0, 0) == 1);
    assert(hp == 1000 && min_hp == 500);

    /* Damaged enemy (clamped at floor during hit): refills to max_hp next frame, preserves floor. */
    hp = 500;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 0, 0, 0, 0) == 1);
    assert(hp == 1000 && min_hp == 500);

    /* Small max_hp (< 4): floor equals max_hp so HP never hits 0. */
    hp = 2; min_hp = 0;
    assert(wt_training_enemy_step(&hp, 3, &min_hp, 0, 0, 0, 0) == 1);
    assert(hp == 3 && min_hp == 3);

    /* Higher existing min_hp is not lowered. */
    hp = 900; min_hp = 800;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 0, 0, 0, 0) == 1);
    assert(hp == 1000 && min_hp == 800);

    /* Forced despawn when cycling training enemy mode (vtable[808]/[824]): clears floor and skips refill. */
    hp = 600; min_hp = 500;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 1, 0, 0, 0) == 0);
    assert(hp == 600 && min_hp == 0);

    hp = 600; min_hp = 500;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 0, 1, 0, 0) == 0);
    assert(hp == 600 && min_hp == 0);

    hp = 600; min_hp = 500;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 0, 0, 0x8000u, 0) == 0);
    assert(hp == 600 && min_hp == 0);

    /* Dead or destroying entities are never resurrected. */
    hp = 0; min_hp = 0;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 0, 0, 0, 0) == 0);
    assert(hp == 0 && min_hp == 0);

    hp = 500; min_hp = 0;
    assert(wt_training_enemy_step(&hp, 1000, &min_hp, 0, 0, 0, 1) == 0);
    assert(hp == 500 && min_hp == 0);

    puts("training_mod: ok");
    return 0;
}
