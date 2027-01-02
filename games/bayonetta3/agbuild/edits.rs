//! Bayonetta 3's edits of the lifted program: the functions that go to the game library, the statements it changes and the
//! instruction patches. docs/RE_NOTES.md has the addresses.

use crate::lifter::eh::NativeEdit;
use crate::lifter::Image;
use crate::util::hx;

/// [witchtime] Game functions whose direct calls (BL) go to a host function instead (runtime/game_shim_eh.c); the lifted
/// body stays (indirect calls, the check AG_HOSTFN_CHECK=1). 0x7100b382c0: splits a 32-bit value into its even and odd
/// bits with three bit reversals and a 32-step loop; a tree walk of B3 calls it so often that the main thread spent
/// 115-130 ms a frame in it in trains of frames in Tokyo. 0x7100d02de0: the main loop's frame-rate mode setter (one
/// caller, 0x7100670c4c; 0 = 60 fps, 1 = 30, 2 = 15): 1 becomes 0 by default so cutscenes/menus run at 60 / frame_rate; 0x7100c1f600: the per-frame
/// clock, whose fixed step is scaled to real time.
/// The last five are the Options screen's fifth tab (docs/RE_NOTES.md section 8, "The fifth tab").
pub const HOST_OVERRIDES: &[(i64, &str)] = &[
    (0x7100b382c0, "morton_split32"),
    (0x7100d03ac0, "sort48"),
    (0x7100cca690, "euler_to_quat"),
    (0x7100d02de0, "fps_mode_set"),
    (0x7100d02e10, "fps_mode_get"),
    (0x7100cfd7ac, "gfx_mode_apply"),
    (0x7100c1f600, "frame_clock"),
    (0x71007e1fe4, "quad_walk"),
    (0x7100b20a20, "main_pass"),
    (0x710067037c, "step_kind"),
    (0x710009fe38, "on_ground"),
    (0x7100983610, "rebind_pads"),
    (0x710095f464, "rebind_menu_pads"),
    (0x7100b22cc0, "prompt_number"),
    (0x7100b22ee0, "action_mask"),
    (0x7100b31b60, "control_type"),
    (0x7100c0f960, "text_symbol"),
    (0x710070a740, "screen_docked"),
    (0x710070a760, "screen_handheld"),
    (0x7100d01380, "gfx_setup"),
    (0x7100cba90c, "camera_perspective"),
    (0x7100cba97c, "camera_fov"),
    (0x7100cba384, "camera_view"),
    (0x7100c0ef04, "ui_element"),
    (0x7100d02d70, "screen_w"),
    (0x7100a6f5a0, "aim_pos"),
    (0x7100d02d90, "target_w"),
    (0x7100d04414, "clip_cmd"),
    (0x7100d07610, "ui_ortho"),
    (0x7100c025a4, "capture_quad"),
    (0x7100c00b98, "gauss_quad"),
    (0x7100c1656c, "ui_pos"),
    (0x7100bfcf70, "ui_w"),
    (0x7100bfcf80, "ui_h"),
    (0x7100d02db0, "target_h"),
    (0x7100bd563c, "model_lod"),
    (0x7100bd2034, "model_frame"),
    (0x7100bcf4dc, "event_model"),
    (0x7100b90780, "effect_play"),
    (0x7100cb9440, "cam_upload"),
    (0x7100d17d44, "palette_upload"),
    (0x7100c0f6d0, "ui_file"),
    (0x7100aa4c64, "tabs_ctor"),
    (0x7100aa4de4, "tabs_dtor"),
    (0x7100aa5718, "tabs_select"),
    (0x7100a32390, "options_list"),
    (0x71006d3bb4, "res_select"),
    (0x7100b2a6c0, "chapter_record_save"),
    (0x7100b2c740, "side_chapter_record_save"),
    (0x7100b2cf90, "weapon_unlock"),
    (0x7100b2d050, "demon_unlock"),
];

/// [witchtime] aspect ratios: a sprite in the UI's screen mode (+0x4c = 1: the dims, 16 x 9 or 100 x 100 in their layouts) is as
/// large as the screen, 1280.0 and 720.0, immediates, in these functions (0x7100c15ae4, 0x7100c180xx, 0x7100c190fc,
/// 0x7100c19590 ...). Each load (pc, register) gets the UI's size from the game library instead (game_shim_eh.c
/// ag_ui_w_bits, ag_ui_h_bits), checked against the expected statement so another binary keeps its own.
const UI_SIZE_SITES: &[(i64, u32)] = &[
    (0x7100c15b78, 9),
    (0x7100c15bd8, 8),
    (0x7100c1818c, 8),
    (0x7100c181dc, 8),
    (0x7100c19108, 8),
    (0x7100c19110, 8),
    (0x7100c19250, 8),
    (0x7100c19270, 8),
    (0x7100c19330, 8),
    (0x7100c19350, 8),
    (0x7100c19688, 9),
    (0x7100c19694, 9),
    (0x7100c19d18, 8),
    (0x7100c19d30, 8),
    (0x7100c19df4, 8),
    (0x7100c19e0c, 8),
    (0x7100c19ea4, 10),
    (0x7100c19f00, 10),
    (0x7100c19f64, 10),
    (0x7100c19fd8, 8),
    (0x7100c1a06c, 10),
    (0x7100c1a0e8, 10),
    (0x7100c1a108, 8),
    (0x7100c1a1a4, 8),
    (0x7100c1a610, 10),
    (0x7100c1a628, 10),
    (0x7100c1a6c8, 10),
    (0x7100c1a6ec, 10),
    (0x7100c1a7d4, 10),
    (0x7100c1a7f4, 8),
    (0x7100c1a808, 8),
    (0x7100c1a8f4, 8),
];

