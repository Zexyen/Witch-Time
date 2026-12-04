// node tools/rt-light-editor/test.mjs: runs index.html's <script id="core"> in node against the synthetic B3 file, a synthetic
// snapshot (make_synth.mjs, written to synth/ first) and, when it is on this PC, Hotel Luigi's own rt_lights.txt (read, never copied).
import fs from 'node:fs';
import os from 'node:os';
import vm from 'node:vm';
import zlib from 'node:zlib';
import { execFileSync } from 'node:child_process';
import assert from 'node:assert/strict';

const here = p => new URL(p, import.meta.url).pathname;
execFileSync(process.execPath, [here('make_synth.mjs')], { stdio: 'ignore' });
const html = fs.readFileSync(here('index.html'), 'utf8');
const core = /<script id="core">([\s\S]*?)<\/script>/.exec(html)[1];
const ctx = {}; vm.createContext(ctx); vm.runInContext(core + ';this.Core = Core;', ctx);
const C = ctx.Core;
let n = 0, skipped = 0; const t = (name, f) => { f(); n++; console.log('ok', name); };
const ab = b => b.buffer.slice(b.byteOffset, b.byteOffset + b.length);

const hlPath = process.env.HL_RT_LIGHTS || os.homedir() + '/git/Hotel-Luigi/config/rt_lights.txt';
if (fs.existsSync(hlPath)) {
  t('Hotel Luigi file: byte-for-byte round trip, nothing to warn about', () => {
    const s = fs.readFileSync(hlPath, 'utf8'), M = C.parse(s);
    assert.ok(M.rooms.length > 0 && M.rooms.some(R => C.lightsOf(R).length));
    assert.equal(C.serialize(M), s);
    assert.deepEqual([...C.validate(M)], []);
  });
  t('Hotel Luigi file: an edit changes one line only, and HL\'s sscanf still reads it', () => {
    const s = fs.readFileSync(hlPath, 'utf8'), M = C.parse(s), L = M.rooms.flatMap(C.lightsOf).find(L => L.kind === 'point' || L.kind === 'spot');
    const before = C.lightLine(L).split(/\s+/).slice(1).map(Number);
    C.moveLight(L, [1, 0, 0]); C.setOpt(L, 'soft', 0.1);
    const a = s.split('\n'), b = C.serialize(M).split('\n'), diff = a.map((l, i) => l !== b[i] ? i : -1).filter(i => i >= 0);
    assert.equal(a.length, b.length); assert.equal(diff.length, 1);
    const k = L.kind === 'spot' ? 11 : 7, nums = b[diff[0]].split(/\s+/).slice(1, k + 1).map(Number);   // what " spot %f x11" / " point %f x7" reads
    assert.ok(nums.every((v, i) => Math.abs(v - before[i] - (i === 0 || (L.kind === 'spot' && i === 3) ? 1 : 0)) < 1e-3), b[diff[0]]);
    assert.match(b[diff[0]], /  soft=0\.1(  #.*)?$/);
  });
} else { skipped++; console.log('skip Hotel Luigi round trip:', hlPath, 'is not here (HL_RT_LIGHTS=<file> points at another copy)'); }

t('B3 fixture: rooms, kinds, options and comments; byte-for-byte round trip', () => {
  const s = fs.readFileSync(here('fixtures/b3_rt_lights.txt'), 'utf8'), M = C.parse(s);
  assert.equal(C.serialize(M), s); assert.deepEqual([...C.validate(M)], []);
  assert.deepEqual([...M.rooms].map(R => R.name), ['shibuya_street', 'street_fill', 'upstairs', 'lamp_tied', 'training']);
  assert.deepEqual([...M.rooms].map(R => C.lightsOf(R).length), [5, 1, 1, 1, 1]);
  assert.deepEqual([...C.lightsOf(M.rooms[0]).map(L => L.kind)], ['point', 'spot', 'probe', 'ambient', 'point']);
  const [P, S, Q, A, P2] = C.lightsOf(M.rooms[0]);
  assert.equal(C.getOpt(P, 'name'), 'warm_lamp'); assert.equal(C.getOpt(S, 'soft'), '0.1'); assert.equal(C.getOpt(Q, 'start'), '1');
  assert.deepEqual([...A.box], [-10, 0, -15, -6, 6, -5]); assert.equal(P2.comment, '# and so does one after a light');
  P2.dirty = true; assert.equal(C.lightLine(P2), 'point 6 1 -4  90 60 40  8  # and so does one after a light');
  assert.deepEqual([...M.rooms[3].anchors[0]], [-4, 2.5, -6]);
});
t('CRLF and no final newline survive', () => {
  const s = '# x\r\nroom a none\r\npoint 1 2 3  1 1 1  5';
  assert.equal(C.serialize(C.parse(s)), s);
});
t('comments before a room go with that room; the file head stays', () => {
  const s = '# head\n\nroom a none\npoint 0 0 0 1 1 1 5\n\n# about b\nroom b none\npoint 1 1 1 1 1 1 5\n', M = C.parse(s);
  assert.deepEqual([...M.head], ['# head', '']);
  assert.deepEqual([...M.rooms[1].pre], ['', '# about b']);
  M.rooms.splice(1, 1);
  assert.equal(C.serialize(M), '# head\n\nroom a none\npoint 0 0 0 1 1 1 5\n');
});
t('options after the numbers: area/box on rooms, probe and ambient forms, unknown options kept', () => {
  const s = 'room st none area=p120_ShibuyaScramble box=-1,0,-1,1,2,1 future=3\nprobe 0 2 5  20 22 30  12  wrap=0.25 xyz=1\nambient 5 0 5  -5 4 -5  1 2 3  fade=2 name=alley\n', M = C.parse(s), R = M.rooms[0];
  assert.equal(C.getOpt(R, 'area'), 'p120_ShibuyaScramble'); assert.deepEqual([...C.parseBox(C.getOpt(R, 'box'))], [-1, 0, -1, 1, 2, 1]);
  const [P, A] = C.lightsOf(R);
  assert.equal(P.kind, 'probe'); assert.equal(P.reach, 12); assert.equal(C.getOpt(P, 'xyz'), '1');
  assert.equal(A.kind, 'ambient'); assert.equal(C.getOpt(A, 'name'), 'alley');
  A.dirty = true; R.dirty = true;
  assert.equal(C.lightLine(A), 'ambient -5 0 -5 5 4 5  1 2 3  fade=2 name=alley');
  assert.equal(C.roomLine(R), 'room st none  area=p120_ShibuyaScramble box=-1,0,-1,1,2,1 future=3');
  assert.equal(C.parseLight('probe 0 2 5  1 1 1'), null);                        // too few numbers: not a probe
});
t('not ours stays text: stray words, too few numbers, room without anchors', () => {
  const s = 'room a none\npoint 1 2 3 1 1 1 5 extra\nspot 1 2 3\nroom b\n', M = C.parse(s);
  assert.equal(M.rooms.length, 1); assert.equal(C.lightsOf(M.rooms[0]).length, 0); assert.equal(C.serialize(M), s);
});
t('validate: 17 lights, long names, a hash the game cannot have', () => {
  const s = 'room this_name_is_longer_than_31_chars none\n' + 'point 0 0 0 1 1 1 5\n'.repeat(17) + 'room b none area=0x80000000\n', w = C.validate(C.parse(s));
  assert.equal(w.length, 3);
});
t('area=: a name is its crc32 & 0x7fffffff, 0x<hex> a hash, p<hex> a phase', () => {
  assert.equal(C.subphaseHash('p9a0_training'), 0x58722612);                     // runtime/training_mod.h
  for (const s of ['p120_ShibuyaScramble', 'pc20_ChapterSelect', 'x', '']) assert.equal(C.subphaseHash(s), (zlib.crc32(s) & 0x7fffffff) >>> 0);
  assert.deepEqual({ ...C.areaKey('p9a0_training') }, { kind: 2, v: 0x58722612 });
  assert.deepEqual({ ...C.areaKey('0x58722612') }, { kind: 2, v: 0x58722612 });
  assert.deepEqual({ ...C.areaKey('p120') }, { kind: 1, v: 0x120 });
  assert.deepEqual({ ...C.areaKey('P9A0') }, { kind: 1, v: 0x9a0 });
  assert.equal(C.areaKey('room1').kind, 2);
});

const snap = JSON.parse(fs.readFileSync(here('synth/rt_snap/snap_000123.json'), 'utf8')), m = snap.camera;
t('snapshot: JSON checks, and the .depth.txt side file agrees with it', () => {
  assert.deepEqual([...C.checkSnapshot(snap)], []); assert.ok(C.checkSnapshot({ version: 1, camera: [1] }).length);
  const d = fs.readFileSync(here('synth/rt_snap/snap_000123.depth.txt'), 'utf8').trim().split(/\s+/);
  assert.deepEqual(d.slice(0, 3), [String(snap.depth.w), String(snap.depth.h), snap.depth.format]);
  assert.deepEqual(d.slice(3).map(Number), m);
  for (const k of ['screen', 'depth']) assert.ok(fs.existsSync(here('synth/rt_snap/' + snap[k].file)));
  assert.ok(fs.existsSync(here('synth/rt_snap/' + snap.c5)));
});
t('camera: world -> screen -> world at that depth', () => {
  for (const p of [[0, 0, 0], [-3, 1.5, 2], [5, 4, -10]]) {
    const q = C.project(m, p, 800, 448), back = C.unproject(m, q.x / 800, q.y / 448, q.z);
    back.forEach((v, i) => assert.ok(Math.abs(v - p[i]) < 1e-6, `${p} -> ${back}`));
  }
  assert.equal(C.project(m, C.camOf(m).pos.map((v, i) => v - C.camOf(m).fwd[i]), 800, 448), null);   // behind the camera
  const c = C.camOf(m); assert.deepEqual([...c.pos], [1.5, 3.2, 9]);
});
t('depth: D24 with the stencil byte set decodes to the ground and the box', () => {
  const d = C.decodeDepth(ab(fs.readFileSync(here('synth/rt_snap/snap_000123.depth'))), 'd24');
  const W = snap.depth.w, H = snap.depth.h, px = (x, y) => C.unproject(m, (x + 0.5) / W, (y + 0.5) / H, C.viewDepth(m, d[y * W + x]));
  const g = px(400, 440); assert.ok(Math.abs(g[1]) < 0.02, 'ground y ' + g[1]);          // the bottom middle: ground
  const top = C.project(m, [0, 3, -1], W, H), bx = px(Math.round(top.x), Math.round(top.y) + 3);
  assert.ok(Math.abs(bx[1] - 3) < 0.05 && bx[2] < 1.05 && bx[2] > -3.05, 'box top ' + bx);  // the box's top face
  const grid = C.depthGrid(d, W, H, m, 4); let up = 0, cnt = 0;
  for (let k = 0; k < grid.ok.length; k++) if (grid.ok[k] && Math.abs(grid.pos[k * 3 + 1]) < 0.01) { cnt++; if (grid.nrm[k * 3 + 1] > 0.95) up++; }
  assert.ok(cnt > 1000 && up / cnt > 0.9, `ground normals up: ${up}/${cnt}`);
});

/* lamp_eval of runtime/nvn_vk_rt.c (k_rt_head), line for line, on the 40-float record rt_rooms_add packs; probe (kind 3) and
 * ambient (kind 4) as the authoring plan adds them. The GLSL lines it copies are checked below, so a change there fails here. */
function packRecord(L, up) {
  const l = new Float64Array(40), sz = (a, o, v) => v.forEach((x, i) => { a[o + i] = x; });
  if (L.kind === 'ambient') {
    const b = C.boxNorm(L.box), fade = Number(C.getOpt(L, 'fade') ?? 1);
    sz(l, 0, C.centre(L)); l[3] = Math.hypot(b[3] - b[0], b[4] - b[1], b[5] - b[2]) / 2; sz(l, 4, up); sz(l, 8, L.col);
    l[13] = 4; l[15] = -1; sz(l, 16, [b[3] - b[0], b[4] - b[1], b[5] - b[2]]); l[19] = fade;
    sz(l, 24, [1, 0, 0, -b[0], 0, 1, 0, -b[1], 0, 0, 1, -b[2]]);                   // world to box-local (the view's rotation is folded in at runtime)
    return l;
  }
  sz(l, 0, L.p); l[3] = L.reach; l[7] = Number(C.getOpt(L, 'start') ?? 0); sz(l, 8, L.col); l[15] = 0.1;
  if (L.kind === 'spot') {                                                         // rt_rooms_add: l[11] = cos, l[12] = 0.5 (1 + cos), l[14] = l[12] - 1, l[13] = 1
    sz(l, 4, C.normz(C.sub(L.p, L.aim))); l[11] = Math.cos(L.half * Math.PI / 180); l[12] = 0.5 * (1 + l[11]); l[14] = l[12] - 1; l[13] = 1;
  }
  if (L.kind === 'probe') { l[13] = 3; l[15] = -1; l[19] = Number(C.getOpt(L, 'wrap') ?? 0.5); }
  return l;
}
function lampEvalGlsl(l, P, n) {
  const v4 = o => [l[o], l[o + 1], l[o + 2], l[o + 3]], lp = v4(0), ld = v4(4), lc = v4(8), lm = v4(12), lf = v4(16), dt = C.dot;
  if (lm[1] > 3.5) {                                                               // ambient box
    const row = o => l[o] * P[0] + l[o + 1] * P[1] + l[o + 2] * P[2] + l[o + 3], b = [row(24), row(28), row(32)];
    const e = Math.min(Math.min(b[0], Math.min(b[1], b[2])), Math.min(lf[0] - b[0], Math.min(lf[1] - b[1], lf[2] - b[2])));
    if (e <= 0) return 0;
    return (lf[3] > 0 ? Math.min(e / lf[3], 1) : 1) * (0.5 + 0.5 * dt(n, ld));
  }
  let v = C.sub(lp, P); const d2 = dt(v, v);
  if (d2 >= lp[3] * lp[3] || d2 <= 0) return 0;
  const d = Math.sqrt(d2), invd = 1 / d; v = C.scale(v, invd);
  let ndv = dt(n, v);
  if (lm[1] > 2.5) ndv = (ndv + lf[3]) / (1 + lf[3]);                              // probe wrap
  if (ndv <= 0) return 0;
  let c = 0;
  if (lm[1] > 0.5 && lm[1] < 1.5) { c = dt(v, ld); if (c < lc[3]) return 0; }
  const x = Math.max(d - ld[3], 0), t = Math.min(x / Math.max(lp[3] - ld[3], 1e-4), 1), t4 = t * t * t * t;
  let a = ndv * (1 - t4) * (1 - t4) / (x * x + 1);
  if (lm[1] > 0.5 && lm[1] < 1.5) {
    const da = lm[0] - lm[2], db = lc[3] - lm[0];
    const A = da === 0 ? (c < lm[0] ? 1e30 : 0) : Math.max((lm[0] - c) / da, 0), B = db === 0 ? 1e30 : (lc[3] - c) / db;
    const k = Math.min(Math.max(0.5 * (A + B), 0), 1); a *= k * k;
  }
  return a > 0 ? a : 0;
}
t('lampEval is lamp_eval: the shader\'s falloff lines are unchanged, and 4000 random samples agree', () => {
  const rt = fs.readFileSync(here('../../runtime/nvn_vk_rt.c'), 'utf8');
  for (const line of [
    'float x = max(d - ld.w, 0.0), t = min(x / max(lp.w - ld.w, 1e-4), 1.0), t4 = t * t * t * t;',
    'float a = ndv * (1.0 - t4) * (1.0 - t4) / (x * x + 1.0);',
    'if (lm.y > 0.5) { c = dot(v, ld.xyz); if (lm.y < 1.5 && c < lc.w) return vec3(0.0); }',
    'float da = lm.x - lm.z, db = lc.w - lm.x;',
    'float A = da == 0.0 ? (c < lm.x ? 1e30 : 0.0) : max((lm.x - c) / da, 0.0), B = db == 0.0 ? 1e30 : (lc.w - c) / db;',
    'float k = clamp(0.5 * (A + B), 0.0, 1.0);',
    'l[11] = a[11]; l[12] = 0.5f * (1.0f + a[11]); l[14] = l[12] - 1.0f; l[13] = 1.0f;',
  ]) assert.ok(rt.includes(line), 'runtime/nvn_vk_rt.c changed, update lampEval and this test: ' + line);
  let seed = 1; const r = (a, b) => a + (b - a) * ((seed = (seed * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff);
  const up = [0, 1, 0], lights = [
    'point 0 2 0  10 8 6  8', 'point 1 1 1  1 1 1  3  start=1', 'spot 0 5 0  1 0 0  30  5 5 5  12', 'spot 2 3 -1  2 0 3  60  1 2 3  9  start=0.5',
    'probe 0 1 0  3 3 3  6', 'probe 0 1 0  3 3 3  6  wrap=0.2 start=2', 'ambient -2 0 -2  2 4 2  1 1 1', 'ambient -3 0 -1  1 2 3  2 2 2  fade=0.25',
  ].map(C.parseLight);
  let lit = 0;
  for (const L of lights) for (let i = 0; i < 500; i++) {
    const P = [r(-6, 6), r(-1, 6), r(-6, 6)], nn = C.normz([r(-1, 1), r(-1, 1), r(-1, 1)]);
    const a = C.lampEval(L, P, nn, up), b = lampEvalGlsl(packRecord(L, up), P, nn);
    assert.ok(Math.abs(a - b) <= 1e-9 * Math.max(1, Math.abs(b)), `${C.lightLine(L)} at ${P}: page ${a}, shader ${b}`);
    if (b > 0) lit++;
  }
  assert.ok(lit > 800, 'samples lit: ' + lit);
});
t('lampEval hand values: point at 1 unit, facing away, probe wrap, spot cone, ambient fade', () => {
  const P = C.parseLight('point 0 1 0  1 1 1  10'), a = C.lampEval(P, [0, 0, 0], [0, 1, 0], [0, 1, 0]);
  assert.ok(Math.abs(a - 0.5 * (1 - 1e-4) ** 2) < 1e-9, 'point at 1 m ' + a);
  assert.equal(C.lampEval(P, [0, 0, 0], [0, -1, 0], [0, 1, 0]), 0);
  const Q = C.parseLight('probe 0 1 0  1 1 1  10  wrap=0.5'); assert.ok(C.lampEval(Q, [0, 0, 0], [1, 0, 0], [0, 1, 0]) > 0);
  const S = C.parseLight('spot 0 5 0  0 0 0  30  1 1 1  20');
  assert.ok(C.lampEval(S, [0, 0, 0], [0, 1, 0], [0, 1, 0]) > 0); assert.equal(C.lampEval(S, [5, 0, 0], [0, 1, 0], [0, 1, 0]), 0);
  const A = C.parseLight('ambient -2 0 -2  2 4 2  1 1 1  fade=1');
  assert.equal(C.lampEval(A, [0, 2, 0], [0, 1, 0], [0, 1, 0]), 1); assert.equal(C.lampEval(A, [1.5, 2, 0], [0, 1, 0], [0, 1, 0]), 0.5); assert.equal(C.lampEval(A, [3, 2, 0], [0, 1, 0], [0, 1, 0]), 0);
});
t('c5: the sun, c5[67] records at 0x190 + 64 i, type names; off and past-the-count records are left out', () => {
  const c = C.decodeC5(ab(fs.readFileSync(here('synth/rt_snap/snap_000123.c5'))));
  assert.deepEqual([...c.sun.colour], [350, 330, 300]); assert.equal(c.count, 4);
  assert.deepEqual([...c.lights.map(g => g.typeName)], ["sphere", "spot"]); assert.deepEqual([...c.directional.map(g => g.i)], [2]);
  const [s, p] = c.lights;
  assert.deepEqual([...s.pos], [-4, 2.5, -6]); assert.deepEqual([...s.colour], [40, 30, 20]); assert.equal(s.range, 8); assert.equal(s.start, 0.5); assert.equal(s.channels, 1);
  assert.deepEqual([...p.dir], [0, 1, 0]); assert.equal(p.range, 12); assert.ok(Math.abs(p.cosOuter - 0.7) < 1e-6);
  assert.ok(Math.abs(c.directional[0].dir[0] - 0.6) < 1e-3); assert.equal(C.half(0x3c00), 1);
  const b = Buffer.alloc(0xa00); b.writeFloatLE(5, 72 * 4); b.writeUInt32LE(99, 67 * 4);                     // lightmapped: sun in [72..74]; a count past 32
  const z = C.decodeC5(ab(b)); assert.equal(z.sun.colour[0], 5); assert.equal(z.count, 32); assert.equal(z.lights.length, 0);
});
t('rooms active in the synthetic snapshot: name, hash, phase + box, anchor', () => {
  const M = C.parse(fs.readFileSync(here('synth/config/rt_lights.txt'), 'utf8'));
  const game = C.decodeC5(ab(fs.readFileSync(here('synth/rt_snap/snap_000123.c5')))).lights;
  assert.equal(snap.subphase, null);
  assert.deepEqual([...M.rooms].map(R => C.roomActive(R, snap, game)), [true, true, false, true, false]);
  assert.ok(C.roomActive(C.parseRoom('room x none area=p120'), snap, []));
  assert.ok(!C.roomActive(C.parseRoom('room x none area=p121'), snap, []));
  const B = C.parseRoom('room x none box=0,0,0,2,4,10'); assert.ok(C.roomActive(B, snap, [])); C.setOpt(B, 'box', '0,0,0,1,1,1'); assert.ok(!C.roomActive(B, snap, []));
  assert.ok(!C.roomActive(M.rooms[3], snap, []));                               // its game lamp is not in the frame
  assert.ok(C.roomActive(C.parseRoom('room y none'), null, []));
});
console.log(`${n} tests passed` + (skipped ? `, ${skipped} skipped` : ''));
