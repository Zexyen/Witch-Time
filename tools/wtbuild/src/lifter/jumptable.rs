//! [witchtime] `br` jump tables decoded at lift time. A function with a `br` jumps through `L_dispatch: switch (jt)`;
//! with a case for every instruction, every label is a merge point and clang optimises the function as one big loop.
//! A compiler's jump table is bounded and read-only, so its targets are known here:
//!
//!   cmp wI, #N; b.hi ...   (or b.ls to the table; or and wI, wJ, #2^n-1)   the bound
//!   adrp xA, page; add xA, xA, #lo   (or adr xA)                          the table, in a read-only segment
//!   adr xB, base           (or adrp + add; or xB = xA)                    the base the entries are added to
//!   ldrb / ldrh / ldr / ldrsb / ldrsh / ldrsw wE, [xA, xI ...]            the entry
//!   add xT, xB, xE, lsl #s (or sxtw #s)
//!   br xT
//!
//! The load, the add and the `br` are one straight run; the table, the base and the bound are what a forward pass over
//! the function's branches proves on every path to them (registers x19-x29 kept across calls, as AAPCS64 and the
//! compiler that hoisted them there assume). The pass follows the decoded tables' own edges and is run again until
//! their targets stop changing. A function whose every `br` decodes switches over the union of their targets; any
//! other keeps the full list.

use super::Image;
use std::collections::{BTreeSet, HashMap, HashSet};

/// The largest table taken
const MAX_ENTRIES: u64 = 4096;

/// WTBUILD_JUMP_TABLES=0: every dispatch lists every instruction, as before
pub fn on() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WTBUILD_JUMP_TABLES").map_or(true, |v| v != "0"))
}

/// (br sites, decoded sites, the dispatch's cases when every site decoded)
pub struct Tables {
    pub sites: usize,
    pub decoded: usize,
    pub targets: Option<BTreeSet<i64>>,
}

const W: u64 = 0xffff_ffff;

/// What a register is known to hold: a constant, at most a value, its low 32 bits at most a value, or anything
#[derive(Clone, Copy, PartialEq, Debug)]
enum V {
    Top,
    K(u64),
    Le(u64),
    Lo(u64),
}

impl V {
    /// a bound on all 64 bits
    fn max(self) -> Option<u64> {
        match self {
            V::K(v) | V::Le(v) => Some(v),
            _ => None,
        }
    }
    /// a bound on the low 32 bits
    fn lo(self) -> Option<u64> {
        match self {
            V::K(v) => Some(v & W),
            V::Le(b) => Some(b.min(W)),
            V::Lo(b) => Some(b),
            V::Top => None,
        }
    }
    fn meet(self, o: V) -> V {
        if self == o {
            return self;
        }
        if let (Some(a), Some(b)) = (self.max(), o.max()) {
            return V::Le(a.max(b));
        }
        if let (Some(a), Some(b)) = (self.lo(), o.lo()) {
            return V::Lo(a.max(b));
        }
        V::Top
    }
    /// all 64 bits at most n
    fn cap(self, n: u64) -> V {
        match self {
            V::K(v) => V::K(v),
            V::Le(b) => V::Le(b.min(n)),
            _ => V::Le(n),
        }
    }
    /// the low 32 bits at most n
    fn cap32(self, n: u64) -> V {
        match self {
            V::K(v) => V::K(v),
            V::Le(b) if b <= W => V::Le(b.min(n)),
            v => V::Lo(v.lo().unwrap_or(n).min(n)),
        }
    }
    /// as the zero-extended result of a 32-bit operation
    fn w(self) -> V {
        match self {
            V::K(v) => V::K(v & W),
            v => V::Le(v.lo().unwrap_or(W)),
        }
    }
}

/// registers x0-x30 and the last `cmp xN, #imm` (unsigned; register, immediate, 64-bit) while xN is unchanged
#[derive(Clone, PartialEq)]
struct St {
    r: [V; 31],
    cmp: Option<(u32, u64, bool)>,
}

