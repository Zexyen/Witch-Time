# Bayonetta 3 (Switch): reverse-engineering notes

Findings of stages 1 and 2 (2026-10-23), from the developer's own dump. Numbers below are sizes, counts, versions and offsets
inside the modules; no code or data of the game is reproduced. Offsets are module offsets (main at `0x7100000000`,
sdk at `0x7500000000` in the runtime). Everything here can be re-checked with the tools named in each section.

## 1. The ExeFS

| file | size (bytes) | NSO build id | segments (text / ro / data, uncompressed) | what it is |
|---|---|---|---|---|
| `main` | 16,894,145 | `b47cc79b88b7091ea514b2b725c50ae01c6f00df` | 0x1323400 / 0x82a7cc / 0x968688, bss to 0x59e2000 | the game |
| `sdk` | 5,989,236 | `357efc198e728cb5d55265aff304f03cfc9cc0e3` | 0x5d4bd0 / 0x6ad878 / 0x66c88 | `nnSdk` 13.3.2, `NVN` 13.3.2, `libz` 13.3.2 |
| `subsdk0` | 3,385,425 | `a8cb97803f7f442a3b6cce1c7cd4ee4a78b7def3` | 0x33e7d0 / 0x210194 / 0x30310 | `multimedia.nss`: `NintendoSDK_movie-13_3_2` (Android-Stagefright based `movie::`) |
| `rtld` | 7,132 | `567cdd4c5251494c5cd70822e3ccc740c190c2b2` | | the loader |
| `main.npdm` | 1,604 | | | program id `01004A4010FEA000`, "Application", main thread priority 44, core 0, stack 0x100000 |

