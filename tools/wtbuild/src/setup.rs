//! `wtbuild setup`: from a fresh clone and YOUR OWN dump to a runnable build, on Linux and Windows. The launcher follows
//! the step lines, build/setup_state.json and build/logs/; every step runs inside this program. The dump is one folder:
//! exefs/ (main, sdk, subsdk0, rtld, main.npdm: plain NSO files of the build in VERSION) and romfs/ (*.pkz, movie/).
//! Steps, resumable (a finished one is skipped; --from <step> repeats it and the rest; tools/wtbuild/README.md "Steps"):
//!   deps     the compiler and the libraries the link step needs (always runs)
//!   verify   the dump is the exact version this port handles (SHA-256, NSO build ID, RomFS manifest)
//!   convert  main, sdk, subsdk0 -> targets/exefs/*.elf (nso.rs); the ExeFS and RomFS placed under targets/
//!   mods     emulator-style code mods patched into targets/exefs/main.elf (pchtxt.rs; always runs)
//!   tables   runtime/gen/ from YOUR sdk and main (tables.rs)
//!   lift     main.elf -> build/gen_eh (lifter/)
//!   compile  build/gen_eh -> build/obj (compile.rs; the longest step)
//!   link     build/game.so and the runtime (link.rs)
//!   text     the PC settings rows' texts in the game's own glyphs, mods/witchtime-pc-settings/ (text.rs), and fixes to the
//!            game's own data, mods/_witchtime-fixes/ (fixes.rs)
//!   check    skipped: the lifter against Unicorn is a developer's tool (tools/lifter-check)

use crate::compile::{self, which};
use crate::switch::{self, nup::NupSet, DumpSource, TitleSet};
use crate::target::{self, Target};
use crate::util::{fmt_secs, py_repr, sha256_file};
use crate::{fixes, lifter, link, nso, pchtxt, tables, text};
use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Instant;

const STEPS: [&str; 11] = ["deps", "verify", "convert", "mods", "tables", "lift", "compile", "link", "book", "text", "check"];
/// cheap: deps finds the tools every later step uses, mods notices a changed mods folder
const ALWAYS: [&str; 2] = ["deps", "mods"];
const REDO_ON_UPDATE: [&str; 7] = ["tables", "lift", "compile", "link", "book", "text", "check"];

