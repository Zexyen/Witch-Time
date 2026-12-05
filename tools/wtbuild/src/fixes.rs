//! Fixes to the game's own data, made from YOUR dump at the `text` step as the RomFS mod mods/_witchtime-fixes/ (loose
//! files at their entry paths, tools/wtbuild/README.md "Data mods"). Mods are layered by name and the last one wins; this name sorts before
//! letters, so a user's mod of the same file (named with a letter first) wins over it.
//! #356: Color My World's charged Heel Stomp (Back, Forward, hold Kick: PL0000_432D, in the air 4353) calls Madama
//! Butterfly's legs as et0066_432d / 4353: eight stomps, and only one whoosh, when the legs appear. The game's other
//! multi-stomp leg motions (et0066_4236, 429b) play `et0065_Wsh_RushSting` two frames before each hit on the hitting leg;
//! the fix adds those to the two charged ones. A dump whose files do not have that shape is left as it is, with a line in
//! the log.

use crate::text::{dat_entries, dat_replace, dump_romfs};
use std::fs;
use std::path::Path;
use std::process::Command;

pub const MOD: &str = "_witchtime-fixes";

type R<T> = Result<T, String>;

/// (archive entry, members that get a whoosh before each hit)
const FIXES: &[(&str, &[&str])] = &[("et/et0066.dat", &["et0066_432d_0_seq.bxm", "et0066_4353_0_seq.bxm"])];
const CUE: &str = "et0065_Wsh_RushSting";
const LEAD: i64 = 2; // frames at 60 fps before the hit, as et0066_4236 and 429b

// ---- BXM: PlatinumGames' binary XML, big endian. 0x00 "XML\0" or "BXM\0", 0x04 u32 0, 0x08 u16 node count, 0x0a u16
// data count, 0x0c u32 string bytes; then nodes (u16 child count, first child, attribute count, data index), data (u16
// name offset, value offset; 0xffff = none) and the NUL-terminated strings, shared and in order of first use. A node's
// data is its own pair, then one per attribute; children are numbered together when their parent is reached in document
// order, which is also the order of the data.

#[derive(Clone, Debug, PartialEq)]
pub struct Node {
    pub name: Vec<u8>,
    pub value: Option<Vec<u8>>,
    pub attrs: Vec<(Vec<u8>, Option<Vec<u8>>)>,
    pub kids: Vec<Node>,
}

impl Node {
    fn attr(&self, k: &str) -> Option<&[u8]> {
        self.attrs.iter().find(|a| a.0 == k.as_bytes()).and_then(|a| a.1.as_deref())
    }
    fn set_attr(&mut self, k: &str, v: &str) -> R<()> {
        let a = self.attrs.iter_mut().find(|a| a.0 == k.as_bytes()).ok_or_else(|| format!("BXM: no {} attribute", k))?;
        a.1 = Some(v.as_bytes().to_vec());
        Ok(())
    }
    fn kid(&self, name: &str) -> Option<&Node> {
        self.kids.iter().find(|n| n.name == name.as_bytes())
    }
}

fn be16(b: &[u8], o: usize) -> R<usize> {
    b.get(o..o + 2).map(|x| u16::from_be_bytes([x[0], x[1]]) as usize).ok_or_else(|| "BXM: table past the end".into())
}