/// [witchtime] aspect ratios: markers kept on screen (0x71009a81f4, 0x71009b0444) place themselves at 0..1 of the screen times
/// its size, clamped, which is a position from the UI's left edge. Their position (pc; x and y registers) gets the UI's
/// left and top edge (game_shim_eh.c ag_ui_mark) just before it is stored; the operand names the statement expected.
const UI_MARK_SITES: &[(i64, u32, u32, &str)] = &[(0x71009a83e8, 1, 0, "&c->v[1]"), (0x71009b05fc, 8, 0, "&c->v[8]")];

/// [witchtime] frame rates above 60: smoothings x += k (T - x) a frame, which closed in twice as fast at 120. The k (its
/// float register) is made the k of this update's step just before the statement at pc (game_shim_eh.c, the function
/// named); the text names the statement expected. The chapter select: 0x710091f1c8, the ring drawn (aim + 80) easing to
/// the aim (aim + 16) at 0.3 a frame while the stick moves it, 0.05 .. 0.15 after a d-pad hop to a chapter.
/// Issue 485: 0x7100626308, the camera's easing to its goal, for every camera of the game. The modes set the rate per frame
/// (+0x328 / +0x338) and none takes the step, so the camera got stiffer the higher the frame rate. The k of the eye
/// (0x7100626410), the target (0x7100626428) and the rest (0x710062643c: up, roll, field of view) are each eased where
/// they're used, after the eye's and target's own factors; 0x71006264e8 is the easing of the rate itself.
/// The table also serves issue 223: 0x710082064c stores an object's default draw cutoff (0.05 of the screen) from w11,
/// which model_lod = highest shrinks for the puff under the flower groups (game_shim_eh.c lod_cut).
/// And issue 404, the mouse camera: 0x710063c148 turns the gameplay camera by the right stick (docs/RE_NOTES.md section 9).
/// 0x710063c4bc: the stick just loaded (s1 x, s0 y), where a moving mouse counts as a stick in use; 0x710063c7c4: the
/// frame's pitch (s9) and yaw (s0) from the stick, where the mouse's angle is added (game_shim_eh.c mouse_cam).
/// And issue 453: 0x7100199128, the ridden spider's jump off a wall, where its ray for the wall has just answered in w0
/// (game_shim_eh.c wall_held).
/// And issue 487, the cloth and hair tick 0x71008132f8. Gravity, wind and the joints take the step there, but these don't:
/// the pull to where the parent bone wants a joint (0x710081379c) and to the animated pose (0x71008142d0), the sway's phase
/// (0x710081395c) and push (0x71008139b4), and how much of a bend past its limit is kept (0x7100814af4).
/// And issue 489: 0x7100422b9c, where the count of the demon's combo finisher is tested for 44, the frame the purple flash
/// plays (game_shim_eh.c combo_light).
/// And the floors that break away in Ginnungagap, St4FloorGimmick (its update is 0x71003667c0, one routine for each kind of
/// floor). They count whole frames for everything: the wait before a piece breaks off, gravity, the fall and the tilt. What looks
/// like a step there (the virtual call at +0x130) always answers 1.0. First the fall and the tilt, four adds a routine, then
/// every use of that 1.0 (game_shim_eh.c fall_step).
/// And issue 497: 0x71008ddda4, where the credits let the game run again behind the black screen (game_shim_eh.c credits_hold).
const FPS_EASE_SITES: &[(i64, &str, i32, &str)] = &[
    (0x710091f1c8, "fps_ease", 1, "&c->v[1], 0, F_MLA"),
    (0x7100626410, "fps_ease", 1, "v_f3e(&c->v[1], &c->v[2], &c->v[1], 0, F_MUL, 0, 4);"),
    (0x7100626428, "fps_ease", 2, "v_f3e(&c->v[2], &c->v[3], &c->v[2], 0, F_MUL, 0, 4);"),
    (0x710062643c, "fps_ease", 0, "cond_f(&fl, 12) ? c->v[8].f[0] : c->v[0].f[0]"),
    (0x71006264e8, "fps_ease", 2, "fnan32(c->v[0].f[0] * c->v[2].f[0])"),
    (0x710082064c, "lod_cut", 11, "wr32(a, (uint32_t)c->x[11]);"),
    (0x710063c4bc, "mouse_cam", 0, "fcmp_f(&fl, (double)c->v[0].f[0], (double)c->v[11].f[0]);"),
    (0x710063c7c4, "mouse_cam", 1, "adds32_f(&fl, (uint32_t)c->x[21]"),
    (0x7100199128, "wall_held", 0, "c->x[25] = (uint32_t)(0U | (uint32_t)c->x[0]);"),
    (0x7100cc379c, "fps_rumble_rem", 0, "c->x[12] = (uint32_t)((uint32_t)c->x[12] - 2ULL);"),
    (0x7100cc3800, "fps_rumble_rem", 0, "c->x[12] = (uint32_t)((uint32_t)c->x[12] - 2ULL);"),
    (0x710081379c, "cloth_ease", 0, "fnan32((float)1.0);"),
    (0x710081395c, "cloth_scale", 0, "fnan32(c->v[1].f[0] + c->v[0].f[0])"),
    (0x71008139b4, "cloth_scale", 1, "v_f3e(&c->v[0], &c->v[0], &c->v[1], 0, F_MUL, 0, 4);"),
    (0x71008142d0, "cloth_ease", 0, "v_f3e(&c->v[1], &c->v[2], &c->v[0], 0, F_MLA, 0, 4);"),
    (0x7100814af4, "cloth_keep", 3, "fnan32(c->v[0].f[0] * c->v[3].f[0])"),
    (0x7100422b9c, "combo_light", 8, "adds32_f(&fl, (uint32_t)c->x[8], ~(uint32_t)44ULL, 1)"),
    (0x71008ddda4, "credits_hold", 25, "wr32(a, (uint32_t)c->x[8]);"),
    (0x7100367254, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100367264, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100367274, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100367280, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[2].f[0])"),
    (0x7100367d00, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100367d0c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100367d1c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100367d28, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[2].f[0])"),
    (0x7100368b7c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100368b8c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100368b9c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100368ba8, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[2].f[0])"),
    (0x7100369d3c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100369d4c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100369d5c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x7100369d68, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[2].f[0])"),
    (0x710036a6bc, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036a6cc, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036a6dc, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036a6e8, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[2].f[0])"),
    (0x710036b47c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036b48c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036b49c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036b4a8, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[2].f[0])"),
    (0x710036c930, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036c940, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036c950, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[1].f[0])"),
    (0x710036c95c, "fall_step", 0, "fnan32(c->v[0].f[0] + c->v[2].f[0])"),
    (0x7100367240, "fall_step", 0, "* c->v[0].f[0])"),
    (0x71003675ac, "fall_step", 0, "- c->v[0].f[0])"),
    (0x7100367cc8, "fall_step", 0, "* c->v[0].f[0])"),
    (0x7100368b68, "fall_step", 0, "* c->v[0].f[0])"),
    (0x7100368e78, "fall_step", 0, "* c->v[0].f[0])"),
    (0x7100369d28, "fall_step", 0, "* c->v[0].f[0])"),
    (0x710036a0b0, "fall_step", 0, "* c->v[0].f[0])"),
    (0x710036a49c, "fall_step", 0, "- c->v[0].f[0])"),
    (0x710036a510, "fall_step", 0, "- c->v[0].f[0])"),
    (0x710036a57c, "fall_step", 0, "- c->v[0].f[0])"),
    (0x710036a6a8, "fall_step", 0, "(c->v[0].f[0] *"),
    (0x710036a718, "fall_step", 0, "(c->v[0].f[0] *"),
    (0x710036b468, "fall_step", 0, "* c->v[0].f[0])"),
    (0x710036b7b0, "fall_step", 0, "* c->v[0].f[0])"),
    (0x710036c91c, "fall_step", 0, "* c->v[0].f[0])"),
    (0x710036cccc, "fall_step", 0, "* c->v[0].f[0])"),
];

