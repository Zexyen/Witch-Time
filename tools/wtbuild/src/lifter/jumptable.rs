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

/// (br sites, decoded sites, the dispatch's cases when every site decoded, br site indices proven to be external tail calls)
pub struct Tables {
    pub sites: usize,
    pub decoded: usize,
    pub targets: Option<BTreeSet<i64>>,
    pub tailcalls: HashSet<usize>,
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

/// registers x0-x30, which registers (plus [31] = stack slots) may hold an address derived from adr/adrp, and the last
/// `cmp`/`ccmp xN, #imm` (unsigned; register, immediate, 64-bit, optional fallback nzcv for ccmp) while xN is unchanged
#[derive(Clone, PartialEq)]
struct St {
    r: [V; 31],
    pc_derived: [bool; 32],
    cmp: Option<(u32, u64, bool, Option<u8>)>,
}

const TOP: St = St {
    r: [V::Top; 31],
    pc_derived: [false; 32],
    cmp: None,
};
const TAINTED: St = St {
    r: [V::Top; 31],
    pc_derived: [true; 32],
    cmp: None,
};

fn cond_holds(cc: u32, nzcv: u8) -> bool {
    let (n, z, c, v) = ((nzcv >> 3) & 1 != 0, (nzcv >> 2) & 1 != 0, (nzcv >> 1) & 1 != 0, nzcv & 1 != 0);
    let r = match cc >> 1 {
        0 => z,
        1 => c,
        2 => n,
        3 => v,
        4 => c && !z,
        5 => n == v,
        6 => n == v && !z,
        _ => return true,
    };
    if cc & 1 != 0 { !r } else { r }
}

/// true when any `c->x[k]` read (not on the LHS of ` = `) in `text` is marked in `pc_derived`
fn reads_pc_derived(text: &str, pc_derived: &[bool; 32]) -> bool {
    let mut rest = text;
    while let Some(pos) = rest.find("c->x[") {
        rest = &rest[pos + 5..];
        let Some(end) = rest.find(']') else { break };
        let after = &rest[end + 1..];
        if !after.starts_with(" = ") {
            if let Ok(k) = rest[..end].parse::<usize>() {
                if k < 32 && pc_derived[k] {
                    return true;
                }
            }
        }
        rest = after;
    }
    false
}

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

#[derive(PartialEq, Clone)]
enum Site {
    Table(Vec<i64>),
    TailCall,
}

/// `lines` are the statements of [entry, entry + 4 * lines.len()) as emitted (after the port's edits); `edited` the
/// statements the port changed (taken as unknown), `pads` the landing pads (entries with unknown registers).
pub fn decode(im: &Image, entry: i64, lines: &[(i64, String)], edited: &HashSet<i64>, pads: &[i64]) -> Tables {
    let sites: Vec<usize> = (0..lines.len()).filter(|&i| lines[i].1.starts_with("{ jt = ")).collect();
    let mut t = Tables {
        sites: sites.len(),
        decoded: 0,
        targets: None,
        tailcalls: HashSet::new(),
    };
    if sites.is_empty() || !on() || lines.iter().enumerate().any(|(i, (pc, _))| *pc != entry + 4 * i as i64) {
        return t;
    }
    let n = lines.len();
    let end = entry + 4 * n as i64;
    let idx = |a: i64| -> Option<usize> { (a >= entry && a < end && a & 3 == 0).then(|| ((a - entry) / 4) as usize) };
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
        let mut tailcalls = HashSet::new();
        // a site no path reaches yet (only through a table not decoded yet) waits for the next round
        let (mut decoded, mut failed) = (0, false);
        for &i in &sites {
            if st[i].is_none() {
                decoded += 1;
            } else if let Some(s) = site(im, entry, end, lines, &st, edited, &gotos, &unknown, &known, &idx, i) {
                decoded += 1;
                match s {
                    Site::Table(v) => {
                        now.insert(i, v);
                    }
                    Site::TailCall => {
                        tailcalls.insert(i);
                    }
                }
            } else {
                failed = true;
            }
        }
        t.decoded = decoded;
        if failed {
            return t;
        }
        if now == known {
            t.targets = Some(known.values().flatten().cloned().filter(|&a| entry <= a && a < end && a & 3 == 0).collect());
            t.tailcalls = tailcalls;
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
                pc_derived: std::array::from_fn(|k| o.pc_derived[k] || s.pc_derived[k]),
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
        // a b.cond after a cmp / ccmp bounds its register on an edge the fallback nzcv cannot produce
        let bcond = plain && w & 0xff000010 == 0x54000000;
        let refine = |s: &St, taken: bool| -> St {
            let mut s = s.clone();
            if let (true, Some((r, imm, sf, fallback))) = (bcond, s.cmp) {
                let cc = w & 0xf;
                if fallback.is_none_or(|nzcv| cond_holds(cc, nzcv) != taken) {
                    let bound = match (cc, taken) {
                        (9, true) | (0, true) | (8, false) | (1, false) => Some(imm),
                        (3, true) | (2, false) => imm.checked_sub(1),
                        _ => None,
                    };
                    if let Some(b) = bound {
                        let v = s.r[r as usize];
                        s.r[r as usize] = if sf { v.cap(b) } else { v.cap32(b) };
                    }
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
        return TAINTED;
    }
    if is_call(w) {
        for r in (0..19).chain([30]) {
            o.r[r] = V::Top;
            o.pc_derived[r] = false;
        }
        o.cmp = None;
        return o;
    }
    let sf = w >> 31 != 0;
    let wide = |v: V| if sf { v } else { v.w() };
    let set: Option<(u32, V, bool)> = if w & 0x9f000000 == 0x10000000 && rd(w) != 31 {
        Some((rd(w), V::K((pc + pcrel(w)) as u64), true))
    } else if w & 0x9f000000 == 0x90000000 && rd(w) != 31 {
        Some((rd(w), V::K(((pc & !0xfff) + (pcrel(w) << 12)) as u64), true))
    } else if w & 0xff800000 == 0x91000000 && rd(w) != 31 && rn(w) != 31 {
        let imm = (((w >> 10) & 0xfff) as u64) << if w & (1 << 22) != 0 { 12 } else { 0 };
        let pcd = s.pc_derived[rn(w) as usize];
        Some((
            rd(w),
            if let V::K(v) = s.r[rn(w) as usize] {
                V::K(v.wrapping_add(imm))
            } else {
                V::Top
            },
            pcd,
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
        Some((rd(w), wide(v), rn(w) != 31 && s.pc_derived[rn(w) as usize]))
    } else if w & 0x7f800000 == 0x32000000 && rd(w) != 31 && rn(w) == 31 && (sf || (w >> 22) & 1 == 0) {
        // mov (orr immediate with the zero register)
        let (m, _) = super::decode_bitmasks((w >> 22) & 1, (w >> 10) & 0x3f, (w >> 16) & 0x3f, if sf { 64 } else { 32 }).unwrap_or((0, 0));
        Some((rd(w), V::K(if sf { m } else { m & W }), false))
    } else if w & 0x7f800000 == 0x52800000 && rd(w) != 31 && (sf || ((w >> 21) & 3) < 2) {
        // movz
        let hw = (w >> 21) & 3;
        let imm = (((w >> 5) & 0xffff) as u64) << (hw * 16);
        Some((rd(w), V::K(imm), false))
    } else if w & 0x7f800000 == 0x53000000 && rd(w) != 31 && (((w >> 22) & 1 != 0) == sf) {
        // ubfm: uxtw / uxth / uxtb / ubfx / lsr
        let (immr, imms) = ((w >> 16) & 0x3f, (w >> 10) & 0x3f);
        let pcd = rn(w) != 31 && s.pc_derived[rn(w) as usize];
        let v = if imms >= immr {
            let width = imms - immr + 1;
            let mask = if width >= 64 { u64::MAX } else { (1u64 << width) - 1 };
            let src = if rn(w) == 31 { V::K(0) } else { s.r[rn(w) as usize] };
            if immr == 0 {
                match src {
                    V::K(v) => V::K(v & mask),
                    v if mask <= W => V::Le(mask.min(v.lo().unwrap_or(mask))),
                    v => v.cap(mask),
                }
            } else {
                match src {
                    V::K(v) => V::K(((if sf { v } else { v & W }) >> immr) & mask),
                    v => {
                        let b = if sf { v.max() } else { v.lo() };
                        V::Le(b.map_or(mask, |x| (x >> immr).min(mask)))
                    }
                }
            }
        } else {
            V::Top
        };
        Some((rd(w), wide(v), pcd))
    } else if w & 0x7fe0ffe0 == 0x2a0003e0 && rd(w) != 31 {
        // mov (orr with the zero register)
        let v = if rm(w) == 31 { V::K(0) } else { s.r[rm(w) as usize] };
        let pcd = rm(w) != 31 && s.pc_derived[rm(w) as usize];
        Some((rd(w), wide(v), pcd))
    } else if w & 0x7fe00c00 == 0x1a800000 && rd(w) != 31 {
        // csel
        let va = if rn(w) == 31 { V::K(0) } else { s.r[rn(w) as usize] };
        let vb = if rm(w) == 31 { V::K(0) } else { s.r[rm(w) as usize] };
        let pcd = (rn(w) != 31 && s.pc_derived[rn(w) as usize]) || (rm(w) != 31 && s.pc_derived[rm(w) as usize]);
        Some((rd(w), wide(va.meet(vb)), pcd))
    } else {
        None
    };
    if let Some((r, v, pcd)) = set {
        o.r[r as usize] = v;
        o.pc_derived[r as usize] = pcd;
        if o.cmp.is_some_and(|c| c.0 == r) {
            o.cmp = None;
        }
        return o;
    }
    let read_pcd = reads_pc_derived(text, &s.pc_derived);
    if read_pcd && text.contains("wr64(") && text.contains("c->x[31]") {
        o.pc_derived[31] = true;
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
            o.pc_derived[r as usize] = read_pcd;
            if o.cmp.is_some_and(|c| c.0 == r) {
                o.cmp = None;
            }
        }
    }
    if w & 0x7f80001f == 0x7100001f && rn(w) != 31 {
        let imm = (((w >> 10) & 0xfff) as u64) << if w & (1 << 22) != 0 { 12 } else { 0 };
        o.cmp = Some((rn(w), imm, sf, None));
    } else if w & 0x7fe00c10 == 0x7a400800 && rn(w) != 31 {
        let imm = ((w >> 16) & 0x1f) as u64;
        o.cmp = Some((rn(w), imm, sf, Some((w & 0xf) as u8)));
    } else if sets_flags(text) {
        o.cmp = None;
    }
    o
}

/// true when `w` pops the stack pointer (`add sp, sp, #imm`, `mov sp, x29`, or post-index load from sp)
fn pops_sp(w: u32) -> bool {
    (w & 0xff8003ff == 0x910003ff && ((w >> 10) & 0xfff) != 0)
        || w == 0x910003bf
        || (w & 0x3fc003e0 == 0x28c003e0)
        || (w & 0x3fe00fe0 == 0x384007e0)
}

/// true when `w` restores x30 from sp or x29 (`ldr`/`ldp` into x30)
fn restores_lr(w: u32) -> bool {
    let base = rn(w);
    if base != 31 && base != 29 {
        return false;
    }
    // 64-bit ldp (post-index or signed offset)
    if (w & 0xffc00000 == 0xa8c00000 || w & 0xffc00000 == 0xa9400000) && (rd(w) == 30 || ((w >> 10) & 31) == 30) {
        return true;
    }
    // 64-bit ldr (unsigned offset or post-index)
    (w & 0xffc0001f == 0xf940001e) || (w & 0xffe00c1f == 0xf840041e)
}

/// one site's targets or tail-call classification, from the states before its statements
#[allow(clippy::too_many_arguments)]
fn site(
    im: &Image,
    entry: i64,
    end: i64,
    lines: &[(i64, String)],
    st: &[Option<St>],
    edited: &HashSet<i64>,
    gotos: &[(usize, usize)],
    unknown: &[usize],
    known: &HashMap<usize, Vec<i64>>,
    idx: &dyn Fn(i64) -> Option<usize>,
    br: usize,
) -> Option<Site> {
    let w = |j: usize| im.word(lines[j].0);
    let wbr = w(br);
    let tr = rn(wbr);
    if wbr != 0xd61f0000 | tr << 5 || tr == 31 || edited.contains(&lines[br].0) {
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
    if let Some(ja) = def(tr, br) {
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
                _ => 3,
            };
            if ext < 3 {
                forms.push((rn(wa), rm(wa), ext, s));
            }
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
            return Some(Site::Table(out));
        }
    }
    // Not a jump table: check if this `br` is provably an external indirect tail call (zero interior targets).
    let Some(sbr) = &st[br] else { return None };
    if matches!(sbr.r[tr as usize], V::K(a) if (a as i64) >= entry && (a as i64) < end) {
        return None;
    }
    // 1. Epilogue indirect tail call: the straight run before `br` restores LR (x30) and pops SP.
    {
        let (mut saw_lr, mut saw_sp, mut j) = (false, false, br);
        while j > 0 && !jumped(j) {
            j -= 1;
            let wj = w(j);
            if edited.contains(&lines[j].0) || is_call(wj) || ends(wj, &lines[j].1) {
                break;
            }
            saw_lr |= restores_lr(wj);
            saw_sp |= pops_sp(wj);
            if saw_lr && saw_sp {
                return Some(Site::TailCall);
            }
        }
    }
    // 2. Vtable / function-pointer tail call: `ldr xT, [xBase, #imm]` where xBase is not PC-derived (or points to a
    //    single global slot whose target is outside this function).
    if let Some(jl) = def(tr, br) {
        if !edited.contains(&lines[jl].0) {
            let wl = w(jl);
            let const_load = if wl & 0xffc00000 == 0xf9400000 && rd(wl) == tr {
                Some((rn(wl), (((wl >> 10) & 0xfff) as i64) * 8))
            } else if wl & 0xffe00c00 == 0xf8400000 && rd(wl) == tr {
                Some((rn(wl), super::sext(((wl >> 12) & 0x1ff) as i64, 9)))
            } else if wl & 0xffc00000 == 0xa9400000 && (rd(wl) == tr || ((wl >> 10) & 31) == tr) {
                let off = super::sext(((wl >> 15) & 0x7f) as i64, 7) * 8 + if rd(wl) == tr { 0 } else { 8 };
                Some((rn(wl), off))
            } else {
                None
            };
            if let (Some((rb, off)), Some(sl)) = (const_load, &st[jl]) {
                if rb != 31 {
                    if !sl.pc_derived[rb as usize] {
                        return Some(Site::TailCall);
                    }
                    if let V::K(base) = sl.r[rb as usize] {
                        let slot = base.wrapping_add(off as u64) as i64;
                        match im.read_only(slot, 8) {
                            None => return Some(Site::TailCall),
                            Some(o) => {
                                let tgt = u64::from_le_bytes(im.img[o..o + 8].try_into().unwrap()) as i64;
                                if tgt < entry || tgt >= end {
                                    return Some(Site::TailCall);
                                }
                            }
                        }
                    }
                }
            }
        }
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

    fn test_image(words: &[u32], entry: i64, table_bytes: &[u8]) -> Image {
        let mut img = vec![0u8; 0x200];
        img[0x20..0x28].copy_from_slice(&0x40u64.to_le_bytes());
        img[0x38..0x3a].copy_from_slice(&1u16.to_le_bytes());
        img[0x40..0x44].copy_from_slice(&1u32.to_le_bytes());
        img[0x44..0x48].copy_from_slice(&4u32.to_le_bytes());
        img[0x48..0x50].copy_from_slice(&0x100u64.to_le_bytes());
        img[0x50..0x58].copy_from_slice(&0x3000u64.to_le_bytes());
        img[0x60..0x68].copy_from_slice(&0x100u64.to_le_bytes());
        img[0x110..0x110 + table_bytes.len()].copy_from_slice(table_bytes);
        Image {
            img,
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
            patches: words.iter().enumerate().map(|(i, &w)| (entry + 4 * i as i64, w)).collect(),
            fps_counters: Default::default(),
            switches: Default::default(),
            b3: false,
        }
    }

    #[test]
    fn ccmp_and_uxtw_table() {
        const E: i64 = 0x7100001000;
        let words = vec![
            0x7a421802, // ccmp w0, #2, #2, ne  (fallback nzcv=2 => C=1,Z=0 => b.hi taken)
            0x54000108, // b.hi E+0x24
            0xd3407c08, // uxtw x8, w0  (ubfm x8, x0, #0, #31)
            0xd0000009, // adrp x9, E+0x2000
            0x91004129, // add x9, x9, #0x10
            0x1000008a, // adr x10, E+0x24
            0x3868692b, // ldrb w11, [x9, x8]
            0x8b0b094a, // add x10, x10, x11, lsl #2
            0xd61f0140, // br x10
            0xd65f03c0, // ret (E+0x24)
            0xd65f03c0, // ret (E+0x28)
            0xd65f03c0, // ret (E+0x2c)
        ];
        let im = test_image(&words, E, &[0, 1, 2]);
        let end = E + 4 * words.len() as i64;
        let lines: Vec<(i64, String)> = (0..words.len())
            .map(|i| (E + 4 * i as i64, crate::lifter::lift_word(words[i], E + 4 * i as i64, E, end).0))
            .collect();
        let t = decode(&im, E, &lines, &HashSet::new(), &[]);
        assert_eq!(t.sites, 1);
        assert_eq!(t.decoded, 1);
        assert!(t.tailcalls.is_empty());
        assert_eq!(
            t.targets.map(|s| s.into_iter().collect::<Vec<_>>()),
            Some(vec![E + 0x24, E + 0x28, E + 0x2c])
        );
    }

    #[test]
    fn tailcalls_epilogue_and_vtable_but_not_pc_table() {
        const E: i64 = 0x7100001000;
        // 1. Epilogue tail call: ldp x29, x30, [sp, #16]; add sp, sp, #32; br x1
        let epilogue = vec![0xa9417bfd, 0x910083ff, 0xd61f0020];
        let im = test_image(&epilogue, E, &[]);
        let end = E + 4 * epilogue.len() as i64;
        let lines: Vec<(i64, String)> = (0..epilogue.len())
            .map(|i| (E + 4 * i as i64, crate::lifter::lift_word(epilogue[i], E + 4 * i as i64, E, end).0))
            .collect();
        let t = decode(&im, E, &lines, &HashSet::new(), &[]);
        assert_eq!(t.targets, Some(BTreeSet::new()));
        assert!(t.tailcalls.contains(&2));

        // 2. Vtable tail call with null check: ldr x8, [x0]; ldr x1, [x8, #16]; cbz x1, +8; br x1; ret
        let vtable = vec![0xf9400008, 0xf9400901, 0xb4000041, 0xd61f0020, 0xd65f03c0];
        let im = test_image(&vtable, E, &[]);
        let end = E + 4 * vtable.len() as i64;
        let lines: Vec<(i64, String)> = (0..vtable.len())
            .map(|i| (E + 4 * i as i64, crate::lifter::lift_word(vtable[i], E + 4 * i as i64, E, end).0))
            .collect();
        let t = decode(&im, E, &lines, &HashSet::new(), &[]);
        assert_eq!(t.targets, Some(BTreeSet::new()));
        assert!(t.tailcalls.contains(&3));

        // 3. Negative test: PC-derived indexed 64-bit load must NOT be treated as a tail call
        let pc_table = vec![0xd0000008, 0x8b000d08, 0xf9400109, 0xd61f0120];
        let im = test_image(&pc_table, E, &[]);
        let end = E + 4 * pc_table.len() as i64;
        let lines: Vec<(i64, String)> = (0..pc_table.len())
            .map(|i| (E + 4 * i as i64, crate::lifter::lift_word(pc_table[i], E + 4 * i as i64, E, end).0))
            .collect();
        let t = decode(&im, E, &lines, &HashSet::new(), &[]);
        assert_eq!(t.targets, None);
        assert!(t.tailcalls.is_empty());
    }
}
