//! The game this checkout builds: what agbuild knows about one game only. The dump it accepts, the addresses the lifter
//! patches or sends to host functions (../runtime/game_shim_eh.c), and the runtime sources only this game needs.
//! affogato/tools/agbuild/src/main.rs includes this file as `crate::game`.
//!
//! Bayonetta 3 (Nintendo Switch, update 1.2.0).

use crate::lifter::{eh::NativeEdit, Image};
use crate::setup::{say, Ctx, Fail, GameStep};
use crate::util::{u16_at, u32_at, u64_at};
use std::path::{Path, PathBuf};

#[path = "book.rs"]
mod book;
#[path = "edits.rs"]
mod edits;
#[path = "fixes.rs"]
mod fixes;
#[path = "perf_bench.rs"]
mod perf_bench;
#[path = "text.rs"]
mod text;
#[path = "text_strings.rs"]
mod text_strings;
#[path = "texpack.rs"]
mod texpack;

pub use edits::{patches, HOST_OVERRIDES};

// the hooks affogato/tools/agbuild/build.rs finds in this file by their first line
pub const GUARDS: usize = edits::GUARDS;
pub fn edit_function(im: &Image, entry: i64, lines: &mut [(i64, String)]) -> usize {
    edits::edit_function(im, entry, lines)
}
pub fn native_edit(entry: i64, pc: i64, plain: &str, port: &str) -> Option<NativeEdit> {
    edits::native_edit(entry, pc, plain, port)
}
pub fn verify_package(cx: &Ctx) -> Result<Vec<String>, Fail> {
    book::verify_package(cx)
}
pub fn textures(args: &[String], repo: &Path) -> Result<(), String> {
    texpack::main(args, repo)
}

/// the folder under games/
pub const NAME: &str = "bayonetta3";

/// this game's own runtime sources (../runtime), built into the host runtime after the shared ones
pub const RUNTIME_SOURCES: &[&str] = &[
    "b3_hooks.c", "options_row.c", "pkz_dump.c", "presence.c",
    "prompts.c",
    "achievements.c",
    "renhdrum_bridge.c",
    "third_party/rl_achievements/src/rl_achievements.c",
    "third_party/rl_achievements/third_party/cjson/cJSON.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_alloc.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_condition.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_condset.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_consoleinfo.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_format.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_lboard.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_memref.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_operand.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_richpresence.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_runtime.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_runtime_progress.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_trigger.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_typed_value.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_validate.c",
    "third_party/rl_achievements/third_party/rcheevos/src/runtime/rc_value.c",
    "third_party/rl_achievements/third_party/rcheevos/src/util/md5.c",
    "third_party/rl_achievements/third_party/rcheevos/src/util/rc_compat.c",
    "third_party/rl_achievements/third_party/rcheevos/src/util/rc_util.c",
    "third_party/rl_achievements/third_party/rcheevos/src/util/rc_version.c",
];
/// what the achievements library needs of the compiler
pub const RUNTIME_FLAGS: &[&str] = &[
    "-Ithird_party/rl_achievements/include",
    "-Ithird_party/rl_achievements/third_party/cjson",
    "-Ithird_party/rl_achievements/third_party/rcheevos/include",
    "-Ithird_party/rl_achievements/third_party/rcheevos/src",
    "-DRC_DISABLE_LUA",
];

/// data the game library exports to this game's own runtime sources, besides what every game has (affogato/runtime/game_shim_eh.h)
pub const EXPORTS: &[&str] = &[
    "game_presence",
    "game_rebind",
    "game_rebind_on",
    "game_rebind_live",
    "game_ach_event",
    "game_training_inf_hp",
    "game_aspect",
    "game_aspect_want",
    "game_hud_centre",
    "game_opt_five",
];

// ---- Bayonetta 3, update 1.2.0
pub const DISPLAY_NAME: &str = "Bayonetta 3";
pub const UPDATE_LABEL: &str = "Update 1.2.0";
pub const VERSION: &str = "the build with main build ID b47cc79b88b7091e";
/// Nintendo Switch Title IDs for Bayonetta 3 (base: 01004A4010FEA000, update: 01004A4010FEA800)
pub const TITLE_MASK: u64 = 0xFFFF_FFFF_FFFF_F000;
pub const TITLE_BASE_ID: u64 = 0x0100_4A40_10FE_A000;
pub const TITLE_UPDATE_ID: u64 = 0x0100_4A40_10FE_A800;
/// the dump's exefs files: name, size, sha256, NSO build id. The first is main
pub const EXEFS: &[(&str, u64, &str, Option<&str>)] = &[
    (
        "main",
        16894145,
        "499983f6adabc071488be7fe75f547c079c8c8dac95c3573e78a4277d7641800",
        Some("b47cc79b88b7091ea514b2b725c50ae01c6f00df"),
    ),
    (
        "sdk",
        5989236,
        "2a89fa1c0e677710e89ed29b578162affef530a0c9b8c93cda15d50a57a20d28",
        Some("357efc198e728cb5d55265aff304f03cfc9cc0e3"),
    ),
    (
        "subsdk0",
        3385425,
        "f38d30e8241ee208cbf3090f44613e328af517ad199eb5985619416bb2cbcb55",
        Some("a8cb97803f7f442a3b6cce1c7cd4ee4a78b7def3"),
    ),
    (
        "rtld",
        7132,
        "8e08c8cf2e4d6b39d69643af10ce765d39c06860878224c68f8cafc45a2636aa",
        Some("567cdd4c5251494c5cd70822e3ccc740c190c2b2"),
    ),
    ("main.npdm", 1604, "0a716fe54a6bad240c5ae69310e6daebd0f94eccbd0348c15f3e786fd60089ca", None),
];
/// the files of EXEFS a dump must have (main imports from subsdk0: movie playback)
pub const REQUIRED: &[&str] = &["main", "sdk", "subsdk0", "main.npdm"];
/// a few RomFS files checked one by one: path, size, sha256
pub const ROMFS_FILES: &[(&str, u64, &str)] = &[
    ("root_000.pkz", 7323136, "87e7d717d1ced64d155d07e0b5197b2b24c08317b03c89d7ad49671699b2ce88"),
    ("Text_000.pkz", 2395648, "e9eb6c45bf8ea944578497831e46baa80a6aedea3d2464e2f323b821f8b6c3c9"),
    ("chapter_000.pkz", 39040, "dac504642db7b44018613a0c8aef968208ab65f7d54bfd54dab77c48aa05209e"),
];
/// the whole RomFS: file count, bytes, sha256 of its manifest
pub const ROMFS_MANIFEST: (usize, u64, &str) = (552, 15047510227, "4926189e02ad8f4a385ac36f21fd62a914926fd70778869bec2f4bd19afab741");