pub fn bxm_read(b: &[u8]) -> R<([u8; 4], Node)> {
    if b.len() < 16 || !(&b[..4] == b"XML\0" || &b[..4] == b"BXM\0") {
        return Err("BXM: bad magic".into());
    }
    let (nn, nd) = (be16(b, 8)?, be16(b, 10)?);
    let (data, strs) = (16 + 8 * nn, 16 + 8 * nn + 4 * nd);
    let s = |o: usize| -> R<Option<Vec<u8>>> {
        if o == 0xffff {
            return Ok(None);
        }
        let t = b.get(strs + o..).ok_or("BXM: string past the end")?;
        Ok(Some(t[..t.iter().position(|&c| c == 0).ok_or("BXM: string past the end")?].to_vec()))
    };
    fn node(b: &[u8], i: usize, depth: usize, data: usize, s: &dyn Fn(usize) -> R<Option<Vec<u8>>>) -> R<Node> {
        if depth > 64 {
            return Err("BXM: nested too deep".into());
        }
        let (cc, fc, ac, di) = (be16(b, 16 + 8 * i)?, be16(b, 18 + 8 * i)?, be16(b, 20 + 8 * i)?, be16(b, 22 + 8 * i)?);
        let pair = |k: usize| -> R<(Option<Vec<u8>>, Option<Vec<u8>>)> { Ok((s(be16(b, data + 4 * k)?)?, s(be16(b, data + 4 * k + 2)?)?)) };
        let (name, value) = pair(di)?;
        let mut attrs = Vec::new();
        for k in 0..ac {
            let (n, v) = pair(di + 1 + k)?;
            attrs.push((n.ok_or("BXM: attribute without a name")?, v));
        }
        let kids = (fc..fc + cc).map(|c| node(b, c, depth + 1, data, s)).collect::<R<Vec<_>>>()?;
        Ok(Node { name: name.ok_or("BXM: node without a name")?, value, attrs, kids })
    }
    if nn == 0 || 16 + 8 * nn > b.len() {
        return Err("BXM: no nodes".into());
    }
    Ok((b[..4].try_into().unwrap(), node(b, 0, 0, data, &s)?))
}

pub fn bxm_write(magic: [u8; 4], root: &Node) -> R<Vec<u8>> {
    struct W {
        nodes: Vec<[u16; 4]>,
        data: Vec<[u16; 2]>,
        strs: Vec<u8>,
        seen: std::collections::HashMap<Vec<u8>, u16>,
    }
    impl W {
        fn s(&mut self, v: &Option<Vec<u8>>) -> R<u16> {
            let Some(v) = v else { return Ok(0xffff) };
            if let Some(&o) = self.seen.get(v) {
                return Ok(o);
            }
            let o = u16::try_from(self.strs.len()).ok().filter(|&o| o != 0xffff).ok_or("BXM: more than 64 KB of strings")?;
            self.strs.extend_from_slice(v);
            self.strs.push(0);
            self.seen.insert(v.clone(), o);
            Ok(o)
        }
        fn visit(&mut self, n: &Node, i: usize) -> R<()> {
            let first = self.nodes.len();
            self.nodes.resize(first + n.kids.len(), [0; 4]);
            let name = self.s(&Some(n.name.clone()))?;
            self.nodes[i] = [n.kids.len() as u16, first as u16, n.attrs.len() as u16, self.data.len() as u16];
            let value = self.s(&n.value)?;
            self.data.push([name, value]);
            for (k, v) in &n.attrs {
                let p = [self.s(&Some(k.clone()))?, self.s(v)?];
                self.data.push(p);
            }
            n.kids.iter().enumerate().try_for_each(|(j, k)| self.visit(k, first + j))
        }
    }
    let mut w = W { nodes: vec![[0; 4]], data: Vec::new(), strs: Vec::new(), seen: Default::default() };
    w.visit(root, 0)?;
    if w.nodes.len() > 0xffff || w.data.len() > 0xffff {
        return Err("BXM: too many nodes".into());
    }
    let mut out = magic.to_vec();
    out.extend_from_slice(&0u32.to_be_bytes());
    out.extend_from_slice(&(w.nodes.len() as u16).to_be_bytes());
    out.extend_from_slice(&(w.data.len() as u16).to_be_bytes());
    out.extend_from_slice(&(w.strs.len() as u32).to_be_bytes());
    w.nodes.iter().flatten().chain(w.data.iter().flatten()).for_each(|v| out.extend_from_slice(&v.to_be_bytes()));
    out.extend_from_slice(&w.strs);
    Ok(out)
}

// ---- the fix

fn time(n: &Node, k: &str) -> R<f64> {
    let v = n.attr(k).ok_or_else(|| format!("no {}", k))?;
    std::str::from_utf8(v).ok().and_then(|s| s.parse().ok()).ok_or_else(|| format!("{} is not a number", k))
}