/// [witchtime] frame rates above 60: hardcoded -1/60 float countdowns whose store uses a computed address
/// ([x8 + 0] == [x19 + 7964] in 7100590924 and [x10 + 0] == [x0 + 268] in 71007438a8), which the generic
/// matcher in lifter/fps.rs does not pair with the earlier load. Every incoming path sets the base register
/// before the shared FADD; scaling only the FADD operand preserves v1 and uses the existing Android `fpsfs`
/// native handler. (entry, op_pc, store_key, base_reg, step_reg)
const FPS_COMPUTED_SITES: &[(i64, i64, i64, u32, u32)] = &[
    (0x7100590924, 0x7100590998, 0x71005909a0, 8, 1),
    (0x71007438a8, 0x7100743be8, 0x7100743bf0, 10, 1),
];

fn fps_computed_patch(stmt: &str, store_key: i64, base_reg: u32, step_reg: u32) -> Option<String> {
    let want = format!(
        "{{ float t = fnan32(c->v[0].f[0] + c->v[{}].f[0]); vzero(&c->v[0]); c->v[0].f[0] = t; }}",
        step_reg
    );
    if stmt != want {
        return None;
    }
    Some(format!(
        "{{ float t = fnan32(c->v[0].f[0] + (c->v[{}].f[0] * fps_fs(c, 0x{}ULL, c->x[{}] + (uint64_t)0LL))); vzero(&c->v[0]); c->v[0].f[0] = t; }}",
        step_reg,
        hx(store_key),
        base_reg
    ))
}