- All three segments of every NSO are LZ4-compressed with SHA-256 hashes (flags `0x3f`); `agbuild nso2elf`
  (`affogato/tools/agbuild/src/nso.rs`, a port of B2recomp's `nso2elf.py`) converts them unchanged and the hashes match.
- main: MOD0 at text+8; DYNAMIC at 0x249b028; 626 dynamic symbols = 600 imports + 26 exports (`nnMain`,
  `nninitStartup`, `malloc`/`free`/`calloc`/`realloc`/`aligned_alloc`, `operator new`/`delete`, a few typeinfo and SDK
  class destructors). `DT_NEEDED`: `multimedia.nss`, `nnSdk.nss`. 180,844 relative relocations, 2,318 to imported
  symbols, 10 undefined weak (null). `DT_INIT` = 0x30 (musl `_init`), `DT_INIT_ARRAY` 265 constructors.
- main has **C++ exception tables**: 54,550 FDEs, 3,039 functions with an LSDA, 10,549 landing pads, 392 functions with a
  catch clause. B2's main had none (B2recomp linked `game_shim.c`; B3 needs `game_shim_eh.c`).
- Middleware linked into main (from its version strings): NPLN 1.2.0 with Google APIs / gRPC / OpenSSL / protobuf
  (Nintendo's online platform), Wwise 2021.1.7.7796 with PlatinumGames plug-ins and Auro headphone, Opus decoding,
  the Oodle Kraken decoder (section 4), libpng.
- npdm service access list: `acc:u0 aoc:u apm appletOE audin:u audout:u audren:u banana bcat:u bsd:u bsdcfg caps:su
  caps:u csrng ectx:aw friend:u fsp-srv hid htc htc:tenv htcs hwopus irs ldn:u ldr:ro lm mii:u mm:u nfc:mf:u nfc:user
  nfp:user ngct:u nifm:u nim:eca notif:a nsd:u ntc nvdrv pcm pctl pl:u prepo:u set sfdnsres ssl time:u vi:u`.

### Compared with Bayonetta 2 (B2recomp's target)

| | Bayonetta 2 1.2 | Bayonetta 3 (this dump) |
|---|---|---|
| nnSdk / NVN | 3.6.0 / 3.6.0 | **13.3.2 / 13.3.2** (NVN API 55.12, section 6) |
| main .text | 0x120dbe0 | 0x1323400 |
| imports of main | 549 | 600 (297 shared with B2) |
| C++ exceptions in main | none | 10,549 landing pads |
| static TLS in main | none used | 88-byte block (section 5) |
| RomFS | CRI `.cpk` + loose `sound/` | PlatinumGames `.pkz` (section 4) + `movie/*.webm` |
| movies | via `movie::` | via `movie::` from `subsdk0`, VP9 WebM 1600x900 30 fps, no audio track |

The upstream of B2recomp's runtime (ssbu-recomp) was written against Smash's SDK 13.0.4, so several of its handlers fit
B3's SDK 13 better than B2's 3.6.0 did (e.g. `nvnBootstrapLoader` / proc names, the 13.x `nn::os` types).

### Version check

The dump has no control data (no NACP); the game itself shows **1.2.0** on its title screen. The port identifies the
build by main's build id. `games/bayonetta3/agbuild/mod.rs` (for the step `verify`) holds the SHA-256 and size of each ExeFS file, three small RomFS archives
and a manifest hash of the RomFS file list (552 files, 15,047,510,227 bytes), the same way B2recomp checks for 1.2.

## 2. Imports the runtime must provide

`affogato/runtime/gen/imports_all.txt` (written by the tables step) lists every import; a run with `WT_STRICT=report` prints
each one without a handler (`STRICT: import "..." has no handler`) and the `fake audit:` counts (`affogato/runtime/hostrt.c`).
The numbers below were counted by B2recomp's `runtime_coverage.py` (removed 2026-11-02), which matched every import with
the runtime file that handles it. Copied from B2recomp unchanged, the runtime handled 375 of the 600. After stage 1:
402 by host handlers + 24 lifted from the player's sdk (`games/bayonetta3/lifter/sdklift_roots.txt`) + the `nn::util` constants
(`affogato/runtime/gen/sdkdata.c`). 174 have no handler yet; none of them is reached before the point where boot stops
(section 7). By family (handled / imported, stage 1 end):

| family | imported | no handler yet | notes |
|---|---|---|---|
| libc / C | 174 | 64 | stdio / dirent / pthread_rwlock / time functions; host libc can back most |
| libc++ / C++ ABI + other C++ | 120 | 56 | iostream pieces, `to_string`, typeinfo / vtable data symbols, `movie::` (18, from subsdk0) |
| nn::os | 86 | 13 | ReaderWriterLock, TimerEvent, MultiWaitHolder for timer / system events |
| nn::hid | 38 | 1 | VibrationNode classes lifted from the sdk |
| nn::audio | 20 | 7 | AudioOut and the Resampler |
| nn::util | 16 | 8 | pmr done; data constants via sdkdata.c; UTF conversions lifted |
| nn::socket / ssl / nifm / nsd | 27 | 12 | online (NPLN): offline answers needed |
| nn::oe / time / prepo / err / account / pl / diag / fontll | | 13 | mostly SDK 13 variants of calls B2 had in an older form (nn::fs: all handled) |

NVN: main names 533 NVN entry points (it resolves them through `nvnBootstrapLoader`); the runtime has 501. The 32
missing are NVN-55 additions: transform feedback (9), separate textures / samplers (6), deferred binds (5), program
subroutines (2), checkpoints (6), `nvnMemoryPoolMapVirtual`, `nvnTextureBuilderGetViewOffset`, subtile size (2). The game
fetches all of them at start; whether it calls any is not known yet (calling one traps with its name).

## 3. The lifter on B3's main

- The lifter (`affogato/tools/agbuild/src/lifter`, a port of `recomp.py` and `recomp_eh.py`: `affogato/lifter/README.md`) reads the
  layout from the ELF (B2's constants are gone) and lifts main with landing-pad resume entries in 5 s: 55,277
  functions, 5,122,339 instructions, 407 C files (~0.6 GB).
- New AdvSIMD forms (about 40 encodings, 1,100 sites): integer min/max, shifts by register (`ushl` is the most common),
  saturating add/sub, `mla`/`mls`, pairwise and across-lane sums, add/sub long/wide, `frint*`, `fcvta*`, `{s,u}sra`,
  `{r}shrn`, `orr`/`bic` immediate, integer by-element multiplies, one-lane `ld2`-`ld4`/`st2`-`st4`, `ld2r`-`ld4r`.
  Checked against Unicorn by `lifter/test_b3.py` (200 words, 4,000 cases), now by `affogato/tools/lifter-check`, which also finds
  `sq{r}dmulh` by element wrong when both lanes are INT32_MIN (v_ielem's 64-bit product overflows). What is left
  untranslated is zero padding, the MOD0 header and `udf` traps.
- **Jump tables**: B3's compiler emits `adr xB, base; ldrb/ldrh wE, [table, idx]; add xB, xB, wE, lsl #2; br xB`, with up
  to 20 other instructions scheduled in between. The `adr` target was taken as a function entry (B2's lifter adds every
  `adr`/`adrp+add` code address), which cut each switch function in two. Now a code address whose register reaches a `br`
  within 24 instructions, with no write of that X register (SIMD / FP destinations do not count) and no branch in between,
  is not an entry; none is left in main.
- B2's `test_ext.py` expected `ldaxp xzr, ...` to write `x[31]`; it is a discard (the lifter was right, the test is fixed).

## 4. RomFS: `.pkz` archives

72 archives + `movie/` (478 `.webm`, 2 `.avi`, folders `tutorial/`, `skilltree/`, `gallery/`). `agbuild pkz list` lists
them and `witch-time-game --pkz-dump` extracts them; `agbuild dat list | extract` reads the DAT files inside (layout
below).

```
header (0x20 bytes, little endian)
  0x00 char[4]  'pkzl'
  0x04 u32      0x00020000 (version)
  0x08 u64      file size
  0x10 u32      entry count
  0x14 u32      entry table offset (0x20)
  0x18 u32      size of the name table, which follows the entries
  0x1c u32      0x1000 (alignment of the data area)
entry (0x20 bytes)
  0x00 u32      name offset (into the name table)
  0x04 u32      codec name offset (into the name table)
  0x08 u64      size
  0x10 u64      data offset
  0x18 u64      stored size
```

- Codec names are strings in the name table: `"OodleKraken"` (11,760 entries) and `"None"` (6,972: the Wwise banks,
  text). A Kraken entry is one Oodle stream (header bytes `8c 06`: no CRC flag). **Not zstd.** Oodle is closed source; main
  contains its own Kraken decoder, so the recompiled game decompresses its files itself, and `witch-time-game --pkz-dump` runs it
  for the tools (STATUS.md, "RomFS archives").
- **Codec in the loader**: `f_7100cbdf80` reads each entry and maps the codec name to an id: `"None"` 0, `"ZStandard"`
  0x65, `"OodleKraken"` 0xc9 (any other name: the entry is skipped). The id is kept per entry, so a stored entry can
  replace a Kraken one (checked in a run).
- **The decoder**: the game's codec object (vtable behind GOT 0x71024ac388; constructor at 0x7100cbc48c sets
  compressor = 8, Kraken) uses Oodle's streaming API (names from the public API, matched by arguments and error strings). Init (0x7100cbc698): `OodleLZDecoder_MemorySizeNeeded(8, -1)`
  (0x71012fefd0), that much memory from the game's heap, a 10 MB window buffer, `OodleLZDecoder_Create(8, rawLen, mem,
  size)` (0x71012ff110), a 0x40002-byte input buffer. Read (0x7100cbc7f8): `OodleLZDecoder_DecodeSome(dec, out, decBuf,
  decPos, decSize, decAvail, comp, compAvail, fuzzSafe 0, checkCRC 0, verbosity 0, threadPhase 3)` (0x71012ff2f0; out =
  `{s32 decoded, compUsed, quantumRaw, quantumComp}`; at most one 256 KB quantum a call; "1000 calls without progress" is
  its stall check). `OodleLZDecoder_Destroy` (0x71012ff2d0) frees only memory it allocated itself. Kraken needs none of
  the run-time-installed parts (legacy LZ vtable, plug-ins): called on a bare image (relocated, imports bound) it decodes.
- Entry names are paths (`core/core.dat`, `Text/BATTLE/bayo_EUde.bin`, `sound/bgm/BGM.bnk`); `root_000.pkz` holds the
  shader archives (`shader.dat`, `shadereff*.dat`, ...). The inner `.dat`/`.dtt` files are PlatinumGames DAT
  (`DAT\0`, as in B2), with `.bxm` XML; sound is Wwise `.bnk`.
- **DAT** (little endian; B2recomp's `pgdat.py` had the only written copy; read by `games/bayonetta3/agbuild/text.rs`
  `dat_entries`):

```
header
  0x00 char[4]  'DAT\0'
  0x04 u32      member count
  0x08 u32      offset of the offsets table (a u32 data offset per member)
  0x0c u32      offset of the extensions table (4 bytes a member, NUL-padded)
  0x10 u32      offset of the names table: a u32 slot width, then one NUL-padded slot of that width per member
  0x14 u32      offset of the sizes table (a u32 per member)
  0x18 u32      offset of the hash map
```
- At boot the game mounts the RomFS as `Contents:`, lists `Contents:/` and `movie/`, opens all 72 archives and reads
  each header and entry table (seen in `boot_trace.txt`).

## 5. TLS

main reads `tpidr_el0` 206 times, with local-exec offsets +16 .. +96 (AArch64 TLS variant 1: 16-byte TCB, then main's
block). B2's runtime gave each thread a zeroed block, which worked for B2. B3's block has an initial image: musl's
`_init` (`DT_INIT`) calls `__nnmusl_init_dso` with (all relocated, so numbers arrive as image base + value):
`x0` image base, `x2`/`x3` .tdata start / end (16 bytes: `{-1, 0}`, protobuf's thread cache), `x4` base + alignment (8),
`x7` end of the block (.tbss end; 88 bytes in all). `affogato/runtime/b3_imports.c` records it and every thread block gets a copy.
(x5, x6 and the stack arguments are other linker symbols: init/fini arrays, RELA, JMPREL, HASH, DYNAMIC.)

## 6. NVN 13.3.2 inside the sdk

- **API version**: the game requires major 55 and minor >= 12 (main 0x7100d176c8).
- **Proc table**: NVN 13.3.2 keeps no `"nvn..."` strings. `nvnDeviceGetProcAddress` (sdk 0x4ac810) binary-searches 532
  names stored without the `nvn` prefix (u32 offsets at sdk 0xb21038 into the names at 0xb1d723, search at 0x4ac310)
  and takes the function from a parallel pointer array (GOT slot 0xce8030 -> 0xcd2bc0). `agbuild nvn-procs` prints
  all 532 from the player's own sdk (e.g. `nvnTextureBuilderGetStorageSize` = 0x4b66e0, B2's was 0x2c9748). NVX
  extensions are a separate `strcmp` chain (0x4abee0).
- **nvnDeviceGetInteger** (0x4a6db0 -> 0x4abd90): a switch with an `adr`/`ldrb` table; w0 preset to 55; a getter
  `bool f(pname, int *out)` (0x499b60) answers the fixed ones. The tables step (`affogato/tools/agbuild/src/tables.rs`) finds both by
  their constants and takes 90 of 105 answers (GPU code versions 1.5 .. 1.16, pool / descriptor sizes and alignments) from the player's sdk.

### NVN 13.3.2 objects, as the sdk's own code reads them (stage 2)

Found by disassembling the entry points `agbuild nvn-procs` names; offsets are into the opaque objects the game hands
over. The runtime keeps its own layout in those objects; these are what `affogato/runtime/nvn_sdk.c` rebuilds to run the sdk's
texture-storage code.

**NVNtextureBuilder** (the setters): +0x08 device, +0x10 storage pool, +0x18 offset, +0x20 flags, +0x24 target,
+0x28 width, +0x2c height, +0x30 depth, +0x34 levels, +0x38 format, +0x3c samples, +0x40 swizzle (4 words), +0x50
depth-stencil mode, +0x54 u16 packaged layout (1 | (word & 0xfff) << 4), +0x58 stride, +0x5c GL texture name, +0x60
packaged data. B2's NVN 3.6.0 had the same fields 8 bytes lower (device at +0) with stride and GL name swapped.

**NVNtexture** (nvnTextureInitialize, no GL name): no longer a copy of the builder but packed fields:
+0x08 device, +0x10 pool, +0x18 u64 offset (48 bits) | levels << 48 | samples << 56, +0x20 u64 width | height (16) << 32 |
depth (16) << 48, +0x28 48 bits: flags (16) | format (9) << 16 | target (7) << 25 | swizzle 4 x 3 bits << 32 |
depth-stencil mode (2) << 44 | format record +0xe != 0 << 46 | +0xf != 0 << 47; +0x48 the layout block (written by the
layout function, the first call of nvnTextureBuilderGetStorageSize): memory kind = byte +0x59, storage size = u32 +0x5a;
+0x60 GPU address, +0x78 u16 descriptor slot (only format 0x34). nvnTextureGetStorageClass = 0x100 | byte +0x59,
nvnTextureGetStorageSize = u32 +0x5a.

**NVNtextureView** is a packed 64-bit word in the sdk (nvnTextureBuilderGetViewOffset tests bits 56, 57, 61).

**Format table**: 0xa1 records of 0x30 bytes (B2: 0x34) behind a GOT slot; +0 bit 0 = exists, +8 / +9 block size,
+0xe / +0xf compression-related flags, +0x10 bytes per element. The table ends where the next table (with pointers) starts.

**NVNdevice fields** read by the storage code: +0xcc big page size (0x10000; nvnDeviceGetInteger also answers it),
+0x990 `{lib, NvRmGpuDevice*}` (the chooser reads +0x998), +0x1a10 / +0x1a14 compression switches (0 after
nvnDeviceInitialize; a value 0x76165656 disables compression), +0x1b30 kind of buffer / linear textures (0), +0x1b34 byte
"compression supported" (1, writer not found: inferred).

**Memory kind chooser**: NVN's helper builds an attribute record and calls `NvRmGpuDeviceChooseKind` -> NvRmNvgpuDevice
(`N8nvrm_gpu5nvgpu15NvRmNvgpuDeviceE`) method +0x30 = `return this->+0xf0` (the HAL object) -> HAL
(`N8nvrm_gpu33NvRmGpu_HwHalFunctions_GM200_BaseE`) method +0x90, which calls +0xa0, +0x120 .. +0x170 and reads the chip
descriptor's kind table. HAL object = 0x38 bytes {vtable, descriptor, 2 factory arguments, 0}; descriptor of the Tegra X1:
name "NVIDIA Tegra/Nintendo Switch" (twice) at +0 / +8, GPU id 0x12b at +0x10, factory at +0x18, kind table at +0x48
(2-byte entries), count at +0x50. The tables step (`affogato/tools/agbuild/src/sdklift.rs`) lifts all of these by name (`nvn`
and `vmethod` roots) and writes their addresses to `affogato/runtime/gen/nvn_sdk_addrs.h`.

**Shader data** (nvnProgramSetShaders, NVNshaderData = {GPU code, control section}): the machine code starts at
data + control +0x708. Graphics stages: 0x30, behind magic 0x12345678 (program header at +0x30); compute stages: 0 (bare
code) or **0x100 behind a new magic 0x12345679** (66 of B3's 74 compute programs). control +0x6f8 = code size, +0x6fc /
+0x700 = size / data offset of the embedded constants, +0x714 = stage (5 = compute), +0x748 work group size.

**NVN 55 entry points** the game fetches (all 532 of the sdk's are fetched) that B2's runtime lacked: 32, now handled in
`nvn_gl.c` (see STATUS.md, shortcuts). Device and handle encodings (texture / sampler / separate handles) are the same as
in Smash's SDK 13.0.4 (checked in the disassembly).

## 7. Boot, step by step

What stopped boot, in order, and what fixed it:

1. Static constructors: a switch cut in two by the jump-table base -> lifter fix (section 3).
2. Constructors: hid Vibration classes, `SdkRecursiveMutexType::Initialize` without handlers -> lifted from the sdk.
3. nnMain, protobuf (NPLN) init: `CHECK failed` on its init-recursion test, because `__libcpp_thread_get_current_id`
   answered 0 -> host handler (plus `__call_once`, `pthread_once`, `sleep_for`).
4. The exception thrown by that check had no resume entry -> `game_shim_eh.c`.
5. protobuf arena: null serial arena from a zero thread cache -> static TLS image (section 5).
6. Graphics: NVN API 0.0 rejected -> 55.12; then zero pool alignments / GPU code versions -> sdk-derived answers (section 6).
7. GPU heaps: the 262 MB `FrameBufferHeap` did not fit: the game sizes its heap from the reported application memory
   (B2's 3 GB) and needs 3,028 MB of blocks -> 3,285 MB (the console's application memory).
8. NVN texture storage: B2's SDK 3.6.0 addresses -> the sdk's own 13.3.2 code found by name (section 6).
9. A switch at main 0xcc69c4 still cut in two: its `adr` base was 7 instructions before the `br` (the rule looked 6 ahead)
   -> up to 24, stopping at anything that writes the register or branches.
10. The game stops presenting after ~90 frames: the applet model suspends it when its window is not in the foreground
    (`WT_FOCUS_NOTIFY=0` for test runs).
11. `div` reached as a stub (garbage quotients) -> the lifted sdk `div` installed (`games/bayonetta3/lifter/sdklift_install.txt`).
12. Crash while loading: main's state function at 0x6d760 was cut by a jump-table base whose `adr` and `br` had an
    `fmov s10` between them (taken as a write of x10) -> SIMD / FP destinations ignored; no table base is an entry now.
13. Compute stages translated from the 0x12345679 header instead of the code -> code at data + control +0x708.
14. `nvnCommandBufferDispatchComputeIndirect` missing in the Vulkan back end -> added. Title screen reached.
15. Story: `movie::Extractor(ContainerType, CacheSize)` (SDK 13 form) had no handler -> the failing placeholder; the
    opening movie is skipped and the prologue starts (3D world black, see STATUS.md).

## 8. The Options screen, its layouts and its text (2026-10-26)

Found from the decompressed RomFS (`witch-time-game --pkz-dump`) and main's code; checked by the "PC Settings" row built on it
(STATUS.md, "PC settings menu").

**Layouts (`ui/ui_option.dat`)**: 13 `option00xx.uid` plus `option.wta` / `.uvd` (the texture is in `ui_option.dtt`). A
UID starts `u32 count1, count2, count3, offset1 (0x30), offset2, offset3, f32 1/60, u32 0x11`; section 1 holds elements
of 0x258 bytes (positions, colours as floats, animation keys), the others key frames and links. A UID holds no row list:
each text element names one message by hash as a placeholder (`option0014.uid`, the list row: MENU_OPTION_LIST_005;
`option0012.uid`, the tab: MENU_OPTION_CATEGORY_001), and the code fills in the rows. Not needed further for a new row.

**Text of the menus: MCD** (`messmenu.mcd` in `ui/ui_menu[_<lang>].dat`, one per language: `` (Japanese), cn, de, es, fr,
gb, it, kr, nl, pt, ru, tw, us; nl and pt hold the English text). PlatinumGames' message format (as in NieR:Automata):
```
header  {u32 offset, u32 count} x 5: messages, symbols, glyphs, fonts, events
message (16)  u32 paragraphs offset, u32 paragraph count, u32 sequence (index + 1), u32 event hash
paragraph (20) u32 lines offset, u32 line count, u32 v, u32 h, u32 font id
line (24)     u32 text offset, u32 0, u32 units, u32 units, f32 below, f32 horizontal
text          u16 pairs (symbol index, kerning after it); 0x8001 <width> = a space; 0x8000 = the end
symbol (8)    u16 font id, u16 character (UTF-16), u32 glyph index
glyph (40)    texture rectangle and metrics; font (20) u32 id, 4 floats
event (40)    u32 hash, u32 message index, char name[32]; sorted by hash
```
File order: header, texts, messages, paragraphs, lines, symbols, glyphs, fonts, events; the texts padded by 1-4 zero bytes
to a multiple of 4, every other section but the last followed by 4 zero bytes (all 13 files are rebuilt byte for byte
that way). The event hash is `crc32(lower-case name) & 0x7fffffff` (MENU_OPTION_LIST_001 = 0x585cc9e6). A file only has
the glyphs its own text uses; the list labels use font 7 (Latin, Cyrillic, Japanese) or 19 / 21 / 23 (Chinese / Korean,
whose files also have the Latin font 7). The Options labels: MENU_OPTION_TITLE_001 (OPTIONS), MENU_OPTION_CATEGORY_001-004
(Controller, Camera, Sound, Screen Display), MENU_OPTION_LIST_001-022, no help line per row.

**Text tables: PTD** (`Text/UI/core_pln_<lang>.bin` and the other `Text/` tables; not the menus): `'PTD\0'`, version 2,
u32 38, u32 label count, u32 label table offset (0x1c), u32 1, u32 end of the label names; label records `{u32 hash,
u32 name offset (from the record), u32 characters, u32 bytes}` sorted by hash, the names as UTF-16 with each unit +0x2626,
hash = `crc32(lower-case name) & 0x7fffffff`. The translated strings follow (not mapped further).

**The code** (main; no names, found through the label hashes as immediates):
- 25 row objects (8 bytes each, a method table only) behind a pointer table at 0x7101c2b1a8 (row 25 = 0). Rows by
  number: 0 Vibration, 1 / 2 Controls (Bayonetta / Viola), 3 / 12 / 17 / 24 Restore Defaults (one per page), 4-11 the
  camera rows, 13-15 volumes, 16 Voice Language, 18 Brightness, 19-23 Display Language, Subtitle Language, Subtitles,
  Control Hints, Naive Angel Mode.
- Pages (category at screen + 0x40c8, 0..3): Controller from a table the screen builds (+0x40cc, up to 4; count at
  +0x40dc: Viola's row only some of the time; when is not checked), Camera 9 rows (0x7101851184), Sound 5 (0x71018511a8), Screen
  Display 7 (0x71018511bc); the counts are immediates in the code (cursor wrap 0x7100a31fe8, list build 0x7100a32430),
  the tables are read by 13 adrp + add pairs each, all in 0x7100a30a44-0x7100a32650.
- Row methods (offset into the table; row, screen, row state, widget): +0x00 fill the row state (u32 label hash, u32 kind:
  3 = action row, ...), +0x08 "decide" (every frame for the row under the cursor: tests the confirm press, 0x7100983930
  -> mask, 0x7100983660 -> pressed; refused with sound 8 when the row state's +0x28 says greyed, else sound 2,
  0x710095a110; returns 1 when it used the input), +0x18 after a reset (calls +0x40, then rebuilds the list), +0x20 the
  button guide (Confirm / Select / Back, by message hash), +0x38 the label hash, +0x40 the reset of the page (Restore
  Defaults; the Brightness row's is an empty function). Brightness (0x7101c2bb38) is an action row that opens its own
  screen in +0x08.
- List build 0x7100a32390: for each number of the page's table calls +0x00 with the row state at screen + 0x2e18 + 0x2c *
  position; rows 16, 19, 20, 23 can be greyed (by a flag of the screen; which state sets it is not checked).

**Row kinds** (2026-10-27; method tables of the 25 rows, offsets into the table). All share +0x00 fill, +0x08 decide,
+0x20 button guide, +0x28 a second button, +0x30 refresh (row, screen, row state, widget, ...); from +0x38 on the methods
take only the row:
- *two-choice* (rows 0, 4-7, 10, 11, 21-23; 11 entries, fill 0x7100a70cb8): +0x38 label, +0x40 get (0 / 1), +0x48 set,
  +0x50 probably the default (not checked). Decide: right (pad bits 0x20002) sets 0 when on, left (0x10001) sets 1; the widget draws ON / OFF.
- *slider* (rows 8, 9, 13-15; 13 entries, fill 0x7100a71f78).
- *list* (rows 16, 19, 20; 14 entries, fill 0x7100a725ac, decide 0x7100a72640): +0x38 label, +0x40 get (index), +0x48 set,
  +0x50 the **bank** of the value texts (crc32 of the bank name & 0x7fffffff: "core" 0x6b8d854f = messcore.mcd, the
  language names CORE_LANGUAGE_*; "menu" 0x7d053a93 = messmenu.mcd, the control types MENU_OPTION_SETTING_*), +0x58
  (index) -> the value's message hash, +0x60 count, +0x68 reset to the default. Decide: left / right held with the
  screen's repeat timer (screen + 0x38), new index = (index +- 1 + count) % count, set, then +0x50 / +0x58 again into the
  row state (+0x0c bank, +0x10 text) and the widget's value animation (sound 4). +0x28: the button of the guide's "Reset
  Option" (X; mask from 0x7100983950) calls +0x68, refreshes, sound 5. The rows 1 / 2 (Controls) are list rows with more
  methods (+0x50 "menu").
- *action* (rows 3, 12, 17, 24 Restore Defaults, 18 Brightness; 9 entries): +0x38 label, +0x40 the page's reset; Restore
  Defaults' +0x18 calls its +0x40 (the game's settings of that page only, e.g. 0x710071ca20 for Screen Display) and then
  the list build 0x7100a32390 (screen) again, which re-fills every row from its get.
- The row table's 26th slot (row 25) is 0; right after it (0x7101c2b278) comes the type info of row 0's method table, so
  more rows need a longer table elsewhere (9 adrp + add pairs read it, all in the Options screen's code). The row number
  is compared only with 23 (Naive Angel Mode's explanation) and used in the greyed mask 0x990000 (rows <= 23), so numbers
  above 25 are safe.

**The list and the page counts**: the list widget (screen + 0x538) has 11 row widgets of 0x390 bytes and scrolls (a
scroll bar from 10 rows); its count is at list + 0x28bc (set through its method +0x118, called by the list build with
the page's count and the cursor of the category, screen + 0x40e0 + 4 * category). Row states: screen + 0x2e18 + 0x2c *
position, up to 24 before the next object (screen + 0x3238). The cursor wrap (0x7100a31fe8) and the list build
(0x7100a32430) take the page's count as an immediate (Camera 9, Sound 5, Screen Display 7; Controller from + 0x40dc).

**The tab strip** (why there is no fifth category): screen + 0x130 is the layout object (vtable 0x7101c31d80); in it, at
screen + 0x1d0, the tab strip (vtable 0x7101c31f30, constructor 0x7100aa4c64), which loads `option0011.uid` ("option",
0x11: four anchors at x = -250, -80, 80, 250, the L / R icons at +-380) and embeds four tab objects of 0xb0 bytes
(screen + 0x270, 0x320, 0x3d0, 0x480; vtable 0x7101c320e0, each an `option0012.uid`) that it attaches to the anchors 3..6.
Its methods (ready 0x7100aa5118, draw 0x7100aa519c, attach 0x7100aa5240, select 0x7100aa5718, ...) are unrolled for the
four. The screen sets the four labels (0x7100aa6148, MENU_OPTION_CATEGORY_001-004) and the selected tab at entry
(0x7100a305b0: (category + 4) mod 4 by `& ~3`); L / R move the category with the same arithmetic (7 places in all) and
every per-category choice (row table, count, Controller's own table) is a 4-case jump table (about 17 in the screen's code).

**The fifth tab** (2026-11-10, "PC Settings"; `games/bayonetta3/runtime/game_shim_eh.c` `h_tabs_select`, `games/bayonetta3/runtime/options_row.c` `strip_method`).
The game keeps its four categories; the fifth tab is category 3 with another row list.
- A tab is not a layout of its own: element 3..6 of `option0011.uid` each name the sub-layout ("option", 0x12), and a tab
  object binds itself to one by its number (tab method +0xb0 = 0x7100abbc00 -> 0x7100c14b44). Once bound, the layout
  updates and draws it. So a fifth tab needs an eighth element.
- UID, as the set-up reads it (0x7100c10c14, 0x7100c117dc): elements of 0x1b4 bytes at header +0x0c (x, y at +0, +4, parent
  element at +0x44, number at +0x48, offset of the sub-layout's name at +0x1a4); at header +0x10 a table `{u32 number, u32
  element}` sorted by number (count at +0x04), numbers 1..0x63. Everything is reached through the header's offsets, so a
  copy of the file with both tables again at its end, one entry longer, is a valid file. The file comes from 0x7100c0f6d0
  (group, number; one caller), which is where the copy is handed out, only for the known file (FNV-1a of its 4636 bytes).
- The strip (0x3a0 bytes with its four tabs of 0xb0 at +0xa0) names the four one by one in its methods: +0x28 init,
  +0x30 end, +0x38 show (the tabs come in one after the other: tab +0xa4 = its place), +0x40 hide, +0xb8 loaded (binds
  the tabs to 3..6), +0xc0 release. Constructor 0x7100aa4c64 and destructor 0x7100aa4de4 are called directly. A tab is
  made by the widget constructor 0x7100b27ea4 plus constants.
- Select 0x7100aa5718 (strip, tab, at once) has 7 callers, all in the screen, each just after storing the category and
  before reading it again: the override counts five positions there and stores 3 for 3 and 4. The screen opens at
  Controller with every cursor at the top (0x7100a2f938). The list build 0x7100a32390 (5 direct callers) may come some
  frames after the select, so the row list is swapped there, not at the select.
- Checked on Linux (RADV) from the title's Options with scripted keys: L / R round both ways, the cursor of each page kept,
  the panel row, leaving and coming back, and four tabs as before without the rows' text. Not run: the pause menu's
  Options, other languages (longer names at 160 apart), wider aspect ratios, Windows.

**Glyphs**: messmenu.mcd has no 0 and 5-9 in any language (its texts use 1-4 only); messcore.mcd has all digits in 11 of
the 13 files (font 7, or the CJK font in cn / tw / kr). nl and pt messcore are stubs (40 / 44 symbols; CORE_SETTING_003
"ON" is an empty text there, and the game shows blank ON / OFF and button guides with WT_LANGUAGE=nl). A glyph of
another font than the paragraph's is drawn at its own size.

**Confirm and cancel** (2026-11-01; `swap_confirm`). The menu layer keeps a pad state of its own (0x38 bytes per pad, guest
0x7104d8f4f8: +0 held, +4 pressed, in game bits: 0x10 A, 0x20 B, 0x40 X, 0x80 Y; A and B checked by tracing a press) and tests
buttons through four variables: confirm 0x7104dc8590 (getter 0x7100983930), cancel 0x7104dc8594 (0x7100983940), 0x7104dc8598
(0x7100983960, default 0x80) and 0x7104dc859c (0x7100983950, default 0x40). 0x7100983590 sets them once at the game's start:
0x7100cc4780 says whether to swap both pairs, and on this console it is a stub returning 0. No call of the pad helpers
0x7100983660 / 0x7100983630 passes 0x10 or 0x20 as a constant, and every caller of the two getters is menu code; the one
action -> mask helper that reaches them (0x7100b22ee0) is only called with action 34, which cannot lead there. So writing the
two variables swaps every menu and no gameplay.
The button guide (0x7100a8abbc, 7 entries {u32 buttons, u32 message, u32 bank}; 79 callers) turns each bit of an entry's
buttons into a picture through 0x7100960870, a table of u32 hashes at 0x710184b4cc, crc32("btn_NNN") & 0x7fffffff. [0], [1] are
A (btn_002) and B (btn_001), and [4], [5] the same two pictures: gameplay's prompts come through 0x7100b22cc0, whose results
never include 0 or 1, so only the guides read [0] and [1]. Of the 55 sites whose entries could be read statically, bit 0 only
ever says OK, Confirm, Next, Start, Unlock or Disable and bit 1 only Back, Cancel or Close.

## 9. Pads and control types (2026-11-01; button rebinding, issues 82 and 84)

**The pads' copies** (records of 0x38 bytes, per pad; 0x7100cc47e0 fills one from nn::hid: +0 held, +4 pressed, +8 and +0xc two
more button words, +0x10 .. +0x1c the sticks):
```
raw        0x7104d8f258   filled by 0x710095f208, the frame's pad update
all pads   0x7104d8f338   a copy; about 30 readers, gameplay and event code that test button bits
gameplay   0x7104d8f418   a copy, or zeros while flags say no gameplay input (0x710095f300)
one record 0x7104d8f5d8   a copy of the first pad, at the end of the update
menus      0x7104d8f4f8   copied from raw at another time (0x710095f464): every menu reads this one
```
0x710095f40c, just after the copies, calls 0x7100983610, an empty function: rebinding overrides it (`h_rebind_pads`) and rewrites
all but raw and menus. The gameplay copy has five readers besides the writers (0x71002b250c, 0x7100559cd0, 0x7100707070,
0x7100790050, 0x7100793520), and the player's state (below) comes from it.

**Game bits**: 1 d-pad left, 2 right, 4 down, 8 up, 0x10 A, 0x20 B, 0x40 X, 0x80 Y, 0x100 Plus, 0x200 Minus, 0x400 L, 0x800 ZL,
0x1000 left stick press, 0x2000 R, 0x4000 ZR, 0x8000 right stick press, then 0xf0000 and 0xf00000 the sticks as buttons.

**The player's input**: the player object keeps a block at +0x1780 (0x7100559c2c fills it each frame from the gameplay copy) with
a table of masks at +0x19b8 (block + 0x238 .. 0x2b4), the constructor's constants (0x710041a438: X 0x40, A 0x10, B 0x20, Y 0x80 ...)
and 0x7100559aa0, which the update calls every frame and which rewrites nine of them by control type. Hundreds of gameplay
sites read those masks. Writing the masks alone would not reach what tests the copies directly, which is why the bits are moved
instead.

**Control types**: the type is at settings 0x7104e7e4c0 + 4 (Bayonetta) and + 0x30 (Viola), by 0x7100b31b60 and 0x7100b31b78; 0
Type A .. 3 Type D. Readers: the mask rewrite, the prompts (0x7100961b34, 0x71009bf070), 0x7100731fac, a listener (0x7100b22400),
and the Options screen through 0x710071c1e0, whose last use after the rows is the page's picture of the pad (0x7100a32530).

**The picture of the pad** on the Controller page is one drawing whose labels come from a table (0x7100aab84c): u32[18] message
hashes by type and character, Bayonetta's Type A at 0x7101851340, Viola's at + 0x48, and the same for B, C and D. Comparing them
with the types gives the slots: 0 ZR, 1 R, 2 ZL, 3 L, 4 Plus, 5 Minus, 6 left stick, 7 .. 14
the face buttons (not messages of messmenu), 15 right stick, 16 d-pad down, 17 the other d-pad buttons. The texts are
MENU_OPTION_KEYCONFIG_001 .. 011 (Bayonetta) and _101 .. (Viola: Dodge, Block, Summon Cheshire; 0 for Weapon Switch and Demon
Select, which she does not have).

**Actions**: 0x7100b22cc0 (character w0, type w1, action w2) -> a prompt's number, 0x7100b22ee0 -> the action's mask, 0..34:
0 Plus, 1 Minus, 2 .. 5 confirm, cancel, the X and Y of the menus, 6 .. 9 L ZL R ZR, 10 .. 16 the left stick's directions,
17 L3, 18 .. 24 the right stick's, 25 R3, 26 .. 29 d-pad up down left right, then what a type moves: 30 R (the text's DEFENSE),
31 ZR (AVOID), 32 L (W_CHANGE), 33 ZL (SUMMON), 34 d-pad down (PROVO). A type is a permutation of those five buttons alone
(rebind.h `rb_preset`, checked against the function in tests/rebind_test.c); Viola differs from Bayonetta only in Type D.
A prompt's number indexes the pictures of section 8: action + 2 up to 29. 0x7100b22ea0 is cc0 and the picture together.

**Text**: 0x7100961880 goes through a message's tags. [KC:AVOID ] and its [KC:B_...] and [KC:V_...] forms become a button tag by
0x7100b22bf0 and the type, and every tag reaches 0x7100c0f960 -> a symbol: the name's hash looked up in a sorted table of 232
symbols (0x7100c0d7cc), private characters from 0xe000. The HUD's command lists are such text, rebuilt every frame. main names 12
button tags, [BTN:A ] B X Y L1 R1 L2 R2 DP_U DP_D DP_L DP_R (the space is in the name); tried against the table, [BTN:L3 ], R3,
START and SELECT exist too, and LS, RS the sticks.

**Pause and Subscreen** do not come from the gameplay copy: 0x7100983660 and 0x7100983630 test 0x100 and 0x200 on the menus' copy, in
36 places mixed with the menus' own uses. So `h_rebind_menu_pads` moves those two bits in the menus' copy too, while the flags at
0x710095f300 say gameplay has the pad, and leaves that copy alone otherwise. It was found by moving Pause in a test: Start still
paused.

The one reader of a logical mask on the menus' copy is 0x71009bfd70 (action 34), so `h_action_mask` turns that mask back into
the pad's bits. The other readers of the menus' copy there test the confirm variable.

**360-degree stick spin** (2026-11-28, extended 2026-12-18; mouse Bullet Climax, spin QTEs & Hourglass, issue 194): `0x710055a7ec` (called every frame from `0x7100559c2c` -> `0x7100559ebc` on `player + 0x1780`) maintains two sets of eight `int32` octant timers: `+376..+404` (refreshed to `22` frames when left stick `lx^2 + ly^2 > 800^2`, with `lx, ly` in `+-1000`, `+X` right, `+Y` down) and `+408..+436` (refreshed to `27` frames). Each frame it decrements active timers, counts how many of each set remain `> 0`, and sets:
- `+444` (`player + 6460`, read by player combat at `0x710044fe00`, `0x7100450998`, `0x71004f2708`, `0x710053c450` for Bullet Climax and all weapon 360+P/K skills) when `>= 6` short timers are active, and `+448` (`player + 6464`, read by `0x710055b058` for Demon Slave 360 commands) when `>= 6` long timers are active, even when the left stick is centered.
- `+452` / `+456` (`player + 6468` / `+6472`, directional CW / CCW 360° flags) when `>= 6` short timers are active and the stick moves to a new octant, and `+460` / `+464` (`player + 6476` / `+6480`, directional CW / CCW 135°+ flags) when `>= 3` short timers are active. All four latch while `lx^2 + ly^2 > 800^2` and are cleared when the stick centers (`L_710055aa04`).

An exhaustive audit of all 26 callers of the HUD QTE prompt updater (`0x710098aab0`, prompt type `0x0a` = LS spin; `0x0e` = RS spin is unused), all readers of `player + 0x1780`, and all pad-copy readers found three non-combat spin mechanics:
1. **Cutscene / Event spin QTEs (`GIGATON`)**: `0x71007ac21c` ticks singleton `0x71043798f0` (GOT `0x710249ee20`: `+596` active, `+568` done, `+612 == 5` LS spin, `+592` float score, `+636/+640/+644` 4-quadrant state machine). Reads `all_pads[0]` (`0x7104d8f338`) directly because cutscenes set `h & 0x2000` (suppressing `gameplay_pads`): `pressed` (`+4`) cardinal bits `0x10000` L -> `0x40000` U -> `0x20000` R -> `0x80000` D (CW) or reverse (CCW), and resets if `(held & 0xf0000) == 0`.
2. **Enemy Torture Attack / Climax spin QTE (`MEGATON`)**: `0x710010a9d8` (`EmBase`, shared across 55 enemies; `ba5000` prop) posts HUD prompt `0x0a` every active frame (input buffer GOT `0x71024a8fa0`/`+8`/`+18`, latched by `0x71009908b0` to GOT `0x71024a91f8`/`+10`/`+20`) and decrements counter `*(enemy + 2620)` from 24 when `(player + 6468 || player + 6472)` AND `0x710055bd94(player + 0x1780)` (`pressed & 0x00ff00f0 != 0`).
3. **Hourglass time-reversal wheel**: player state `157` (`*(u32*)(player + 5208) == 157` -> `0x71004aaf4c`) reads `player + 6476` (CW) and `player + 6480` (CCW) to wind the hourglass forward or backward.

`nnhid.c` exports signed spin direction (`game_mouse_spin`: `+1` CW, `-1` CCW, `0` idle) and atomic milliradian steps (`game_mouse_spin_mrad`) from `affogato/runtime/mouse_spin.h` (`[keyboard] mouse_spin`). `game_shim_eh.c` `mouse_spin_tick` (from `h_rebind_pads`, no re-lift needed) keeps the combat octant timers `>= 5` during gameplay without touching WASD, and during active Cutscene QTE / Torture Attack QTE / Hourglass states drives `MouseSpinPad` (freestanding 8-octant virtual left stick) into `all_pads[0]` or `gameplay_pads[0]`.

**The camera and the right stick** (2026-12-10; the mouse camera, issue 404): the gameplay camera reads the player's block
(`[camera + 0x7a8]` = player + 0x1780; sticks are floats of +-1000, right x / y at +0x18 / +0x1c) in `0x710063c148`
(camera x0; w1, w2 pitch and yaw allowed; s0 the pitch limit, 1.257; s1, s2 the speeds), called from `0x7100629c60`; found
with a read watchpoint on the block. Yaw is `camera + 0x6a4`, pitch `+0x6a0`, radians. It returns early while the camera
recentres or eases (`+0x324`, `+0x62c`, `+0x3f4`, `+0x734`, and the input flags at `[0x710249c388] + 0x12 / 0x16`). A stick
past 200 on either axis counts as in use (`0x710063c4b8`; sets `+0x3e8`, stops the camera's own following); the turn is
`(|v| - 200) / 800`, at most 1, times the speed, a zoom ratio, the Options' camera speed (`[0x710249da90] + 8`: 10 = 1.0)
and the frame's step: 0.0349 rad a frame at 60 at most. The two results (pitch s9, yaw s0 at `0x710063c7c4`) then pass the
allowed axes, a lock-on scale (`+0x9e0`), the Options' inverts (`[0x710249da90]` bits 2 and 3) and the pitch limit.
`game_shim_eh.c` `mouse_cam` is called at `0x710063c4bc` and `0x710063c7c4` (lifter/eh.rs `FPS_EASE_SITES`) and adds the
mouse's angle there. The camera also turns on its own in the training room seconds after the last input, stick or mouse.

## 10. What the player is doing (2026-11-01; Discord Rich Presence)

`games/bayonetta3/runtime/presence.c` shows these; `game_shim_eh.c` `presence_tick` reads them on the game's thread once every 64 frames, in the empty
function 0x7100983610 (`h_rebind_pads`: nothing is live across that call at 0x710095f40c). The message names below are as they are in
`messcore.mcd`, `messhud.mcd` and `messmenu.mcd`, found through their hashes as immediates (section 8).

**Phase**: the struct at 0x7104d72f0c, u32 phase number (p120 = 0x120, what `ph%x/p%03x.dat` is built from), then the sub-phase's hash and
name. **Chapter**: 0x71007bcc50 (x0 = the flow object 0x7104379ca8) -> the chapter, -1 outside one, through the phase and sub-phase
(0x71007ce9b4). Then 0x7100983d50 -> the heading (CHAPTER, PROLOGUE, SIDE CHAPTER, LOST CHAPTER, EXTRA), 0x7100983e20 -> the number on
screen, 0x7100983ec0 -> CORE_CHAPTER_NAME_*. So chapter 0 is Phenomenal Affirmation, 1 the prologue, 2 chapter 1, 5, 9, 13 and 17 the side
chapters; 0x100 .. 0x10d Phenomenal Remnant 1 .. 14; 0x100000 .. 2 the Witch Trials; 0x1000000 The Artifact Unleashed; 0x10000000 Devil's Duel.

**Difficulty**: 0x7100b286c0 -> 0 .. 3, CORE_DIFFICULTY_01 .. 04 (0x7100984200): the save's value at 0x7104e565d0, or another slot in the
side modes, which is why the getter is called rather than the word read.

**Verse**: the manager at 0x710269f998 holds, at +0x2ba58, a vector of 2320-byte records (+0x2ba68 the count) and at +0x2ba78 the index of
the last verse started in this phase, -1 for none. A record: +0 the name, +68 the number, 0-based (0x71007c7284 adds 1 and hands it to the
HUD, 0x710098afa0), +2248 the state. Measured through the prologue: 1 running, also through a story scene in the middle of the fight; 10
the end of the fight; 12 the results (VERSE 1, Verse Time, the medal); then the next phase sets the index to -1. 15 is "over" for
0x71007cb7a0, read there and not seen in a run.

**Area**: 0x710098e840 (number, flag) raises the location banner: its object is at 0x7104dbb098, the number at +144. It keeps its value
after the banner has gone, until the next phase makes it 0. 0x71009c3ddc turns number and flag into HUD_LOCNAME_MAIN_* and
HUD_LOCNAME_SUB_*; the flag picks the second set, which names the same places. 3 and 8 name messages `messhud.mcd` does not have.

**Pictures**: the result screen's 1280x720 picture of a chapter is `ui/ui_stageresult_<name>.dat/.dtt`: one 2048x1024 ASTC 4x4 sRGB texture, drawn
blurred and darkened at the edges. 0x7100b22610 (chapter) -> the name: `p`, `c01` .. `c13`, `cmax` (chapter 14), `u01` .. `u13`, `umax`
(Phenomenal Remnant), `witch01` .. `03`, `golem`, `rodin`; the side chapters and chapter 0 get `all`, an empty purple background.

A local build's `build/gen_eh` older than PR 94 has no call to `h_rebind_pads`: it links, and `game_presence` never moves. Lift again.

## 11. No debug menu; phases, objects and effects by hand (2026-11-14; the debug commands)

**The game ships no debug menu.** main's strings (122,118 of four characters or more) have none of a debug or stage-select menu, a
cheat or a developer screen: every "debug" is NVN's or gRPC's, the one "test" of the game is the sub-phase name `Golem_test_000`.
What follows is what `games/bayonetta3/runtime/game_shim_eh.c` `debug_tick` calls instead (`WT_DEBUG=<file>`, docs/STATUS.md "Debug commands").

**Phases.** Three records of 0x54 bytes: the current phase 0x7104d72f0c (section 10), the one before 0x7104d72f60, the one asked for
0x7104d73008; 0x71008481fc moves asked -> current. A phase is asked for with 0x710066f464 (x0 the flow object 0x71024c2220, w1 the
phase number, x2 the sub-phase's name, w3 0, w4 0, w5 -1 = a fade of its own): about 70 callers, among them the title, the chapter select
(0xc20 `pc20_ChapterSelect`), the results (0xc60 `pc60_ChapterResult`) and the training room (0x9a0 `p9a0_training`). main holds
about 500 sub-phase names as strings (`p120_ShibuyaScramble`); the rest are in each phase's `PhaseInfo.bxm`.

**Objects.** A number is category << 16 | number, the categories from the table at 0x7101bfe388: 1 pl, 2 em, 3 wp, 4 et, 5 ef, 6 es,
7 it, 9 sc, 0xa um, 0xc bg, 0xd bm, 0xe bh, 0xf ba (`em/em0010.dat` is 0x20010). The classes: 1694 rows of {u32 object, constructor,
kind, name} at 0x7101bb7338, then four rows by category for the objects without one (0x71005bea0c). The files: 0x710081bca8 (x0
0x7104d728f0, w1 object, 0, 0, w4 -1, 0) asks for an object's, 0x710081baf4 (x0, w1, 0) says 1 once they are loaded, 0x710081c48c lets
go. The object: 0x71006421c8 (x0 the scene 0x71024c1dc0, x1 a name, w2 object, x3 0; 925 callers) -> an entity, the object at
entity + 0x60 and the entity at object + 0x12e0; an object's position is four floats at + 0x50. 0x710074d490 (0, 0) -> the player's
object. An enemy made this way takes part in the fight (it attacks, it can be hit) but belongs to no verse.

**Effects** are numbered inside `effect/<object>.eff`, the file of the object that owns them, plus one file every scene has.
0x7100b90954 (x0) fills a parameter block with the defaults (the game's are 0x130 bytes on the stack: + 0x20 where the handle goes,
+ 0x30 a scale, + 0x40 a 4x4, + 0x70 its place, + 0xa4 / + 0xa8 the entities it hangs on), 0x7100b8fd44 (x0, x1 entity, w2 0xff)
adds an entity, and 0x7100b8f970 (x0 {u32 kind, u32 object}, w1 number, x2 a 4x4 scale, x3 the block) plays it and returns 0 when
there is no such effect: kind 1 with object 0 is the common file, kind 2 an object's file, which must be loaded. 0x7100b90040
(object, number, block; 637 callers) is the same for an object's own file. Seen played in a training-room fight: 599, 55, 741 and
1 of the common file, 1, 12, 13, 60, 500 and 501 of `wp1090`.

## 12. Achievements (Recomp Achievements)

`games/bayonetta3/runtime/achievements.c` and `games/bayonetta3/runtime/game_shim_eh.c` expose Witch Time's achievement set (see [ACHIEVEMENTS.md](ACHIEVEMENTS.md))
to [Recomp Achievements](https://github.com/elripalda/RecompAchievements) over `RL_SESSION`.

- **Chapter completion, awards, secret bosses & Witch Trials (ids `1 .. 44`, `47 .. 50`)**:
  - `0x7101853904` lists the **19 story chapters** (`0x01 .. 0x13`, Prologue, Chapters 1–14, Side Chapters 1–4) plus aggregate sentinel
    `0x15`; `0x7101853954` lists the 14 Phenomenal Remnants (`0x100 .. 0x10d`), Golem (`0x1000000`, `Extra: The Artifact Unleashed`),
    Witch Trials 1–3 (`0x100000 .. 0x100002`), and Rodin (`0x10000000`, `Devil's Duel`).
  - `f_7100b29be0(diff, chapter, out_rec[10], out_ok)` queries whether a chapter (normal, side, or extra chapter, with CRC validation) is cleared
    on `diff` (`0` Casual, `1` Standard, `2` Expert, `3` ∞ Climax; Witch Trials 1/2/3 force `1`/`2`/`3` and Rodin forces `3`) and writes the best award to `out_rec[3]`:
    `0` Casual clear, `1` Stone, `2` Bronze, `3` Silver, `4` Gold, `5` Platinum, `6` Pure Platinum (`7` = unplayed).
  - `f_7100b2a6c0` (normal & extra chapters) and `f_7100b2c740` (side chapters) commit a finished chapter's record and medal to `save_obj`
    (`HOST_OVERRIDES` -> `h_chapter_record_save`, `h_side_chapter_record_save`).
- **Weapons & Infernal Demons (ids `45 .. 46`)**:
  - `*(uint32_t *)(save_obj + 6492)` (`f_7100b2cf30` / `f_7100b2cf90`, `HOST_OVERRIDES` -> `h_weapon_unlock`) holds owned weapons MSB-first
    (`0x80000000u >> id`): IDs `0..11` + `14` (`0xfff20000u`, 13 base-game Bayonetta 3 weapons); IDs `12` & `13` are Bayonetta 1/2 save-data bonuses.
  - `*(uint32_t *)(save_obj + 6496)` (`f_7100b2d030` / `f_7100b2d050`, `HOST_OVERRIDES` -> `h_demon_unlock`) holds owned Infernal Demons MSB-first
    (`0x80000000u >> id`): IDs `0..11` (`0xfff00000u`, all 12 Infernal Demons).
- **Save loads**: `SAVE:/SlotData_%d.dat` reads in `affogato/runtime/nnfs.c` trigger `achievements_save_loaded()`, starting a 180-frame grace
  window. The list is an `events` list (docs/achievements.json), and an event has no `earlier` flag: progress read from a save is
  fired right after `save_loaded` (sent once more when it is found outside the window), which the launcher keeps as Casual.
- **Game-internal Bewitchments (RE reference; not currently exposed as Recomp Achievements)**:
  - Bayonetta 3 ships 137 internal Bewitchments (game ids `0 .. 136`, sentinel `137` / `0x89`).
  - Save bitfield: global save object at GOT `0x710249c4f0` (`0x7104e544f0`), 5-entry offset table at GOT `0x71024aa970`
    (`0x71018539a0`), bit `id` at `*(uint32_t *)(save_obj + off_tab[id >> 5] + 0x20e0)` bit `(id & 31)` (`0x7104e7816c .. 0x7104e7817f`).
  - `f_7100b2c6d0(id)` tests the bit, `f_7100b2c700(id)` sets it (138 call sites in `c_0096.c`), `f_7100b21320(id)` returns the
    `COP_ACHIEVEMENT_DETAIL_*` text hash in bank `0x1f` (`f_7100976870`), `f_7100b21340(out[5], chapter)` maps chapters to Bewitchment ids,
    and `f_7100b212c0(id)` returns icon index `0 .. 5`.

## 13. Training room and enemy HP (`p9a0_training`, issue #214)

- **Sub-phase identification**: phase `0x9a0` is shared by Gates of Hell (`p9a0_shop`, hash `0x12fe1475`), the Chapter 1
  opening (`p9a0_ch01_start`, `0x0a340766`), the training room (`p9a0_training`, `0x58722612`), and the Rodin fight
  (`p9a0_DemonRodin_Battle`, `0x7a507082`). The current phase and sub-phase hash (`crc32(lower(name)) & 0x7fffffff`,
  `0x7100c1f9d0`) live at `0x7104d72f0c` (`+0x00` phase, `+0x04` hash).
- **Training room task (`0x7100912604`)**: cycles enemy mode between None (`0`), Stratus (`em2000`, `0x22000`, mode `1`),
  and Floccus (`em2050`, `0x22050`, mode `2`). When switching away from an enemy it calls `vtable[+0x328]` (`0x7100069c18`),
  which sets `[em + 0x23830] = 1` and `[em + 0x160a0] |= 0x8000` (and `vtable[+0x338]` `0x7100069c40` sets `[em + 0x23834] = 1`)
  so `0x71000af3d8` despawns it cleanly.
- **`EmBase` HP & floor**: `EmBase` inherits from `Behavior` (`vtable[+0xf8]` returns `TypeInfo*`; `EmBase::TypeInfo` is
  at GOT `0x710249c3c8` -> `0x71024b9e40`, walked via `parent` pointer at `+0`). Live entities are in the scene linked list
  at `0x71024c1dc0` (`+0x70` head, `+0x78` end; node `+0` entity, `+0x10` next; entity `+0x2c` flags bits `0..1` = dead/destroying,
  `+0x60` `Behavior*`). `EmBase` fields: `+0x16b0` (`s32` hp), `+0x16b4` (`s32` max_hp), `+0xddc8` (`s32` min_hp floor,
  honored by `EmBase::applyDamage` `0x71000d0750`, `EmBase::subHp` `0x7100083618`, and `0x71000d3da4`).
  `games/bayonetta3/runtime/training_mod.h` + `game_shim_eh.c` (`training_inf_hp_tick`) keeps `min_hp >= max_hp / 2` and refills `hp = max_hp`
  every frame in `p9a0_training` while clearing `min_hp` on forced despawn.
