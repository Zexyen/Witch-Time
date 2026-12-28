//! Program 1 of the application (issue 115): the Old Picture Book's story (the Bayonetta Origins prologue), which
//! Bayonetta 3 starts with nn::oe::ExecuteProgram. From the dump's program1/ folder (exefs/ main, sdk, main.npdm and
//! romfs/, extracted from the update as the game's own) or its packages, when they have one: convert, tables, lift,
//! compile and link on its own folders (layout.rs), into targets/program1 and build/program1. Without it the book cannot
//! open; the rest plays.

use super::ROMFS_FILES;
use crate::setup::{child_env, convert_nso, copy2, link_outputs, place_folder, romfs_manifest, say, Ctx, Fail};
use crate::switch::DumpSource;
use crate::target::{self, Target};
use crate::util::sha256_file;
use crate::{compile, layout, lifter, link, tables};
use std::collections::HashSet;
use std::fs;
use std::path::Path;

const PROGRAM1_EXEFS: [(&str, u64, &str); 3] = [
    ("main", 12840018, "d6e43604b86503373c108e40800af680c8f4133d6d42af869f462a39dd7f3cdf"),
    ("sdk", 5989236, "2a89fa1c0e677710e89ed29b578162affef530a0c9b8c93cda15d50a57a20d28"),
    ("main.npdm", 1604, "060e9cc8c9541b245240ce76c44401a6984cc6f070e96d1d9ed428d553f05153"),
];
const PROGRAM1_ROMFS_FILES: [(&str, u64, &str); 3] = [
    ("root_000.pkz", 1204608, "95de97468b0bd72174231595498a355f474f2eb51e3639a5dd934d2566d9f133"),
    ("Text_000.pkz", 23424, "0396c38c19d3a63f7855c623db90f9e0f5ea184f9a06f40adc3a436f361b8668"),
    ("shader_000.pkz", 6442176, "d3c116655e1471cf3f43abaca8267839cee930574a49b18d661ebb869f173abb"),
];
const PROGRAM1_ROMFS_MANIFEST: (usize, u64, &str) = (
    36,
    378295576,
    "f01944f856c742d0a88403f12bdd3fb1874a2a10046d99ed8e929627c5ba4716",
);
const PROGRAM1_ROMFS_NAMES: [&str; 36] = [
    "Text_000.pkz",
    "ba_000.pkz",
    "bg_000.pkz",
    "bh_000.pkz",
    "core_000.pkz",
    "effect_000.pkz",
    "em_000.pkz",
    "es_000.pkz",
    "et_000.pkz",
    "event_000.pkz",
    "filter_000.pkz",
    "font_000.pkz",
    "it_000.pkz",
    "miscTex_000.pkz",
    "movie/event/ev9000.bk2",
    "ph1_000.pkz",
    "ph2_000.pkz",
    "ph3_000.pkz",
    "ph4_000.pkz",
    "ph6_000.pkz",
    "ph9_000.pkz",
    "pha_000.pkz",
    "phf_000.pkz",
    "pl_000.pkz",
    "root_000.pkz",
    "shader_000.pkz",
    "sound_000.pkz",
    "st1_000.pkz",
    "st2_000.pkz",
    "st3_000.pkz",
    "st4_000.pkz",
    "st5_000.pkz",
    "st9_000.pkz",
    "sta_000.pkz",
    "ui_000.pkz",
    "wp_000.pkz",
];