// ---- the one version this port handles
const VERSION: &str = "the build with main build ID b47cc79b88b7091e";
/// name, size, sha256, NSO build id
const EXEFS: [(&str, u64, &str, Option<&str>); 5] = [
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
const REQUIRED: [&str; 4] = ["main", "sdk", "subsdk0", "main.npdm"]; // subsdk0: main imports from it (movie playback)
const ROMFS_FILES: [(&str, u64, &str); 3] = [
    ("root_000.pkz", 7323136, "87e7d717d1ced64d155d07e0b5197b2b24c08317b03c89d7ad49671699b2ce88"),
    ("Text_000.pkz", 2395648, "e9eb6c45bf8ea944578497831e46baa80a6aedea3d2464e2f323b821f8b6c3c9"),
    ("chapter_000.pkz", 39040, "dac504642db7b44018613a0c8aef968208ab65f7d54bfd54dab77c48aa05209e"),
];
const ROMFS_MANIFEST: (usize, u64, &str) = (552, 15047510227, "4926189e02ad8f4a385ac36f21fd62a914926fd70778869bec2f4bd19afab741");
const UNSUPPORTED_ENCRYPTED: [&str; 3] = [".nca", ".nsz", ".xcz"];

/// the system libraries the link step uses when it builds the runtime: (what, a header the runtime includes, linker flags)
const SYSTEM_LIBS: [(&str, &str, &str); 5] = [
    ("SDL3", "SDL3/SDL.h", "-lSDL3"),
    ("Vulkan headers", "vulkan/vulkan.h", ""),
    (
        "glslang",
        "glslang/Include/glslang_c_interface.h",
        "-lglslang -lglslang-default-resource-limits",
    ),
    ("FFmpeg", "libavformat/avformat.h", "-lavformat -lavcodec -lswscale -lswresample -lavutil"),
    ("OpenGL", "", "-lGL"),
];
/// the same on Windows (llvm-mingw has the system's own; SDL3, the Vulkan headers, glslang and FFmpeg come with the developer's)
/// the same on macOS (Homebrew: sdl3 vulkan-headers glslang spirv-tools ffmpeg; OpenGL is the system's framework)
const MACOS_LIBS: [(&str, &str, &str); 6] = [
    ("SPIRV-Tools", "spirv-tools/libspirv.h", "-lSPIRV-Tools-opt -lSPIRV-Tools"),
    ("SDL3", "SDL3/SDL.h", "-lSDL3"),
    ("Vulkan headers", "vulkan/vulkan.h", ""),
    (
        "glslang",
        "glslang/Include/glslang_c_interface.h",
        "-lglslang -lglslang-default-resource-limits",
    ),
    ("FFmpeg", "libavformat/avformat.h", "-lavformat -lavcodec -lswscale -lswresample -lavutil"),
    ("OpenGL", "", "-framework OpenGL"),
];
const WINDOWS_LIBS: [(&str, &str, &str); 4] = [
    ("SDL3", "SDL3/SDL.h", "-lSDL3"),
    ("Vulkan headers", "vulkan/vulkan.h", ""),
    (
        "glslang",
        "glslang/Include/glslang_c_interface.h",
        "-lglslang -lglslang-default-resource-limits",
    ),
    ("FFmpeg", "libavformat/avformat.h", "-lavformat -lavcodec -lswscale -lswresample -lavutil"),
];

const USAGE: &str = "usage: wtbuild setup [--dump <folder|.nup|.nsp|.xci>] [--update <.nup|.nsp|.xci>] [--keys <prod.keys>] [--title-keys <title.keys>] [--jobs N] [--only <step> | --from <step>] [--status] [--accept-modified] [--move-dump]
                     [--accept-licenses <nvidia,amd,intel>]
                     [--mods <folder>] [--llvm <folder>] [--repo <folder>]
steps: deps verify convert mods tables lift compile link book text check (tools/wtbuild/README.md, \"Steps\", describes them)";

struct Fail(String);

fn say(msg: impl AsRef<str>) {
    println!("{}", msg.as_ref());
    let _ = std::io::stdout().flush();
}

struct Args {
    dump: Option<String>,
    update: Option<String>,
    keys: Option<String>,
    title_keys: Option<String>,
    jobs: Option<usize>,
    only: Option<String>,
    from: Option<String>,
    status: bool,
    accept_modified: bool,
    move_dump: bool,
    accept_licenses: Vec<crate::runtimes::Vendor>,
    mods: Option<String>,
    llvm: Option<String>,
    repo: Option<String>,
}

fn parse(args: &[String]) -> Result<Args, String> {
    let mut a = Args {
        dump: None,
        update: None,
        keys: None,
        title_keys: None,
        jobs: None,
        only: None,
        from: None,
        status: false,
        accept_modified: false,
        move_dump: false,
        accept_licenses: Vec::new(),
        mods: None,
        llvm: None,
        repo: None,
    };
    let mut it = args.iter();
    while let Some(k) = it.next() {
        let (k, inline) = match k.split_once('=') {
            Some((k, v)) if k.starts_with("--") => (k, Some(v.to_string())),
            _ => (k.as_str(), None),
        };
        let mut val = || {
            inline
                .clone()
                .or_else(|| it.next().cloned())
                .ok_or(format!("argument {}: expected one argument", k))
        };
        match k {
            "--dump" => a.dump = Some(val()?),
            "--update" => a.update = Some(val()?),
            "--keys" => a.keys = Some(val()?),
            "--title-keys" => a.title_keys = Some(val()?),
            "--jobs" => a.jobs = Some(val()?.parse().map_err(|_| "argument --jobs: invalid int value".to_string())?),
            "--only" | "--from" => {
                let v = val()?;
                if !STEPS.contains(&v.as_str()) {
                    return Err(format!("argument {}: invalid choice: '{}' (choose from {})", k, v, STEPS.join(", ")));
                }
                if k == "--only" {
                    a.only = Some(v)
                } else {
                    a.from = Some(v)
                }
            }
            "--status" => a.status = true,
            "--accept-modified" => a.accept_modified = true,
            "--move-dump" => a.move_dump = true,
            "--accept-licenses" => {
                for v in crate::runtimes::parse_list(&val()?)? {
                    if !a.accept_licenses.contains(&v) {
                        a.accept_licenses.push(v);
                    }
                }
            }
            "--mods" => a.mods = Some(val()?),
            "--llvm" => a.llvm = Some(val()?),
            "--repo" => a.repo = Some(val()?),
            "--toolchain" => {
                let v = val()?;
                if v != Target::host().name() {
                    return Err(format!("--toolchain {}: wtbuild builds for this system ({})", v, Target::host().name()));
                }
            }
            _ => return Err(format!("unrecognized arguments: {}", k)),
        }
    }
    Ok(a)
}

/// os.path.abspath: absolute, normalised, symbolic links kept
#[cfg(windows)]
fn abspath(p: &str) -> String {
    // GetFullPathNameW, which also takes out . and ..
    std::path::absolute(p)
        .map(|a| a.to_string_lossy().into_owned())
        .unwrap_or_else(|_| p.to_string())
}

/// os.path.abspath: absolute, normalised, symbolic links kept
#[cfg(not(windows))]
fn abspath(p: &str) -> String {
    let base = if p.starts_with('/') {
        PathBuf::new()
    } else {
        std::env::current_dir().unwrap_or_default()
    };
    let full = base.join(p);
    let mut parts: Vec<String> = Vec::new();
    for c in full.components() {
        match c {
            std::path::Component::ParentDir => {
                parts.pop();
            }
            std::path::Component::Normal(s) => parts.push(s.to_string_lossy().into_owned()),
            _ => {}
        }
    }
    format!("/{}", parts.join("/"))
}

struct Ctx {
    a: Args,
    repo: String,
    build: PathBuf,
    targets: PathBuf,
    logs: PathBuf,
    state_file: PathBuf,
    state: Map<String, Value>,
    dump: Option<String>,
    update: Option<String>,
    keys: Option<String>,
    title_keys: Option<String>,
    jobs: usize,
    clang: String,
}

impl Ctx {
    fn root(&self) -> &Path {
        Path::new(&self.repo)
    }

    fn dump_source(&self) -> Result<Option<DumpSource>, Fail> {
        let Some(dump) = self.dump.as_deref() else {
            return Ok(None);
        };
        let upd = self.update.as_deref().map(Path::new);
        switch::classify_dump(Path::new(dump), upd).map(Some).map_err(Fail)
    }

    fn is_package_dump(&self) -> bool {
        if self.update.is_some() {
            return true;
        }
        let Some(dump) = self.dump.as_deref() else {
            return false;
        };
        let p = Path::new(dump);
        switch::is_package_file(p)
            || switch::nup::is_nup_file(p)
            || matches!(switch::classify_dump(p, None), Ok(DumpSource::Packages(_)))
    }

    fn save(&self) {
        let _ = fs::create_dir_all(&self.build);
        let mut s = String::new();
        dump_json(&Value::Object(self.state.clone()), 0, &mut s);
        let _ = fs::write(&self.state_file, s);
    }

    fn done(&mut self) -> &mut Map<String, Value> {
        if !matches!(self.state.get("done"), Some(Value::Object(_))) {
            self.state.insert("done".into(), json!({}));
        }
        self.state.get_mut("done").unwrap().as_object_mut().unwrap()
    }

    /// a step's work with its output in build/logs/<step>.log; a failure says where to look, with the log's end
    fn logged(&self, step: &str, f: impl FnOnce(&mut dyn FnMut(String)) -> Result<(), String>) -> Result<String, Fail> {
        let _ = fs::create_dir_all(&self.logs);
        let path = self.logs.join(format!("{}.log", step));
        let mut file = fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(&path)
            .map_err(|e| Fail(format!("{}: {}", path.display(), e)))?;
        let _ = write!(file, "\n$ wtbuild {}\n", step);
        let t0 = Instant::now();
        let mut written = String::new();
        let r = f(&mut |l: String| {
            let _ = writeln!(file, "{}", l);
            let _ = file.flush();
            written.push_str(&l);
            written.push('\n');
        });
        if let Err(e) = r {
            let _ = writeln!(file, "{}", e);
            written.push_str(&e);
            return Err(Fail(format!(
                "{} failed after {}; see {}\n{}",
                step,
                fmt_secs(t0.elapsed().as_secs_f64()),
                path.display(),
                compile::tail(&written, 1500)
            )));
        }
        Ok(written)
    }
}

/// what the build's children see: the runtime's and lifter's test switches never reach them
pub fn child_env(c: &mut Command) {
    for (k, _) in std::env::vars_os() {
        let u = k.to_string_lossy().to_uppercase();
        if u.starts_with("WT_") || u.starts_with("RECOMP_") || u.starts_with("RECOMPS_") {
            c.env_remove(&k);
        }
    }
}

/// Python's json.dump(v, indent=1), the spelling of build/setup_state.json
pub fn dump_json(v: &Value, level: usize, out: &mut String) {
    match v {
        Value::Null => out.push_str("null"),
        Value::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
        Value::Number(n) => {
            if n.is_f64() {
                out.push_str(&py_repr(n.as_f64().unwrap()))
            } else {
                out.push_str(&n.to_string())
            }
        }
        Value::String(s) => out.push_str(&crate::py::json_str(s)),
        Value::Array(a) if a.is_empty() => out.push_str("[]"),
        Value::Object(m) if m.is_empty() => out.push_str("{}"),
        Value::Array(a) => {
            out.push('[');
            for (i, x) in a.iter().enumerate() {
                out.push_str(if i > 0 { ",\n" } else { "\n" });
                out.push_str(&" ".repeat(level + 1));
                dump_json(x, level + 1, out);
            }
            out.push('\n');
            out.push_str(&" ".repeat(level));
            out.push(']');
        }
        Value::Object(m) => {
            out.push('{');
            for (i, (k, x)) in m.iter().enumerate() {
                out.push_str(if i > 0 { ",\n" } else { "\n" });
                out.push_str(&" ".repeat(level + 1));
                out.push_str(&crate::py::json_str(k));
                out.push_str(": ");
                dump_json(x, level + 1, out);
            }
            out.push('\n');
            out.push_str(&" ".repeat(level));
            out.push('}');
        }
    }
}

// ---------------------------------------------------------------------------------------------- steps
fn step_deps(cx: &mut Ctx) -> Result<(), Fail> {
    let t = Target::host();
    let clang_exe = target::exe("clang");
    let bundled = cx.root().join("deps").join("llvm").join("bin").join(&clang_exe);
    let clang = if let Some(l) = &cx.a.llvm {
        let p = PathBuf::from(abspath(l));
        if !p.join("bin").join(&clang_exe).exists() {
            return Err(Fail(format!("--llvm {}: there is no bin/{} in it", l, clang_exe)));
        }
        std::env::set_var("LLVM_ROOT", &p);
        p.join("bin").join(&clang_exe).to_string_lossy().into_owned()
    } else if bundled.exists() {
        // A release ships its own clang in deps/llvm: an ambient LLVM_ROOT (e.g. an older system LLVM on Windows)
        // or a saved path in setup_state.json must not override it unless --llvm was passed explicitly.
        bundled.to_string_lossy().into_owned()
    } else {
        if std::env::var_os("LLVM_ROOT").is_none() {
            if let Some(saved) = cx.state.get("tools").and_then(|t| t.get("LLVM_ROOT")).and_then(|v| v.as_str()) {
                if Path::new(saved).join("bin").join(&clang_exe).exists() {
                    std::env::set_var("LLVM_ROOT", saved);
                }
            }
        }
        compile::find_clang(cx.root())
    };
    if !Path::new(&clang).exists() && which(&clang).is_none() {
        return Err(Fail(if t.windows() {
            "clang not found: a release has it in deps\\llvm; a checkout needs llvm-mingw (--llvm <folder>, README)".into()
        } else if t.macos() {
            "clang not found: install Apple's Command Line Tools (xcode-select --install)".into()
        } else {
            "clang not found on PATH (install clang and lld from your distribution)".into()
        }));
    }
    let mut tools = Map::new();
    tools.insert("TOOLCHAIN".into(), json!(t.name()));
    if cx.a.llvm.is_some() || !bundled.exists() {
        if let Some(l) = std::env::var_os("LLVM_ROOT") {
            tools.insert("LLVM_ROOT".into(), json!(l.to_string_lossy()));
        }
    }
    let ver = Command::new(&clang)
        .arg("--version")
        .output()
        .map(|o| String::from_utf8_lossy(&o.stdout).lines().next().unwrap_or("").to_string())
        .unwrap_or_default();
    say(format!("  compiler ({}): {}   [{}]", t.name(), ver, clang));
    let probe = cx.build.join("probe");
    fs::create_dir_all(&probe).map_err(|e| Fail(e.to_string()))?;
    if link::has_prebuilt(cx.root()) {
        // a release: the runtime is prebuilt, and this PC only compiles and links game.so, without system headers
        let src = probe.join("t.c");
        let mut code = String::from(
            "#include <string.h>\n#include <math.h>\n#include <stdint.h>\ndouble t(double *d, const void *s) { memcpy(d, s, 8); return trunc(*d); }\n",
        );
        if t.windows() {
            code += "int __stdcall DllMainCRTStartup(void *m, unsigned long r, void *p) { return 1; }\n";
            // as game_shim.c's
        }
        fs::write(&src, code).map_err(|e| Fail(e.to_string()))?;
        let mut c = Command::new(&clang);
        c.args(t.clang_flags())
            .args(t.cpu_level_for(&clang))
            .args(if t.macos() { &["-shared", "-O2"][..] } else { &["-shared", "-O2", "-nostdlib"][..] })
            .args(t.linker())
            .args(t.pic())
            .args(link::freestanding(cx.root()))
            .arg(&src);
        if t.windows() {
            c.arg(cx.root().join(link::PREBUILT).join("libucrtbase.a")); // memcpy and trunc from the UCRT, as game.dll
        }
        c.arg("-o").arg(probe.join(format!("t.{}", t.game_lib().rsplit('.').next().unwrap())));
        let (code, out, _) = compile::run(&mut c, Some(120));
        if code != Some(0) {
            return Err(Fail(format!(
                "the compiler cannot build a library with the lld linker (the bundled one is deps/llvm)\n{}",
                compile::tail(&out, 800)
            )));
        }
        say("  compiler builds the game's library: ok");
        let missing = link::prebuilt_missing(cx.root());
        if !missing.is_empty() {
            return Err(Fail(if t.windows() {
                let mf = missing.iter().any(|d| d.to_ascii_lowercase().starts_with("mf"));
                format!(
                    "the game needs these DLLs, which this PC does not have: {}{} (README, \"Build (Windows)\")",
                    missing.join(", "),
                    if mf {
                        ". The MF ones are Media Foundation, which Windows N editions get from Microsoft's Media Feature Pack"
                    } else {
                        ""
                    }
                )
            } else {
                format!(
                    "the game needs these libraries, which are not installed: {}. Install them from your distribution (README, \"Build (Linux)\")",
                    missing.join(", ")
                )
            }));
        }
        say("  runtime: prebuilt, its libraries are installed");
    } else {
        let src = probe.join("p.c");
        let exe = probe.join(target::exe("p"));
        fs::write(&src, "#include <stdio.h>\nint main(void){puts(\"ok\");return 0;}\n").map_err(|e| Fail(e.to_string()))?;
        let build_run = |extra: &[&str]| -> Result<(), String> {
            let o = Command::new(&clang)
                .args(t.clang_flags())
                .arg(&src)
                .arg("-o")
                .arg(&exe)
                .args(extra)
                .output()
                .map_err(|e| e.to_string())?;
            if !o.status.success() {
                return Err(compile::tail(&(String::from_utf8_lossy(&o.stdout).into_owned() + &String::from_utf8_lossy(&o.stderr)), 800).to_string());
            }
            let r = Command::new(&exe).output().map_err(|e| e.to_string())?;
            if String::from_utf8_lossy(&r.stdout).trim() != "ok" {
                return Err("the program did not print ok".into());
            }
            Ok(())
        };
        let os = match t {
            Target::Windows => "Windows",
            Target::MacOS => "macOS",
            Target::Linux | Target::Android => "Linux",
        };
        build_run(&[]).map_err(|e| Fail(format!("the compiler cannot build and run a {} program\n{}", os, e)))?;
        let linker = t.linker();
        build_run(&linker.iter().map(String::as_str).collect::<Vec<_>>()).map_err(|e| {
            Fail(format!(
                "clang works, but not with the lld linker: install lld (ld.lld) from your distribution\n{}",
                e
            ))
        })?;
        say(format!("  compiler builds and runs a {} program: ok", os));
        if std::env::var_os("WTBUILD_SKIP_LIB_CHECK").is_none() {
            let mut missing = Vec::new();
            let wanted = match t {
                Target::Windows => &WINDOWS_LIBS[..],
                Target::MacOS => &MACOS_LIBS[..],
                Target::Linux | Target::Android => &SYSTEM_LIBS[..],
            };
            for (what, header, libs) in wanted {
                let c = probe.join("lib.c");
                let inc = if header.is_empty() {
                    String::new()
                } else {
                    format!("#include <{}>\n", header)
                };
                let _ = fs::write(&c, format!("{}int main(void){{return 0;}}\n", inc));
                let ok = Command::new(&clang)
                    .args(t.clang_flags())
                    .arg(&c)
                    .arg("-o")
                    .arg(probe.join("lib"))
                    .args(t.linker())
                    .args(t.lib_dirs())
                    .args(libs.split_whitespace())
                    .output()
                    .map(|o| o.status.success())
                    .unwrap_or(false);
                if !ok {
                    missing.push(format!(
                        "{} ({})",
                        what,
                        [*header, *libs].iter().filter(|s| !s.is_empty()).cloned().collect::<Vec<_>>().join(", ")
                    ));
                }
            }
            if !missing.is_empty() {
                return Err(Fail(if t.windows() {
                    format!(
                        "the development files of these libraries are missing: {}. Name their folders in CPATH and LIBRARY_PATH (README, \"Build (Windows)\")",
                        missing.join("; ")
                    )
                } else if t.macos() {
                    format!(
                        "the development files of these libraries are missing: {}. Install them with Homebrew (README, \"Build (macOS)\")",
                        missing.join("; ")
                    )
                } else {
                    format!(
                        "the development files of these libraries are missing: {}. Install them from your distribution (README, \"Build (Linux)\")",
                        missing.join("; ")
                    )
                }));
            }
            say(if t.windows() {
                "  SDL3, Vulkan headers, glslang: ok"
            } else {
                "  SDL3, Vulkan headers, glslang, FFmpeg, OpenGL: ok"
            });
        }
    }
    cx.clang = clang;
    cx.state.insert("tools".into(), Value::Object(tools));
    Ok(())
}

/// every file below root with its size: symbolic links to folders are not followed (os.walk)
fn walk_files(root: &Path, rel: &str, out: &mut Vec<(String, PathBuf)>) {
    let Ok(rd) = fs::read_dir(root) else { return };
    for e in rd.flatten() {
        let p = e.path();
        let name = e.file_name().to_string_lossy().into_owned();
        let r = if rel.is_empty() { name } else { format!("{}/{}", rel, name) };
        let is_dir = fs::metadata(&p).map(|m| m.is_dir()).unwrap_or(false);
        if is_dir {
            if !e.file_type().map(|t| t.is_symlink()).unwrap_or(false) {
                walk_files(&p, &r, out);
            }
        } else {
            out.push((r, p));
        }
    }
}

/// (count, total bytes, sha256 of "<rel path>\t<size>\n" lines sorted by byte value) and {path: size}
fn romfs_manifest(root: &Path) -> ((usize, u64, String), HashMap<String, u64>) {
    let mut files = Vec::new();
    walk_files(root, "", &mut files);
    let sizes: HashMap<String, u64> = files.iter().map(|(r, p)| (r.clone(), fs::metadata(p).map(|m| m.len()).unwrap_or(0))).collect();
    let mut lines: Vec<Vec<u8>> = sizes.iter().map(|(r, s)| format!("{}\t{}\n", r, s).into_bytes()).collect();
    lines.sort();
    let mut h = Sha256::new();
    for l in &lines {
        h.update(l);
    }
    ((sizes.len(), sizes.values().sum(), crate::util::hex(&h.finalize())), sizes)
}

fn step_verify_packages(cx: &mut Ctx, dump: &str, pkg_files: &[PathBuf]) -> Result<(), Fail> {
    let ts = TitleSet::open(pkg_files, cx.keys.as_deref().map(Path::new), cx.title_keys.as_deref().map(Path::new), Some(cx.root())).map_err(Fail)?;
    say(format!("  keys: {}", ts.keys_path.display()));
    let exefs = ts.open_prog0_exefs().map_err(Fail)?;
    let mut warnings = Vec::new();
    for (name, _size, digest, bid) in EXEFS {
        let Some(data) = exefs.read_file(name).map_err(Fail)? else {
            if REQUIRED.contains(&name) {
                return Err(Fail(format!(
                    "exefs/{} is missing from the update NSP/XCI (expected main, sdk, subsdk0, rtld, main.npdm)",
                    name
                )));
            }
            warnings.push(format!("exefs/{} is missing", name));
            continue;
        };
        let magic: &[u8] = if name == "main.npdm" { b"META" } else { b"NSO0" };
        if data.get(..4) != Some(magic) {
            return Err(Fail(format!(
                "exefs/{} is not a plain {} file (magic {}): check your prod.keys and NSP/XCI files",
                name,
                if name == "main.npdm" { "NPDM" } else { "NSO" },
                crate::py::repr_bytes(&data[..data.len().min(4)])
            )));
        }
        let sha = crate::util::hex(&Sha256::digest(&data));
        if sha == digest {
            continue;
        }
        let got = if data.len() >= 0x54 && &data[..4] == b"NSO0" {
            Some(crate::util::hex(&data[0x40..0x54]))
        } else {
            None
        };
        if bid.is_some() && got.as_deref() == bid {
            say(format!(
                "  exefs/{}: same build ID, different file (recompressed?); segment hashes are checked in convert",
                name
            ));
        } else if name == "main" || name == "sdk" {
            return Err(Fail(format!(
                "exefs/{} is a different version (another update or region), or a modified file (build ID {}). This port handles only {} (main build ID {}).",
                name,
                got.unwrap_or_else(|| "None".into()),
                VERSION,
                EXEFS[0].3.unwrap()
            )));
        } else {
            warnings.push(format!("exefs/{} differs from the expected version (modified or other version)", name));
        }
    }

    let romfs = ts.open_prog0_romfs().map_err(Fail)?;
    let ((count, total, digest), sizes) = romfs.manifest();
    if digest != ROMFS_MANIFEST.2 {
        let missing: Vec<&str> = ROMFS_FILES.iter().map(|(p, _, _)| *p).filter(|p| !sizes.contains_key(*p)).collect();
        let msg = format!("romfs: {} files / {} bytes, expected {} / {}", count, total, ROMFS_MANIFEST.0, ROMFS_MANIFEST.1);
        if !missing.is_empty() {
            return Err(Fail(format!(
                "{}: {} not found in RomFS (wrong game or not {})",
                msg,
                missing.join(", "),
                VERSION
            )));
        }
        if count < ROMFS_MANIFEST.0 {
            return Err(Fail(format!("{}: files are missing (incomplete package, or not {})", msg, VERSION)));
        }
        warnings.push(format!("{}: the file list differs (other version, or modded)", msg));
    }
    for (rel, size, want) in ROMFS_FILES {
        let ok = match romfs.find(rel) {
            Some(f) if f.size == size => romfs.sha256_file(f).map_err(Fail)? == want,
            _ => false,
        };
        if !ok {
            warnings.push(format!("romfs/{} differs (corrupt, wrong prod.keys, other version, or modded)", rel));
        }
    }

    // Verify Program 1 (The Old Picture Book / Bayonetta Origins prologue) so it is guaranteed included
    let mut has_prog1_ok = false;
    if ts.has_prog1() {
        let p1_exefs = ts.open_prog1_exefs().map_err(Fail)?.unwrap();
        let p1_romfs = ts.open_prog1_romfs().map_err(Fail)?.unwrap();
        let mut p1_bad = false;
        for (name, size, want) in PROGRAM1_EXEFS {
            match p1_exefs.read_file(name).map_err(Fail)? {
                Some(bytes) if bytes.len() as u64 == size && crate::util::hex(&Sha256::digest(&bytes)) == want => {}
                _ => {
                    warnings.push(format!("program1/exefs/{} differs from the expected version", name));
                    p1_bad = true;
                }
            }
        }
        if p1_romfs.find("root_000.pkz").is_none() {
            warnings.push("program1/romfs/root_000.pkz is missing".into());
            p1_bad = true;
        } else {
            let ((p1_count, p1_total, p1_digest), _) = p1_romfs.manifest();
            if p1_digest != PROGRAM1_ROMFS_MANIFEST.2 {
                warnings.push(format!(
                    "program1/romfs: {} files / {} bytes, expected {} / {}",
                    p1_count, p1_total, PROGRAM1_ROMFS_MANIFEST.0, PROGRAM1_ROMFS_MANIFEST.1
                ));
                p1_bad = true;
            }
            for (rel, size, want) in PROGRAM1_ROMFS_FILES {
                let ok = match p1_romfs.find(rel) {
                    Some(f) if f.size == size => p1_romfs.sha256_file(f).map_err(Fail)? == want,
                    _ => false,
                };
                if !ok {
                    warnings.push(format!("program1/romfs/{} differs from the expected version", rel));
                    p1_bad = true;
                }
            }
        }
        if !p1_bad {
            has_prog1_ok = true;
            say(format!(
                "  program 1 (The Old Picture Book prologue): ok ({} RomFS files)",
                p1_romfs.files.len()
            ));
        }
    } else {
        warnings.push(
            "Program 1 (The Old Picture Book prologue) was not found in the NSP/XCI files; Update 1.2.0 should include it".into(),
        );
    }

    for w in &warnings {
        say(format!("  warning: {}", w));
    }
    if !warnings.is_empty() && !cx.a.accept_modified {
        return Err(Fail(format!(
            "the NSP/XCI package differs from the supported version, {} (above). Fix it, or run again with --accept-modified to continue at your own risk (mods are not blocked, but are unsupported).",
            VERSION
        )));
    }
    cx.state.insert("dump".into(), json!(dump));
    if let Some(upd) = &cx.update {
        cx.state.insert("update".into(), json!(upd));
    } else {
        cx.state.remove("update");
    }
    cx.state.insert("keys".into(), json!(ts.keys_path.to_string_lossy()));
    if let Some(tk) = &cx.title_keys {
        cx.state.insert("title_keys".into(), json!(tk));
    } else {
        cx.state.remove("title_keys");
    }
    say(format!(
        "  exefs{} and romfs match the supported version: {} ({} RomFS files)",
        if has_prog1_ok { ", program 1," } else { "" },
        VERSION,
        count
    ));
    Ok(())
}

/// a .nup (unencrypted: no keys) read in place, from its table of contents: the sizes and SHA-256 it keeps for each file
/// (convert checks every file's bytes against them as it writes it out). Program 0's ExeFS is the update's, its RomFS the
/// base's with the update's on top (switch/nup.rs)
fn step_verify_nup(cx: &mut Ctx, dump: &str, nup_files: &[PathBuf]) -> Result<(), Fail> {
    let set = NupSet::open(nup_files).map_err(Fail)?;
    let mut warnings = Vec::new();
    for (name, _size, digest, bid) in EXEFS {
        let Some(&f) = set.prog0.exefs.get(name) else {
            if REQUIRED.contains(&name) {
                return Err(Fail(format!("exefs/{} is missing from the .nup (expected main, sdk, subsdk0, rtld, main.npdm)", name)));
            }
            warnings.push(format!("exefs/{} is missing", name));
            continue;
        };
        if crate::util::hex(&set.file(f).sha256) == digest {
            continue;
        }
        let data = set.read(f).map_err(Fail)?;
        let magic: &[u8] = if name == "main.npdm" { b"META" } else { b"NSO0" };
        if data.get(..4) != Some(magic) {
            return Err(Fail(format!(
                "exefs/{} is not a plain {} file (magic {}): the .nup must hold the game's decrypted files",
                name,
                if name == "main.npdm" { "NPDM" } else { "NSO" },
                crate::py::repr_bytes(&data[..data.len().min(4)])
            )));
        }
        let got = if data.len() >= 0x54 { Some(crate::util::hex(&data[0x40..0x54])) } else { None };
        if bid.is_some() && got.as_deref() == bid {
            say(format!("  exefs/{}: same build ID, different file (recompressed?); segment hashes are checked in convert", name));
        } else if name == "main" && !set.has_update {
            return Err(Fail(format!(
                "the .nup holds the base game without Update 1.2.0 (main build ID {}). Pick the update's .nup as the update too, or make one .nup with the game and Update 1.2.0.",
                got.unwrap_or_else(|| "None".into())
            )));
        } else if name == "main" || name == "sdk" {
            return Err(Fail(format!(
                "exefs/{} is a different version (another update or region), or a modified file (build ID {}). This port handles only {} (main build ID {}).",
                name,
                got.unwrap_or_else(|| "None".into()),
                VERSION,
                EXEFS[0].3.unwrap()
            )));
        } else {
            warnings.push(format!("exefs/{} differs from the expected version (modified or other version)", name));
        }
    }
    let (count, total, digest) = NupSet::manifest(&set.prog0.romfs, &set);
    if digest != ROMFS_MANIFEST.2 {
        let missing: Vec<&str> = ROMFS_FILES.iter().map(|(p, _, _)| *p).filter(|p| !set.prog0.romfs.contains_key(*p)).collect();
        let msg = format!("romfs: {} files / {} bytes, expected {} / {}", count, total, ROMFS_MANIFEST.0, ROMFS_MANIFEST.1);
        if !missing.is_empty() {
            return Err(Fail(format!("{}: {} not found in the .nup's RomFS (wrong game or not {})", msg, missing.join(", "), VERSION)));
        }
        if count < ROMFS_MANIFEST.0 {
            return Err(Fail(format!("{}: files are missing (incomplete .nup: the base game's RomFS with the update's, or not {})", msg, VERSION)));
        }
        warnings.push(format!("{}: the file list differs (other version, or modded)", msg));
    }
    for (rel, size, want) in ROMFS_FILES {
        let ok = set.prog0.romfs.get(rel).map(|&f| set.file(f)).map_or(false, |f| f.size == size && crate::util::hex(&f.sha256) == want);
        if !ok {
            warnings.push(format!("romfs/{} differs (corrupt, other version, or modded)", rel));
        }
    }
    // Program 1 (The Old Picture Book prologue): a .nup holds one program, so usually without it; the book step skips it
    match &set.prog1 {
        Some(p1) => {
            for (name, size, want) in PROGRAM1_EXEFS {
                let ok = p1.exefs.get(name).map(|&f| set.file(f)).map_or(false, |f| f.size == size && crate::util::hex(&f.sha256) == want);
                if !ok {
                    warnings.push(format!("program1/exefs/{} differs from the expected version", name));
                }
            }
            if NupSet::manifest(&p1.romfs, &set).2 != PROGRAM1_ROMFS_MANIFEST.2 {
                warnings.push("program1/romfs differs from the expected Program 1 RomFS".into());
            }
        }
        None => say("  no Program 1 in the .nup: the game plays, The Old Picture Book prologue cannot open (README, \"The picture book\")"),
    }
    for w in &warnings {
        say(format!("  warning: {}", w));
    }
    if !warnings.is_empty() && !cx.a.accept_modified {
        return Err(Fail(format!(
            "the .nup differs from the supported version, {} (above). Fix it, or run again with --accept-modified to continue at your own risk (mods are not blocked, but are unsupported).",
            VERSION
        )));
    }
    cx.state.insert("dump".into(), json!(dump));
    match &cx.update {
        Some(upd) => cx.state.insert("update".into(), json!(upd)),
        None => cx.state.remove("update"),
    };
    say(format!("  exefs and romfs match the supported version: {} ({} RomFS files, from the .nup: no keys needed)", VERSION, count));
    Ok(())
}

fn step_verify(cx: &mut Ctx) -> Result<(), Fail> {
    let Some(dump) = cx.dump.clone() else {
        return Err(Fail("--dump <folder|.nup|.nsp|.xci> is required".into()));
    };
    match cx.dump_source()? {
        Some(DumpSource::Packages(pkg_files)) => return step_verify_packages(cx, &dump, &pkg_files),
        Some(DumpSource::Nup(nup_files)) => return step_verify_nup(cx, &dump, &nup_files),
        _ => {}
    }
    // unsupported encrypted packages anywhere outside romfs/
    fn scan(d: &Path) -> Result<(), Fail> {
        let Ok(rd) = fs::read_dir(d) else { return Ok(()) };
        let mut dirs = Vec::new();
        let mut bad = None;
        for e in rd.flatten() {
            let n = e.file_name().to_string_lossy().into_owned();
            if fs::metadata(e.path()).map(|m| m.is_dir()).unwrap_or(false) {
                if n.to_lowercase() != "romfs" && !e.file_type().map(|t| t.is_symlink()).unwrap_or(false) {
                    dirs.push(e.path());
                }
            } else if bad.is_none() && UNSUPPORTED_ENCRYPTED.iter().any(|x| n.to_lowercase().ends_with(x)) {
                bad = Some(n);
            }
        }
        if let Some(b) = bad {
            return Err(Fail(format!(
                "{}: unsupported package format ({}). Give a .nsp/.xci file (with prod.keys), or extracted ExeFS and RomFS folders (README, \"What you extract from your own console\").",
                d.display(),
                crate::py::repr_str(&b)
            )));
        }
        dirs.iter().try_for_each(|d| scan(d))
    }
    scan(Path::new(&dump))?;
    let (exefs, mut romfs) = (exefs_source(Path::new(&dump), &cx.targets), Path::new(&dump).join("romfs"));
    if !romfs.is_dir() && cx.targets.join("romfs").is_dir() {
        romfs = cx.targets.join("romfs"); // moved into the build folder by an earlier run (--move-dump)
    }
    for d in [&exefs, &romfs] {
        if !d.is_dir() {
            return Err(Fail(format!("{} is missing: the dump folder needs exefs/ and romfs/", d.display())));
        }
    }
    let mut warnings = Vec::new();
    for (name, _size, digest, bid) in EXEFS {
        let p = exefs.join(name);
        if !p.is_file() {
            if REQUIRED.contains(&name) {
                return Err(Fail(format!(
                    "exefs/{} is missing: extract the whole ExeFS (main, sdk, subsdk0, rtld, main.npdm)",
                    name
                )));
            }
            warnings.push(format!("exefs/{} is missing", name));
            continue;
        }
        let head = fs::read(&p).map(|b| b[..b.len().min(0x54)].to_vec()).unwrap_or_default();
        let magic: &[u8] = if name == "main.npdm" { b"META" } else { b"NSO0" };
        if head.get(..4) != Some(magic) {
            return Err(Fail(format!(
                "exefs/{} is not a plain {} file (magic {}): give decrypted, extracted files",
                name,
                if name == "main.npdm" { "NPDM" } else { "NSO" },
                crate::py::repr_bytes(&head[..head.len().min(4)])
            )));
        }
        if sha256_file(&p).ok().as_deref() == Some(digest) {
            continue;
        }
        let got = if head.len() >= 0x54 && &head[..4] == b"NSO0" {
            Some(crate::util::hex(&head[0x40..0x54]))
        } else {
            None
        };
        if bid.is_some() && got.as_deref() == bid {
            say(format!(
                "  exefs/{}: same build ID, different file (recompressed?); segment hashes are checked in convert",
                name
            ));
        } else if name == "main" || name == "sdk" {
            return Err(Fail(format!(
                "exefs/{} is a different version (another update or region), or a modified file (build ID {}). This port handles only {} (main build ID {}).",
                name,
                got.unwrap_or_else(|| "None".into()),
                VERSION,
                EXEFS[0].3.unwrap()
            )));
        } else {
            warnings.push(format!("exefs/{} differs from the expected version (modified or other version)", name));
        }
    }
    let ((count, total, digest), sizes) = romfs_manifest(&romfs);
    if digest != ROMFS_MANIFEST.2 {
        let missing: Vec<&str> = ROMFS_FILES.iter().map(|(p, _, _)| *p).filter(|p| !sizes.contains_key(*p)).collect();
        let msg = format!("romfs: {} files / {} bytes, expected {} / {}", count, total, ROMFS_MANIFEST.0, ROMFS_MANIFEST.1);
        if !missing.is_empty() {
            // issue 226: named, as a folder with more files than expected was told only "files are missing"
            return Err(Fail(format!(
                "{}: {} not found directly in romfs/ (the folder must hold this game's .pkz archives as extracted: not another game's RomFS, not unpacked; or not {})",
                msg,
                missing.join(", "),
                VERSION
            )));
        }
        if count < ROMFS_MANIFEST.0 {
            return Err(Fail(format!("{}: files are missing (incomplete extraction, or not {})", msg, VERSION)));
        }
        warnings.push(format!("{}: the file list differs (other version, or modded)", msg));
    }
    for (rel, size, want) in ROMFS_FILES {
        let p = romfs.join(rel);
        if fs::metadata(&p).map(|m| m.len()).ok() != Some(size) || sha256_file(&p).ok().as_deref() != Some(want) {
            warnings.push(format!("romfs/{} differs (corrupt, other version, or modded)", rel));
        }
    }
    for w in &warnings {
        say(format!("  warning: {}", w));
    }
    if !warnings.is_empty() && !cx.a.accept_modified {
        return Err(Fail(format!(
            "the dump differs from the supported version, {} (above). Fix it, or run again with --accept-modified to continue at your own risk (mods are not blocked, but are unsupported).",
            VERSION
        )));
    }
    cx.state.insert("dump".into(), json!(dump));
    cx.state.remove("update");
    say(format!("  exefs and romfs match the supported version: {} ({} RomFS files)", VERSION, count));
    Ok(())
}

/// the dump's exefs/, or the copies convert kept in targets/exefs when the dump's is gone (issue 200: the game data was
/// moved into the build folder and the dump deleted; romfs and the fonts have the same fallback in place_folder)
fn exefs_source(dump: &Path, targets: &Path) -> PathBuf {
    let d = dump.join("exefs");
    if !d.is_dir() && targets.join("exefs").join("main").is_file() {
        targets.join("exefs")
    } else {
        d
    }
}

/// dst = a real folder with the files of src, so the build folder holds the game on its own (portable): moved when
/// `mv`, else hard-linked (same drive: no extra space, the dump stays whole) or copied. A file already in dst with
/// the same size is kept, so an interrupted run resumes; a symbolic link or junction at dst (older setups) is replaced.
/// When `!mv`, stale files left in `dst` that are no longer in `src` are removed so a corrected dump does not keep
/// leftover archives from an earlier attempt (issue 261).
/// A copy that is either whole or not there. Windows gives the target its full size before the data is written, so a
/// copy that is cut short (the build closed, the PC switched off) left a file of the right size with an empty tail,
/// and the size check above never copied it again (#318, #159, #89: archives that stop decoding from one offset on).
fn copy_whole(from: &Path, to: &Path) -> std::io::Result<()> {
    let mut part = to.as_os_str().to_owned();
    part.push(".part");
    let part = PathBuf::from(part);
    fs::copy(from, &part)?;
    fs::rename(&part, to)
}

fn place_folder(dst: &Path, src: &Path, mv: bool) -> Result<String, Fail> {
    let f = |e: std::io::Error| Fail(e.to_string());
    if fs::symlink_metadata(dst).map(|m| m.file_type().is_symlink()).unwrap_or(false) {
        target::remove_dir_link(dst).map_err(f)?; // the link only, never what it points to
    }
    if !src.is_dir() {
        return if dst.is_dir() { Ok("in place (moved here before)".into()) } else { Err(Fail(format!("{} is missing", src.display()))) };
    }
    let mut files = Vec::new();
    walk_files(src, "", &mut files);
    let (mut placed, mut linked, mut removed) = (0, 0, 0);
    for (rel, from) in &files {
        let to = dst.join(rel);
        let size = fs::metadata(from).map_err(f)?.len();
        if fs::metadata(&to).map(|m| m.len()).ok() != Some(size) {
            fs::create_dir_all(to.parent().unwrap()).map_err(f)?;
            let _ = fs::remove_file(&to);
            let done = if mv { fs::rename(from, &to) } else { fs::hard_link(from, &to).map(|_| linked += 1) };
            if done.is_err() {
                copy_whole(from, &to).map_err(|e| Fail(format!("{} -> {}: {}", from.display(), to.display(), e)))?; // another drive
            }
            placed += 1;
        }
        if mv {
            fs::remove_file(from).ok(); // gone already when renamed
        }
    }
    if mv {
        remove_empty_dirs(src);
    } else if dst.is_dir() {
        let norm = |r: &str| {
            #[cfg(windows)]
            {
                r.to_ascii_lowercase()
            }
            #[cfg(not(windows))]
            {
                r.to_string()
            }
        };
        let keep: HashSet<String> = files.iter().map(|(r, _)| norm(r)).collect();
        let mut existing = Vec::new();
        walk_files(dst, "", &mut existing);
        for (rel, path) in existing {
            if !keep.contains(&norm(&rel)) {
                fs::remove_file(&path).map_err(|e| Fail(format!("{}: {}", path.display(), e)))?;
                removed += 1;
            }
        }
        if removed > 0 {
            if let Ok(rd) = fs::read_dir(dst) {
                for e in rd.flatten().filter(|e| e.file_type().map(|t| t.is_dir()).unwrap_or(false)) {
                    remove_empty_dirs(&e.path());
                }
            }
        }
    }
    Ok(format!(
        "{} files, {} {} from {}{}{}",
        files.len(),
        placed,
        if mv { "moved" } else { "copied" },
        src.display(),
        if linked > 0 { format!(" ({} as hard links: no extra space)", linked) } else { String::new() },
        if removed > 0 { format!(", {} stale removed", removed) } else { String::new() }
    ))
}

/// what a finished convert left in targets/ is not all there (deleted by hand, issue 142): the step has to run again
fn convert_lost(targets: &Path) -> bool {
    let exefs = targets.join("exefs");
    ["main", "main.elf", "sdk.elf", "subsdk0.elf"].iter().any(|f| !exefs.join(f).is_file()) || !targets.join("romfs").join("root_000.pkz").is_file()
}

fn remove_empty_dirs(d: &Path) {
    if let Ok(rd) = fs::read_dir(d) {
        rd.flatten().filter(|e| e.file_type().map(|t| t.is_dir()).unwrap_or(false)).for_each(|e| remove_empty_dirs(&e.path()));
    }
    let _ = fs::remove_dir(d); // fails, as it should, when something is left
}

/// shutil.copy2: the bytes and the modification time
fn copy2(from: &Path, to: &Path) -> std::io::Result<()> {
    fs::copy(from, to)?;
    let t = fs::metadata(from)?.modified()?;
    fs::File::options().write(true).open(to)?.set_modified(t)
}

fn convert_nso(src: &Path, dst: &Path) -> Result<Vec<u8>, String> {
    let elf = nso_elf(src)?;
    fs::write(dst, &elf).map_err(|e| format!("{}: {}", dst.display(), e))?;
    Ok(elf)
}

/// an NSO as its ELF, in memory
fn nso_elf(src: &Path) -> Result<Vec<u8>, String> {
    let d = fs::read(src).map_err(|e| format!("{}: {}", src.display(), e))?;
    let c = nso::nso2elf(&d)?;
    if !c.hashes_ok {
        return Err(c.report.join("\n"));
    }
    Ok(c.elf)
}

fn step_convert_packages(cx: &mut Ctx, pkg_files: &[PathBuf]) -> Result<(), Fail> {
    let ts = TitleSet::open(pkg_files, cx.keys.as_deref().map(Path::new), cx.title_keys.as_deref().map(Path::new), Some(cx.root())).map_err(Fail)?;
    let out = cx.targets.join("exefs");
    let n_exe = ts.extract_prog0_exefs(&out).map_err(Fail)?;
    say(format!("  extracted {} ExeFS files -> targets/exefs", n_exe));
    for name in ["main", "sdk", "subsdk0"] {
        convert_nso(&out.join(name), &out.join(format!("{}.elf", name))).map_err(|e| {
            Fail(format!(
                "{}: NSO segment hash mismatch or conversion error: corrupt or modified file\n{}",
                name, e
            ))
        })?;
        say(format!("  {} -> targets/exefs/{}.elf, segment hashes ok", name, name));
    }
    let romfs_dst = cx.targets.join("romfs");
    if fs::symlink_metadata(&romfs_dst).map(|m| m.file_type().is_symlink()).unwrap_or(false) {
        target::remove_dir_link(&romfs_dst).map_err(|e| Fail(e.to_string()))?;
    }
    say("  extracting RomFS from NSP/XCI into targets/romfs (resumes if interrupted)...");
    let mut last_report = Instant::now();
    let (total_f, extracted_f) = ts
        .extract_prog0_romfs(&romfs_dst, &mut |done_f, tot_f, done_b, tot_b| {
            if done_f == tot_f || last_report.elapsed().as_millis() >= 750 {
                say(format!(
                    "  extracting romfs: [{}/{}] {:.2} / {:.2} GB",
                    done_f,
                    tot_f,
                    done_b as f64 / (1u64 << 30) as f64,
                    tot_b as f64 / (1u64 << 30) as f64
                ));
                last_report = Instant::now();
            }
        })
        .map_err(Fail)?;
    say(format!(
        "  targets/romfs: {} files ({} extracted from NSP/XCI)",
        total_f, extracted_f
    ));
    if ts.has_prog1() {
        let targets1 = crate::layout::folders(cx.root(), 1).0;
        let p1_romfs = targets1.join("romfs");
        if fs::symlink_metadata(&p1_romfs).map(|m| m.file_type().is_symlink()).unwrap_or(false) {
            target::remove_dir_link(&p1_romfs).map_err(|e| Fail(e.to_string()))?;
        }
        let (p1_exe, p1_tot, p1_ext) = ts.extract_prog1(&targets1, &mut |_, _, _, _| {}).map_err(Fail)?;
        say(format!(
            "  targets/program1: {} ExeFS files, {} RomFS files ({} extracted) [The Old Picture Book prologue]",
            p1_exe, p1_tot, p1_ext
        ));
    }
    if cx.targets.join("sysdata").join("fonts").is_dir() {
        say("  targets/sysdata/fonts: in place");
    } else {
        say("  no sysdata/fonts in the dump: a font of this PC will stand in for the console's system fonts (BUILDING.md)");
    }
    Ok(())
}

/// the ExeFS and RomFS of a .nup written out into targets/, where an NSP/XCI's go (step_convert_packages)
fn step_convert_nup(cx: &mut Ctx, nup_files: &[PathBuf]) -> Result<(), Fail> {
    let set = NupSet::open(nup_files).map_err(Fail)?;
    let out = cx.targets.join("exefs");
    for name in set.prog0.exefs.keys() {
        let _ = fs::remove_file(out.join(name)); // always the .nup's own, never one of an earlier dump of the same size
    }
    let (n_exe, _) = set.extract(&set.prog0.exefs, &out, &mut |_, _, _, _| {}).map_err(Fail)?;
    say(format!("  extracted {} ExeFS files -> targets/exefs", n_exe));
    for name in ["main", "sdk", "subsdk0"] {
        convert_nso(&out.join(name), &out.join(format!("{}.elf", name)))
            .map_err(|e| Fail(format!("{}: NSO segment hash mismatch or conversion error: corrupt or modified file\n{}", name, e)))?;
        say(format!("  {} -> targets/exefs/{}.elf, segment hashes ok", name, name));
    }
    let romfs_dst = cx.targets.join("romfs");
    if fs::symlink_metadata(&romfs_dst).map(|m| m.file_type().is_symlink()).unwrap_or(false) {
        target::remove_dir_link(&romfs_dst).map_err(|e| Fail(e.to_string()))?;
    }
    say("  extracting RomFS from the .nup into targets/romfs (resumes if interrupted)...");
    let mut last_report = Instant::now();
    let (total_f, extracted_f) = set
        .extract(&set.prog0.romfs, &romfs_dst, &mut |done_f, tot_f, done_b, tot_b| {
            if done_f == tot_f || last_report.elapsed().as_millis() >= 750 {
                say(format!(
                    "  extracting romfs: [{}/{}] {:.2} / {:.2} GB",
                    done_f,
                    tot_f,
                    done_b as f64 / (1u64 << 30) as f64,
                    tot_b as f64 / (1u64 << 30) as f64
                ));
                last_report = Instant::now();
            }
        })
        .map_err(Fail)?;
    say(format!("  targets/romfs: {} files ({} extracted from the .nup)", total_f, extracted_f));
    extract_nup_program1(cx, &set)?;
    if cx.targets.join("sysdata").join("fonts").is_dir() {
        say("  targets/sysdata/fonts: in place");
    } else {
        say("  no sysdata/fonts in the dump: a font of this PC will stand in for the console's system fonts (BUILDING.md)");
    }
    Ok(())
}

/// Program 1 of a .nup, when it has one, into targets/program1; false when it has none
fn extract_nup_program1(cx: &Ctx, set: &NupSet) -> Result<bool, Fail> {
    let Some(p1) = &set.prog1 else { return Ok(false) };
    let targets1 = crate::layout::folders(cx.root(), 1).0;
    let p1_romfs = targets1.join("romfs");
    if fs::symlink_metadata(&p1_romfs).map(|m| m.file_type().is_symlink()).unwrap_or(false) {
        target::remove_dir_link(&p1_romfs).map_err(|e| Fail(e.to_string()))?;
    }
    for name in p1.exefs.keys() {
        let _ = fs::remove_file(targets1.join("exefs").join(name));
    }
    let (p1_exe, _) = set.extract(&p1.exefs, &targets1.join("exefs"), &mut |_, _, _, _| {}).map_err(Fail)?;
    let (p1_tot, p1_ext) = set.extract(&p1.romfs, &p1_romfs, &mut |_, _, _, _| {}).map_err(Fail)?;
    say(format!(
        "  targets/program1: {} ExeFS files, {} RomFS files ({} extracted) [The Old Picture Book prologue]",
        p1_exe, p1_tot, p1_ext
    ));
    Ok(true)
}

fn step_convert(cx: &mut Ctx) -> Result<(), Fail> {
    let Some(dump) = cx.dump.clone() else {
        return Err(Fail("the dump folder is not known: run with --dump <folder|.nup|.nsp|.xci>".into()));
    };
    match cx.dump_source()? {
        Some(DumpSource::Packages(pkg_files)) => return step_convert_packages(cx, &pkg_files),
        Some(DumpSource::Nup(nup_files)) => return step_convert_nup(cx, &nup_files),
        _ => {}
    }
    let out = cx.targets.join("exefs");
    let d = exefs_source(Path::new(&dump), &cx.targets);
    fs::create_dir_all(&out).map_err(|e| Fail(e.to_string()))?;
    for e in fs::read_dir(&d).map_err(|e| Fail(format!("{}: {}", d.display(), e)))?.flatten() {
        if d != out && e.path().is_file() {
            copy2(&e.path(), &out.join(e.file_name())).map_err(|x| Fail(format!("{}: {}", e.path().display(), x)))?;
        }
    }
    for name in ["main", "sdk", "subsdk0"] {
        convert_nso(&out.join(name), &out.join(format!("{}.elf", name))).map_err(|e| {
            Fail(format!(
                "{}: NSO segment hash mismatch or conversion error: corrupt or modified file\n{}",
                name, e
            ))
        })?;
        say(format!("  {} -> targets/exefs/{}.elf, segment hashes ok", name, name));
    }
    // the game, the launcher and the run scripts read targets/romfs and targets/sysdata/fonts
    if !cx.a.move_dump {
        say("  copying the game data into targets/ (--move-dump moves it instead)");
    }
    say(format!(
        "  targets/romfs: {}",
        place_folder(&cx.targets.join("romfs"), &Path::new(&dump).join("romfs"), cx.a.move_dump)?
    ));
    let fonts = Path::new(&dump).join("sysdata").join("fonts");
    if fonts.is_dir() || cx.targets.join("sysdata").join("fonts").is_dir() {
        say(format!(
            "  targets/sysdata/fonts: {}",
            place_folder(&cx.targets.join("sysdata").join("fonts"), &fonts, cx.a.move_dump)?
        ));
    } else {
        say("  no sysdata/fonts in the dump: a font of this PC will stand in for the console's system fonts (BUILDING.md)");
    }
    Ok(())
}

fn now_utc() -> String {
    let s = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0);
    let (days, rem) = (s.div_euclid(86400), s.rem_euclid(86400));
    // civil from days (Howard Hinnant)
    let z = days + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + (m <= 2) as i64;
    format!("{:04}-{:02}-{:02} {:02}:{:02}:{:02} UTC", y, m, d, rem / 3600, rem / 60 % 60, rem % 60)
}

fn step_mods(cx: &mut Ctx) -> Result<(), Fail> {
    let folder = abspath(
        &cx.a
            .mods
            .clone()
            .or_else(|| cx.state.get("mods_dir").and_then(|v| v.as_str()).map(String::from))
            .unwrap_or_else(|| format!("{}/mods", cx.repo)),
    );
    let folder_p = PathBuf::from(&folder);
    let (nso_p, elf) = (cx.targets.join("exefs").join("main"), cx.targets.join("exefs").join("main.elf"));
    let applied = cx.state.get("mods").and_then(|v| v.as_str()).map(String::from);
    let files = pchtxt::find_mods(&folder_p);
    if files.is_empty() && applied.is_none() {
        let _ = fs::remove_file(elf.with_extension("switches")); // no switches of mods long gone in the next lift
        say(format!("  no mods (no .pchtxt / .ips files in {}): main.elf as converted", folder));
        return Ok(());
    }
    if !nso_p.is_file() || !elf.is_file() {
        return Err(Fail("targets/exefs/main / main.elf are missing: run convert first".into()));
    }
    let settings = pchtxt::read_settings(&crate::util::mods_ini(&cx.root())); // the launcher's Mods window switches
    let rel = |f: &PathBuf| f.strip_prefix(&folder_p).unwrap_or(f).to_string_lossy().into_owned();
    let mut off: Vec<String> = files
        .iter()
        .filter(|f| !pchtxt::file_on(&rel(f), &settings))
        .map(|f| pchtxt::rel_key(&rel(f)))
        .collect();
    if !off.is_empty() {
        off.sort();
        off.dedup();
        say(format!("  switched off in config/mods.ini: {}", off.join(", ")));
    }
    let blocks = pchtxt::load_all(&folder_p, Some(&nso_p), &settings).map_err(|pchtxt::ModError(e)| Fail(e))?;
    // main as the dump has it (as convert makes it): which blocks are switches (#253), and the image the others go into
    let mut img = nso_elf(&nso_p).map_err(|e| Fail(format!("main: NSO conversion error\n{}", e)))?;
    let (mods, switches) = pchtxt::split(&img, blocks);
    let want = pchtxt::build_fingerprint(&mods, &switches);
    let (sw_p, sw_text) = (elf.with_extension("switches"), (!switches.keys.is_empty() || switches.patched > 0).then(|| switches.to_text()));
    let sw_on = switches.on(&settings);
    let sw_line = || {
        format!(
            "{} switch(es) compiled in, {} on in config/mods.ini (switched at the game's start, no rebuild)",
            sw_on.len(),
            sw_on.iter().filter(|o| **o).count()
        )
    };
    let elf_hash = || sha256_file(&elf).ok();
    if want == applied
        && fs::read_to_string(&sw_p).ok() == sw_text
        && (want.is_none() || elf_hash().as_deref() == cx.state.get("mods_elf").and_then(|v| v.as_str()))
    {
        say(format!(
            "  {} mod file(s), {}",
            files.len(),
            if want.is_some() {
                "unchanged since the last build"
            } else {
                "no enabled patches"
            }
        ));
        if !sw_on.is_empty() {
            say(format!("  {}", sw_line()));
        }
        return Ok(());
    }
    // main.elf again from the NSO, exactly as convert makes it, then the patches on top
    let tmp = elf.with_extension("elf.tmp");
    let mut lines = Vec::new();
    let n = match pchtxt::apply(&mut img, &mods, &mut |l| lines.push(l)) {
        Ok(n) => n,
        Err(pchtxt::ModError(e)) => {
            let _ = fs::remove_file(&tmp);
            return Err(Fail(e));
        }
    };
    fs::write(&tmp, &img).map_err(|e| Fail(e.to_string()))?;
    fs::rename(&tmp, &elf).map_err(|e| Fail(e.to_string()))?;
    match &sw_text {
        Some(t) => fs::write(&sw_p, t).map_err(|e| Fail(format!("{}: {}", sw_p.display(), e)))?,
        None => {
            let _ = fs::remove_file(&sw_p);
        }
    }
    for ((d, k), on) in switches.keys.iter().zip(&sw_on) {
        lines.push(format!("  switch: {}  ({}; default {})", k[2], if *on { "on" } else { "off" }, if *d { "on" } else { "off" }));
    }
    let _ = fs::create_dir_all(&cx.logs);
    if let Ok(mut f) = fs::OpenOptions::new().create(true).append(true).open(cx.logs.join("mods.log")) {
        let _ = write!(
            f,
            "\n{}  {}  {}\n{}\n",
            now_utc(),
            folder,
            want.clone().unwrap_or_else(|| "None".into()),
            lines.join("\n")
        );
    }
    for l in &lines {
        say(l);
    }
    say(format!(
        "  main.elf: {}",
        if !mods.is_empty() {
            format!("{} bytes patched by {} enabled patch(es) from {} file(s)", n, mods.len(), files.len())
        } else {
            "unpatched (no enabled patches outside the switches)".into()
        }
    ));
    if !sw_on.is_empty() {
        say(format!("  {}", sw_line()));
    }
    if want != applied {
        let after = &STEPS[STEPS.iter().position(|s| *s == "mods").unwrap() + 1..];
        let done = cx.done();
        let redo: Vec<&str> = after.iter().filter(|s| done.contains_key(**s)).cloned().collect();
        for s in &redo {
            done.remove(*s);
        }
        if !redo.is_empty() {
            say(format!("  the mods changed: {} run again", redo.join(", ")));
        }
    }
    cx.state.insert("mods".into(), want.clone().map_or(Value::Null, Value::String));
    cx.state.insert(
        "mods_elf".into(),
        if want.is_some() {
            elf_hash().map_or(Value::Null, Value::String)
        } else {
            Value::Null
        },
    );
    if cx.a.mods.is_some() {
        cx.state.insert("mods_dir".into(), json!(folder));
    }
    Ok(())
}

fn step_tables(cx: &mut Ctx) -> Result<(), Fail> {
    let root = cx.root().to_path_buf();
    cx.logged("tables", |log| tables::run(&root, log)).map(|_| ())
}

fn step_lift(cx: &mut Ctx) -> Result<(), Fail> {
    let (elf, out) = (cx.targets.join("exefs").join("main.elf"), cx.build.join("gen_eh"));
    cx.logged("lift", |log| {
        let img = fs::read(&elf).map_err(|e| format!("{}: {}", elf.display(), e))?;
        let mut im = lifter::Image::main(img);
        lifter::eh::options_row_patches(&mut im)?;
        im.switches = pchtxt::Switches::read(&elf.with_extension("switches"))?; // the mods step's (#253)
        lifter::eh::lift_main(&im, &out, log).map(|_| ())
    })
    .map(|_| ())
}

fn step_compile(cx: &mut Ctx) -> Result<(), Fail> {
    let (repo, clang, jobs) = (cx.repo.clone(), cx.clang.clone(), cx.jobs);
    let out = cx.logged("compile", |log| compile::run_step(&repo, &clang, Target::host(), jobs, &child_env, log))?;
    say(format!("  {}", out.lines().find(|l| l.starts_with("compiled ")).unwrap_or("compiled")));
    Ok(())
}

fn link_outputs(t: Target) -> &'static [&'static str] {
    match t {
        Target::Windows => &["game.dll", "witch-time-game.exe"],
        Target::MacOS => &["game.dylib", "libwitchtime.dylib", "witch-time-game"],
        Target::Linux | Target::Android => &["game.so", "libwitchtime.so", "witch-time-game"],
    }
}