/// [witchtime] B3's two attachment-effect updates blend neighbouring transforms.
/// After a model change (e.g being turned into Cereza), the owner can still be live but a lookup can return null anyway.
/// Reuse the update's lost-owner path if either matrix is missing.
/// This makes a timing issue less likely, especially when playing at higher frame-rates.
fn guard_attachment_blend(im: &Image, entry: i64, lines: &mut [(i64, String)]) -> bool {
    const UPDATES: &[i64] = &[0x7100c8b6c8, 0x7100c8bb44];
    // Guest byte offsets from either update's entry.
    const OWNER_CHECK: i64 = 0x28;
    const LOST_OWNER: i64 = 0x8c;
    const FIRST_MATRIX_LOAD: i64 = 0x1bc;
    const LDR_Q0_FROM_X23: u32 = 0x3dc002e0;

    if !im.game || !UPDATES.contains(&entry) {
        return false;
    }
    let cleanup = format!("goto L_{};", hx(entry + LOST_OWNER));
    let owner_check = format!("if ((uint32_t)c->x[0] == 0) {}", cleanup);
    if !lines.iter().any(|(pc, stmt)| *pc == entry + OWNER_CHECK && stmt == &owner_check) {
        return false;
    }
    if let Some((pc, stmt)) = lines.iter_mut().find(|(pc, _)| *pc == entry + FIRST_MATRIX_LOAD) {
        if im.word(*pc) == LDR_Q0_FROM_X23 {
            *stmt = format!("if (!c->x[23] || !c->x[0]) {} {}", cleanup, stmt);
            return true;
        }
    }
    false
}

/// [witchtime] #322: WMB3 material init (f_7100bcd2e8) allocates paramGroups ([x19 + 96], count at [x19 + 104]) from
/// material + 0x24, then allocates paramBuffers ([x19 + 112]) from material + 0x14 and loops x24 = 0 .. bufs * 16
/// reading [x27 + x24] from paramGroups without a null or bounds check. Modded WMBs (e.g. Bayonetta 2 Cutscene Watch's
/// nullMat) can ship +0x14 = 1 with +0x24 = 0; emulators that return 0 on unmapped reads skip via `cbz x8`, while a
/// native read of 0x0 faults (exit code 4). Exit the loop when paramGroups is null or x24 reaches [x19 + 104] * 16.
/// The loop's exit branch is found by its word (b.eq LOOP_EXIT), not its text: the flags' text depends on Fn::fl.
fn guard_material_param_groups(im: &Image, entry: i64, lines: &mut [(i64, String)]) -> bool {
    const ENTRY: i64 = 0x7100bcd2e8;
    const LOOP_EXIT_BRANCH: i64 = 0x7100bcd488;
    const LOOP_EXIT: i64 = 0x7100bcd518;
    const PARAM_GROUPS_LOAD: i64 = 0x7100bcd48c;
    const PARAM_GROUP_DATA_LOAD: i64 = 0x7100bcd490;
    const B_EQ_LOOP_EXIT: u32 = 0x54000480;
    const LDR_X27_X19_96: u32 = 0xf940327b;
    const LDR_X8_X27_X24: u32 = 0xf8786b68;

    if !im.game || entry != ENTRY {
        return false;
    }
    let done = format!("goto L_{};", hx(LOOP_EXIT));
    if !lines.iter().any(|(pc, stmt)| *pc == LOOP_EXIT_BRANCH && im.word(*pc) == B_EQ_LOOP_EXIT && stmt.ends_with(&done)) {
        return false;
    }
    if !lines.iter().any(|(pc, _)| *pc == PARAM_GROUPS_LOAD && im.word(*pc) == LDR_X27_X19_96) {
        return false;
    }
    if let Some((pc, stmt)) = lines.iter_mut().find(|(pc, _)| *pc == PARAM_GROUP_DATA_LOAD) {
        if im.word(*pc) == LDR_X8_X27_X24 {
            *stmt = format!(
                "if (!c->x[27] || c->x[24] >= ((uint64_t)rd32(c->x[19] + 104ULL) << 4)) {} {}",
                done, stmt
            );
            return true;
        }
    }
    false
}

