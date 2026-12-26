# Notices and attribution

Witch Time (called b3recomp until 2026-10-27, https://github.com/Zexyen/Witch-Time) is a copy of B2recomp @7725c57 adapted to
Bayonetta 3. Its runtime, build tool and launcher are now [Affogato](https://github.com/Zexyen/Affogato), in `affogato/`.

B2recomp (Bayonetta 2 Recompiled)
Copyright (C) 2026 K0NL (https://github.com/K0NL), and the ssbu-recomp authors for the parts `affogato/NOTICE.md` lists.

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later
version. This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
details. The full text is in `LICENSE`.

AI helped in reverse engineering the game, with Ghidra and the open-source project REA.

Affogato comes from B2recomp and [ssbu-recomp](https://github.com/Denkishi/ssbu-recomp) (Denkishi), by way of this project, and
carries code of other projects: [`affogato/NOTICE.md`](affogato/NOTICE.md) lists all of it, the third-party components a release has
in it, and the tools used. The files in `games/bayonetta3` that started from B2recomp's or Affogato's are under the same licence;
changes for this game are marked `[witchtime]` in the code.

| In this repository | Origin | Licence | Changes |
|---|---|---|---|
| `games/bayonetta3/runtime/third_party/renhdrum/` (issue 389) | [RenHDrum](https://github.com/trzz1214/RenHDrum) tag v0.8.0 (commit `493dfdd`, 2026-12-10), by Three-Dola: the C header `renhdrum.h` and the recomp bridge `renhdrum_recomp_bridge.c` / `.h`, 3 files, copied, with its `LICENSE-MIT`, `LICENSE-APACHE`, `NOTICE` and the Opus licence (`COPYING-Opus`); built for Windows and Linux. HD Rumble by RenHDrum. The Windows and Linux releases ship the same tag's prebuilt `renhdrum.dll` / `librenhdrum-linux-*.so` (checked by SHA-256, `affogato/.github/workflows/release.yml`), which has libopus built in | MIT OR Apache-2.0 (`games/bayonetta3/runtime/third_party/renhdrum/LICENSE-MIT`, `LICENSE-APACHE`); libopus BSD-3-Clause (`COPYING-Opus`) | Two lines of the bridge, marked `[witchtime]`: `SDL_PumpEvents` only on Windows (elsewhere it belongs to the window's thread), and a wired DualSense counts as driven only once its haptics stream is open |
| `games/bayonetta3/runtime/third_party/rl_achievements/` | [Recomp Achievements](https://github.com/elripalda/RecompAchievements) SDK (commit `faf094a`, 2026-11-11), with its vendored [rcheevos](https://github.com/RetroAchievements/rcheevos) runtime and [cJSON](https://github.com/DaveGamble/cJSON) | Recomp Achievements License 1.0 (`games/bayonetta3/runtime/third_party/rl_achievements/LICENSE`), MIT (`third_party/rcheevos/LICENSE`, `third_party/cjson/LICENSE`) | None |
| `games/bayonetta3/launcher/ui/fonts/Marcellus-Regular.ttf`, and `games/bayonetta3/runtime/third_party/Marcellus-pcmenu.ttf` made from it | [Marcellus](https://fonts.google.com/specimen/Marcellus) | SIL Open Font License 1.1 (`OFL-Marcellus.txt` beside each) | None |

The Android app also carries, unmodified, a [Mesa](https://mesa3d.org) Turnip Vulkan driver built by K11MCH1 (MIT, `android/Mesa-LICENSE.txt`) and
[libadrenotools](https://github.com/bylaws/libadrenotools) (BSD-2-Clause). `android/build_deps.sh` fetches both.

## Not included

No code, data, assets, icons, fonts, firmware or keys of Nintendo, PlatinumGames or SEGA, and nothing generated from
them. Names of SDK functions and addresses used for interoperability appear in comments and in
`games/bayonetta3/lifter/sdklift_roots.txt`. `games/bayonetta3/agbuild/mod.rs` holds SHA-256 hashes and sizes of the supported version's files, to
check a player's dump before building.