const TOP: St = St { r: [V::Top; 31], cmp: None };

fn rd(w: u32) -> u32 {
    w & 31
}
fn rn(w: u32) -> u32 {
    (w >> 5) & 31
}
fn rm(w: u32) -> u32 {
    (w >> 16) & 31
}
fn writes(s: &str, r: u32) -> bool {
    s.contains(&format!("c->x[{}] = ", r)) || s.contains(&format!("c->x[{}] +=", r))
}
fn sets_flags(s: &str) -> bool {
    ["adds32", "adds64", "logic32", "logic64", "fcmp", "set_nzcv"].iter().any(|f| s.contains(f))
}
fn pcrel(w: u32) -> i64 {
    super::sext((((w >> 5) & 0x7ffff) << 2 | (w >> 29) & 3) as i64, 21)
}
fn is_call(w: u32) -> bool {
    w & 0xfc000000 == 0x94000000 || w & 0xfffffc1f == 0xd63f0000 || w & 0xffe0001f == 0xd4000001
}
/// b, br, ret, brk, and anything else that never goes on to the next instruction
fn ends(w: u32, s: &str) -> bool {
    w & 0xfc000000 == 0x14000000
        || w & 0xfffffc1f == 0xd61f0000
        || w & 0xfffffc1f == 0xd65f0000
        || w & 0xffe0001f == 0xd4200000
        || s.starts_with("return;")
        || s.starts_with("goto ")
}

/// `lines` are the statements of [entry, entry + 4 * lines.len()) as emitted (after the port's edits); `edited` the
/// statements the port changed (taken as unknown), `pads` the landing pads (entries with unknown registers).
pub fn decode(im: &Image, entry: i64, lines: &[(i64, String)], edited: &HashSet<i64>, pads: &[i64]) -> Tables {
    let sites: Vec<usize> = (0..lines.len()).filter(|&i| lines[i].1.starts_with("{ jt = ")).collect();
    let mut t = Tables {
        sites: sites.len(),
        decoded: 0,
        targets: None,
    };
    if sites.is_empty() || !on() || lines.iter().enumerate().any(|(i, (pc, _))| *pc != entry + 4 * i as i64) {
        return t;
    }
    let n = lines.len();
    let idx = |a: i64| -> Option<usize> { (a >= entry && a < entry + 4 * n as i64 && a & 3 == 0).then(|| ((a - entry) / 4) as usize) };
    // the gotos of every statement: (from, to)
    let mut gotos: Vec<(usize, usize)> = Vec::new();
    for (i, (_, s)) in lines.iter().enumerate() {
        let mut rest = s.as_str();
        while let Some(k) = rest.find("goto L_") {
            rest = &rest[k + 7..];
            let len = rest.bytes().take_while(|b| b.is_ascii_hexdigit()).count();
            if let Some(j) = i64::from_str_radix(&rest[..len], 16).ok().and_then(idx) {
                gotos.push((i, j));
            }
        }
    }
    let unknown: Vec<usize> = std::iter::once(0).chain(pads.iter().filter_map(|&p| idx(p))).collect();
    let mut known: HashMap<usize, Vec<i64>> = HashMap::new();
    for _round in 0..8 {
        let st = flow(im, lines, edited, &gotos, &unknown, &known, &idx);
        let mut now = HashMap::new();
        // a site no path reaches yet (only through a table not decoded yet) waits for the next round
        let (mut decoded, mut failed) = (0, false);
        for &i in &sites {
            if st[i].is_none() {
                decoded += 1;
            } else if let Some(v) = site(im, lines, &st, edited, &gotos, &unknown, &known, &idx, i) {
                decoded += 1;
                now.insert(i, v);
            } else {
                failed = true;
            }
        }
        t.decoded = decoded;
        if failed {
            return t;
        }
        if now == known {
            let end = entry + 4 * n as i64;
            t.targets = Some(known.values().flatten().cloned().filter(|&a| entry <= a && a < end && a & 3 == 0).collect());
            return t;
        }
        known = now;
    }
    t.decoded = 0;
    t
}