fn step_link(cx: &mut Ctx) -> Result<(), Fail> {
    let (root, clang) = (cx.root().to_path_buf(), cx.clang.clone());
    let t = Target::host();
    cx.logged("link", |log| link::run_step(&root, &clang, t, &child_env, log))?;
    let files = link_outputs(t);
    for f in files {
        if !cx.build.join(f).is_file() {
            return Err(Fail(format!(
                "build/{} is missing after the link step (see {})",
                f,
                cx.logs.join("link.log").display()
            )));
        }
    }
    // #253: the code mod switches this game has (the Mods window trusts these, not a mods step whose rebuild never ran)
    let (sw, built) = (cx.targets.join("exefs").join("main.switches"), cx.build.join("main.switches"));
    let _ = fs::remove_file(&built);
    if sw.is_file() {
        fs::copy(&sw, &built).map_err(|e| Fail(format!("{}: {}", built.display(), e)))?;
    }
    let mb = |f: &str| fs::metadata(cx.build.join(f)).map(|m| m.len()).unwrap_or(0) as f64 / (1u64 << 20) as f64;
    say(format!(
        "  build/{} {:.0} MB, {} {:.1} MB ({})",
        files[0],
        mb(files[0]),
        files[1],
        mb(files[1]),
        if link::has_prebuilt(&root) { "prebuilt" } else { "built here" }
    ));
    Ok(())
}

