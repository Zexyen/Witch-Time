// Writes a synthetic B3 scene snapshot in the format of README.md (what F8 / "WT_RT_CMD snap" writes),
// plus a config/rt_lights.txt, into <out> (default ./synth). Own camera math on purpose: the editor's Core must agree with it.
//   node make_synth.mjs [out]
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';

const out = process.argv[2] || new URL('./synth', import.meta.url).pathname;
fs.mkdirSync(path.join(out, 'rt_snap'), { recursive: true });
fs.mkdirSync(path.join(out, 'config'), { recursive: true });

const sub = (a, b) => a.map((x, i) => x - b[i]), dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
const norm = a => { const l = Math.hypot(...a); return a.map(x => x / l); };
const mul = (A, B) => { const C = new Array(16).fill(0); for (let r = 0; r < 4; r++) for (let c = 0; c < 4; c++) for (let k = 0; k < 4; k++) C[r * 4 + c] += A[r * 4 + k] * B[k * 4 + c]; return C; };

// RtCam: row-major, column vectors. [0..15] view, [16..31] projection, [32..47] view-projection, [48..63] inverse view.
const eye = [1.5, 3.2, 9.0], at = [0, 1.0, -2], upw = [0, 1, 0];
const f = norm(sub(at, eye)), r = norm(cross(f, upw)), u = cross(r, f);
const V = [r[0], r[1], r[2], -dot(r, eye), u[0], u[1], u[2], -dot(u, eye), -f[0], -f[1], -f[2], dot(f, eye), 0, 0, 0, 1];
const IV = [r[0], u[0], -f[0], eye[0], r[1], u[1], -f[1], eye[1], r[2], u[2], -f[2], eye[2], 0, 0, 0, 1];
const W = 800, H = 448, SW = 960, SH = 540, n = 0.1, far = 2000, fovy = 50 * Math.PI / 180;
const sy = 1 / Math.tan(fovy / 2), sx = sy * H / W, jx = 0.0004, jy = -0.0003;       // a small jitter in [18] [22], as the game's
const P = [sx, 0, jx, 0, 0, sy, jy, 0, 0, 0, -far / (far - n), -far * n / (far - n), 0, 0, -1, 0];   // d = (m26 z + m27) / -z: 0 at near, 1 at far
const m = [...V, ...P, ...mul(P, V), ...IV];

// the scene: ground y = 0, a box, a back wall; sky beyond
const box = { min: [-2, 0, -3], max: [2, 3, 1] };
function hitScene(o, d) {
    let best = { t: Infinity, n: null, id: 0 };
    const plane = (pn, pd, id, ok) => { const den = dot(pn, d); if (Math.abs(den) < 1e-9) return; const t = -(dot(pn, o) + pd) / den; if (t > 1e-4 && t < best.t) { const p = o.map((x, i) => x + d[i] * t); if (ok(p)) best = { t, n: pn, id }; } };
    plane([0, 1, 0], 0, 1, p => Math.abs(p[0]) < 25 && p[2] > -15 && p[2] < 15);
    plane([0, 0, 1], 15, 2, p => Math.abs(p[0]) < 25 && p[1] < 9 && p[1] > 0);
    let t0 = -Infinity, t1 = Infinity, ax = -1;                               // slab test
    for (let i = 0; i < 3; i++) {
        const a = (box.min[i] - o[i]) / d[i], b = (box.max[i] - o[i]) / d[i], lo = Math.min(a, b), hi = Math.max(a, b);
        if (lo > t0) { t0 = lo; ax = i; } t1 = Math.min(t1, hi);
    }
    if (t0 <= t1 && t0 > 1e-4 && t0 < best.t) { const nn = [0, 0, 0]; nn[ax] = -Math.sign(d[ax]); best = { t: t0, n: nn, id: 3 }; }
    return best;
}
function rayOf(px, py, w, h) {                                                  // the RT shaders' unprojection, in world space
    const ndx = (px + 0.5) / w * 2 - 1, ndy = 1 - (py + 0.5) / h * 2;
    const v = [(ndx + P[2]) / P[0], (ndy + P[6]) / P[5], -1];
    return norm([0, 1, 2].map(j => IV[j * 4] * v[0] + IV[j * 4 + 1] * v[1] + IV[j * 4 + 2] * v[2]));
}