/// the state before every statement (None: not reached)
fn flow(
    im: &Image,
    lines: &[(i64, String)],
    edited: &HashSet<i64>,
    gotos: &[(usize, usize)],
    unknown: &[usize],
    known: &HashMap<usize, Vec<i64>>,
    idx: &dyn Fn(i64) -> Option<usize>,
) -> Vec<Option<St>> {
    let n = lines.len();
    let mut out: Vec<Vec<usize>> = vec![Vec::new(); n];
    for &(a, b) in gotos {
        out[a].push(b);
    }
    for (&i, ts) in known {
        out[i].extend(ts.iter().filter_map(|&a| idx(a)));
    }
    let mut st: Vec<Option<St>> = vec![None; n];
    let mut work: Vec<usize> = Vec::new();
    let put = |st: &mut Vec<Option<St>>, work: &mut Vec<usize>, j: usize, s: St| {
        let m = match &st[j] {
            None => s,
            Some(o) => St {
                r: std::array::from_fn(|k| o.r[k].meet(s.r[k])),
                cmp: if o.cmp == s.cmp { o.cmp } else { None },
            },
        };
        if st[j].as_ref() != Some(&m) {
            st[j] = Some(m);
            work.push(j);
        }
    };
    for &u in unknown {
        put(&mut st, &mut work, u, TOP);
    }
    while let Some(i) = work.pop() {
        let s = st[i].clone().unwrap();
        let (pc, text) = &lines[i];
        let w = im.word(*pc);
        let plain = !edited.contains(pc);
        let after = step(&s, w, *pc, text, plain);
        // a b.cond after a cmp bounds its register on one of its edges
        let bcond = plain && w & 0xff000010 == 0x54000000;
        let refine = |s: &St, taken: bool| -> St {
            let mut s = s.clone();
            if let (true, Some((r, imm, sf))) = (bcond, s.cmp) {
                let bound = match (w & 0xf, taken) {
                    (9, true) | (0, true) | (8, false) | (1, false) => Some(imm),
                    (3, true) | (2, false) => imm.checked_sub(1),
                    _ => None,
                };
                if let Some(b) = bound {
                    let v = s.r[r as usize];
                    s.r[r as usize] = if sf { v.cap(b) } else { v.cap32(b) };
                }
            }
            s
        };
        for &j in &out[i] {
            put(&mut st, &mut work, j, refine(&after, true));
        }
        // a code mod switch (#253) may turn a stock b or ret into a word that goes on
        if i + 1 < n && (!ends(w, text) || text.starts_with("{ extern volatile unsigned char game_mod_on")) {
            put(&mut st, &mut work, i + 1, refine(&after, false));
        }
    }
    st
}