/// [witchtime] program 1 of the application (issue 115): the Old Picture Book's story (the Bayonetta Origins prologue),
/// which Bayonetta 3 starts with nn::oe::ExecuteProgram. From the dump's program1/ folder (exefs/ main, sdk, main.npdm and
/// romfs/, extracted from the update as the game's own), when it has one: convert, tables, lift, compile and link on its
/// own folders (layout.rs), into targets/program1 and build/program1. Without it the book cannot open; the rest plays.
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

fn step_book(cx: &mut Ctx) -> Result<(), Fail> {
    let repo = cx.root().to_path_buf();
    let (targets1, build1, _) = crate::layout::folders(&repo, 1);
    let built = link_outputs(Target::host()).iter().all(|f| build1.join(f).is_file());
    let src = if cx.is_package_dump() {
        if targets1.join("exefs").join("main").is_file() && targets1.join("romfs").join("root_000.pkz").is_file() {
            targets1.clone()
        } else if let Ok(Some(DumpSource::Packages(pkg_files))) = cx.dump_source() {
            let ts = TitleSet::open(&pkg_files, cx.keys.as_deref().map(Path::new), cx.title_keys.as_deref().map(Path::new), Some(cx.root())).map_err(Fail)?;
            if ts.has_prog1() {
                let p1_romfs = targets1.join("romfs");
                if fs::symlink_metadata(&p1_romfs).map(|m| m.file_type().is_symlink()).unwrap_or(false) {
                    target::remove_dir_link(&p1_romfs).map_err(|e| Fail(e.to_string()))?;
                }
                let (p1_exe, p1_tot, p1_ext) = ts.extract_prog1(&targets1, &mut |_, _, _, _| {}).map_err(Fail)?;
                say(format!(
                    "  targets/program1: {} ExeFS files, {} RomFS files ({} extracted) [The Old Picture Book prologue]",
                    p1_exe, p1_tot, p1_ext
                ));
                targets1.clone()
            } else {
                say("  skipped: no Program 1 found in the NSP/XCI files, so the Old Picture Book cannot open (README, \"The picture book\")");
                return Ok(());
            }
        } else if let Ok(Some(DumpSource::Nup(nup_files))) = cx.dump_source() {
            if !extract_nup_program1(cx, &NupSet::open(&nup_files).map_err(Fail)?)? {
                say("  skipped: no Program 1 in the .nup, so the Old Picture Book cannot open (README, \"The picture book\")");
                return Ok(());
            }
            targets1.clone()
        } else {
            say("  skipped: the NSP/XCI package is not accessible and targets/program1 is missing");
            return Ok(());
        }
    } else {
        // the dump's program1/; when the dump folder itself is gone (moved, deleted, its drive unplugged), the copy a
        // finished book step left in targets/program1: an update redoes this step, and no other step it redoes needs the
        // dump. A dump without program1/ skips it, so taking the folder out gets past a book that fails
        let dump = cx.dump.as_deref().map(Path::new).filter(|d| d.is_dir());
        match dump {
            Some(d) if d.join("program1").join("exefs").join("main").is_file() => d.join("program1"),
            None if built && targets1.join("exefs").join("main").is_file() => targets1.clone(),
            _ => {
                say("  skipped: the dump has no program1 folder, so the Old Picture Book cannot open (README, \"The picture book\")");
                return Ok(());
            }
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
    crate::layout::set_program(1);
    let r = build_program(cx, &repo, &src);
    crate::layout::set_program(0);
    r
}

/// the dump (or extracted targets/program1) has the picture book's program, and build1 (build/program1) has no finished link of it
fn book_not_built(dump: Option<&str>, targets1: &Path, build1: &Path) -> bool {
    let has_p1 = dump.map_or(false, |d| Path::new(d).join("program1").join("exefs").join("main").is_file())
        || targets1.join("exefs").join("main").is_file();
    has_p1 && link_outputs(Target::host()).iter().any(|f| !build1.join(f).is_file())
}

fn build_program(cx: &mut Ctx, repo: &Path, src: &Path) -> Result<(), Fail> {
    let (targets, build) = (crate::layout::targets(repo), crate::layout::build(repo));
    let exefs = targets.join("exefs");
    fs::create_dir_all(&exefs).map_err(|e| Fail(e.to_string()))?;
    if src != targets {
        // validate the source RomFS before copying so a wrong or mixed dump fails fast without copying 15 GB
        if src.join("romfs").is_dir() {
            verify_program1_romfs(&src.join("romfs"), cx.a.accept_modified)?;
        }
        // never with src == targets: place_folder's move would delete the files it keeps
        for (name, _, _) in PROGRAM1_EXEFS {
            copy2(&src.join("exefs").join(name), &exefs.join(name)).map_err(|e| Fail(format!("program1/exefs/{}: {}", name, e)))?;
        }
        say(format!("  targets/program1/romfs: {}", place_folder(&targets.join("romfs"), &src.join("romfs"), cx.a.move_dump)?));
    } else if cx.is_package_dump() {
        say("  targets/program1: extracted from the NSP/XCI or .nup");
    } else {
        say("  targets/program1: from the last build (the dump folder is gone)");
    }
    verify_program1_romfs(&targets.join("romfs"), cx.a.accept_modified)?;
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
            crate::link::make_way(&build.join(f))
                .and_then(|_| copy2(&from, &build.join(f)))
                .map_err(|e| Fail(format!("build/program1/{}: {}", f, e)))?;
        }
    }
    say("  build/program1: the picture book's program is built");
    Ok(())
}

