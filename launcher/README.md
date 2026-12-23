# Witch Time (launcher)

One window for setting up, building and playing: it checks your dump, runs the build with live progress, lists mods,
edits `config/graphics.ini`, and then starts the game in the same window. C++17, SDL3 and
[RmlUi](https://github.com/mikke89/RmlUi) on SDL's GPU API. Linux and Windows; on macOS it builds (Homebrew's `sdl3`
and `freetype`), draws its screens with Metal, starts the game as `build/witch-time-game`, as on Windows, and is also
put in a bundle, `build/Witch Time.app` (`macos/make_app.sh`); `--play` was run there, the screens were not tried by hand.

## Build

Needs CMake 3.20+, a C++17 compiler, SDL3 3.2 or newer (with its CMake config) and FreeType. RmlUi 6.3 is fetched by
CMake, or pass `-DRMLUI_SOURCE_DIR=<checkout>` to build without network access.

```
cmake -S launcher -B build/launcher -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/launcher
./build/witch-time
```

On Windows it is cross-built with llvm-mingw (`-DCMAKE_TOOLCHAIN_FILE=<mingw toolchain>`, as the release workflow
does), statically linked but for `SDL3.dll`, and also makes the top-level `witch-time.exe`, a small program that starts
`build\witch-time.exe` (a zip cannot hold a link).

The program is written to `build/witch-time` and finds the repository from its own folder (or from `WITCHTIME_REPO`).
The screens are in `launcher/ui` (RML and RCSS) and are read at start, so they can be changed without rebuilding.

## Releases

`.github/workflows/release.yml` builds the launcher on Ubuntu 22.04 with SDL3 (`release-3.4.18`). Pushing a tag such
as `v0.1.0` publishes a release with `WitchTime-<tag>-linux-x86_64.tar.gz` (and `-linux-aarch64`, built the same way
on an ARM runner and never run on a device): the repository source plus
`build/witch-time`, the `libSDL3.so.0` it uses, `build/wtbuild` (the build tool, `tools/wtbuild`), the runtime built
in CI (`prebuilt/`, with FFmpeg) and clang + lld (`deps/llvm`). Unpack it and run `./witch-time`. Building the game then
needs only a Vulkan driver and OpenGL from the system ("Build (Linux)" in the main README). Running the
workflow by hand only builds the archive and keeps it as a workflow artifact.