/// the state after statement `s` (word w at pc)
fn step(s: &St, w: u32, pc: i64, text: &str, plain: bool) -> St {
    let mut o = s.clone();
    if !plain || text.contains("guest_unimpl") {
        return TOP;
    }
    if is_call(w) {
        for r in (0..19).chain([30]) {
            o.r[r] = V::Top;
        }
        o.cmp = None;
        return o;
    }
    let sf = w >> 31 != 0;
    let wide = |v: V| if sf { v } else { v.w() };
    let set: Option<(u32, V)> = if w & 0x9f000000 == 0x10000000 && rd(w) != 31 {
        Some((rd(w), V::K((pc + pcrel(w)) as u64)))
    } else if w & 0x9f000000 == 0x90000000 && rd(w) != 31 {
        Some((rd(w), V::K(((pc & !0xfff) + (pcrel(w) << 12)) as u64)))
    } else if w & 0xff800000 == 0x91000000 && rd(w) != 31 && rn(w) != 31 {
        let imm = (((w >> 10) & 0xfff) as u64) << if w & (1 << 22) != 0 { 12 } else { 0 };
        Some((
            rd(w),
            if let V::K(v) = s.r[rn(w) as usize] {
                V::K(v.wrapping_add(imm))
            } else {
                V::Top
            },
        ))
    } else if w & 0x7f800000 == 0x12000000 && rd(w) != 31 && (sf || (w >> 22) & 1 == 0) {
        // and (immediate)
        let (m, _) = super::decode_bitmasks((w >> 22) & 1, (w >> 10) & 0x3f, (w >> 16) & 0x3f, if sf { 64 } else { 32 }).unwrap_or((u64::MAX, 0));
        let v = match (rn(w), s.r.get(rn(w) as usize)) {
            (31, _) => V::K(0),
            (_, Some(V::K(v))) => V::K(v & m),
            (_, Some(&v)) if m <= W => V::Le(m.min(v.lo().unwrap_or(m))),
            (_, Some(&v)) => v.cap(m),
            _ => V::Top,
        };
        Some((rd(w), wide(v)))
    } else if w & 0x7fe0ffe0 == 0x2a0003e0 && rd(w) != 31 {
        // mov (orr with the zero register)
        let v = if rm(w) == 31 { V::K(0) } else { s.r[rm(w) as usize] };
        Some((rd(w), wide(v)))
    } else {
        None
    };
    if let Some((r, v)) = set {
        o.r[r as usize] = v;
        if o.cmp.is_some_and(|c| c.0 == r) {
            o.cmp = None;
        }
        return o;
    }
    for r in 0..31u32 {
        if writes(text, r) {
            // what a write of 32 bits or a narrow load leaves in the upper bits
            let k = format!("c->x[{}] = ", r);
            let tail = text.split(&k).nth(1).unwrap_or("");
            o.r[r as usize] = if tail.starts_with("(uint32_t)(") || tail.starts_with("(uint64_t)(rd32(") {
                V::Le(W)
            } else if tail.starts_with("(uint64_t)(rd16(") {
                V::Le(0xffff)
            } else if tail.starts_with("(uint64_t)(rd8(") {
                V::Le(0xff)
            } else {
                V::Top
            };
            if o.cmp.is_some_and(|c| c.0 == r) {
                o.cmp = None;
            }
        }
    }
    if w & 0x7f80001f == 0x7100001f && rn(w) != 31 {
        let imm = (((w >> 10) & 0xfff) as u64) << if w & (1 << 22) != 0 { 12 } else { 0 };
        o.cmp = Some((rn(w), imm, sf));
    } else if sets_flags(text) {
        o.cmp = None;
    }
    o
}

