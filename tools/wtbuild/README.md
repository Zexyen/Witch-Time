# wtbuild

The Witch Time build in one program: from your own dump to `build/witch-time-game`. It began as a port of the Python
build (`scripts/setup.py` and the scripts it ran, removed from the repository on 2026-11-02):

| step | was (Python, removed) | here |
|---|---|---|
| deps | setup.py `step_deps` | `src/setup.rs` (also checks the libraries the runtime needs) |
| verify, convert | setup.py, `tools/extract/nso2elf.py` | `src/setup.rs`, `src/nso.rs` |
| mods | `scripts/pchtxt.py` | `src/pchtxt.rs` ("Mods" below) |
| tables | `runtime/gen/make_gen.py`, `lifter/sdklift.py`, `scripts/nvn_procs.py` | `src/tables.rs`, `src/sdklift.rs`, `src/nvn_procs.rs` (+ `runtime/gen_static/`) |
| lift | `lifter/recomp.py`, `lifter/recomp_eh.py` | `src/lifter/` |
| compile | `scripts/compile_main.py` | `src/compile.rs` |
| link | `scripts/build_runtime.py` | `src/link.rs` (split differently: "Prebuilt runtime" below) |
| text | `scripts/pc_settings_mod.py`, `pkz.py`, `pgdat.py` | `src/text.rs` (also `pkz list`, `dat list` / `dat extract`) |
| check | `lifter/test_ext.py`, `lifter/test_b3.py` (Unicorn) | skipped: a developer's check, `tools/lifter-check` (below) |

Every file those steps wrote, it writes byte for byte the same, and its output lines, `build/setup_state.json` and
`build/logs/` are the same; the regression tests below keep it so. Two things differed on purpose: the lifted code is
compiled against `runtime/freestanding` instead of the system's C library headers (the same objects, checked by
`wtbuild check-freestanding`; a build made with `setup.py` was compiled once more because the compile flags changed),
and the link step splits the runtime from the player's tables (below).

```
cargo build --release --manifest-path tools/wtbuild/Cargo.toml
tools/wtbuild/target/release/wtbuild setup --dump <folder|.nup|.nsp|.xci> [--update <.nup|.nsp|.xci>] [--keys <prod.keys>]
                                           [--title-keys <title.keys>] [--jobs N] [--only <step> | --from <step>] [--status]
                                           [--accept-modified] [--move-dump] [--mods <folder>] [--llvm <folder>]
```

`--jobs N` defaults to half the logical CPUs (at most 24), for `compile` and `textures` too.

`--title-keys <title.keys>` is your console's `title.keys`, for packages with a console-personalized ticket. Without it, a
`title.keys` beside `prod.keys` or beside the packages is read when there is one.

The launcher runs `build/wtbuild` (a release) or `tools/wtbuild/target/release/wtbuild` (a checkout); in a checkout
where it was never built, the launcher says to run the `cargo build` line above.

## Steps

Your dump can be a **.nup** (unencrypted: no keys; the base game with Update 1.2.0, or the update in a second .nup; read by
`src/switch/nup.rs`, made with https://github.com/a55uka/nup), your own Switch **NSP / XCI** packages (base + Update 1.2.0, a merged XCI/NSP, or a folder holding
both) together with your own console `prod.keys` (`src/switch/`; no keys or game data are ever shipped), or an already-extracted
folder holding `exefs/` (`main`, `sdk`, `subsdk0`, `rtld`, `main.npdm`, plain NSO files), `romfs/` (the `.pkz` archives and
`movie/`), and optionally `program1/`. Every step derives its files from the dump into `targets/` and `build/` (both ignored
by git; never upload them). A finished step is skipped; `--from <step>` repeats it and the rest.