/// `target` with a CUE before each of its hits (AttackTrack), on the hitting part, made from its own whoosh cue
fn whoosh_per_hit(target: &[u8]) -> R<Vec<u8>> {
    let (magic, mut dst) = bxm_read(target)?;
    if bxm_write(magic, &dst)? != target {
        return Err("does not read back as it is".into());
    }
    let hits = dst.kid("AttackTrack").ok_or("no AttackTrack")?.kids.iter().map(|h| Ok((time(h, "StartTime")?, h.attr("PartsNo").ok_or("a hit without PartsNo")?.to_vec()))).collect::<R<Vec<_>>>()?;
    let first = hits.iter().map(|h| h.0).fold(f64::MAX, f64::min);
    if hits.len() < 2 {
        return Err("fewer than two hits".into());
    }
    let track = dst.kids.iter_mut().find(|n| n.name == b"SeTrack").ok_or("no SeTrack")?;
    let whoosh = |c: &Node| c.attr("EventName").is_some_and(|e| e.windows(5).any(|w| w == b"_Wsh_"));
    let template = track.kids.iter().find(|c| whoosh(c)).ok_or("no whoosh cue to copy")?.clone();
    for c in track.kids.iter().filter(|c| whoosh(c)) {
        if time(c, "StartTime")? > first - (LEAD as f64 + 1.0) / 60.0 {
            return Err("it already has a whoosh at its hits".into()); // a later version of the game, or a mod
        }
    }
    for (t, part) in &hits {
        let mut c = template.clone();
        c.set_attr("StartTime", &format!("{:.6}", ((t * 60.0).round() as i64 - LEAD).max(0) as f64 / 60.0))?; // as the game writes times
        c.set_attr("EventName", CUE)?;
        c.set_attr("PartsNo", std::str::from_utf8(part).map_err(|_| "PartsNo is not text")?)?;
        track.kids.push(c);
    }
    track.set_attr("SeqNum", &track.kids.len().to_string())?;
    bxm_write(magic, &dst)
}