/// one site's targets, from the states before its statements
fn site(
    im: &Image,
    lines: &[(i64, String)],
    st: &[Option<St>],
    edited: &HashSet<i64>,
    gotos: &[(usize, usize)],
    unknown: &[usize],
    known: &HashMap<usize, Vec<i64>>,
    idx: &dyn Fn(i64) -> Option<usize>,
    br: usize,
) -> Option<Vec<i64>> {
    let w = |j: usize| im.word(lines[j].0);
    let wbr = w(br);
    let tr = rn(wbr);
    if wbr != 0xd61f0000 | tr << 5 || tr == 31 {
        return None;
    }
    // the straight run the load, the add and the br are in: no label is jumped to inside it
    let jumped = |j: usize| unknown.contains(&j) || gotos.iter().any(|g| g.1 == j) || known.values().flatten().any(|&a| idx(a) == Some(j));
    let def = |r: u32, before: usize| -> Option<usize> {
        let mut j = before;
        while j > 0 && !jumped(j) {
            j -= 1;
            if is_call(w(j)) || ends(w(j), &lines[j].1) {
                return None;
            }
            if writes(&lines[j].1, r) {
                return Some(j);
            }
        }
        None
    };
    let ja = def(tr, br)?;
    let wa = w(ja);
    // (base register, entry register, extend: 0 = as is, 1 = uxtw, 2 = sxtw, shift)
    let mut forms = Vec::new();
    if wa & 0xffe00000 == 0x8b000000 && rd(wa) == tr {
        let s = (wa >> 10) & 0x3f;
        forms.push((rn(wa), rm(wa), 0, s));
        if s == 0 {
            forms.push((rm(wa), rn(wa), 0, 0));
        }
    } else if wa & 0xffe00000 == 0x8b200000 && rd(wa) == tr {
        let (opt, s) = ((wa >> 13) & 7, (wa >> 10) & 7);
        let ext = match opt {
            2 => 1,
            6 => 2,
            3 | 7 => 0,
            _ => return None,
        };
        forms.push((rn(wa), rm(wa), ext, s));
    }
    for (rb, re, ext, shift) in forms {
        if rb == 31 || re == 31 || rb == re {
            continue;
        }
        let Some(jl) = def(re, ja) else { continue };
        if [br, ja, jl].iter().any(|&j| edited.contains(&lines[j].0)) {
            continue;
        }
        let wl = w(jl);
        // LDR (register offset), integer: size 0-2, opc 1 (zero-extend) / 2 (sign-extend to 64) / 3 (to 32)
        let (size, opc) = (wl >> 30, (wl >> 22) & 3);
        if wl & 0x3f200c00 != 0x38200800 || rd(wl) != re || size > 2 || opc == 0 || (size == 2 && opc == 3) {
            continue;
        }
        let (ra, ri, lopt, scaled) = (rn(wl), rm(wl), (wl >> 13) & 7, (wl >> 12) & 1 != 0);
        if !(lopt == 2 || lopt == 3 || lopt == 6 || lopt == 7) || (size > 0 && !scaled) || ra == 31 || ri == 31 || ra == re {
            continue;
        }
        let (Some(sl), Some(sa)) = (&st[jl], &st[ja]) else { continue };
        let (V::K(table), V::K(base)) = (sl.r[ra as usize], sa.r[rb as usize]) else {
            continue;
        };
        // the index: its 64 bits, or (uxtw / sxtw) its low 32
        let iv = sl.r[ri as usize];
        let Some(bound) = (if lopt & 1 == 0 { iv.lo() } else { iv.max() }) else {
            continue;
        };
        if bound >= MAX_ENTRIES {
            continue;
        }
        let (table, n) = (table as i64, 1i64 << size);
        let len = (bound as i64 + 1) * n;
        let Some(off) = im.read_only(table, len) else { continue };
        if im.patches.keys().chain(im.switches.words.keys().map(|o| im.base + o).collect::<Vec<_>>().iter()).any(|&p| p + 4 > table && p < table + len) {
            continue;
        }
        let mut out = Vec::new();
        for k in 0..=bound as usize {
            let o = off + k * n as usize;
            let raw = match size {
                0 => im.img[o] as u64,
                1 => u16::from_le_bytes([im.img[o], im.img[o + 1]]) as u64,
                _ => u32::from_le_bytes(im.img[o..o + 4].try_into().unwrap()) as u64,
            };
            let bits = 8 << size;
            let sx = (((raw << (64 - bits)) as i64) >> (64 - bits)) as u64;
            let v: u64 = match opc {
                1 => raw,
                2 => sx,
                _ => sx as u32 as u64,
            };
            let v = match ext {
                1 => v as u32 as u64,
                2 => v as u32 as i32 as i64 as u64,
                _ => v,
            };
            out.push(base.wrapping_add(v << shift) as i64);
        }
        out.sort_unstable();
        out.dedup();
        return Some(out);
    }
    None
}