The same tag also publishes `WitchTime-<tag>-windows-x86_64.zip`, cross-built on Ubuntu with llvm-mingw and then tested
on a Windows runner (`wtbuild smoke` against the runtime it ships): `witch-time.exe`, `build\witch-time.exe`, `SDL3.dll`,
`build\wtbuild.exe`, the runtime (`prebuilt\`, with FFmpeg) and LLVM's Windows clang + lld (`deps\llvm`). It needs only a Vulkan
driver ("Build (Windows)" in the main README). `WitchTime-<tag>-macos-arm64.tar.gz` has the launcher, its bundle and
the build tool only ("Build (macOS)").

## How it works

- **Build.** Runs `wtbuild setup` (`build/wtbuild` in a release, `tools/wtbuild/target/release/wtbuild` in a checkout,
  built with cargo first; the launcher says so when it is missing) and reads its `[i/10]` step lines and `build/logs/compile.log` for
  progress. Stop sends SIGTERM (on Windows it ends the build's job object); the next build resumes.
- **Button hints.** The footer shows the game's own prompts (`gen:glyph`, drawn by `runtime/prompt_art.h`): those of the
  device used last, or of `button_prompts` in `config/controllers.ini` when that names one (read at start).
- **Mods.** Built-in runtime mods plus mods from `mods/` listed with `wtbuild mods-tree`; switches are written to `config/mods.ini` (the rules: `tools/wtbuild/README.md`, "Mods"). Code mods need a rebuild
  from the mods step, built-in and data mods apply at the next start.
- **Converted textures.** After a build that succeeds, `wtbuild textures` (#54) runs on the build screen unless `bc7_textures`
  is off or the drive lacks the room, which the screen says. It can be stopped; Settings shows its size and continues it.
  Remove sets `bc7_textures = off`, which later builds respect, and deletes `build/cache/bc7`.
  Turn off / Turn on (#136) only writes the key and keeps the folder: on a hard disk the pack's reads starve the game's own loading.
- **Play in the same window.** The runtime link step also makes `build/libwitchtime.so`. The launcher loads it, hands its
  SDL window over (SDL global property `witchtime.window`, which `runtime/display.c` adopts) and calls `wt_host_main`.
  When the game exits through `ExitProcess`, `plat_exit_hook` starts the launcher again (`witch-time --returned
  <code>`), unless the player closed the window or it was started with `--play`. If `libwitchtime.so` is missing or fails to load, the launcher hides its
  window and runs `build/witch-time-game` instead. On Windows the game always runs that way, as
  `build\witch-time-game.exe` with its own window. Either way the game's output goes to `build/run/witch-time-game.log` (the picture book's program: `witch-time-book.log`, so Bayonetta 3 starting again does not replace it), and the four runs before stay beside it as `witch-time-game.1.log` to `.4.log`. With a data folder (`--data <folder>`, or RecompLauncher's) the logs are in its `logs/`.
- **Updates.** A release build (`WT_VERSION` `vX.Y.Z`) asks GitHub for the latest release at start and, if it is
  newer, offers "Update to vX.Y.Z" on the title menu. That downloads this platform's archive with the system's `curl`,
  checks it against the SHA-256 digest GitHub lists for it (`build/wtbuild sha256`), unpacks it with `tar` (Windows 10 and 11 ship
  `curl` and `tar`), moves its files over the installed ones (keeping the player's `config/`) and starts the new
  launcher. The replaced files wait in `build/update` until the next start. A release launcher will not start a game
  that `build/built_version` says another release built (also after unpacking a release by hand); it opens the build
  screen. The next build redoes the steps the new
  sources feed (`REDO_ON_UPDATE` in `tools/wtbuild/src/setup.rs`).
- **Straight to the game.** `witch-time --play` (on Windows `witch-time.exe --play`) starts the game at once and ends
  when it does, for a Steam shortcut (Steam Deck game mode), Playnite, LaunchBox or a desktop entry. A release build first
  waits for the update check (up to 5 s): when a newer release is out, the launcher stays open and offers it, and Play
  there still ends with the game. It also stays when the game is not built yet, or was built by another release (the
  build screen). On Windows the top-level `witch-time.exe` waits for `build\witch-time.exe` and ends with it, so those
  launchers see the game running (#143). Settings, Display, Desktop shortcut writes a shortcut that does this
  (`create_shortcut` in `src/platform.cpp`): `Witch Time.lnk` on the Windows desktop, `witchtime.desktop` in the Linux
  application menu and on the desktop. Its icon (`win32/witch-time.ico`, `ui/img/icon.png`) is a witch's hat on a
  breaking clock, drawn in `docs/images/witch-time-icon.svg` (`-small` for 48 and 32 px, `-16` for 24 and 16).
- **Icon.** Settings, General, Launcher icon switches the window's icon between `ui/img/icon.png` and `icon-ornate.png`
  (`App::use_icon`, `icon` in `config/launcher.ini`), drawn in `docs/images/witch-time-icon-ornate.svg` (`-small` for
  48 px and under). A Windows or Linux shortcut created afterwards uses it too (on Windows from `icon-ornate.ico`); the
  program file keeps its own.
- **Input.** Mouse, keyboard (arrows, Enter, Escape) and controllers (d-pad or stick, A/Cross select, B/Circle back;
  left and right change a setting).

Fonts in `ui/fonts` (Marcellus, Source Sans 3) are under the SIL Open Font License (the `OFL-*.txt` files next to
them). The pictures in `ui/img` (the clockwork wheel, its hands, the runic stripe) are the project's own, made from the
design page in the project files. The logo (`logo.bmp`) is `docs/images/witch-time-logo-dark.svg` in parts, at twice their
size on the title screen: the word on top, and under it the hat, the clock hands, the broken pieces and the letters in
pink. `ui/launcher.rml` puts them together, and `ui/witch.rcss` breaks the C once at start (not after a game or with
`--play`). `src/ui_render.cpp` says how the pictures are stored.
