# Witch Time's part of agbuild

What `agbuild` (`affogato/tools/agbuild`, its README has the shared steps, commands and mods) does for Bayonetta 3 only. It is
compiled in as `crate::game`; `mod.rs` has the dump's hashes, the functions sent to host code (`HOST_OVERRIDES`) and the
instruction patches.

| Step | What |
|---|---|
| verify, convert | also Program 1 (the Old Picture Book, README "The Old Picture Book") of an NSP / XCI |
| book | the Old Picture Book's program (`book.rs`), extracted from NSP/XCI or read from a `program1/` folder: checked by size and SHA-256, then convert, tables, lift, compile and link on `targets/program1` and `build/program1` (`--program 1` runs the developer commands on them); skipped without it |
| text | the labels and values of the PC settings rows in the game's own text, as `mods/witchtime-pc-settings/` (from your dump's `ui_000.pkz`), and fixes to the game's own data as `mods/_witchtime-fixes/` (`text.rs`, `fixes.rs`) |

## Commands

- `text [--romfs <folder>] [--dump <folder>] [--out <mods folder>]`, `textures [--romfs <folder>] [--dump <--pkz-dump folder>] [--jobs N]` (below).
- `pkz list <file.pkz>`, `dat list <file.dat>`, `dat extract <file.dat> <folder>` (refuses member names that would leave
  the folder); the formats are in `docs/RE_NOTES.md` section 4.
- `perf-bench run <scene> <scale> [--tag T] [--save DIR] [--desktop-scale F] [--secs N] [--env K=V]...` and
  `perf-bench report <run dir>...` (Linux only: repeatable performance runs of the built game and their table,
  `docs/STATUS.md`, "Performance report").

## Data mods

A mod folder with a `romfs/` folder (`mods/<mod>/romfs/`, the emulators' layout) changes the game's data. It needs no
build: the runtime reads it at the next start (`games/bayonetta3/runtime/game_fs.h`), and the log's `romfs mods:` lines say what each mod's
files did. A file replaces the game's file of the same path, or is added. The game's data is inside its `.pkz` archives,
and those are layered file by file, so a mod ships only what it changes (#181). For `pl/pl0100.dat` of `pl_000.pkz`:

- `romfs/pl_000.pkz` holding only the changed or new files (a whole repacked archive works too);
- `romfs/pl_000/pl/pl0100.dat`: the file alone, in a folder named like its archive. A name the archive does not have is added;
- `romfs/pl/pl0100.dat`: the file alone at its own path. It replaces only: a new name says nothing about its archive.

Single files are read as they are (not compressed). A mod whose name sorts later wins, file by file; in one mod a
single file wins over its archive. Added files take room in a fixed table of the game (about 31 KB of names in all);
the log warns near it. Converted textures (below) are not made for a mod's textures: the game decodes those itself.

The `text` step makes one itself from your dump, `mods/_witchtime-fixes/`: fixes to the game's own data (`fixes.rs`, now
#356's whooshes). Its name sorts before letters, so your own mod of the same file wins; `_witchtime-fixes = off` under
`[mods]` in `config/mods.ini` turns it off.

## Converted textures

`agbuild textures` is not a step of `setup`: the launcher runs it after a build that succeeds, unless `bc7_textures = off` or
the drive lacks the room (#54); a build from the command line runs it by hand. It writes the game's 16,828 ASTC textures as BC7 to `build/cache/bc7`: 15.7 GB, and up to 3.2 GB more while it runs,
about 16 minutes on 4 cores. It stops and resumes by family of archives (`texpack.rs`). `affogato/runtime/tex_pack.c`
reads the result when `bc7_textures = on`; `docs/STATUS.md`, "Converted textures" has the choice of format and the numbers.

An archive entry that does not decode (a damaged or altered `.pkz`) is left out with a `left out:` line and a closing
`warning:` line, which the launcher shows; the pack is made from the rest, and the game decodes those files itself, if it
can (#158). A disk that cannot be read or written still fails the step. `build/logs/textures.log` keeps every run's lines.
A family is not made again once its shard exists: after the archive is replaced, remove the converted textures first.

ASTC is decoded by the runtime's own `tex_decode.c`, BC7 encoded by
Intel's ISPC encoder (`intel_tex_2`). That crate packs its encoder for MSVC only: on `x86_64-pc-windows-gnullvm`, what
release.yml builds, it needs the archives under other names (the agbuild step there) and three symbols (`msvc_shim`).

## Regression tests

They run with `cargo test` of `affogato/tools/agbuild`; the goldens are in `testdata/golden`.

| test | what | golden |
|---|---|---|
| `text::tests::random_message_banks` | 10 made-up message banks in a stand-in `ui_000.pkz`: the archive's sha256 and the output, plus the archive's invariants (shown equal to `pc_settings_mod.py` on 30 archives) | `text_banks.txt` |
| `fixes::tests::charged_stomps_get_a_whoosh_each` | the data fix on a made-up `et0066.dat`: a cue two frames before each hit on the hitting leg, other members byte for byte, a dump without the file keeps the fix, a track with a whoosh at its hits left alone; plus BXM read / write both ways | none (asserted in the test) |
| `perf_bench::tests::report_matches_the_python` | `perf-bench report` on four made-up runs | `perf_bench_report.md` |