/// [witchtime] #343: the model manager's init (f_7100bdb570) stores the new manager in its global (0x7104efdc30) and
/// only then calls f_7100bd0ce8, which builds the pools and copies the allocators ([manager + 0 .. 24]) last. A file
/// thread registering a model in between (f_7100bdbd10) takes a model from the pool and allocates with the null
/// allocator: a read of 0x0 in f_7100cd5160 while the title loads. Store the global after the call instead: until then
/// such a caller finds no manager and returns, as it does before the init. Nothing f_7100bd0ce8 calls reads the global.
/// The call is found by its word and its callee (with Fn::fl its text also writes the flags back and reads them again).
fn guard_model_manager_publish(im: &Image, entry: i64, lines: &mut [(i64, String)]) -> bool {
    const ENTRY: i64 = 0x7100bdb570;
    const PUBLISH: i64 = 0x7100bdb6a8;
    const INIT_CALL: i64 = 0x7100bdb6ac;
    const PUBLISH_STMT: &str = "{  uint64_t a = c->x[8] + 3120ULL; wr64(a, c->x[21]);  }";
    const BL_INIT: u32 = 0x97ffd58f;
    const INIT_CALL_STMT: &str = "c->x[30] = 0x7100bdb6b0ULL; ";

    if !im.game || entry != ENTRY {
        return false;
    }
    let publish = lines.iter().position(|(p, s)| *p == PUBLISH && s == PUBLISH_STMT);
    let call = lines
        .iter()
        .position(|(p, s)| *p == INIT_CALL && im.word(*p) == BL_INIT && s.starts_with(INIT_CALL_STMT) && s.contains(" f_7100bd0ce8(c);"));
    if let (Some(publish), Some(call)) = (publish, call) {
        lines[publish].1 = ";".to_string();
        lines[call].1 = format!("{} wr64(0x7104efd000ULL + 3120ULL, c->x[21]);", lines[call].1);
        return true;
    }
    false
}

/// runtime/options_row.c OPTX_BASE: the page after main's image
const OPTX_PAGE: i64 = 0x7105a00000;

/// [witchtime] the PC settings rows of the Options screen: instruction patches.
pub fn patches(im: &mut Image) -> Result<(), String> {
    if !im.game {
        return Ok(()); // another program: these addresses are Bayonetta 3's
    }
    fn adrp(rd: u32, pc: i64, target: i64) -> u32 {
        let imm = (((target >> 12) - (pc >> 12)) & 0x1fffff) as u32;
        0x90000000 | (imm & 3) << 29 | (imm >> 2) << 5 | rd
    }
    fn add(rd: u32, imm: u32) -> u32 {
        0x91000000 | imm << 10 | rd << 5 | rd
    }
    fn movz_w(rd: u32, imm: u32) -> u32 {
        0x52800000 | imm << 5 | rd
    }
    fn ldr_w(rt: u32, rn: u32, off: u32) -> u32 {
        0xb9400000 | (off / 4) << 10 | rn << 5 | rt
    }
    let mut want: Vec<(i64, (u32, u32))> = Vec::new();
    let put = |want: &mut Vec<(i64, (u32, u32))>, a: i64, v: (u32, u32)| {
        if let Some(e) = want.iter_mut().find(|e| e.0 == a) {
            e.1 = v;
        } else {
            want.push((a, v));
        }
    };
    for (a, r) in [
        (0x7100a30db0, 9),
        (0x7100a31808, 9),
        (0x7100a31890, 9),
        (0x7100a319fc, 9),
        (0x7100a31b48, 9),
        (0x7100a31bd8, 9),
        (0x7100a31d10, 9),
        (0x7100a31e1c, 9),
        (0x7100a31f08, 9),
        (0x7100a320dc, 9),
        (0x7100a321e0, 9),
        (0x7100a322fc, 9),
        (0x7100a32438, 28),
    ] {
        put(&mut want, a - 4, (adrp(r, a - 4, 0x7101851000), adrp(r, a - 4, OPTX_PAGE)));
        put(&mut want, a, (add(r, 0x1bc), add(r, 0)));
    }
    for (a, r) in [
        (0x7100a30dc0, 10),
        (0x7100a318b8, 10),
        (0x7100a31a0c, 10),
        (0x7100a31b58, 10),
        (0x7100a31be8, 10),
        (0x7100a31d20, 10),
        (0x7100a31e44, 10),
        (0x7100a31f10, 23),
        (0x7100a3245c, 24),
    ] {
        put(&mut want, a, (adrp(r, a, 0x7101c2b000), adrp(r, a, OPTX_PAGE)));
        put(&mut want, a + 4, (add(r, 0x1a8), add(r, 0x100)));
    }
    put(&mut want, 0x7100a31fe8, (movz_w(21, 7), ldr_w(21, 20, 0x28bc)));
    put(&mut want, 0x7100a32430, (movz_w(20, 7), adrp(28, 0x7100a32430, OPTX_PAGE)));
    let old434 = want.iter().find(|e| e.0 == 0x7100a32434).unwrap().1 .0;
    put(&mut want, 0x7100a32434, (old434, ldr_w(20, 28, 0xffc)));
    let old438 = want.iter().find(|e| e.0 == 0x7100a32438).unwrap().1 .0;
    put(&mut want, 0x7100a32438, (old438, add(28, 0)));
    // [witchtime] #203: the game applies the saved volumes as level / 10 after a load, but the Sound sliders (0..20)
    // as level / 20, so every start played louder than the saved setting. The sliders take the load's scale (the
    // start keeps the stock loudness): fmov s1 / s8, #20.0 -> #10.0 in the three setters, their resets and the page reset
    for a in [0x710071c424, 0x710071c484, 0x710071c4e4, 0x710071c544, 0x710071c5a4, 0x710071c604] {
        put(&mut want, a, (0x1e269001, 0x1e249001));
    }
    put(&mut want, 0x710071c9d8, (0x1e269008, 0x1e249008));
    for (a, (old, new)) in want {
        let have = im.raw_word(a);
        if have != old {
            return Err(format!("options row patch {:x}: the binary has {:08x}, expected {:08x}", a, have, old));
        }
        im.patches.insert(a, new);
    }
    im.fps_counters = super::counters();
    Ok(())
}

