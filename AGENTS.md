# Working on Witch Time

Build steps are in `README.md` ("Building from Source") and `tools/wtbuild/README.md`; current state is in
`docs/STATUS.md`; reverse-engineering notes are in `docs/RE_NOTES.md`. This file holds the rules those do not.

## Where changes go

- The lifter is Rust only: `tools/wtbuild/src/lifter`. There is no Python reference to keep in step.
- Generic runtime, Vulkan, launcher, input, build and CI changes usually apply to the sibling ports too (Hotel Luigi,
  Moon River, Storybook) and to the Affogato template. Say in the PR which of them need it. Game hooks stay per game.
- Never commit game code, game data, dumps, keys or saves.

## Building

- Never give `wtbuild setup --dump` a `targets` folder: it truncates the exefs files it reads. Use the original dump.
- After a runtime change: `wtbuild setup --repo . --only compile --dump <dump>`, then the same with `--only link`.
- A `build/gen_eh` copied from another checkout can predate newer overrides, which then silently never run. Re-lift with
  `wtbuild lift targets/exefs/main.elf build/gen_eh`, compile, and check with `grep h_<name> build/gen_eh/c_*.c`, not `nm`.
- Never build or link while a game run from the same checkout is going: it replaces the runtime that run has loaded.

## Checks before a PR

- `tests/run.sh` (all C unit tests, or `tests/run.sh <name>`).
- `cargo test --release --locked --manifest-path tools/wtbuild/Cargo.toml`. For a deliberate output change, re-bless with
  `WTBUILD_BLESS=1` and commit the goldens with it.
- `wtbuild smoke` for changes to the link step or `runtime/game_shim_eh.c`.
- Lifter changes: `tools/lifter-check` (Unicorn), run as in `.github/workflows/lifter-check.yml`.
- Say plainly what was run and what was not (Windows, AMD / NVIDIA / Intel, Steam Deck).

## Running the game in a test

- A direct run rewrites the tracked `config/graphics.ini`. Copy `config/*.ini` elsewhere and set `WT_GRAPHICS_CONFIG` and
  `WT_CONFIG`; check `git status config` afterwards.
- Stop only the process you started, by its pid. Never `pkill` or `pgrep -f` by name: other runs may be going, and the
  pattern matches your own shell.
- Reproduce Linux user reports through the launcher (`build/witch-time`), which runs the game inside its own process. Some
  bugs only show there.
- Headless, from `build/run`: `WT_SHOW=0 WT_AUDIO_MUTE=1 WT_SKIP_MOVIES=1 WT_ROMFS=<repo>/targets/romfs` plus the two config
  variables, then `../witch-time-game ../../targets/exefs/main.elf`. `WT_SHOT_DIR` and `WT_SHOT_EVERY` save screenshots.
- `WT_DEBUG=<file>` takes commands (jump to a phase, spawn, press buttons); see `docs/STATUS.md`, "Debug commands". Write to a
  temporary name and `mv` it into place.
- After a `VK_ERROR_DEVICE_LOST`, check `journalctl -k` for a GPU reset and ask before starting the game again.
- Keep `WT_VK_CACHE` under 200 characters: longer paths are cut off (`vkc_dir` in `runtime/nvn_vk_m4.c`).

## Releases and artwork

- Release notes are short, about 350 words: what's new for players in one or two lines each, with issue numbers. No file
  names, environment variables or test detail.
- Never place the app icon next to the wordmark.
