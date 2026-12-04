# RT light editor

A single HTML page for placing the hand-made lights of path tracing (`config/rt_lights.txt`) from a snapshot of the game:
the picture, the depth and the camera of one frame, plus the game's own lights. No server, no install, no dependencies.

## Opening it

- **Chromium, Chrome or Edge**: open `tools/rt-light-editor/index.html` straight from disk (`file://`), press **Open folder**
  and pick the game's data folder (the one holding `config/` and `rt_snap/`). The page reads and writes there through the File
  System Access API: **Save** (Ctrl+S) writes `config/rt_lights.txt`, keeping the file as it was in `rt_lights.txt.bak` on the
  first save. The page looks for new snapshots and for changes to the file once a second.
- **Firefox** (no File System Access): **Open folder** becomes a file picker. Pick `rt_lights.txt` and a snapshot's files
  together (`snap_*.json` with its `.bmp`, `.depth` and `.c5`). **Save** downloads `rt_lights.txt`; put it in `config/` yourself.
- Over http (tests, a second PC): `index.html?snap=<url of snap_*.json>&lights=<url of rt_lights.txt>`.

## The loop with the game

1. In the game, with `ray_tracing = path_tracing`, stop on a good view and press **F8** (or put `snap [dir]` in the
   `WT_RT_CMD` file). The game writes `<data>/rt_snap/snap_<frame>.*` (`WT_RT_SNAP_DIR` moves it).
2. The page shows the newest snapshot: the picture with the lights drawn over it, and top and side views of the depth as a
   point cloud. Double-click to place a light on a surface, drag to move it, tune it in the side panel. **light preview**
   shows each light's unshadowed falloff on the depth, the same formula as the runtime's `lamp_eval`.
3. Save. The game sees the file change (it checks every 30 frames) and reloads it; an unsaved F7 edit in the game is kept
   instead. A save from the game's F7 editor reloads the page's copy the same way.

The runtime side of this loop (F8, the reload on change, `area=`, `box=`, `probe`, `ambient` and the options) is plan work
that lands separately; until it does, the game reads only the Hotel Luigi forms below.

## Snapshot files

`snap_<frame>.json` is written last, so when it is there the other files are complete.

| file | contents |
|---|---|
| `.json` | `version` 1, `frame`, `phase`, `subphase_hash`, `subphase` (null: the runtime does not look names up), `up` (`y`), `camera` (64 floats: view, jittered projection, view-projection, inverse view; row-major, column vectors), `screen` and `depth` (file, w, h, depth `format` `d24` or `f32`), `sun` (colour, direction), `c5` (file name), `rooms_active`, `lights_file` |
| `.bmp` | the presented picture, 24-bit, bottom-up rows |
| `.depth` | the depth, one little-endian u32 a texel, top row first. `d24`: depth in the low 24 bits, the top byte is not depth. 1.0 is sky |
| `.depth.txt` | what `WT_RT_CMD depth` writes next to it: `w h format`, then the 64 camera floats |
| `.c5` | the opaque materials' fragment constant block c5 (0xa00 bytes), raw |

### The game's lights (c5)

Sun colour in c5[0..2] (c5[72..74] in lightmapped scenes), direction towards the sun in c5[4..6], the light count as a u32 in
c5[67], and that many 64-byte records at byte 0x190 + 64 i (32 at most; nothing past the count is valid). In a record, `.lo` and
`.hi` are the low and high half floats of a word: w0 colour R and the type in bits 16..19 (0 sphere, 1 spot, 2 capsule, 3 box,
4 projector, 5 directional, 6 off), w1 G, w2 B and the light channels in `.hi`, w3 falloff start, w4..w6 world position (f32),
w7 range (sphere, capsule) or cos of the outer angle (spot), w8..w10 `.hi` the spot or directional axis, w8 `.lo` the spot's
range. This layout is read from the translated materials and not yet checked against a live dump: if it turns out different,
only `decodeC5` in `index.html` changes. The page shows the game's lights as diamonds.

## rt_lights.txt

```
room <name> none|<ax ay az>{1..4} [area=<sub-phase name>|0x<sub-phase hash>|p<phase>] [box=x0,y0,z0,x1,y1,z1]
point   x y z  r g b  reach                          [soft=<m>] [start=<m>] [name=<label>]
spot    x y z  tx ty tz  half_angle  r g b  reach    [soft=<m>] [start=<m>] [name=<label>]
probe   x y z  r g b  reach                          [wrap=0.5] [start=<m>] [name=<label>]
ambient x0 y0 z0  x1 y1 z1  r g b                    [fade=1] [name=<label>]
```

- World space, y up, game units. Colours are in the materials' units: a daylight sun is about 300-350.
- A room is lit while every condition it states holds: `area=` matches, the camera is inside `box=`, one of its anchors is
  within 0.5 of a game light. A `none` room with no `area=` and no `box=` is always lit.
- `area=`: `p120` is phase 0x120 (any of its sub-phases); `0x7dddaf76` is a sub-phase hash; any other text is a sub-phase name,
  matched by its hash: CRC-32 (zlib's) of the name, and 0x7fffffff. The panel shows the hash it compares.
- `probe` has no shadow and wraps N.L by `wrap`; `ambient` lights the inside of its box, fading over `fade` units at the faces.
- Every Hotel Luigi file is a valid file here, and Hotel Luigi reads the options after the numbers as nothing. The page writes
  back every line it did not edit as it was, comments included.
- Limits the page warns about: 256 rooms, 16 lights a room, names 1-31 characters without spaces, `#` or `=`, lines up to 255.

## Tests

```
node tools/rt-light-editor/test.mjs
```

Runs the page's `<script id="core">` in node: writes a synthetic snapshot to `synth/` (`make_synth.mjs`, not committed), then
checks the format round trip on `fixtures/b3_rt_lights.txt`, area hashes, camera and depth decoding, the c5 decode, which
rooms are lit, and `lampEval` against a port of the runtime's `lamp_eval` (it also fails when those lines in
`runtime/nvn_vk_rt.c` change). When `~/git/Hotel-Luigi/config/rt_lights.txt` exists (or `HL_RT_LIGHTS=<file>`), it also checks
a byte-for-byte round trip of that file; otherwise that test is skipped. `index.html?snap=...&lights=...&selftest=1` runs the
page's own checks in a browser and prints them in the corner.