| step | what |
|---|---|
| deps | the compiler (`deps/llvm` or the system's clang and lld) and, when the runtime is not prebuilt, its libraries (always runs) |
| verify | the dump is the exact version this port handles (SHA-256, NSO build ID, RomFS manifest, and Program 1 for NSP/XCI; `src/setup.rs`); explains a mismatch |
| convert | extracts Program 0 (`targets/exefs`, `targets/romfs`) and Program 1 (`targets/program1`) when given NSP/XCI, or places an extracted folder into `targets/`; converts `main`, `sdk`, `subsdk0` (NSO) -> `targets/exefs/*.elf` (LZ4, segment hashes checked) |
| mods | optional: code mods (`*.pchtxt`, `*.ips`) patched into `targets/exefs/main.elf` ("Mods" below; always runs, to notice a changed mods folder) |
| tables | `runtime/gen/` from your sdk and main (layout, imports, lifted SDK functions, SDK constants), plus the copies of `runtime/gen_static/` |
| lift | your main.elf -> `build/gen_eh` (C) |
| compile | `build/gen_eh` -> `build/obj` (clang -O2; the longest step). For this PC's own processor: `-march=x86-64-v3` with AVX2 and FMA, `-march=x86-64-v2` with SSE4.2, neither on an older one (`Target::cpu_level`; `WT_CPU_LEVEL=1\|2\|3` forces one). A build copied to an older processor must be compiled again there |
| link | `build/game.so` with the runtime (prebuilt, or built here); `game.dll` and `witch-time-game.exe` on Windows |
| book | the Old Picture Book's program (program 1, README "The picture book"), automatically extracted from NSP/XCI or read from a `program1/` folder: checked by size and SHA-256, then convert, tables, lift, compile and link on `targets/program1` and `build/program1` (`src/layout.rs`; `--program 1` runs the developer commands on them); skipped without it |
| text | the labels and values of the PC settings rows in the game's own text, as `mods/witchtime-pc-settings/` (from your dump's `ui_000.pkz`), and fixes to the game's own data as `mods/_witchtime-fixes/` (`src/fixes.rs`; #356: a whoosh on each stomp of Color My World's charged Heel Stomp, `et/et0066.dat`) |
| check | skipped: the lifter's check against Unicorn is `tools/lifter-check` ("Regression tests" below) |

## Other commands

Mostly for developers; `--repo <folder>` names the checkout (default: the current folder).

