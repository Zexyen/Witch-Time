//! `wtbuild android [--repo <dir>] [--out <folder>] [--adb]`: the Android build of a set-up Witch Time folder, on the PC.
//! Writes the game's table file (seconds: main and the sdk run in place there, so nothing is compiled; game_tbl below)
//! and lays out the folder the app reads, `<out>/files` = `Android/data/com.zexyen.witchtime/files` on the phone, beside the app (`WitchTime.apk`, from
//! prebuilt-android/ when the release put it there). The game's data is 14 GB, more than an APK may hold (4 GB), so it
//! stays a folder beside the app. `--adb`: also installs the app and copies the folder to the phone on USB.
//! shortcut: the RomFS is hard-linked into <out> (copied across file systems); nothing is checked on the phone.

use crate::target::Target;
use crate::switch::{classify_dump, DumpSource, TitleSet};
use crate::{layout, lifter, link, nso, tables};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

const PACKAGE_FILES: &str = "/sdcard/Android/data/com.zexyen.witchtime/files";

/// src -> dst, files hard-linked where the file system allows (the RomFS is not doubled on disk); -> files placed
fn place(src: &Path, dst: &Path) -> Result<usize, String> {
    let err = |p: &Path, e: std::io::Error| format!("{}: {}", p.display(), e);
    if src.is_dir() {
        fs::create_dir_all(dst).map_err(|e| err(dst, e))?;
        let mut n = 0;
        for e in fs::read_dir(src).map_err(|e| err(src, e))?.flatten() {
            n += place(&e.path(), &dst.join(e.file_name()))?;
        }
        return Ok(n);
    }
    if let Some(p) = dst.parent() {
        fs::create_dir_all(p).map_err(|e| err(p, e))?;
    }
    let _ = fs::remove_file(dst);
    if fs::hard_link(src, dst).is_err() {
        fs::copy(src, dst).map_err(|e| err(dst, e))?;
    }
    Ok(1)
}

fn adb(args: &[&str], log: &mut dyn FnMut(String)) -> Result<(), String> {
    let out = Command::new("adb").args(args).output().map_err(|e| format!("adb: {} (Android's platform-tools must be on the PATH)", e))?;
    if !out.status.success() {
        return Err(format!("adb {}: {}", args.join(" "), String::from_utf8_lossy(&out.stderr).trim()));
    }
    log(format!("adb {}", args[..args.len().min(3)].join(" ")));
    Ok(())
}

/// The game's table file (runtime/game_tbl.c reads it into the app's game library): the values `wtbuild tables` wrote
/// into `gen` as C (a PC compiles those into its game library), then main's symbols and the port's patches of it
pub fn game_tbl(gen: &Path, main_elf: Vec<u8>, log: &mut dyn FnMut(String)) -> Result<String, String> {
    let read = |n: &str| fs::read_to_string(gen.join(n)).map_err(|e| format!("{}: {} (wtbuild tables makes it)", gen.join(n).display(), e));
    let defines = |text: &str| -> Vec<(String, String)> {
        let line = |l: &str| {
            let mut w = l.strip_prefix("#define ")?.split_whitespace();
            let (name, v) = (w.next()?, w.next()?.to_lowercase());
            Some((name.to_string(), v.strip_prefix("0x")?.trim_end_matches(|c| c == 'u' || c == 'l').to_string()))
        };
        text.lines().filter_map(line).collect()
    };
    let mut t = String::from("# Witch Time: the tables of this dump (wtbuild; runtime/game_tbl.c)\n");
    for (name, v) in defines(&read("image_layout.h")?) {
        t += &format!("layout {} {}\n", name, v);
    }
    let known = include_str!("../../../runtime/split/nvn_sdk_addrs.h"); // the ones the runtime reads (others are the sdk lift's)
    for (name, v) in defines(&read("nvn_sdk_addrs.h")?) {
        let name = name.trim_start_matches("SDKA_");
        if known.contains(&format!("wt_sdka_{};", name)) {
            t += &format!("sdka {} {}\n", name, v);
        }
    }
    let braces = |text: &str| -> Option<String> { Some(text[text.find('{')? + 1..text.find('}')?].split(',').map(str::trim).filter(|w| !w.is_empty()).collect::<Vec<_>>().join(" ")) };
    t += &format!("devinfo {}\n", braces(&read("nvn_devinfo.h")?).ok_or("nvn_devinfo.h: no table")?);
    let data = read("sdkdata.c")?;
    for l in data.lines().filter(|l| l.trim_start().starts_with("{ \"")) {
        // { "name", dN, size },  with  static const unsigned char dN[] = {b,b,...};
        let w: Vec<&str> = l.split(|c| c == '"' || c == ',').map(str::trim).collect();
        let (name, array) = (w.get(1).ok_or("sdkdata.c")?, w.get(3).ok_or("sdkdata.c")?);
        let def = data.lines().find(|d| d.contains(&format!(" {}[] = ", array))).ok_or(format!("sdkdata.c: no {}", array))?;
        let hex: String = braces(def).ok_or("sdkdata.c")?.split(' ').map(|b| format!("{:02x}", b.parse::<u8>().unwrap_or(0))).collect();
        t += &format!("data {} {}\n", hex, name);
    }
    let mut im = lifter::Image::main(main_elf);
    lifter::eh::options_row_patches(&mut im)?;
    Ok(t + &lifter::eh::native_table(&im, log)?)
}