/// the guards' sites: two attachment blends, the material loop (#322), the model manager (#343)
pub const GUARDS: usize = 4;

/// The edits of one function's statements: the guards, the UI and frame-rate sites. Returns how many of the guards applied
pub fn edit_function(im: &Image, entry: i64, lines: &mut [(i64, String)]) -> usize {
    let guards = guard_attachment_blend(im, entry, lines) as usize
        + guard_material_param_groups(im, entry, lines) as usize
        + guard_model_manager_publish(im, entry, lines) as usize;
    for (pc, stmt) in lines.iter_mut() {
        if let Some(&(_, r)) = UI_SIZE_SITES.iter().find(|s| s.0 == *pc) {
            for (bits, f) in [("0x44a00000", "ag_ui_w_bits"), ("0x44340000", "ag_ui_h_bits")] {
                if *stmt == format!("c->x[{}] = (uint32_t)({}ULL);", r, bits) {
                    *stmt = format!("{{ extern uint32_t {}(void); c->x[{}] = (uint64_t){}(); }}", f, r, f);
                }
            }
        }
        if let Some(&(_, f, r, want)) = FPS_EASE_SITES.iter().find(|s| s.0 == *pc) {
            if stmt.contains(want) {
                *stmt = format!("{{ extern void {}(Ctx *, int); {}(c, {}); }} {}", f, f, r, stmt);
            }
        }
        if let Some(&(_, x, y, want)) = UI_MARK_SITES.iter().find(|s| s.0 == *pc) {
            if stmt.contains(want) {
                *stmt = format!("{{ extern void ag_ui_mark(Ctx *, int, int); ag_ui_mark(c, {}, {}); }} {}", x, y, stmt);
            }
        }
        if im.game {
            if let Some(&(_, _, key, base, step)) = FPS_COMPUTED_SITES.iter().find(|s| s.0 == entry && s.1 == *pc) {
                if let Some(patched) = fps_computed_patch(stmt, key, base, step) {
                    *stmt = patched;
                }
            }
        }
    }
    guards
}