- `extract <base.nsp|.xci|folder> [<update.nsp>] [--keys <prod.keys>] [--title-keys <title.keys>] --out <folder>`: standalone extraction of Program 0 (`exefs/`, `romfs/`) and Program 1 (`program1/exefs/`, `program1/romfs/`) from your own Switch packages.
- `find-keys [--dump <path>] [--update <path>]`: prints the path to an auto-discovered `prod.keys` file if one exists.
- `nso2elf <in> <out>`, `lift <main.elf> <outdir> [--no-patches]`, `tables <repo>`, `compile [--jobs N]`, `link`: one step on its own.
- `lift-words`: lines `<word> <pc> <entry> <end>` (hex) on stdin, one lifted statement a line out.
- `runtime --out <dir>` (the prebuilt runtime, CI).
- `smoke [--prebuilt <dir>] [--lib <file>]... [--target windows] [--wine <program>]`: the link step on the committed
  stand-in modules, run until the image is mapped (CI's smoke test, below).
- `check-freestanding [--words N] [--seed S] [--clang <c>] [--gen <dir>] [--tables <dir>] [--target windows] [--jobs N]`:
  lifted code (random words by default, 60000, seed 1, or your `--gen build/gen_eh`, plus `--tables runtime/gen`)
  compiled with `runtime/freestanding` and with the system headers, which must give identical objects (CI).
- `fake-nso <out.nso> [functions] [--seed N] [--extra <file.c|.s>]... [--ld <flag>]...`: the stand-in modules of
  `testdata/fake_main`, made with clang and ld.lld for AArch64 (`src/fake.rs` has the commands for the committed
  `main.nso` and `sdk.nso`).
- `text [--romfs <folder>] [--dump <folder>] [--out <mods folder>]`, `textures [--romfs <folder>] [--dump <--pkz-dump folder>] [--jobs N]` (below).
- `mods-tree <mods folder> [<main NSO>] [--ini=<mods.ini>]` (the launcher's Mods window),
  `mods-apply <mods folder> <main NSO> <in.elf> <out.elf> [--ini=<mods.ini>]`.
- `sha256 <file>` (the launcher's updater).
- `runtimes --accept-licenses <nvidia,amd,intel>`: the vendors' upscaler files (`src/runtimes.rs`), downloaded once the
  player accepted that vendor's licence: NVIDIA DLSS (Windows and Linux), AMD FSR 4 and Intel XeSS (Windows), each from the
  vendor's GitHub at one pinned commit, checked against its SHA-256 and put beside `witch-time(.exe)`. The launcher's Get
  DLSS / Get FSR 4 / Get XeSS run it, and `setup --accept-licenses` (RecompLauncher's ticks) does the same before the build. A file already there
  with the pinned SHA-256 is kept; a vendor whose files are there in another version (the player's own) is left alone.
- `nvn-procs [<sdk.elf>] [name...]`: the sdk's NVN entry points, for `lifter/sdklift_roots.txt`.
- `pkz list <file.pkz>`, `dat list <file.dat>`, `dat extract <file.dat> <folder>` (refuses member names that would leave
  the folder); the formats are in `docs/RE_NOTES.md` section 4.
- `fps-census <census at 60> <census above 60> [<fps_sites.txt>] [--all]` (`docs/STATUS.md`, "Frame rates above 60").
- `lprof <lprof.txt> [threads (6)] [functions per list (25)]`: an `WT_LPROF` sample file (Linux).
- `perf-bench run <scene> <scale> [--tag T] [--save DIR] [--desktop-scale F] [--secs N] [--env K=V]...` and
  `perf-bench report <run dir>...` (Linux only: repeatable performance runs of the built game and their table,
  `docs/STATUS.md`, "Performance report").

## Mods

The `mods` step (`src/pchtxt.rs`; `mods-tree` and `mods-apply` run it on its own) applies emulator-style code mods:
IPSwitch text patches (`.pchtxt`) and IPS / IPS32 patches (`.ips`), the formats Yuzu / Ryujinx mods use, to
`targets/exefs/main.elf` before the lift. The repository ships only this mechanism, never anyone's patches.

- **Where**: files are read from the mods folder (`mods/`, or `--mods <folder>`) and every folder under it (an emulator
  mod pack's `<mod>/exefs/` layout works as it is), in path order; a later file wins where two patch the same bytes.
- **Switches**, like the emulators' per-mod check boxes: `config/mods.ini` (the default `--ini`; the launcher's Mods
  window writes it), section `[mods]`, lines `<key> = off` or `<key> = on`. A key is a mod (the first folder below the
  mods folder, or a file lying directly in it), a file (its path below the mods folder, with `/`), or one block of a
  `.pchtxt` (`<file> :: <block title>`, or `<file> :: #<n>` for an untitled or repeated title; `on` also applies a
  block written under `@disabled`). Keys are compared without case. Anything not listed keeps its default: mods and
  files on, blocks as their `@enabled` / `@disabled` line says. A mod or file switched off that cannot be read, or is
  for another version of the game, is left out and does not stop the build. Renaming a file (e.g. to `.pchtxt.off`) also leaves it out.
- **Offsets**, as the emulators apply them: the patched buffer is the 0x100-byte NSO header followed by the program
  image (text, rodata, data at their memory offsets). So a `.pchtxt` offset X means image offset X + offset_shift -
  0x100 (mods written with `@flag offset_shift 0x100` give image offsets directly), and an `.ips` offset means offset -
  0x100. Image offset = the address minus the module base; `wtbuild nso2elf` writes the image at file offset 0x1000 +
  image offset (found through the ELF's PT_LOAD headers).
- **Build ID**: every file must name the build ID of your main (`@nsobid-<id>` / `<id>.ips`); a file for another build
  or module is refused.
- **Switched without a rebuild** (#253): a block whose every byte is in main's code (no cave), whose file and title are
  ASCII, with no `br` among its words or the words it replaces, and that shares no word with a block patched in (nor
  writes other bytes of a word than another switch does), is compiled in on or off: the lift writes each word it
  patches as `if (game_mod_on[k]) { the mod's } else { the game's }`, and the runtime sets `game_mod_on` from
  `mods.ini` before the game's first instruction (`runtime/nnfs.c` `mod_switches_init`, `runtime/mods_ini.h` with the
  same keys and rules; its log line is `code mod switches:`; `WT_MODS=none` turns them all off). The in-game PC
  Settings panel (F1, or Start + Select) has a Mods page: one row a mod, switched at once while the game is held, and
  written to `mods.ini`. While any switch is on, or any block is patched in, no achievement is given and the
  session counts as Casual (`docs/ACHIEVEMENTS.md`). `main.switches` also counts the patched-in blocks (`p <n>`). The mods step lists
  them in `targets/exefs/main.switches` (the lift reads it, the link step copies it to `build/main.switches`) and keeps
  them out of `main.elf`; its fingerprint leaves out which are on, so switching one reruns nothing. A mod is built in
  once, when it is added or changed. Other blocks (data, caves, `br`) are patched into `main.elf` when on, as before,
  and switching them rebuilds. `mods-tree` ends a mod's line with `switch` when its code is all switches of the linked
  game (`build/main.switches`) and the mod files still give those switches: the launcher's Mods window then asks for
  no rebuild. The Android export (`wtbuild android`, main runs in place) patches in the switches on at export time.

### Data mods

A mod folder with a `romfs/` folder (`mods/<mod>/romfs/`, the emulators' layout) changes the game's data. It needs no
build: the runtime reads it at the next start (`runtime/nnfs.c`), and the log's `romfs mods:` lines say what each mod's
files did. A file replaces the game's file of the same path, or is added. The game's data is inside its `.pkz` archives,
and those are layered file by file, so a mod ships only what it changes (#181). For `pl/pl0100.dat` of `pl_000.pkz`:

- `romfs/pl_000.pkz` holding only the changed or new files (a whole repacked archive works too);
- `romfs/pl_000/pl/pl0100.dat`: the file alone, in a folder named like its archive. A name the archive does not have is added;
- `romfs/pl/pl0100.dat`: the file alone at its own path. It replaces only: a new name says nothing about its archive.

Single files are read as they are (not compressed). A mod whose name sorts later wins, file by file; in one mod a
single file wins over its archive. Added files take room in a fixed table of the game (about 31 KB of names in all);
the log warns near it. Converted textures (below) are not made for a mod's textures: the game decodes those itself.

The `text` step makes one itself from your dump, `mods/_witchtime-fixes/`: fixes to the game's own data (`src/fixes.rs`, now
#356's whooshes). Its name sorts before letters, so your own mod of the same file wins; `_witchtime-fixes = off` under
`[mods]` in `config/mods.ini` turns it off.

## Converted textures

`wtbuild textures` is not a step of `setup`: the launcher runs it after a build that succeeds, unless `bc7_textures = off` or
the drive lacks the room (#54); a build from the command line runs it by hand. It writes the game's 16,828 ASTC textures as BC7 to `build/cache/bc7`: 15.7 GB, and up to 3.2 GB more while it runs,
about 16 minutes on 4 cores. It stops and resumes by family of archives (`src/texpack.rs`). `runtime/tex_pack.c`
reads the result when `bc7_textures = on`; `docs/STATUS.md`, "Converted textures" has the choice of format and the numbers.

An archive entry that does not decode (a damaged or altered `.pkz`) is left out with a `left out:` line and a closing
`warning:` line, which the launcher shows; the pack is made from the rest, and the game decodes those files itself, if it
can (#158). A disk that cannot be read or written still fails the step. `build/logs/textures.log` keeps every run's lines.
A family is not made again once its shard exists: after the archive is replaced, remove the converted textures first.

ASTC is decoded by the runtime's own `tex_decode.c` (`build.rs` compiles it in, through `src/tex_shim.c`), BC7 encoded by
Intel's ISPC encoder (`intel_tex_2`). That crate packs its encoder for MSVC only: on `x86_64-pc-windows-gnullvm`, what
release.yml builds, it needs the archives under other names (the wtbuild step there) and three symbols (`msvc_shim`).

## Prebuilt runtime

The runtime (`libwitchtime.so`, which the launcher loads, `witch-time-game`, which runs it as a program of its own,
and `libwt_glslang.so`) holds nothing from the dump: the numbers it needs from the player's `main.elf` and `sdk.elf`
are `extern const` variables there (`runtime/split`), defined in `game.so` by `runtime/wt_tables.c` together with the
dump's sdk tables (`runtime/gen/sdkdata.c`, `sdklift_gen.c`). So the release workflow builds it once
(`wtbuild runtime --out prebuilt`, against its own SDL3, FFmpeg 7.1 and a static glslang) and ships it in `prebuilt/`
with a `manifest.json` that records the hash of the sources it was built from (`runtime/` but `gen/`, and
`lifter/sdklift_install.txt`). The link step copies it into `build/` when that hash matches and builds the runtime
itself otherwise (a checkout, or a release whose `runtime/` was edited), so changing the runtime works as before.

What the player's PC compiles (the lifted code and those three files) uses only `runtime/freestanding` and clang's own
headers, and `game.so` links with `-nostdlib` and the compiler's builtins: no libc development package, no system
libraries. With the bundled compiler (`deps/llvm`, clang 23 and lld from LLVM's release, found before the system's)
a player installs nothing to build. `wtbuild smoke` runs the tables, lift, compile and link steps on the stand-in
modules (`testdata/fake_main`), checks that every symbol resolves (the game functions `runtime/game_shim_eh.c` declares
may stay undefined) and runs `witch-time-game` until it has mapped the image; the release workflow runs it on the
runtime it ships.

### Windows

The same split, with Windows' files: the runtime is one program, `witch-time-game.exe`, built with llvm-mingw
(`wtbuild runtime --target windows --out prebuilt`, which CI runs on Linux), and the player's PC links `game.dll`. The
program imports the tables from `game.dll` through `libgame.dll.a` (made by llvm-dlltool from the export list,
`GAME_EXPORTS` in `src/link.rs`); `game.dll` imports nothing from the program, and its calls back into the runtime go
through the function pointers `game_bind` hands it (`runtime/game_shim.c`). `game.dll` links with `-nostdlib` and its
own entry point, takes its C functions from `ucrtbase.dll` (mingw-w64's `libucrtbase.a`, shipped in `prebuilt/`) and
llvm-mingw's builtins. Every clang gets `--target=x86_64-w64-mingw32` (`src/target.rs`), so the bundled compiler is
LLVM's own Windows release plus those builtins in `lib/clang/23/lib/windows/`. The `deps` step checks the DLLs the
program imports (its PE import table) against `build\`, `prebuilt\` and System32. `wtbuild smoke --target windows`
runs the smoke test there, or on Linux under Wine; `wtbuild check-freestanding --target windows` checks the freestanding
headers against mingw-w64's.

### macOS

Apple silicon only, built on a Mac (`src/target.rs`, `Target::MacOS`; there is no cross build and no prebuilt runtime
yet). Linux's split with Mach-O's means: `libwitchtime.dylib` and `game.dylib` are both linked with `-undefined
dynamic_lookup`, so what each takes from the other is looked up when the game starts, and the runtime names
`game.dylib` (`@rpath`, beside it) as a library it needs. Apple's clang and linker are used (no `-fuse-ld=lld`, no
`-mcx16`); the runtime's libraries are Homebrew's (`-I` / `-L` of `HOMEBREW_PREFIX`, else `/opt/homebrew`), with
`runtime/macos` standing in for the two headers glibc and Mesa have and macOS lacks (`malloc.h`, `GL/gl.h`). Apple's
linker refuses a library without libSystem, so `game.dylib` is not `-nostdlib`: the player's Mac needs the Command Line
Tools' SDK. The lifted code is compiled with `runtime/freestanding` as elsewhere (`jmp_buf` is the system's there).
`wtbuild smoke` runs as on Windows, with stand-ins for the game functions the runtime replaces (dyld looks up every
symbol when it loads the library).

### Android

The same split again, for AArch64 Android 10 and later (`--target=aarch64-linux-android29`), in progress: the runtime
is `libwitchtime.so` with `SDL_main` inside (`runtime/wt_main.c`: the app's SDLActivity loads it, and the player's
files are in the app's external storage folder), built with the NDK's clang (`LLVM_ROOT=<ndk>/toolchains/llvm/prebuilt/
linux-x86_64 wtbuild runtime --target android --out prebuilt-android`, after copying the Android builds of SDL3 and
FFmpeg into that folder: the link looks for them there, the NDK's clang ignores `LIBRARY_PATH`). The player's PC
compiles the lifted code with its bundled clang and no NDK (`wtbuild compile --target android`, objects in
`build/obj_android`; `runtime/freestanding/setjmp.h` has bionic's `jmp_buf`) and links `game.so`
(`wtbuild link --target android`, into `build/android/`) from `prebuilt-android/`, with the compiler-rt builtins and the NDK's stand-ins for
bionic (`libc.so`, `libm.so`, `libdl.so`, symbol tables only) the runtime build copied there: the bundled clang has
neither for that target, and `game.so` must name bionic as its need, since Android's linker resolves every symbol of
`game.so` when the app loads it (before `libwitchtime.so`, which needs `game.so` and finds it loaded; the three SDK
calls of the lifted sdk go through `game_bind`'s pointers there, as on Windows). The app is `android/` (README there);
CI's job `android` builds SDL3, FFmpeg and glslang for Android (`android/build_deps.sh`), the runtime and the app. Not yet
run on a device. The runtime's Android fixes are `#ifdef __ANDROID__`: fibers switched by a few lines of
assembly (bionic has no `makecontext`), no `backtrace()` or sampling profiler, a GL 1.1 header and empty functions of
its own (`runtime/posix/GL/gl_android.h`, `gl_android.c`: the NDK has no desktop OpenGL; the renderer there is Vulkan).

## Regression tests

`cargo test --release --manifest-path tools/wtbuild/Cargo.toml` needs no dump; CI runs it on Linux
(`.github/workflows/wtbuild.yml`, `release.yml`) and on macOS (`release.yml`). The tests that pin output compare it with the golden
files in `testdata/golden`, made from stand-in programs with no game or sdk code. When the Python was removed
(2026-11-02), each golden was shown to be equal to what the Python wrote for the same input; before that, the
`compare_*.py` scripts had checked the port against it (5 x 1M lifter words, 900 mod folders, 50 text archives and the
14 files of the tables step, all identical).

| test | what | golden |
|---|---|---|
| `lifter::tests::lift_words_digest` | 4,000,000 random words through `lift-words` (35 % FP / SIMD, 20 % load / store, 10 % data processing with registers, the rest any word) | `lift_words.sha256`, the output's sha256 |
| `lifter::tests::exclusive_pairs` | `ldaxp` / `stlxp`, every register and both sizes (2,162,688 words), against the statements they must give | none (asserted in the test) |
| `lifter::eh::tests::lift_fake_main` | `nso2elf` and `lift --no-patches` of `testdata/fake_main/main.nso`: the conversion report, the sha256 of the ELF and of each C file, and the lift's log (510 functions, 24,850 instructions, 16 landing pads) | `lift_main.txt` |
| `tables::tests::stand_ins` | the tables step on the stand-ins (`main.nso`, `sdk.nso`, `roots.txt`) in a tree with no `runtime/gen/`: the 8 files made from the dump and the printed lines, `sdk.elf` by its sha256, the 5 `runtime/gen_static` copies byte for byte | `tables/` |
| `pchtxt::tests::random_mod_folders` | 60 random mod folders against a synthetic NSO and ELF: tree lines with and without the main, apply output and patched ELF, errors included (shown equal to `pchtxt.py` on 300 folders); plus unit tests of unescape, IPS, `mods.ini` keys and build IDs | `pchtxt_mods.txt` |
| `text::tests::random_message_banks` | 10 made-up message banks in a stand-in `ui_000.pkz`: the archive's sha256 and the output, plus the archive's invariants (shown equal to `pc_settings_mod.py` on 30 archives) | `text_banks.txt` |
| `fixes::tests::charged_stomps_get_a_whoosh_each` | the data fix on a made-up `et0066.dat`: a cue two frames before each hit on the hitting leg, other members byte for byte, a dump without the file keeps the fix, a track with a whoosh at its hits left alone; plus BXM read / write both ways | none (asserted in the test) |
| `perf_bench::tests::report_matches_the_python` | `perf-bench report` on four made-up runs | `perf_bench_report.md` |

Other tests pin the compile and table flags (`compile::tests::lifted_flags_unchanged`, `link::tests::table_flags_unchanged`)
and check the smaller commands one by one.

- **After a deliberate change** of the output, `WTBUILD_BLESS=1 cargo test --release` rewrites the goldens; commit them
  with the change. A failing test prints the first line that differs and leaves the new output in the temporary
  folder (`wtbuild-golden-<pid>-<name>`, `wtbuild-lift_words-<pid>.in` / `.txt`, `wtbuild-lift-<pid>/`) to diff
  against; an older build's `wtbuild lift-words < wtbuild-lift_words-<pid>.in` or `wtbuild lift <ELF> <dir> --no-patches`
  gives the other side.
  `WTBUILD_CASES=<dir>` keeps the random cases of the pchtxt and text tests in `<dir>/pchtxt` and `<dir>/text`.
- **The stand-ins** are `testdata/fake_main/main.nso` and `sdk.nso`, built by `wtbuild fake-nso` from the sources beside
  them (the exact commands are in `src/fake.rs`'s module comment). Regenerating them needs clang and ld.lld with the
  AArch64 target; another clang makes other code, so re-bless the goldens in the same commit. The root
  `.gitattributes` keeps `testdata` byte for byte (`-text`) in Windows checkouts.
- **Freestanding headers**: CI runs `wtbuild check-freestanding --words 60000 --seed 1 --jobs 4`;
  `wtbuild check-freestanding --gen build/gen_eh --tables runtime/gen` checks your own lift and tables on your PC.
- **Link step**: `wtbuild smoke` ("Prebuilt runtime" above), in release.yml on Linux and on a Windows runner.
- **Your own dump**: the stand-ins never reach what only the real main has (the Options-row patches, `UI_SIZE_SITES`,
  `UI_MARK_SITES`, the frame counters) or the sdk paths their code does not take, and nothing derived from a dump is
  committed. The compare scripts' dump modes (`compare_lift.py --main`, `compare_tables.py --exefs`,
  `compare_text.py --romfs --dump`) went with the Python. Their replacement is to compare two builds on your PC: run
  `wtbuild lift targets/exefs/main.elf <dir>` (with the patches), `wtbuild tables .` (it writes `runtime/gen`) and
  `wtbuild text --out <dir>` with the old and the new wtbuild, then `diff -r` the outputs; the lift is deterministic.

### The lifter against Unicorn (tools/lifter-check)

The lifter's semantic check is a crate of its own, for developers only: Unicorn is GPL-2.0, so it is never built for or
shipped to players. It lifts each word through `wtbuild lift-words` (build wtbuild first), runs it in Unicorn and its
statement in C with the real runtime helpers (`runtime/runtime.h`, `rt_ext.h`), and compares all 32 vector registers,
X0..X30, SP and a buffer:

```
cargo run --release --manifest-path tools/lifter-check/Cargo.toml -- [--main <main.elf> | --synthetic N] [--trials N] [--seed N] [--keep] [--wtbuild <path>]
```

`--main` (default `targets/exefs/main.elf`) takes every word of your main in the forms B2recomp and Witch Time added to
the lifter (those `lifter/test_ext.py` and `test_b3.py` checked), `--synthetic N` random words of those forms with no
dump (CI: `--synthetic 2000 --seed 1`, in `lifter-check.yml`). It needs clang, cmake and libclang, and runs on Linux.
**Open**: on B3's main it exits 1. `sqrdmulh` / `sqdmulh` by element is wrong when both 32-bit lanes are INT32_MIN:
`v_ielem` in `runtime/rt_ext.h` overflows its 64-bit product. Not fixed yet: any change to `rt_ext.h`
recompiles every player's game. `--synthetic 2000` passes.