fn step_text(cx: &mut Ctx) -> Result<(), Fail> {
    let root = cx.root().to_path_buf();
    let romfs = cx.targets.join("romfs");
    let mods = root.join("mods");
    let out = cx.logged("text", |log| {
        text::run(&root, &romfs, None, &mods, &child_env, log)?;
        fixes::run(&root, &romfs, None, &mods, &child_env, log)
    })?;
    out.lines().filter(|l| !l.is_empty() && !l.starts_with(' ')).for_each(|l| say(format!("  {}", l))); // a summary line per mod
    Ok(())
}

fn step_check(_cx: &mut Ctx) -> Result<(), Fail> {
    say("  skipped (a developer's check of the lifter against Unicorn: cargo run --release --manifest-path tools/lifter-check/Cargo.toml)");
    Ok(())
}

// ---------------------------------------------------------------------------------------------- updates
/// A newer Witch Time unpacked over a finished build: the files the later steps read have changed, so tables, lift,
/// compile, link, text and check run again (compile then compiles only the C files that changed). This program itself
/// stands for the lifter and the build scripts.
const SOURCE_GLOBS: [(&str, &[&str]); 8] = [
    ("lifter", &[".txt", ".h"]),
    ("runtime", &[".c", ".h", ".inc"]),
    ("runtime/gen_static", &[""]),
    ("runtime/linux", &[".c", ".h"]),
    ("runtime/linux/GL", &[".h"]),
    ("runtime/posix", &[".c", ".h"]),
    ("runtime/split", &[".h"]),
    ("runtime/freestanding", &[".h"]),
];