/// `wtbuild phone <folder> [--dump <dump>]`, run by the app on the phone itself (android/.../SetupActivity.java) with its
/// files folder: from the player's dump to what the game starts from, with no compiler. The dump is `<folder>/dump`
/// unless named: a folder with exefs/ and romfs/, or .nsp / .xci files with prod.keys beside them. Steps, each skipped
/// when its result is there: targets/exefs (main, sdk and main.elf), targets/romfs (a dump folder's is moved, not
/// copied: the phone has no room for two), then the tables (always: a new version of the app has new patches).
/// Lines starting with "step " are the app's progress.
pub fn phone(dir: &Path, dump: Option<PathBuf>, log: &mut dyn FnMut(String)) -> Result<(), String> {
    let (targets, dump) = (dir.join("targets"), dump.unwrap_or_else(|| dir.join("dump")));
    let (exefs, romfs) = (targets.join("exefs"), targets.join("romfs"));
    let err = |p: &Path, e: std::io::Error| format!("{}: {}", p.display(), e);
    if ["main", "sdk", "main.npdm"].iter().any(|f| !exefs.join(f).is_file()) || !romfs.is_dir() {
        if !dump.exists() {
            return Err(format!("no dump: put your own dump of the game in {} (a folder with exefs/ and romfs/, or its .nsp / .xci files with prod.keys)", dump.display()));
        }
        fs::create_dir_all(&exefs).map_err(|e| err(&exefs, e))?;
        match classify_dump(&dump, None)? {
            DumpSource::ExtractedDir => {
                log("step copying the game's code".into());
                place(&dump.join("exefs"), &exefs)?; // main, sdk, and main.npdm (the main thread's stack size)
                if !romfs.is_dir() {
                    log("step moving the game's data".into());
                    if fs::rename(dump.join("romfs"), &romfs).is_err() {
                        place(&dump.join("romfs"), &romfs)?; // another storage (a memory card): copied
                    }
                }
            }
            DumpSource::Nup(files) => {
                let set = crate::switch::nup::NupSet::open(&files)?;
                log("step reading the game's code".into());
                set.extract(&set.prog0.exefs, &exefs, &mut |_, _, _, _| {})?;
                let mut last = 0;
                set.extract(&set.prog0.romfs, &romfs, &mut |_, _, done, total| {
                    let pct = if total > 0 { done * 100 / total } else { 0 };
                    if pct != last {
                        last = pct;
                        log(format!("step extracting the game's data: {} %", pct));
                    }
                })?;
            }
            DumpSource::Packages(files) => {
                let ts = TitleSet::open(&files, None, None, Some(dir))?;
                log("step reading the game's code".into());
                ts.extract_prog0_exefs(&exefs)?;
                let mut last = 0;
                ts.extract_prog0_romfs(&romfs, &mut |_, _, done, total| {
                    let pct = if total > 0 { done * 100 / total } else { 0 };
                    if pct != last {
                        last = pct;
                        log(format!("step extracting the game's data: {} %", pct));
                    }
                })?;
            }
        }
    }
    if !exefs.join("main.elf").is_file() {
        let main = fs::read(exefs.join("main")).map_err(|e| err(&exefs.join("main"), e))?;
        fs::write(exefs.join("main.elf"), nso::nso2elf(&main)?.elf).map_err(|e| err(&exefs.join("main.elf"), e))?;
    }
    log("step reading the game's tables".into());
    // what `wtbuild tables` reads from a Witch Time folder on a PC
    for (name, text) in [
        ("lifter/sdklift_roots.txt", include_str!("../../../lifter/sdklift_roots.txt")),
        ("lifter/sdklift_install.txt", include_str!("../../../lifter/sdklift_install.txt")),
        ("runtime/gen_static/fake_whitelist.h", include_str!("../../../runtime/gen_static/fake_whitelist.h")),
        ("runtime/gen_static/fake_openlist.h", include_str!("../../../runtime/gen_static/fake_openlist.h")),
    ] {
        let p = dir.join(name);
        fs::create_dir_all(p.parent().unwrap()).map_err(|e| err(&p, e))?;
        fs::write(&p, text).map_err(|e| err(&p, e))?;
    }
    tables::run(dir, &mut |_| {})?;
    let main_elf = fs::read(exefs.join("main.elf")).map_err(|e| err(&exefs.join("main.elf"), e))?;
    let tbl = game_tbl(&layout::gen(dir), main_elf, &mut |_| {})?;
    let out = dir.join("build").join("game.tbl");
    fs::create_dir_all(out.parent().unwrap()).map_err(|e| err(&out, e))?;
    fs::write(out.with_extension("new"), tbl).and_then(|_| fs::rename(out.with_extension("new"), &out)).map_err(|e| err(&out, e))?;
    log("step ready".into());
    Ok(())
}

