# Notices and attribution

Witch Time (called b3recomp until 2026-10-27) is a copy of B2recomp @7725c57 adapted to Bayonetta 3; changes for it are marked
`[witchtime]` in the code. B2recomp's notice follows unchanged.

B2recomp (Bayonetta 2 Recompiled)
Copyright (C) 2026 K0NL (https://github.com/K0NL), and the ssbu-recomp authors for the parts listed below.

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later
version. This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
details. The full text is in `LICENSE` (also kept as `runtime/LICENSE` and `lifter/LICENSE`).

Our changes to copied files are marked `[Recomps#1]` (the project's working name before B2recomp).

AI helped in reverse engineering the game, with Ghidra and the open-source project REA.

## Code copied from other projects

| Our path | Origin | Licence | Changes |
|---|---|---|---|
| `runtime/` | [ssbu-recomp](https://github.com/Denkishi/ssbu-recomp) `runtime/`, commit `3a96916` (2026-10-16), by Denkishi | GPL-3.0-or-later | Marked `[Recomps#1]` in the code; listed with dates in `runtime/UPSTREAM.md`; Smash-only files removed (same file) |
| `tools/wtbuild/src/lifter/mod.rs`, `tools/wtbuild/src/lifter/eh.rs` | A Rust port of ssbu-recomp `tools/lifter/recomp.py` and `recomp_eh.py`, same commit (copied as `lifter/recomp.py`, `lifter/recomp_eh.py`, removed 2026-11-02) | GPL-3.0-or-later | Marked `[Recomps#1]` / `[witchtime]`; listed in `lifter/README.md` |
| `tools/wtbuild/src/nso.rs` | A Rust port of ssbu-recomp `tools/extract/nso2elf.py`, same commit (NSO to ELF, LZ4 only, no keys; copied as `tools/extract/nso2elf.py`, removed 2026-11-02) | GPL-3.0-or-later | None (writes the same ELF) |
| `runtime/mx_ops.h` (via ssbu-recomp) | Generated from suyu `src/video_core/.../maxwell.inc` (Maxwell opcode table) | GPL-3.0-or-later (suyu) | None by us |
| `runtime/mx_translate.c`, `runtime/nnnet_c4a.inc`, ... (via ssbu-recomp) | Behaviour described after suyu sources, cited in comments as `[suyu] <file>` | GPL-3.0-or-later (suyu) | — |
| `runtime/tex_decode.c` (via ssbu-recomp) | Tables from the Khronos Data Format Specification (BCn / ASTC) | Specification | — |
| `runtime/neon.h` `v_tbl`, the SSSE3 form | [Astral Chain Recomp](https://github.com/captainj-sparrow/astral-chain-pc-recomp) `runtime/simd.h` `sv_tbl`, commit `d37fedd`, by captainj-sparrow | MIT | Rewritten with vector types (no intrinsics header) for our register context |
| `runtime/third_party/stb_truetype.h` | [stb](https://github.com/nothings/stb) `stb_truetype.h` v1.26, by Sean Barrett | Public domain or MIT (the file's own text) | None |
| `runtime/third_party/NotoSerif-pcmenu.ttf` | Noto Serif Regular 2.015 (The Noto Project Authors), the PC menu's font | SIL Open Font License 1.1 (`runtime/third_party/OFL-NotoSerif.txt`) | Subset to Latin-1 and a few punctuation marks (`pyftsubset`, kerning kept, hinting removed) |
| `runtime/third_party/fsr3/` (issue 118) | [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) tag v1.1.4 (commit `c6efa6b`, 2025-05-08): the FSR 3.1.4 upscaler's GLSL passes and GPU headers, 27 files, copied; `runtime/nvn_vk_fsr.c` ports the host logic of the SDK's `ffx_fsr3upscaler.cpp` (constants, resources, clears, the order of the passes) to C | MIT (`runtime/third_party/fsr3/LICENSE.txt`) | One line: `rw_luma_history`'s format qualifier `rgba8` became `rgba16f`, the format AMD's host gives that image (marked `[witchtime]`) |
| `runtime/third_party/ffx_api/` | [AMD FSR SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) tag v2.4.0 (commit `7539ae8`, 2026-10-28): the FSR API's C headers `ffx_api.h`, `ffx_api_types.h`, `vk/ffx_api_vk.h`, `ffx_upscale.h`, `ffx_framegeneration.h` and `ffx_framegeneration_api_types.h`, 6 files, copied; `runtime/nvn_vk_fsr4.c` and `runtime/nvn_vk_fg.c` call AMD's DLLs through them (no DLL of AMD's is here or in a release: `wtbuild runtimes` downloads them from this tag on the player's PC once the player accepts AMD's licence, or the player puts their own copies there) | MIT (`runtime/third_party/ffx_api/LICENSE.txt`) | None |
| `runtime/nvn_vk_xess.c` | Intel XeSS Super Resolution, loaded at run time from the player's `libxess.dll`: the C structures and functions of the [XeSS SDK](https://github.com/intel/xess)'s Vulkan interface (`xess.h`, `xess_vk.h`) declared in our own words, ported from Hotel Luigi #168 (red-Geck0); no header and no DLL of Intel's is here or in a release (`wtbuild runtimes --accept-licenses intel` downloads `bin/libxess.dll` and `LICENSE.txt` from the SDK's tag v3.0.2, commit `8fe81bd`, on the player's PC once the player accepts Intel's licence, or the player puts their own copy there) | Intel Simplified Software License (the DLL, on the player's PC); our declarations are under this project's licence | Not copied |
| `runtime/nvn_vk_fg.c`, the DLSS part | The names of NVIDIA's frame generation parameters as [dlssg-to-fsr3](https://github.com/Nukem9/dlssg-to-fsr3) (Nukem9) reads them in `source/maindll/FFFrameInterpolator.cpp`; no code copied | GPL-3.0 | — |
| `runtime/third_party/renhdrum/` (issue 389) | [RenHDrum](https://github.com/trzz1214/RenHDrum) tag v0.8.0 (commit `493dfdd`, 2026-12-10), by Three-Dola: the C header `renhdrum.h` and the recomp bridge `renhdrum_recomp_bridge.c` / `.h`, 3 files, copied, with its `LICENSE-MIT`, `LICENSE-APACHE`, `NOTICE` and the Opus licence (`COPYING-Opus`); built for Windows and Linux. HD Rumble by RenHDrum. The Windows and Linux releases ship the same tag's prebuilt `renhdrum.dll` / `librenhdrum-linux-*.so` (checked by SHA-256, `.github/workflows/release.yml`), which has libopus built in | MIT OR Apache-2.0 (`runtime/third_party/renhdrum/LICENSE-MIT`, `LICENSE-APACHE`); libopus BSD-3-Clause (`COPYING-Opus`) | Two lines of the bridge, marked `[witchtime]`: `SDL_PumpEvents` only on Windows (elsewhere it belongs to the window's thread), and a wired DualSense counts as driven only once its haptics stream is open |
| `runtime/third_party/rl_achievements/` | [Recomp Achievements](https://github.com/elripalda/RecompAchievements) SDK (commit `faf094a`, 2026-11-11), with its vendored [rcheevos](https://github.com/RetroAchievements/rcheevos) runtime and [cJSON](https://github.com/DaveGamble/cJSON) | Recomp Achievements License 1.0 (`runtime/third_party/rl_achievements/LICENSE`), MIT (`third_party/rcheevos/LICENSE`, `third_party/cjson/LICENSE`) | None |

The Android app also carries, unmodified, a [Mesa](https://mesa3d.org) Turnip Vulkan driver built by K11MCH1 (MIT, `android/Mesa-LICENSE.txt`) and
[libadrenotools](https://github.com/bylaws/libadrenotools) (BSD-2-Clause). `android/build_deps.sh` fetches both.

Our own files (everything else: `scripts/`, `launcher/`, `tests/`, `tools/` apart from the ports above, among them
`tools/wtbuild/src/sdklift.rs` and `tools/wtbuild/src/tables.rs`, new runtime files) are under the same licence.
`tools/wtbuild/src/setup.rs` follows the structure of ssbu-recomp's `scripts/setup.py` (resumable steps, state file,
logs).

## Public sources cited for values in the runtime

No code is copied from these; they are named in comments as the source of numbers the runtime uses.

| Where | Values | Source |
|---|---|---|
| `runtime/nncxxlib.c` `classic_table` | `std::ctype<char>` masks of the "C" locale | LLVM libc++ (`src/locale.cpp` builtin table, `include/__locale` `ctype_base`; Apache-2.0 with LLVM exception) and the glibc `<ctype.h>` `_ISbit` layout (LGPL-2.1) |
| `runtime/nvn_stub.c` `g_devinfo` (most answers come from the player's own SDK at build time, `wtbuild tables`, `tools/wtbuild/src/tables.rs`) | Tegra X1 / Maxwell limits (descriptor sizes, handle layout, alignments) | deko3d `include/deko3d.h` (devkitPro, zlib licence); the yuzu-lineage emulators (Citron `src/video_core/engines/maxwell_3d.cpp`, GPL-3.0); the Vulkan specification (Khronos) |

## Tools used to reverse engineer the game (not included, not needed to build)

| Tool | Version used | Licence |
|---|---|---|
| [Ghidra](https://github.com/NationalSecurityAgency/ghidra), by the NSA | 12.1.4 | Apache-2.0 |
| [Ghidra-Switch-Loader](https://github.com/Adubbz/Ghidra-Switch-Loader), by Adubbz (loads Switch NSO files into Ghidra) | 12.1.4 build | ISC-style (Copyright 2019 Adubbz) |
| [REA](https://github.com/morluto/rea) (`rea-agents`), by morluto | 6.5.0 | MIT |

## Third-party components used at build time (not included in this repository)

| Component | Version | Licence |
|---|---|---|
| llvm-mingw (LLVM / clang 23.1.2, lld, mingw-w64 headers and runtime), the default toolchain | 20260922 | LLVM: Apache-2.0 with LLVM exception; mingw-w64: ZPL 2.1, public domain and others (`COPYING.MinGW-w64-runtime.txt`) |
| SDL3 | 3.4.18 | zlib |
| Vulkan-Headers | vulkan-sdk-1.4.341.0 | Apache-2.0 / MIT |
| glslang (built into `wt_glslang.dll`) | 16.6.0 | BSD-3-Clause, Apache-2.0 and others (see its LICENSE.txt) |
| LLVM / clang (optional MSVC build, `--toolchain msvc`) | 9.0.0 | Apache-2.0 with LLVM exception |
| unicorn-engine (Rust crate, only in `tools/lifter-check`, a developer's check never built for or shipped to players) | 2.1.5 | GPL-2.0 |

The game is never distributed in any form: every player builds it locally with `wtbuild setup` (`tools/wtbuild`; the launcher runs it). The **builder
package** (`scripts/make_package.py`) contains this source plus the tools above in `deps\` (llvm-mingw trimmed to x86_64,
Python with lz4 and Pillow, SDL3, Vulkan-Headers, `wt_glslang.dll`, the Microsoft Visual C++ runtime files that DLL
needs), with their licences in `licenses\` and `THIRD-PARTY-NOTICES.md`. `wt_glslang.dll` is the one program of ours
in it in compiled form (`runtime/vk_glslang_shim.c` linked with glslang and SPIRV-Tools); its corresponding source is
in the package itself (GPL-3.0 section 6), plus glslang 16.6.0's public source. A build with
llvm-mingw links parts of the MinGW-w64 runtime into `witch-time-game.exe` and `launcher.exe`; the build copies the
runtime's notices (`COPYING.MinGW-w64-runtime.txt`, from the toolchain's `x86_64-w64-mingw32/share/mingw32/`) beside
them.

## Not included

No code, data, assets, icons, fonts, firmware or keys of Nintendo, PlatinumGames or SEGA, and nothing generated from
them. Names of SDK functions and addresses used for interoperability appear in comments and in
`lifter/sdklift_roots.txt`. `tools/wtbuild/src/setup.rs` holds SHA-256 hashes and sizes of the supported version's files, to
check a player's dump before building.
<!-- OPEN before publishing (notes/release-audit.md section 5): confirm with the ssbu-recomp author how they want to be
     credited (no per-file copyright lines upstream); confirm the suyu revision mx_ops.h came from (ssbu-recomp's
     gen_mxops.py). -->