fn source_fingerprint(repo: &Path) -> String {
    let mut h = Sha256::new();
    for (dir, exts) in SOURCE_GLOBS {
        let mut files: Vec<String> = fs::read_dir(repo.join(dir))
            .map(|rd| {
                rd.flatten()
                    .filter(|e| e.path().is_file())
                    .map(|e| e.file_name().to_string_lossy().into_owned())
                    .filter(|n| !n.starts_with('.') && exts.iter().any(|x| n.ends_with(x)))
                    .collect()
            })
            .unwrap_or_default();
        files.sort();
        for n in files {
            h.update(format!("{}/{}", dir, n).as_bytes());
            h.update([0]);
            h.update(Sha256::digest(fs::read(repo.join(dir).join(&n)).unwrap_or_default()));
        }
    }
    if let Some(exe) = std::env::current_exe().ok().and_then(|p| fs::read(p).ok()) {
        h.update(b"wtbuild\0");
        h.update(Sha256::digest(exe));
    }
    crate::util::hex(&h.finalize())[..20].to_string()
}

fn package_version(repo: &Path) -> Option<String> {
    fs::read_to_string(repo.join("VERSION"))
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
}

// ---------------------------------------------------------------------------------------------- main
pub fn main(args: &[String]) -> i32 {
    let a = match parse(args) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{}\nwtbuild setup: error: {}", USAGE, e);
            return 2;
        }
    };
    let repo = abspath(a.repo.as_deref().unwrap_or("."));
    let build = Path::new(&repo).join("build");
    let state_file = build.join("setup_state.json");
    let state: Map<String, Value> = fs::read(&state_file)
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .and_then(|v| if let Value::Object(m) = v { Some(m) } else { None })
        .unwrap_or_default();
    let old_dump = state.get("dump").and_then(|v| v.as_str()).map(String::from);
    let old_update = state
        .get("update")
        .and_then(|v| v.as_str())
        .filter(|s| !s.is_empty())
        .map(String::from);
    let dump = a.dump.as_deref().map(abspath).or_else(|| old_dump.clone());
    let dump_changed = a.dump.is_some() && dump != old_dump;
    let update = match a.update.as_deref() {
        Some("") => None,
        Some(u) => Some(abspath(u)),
        None if dump_changed => None,
        None => old_update.clone(),
    };
    let keys = match a.keys.as_deref() {
        Some("") => None,
        Some(k) => Some(abspath(k)),
        None => state
            .get("keys")
            .and_then(|v| v.as_str())
            .filter(|s| !s.is_empty())
            .map(String::from),
    };
    let title_keys = match a.title_keys.as_deref() {
        Some("") => None,
        Some(k) => Some(abspath(k)),
        None => state
            .get("title_keys")
            .and_then(|v| v.as_str())
            .filter(|s| !s.is_empty())
            .map(String::from),
    };
    let jobs = a.jobs.filter(|j| *j > 0).unwrap_or_else(crate::util::default_jobs);
    let mut cx = Ctx {
        repo: repo.clone(),
        targets: Path::new(&repo).join("targets"),
        logs: build.join("logs"),
        build,
        state_file,
        state,
        dump,
        update,
        keys,
        title_keys,
        jobs,
        clang: String::new(),
        a,
    };
    let _ = rayon::ThreadPoolBuilder::new().num_threads(jobs).build_global();
    cx.done();
    if cx.a.status {
        let done = cx.done().clone();
        for s in STEPS {
            say(format!(
                "{:<8} {}",
                s,
                match done.get(s).and_then(|v| v.as_f64()) {
                    Some(t) => format!("done ({})", fmt_secs(t)),
                    None => "-".into(),
                }
            ));
        }
        return 0;
    }
    // RecompLauncher's licence ticks (recomplauncher.json): optional, so a failed download is a warning and the build goes on
    if !cx.a.accept_licenses.is_empty() && crate::runtimes::fetch(Path::new(&repo), &cx.a.accept_licenses, &mut |l| say(l)).is_err() {
        // (the launcher's BuildRunner::line looks for "runtimes: not downloaded" to warn at the end of Prepare: keep those words)
        say("runtimes: not downloaded (above), the build goes on; the game runs FSR 3.1 in its place. Prepare again to retry.");
    }
    if (cx.a.dump.is_some() && old_dump.is_some() && cx.dump != old_dump)
        || (cx.a.update.is_some() && cx.update != old_update)
    {
        cx.done().clear(); // another dump or update package: everything is made again
    }
    let todo: Vec<&str> = match &cx.a.only {
        Some(o) => STEPS.iter().filter(|s| ALWAYS.contains(s) || *s == o).cloned().collect(),
        None => STEPS.to_vec(),
    };
    let fp = source_fingerprint(Path::new(&repo));
    if cx.a.only.is_none() && cx.state.get("source_fp").and_then(|v| v.as_str()) != Some(&fp) && REDO_ON_UPDATE.iter().any(|s| cx.done().contains_key(*s)) {
        let done = cx.done();
        let redo: Vec<&str> = REDO_ON_UPDATE.iter().filter(|s| done.contains_key(**s)).cloned().collect();
        for s in &redo {
            done.remove(*s);
        }
        say(format!(
            "Witch Time itself changed since the last build (an update): {} run again; compile redoes only the files that changed",
            redo.join(", ")
        ));
    }
    if let Some(f) = cx.a.from.clone() {
        let i = STEPS.iter().position(|s| *s == f).unwrap();
        let done = cx.done();
        for s in &STEPS[i..] {
            done.remove(*s);
        }
    }
    // a convert marked done whose files are gone converts again; what the later steps made from them still stands
    if cx.done().contains_key("convert") && convert_lost(&cx.targets) {
        cx.done().remove("convert");
    }
    // a link marked done whose files are gone (deleted, or made by an older Witch Time under other names) links again
    if cx.done().contains_key("link") && link_outputs(Target::host()).iter().any(|f| !cx.build.join(f).is_file()) {
        let i = STEPS.iter().position(|s| *s == "link").unwrap();
        let done = cx.done();
        for s in &STEPS[i..] {
            done.remove(*s);
        }
    }
    // a book step that found no program1 folder is done, so one put in the dump (or extracted from NSP/XCI) is built at the next run
    let (targets1, build1, _) = crate::layout::folders(Path::new(&repo), 1);
    if cx.done().contains_key("book") && book_not_built(cx.dump.as_deref(), &targets1, &build1) {
        cx.done().remove("book");
    }
    let t_all = Instant::now();
    let n = STEPS.len();
    for (i, s) in STEPS.iter().enumerate() {
        let already = cx.done().contains_key(*s);
        if !todo.contains(s) || (already && !ALWAYS.contains(s) && cx.a.only.is_none()) {
            continue;
        }
        say(format!("[{}/{}] {} ...", i + 1, n, s));
        let t0 = Instant::now();
        let step = match *s {
            "deps" => step_deps,
            "verify" => step_verify,
            "convert" => step_convert,
            "mods" => step_mods,
            "tables" => step_tables,
            "lift" => step_lift,
            "compile" => step_compile,
            "link" => step_link,
            "book" => step_book,
            "text" => step_text,
            _ => step_check,
        };
        // a bug (or a file of a shape nobody expected) ends the step with a message, not without its FAILED line
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| step(&mut cx))).unwrap_or_else(|p| {
            let what = p
                .downcast_ref::<String>()
                .cloned()
                .or_else(|| p.downcast_ref::<&str>().map(|s| s.to_string()))
                .unwrap_or_default();
            Err(Fail(format!("internal error in wtbuild ({}); please report it with build/logs", what)))
        });
        if let Err(Fail(e)) = r {
            say(format!("[{}/{}] {}: FAILED\n{}", i + 1, n, s, e));
            cx.save();
            return 1;
        }
        let secs = (t0.elapsed().as_secs_f64() * 10.0).round() / 10.0;
        cx.done().insert(s.to_string(), json!(secs));
        cx.save();
        say(format!("[{}/{}] {}: ok  {}", i + 1, n, s, fmt_secs(secs)));
    }
    say(format!("setup: {} this run", fmt_secs(t_all.elapsed().as_secs_f64())));
    if STEPS.iter().all(|s| cx.done().contains_key(*s)) {
        cx.state.insert("source_fp".into(), json!(fp)); // the build matches these files (and this package version)
        if let Some(v) = package_version(Path::new(&repo)) {
            cx.state.insert("version".into(), json!(v));
        }
        cx.save();
        say(format!(
            "Start the game: build/{} targets/exefs/main.elf (docs/STATUS.md)",
            Target::host().game_exe()
        ));
    }
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn place_folder_copies_resumes_and_moves() {
        let t = std::env::temp_dir().join(format!("wtbuild_place_{}", std::process::id()));
        let (src, dst) = (t.join("dump romfs"), t.join("targets").join("romfs"));
        fs::create_dir_all(src.join("movie")).unwrap();
        fs::write(src.join("a.pkz"), b"aa").unwrap();
        fs::write(src.join("movie").join("b.webm"), b"b").unwrap();
        #[cfg(unix)]
        {
            fs::create_dir_all(dst.parent().unwrap()).unwrap();
            std::os::unix::fs::symlink(&src, &dst).unwrap(); // an older setup's link: replaced, its target kept
        }
        assert!(place_folder(&dst, &src, false).ok().unwrap().starts_with("2 files, 2 copied"));
        assert!(!fs::symlink_metadata(&dst).unwrap().file_type().is_symlink());
        assert!(place_folder(&dst, &src, false).ok().unwrap().starts_with("2 files, 0 copied"));
        fs::remove_file(dst.join("a.pkz")).unwrap();
        assert!(place_folder(&dst, &src, true).ok().unwrap().starts_with("2 files, 1 moved"));
        assert!(!src.exists());
        assert_eq!(fs::read(dst.join("movie").join("b.webm")).unwrap(), b"b");
        assert_eq!(fs::read(dst.join("a.pkz")).unwrap(), b"aa");
        assert!(place_folder(&dst, &src, true).is_ok()); // moved before: in place
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn copy_whole_leaves_the_file_or_nothing() {
        let t = std::env::temp_dir().join(format!("wtbuild_copy_whole_{}", std::process::id()));
        fs::create_dir_all(&t).unwrap();
        fs::write(t.join("a.pkz"), b"aa").unwrap();
        fs::write(t.join("b.pkz.part"), b"cut short").unwrap(); // left by a copy that was interrupted
        copy_whole(&t.join("a.pkz"), &t.join("b.pkz")).unwrap();
        assert_eq!(fs::read(t.join("b.pkz")).unwrap(), b"aa");
        assert!(!t.join("b.pkz.part").exists());
        assert!(copy_whole(&t.join("none.pkz"), &t.join("c.pkz")).is_err());
        assert!(!t.join("c.pkz").exists());
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn exefs_comes_from_targets_when_the_dump_has_none() {
        let t = std::env::temp_dir().join(format!("wtbuild_exefs_{}", std::process::id()));
        let (dump, targets) = (t.join("dump"), t.join("targets"));
        fs::create_dir_all(targets.join("exefs")).unwrap();
        assert_eq!(exefs_source(&dump, &targets), dump.join("exefs")); // nothing kept: the dump's, so the error names it
        fs::write(targets.join("exefs").join("main"), b"x").unwrap();
        assert_eq!(exefs_source(&dump, &targets), targets.join("exefs"));
        fs::create_dir_all(dump.join("exefs")).unwrap();
        assert_eq!(exefs_source(&dump, &targets), dump.join("exefs")); // a dump that is there always wins
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn convert_runs_again_when_its_files_are_gone() {
        let t = std::env::temp_dir().join(format!("wtbuild_lost_{}", std::process::id()));
        let (exefs, romfs) = (t.join("exefs"), t.join("romfs"));
        fs::create_dir_all(&exefs).unwrap();
        fs::create_dir_all(&romfs).unwrap();
        for f in ["main", "main.elf", "sdk.elf", "subsdk0.elf"] {
            fs::write(exefs.join(f), b"x").unwrap();
        }
        fs::write(romfs.join("root_000.pkz"), b"x").unwrap();
        assert!(!convert_lost(&t));
        fs::remove_file(exefs.join("main.elf")).unwrap();
        assert!(convert_lost(&t));
        fs::write(exefs.join("main.elf"), b"x").unwrap();
        fs::remove_dir_all(&romfs).unwrap();
        assert!(convert_lost(&t));
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn book_added_after_a_build() {
        let t = std::env::temp_dir().join(format!("wtbuild_book_{}", std::process::id()));
        let (dump, targets1, build1) = (
            t.join("dump"),
            t.join("targets").join("program1"),
            t.join("build").join("program1"),
        );
        fs::create_dir_all(&build1).unwrap();
        let d = dump.to_str();
        assert!(!book_not_built(None, &targets1, &build1)); // no dump known: nothing to build
        assert!(!book_not_built(d, &targets1, &build1)); // a dump without program1
        fs::create_dir_all(dump.join("program1").join("exefs")).unwrap();
        fs::write(dump.join("program1").join("exefs").join("main"), b"m").unwrap();
        assert!(book_not_built(d, &targets1, &build1)); // put in the dump after the build
        for f in link_outputs(Target::host()) {
            fs::write(build1.join(f), b"x").unwrap();
        }
        assert!(!book_not_built(d, &targets1, &build1)); // built
        // Also detected when extracted into targets/program1 from an NSP/XCI
        fs::remove_dir_all(&build1).unwrap();
        fs::create_dir_all(&build1).unwrap();
        fs::remove_dir_all(dump.join("program1")).unwrap();
        assert!(!book_not_built(d, &targets1, &build1));
        fs::create_dir_all(targets1.join("exefs")).unwrap();
        fs::write(targets1.join("exefs").join("main"), b"m").unwrap();
        assert!(book_not_built(d, &targets1, &build1));
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn parse_package_flags() {
        let args: Vec<String> = vec![
            "--dump",
            "base.xci",
            "--update",
            "upd.nsp",
            "--keys",
            "prod.keys",
            "--only",
            "verify",
        ]
        .into_iter()
        .map(String::from)
        .collect();
        let a = parse(&args).unwrap();
        assert_eq!(a.dump.as_deref(), Some("base.xci"));
        assert_eq!(a.update.as_deref(), Some("upd.nsp"));
        assert_eq!(a.keys.as_deref(), Some("prod.keys"));
        assert_eq!(a.only.as_deref(), Some("verify"));
    }

    #[test]
    fn parse_title_keys_flag() {
        let args: Vec<String> = vec!["--keys=prod.keys", "--title-keys=my title.keys"].into_iter().map(String::from).collect();
        let a = parse(&args).unwrap();
        assert_eq!(a.title_keys.as_deref(), Some("my title.keys"));
        let args: Vec<String> = vec!["--title-keys", "title.keys"].into_iter().map(String::from).collect();
        assert_eq!(parse(&args).unwrap().title_keys.as_deref(), Some("title.keys"));
        // an empty value, which main() takes as not given (as --keys=)
        let args: Vec<String> = vec!["--title-keys="].into_iter().map(String::from).collect();
        assert_eq!(parse(&args).unwrap().title_keys.as_deref(), Some(""));
        assert!(parse(&[]).unwrap().title_keys.is_none());
    }

    #[test]
    fn place_folder_removes_stale_files_when_copying_but_keeps_on_move() {
        let t = std::env::temp_dir().join(format!("wtbuild_place_stale_{}", std::process::id()));
        let _ = fs::remove_dir_all(&t);
        let (src, dst) = (t.join("src"), t.join("dst"));
        fs::create_dir_all(src.join("movie")).unwrap();
        fs::write(src.join("ba_000.pkz"), b"p1").unwrap();
        fs::write(src.join("movie").join("ev9000.bk2"), b"v").unwrap();
        // Pre-populate dst with leftover Bayonetta 3 archives (issue 261) and an obsolete subdirectory
        fs::create_dir_all(dst.join("old")).unwrap();
        fs::write(dst.join("ba_000.pkz"), b"b3_bigger").unwrap();
        fs::write(dst.join("ba_002.pkz"), b"b3_extra").unwrap();
        fs::write(dst.join("old").join("stale.dat"), b"x").unwrap();

        let msg = place_folder(&dst, &src, false).ok().unwrap();
        assert!(msg.contains("2 stale removed"), "unexpected message: {}", msg);
        assert_eq!(fs::read(dst.join("ba_000.pkz")).unwrap(), b"p1");
        assert!(!dst.join("ba_002.pkz").exists());
        assert!(!dst.join("old").exists());

        // When moving (--move-dump), an already-moved file in dst is NOT deleted on resume
        fs::write(dst.join("already_moved.pkz"), b"kept").unwrap();
        assert!(place_folder(&dst, &src, true).is_ok());
        assert!(dst.join("already_moved.pkz").exists());
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn verify_program1_romfs_catches_missing_and_extra_pkz() {
        let t = std::env::temp_dir().join(format!("wtbuild_p1_romfs_{}", std::process::id()));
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