impl Image {
    /// the file offset of [addr, addr + len) when a read-only PT_LOAD of the image holds all of it
    pub fn read_only(&self, addr: i64, len: i64) -> Option<usize> {
        use crate::util::{u16_at, u32_at, u64_at};
        let img = &self.img;
        if img.len() < 0x40 || len <= 0 {
            return None;
        }
        let phoff = u64_at(img, 0x20) as usize;
        for i in 0..u16_at(img, 0x38) as usize {
            let p = phoff + i * 0x38;
            if p + 0x38 > img.len() || u32_at(img, p) != 1 || u32_at(img, p + 4) & 2 != 0 {
                continue;
            }
            let (off, va, fsz) = (u64_at(img, p + 8) as i64, u64_at(img, p + 16) as i64, u64_at(img, p + 32) as i64);
            let lo = self.base + va;
            if lo <= addr && addr + len <= lo + fsz {
                let o = (off + addr - lo) as usize;
                return (o + len as usize <= img.len()).then_some(o);
            }
        }
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// a byte table reached by a `b.ls` past the bound's own block (a join into the table's run), its entries at
    /// base + 0x3010 in a read-only segment; without the cmp the bound is unknown and the full list stays
    #[test]
    fn bounded_table_through_a_join() {
        const E: i64 = 0x7100001000;
        let code = |cmp: u32| {
            vec![
                cmp,        // cmp w0, #2
                0x54000069, // b.ls E+0x10
                0x52800000, // mov w0, #0
                0xd65f03c0, // ret
                0xd0000009, // adrp x9, E+0x2000
                0x91004129, // add x9, x9, #0x10
                0x1000008a, // adr x10, E+0x28
                0x3860492b, // ldrb w11, [x9, w0, uxtw]
                0x8b0b094a, // add x10, x10, x11, lsl #2
                0xd61f0140, // br x10
                0xd65f03c0, 0xd65f03c0, 0xd65f03c0,
            ]
        };
        // an ELF header with one read-only PT_LOAD: vaddr 0x3000 at file offset 0x100
        let mut img = vec![0u8; 0x200];
        img[0x20..0x28].copy_from_slice(&0x40u64.to_le_bytes());
        img[0x38..0x3a].copy_from_slice(&1u16.to_le_bytes());
        img[0x40..0x44].copy_from_slice(&1u32.to_le_bytes());
        img[0x44..0x48].copy_from_slice(&4u32.to_le_bytes());
        img[0x48..0x50].copy_from_slice(&0x100u64.to_le_bytes());
        img[0x50..0x58].copy_from_slice(&0x3000u64.to_le_bytes());
        img[0x60..0x68].copy_from_slice(&0x100u64.to_le_bytes());
        img[0x110..0x113].copy_from_slice(&[0, 1, 2]);
        for (cmp, want) in [(0x7100081f, Some(vec![E + 0x28, E + 0x2c, E + 0x30])), (0xd503201f, None)] {
            let words = code(cmp);
            let end = E + 4 * words.len() as i64;
            let im = Image {
                img: img.clone(),
                base: 0x7100000000,
                file_off: 0,
                text_size: 0x3000,
                orig_text_size: 0x3000,
                rela: 0,
                relasz: 0,
                jmprel: 0,
                pltrelsz: 0,
                symtab: 0,
                strtab: 0,
                patches: words.iter().enumerate().map(|(i, &w)| (E + 4 * i as i64, w)).collect(),
                fps_counters: Default::default(),
                switches: Default::default(),
                b3: false,
            };
            let lines: Vec<(i64, String)> = (0..words.len())
                .map(|i| (E + 4 * i as i64, crate::lifter::lift_word(words[i], E + 4 * i as i64, E, end).0))
                .collect();
            let t = decode(&im, E, &lines, &HashSet::new(), &[]);
            assert_eq!(t.sites, 1);
            assert_eq!(t.targets.map(|t| t.into_iter().collect::<Vec<_>>()), want, "{:?}", lines);
        }
    }
}
