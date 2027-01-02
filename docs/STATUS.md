# Witch Time status

Dated notes, kept as they were written. On 2026-12-25 the shared code moved to [Affogato](https://github.com/Zexyen/Affogato)
(`affogato/`), so in older notes `wtbuild` is `agbuild`, `tools/wtbuild/` is `affogato/tools/agbuild/`, and `runtime/`,
`launcher/`, `lifter/` and `tools/` are in `affogato/` or, for what is only this game's, in `games/bayonetta3/`. The `WT_*`
variables kept their names.

Stage 5 (2026-10-24): the title, the cutscenes (VP9 movies through FFmpeg), the prologue and **the first fights** run, with
sound and scripted pad input (punch, kick, dodge, jump, movement: Verse 1 cleared, Verse 2 reached), without a "not
implemented" stop in 1,500 s of the prologue and 1,100 s of chapter 1 (tessellation now drawn, no WT_VK_MISSING=warn). 30 fps movies; **chapter-1 fights about 59 fps**
(were 44-52: a texture walk on every NVN flush, see Performance). Vulkan validation (core, sync, GPU-assisted): clean apart from benign / known items, listed below.

## What builds

`wtbuild setup --dump <dump>` runs the steps and they pass (check is a developer's run; `setup` skips it):

| step | result |
|---|---|
| deps, verify, convert, mods | the dump is the expected build (main build id `b47cc79b...`); main, sdk, subsdk0 -> ELF, segment hashes ok |
| tables | `runtime/gen/*` from the player's sdk/main: layout, 600 imports, 86 lifted SDK functions (NVN texture storage and the GPU kind chooser among them), 90 of 105 NVN device answers |
| lift | 55,277 functions, 5.1 M instructions -> 407 C files, 5 s |
| compile | all 409 files compile, 0 failures (about 12 min with 15 jobs on a loaded machine; 47 large functions fall back to lower optimisation) |
| link | `build/game.so` (154 MB) + `build/witch-time-game` (4.4 MB) + `libwt_glslang.so` |
| check | `tools/lifter-check` (developers; setup skips it): B3's main's 607 words in test_ext's and test_b3's forms against Unicorn, 300 trials each, and `--synthetic 2000`: no failure (`sqrdmulh` by element with both 32-bit lanes INT32_MIN overflowed int64 in `v_ielem`, runtime/rt_ext.h, until 2026-11-13) |

Tools: `wtbuild pkz list` (`.pkz` entries; `witch-time-game --pkz-dump` extracts and checks every entry, Kraken
included, section "RomFS archives"), `wtbuild dat list | extract` (DAT), `wtbuild nvn-procs` (NVN entry points of the
sdk); imports vs handlers: `runtime/gen/imports_all.txt` and a run with `WT_STRICT=report` (docs/RE_NOTES.md section 2).

## How far it boots (stage 2, 2026-10-23)

```
cd build && mkdir -p run && cd run
WT_FOCUS_NOTIFY=0 WT_VK_MISSING=warn WT_ROMFS=$PWD/../../targets/romfs WT_USERDATA=$PWD/userdata \
    ../witch-time-game ../../targets/exefs/main.elf 240
```

(argument 2 = seconds before the runtime stops it; the log goes to the console, the first calls of every import to
`boot_trace.txt`.) The process, its window and its audio stream are named **Witch Time** (app id `witchtime`), so they do not
clash with B2recomp: `pgrep -x "Witch Time"` finds it. The executable is `build/witch-time-game` (`witch-time-game.exe` on Windows; it was
`game_native`, the same name as B2recomp's, until 2026-10-24, then `b3-game` until 2026-10-27).

- `WT_FOCUS_NOTIFY=0`: turns off the applet model's focus tracking (nnmisc.c), so the game is never told it lost the
  focus. Losing the focus no longer suspends the game either way (that freeze silenced it whenever another window was in
  front; removed 2026-10-29).
- `WT_VK_MISSING=warn`: without it the Vulkan back end stops at the first operation it cannot do (see the blockers below);
  with it those are skipped and logged once each.
- Test aids used for the results below: `WT_SHOW=0` (window off screen), `WT_SHOT_EVERY=<n> WT_SHOT_DIR=<dir>` (a .bmp
  every n frames), `WT_SCRIPT="30:Z 36:Z 42:X ..."` (timed keys: Z/X = A/B, ! = Plus, u/d = up/down).

What runs now, measured on the developer's PC (RX 9070 XT, RADV), Vulkan back end:

1. Everything of stage 1 (image, `DT_INIT`, constructors, `nnMain`, RomFS, 72 `.pkz`, threads, NVN device / queue / pools).
2. **NVN texture setup**: storage size / alignment / class / sparse layout run the sdk's own NVN 13.3.2 code, found by name
   (section "NVN" of `docs/RE_NOTES.md`); self-test 22,396 cases, 0 failures (`WT_SDK_SELFTEST=1 RECOMPS_NVN_SELFTEST=1`).
   About 2,300 textures, 40,000 buffers, 7,900 shader programs (7,830 graphics, 74 compute) are set up.
3. Wwise starts (IOThread, BankManager, EventManager, Opus decoding threads), 23 guest threads in all.
4. **Frames are presented**: the loading emblem (frame ~15), then the **title screen** at about frame 600 (~20 s):
   "BAYONETTA 3", "Press any button", the copyright line and the game version **1.2.0**.
5. With scripted input: title -> **main menu** (Story / Options) -> difficulty -> Naive Angel Mode help and choice ->
   brightness -> auto-save notice -> **Story starts**: the opening movie `movie/ev0000.webm` cannot be played (no decoder on
   Linux, a failing placeholder) and is skipped; the game goes on into the prologue chapter "Phenomenal Affirmation":
   Plus opens the in-game **pause menu** (play time counting) and Photo Mode works.
6. 60 fps on the title and in the prologue (vsync); 240 s runs end on their timer, no crash.

**Nothing of the 3D world is visible**: in the prologue the screen is black behind the menus (57 draws per frame, about
5 % of draws skipped). All 2D UI (menus, text, help pictures, pause menu, photo mode) renders. No sound (see below).

## Stage 3 (2026-10-23): the 3D world, shader translation, Vulkan gaps

Stage 3 was cut short: the PC is in use, so after the first runs below **no game run was allowed**. Everything after
those runs was checked offline only (builds, the translator check below). What a run showed before the stop:

- **The Vulkan back end skipped every indirect draw** (`DrawArraysIndirect`, `DrawElementsIndirect`, `MultiDraw...Indirect`,
  `...IndirectCount`, 261,000 calls in 240 s): it had no case for the front end's `OP_DRAW_INDIRECT`. Implemented (one Vulkan
  draw per record, the records read on the CPU once compute output there has landed). Two 60 s runs and one 150 s run
  after that: no crash, the "DrawIndirect not implemented" report gone.
- **"3D black" in chapter 1 is a loading screen that never ends.** Zoomed in, the faint dot bottom right is the loading
  emblem, dimmed: after Story (or Continue) the game stays on that screen; the pause menu works during it, which is why
  stage 2 took it for gameplay. Thread samples (gdb) during it: no deadlock; the main thread presents and waits on GPU
  syncs, the loader and file threads are idle. What it waits for is not known yet.
- One frame's pass list (`WT_VK_DUMPTEX=<frame>,1x1,0`): about 65 draws, a 17-draw depth pass, a 16-draw shadow map, a
  bloom chain, no scene pass: consistent with GPU-driven drawing whose culling compute (atomics) did not run.
- **Audio**: Wwise opened its output with SDK 13's event-less `OpenDefaultAudioOut(AudioOut*, const AudioOutParameter&)`,
  which had no handler. Added; a run confirmed sound (48 kHz stereo on PipeWire, buffers appended and released). Whether this
  unblocks the chapter loading was not observed (the run was interrupted).
- One 150 s run presented only 518 frames (about 3.5 fps), two later 60 s runs 2,300+ frames (with and without the audio
  output): the slow run is not explained.

Offline, `tools/mxcheck.c` translates every stage a run dumped and compiles it with glslang (the same path as the Vulkan
back end):

```
WT_SHADERDUMP_ALL=<dir> ...game run...                       # once: s<program>_<index>.mxd, the game's code: keep out of the repo
clang -O1 -I runtime tools/mxcheck.c runtime/mx_translate.c -lglslang -lglslang-default-resource-limits -lm -o build/mxcheck
build/mxcheck <dir> [-v] [-o <dir for the GLSL of failing stages>]
```

On the 7,838 vertex / fragment / compute stages of a run: **5,627 compiled at the start of stage 3, 7,838 now**. Added:
`SHFL` (warp shuffle on `subgroupShuffle`, 32-lane warps inside 32/64-wide subgroups; a fragment stage reads its quad with fine derivatives and the lane from `gl_FragCoord`, issues 66 and 54, from a snapshot its dispatcher takes at the loop header: the loop is wave-uniform, `while (subgroupAny(pc != 0u))`, so a pixel that reached `EXIT` or was killed stays in it with its registers frozen and readable, as a Maxwell thread's are; a `SHFL` that is not first in its case starts one, entered through the header; issue 66's white hit flash on AMD's Windows driver, where a neighbour that is not executing the case reads as garbage), `KIL` as a flag in the dispatcher (the pixel runs on to `EXIT` as on Maxwell; the discard comes after the loop: issue 26's hang) and a discard, so a demote, in a stage without one, `VOTE` / lane id / lane masks on KHR
subgroups, `FSWZADD` (with `.NDV`), `BAR.SYNC`, `ATOM` / `RED` / `ATOMS` (global through per-op helpers on the storage
blocks, CAS loops where GLSL has no atomic), image accesses whose handle register was loaded from an image slot (all 799 of
them), texel offsets from registers (lowered), `VMNMX`, `SAM` / `RAM`. The 29 programs with **tessellation** stages followed
later (see "Tessellation", 2026-10-24); geometry stages are still not covered (none in the dump).

Vulkan back end, built but not run: **storage images** (417 fragment and 4 compute stages store to images; the back end
ignored `nvnCommandBufferBindImage`): handles per stage, STORAGE usage on colour images whose format allows it, views, the
descriptor layouts (per pipeline, universal, compute), GENERAL layout, barriers after a storing pass or dispatch. **Depth
bounds test** as dynamic state.

Alpha to coverage is dynamic state too (extended dynamic state 3), except on AMD's Windows driver for RDNA 2 and older (driverInfo
"AMD proprietary shader compiler") without pipeline libraries: that driver applies it while the dynamic state says off (issue 50, an
RX 580: a dithered, washed-out world without Bayonetta's body), so there it is part of the pipeline key. `WT_VK_DYN_A2C=0 / 1`
forces either way on whole pipelines (`WT_VK_GPL=0`); `WT_VK_TEST` bit 1024 (test) applies it to every draw, as that driver does.

AMD's LLPC driver on Windows writes the colour of discarded pixels from a pipeline that is linked from libraries without
link-time optimisation (GPUOpen-Drivers/AMD-Gfx-Drivers#126; issue 444, an RX 7900 XTX: neon blocks along edges). There the
workers link every such pipeline again with optimisation and exchange it (`WT_VK_GPL_OPT=0 / 1` forces either way); a pipeline
can still show the blocks until its exchange.

### Game runs of 2026-10-24 (the list above, validated)

Run: from the save, `WT_PRESS=Z,25,3` (A every 3 s), Vulkan back end, no `WT_VK_MISSING`. What renders now (pictures of
the developer's run: title, Bayonetta falling through the sky at the start of chapter 1, a summoned demon sequence):

1. **The chapter-1 load finishes.** The "endless loading screen" of stage 2 was the scene rendering every lit pixel as
   Inf: the lighting divides by an exposure value that three **draws without render targets** compute (a luminance
   reduction over 90x51 / 90x1 whose fragment shaders only store to buffers). The back end skipped such draws and, for the
   graphics stages, also bound stored-to buffers as stream-ring copies (the writes were lost). Both fixed; found with the
   pass dump (`WT_VK_DUMPTEX`), the draw log (`WT_VK_DRAWLOG`, now with storage ranges and guest-memory writes) and a
   write watch on the exposure buffer (`WT_VK_WATCHFS`, test only).
2. **Frame rate**: 60 fps (vsync) on the title and in chapter 1 (16,841 frames in 300 s). The 3.5 fps case had two causes:
   (a) compute output is copied back to guest memory every frame (about 16 MB) and the compute buffers were in device-local
   host-visible memory (BAR), which the CPU reads at a few tens of MB/s: 300 ms a frame; now host-cached memory (4 ms);
   (b) after a translator version change (`MX_VK_VERSION`) every stage is translated and compiled again while the loading
   screens are held for the workers: the first run after such a change takes minutes to reach the title (one-time).
3. **Indirect draws**: the culled scene draws (96 draws in the depth pass where there were 17); indirect records written
   by compute are read through the compute buffer's mapping (no landing of every buffer).
4. **Storage images**: exercised (fragment program #1693 stores to an image every frame), no stop, no crash. Not checked by
   the Vulkan validation layer: it is not installed on this PC (`vulkan-validation-layers`).
5. **Depth bounds**: used by the game (stage 2 stopped on it), runs now; not checked picture by picture.
6. **Title background and glow**: the backdrop is the 3D demon of the title; the "Press any button" glow is no longer
   blown out (both were the Inf exposure).
7. **No "not implemented" stop** in 300 s without `WT_VK_MISSING=warn`; 0 skipped draws.
8. Audio: Wwise output plays (stage 3, first half).

Still open from the list: the translated instructions are only checked by these pictures (no reference images of the
console), the texel-offset lowering's implicit-LOD shortcut, `SAM` / `RAM` as no-ops.

## Stage 4 (2026-10-24): movies, the prologue

- **Movies on Linux**: `nnmovie_mf.c` keeps the movie:: protocol (Extractor / Decoder vtables, buffers, events) and uses
  FFmpeg underneath on Linux (libavformat on the bytes the game's reader returns, libavcodec per selected track, swscale to
  the tight NV12 the game uploads, swresample to s16 for audio tracks); Windows keeps Media Foundation (only its calls moved
  into `src_read` / `src_seek` / `src_close`; **the Windows build was not rebuilt**). B3's movies are VP9 1600x900 30 fps
  without an audio track (the soundtrack comes through Wwise).
- **Movies on Windows (2026-10-31, #68)**: now FFmpeg too, in software, from DLLs in `prebuilt\`; Media Foundation is left to the
  album's clips. A movie that cannot start is not a cosmetic loss: the game gives up on it, and without `ev0000` New Game drops
  Bayonetta into the empty sky of the stage for ever. Reproduced frame for frame on Linux with `avcodec_find_decoder` returning
  NULL, and with `WT_MOVIE=0`; a movie that fails after its first sample does not do it. Media Foundation's VP9 depends on what
  the PC has installed, so that report's PC probably lacked it (it sent no game log, so not proven). The Windows build of this
  change under Wine, which has no such codec: New Game plays `ev0000` with its subtitles. `ev0000` decoded with the Windows DLLs:
  803 fps on 16 threads, 188 fps on one core (`--disable-autodetect`, so no GPU decoding; nasm is required, CI checks it).
- Two things kept them from playing: `nn::os::TryWaitEvent` had no handler (B3's player polls its decoder events with it:
  87,778 stub calls), and B3 allocates the Extractor / Decoder objects with its heap-aware operator new, so their deleting
  destructors must call the game's `operator delete` (free() refused the block: a guest trap at the end of the first movie).
- A 480 s run from the save (A every 3 s): `ev0000` (163 s, with the game's subtitles), `ev0005`, `ev0010`, `ev0011` play;
  the prologue goes on through in-engine scenes (the hexagon city, Bayonetta and Viola, an arena with lava, close-ups,
  "You have a job to do, soldier!"). The summoned-demon sequence of stage 3 no longer holds it (it was waiting for the
  opening movie). 18,149 frames, 5 M draws, 0 skipped.
- **Frame rate**: 60 fps in-engine; 30 fps while a movie plays (the movies' rate) and in one heavy scene (983 draws). Indirect
  records in a compute buffer cost a GPU wait only after new GPU writes (was ~150 waits a frame: 27-49 fps).
- **Vulkan validation**: not run at the time (the layer was installed later: see the next section).

## Vulkan validation (2026-10-24, layer 1.4.363, RADV on an RX 9070 XT)

`WT_VK_VALIDATE=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`; the messages are counted per VUID and the sorted totals
printed at exit (`vk-validation summary:`). Raise the layer's cap of 10 per ID with
`VK_KHRONOS_VALIDATION_DUPLICATE_MESSAGE_LIMIT`. Each pass ran from the save through the title, the opening movie and the
prologue (300-420 s, 9,000-12,600 frames, A every 3 s):

| pass | settings | before | after |
|---|---|---|---|
| core | default | 1 leak at `vkDestroyDevice` (14 objects) + benign | benign only |
| sync | `VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true` | `SYNC-HAZARD-WRITE-AFTER-WRITE` (vkCmdBlitImage twice into one image) | benign only (10,812 frames) |
| GPU-AV | `VK_KHRONOS_VALIDATION_GPUAV_ENABLE=true` | `SharedMemoryDataRace-*` in 2 compute programs | the same 2 (known, below) |

Fixed:
- The loading bar / first-run screen blitted over the presented frame (and the bar over its track) with no barrier
  between the transfer writes: `xfer_wait()` before each.
- Shutdown now frees the compute buffers' landing buffers, the read-back free list, the kept vertex buffers and the
  occlusion query pool (the 14 leaked objects).
- Translator: an 8 / 16-bit `STS` was a read-modify-write of the 32-bit word, so lanes storing neighbouring bytes in
  the same instruction lost all but one; now `atomicAnd` + `atomicOr`. `MX_VK_VERSION` 10 (all stages are translated
  again on the next run: one warm-up).
- Under validation, shader modules carry the name `program #<n> stage <s>` (GPU-AV prints it), and
  `nvn_vk: shader module 0x... = ...` is logged for each.

No message about the paths added in stages 3-4 (storage images, depth bounds, passes without attachments, indirect
draws read on the CPU, the movie's NV12 uploads).

Left, judged benign or known:
- `Undefined-Value-ShaderOutputNotConsumed-DynamicRendering` (warning, ~400,000 per run): a fragment stage writes a
  colour output and the pass has no attachment there (depth-only and target-less passes). Vulkan discards it.
- `SharedMemoryDataRace-RaceOnStore` in program #7836 (compute, 64 wide): every invocation stores 0 to `smem[0]` at
  entry, the same value from the same instruction. The game's own shader does it the same way; harmless.
- `SharedMemoryDataRace-RaceOnLoadStoreVsAtomic` in program #7839: init by invocation 0, `barrier()`, `atomicMin/Max`,
  `barrier()`, loads. Correct as written, but the translator puts the barriers inside its `for (;;) switch (pc)` dispatch
  loop, so invocations reach the same barrier in different loop iterations. Per SPIR-V that is not uniform control
  flow, so GPU-AV cannot pair the barriers. It works on RADV, where a 64-wide group is one wave. A structured control
  flow for stages with `BAR` would fix it (not done).
- `WARNING-Setting-Limit-Adjusted`: GPU-AV itself.

## Stage 5 (2026-10-24): the prologue goes on into chapter 1's cutscenes

- **The prologue stopped on a still of Viola** (about 640 s from the save, frame ~19,000): `ev0011` is opened and
  pre-rolled while `ev0010` plays, then taken in one burst when `ev0010` ends. B3's player [game 0x7100cd6cb4] keeps
  decoded frames in a pool of 16 nodes. A frame acquired while the pool is empty [0x7100cd7244] is neither queued nor
  released, so it is lost and its output buffer leaks. This decoder has no decoding time and offered 48 output buffers
  (SSBU's number), so the burst overran the pool, the picture stopped after 16 frames and the decoder had no free buffer
  left. **16 video output buffers** now (the codec stalls before the pool runs out). The earlier movies were losing frames
  the same way (300 frames per 18.7 s of movie time before, 300 per 10 s now).
- A 900 s run from the save (A every 3 s): `ev0000`, `ev0005`, `ev0010`, **`ev0011`, `ev0020`, `ev0021`, `ev0022`**
  play, through the in-engine prologue scenes and into chapter 1's New York opening (the streets, the pizza truck).
  31,336 frames, 5.4 M draws, 0 skipped, no stop.
- Linux: `libopus-0.dll` maps to `libopus.so.0` (`nn::codec`'s HardwareOpusDecoder reported a work buffer of 0 bytes;
  Wwise does its own Opus, so this was not the stall).
- Test aids: `kill -USR1 <pid>` (Linux) prints each thread's guest thread name, current guest function, LR and x29 frame
  chain (the hang above was found with it; ptrace is not allowed here). `WT_MOVIE_LOG` lines now name the decoder and
  the guest caller.
- `WT_SKIP_MOVIES=1` takes another path: the A presses reach the menu and open **Chapter Select, "Prologue: A Chaotic
  Encounter"**. After the (cut) movies `ev0020`..`ev0026` it holds one camera view of water and buildings at 563 draws a
  frame for over 4 minutes (not looked into; cutting movies short may itself be the cause).

### Gameplay (2026-10-24)

- **The first fights run.** Run `long1` (1,500 s, A every 3 s) took the Chapter Select route: Prologue "A Chaotic
  Encounter", movies `ev0020` .. `ev0026` at full length, then gameplay at ~760 s (frame ~23,000) with the combat HUD
  (Verse 1, the Punch / Kick / Shoot / Jump / Dodge prompts, combo points) against Homunculi and a giant Homunculus.
  With A alone Bayonetta keeps dying ("THE WITCH HUNTS ARE OVER", retry) in Verse 1.
- **Input beyond A works.** Run `fight1` (1,500 s, the same A presses plus an `WT_SCRIPT` of 1,716 steps from 700 s:
  `V`=Y, `C`=X, dodge `S`=ZR, jump `X`=B (the game's controller page shows X = punch, Y = shoot, A = kick; the labels
  first written here had them swapped), left stick right / left, punch+dodge): Verse 1 is cleared (1,525
  combo points x1.75 on one shot) and the fight goes on into **Verse 2** (another giant Homunculus, another arena).
  52,448 frames, 32 M draws, 0 skipped, no stop. `SCRIPT_MAX` is 4,096 steps now (was 256).
- Screenshots: `/tmp/shots/b3_first_fight_verse1.png`, `b3_verse1_start.png`, `b3_verse1_combo.png`, `b3_verse2.png`,
  `b3_verse2_fight.png`.

## Performance (2026-10-24): chapter-1 fights at 60 fps

**Benchmark**: the save as it is now (the user's chapter-1 progress) → Chapter Select → chapter 1 → Verse 1 on the grass
field (from about frame 19,400), A every 3 s plus the fight script of stage 5 from 560 s, 1,100 s, `WT_AUDIO_MUTE=1`,
`WT_VK_MISSING=warn` (the chapter's tessellated draws are skipped: blocker 3). Numbers over the 300-frame windows from
frame 19,800 to the end of the run (`nvn_vk:` / `nvn_perf:` / `nvn_vk_timeline:` lines). The runs use a copy of the save
(`/tmp/b3_userdata_<run>`): the game autosaves.

| run | build | fps avg (min) | 1 %-low fps | frame time | render thread a frame (batch start → last submission) |
|---|---|---|---|---|---|
| base1 | before | 44.5 (30.5) | 31.1 | 23.3 ms | - |
| base2 | before | 49.4 (35.7) | 32.5 | 20.6 ms | 15.1 ms |
| base3 | before (profiled 90 s) | 52.1 (43.1) | 35.0 | 19.3 ms | 13.1 ms |
| fix2 | flush index | **59.3 (50.6)** | **47.4** | **16.9 ms** | 12.4 ms |
| o2a | flush index, host -O2 | 59.4 (51.9) | 49.3 | 16.8 ms | 11.9 ms |

(Run `fix1`, the same build as `fix2`, ran 17-24 fps from 640 to 810 s with every thread slowed alike, sampler included, and 59.2 fps
from frame 22,800 to the end: taken as outside CPU load and left out.)

- **The cause**: `WT_LPROF` (below) found **83-96 % of the busy time of the game's MainDraw and Flush threads in
  `nvn_gl_memory_written`**: every `nvnMemoryPoolFlushMappedRange` / `nvnBufferFlushMappedRange` walked every texture ever
  made (the list is never unlinked) to mark the ones it overlaps; B3 flushes many ranges a frame. Now a span index of the
  live textures sorted by address (binary search, running maximum end), rebuilt when a texture is made or finalized;
  `WT_TEXSPAN_CHECK=1` compares every lookup with the walk (240 s, no difference). After it, MainDraw is 12 % busy.
- **Tried, not kept**: (1) the kept vertex buffers of finding 140 (`vrc_*`) for streams no compute buffer overlaps (they are
  off whenever any compute buffer is live, i.e. always in a B3 fight): the ring copies fell from 29 to 7 MB a frame, but the
  render thread per draw did not move (13.2 against 13.6 us: the write-watch questions cost what the copies saved), so the
  change was dropped. (2) The host sources at -O2 (`--host-opt=O2`): 13.8 against 13.6 us per draw, the same within the
  noise; the default stays -O1.
- **What is left on the render thread** (about 60 % busy in a fight): memcpy (46 %: compute buffers filled from guest
  memory at a dispatch, texture uploads, the copy-back of compute results), `cb_keep_back`, `draw_prepare`. The dips
  (min 50-52 fps windows) were not looked into one by one.
- **`WT_LPROF=<start s>,<seconds>[,<file>]`** (Linux, test only, `runtime/lprof.c`): every thread is sampled with a
  real-time signal (SDL3's threads block SIGPROF), PC + host call chain; `wtbuild lprof <file>` lists the busy
  threads (innermost frame not waiting in libc) with their self / inclusive functions (the symbol tables of
  witch-time-game, game.so: `f_<guest address>`). Lifted code has no unwind tables: its chains stop at the innermost lifted function.

## Tessellation (2026-10-24)

B3 has 29 tessellation programs, each a separate NVN program per stage (bound by stage mask): 29 control and 29
evaluation stages. All are the same kind: the GLSLC tessellation info of the control section (+0x738 primitive mode,
+0x73c spacing, +0x740 point mode, +0x744 vertex order, OpenGL enums) says GL_TRIANGLES, GL_EQUAL, no points, GL_CCW;
the control stages' program headers say 3 output vertices and 6 patch attributes (the levels).

- **Translator** (`mx_translate.c`, after suyu's recompiler): ALD / AST with the vertex register (bits 39..46) on input
  arrays, the control stage's outputs at `[gl_InvocationID]` (ALD.O reads them back; in the evaluation stage .O reads its
  inputs), patch attributes 0..3 / 4..5 = outer / inner levels, `gl_TessCoord` (0x2f0 / 0x2f4), invocation info =
  `gl_PatchVerticesIn << 16`, `ISBERD` (a move), `VMAD`, `VSETP`; `layout(vertices = N)` and `layout(triangles,
  equal_spacing, ccw)`; the built-in blocks redeclared to match the neighbours. Generic patch attributes fail (none used).
  `tools/mxcheck`: **7,896 / 7,896 stages** translate and compile (the 58 tessellation stages included); the other 7,838 give
  byte-identical text (no `MX_VK_VERSION` change; the tessellation stages have a hash salt of their own).
- **Vulkan**: NVN primitive 14 with both stages: a whole pipeline (no libraries) per key + stages + patch size, made at
  the first draw (`tess_pipe_get`, not in pipes.bin or the workers), `PATCH_LIST`, `patchControlPoints` = the NVN patch
  size (`OP_PATCHSIZE`, ignored before), domain origin `LOWER_LEFT` (the viewport is flipped the OpenGL way);
  `draw_prepare` binds samplers, images, buffers and descriptors for the stages {0, 1, 3, 4}; forced outputs chain
  fragment <- evaluation <- control <- vertex. The glslang shim takes stages 3 and 4.
- **Runs** (chapter 1 by Chapter Select, the fight script, muted, **without `WT_VK_MISSING=warn`**): 1,100 s, 46,666
  frames, **0 skipped draws** (the earlier runs with `warn` skipped 4,552-5,585), no stop. One tessellated pipeline (programs
  #3945 / #3950 / #3951 / #3946, patch size 3), about 2,700 tessellated draws, one a frame in runs from frame ~17,600.
  The fight: 59.3 fps (min window 55.5, 1 %-low 48.7), as before.
- **Validation** (core, and core + sync, over the same route): only the known
  `Undefined-Value-ShaderOutputNotConsumed-DynamicRendering` warning; the first run found
  `VUID-RuntimeSpirv-OpVariable-08746` (built-in block mismatch vertex -> control), fixed.
- Test aids: `nvn_vk: tessellated pipeline <n> at frame ...` and `tessellated draws in frames a..b: n` lines, the totals at
  exit; `WT_VK_TESS_ALT=1` leaves the tessellated draws out on odd frames, `=2` draws them magenta there (with
  `WT_SHOT_BURST=<period>,2` for pairs of pictures).

## Magenta textures: invalid ASTC blocks (2026-10-24)

The user's hand run showed bright magenta on clothes (Luka's shirt), Bayonetta's guns, heels and accessories, the purple
light pillar and the Verse results' ink splashes. The GPU here (RADV, RX 9070 XT) has no ASTC, so `tex_decode.c` decodes B3's
ASTC textures on the CPU. It gave every **invalid** block the specification's error colour, opaque magenta. B3's chapter 1
has about 105,000 of them (`WT_ASTC_LOG=1`): **all-zero blocks** (a reserved block mode), in ASTC 6x6 textures that
are bound in many places (the same counts, image after image: 7 % of the 1024x1024 level, whole 32x32 and 2x2 levels).
Tegra returns transparent black for them (yuzu PR #8910 made its decoders do the same), so nothing shows on the console.

- **Invalid blocks are transparent black now.** Same route and scene, before / after: `/tmp/shots/astc_before_27000.png`
  (Verse 1 results: magenta ink, shirt, guns), `/tmp/shots/astc_after_25500.png` (results: white / black ink),
  `/tmp/shots/astc_after_chars.png` (Bayonetta close and in the fight: gold trim, no magenta). Chapter 1, 1,100 s without
  `WT_VK_MISSING=warn`: no stop, 0 skipped draws, fight 59.7 fps (min window 56.5).
- Found on the way: **HDR colour endpoint modes** (2, 3, 7, 11, 14, 15) also became magenta; Tegra decodes them in these
  formats (full profile). Now decoded (LNS -> FP16, clamped into the 8-bit images, per partition and channel). B3's
  chapter 1 has none (the counter says 0), so this did not cause what the user saw.
- `tools/astccmp.cpp` compares the decoder with ARM's astc-encoder (fetched separately) on random blocks of all 14
  footprints: 72,524 valid blocks (22,840 with HDR endpoints), none more than 1 apart (the decoder before: 22,828 apart).
  It skips blocks either side rejects, so it does not test what an invalid block becomes.
- The exit log has `tex_decode: ASTC blocks decoded on the CPU with HDR endpoints: N; invalid (transparent black): M`;
  `WT_ASTC_LOG=1` (test) names each image with invalid blocks (format, size, count, the first non-zero one).
- **Correction (2026-10-25):** most of those all-zero blocks were not in the game's data; they came from the layout bug
  below (the padding GOBs of sheared textures). Transparent black stays the right answer for the real ones.

## Block width of packaged textures: medal-screen flicker, gun texture (2026-10-25)

The user's hand run of ded5dc9 showed the fire/ink panel of the Verse medal screen flickering, and Bayonetta's guns with
blue bands and patchy gold. Both came from one bug: **byte 1 of the packaged texture layout is the block width** (log2
GOBs) and `tex_layout` ignored it. B3's ASTC 6x6 effect atlases and Bayonetta's gun texture have byte 1 = 4 (layout
`03 04 00 00 07 00 01 00`): a block of 16 x 8 GOBs, one 64 KB tile.

- **The rule, read off the game's memory** (`WT_TEX_RAWDUMP`): a level at least one block wide has its rows padded to a
  multiple of the block width; a narrower level is not padded at all. 1024x1024 ASTC 6x6: rows of 43 -> 48 GOBs, 22 -> 32,
  then 11, 6, 3, ... as they are; levels at 0, 589,824, 851,968, 897,024, 909,312, ... (every level of the dumps now
  decodes with 0 invalid blocks). The layer stride counts the block width too. `tools/astccmp` checks these offsets on
  every run.
- **Flicker**, same scripted route, the medal screen (214 frames, right half of the picture, `/tmp/re/gaptest.py`): with
  byte 1 ignored, 205 frames change and change back (A-B-A); now 14. The change over 1 frame fell from 7.7 to 3.7 (over 8
  frames: 10.7 and 9.4), so what moves now is the ink's animation. Pictures: `/tmp/shots/flicker_before_after.png` (six
  frames each, top before), `/tmp/shots/flick5_seq.png`.
- **Invalid ASTC blocks** in a 400 s run: 92,237 with byte 1 ignored, 2,083 now. Those are all in one building normal map
  (ASTC 10x10, 1024x1024, plain layout) whose unused areas are all-zero blocks; astc-encoder rejects them too.
- **Guns**: their colour texture is ASTC 6x6 sRGB 1024x1024 with byte 1 = 4. Before: sheared bands, 2,183 invalid
  blocks; now clean: `/tmp/shots/gun_albedo_old_vs_new.png`. The texture itself is a saturated purple body with gold
  filigree and a gold-ringed disc, so the guns stay purple and gold. In the game (Tokyo boss cutscene):
  `/tmp/shots/guns2_9936_crop.png`, solid purple and gold, no bands. Not reproduced here: the user's Verse 1 close-up
  (another save point); a look by hand there is the check left.
- **The decoder on real data**: all 3,010 ASTC images of a 380 s run (`WT_ASTC_DUMP`, 11 formats, 4x4 to 10x10, linear
  and sRGB) compared block by block with astc-encoder (`astccmp --file`): none more than 1 apart, and every block this
  decoder rejects the reference rejects too.
- **Speed**: the same scripted 700 s run on this save (it ends in the heavy Tokyo scenes, not the chapter-1 fight) from
  frame 19800: 44.1 fps before, 35.0 and 42.8 in two runs after. The difference is a few windows with stalls of about
  160 ms (p99), at different frames in each run and with no texture uploads in them; the median frame time is the
  same. The chapter-1 fight (59.7 fps) needs the older save and was not run again.

## Compute buffers: a full table (2026-10-25)

The user's later save (Tokyo chapter) stopped with "more than 256 storage buffers written by compute in one batch".
A full table now lands its least recently used kept buffer and reuses the slot (72 times in 700 s there), and the table
holds 1,024. The heavy Tokyo scenes ran at 35-44 fps then; see the next section.

## Performance in Tokyo: Shibuya and the heavy Tokyo scenes (2026-10-25)

**Benchmarks** (`WT_AUDIO_MUTE=1`, each run on a copy of a save; per-frame times from `WT_FRAMETIMES`, the
statistics over the frames the game paces at 60 = present interval 1):
- *Shibuya*: the user's save (Continue → Tokyo: Shibuya street fight), the stage-5 fight pattern from 40 s to 330 s,
  frames 1500 to the end.
- *Tokyo (old route)*: a copy of the earlier save (`bench_bw`'s), the stage-5 script from 560 s, 700 s, frames 19800 to
  the end: the heavy scenes measured at 35-44 fps before.

| | avg fps | 1 %-low | p50 / p90 / p99 ms | frames over 20 / 50 / 100 ms | frames at 60 |
|---|---|---|---|---|---|
| Shibuya, before | 57.4 | 38.8 | 16.8 / 20.6 / 25.8 | 1814 / 12 / 1 | 82.5 % |
| Shibuya, after | **59.9** | **51.7** | 16.7 / 17.6 / 19.3 | 146 / 4 / 0 | **98.0 %** |
| Tokyo, the changes switched off | 51.8 | 40.2 | 18.5 / 21.5 / 24.8 | 3667 / 64 / 59 | 49.8 % |
| Tokyo, after (without the bit split) | 59.7 | 53.9 | 16.7 / 17.6 / 18.6 | 29 / 13 / 8 | 98.8 % |
| Tokyo, after (all) | **59.5** | **52.9** | 16.7 / 17.6 / 18.9 | 98 / 15 / **0** | **98.4 %** |

("Switched off": `WT_VK_VRC=0`, `WT_TEXDEC_THREADS=0` and an always-sync test switch that was not committed; the live
list stays. Runs of the same build differ by about ±1 % at 60 and in where the trains of long frames come; another
Tokyo run of the last build: 59.8 fps, 98.5 % at 60, one frame over 100 ms (104, below).)

What it was, in order of the commits:
- **The game's 30 fps is the game's.** Its main loop picks a frame-rate mode each frame (`7100670b80` → `7100d02de0`,
  applied at `7100cfd9b8` from the table 1 / 2 / 4) from its own state flags: interval 2 on the title, in menus and in
  cutscenes (flags `50000208`, `50000008`). The user's 30.0 fps stretch (frames 5100-11500 of their log) is such a span.
  Not changed; letting those run at 60 would change the game (its logic steps by the mode).
- **Kept vertex buffers while compute is live** (`vrc_cb_touch`): every vertex stream went through the stream ring because
  B3 dispatches compute every frame: 64 MB copied a frame, the render thread's largest cost. Now 5.6 MB. (The
  Performance section above dropped the same idea in chapter 1, where the write-watch questions cost what the copies
  saved; in Tokyo the copies are three times larger and it pays.)
- **ASTC decode on worker threads** (`decode_par`): the 45-170 ms stalls of Shibuya were new 1024x1024 ASTC textures
  decoded on the render thread (15-20 ms each, several at once when the game streams an area in). A 1024x1024 texture now
  takes 5.3 ms. `WT_TEXDEC_CHECK=1` compared 1,301 parallel jobs with one thread's decode: no difference.
- **Live compute buffers in a list** for `buf_ref`'s searches (the walk over the table was 17 % of the render thread).
- **Buffer copy / update / clear wait for compute only when they overlap it** (`cb_sync_needed`): each of these CPU-side
  commands waited for the GPU and landed every live compute buffer; B3 issues a clear and four 32-byte copies a frame, so
  every frame paid a GPU wait and 4-24 MB of copies. The render thread in Shibuya: 10.4 → 3.9 ms a frame.
- **The 150-170 ms trains in Tokyo** (the "160 ms stalls"; 59 frames over 100 ms in a 700 s run, about every 6 frames
  while a train lasts): the main thread in the game's `f_7100b382c0`, called from a deep recursion of `f_71007e1fe4` (a
  tree walk): it splits a 32-bit value into its even and odd bits with three bit reversals and a 32-step loop, 171.6 ns a
  call lifted. New: `lifter/recomp_eh.py` `HOST_OVERRIDES` sends every direct call of a chosen game function to a host
  function (`runtime/game_shim_eh.c`); `h_morton_split32` takes 1.7 ns. `WT_HOSTFN_CHECK=1` (test): 200,000 values
  through both, 0 differ.
Screenshots of every run (`/tmp/shots/<run>/`) compared: no visual difference (the band of purple glyphs at the clouds of
erasure is the game's: it is also there with `WT_VK_VRC=0`).

**Left** (Tokyo, 700 s runs of the last build):
- Trains of 45-50 ms frames (7-25 frames a run): the same tree walk, `f_71007e1fe4` itself now (about 35 ms a frame), a
  large lifted function with float math. Not changed: the register cache (`RECOMPS_REGCACHE`, off since finding 91) or a
  host version of the walk would be the next step.
- One frame of 80-105 ms every 37.3 s (2,236 frames), each the first frame of a run of tessellated draws (the
  tessellated scene coming back into view); not the pipelines (three, made early). The game's main and job threads do
  more work in that frame (buffers made, `nvnBufferInitialize` under a game mutex, lifted code); not attributed further:
  the sampler gets about 25 samples a thread over three such frames. A table lock split 64 ways (`nvn_stub.c nobj`) was
  tried: no measurable change, not kept.
- Tools added on the way: `WT_FRAMETIMES`, `WT_HITCH` with a 19 ms threshold for late frames, `WT_LPROF` with 4M
  samples and the presented frame of each sample (`@<frame>`; `wtbuild lprof` reads both forms).

## Chapter 3 spider ride: render thread (2026-10-30, #45)

Same stretch of the ride, about 2,300 draws: replay 30.5 -> 16.3 ms a frame.
- **Page filter in `buf_ref`** (`cb_pf_*`): 20,000 ranges a frame each walked the live and about 170 kept compute buffers, 16
  ms a frame. A hashed bit per page of those buffers answers 98.6 % of the ranges without a walk. `WT_VK_CBPF=0` off,
  `=2` test: the walks run as well and a miss prints `nvn_vk_cbpf: FAILED`; none in 17 M ranges on the ride and 63.7 M in Shibuya.
- **Every walk filtered, and the lists sorted (2026-11-16, #156)**: with the rides at frame_rate the chapter 1 heliport
  fight held 60 of 120 fps, and a later stretch of a hand run 32-43: the render thread, not the GPU (wait 0.1 ms).
  A profile (`WT_LPROF`) had half of it in walks of the about 600 live and kept compute buffers of a ride, one walk for
  each vertex stream and indirect draw of the frame (`vrc_cb_touch`, `cb_inside`, `cb_overlap`, `indirect_src`,
  `gpu_written`): only `buf_ref` asked the filter. Now all of them do (`cb_pf_skip`), the live and the kept list are
  sorted by address and searched from the first buffer that can reach the range (`cb_live_from`, `cb_kept_from`), and
  `cb_inside` tries the buffer it found last. Heliport fight, about 2,330 draws, 720p at frame_rate 120, RX 9070 XT,
  RADV, hidden, alone: replay 15.4 -> 10.4 (filter) -> 8.0 (live list) -> 7.2-8.3 ms (kept list), 60 -> 106-120 fps.
  `WT_VK_CBPF=2` now also compares the sorted walks with walks of the whole lists and reports a range inside two live
  buffers: no line in three runs of that fight (one with inputs, 100 s). Not measured: the later stretch of the hand
  run, a whole ride, other scenes' frame rates, Windows, other GPUs. The profile is flat after it (the stream ring's
  memcpy 12 %, `draw_prepare` itself 11 %).
- **ASTC decoded ahead of the first draw** (`nvn_front_tex_prep`, `WT_TEXPREP_THREADS`, default 3): at the draw, decodes
  took 5.5 s of the render thread in 100 s of the ride, while 94 % of those textures had been known for 30 frames or more.
  Now 0.73 s; `tex_ahead` makes the image when the decode is done, in fights too. A job keeps a copy of the bytes it
  decoded and its result is used only if the memory still equals them. `WT_TEXPREP_CHECK=1` (test): 3,110 textures,
  no level differs from a decode at the use. Shibuya 170 s from frame 1500: frames over 34 ms 11 -> 0, worst 59 -> 22 ms.
- ASTC stays in the game data and BC3 is what GPUs without ASTC store by default. Build-time conversion was first turned down
  here (about 41 GB, a count that repeats every shared texture); it is now an option, see "Converted textures" below.

- **The tree walk `f_71007e1fe4`** (the steady 46 / 90 ms frames here, the 45-50 ms trains in Tokyo): a quadtree over two
  1024x1024 byte maps. A leaf is 1 where they differ, and a node draws a quad for each child that returned 1 unless all four
  did. A node whose leaves are all equal therefore draws nothing and writes only its stack, so `h_quad_walk`
  (`quad_walk.h`) reads its result off the maps. A walk: 47 -> about 0.01 ms; mixed nodes stay lifted, so the quads are the
  game's. Ride from frame 2400: frames over 60 ms 4 -> 0, worst 105 -> 45 ms. `WT_QUADWALK=0` off;
  `WT_QUADWALK_CHECK=1` (test) runs the lifted walk too: on the ride 239 uniform nodes in 10 walks, none differ and none drew a quad.

**Left**: about 74 textures at the ride's start are first seen in the frame that
draws them (one frame of about 0.6 s). `WT_LPROF` frames are 2 ahead of `WT_FRAMETIMES` frames.

## Converted textures: BC7 sidecar (2026-10-31, #54, #35)

`bc7_textures = on` (the default; `WT_BC7_TEXTURES=0|1` wins) takes ASTC textures from `build/cache/bc7`, which `wtbuild
textures` makes from the player's own dump. The launcher runs it after a build, unless the option is off or the drive has
under 19.5 GB free; without a pack the game decodes as before. It began as an opt-in; the default changed the same day. Everything below was measured on a Ryzen 7 7800X3D and an RX 9070 XT
(RADV, no ASTC): 4 cores with `taskset` (cpus 0-3, with 8-11 for their threads), never on a Steam Deck.

**Census** (all 72 archives; a raw scan for texture headers found nothing the walk missed): 44,456 records, 24,822 different
textures, 16,828 of them ASTC (4.89 GiB). The 41 GB was every record counted: 42.6 GB as BC3. Keyed by content it is 20.5 GB.

| block | textures | ASTC MiB | as 8 bpp MiB |
|---|---|---:|---:|
| 10x10 linear / sRGB | 4,970 / 3,039 | 1,237 / 980 | 5,995 / 4,775 |
| 8x8 linear / sRGB | 3,092 / 4,877 | 997 / 983 | 3,965 / 3,892 |
| 4x4 linear / sRGB | 316 / 458 | 307 / 389 | 306 / 388 |
| 6x6, 5x5, 12x12 | 76 | 119 | 187 |

Not ASTC: 7,994 textures, 3.25 GiB, stored as they are (BC3, BC6H, BC1, RGBA8).

**The formats.** 420 textures by block size, alpha and kind (normal maps, colour with alpha), weighted back to the whole set;
"worst 1 %" is the mean over textures of their worst 1 % of blocks. Against the ASTC decode:

| encoder | size, whole set | LZ4 / zstd of that | PSNR | worst 1 % | Mtexels/s per thread | whole set, 16 threads |
|---|---:|---:|---:|---:|---:|---:|
| runtime BC3 | 20.5 GB | 0.46 / 0.35 | 38.3 | 29.3 | 106 | about 2.5 min |
| ISPC BC3 | 20.5 GB | 0.47 / 0.35 | 39.3 | 30.7 | 330 | about 2.5 min |
| ISPC BC1 opaque + BC3 alpha | 13.1 GB | 0.73 / 0.57 on BC1 | 39.3 | 30.4 | 407 | about 2.5 min |
| ISPC BC7 very fast | 20.5 GB | 0.77 / 0.65 | 50.2 | 41.0 | 3.2 | 6.9 min (measured) |
| ISPC BC7 basic | 20.5 GB | 0.78 / 0.66 | 51.9 | 42.4 | 0.80 | about 20 min |
| ISPC BC7 slow | 20.5 GB | 0.78 / 0.67 | 52.2 | 42.7 | 0.22 | about 100 min |

Only the BC7 very fast time is measured; the others are its 2 minutes of unpacking and decoding plus the rate above. BC4 and
BC5 save nothing that counts: textures BC4 could hold add 0.01 GB to the BC1 policy's saving, and BC5 is the same 8 bpp as BC7.

**Pick: BC7, very fast, LZ4.** The same memory as today's BC3, 12 dB better, and the worst blocks 11.7 dB better; the next
setting up gains 1.5 dB for 4 times the wait. BC3 would save 6 GB of disk but gives nothing to look at. ASTC stays the source: nothing of the game's files changes. zstd would save another 2.5 GB and needs a
library in the runtime; LZ4's decoder is 25 lines. `texture-compressor` (pure Rust) was rejected on these textures: its Balanced
preset writes blocks of 4.5 dB, its Fast preset lost 34 dB on one of the 420, checked against a second decoder.

**The pack.** 16,828 textures, 15.7 GB (20.5 raw), plus 3.2 GB while it runs (`ba`, the largest family). 412 s on 16 threads,
713 s on 4 cores with 8 threads, 5,260 s of CPU; about 25 minutes on a Deck is an estimate from its clock. Those are all threads; `textures` now defaults to half of them (`ba`: 93 -> 120 s on 16 threads, 168 -> 222 s on 4 cores, so about 16 minutes there and 33 on a Deck). Every level of every
texture read back from the pack: pooled BC7 45.9 dB, runtime BC3 36.5 dB; top levels 50.1 and 39.4 dB. 227 of about 170,000 levels
are under 30 dB, all of them better than BC3 there.

**At run time**, the 10,000 frames of the chapter 3 ride, cold pack (page cache dropped):

| | render thread at a texture's use | workers | worst frame | frames over 100 ms |
|---|---:|---:|---:|---:|
| 8 threads on 4 cores, decode / pack | 1,435 / 336 ms | 25.7 / 1.9 s | 833 / 199 ms | 1.64 / 0.33 s |
| 4 threads on 4 cores, decode / pack | 2,332-2,532 / 338-507 ms | 25 / 1.7-2.2 s | 899-977 / 130-244 ms | 1.6-1.9 / 0.3 s |
| 16 threads, decode / pack | 1,084 / 346 ms | 24.9 / 2.8 s | 633 / 167 ms | 0.94 / 0.29 s |

A job: 8.2 ms of decode and encode, 0.6 ms of hash, read and LZ4. Shibuya: workers 10.0 -> 0.9 s, at the use 1.8 -> 0.2 s, worst
188 -> 119 ms. Sustained fps does not change (52-55 here): this removes stalls, it does not raise a frame rate a GPU holds down.

**#35.** The three workers do not hurt on 4 cores, they help: `WT_TEXPREP_THREADS=0` against 3 on 4 threads is 9.0 -> 2.5 s of
the render thread, worst frame 2.6 -> 1.0 s. Fps stays 52-54 either way, so they do not explain a Deck topping out near 38 fps,
though this CPU runs at about twice the Deck's clock and its GPU is another class. No log from the reporter yet.

**How it works.** The key is a hash of the texture's bytes (`tex_pack.c`), which a worker takes in place of decoding, so the
check that memory has not changed is the old one. Every texture the ride (3,300) and Shibuya (1,720) made was found but the prompt atlas
`prompts.c` paints, which goes the old way: BC3. A hit stores BC7 in the image; if the game later changes that memory,
`tex_encode_bc7` (mode 6) fills the same format. `WT_TEXPACK_REDO=1` forces that on half the textures: 793 in Shibuya, the
picture holds. `WT_TEXPACK_CHECK=1`: 48 of the ride's levels under 30 dB, worst 20.7 dB, on tiny mips; `WT_TEXPREP_CHECK=1`
still 0 differ. Mods: a texture a mod changes has other bytes, is not found, and is decoded as before; nothing is corrupted.
A GPU with ASTC never looks at the pack.

The launcher's Remove, Continue, the chain after a build, and "off stays off" were run for real (a headless KWin, a stub for
`setup`); so was a `graphics.ini` without the key. The branch for a drive without the room was not.

#46 and #181 (2026-11-12): the mod's 4,442 paths each name an entry of the archive of that name (`romfs/ba_000/ba/ba0000.dat` =
entry `ba/ba0000.dat` of `ba_000.pkz`): archives unpacked into folders. The game never opened such files, and its walk of
`rom:/` at boot (0x7100cbd9c0) copies the name of every file and folder into a fixed pool it shares with the archives'
entries: 372 blocks of 1 KB, 341 used by the game's own files. With the pool full the walk stopped after `sound_016.pkz` and
the last 19 archives were never entered: the broken title screen of #46. Mods also replaced whole archives only, so one with
just the changed entries hid the rest (#181). Now `nnfs.c` serves an archive the mods touch as a view: a table made in memory of
the game's entries with the mods' put in by name, each source file mapped whole at an offset of its own; reads, the file's size
and the pause menu's hint lookup go through it. A mod ships a partial `.pkz`, a file in a folder named like its archive, or a
file at its entry's path (`tools/wtbuild/README.md`, "Data mods"); those single files are not listed to the game, so the pool
stays as it was. Measured on the dump: 18,732 entry names in 72 archives, none twice; 12 archives have no `None` codec name and
0 to 56 bytes after their table, which is why the view writes its own table instead of patching the game's.
Run (Linux, RADV, headless): `Text_000` (394 of 394) and `core_000` (5 of 5, a 35 MB stored file in place of a Kraken one) from
single files, half of `font_000` from a partial archive, 30 `ui/` files over the PC settings mod's whole `ui_000.pkz`: the
title screen is the game's; with the partial archive's font textures damaged, its text turns to blocks. `WT_SDK_SELFTEST`
checks the layers on made-up archives. **Not run**: Windows; a real mod; a level (only the title screen); a file added under a
new name being asked for by the game (the game boots with some added).

**Left**: no measurement on a Deck; Windows: `wtbuild.exe` cross-built and its tests run under Wine, not on Windows, and the MSVC
`cargo test` of release.yml has not run. The launcher does not know the GPU, so one with ASTC (most Intel) gets a pack it never
reads: Remove gives the space back. A stopped conversion redoes its family of archives. A mod's textures are not converted.

## 60 fps menus and cutscenes (2026-10-25)

`cutscene_fps = 60` (graphics.ini; `WT_CUTSCENE_FPS=60` wins; default 30, as on the console) runs the title, menus and
cutscenes in the game's 60 fps mode.
- **How the game times them**: the main loop (`7100670b80`) asks each frame for a frame-rate mode from its state flags
  (0 = 60, 1 = 30, 2 = 15; set by `7100d02de0`, applied at `7100cfd9b8`). Its per-frame clock `7100c1f600` keeps the
  frame's step at clock+0xe0: in gameplay a ratio of the measured frame time, in mode-1 scenes (flags 28 and 30) a fixed
  1.0, and each frame of such a scene runs two logic steps (see "One logic step" below), 60 a second at 30 fps. Forcing only
  the mode played the same cutscene in 46.6 s instead of 92.1 s.
- **What is done**: two host overrides (`lifter/recomp_eh.py` `HOST_OVERRIDES`, `runtime/game_shim_eh.c`):
  `h_fps_mode_set` makes a 1 a 0, and `h_frame_clock` replaces the fixed step while such a scene runs at 60 by the last
  frame's measured length (the clock's own, +0xf0) in 30 Hz frames, 0.5 on time, more for a late frame, so the
  scene keeps real time when frames are late (at most 1.0 at first; see "Late frames" below; a measured gameplay
  step is left alone). (A fixed 0.5, the first version: 97.9 s for the cutscene at 56 fps in 4K.) The game's frames-to-seconds conversion (`7100cb4f54`) reads the mode it now has. Each change of the
  mode the game asks for is logged with the wall-clock time ("fps mode:" lines).
- **Measured** (Shibuya save, the cutscene that starts after 75 s on the street; `WT_FRAMETIMES` has the wall clock
  per frame): 30: 2,758 frames in 92.07 s; 60: 5,496 frames in 92.33 s, 59.5 fps, p99 22.0 ms (fixed half step); with the
  measured step 91.94 s at 59.7 fps, and 92.03 s at 56.4 fps in 4K (resolution scale 2.4). Screenshots at equal
  wall-clock times after the start (+1 .. +20 s, `/tmp/shots/cutscene_30_vs_60.png`): the same shots, poses and subtitle
  lines. Consecutive frames at 60 all differ (no repeated 30 Hz poses). Title screen and the main menu's entry at equal
  times: the same (`/tmp/shots/title_30_vs_60.png`). The pause menu is mode 0 anyway (not changed). The prologue movie
  (`ev0000.webm`, VP9, 30 fps): movie time against wall clock, 160.0 s -> 160.11 s at 30 and 160.09 s at 60, all 4,900
  frames: movies keep their rate (the game's player times them by the system clock).
- **Gameplay the game asks 30 for (2026-10-30, #45)**: the chapter 3 spider ride is mode 1 from state bit 16 (flags
  `0x00810000`), bits 28 and 30 clear, so its step is measured; cutscenes are `0x50000008`. `cutscene_fps = 60` and
  frame_rate above 60 forced it to 60 too, and its frame counters ran at twice the console's rate (the reported third
  jump prompt of under a second, not reached by a test: a blind script dies on the ride). Only fixed-step scenes are
  forced now; the ride runs at 30 as on the console.
  The ride's scripted parts do have the fixed step (`0x50810008`), so they were still forced: the ride jumped between 30
  and 60 and the third prompt stayed short. Flag bit 16 kept them at 30 at first; the user passed every prompt by hand.
- **One logic step (2026-10-31, #45)**: the prompt's cause. The main loop (`7100670da4`) runs a second logic step (pads,
  `7100671600`, no drawing) in a frame of a fixed-step scene, so a 30 fps scene has 60 steps of 1/60 s a second. Forcing 60
  kept both: 120 steps a second of half the size. Anything scaled by the step kept real time, but whatever counts steps ran
  twice as fast, in cutscenes and menus too. That is why no census found one counter. So above 30 fps such a frame takes one
  step of twice the size: `h_main_pass` (the override of `7100b20a20`, called from `7100670d88` just before the loop tests
  bit 28 of w21) clears the bit, and `h_frame_clock` doubles the step: one step of 1.0 a frame at 60, as gameplay.
  Flag 21 still keeps the second step: it repeats it until the scene player reaches a frame it seeks (`7100bb2350` clears the
  flag). No log has shown that flag yet, so this path has not been run. The third jump is probably in the scripted part
  `0x50810008` at updates 7654-7776 of the hand run: three motions of about 0.9 s, with a slow motion of 0.05 at the third
  (read off the census windows, not seen on the screen).
  - **A movie scene's subtitles (#72)**: the reporter's video has `ev0011` alone at 30 ticks a second against its 60 fps cues:
    the delay grows from 20 s to 40 s and the last line never shows. The picture and the voices keep real time. In a movie
    scene `7100bbccb8` sets the frame to the movie's frame [`7100cdaef0` +16] times the period, `max(scene +32,` `7100707840)`,
    and that is 2 only with flags 28 and 30. Clearing 28 by hand at the start of `ev0000`: 30.0 ticks a second for the 73 s
    measured, and the game asks for mode 0. `71007077d0` writes the flag, from a scene's start and its end. Not reproduced
    on Linux: 60.0 ticks a second at v0.4.5 and `bd2923e`, cutscene_fps 60 and 30, New Game and the reporter's save through
    Chapter Select; at the handover the old scene's end runs first. So `keep_movie_flag` sets the flag again and logs a line.
    Why the reporter's PC lost it is not known, nor that it did: v0.4.5's Media Foundation path could not be run here.
  - **Replacement movies at 60 fps (#213)**: the movie's frame (player +900, state +16) has two sources in `7100cd7388`.
    While the scene gave it sounds to follow (state +32 / +36 / +40, flag bit 24) it is the sound's position in ms
    times a fixed 30.0 / 1000; without them (`ev0011`) it is the picture's time over the frame period (+968) plus 1,
    and the period is 1 / the track's "frame-rate" (`7100cd6054`). So a 60 fps `ev0011` counted 60 a second and its
    subtitles and rumble ran at twice the speed (14.0 s of cues after 7.0 s of picture, at cutscene_fps 30 and 60);
    `ev0000`, `ev0005` and `ev0010` follow a sound and stayed right. The runtime now tells 30 for every `ev*.webm`
    (the scenes are written for that: header bytes 60 / 30). Pictures are taken by their time, not by the period:
    measured on 60 fps copies of the four movies, `ev0011` 30.0 counts and 60.0 pictures a second, cues within
    0.03 s. The period also sets a seek's frame to time conversion, the end-of-stream time and the clock's resync
    limit; no seek of such a scene was run. Linux, a build of 2026-11-02 with the one line changed.
  - **The two kinds of step (#65, #67, #69)**: the two steps of a console frame are not the same. Bit 27 of the flags is set
    at `7100670d0c` before the first and cleared at `7100670d90` after it. In the first the timeline update `7100bbcb94`
    recomputes its pause bits 5 and 31; only there does a seek start. In the second it latches what was asked for: skip
    (bit 10), branch (0), chain (15), ProgressAct (19), bits 8, 25 and 28 (`71007078a0`, callers `7100bbc3b4` and
    `7100bbcc00`; `7100707860`, caller `7100bbcc0c`). v0.4.5 dropped the second step, so nothing latched: eva142's
    ProgressAct at cut 6 frame 294 was lost and the ride ran into cut 7, its death cut, and in chapter 1's ev1000 chain the
    second scene's Skip stuck (tf `00400400`) and it played on behind black. Both at 60 and 120, neither at cutscene_fps 30.
    A scene skipped from its pause menu needed the same latch, so its frames keep one step now. Skipped there, the ride's
    first scripted part still ends at once: `00c10000` three frames after the menu at 60 and 120.
    Now `h_step_kind` (the override of `710067037c`, called at `7100670d18` just after bit 27 is set) clears the bit in
    every other frame, so the kinds take turns one a frame. On time the logic steps are the console's. The frames'
    once-a-frame jobs (`7100671520`, `71009567f0`, `7100b20c20`) and the fades' lengths stay as they were (read from the
    code). Forcing the latch on every step (a test build) passed too, but latches a request made in a second step one step
    early. The parity resets with flag 21, as the console's next frame starts with the first kind. The menu's frames are no
    exception now: their steps are the console's too. In v0.4.5 they ran 1.0 against 0.5 due, so the steps after the menu
    were 0.0, 0.125, 0.23. A menu frame owes nothing, and a pause drops what was owed.
  - **The ride's steps are exact (#67, #69)**: eva142's prompt code (coroutine `7100867380`, evaluator `71007acb24`,
    sequencer `7100bb87dc`) works only when each logic step advances exactly 1.0. Above it a window's end call is jumped
    over, +580/+588 stay set and the coroutine hangs before the parking lot (50 fps, step 1.203). Below it a model jumps to
    cut 7 (one run at 0.9 passed). ProgressAct and condition events exist only in eva142, among all 217 ControlSeq files. So with flag 16 the step
    is the game's in every mode (`scene_even`, `scene_step.h`), and a frame that owes a whole even step runs both logic
    steps of a console frame; pairs start only where the turns allow one. Elsewhere late frames keep `scene_step`.
    Flag 16 is not only eva142: 17 sites set it, the Gomorrah and Malphas rides among them. Fixed-step frames of those
    took this step too until 2026-11-16 (#156); now only eva142 does, the others keep real time with `scene_step`.
    Above 30 fps debt from a stall on the ride is paid, not forgiven: an unpressed prompt is 245 steps, 4.08 s at 60 fps, as
    the evaluator slows the event to 0.05, and pairs can at most halve that in real time (a model: 3.85 s after 236 ms, the
    worst of #67's log; 3.08 s after 1 s). Forgiving it would leave the ride behind the sound for good. At cutscene_fps 30 a
    frame already runs both steps, so nothing can pay it and the next plain frame drops it, as on the console.
  - **Rates** (until 2026-11-16; "Rides at the game's frame rate" below replaces this): cutscene_fps = 60 ran the whole
    ride at 60, the plain frames (`0x00810000`, measured) too. Above 60 the ride was not forced: mode 1 is 2 ticks of
    frame_rate, 60 fps at 120 and 45 at 90, where pair frames make up the 60 steps a second.
  - **Rides at the game's frame rate (2026-11-16, #156)**: a ride set piece is gameplay, and players saw its 30 (the
    default), or 45 at frame_rate 90, as a drop. Flag 16 now runs at frame_rate whatever cutscene_fps says
    (`h_fps_mode_set`): its plain frames have the measured step and need nothing more; its fixed-step scenes (`0x5081xxxx`:
    eva103, eva104, eva108 on the chapter 1 Gomorrah ride) take `scene_step` as any cutscene does, so they keep real time
    below the frame rate too. The one exception is eva142, the spider ride's prompt scene, found by its number in the
    scene slots (`scene_playing`: slot +56 the scene, +8 its header, +4 the number of `ev%04x`): its steps stay exactly
    1.0, 60 a second, so above 60 fps it alone keeps mode 1 (60 fps at 120, 45 at 90 with pairs) while the ride around it
    runs at frame_rate. **Timers**: the rides never ran above 60 before, so a census at 60 and 120 of six ride phases
    (debug `phase` from the title: p100_GomoraSlider1, p100_GomoraWaterSkiing, p140_Heli1, p140_3JumpEvent,
    p380_MalphasRide_ChasePart, p460_Gomo_Ride_Battle; forward held and the attack keys in turn, 100 s each) gave 96
    frame-locked sites the first fight census (2026-10-27) had not; 14 plain countdowns of a constant a frame are
    listed in `fps_counters.txt` (two on the ridden demon, its drain of 0.2 a frame while a button holds, three timers in
    seconds, a countdown of 400 steps); a census of the patched build at 120 has each add half as much a visit (ratio
    1.92-2.00 where the run held 120). The others are counts, ring indices, fades and adds that take the step already,
    two countdowns the check did not confirm, and about 60 sites not read (the list's last comments). **Measured** (RX 9070 XT, RADV, 720p, hidden and muted, p100_GomoraSlider1 with the same
    keys at 60 and at 120): eva104 lasts 10.02 / 10.03 s, eva108 starts 51.73 / 51.69 s after it, its flag 10 comes
    12.72 / 12.69 s later and eva10f 7.75 / 7.64 s after that; the spider's distance counter moves 75.4 / 75.6 m a
    second. At 120 the heliport fight runs at 59-67 fps (2,250-2,450 draws: the render thread's CPU work, the 16 ms of
    the 2026-11-09 runs) and the rest of the ride at 120. eva142 is found (`p140_3JumpEvent`: all its frames exact, 60 a
    second at 120) and ends back in the ride. **Not done**: a ride played by hand at any rate, frame_rate 90, the spider
    ride's prompts pressed on purpose (the keys were blind: one run at 120 died once and passed the second time, the run
    at 60 passed), a jumped-to phase with its world loaded (p140 draws white: the spider runs in a void), Windows.
  - **Measured** (the bot through the crane event, 24.5 s, a build with test logging): 60 three times, cutscene_fps 30,
    frame_rate 120 and 90, 50 fps twice, 41 and 25 fps, a 300 ms and a 1 s stall, a pause and resume four times. All end on
    ProgressAct at cut 6 frame 294, no cut 7, and the steps take turns with no break. Every step with flag 16 is 1.0 but
    the first at 120 and 90, before any prompt. 60 steps a second down to 41 fps; at 25 fps 49.9, as a frame runs at most two.
    A missed prompt still goes to cut 7, twice. The ev1000 chain at 60: all three scenes skip in 6 frames from their menu's Skip
    and the next scene starts. A normal build, one run of each at 60, by its pictures: the parking lot, and the scene after
    the chain. A late press at 60 and random frames of 0-30 ms more (622 pairs, over the prompts) pass too. Not run: the
    chain at 30 and 120, other single scenes' skips, the held fader, real time off the ride, a seek, a New Game, the title loop.
  - **Measured** (v0.4.5; scripted ride with bot, 170 s at 60): 58-60 fps from the ride's start on, 0 Vulkan failures. The Shibuya
    cutscene: 91.94 s at 60 (91.95 s before). The title screen's loop until the game goes on: 40.00 s at 60, 39.96 s at 120,
    40.03 s at 30, 39.95 s before (it shows a random character, so its pictures differ from boot to boot). Logic steps
    (`f_7100671600`) against frames under gdb over 40 s from the start: 1,978 / 1,978 at 60, 4,300 / 4,301 at 120, 1,981 /
    1,068 at 30, so 60 has the steps of 30. The 30 run has 1.85 a frame because the frames before the title have one.
  - **Left**: the ride's plain frames run 60 steps a second at 60, 30 on the console. Counters there that count steps
    run twice as fast, as in any gameplay at 60: in the hand run only `71007a01d4` is long (400 steps, HUD-like code, unread).
    Frames -> seconds `7100cb4f54` (107 callers of `7100cb4f20`) reads mode 0 in a forced scene: unread, as before.
- Not checked by ear: audio is muted in the test runs; the cutscene's timeline keeps wall-clock time, which is what
  the voice and lip sync follow.
- **Late frames (2026-10-30, #45, #47)**: the sound runs on real time and never waits, but a frame over 33 ms lost its
  excess for good at 60, and at 30 every late frame did (a fixed step). A reporter's log has 0.5-2 s of excess per 1-3 minute mode-1 scene, an
  upper guess for cutscenes: it has no flags, and some of those scenes may be gameplay (below), which is measured. `h_frame_clock` now gives every fixed-step
  scene but the ride (see "One logic step"), at 30 too, the measured step and keeps what a stall owes, paid at up to 2.0 a frame (at most 90 30 Hz frames
  owed; reset on entering a scene). The Shibuya cutscene with a 300 ms stall every 120 fixed frames (test build only):
  at 60 104.64 s -> 91.83 s, at 30 98.58 s -> 92.33 s; at 60 without stalls 91.74 s. Muted; steps above 1.0 not looked
  at by eye; the frame counters still run per frame (2,758 at 30 before, 2,588 now with the stalls).
- **First-run freezes in cutscenes (2026-10-30, #54)**: preparation made only key 0 of each vertex stage, and skinned draws
  ask for key 4 (attribute 2 as integers), so that variant was compiled at its first draw and `pipe_get` waited for it
  with no limit. Shibuya cutscene, empty Vulkan and Mesa caches: one frame of 8.4 / 9.4 s (vertex `c1ea34cfa9121fda`,
  fragment `23e8b1d266b98373`, depth only), 3 s paid back, 97.2 / 98.2 s instead of 91.75 s. Key 0 holds 9 ms, key 4
  8,243 ms. `job_prep` now also makes key 4 for the 657 vertex stages with `dep & 4`: no such frame, 91.78 / 91.77 s,
  holds 0.22 / 0.17 s (8.8 / 9.8 s before), preparation 66-72 s (56 s before), 7 % more cache, a normal restart 91.76 s.
  The marker is `prepared_v13_int2`: existing players prepare once more. RX 9070 XT, RADV, muted, one cutscene. A stall of about
  2.3 s once a run, outside the cutscene, is not a pipeline wait and not explained yet.
- **What the sound does, measured (2026-10-30, #47)**: a reporter found v0.4.2 worse, the sound following the picture (after a
  rebuild they no longer could; in their clip a 333 ms freeze of the picture does not stop the sound). Mixer
  output captured whole (`WT_WAV` with a longer limit) against a run without stalls, Shibuya cutscene at 30, 300 ms stalls:
  no gaps and no change of speed in any run, every offset a whole number of Wwise's 10.67 ms ticks. With the old fixed step
  the sound stays on real time for 75 s while the picture falls up to 5 s behind, then the timeline starts the next stream
  about 4.8 s late, and about 6 s late after that. So long streams run on real time, but the timeline starts them, and it starts its
  other sounds too; the catch-up is right, a racing timeline takes those along. The step at clock+0xe0 is not a playback speed: the game's
  sound code reads it only for delayed stops, one listener fade and a stage parameter.
  `scene_step` (`runtime/scene_step.h`) replaces the 2.0 burst and the frame-by-frame measured step: even on time, up to one
  even step stays owed, past that an eighth of the rest a frame. No stalls at 30: 98.7 % of frames take exactly 1.0, the
  longest step 1.02, 91.98 s. 80 ms stall every 30 frames: longest step 2.0 -> 1.31, frames at 1.5 or more 168 -> 0, length
  92.31 s -> 92.35 s, later streams about 40-60 ms later than v0.4.2. 300 ms stalls: 92.39 s at 30, 92.01 s at 60.
  Linux, not by ear, not run on Windows; reporters' Windows logs show the output at real time, dips only at silent loads and pauses.

## Resolution scale (2026-10-25)

`resolution_scale` (graphics.ini; `WT_VK_SCALE` wins; 0.25 .. 3.0, Vulkan) now scales B3's picture. The scale is relative
to B3's window texture, 1600x900: 1.2 = 1920x1080, 1.6 = 2560x1440, 2.4 = 3840x2160 (3.0 = 4800x2700). The picture goes to
the window at the window's size (graphics.ini `width` / `height`, `WT_WINDOW=<w>x<h>`; above twice the window it is
halved in 2:1 steps first).
- **What was missing**: the screen class (the images made at the scale) took only 1600x900 and its halves. B3 draws its
  scene into 1600x896 targets (1440x816 when its dynamic resolution steps down; depth-stencil, R11G11B10F, R32F, RG8) with
  chains of halves to 45x25 and some other 16:9 targets (1280x720, 1120x628, 960x540 ...): only 13 images were scaled.
  Now any target of the window's shape (within 1.5 %), 40 x 22 or larger, that is not an uploaded texture: 86-117 a run.
  Shadow maps (1024 / 2048 square, a 2048 depth array) and other odd sizes stay as they are.
- **Storage images**: fragment programs #1693 and #5548 write 800x448 / 720x408 / 512x288 targets with SUST at
  gl_FragCoord in the game's pixels; such an image is made again at the game's size the first time it is bound as a storage
  image and kept there (`g_rs_keep`; the shaders that sample it use normalised coordinates). So are the depth levels below it
  (`rs_pyramid.h`, "Depth pyramid at a scale"): 8-20 a run in all.
- **Compute**: B3's compute dispatches touch no scaled image (one 64x64 storage image; `WT_VK_RTLOG=1` lists the render
  targets, every stage's storage images and any scaled image a compute stage samples), so their sizes need no change.
  Viewports, scissors, clears, copies, uploads, read-backs, `gl_FragCoord` and integer texel fetches in fragment stages
  were converted already (track O).
- **Measured** (Shibuya benchmark, 330 s, frames at 60 from 1500, window at the output size; screenshots of the scaled
  image itself with `WT_VK_SHOT_NATIVE=1`, `/tmp/shots/res<scale>/`, `/tmp/shots/hud_1x_vs_4k.png`):

  | scale | output | avg fps | 1 %-low | p99 | frames at 60 | scaled images |
  |---|---|---|---|---|---|---|
  | 1.0 | 1600x900 | 59.9 | 51.7 | 19.3 ms | 98.0 % | - |
  | 1.2 | 1920x1080 | 59.9 | 49.3 | 20.3 ms | 97.6 % | 259 MB |
  | 1.6 | 2560x1440 | 59.8 | 47.9 | 20.9 ms | 97.2 % | 385 MB |
  | 2.4 | 3840x2160 | 59.6 | 47.5 | 21.1 ms | 96.0 % | 976 MB |

  The pictures: the scene, fog, effects, the HUD, subtitles, the title, the main menu, loading screens, a cutscene and the
  game-over screen drawn at the scale, nothing misplaced or cut. In 4K the 60 fps cutscene runs at 56.4 fps (p90 21 ms).
- **graphics.ini on Linux**: until this round the file was never read on Linux (the program's folder was cut at '\'
  only); now `config/graphics.ini` is (resolution_scale and cutscene_fps from the file checked). The tracked file sets
  `anisotropic_filtering = 8` (from B2recomp), which now applies on Linux too; its `resolution_scale` was 2.0 (B2's
  2560x1440; 3200x1800 for B3) and is back to 1.0. `controllers.ini` (nnpad_sdl.c) had the same cut: fixed in the keyboard round below.
- **The clouds of erasure** (the Homunculi's smoke, Shibuya; blurry at 4K in the user's play): tessellated patches drawn
  into fixed 520x360 targets (two RGBA16F + D16 and a 3-layer RGBA16F array; then a full-screen composite). 520x360 is
  not of the window's shape: named in `rs_extra_class`, scaled with the others (1248x864 at 2.4). Crops at 4K
  (`/tmp/shots/smoke_before_after_2700.png`): the blocky, dotted cloud edges against geometry are gone, the composite
  stays aligned. `WT_VK_CLOUD_SCALE=<cap>` limits their scale for a weak GPU (default: the full scale; 4K A/B at equal
  load, 1.0 against 2.4: 78-81 % against 75-77 % of frames at 60). Their fragment stage was the cost: 30x cheaper since
  issue 107 ("The clouds of erasure and the dispatcher").
- **Issue 207, the clouds up close** (2026-11-14). Two things. (1) Dark slivers all over the cloud at any scale: the
  evaluation stages of its tessellated draws (#5324, #5352) take their noise coordinates through SHFL from "the first
  lane of the group" (on Maxwell a vertex is a group of its own), which ran as a subgroup shuffle between other
  vertices, so the patches were displaced apart. Tessellation stages now translate as one lane on every GPU
  (`vk_lone_lane`, the path made for Metal). (2) Blocks around the player standing before a cloud: the cut-out is made in
  the cloud pass, 2.8 scene pixels a texel. At a scale of 1.0 or more (not at exactly 1.0, where nothing is scaled) the
  520x360 class is now drawn in the scene's pixels (`rs_extra_scale`, 1440 / 520 times the scale; 7.7 times the pixels of
  the pass, 604 MB of scaled images against 403 MB at 1.6). Tested on RADV at 1.6 as patches on the v0.9.3 tree; not on
  NVIDIA, Windows, Metal, or with FSR.
- **Issue 478, the blocks were back in v1.6.0** (2026-12-28). Two things came with the move to Affogato. (1) Its translator ties
  gl_FragCoord to the 2 x 2 quad in a stage that shuffles from a fixed lane (Hotel Luigi's point lights need that), and the
  clouds' stages do, for their texture gradients: at a scale they read the scene's depth in blocks of 2 x 2 texels of the 520x360
  grid (9.8 pixels wide at 1.6). `GAME_PIXEL_FRAGCOORD` (game_fx.h) turns it off here; players at a scale prepare shaders once
  more. (2) The 1440 / 520 factor of issue 207 was left behind: `GAME_RS_EXTRA_FACTOR` (project.h). Both hooks are in Affogato
  v0.13.6. Reproduced and checked on RADV at 1.6 with the reporter's save (Phenomenal Remnant 1, camera turned
  around), next to a v1.5.0 build; 0.8 and 2.4 looked at with the fix only. At 1.0 nothing changes. Not run on NVIDIA or Windows.
- **Issue 259, the cloud sea of Chapter 6's boss at a scale** (2026-11-19). That fight (`p2c0_Boss_battle_game`, Verse 11)
  draws its clouds into 800x420 targets, not 520x360: not in `rs_extra_class`, so never scaled. The sky's draws (fs #2607,
  #2623, #5757, #6141, #5577) read the 800x420x3 array at gl_FragCoord / the scene's size and also sample a small texture
  (a 32x32 cube, 16x16, 4x4), so the dither's own-pixels rule (`g_fs_small` without `g_fs_screen`) gave them the image's
  pixels: the clouds were magnified by the scale and cut off at 1 / scale of the picture, streaks beyond. A colour array
  the game has drawn into (`VTex.drawn`) now counts as a screen image in that rule. Reproduced and checked on RADV at 1.2
  and 1.6; the 800x420 pass itself still draws at the game's size at any scale (the console's sharpness).
- **Issue 423, final-battle cutscene (`ev6102`) radial blur and effects at a scale** (2026-12-15). In `ev6102` (Chapter 14,
  after defeating the final boss), screen-space radial-blur and distortion draws (fs #5577, #5624) run in the 1280x717
  scaled pass and compute UVs from `gl_FragCoord * mx_fcs`, sampling an unscaled 533x448 2D colour target (`target == 1`)
  and a 4x4x4 dummy cloud array at unit 8. Because `fs_scr` only checked `VTex.drawn && target == 4` and `fs_sml` matched any
  `<= 64x64` texture on any unit, those draws hit the dither own-pixels rule (`mx_fcs = 1`), shrinking the effect to
  `1 / scale` of the frame: a smaller duplicate of the Umbran Watch burst and clamp-to-edge streaks across the right/bottom
  37.5 % of the frame at scale 1.6 (QHD). Now any drawn colour target above 64x64 counts in `fs_scr`, and `g_fs_small` only
  fires for the 64x64 2D dither pattern on unit 14 (matching `fsr_dither_view`). Reproduced and verified before/after on RADV
  at scale 1.6 (`ev6102`, `WT_VK_TEXMEMO=2`, 0 mismatches, genuine unit-14 dither draws unchanged). Not run on NVIDIA or
  Windows.
- **Measurements later on 2026-10-25 were taken with other programs loading the machine** (a game in Java at about two
  cores and the GPU, two long-running emulator processes): 4K runs then gave 75-81 % of frames at 60 whatever the setting
  (the 96 % above was an idle machine). Only A/B runs interleaved under the same load are compared.
- **First run at a scale other than 1.0**: the fragment stages are another translation (one for every scale, keyed
  `rs1`); B3 has no start-up shader preparation (no shader containers), so the first such run translated 3,755 of them
  behind held loading screens: 110.7 s of holds, once per GPU and driver. Later runs at 1.2, 1.6 and 2.4: none.

## Resolution scale, live (2026-11-01)

`resolution_scale` no longer needs a restart: a change in the PC settings panel applies when the panel closes (stepping past
3.0 on the way to another value must not make its images), one in the game's Options rows at once.
- **Images** (`rs_apply`, a job of the render thread): every target of the screen class gets an image of the new size with
  the old texels blitted over, level by level. The contents have to survive: the game does not draw every target again, a
  paused scene is a picture it drew once. `R.col` and `R.depth` name textures, so the next pass takes the new images, in the
  middle of a frame too. Multisampled images and formats that cannot be blitted stay cleared until the game draws them.
- **Stages**: one translation serves every scale other than 1.0, so only a change that leaves or reaches 1.0 changes the
  fragment stages. `SSrc.rs` keeps the class a stage was asked for (a worker may build it after the change) and `g_rs_flips`
  sends each program's fragment stage through `vstage_get`'s lookup once. The two translations stay side by side: going back costs a
  table lookup. 1.0 itself is the translation it always was, so no cache is made again by this change.
- **Measured** (Linux, RX 9070 XT, Shibuya fight, hidden window, another session's two game runs on the same PC): 82-133 images
  in 2-31 ms; 1.0 -> 1.6 -> 3.0 -> 2.0 -> 1.6 -> 3.0 in the fight and through the pause menu, each size confirmed in native
  screenshots (`WT_VK_SHOT_NATIVE=1`, 1200x675 to 4800x2700), 0 Vulkan call failures. The first change away from 1.0 with
  the `rs1` stages already on disk: frames of 114-213 ms for about 8 s, no longer stop.
  With `WT_VK_VALIDATE=1`, 1.0 -> 1.2 -> 2.4 -> 0.8 -> 1.0 from the panel gave no message but the 10 unused-output warnings
  an equal run has without a change.
- **Not measured**: that first change on a PC whose cache has no `rs1` stages (the game translates what each draw needs, held,
  on the render thread; 3,755 stages took 110.7 s over a whole first run). Windows, and a change from the Options rows (their
  job post was seen working for vsync, not for the scale).
- **Regression, fixed after v0.5.2**: `SSrc.rs` was set only in `ssrc_of`, so the preparation's two readers (`cont_stage`, the
  store's walk) made the 1.0 translation of every fragment stage at any other scale, and the game translated all of them
  again behind held loading screens: a row of short bars after the first-run screen. They set it now, and the marker of a
  scaled run is `_s2_`, so a PC prepared by v0.5.1 or v0.5.2 at a scale prepares once more; 1.0 keeps its marker. Cold first
  start to the title, scale 2.4, RX 9070 XT, hidden window: 602 holds, 46.9 s and 41 bars before; 5 holds, 32 ms and no bar
  after, second start no translation. Title pictures aligned by scene differ only in their random particles.

## Depth pyramid at a scale (issue 93, 2026-11-01)

Black triangles and cut-out steps along the outlines of characters at any `resolution_scale` above 1.0, worst when the game's
dynamic resolution steps down, with colours that stop on a grid of 16 game pixels. The game builds a min/max depth pyramid:
fs5548 stores the 1/2 level, fs5550 halves it to 1/4 and 1/8, and fs2263, in a pass with no attachments, tests lights against
the depth range of each 16-pixel tile and stores the tile's light mask, read by the materials. fs5548's image was already kept
at the game's size (a storage image), but 1/4 and 1/8 were scaled and fs2263 still takes 2x2 texels per tile: 17 % of the tile
at 2.4. An edge outside those texels is left out of the tile's range, so the tile loses its lights.
- **Fix**: the colour target of a draw from a kept image stays at the game's size when it is the next level (`rs_keep_level`,
  the rule in `rs_pyramid.h`, `tests/rs_pyramid_test.c`). Dropped before the draw fills it, so no frame reads an empty level.
  `rs_apply` leaves kept images alone, so a live change needs nothing more.
- **Measured** (Linux, RX 9070 XT, the reporter's save, Chapter 1's intro, dynamic resolution forced down by test timestamps):
  with the fix off "Why do you know our names?" and "And if they can pull it off" show the steps and
  triangles of the reporter's Windows screenshots on the same outlines; with it on, not on the frames compared. Only fs5550 is
  caught, at every dynamic size, in the intro and a chapter of play (an earlier form of the rule also caught fs1727, a radial
  mask, which reads the 1/2 level through a UV: such a stage has inputs, fs5550 has none). 2.4 forced and nothing forced, and a
  live 1.0 -> 2.4 -> 1.0 -> 2.4 under validation: 0 Vulkan call failures, no VUID. 0.8 ran on the earlier form only.
- **Left as they are**: dark marks of a game pixel or two on the same outlines. They are there at 1.0 too, and with fs5548
  reading the whole of its footprint at 2.4 (fs5548 still takes 2x2 texels of the scaled depth).
- **Not measured**: NVIDIA and Windows, where it was reported. The square steps in the title's colours (issues 66, 89) fit this
  grid, but that frame did not come up here (the title's scenes are random), so the fix is untested on them.

## Stores below a scale of 1.0 (issue 147, 2026-11-05)

Below 1.0 the scene is drawn at `resolution_scale` itself (the never-below-1.0 rule covers only FSR's ratio). fs5548 (the 1/2
min/max depth level) and fs1693 (a half-size colour) store into images kept at the game's size, at the game pixel their
fragment rounds to, when that pixel's x and y are even: on a raster smaller than the game's, whole columns and rows are never
stored. At 0.8, every fifth one: a fixed grid of zeros (the image's clear), so 64 % of the 1/4 level had a minimum of 0.
- **Fix** (`rs_store_low`, `nvn_vk_draw.c`): such a draw (a fragment stage with images and no buffer writes, in a scaled pass
  below 1.0) runs once more in a pass without attachments as large as its viewport, in the game's pixels (mx_fcs 1), so every
  texel gets its store and the stage's quad is the game's 2x2. Its colour outputs go nowhere (the first draw wrote them); a
  sample counter is paused for it. `WT_VK_STOREFULL=0` turns it off.
- **Measured** (Linux, RX 9070 XT, 0.8): the 1/4 level of the title's frame 1500 has no zero minimum and a median min/max
  spread of 0, as at 1.0 (off: 64 % zeros, median spread 1.0). The Chapter Select glove, matched by pose to a 1.0 run frame by
  frame: mean error 2.19 off, 1.36 on, better in all 11 frames compared. 0 Vulkan call failures, the same three validation
  warnings as without it (unused fragment outputs), no holds. Cost: 0.15-0.33 ms of GPU a frame at the title (two passes of
  the game's size and their barriers), only below 1.0.
- **Not shown**: the reporter's squares on shadows and water (RX 560, RADV) did not come up here; a fight gives no same-pose
  pair. Not run on Windows.

## Mist and fog walls at a scale (issue 126, 2026-11-12)

Blocky dots and steps in the fog walls and the mist at 2160p, much less at 900p. Two things, both the game's own look drawn
in the game's pixels while the rest of the picture is finer:
- **The fog wall's dither.** Its fragment stages (fs6354, fs6384) fade through the 64 x 64 pattern,
  `texelFetch(t14, uint(gl_FragCoord) & 63)`, and also read the mist's layers (520x360x3, a scaled image), so the own-pixels
  rule of `resolve_sampler` left them at the game's pixels: dots of one game pixel on a grid of two, 2.8 and 5.6 pixels of a
  2160p picture at the lower dynamic size (period measured: 5.626). **Fix** (`mx_translate.c`, the scaled translation's
  `mx_tf`): a fetch from an image of the game's own size, a power of two, at exactly the game's pixel position masked by that
  size takes the image's pixel. The scaled fragment stages are another text: key `rs3`, marker `_s4_`, so a PC at a scale or
  another aspect ratio prepares once more (165 s here, 14 workers); 1.0 keeps its cache.
- **The mist's cut-out.** Its patches (fs3856, fs3857, fs5332 ...) multiply their alpha by a fade against the minimum of
  fs5548's half-size depth, kept at the game's size: steps of 2 game pixels. **Fix** (`g_rs_fine_*`, `nvn_vk_draw.c`): in a
  pass of the 520x360 class those reads get fs5548's colour target (the same linear depth for every pixel of the scaled scene)
  through a sampler that returns the minimum of its 2x2 texels; a plain linear read lets the depth of a dithered object
  through as a grid. Needs samplerFilterMinmax and the format's support, else the game's image. `WT_VK_MISTDEPTH=0` off,
  `=alt` on in odd frames.
- **Measured** (Linux, RX 9070 XT, 2.4, the Shibuya fight by `WT_PRESS=Z,30,3`): the mist layer of two consecutive frames
  (`WT_VK_MISTDEPTH=alt`, `WT_VK_DUMPTEX`), off and on: the cut-out's steps are gone; the fog wall's fade in the same fight
  frame before and after: a stipple of the picture's pixels. 0 Vulkan call failures; under validation only the 10
  unused-output warnings. 1.0: no preparation, neither path runs.
- **Not done**: the Chapter 1 wave of the report was not reached; no Windows, NVIDIA or Intel run; FSR and other aspect
  ratios not run with it. fs5548 still takes 2x2 texels of the scaled depth for each kept texel (the light tiles and the fog
  march read that). A scene copy of a third by a half (453x384) stays at the game's size.

## Ambient occlusion (2026-12-24; issue 348; from Moon River #90; off by default)

`ambient_occlusion = on` (graphics.ini, the F1 panel, the launcher; `WT_AO` = 0 | 1 | show | alt wins; Vulkan): the game
draws no ambient occlusion (shader.dat holds an SAO chain main never names), so this is Moon River's pass
(`runtime/nvn_vk_ao.c`): GTAO at half size from the scene's depth, two depth-aware blurs, and a depth-matched upsample
multiplied into the opaque scene's HDR colour right before the one full-screen `FilterShaderResolveWithHalf.pso` draw
(`stage_fx` FX_RESOLVE), so under the fog and never on transparents or the HUD. `ambient_occlusion_strength` (75 %) and
`ambient_occlusion_radius` (1 m) apply live.
- **Different from Moon River**: the scene here is linear HDR (B10G11R11) before exposure, so the pass writes it as an
  `r11f_g11f_b10f` storage image (needs `shaderStorageImageExtendedFormats`; without it one log line and no AO) and the
  curve is `pow(vis, 3.3)`, Moon River's 1.5 on a gamma picture. The noise form runs only with a temporal upscaler
  (`fsr_temporal()`), not with FSR 1.
- **Run** (Linux, RX 9070 XT, RADV, hidden runs through a save: the Chapter 11 cutscene and Verse 11 ride): AO in every
  scene frame, 0 skipped; off / on pairs and the `show` view clean, no halos; compute in all 0.25 ms a frame at 900p,
  1.41 ms at 2160p; validation layer: the same 4 known `ShaderOutputNotConsumed` warnings with AO on and off; runs with
  FSR 3 Quality and FSR 1 Quality without errors.
- **Not run**: Windows, NVIDIA, Intel, Steam Deck, macOS, Android; an on-foot fight; DLSS / FSR 4 / XeSS; the picture book
  (other shaders: no resolve draw, so no AO). On in the High and Ultra graphics presets (as Moon River), off in Low and Medium; no row in the game's own Options screen.

## Level of detail (2026-10-25)

- **`texture_lod_bias`** (graphics.ini; `WT_TEXTURE_LOD_BIAS`; -3 .. 3, default 0 = the game's own): added to the mip
  level of every sampler that uses mip maps (clamped to the device's limit). At -1 the same view is sharper (high-frequency
  energy: near street 113 -> 153, far street 273 -> 292, distant buildings 292 -> 340); no measurable cost (4K A/B:
  77-80 % against 77-79 % of frames at 60).
- **`model_lod`** (graphics.ini, PC settings and the Options screen, "Model detail"; `WT_MODEL_LOD`; game | highest, default game; issue 86):
  `7100bd563c` is the model level selector (its one caller `7100bd5b3c` runs the cross-fade): it writes the level to `*x1`,
  -2 none, -1 hidden, 0 finest, and past the last distance it gives -1. The Switch "Increased LOD" mod (`mov w8, #0` at
  `7100bd5b2c`) was the lead. `h_model_lod` (game_shim_eh.c) has the same effect after the call, keeping the distance cut
  of meshes with one level. Same scripted route, gameplay frames 3800-8000, RX 9070 XT: 0.92 million indices a frame become
  3.42 (3.7x), 1165 draws become 1608. 60 fps frames, scale 2.4, the clean pair of two: 16.68 -> 16.71 ms mean, p99 21.4 ->
  19.8, GPU 3.57 -> 3.77 ms a frame; scale 1.0: 16.97 -> 16.91 ms, GPU 1.37 -> 1.50. Some runs of either setting have slow
  stretches (a first run read 25.7 ms, a repeat did not): compare per-frame data over repeats, never one run. One or two
  levels finer than the game gave 1.55 / 1.90 million indices and no frame time worth trading for; no weak GPU was tried.
  Cutscenes (issue 443): 145 of the 489 `.wmb` models in the pl, em, um and wp archives have a sixth level, `LODE` (level 5,
  `*(x0 + 0x1c)` for the selector), finer than LOD0, which the game picks in cutscenes for the meshes that have it.
  Up to v1.1.0 Highest forced LOD0 there, so Color My World looked coarser than on "Game". Highest now draws LODE
  everywhere it can be drawn, gameplay too. 79 of those models keep LODE's geometry in an event file (`.wme`, 0.1 to 33 MB),
  and the LODE bit in the mesh flags is clear while that is not loaded. The game loads it when an instance's flags ask
  (`0x610001` in the job at resource + 256; bit 0 is the pause menu and photo mode) and drops it 3 frames after the last one
  did. On Highest every drawn instance asks (`h_model_frame`, `h_event_model`), as long as 16 MB of the 56 MB event heap stay
  free for the cutscenes; without that room the model stays at LOD0. Shibuya street, two runs each, RX 9070 XT: 2.31 ->
  2.90 million indices in one frame, GPU 1.29 -> 1.29 ms a frame (median); no weak GPU and no large boss was tried.
  A level is picked for the whole model, and LODE can lack a mesh that is only used in play: Luka's `GameCoat` (`pl2000`) is
  one triangle there, so he had no coat on Highest (issue 476, v1.6.0 and v1.6.1). A model whose LODE has under half of
  LOD0's indices for some mesh now stays at LOD0 unless the game itself picks LODE (`model_lode.h`): `pl2000`, `pl3000`
  (Jeanne) and `em2200` of the 167 models with LODE. Seen with `spawn pl2000` in Shibuya, not in Chapter 5.
  Highest also keeps the white puff under the flower groups drawn (issue 223, found by ekius42): it is its own model,
  `It0003_ground` (object `0xeef00`), hidden below a screen size of 0.05, the default `710082064c` stores when the object
  is set up; `lod_cut` (game_shim_eh.c) stores 1e-6 for that object instead. Objects already set up keep their cutoff
  when the setting changes mid-game. Not seen in the game yet.
- **`film_grain`** (graphics.ini, PC settings and the Options screen; on | off; issue 86). The grain is `m_GrainIntensity`,
  struct offset 0x1fc, `c4[13]` in the four `filtershadertonemap*` stages (the "No Film Grain" mod clears that field's
  registration, in the two tables of `0x7102632810` and `0x71026329d0`); stages are told by a hash of their code because
  12.9898 is also in glass, fog and sky. The game sets it per scene: 0 in Chapter 2 gameplay, 0.078-0.2 on frames 575-1248,
  0.5 on the opening book (2218-2423 of the test route). There the noise floor is 0.633 with grain, 0.180 without.
- **`effects`** (graphics.ini, PC settings and the launcher, "Effects"; `WT_EFFECTS`; game | reduced, default game; issue 434):
  every effect start passes through `0x7100b90780` (with `{kind, object}` at `x0`; returning `0` means no such effect, which
  callers accept). `h_effect_play` (`runtime/game_shim_eh.c`, live via `game_effects`) with `reduced` refuses owner
  categories `pl` (bit 1) and `wp` (bit 3), mask `0xa` (~70 % of starts in a scripted training-room fight: player limb and
  weapon trails, sparkles, shards) while keeping enemy attack tells (`em`), common hit flashes, blood and bullet tracers
  (kind 1). `WT_EFFECT_HIDE=<hex mask>` overrides the bitmask for testing. Earlier candidate `effect/Setting.bxm`
  `Lod0..Lod6` (copied into `*0x71024c2038 + 0x2830` at `7100ca88f4`, read by `7100ca1790`) only distance-checks ~2 % of
  effect parts in a fight.
- **Texture filtering fixed, every setting on the Options tab** (2026-11-10): anisotropic filtering is 16 and the mip bias -1
  for everyone (`gfx_options.c`; `profile = low` keeps the game's own, `WT_TEXTURE_LOD_BIAS` still wins); the two keys are
  read and ignored, and their rows are gone from the panel, the Options screen and the launcher. The Options screen's
  "PC Settings" tab (`docs/RE_NOTES.md` section 8, "The fifth tab") has every row of the panel but Controls: window size,
  FSR 3.1, picture fit, button prompts, Swap Confirm and face buttons are new there, and Internal Resolution has all 11
  sizes. Texts: `text_strings.rs`, with shorter second spellings where a language's file lacks letters (Xbox is "MS" in
  the Chinese and Korean files, which have no X). Checked on Linux in English only; the launcher was not rebuilt.
- **Options screen rows** (`runtime/options_row.c`, rows 34 and 35): Model Detail (Default / Highest) and Film Grain (ON /
  OFF, the game's own words), after Texture Detail; their text in `tools/wtbuild/src/text_strings.rs`.
  "Highest" is spelled with each file's glyphs: Highest (en, ja, ko), Maximal, Maximum, Massimo, Максимум, Ultra (es, zh-Hans,
  zh-Hant: no 'x', 最 or 高 there). Seen in 10 languages from the title and from the chapter menu: both rows change
  graphics.ini and apply at once; nothing overflows; the ko label and the ja Film Grain are English, as the other rows there.
- **Motion blur: no option.** `reconstructionblur`, its tile passes, `filtershadercameravelocity` and
  `modelshadervelocitymap` drew 0 times on that route (title, opening, Chapter 2 to the fight), so skipping the blur draw
  was never seen on a real frame. It needs a scene where the chain runs first.
- **Model LOD, earlier candidates (not the selector).** Candidates read and tested with a host override that scaled their values, measured by
  the indices a frame draws (`WT_VK_PRIMLOG`) on the same idle view:
  - `LodDistance0..3` / `UseLodDistance0..3` (reader `71007d3a5c`, pairs of float + flag): the values seen are 0, -1, 0.5,
    0.25, 5 / 15, 10.8 / 26, and every Use flag is 0: an effect system's settings, not models;
  - `Lod { Lod0..Lod6 }` beside `Deletable { max, extend, vanishTime }` (reader `7100646060`, seven floats at
    +0xc0c..+0xc24 of one object): read once from `effect/Setting.bxm`, 0 10 20 30 50 80 100, and copied to the GAME effect
    manager (`*0x71024c2038 + 0x2830`). Scaled by 0.2 and 3: 1.01 / 1.04 million indices a frame against 1.02-1.07 million
    at 1 (two runs): no effect on models, and in a fight it distance-checks only ~2 % of effect parts;
  - `LOD0..LOD7` names (`71007f44ac`): an enum parser of level names (models' LOD groups or settings), reached through a
    function pointer.
  The temporary overrides were removed.

## FSR 3.1 as anti-aliasing (issues 118, 119; 2026-11-03; experimental)

`upscaler = fsr3` (graphics.ini, PC settings "Anti-aliasing", the launcher; `WT_UPSCALER` wins; off by default): AMD FSR
3.1.4 at the internal resolution (render size = output size, AMD's "native AA"), with no AMD binary: the upscaler's GLSL
from the FidelityFX SDK v1.1.4 (MIT, `runtime/third_party/fsr3`, 27 files) compiled by our glslang at first use (8 compute
pipelines, 0.5 s once, then the SPIR-V cache), and a host of our own (`runtime/nvn_vk_fsr.c`) that follows the SDK's
`ffx_fsr3upscaler.cpp` for constants, resources, clears and the order of the passes.
- **The engine draws no motion vectors.** Its motion-blur and velocity programs (`reconstructionblur` and its tile passes,
  `FilterShaderCameraVelocity`, `ZLinearCamVelocity`, `modelshadervelocitymap(scr)`, `VelocityMap_*`, `CnsVelocity*`) are built at
  load (`f_71006a2408`, `f_71006a55b0`) but no code binds them for a draw: the one material lookup `f_7100d47e8c` is called with
  slot 3 (the velocity technique) NULL (`0x71007f5058`), the per-type binder `f_7100d5740c` is reachable only from technique
  objects no list holds, and pass 0x49 is begun and cleared to zero velocity every frame with no draw. No pipeline with any of
  these stages was ever made in five caches. So there is no flag to turn on; the inputs are made here.
- **Jitter**: `h_cam_upload` (game_shim_eh.c; the direct call at `0x7100cbb4d4` to the camera upload `f_7100cb9440`). The
  scene binds the record `*(*(0x710249d0d8) + 0x16d0)` of the pool `*(0x71024ac350)` (`0x71006888dc`); while the runtime runs FSR
  (`game_fsr_w` / `_h`, the scene image's size) that record is uploaded every frame with its projection (+0x40) and view-
  projection (+0x80) shifted by FSR's Halton(2,3) step (8 phases at 1:1), then both and the copies made from them (+0x1b0, when
  +0x400 is set) are put back. Shadows (c8), the full-screen filters (c4) and the HUD (its own cameras) do not read that buffer.
- **Motion vectors**: one compute pass at the scene's size from its depth (D24S8, 0 near, 1 far) and this and the last
  frame's view-projection without jitter, both read from c3 of the scene's draws (rows 32..47; the jitter back from [0][2] and
  [1][2], which are 0 in the game's projection). Everything that moves on its own gets the camera's motion only.
- **Where**: on the scene's HDR colour (R11G11B10F) after the transparents, at the first bloom downsample of the frame that
  reads it (`stage_fx` FX_DOWN: `filterdownsample.pso`, `filterbloomwithdownsample.pso` of shader.dat; the tonemaps as a
  fallback); the result is copied back, so bloom, exposure, the tonemap, the grain, FXAA and the HUD run as before. FSR's
  auto-exposure; no reactive or transparency mask; no sharpening.
- **Measured** (Linux, RX 9070 XT, RADV, the issue-72 save: Chapter 2's start, its cutscene, the track fight; hidden window):
  at 1.0 the first run happens before a bloom downsample, the jitter follows the sequence, 1800 frames had 11 history
  resets (dynamic-resolution level changes and guessed camera cuts). Rails, the platform edge and the canopy lose their steps
  and crawl (`~/.cache/wt-118/impl/cmp`); the gravel is a little softer. At 2.4 (the fight at 3456x1958, the game's 1440x816
  level) FSR and its copy take 1.59 ms of GPU a frame (`WT_VK_PASSTIME`): 6.12 against 4.69 ms in marked segments over 9,914
  fight frames; frame times equal (21.8 ms mean over the route, which waits on the CPU). Validation layer: no message of ours.
- **The dither (step 2)**: fading objects (LOD cross-fades, objects near the camera) discard in their depth pre-pass (ZMap_*,
  492 stages) against a 64 x 64 RGBA8 pattern at the pixel, `texelFetch(t14, uint(gl_FragCoord) & 63)`, threshold
  R * c7[4] + G * c7[5]. The game's pattern (read back): R 1 .. 254 in 2 x 2 blocks, none in 96 .. 127, G = 255 - R exactly,
  so the two meshes of a cross-fade (weights (1, 0) and (0, 1), alphas a and 1 - a) cover each pixel once; nothing in it changes
  from frame to frame (the weights alternate per object, not per frame). While FSR runs, every draw into a scene depth that
  samples that texture at unit 14 gets one of 13 phases of it (`runtime/fsr_dither.h`, `tests/fsr_dither_test.c`): phase p gives
  each texel the thresholds of the texel p * 4096 / 13 places further in the order of R (ranks, not values, because of the
  uneven histogram), so every frame is a permutation of the game's own values and covers exactly what the game's pattern covers;
  over frames (order 8 * frame mod 13, about the golden ratio, coprime with the 8 steps of the jitter) a pixel is drawn in that
  same share, within a frame over any 3 frames in a row on the game's real pattern, and FSR's history averages it. The texture
  is learnt from a depth-only draw into the scene's depth, read back once (one GPU wait) and used only if it is that kind of
  pattern (unit 14 is an ordinary material texture in about 1,500 other stages; the effects read another 64 x 64 texture there
  by screen position, left alone). Shadow casters keep the game's pattern. Measured on a billboard during a cross-fade of the
  route's cutscene (frame 3702, every pattern draw forced to discard where R > 0.5 by a test switch, since removed): relative
  hole energy 0.76-0.93 before FSR; after FSR 0.13 with the phases against 0.37 with the game's fixed pattern (which the jitter
  only blurs: 0.30, 0.23 the next two frames). The route's fades last about 10 frames; a long fade near the camera (the
  reporter's case) was not on it. `WT_FSR_DITHER=0` (TEST): the game's pattern with FSR; `=alt`: fixed in every other 30 frames.
- **Not done**: Bayonetta's whipping hair and fast limbs smear a little (camera vectors only; per-object vectors would need the
  game's velocity vertex stage, `modelshadervelocitymap.vso`, drawn again, or a previous-position output in the translator).
  Each change of the game's dynamic-resolution level (8 sets, 1600x896 .. 640x360;
  10 in 3.5 minutes of the route, mostly around the cutscene) makes the scene-size images again and resets the history; making
  every report of a frame carry one timestamp did not stop them (the level is not timed: `0x71006d3bb4` picks the set from
  numbers the scene sets), so it was taken out. The game is now held at its top level for every player (`h_res_select`,
  `game_shim_eh.c`; `WT_RES_HOLD=0` gives the game's own levels, TEST): DLAA fails on a scene smaller than its output
  (NGX 0xbad00005, issue 245), and a level change resets the upscaler's history. Since issue 245 the upscaler's output keeps the largest size seen (while the picture's scale and shape stay), so
  the output-size images, DLSS's feature and FSR 4's context survive a level: below the top level the upscaler writes the top
  level's size and one linear blit (`FI_LVL`) reduces the finished picture to the level's, which is what the bloom and the
  tonemap read, at the size they always had. Before, an RTX 3070 with DLAA had a long frame at each of 344 levels in 28
  minutes. `WT_FSR_FIXOUT=0`: the output follows the level, as before; `=125` (TEST): an output of 125 % of the level's;
  `=1125` (TEST): that in every other 120 frames. Run on RADV only (FSR 3.1 native and quality, validation clean, one real
  level change and the test switch); the DLSS and FSR 4 side is not run. Upscaling: the next section. Not run on the Deck, Android or Intel.
- **NVIDIA (issue 140, 2026-11-05)**: on an RTX 4090 (Windows, driver 621.14, Quality at 2.4, a fresh save's title screen)
  v0.8.0 lost the device (`vkQueueSubmit`: VK_ERROR_DEVICE_LOST, exit code 5) after about 1100 FSR frames, with no hang
  first. Not reproduced on the RX 9070 XT (RADV; core, sync and GPU-assisted validation clean over 18,000 FSR frames). The
  suspect: AMD's samplers `s_PointClamp` / `s_LinearClamp` (bindings 1000 / 1001) were immutable samplers in push layouts
  that were never pushed; the spec makes them undefined until pushed, RADV inlines them and the validation layer counts them
  as written. They are now plain sampler bindings pushed with every pass. Also: AMD's `ComputeMinimumDifference` read
  `fSamples[5]` of a 5-element array (clamped, no result changes); a lost device prints the driver's `VK_EXT_device_fault`
  report (`nvn_vk_fault:`), and `WT_VK_CHECKPOINTS=1` names FSR's pass. Not confirmed on NVIDIA yet.
- **FSR 4 and frame generation**: FSR 4 runs with the player's own DLLs, see "FSR 4 with the player's DLLs" below. FSR 4.1.2
  on Vulkan exists only as the SDK 2.4.0 signed Windows DLLs (2026-10-28; RX 6000 and newer); Adrenalin does not upgrade a
  Vulkan FSR 3.1, and the GPL code in runtime/ (ssbu-recomp, suyu) rules out shipping them. AMD's frame-generation swapchain
  wants four queues and its own present thread, against display.c's pacing: frame generation uses AMD's context without
  it, see "Frame generation with the player's DLLs" below.

## FSR 3.1 quality modes (issue 118, step 3; 2026-11-03; experimental)

`upscaler = fsr3_quality | fsr3_balanced | fsr3_performance | fsr3_ultra_performance` (graphics.ini; PC settings row "FSR
3.1": Off, Native AA, Quality, Balanced, Performance, Ultra Performance; the launcher; `WT_UPSCALER` wins): the scene is
drawn at the internal resolution divided by AMD's ratio (1.5, 1.7, 2.0, 3.0) and FSR 3.1 upscales it to the internal
resolution. `fsr3` stays native AA.
- **Two scales** (`runtime/nvn_vk_draw.c`): `rs_scale()` is the picture's (resolution_scale), `rs_render_scale()` the scene's,
  latched together with the mode, so a change applies through `rs_apply` (the row is A_SCALE: when the panel closes). The
  scene's scale never goes below 1.0: fs5548 and fs1693 store kept images at the game's pixels, and a raster smaller than the
  game's would leave texels out. So the modes do something only above 900p, and at 2.4 Ultra Performance (0.8) draws at 1.0.
  Below 1.0 the scene keeps the picture's scale. Images of the picture's scale (`VTex.post`): the window's size (window
  textures, UI captures, the movie's Y plane) and the tonemap's targets. All the others, the scene and its bloom chain, are at
  the scene's scale. `rs_size` gives both sizes. A pass with attachments of both classes is drawn in the area all of them hold
  and counted (`g_rs_twoscale`, printed at exit): none on the route.
- **FSR** (`runtime/nvn_vk_fsr.c`): render size = the scene colour's image, output size = that colour's game size at the
  picture's scale. The locks and the two histories are at the output's size (AMD's maxUpscaleSize). The accumulate pass is
  dispatched over the output, `downscaleFactor` = render / output, and the jitter has AMD's phase count, 8 * (output / render)^2
  rounded: 18 at Quality, 32 at Performance, 46 at Ultra Performance on its floor at 2.4 (`game_fsr_phases`, read by
  `h_cam_upload`). Jitter and motion vectors stay in render pixels.
- **The picture after FSR**: the first tonemap (FX_GRAIN) draw that samples the scene colour after FSR has its target made
  again at the picture's scale (`rs_promote`, before its pass; one per dynamic-resolution set, a list of 64). That draw reads
  FSR's output in place of the scene colour (`fsr_up_view`, next to the dither's view in `resolve_sampler`). In a frame
  without FSR it reads a linear enlargement of the scene colour (counted: "tonemaps without FSR"; 0 on the route). Bloom reads
  the scene colour at its own size with a 2 x 2 gather, so FSR's output is also blitted back into it, reduced linearly (one
  step, also above 2:1). The grain, FXAA, the HUD and the present run as before at the picture's scale.
- **Measured** (Linux, RX 9070 XT, RADV, the issue-72 route, resolution_scale 2.4, picture 3840x2150; GPU time per fight frame
  in marked segments, `WT_VK_PASSTIME`; about 8,100 fight frames each):

  | upscaler | scene (1600x896 level) | GPU ms per fight frame | FSR and its copy |
  | --- | --- | --- | --- |
  | off | 3840x2150 | 4.79 | |
  | fsr3 (native AA) | 3840x2150 | 6.70 | 1.64 |
  | fsr3_quality | 2560x1434 | 4.43 | 1.20 |
  | fsr3_performance | 1920x1075 | 3.66 | 1.07 |
  | fsr3_ultra_performance | 1600x896 (the floor) | 3.31 | 1.02 |

  At 1.0 with FSR off: 1.75. Frame times were the same in every mode (21.8 ms mean over the route: it waits on the CPU), so
  the gain is GPU headroom. Quality looks close to native AA on the route (`~/.cache/wt-118/impl/runs/s3f_*`); Performance and
  Ultra Performance soften the signs' small text. Validation layer: only the warning every run already had (a fragment output
  with no colour attachment). Changed in the panel while playing: Quality to Balanced (the scene's 1.600 to 1.412, 124 images
  made again in 10.2 ms; FSR made its resources again, the output kept its size), Quality to
  Native AA (1.600 to 2.400, 124 images in 7.7 ms) and Native AA to off (the scales unchanged: FSR stopped, no image made
  again).
- **Not done**: no negative mip bias for the smaller scene (AMD suggests log2(render / output) - 1; texture_lod_bias exists),
  no RCAS sharpening, no reactive mask. A device without what FSR needs (`fsr_unable`) keeps the picture's scale; a pipeline
  that fails at the first run applies the scales again (`rs_apply`; tried once with a forced failure: 30 images made again
  in 2.2 ms, the picture at its full size). Not run on Windows, the Deck, Android, NVIDIA
  or Intel.


## DLSS / DLAA with the player's DLL (2026-11-12; issue 190; NOT RUN on an NVIDIA GPU yet)

`upscaler = dlaa | dlss_quality | dlss_balanced | dlss_performance | dlss_ultra_performance` (graphics.ini, the PC settings
row "FSR 3.1 / DLSS / FSR 4"; `WT_UPSCALER` wins). `runtime/nvn_vk_dlss.c`.

- **Nothing of NVIDIA's is here or in a release**: no SDK header, no SDK library, no DLL. The player copies `nvngx_dlss.dll`
  from a game that has DLSS to the folder of `witch-time.exe` (or beside `witch-time-game.exe`). The calls go to the NGX
  runtime the NVIDIA driver installs (`_nvngx.dll` / `nvngx.dll` in System32, else the folder named by the registry value
  `HKLM\System\CurrentControlSet\Services\nvlddmkm\NGXCore\NGXPath`), by its exported names
  (`NVSDK_NGX_VULKAN_Init_ProjectID`, `GetCapabilityParameters`, `AllocateParameters`, `CreateFeature1`, `EvaluateFeature`,
  `ReleaseFeature`, `Shutdown1`), with declarations of our own. The parameter object is a C++ interface: its functions are
  called through the table in MSVC's order (each overload set reversed: `Set(void *)` is slot 0, `Set(int)` 3,
  `Set(unsigned)` 4, `Set(float)` 6, `Get(int *)` 11).
- **It takes FSR's place inside `fsr_run`**: the same scales as the FSR mode of the same rank (`fsr_ratio`), the same jitter,
  motion vectors (`FI_MV`, camera and objects), dither phases and output image (`FI_OUT`). Only FSR's seven passes after the
  motion vectors are left out. So where DLSS cannot run (not an NVIDIA GPU, no DLL, an old driver, a call that fails) FSR
  3.1 runs in the same frame and the log says why, once (`nvn_vk_dlss: DLSS is off, FSR 3.1 takes its place: ...`).
- **The device** gets `VK_NVX_binary_import` and `VK_NVX_image_view_handle` only on an NVIDIA GPU with the DLL in place, so
  nobody else's device changes. Putting the DLL there needs a restart.
- **Inputs**: HDR colour, depth 0 near, vectors at the scene's size without jitter in UV (scale = the scene's size), DLSS's
  own exposure, no sharpening. One feature per output size and mode, made for the largest scene size seen; a smaller scene
  goes in as the render subrect (issue 245). A replaced one is released four frames later.
- **Not known**: whether any of it works. Written on an AMD machine, compiled for Windows only against Wine's headers. The
  jitter's and the vectors' signs are FSR's (`WT_DLSS_JSIGN` bits 0 / 1 and `WT_DLSS_MVSIGN=1` flip them for a test build);
  the output in the scene's R11G11B10 format may be refused; whether DLAA takes a scene smaller than its output (a lower
  level of the game under a held output) is not known.
  Windows and Proton only; the in-game Options tab and the launcher do not list the values yet (they show "Custom").

## FSR 4 with the player's DLLs (2026-11-16; NOT RUN yet)

`upscaler = fsr4 | fsr4_quality | fsr4_balanced | fsr4_performance | fsr4_ultra_performance` (graphics.ini, the PC settings
row "FSR 3.1 / DLSS / FSR 4"; `WT_UPSCALER` wins). `runtime/nvn_vk_fsr4.c`, built like DLSS above.

- **Which DLLs**: `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll` of AMD's FSR SDK 2.4.0 or newer
  (`Kits/FidelityFX/signedbin` of the SDK on GitHub, or a Vulkan game that has FSR 4), both in the folder of
  `witch-time.exe` (or beside `witch-time-game.exe`). **Not `amdxcffx64.dll`**: that is the driver's DirectX 12 library
  ("DX12 AMD Driver Based FidelityFX Library", it takes D3D12 devices and resources), which a Vulkan renderer cannot call.
- **Nothing of AMD's binaries is here or in a release**: the DLLs' licence is binary-only, this program is GPL. The interface
  is AMD's own MIT headers, copied unchanged to `runtime/third_party/ffx_api` (`ffx_api.h`, `ffx_api_types.h`,
  `vk/ffx_api_vk.h`, `ffx_upscale.h`; SDK v2.4.0, commit `7539ae8`).
- **It takes FSR 3.1's place inside `fsr_run`**, as DLSS does: modes 11 .. 15 draw at the scale of the FSR 3.1 mode of the
  same rank (`fsr_ratio`), with the same jitter, motion vectors (`FI_MV`), dither phases and output image (`FI_OUT`). Where
  FSR 4 cannot run (not an AMD GPU, no DLLs, an old driver, a call that fails) FSR 3.1 runs in the same frame and the log
  says why, once (`nvn_vk_fsr4: FSR 4 is off, FSR 3.1 takes its place: ...`).
- **Whether FSR 4 can run is AMD's answer**: the version list is asked for this device (`ffxQueryDescGetVersions`), and the
  first version named 4.x is the one the context is made with (`ffxOverrideVersion`). AMD: Radeon RX 6000 or newer and
  Adrenalin 26.10.1 or newer. The log prints every version offered.
- **The device** gets `VK_KHR_cooperative_matrix`, `VK_EXT_shader_float8` and `VK_KHR_compute_shader_derivatives` (those
  the driver has) only on an AMD GPU with the loader DLL in place, so nobody else's device changes: AMD's sample turns them
  on for the FSR 4 models, and AMD's backend reads what the GPU can do, not what the device has on. The 1.1 - 1.3 features
  it also uses (16-bit floats, 8-bit integers, integer dot product, subgroup size control) are already on. Putting the DLLs
  there needs a restart.
- **One context for every size**: made with `FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION` for the largest sizes seen, so the game's
  resolution levels and a change of mode make no new one. A larger size or a change between HDR and SDR colour does; the
  replaced one is destroyed four frames later.
- **Inputs**: HDR colour, depth 0 near (D24S8 goes as AMD's helper sends it: R32_UINT with the depth and stencil usages),
  vectors at the scene's size without jitter in UV (scale = the scene's size), AMD's own exposure, no sharpening, the
  camera's near, far and angle back from FSR 3.1's constants.
- **Not known**: whether any of it works. Written on Linux, where AMD ships no FSR 4; the Windows block is compiled only
  against Wine's headers with a stub harness. Open: whether the signed DLL takes the scene's R11G11B10 output, whether its
  dispatch leaves our images in the layouts it found them in, the jitter's and vectors' signs (FSR 3.1's, which AMD's own
  port shares), and the cost of making the context (a stop at the first frame). The in-game Options tab does not
  list the values (it shows "Custom"), as with DLSS.

## Sharpness, the row "Upscaling", the launcher's fourth section (2026-11-16; issue 119; the pass NOT RUN in the game yet)

- **`sharpness = 0 .. 100`** (graphics.ini; the PC settings row "Sharpness" and the launcher: Off, 20 .. 100 %;
  `WT_SHARPNESS` wins; 0 by default; applies while the game runs). A compute pass of our own after the upscaler, FSR 3.1,
  DLSS or FSR 4 alike (`fsr_run` in `runtime/nvn_vk_fsr.c`, pass `P_SHARP`, `FI_OUT` to `FI_SHARP`): AMD's RCAS filter
  (FSR 1, MIT) without its noise term, on the HDR colour brought into 0 .. 1 by c / (1 + max(c)). The lobe's scale is
  FSR 2's, 2^(2s - 2). AMD's limiter lets a result reach 1.0, which is infinitely bright on the way back, so the peak here
  is about twice the brightest of the five texels. It needs an upscaler mode, as the pass lives in `fsr_run`; the bloom
  reads the sharpened picture too. One more image of the output's size while an upscaler is on.
- **Checked**: the GLSL through glslangValidator; the formula on 300,000 random crosses in Python (finite, between 0 and
  the peak, a flat area unchanged); `nvn_vk.c` compiles on Linux; `tests/pcmenu_selftest.c`. **Not run in the game**: no
  picture of it exists yet, and the validation layer has not seen the pass.
- **The row is "Upscaling"** in the PC panel and the launcher (it was "FSR 3.1 / DLSS / FSR 4" and "FSR 3.1"), and its
  FSR 3.1 values carry their name ("FSR 3 Quality"), as DLSS's and FSR 4's did.
- **The launcher** lists all 16 upscaler values (it showed `fsr4_balanced` as written in the file), and its settings have
  a fourth section, "Upscaling" (the upscaler, sharpness, the three frame generation rows): Graphics had 13 rows and the
  converted textures' row where 10 fit, so the last ones were under the window's edge and out of the mouse's reach.

## Frame generation with the player's DLLs (2026-11-16; issue 119; generators NOT RUN yet)

`frame_generation = off | on` and `frame_generator = fsr | dlss` (graphics.ini; the PC settings rows "Frame generation"
and "Frame generation: type", also in the launcher; `WT_FRAMEGEN = off | on | fsr | dlss | test` wins). Off keeps the
generator chosen. `runtime/nvn_vk_fg.c`; the present path is `vk_present2` in `runtime/nvn_vk_draw.c`.

- **What the window gets**: when the game finishes frame N, the picture between N-1 and N is presented where N was until
  now (at its tick), and N itself half a game frame later. `vk_present2` runs its swapchain part twice (the crop, the
  bars, the overlay, the PC menu and the HDR pass on both pictures); the real frame is kept in `g_pend[1]` and a timer
  thread (`fg_timer`) posts its present to the render thread (`nvn_vk_fg_flush_job`). The real frame is on screen half a
  frame later than without it.
- **It needs an upscaler mode** (any but off): the motion vectors, the jitter and the camera are `fsr_run`'s
  (`fg_scene`). A frame without a scene (menus, movies) is presented as before, with no generated picture.
- **It needs a display that takes two presents a game frame**: with a present mode that waits for the display (FIFO: AMD's
  Windows driver has no mailbox) on a display of 120 Hz and up, the game is released at half the refresh at most
  (`display_fg_cap`; frame_rate 144 on a 144 Hz display: 72 ticks a second, 144 pictures). The cap is never under 60, so
  frame_rate 60 does not change, and it is off while the generator chosen has turned itself off. A fixed-step scene's
  even step follows the capped tick (`game_pace_hz`), the display lock stays the one taken against frame_rate and the cap
  only raises its refreshes per tick. Under a 120 Hz display, with a measured refresh rate under twice the game's rate,
  nothing is generated and the log says so once (`nvn_vk_fg: no generated picture: ...`), as two presents would halve
  the game's speed there.
- **From Hotel Luigi #163** (both generators run there on an RTX 5070 Ti and an Intel Arc B390): the window texture is
  sRGB, which has no storage, so the pictures NGX writes from a compute pass are images of ours with UNORM storage views
  and the frame goes in as a copy. AMD's context is configured with `FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY`
  (without it the result was 3, as issue 119's testers logged); its picture comes out in linear values, so it writes into
  a UNORM image (`G.lin`) and a blit encodes it. AMD's descriptor pool (16000 sets, 8 million descriptors of each type) is
  asked for again with half as many after a driver refuses it. Logs: `WT_NGX_LOG=1 | 2` (NGX's own messages, verbose at
  2), `WT_FG_VERBOSE=1` (all of AMD's messages), `WT_FG_TRACE=1` (device functions AMD asks for and does not get).
- **fsr**: the player's `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_framegeneration_vk.dll` (AMD FSR SDK 2.4.0)
  beside `witch-time.exe`, through AMD's MIT headers (`runtime/third_party/ffx_api`, now with
  `framegeneration/include`). Only AMD's frame generation CONTEXT is used: configured each frame without a swapchain or
  callbacks, its prepare pass in `fsr_run` (depth, vectors, camera), its generation pass at the present into an image of
  ours. NOT AMD's frame-generation swapchain (four queues, a present thread of its own). Which version runs (3.1.6 on
  any GPU, or the 4.0 model on RX 9000) is the DLL's choice; the log prints it.
- **dlss**: the player's `nvngx_dlss.dll` and `nvngx_dlssg.dll`, through the driver's NGX runtime as DLSS above (feature
  11, the same parameter object). **A guess**: NVIDIA publishes this feature's interface only inside Streamline's closed
  plugin. The parameter names (`DLSSG.Backbuffer`, `DLSSG.Depth`, `DLSSG.MVecs`, `DLSSG.OutputInterpolated`,
  `DLSSG.CameraViewToClip`, `DLSSG.MvecScaleX` ...) are those the open project dlssg-to-fsr3 (GPL-3.0, Nukem9) reads in
  the place of NVIDIA's DLL; what else the real DLL wants (Reflex, more camera data) is not known. Any failed call
  turns it off with a log line; a fault inside NGX cannot be caught.
- **test** (`WT_FRAMEGEN=test`): the real frame is copied and shown twice, on every frame: nothing new to see, but the
  two presents, the kept frame and the timer run. This is the only mode run so far (Linux, RADV).
- **The picture without the HUD** (`fg_draw`; `frame_generation_hud = on | off`, the row "Frame generation: HUD",
  `WT_FG_HUD`): in a frame with a scene the game's first draw into the window texture is its last post pass (FXAA from
  the tone map's target, fragment stage with one sampler), and the HUD's draws follow into the same texture. Before the
  second draw the window texture is copied to an image of ours, which both generators take next to the finished frame
  (AMD: `HUDLessColor`; NVIDIA: `DLSSG.HUDLess`): they generate from it and put the real frame's HUD on top, so the HUD
  neither moves nor smears. A scene frame without a second draw gives the finished frame as its own. Seen on Linux in
  the training room with `WT_FG_HUDSHOT=<frame>` (a test: the frame and the copy as two BMP files): the frame had a
  full-screen help page over it, the copy only the scene. Off: the generators get the finished frame only.
- **The frame-time overlay** counts the generated pictures too: "120(60) fps  16.7 ms" (on screen, the game's).
- **Not done**: the generators see the 8-bit picture also with HDR on; the in-game Options tab does not list the three
  rows (the launcher and the PC panel do).

## Object motion vectors (2026-11-11; with FSR, experimental)

FSR gets the camera's motion only (above). For things that move on their own, the plan: the vertex stage also gives last
frame's position (step 1), the host keeps last frame's object constants (step 2), and a pass of our own draws the moving
objects again into FSR's motion-vector image with a depth test for equality (step 3). `WT_FSR_MV=0` turns the pass off.
- **What the game has** (the prologue's cutscene, 176-217 pre-pass draws, 19 vertex programs; four read as GLSL): position =
  projection (c3[16..31]) x view (c3[0..11]) x a matrix of constant buffer 14, which is the object's palette of 3 x 4 bone
  matrices (0x30 each, up to four weights a vertex: skinning is in the vertex stage) or, for the instanced stages, one 0x40-byte
  record an instance. It holds this frame only: there is no previous transform anywhere, so `modelshadervelocitymap.vso` drawn
  again would need ours too. Each object owns a ring of 3 slots (some 6) for it, its address changes every frame, and the draw
  order changes between frames.
- **Step 1** (`runtime/mx_translate.c`, `MxIn.prev_cbufs` / `prev_base`; `tests/mx_prev_test.c`): the chosen constant buffers
  get a second block `mxpN[]`; the stage's code runs first on those, its `gl_Position` kept in the output `mx_prev`
  (`MxOut.prev_loc`), then as always. A stage that reads none of them or stores gets the text as before. 400 of the game's
  vertex stages translated that way compiled with glslang; with the option off the text is byte-identical.
- **Step 2** (`runtime/mv_match.h`, `fsr_mv_draw` / `fsr_mv_last` in `runtime/nvn_vk_fsr.c`, `h_palette_upload` in
  `runtime/game_shim_eh.c`; `tests/mv_match_test.c`): while FSR runs, buffer 14 of every pre-pass draw is kept for one frame
  (100-200 KB) by its address, and the camera's c3 of the last frame (`F.c3_prev`). **The game says which slot was last
  frame's**: `f_7100d17d44` (object x0, buffer table x1, mesh part x2; one caller, `f_7100d03668`, on three job threads)
  writes a part's palette into slot `buffer[+0x30] + buffer[+0x38] * index` of the buffer `*(x1 + [object + 0x88] * 0x18)`.
  That entry is one of two buffers in turn, each with its own index (+0x68, going 0, 1, 2 with each write), so a palette goes
  through six slots and the phases differ from part to part. The override notes each write by (object, part) and exports
  the pair (this slot, the slot of the write before) in `game_mv_pairs`; the runtime looks the pair up at the draw and
  takes last frame's bytes of that slot. A block with no pair is looked for at its own address (a slot not written again).
  TEST log `WT_FSR_MVLOG=1`.
- **Measured** (Linux, RX 9070 XT, 300 s from New Game with `WT_SKIP_MOVIES=1`: title, the prologue's cutscenes and its
  fight; 49 logged frames, 4,318 blocks): 3,827 have last frame's bytes (88.6 %; 3,497 of them changed), 454 have no pair
  and 37 a pair whose slot was not drawn last frame. The ones without: the instanced stages' records (0x2000 blocks, copied
  by `f_710080c698`, not hooked: they keep the camera's motion) and objects in their first frame. Validation layer: only the
  known warning; `wtbuild smoke` and the lifter's golden (blessed: one more override) pass.
- **Tried first, dropped**: pairing a block with last frame's nearest block of its size. Over 4,061 blocks 21 % were paired
  at a squared distance over 100, which is no small motion, and it cost 0.26 ms a frame on the render thread.
- **Fights** (the prologue's, frames 6000-8100 of that run): no pre-pass draw takes a vertex stream from a compute buffer
  and no pre-pass vertex stage reads a storage buffer (0 of 10,020 logged draws). The dispatches of a fight (about 6 a frame)
  feed one or two draws a frame outside the pre-pass (particles). So step 1's vertex variant is enough for what has depth.
- **Step 3, the velocity pass** (`fsr_mv_prepare` / `_record` / `_commit` / `_pass` in `runtime/nvn_vk_fsr.c`, called from
  `draw_prepare` and the two direct draw commands): a pre-pass draw whose palette has last frame's bytes and changed is noted
  with what the command buffer holds for it (vertex input, buffers in the stream ring or kept vertex buffers, viewport,
  culling, depth bias) and drawn again in `fsr_run`, after the camera's compute pass, into FI_MV: the stage's step-1 variant
  with last frame's c14 and c3 at bindings 54 and 43, a fragment stage of ours (previous and current NDC without their
  jitters, as the compute pass), depth test EQUAL on the scene's depth, no depth write. The game's draws and pipelines are
  untouched. A stage's pipeline is made by a thread of its own at the stage's first draw (40 ms each on a cold cache, 0.3-6
  warm); until then its draws keep the camera's vector. Not drawn: instanced and tessellated draws, vertex stages with a
  texture or storage buffer, draws fed by compute, indirect draws, an object in its first frame, the draws noted before a
  wrap of the stream ring.
- **Checked** (Linux, RX 9070 XT, RADV; raw FI_MV of a frame before and after the pass, `WT_FSR_MVDUMP=<frame>`):
  with `WT_FSR_MV_ALL=1` (TEST: unmoved objects drawn too) in a cutscene with a moving camera (vectors 0.53 px median, 4.6
  max) the pass covered 93.3 % of the picture and 86.2 % of those pixels came out within 0.02 px of the camera's vector
  (median difference 0.001 px): the depth test passes on whole objects, and the conventions, both jitters and last frame's
  camera agree with the compute pass. In the prologue's fight the pass wrote 8.6 % of the picture (the character, her hair
  and ribbons, the gun: 12 px median, 130 max, against 0.09 px of camera motion), in a cutscene 22 %. Validation layer:
  only the known warning, also in a quality mode; shutdown clean.
- **Cost** (resolution_scale 2.4, fsr3_quality, frames 4500-8400 of the route, two runs each way, alternating): batch replay
  2.03 / 1.88 ms a frame with the pass against 1.82 / 1.79 without, GPU 5.44 / 5.27 against 5.22 / 5.28 ms, 59.7-59.8 fps
  either way: at most 0.2 ms of each, inside the spread of the runs.
- **Not shown**: that the picture is better. Two runs do not reach the same frames, so there is no pair of pictures with
  and without; the frames with the pass look sound. Not run on Windows, NVIDIA, Intel, the Deck; a fight with many enemies
  and the 30 fps cutscene mode not measured.

## Frame rates above 60: feasibility (2026-10-25; a study, not implemented)

**First step done (2026-10-27): `frame_rate = 61 .. 120` in graphics.ini.** `h_frame_clock` (`runtime/game_shim_eh.c`)
replaces the measured step by this frame's ms / +0xec with the floor 1/16 instead of 1.0 (the 2.0 ceiling and the global
override stay, the carry is zeroed); the 30 fps-mode scenes run at frame_rate as with `cutscene_fps = 60`; display.c paces
at frame_rate (Recomps#1). Measured (1.0 scale, vsync = clock, 120): the Shibuya street from the end of loading to the
cutscene 105.12 s against 105.07 s at 60 (real time kept); the fight 105-120 fps, p50 8.4 / p90 10.6 / p99 31.7 ms.
**Not done**: the census of frame counters and smoothings below (input windows, countdowns, effects may run fast), and
the frames -> seconds conversion `7100cb4f54` (both done since, below). Not played by hand.

**Frame counters at any frame rate: census and first sites (2026-10-27).** Rust lifter only (`lifter/recomp_eh.py` is
not changed; it is to be retired).
- **Sites** (`tools/wtbuild/src/lifter/fps.rs`): every load of a field, add / sub (immediate, register, float register,
  +/-1.0) of the loaded value and store to the same field, conditional branches and a CSEL allowed between: 17,370 in
  main (12,147 int32 immediates, 4,233 float adds of a register, ...).
- **Census**: `WTBUILD_FPS_CENSUS=1 wtbuild setup --from lift` makes every site's store call `fps_census` first
  (`runtime/game_shim_eh.c`; `build/gen_eh/fps_sites.txt` lists them); a run with `WT_FPS_CENSUS=<file>` records per
  site the visits per field against the clock's updates and what each visit adds. `wtbuild fps-census <at 60>
  <above 60> [--all]` compares two runs of the same scene: a site that adds as much per visit at 120 as at 60 is frame-locked;
  half as much, it takes the frame's time already. One run at each rate replaces B2's alternating 60 / 120 run. A normal
  lift writes the files back (about 3.5 minutes of compile each way).
- **Shibuya street fight, 300 s at 60 and at 120**: of the sites visited once per update, 147 already take the frame's
  time (most of the gameplay: B3 times with the frame's delta far more than B2), 61 are frame-locked but on a thread
  with its own clock (visited as often per second at both rates: engine, audio, 60 Hz vsync), **62 are frame-locked on
  the game's frames**: the list to read (`build/perf/census_report.txt` of the run; regenerate with `wtbuild fps-census`).
- **Fix, variable rate** (`tools/wtbuild/fps_counters.txt`: the store addresses; the lifter rewrites each site's op):
  an integer counter moves by the whole frames of game time due since its last visit (`fps_ci`: B2's rules: a countdown
  never passes 0 in one visit, an up-counter moves at most 1, the rest is owed), a float +/-1.0 the same (`fps_cf`), a
  float x +/- a by a x this update's step (`fps_fs`: fractional, motion stays smooth). Each clock update adds its step
  to the frames due, so any rate works, also one that changes from frame to frame. Off (stock) at frame_rate = 60. (Since
  2026-12-26 each field has its own count of the frames due, and the sites run at every rate: "Counters per field" below.)
- **First 10 sites**: float timers of a constant a frame (-1/60 twice, -0.1, +0.1, -0.33), two float countdowns of 1.0
  (one on 196 objects), three integer countdowns. A census of the patched build at 120 against the 60 run: each adds
  half as much per visit (ratio 1.85-2.11). Two more (`7100694cbc`, `7100694d60`) did not (1.19) and were taken out.
  300 s at 120 with the census build and 120 s with the normal build: no error.
- **The demon form's double-tap** (a player report: two quick dodges while moving forward no longer transformed above
  60): the window is a frame countdown, `710055a41c` (`[x19 + 956]`, function `7100559ebc`), so at 120 it lasted half
  as long. Scripted double-taps (`WT_SCRIPT` forward + ZR twice) at 60: 0.12 and 0.20 s transform, 0.30 not; at 120
  only 0.12. The six frame-locked countdowns of a double-tap census patched together, then bisected; with this one
  listed, 120 matches 60 (0.20 transforms, 0.30 not). The first 10 sites were not the cause (`WT_FPS_COUNTERS=0`,
  new: the sites' stock +/-1 at run time, the same failure). It was not in the 62 of the fight census: it runs only
  after a dodge, too few visits for its filter. Input windows like it need a census of the move itself.
- **Stick-motion moves and Witch Time (issue 134, 2026-11-05)**: back, forward + attack and forward, forward + attack
  rarely came out at 120. The stick tracker `710055a7ec` (B2's `71000579d0`; input block = player + 0x1780, called once
  an update by `7100559ebc`) counts every window in logic steps: the next push (+0x1e0, 10), same direction twice
  (+0x1ec), opposite directions (+0x1e8), a second set of 15 (+0x204 / +0x20c / +0x210), two arrays of 8 octants (22 and
  27) for the rotations. All 28 of its countdowns are listed now, with the command decoder's press buffers (`710055b058`:
  20 / 28 / 5 / 40 steps per command, so a press during a recovery waits as long as at 60), the 5-step window after a
  hit (Viola's parry, Bat Within, Mahaa-Kalaa start Witch Time inside it) and the Witch Time manager `71007a231c`'s
  slow-down slots (its intro slow, 16 frames at 0.125; B2's "Witch Time's end"). The dodge's own window and Witch
  Time's length already take the step. Scripted flicks 0.05 .. 0.25 s apart, then punch (`~/.cache/wt-134`,
  `trials.py`; a census build with a probe of the sites' stores): at 60 both windows open up to 0.14 s, not at 0.18;
  at 120 stock only up to 0.08; patched, 120 matches 60 in all 24 trials. The intro slow: 30 store visits at 60 and at
  stock 120, 60 patched. **The finder** (`lifter/fps.rs`) missed three forms: a store through a copy of the base
  (`mov x19, x0`), a second decrement that reaches the store by a conditional branch (+0x1ec, +0x418 and four
  manager slots count down on two paths; the old finder patched only the rarer one), and any site after a `b.lt`
  whose register number equals the condition (11), which `writes_gpr` took for a write; it also took 64-bit ORR /
  ADDS (shifted register) for a store pair. **`fps_ci` at 0**: these sites run every update, also at 0, and below
  60 fps (frame_rate above 60) frames of 2 steps piled up there as owed time (up to 8) that the next window paid at
  once: at 44 fps a 15-step window went 15 -> 7 on its first visit. A countdown at 0 now owes nothing; the same
  window then lasts its 0.25 s. Not listed: the input manager's four 10-step button latches (`7100790018` ..; no
  reader found), the manager's +0x70 / +0xac (never set) and +0x7c (an STP store the finder does not take). Not
  played by hand.
- **Hit-stops and vibration (issue 134 follow-up, 2026-11-05)**: a census of the Shibuya fight at 60 and 120 (240 s
  of combo attacks): Bayonetta's own hits keep real time already (their per-object timers are floats that take the
  step); the engine's time nodes (tick `7100c1f798`, request `7100c1f100`) freeze an object only when an enemy's
  attack lands (`71000d3440`: the attacker and its victim, 2 .. 12 frames at 0.01, 30 for one enemy) and in
  Bayonetta's damage state 204 (5 frames). Listed: the node's frames (`7100c1f904`), and the pad's vibration blend
  `7100cc3710` (`7100cc376c`, `7100cc37ec`: each rumble's steps; B2recomp's issue 53 "vibration feels weaker at
  120"). The node's delay (`7100c1f87c`) is never above 0 (all 293 requests pass 0) and the objects' delay slots
  (`71000830a0`, `7100501240`) mean "after this update's hits": not listed. Measured with the bot idle between
  attacks so that enemies hit it (probe of the stores, `~/.cache/wt-134/runlen.py`): a 3-frame freeze 0.033 s at 60,
  0.017 s at 120 stock, 0.033 s patched; 9 frames 0.079 s stock, 0.133 s patched; rumbles of 11 / 15 steps 0.189 /
  0.233 s at 60, 0.084 / 0.145 s stock, 0.165 / 0.232 s patched. A 2-frame freeze ended about 4 ms early (the
  first visit moved 1; not since "Counters per field" below). The other frame-locked event counters of that census are load waits, handle counts, a dead BGM
  countdown and cosmetic fades (a lighting crossfade `71007f2f30`, model fades `71007f0984`); not listed.
- **The ridden spider's jump (issue 453, 2026-12-23)**: at 144 fps Phantasmaraneae could not jump on the chapter 2 ride.
  Its jump (state 264, `7100191818`) asks "is it on the ground?" (`710009fe38`) from its first frame in the air, and in that
  state a ray from 5 above to 0.5 below also says yes. A 60 fps frame has carried it 0.60 up by then, a 144 fps one 0.26, so
  it landed at once (above about 70 fps). `h_on_ground` lets that jump land only after one 60 Hz frame of flight (`jump_may_land`,
  `scene_step.h`); every other call is the game's. Measured from `phase p140_StartRead`, B pressed standing: 7.2 .. 7.6 up at 60, 72, 90, 120, 144 and
  240 fps, 2.6 at 144 before.
  The jump off the side of a building is another state (268, `7100198298`): it drops to the fall (267) when its ray finds no
  wall while it is not rising, and the building (`71003b5794`) switches its own collision off a fixed time after the jump
  began. At 60 that is the frame the spider leaves, at 144 an update or two earlier, so it stayed on the wall. `wall_held`
  (site `7100199128`) counts the wall as there until the flight (step 3); its landing calls wait like the jump's above. Checked
  from the same phase, forward held 4.4 .. 5.0 s, then B: off the wall in all 24 runs at 60, 72, 90, 120, 144 and 240.
  Not done: with the stick held, easings a frame (`7100193180`, `7100193204`, `710019a368`) carry both jumps farther above 60
  (off the wall 10 .. 16 in the first second at 60, 21 .. 23 at 144 and 240). States 199, 236, 265 and 267 use the 0.5 ray
  too and were not tested.
- **Combo points (issue 461, 2026-12-25)**: at 144 fps a combo ended much sooner than at 60, so hits that link at 60 did not. The
  combo manager's tick (`710079f434`) keeps up to three rows of points before the total and three after, each with a float timer
  (180 for a hit here) that lost 1.0 a frame; the combo is paid out when no row is left. All six are listed now. The first three
  were invisible to the finder: the load stands before a test and the add behind its taken branch. `lifter/fps.rs` now looks past
  a conditional branch for the add too (126 more sites in main; none lost). Census build, `phase p100_HeliportBattle`, one hit:
  180 updates at 60 and at stock 144; patched, 91 at 30, 270 at 90, 357 at 144 (that run averaged 119 fps), 714 at 240, 180 frames
  of game time each. The second three rows were not visited in these runs. Not played by hand, Windows not run.
- **The staff deflect in the Queen Butterfly fight (issue 479, 2026-12-29)**: the boss (`71001b5ad0`) opens the window with 25 frames
  of slow motion, which already kept the game's time, and offers the ZR prompt while an int of its own counts down from 25
  (`71001b7074`), which didn't. It runs on a job thread, so `agbuild fps-census` leaves it out of the report. Look in the raw census
  file for the others like it. `phase p2c0_Boss_battle_game`, no input, how long the prompt is offered: 0.40 s at 60, 0.20 s at 120
  before; now 0.40 at 60, 0.41-0.42 at 120, 144 and 240. A scripted ZR 0.3 s after the prompt deflects at 60 (8 of 8), 120 and 144
  (6 of 6 each). Not played by hand, Windows not run.
- **The chapter select's ring and map (2026-11-16)**: "the pointer moves too fast above 60". The aim itself (`7100920570`,
  aim + 16) takes the step already: 1.80 map units a second at 60 and at 120. Two smoothings x += k (T - x) a frame did
  not: the ring drawn (aim + 80, `710091f1c8`) eases to the aim at 0.3 while the stick moves it and 0.05 .. 0.15 after a
  d-pad hop to a chapter, and the camera manager (`7100626308`) eases to its goal at the mode's rate (+0x328, the map's
  is 0.15). At 120 a hop's glide took 0.125 s to 90 % instead of 0.25 s and the ring led the screen's middle by 37 px
  instead of 74. Each k is now 1 - (1 - k)^step (`fps_ease`, `lifter/eh.rs` `FPS_EASE_SITES`; stock at 60): at 120 the
  glide takes 0.25 s, the ring leads by 74 px and is back in the middle as late as at 60 (scripted d-pad hops and stick
  holds from the title, Linux, RADV; not played by hand). The camera manager's easing
  serves every camera of the game, and since issue 485 (next entry) it is eased for all of them. Not done:
  the aim's snap to a chapter when the stick is let go (`71009202bc`, 6 frames of t += 0.2: 0.1 s at 60, 0.05 s at 120;
  the ring's own easing hides it).
- **The camera's easing (issue 485, 2026-12-30)**: the higher the frame rate, the harder the camera moved. Every camera mode
  leaves its goal (eye, target, up, roll, field of view) to `7100626308`, which closes in on it by a rate per frame (+0x328,
  0.15 for the gameplay camera), and about 50 places set that rate: no mode was found that scales it by the step. The k's are eased there for every camera
  now (`FPS_EASE_SITES`), after the eye's and target's own factors. The rate itself starts at 0.02 after some events and
  climbs 0.002 a frame (`7100629e7c`); that ramp and the 22 like it in the other modes are in `fps_counters.txt`.
  Measured in the training room (stick turns, runs, a jump), how fast the camera closes in: 9.75 /s at 60, 19.5 at 120 and 39 at
  240 before, 9.75 at 30, 60, 120, 144 and 240 now. The ramp: 1.08 s at 60, 0.54 and 0.27 before, 1.08 at 60, 120 and 240 now.
  The spider ride at 120 and the chapter select at 60 and 120 give 9.75 too. Not done: the ramps that load the rate another way
  (`7100628740`, `71006287a0`, `7100630520`, `7100631fd8`, `7100632558`, `7100632a70`, `71006331b0`), and the camera's shake
  wasn't looked at. Not played by hand, Windows not run.
- **Cloth, hair and items (issue 487, 2026-12-30)**: hair and skirts hung higher the higher the frame rate. The cloth tick
  `71008132f8` gives gravity, wind and the joints the step, but five terms ran once a frame at full strength: the pull to where the
  parent bone wants a joint (`71008137b0`), the pull to the animated pose (`71008142d0`), the sway's phase (`710081395c`, 5 degrees)
  and push (`71008139b4`), and what's kept of a bend past its limit (`7100814af4`). They take the update's step now
  (`FPS_EASE_SITES`, `cloth_step`), unless the tick's own step is a whole one: 60 fps and below, and the settling after a reset.
  Measured in the training room with its enemy attacking, 25 s a run, how far the joints hang below the animated pose (median of the
  seconds' medians), at 60, 120 and 240: a 12-joint cloth of Bayonetta 0.594, 0.557, 0.470 before and 0.602, 0.605, 0.609 now; her
  120-joint one 0.0190, 0.0127, 0.0069 before and 0.0197, 0.0197, 0.0165 now.
  Items: `It0010`, `It0014`, `It0400` and `Bab00b` turn by a constant a frame (`fps_counters.txt`). `It0010` and `It0014` on the
  ground turned at 3, 6 and 12 rad/s at 60, 120 and 240, now 3 at all three; the others, and items flying to the player, were only
  read. Not done: how fast `It0400` falls and flies. The sway was off in every cloth of these runs. Nothing was found in the
  weapons' own idle animation, only their cloth. Not played by hand, Windows not run.
- **The demon's combo finisher (issue 489, 2026-12-30)**: the purple flash at the end of a combo, and the window to call the demon
  on it. The combo's last motion sets a count to 45 (`7100532518`, only with the skill: bit 26 of the save's flags at +0x7fc), the
  player's tick `71004224b0` plays the flash (effect 450, `core_Mov_ComboSummonsLight`) when the count it loaded is 44, and the
  demon button works until 0. The count ran once a frame; it's in `fps_counters.txt` now. The count then stays at 44 for two or
  three updates at 120, so `combo_light` plays the flash only on the update that takes it below 44.
  Measured in the training room, from the flash to the window's end: 0.72 s at 60 and 0.36 at 120 before, 0.72 at 120, 144 and 240
  and 0.70 at 30 now, with one flash a combo. A scripted press 0.5 s after the flash was too late at 120 before, and calls the
  demon at 60 and 120 now. Not played by hand, Windows not run. The same tick has six more counts of whole frames that aren't
  listed (`71004228e8`, `7100422a44`, `7100422ac0`, `7100422e14`, `7100422e24`, `7100422e34`): not known what they time.
- **The breaking floors of Ginnungagap (issue 487, 2026-12-31)**: they fell apart too fast above 60. `St4FloorGimmick` (objects c8600-04,
  f8610-14 and f8810-15, update `71003667c0`, seven routines) counts whole frames for the wait before a piece breaks off, gravity, the
  fall and the tilt. Its step is the virtual call at +0x130, which always answers 1.0 (`71000005ac`). Every use of it there and the
  fall's own adds take the update's step now (`fall_step`, 44 sites in `FPS_EASE_SITES`). Other classes may use the same call, not looked at.
  Measured: from `phase p860_Hazama_BrokenGround1` a f8614 piece falls 200 units in 1.77, 0.89 and 0.44 s at 60, 120 and 240 before,
  1.77, 1.78 and 1.78 now. From `phase p880_Hazama_BreakRoad02`, with a test build starting a 60 frame wait, the wait took 0.97 s at 60
  and 0.48 at 120 before, 0.98 at 120 now. Seen running: the routines of f8610-12, f8614 and f8810 / f8812-15; the other four were only
  read. Not done: the trembling's random kicks, and the two counts at object + 0x7fd8 / + 0x7fe0. Not played by hand, Windows not run.
- **Bayonetta fighting on behind the credits (issue 497, 2027-01-02)**: after chapter 14's last credits fight (`p700_Ending_Battle_4`,
  `71008dd9b4`) the game sets 0x60000000 in the third group of state flags (`[710249c388]` + 0x10), and 0x40000000 is what stops
  the player's update. A scene's start clears that bit (`71007b5ef8`). At 60 the scene that follows the fight has started before
  the flags are set, at 120 it starts a frame after, so the bit was lost and the pad still moved her behind the black credits.
  `credits_hold` sets it again at `71008ddda4`, where the game starts running again after the scene, and the game clears it itself
  at the end (`71008ddf04`).
  Run from `phase p700_Ending_Battle_1` with the movies on, pressing buttons during the black part: she jumped and moved at 120
  before, and stands still at 120 now, as at 60. Not played by hand, Windows not run.
  The credits fights (verses 5 to 8) end at fixed places in the music, in ms (`71008df2c8`), so they're short by design: verses 6
  to 8 took 25.1 to 25.5 s from start to end, results included, at 60 and at 120.
- **Below 60 fps real time and `frame_rate = 30 .. 59` (issue 210, 2026-11-25)**: `7100c1f600` clamped gameplay steps
  to `[1.0, 2.0]` (dropping time whenever a frame exceeded 33.3 ms, so anything below 30 fps ran in slow motion), and
  the converted frame-counter / smoothing sites (`fps_ci`, `fps_cf`, `fps_fs`, `fps_ease`) were gated on `frame_rate > 60`
  (so hit-stops, Witch Time slow-downs, input windows, rumble and smoothings ran at half speed at 30 fps). `h_frame_clock`
  now raises the gameplay step ceiling to `4.0` (15 fps, matching `scene_step.h` and the game's mode 2) and enables the
  converted sites at every rate (no-op at steady 60; `fps_cf` and `fps_ci` clear carry on reaching 0). `frame_rate`
  accepts `30 .. 960` (`30` and `40` added to PC settings, Options, launcher and `recomplauncher.json`): at `30`,
  30 fps-mode scenes keep the console's native 2-pass mode; at `31 .. 59`, they run at `frame_rate` (`eva142` stays at
  30 Hz). A machine that cannot hold 30 fps in such a scene takes the 2-pass mode by itself at any `frame_rate` (#421,
  `scene_two_steps` in runtime/scene_step.h: 8 frames in a row of 31.7 ms and up switch it on, 2 faster ones off; the log says
  `fixed-step clock: below 30 fps, two logic steps a frame`), so a logic step stays near the console's 16.7 ms instead of
  one of 37-63 ms, which made loose objects shake and dialogue trail its sound. `WT_TEST_FRAME_MS=<ms>` (test only) holds
  every frame that long to try it on a fast machine. Measured in `p100_GomoraSlider1` (10 s ride displacement, Linux, RADV, vsync = clock): 1014 units at 60 fps
  (`step = 1.00`), 986 at 30 cap (`step = 2.02`), 983 at 40 cap (`step = 1.50`), 994 at simulated ~19.5 fps
  (`step = 2.94`, previously clamped to 2.0), and 883 at simulated 15.0 fps (`step = 3.93`, frames over 66.7 ms hit the
  4.0 ceiling); zero errors.
- **Counters per field (PR 470, 2026-12-26)**: `game_shim_eh.c` includes Affogato's `fps_counters.h` with
  `FPS_COUNTERS_PER_FIELD 1` in place of its own copy.
  - **Rules**: each field adds up the updates' steps by itself, from its first visit on, and moves by the whole frames in that
    sum. The first visit no longer moves 1, so windows of 2 .. 5 frames keep their length above 60. All sites of one field
    share its sum. `fps_fs` is the update's step, always.
  - **What may be listed**: only a site visited every update or every few. Above 60 a one-off event does not move an integer
    or +/-1.0 site, and a site visited less than once in 60 updates never moves.
  - **30 fps scenes**: `7100cb4f20` (frames -> seconds) divides by 30 again when the game asked for 30 fps and runs faster
    (`h_fps_mode_get`); by 60 its fades took half their time. The 8 sites that run once a frame, outside the logic steps,
    take half the step there (`b3_site_scale`). The 15 fps loading mode's step of 4.0 is no longer changed.
  - **A paused cutscene**: a frame more than 10% late gives the counters its measured time, so menus keep their speed on a
    slow machine; any other frame gives the even step. With the measured time on every frame, at a steady 60 the counters
    got 0.75 .. 1.23 a frame. A pause in gameplay does not come here (its step is measured already).
  - **Sites**: 24 more (164): 22 in `fps_counters.txt`, 2 with a computed address in `agbuild/edits.rs` (`FPS_COMPUTED_SITES`).
  - **Run** (Linux, RADV, hidden, Shibuya): with Affogato v0.13.2, about 7 minutes at 120: 74 sites reached, each visited update after
    update, no error; the divisor of 30 was used. The cutscene paused: at 60 one frame of 834 (a hitch) took its measured
    time, at 120 the counters ran 1.1% ahead of real time, at about 40 fps (`AG_TEST_FRAME_MS=25`) they kept 99.9% of it.
    Of the 24 new sites only `71000840fc` was reached. Not played by hand; Windows, Android, macOS and other GPUs not run.
- **Next**: read the other 52 frame-locked sites (global frame numbers and the clock's own count stay as they are;
  the large per-object ones on the job threads, 600-1,000 fields with a varying add, are probably effects), then
  smoothings (x += k (T - x), adds whose ratio is between 1 and 2), other scenes (menus, cutscenes, Witch Time, other
  characters), and play by hand. The sites' meanings are not read yet: only their form and their numbers.

**How B3 times a frame** (read off the lifted code; the same engine generation as Bayonetta 2):
- The per-frame clock `7100c1f600` (called by the main loop `7100670b80` before it picks the frame-rate mode) measures
  the last frame in ms (+0xf0) and keeps the frame's **step** at +0xe0, in 60 Hz frames:
  - gameplay (w1 = 1): the mean measured frame time since the last step / the ms of a 60 Hz frame (+0xec), minus a
    carry (+0xe4), **clamped to 1.0 .. 2.0** (the rest kept as carry); a global override (`7100ba3300`, a float that
    wins when above 0);
  - title, menus, cutscenes (w1 = 0, state flags 28 and 30): a fixed 1.0 = one 30 Hz frame (`cutscene_fps = 60`
    replaces it by the measured length, `h_frame_clock`).
- `7100c1f72c` multiplies the step into five chained **time channels** (scales at +0x88 .. +0xcc, scaled steps stored at
  +0x94 ...): the slow motions / Witch Time / pause of the game read these.
- So gameplay already moves by a measured delta between 30 and 60 fps (a 25 ms frame = a step of 1.5); above 60 the floor
  of 1.0 makes the game run faster than real time (at 120 fps, twice as fast). This is the clock of Bayonetta 2
  (B2recomp: `0x7100dd1d60`, the same 1.0 / 2.0 bounds, five channels).

**What B2recomp's 120 fps beta needed** (its `scripts/fps_patch.py`, `lifter/fps_ticks.txt`, `lifter/fps_smooth.txt`;
v0.2.0 beta on 2026-10-17, v0.3.4 on 2026-10-23, about 26 commits): the clock always measures and its floor goes to
1/16; the present asks for interval 0 and a limiter paces; about 60 **per-frame counters** (player / enemy countdowns,
combo windows and the combo display, Witch Time's end, input windows after a press, stick-motion moves, enemy sound
timers) advance by the 60 Hz frames of game time due ("smart tick", per site and field address); 48 **smoothings**
x += k (T - x) take their closed form T + (x - T)(1 - k)^step; float timers keep their overshoot; cinematic shot / scene
holds keep their game time; the slow motion's end lands on the frame grid. The counters were found by a **census**:
per-site hit counts while the frame rate alternates 60 / 120, then read one by one.

**For B3** (what carries over, what does not):
- The clock floor, the present interval and the runtime's pacing at 120 (`frame_rate`, display.c `gfx_pace_rate`, from
  Recomps#1) carry over almost as they are: about a day.
- Every counter and smoothing address is B3's own (another binary): the census tooling (site counters in the lifted
  code, the alternating-rate run) has to be rebuilt here, and each site read. B2's patterns (the smoothing form, the
  overshoot form) can be searched for the same way in B3's lifted C. Expect a list of similar size (B3 has more
  systems: Demon Slaves, Viola, Jeanne's levels).
- Known frame-locked parts so far: the 30 fps-mode scenes (cutscenes and menus: their own step, handled); the
  frames -> seconds conversion by mode (`7100cb4f54`); the pad is read once a frame (input windows count frames:
  the B2 kind of fix). Physics and animation are not read yet: if they take the scaled step they follow; anything that
  counts frames does not.
- Performance: 120 fps needs 8.3 ms on the critical path. Today's late-frame analysis (Shibuya, Tokyo) has frames of
  16-20 ms of game + render work in heavy scenes (render thread 4-11 ms, the main thread's own work and its jobs, plus
  long frames in lifted code: the tree walk `71007e1fe4`); 120 would hold in light scenes only, 80-100 in fights.
- Risks: subtle gameplay timing (combos, dodge offset, Witch Time windows, enemy attack timers) that only shows in
  play; cutscene sync (handled for the 60 case); effects that count frames.
- Estimate: the uncapped clock and pacing about a day; a playable beta with the census and the first ~50 sites about a
  week of sessions (B2's took a week after its research); then fixes as play finds them.

## RomFS archives: the game's own Kraken decoder (2026-10-25)

`build/witch-time-game targets/exefs/main.elf --pkz-dump <folder | -> [filter...]` (cwd `build/<run>`, `WT_ROMFS` as for a
run; `runtime/pkz_dump.c`) writes every `.pkz` entry to `<folder>/<entry name>`: Kraken entries decompressed by main's
own Oodle decoder (lifted), stored ones copied. No window, no audio, no game code but the decoder (image, relocations and
import handlers only); 8 threads (`WT_PKZ_JOBS`); a filter keeps entries whose archive or entry name contains it; `-`
decodes without writing. Entry names are unique across the archives, so the folder mirrors the game's paths. Write it
under a git-ignored folder (`cache/pkz/`): the files are game assets.
- **All 72 archives**: 18,732 entries (11,760 Kraken, 6,972 stored), **0 failures**: every Kraken stream used exactly its
  stored size and gave exactly its recorded size (the former `pkz.py check targets/romfs --dump cache/pkz` agreed for every entry).
  25.8 GB: 10.7 s decode only, 45.4 s with the writes (8 threads on a 16-thread CPU, NVMe, the archives partly in the page cache).
- **Content**: every Kraken entry has its type's magic (6,408 `.dtt`, 2,986 `.dat`, 1,305 `.eff`, 262 `.evn` = `DAT`;
  161 `.bin` = `PTD`; `EPB`, `WME3`, `VAT`, `VFD`, `WTB`, `BXM`; the 327 `.wtp` are headerless texture data); all 15,526
  DAT containers of the dump parse with 130,976 members inside their files. `ui/ui_option.dat` (the Options screen) holds
  13 `option00xx.uid` layouts plus `option.wta` / `.uvd` (PlatinumGames UID, as guessed before); `Text/UI/
  core_pln_USen.bin` gives 4,672 readable strings.
- **Stored replacements**: a `Text_000.pkz` rebuilt with all 394 entries stored (`None`), in `mods/<name>/romfs/`, is read
  by the game; its changed copyright line showed on the title screen. So rebuilt archives need no Kraken encoder.
- **Mods folder on Linux**: it had the `''`-only cut fixed for graphics.ini in 028ea6d (`nnfs.c`: the folder and
  `mods.ini`), so mods worked only with `WT_MODS`; fixed, the default `mods/` beside `build/` is found.
  `controllers.ini` (nnpad_sdl.c) still has that cut.

## Keyboard and mouse (2026-10-25)

The keyboard + mouse path came from B2recomp (nnhid.c, nnpad_sdl.c, display.c) and was never used on Linux:
`config/controllers.ini` was not read (the program's folder was cut at '\' only, as graphics.ini), and its defaults were
Bayonetta 2's. Now:

- **controllers.ini is read on Linux** and reloaded within a second of being saved (rebinding while the game runs).
- **B3 defaults**, from the game's own Options -> Controller page (Type A; `/tmp/shots/kbm_game_controls_typeA.png`):
  left mouse = X punch, right mouse / Enter = A kick / confirm, Space / Backspace = B jump / back, E = Y shoot,
  left Shift = ZR dodge, Q / mouse 4 = ZL Demon Slave, R = L weapon switch, F = R stance change, middle mouse / V =
  right-stick press (camera / lock-on), C = left-stick press (waypoint), arrows or 1 2 3 / T = D-pad (Demon Select /
  taunt), Tab = Minus (subscreen), Esc = Plus (pause), WASD = left stick, I J K L = right stick, left Ctrl = WALK.
  One line per action in the file, two keys each at most; a key bound to two actions is named in the log.
- **Movement**: key diagonals have the length of a straight push; WALK holds the stick at 0.4 (below the stick-as-button
  bits at 0.5). **Camera**: mouse movement becomes right-stick deflection proportional to its speed (1200 counts/s =
  full, times `mouse_sensitivity`; `mouse_invert_y`). The pointer is captured (SDL relative mode) after a click into
  the window (at once when fullscreen); that click is not given to the game; Esc or losing the focus releases it.
  Since issue 404 (2026-12-10) that is `mouse_camera = stick` and the fallback: with `on` the gameplay camera takes the
  mouse's movement as an angle (0.001 rad a count times `mouse_sensitivity`, at any frame rate), with no dead zone and no
  top speed (the stick's are 0.2 and 120 degrees a second); the camera's own rules still apply (lock-on, the Options'
  inverts, the pitch limits). Checked in the training room with `WT_KBM_SCRIPT`; cameras that do not run that code (not
  looked for: a controlled demon's, Viola's, rides) get the stick as before (`docs/RE_NOTES.md` section 9).
- **Pad and keyboard together**: both drive player 1 at once (buttons add up; a pad's stick wins while it is off
  centre), so switching is just using the other device. The button prompts are chosen at start (`button_prompts`, below).
- **Button prompts** (`runtime/prompts.c`, no mod): all prompts come from one atlas (`core_sys_btn`, texture 0
  of `core.wtp` in `ui_core*.dtt`; ASTC 4x4, BC3 in `ui_core_gb`). `nvn_gl.c` `tex_initialize` paints over it in memory when
  the texture is made, in the texture's own format, and `prompts_tick` (player 1's pad poll) again when the choice changes,
  then `nvn_gl_memory_written` has the renderers read it again; only the two atlases known by hash are touched. `auto`
  follows the device player 1 used last (pad: a button or a stick past half; keyboard: a key, or the mouse past a quarter),
  a pad plugged in or out, and `controllers.ini` as it is saved. Each set is painted once (keyboard 18 ms) and kept. PlayStation / Xbox: face buttons, L / R / ZL / ZR, Plus / Minus (by position or by printed letter). Keyboard: the
  same cells and the stick cells show the keys bound in `[keyboard]` (first key of a binding; left, right, wheel mouse buttons as
  a mouse), from `auto` when there is no pad. The two grey four-dot pictures, the d-pad and the coloured action icons stay.
  A cell holds two pictures: alpha is the button, RGB its backing (the outline with its holes filled, 2 texels wider, white on black). The action guides (`hud011x`: "Climax", "Break Free") draw the cell a second time in black with `uibaseshader`'s vertex flag that takes alpha from (r + g + b) / 3, so an RGB of any other shape shows as a black shape behind the button: first the whole cell, then, after blackening the empty blocks, the blocks around the picture. Painted cells now hold the same backing. ASTC needs two weight planes for that (block mode 0x453, 3-bit weights); all 8,192 blocks of each set match ARM's decoder (`astccmp --file`). PlayStation prompts confirmed by the user in a fight on Linux (RADV).
  Checked in the running game (Options help screen, Vulkan): PlayStation, Xbox, by letter, keyboard with a rebound key, Switch
  untouched, all changed while it ran; keyboard <-> pad and hot-plug with a uinput Xbox pad under headless gamescope (the
  game takes input only with a focused window); `tests/prompts_test.c`. `button_prompts` is also a row of the PC settings panel and of the launcher's Settings; it is written to `controllers.ini`. `swap_confirm` is the same kind of key: menus confirm with B and go back with A, and their guides show it (`options_row.c` `menu_swap_tick`, `docs/RE_NOTES.md` section 8), for a pad only: on the keyboard Enter stays confirm. Checked in the running game on Linux with scripted input: Main Menu, Difficulty, the Naive Angel notice, on, off and on with the keyboard in use; X / Y and gameplay are not touched, by the reading of main; Windows not run. The launcher's footer uses the same drawings
  (`runtime/prompt_art.h`, `gen:glyph`) and the same rule: its fixed Enter / Esc, or A / B or Cross / Circle by the label on
  the button, which is how it takes confirm and back. Native ASTC is checked only through our decoder (desktop GPUs have none).
- **Linux key state** comes from the window's SDL events (window thread), not from SDL_GetKeyboardState on the game's
  thread; cleared when the focus goes.
- Fixed on the way: with a pad on the keyboard's player, a vertical-only mouse move was replaced by the pad's centred
  stick; an unmapped joystick's axis now drives a stick only after it was seen near the centre (this machine's
  Swiftpoint Z3 mouse receiver is a joystick with five axes resting at -32768: it was player 1 with both sticks held,
  which would override WASD and the mouse once the window had the focus).

Tests:

- `WT_PAD_SELFTEST=1 build/witch-time-game`: 61/61 (was 49), new: every default key gives exactly its Pro bit, WASD,
  diagonal, walk, mouse to right stick (both axes), pad + keyboard together, rebinding by editing the file while
  running, invert / sensitivity, the pinned-axis receiver.
- **Game runs with synthetic events** (`WT_KBM_SCRIPT`, below; muted, hidden window, a copy of the save, no other
  input): Enter through the title into Shibuya; capture click swallowed; run, diagonal, walk; camera turned and tilted by
  the mouse; punch, kick, shoot, jump, dodge, lock-on, taunt; Tab subscreen and Backspace back; Esc pause, arrows / S /
  Enter / Backspace through the pause menu and Options; X rebound to U in the run's file at 150 s: U punches, the left
  mouse no longer does. The log line of each step and the Npad state the game read match. 60 fps in the free roam of
  that run. Pictures: `/tmp/shots/kbm_*.png`.
- `WT_KBM_SCRIPT="<s>[+<dur>]:<input> ..."` (Linux, test only): pushes SDL key / mouse-button / motion events
  (`MOUSE1`, `W`, `M<dx>,<dy>` = motion every 10 ms, `P<x>,<y>` = the pointer to x, y of the window, once) into the
  window's queue, seconds from window creation; the window counts as focused, and the keyboard player's Npad state is
  logged at each change (`kbm: ...`). Key names as in controllers.ini (`ENTER`, `ESC`; `RETURN` / `ESCAPE` also accepted
  since the merge); a hold is `<s>+<dur>:<key>` (`62+2:W`), an unknown name is dropped with "kbm script: unknown input".

Not tested: a person at a real keyboard and mouse (camera feel, sensitivity default), Wayland / X11 pointer capture of a
visible window (the test window is hidden, so SDL's relative mode was not switched there), Windows (not built).

## Button rebinding (2026-11-01; issues 82 and 84)

The game's control types are replaced by a page of our own: every button of gameplay, for Bayonetta and for Viola, and the
game's prompts, its HUD and its picture of the pad follow. The game's findings are in docs/RE_NOTES.md section 9.

- **Where**: Options, Controller, the rows Controls (Bayonetta) and (Viola) are action rows now and open the panel's Controls
  page, for that character; PC Settings has a Controls row to the same page. Character, Preset (Game's setting, Type A .. D), and
  16 rows of actions (the game's wording; Viola's Block and Summon Cheshire). A on a row and the button to use, or
  left / right to go through them, which is the way without a pad. A button in use changes places with the row's, so a layout is
  always a permutation: no action is lost, and press and release stay true. `Face buttons` (layout: Position, Printed letter) is a
  new row of the first page: with `button_prompts`, that is issue 84.
- **controllers.ini**: `bind_bayonetta`, `bind_viola`: `game` or 16 Pro buttons in order. Anything else is reported and means
  `game`. With `game` nothing is translated and the save's control type stands, so nothing changes for a player who rebinds nothing.
- **How**: the bits are moved in the pads' copies that gameplay reads, just after the game makes them (`h_rebind_pads`,
  runtime/rebind.h), not in nn::hid: that would move the menus' buttons too, which is what issue 82 asks to be rid of. Masks were not
  rewritten either: gameplay has sites that test the copies directly. Pause and Subscreen are read from the menus' copy, so
  `h_rebind_menu_pads` moves those two bits there while gameplay has the pad. A layout counts from Type A: `h_control_type` answers 0.
- **Prompts**: `h_prompt_number` and `h_text_symbol` (the HUD's lists are text with button tags, rebuilt every frame). The atlas
  is not touched. The Controller page's picture is one drawing with labels from a table by type, so Type A's table is written from the
  layout (options_row.c `labels_tick`). Face buttons and the three d-pad buttons share a label there, so an action on one of those
  is told by the panel and not by the picture.
- **Keyboard**: while the keyboard is what player 1 used last the layouts do not count (`nnpad_bind_live`): `[keyboard]` is its binding.
- **Checked in the running game on Linux**, with a virtual Xbox 360 pad through uinput (hidden window, copies of the save and
  config, `WT_REBIND_LOG=1`: every press as the pad has it and as gameplay gets it):
  - all 16 buttons give the bits of rebind.h;
  - Options, Controls opens the page; a press rebinds Dodge to LB, the file is written, Custom shows, the picture says Dodge LB and
    Weapon Switch RT;
  - A and B swapped: gameplay gets them swapped and every menu keeps Confirm, from the title through a chapter's notices;
  - R and ZR swapped, on the spider ride: the HUD shows Dodge RB and Massive Web RT; Dodge on a stick press and Massive Web on Start
    show those pictures;
  - Plus and Y swapped: Start does not pause, Y's button does, and Start still closes the pause menu. That run found the Pause path:
    before `h_rebind_menu_pads` Start still paused;
  - a key press turns the layouts off, and keycaps show; a line with a button twice is reported and ignored; a file of an older
    version gets the key added.
  `tests/rebind_test.c` holds the four types against 0x7100b22ee0; `tests/pcmenu_selftest.c` the page.
- **Confirmed by the user on a real pad** (a Steam Controller on Linux, 2026-11-01).
- **Not checked**: Windows (not built; the new code has no system calls of its own); Viola in gameplay (her
  layout was set from the panel and written, but no save here reaches her, so her moves, her prompts and `Not used` for her
  L and d-pad, taken from the picture's labels, were not seen); actual dodges and jumps on a rebound button were seen only as the
  bits gameplay gets, except Pause, whose effect was seen.
- **Left as they are**: the sticks (move and camera stay); what a cutscene's skip reads (the menus' copy: the pad's own Plus); the
  game's Restore Defaults on that page resets the save's types and not a layout (the page's Preset does).

## PC settings menu (2026-10-25)

An in-game panel for the keys of graphics.ini, drawn by the runtime over the game (the feasibility study's path: plumbing,
then a runtime overlay, then a tie to the game's menus). `runtime/pcmenu.c`, `runtime/nvn_vk_pcmenu.c`.

- **Open / close**: F1, or Start + Select on player 1's controller (L3 + R3 until 2026-10-31, which the game uses; seen at the game's own pad reads, `pcmenu_gate` in nnhid.c);
  B / Escape / F1 close it. Up / down choose a row, left / right change it (they stop at the ends), A / Enter go round;
  the mouse points at a row and clicks the value ('‹' for the one before). While it is open the **game is held** with the
  console's suspension (`g_guest_frozen`; by the code its sound queue runs dry: not heard, the runs are muted), the render thread presents the
  game's last picture again with the panel about 60 times a second, and the game reads an idle pad, also after closing
  until the buttons that closed it are let go.
- **A new version's graphics.ini** (2026-10-31): an update leaves `config/` alone and the old launcher installs it, so the game does it at start (`gfx_ini_refresh`, gfx_options.c): a comment or key of the defaults missing from the file makes the file the defaults with the player's values, then the player's other keys, the old file in `graphics.ini.bak`. A file with every line is not touched; a file named by `WT_GRAPHICS_CONFIG` / `WT_CONFIG` (tests, benches) never. Filling in a key changes nothing: a file with no keys and the defaults load to the same options.
- **Rows and how they apply**: display mode and window size (live on Linux through the window thread; Windows: at the
  next start), vsync (live: the present mode is chosen again and the swapchain made again, display.c's pacing chosen
  again; a display lock is let go live, a new one is only taken if none was tried in this run), cutscene frame rate
  (live: `game_cutscene_fps`, exported by the game library), anisotropic filtering and texture detail (`texture_lod_bias`; live: the sampler table is
  flushed, new samplers from then on; the old ones are kept to shutdown because cached descriptor sets may name them), aspect
  (live), internal resolution (**saved, applies at the next start**, marked on the row and in the status line). A key set
  by an environment variable (`WT_WINDOW`, `WT_VK_PRESENT`, `WT_CUTSCENE_FPS`, `WT_VK_SCALE`,
  `WT_TEXTURE_LOD_BIAS`) or by `profile = low` is shown greyed with the reason. Hook for a frame-rate cap (a study so far,
  above): one more row (with `optional`, it appears only when graphics.ini has its key) plus its live field in
  `gfx_option_set`.
- **graphics.ini writer** (`gfx_option_set`, `gfx_ini_get` in gfx_options.c): every line with the key gets the new value,
  the rest of the file stays byte for byte (comments, unknown keys, CRLF or LF), a missing key is appended, written
  through `<file>.tmp` and a rename; then the file is read again into a copy and the live keys are taken over.
- **Look** (redrawn 2026-11-01, section "Launcher and in-game look" below; the pearl segment alone over the game since
  2026-11-02): the whole window, its ground drawn on the CPU into BGRA when something changes, composed on the GPU every frame with the turning wheel over it (`pcm_gpu_draw`,
  below) and copied over the presented picture (never into the game's textures); Marcellus and Source Sans 3 subsets
  (SIL OFL 1.1) through stb_truetype.
- **The foot hints follow the prompts** (2026-11-02, Kevin's report): "Change" and "Close" show the button that acts as
  Pro A and Pro B on player 1's pad as the Button prompts and Face buttons rows say (`hint_btn`: a letter in a disc for
  Switch and Xbox, by letter or by position; Circle / Cross shapes on PlayStation; ENT / ESC key caps on the keyboard),
  and change at once when either row changes; swap_confirm swaps them as before.
- **The game's own Options screen** (2026-10-26; since 2026-10-27 seven native rows above it, next section): **a "PC Settings" row** on its Screen Display page, before Restore
  Defaults, opens the panel (A / Enter on it; the game's confirm sound; the panel's own first press is ignored, so the A
  that opened it changes nothing). Found without a run: the Options labels are messages of `messmenu.mcd` (MCD, in
  `ui/ui_menu_<lang>.dat`, not the PTD tables), their hashes are immediates in main, and they led to the screen's 25 row
  objects and its page tables (docs/RE_NOTES.md section 8). How it is built:
  - **Lift** (`lifter/recomp_eh.py`, `_options_row_patches`): the 13 adrp + add pairs that read Screen Display's 7 row
    numbers read them from a page the runtime maps after main's image (0x7105a00000), and its two row counts say 8;
    28 words, each original checked against the binary. Re-lifting changes one C file.
  - **Runtime** (`runtime/options_row.c`, at boot): that page with the numbers 18 .. 23, 25, 24; row 25 is an object
    whose method table is the Brightness row's (an action row) with two host methods: the label (message
    MENU_OPTION_LIST_PC_SETTINGS) and "decide" (the game's own confirm test and sounds; opens the panel, returns "used").
  - **Text** (`tools/wtbuild/src/text.rs`, setup step `text`): the message added to all 13 `messmenu.mcd` (spelled with
    each file's own glyphs: PC Settings / PC-Einstellungen / Paramètres PC / Ajustes de PC / Impostazioni PC /
    Настройки ПК / PC設定 / PC设置 / PC 설정; the Chinese and Korean "PC" from the files' Latin font), served as
    `mods/witchtime-pc-settings/romfs/ui_000.pkz`: the dump's archive byte for byte plus the 13 entries appended stored
    and re-pointed (185 MB; made in 0.3 s here, through `witch-time-game --pkz-dump`). Without
    the mod the row is named with the pause menu's "Options" and the log says how to make the text.
  The pause menu's hint (below) stays: it names F1 / Start + Select, which work everywhere.
  Runs (muted, hidden window, copies of the save and graphics.ini; `/tmp/shots/optionshook_*`): r3 with the virtual pad
  (WT_SCRIPT) and r4 with keyboard events (WT_KBM_SCRIPT): pause -> Options -> R x3 -> Screen Display shows the
  row (`optionshook_row_screen_display_en.png`); down x6 and A / Enter open the panel over the game's Options
  (`optionshook_panel_from_row.png`); down moves the panel, not the game; B / Backspace closes it, up / down then move
  the game's cursor (to the greyed Naive Angel Mode and back), A / Enter opens it again, B / Esc closes it (Esc = Plus
  reached the game only as an idle pad: no pause toggle), B leaves Options and the pause menu
  (`optionshook_pad_close_and_leave.png`). GameData.dat is written when Options is left: byte for byte the original in
  both runs; graphics.ini unchanged (nothing changed in the panel). Not seen: r2, the same keyboard script as r4,
  lost the key-up of the Backspace that closed the panel (the host's key state kept B down until the next Backspace,
  so the game read an idle pad for 17 s); three more Backspace closes (r4, a title-screen run with every SDL key event
  logged) released normally. Cause not found; it was in the synthetic-event test path, a real key was not tried.
  Labels, with an empty save and WT_LANGUAGE (the language of a save wins over it; title -> OPTIONS): zh-Hans,
  zh-Hant, ko, ja, de, fr, es, it, ru all show their label in the list's font, the Latin "PC" of the Chinese and Korean
  files included (`optionshook_labels_cjk.png`, `optionshook_labels_eu_and_fallback.png`); with WT_MODS=none the row
  reads "Options". From the title's Options the panel opened and closed as in a chapter; there, reaching Naive Angel
  Mode first shows its explanation (the game's code does that for row 23 when it is not greyed), which takes the input
  until B. Not tested: a real pad or keyboard (synthetic input only), en-GB / nl / pt (their files were changed and
  read back, not shown), Windows (not built).
- **Cost while closed**: one key test and one mask test per pad read, one flag read per present; nothing drawn, no thread.
  Not measured with a benchmark run.
- **Tests**: `tests/pcmenu_selftest.c` (the ini rewrite byte for byte in CRLF and LF files, duplicate keys, an appended
  key, live vs next-start keys, the rows' values, left / right at the ends, the panel at 1280x720, 1920x1080, 3840x2160).
  Game runs (muted, hidden window, copies of the save and of graphics.ini): the panel opened on the title by
  `WT_PCMENU_OPEN` and by the F1 key of `WT_SCRIPT` ('p'), moved through with the scripted pad and keys; vsync and
  cutscene_fps changed live (the next cutscene ran at 60: "runs at 60 (cutscene_fps = 60)") and written to the file (only
  those lines differ); a resolution_scale change flagged "applies at the next start"; anisotropic filtering 8 -> 16 and
  texture detail 0 -> -0.5 made the samplers again (the line in graphics.ini changed, nothing else); at resolution_scale 2.4 in a 3840x2160 window (4800x2700 pixels at 125 %) the panel is sharp and
  WT_WINDOW greys the size row. Through the pause menu: the hint appeared when it opened; F1 opened the panel over the
  game's Options screen, the scripted down / right moved the panel and not the game's Options cursor, the window size
  change made the hidden window 2000x1125 pixels (1600x900 at 125 %), and after closing B left the game's Options and the
  pause menu as usual. Pictures: `/tmp/shots/pcmenu_*.png` (title at 1.0, 4K at 2.4 with the next-start flag, the
  virtual-pad steps, the pause hint and the panel over the game's Options).
- Test aids: `WT_PCMENU_SHOT=<folder>` (every panel change: the next presented picture, panel included, as
  `pcmenu_<n>.bmp`; the swapchain gets TRANSFER_SRC when the surface offers it), `WT_PCMENU_OPEN=<s>`,
  `WT_PCMENU_LOG=1`.
- **With the keyboard and mouse branch (after the merge, 2026-10-25)**: the merged run that "did not close on the second
  F1" had script steps the kbm parser rejected (`RETURN`, `ESCAPE`, `W+2`: "kbm script: unknown input"), so Escape was never
  sent: F1 at 45 s opened, F1 at 55 s closed, F1 at 58 s opened, and nothing closed it again. Fixed on the way: (1) the
  idle pad after a close is kept per player until that player has let go (it was cleared by player 1 alone, so a keyboard
  on another player holding Esc = Plus would have opened the game's pause menu); (2) L3 + R3 did not *close* the panel
  from the keyboard (C / V): the panel's reader had no stick-press bindings; (3) the pointer position comes from the
  window's motion events (as the kbm key state), so synthetic events can click panel rows. Runs `k1`, `k2` (muted, copy of
  the save, synthetic window events only): Enter into Shibuya; a click captures the mouse; F1 opens and the log says
  "display: mouse released"; arrows move; `P840,298` + `MOUSE1` clicks the cutscene row's value (30 -> 60, written); Esc
  closes, the game reads Plus (0x400) only as an idle pad until it is let go (no pause menu: the frames after are
  gameplay), W / D / the mouse reach the game at once (`kbm: player 1 ... left 0 32767`); F1 / F1, F1 / Backspace, C + V /
  C + V open and close; after a close the mouse is captured again by the next click (windowed; fullscreen at once), as
  after Escape in play. Pictures: `/tmp/shots/pcmenu_kbm_k1_sheet.png`, `pcmenu_kbm_k2_sheet.png`.
- **Not tested**: a person with a real pad, keyboard and mouse (the pointer path ran on synthetic events only; a real
  pad's Start + Select and B not tried, only their keyboard bindings), a visible window made fullscreen (a size change of the hidden
  Wayland window was confirmed by its new pixel size; fullscreen was not tried), Windows (not built), HDR output (the panel is
  copied into the 8-bit picture; shots are refused there). Movies keep their clock while the game is held, so a movie
  catches up (drops frames) after the panel closes.
- Found on the way: `WT_LPROF` crashed the run once (glibc's `backtrace()` in the sampler's signal handler, interrupting
  a RADV driver frame without unwind information); not changed here.

## PC settings as rows of the game's Options screen (2026-10-27)

Asked for: a "PC Settings" **tab** in the game's Options screen with native rows. Done instead: **the same rows on the
Screen Display page** (the fallback asked for when a tab is not possible), below the game's own six:

| row | values | applies |
|---|---|---|
| Internal Resolution | 900p / 1080p / 1440p / 2160p | at once (nvn_vk_draw.c rs_apply; "Resolution scale, live") |
| Cutscene Frame Rate | 30 / 60 | at once |
| Vertical Sync | Auto / Monitor (display) / Timer (clock) / ON / OFF | at once |
| Display Mode | Windowed / Borderless / Fullscreen | at once (Linux; Windows at the next start, as the panel) |
| Anisotropic Filtering | Default (the game's) / 2x / 4x / 8x / 16x | at once (new samplers) |
| Texture Detail | -1 / -0.5 / 0 / +0.5 / +1 | at once (new samplers) |
| Aspect Ratio | Original / Stretch (later Fixed / Unlocked, next start; "Aspect ratios" below) | at once |

then "PC Settings" (opens the panel, which keeps window size and the values these rows do not list; F1 / Start + Select as
before) and Restore Defaults. Left / right go round the values with the game's sounds and key repeat (the game's own list
row), X resets the row to its default (the game's own "Reset Option" guide); a value of graphics.ini that is none of a
row's shows "Custom" (an extra value until left / right leave it). The game's Restore Defaults does not touch these rows
(its reset is the game's own Screen Display settings).

**Why not a tab** (main, docs/RE_NOTES.md section 8): the tab strip is its own layout, `option0011.uid`, which places four
instances of the tab layout `option0012.uid` at fixed x positions (-250, -80, 80, 250; L / R icons at +-380), and its class
(screen + 0x1d0) embeds exactly four tab objects (0xb0 bytes each, screen + 0x270 .. 0x480) with every method unrolled
four times (load, attach to slots 3..6, update, draw, select animation). The screen keeps the category (0..3) at
+0x40c8 and branches on it in about 17 jump-table switches; it wraps it with `& ~3` arithmetic in 7 places, and keeps a
cursor per category in a 4-entry array (+0x40e0) followed by other fields. A fifth tab would need: an element added to
a UID layout whose element format is only partly known (variable-length elements, key frames and links by index), a
fifth tab object outside the screen with host versions of about ten tab-strip methods, a fifth case in about 17 switches whose
jump tables the lifter resolves from the binary at lift time (it cannot take a case the binary does not have), mod-5 in
7 places, and a fifth cursor slot. Each part is possible in principle; together they are a large change to code that
cannot be tested without the game running, and it was not attempted. The rows are what the tab would hold.

How it is built:
- **Lift** (`lifter/recomp_eh.py`, `_options_row_patches`, 46 words, each original checked): the 13 adrp + add pairs read
  Screen Display's row numbers from the runtime's page (0x7105a00000); the 9 adrp + add pairs that read the 25 row objects
  (0x7101c2b1a8) read a longer table on that page; the list build reads the page's row count from the page (+0xffc) and
  the cursor wrap reads the count the list widget was given (`ldr w21, [x20, #0x28bc]`) instead of the constant 7.
- **Runtime** (`runtime/options_row.c`): the page holds rows 18 .. 23, 26 .. 32, 25, 24 (15) and the table; rows 26 .. 32
  share one method table copied from the Display Language row (a list row; fill, decide, button guide, refresh and the
  reset button are the game's) with its seven value methods ours (+0x38 label, +0x40 get, +0x48 set, +0x50 bank, +0x58
  value text, +0x60 count, +0x68 reset). Values go through `pcmenu_key_get` / `pcmenu_key_set` (pcmenu.c, the panel's own
  `set_value`), so graphics.ini is written with its comments kept and the live keys applied exactly as from the panel.
  When the panel opened from the PC Settings row closes, that row calls the game's list build (as Restore Defaults does),
  so the rows show what was changed in the panel.
- **Text** (`tools/wtbuild/src/text.rs`, setup step `text`): 8 labels (MENU_OPTION_LIST_PC_*) into the 13 `messmenu.mcd`
  and 21 values (CORE_PC_*) into the 13 `messcore.mcd`: a list row names the bank of its values (+0x50: crc32("core") for
  the language names, crc32("menu") for the control types), and only messcore has all digits (messmenu lacks 0 and 5-9 in
  every language). ON / OFF are the game's own CORE_SETTING_003 / 004. Each text is spelled with the file's own glyphs,
  preferring the list font and the Latin font 7 (another font's glyph is drawn at its own size: a Japanese グ came out
  too large); where a file has not the glyphs of a word, another word or the English one (the Chinese / Korean / Japanese
  files: VSync, Anisotropic Filtering, Aspect Ratio, Windowed, Frameless, Fullscreen; zh-Hans / zh-Hant "画面大小
  (Restart)"). ui_000.pkz in the mod now replaces 26 entries (ui_menu and ui_core, 13 each), 203 MB.
- **Without the text mod**: the page is the 8 rows of before (PC Settings named "Options", opening the panel); the log says
  how to make the text.

Runs (muted, hidden window, copies of the save and of the user's graphics.ini; synthetic input; `/tmp/shots/optionstab_*`):
- **Pad, title Options** (`title_rows_top_en`, `title_rows_bottom_en`, `window_borderless_en`, `resolution_changed_en`):
  every row changed with right / left and written to graphics.ini (only its line differs): aspect keep -> stretch,
  texture -1 -> -0.5, anisotropic 16 -> Default ("game"), window windowed -> borderless (the hidden window became 2000 x
  1125 pixels, desktop fullscreen) -> windowed, vsync display -> clock (pacing changed at once), cutscene 60 -> 30 (the
  menu dropped to 30 fps at once), resolution 1.0 -> 1.2 -> 1.6 -> 1.2 -> 1.0 ("applies at the next start", then "applied"
  back at 1.0). A on a row does nothing; X on a changed row restores its default (`reset_aspect_en`: Stretch -> Original,
  -1 -> 0); 15 rows wrap top <-> bottom (`cursor_wrap_15rows`).
- **Keyboard** (WT_KBM_SCRIPT, `kbd_panel_from_row`, `kbd_after_panel_esc`): Enter / arrows / F (= R) to the page, Enter
  on PC Settings opens the panel, Up + Right there sets aspect = stretch, Esc closes and the Aspect Ratio row shows Stretch
  at once; Left / Right then change the rows. The keyboard's X is MOUSE1, whose first click captures the mouse: it did not
  reset (not looked into further).
- **Pause menu in chapter 1** (Continue from the save copy; `pause_rows_en`, `pause_rows2_en`, `pause_back_to_game`):
  aspect, texture, anisotropic, vsync, cutscene changed and written; leaving Options wrote GameData.dat (new time stamp),
  **byte for byte the original**; SlotData untouched; B closed the pause menu, gameplay went on.
- **Languages** (empty save + WT_LANGUAGE, `lang_*`): ja, zh-Hans, zh-Hant, ko, de, fr, es, it, ru show their labels and
  values in the list's font; es / ru / it / fr / ja / zh-Hans again after shortening the values that overflowed (es
  "Personalizado", "Predeterminado"; ru "По умолчанию" and its label; the German "Automatisch" is now "Auto"), de (Randlos)
  and ko (전체 화면) again on the last build. **nl**: the game's own Dutch core text is empty (its ON / OFF and button guides are blank) and its messcore has
  no digits, so our values are partly blank there too; pt has the same files (not run). WT_LANGUAGE=en-GB showed the
  Japanese text: the game's defaults for a new save send en-GB, fr-CA and es-419 to Japanese (table at 0x71018541e4), so
  since issue #160 `nn::oe::GetDesiredLanguage` answers en-US, fr and es for them (`runtime/language_pick.h`,
  `tests/language_test.c`; empty save through the launcher on Linux: en-GB English, fr-CA French, es-MX Spanish). The
  `_gb` layouts are no longer reached.
- Without the mod (WT_MODS=none, `nomod_8rows`): the 8 rows, cursor wrap over 8.
- Tests: pcmenu self-test (the new key API: set / get by key, a value none of the row's refused, the file's lines), pad
  self-test 61/61, lifter check 382 + 25 words and 200 words / 4,000 cases: all pass.

Not tested: a person with a real pad or keyboard; Windows (not built); en-GB, pt; Fullscreen chosen from the rows (only
borderless); a profile = low or environment-locked key from the rows (the set is refused and logged, the row keeps its
value; not seen in a run).

## The goo and the dispatcher (2026-11-01; issue 92)

The green liquid of a dying giant Homunculus: 8 blobs of one 1272-index mesh, each drawn in 3 passes (vertex programs #620, #89,
#3747), for 121 frames. Its skinning vertex stage has 98 dispatcher cases and up to about 120 jumps, each one a trip through
`while (pc) switch (pc)`. RX 9070 XT, RADV: 5.65 ms a frame in those draws, whatever the resolution and on screen or not; an
RX 6600 on Windows gave about 63 ms a frame more (12 fps).
- **Vertex stages with no step back** (every target is known: BRA, the tokens, the BRX tables) run their blocks once, in order:
  `do { if (pc != N) continue; ... } while (false);`, and a jump leaves its block. Vertex stages with a real loop keep the
  dispatcher, and so do fragment stages shorter than 16 blocks, whose quad reads depend on how a quad's lanes move through the blocks (issues 100 and 107 below).
- **`invariant gl_Position` is the rule now** (`WT_VK_INVARIANT=0` off). #3747 is a colour pass with a depth test for equality
  after depth pass #620. Without the dispatcher between the sums the two compiled differently and #3747 lost a third of its
  fragments (8,327,501 to 5,541,822). With it the count is exact.
- **Measuring**: GPU timestamps come out in order, so 8 overlapping draws look like one slow draw and seven near zero.
  "wait for the GPU" also rises with another game on the GPU. Speedups of other programs in first runs on a new cache did not
  repeat (the same shaders, 4.1 and 82.5 us): compare later runs only. #4943 / #4945 went from 51 to 98 us a draw in one run
  and not in another; not explained.
- Not run on AMD's Windows driver, NVIDIA or Intel.

## The golden light and the dispatcher (2026-11-01; issue 100)

The light at the end of the prologue's last cutscene is the boss's gold cracks: vs #7759 / fs #7760, about 55 frames. fs #7760 is a
16-step parallax march over texture 2's alpha with an early exit at each step: 31 dispatcher cases and 47 jumps. RX 9070 XT, RADV,
1.6: 11 ms of the frame, peak frame 28.5 ms of GPU time; an RX 6700 XT on Windows fell to 16.5 fps there.
- **Long fragment chains run in order** too: a fragment stage with no step back, no SHFL and 16 blocks or more, which on the dumped
  stages is that march's six variants (#7756 to #7766). Same 100 frames: GPU time 11.6 to 5.8 ms a frame, peak 28.5 to 8.8, #7760
  0.59 to 0.06 ns a fragment. Long `SHFL` chains run in order since issue 107 (below); shorter stages stay because a wider test (1,644 stages,
  410 with an implicit-derivative sample after a jump) showed no clear gain outside this family, and a regression could be anywhere.
- Confirmed by the reporter (RX 6700 XT, Windows) on test build 54be236: no slowdown left.
- Not run on NVIDIA or Intel; RADV's whole-quad mode can hide quad bugs those show. The picture was checked by
  eye on shots 28 frames apart, not frame for frame.

## The clouds of erasure and the dispatcher (2026-11-02; issue 107)

Stutter on an RX 580 with many clouds of erasure on screen, worse at a higher `resolution_scale`. Each frame with clouds draws
about 40 tessellated and plain draws into the 520x360 targets (scaled with the picture, `rs_extra_class`), all through one
fragment stage family (#5318 .. #5438: 3D-noise octaves with hand-made derivatives). The stage has no loop, but it is cut into
26 to 49 blocks at its quad SHFLs, so it ran in the wave-uniform dispatcher with a header snapshot on every trip.
- **Fix**: a fragment stage with a shuffle, no step back and 16 or more blocks runs its blocks in order, like the vertex stages
  of issue 92. The snapshot of a shuffle's block is taken just before that block, between two blocks, where every lane of every
  quad is present; a lane that jumped ahead or reached EXIT waits there with its registers as they were, as in the dispatcher.
  Exactly these 64 of the 7,896 dumped stages change; all compile. Shorter shuffle stages keep the dispatcher.
- **Measured** (Linux, RX 9070 XT, RADV; Chapter 2's start from the issue-72 save, cutscene then the fight pattern, 230 s, A/B
  on caches of their own):

  | scale | cloud fragments | cloud draws, GPU | ns a fragment | longest draw | GPU ms in cloud frames, mean / p99 | whole run, mean / p99 |
  |---|---|---|---|---|---|---|
  | 1.2, main | 1,940 M | 10,809 ms | 5.57 | 1,681 us | 4.20 / 7.82 | 3.00 / 5.75 |
  | 1.2, fix | 1,830 M | 254 ms | 0.14 | 74 us | 1.97 / 3.03 | 2.04 / 3.78 |
  | 2.4, main | 7,321 M | 32,456 ms | 4.43 | 5,427 us | 12.07 / 18.76 | 7.45 / 16.93 |
  | 2.4, fix | 7,329 M | 954 ms | 0.13 | 258 us | 5.19 / 8.51 | 4.63 / 7.70 |

  Cloud frames: 0.3 M cloud fragments or more at 1.2, 1.2 M at 2.4. Other programs unchanged (#33 / #1710 2,031 and 2,058 ms,
  #1671 / #1693 1,868 and 1,860 ms). The clouds also draw at the title and in cutscenes, so the whole run gains.
- **Picture**: the cutscene's frames 3180 to 3410 shot every frame on both builds and on main twice: main against the fix differs
  as much as main against main (MAE 110-155 of 65535, the same pixels), so the clouds match within the game's own variation. The
  cloud wall in the fight looks the same. 0 Vulkan call failures.
- Not run on AMD's Windows driver (the reporter's), NVIDIA or Intel. `WT_VK_CLOUD_SCALE` still caps the clouds' scale.
## The volume light and the dispatcher (2026-11-21; issue 257)

A GTX 1660 Ti at 900p waits for its GPU in play and in cutscenes (20 to 30 ms a frame in the reporter's log). Per pass
(`WT_VK_PASSTIME`), the Chapter 1 ride on an RX 9070 XT spends 0.44 ms of a 3.35 ms frame in ONE draw into a 256x144
target: vs #33 / fs #1710, drawn every frame from the title screen on (the pair the clouds' table above already shows as
a large one). fs #1710 is the volume light: 22 samples of a 3D texture and of cube maps at an explicit level and 17
gathers, in loops (4 jumps back), 75 dispatcher cases and 122 jumps, 156 KB of text.
- **Fragment stages with jumps back run in order** when they have no shuffle (`mx_translate.c`, `loop_regions`): each
  stretch of blocks that a jump back covers is a `for (;;)` around its blocks, a loop inside a loop a `for` inside a
  `for`. A jump back sets `pc` and leaves its block, the rest of the stretch skips itself and the stretch runs again;
  the `for` ends when `pc` points outside it. One trip is one turn of the game's loop; the dispatcher made one trip per
  block. The step-back limit counts as before. 54 of the fragment stages a first run prepares change; all compile
  (8,024 variations, no refusal). `MX_VK_VERSION` 22: every player's stages are translated again at the next start.
  `WT_MX_LOOPS=0` (with a `WT_VK_CACHE` of its own): the dispatcher, as before.
- **Left alone**: fragment stages with a shuffle and a jump back, the larger family (about 1,300 of the variations a
  first run prepares): their quad snapshots are taken at the dispatcher's header with every lane of the wave in the
  loop, and a lane that left a `for` is gone. Tried with a `for` that the wave leaves together
  (`if (!subgroupAny(pc in the stretch)) break;`, 1,267 stages, all compile, the still scenes' picture right): the ride
  fell from 119.7 to 62.9 fps, so they keep the dispatcher (`~/.cache/wt-257/shader-shuffle-loops-slower.diff`).
  Vertex and compute stages: 12 vertex and
  1 compute stage with a jump back, and 45 compute stages with only forward jumps, were tried in order and changed no
  pass's time in the ride, so they keep the dispatcher.
- **Measured** (Linux, RX 9070 XT, RADV; the ride, `phase p100_GomoraSlider1`, about 2,350 draws at 1600x900, old and
  new in turn on caches of their own, second runs):

  | GPU ms a frame | dispatcher | in order |
  |---|---|---|
  | the frame (`WT_VK_GPUTIME`) | 3.35, 3.35 | 2.51, 2.50 |
  | pass 256x144, 2 colour (the volume light, 1 draw) | 0.431, 0.435 | 0.024, 0.025 |
  | pass 100x56, no colour (1 draw) | 0.094, 0.104 | 0.022, 0.021 |
  | pass 133x74, 1 colour | 0.038, 0.038 | 0.005, 0.005 |
  | compute dispatches | 0.460, 0.462 | 0.462, 0.453 |
  | pass 1600x896, 1 colour + depth (616 draws) | 0.901, 0.910 | 0.903, 0.894 |

  Earlier pairs of the same two forms gave the same (3.32-3.35 against 2.50-2.52). The training room: the volume light
  0.106 to 0.010 ms; the shop: the frame 1.87 to 1.70 ms.
- **Picture**: two still scenes shot every 300 frames at 60, ten shots a run, old and new twice each. The training
  room: old against old differs by 0.36 of 255 a pixel on average (0.9 % of the pixels by more than 24: the grain),
  new against old by 0.34 and 0.37. The shop (it moves a little): old against old 2.2 to 3.5, new against old 0.7 to
  1.2. The ride moves too fast for that (old against old 8 to 32); two frames side by side look the same, and the mean
  colour per shot stays inside the spread between two old runs. No device loss in the 30 runs.
- Not run on NVIDIA, Intel or AMD's Windows driver. The reporter's GPU time was not measured: whether this draw is as
  large a share there is not known.
## Shuffle-outside-loops shaders, alpha-test discard elision, and render-thread CPU (2026-11-22)

Two GPU shader-translator changes (`MX_VK_VERSION` 24) and a set of Vulkan render-thread CPU changes:

- **Fragment stages with shuffles AND jumps back (`mx_translate.c`, `WT_MX_LOOPS=2` default)**: inspecting all 4,383
  fragment stages prepared on a first run showed that 1,267 have both a jump back and `SHFL`, and **zero** of those
  1,267 have any `SHFL` or `VOTE` inside a loop stretch. When `loop_regions` confirms no `SHFL`/`qlead` lies inside any
  `[r_lo, r_hi)` stretch, the stage now runs in order (`e->loops = e->seq = 1`): top-level `qlead` blocks take their
  `mx_quad3` snapshots between blocks (as in issue 107) while each loop runs per-lane in a plain `for (;;)` with no
  `subgroupAny`/`subgroupOr`/`mx_qneed`/`switch (pc)`. `WT_MX_LOOPS=1` keeps them on the dispatcher; `=0` disables all
  loop regions.
- **Elide unused alpha-test `discard` in the default Vulkan fragment variant (`mx_translate.c`, `WT_VK_EARLYZ=2`
  default)**: 3,645 of 4,383 fragment stages emitted `if (!mx_alpha_ok(frag0.a)) discard;` with no `KIL`/depth/mask
  write, inhibiting hardware Early-Z / Hi-Z even when alpha test is off or `ALWAYS`. The default Vulkan variant omits
  that check and marks `out->early_tests = 2`, so `draw_prepare` selects the `MX_FO_NO_EARLY` variant whenever
  `R.alpha_func` is `1..7` or `R.ms[1] != 0`.
- **Vulkan render-thread CPU (`nvn_vk_draw.c`, `nvn_vk_m4.c`, `nvn_vk_pcmenu.c`, `nvn_gl.c`, `nvn_front.h`)**:
  - **4,096-entry direct-mapped texture handle cache** (`g_tex_hc`) shared across `tex_lookup`, `resolve_sampler`, and
    `OP_TEXTURES`, caching `VkSampler` (with `g_smp_gen` reset on PC-menu aniso/bias changes and a hash-indexed
    `sampler_get`), `dims`/`isint`, and the fully resolved `(VTex*, VkImageView, VkSampler)` gated by per-target
    `VTex.attach_gen` and `VTex.touch_gen` (`WT_VK_TEXMEMO=0` off, `=2` verifies every hit).
  - **O(log N) disjoint-interval CB lookups**: `cb_inside`, `cb_overlap`, `cb_kept_from`, `cb_kept_discard`, and
    `cb_new` use upper/lower-bound binary search on sorted non-overlapping live/kept intervals instead of walking from
    `addr - g_live_max` or scanning `0..g_cb_hi`; replaced `qsort` in `cb_kept_index` with inline shell-sort, skipped
    steady-state `qsort` in `tcl_build`, and removed duplicate `cb_pf_any`/`cb_live_upper` calls in `buf_ref` and
    `vrc_cb_touch` (`WT_VK_CBPF=2` checks exact equivalence).
  - **Split `R.gen` and targeted range invalidation** (`WT_VK_RING_RANGE=0` reverts to full invalidation): separated
    `R.ring_gen` (`c2_ref`), `R.tex_mem_gen` (bumped only when a write overlaps a texture cluster via
    `nvn_front_tex_cluster_hit`), and `R.vrc_gen`; targeted guest-memory writes (`OP_UPDATE_UBO`, `OP_CLEAR_BUF`,
    `OP_COPY_BUF_BUF`, counter reports, CB landings) invalidate only overlapping `R.acache` slots via tombstones instead
    of flushing all 8,192 entries. Static index buffers in `OP_DRAW_ELEMENTS` / `OP_DRAW_INDIRECT` now use `vrc_ref`
    (`WT_VK_VRC_IB=0` off).
  - **State shadowing and `draw_prepare` / `scan_list` cleanup**: cached `vin_describe` and vertex attribute masks with
    a 256-entry `vertex_vkfmt` LUT and no-op filtering in `OP_VATTR`/`OP_VSTREAM`; shadowed `vkCmdSetVertexInputEXT`,
    `vkCmdBindVertexBuffers`, `vkCmdBindIndexBuffer`, Set-1 `vkCmdBindDescriptorSets`, and `vkCmdPushConstants` under
    `dsh_on()` / `dsh_forget()`; added a 512-entry render-thread cache in `pipe_get`, `__builtin_ctz` bit-loops and
    cached per-stage Set-1 binding hashes in `draw_prepare`, and word-wise hashing + `D.has_vids` skipping in
    `scan_list`/`scan_draw`.
- **Measured** (Linux, Ryzen 7 7800X3D + RX 9070 XT RADV, `g120.ini`, interleaved against `33ece63` on warm caches):

  | Scene (`>1800 draws`) | Metric | Baseline (`33ece63`) | New | Change |
  |---|---|---|---|---|
  | Ride 900p (`p100_GomoraSlider1`, ~2,370 draws) | Batch replay (CPU) | 5.26, 5.30 ms | 3.37, 3.30 ms | **-36.8%** |
  | Ride 900p | Draw preparation (CPU) | 3.41, 3.44 ms | 2.11, 2.03 ms | **-39.6%** |
  | Ride 900p | Render thread busy (`WT_LPROF`) | 63.4% | 38.0% | **-40.1%** |
  | Ride 900p | Stream-ring copied / resets | 5,849 / 5,772 KB (8.8 rst) | 1,584 / 1,587 KB (2.0 rst) | **-72.7%** |
  | Shibuya 4K (`p120_ShibuyaScramble`, scale 2.4, ~2,110 draws) | GPU time (`WT_VK_GPUTIME`) | 6.98, 6.98 ms | 4.98 ms | **-28.7%** |
  | Shibuya 4K | Main lighting pass `3456x1958` (1,100 draws) | 0.896 ms | 0.344 ms | **-61.6%** |
  | Shibuya 4K | Batch replay (CPU) | 5.16, 5.29 ms | 3.33 ms | **-36.3%** |
  | Shibuya 4K | Stream-ring copied / resets | 6,507 / 6,697 KB (10.1 rst) | 2,203 KB (1.7 rst) | **-66.6%** |

  Isolation at 4K Shibuya (`>1800 draws`): `WT_MX_LOOPS=2` alone cut GPU time from `7.06` to `5.45 ms` (`-22.8%`), and
  adding `WT_VK_EARLYZ=2` brought it to `5.24 ms` (`-25.8%`). Local-variable `mx_wm` batching in compute shaders was
  also tested and reverted after regressing compute dispatch time (`0.447 -> 0.567 ms` on Ride, `0.399 -> 0.418 ms` at
  4K Shibuya).
- **Checks**: 0 failures on `WT_VK_CBPF=2 WT_VK_TEXMEMO=2`, 0 runtime Vulkan validation errors (`WT_VK_VALIDATE=1`),
  all C translator tests (`mx_loop_guard_test` including new A1/A2 cases, `mx_quad_test`, `mx_prev_test`) and 54/54
  `wtbuild` Rust tests pass. Still-scene screenshots (`p9a0_training`, `p9a0_shop`, 60 fps): `p9a0_training` matches to
  0.0006/255 (max 2) outside the two horizontally scrolling Enochian rune strips (0.36/255 full frame, matching
  old-against-old); `p9a0_shop` matches to 0.39–0.48/255 (0.21–0.36% >24). Not tested on Windows, NVIDIA, or Intel.
- **The variant for an alpha-tested draw is made ahead (2026-11-27, issues 257, 323)** (`nvn_vk_m4.c` `noearly_sibling`,
  `job_prep`, `pw_main`; `WT_VK_NOEARLY_AHEAD=0` as before). Since the discard elision above (`#276`, v0.14.0), nearly
  every fragment stage has `early == 2`, and a draw whose alpha function is `1..7` or that uses alpha-to-coverage takes
  a second variant, `MX_FO_NO_EARLY` (`nvn_vk_draw.c`). Only that draw asked for it, so the first such draw of each
  stage translated and compiled the variant with the game held. A v0.16.0 player's 28-minute log on a new cache
  (GTX 1660 Ti, Xeon E5-2643 v2): 529 holds, 19.3 s in all (250 stages made at a draw, 7.3 s; 264 libraries compiled at
  a draw, 11.5 s); the same player's v0.12 and v0.13 logs have 0 to 8 stages made at a draw. The variant is now made
  with its plain one: by the workers (`job_prog` and spawned fragment jobs, including non-GPL / GPL=1 / offline paths),
  with its library, and by the first-run preparation (`job_prep`), whose marker is named `..._int2ne_...` (keeping
  `_int2_` when `WT_VK_NOEARLY_AHEAD=0`) so an install prepared before this prepares once more.
  Linux, RX 9070 XT (RADV), `wtbuild perf-bench run cutscene 1.0` (title + Shibuya cutscene on fresh caches,
  `WT_VK_HOLDLOG=1`): before (`WT_VK_NOEARLY_AHEAD=0`) 115 holds / 775 ms (54 stages made at a draw / 698 ms, 57 stage
  libraries compiled at a draw / 38.5 ms, 100 hold lines with forced outputs `80000000`, prep 23.4 s / 6,271 variants);
  after 22 holds / 110 ms (4 stages made at a draw / 0 ms, 7 stage libraries / 0.1 ms, 0 hold lines with `80000000`,
  3,751 variants made ahead, prep 43.6 s / 10,073 variants); `WT_VK_GPL=0` after: 4 stages made at a draw / 0 ms, 0 hold
  lines with `80000000`, 3,751 variants made ahead, prep 40.3 s. `wtbuild smoke` passes; 60 fps, 0 device losses.
  Not run: Windows, NVIDIA and Intel; preparation time on the reporter's Xeon.

## Performance audit, first fixes (2026-12-05)

A static audit of the runtime and the build (seven subsystems, each finding checked by a second reader) gave these
small fixes; the larger ones (jump tables decoded at lift time, a fenced stream ring, NZCV in locals, movies read on
demand, constant buffers as uniform blocks on NVIDIA and Intel) are not done.
- `br` dispatch switches: `compile.rs` no longer counts their one-`case`-per-instruction lines toward the optnone
  threshold (RULES 2: every object compiles again). 61 functions at optnone before, 17 after; `f_7100682c60` (3.5 % of
  the main thread in the ride) went from 21,020 stack accesses to 8,479. Two files now take 145 s and 172 s on a
  7800X3D (the 900 s limit still guards); a full compile 326 s at the default jobs.
- `game.so` on Linux is linked with `-Bsymbolic-functions`: 30,285 PLT slots to 36, none for an `f_` / `u_` function.
- The first-run preparation: archive vertex stages no longer get the vertex + empty fragment library (`lib2`; no
  pipes.bin on this PC has a vertex stage drawn alone; a program handed over without a fragment stage still gets it in
  `job_prog`): 10,061 libraries for 10,070 variants. Compute stages that write images are made ahead too.
- `pipelines_v<MX_VK_VERSION>_<gpu>_<driver>.bin`: the old name piled every translator version into one file read in
  full at every start (219 MB, 792 ms before the device is ready, on this PC). This GPU's files of other versions or
  drivers are deleted at start; an unversioned file of the same driver is renamed once, so a player whose marker says
  "prepared" keeps its libraries. Other GPUs' files stay.
- The container index reads a file's magic before the whole file: B3's 57 MB of DAT archives were read at every start
  and thrown away (index now 0.0 s).
Linux, RX 9070 XT (RADV), `wtbuild perf-bench run cutscene 1.0` on a fresh cache with `WT_VK_HOLDLOG=1`, a busy PC
(load 4.4-4.8): preparation 56.3 s (10,070 variants, 14 workers), 26 holds / 101 ms (5 of them vertex stages with
forced outputs 8 or 10 that a worker was still translating, 92 ms: not prepared ahead, recorded for the next run),
59.6 fps, 99.5 % of frames at 60. Not run: Windows, NVIDIA, Intel, a second (marked) start.
## Performance audit, lifted code (2026-12-06)

Two of the audit's larger items, both in the lifter. With both switches off the lift is byte-identical to the one
before.
- Jump tables decoded at lift time (`lifter/jumptable.rs`, `WTBUILD_JUMP_TABLES=0` off): a function with a `br` used to
  get a dispatch switch with one `case` per instruction, so every label was a merge point. The bound (`cmp` + `b.hi`
  and kin, or an `and` mask), the read-only table and its load are now read back from the code: 3,584 of 6,688 `br`
  sites decode, and the 2,220 of 5,051 functions whose every `br` decodes switch over their table targets only. A
  target outside the function still goes to `call_indirect`.
- NZCV in a local `RcFlags fl` of each lifted function (`WTBUILD_NZCV_LOCAL=0` off), in the main lift, caves and the
  SDK lift: written back to `Ctx` at every exit (calls, `svc`, returns, branches out, the dispatch default) and read
  again after a call. Guest stores are `memcpy` that may alias `Ctx`, so clang kept every flag store on `Ctx`. The
  #322 and #343 guards now find their sites by instruction word, not by the lifted text (4 of 4 port guards applied).
- Build: a full compile 237 s / 1,798 s CPU before, 101 s / 791 s after (single runs on a shared PC); `game.so` 144.2
  to 109.2 MB; lifted C 409.6 to 383.9 MB; 17 optnone files, as before.
- Game, against origin/main a9c645f, interleaved, nothing else on the GPU (RX 9070 XT, RADV): shibuya 1.0 main
  3.36 / 3.27 to 3.11 / 3.12 ms a frame, MainJob1 3.01 / 3.01 to 2.85 / 2.83, all threads 11.9 / 11.6 to 11.3 / 11.3;
  cutscene 1.0 main 3.34 to 3.20, MainJob1 3.15 to 2.88, all threads 13.0 to 12.4. render and MainDraw unchanged;
  fps capped at 59.4 either way. No fault or exit code in about 27 minutes of play.
- Not run: each change on its own, tokyo, a CPU-bound setting, Windows. lifter-check still checks only the
  flags-on-`Ctx` text; the local-flag text is covered by the goldens and the game runs.

## Launcher and in-game look (2026-11-01)

One design language for the launcher's screens, the PC settings panel and the first-start screen, from the project's
design page (project files, `design/witch-time-design-language.html`; mockups `design/mockup-*.png`): a pearl ground
(#EEEDF2) crossed by an indigo panel (#1B1628) on a 22 degree diagonal with a stripe of runic text on its edge, lists as
a staircase of dark bars stepping down the diagonal, the chosen one a violet to lavender to white glow with a » chevron,
a clockwork wheel with ornate hands at the local time, a dark message band (one sentence) and a pale hint band (dark
glyph discs) at the bottom. Marcellus for titles, Source Sans 3 Regular and SemiBold for the rest; red (#E5334B) marks
a value saved for the next start. The launcher never names the game: the code name and the logo.

- **Launcher** (`launcher/ui/witch.rcss`, `launcher.rml`): every screen is absolute boxes on a 1280 x 800 dp stage. The
  diagonal is `transform: skewX(22deg)` on plain boxes; gradients come from a new `gen:grad` texture (up to four
  stops, `ui_render.cpp`); the pictures are 8-bit BMPs in `launcher/ui/img` whose palette carries alpha (premultiplied)
  in its reserved byte, read by `ui_render.cpp` itself (SDL3_image stays shimmed away): the wheel in seven layers
  (two rings, the base, three gears, the hub; light and dark sets) that turn as the design page's SVG does (rings 120 s
  and 160 s the other way, gears 10 s and 14 s; `@keyframes spin`), the two hands, the runic stripe, the logo. The title menu is a `data-for` staircase (`menu` in the model, `menu(i)` the action); the
  build screen's log hides behind Show log; the settings are the panel's own rows, names and values (`setting_defs()`
  in `app.cpp`, in the panel's order: Window size, Frame rate and Texture detail are new there; Face buttons is left out, it stays auto) under three
  tabs, Display, Graphics and Controls (Q / E or the shoulder buttons, `tab` in the model), each a staircase of rows. On
  the text-heavy screens (dump, mods, settings) the wheel is small, at the bottom left on the indigo side. Fonts:
  Marcellus, Source Sans 3 (`launcher/ui/fonts`, OFL); Cinzel, Cormorant and Barlow are gone.
- **PC settings panel** (`runtime/pcmenu.c`): the same stage over the whole window (the held frame is covered; the
  copy is opaque), the light wheel behind the rows, a lilac one on the indigo side, the rows stepping down the
  diagonal at both ends as the launcher's do, 460 wide, the last ending 50 from the edge (the Controls page's 18 rows
  with a smaller step and row), the chosen row's help in the message band, the state ("Saved; applies at the next
  start", a lock) under the rows. The pictures are `runtime/art/*.bmp` `#embed`ded; fonts
  `runtime/third_party/*-pcmenu.ttf` (subsets, OFL). The mouse map (`g_row_y`, `g_val_x0/1[]` a row, `g_close_r`)
  follows. The pause-menu hint is a slanted indigo bar.
- **The wheels turn** in the panel and on the first-start screen as in the launcher (2026-11-01): the wheel art is the
  launcher's seven layers a set (`runtime/art/wheel-*.bmp`, `wheel-dark-*.bmp`, 5.6 MB embedded). A frame is the
  cached ground (`g_pbg`: ground, wedge, the wheels' bases) plus the rings and gears turned by the clock
  (`wheel_turn`, `anim_t`: `GetTickCount64`), the hubs and then the words composed over it from two layers drawn once
  a version (`Layer`, `g_to`: `put` and `put_pre` draw into a layer while it is set).
- **Composed on the GPU** (same day, Kevin's ask): `nvn_vk_pcmenu.c` `pcm_gpu_draw`. The CPU draws only what changes
  with a version: the ground (`g_pbg`, and the first-start screen's numbers over `g_bg`) and the two layers; they go
  up in one staging buffer (`pcm_upload`, ground + hubs + words). Every present copies the ground into a canvas of
  the panel's size (B8G8R8A8_UNORM, so the stored values are the CPU's, whatever the swapchain's colour class), draws
  the moving parts over it as turned textured quads (`pcmenu_gpu_scene`: `art_blit` lists a `PcmSprite` instead of
  drawing while `g_emit` is set, so the geometry is the CPU path's own: the same box, turn, opacity, ring annulus
  and slanted clip; the hubs and the words are two more quads between them), then copies the canvas over the picture
  at the panel's place. One pipeline (dynamic rendering, premultiplied blend ONE / ONE_MINUS_SRC_ALPHA as `put_pre`,
  push constants, a linear sampler with a transparent border; the annulus and the clip edge are `discard`s in the
  fragment stage), 16 art textures uploaded once from `pcmenu_art_pixels` (the staging buffer freed at the next
  job), the layer textures made again at a new size (`pcm_gpu_canvas`, after `cmd_wait_all`). `pcmenu_gpu(1)` stops
  the CPU path's 30 frames a second; `WT_PCMENU_CPU=1` keeps it, and so does a refused pipeline (the log says which).
  The hint is still copied as drawn. Verified on lavapipe (`tests/pcmenu_vk/`: the GPU picture against the CPU
  composition at the same clock, under the Khronos validation layer, no messages): mean channel difference 0.05-0.07
  at 720p, 1080p and 800x450, the worst pixels at ring edges; the first-start screen the same (its only difference
  the minute hand, when the second changed between the two renders). Not run on a real GPU yet.
- The CPU path, kept as the fallback: `pcmenu_panel_size` draws a new frame up to 30 times a second, never more often
  than a frame takes (`took`), so the thread keeps half a core at most; `pcm_upload` copies it each time. Measured
  with the harness at -O2 on the cloud machine: 18 ms a frame at 1280x720, 36 ms at 1080p, 132 ms at 4K (about 8
  frames a second there; the rings move 3 degrees a second, the gears 36 and 26, so 4K is visibly stepped). The
  rotating blits sample only the ring's annulus and a picture's alpha box.
- **First-start screen** (`pcmenu.c` `draw_prep`, `nvn_vk_draw.c` `prep_first_hold`): drawn by the panel's code too
  (title, the count of stages and the time left, a slanted bar, the dark wheel, a pearl panel at the right), copied over
  the held frame by `pcm_vk_draw` (`pcmenu_kind` 3; `nvn_vk_pcmenu.c` `pcm_upload`). The 5 x 7 dot font and the
  overlay's own bar are gone from that screen (the thin loading bar of normal frames stays).
- **Motion** (2026-11-02, Kevin's ask; no footage of the game's menus could be viewed from here, so the timing follows
  Platinum's own account of their UI: a quick start and a gradual finish, `ease_out` = 1 - (1 - t)^3). The launcher:
  a screen's rows step in from the left one after another (`stair-in`, 0.35 s + 0.08 s a row; a section tab replays
  them with its own keyframe name), the halo and the settings' chevrons grow in, a changed value nudges toward the
  arrow pressed (`SettingRow::bump`), and a leaving screen steps out the other way in 0.22 s before the next shows
  (`App::go` sets `leaving` and `next_screen`; `tick` changes the screen). RmlUi inherits opacity rather than
  compositing it, so things that must vanish scale to nothing instead; `WITCHTIME_SLOWMO=<n>` slows every animation
  for a look. The in-game panel (GPU path only): `pcmenu_gpu_scene` draws the panel as sprites over the game's
  picture; while it opens (`PCM_OPEN_MS` 320) the segment slides in from the right with its wheel and the rows step in
  from the right one after another (40 ms apart at most, 0.24 s each); closing (`PCM_CLOSE_MS` 220) slides it out
  together, and the game goes on when it has. `pcm_gpu_draw` copies the picture under the panel into the canvas (the
  swapchain image when it has TRANSFER_SRC, else the HDR picture, which now has it) before the sprites, with the ground
  as one more texture; a second slanted edge and a band of rows are more `discard`s of the fragment stage. A slanted
  edge may start outside the window (`NOCLIP` is the sentinel for none, not a negative edge). The CPU fallback has no
  motion: the panel just waits the closing's time. Verified on lavapipe only (`tests/pcmenu_vk/vktest.c`'s fourth
  argument renders a moment of the opening or the closing over a gradient); not seen at speed on a real GPU.
- **The segment alone** (2026-11-02, Kevin's ask): the in-game panel lost its indigo wedge, the dark wheel and the title
  on it. It is the pearl segment right of the runic stripe, over the game's picture, which shows left of the edge
  (`pcmenu_gpu_scene` clips the ground at the edge whenever the renderer can start from the picture, so the steady panel
  is drawn over it every frame too); the title and its line sit at the top of the segment by the stripe, the rows start
  a little lower, the help wraps to two lines when the band right of the stripe is too narrow for one, and "F1 · Start +
  Select" moved right of the edge. The CPU fallback and a swapchain without TRANSFER_SRC cannot show the game there and
  fill the left with flat indigo (`stage_edge`). The first-start screen keeps its own stage.
- **Checked**: the launcher built here (SDL3 3.4.18 from conda-forge, RmlUi 6.3) and all five screens screenshotted
  under Xvfb with lavapipe; the panel, the Controls page, the hint and the first-start screen rendered through a
  stand-alone harness that includes `pcmenu.c` (1280 x 720 and 1920 x 1080). Not run: the game itself (no dump here),
  so the panel over a real frame, its input, and the first-start screen's timing are untested; a Windows build.

## Discord Rich Presence (2026-11-01)

`runtime/presence.c` shows the chapter, verse, difficulty, area and time in the chapter on a running Discord client, over its local IPC
(a socket on Linux, the Flatpak and Snap clients included; a named pipe on Windows). `presence_tick` in `game_shim_eh.c` publishes the state on
the game's thread once every 64 frames; a thread of its own sends a change at most every 5 s, so Discord can't touch a frame.
`discord_presence = off` in `graphics.ini` stops it. docs/RE_NOTES.md section 10 has where each value comes from.

The images are the game's, so the repo holds only their keys: they are uploaded to the Discord app, and a key the app lacks is dropped by
Discord without an error.

- **Measured** (Linux, scripted runs of the prologue and chapter 2, a stand-in for Discord logging every frame): the HUD's Verse 1 and 2 through a
  story scene in the fight, the results and the next phase; Expert and Standard from two saves; "Tokyo: Shinjuku" against the banner on screen; the
  area held across phases. On the real client: the card shown, one connection held for a 130 s run, and every activity accepted.
- **Time** is wall clock from entering the chapter, not the game's Play Time: it runs on through a pause.

## Recomp Achievements (initial support)

`runtime/achievements.c` vendors the [Recomp Achievements](https://github.com/elripalda/RecompAchievements) C SDK
(`runtime/third_party/rl_achievements/`) and exposes Witch Time's 50-achievement set (story chapter clears, difficulty
completion, Platinum & ∞ Climax Pure Platinum mastery, Golem & Rodin bosses, Witch Trials 1–3, and all weapons/Infernal
Demons; docs/RE_NOTES.md section 12; full list in [docs/ACHIEVEMENTS.md](ACHIEVEMENTS.md)) over `RL_SESSION`. Outside
RecompLauncher (`RL_SESSION` unset), every call is a no-op.

- **Live unlocks & existing saves**: `f_7100b2a6c0` (`h_chapter_record_save`), `f_7100b2c740` (`h_side_chapter_record_save`),
  `f_7100b2cf90` (`h_weapon_unlock`), and `f_7100b2d050` (`h_demon_unlock`) evaluate achievements live; `achieve_tick` also polls
  `f_7100b29be0` and the save bitmasks (`save_obj + 6492` / `+ 6496`) so saves loaded through `nn::fs` (`SlotData_*.dat`) report
  already-earned achievements right after `save_loaded` (Casual) and un-relifted builds still report unlocks.
- **Events list (after v0.16.0)**: unlocks are named events (`rl_ach_event`), the list is hosted by RecompLauncher from
  [docs/achievements.json](achievements.json) (written from `wt_ach_defs`, checked by `tests/achievements_test.c`); points follow the
  list format (5, 10, 25 or 50; 1,240 in all). v0.16.0 sent native ids and its own list.
- **Not tested**: no run against RecompLauncher itself, only the fake socket of the test; the list has not been uploaded.
- **Rich presence & Casual mode**: forwards chapter/verse/difficulty/area via `rl_ach_presence`, and marks the session Casual (`debug`)
  if a mutating `WT_DEBUG` command is executed.
- **Area** is blank after Continue until the next banner: a phase does not always raise one.
- **Not tested**: Windows was compiled, not run. Chapters other than those two come from the game's tables.

## Performance report (2026-10-26)

**Method**: `wtbuild perf-bench run <scene> <scale>` then `wtbuild perf-bench report <run dirs>` (`tools/wtbuild/src/perf_bench.rs`). Each run: a copy of the save, audio
muted, the committed `config/graphics.ini` (`WT_GRAPHICS_CONFIG`), output 1600x900 / 2560x1440 / 3840x2160 for scale
1.0 / 1.6 / 2.4. Frame times from `WT_FRAMETIMES`, GPU ms per frame from Vulkan timestamps (`WT_VK_GPUTIME=1` +
`WT_GPUTIMES`: the spans of the frame's command buffers), CPU ms a frame per thread from `/proc/self/task/*/stat` (the
`nvn_perf` lines, now on Linux too). The run records the load average and GPU busy % before and after and the other
processes with the GPU open (`meta.json`). It holds `/tmp/b3_bench.lock` while it runs and waits while someone
else's lock or any "Witch Time" process is there. Scenes: *shibuya* (the street fight, fight pattern from 40 s, 330 s),
*tokyo* (the earlier save, the heavy scenes, 700 s), *cutscene* (the Shibuya cutscene at `cutscene_fps = 60`, the frames
between the game's two frame-rate mode changes around it).

**Baseline** (build of c6b7bec + the tooling; load 2.5-6.6 from other programs, outside GPU busy 15-20 % at idle):

| run | frames | avg fps | 1 %-low | p50 / p90 / p99 ms | over 50 / 100 ms | at 60 | GPU ms p50 / p90 / p99 | CPU ms/frame: main, render, MainJob1, MainDraw | load before→after |
|---|---|---|---|---|---|---|---|---|---|
| shibuya 1.0 | 16801 | 59.5 | 43.8 | 16.7 / 18.2 / 22.8 | 0 / 0 | 92.6 % | 2.3 / 2.8 / 3.2 | 5.1, 5.8, 4.3, 1.9 | 4.5→4.3 |
| shibuya 1.6 | 16772 | 59.5 | 42.5 | 16.7 / 17.7 / 23.5 | 0 / 0 | 94.7 % | 3.8 / 4.4 / 4.8 | 4.2, 5.3, 3.7, 1.6 | 6.6→3.9 |
| shibuya 2.4 | 16912 | 59.7 | 48.7 | 16.7 / 17.3 / 20.5 | 0 / 0 | 96.9 % | 6.3 / 7.4 / 8.0 | 3.5, 4.8, 3.1, 1.3 | 3.4→3.5 |
| tokyo 1.0 | 17330 | 58.5 | 20.6 | 16.7 / 18.5 / 48.5 | 103 / 2 | 90.5 % | 1.8 / 2.6 / 2.8 | 6.3, 6.5, 5.1, 2.3 | 5.4→6.6 |
| tokyo 1.6 | 17840 | 59.5 | 53.0 | 16.7 / 17.6 / 18.9 | 8 / 0 | 98.6 % | 3.2 / 4.1 / 4.5 | 4.0, 5.0, 3.6, 1.4 | 2.7→3.4 |
| tokyo 2.4 | 17939 | 59.9 | 54.5 | 16.7 / 17.4 / 18.3 | 7 / 0 | 99.3 % | 5.9 / 7.1 / 8.0 | 3.4, 4.6, 3.3, 1.2 | 2.5→3.2 |
| cutscene 1.0 | 5415 | 58.9 | 38.0 | 16.7 / 18.8 / 26.3 | 1 / 1 | 87.3 % | 2.6 / 3.6 / 5.2 | 6.5, 5.3, 4.0, 1.9 | 4.3→5.4 |
| cutscene 1.6 | 5471 | 59.5 | 47.9 | 16.7 / 17.4 / 20.9 | 1 / 1 | 97.2 % | 4.9 / 7.0 / 9.0 | 4.1, 4.3, 2.8, 1.2 | 3.9→2.7 |
| cutscene 2.4 | 5248 | 57.1 | 40.3 | 16.8 / 20.5 / 24.8 | 2 / 1 | 82.6 % | 9.0 / 12.9 / 16.3 | 4.1, 4.3, 2.8, 1.2 | 3.5→2.5 |

**Read it with the load**: these ran one after another, not interleaved; CPU ms per thread changes about 2x between load
2.5 and 6 (the same scene), so the scale columns are not comparable with each other (the 1.0 runs had the most load).
Only interleaved A/B runs below are used for before/after.

**Bound**: every scene is CPU-side: no thread is near 16.7 ms a frame, and the late frames come from the chain main →
jobs → render → present (waits, not one busy thread). The GPU is under 8 ms at p99 everywhere except the 4K cutscene,
where 35 % of the late frames have over 14 ms of GPU: that one is partly GPU-bound.

**The items**:
- **4K cutscene at 57 fps**: GPU 7.45 ms a frame on average (`WT_VK_PASSTIME=1`): the depth prepass at 2458x1382 31 %,
  the 3456x1958 scene 29 %, a 2458x1382 R11G11B10 pass 12 % (cutscenes render from a 1024x576 base). New test aid
  `WT_VK_PASSWHY=1`: render passes are ended by `OP_TARGETS` in the replay (919k) and by `resolve_sampler` (391k).
  Keeping the pass open when the same targets are set again was tried and measured interleaved (2 + 2 runs): GPU p50 9.0
  ms either way, 84.5 / 84.2 % at 60 without against 83.5 / 83.7 % with (only 34k such repeats); not kept. Not fixed:
  with 15-20 % of the GPU busy from other programs, GPU p99 is about 16 ms. Scale 1.6 holds 97 % at 60.
- **The 80-105 ms frame** is the first frame after the game-over screen ("The Witch Hunts Are Over": the scripted fight
  dies about every 37 s, the checkpoint retry reloads the area, and the tessellated scenery comes back with it). GPU time
  of that frame is a normal 2.4 ms. The sampler (`WT_LPROF`) showed threads waiting on the `nobj` table lock (the main
  and job threads querying buffers and pools from `7100d0b7d0`), the jobs join and sync waits. **Lock-free `nobj`
  lookups** (`nvn_stub.c`): those frames 80-86 ms against 88-92 before (Tokyo 1.0; the lockfree run 59.8 fps, 99.5 % at
  60 at load 3). The rest is the game's own reload work in lifted code.
- **Trains of 45-50 ms** in `f_71007e1fe4` (a quadtree walk: four recursive calls, `h_morton_split32`, three other game
  functions, about 400 instructions of float code). A temporary timing wrapper: 60.6 ms per outer call with the register
  cache for that function (67 calls), 43.3 ms without (23 calls); the inputs differ, no clear gain, not kept. A host
  version was not written (large, much float state; hours and a correctness risk). The trains come at random (6, 15 and
  49 frames over 50 ms in three Tokyo 1.0 runs of the same build). Not fixed.
- No other hot spot stood out: render(host) is the top thread at 4.3-6.5 ms a frame.

## The render thread and the GPU overlap (2026-11-05; issues 132, 133)

Issue 133 (Windows, i9-10850K, RTX 5080, 3440x1440): 35 fps in Shibuya with CPU 19 % and GPU 51 %; issue 132: the Steam
Deck cannot hold 60. **Cause**: the render thread and the GPU took turns. Wherever the replay needed a result the GPU
writes, it submitted and waited for everything queued, the previous frame included, so a frame cost the replay's CPU time
plus the GPU's time and neither looked busy. Measured on the RX 9070 XT at the issue's shape (aspect 21:9, resolution
scale 2.4, the GPU at 11-15 ms a frame): frames whose GPU work took 14-16 ms were 98 % late, at 20 ms on average, though the
GPU alone fits in 16.7 ms. The sampler (`WT_LPROF`, waits sorted by caller) had the render thread 57 % in `slot_wait`: 33 %
in the batch-start `cb_sync`, 24 % in `indirect_src`. A Windows RX 6700 XT player's log shows the same (12.9 ms of GPU
wait in a 17.4 ms replay at 48 fps).

What B3 does in a Shibuya frame (`WT_VK_DRAWLOG` with the new DLI / DLG lines): the CPU clears a 0x14000-byte count
buffer (two, used in turn); the depth prepass's fragment shaders store each object's visibility into it; about 370
objects are then drawn as `nvnCommandBufferMultiDrawElementsIndirect` with `maxDrawCount` 1, the record in guest memory
and the count (0 or 1) in that buffer; about 240 of them are visible. Some frames add a particle draw whose record a
dispatch writes (4 indices, 5,000-10,000 instances, from a 120,000-byte index buffer). At the start of each frame the
exposure that the last frame's luminance pass stored (32 bytes) is copied into four views' constants with
`nvnCommandBufferCopyBufferToBuffer`.

The changes (`runtime/nvn_vk_draw.c`, one switch each, all on by default):
- **Counts and records read by the GPU** (`gpucount_on`, `WT_VK_GPUCOUNT=0` to turn off): a count that compute or a
  storing draw wrote in this batch is read by `vkCmdDraw(Indexed)IndirectCount` from the compute buffer (the one record goes
  to the ring, first index rebased); records written in this batch are read by `vkCmdDraw(Indexed)Indirect(Count)` straight
  from the buffer, with the whole NVN buffer from the index address on bound as the index range (`index_extent`, a locked
  walk of the object table in `nvn_stub.c`, kept and checked lock-free). A culled object now costs its draw preparation
  instead of a wait. Needs `drawIndirectCount` and `drawIndirectFirstInstance`; otherwise the CPU path as before.
- **No wait at the batch start** (`cb_defer_pending`, `WT_VK_CBLAZY=0`): in keep mode the last batch's compute buffers
  become kept without waiting (counted as written: a landing merges the bytes compute changed); a new `wserial` (the
  submission of a buffer's last write) is what a CPU read of a kept buffer waits for (`cb_kept_ready`); the next command
  buffer starts with a full barrier.
- **Overwritten kept buffers dropped** (`cb_kept_discard`, `WT_VK_CBDISCARD=0`): a clear, update or copy that covers a kept
  buffer whole drops it instead of landing it (the count buffer's clear waited for the GPU that way).
- **Buffer copies on the GPU** (`gcp_*`, `WT_VK_GPUCOPY=0`): a copy from a kept buffer the GPU has not finished (at most 4 KB)
  is an overlay; every ring copy of the destination is patched by `vkCmdCopyBuffer` in the slot's `up` command buffer, and
  the bytes reach guest memory when the source's writer has finished (oldest first, merged with a snapshot). Other CPU reads
  and writes of the destination, changes of the source and the game's fence waits settle first.
- **The fence, answered on the game's thread (2026-11-14)** (`nvn_vk_sync_done`, `WT_VK_SYNCJOB=1` as before): any
  compute buffer live or kept, or any GPU copy in flight, sent the game's fence wait to the render thread's job, which
  runs after the batch being replayed. B3 always has kept buffers, so the game stood at its fence for the whole replay of
  the next frame. Now only what the fence's own frame left behind does that: pending buffers (the batch before's), and a
  GPU copy whose writer is at or before the fence (`g_gcp_min`; `slot_poll` settles finished copies during a replay).
  An AYN Thor (Adreno 740, Turnip), a Shibuya street: 54 -> 59 fps. Linux, RX 9070 XT: the same frame rate at 60 and
  at `frame_rate = 120` (118.8-119.7 against 117.1-118.8); the log's `nvn_vk_sync:` line counts 0.5-1.9 such answers a
  frame. `WT_VK_CBKEEP=2` (a touch of a kept range ends the run on Linux) over 150 s of the street and a 9 minute run
  at 120: nothing. Not run: a fight with enemies, cutscenes, Windows, NVIDIA and Intel.
- **Less work per draw (2026-11-20, issue 257)**: three cuts found with the sampler (`WT_LPROF`) in the Chapter 1 ride
  (about 2,340 draws a frame at `frame_rate = 120`). The walks of the live compute buffers keep each entry's end beside
  its start and skip an entry that cannot hold or meet the range without reading its buffer (`g_live_end`; `cb_inside`
  stops at the first entry that starts above the range). The key of a texture descriptor set is mixed a word at a time
  instead of a byte at a time. And what the texture and sampler pools answer for a unit is kept while the pools and the
  handle stay as they were (`tex_lookup`, `nvn_front_pool_gen`; `WT_VK_TEXMEMO=0` asks every time): the bind command
  asks, the draws that follow read it. Linux, RX 9070 XT, three runs each way in turn: the render thread's replay
  6.18-6.33 ms a frame before, 5.54-5.68 after (a tenth less); the frame rate is at its cap either way on this PC.
  `WT_VK_TEXMEMO=2` and `WT_VK_CBPF=2` (both paths, compared) over the ride and 170 s of Shibuya: no difference found.
  Not run: Windows, NVIDIA and Intel, other chapters, a play by hand.
- **Texture write-watch questions by frame (2026-11-20, issue 257)** (`nvn_gl.c` `tcl_build`; `WT_VK_TEXCLUSTER=2` as
  before): the clusters a batch asks about whole were made of the ranges the batch before had checked. A frame of B3 is
  two or three batches that draw with different textures, so a batch found almost none of its textures in them and each
  asked for itself. They are now made of the ranges checked in this frame and the one before. The ride at
  `frame_rate = 120` (`WT_VK_PREPTIME=1`): 505-534 questions a frame before, 122-135 after (own questions 455-480 to
  under 1), `GetWriteWatch` 0.50-0.53 ms a frame to 0.21-0.22; the render thread's replay, three runs each way in turn,
  5.49-5.52 ms to 5.26-5.29. A movie (ev6106, jumped to with `phase pc80_MOVIE_ev7010`) plays and advances both ways.
  Not run: Windows (its `GetWriteWatch` refuses a range over the edge of an allocation; such a cluster asks texture by
  texture as before), NVIDIA and Intel, a play by hand.
- **A late frame no longer waits for one more tick, and the game's fence poll no longer stands behind the replay
  (2026-11-21, issues 156 and 257)**. Two waits of the game's threads that the logs of both reporters showed
  (`nvn_perf: ... pace`, `nvn_jobwait: ... with a timeout under 1 s`), each with its switch:
  - `display.c` `display_present_plan` (`WT_PACE_LATE=0` as before): after a frame that missed its tick the game was
    released at the NEXT tick, as behind a display with vsync and two buffers, so a game thread a little over n ticks
    per frame got n + 1 ticks: 30 fps for 17 ms at 60, 60 fps for 13 ms at `frame_rate = 120` (the 120 / 60 / 40 steps
    issue 156 describes), 20 fps for 34 ms in a 30 fps cutscene. It is released at once now; the next frame is due one
    interval after the missed tick, so nothing changes for a game that keeps its ticks.
  - `nvn_gl.c` `sync_poll_here` (`WT_SYNC_POLL=0` as before): B3's draw thread (MainDraw) spins on
    `SyncWait(sync, 0)` until an object's fence has finished (`0x7100b986d4`). Each question was a job of the render
    thread and stood behind the batch being replayed: 3.9 ms of every frame in issue 156's ride, 5.7 ms here with a
    slowed replay, and 398 jobs a frame with issue 257's GPU behind. While the render thread is busy the caller now
    waits on its own thread for the render thread's count of finished submissions to move, 1 ms at most, and answers.
  Measured on Linux, RX 9070 XT, the Chapter 1 ride (`phase p100_GomoraSlider1`, about 2,350 draws), two runs each way
  in turn, with test switches that are not in the tree (replay made 2.3 times longer, the game's thread 5 or 14 ms
  longer per frame; `~/.cache/wt-257`): at 120 with the slow replay 61.1-64.4 fps before and 71.2-72.4 after (frame
  time 13.9-14.1 ms on a replay of 13.7-13.9: the render thread alone sets it); with the game's thread slowed too
  62.3-62.8 before, 62.0-62.4 with the poll alone, 64.3-65.1 with the late frame alone, 69.5-69.8 with both; at 60 with
  a 20 ms game thread 30.0 before (15.5 ms of each frame asleep) and 50.2-50.3 after; scale 3.0 at 120 102-105 before,
  107.6-108.4 after. The game's speed is the same: the player moved 1185 / 1196 / 1190 units in 15 s of the ride at
  30 (before), 50 (after) and a steady 60 fps. Polls per run 6,000-10,000 both ways (the first form, an answer without
  a wait, made 32 million). Not run: Windows, NVIDIA and Intel, a display lock (the runs are hidden windows on our own
  clock), `latency = low / lowest`, a play by hand.
- **A recording thread (2026-11-20, issue 257; `WT_VK_REC=1`, off by default: a test)** (`nvn_vk_rec.c`): in the ride a
  quarter of the render thread's time is the driver's (RADV), most of it in the draw calls and the binds just before
  them. With the switch on, those calls and the simple state changes (15 + 14 functions, about 17,700 calls a frame) go
  through a single-writer queue to a second thread that makes them in order; every other call that records into,
  begins, ends or resets a command buffer first waits until the queue is empty (`rc_flush`, about 470 times a frame, a
  fifth of them find it not empty), and so do the DLSS, FSR 4 and frame generation hand-overs. The queue's counters sit
  on cache lines of their own and the writer hands over once per draw: without that it gained nothing. The ride at
  `frame_rate = 120`, off and on in turn: replay 5.93 / 5.54 / 5.61 ms a frame against 4.93 / 5.14 / 5.08. The
  recording thread spins while the render thread works (most of a core) and sleeps when the queue stays empty. With the
  validation layer: the ride, Shibuya, and Shibuya with `upscaler = fsr3`: no message but the old
  ShaderOutputNotConsumed one. Not run: Windows, NVIDIA and Intel (the driver's share differs there), DLSS, FSR 4, frame
  generation, a play by hand.

| Shibuya, 200 s | fps | at 60 | 1 %-low | p90 / p99 ms | GPU ms p50 | render: replay / GPU wait ms a frame |
|---|---|---|---|---|---|---|
| 21:9, scale 2.4, all off | 57.5-57.7 | 82.0-82.5 % | 44.5-44.8 | 19.8 / 22.4 | 11.9 | 7.5 / 6.9 |
| 21:9, scale 2.4, all on | 60.0 | 98.4-98.8 % | 51.2-52.8 | 16.8 / 18.9 | 10.7-11.9 | 3.5 / 0.04 |
| 16:9, scale 1.0, all off | 60.0 | 99.2-99.3 % | 55.5-56.2 | 16.9 / 17.8-18.0 | 3.2 | 4.4-4.5 / 1.6 |
| 16:9, scale 1.0, all on | 60.0 | 98.7-98.8 % | 53.2 | 16.8 / 18.8 | 3.2 | 3.3 / 0.01-0.02 |

(Two runs each way at each setting, interleaved. In the 2.4 runs with the change, frames with 14-16 ms of GPU work are
5-7 % late against 98 %. At 1.0, where this PC is far from either limit, the render thread's CPU time rises 0.3-0.4 ms a
frame (draw preparation of the culled objects) while its wall time falls 1.1-1.2 ms; slightly more frames end at 18.5-20 ms
(p99 18.8 against 17.8-18.0, the "at 60" share 0.5 points lower), fewer go past that (p99.9 20.6-20.8 against
22.3-22.7 ms).) Vulkan validation with synchronization validation (`WT_VK_VALIDATE=1
VK_LAYER_VALIDATE_SYNC=1`, 150 s of Shibuya): no hazard and no error from these paths. Screenshots every 600 frames,
switched on and off: nothing missing, exposure the same (the runs drift apart in game time, so compared by eye).

Tried and not kept: `WT_VK_SPLIT=200 / 60` (submissions at pass changes): +1 fps, frames with 14-16 ms of GPU still 93-95 %
late. The batch-start part alone: no gain, the wait moved to the count buffer's clear and then to the exposure copy (the
sampler showed it each time); only all four parts together free the render thread.

Not checked: Windows, NVIDIA and AMD's Windows driver (the paths were run on RADV only), the Steam Deck, other chapters
(indirect dispatches whose group counts compute writes still wait on the CPU; none in Shibuya), the OpenGL renderer (unchanged).

**Counts with more than one record (2026-11-09; issues 120, 156).** The demon rides, cutscenes and the title draw a few
objects with `maxDrawCount` 2: the count is compute's, the records are the game's. Those counts were still read on the CPU,
so in every such frame the render thread submitted and waited for the GPU once (`indirect_src` from the count read, found
with a test-only histogram of `slot_wait` callers), and the frame again cost replay plus GPU: a Windows RX 6600 log has the
Chapter 1 Gomorrah ride at 16 fps with 39 ms of GPU wait in a 54.5 ms replay. Now the GPU reads those counts too
(`recs_bounded`: every record's indices must lie inside the index buffer, since the ones past the count are bound though
never drawn; `WT_VK_GPUCOUNT_MULTI=0`: off). Measured in that ride on the RX 9070 XT at 1080p, scale 1.0: wait for the GPU
3.7-6.7 ms to 0.2-0.3 ms a frame, batch replay 19-25 ms to 15.6-16.9 ms, 4.1 to 3.1 submissions, GPU time the same
(4.4-7.8 ms). Not measured: Windows, AMD's and NVIDIA's own drivers, and whether the reporters' GPUs alone fit the frame.

**The exposure copies when the GPU is behind (2026-11-12; issue 156).** A v0.9.1 log from an RX 6800 XT (1440p, scale 2.4)
still had the ride at 22-26 fps in its busiest stretch: "GPU copies: ... 0.3-0.84 settled with a wait" a frame, 10-22 ms of
GPU wait in a 27-40 ms replay. The four exposure copies of a frame are overlays that read the kept luminance buffer
(`gcp_add`), and compute writes that buffer again every frame; `cb_new` then settled the overlays first, which waits for the
last frame whenever the GPU has not finished it. Now the slot's `up` command buffer, which runs before the dispatch, copies
those bytes into a slot of a small side buffer and the overlay reads the slot from then on (`gcp_src_rewritten`;
`WT_VK_GPUCOPY_SIDE=0`: off; the log line counts "moved to a side slot"). Reproduced on the RX 9070 XT only with the GPU
loaded by other copies of the game (Shibuya, 1440p, scale 2.4, on and off side by side under the same load): settled with a
wait 0.96-0.97 to 0.00 a frame, wait for the GPU 15.7-22.9 to 0.4-0.8 ms, batch replay 22-31 to 7-8 ms, 29-33 to 45 fps. A
test-only compare of the slot's bytes with the ones the wait would have read: 14,000 of 14,000 equal. Not measured: the ride
itself, Windows, AMD's and NVIDIA's own drivers.

## The lifted code for the player's own processor (2026-11-13)

After Astral Chain Recomp (same engine family, MIT), which builds its lifted code at `-march=x86-64-v3` and lowers the
table lookup to byte shuffles. Ours was built for any x86-64 (SSE2): each lane of a fused multiply-add was a call to
`fmaf` (31,067 vector sites and 3,409 scalar ones in main), each rounding a call, and `v_tbl` (18,201 sites) a byte loop
whose single-byte stores the next whole-register load cannot forward from.

- **The level** (`Target::cpu_level`, `tools/wtbuild/src/target.rs`): the compile step asks the PC it runs on, always the
  player's own: `-march=x86-64-v3` with AVX2 and FMA, `-march=x86-64-v2` with SSE4.2, nothing on an older processor
  (`WT_CPU_LEVEL=1|2|3` forces one; `build/logs/compile.log` names it). Only the lifted code: the runtime, built once for
  everyone, stays as it was. `-ffp-contract=off` stays, so nothing is fused that the game did not fuse. At v3 game.so
  has 41,684 fused multiply-add instructions where the baseline has 123,904 calls to `fmaf`.
- **`v_tbl`** (`runtime/neon.h`, with SSSE3, so at levels 2 and 3): one `pshufb` per table register. 4,000,000 random
  cases (every length, both widths, TBX, overlapping registers) equal to the loop at -O1 and -O2; a shuffle-multiply-shuffle
  pass 21.9 ns to 4.0 ns.

Shibuya, scale 1.0, 330 s, on the Ryzen 7 7800X3D, the two builds in turn (the first baseline run started at load 8.3,
right after a compile; the other three at 1.5-2.9):

| run | fps | at 60 | 1 %-low | p90 / p99 ms | CPU ms a frame: main, render, MainJob1, MainDraw |
|---|---|---|---|---|---|
| baseline | 59.9 | 97.1 % | 49.2 | 17.5 / 20.3 | 3.9, 4.6, 3.4, 1.4 |
| v3 | 60.0 | 98.3 % | 52.0 | 17.3 / 19.2 | 3.0, 4.2, 2.6, 1.1 |
| baseline | 60.0 | 98.4 % | 51.5 | 17.3 / 19.4 | 3.4, 4.1, 3.0, 1.1 |
| v3 | 60.0 | 98.0 % | 51.2 | 17.4 / 19.5 | 3.2, 4.3, 2.7, 1.2 |

The game's threads take about a tenth less CPU (main 3.4 to 3.0-3.2 ms, MainJob1 3.0 to 2.6-2.7 against the quiet
baseline); the frame rate is the same here, where this PC holds 60 either way. `tools/lifter-check` (`LIFTER_CHECK_CFLAGS`
adds flags): 695,403 cases, no failure at the baseline, `-march=x86-64-v2 -O2` and `-march=x86-64-v3 -O2`.

Tried and not kept: the host runtime at `-O2` instead of `-O1` (theirs is `-O2`; `link.rs`). Same game.so, the two
runtimes in turn, two runs each, all from a quiet PC: render(host) 4.2 to 4.1 ms a frame both times, 98.4-98.5 % against
98.4-98.6 % at 60, p99 19.2-19.4 against 19.0-19.1 ms. Too little for a change to code that every system's release shares
and that only Linux was run on.

Not checked: a slower processor (where the saving could reach the frame rate), level 2 in the game, Windows, other
scenes. Every player's game compiles again once. A build copied to a PC with an older processor stops at an illegal
instruction until it is compiled there (no check at start).

## Cutscenes on a slow disk (2026-11-05; issue 136)

Issue 136 (Windows, RX 6600, v0.7.0): a cutscene's first viewing freezes for 1-4 s, less the second time. **Cause**: the
game was installed on a slow disk, most likely a hard disk. Its pack reads took 25 ms per texture, where other logs show
0.2-3 ms, and the pipeline cache loaded at 146 MB/s. In each of the three watchdog reports the whole process used under
100 ms of CPU in 300 ms. The game's main thread sat at the first instruction of one lifted function after another, so
Windows was paging `game.dll`'s code in from that disk. Meanwhile, the three texture-prep workers were reading the BC7 pack
and FileContentsRead (the game's only reader) its archives.

**Change**: after the guest image is read, `runtime_init` starts a thread (`hostrt.c` `code_prefetch`) that reads the whole
game library in large I/O: `PrefetchVirtualMemory` over `game.dll`'s image, or `posix_fadvise(WILLNEED)` over `game.so` in
128 KB steps (one call reads at most the readahead size). The thread then touches one byte of every page of the lifted
functions and logs `code prefetch: ... s`, which measures the disk. `WT_CODE_PREFETCH=0`: off. The cost is about 150 MB
read once at start and about 119 MB of code resident.

**Emulated** on Linux:
- Setup: game files dropped from the page cache, and the game's reads capped at 150 MB/s and 300 IOPS (a user scope's
  `io.max`) from 24 s. The route is the issue-72 save's Chapter 2 start, an 83 s real-time cutscene that starts at 38 s
  when warm.
- Windows-style faults: page by page (`MADV_RANDOM`), locked once read (`MLOCK_ONFAULT`). Without the lock, MGLRU's
  reclaim under memory pressure faults the same pages again.
- The prefetch: samples of the game's threads waiting on a fault in `game.so` went 4-9 -> 0-1. Frame times did not
  change; this model charges a request, not a seek.
- The pack: the three workers read about 4.5 GB, the game's own loader 1.2 GB. With `bc7_textures = off` the cutscene
  started at 58 s (three runs) instead of 114-149 s. Two of those runs had no frame over 160 ms, and the third had two
  over 1 s (worst 1.4 s). With the pack, up to 9 frames went over 1 s, the worst 4.7 s.
- `WT_VK_RS_PREP=0`: no measurable difference.

On a hard disk `bc7_textures = off` is therefore the faster choice. The pack stays the default.

**The reporter's hard disk** (2026-11-05, a version before v0.8.1: no `code prefetch` line): with `bc7_textures = off` the log has no
watchdog report (three before), and the worst frame after loading is 0.8 s, at the cutscene's start (before: 3.7, 1.8 and
2.5 s). The three decode threads kept up on their 4-core i3-12100F: 17 of 3500 textures were not ready at their use.

**Decision**: the game does not turn the pack off by itself. A drive's seek-penalty flag is cheap to read, but USB
enclosures and RAID report it wrongly, and timing the reads depends on what the page cache holds, so the picture would
change from run to run. What off costs depends on the CPU, and this is one machine. Instead the launcher's Converted
textures row has **Turn off / Turn on**, which only writes `bc7_textures` and keeps the folder, and its note names hard
disks. Checked headless on Linux: the button flips the key both ways and the row keeps the focus.

Not checked: Windows (the prefetch only compiled there, and Wine reads the whole image at load anyway), the prefetch on
a real hard disk.

## Video memory over a session (2026-11-10; issue 153)

A GTX 1050 Ti (4 GB) log showed "device memory" climbing from 1425 MB to 3810 MB in 37 minutes. Measured on an RX 9070 XT
(RADV), 1280x720, scale 1.0, `upscaler = fsr3`, with the `nvn_vk_mem:` line added for it (every 600 frames: MB in blocks,
MB handed out, per class, and the driver's VK_EXT_memory_budget numbers):

| point of a 40 minute session | MB in blocks | MB handed out |
|---|---|---|
| title | 1472 | 1149 |
| Chapter 1, fight | 2688 | 2273 |
| back at Chapter Select | 2688 | 1496 |
| Chapter 3, fight | 3136 | 2730 |
| back at Chapter Select | 3136 | 1500 |
| Chapter 2, fight | 3456 | 3004 |

- **Not a leak**: what is handed out returns to 1500 MB at every Chapter Select. The climb is each chapter's own need plus
  the pool keeping its 64 MB blocks (`vmem_free` gives back only allocations above 16 MB): after a chapter 1.3 GB of the
  image blocks is free, but only 7 of 39 blocks are empty; the next chapter fills the free ranges first (5 % free at a peak).
  Nothing was lost to full free lists.
- **Chapter 2 alone needs 3.3 GB** in blocks (2.9 GB handed out) straight from the title. `bc7_textures = off` changes
  nothing: BC3 and BC7 are both 8 bits a texel, where the console's ASTC 8x8 is 2.
- **The budget was not acted on.** New blocks went to system memory only when the driver refused one (issue 22); a 4 GB
  card on Windows did not refuse at 3810 MB. Now a new block that would pass the driver's budget for its heap is treated
  as refused (`vmem_over_budget`; `WT_VK_BUDGET=0` turns it off, `WT_VK_BUDGET=N` is a test budget of N MB). Chapter 2
  with `WT_VK_BUDGET=2800`: 448 MB in system memory, the driver's count 2861 MB (its count trails the allocations),
  57.7 fps against 60.0 here. Not run on Windows, on NVIDIA or on a 4 GB card.

Left: a half-size option for the textures whose ASTC blocks are 8x8 or larger (the only thing that lowers the need).

## Aspect ratios: 21:9, 32:9, 9:10 ... (2026-10-28; experimental)

`aspect_ratio = 16:9 | auto | <w>:<h>` (graphics.ini, at the next start; `RECOMPS_ASPECT=<w/h>` wins): the game's own
picture at any shape. `auto` takes the window's shape at the start (its client size in pixels; borderless and fullscreen:
the monitor's desktop mode), told before the game starts (`gfx_aspect_window`, from `display.c` before the game's thread
runs). In game: **Aspect Ratio (next start): Fixed / Unlocked** (16:9 / auto), a row of the Options screen's Screen
Display page (it was the Original / Stretch row of `aspect`) and of the PC panel; `aspect` (Keep shape / Stretch) is the
PC panel's "Picture fit" now. Checked at 21:9: a 2100x900 window (2625x1125 pixels at 125 %) with `auto` gave the game a
2100x900 screen; the row showed Unlocked, left made it Fixed and wrote `aspect_ratio = 16:9` ("applies at the next
start"). Wider than 16:9 shows more at the sides (Hor+), narrower more above and below (Vert+); the interface stays
a 16:9 block in the middle (it is drawn with the same cameras). Checked on the title screen at 9:10, 1.85, 2.0, 21:9
(2100x900) and 32:9 (3200x900), resolution_scale 1.0 and 1.2; `aspect = keep` puts the result in the window.
**In game** (the save, `WT_PRESS=Z,25,3`, 240 s: title, Shibuya free roam, a radio-call subtitle, a cutscene, a summon,
the fight with the HUD; 16:9, 21:9, 32:9, 9:10; muted, frames every 600 saved): no crash, 10,177-10,282 frames presented
in each (the same as 16:9); the 3D view is Hor+ (32:9: much more of the street at the sides) or Vert+ (9:10: more sky
and street); the cutscene fills the screen (no bars); subtitles, "Break Free" prompts and the boss's bar stay centred.
**The HUD at the screen's edges** (`hud_area = screen`, the default; `16:9` keeps it in the middle): the UI layouts
(`ui/*.dat`, .uid) are in a 1280x720 space around the centre; each layout's root (element 0) has its place (health
-492, 269; gauges -572, -316; score 260, 297 ...). `0x7100c0ef04(layout, state, element, time)` evaluates an element
every frame (elements of 0x1b4 bytes from layout + [layout + 0xc]: position +0, +4 into state + 0x10; then its animation
tracks; found with a read watchpoint on hud0020's root in memory). The menus spanned 21:9 by being stretched (later:
"The stretched menus"; they are in the middle now). Override `ui_element` moves only a root of a layout
named `hud*` (its DAT archive found backwards from the layout in memory, once per layout) placed 200 or more from the
centre in the file, out by (720 * ratio - 1280) / 2. (Moving every such root pushed the Options rows, which their
screen places itself, off the left edge.) Checked at 21:9 and 32:9: health and gauges at the left edge, score, Verse,
combo points and the halo counter at the right; the pause menu and Options (Controller, Camera, Sound, Screen Display)
whole, no row cut; `hud_area = 16:9` as before. Elements placed by code (lock-on markers, damage numbers) were not seen
to move.
**In-game option**: "HUD Layout" (Full Screen / Centered) is a row of the Options screen's Screen Display page (after
Aspect Ratio; label and values in the text mod, all 13 languages: `text_strings.rs`) and of the PC
settings panel. It writes `hud_area` and applies at once (`game_hud_centre`, exported by the game library like
`game_cutscene_fps`). Checked at 21:9 with the virtual pad: the row shows Full Screen, right makes it Centered
(`pcmenu: hud_area = 16:9 (applied)`), and after leaving the menus the HUD is in the 16:9 area in the middle.

**Shaders for another scale or ratio, made ahead**: a run at 16:9 and resolution_scale 1.0 translates its fragment stages
without the screen scale; every other scale or ratio uses one other set (the factors are push constants), which the first
such run translated behind held loading screens. Measured on the 4-minute route (title, Shibuya, a fight; empty cache):
16:9 20.9 / 22.7 s of holds; 21:9 after that 29.5 s more (3,755 fragment stages; the driver's pipelines are a few ms of
it). Now (`nvn_vk_m4.c` `rs_pre_*`, `WT_VK_RS_PREP=0` off) each fragment stage of an unscaled run is copied and its scaled
translation written to the cache by one thread at the lowest priority, which waits while the workers have jobs or a fight
is near (without that wait it added 3-5 s to the 16:9 first run: 25.9 s twice). Measured: 16:9 first run 21.4 s of holds
(2,623 of the 3,755 made ahead in its 4 minutes; the exit line says how many); 21:9 after it 7.0 s (the 1,132 not
reached), against 29.5 s. Stages read from an older cache are queued too, so a 16:9 player's cache gets them over time.

**Movies** (1600x900 VP9, e.g. the opening `ev0000.webm`): drawn by one full-screen pass into the window texture that samples the
frame's Y plane (R8, 1600x900) and UV plane (RG8, 800x450); the game's draw call (`0x7100cd88a0`: x 0, y 0, the screen's
width and height to `0x7100cbbe50/60/70`) goes to empty functions. At 21:9 the picture was stretched (the moon an oval).
Now (`nvn_vk_draw.c` `g_movie_draw`) a draw that samples an R8 texture of the game's 16:9 screen size into a window texture
of another shape keeps a centred 16:9 box and the rest is cleared to black. Checked on the opening movie (a new game,
`WT_USERDATA` empty): 21:9 pillarboxed, the moon round, subtitles inside the picture; 9:10 letterboxed, the subtitles in
the black band below (they are placed by the screen's height, not by the interface's 16:9 area).

**Witch Time** (the full-screen effect): `RECOMPS_TEST_WITCHTIME=<s>[,<s>...]` (test only, `game_shim_eh.c`) starts it
at those seconds through the game's own start, `0x71007a2894(manager *0x710249c470, 0, 0, 0, 0, 0, speed 0.02, 180
frames, 0)` (the arguments of the dodge at `0x710039d86c`; found by the sound events `core_Mov_WitchtimeIn` and
`BGM_Witchtime_On` it plays), called from the main loop's clock between frames. In Shibuya at 70 s: the blue starfield
and darkening for about 3 s at 16:9, 21:9 and 32:9, over the whole width (no unlit band at the sides), its stars the same
size and shape at all three (not stretched); a few of them show the small crosses of the fractional pixel mapping (see
the dither above). **The dither** of objects near the camera (a fine checkerboard at 16:9) became a coarser pattern of crosses at 21:9: the
fragment stage samples a small tiled texture at gl_FragCoord / its size and discards against it, and gl_FragCoord was given
in the game's pixels, 1600 of them over 2100 image pixels. Now (`nvn_vk_draw.c` `g_fs_screen` / `g_fs_small`) a draw
whose fragment stage samples no screen-class image (scaled or kept at the game's size) and samples a texture of 64 x 64 or
less gets the image's own pixels (`mx_fcs` 1): the faded demon in Shibuya shows an even checkerboard again, at the
image's resolution (also at a resolution_scale that is not a whole number). Pause menu, Options and Witch Time
unchanged; the few X-shaped Witch Time stars are the game's own (the same at 16:9). **Not checked yet**: movies,
a real ultrawide monitor. 

**The chapter select's aim** (seen by hand on a 3440x1440 monitor, borderless, Unlocked): the aim ring sat right of where
the dart lands (290 units at 21:9, on the wall instead of the chapter's disc). The aim (`0x7100920570`) is a point on the
map moved by the stick, projected with the camera's viewport (1720x720 at 21:9: the screen getters' width), and kept on
screen by the screen's corners mapped back with `0x7100d02d70` / `0x7100d02d80`, which stay 1280x720 (+304 / +308 of the
graphics object; found with gdb on a run it starts, counting calls of the projection's users while the chapter select
is up). `0x710091c298` stores the aim's position on screen through `0x7100a6f5a0` for the ring, whose drawing takes it as
1280 wide. Overrides `screen_w` (only for the call at `0x71009207f8`: the getter's other 50 callers are not checked) and
`aim_pos` (x times 1280 / the viewport's width). Checked at 21:9 (scripted pad, the save's chapter select): the ring on
the disc at the start, at the right and top edges when pushed there, the dart lands at the ring (as at 16:9). `774b4c`
(below) read from the screen's ratio did not move or round it.

**The stretched menus** (the chapter select's ring an oval 1.34 wide at 21:9, its text, icons and prompts, the pause menu): the
game has two projections for the UI. In a fight its camera, which `h_camera_perspective` makes wider; on flat screens 0 to
1280 and 0 to 720 (`0x7100d07610`, one caller, `0x7100640218`), which filled the screen. Override `ui_ortho` gives the flat one
the camera's space: the 1280 x 720 in the middle, unstretched, with more around it (x -220 to 1500 at 21:9). So the menus are in
the middle now. What that needed besides:
- **Sprites in the UI's screen mode** (+0x4c = 1: the dims, 16 x 9 in `core0030`, 100 x 100 in `menu0103`) are as large as the
  screen by 1280.0 and 720.0, immediates: 32 loads in `eh.rs` `UI_SIZE_SITES` read `wt_ui_w_bits` / `wt_ui_h_bits`. Rust lifter
  only: the stand-in main of the lift test (`tools/wtbuild/testdata/fake_main/main.nso`) has none of them.
- **What is 1280 across in its layout** (size at the element's +0x1a4, kinds 1 and 2, not screen mode, not turned, within 30 of
  the middle; 1240 for thin bands): `h_ui_element` widens it. None has children. A whole screen keeps its shape and loses a
  little at the edges, except the capture types 1000 and 1021, which are the screen's shape already. The cutscene bars are
  this case. `h_clip_cmd` widens a rectangle over all of the 1280; only a heading's wipe clip is scaled (`ui_rule`), its child does not inherit that.
- **Turned a quarter** the same strips (kind 2, the vignettes of `menu0034`, `menu0040`, `menu1010` ...) have their length in y.
- **Named cases**: `menu000b` elements 1, 2 (a picture with a diagonal edge: the chapter select's banner and the Shop's two panels)
  scaled evenly around a point of the diagonal, which stays; `menu006a` 20 to 23 (Play History's side strips, and all four when
  narrower); `hud0430` and `hud0450` 2, 3 (the lines at the ends of their bands); `event0020` 7, 8 when narrower; `event0015`
  (the credits' ring of pictures, widened as a whole; not seen). `ui_name` keeps a signature of the layout, so another
  layout loaded at the same address is not taken for the old one, and it evicts instead of rescanning when full.
- **The capture effects** (types 1000, 1011, 1020, 1021): they copy the window to a texture and draw it back with u = UI x / 1280,
  v = UI y / 720, and u = 1 is the window's right edge. In the wider space that squeezed the picture into the middle 1280 by
  0.744, and 1021's shader (`uiradialchromaticwithblack`) paints outside 0..1 black. That was the Yes / No dialog, `core0030`
  element 25, its last: not a clip (a clip change did nothing). Overrides `capture_quad`, `gauss_quad` correct the rectangle.
- **Points of the 3D view placed on the UI** (a reticle, an icon and a small gauge, hud0340, hud0360, hud0380, and the off-screen
  arrow, hud0420): `0x7100626004` gives them in the camera's viewport, and they took that for UI x, 220 right of their target at
  21:9, and culled at 1280. `ui_pos`, `ui_w`, `h_screen_w`; markers kept on screen (`0x71009a81f4`, `0x71009b0444`) by `ui_w`,
  `ui_h`, `wt_ui_mark`. `h_screen_w` also answers the tests of a projected point (on screen? picks around the middle, the ray
  through the middle: at 21:9 the right quarter of the screen counted as off screen) and the stick-aim cursor (`+0x17c40`, half
  the getter's width at rest, so its ray left the middle), whose reticle (HUD `+0x173e0`) goes through `ui_pos`. Seen: enemy
  gauges on their enemies out to 97 % of the width at 21:9, clamped to the real edges at 9:10; the lock-on marker on its enemy at
  21:9.
- **Narrower than 16:9**: `target_h` as `target_w`, and the two `720` loads in `UI_SIZE_SITES` (`0x7100c1a808`, `0x7100c1a8f4`)
  that cut every plain dim at half the screen.
- **Movies** are a UI quad of 1280 x 720, so `ui_ortho` puts them in the box: the viewport the movie pass set squeezed them twice.
- **Screen filters** (the Clouds of Erasure's tint, a fight's opening): effect quads in front of the camera, sized for a 16:9 view
  (`vs` FNV `ad7d2a1f`, `044ea2e3`, strips into the half-size target that bloom reads), so they stopped at hard edges, two sets
  of them in a fight's opening. `stage_fnv` finds them, their viewport is as much wider. Their fragment stages read the screen
  by `gl_FragCoord`. Wider than 16:9 only, tested on the game's viewport height, as the pass grows with the scale. The Practice
  loading screen's haze is one too, though in the UI's flat projection (`vs` `9f4eba97`, x -8 to 1288, a gradient: a tone step of 5
  to 7 / 255 at columns 265 and 1885 of 2150). That stage is the game's general effect quad, also the world's and in a 128 x 128
  target, so it is taken only under a flat camera (`cb3_flat`, the camera's last row 0 0 0 1).
- **Game Over** (`hud0100`, children of el 2; not `vs 7871`, which only draws the dotted lines): plain sprites at alpha 0.2 in the
  1280 x 720's corners (el 17 to 20) and bands along its top and bottom, anchored at their ends (el 21, 22), a step of 56 levels at
  the old edges (hiding them measured it). They go to the screen's corners, the bands as much longer; the speckles (el 11, 12) get
  the rule's scale, as they drift 200 and their edge came to the 1280's.
- **The rule under a heading** (10 elements in 377 layouts, `ui_rule`): one nine-grid picture, `0x7100c1b25c` keeps its caps' size,
  so scale lengthens only the middle and the ornament stays. Half are wiped in by a clip whose rectangle cut them at the old left
  edge; a child inherits a kind 6 clip's position, not its scale. Left end by `ui_x0`, right end unmoved, the wipe starts at the
  screen's left. The tip goes with the line, away from the heading's text; on the Shop the parchment is drawn over it.

Found by a survey of the screens and an audit of the code (the capture UV came from reading `0x710097308c`, the squeeze from
measuring text against 16:9: 0.744 = 1280 / 1720, 0.5 at 32:9). Checked by screenshots on Linux at 21:9: chapter select, Chapter
Menu, Difficulty, Play History, Options, the Yes / No dialog, the Shop, movies, a fight of Verse 7 with its opening and gauges, the
ride's filter; at 32:9 the dialog; at 9:10 chapter select, Options, the dialog, a fight's HUD; at 16:9 the menus and that fight.
From `graphics.ini`: 21:9 at scale 2.0 (dialog, the ride's filter), 16:10 at scale 2.0 (Play History). On an empty cache at 21:9
the second start translated no fragment stage. The ride's prompts and HUD were seen at 21:9; the band of noise as its fight starts
is the game's own wipe, 16:9 has it too. Game Over at 21:9, 32:9 and 9:10: no step at the old edges beyond the picture's own (1.3
levels at most); the Practice loading screen at 21:9, also at scale 2.0: 0.7 / 255 at most; the rule at 21:9, 32:9, unmoved at 9:10.
UK English (`WT_LANGUAGE=en-GB`, a language with 144 layouts of its own) at 21:9: Main Menu, Practice, the ride; its Game Over not seen.
Not seen since: the verse result, the cutscene
bars on the ride (not in its first 110 s), the stick-aim cursor, Windows.

**The cutscene bars** (seen by hand on the spider ride, 3440x1440): the black bars are UI elements 1280 across, at y = -360 and
360 of `huda02a` (the ride) and `event0020`, so they stopped at the 16:9 block. `h_ui_element` widens those two by the
screen's ratio to 16:9, with the HUD at the edges or centred. Confirmed by hand on the ride; `event0020` was not seen.

**The HUD's gauges** (health, Demon Slave, enemy bars; seen by hand): their fill is a scissor, made by the UI's clip
element `0x7100c1dfe8` as (x + 640) * the target's width (`0x7100d02d90`) / 1280. Wider than 16:9 the UI is 720 * ratio
wide around the middle, so a full health bar showed 74 % (HUD at the edges) or 20 % (centred) at 21:9. Found by logging
the scissors per draw (16:9: `107 43 200 10`; 21:9: `0 43 268 10`), then gdb up from the game's scissor setter
`0x7100cf0e08` through its callback `0x7100c03880` (a pointer at `0x71024abb98`, taken at `0x7100c1e3b0`). Overrides
`target_w` (that width times 1280 / (720 * ratio), only for its two calls there) and `clip_cmd` (`0x7100d04414`, only for
its call at `0x7100c1e388`: the rectangle on the stack moved right by half the extra width before it is copied). Checked
at 21:9 in a Verse 3 fight: the scissors equal 16:9's, the three bars full, with the HUD at the edges and centred.
Wider than 16:9 only. **Verse results screen**: `hud0200` (main) and `huda07a` (Jeanne side missions) both place their root
(el 0) at (0, 0) while anchoring their backdrop and score rows at x = 640 (the 16:9 right edge), so `h_ui_element`'s
`>= 200` corner shift left them in 16:9 while the "VERSE #" badge (`hud0210`, el 0 at 560) moved out to the right edge.
`h_ui_element` now shifts `hud0200`'s root (and `huda07a` el 3, 4, 5, keeping el 37 centred at 0) right by half the extra
width when `hud_area = screen`; with `hud_area = 16:9` (or narrower than 16:9), `hud0200`'s 600 x 720 right-anchored
painted backdrop (el 26, 27; el 27, 28 in `en-GB`, matched by kind / type / size) scales uniformly around its diagonal edge
and `huda07a`'s 500 x 720 backdrop (el 3, 4) widens / tallens to reach the screen's edges. Verified against the real
`ui_hud*.dat` layouts across all 13 languages at 16:9, 21:9, 32:9 and 9:10; not yet checked by an in-game screenshot.

What it takes (found by reading main with `llvm-objdump` and by gdb watchpoints on the lifted code):
- **The screen size**: `0x710070a740(int *w, int *h)` stores 1600x900 (docked), `0x710070a760` 1280x720 (handheld);
  callers: the NVN window set-up `0x7100d0c990` (the window textures) and the per-frame docked / handheld check
  `0x7100cfdc50`. Host overrides `screen_docked` / `screen_handheld` (`runtime/game_shim_eh.c`): the height stays,
  the width follows the ratio. Alone, this squeezes or stretches the picture: the scene is still drawn at 1600x896 and
  put into the window texture.
- **The render-target heap**: from 1944x900 up the start-up failed (`HOST SIGNAL 11` at address 8 in `f_7100b845a0`:
  the main loop's object list was never made). The renderer set-up `0x710069c698` gave up when its 84th render target
  (`0x7100cfa5c8`, 1600x896) did not fit the heap the targets and the window textures share: 0x10400000 bytes, an
  immediate at `0x710069d164`, in the config passed to the graphics set-up `0x7100d01380` (+0x90). Override
  `gfx_setup` makes it grow with the width (21:9: 0x15600000, 32:9: 0x20a00000), and `r2_imports.c` tells the game it
  has as much more memory (it sizes its heap from that; the blocks it takes are fixed).
- **The cameras**: `0x7100cba90c(camera, fov, near, far, width, height)` sets a perspective with aspect = width / height
  (camera + 0x3d8; the projection is `0x7100cb9920`; +0x3d0 near, +0x3d4 far, +0x3dc vertical angle). Its callers give
  fixed 1280x720 (`0x7100624e10`, `0x7100c04b00`), 256 high (`0x7100646b64`), or their own. Override
  `camera_perspective`: a 16:9 size gets the screen's shape; narrower than 16:9 the vertical angle grows too
  (2 atan(tan(fov / 2) * (16/9) / ratio)), as in `camera_fov` for `0x7100cba97c`, the angle alone, which the scenes'
  cameras call every frame. All cameras seen on the title had aspect 16/9 exactly before.
- **The scene's resolution**: the game keeps making its scene targets at 16:9 sizes (1600x896, 1440x816 and their halves
  are immediates in `0x710069c698` and the dynamic resolution's code). The Vulkan backend makes those (a 16:9 shape,
  not the window's) `ratio * 9/16` times wider (`nvn_vk_draw.c` `rs_xstretch`, `rs_169_class`), on top of
  resolution_scale; scaling is on at 1.0 then too. `gl_FragCoord` takes an x and a y factor now (`mx_fcs`, `mx_fcs_y`;
  push constants 20 bytes; the fragment stages' hash key `rs1` became `rs2`, so a run with a scale translates its
  fragment stages once again: about two minutes of held loading screens, once). 21:9 at 1.0: 47 images scaled, 138 MB;
  at 1.2: 196 MB.
- **16/9 as a constant**: `mov/movk 0x3fe38e39` at 8 places (`0x7100706b70`, a getter; `774b4c`, `c2abe8`, `c30668`,
  `c81288`, `c826e8`, `ca8dd4`, `ca921c`; most divide it by a width / height). Reading all eight from the screen's
  ratio changed nothing on the title; they are left as they are (candidates if gameplay shows a screen-space effect or
  a pointer out of place). theboy181's 21:9 patch for 1.1.0 (one `fmov s1, #2.375`, made for emulators that stretch the
  picture) is at one of these.
- Measured at 16:9 without the key: the same pictures as before (two runs differ by 0.1 % of pixels, stars); the overrides
  only pass through.

Next: a run on a 21:9 monitor.

## Phones and foldables: other shapes and the Thor's CPU (2026-12-04)

Android takes the screen's shape (aspect_ratio forced to auto, `gfx_options.c`); the Thor is 16:9, so none of the aspect
work had run there. Simulated on the Thor with `adb shell wm size` (natural orientation: `968x2376` = a 2.45:1 cover screen,
`1812x2176` = a 1.2:1 inner screen; `wm size reset` after), the game run in place (`build/game.tbl`):
- 2.45:1 (`aspect_ratio auto: the window is 2376x968`): title, Practice loading, Shibuya with the HUD at the edges,
  subtitles centred, 60 fps. Every edit of the aspect work reaches `game.tbl` (an edit with no native form stops the table step).
- **Narrower than 16:9 the HUD stayed in the middle 16:9 band** (health a sixth of the way down at 1.2:1). `h_ui_element`
  now moves a `hud*` root in a corner (200 or more from the centre both ways) by `ui_y0`, as wider it moves by the extra
  width; `hud_area = 16:9` keeps it in the middle, and the HUD Layout row is shown on Android again. The ride's cutscene
  bars (`huda02a`, 1280 across at y = +-360) go to a taller screen's top and bottom as `event0020`'s shutter does (not seen).
- **Scene targets narrower than 16:9**: `rs_xstretch` is the ratio * 9/16 there too, so a 1.2:1 scene is drawn at 0.675 of
  the columns it had (it drew 1.5 times what it showed). GPU 15.2-16.9 -> 14.6-15.9 ms at the same draws, the picture's
  detail the same. The screen filters' viewport grows in y instead of x there (the taller camera); the Verse opening's wipe
  was seen whole, the Clouds of Erasure's tint not.
- Folding or unfolding during play: the game takes the new shape (below, "The shape while the game runs"). `density` is in
  the activity's `configChanges`: a density change would have made the activity again, which SDL takes as quitting.
- Touch controls: scaled by min(1, height / 400 dp, width / 700 dp), at least 0.6, and offset by the cutout's safe insets.
  On a 904x2316 screen at 420 dpi (a Galaxy Z Fold cover screen) they are 0.86 and do not overlap. A black strip of the
  status bar's height stayed at the top in that simulation (the window is made 55 px short of the screen in every `wm size`
  run, at 968 high it went away): not seen on a real foldable.

**CPU** (Thor, Shibuya route of `mid.sh`, scale 0.8; the route is the same frame for frame, so frame windows match
between runs; the numbers are means over 23 windows of 300 frames):
- simpleperf on the release build (`profileable` in the manifest): the render thread is 0.66 of a core, memcpy of the
  ring 9 %, replay 7 %, draw preparation 7 %, clock reads 3 % (58 ns a `clock_gettime`, 37 ns the raw counter: left as is),
  `vlay_number` 5 % (a memset, a 400-byte compare and two thread-local lookups a draw; the lock and a 400-byte FNV when
  layouts take turns). It now keeps each thread's last 16 layouts by a hash of the words in use: replay 10.6 against 11.0 ms.
- **Core placement** (`display_perf_thread`, a no-op on Linux / Android before): the game's threads, the render thread and
  the refresh clock on every core above the slowest class (`cpu_capacity`): p99 frame time 23.2 -> 21.1-21.9 ms, 1 % low
  43.9 -> 47.0-48.3 fps, CPU 26.7 -> 24.4 ms a frame; the render thread's replay is 0.5 ms longer (5 cores for all of
  them). Only the render thread pinned: no gain (p99 23.0). `WT_PCORES=0`: left to the system.
- Thread priorities are nice values on Android (`SetThreadPriority`, also for a thread created suspended). Alone: no change
  on this route; they keep the pipeline workers below the game while shaders are prepared.

Tried and dropped (GPU 13.83 ms on the route throughout):
- Depth clears as the pass's load op (Turnip logs "Disabling LRZ because 'CmdClearAttachments' at draw 0" about 2,500 times
  in a 95 s run with `TU_DEBUG=perf`): +0.19 ms of GPU. Most of the scene's draws skip LRZ anyway ("Skipping LRZ due to FS").
- A view format list for the compressed textures (mutable without a list, Turnip makes them linear): no change measured.
- `WT_VK_SPLIT` 60: as 20; 0: p99 25.4 ms, 1 % low 41 fps.
- The two passes without attachments (programs #5548, #1693: 1280x720 fragments writing 640x360 storage images) are
  2.0 ms of the 12.3 ms in a fight; they stay at the game's size (`g_rs_keep`).

**The shape while the game runs** (2026-12-04): on a phone with a hinge (`android.hardware.sensor.hinge_angle`) the app sets
`RECOMPS_ASPECT_MAX=2.75` (the widest cover screen, a Galaxy Z Fold3's 2268x832, is 2.73). The game's three window textures
and the render-target heap are made for that width at the start (`h_screen_docked` at `0x7100d0c994`, `h_gfx_setup`,
`aspect_extra`); the game only ever crops inside them. Its own docked / handheld change (`0x7100cfd9f4`: a latch at
`0x7104f1b9f0`, a 3-frame countdown at `0x710224b6e0`, then the screen getter, `nvnWindowSetCrop`, the window size at
graphics + `0x10cc`, its scene targets made again, the cameras that follow the window) does the rest, started without a mode
change:
- `display.c` `shape_poll`: `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED`, held 400 ms, 1 % from the shape asked for last, not wider
  than the window textures -> `game_aspect_want`.
- `h_ui_element` (the game's main thread, every frame) sets the latch and the countdown; the getter called at `0x7100cfdbdc` /
  `0x7100cfdc54` switches `game_aspect`, the shape every override reads, at the moment the game crops.
- What the game set up once for the old shape: the cameras `h_camera_perspective` gave it (pool `*0x71024ac350`, records of
  0x410: aspect +0x3d8, angle +0x3dc, size +0x3c8, changed +0x3f4) get the new one and their view again (`h_camera_view`,
  an override of `0x7100cba384`, keeps each camera's last view: the projection and the culling frustum are made there, and the
  fights' HUD camera gets its view once, at `0x7100c04b20`: its icons were culled); the UI's flat projection (slot 0) again.
- The renderer (`rs_aspect` reads `game_aspect`): images whose stretch or class changed are made again between two frames
  (`rs_apply`, 5 images per change); targets of the window's shape are found by the picture's shape, not the window texture's.
- Movies are centred in the game's window crop (the draw's viewport), not the whole window texture (handheld: a 720-high crop
  of a 900-high texture).
Tested on the Thor with `wm size` (16:9 -> 2.45:1 -> 1.2:1 -> 16:9 in a Shibuya fight, and the opening movie 2.45:1 -> 1.2:1):
the picture fills the screen about a second after each change, the HUD at the new corners, 60 fps. A start at 16:9 with the
wider textures: GPU 13.83 ms on the route, as without. Not run on a real foldable.

**Back from the background** (2026-12-04): Home and back left a black screen with the game running behind it (every present
failed, the swapchain never made again). Android gives the app another window, and the surface of the old one is lost:
`surface_current` (`nvn_vk_draw.c`) skips the present while there is no window and makes the surface and swapchain again
from a new one (or after `VK_ERROR_SURFACE_LOST_KHR`); `swapchain_create` no longer ends the game on a lost surface there.
The game keeps running while the app is away (as on the PC when minimised).

## HDR: Linux, and the scene's lights above white (2026-11-11; issue 180)

The HDR output of finding 147 (an HDR10 or scRGB swapchain, the game's 8-bit picture turned into light by one pass,
`nvn_vk_draw.c` `hdr_*`) showed the SDR picture inside an HDR signal: nothing was brighter than `hdr_paper_white`. And it
was Windows only. Now:

- **Linux** (`hdr = auto | on`): the same swapchains on Wayland. Whether the desktop's HDR is on for the window, its white
  and the monitor's peak are SDL's window properties, read at every present (`hdr_query`). The surface's format list was
  read into 64 entries and Mesa lists 81 on Wayland (9 formats in 9 colour spaces), so the HDR ones were cut off: 256 now.
  X11 offers no HDR swapchain. With `hdr = on` and the desktop's HDR off the white is 203 nits (BT.2408).
- **The scene above white** (`hdr_peak`, auto = 203 nits x the headroom the desktop says on Linux (issue 180: the white is 203 there, the reference the desktop shows at its SDR brightness), 1000 on Windows). The four tone map stages
  (`stage_fx` FX_GRAIN) get another translation while HDR is on (`nvn_vk_m4.c` `hdr_stage_text`, a part of the stage's
  hash per peak / white): the game's curve is a toe, a straight part and from `c4[20]` a shoulder that ends at `c4[16]`
  (in Shibuya the shoulder's size `c4[21]` is 0: a cut at white). The translation leaves it alone and multiplies the
  finished colour by one gain per pixel, from the largest channel: the shoulder with the same start and slope that ends
  at peak / white instead of at white, over the game's own value. So up to where the game's curve bends nothing changes,
  and the hue the grading gave a pixel is kept.
- **Where it goes**: the tone map's target is R11G11B10F, so it holds those values as it is. FXAA then draws it into the
  8-bit window texture (cut at white), the HUD goes on top, the present is as before. The HDR pass reads that frame's
  tone map target next to the 8-bit picture and adds what it holds above white, where the picture still shows the scene
  (where the two differ by more than 0.06 .. 0.25 it adds nothing: the HUD, a menu, the PC panel). No image of the game
  changes its format. A first version made the window textures 16-bit floating point instead: FXAA writes NaN where its
  four corners are black (0 in 8 bits, kept in floating point), and the HUD's additive parts summed to 2.2 times white.
- **Rows**: HDR, HDR white, HDR peak in the PC panel (the two brightness rows only while the picture goes out as HDR) and
  in the launcher's Graphics section, and all three in the Options screen's PC Settings tab. All three apply while the game runs.
- **Measured** (RX 9070 XT, RADV, KDE Wayland with the desktop's HDR off, `hdr = on`, white 200, peak 1000, Shibuya, the
  presented HDR10 image read back with `WT_HDR_SHOT=<frame>` and decoded): white is 199 nits as before; in two frames 0.24 %
  and 0.75 % of the pixels are above 205 nits, 0.12 % and 0.34 % above 400, the brightest 777 and 835 nits (930 with
  `hdr_gamma = srgb`): fires, muzzle flashes, the magic circle and its sparks. The HUD stays at white. A 1250x1000 window (bars above and below): the same
  places. Validation layer, 3,700 frames: no message from the pass.
- **Not done or not seen**: nobody has looked at it on an HDR monitor (the numbers above are a read-back). `hdr = auto`
  with the desktop's HDR on was not run. Windows was not built or run here (no SDK on this PC). Cutscenes, other chapters
  and FSR were not run with it. `WT_VK_CACHE=<an empty folder>` crashes in a preparation worker (`stagelib_ensure`) on
  this PC, also on the commit before this work: not looked into.

## macOS (2026-11-11; experimental, Apple silicon)

Built and run on a Mac mini (M5 Pro, macOS 27.2, Apple clang 21, MoltenVK 1.4.2 and SDL 3.4 from Homebrew), from a
checkout: `wtbuild setup` passes every step (compile 409 files in 4 min with 14 jobs, `game.dylib` 94 MB; the picture
book's program too), `wtbuild smoke` and `cargo test` pass. README, "Build (macOS)"; `tools/wtbuild/README.md`, "macOS".

Runs with a hidden window (`WT_SHOW=0`) and scripted keys, pictures from `WT_SHOT_EVERY`: first-run shader preparation
(8,024 stages, about 65 s), the title screen, the menus up to the story's start, the opening movie (FFmpeg) and the
prologue's first cutscenes in the 3D world, 300 s without a stop: 0 Vulkan call failures, 0 operations not implemented.
30 fps on the title and in the movie, as set; **60.0 fps in the prologue's scenes** (1 % low 54-56). MoltenVK has no
`VK_EXT_graphics_pipeline_library`, no dynamic vertex input and not all of extended dynamic state 3, so the renderer
takes its whole-pipeline path there (a first use can hold a frame, as on the GPUs of finding 116).

For every system, found there: `nvn_stub.c`'s object table hashed by the low 12 bits of a product, which only bits
3..14 of an object's address reach, so the 40,000 buffers at a regular stride shared a few hundred of its 4,096
chains; it has 65,536 chains picked by the high bits now (no measurable change in these scenes).

What macOS needed (`__APPLE__` in the runtime, `Target::MacOS` in wtbuild):

- **The window on the first thread.** AppKit works on the program's first thread only: `display_init` makes the window
  there, `boot.c` reads its events while it waits for the game's thread (`display_main_wait`), the render thread has
  its surface made there (`SDL_RunOnMainThread`), and the title is set there.
- **The guest's addresses.** macOS's allocator reserves 12 GB at a place it picks for every process between
  0x7000000000 and 0x8000000000, where the image (0x7100000000), the import area and the sdk (0x7500000000) go: about
  every second start it was in the way. `plat_guest_space` reserves the whole range first thing and, when it is taken,
  starts the program again in place (`execv`, some milliseconds a try).
- **16 KB pages.** The guest's pages are 4 KB: `plat_mprotect` gives access to every host page a range touches and takes
  it only from those it covers whole.
- **Write watch.** No userfaultfd: a watched region (the game's heap) is read-only until written, and the fault handler
  notes the page (`ww_signal` in `plat_posix.c`). Without it every texture was hashed on every use: 13-19 ms a frame
  and 45 fps in the same scenes (`WT_WW=0` gives that state back).
- **The largest shaders.** The translator keeps every register in a variable, MoltenVK writes the module out as Metal
  source as it stands, and Apple's Metal compiler gave up on the two largest fragment stages (535 KB of SPIR-V, 734,000
  lines of Metal: `XPC_ERROR_CONNECTION_INTERRUPTED`, "THE DRIVER REFUSED A WHOLE PIPELINE"). They are the scene's
  lighting pass: 18,000 draws were left out in ten minutes and the world was black but for particles and light shafts,
  which a side-by-side with the Linux build's pictures of the same scripted run showed (RX 9070 XT, RADV). Modules of
  128 KB and more now go through SPIRV-Tools' optimizer first (`vk_glslang_shim.c`, macOS only; `WT_VK_SPVOPT`): the
  same stage is 38,000 lines and compiles in 0.8 s, nothing is refused, and the pictures match.
- **Portability features.** MoltenVK's `VK_KHR_portability_subset` features (view swizzles, comparison samplers set per
  use, the samplers' LOD bias) are off unless asked for: asked for now, as every other supported feature is
  (`vkd_device_info`). The validation layer (Homebrew's `vulkan-validationlayers`, `WT_VK_VALIDATE=1`) named them;
  what it still names there: "Metal does not support disabling primitive restart" (a draw without restart whose
  indices hold 0xFFFF would break).
- **Shuffles in tessellation evaluation stages.** Metal has subgroup operations in fragment, compute and tessellation
  control stages only; MoltenVK refused the evaluation stages whose code has a warp shuffle ("Subgroup builtins are
  not available in this type of function"), two pipelines in Shibuya with 135,000 draws left out in 200 s. Where the
  device's `subgroupSupportedStages` lacks a vertex or tessellation stage, the translator now writes it as a warp of
  one lane (`MxIn.lone_lane`: a shuffle gives the lane's own value, a vote its own predicate; such stages hash apart,
  every other stage's text and hash are unchanged). Nothing is refused in Shibuya now; the tessellated objects'
  picture was not compared.
- **App Nap.** A program with a hidden or covered window and no sound has its timers held back by macOS: the refresh
  clock's thread woke up to 100 ms late (thousands of "refreshes slept through"), 24 fps in the Shibuya fight, in test
  runs with `WT_SHOW=0 WT_AUDIO_MUTE=1`. `display.c` now holds a latency-critical activity for the whole run
  (`no_app_nap`): 60.0 fps and 0 refreshes slept through in the same run.
- Fibers are a context switch of our own (ucontext is deprecated there); thread ids, timed waits, the memory map,
  `/proc/self/exe`, random numbers, the library names and the system font stand-in (Arial Unicode) have their macOS forms.

**Shibuya street fight** (the bench's scene and inputs, `tools/wtbuild/src/perf_bench.rs`, with a save copied from
the Linux PC; 1600x900): 60.0 fps, 1 % low 51-53, p99 18.9-19.5 ms, render thread 7.6 ms a frame (3.4 of it waiting
for the GPU; the Linux PC's RX 9070 XT run of the scene: 59.5 fps, 1 % low 48.8, 6.7 ms and 1.35). With
`frame_rate = 120` it runs at 109 fps on average (the slowest 300 frames 83 fps; the Linux PC's 120 run: 104), and the
prologue's scenes at 117: the Mac has about that much room at 60. What was tried against the render thread's GPU waits
and for the game's threads, 150 s runs of the prologue scene at the 120 target, each within the runs' own spread
(116.7-117.4 fps): `WT_OBJ_LOCKFREE=1` (the lock-free object look-up of `os_threads.c`),
`MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=0`, the wider `nobj` table below. MoltenVK lacks `drawIndirectCount`, so counts
compute wrote are read on the CPU there (a wait each); KosmicKrisp has it and waited longer.

**120 fps in the fight (2026-11-12).** `frame_rate = 120`, the same scene, 150 s runs, the fight's frames (4200 on):
109.8 fps on average before (the slowest 300 frames 83), **119.8 now** (the slowest 300 frames 113.5, the first of the
fight; all others 119.6-120.0); a save of the installed game on the Linux PC (a cutscene, then a fight) 110.9 -> 119.8.
The render thread's replay went from 6.8 to 2.7 ms a frame, its waits for the GPU from 3.7 to 0.1. A `sample` of the
fight showed the game's thread waiting 37 % of a frame for its fence and the render thread 27 % in `vkWaitForFences`:
- **A stand-in for `drawIndirectCount`** (`nvn_vk_draw.c` `gce_*`; MoltenVK has none, Metal has no such draw). B3 culls
  on the GPU: about 700 indirect draws a frame, each with a count of 0 or 1 a compute dispatch wrote. Reading the first
  count on the CPU submitted the frame so far and waited for all the GPU had queued. Now the record goes into the ring
  and is drawn with `vkCmdDraw(Indexed)Indirect`; one compute dispatch in the command buffer submitted just before
  (`up_cmd`) zeroes the instance count of every record at or past its count. What writes a count has to be in an earlier
  command buffer, so a count draw after a dispatch or a storing draw of the same one submits first (no wait). Records
  compute wrote with a fixed count are read by the GPU as on the other systems (they waited too). 109.8 -> 116.0 fps.
  `WT_VK_GPUCOUNT=2` takes this path on a device that has the real call; `=0` reads on the CPU as before.
- **The submission a storing draw is in** (every system). A compute buffer a draw writes (B3's light lists: two of
  130 KB a frame) had the batch's last submission as its writer, so landing it in the next frame, because the game had
  written into its range, waited for the whole previous frame on the GPU. `draw_prepare` now names the command buffer the
  draw is recorded in. 116.0 -> 118.7 fps, the waits 0.84 -> 0.04 ms a frame.
- **`MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=0`** is set at start unless the variable is there already (`display.c`):
  MoltenVK makes the Metal calls of a command buffer when it is submitted, 1.9 ms a frame of the render thread; with this
  on a thread of its own. 118.7 -> 119.8 fps, the game's wait for its tick 4.4 -> 6.9 ms a frame. It made no difference
  while the waits above were there. The log's frame times (taken where the replay ends) spread more with it (1 % low
  80 against 102); the presents are held for their tick as before: 12 of 12,631 frames came late in 120 s (125 with
  synchronous submits). Nobody looked at it on a 120 Hz display: this Mac's is 60 Hz and the runs had a hidden window.
- Tried and left out: `MVK_CONFIG_PREFILL_METAL_COMMAND_BUFFERS=1` (the game stops making frames when the fight starts),
  allocated descriptor sets instead of pushed ones (no gain), answering the game's fence wait once the replay is submitted
  (+2 fps; the game may read what the GPU wrote after its fence).
- At 60: 60.0 fps as before, the render thread 7.5 -> 2.9 ms a frame. Validation layer, 90 s of the fight: no error.
  `display_report` prints the held and late presents also without a measured vblank.

**Metal's shader compiles, ahead (2026-11-12; not played by hand with it yet).** A hand run
of a fight on a save from the Linux PC: 104 holds of the render thread, 8.3 s in all, the longest 340 ms, 98 of them a
pipeline made at its first draw ("significant stutter when new effects show up"). Where the time goes, the Shibuya
fight with empty caches (no `pipes.bin`, Metal's own cache in `$(getconf DARWIN_USER_CACHE_DIR)/com.apple.metal` moved
away; `WT_VK_HOLDLOG=1`): a pipeline whose fragment stage Metal had not compiled 139 ms (mean of 138), one whose
fragment stage it had compiled for another pipeline 15 ms (58). So `warm_main` (`nvn_vk_m4.c`, macOS; `WT_VK_WARM=0`
off, `=2` again) makes one pipeline with every fragment stage record of the cache, after the preparation, on one thread
while the game runs, and destroys it; a marker `compiled4_v..._<macOS build>_...txt` in the cache folder says it is
done. Every stage is compiled for five passes (`g_warm_pass`), the ones B3 draws with most (529 of the 704 pipelines
this Mac had recorded): opaque, depth only, blended, opaque without alpha, added.
- The fight as a first run (no `pipes.bin`), by what was compiled ahead; holds in all, and a pipeline with a new
  fragment stage and a vertex stage seen before:

  | compiled ahead | holds | new fragment stage, mean | pipelines over 60 ms |
  |---|---|---|---|
  | nothing | 20.6 s | 137 ms | 104 of 198 |
  | one pass of eight RGBA8 attachments | 8.7 s | 45 ms | 57 of 229 |
  | that and a depth-only pass | 7.4 s | 39 ms | 37 of 214 |
  | the opaque pass of the game and depth only | 6.1 s | 19 ms | 12 of 224 |
  | the five passes | 5.7 s | 17 ms | 11 of 225 |
  | everything (every pipeline of the fight in Metal's cache) | 1.8 s | 9 ms | 2 of 222 |

  The first three rows compiled every record of the cache; the last two before "everything" only the 173 fragment
  stages the fight uses (the same result in a minute instead of an hour). The longest hold 1,025 -> about 300 ms.
- Two things are compiled: the TEXT (160 ms a stage; MoltenVK leaves the colour output out of it in a pass without
  colour attachment, hence the depth-only pass: with both, every fragment text of the fight, 122 with a colour output
  and 26 without, was byte for byte one compiled ahead, `MVK_CONFIG_SHADER_DUMP_DIR`), and after it Metal's code
  generation, which is made anew for another attachment format or blend state (43 ms a stage and pass) and partly for
  another vertex stage. What is left at a first use is that part: about 25 ms a pipeline against 9 when all is cached.
- Vertex stages ahead (a depth-only pipeline of each): 20 ms each, no shorter holds; left out.
- It takes 7,662 records (this Mac's cache, several scales and settings) x 5 passes; a cache of one setting has about
  half. A run cut short starts again and finds its first part in Metal's cache (13 ms a compile). While it runs, a
  draw's own compile can stand behind one of these. Measured: the two texts of the 7,662 from empty 49 minutes; the five
  passes with those texts already in Metal's cache 23 minutes (three more passes: about 35 ms a stage each), so about
  an hour from empty for this cache. Metal's cache afterwards: 1.2 GB.
- Why one thread: Metal compiles one text at a time whatever the number of threads asking (13 workers: 880 ms each,
  `MTLCompilerService` on 1.2 cores; `MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION=1` changed nothing). Several
  processes do compile at once (12: 246 s for the 7,662), but each keeps its results in a file of its own
  (`libraries1.data` ...) and a lone process afterwards compiled everything again.
- Tried and left out: compiling a fragment stage when a worker makes it (the game hands over 3,750 before the first
  fight and draws with about 200; 703 were done by then and the draws' own compiles stood behind them: 28.8 s of holds).
- `shader_wait = skip` works there as elsewhere (near a fight a draw whose pipeline is not ready is left out): the
  fight with empty caches 108.0 fps on average against 70.7, 7 frames over 20 ms against 16, 1,663 frames with
  something left out. Not the default.
- Not checked: the game started from `Witch Time.app` (Metal keeps a cache per program; the marker is per cache folder),
  Linux and Windows builds of this change (the code is off there unless `WT_VK_WARM=1`).

**A native Metal renderer: measured, not built.** The renderer speaks Vulkan (`nvn_vk*.c`, 1.2 MB of C, and the shader
translator's GLSL to SPIR-V); a Metal back end would be a third renderer beside it. What it could win was measured
instead, in the prologue's 3D scenes at 60 fps (`sample`, 8 s, every thread; the game's own thread is the busy one):

| where the CPU time went | share of all busy time |
|---|---|
| the game's lifted code | 66 % (its main thread busy 93 % of the time) |
| the runtime (ours) | 16 % |
| Apple's Metal and GPU driver | 16 % |
| MoltenVK's own code | 2 % |

The render thread was busy 18 % of the time (runtime 8, Metal 6, MoltenVK 4). So the layer a native renderer would
remove costs about 2 % of the CPU work and none of the frame time: the frame is bound by the game's thread, and the
Metal driver's share stays whatever calls it. Shader and pipeline compilation (the first-run preparation, the holds of
a first use: 30 holds, 4.0 s in all in a 560 s run) is Apple's Metal compiler either way. The same run on **Mesa's
KosmicKrisp** (the other Vulkan driver on Metal, Homebrew's `mesa`, `VK_DRIVER_FILES=...kosmickrisp_mesa_icd...`) also
ran 400 s with 0 failed calls, but slower: 50-54 fps in scenes MoltenVK holds at 60, and it has no pipeline libraries
or dynamic vertex input either. With both installed the loader lists the GPU twice: `nvn_vk_init` takes MoltenVK
(`gpu = <number>` in graphics.ini picks the other).

**Launcher** (`launcher/`, 2026-11-11): builds with Homebrew's `sdl3` and `freetype`; its screens are drawn with Metal
(SDL's GPU API has no Vulkan there), and Play starts the game as a program of its own, as on Windows.
`witch-time --play` was run: it starts the game, writes `build/run/witch-time-game.log` and ends with it. The build
also makes `build/Witch Time.app` (the same program in a bundle, with the icon) for Finder and the Dock. The texture
conversion after a build is skipped there (the GPU reads ASTC). Its screens were not looked at: this session could not
take pictures of the desktop.

Open there:

- **Not played by hand**: no visible window and no controller were tried. Sound goes out through SDL's CoreAudio
  stream (252 of 300 s with sound in the log) but nobody listened to it. Controllers go through SDL's macOS drivers
  from the game's own threads, untried.
- Stopping a run while it loads crashed in two places, both fixed: `vkd_shutdown` read the vertex stream table before
  its first use had made it (any system), and the panel's shutdown submitted commands recorded for images already
  destroyed, which MoltenVK encodes at the submit (now submitted before the images go).
- No release: no prebuilt runtime, no bundled compiler (Apple's linker wants the SDK for `game.dylib`), and the `.app`
  only works inside `build/`. The launcher's screens, its Build button and its folder dialog were not tried by hand.
- `shortcut:` a protection the guest sets inside the watched heap is lost at the first write there; `kill -USR1` stack
  dumps, `WT_LPROF` and the per-thread CPU times of the frame-rate line are Linux only; converted BC7 textures
  (`wtbuild textures`) were not made or measured (the GPU has ASTC).

## Debug commands (2026-11-14; a test aid)

The game has no debug menu (docs/RE_NOTES.md section 11), so the game library takes commands from a file: `WT_DEBUG=<file>`. The
file is read and deleted whenever it appears (checked every 8 frames, on the game's thread), one command a line, each answered in the
log with `debug:`. Without the variable nothing runs.

| command | does |
|---|---|
| `phase <sub-phase>` | goes to a phase from anywhere, the title included: `phase p9a0_training`, `phase p120_ShibuyaScramble`, `phase pc20_ChapterSelect` (`phase <number> <sub-phase>` for a name that does not start with its phase) |
| `spawn <object> [n] [x y z]` | n of an object (`em0010`, or `20010`) at the player plus x y z (default 0 0 3), once its files are loaded |
| `effect <n> [object] [x y z]` | plays effect n of the common effect file, or of a loaded object's (`effect 12 wp1090`), on the player |
| `pad <bits> [frames]` | holds player 1's buttons (hex, the game's bits: 10 A, 20 B, 40 X, 80 Y, 100 Plus) for 8 frames, in gameplay and menus |
| `pos`, `warp <x> <y> <z>` | the player's position |
| `phases`, `objects [prefix]` | lists the sub-phase names main holds, and the object classes (`objects em`) |

Run on Linux (RADV, hidden and muted, a copy of the save): from the title, `phase p9a0_training` loaded the training room, `pad 20`
closed its tutorial, `spawn em0010 2` made two enemies that attacked; `effect 741`, `599`, `55`, `12 wp1090` and `60 wp1090` drew
their effects and `effect 3 em0010` (file not loaded) answered "not played"; `phase p120_ShibuyaScramble` then loaded Shibuya, where
`spawn em0030 3` made three. Not tried: a sub-phase in the middle of a chapter that expects the state of the one before it, objects
other than those two enemies, Windows. A spawned enemy is in no verse, so a fight's end does not wait for it.

## Fixes to the game's own data (2026-12-05; issue 356)

Issue 356: on Color My World's charged Heel Stomp, Madama Butterfly's legs stomp without a whoosh; the reporter says the
Switch game does the same. Sound cues are data: each motion `X.mot` of an object has `X_<n>_seq.bxm` files (PlatinumGames'
binary XML) whose `<SeTrack>` lists `<Seq StartTime EventName PartsNo .../>`.

- Color My World is `plcombo_wp1090.csv` (core): `BFK` is `PL0000_432A`; Kick let go inside its Flag0=512 window
  (0 to 0.333 s) gives `432C` (plain), held past it `432B` then `432D` (charged); in the air `4350` / `4352` / `4353`.
- `pl0000_432d_0_seq` spawns the limb with FreeArg 181: dispatcher `f_71004ee9c4` -> `f_710050f978` id 180 (table at
  0x7101837676) -> action 46 -> `f_71005143f8` plays `ET0066_432d` (in the air: 225 -> 224 -> 75 -> `ET0066_4353`).
- `et0066_432d` and `4353` (`et/et0066.dat`, `et_000.pkz`) have eight stomps (AttackTrack at 0.533 to 2.1 s, legs
  PartsNo 20 and 4) and only two cues, the portal and one `et0065_Wsh_Sting` at 0.1 s as the legs appear. The plain
  `432c` / `4352` have one hit at 0.117 s with that whoosh just before it; the game's other multi-stomp leg motions
  (`et0066_4236`, `429b`) play `et0065_Wsh_RushSting` two frames before each hit, on the hitting part.
- Not on this path: `pl0010_0119` (Heel Stomp of `plcombo_wp3060.csv`, the moveset the Chapter 1 test save ran, no hold
  branch) and its `_9` seq sets, which are chosen by `SEQNO_9` in the eminfo tables of enemy Bayonettas
  (`f_7100348f84`); `et0063`'s 0c02 / 0c03 / 0c04 (one three-limb volley, by design one whoosh stream).

`wtbuild`'s `text` step makes the fix from the player's dump (`src/fixes.rs`): `et/et0066.dat` through the game's own
decoder, a `et0065_Wsh_RushSting` two frames before each hit of `et0066_432d_0` and `et0066_4353_0` (the existing cue
copied, time and PartsNo set), written as the loose file `mods/_witchtime-fixes/romfs/et/et0066.dat`; only those two
members change (74 in the file). A dump whose file has another shape (a whoosh already at the hits, a file that does not
read back as it is) is logged and left as the game has it. Mods are layered by name, the last wins: a player's own mod of
`et0066.dat` whose name starts with a letter wins over it; `[mods] _witchtime-fixes = off` turns it off.
Run on Linux (training room, fresh game, hidden and muted; a fresh game lacks Heel Stomp, skill `wp01_34`, so its bit was set
from gdb: `*(u32 *)(G + 0x800) |= 0x200`, G = `*(u64 *)0x710249c4f0`, checked by `f_7100453c9c`): the game loads the fix
("1 of the game's 405 files replaced ... from _witchtime-fixes"), and back, forward, held Kick played `PL0000_432A`, `432B`,
`432D` and `ET0066_432d` (in the air `4350`, `4351`, `4353` and `ET0066_4353`). The game's own output (`WT_WAV`, the byte
count reset from gdb at the limb's start): a charged stomp that hit nothing is silent from 0.9 s on without the fix; with it,
broadband bursts sit on the cue times, clearest at 1.05 and 2.07 s. Not heard by ear; not run on Windows or a Steam Deck.

## Next blockers (most urgent first)

Camera (right stick): confirmed working by hand on a real pad (2026-10-24); no work needed.

1. **Which route a run takes** depends on the save and on when the A presses land on the title (movie route, Chapter
   Select → Prologue, Chapter Select → chapter 1). An `WT_SEQ` with `@draws` anchors would make it reproducible.
2. **Long frames left in Tokyo** (section "Performance report"): trains of 45-50 ms in a tree walk of lifted code, one
   80-86 ms frame at the game-over retry reload. Fights and Tokyo otherwise hold 60 (98 % of frames); the 4K cutscene at
   60 is partly GPU-bound (57 fps).
3. **Picture correctness**: no reference images to compare with.
4. **Windows build** of the witch-time-game rename (not compiled here).
5. **Barriers in the translator's dispatch loop** (`SharedMemoryDataRace-RaceOnLoadStoreVsAtomic`, program #7839):
   structured control flow for stages with `BAR`.
6. **First-run warm-up**: minutes of held loading screens after a translator change.
7. The static scene after `WT_SKIP_MOVIES` (stage 5), `nn::account::PopOpenUsers` (called once, harmless), the
   `nn::audio` Resampler imports (not reached), about 170 other imports without a handler (none reached).

## Known shortcuts (marked `shortcut:` in the code)

- `SdkMutexType`, `pthread_once`, `std::__call_once` wait by spinning on `Sleep(0)` (no kernel wait queue).
- `nn::fs` thread fs-context is a shared dummy object; `nn::oe` notifications / recording and `hid` mouse are no-ops.
- `--pkz-dump` calls main's Oodle functions at fixed addresses (checked against two instruction words at start: other
  builds of main stop with a message); it holds a whole entry in memory (the largest is 373 MB).
- `wtbuild`'s Windows build links `intel_tex_2`'s MSVC archives through renamed copies and `msvc_shim` (`src/texpack.rs`); a
  gnullvm build of the crate, or a port of the encoder, would replace it.
- The heap size (3,285 MB) is the console's documented application memory, not measured on hardware.
- NVN 55 additions (`nvn_gl.c`, `nvn55:` in the log): deferred binds are read when recorded; separate samplers are
  dropped and separate textures bound as combined handles; transform feedback, subroutines, checkpoints, subtile size and
  `MapVirtual` are logged no-ops.
- `nvnCommandBufferDispatchComputeIndirect` (Vulkan) reads the group counts from guest memory after a sync.
- `nn::os` ReaderWriterLock has no writer preference.
- Preparation adds one integer key (attribute 2, `job_prep`): another key in a later chapter still compiles at its first draw.
- `aspect_ratio` (`game_shim_eh.c`): checked on the title screen and 4 minutes of Shibuya (section "Aspect ratios").
- The device fields the sdk's texture code reads are modelled (`nvn_sdk.c`); "compression supported" (+0x1b34 = 1) is
  inferred, its writer was not found.
- Translator (stage 3): `SAM` / `RAM` are no-ops (helper invocations assumed active for quad shuffles); a register texel
  offset of an implicit-LOD sample is scaled by level 0's size; storage images need a format with storage support and the
  same texel size as the shader's typed format (else logged as missing).
- Movies (FFmpeg): packets of a selected track read ahead of time wait in a queue of 512; past that the oldest is dropped
  (`shortcut:` in `nnmovie_mf.c`).
- HDR (`nvn_vk_draw.c`): Windows is not asked for the monitor's peak (`hdr_peak = auto` is 1000 there); the values above
  white pass through the game's R11G11B10F target (6 bits of mantissa).
- Indirect draws are read on the CPU (one Vulkan draw per record) unless compute wrote their count or records in this batch
  (then `vkCmdDraw*Indirect*`, "The render thread and the GPU overlap"); a count whose records past it name indices outside
  the index buffer, and indirect dispatches, still cost a submit and a wait.
- Storage writes of a vertex / fragment stage are made visible at the end of the pass (a barrier), not between draws of the
  same pass (as on NVN without an explicit barrier).
- Tessellation: a tessellated pipeline is made on the render thread at its first draw (one hitch; the driver's pipeline
  cache keeps it); generic patch attributes and a vertex stage with clip distances in a tessellated program are not
  handled (none in B3); the picture of the tessellated object was not compared with a reference.
- Not tested: Windows builds of these changes (only `TOOLCHAIN=linux` was built and run).