// depth: D24 in the low 24 bits of a u32 (VK_FORMAT_X8_D24 copy layout), 1.0 for the sky, a little noise ("random depth")
const depth = new Uint32Array(W * H);
let seed = 7; const rnd = () => (seed = (seed * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff;
for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
    const d = rayOf(x, y, W, H), h = hitScene(eye, d);
    let dv = 1;
    if (h.t < Infinity) { const p = eye.map((e, i) => e + d[i] * h.t), z = V[8] * p[0] + V[9] * p[1] + V[10] * p[2] + V[11]; dv = (P[10] * z + P[11]) / -z + (rnd() - 0.5) * 2e-7; }
    depth[y * W + x] = (Math.round(Math.max(0, Math.min(1, dv)) * 16777215) & 0xffffff) | 0xab000000;   // stencil bits set: the reader must mask them
}

// screenshot: 24-bit BMP, bottom-up rows, BGR (save_bmp_vk's layout), at another size than the depth
const sun = norm([0.5, 0.8, 0.3]);
const row = (SW * 3 + 3) & ~3, bmp = Buffer.alloc(54 + row * SH);
bmp.write('BM', 0); bmp.writeUInt32LE(bmp.length, 2); bmp.writeUInt32LE(54, 10); bmp.writeUInt32LE(40, 14);
bmp.writeInt32LE(SW, 18); bmp.writeInt32LE(SH, 22); bmp.writeUInt16LE(1, 26); bmp.writeUInt16LE(24, 28);
for (let y = 0; y < SH; y++) for (let x = 0; x < SW; x++) {
    const d = rayOf(x, y, SW, SH), h = hitScene(eye, d);
    let c;
    if (h.t === Infinity) c = [120 + 80 * (1 - y / SH), 160 + 60 * (1 - y / SH), 235];
    else {
        const p = eye.map((e, i) => e + d[i] * h.t), lam = 0.35 + 0.65 * Math.max(0, dot(h.n, sun));
        const base = h.id === 1 ? ((Math.floor(p[0]) + Math.floor(p[2])) & 1 ? [150, 150, 140] : [110, 110, 105]) : h.id === 2 ? [170, 120, 90] : [90, 130, 170];
        c = base.map(v => v * lam);
    }
    const o = 54 + (SH - 1 - y) * row + x * 3;
    bmp[o] = c[2]; bmp[o + 1] = c[1]; bmp[o + 2] = c[0];
}

// the materials' c5 (0xa00 bytes): sun colour [0..2], towards the sun [4..6], light count [67], 64-byte light records at
// byte 0x190 + 64 i (README.md, "The game's lights"): word 0 colour R half + type in bits 16..19, words 1-2 G and B halves,
// channel mask in word 2's high half, falloff start half in word 3, f32 position in words 4-6, f32 word 7, halves in words 8-10
const c5 = Buffer.alloc(0xa00);
const half = v => { const b = new Float32Array([v]), i = new Uint32Array(b.buffer)[0]; const s = (i >>> 16) & 0x8000, e = ((i >>> 23) & 0xff) - 127 + 15, mm = (i >>> 13) & 0x3ff; return e <= 0 ? s : e >= 31 ? s | 0x7c00 : s | (e << 10) | mm; };
const hl = (h, l) => ((half(h) << 16 | half(l)) >>> 0);
[350, 330, 300].forEach((v, i) => c5.writeFloatLE(v, i * 4)); sun.forEach((v, i) => c5.writeFloatLE(v, 16 + i * 4));
const lamp = (i, type, col, pos, w7, w3, w8_10) => {
    const o = 0x190 + 64 * i;
    c5.writeUInt32LE((type << 16 | half(col[0])) >>> 0, o); c5.writeUInt32LE(half(col[1]), o + 4); c5.writeUInt32LE((0x0001 << 16 | half(col[2])) >>> 0, o + 8); c5.writeUInt32LE(half(w3), o + 12);
    pos.forEach((v, j) => c5.writeFloatLE(v, o + 16 + j * 4)); c5.writeFloatLE(w7, o + 28);
    (w8_10 || []).forEach((v, j) => c5.writeUInt32LE(v, o + 32 + j * 4));
};
lamp(0, 0, [40, 30, 20], [-4, 2.5, -6], 8, 0.5);                                              // sphere: S 0.5, R 8
lamp(1, 1, [60, 60, 70], [3, 4, 0], 0.7, 0, [hl(0, 12), hl(1, 1), hl(0, 0.2)]);               // spot: cos outer 0.7, axis up (towards the light), range 12
lamp(2, 5, [5, 5, 6], [0, 0, 0], 0, 0, [hl(0.6, 0), hl(0.8, 0), hl(0, 0)]);                   // directional
lamp(3, 6, [9, 9, 9], [1, 1, 1], 4, 0);                                                        // type 6: off
lamp(4, 0, [70, 70, 70], [2, 2, 2], 4, 0);                                                     // past the count: stale, never read
c5.writeUInt32LE(4, 67 * 4);

const subphase = 'p120_ShibuyaScramble', hash = (zlib.crc32(subphase) & 0x7fffffff) >>> 0;
const stem = 'snap_000123';
fs.writeFileSync(path.join(out, 'rt_snap', stem + '.depth'), Buffer.from(depth.buffer));
fs.writeFileSync(path.join(out, 'rt_snap', stem + '.depth.txt'), `${W} ${H} d24\n` + [0, 1, 2, 3].map(r => m.slice(r * 16, r * 16 + 16).join(' ')).join('\n') + '\n');   // rt_depth_dump's side file
fs.writeFileSync(path.join(out, 'rt_snap', stem + '.bmp'), bmp);
fs.writeFileSync(path.join(out, 'rt_snap', stem + '.c5'), c5);
fs.writeFileSync(path.join(out, 'rt_snap', stem + '.json'), JSON.stringify({
    version: 1, game: 'witch-time', frame: 123, phase: 0x120, subphase_hash: hash, subphase: null, up: 'y',   // the runtime does not look the name up: null
    camera: m, screen: { file: stem + '.bmp', w: SW, h: SH }, depth: { file: stem + '.depth', w: W, h: H, format: 'd24' },
    sun: { colour: [350, 330, 300], dir: sun, density: 0.5 }, c5: stem + '.c5', rooms_active: ['shibuya_street'], mode: 28, lights_file: 'config/rt_lights.txt',
}, null, 1));
fs.copyFileSync(new URL('./fixtures/b3_rt_lights.txt', import.meta.url), path.join(out, 'config', 'rt_lights.txt'));   // the fixture is written for this scene
console.log('wrote', out, 'hash', hash.toString(16));