/// Validate a Program 1 (The Old Picture Book) RomFS directory: catches mixed Bayonetta 3 archives (issue 261:
/// extra `.pkz` files such as `ba_002.pkz` shadow Program 1's own entries and break the prologue with a lilac screen),
/// wrong-program RomFS folders, and missing archives.
fn verify_program1_romfs(romfs: &Path, accept_modified: bool) -> Result<(), Fail> {
    let root_pkz = romfs.join("root_000.pkz");
    if !root_pkz.is_file() {
        return Err(Fail(format!(
            "{}: root_000.pkz is missing: the picture book's program needs its own RomFS",
            romfs.display()
        )));
    }
    if sha256_file(&root_pkz).ok().as_deref() == Some(ROMFS_FILES[0].2) {
        return Err(Fail(format!(
            "{}/root_000.pkz is Bayonetta 3's archive, not Program 1's (The Old Picture Book): extract Program 1's own RomFS into an empty folder",
            romfs.display()
        )));
    }
    let ((count, total, digest), sizes) = romfs_manifest(romfs);
    let known: HashSet<String> = PROGRAM1_ROMFS_NAMES.iter().map(|n| n.to_ascii_lowercase()).collect();
    let have: HashSet<String> = sizes.keys().map(|n| n.to_ascii_lowercase()).collect();
    let mut missing: Vec<&str> = PROGRAM1_ROMFS_NAMES
        .iter()
        .copied()
        .filter(|n| !have.contains(&n.to_ascii_lowercase()))
        .collect();
    missing.sort();
    if !missing.is_empty() {
        let sample = missing.iter().take(5).copied().collect::<Vec<_>>().join(", ");
        let more = if missing.len() > 5 { format!(" (+{} more)", missing.len() - 5) } else { String::new() };
        return Err(Fail(format!(
            "{}: missing {} Program 1 RomFS file(s): {}{} (incomplete extraction, or wrong RomFS)",
            romfs.display(),
            missing.len(),
            sample,
            more
        )));
    }
    let mut extra_pkz: Vec<String> = sizes
        .keys()
        .filter(|n| n.to_ascii_lowercase().ends_with(".pkz") && !known.contains(&n.to_ascii_lowercase()))
        .cloned()
        .collect();
    extra_pkz.sort();
    let mut warnings = Vec::new();
    if !extra_pkz.is_empty() {
        let sample = extra_pkz.iter().take(5).cloned().collect::<Vec<_>>().join(", ");
        let more = if extra_pkz.len() > 5 { format!(" (+{} more)", extra_pkz.len() - 5) } else { String::new() };
        warnings.push(format!(
            "{}: {} extra .pkz archive(s) that do not belong to Program 1: {}{} (Bayonetta 3 archives mixed into Program 1's RomFS override its assets and break The Old Picture Book — delete the extra archives or delete {} and rebuild from a clean program1 dump)",
            romfs.display(),
            extra_pkz.len(),
            sample,
            more,
            romfs.display()
        ));
    }
    for (rel, size, want) in PROGRAM1_ROMFS_FILES {
        let p = romfs.join(rel);
        if fs::metadata(&p).map(|m| m.len()).ok() != Some(size) || sha256_file(&p).ok().as_deref() != Some(want) {
            warnings.push(format!("{}/{} differs from Program 1's expected archive (corrupt, wrong program, or modded)", romfs.display(), rel));
        }
    }
    if warnings.is_empty() && digest != PROGRAM1_ROMFS_MANIFEST.2 {
        warnings.push(format!(
            "{}: {} files / {} bytes, expected {} / {} (file list or sizes differ from Program 1)",
            romfs.display(),
            count,
            total,
            PROGRAM1_ROMFS_MANIFEST.0,
            PROGRAM1_ROMFS_MANIFEST.1
        ));
    }
    for w in &warnings {
        say(format!("  warning: {}", w));
    }
    if !warnings.is_empty() && !accept_modified {
        return Err(Fail(format!(
            "program1/romfs differs from the expected Program 1 RomFS (above). Fix it, or run again with --accept-modified to continue at your own risk."
        )));
    }
    Ok(())
}

/// verify for an NSP/XCI or a .nup (agbuild/mod.rs verify_package): the book's program in it, its warnings
pub fn verify_package(cx: &Ctx) -> Result<Vec<String>, Fail> {
    let mut warnings = Vec::new();
    let Some(p1) = cx.other_program(1, PROGRAM1_EXEFS[0].2)? else {
        return Ok(vec!["Program 1 (The Old Picture Book prologue) was not found in the package; Update 1.2.0 should include it".into()]);
    };
    for (name, size, want) in PROGRAM1_EXEFS {
        if p1.exefs_file(name).map_err(Fail)? != Some((size, want.to_string())) {
            warnings.push(format!("program1/exefs/{} differs from the expected version", name));
        }
    }
    let m = p1.manifest();
    if m.2 != PROGRAM1_ROMFS_MANIFEST.2 {
        warnings.push(format!("program1/romfs: {} files / {} bytes, expected {} / {}", m.0, m.1, PROGRAM1_ROMFS_MANIFEST.0, PROGRAM1_ROMFS_MANIFEST.1));
    }
    for (rel, size, want) in PROGRAM1_ROMFS_FILES {
        if p1.romfs_file(rel).map_err(Fail)? != Some((size, want.to_string())) {
            warnings.push(format!("program1/romfs/{} differs from the expected version", rel));
        }
    }
    if warnings.is_empty() {
        say(format!("  program 1 (The Old Picture Book prologue): ok ({} RomFS files)", m.0));
    }
    Ok(warnings)
}

fn is_package(cx: &Ctx) -> bool {
    matches!(cx.dump_source(), Ok(Some(DumpSource::Packages(_) | DumpSource::Nup(_))))
}