pub fn run(repo: &Path, out: Option<PathBuf>, push: bool, log: &mut dyn FnMut(String)) -> Result<(), String> {
    let (build, targets) = (layout::build(repo), repo.join("targets"));
    let elf = targets.join("exefs").join("main.elf");
    let mut img = fs::read(&elf).map_err(|e| format!("{}: {} (set Witch Time up on this PC first: wtbuild setup --dump <dump>)", elf.display(), e))?;
    // #253: the code mods compiled in as switches on a PC are patched in here as mods.ini has them now (main runs in place)
    let sw = crate::pchtxt::Switches::read(&elf.with_extension("switches"))?;
    let n = sw.apply_on(&mut img, &crate::pchtxt::read_settings(&crate::util::mods_ini(repo)));
    if !sw.keys.is_empty() {
        log(format!("code mod switches: {} of {} words patched in (those on in config/mods.ini)", n, sw.words.len()));
    }
    let game = Target::Android.out_dir(repo).join("game.tbl");
    fs::create_dir_all(game.parent().unwrap()).map_err(|e| e.to_string())?;
    fs::write(&game, game_tbl(&layout::gen(repo), img.clone(), log)?).map_err(|e| format!("{}: {}", game.display(), e))?;
    log(format!("game tables: {} ({} KB)", game.display(), fs::metadata(&game).map_or(0, |m| m.len() / 1024)));

    let out = out.unwrap_or_else(|| build.join("android-export"));
    let files = out.join("files");
    place(&game, &files.join("build").join("game.tbl"))?;
    place(&targets.join("exefs").join("sdk.elf"), &files.join("targets").join("exefs").join("sdk.elf"))?;
    // the main the table was made from (switches on patched in): the phone runs it in place
    let main_dst = files.join("targets").join("exefs").join("main.elf");
    if n == 0 {
        place(&elf, &main_dst)?;
    } else {
        let _ = fs::remove_file(&main_dst); // a hard link to targets' main.elf from an earlier export: never write through it
        fs::write(&main_dst, &img).map_err(|e| format!("{}: {}", main_dst.display(), e))?;
    }
    let n = place(&targets.join("romfs"), &files.join("targets").join("romfs"))?;
    // not config/: the PC's graphics.ini would replace the phone's defaults (fullscreen, a lower resolution scale)
    if repo.join("mods").is_dir() {
        place(&repo.join("mods"), &files.join("mods"))?;
    }
    let apk = fs::read_dir(link::prebuilt_dir(repo, Target::Android)).ok().and_then(|d| d.flatten().map(|e| e.path()).find(|p| p.extension().map_or(false, |x| x == "apk")));
    match &apk {
        Some(a) => place(a, &out.join("WitchTime.apk")).map(|_| ())?,
        None => log("no .apk in prebuilt-android/: take WitchTime-<version>-android.apk from the release".into()),
    }
    log(format!("{}: files/ ({} game data files) goes to Android/data/com.zexyen.witchtime/files on the phone, after the app was installed and started once", out.display(), n));
    if push {
        if let Some(a) = &apk {
            adb(&["install", "-r", &a.to_string_lossy()], log)?;
        }
        adb(&["shell", "mkdir", "-p", PACKAGE_FILES], log)?;
        adb(&["push", &format!("{}/.", files.display()), PACKAGE_FILES], log)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    /// the stand-in dump's tables as a file: each kind of line, with the values the generated C has
    #[test]
    fn game_tbl_of_the_stand_in() {
        let d = std::env::temp_dir().join(format!("wt-android-tbl-{}", std::process::id()));
        std::fs::create_dir_all(&d).unwrap();
        std::fs::write(d.join("image_layout.h"), "#define FILE_IMAGE       0x24b7688ULL\n#endif\n").unwrap();
        std::fs::write(d.join("nvn_sdk_addrs.h"), "#define SDKA_format_count 0x10ull\n#define SDKA_HalGM200_vt_120 0x450020ull\n").unwrap();
        std::fs::write(d.join("nvn_devinfo.h"), "static const int t[2] = {\n    55, -1,\n};\n").unwrap();
        std::fs::write(d.join("sdkdata.c"), "static const unsigned char d0[] = {1,255};\nconst SdkData sdk_data[] = {\n  { \"n\", d0, 2 },\n};\n").unwrap();
        let nso = std::fs::read(std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("testdata/fake_main/main.nso")).unwrap();
        let t = super::game_tbl(&d, crate::nso::nso2elf(&nso).unwrap().elf, &mut |_| {}).unwrap();
        for want in ["layout FILE_IMAGE 24b7688\n", "sdka format_count 10\n", "devinfo 55 -1\n", "data 01ff n\n", "\ntext "] {
            assert!(t.contains(want), "{} in {}", want, &t[..t.len().min(400)]);
        }
        assert!(!t.contains("HalGM200"));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn place_links_a_tree() {
        let d = std::env::temp_dir().join(format!("wt-android-place-{}", std::process::id()));
        std::fs::create_dir_all(d.join("a/b")).unwrap();
        std::fs::write(d.join("a/b/x"), b"1").unwrap();
        std::fs::write(d.join("a/y"), b"22").unwrap();
        assert_eq!(super::place(&d.join("a"), &d.join("out/a")).unwrap(), 2);
        assert_eq!(super::place(&d.join("a"), &d.join("out/a")).unwrap(), 2); // again, over what is there
        assert_eq!(std::fs::read(d.join("out/a/b/x")).unwrap(), b"1");
        let _ = std::fs::remove_dir_all(&d);
    }
}