/// this main is Bayonetta 3 (and not the small testdata stand-in ELF, or the picture book's program): its read-only data
/// starts with the module's path
pub fn is_game(img: &[u8]) -> bool {
    let phoff = u64_at(img, 0x20) as usize;
    let ro = (0..u16_at(img, 0x38) as usize).map(|i| phoff + i * 0x38).filter(|&p| u32_at(img, p) == 1).nth(1);
    let Some(p) = ro else { return false };
    let off = u64_at(img, p + 8) as usize;
    let len = (u32_at(img, off + 4) as usize).min(0x200);
    img.get(off + 8..off + 8 + len).is_some_and(|s| s.ends_with(b"\\PRJ_040.nss"))
}

/// setup's own steps after link
pub const STEPS: &[GameStep] = &[
    GameStep { name: "book", run: book::run, stale: book::stale },
    GameStep { name: "text", run: step_text, stale: |_| false },
];

/// text.rs and fixes.rs: the mods folders made from the player's dump
fn step_text(cx: &mut Ctx) -> Result<(), Fail> {
    let (root, romfs) = (cx.root().to_path_buf(), cx.targets.join("romfs"));
    let mods = root.join("mods");
    let out = cx.logged("text", |log| {
        text::run(&root, &romfs, None, &mods, &crate::setup::child_env, log)?;
        fixes::run(&root, &romfs, None, &mods, &crate::setup::child_env, log)
    })?;
    out.lines().filter(|l| !l.is_empty() && !l.starts_with(' ')).for_each(|l| say(format!("  {}", l))); // a summary line per mod
    Ok(())
}

/// the developer commands README.md lists: text, pkz, dat and perf-bench
pub fn command(args: &[String], repo: &Path) -> Option<Result<(), String>> {
    let print = |lines: Vec<String>| lines.iter().for_each(|l| println!("{}", l));
    let usage = || Err("usage: see games/bayonetta3/agbuild/README.md".to_string());
    Some(match args[0].as_str() {
        "text" => {
            // text [--romfs <folder>] [--dump <folder>] [--out <mods folder>]
            let opt = |k: &str| args.iter().position(|a| a == k).and_then(|i| args.get(i + 1)).map(PathBuf::from);
            let romfs = opt("--romfs").unwrap_or_else(|| repo.join("targets").join("romfs"));
            let (mods, dump) = (opt("--out").unwrap_or_else(|| repo.join("mods")), opt("--dump"));
            let log = &mut |l: String| println!("{}", l);
            text::run(repo, &romfs, dump.as_deref(), &mods, &|_| {}, log).and_then(|_| fixes::run(repo, &romfs, dump.as_deref(), &mods, &|_| {}, log))
        }
        "pkz" if args.len() == 3 && args[1] == "list" => text::pkz_list(Path::new(&args[2])).map(print),
        "dat" if args.len() >= 3 => {
            // dat list <file.dat> / dat extract <file.dat> <folder>
            std::fs::read(&args[2]).map_err(|e| format!("{}: {}", args[2], e)).and_then(|d| match (args[1].as_str(), args.get(3)) {
                ("list", _) => text::dat_list(&d).map(print),
                ("extract", Some(out)) => text::dat_extract(&d, Path::new(out)).map(|n| println!("{} files -> {}", n, out)),
                _ => usage(),
            })
        }
        "pkz" | "dat" => usage(),
        "perf-bench" => {
            perf_bench::main(&args[1..]);
            Ok(())
        }
        _ => return None,
    })
}

/// ../lifter/fps_counters.txt: the store address of every site of main whose add counts the game time due
pub fn counters() -> std::collections::HashSet<i64> {
    include_str!("../lifter/fps_counters.txt")
        .lines()
        .filter_map(|l| l.split_whitespace().next())
        .filter(|w| !w.starts_with('#'))
        .map(|w| i64::from_str_radix(w, 16).expect("fps_counters.txt: a hex store address"))
        .collect()
}