/// mods/_witchtime-fixes/romfs/<entry> for each fix; the entries from `dump` (a --pkz-dump folder), else from
/// build/witch-time-game --pkz-dump. A fix that does not fit the dump is logged and left out; only a disk error fails.
pub fn run(repo: &Path, romfs: &Path, dump: Option<&Path>, mods: &Path, env: &dyn Fn(&mut Command), log: &mut dyn FnMut(String)) -> R<()> {
    let root = mods.join(MOD).join("romfs");
    let tmp = std::env::temp_dir().join(format!("wtfixes_{}", std::process::id()));
    let entries: Vec<&str> = FIXES.iter().map(|f| f.0).collect();
    let src = match dump {
        Some(d) => Ok(d.to_path_buf()),
        None => dump_romfs(repo, romfs, &tmp, &entries, env),
    };
    // every fix made in memory first, so the temporary dump goes whatever the writes do
    let made: Vec<_> = FIXES
        .iter()
        .map(|(entry, targets)| {
            let blob = src.as_ref().map_err(|e| (false, e.clone())).and_then(|s| fs::read(s.join(entry)).map_err(|e| (false, e.to_string())));
            let fixed = blob.and_then(|mut blob| {
                for t in *targets {
                    let (_, _, o, n) = dat_entries(&blob).map_err(|e| (true, e))?.into_iter().find(|e| e.0 == *t).ok_or((true, format!("no {}", t)))?;
                    let d = blob.get(o..o + n).ok_or_else(|| (true, format!("{} lies past the end", t))).and_then(|b| whoosh_per_hit(b).map_err(|e| (true, format!("{}: {}", t, e))))?;
                    blob = dat_replace(&blob, t, &d).map_err(|e| (true, e))?;
                }
                Ok(blob)
            });
            (entry, targets, fixed)
        })
        .collect();
    let _ = fs::remove_dir_all(&tmp);
    let mut n = 0;
    for (entry, targets, fixed) in made {
        let out = root.join(entry);
        match fixed {
            Ok(blob) => {
                fs::create_dir_all(out.parent().unwrap()).map_err(|e| e.to_string())?;
                let part = out.with_extension("part");
                fs::write(&part, &blob).map_err(|e| format!("{}: {}", part.display(), e))?;
                fs::rename(&part, &out).map_err(|e| format!("{}: {}", out.display(), e))?;
                n += 1;
                log(format!("  {}: a whoosh before each hit of {} ({} bytes)", entry, targets.join(", "), blob.len()));
            }
            Err((read, e)) => {
                if read {
                    let _ = fs::remove_file(&out); // the dump's file is not the one an older build fixed
                }
                log(format!("  {}: left as the game has it ({})", entry, e.replace('\n', " ")));
            }
        }
    }
    log(format!("{}: {} of {} fixes of the game's data", mods.join(MOD).display(), n, FIXES.len()));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn n(name: &str, attrs: &[(&str, &str)], kids: Vec<Node>) -> Node {
        let b = |s: &str| s.as_bytes().to_vec();
        Node { name: b(name), value: None, attrs: attrs.iter().map(|(k, v)| (b(k), Some(b(v)))).collect(), kids }
    }
    fn seq(attrs: &[(&str, &str)]) -> Node {
        n("Seq", attrs, vec![])
    }
    fn hit(t: &str, part: &str) -> Node {
        seq(&[("StartTime", t), ("EndTime", "9"), ("No", "39"), ("PartsNo", part)])
    }
    fn cue(t: &str, ev: &str, part: &str) -> Node {
        seq(&[("LayerFlag", "4294967295"), ("StartTime", t), ("SeqFlag", "0"), ("EventName", ev), ("PartsNo", part), ("Flag", "0")])
    }
    /// et0066_432d's shape: a portal sound, one whoosh as the leg appears, eight stomps on parts 20 and 4
    fn stomps(extra: Vec<Node>) -> Node {
        let mut cues = vec![cue("0.016667", "et0065_Mov_AppearPortal", "3584"), cue("0.100000", "et0065_Wsh_Sting", "4")];
        cues.extend(extra);
        let at = ["0.533333", "0.700000", "0.916667", "1.083333", "1.266667", "1.633333", "1.900000", "2.100000"];
        let se = n("SeTrack", &[("SeqNum", &cues.len().to_string())], cues);
        n("SeqRoot", &[], vec![se, n("EffectTrack", &[("SeqNum", "0")], vec![]), n("AttackTrack", &[("SeqNum", "8")], at.iter().enumerate().map(|(i, t)| hit(t, ["20", "4"][i % 2])).collect())])
    }
    /// a DAT of named members, laid out as the game's (dat_entries)
    fn dat(members: &[(&str, Vec<u8>)]) -> Vec<u8> {
        let c = members.len();
        let (off_t, ext_t, name_t) = (0x20, 0x20 + 4 * c, 0x20 + 8 * c);
        let size_t = name_t + 4 + 32 * c;
        let mut b = vec![0u8; size_t + 4 * c];
        b[..4].copy_from_slice(b"DAT\0");
        for (i, v) in [c, off_t, ext_t, name_t, size_t, 0].iter().enumerate() {
            b[4 + 4 * i..8 + 4 * i].copy_from_slice(&(*v as u32).to_le_bytes());
        }
        b[name_t..name_t + 4].copy_from_slice(&32u32.to_le_bytes());
        for (i, (m, d)) in members.iter().enumerate() {
            b.resize(b.len().div_ceil(16) * 16, 0);
            let at = b.len();
            b[off_t + 4 * i..off_t + 4 * i + 4].copy_from_slice(&(at as u32).to_le_bytes());
            b[ext_t + 4 * i..ext_t + 4 * i + 3].copy_from_slice(b"bxm");
            b[name_t + 4 + 32 * i..name_t + 4 + 32 * i + m.len()].copy_from_slice(m.as_bytes());
            b[size_t + 4 * i..size_t + 4 * i + 4].copy_from_slice(&(d.len() as u32).to_le_bytes());
            b.extend_from_slice(d);
        }
        b
    }
    fn cues(b: &[u8]) -> Vec<String> {
        let (_, r) = bxm_read(b).unwrap();
        let a = |c: &Node, k: &str| String::from_utf8(c.attr(k).unwrap().to_vec()).unwrap();
        r.kid("SeTrack").unwrap().kids.iter().map(|c| format!("{} {} {}", a(c, "StartTime"), a(c, "EventName"), a(c, "PartsNo"))).collect()
    }

    #[test]
    fn bxm_reads_back_as_written() {
        let mut t = stomps(vec![]);
        t.value = Some(b"text".to_vec());
        t.kids[1].attrs.push((b"Empty".to_vec(), None));
        let b = bxm_write(*b"BXM\0", &t).unwrap();
        assert_eq!(bxm_read(&b).unwrap(), (*b"BXM\0", t.clone()));
        assert_eq!(bxm_write(*b"BXM\0", &bxm_read(&b).unwrap().1).unwrap(), b);
        assert_eq!((be16(&b, 8).unwrap(), be16(&b, 10).unwrap()), (14, 62)); // nodes; pairs: each node's own and one per attribute
        assert!(bxm_read(&b[..20]).is_err() && bxm_read(b"JUNK000000000000").is_err());
    }

    #[test]
    fn charged_stomps_get_a_whoosh_each() {
        let stock = bxm_write(*b"XML\0", &stomps(vec![])).unwrap();
        let other = b"left alone".to_vec();
        let d = dat(&[("et0066_432d_0_seq.bxm", stock.clone()), ("et0066_4353_0_seq.bxm", stock.clone()), ("et0066_432c_0_seq.bxm", stock.clone()), ("x.wmb", other.clone())]);
        let dump = std::env::temp_dir().join(format!("wtbuild-fixes-{}", std::process::id()));
        let mods = dump.join("mods");
        let out = mods.join(MOD).join("romfs/et/et0066.dat");
        fs::create_dir_all(dump.join("et")).unwrap();
        fs::write(dump.join("et/et0066.dat"), &d).unwrap();
        let mut lines = Vec::new();
        run(&dump, &dump, Some(&dump), &mods, &|_| {}, &mut |l| lines.push(l)).unwrap();
        let fixed = fs::read(&out).unwrap();
        let get = |m: &str| {
            let (_, _, o, n) = dat_entries(&fixed).unwrap().into_iter().find(|e| e.0 == m).unwrap();
            fixed[o..o + n].to_vec()
        };
        assert_eq!(get("et0066_432c_0_seq.bxm"), stock);
        assert_eq!(get("x.wmb"), other);
        let mut want = cues(&stock);
        // hits at frames 32 42 55 65 76 98 114 126, the whoosh two frames before, on the hitting leg
        for (t, p) in [("0.500000", 20), ("0.666667", 4), ("0.883333", 20), ("1.050000", 4), ("1.233333", 20), ("1.600000", 4), ("1.866667", 20), ("2.066667", 4)] {
            want.push(format!("{} et0065_Wsh_RushSting {}", t, p));
        }
        for m in ["et0066_432d_0_seq.bxm", "et0066_4353_0_seq.bxm"] {
            assert_eq!(cues(&get(m)), want);
            let (_, f) = bxm_read(&get(m)).unwrap();
            assert_eq!(f.kid("SeTrack").unwrap().attr("SeqNum"), Some(&b"10"[..]));
            assert_eq!(f.kid("SeTrack").unwrap().kids[9].attr("LayerFlag"), Some(&b"4294967295"[..])); // the rest from the game's own cue
        }
        assert!(lines.last().unwrap().ends_with("1 of 1 fixes of the game's data"), "{:?}", lines);

        // a dump without the file leaves the fix made before
        fs::remove_file(dump.join("et/et0066.dat")).unwrap();
        lines.clear();
        run(&dump, &dump, Some(&dump), &mods, &|_| {}, &mut |l| lines.push(l)).unwrap();
        assert!(out.exists() && lines[0].contains("left as the game has it"), "{:?}", lines);

        // a whoosh already at the hits (a later version, or a mod) leaves the whole file as the game has it
        let done = bxm_write(*b"XML\0", &stomps(vec![cue("0.5", "et0065_Wsh_Sting", "20")])).unwrap();
        fs::write(dump.join("et/et0066.dat"), dat(&[("et0066_432d_0_seq.bxm", done), ("et0066_4353_0_seq.bxm", stock)])).unwrap();
        lines.clear();
        run(&dump, &dump, Some(&dump), &mods, &|_| {}, &mut |l| lines.push(l)).unwrap();
        assert!(!out.exists());
        assert!(lines[0].contains("left as the game has it (et0066_432d_0_seq.bxm: it already has a whoosh at its hits)"), "{:?}", lines);
        let _ = fs::remove_dir_all(&dump);
    }
}