pub fn run(cx: &mut Ctx) -> Result<(), Fail> {
    let repo = cx.root().to_path_buf();
    let (targets1, build1, _) = layout::folders(&repo, 1);
    let has_targets1 = targets1.join("exefs").join("main").is_file() && targets1.join("romfs").join("root_000.pkz").is_file();
    // the dump folder's program1/; when the dump itself is gone (moved, deleted, its drive unplugged), the copy a finished
    // book step left in targets/program1: an update redoes this step, and no other step it redoes needs the dump. A dump
    // without program1/ skips it, so taking the folder out gets past a book that fails
    let dump = cx.dump.as_deref().map(Path::new).filter(|d| d.exists());
    let src = match dump {
        Some(_) if is_package(cx) => {
            if !has_targets1 {
                let Some(p1) = cx.other_program(1, PROGRAM1_EXEFS[0].2)? else {
                    say("  skipped: no Program 1 in the package, so the Old Picture Book cannot open (README, \"The picture book\")");
                    return Ok(());
                };
                let p1_romfs = targets1.join("romfs");
                if fs::symlink_metadata(&p1_romfs).is_ok_and(|m| m.file_type().is_symlink()) {
                    target::remove_dir_link(&p1_romfs).map_err(|e| Fail(e.to_string()))?;
                }
                let (n_exe, n_rom, new) = p1.extract(&targets1).map_err(Fail)?;
                say(format!("  targets/program1: {} ExeFS files, {} RomFS files ({} extracted) [The Old Picture Book prologue]", n_exe, n_rom, new));
            }
            targets1.clone()
        }
        Some(d) if d.join("program1").join("exefs").join("main").is_file() => d.join("program1"),
        None if has_targets1 && (link_outputs(Target::host()).iter().all(|f| build1.join(f).is_file())) => targets1.clone(),
        _ => {
            say("  skipped: the dump has no program1 folder, so the Old Picture Book cannot open (README, \"The picture book\")");
            return Ok(());
        }
    };
    for (name, size, sha) in PROGRAM1_EXEFS {
        let f = src.join("exefs").join(name);
        let have = (fs::metadata(&f).map(|m| m.len()).unwrap_or(0), sha256_file(&f).unwrap_or_default());
        if have != (size, sha.to_string()) {
            return Err(Fail(format!(
                "program1/exefs/{}: not the picture book's program of this version (size {}, SHA-256 {}); expected {} bytes, {}",
                name, have.0, have.1, size, sha
            )));
        }
    }
    // "Move the game data here" moved the romfs into targets/program1 the first time
    if !src.join("romfs").join("root_000.pkz").is_file() && !targets1.join("romfs").join("root_000.pkz").is_file() {
        return Err(Fail("program1/romfs/root_000.pkz is missing: the picture book's program needs its romfs too".into()));
    }
    layout::set_program(1);
    let r = build_program(cx, &repo, &src);
    layout::set_program(0);
    r
}

/// a finished run without the book, whose program is there now (added to the dump after the build)
pub fn stale(cx: &Ctx) -> bool {
    let (targets1, build1, _) = layout::folders(cx.root(), 1);
    // a package can't be checked for the book without opening it, so let the step look again. It skips the book if it isn't there
    book_not_built(cx.dump.as_deref(), is_package(cx), &targets1, &build1)
}

/// the dump (or extracted targets/program1) has the picture book's program, or is a package that may have it, and build1
/// (build/program1) has no finished link of it
fn book_not_built(dump: Option<&str>, package: bool, targets1: &Path, build1: &Path) -> bool {
    let has_p1 = package
        || dump.map_or(false, |d| Path::new(d).join("program1").join("exefs").join("main").is_file())
        || targets1.join("exefs").join("main").is_file();
    has_p1 && link_outputs(Target::host()).iter().any(|f| !build1.join(f).is_file())
}