/// Android, where main runs in place: how one of the edits above is done there (affogato/runtime/game_tbl.c)
pub fn native_edit(entry: i64, pc: i64, plain: &str, port: &str) -> Option<NativeEdit> {
    let edit = |kind, alt, args, name| Some(NativeEdit { kind, alt, args, name });
    let after = |s: &str| port.strip_suffix(plain).is_some_and(|r| r.trim_end() == s);
    if port.strip_prefix(plain) == Some(" wr64(0x7104efd000ULL + 3120ULL, c->x[21]);") {
        return edit("callstore", 0, [0x7100bd0ce8, 0x7104efd000 + 3120, 21, 0], "-");
    }
    if let Some(&(_, r)) = UI_SIZE_SITES.iter().find(|s| s.0 == pc) {
        for (bits, f) in [("0x44a00000", "ag_ui_w_bits"), ("0x44340000", "ag_ui_h_bits")] {
            if plain == format!("c->x[{}] = (uint32_t)({}ULL);", r, bits) {
                return edit("set32", 0, [r as i64, 0, 0, 0], f);
            }
        }
    }
    if let Some(&(_, f, r, _)) = FPS_EASE_SITES.iter().find(|s| s.0 == pc) {
        if after(&format!("{{ extern void {}(Ctx *, int); {}(c, {}); }}", f, f, r)) {
            return edit("pre1", 0, [r as i64, 0, 0, 0], f);
        }
    }
    if let Some(&(_, x, y, _)) = UI_MARK_SITES.iter().find(|s| s.0 == pc) {
        if after(&format!("{{ extern void ag_ui_mark(Ctx *, int, int); ag_ui_mark(c, {}, {}); }}", x, y)) {
            return edit("pre", 0, [x as i64, y as i64, 0, 0], "ag_ui_mark");
        }
    }
    if let Some(&(_, _, key, base, step)) = FPS_COMPUTED_SITES.iter().find(|s| s.0 == entry && s.1 == pc) {
        if fps_computed_patch(plain, key, base, step).as_deref() == Some(port) {
            return edit("fpsfs", 0, [base as i64, step as i64, 0, key], "-");
        }
    }
    // the guards: the instruction runs unless its operands are missing, then the function goes on at the other exit
    let goto = |cond: &str, target: i64| after(&format!("if ({}) goto L_{};", cond, hx(target)));
    if goto("!c->x[23] || !c->x[0]", entry + 0x8c) {
        return edit("guard2", entry + 0x8c, [23, 0, 0, 0], "-");
    }
    if goto("!c->x[27] || c->x[24] >= ((uint64_t)rd32(c->x[19] + 104ULL) << 4)", 0x7100bcd518) {
        return edit("cond", 0x7100bcd518, [0; 4], "guard_material"); // runtime/game_shim_eh.c
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lifter::{CallEnv, Fn};

    /// an image of the given words (patches) and the statements the lifter makes of them, the flags on Ctx or in locals
    fn guard_site(words: &[(i64, u32)], b3: bool, fl: bool, entry: i64, end: i64) -> (Image, Vec<(i64, String)>) {
        struct Plain;
        impl CallEnv for Plain {
            fn call(&mut self, target: i64) -> String {
                format!("f_{}(c);", hx(target))
            }
        }
        let im = Image {
            img: Vec::new(),
            base: 0x7100000000,
            file_off: 0,
            text_size: 0x1323400,
            orig_text_size: 0x1323400,
            rela: 0,
            relasz: 0,
            jmprel: 0,
            pltrelsz: 0,
            symtab: 0,
            strtab: 0,
            patches: words.iter().cloned().collect(),
            fps_counters: std::collections::HashSet::new(),
            switches: Default::default(),
            game: b3,
        };
        let mut f = Fn::new(entry, end);
        f.fl = fl;
        let lines = words.iter().map(|&(pc, w)| (pc, f.lift(&mut Plain, w, pc).unwrap_or_else(|_| panic!("{:08x}", w)))).collect();
        (im, lines)
    }

    /// #322: the guard finds its site in the lifted text whether the flags are on Ctx or in locals (`if (cond(c, 0))`
    /// became `if (cond_f(&fl, 0))`, which a text match missed)
    #[test]
    fn guard_material_param_groups_guards_only_matching_b3_site() {
        let words = [(0x7100bcd488, 0x54000480), (0x7100bcd48c, 0xf940327b), (0x7100bcd490, 0xf8786b68)];
        for fl in [false, true] {
            let (im, mut lines) = guard_site(&words, true, fl, 0x7100bcd2e8, 0x7100bcd600);
            let orig = lines[2].1.clone();
            assert_eq!(orig, "{  uint64_t a = c->x[27] + ((uint64_t)c->x[24]); c->x[8] = (uint64_t)(rd64(a));  }");
            assert!(lines[0].1.contains(if fl { "cond_f(&fl, 0)" } else { "cond(c, 0)" }), "{}", lines[0].1);
            assert!(guard_material_param_groups(&im, 0x7100bcd2e8, &mut lines));
            assert_eq!(
                lines[2].1,
                format!("if (!c->x[27] || c->x[24] >= ((uint64_t)rd32(c->x[19] + 104ULL) << 4)) goto L_7100bcd518; {}", orig)
            );

            let (im, mut non_b3) = guard_site(&words, false, fl, 0x7100bcd2e8, 0x7100bcd600);
            assert!(!guard_material_param_groups(&im, 0x7100bcd2e8, &mut non_b3));
            assert_eq!(non_b3[2].1, orig);

            let (im, mut wrong_entry) = guard_site(&words, true, fl, 0x7100bcd2e8, 0x7100bcd600);
            assert!(!guard_material_param_groups(&im, 0x7100bcd2ec, &mut wrong_entry));
            assert_eq!(wrong_entry[2].1, orig);

            // another exit branch (b.ne): not the loop the guard knows
            let (im, mut other) = guard_site(&[(0x7100bcd488, 0x54000481), words[1], words[2]], true, fl, 0x7100bcd2e8, 0x7100bcd600);
            assert!(!guard_material_param_groups(&im, 0x7100bcd2e8, &mut other));
            assert_eq!(other[2].1, orig);
        }
    }

    /// #343, in both flag modes: with the flags in locals the call also writes them back and reads them again
    #[test]
    fn guard_model_manager_publish_stores_the_global_after_the_init() {
        let words = [(0x7100bdb6a8, 0xf9061915), (0x7100bdb6ac, 0x97ffd58f)];
        for fl in [false, true] {
            let (im, mut lines) = guard_site(&words, true, fl, 0x7100bdb570, 0x7100bdb700);
            let call = lines[1].1.clone();
            assert_eq!(lines[0].1, "{  uint64_t a = c->x[8] + 3120ULL; wr64(a, c->x[21]);  }");
            assert_eq!(
                call,
                if fl {
                    "c->x[30] = 0x7100bdb6b0ULL; fl_out(c, &fl); f_7100bd0ce8(c); fl_in(c, &fl);"
                } else {
                    "c->x[30] = 0x7100bdb6b0ULL; f_7100bd0ce8(c);"
                }
            );
            assert!(guard_model_manager_publish(&im, 0x7100bdb570, &mut lines));
            assert_eq!(lines[0].1, ";");
            assert_eq!(lines[1].1, format!("{} wr64(0x7104efd000ULL + 3120ULL, c->x[21]);", call));

            let (im, mut non_b3) = guard_site(&words, false, fl, 0x7100bdb570, 0x7100bdb700);
            let expected = non_b3.clone();
            assert!(!guard_model_manager_publish(&im, 0x7100bdb570, &mut non_b3));
            assert_eq!(non_b3, expected);

            let (im, mut other_call) = guard_site(&words, true, fl, 0x7100bdb570, 0x7100bdb700);
            other_call[1].1 = other_call[1].1.replace("f_7100bd0ce8", "f_7100bd0cec");
            let expected = other_call.clone();
            assert!(!guard_model_manager_publish(&im, 0x7100bdb570, &mut other_call));
            assert_eq!(other_call, expected);
        }
    }

    #[test]
    fn credits_hold_sits_on_the_store_that_ends_the_pause() {
        const ENTRY: i64 = 0x71008dd9b4;
        const STORE: i64 = 0x71008ddda4;
        let (im, mut lines) = guard_site(&[(STORE, 0xb9000328)], true, true, ENTRY, 0x71008de024); // str w8, [x25]
        let plain = lines[0].1.clone();
        edit_function(&im, ENTRY, &mut lines);
        assert_eq!(lines[0].1, format!("{{ extern void credits_hold(Ctx *, int); credits_hold(c, 25); }} {}", plain));
        let native = native_edit(ENTRY, STORE, &plain, &lines[0].1).unwrap();
        assert_eq!((native.kind, native.name), ("pre1", "credits_hold"));
    }

    #[test]
    fn fps_computed_sites_patch_only_matching_b3_fadd_and_emit_fpsfs_native_edit() {
        const FADD_S0_S0_S1: u32 = 0x1e212800;
        for &(entry, op_pc, key, base, step) in FPS_COMPUTED_SITES {
            let (im, mut lines) = guard_site(&[(op_pc, FADD_S0_S0_S1)], true, true, entry, op_pc + 0x20);
            let plain = lines[0].1.clone();
            assert_eq!(
                plain,
                "{ float t = fnan32(c->v[0].f[0] + c->v[1].f[0]); vzero(&c->v[0]); c->v[0].f[0] = t; }"
            );
            assert_eq!(edit_function(&im, entry, &mut lines), 0);
            let want = format!(
                "{{ float t = fnan32(c->v[0].f[0] + (c->v[{}].f[0] * fps_fs(c, 0x{}ULL, c->x[{}] + (uint64_t)0LL))); vzero(&c->v[0]); c->v[0].f[0] = t; }}",
                step,
                hx(key),
                base
            );
            assert_eq!(lines[0].1, want);

            let ne = native_edit(entry, op_pc, &plain, &lines[0].1).expect("expected fpsfs native edit");
            assert_eq!(ne.kind, "fpsfs");
            assert_eq!(ne.alt, 0);
            assert_eq!(ne.args, [base as i64, step as i64, 0, key]);
            assert_eq!(ne.name, "-");

            // Non-B3 binary, wrong entry, or mismatched plain/port must not patch or emit native edit
            let (im_non_b3, mut non_b3) = guard_site(&[(op_pc, FADD_S0_S0_S1)], false, true, entry, op_pc + 0x20);
            assert_eq!(edit_function(&im_non_b3, entry, &mut non_b3), 0);
            assert_eq!(non_b3[0].1, plain);

            let (im_b3, mut wrong_entry) = guard_site(&[(op_pc, FADD_S0_S0_S1)], true, true, entry + 4, op_pc + 0x20);
            assert_eq!(edit_function(&im_b3, entry + 4, &mut wrong_entry), 0);
            assert_eq!(wrong_entry[0].1, plain);
            assert!(native_edit(entry + 4, op_pc, &plain, &lines[0].1).is_none());
            assert!(native_edit(entry, op_pc, &plain, &plain).is_none());
        }
    }
}