fn build_program(cx: &Ctx, repo: &Path, src: &Path) -> Result<(), Fail> {
    let (targets, build) = (crate::layout::targets(repo), crate::layout::build(repo));
    let exefs = targets.join("exefs");
    fs::create_dir_all(&exefs).map_err(|e| Fail(e.to_string()))?;
    if src != targets {
        // validate the source RomFS before copying so a wrong or mixed dump fails fast without copying 15 GB
        if src.join("romfs").is_dir() {
            verify_program1_romfs(&src.join("romfs"), cx.accept_modified())?;
        }
        // never with src == targets: place_folder's move would delete the files it keeps
        for (name, _, _) in PROGRAM1_EXEFS {
            copy2(&src.join("exefs").join(name), &exefs.join(name)).map_err(|e| Fail(format!("program1/exefs/{}: {}", name, e)))?;
        }
        say(format!("  targets/program1/romfs: {}", place_folder(&targets.join("romfs"), &src.join("romfs"), cx.move_dump())?));
    } else if is_package(cx) {
        say("  targets/program1: extracted from the NSP/XCI or .nup");
    } else {
        say("  targets/program1: from the last build (the dump folder is gone)");
    }
    verify_program1_romfs(&targets.join("romfs"), cx.accept_modified())?;
    for name in ["main", "sdk"] {
        convert_nso(&exefs.join(name), &exefs.join(format!("{}.elf", name))).map_err(|e| Fail(format!("program1 {}: {}", name, e)))?;
    }
    cx.logged("book-tables", |log| tables::run(repo, log))?;
    let (elf, gen_eh) = (exefs.join("main.elf"), build.join("gen_eh"));
    cx.logged("book-lift", |log| {
        let img = fs::read(&elf).map_err(|e| format!("{}: {}", elf.display(), e))?;
        lifter::eh::lift_main(&lifter::Image::main(img), &gen_eh, log).map(|_| ())
    })?;
    let (r, clang, jobs) = (cx.repo.clone(), cx.clang.clone(), cx.jobs);
    let out = cx.logged("book-compile", |log| compile::run_step(&r, &clang, Target::host(), jobs, &child_env, log))?;
    say(format!("  {}", out.lines().find(|l| l.starts_with("compiled ")).unwrap_or("compiled")));
    cx.logged("book-link", |log| link::run_step(repo, &clang, Target::host(), &child_env, log))?;
    for f in link_outputs(Target::host()) {
        if !build.join(f).is_file() {
            return Err(Fail(format!("build/program1/{} is missing after the link (see {})", f, cx.logs.join("book-link.log").display())));
        }
    }
    // the release ships SDL3 in build/ only, and a Windows program finds its DLLs beside it
    for f in ["SDL3.dll", "libSDL3.so.0"] {
        let from = cx.build.join(f);
        if from.is_file() {
            // a running picture book has it loaded (#127)
            link::make_way(&build.join(f))
                .and_then(|_| copy2(&from, &build.join(f)))
                .map_err(|e| Fail(format!("build/program1/{}: {}", f, e)))?;
        }
    }
    say("  build/program1: the picture book's program is built");
    Ok(())
}


#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn book_added_after_a_build() {
        let t = std::env::temp_dir().join(format!("agbuild_book_{}", std::process::id()));
        let (dump, targets1, build1) = (
            t.join("dump"),
            t.join("targets").join("program1"),
            t.join("build").join("program1"),
        );
        fs::create_dir_all(&build1).unwrap();
        let d = dump.to_str();
        assert!(!book_not_built(None, false, &targets1, &build1)); // no dump known: nothing to build
        assert!(!book_not_built(d, false, &targets1, &build1)); // a dump without program1
        assert!(book_not_built(d, true, &targets1, &build1)); // a package that was missing when the step ran (#473)
        fs::create_dir_all(dump.join("program1").join("exefs")).unwrap();
        fs::write(dump.join("program1").join("exefs").join("main"), b"m").unwrap();
        assert!(book_not_built(d, false, &targets1, &build1)); // put in the dump after the build
        for f in link_outputs(Target::host()) {
            fs::write(build1.join(f), b"x").unwrap();
        }
        assert!(!book_not_built(d, false, &targets1, &build1)); // built
        assert!(!book_not_built(d, true, &targets1, &build1));
        // Also detected when extracted into targets/program1 from an NSP/XCI
        fs::remove_dir_all(&build1).unwrap();
        fs::create_dir_all(&build1).unwrap();
        fs::remove_dir_all(dump.join("program1")).unwrap();
        assert!(!book_not_built(d, false, &targets1, &build1));
        fs::create_dir_all(targets1.join("exefs")).unwrap();
        fs::write(targets1.join("exefs").join("main"), b"m").unwrap();
        assert!(book_not_built(d, false, &targets1, &build1));
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn verify_program1_romfs_catches_missing_and_extra_pkz() {
        let t = std::env::temp_dir().join(format!("agbuild_p1_romfs_{}", std::process::id()));
        let _ = fs::remove_dir_all(&t);
        fs::create_dir_all(t.join("movie").join("event")).unwrap();
        // Missing root_000.pkz
        assert!(verify_program1_romfs(&t, false).is_err());

        // Populate all 36 expected Program 1 names (dummy bytes -> fails hash check unless accept_modified,
        // and adding ba_002.pkz triggers the extra-.pkz check)
        for name in PROGRAM1_ROMFS_NAMES {
            let p = t.join(name);
            fs::create_dir_all(p.parent().unwrap()).unwrap();
            fs::write(&p, b"dummy").unwrap();
        }
        // Extra Bayonetta 3 archive ba_002.pkz is caught (unless --accept-modified)
        fs::write(t.join("ba_002.pkz"), b"b3").unwrap();
        assert!(verify_program1_romfs(&t, false).is_err());
        assert!(verify_program1_romfs(&t, true).is_ok());

        // Removing a required file still fails even with --accept-modified
        fs::remove_file(t.join("ba_000.pkz")).unwrap();
        assert!(verify_program1_romfs(&t, true).is_err());
        fs::remove_dir_all(&t).unwrap();
    }
}
