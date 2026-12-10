//! [witchtime] NUP packages (`.nup`, https://github.com/a55uka/nup SPEC.md v1): an unencrypted Switch dump in one file,
//! the base game with its updates and DLC, so no prod.keys or title.keys. Read in place: the superblock and the table of
//! contents (its SHA-256 checked, every offset bounds-checked), then each file's extent, raw or one zstd frame (ruzstd),
//! checked against the SHA-256 the package stores for it as it is written out.

use super::{BAYO3_BASE_ID, MAIN_BUILD_ID};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

const SUPERBLOCK: usize = 0x80;
const PACKAGE: usize = 0x40;
const DIR: usize = 0x18;
const FILE: usize = 0x50;
const NONE: u32 = 0xFFFF_FFFF;
pub const KIND_UPDATE: u8 = 1;

/// True if `path` has a `.nup` extension (case-insensitive).
pub fn is_nup_file(path: &Path) -> bool {
    path.extension()
        .and_then(|e| e.to_str())
        .map(|e| e.eq_ignore_ascii_case("nup"))
        .unwrap_or(false)
}

#[derive(Debug, Clone)]
pub struct Package {
    pub title_id: u64,
    pub version: u32,
    pub kind: u8,
    exefs_dir: u32,
    romfs_dir: u32,
}

#[derive(Debug, Clone)]
pub struct NupFile {
    pub size: u64,
    extent_offset: u64,
    extent_size: u64,
    pub sha256: [u8; 32],
    codec: u8,
}

struct Dir {
    name: (u32, u32),
    first_child: u32,
    child_count: u32,
}

/// One `.nup` file: its table of contents; file data is read on demand.
pub struct Nup {
    pub path: PathBuf,
    pub packages: Vec<Package>,
    dirs: Vec<Dir>,
    files: Vec<(u32, u32, NupFile)>,
    children: Vec<u32>,
    pool: Vec<u8>,
}

fn u16_at(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes(b[o..o + 2].try_into().unwrap())
}
fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn u64_at(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}

impl Nup {
    pub fn open(path: &Path) -> Result<Self, String> {
        let bad = |what: &str| format!("{}: not a valid .nup package ({})", path.display(), what);
        let mut f = File::open(path).map_err(|e| format!("{}: {}", path.display(), e))?;
        let len = f.metadata().map_err(|e| format!("{}: {}", path.display(), e))?.len();
        let mut sb = [0u8; SUPERBLOCK];
        f.read_exact(&mut sb).map_err(|_| bad("too small"))?;
        if &sb[0..4] != b"NUP\x01" {
            return Err(bad("no NUP\\x01 magic"));
        }
        let header_size = u16_at(&sb, 4) as u64;
        let (toc_offset, toc_size, blob_offset, file_size) = (u64_at(&sb, 0x08), u64_at(&sb, 0x10), u64_at(&sb, 0x38), u64_at(&sb, 0x40));
        let (package_count, flags) = (u32_at(&sb, 0x48), u32_at(&sb, 0x4C));
        if header_size < SUPERBLOCK as u64 || toc_offset != header_size || blob_offset % 16 != 0 {
            return Err(bad("superblock"));
        }
        if file_size != len {
            return Err(bad(&format!("{} bytes, its header says {}: cut short?", len, file_size)));
        }
        if toc_offset.checked_add(toc_size).map_or(true, |e| e > blob_offset || blob_offset > len) || toc_size > 1 << 31 {
            return Err(bad("table of contents out of range"));
        }
        if flags != 0 || package_count == 0 {
            return Err(bad("unknown flags, or no packages"));
        }
        let mut toc = vec![0u8; toc_size as usize];
        f.seek(SeekFrom::Start(toc_offset))
            .and_then(|_| f.read_exact(&mut toc))
            .map_err(|e| format!("{}: {}", path.display(), e))?;
        if Sha256::digest(&toc).as_slice() != &sb[0x18..0x38] {
            return Err(bad("table of contents hash mismatch: the file is damaged"));
        }
        if toc.len() < 0x30 || &toc[0..4] != b"TOC\x01" || u32_at(&toc, 4) != package_count {
            return Err(bad("table of contents header"));
        }
        let (dir_count, file_count, pool_off, pool_size) = (u64_at(&toc, 0x08), u64_at(&toc, 0x10), u64_at(&toc, 0x18), u64_at(&toc, 0x20));
        let packages_at = 0x30usize;
        let dirs_at = packages_at as u64 + package_count as u64 * PACKAGE as u64;
        let files_at = dir_count.checked_mul(DIR as u64).and_then(|d| d.checked_add(dirs_at));
        let children_at = files_at.and_then(|a| file_count.checked_mul(FILE as u64).and_then(|f| f.checked_add(a)));
        let pool_end = pool_off.checked_add(pool_size);
        let (Some(files_at), Some(children_at), Some(pool_end)) = (files_at, children_at, pool_end) else {
            return Err(bad("table of contents sizes"));
        };
        if children_at > pool_off || pool_end > toc.len() as u64 || (pool_off - children_at) % 4 != 0 || dir_count + file_count > u32::MAX as u64 {
            return Err(bad("table of contents layout"));
        }
        let mut packages = Vec::new();
        for i in 0..package_count as usize {
            let p = &toc[packages_at + i * PACKAGE..packages_at + (i + 1) * PACKAGE];
            let pkg = Package {
                title_id: u64_at(p, 0),
                exefs_dir: u32_at(p, 0x0C),
                romfs_dir: u32_at(p, 0x10),
                version: u32_at(p, 0x14),
                kind: p[0x18],
            };
            if pkg.kind >= 5 {
                return Err(bad(&format!("unknown package kind {}", pkg.kind)));
            }
            for d in [pkg.exefs_dir, pkg.romfs_dir] {
                if d != NONE && d as u64 >= dir_count {
                    return Err(bad("package folder out of range"));
                }
            }
            packages.push(pkg);
        }
        let children: Vec<u32> = toc[children_at as usize..pool_off as usize].chunks_exact(4).map(|c| u32_at(c, 0)).collect();
        let pool = toc[pool_off as usize..pool_end as usize].to_vec();
        let name_ok = |off: u32, len: u32| (off as u64 + len as u64) <= pool.len() as u64;
        let mut dirs = Vec::new();
        for i in 0..dir_count as usize {
            let d = &toc[dirs_at as usize + i * DIR..dirs_at as usize + (i + 1) * DIR];
            let dir = Dir {
                name: (u32_at(d, 0), u32_at(d, 4)),
                first_child: u32_at(d, 8),
                child_count: u32_at(d, 0x0C),
            };
            if !name_ok(dir.name.0, dir.name.1) || dir.first_child as u64 + dir.child_count as u64 > children.len() as u64 {
                return Err(bad("folder record out of range"));
            }
            dirs.push(dir);
        }
        let mut files = Vec::new();
        for i in 0..file_count as usize {
            let r = &toc[files_at as usize + i * FILE..files_at as usize + (i + 1) * FILE];
            let nf = NupFile {
                size: u64_at(r, 0x08),
                extent_offset: u64_at(r, 0x10),
                extent_size: u64_at(r, 0x18),
                sha256: r[0x20..0x40].try_into().unwrap(),
                codec: r[0x40],
            };
            let in_blob = nf.extent_size == 0 || (nf.extent_offset >= blob_offset && nf.extent_offset.checked_add(nf.extent_size).map_or(false, |e| e <= len));
            if !name_ok(u32_at(r, 0), u32_at(r, 4)) || !in_blob || nf.codec > 1 || (nf.codec == 0 && nf.extent_size != nf.size) {
                return Err(bad("file record out of range, or an unknown codec"));
            }
            files.push((u32_at(r, 0), u32_at(r, 4), nf));
        }
        if children.iter().any(|&c| c as u64 >= dir_count + file_count) {
            return Err(bad("folder entry out of range"));
        }
        Ok(Self {
            path: path.to_path_buf(),
            packages,
            dirs,
            files,
            children,
            pool,
        })
    }

    fn name(&self, (off, len): (u32, u32)) -> Result<String, String> {
        let n = std::str::from_utf8(&self.pool[off as usize..(off + len) as usize]).map_err(|_| format!("{}: a name is not UTF-8", self.path.display()))?;
        // names are labels, never paths (SPEC 6.1)
        if n.is_empty() || n == "." || n == ".." || n.contains(['/', '\\', '\0']) {
            return Err(format!("{}: unsafe name {:?}", self.path.display(), n));
        }
        Ok(n.to_string())
    }

    /// every file below folder `dir`, by its path relative to it ("movie/op.mp4")
    fn walk(&self, dir: u32, rel: &str, depth: usize, out: &mut BTreeMap<String, usize>) -> Result<(), String> {
        if depth > 64 {
            return Err(format!("{}: folders nested too deep", self.path.display()));
        }
        let d = &self.dirs[dir as usize];
        for &c in &self.children[d.first_child as usize..(d.first_child + d.child_count) as usize] {
            let is_dir = (c as usize) < self.dirs.len();
            let name = if is_dir {
                self.name(self.dirs[c as usize].name)?
            } else {
                let f = &self.files[c as usize - self.dirs.len()];
                self.name((f.0, f.1))?
            };
            let r = if rel.is_empty() { name } else { format!("{}/{}", rel, name) };
            if is_dir {
                self.walk(c, &r, depth + 1, out)?;
            } else {
                out.insert(r, c as usize - self.dirs.len());
            }
        }
        Ok(())
    }

    pub fn file(&self, i: usize) -> &NupFile {
        &self.files[i].2
    }

    /// a file's bytes, decompressed, written to `out`; its SHA-256 is checked against the one the package stores
    pub fn copy_to(&self, i: usize, out: &mut dyn Write) -> Result<(), String> {
        let f = self.file(i);
        let err = |e: String| format!("{}: {}", self.path.display(), e);
        let mut h = Sha256::new();
        let mut written = 0u64;
        if f.size > 0 {
            let mut file = File::open(&self.path).map_err(|e| err(e.to_string()))?;
            file.seek(SeekFrom::Start(f.extent_offset)).map_err(|e| err(e.to_string()))?;
            let extent = file.take(f.extent_size);
            let mut src: Box<dyn Read> = if f.codec == 1 {
                Box::new(ruzstd::decoding::StreamingDecoder::new(extent).map_err(|e| err(format!("zstd: {}", e)))?)
            } else {
                Box::new(extent)
            };
            let mut buf = vec![0u8; 1 << 20];
            loop {
                let n = src.read(&mut buf).map_err(|e| err(e.to_string()))?;
                if n == 0 {
                    break;
                }
                written += n as u64;
                if written > f.size {
                    break;
                }
                h.update(&buf[..n]);
                out.write_all(&buf[..n]).map_err(|e| e.to_string())?;
            }
        }
        if written != f.size || h.finalize().as_slice() != f.sha256 {
            return Err(err("a file's contents do not match the package's hash: the .nup is damaged".into()));
        }
        Ok(())
    }

    pub fn read(&self, i: usize) -> Result<Vec<u8>, String> {
        let mut v = Vec::with_capacity(self.file(i).size.min(1 << 30) as usize);
        self.copy_to(i, &mut v)?;
        Ok(v)
    }
}

/// a file in one of the opened packages: (which .nup, which file)
pub type FileRef = (usize, usize);

/// One program's ExeFS and RomFS as the game sees them: the update's ExeFS, the base RomFS with each update's on top.
#[derive(Default)]
pub struct Program {
    pub exefs: BTreeMap<String, FileRef>,
    pub romfs: BTreeMap<String, FileRef>,
}

/// Bayonetta 3 from one or more `.nup` files (the game, and the update when it came in a second one): Program 0, and
/// Program 1 (The Old Picture Book prologue, 01004A4010FEA001) when a package holds it.
pub struct NupSet {
    pub nups: Vec<Nup>,
    pub prog0: Program,
    pub prog1: Option<Program>,
    /// a package of kind update for Program 0 is there
    pub has_update: bool,
}

impl NupSet {
    pub fn open(files: &[PathBuf]) -> Result<Self, String> {
        let nups = files.iter().map(|f| Nup::open(f)).collect::<Result<Vec<_>, _>>()?;
        // (nup, package) of Program 0 and of Program 1, oldest first, the base before its updates
        let mut p0: Vec<(usize, usize)> = Vec::new();
        let mut p1: Vec<(usize, usize)> = Vec::new();
        let mut others: Vec<String> = Vec::new();
        for (n, nup) in nups.iter().enumerate() {
            for (i, p) in nup.packages.iter().enumerate() {
                match p.title_id & !0x800 {
                    id if id == BAYO3_BASE_ID && p.kind <= KIND_UPDATE => p0.push((n, i)),
                    id if id == BAYO3_BASE_ID | 1 && p.kind <= KIND_UPDATE => p1.push((n, i)),
                    _ => others.push(format!("{:016X}", p.title_id)),
                }
            }
        }
        let key = |&(n, i): &(usize, usize)| (nups[n].packages[i].kind, nups[n].packages[i].version);
        p0.sort_by_key(key);
        p1.sort_by_key(key);
        if p0.is_empty() {
            return Err(format!(
                "no Bayonetta 3 (01004A4010FEA000) in the selected .nup file(s); found title ID(s): {}",
                others.join(", ")
            ));
        }
        let has_update = p0.iter().any(|&(n, i)| nups[n].packages[i].kind == KIND_UPDATE);
        // the ExeFS of the package whose main is Update 1.2.0's, else of the newest one with an ExeFS
        let mut pick = None;
        for &(n, i) in p0.iter().rev() {
            let exefs = nups[n].packages[i].exefs_dir;
            if exefs == NONE {
                continue;
            }
            let mut files = BTreeMap::new();
            nups[n].walk(exefs, "", 0, &mut files)?;
            pick.get_or_insert((n, i));
            if let Some(&m) = files.get("main") {
                let head = nups[n].read(m)?;
                if head.len() >= 0x54 && &head[0..4] == b"NSO0" && crate::util::hex(&head[0x40..0x54]) == MAIN_BUILD_ID {
                    pick = Some((n, i));
                    break;
                }
            }
        }
        let prog0 = Self::program(&nups, &p0, pick)?;
        let prog1 = if p1.is_empty() {
            None
        } else {
            Some(Self::program(&nups, &p1, p1.last().copied())?)
        };
        Ok(Self {
            nups,
            prog0,
            prog1,
            has_update,
        })
    }

    /// `exefs` from that package; the RomFS of the packages up to it, each over the one before
    fn program(nups: &[Nup], pkgs: &[(usize, usize)], exefs: Option<(usize, usize)>) -> Result<Program, String> {
        let mut prog = Program::default();
        let last = exefs.and_then(|e| pkgs.iter().position(|p| *p == e)).unwrap_or(pkgs.len() - 1);
        for &(n, i) in &pkgs[..=last] {
            let p = &nups[n].packages[i];
            if p.romfs_dir != NONE {
                let mut files = BTreeMap::new();
                nups[n].walk(p.romfs_dir, "", 0, &mut files)?;
                prog.romfs.extend(files.into_iter().map(|(k, f)| (k, (n, f))));
            }
        }
        if let Some((n, i)) = exefs.filter(|&(n, i)| nups[n].packages[i].exefs_dir != NONE) {
            let mut files = BTreeMap::new();
            nups[n].walk(nups[n].packages[i].exefs_dir, "", 0, &mut files)?;
            prog.exefs = files.into_iter().map(|(k, f)| (k, (n, f))).collect();
        }
        Ok(prog)
    }

    pub fn file(&self, r: FileRef) -> &NupFile {
        self.nups[r.0].file(r.1)
    }

    pub fn read(&self, r: FileRef) -> Result<Vec<u8>, String> {
        self.nups[r.0].read(r.1)
    }

    /// (count, total bytes, sha256 of "<rel path>\t<size>\n" lines sorted by byte value), as setup's romfs_manifest
    pub fn manifest(files: &BTreeMap<String, FileRef>, set: &NupSet) -> (usize, u64, String) {
        let mut lines: Vec<Vec<u8>> = files.iter().map(|(r, f)| format!("{}\t{}\n", r, set.file(*f).size).into_bytes()).collect();
        lines.sort();
        let mut h = Sha256::new();
        for l in &lines {
            h.update(l);
        }
        (files.len(), files.values().map(|f| set.file(*f).size).sum(), crate::util::hex(&h.finalize()))
    }

    /// Write `files` below `dst`. A file already there with its size is kept, so an interrupted run resumes; each is
    /// written to a .tmp beside it and renamed, so one cut short is never taken as whole. Returns (files, written).
    pub fn extract(
        &self,
        files: &BTreeMap<String, FileRef>,
        dst: &Path,
        on_progress: &mut dyn FnMut(usize, usize, u64, u64),
    ) -> Result<(usize, usize), String> {
        fs::create_dir_all(dst).map_err(|e| format!("{}: {}", dst.display(), e))?;
        let total_bytes: u64 = files.values().map(|f| self.file(*f).size).sum();
        let (mut done_bytes, mut extracted) = (0u64, 0usize);
        for (i, (rel, f)) in files.iter().enumerate() {
            let size = self.file(*f).size;
            let out = dst.join(rel);
            if !fs::metadata(&out).map(|m| m.is_file() && m.len() == size).unwrap_or(false) {
                if let Some(p) = out.parent() {
                    fs::create_dir_all(p).map_err(|e| format!("{}: {}", p.display(), e))?;
                }
                let tmp = PathBuf::from(format!("{}.tmp", out.display()));
                let mut w = std::io::BufWriter::new(File::create(&tmp).map_err(|e| format!("{}: {}", tmp.display(), e))?);
                let r = self.nups[f.0].copy_to(f.1, &mut w).and_then(|_| w.flush().map_err(|e| e.to_string()));
                drop(w);
                if let Err(e) = r {
                    let _ = fs::remove_file(&tmp);
                    return Err(format!("{}: {}", rel, e));
                }
                fs::rename(&tmp, &out).map_err(|e| format!("{}: {}", out.display(), e))?;
                extracted += 1;
            }
            done_bytes += size;
            on_progress(i + 1, files.len(), done_bytes, total_bytes);
        }
        Ok((files.len(), extracted))
    }
}

#[cfg(test)]
pub mod tests {
    use super::*;

    /// a raw-codec .nup of the given packages: (title_id, version, kind, [(path, bytes)]), paths "exefs/main" and the like
    pub fn build_nup(packages: &[(u64, u32, u8, &[(&str, &[u8])])]) -> Vec<u8> {
        #[derive(Default)]
        struct D {
            name: String,
            dirs: Vec<usize>,
            files: Vec<usize>,
        }
        let mut dirs: Vec<D> = Vec::new();
        let mut files: Vec<(String, Vec<u8>)> = Vec::new();
        let mut recs = Vec::new();
        for (tid, ver, kind, content) in packages {
            let root = dirs.len();
            dirs.push(D::default());
            let (mut exefs, mut romfs) = (NONE, NONE);
            for (path, data) in content.iter() {
                let parts: Vec<&str> = path.split('/').collect();
                let mut cur = root;
                for (k, part) in parts[..parts.len() - 1].iter().enumerate() {
                    let found = dirs[cur].dirs.iter().copied().find(|&d| dirs[d].name == *part);
                    cur = found.unwrap_or_else(|| {
                        dirs.push(D {
                            name: part.to_string(),
                            ..Default::default()
                        });
                        let id = dirs.len() - 1;
                        dirs[cur].dirs.push(id);
                        id
                    });
                    if k == 0 && *part == "exefs" {
                        exefs = cur as u32;
                    } else if k == 0 && *part == "romfs" {
                        romfs = cur as u32;
                    }
                }
                files.push((parts[parts.len() - 1].to_string(), data.to_vec()));
                dirs[cur].files.push(files.len() - 1);
            }
            recs.push((*tid, root as u32, exefs, romfs, *ver, *kind));
        }
        let (dc, fc) = (dirs.len(), files.len());
        let mut pool = Vec::new();
        let mut children = Vec::new();
        let mut dir_recs = Vec::new();
        for d in &dirs {
            let off = pool.len() as u32;
            pool.extend_from_slice(d.name.as_bytes());
            dir_recs.push((off, d.name.len() as u32, children.len() as u32, (d.dirs.len() + d.files.len()) as u32));
            children.extend(d.dirs.iter().map(|&x| x as u32));
            children.extend(d.files.iter().map(|&x| (dc + x) as u32));
        }
        let packages_at = 0x30;
        let pool_off = packages_at + recs.len() * PACKAGE + dc * DIR + fc * FILE + children.len() * 4;
        let mut name_offs = Vec::new();
        let mut fpool = pool.clone();
        for (n, _) in &files {
            name_offs.push(fpool.len() as u32);
            fpool.extend_from_slice(n.as_bytes());
        }
        let toc_size = pool_off + fpool.len();
        let blob_offset = (SUPERBLOCK + toc_size + 15) / 16 * 16;
        let mut blob = Vec::new();
        let mut extents = Vec::new();
        for (_, data) in &files {
            while blob.len() % 16 != 0 {
                blob.push(0);
            }
            extents.push(if data.is_empty() { 0 } else { (blob_offset + blob.len()) as u64 });
            blob.extend_from_slice(data);
        }
        let mut toc = vec![0u8; toc_size];
        toc[0..4].copy_from_slice(b"TOC\x01");
        toc[4..8].copy_from_slice(&(recs.len() as u32).to_le_bytes());
        toc[8..16].copy_from_slice(&(dc as u64).to_le_bytes());
        toc[16..24].copy_from_slice(&(fc as u64).to_le_bytes());
        toc[24..32].copy_from_slice(&(pool_off as u64).to_le_bytes());
        toc[32..40].copy_from_slice(&(fpool.len() as u64).to_le_bytes());
        let mut o = packages_at;
        for (tid, root, exefs, romfs, ver, kind) in &recs {
            toc[o..o + 8].copy_from_slice(&tid.to_le_bytes());
            toc[o + 8..o + 12].copy_from_slice(&root.to_le_bytes());
            toc[o + 12..o + 16].copy_from_slice(&exefs.to_le_bytes());
            toc[o + 16..o + 20].copy_from_slice(&romfs.to_le_bytes());
            toc[o + 20..o + 24].copy_from_slice(&ver.to_le_bytes());
            toc[o + 24] = *kind;
            o += PACKAGE;
        }
        for (off, len, first, count) in &dir_recs {
            for (k, v) in [off, len, first, count].iter().enumerate() {
                toc[o + k * 4..o + k * 4 + 4].copy_from_slice(&v.to_le_bytes());
            }
            o += DIR;
        }
        for (k, (n, data)) in files.iter().enumerate() {
            toc[o..o + 4].copy_from_slice(&name_offs[k].to_le_bytes());
            toc[o + 4..o + 8].copy_from_slice(&(n.len() as u32).to_le_bytes());
            toc[o + 8..o + 16].copy_from_slice(&(data.len() as u64).to_le_bytes());
            toc[o + 16..o + 24].copy_from_slice(&extents[k].to_le_bytes());
            toc[o + 24..o + 32].copy_from_slice(&(data.len() as u64).to_le_bytes());
            toc[o + 32..o + 64].copy_from_slice(&Sha256::digest(data));
            o += FILE;
        }
        for c in &children {
            toc[o..o + 4].copy_from_slice(&c.to_le_bytes());
            o += 4;
        }
        toc[pool_off..].copy_from_slice(&fpool);
        let file_size = (blob_offset + blob.len()) as u64;
        let mut out = vec![0u8; SUPERBLOCK];
        out[0..4].copy_from_slice(b"NUP\x01");
        out[4..6].copy_from_slice(&(SUPERBLOCK as u16).to_le_bytes());
        out[6..8].copy_from_slice(&1u16.to_le_bytes());
        out[8..16].copy_from_slice(&(SUPERBLOCK as u64).to_le_bytes());
        out[16..24].copy_from_slice(&(toc_size as u64).to_le_bytes());
        out[0x18..0x38].copy_from_slice(&Sha256::digest(&toc));
        out[0x38..0x40].copy_from_slice(&(blob_offset as u64).to_le_bytes());
        out[0x40..0x48].copy_from_slice(&file_size.to_le_bytes());
        out[0x48..0x4C].copy_from_slice(&(recs.len() as u32).to_le_bytes());
        out.extend_from_slice(&toc);
        out.resize(blob_offset, 0);
        out.extend_from_slice(&blob);
        out
    }

    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("wtbuild-nup-{}-{}", name, std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn update_over_base_and_program1() {
        let d = tmp("layers");
        let base: &[(&str, &[u8])] = &[("exefs/main", b"old main"), ("romfs/a.pkz", b"base a"), ("romfs/movie/b.mp4", b"base b")];
        let upd: &[(&str, &[u8])] = &[("exefs/main", b"new main"), ("exefs/sdk", b"sdk"), ("romfs/a.pkz", b"update a")];
        let p1: &[(&str, &[u8])] = &[("exefs/main", b"book"), ("romfs/root_000.pkz", b"book root")];
        let other: &[(&str, &[u8])] = &[("romfs/x", b"dlc")];
        let f = d.join("game.nup");
        fs::write(
            &f,
            build_nup(&[
                (BAYO3_BASE_ID, 0, 0, base),
                (BAYO3_BASE_ID, 0x20000, 1, upd),
                (BAYO3_BASE_ID | 1, 0, 0, p1),
                (BAYO3_BASE_ID + 0x1001, 0, 2, other),
            ]),
        )
        .unwrap();
        let s = NupSet::open(&[f.clone()]).unwrap();
        assert!(s.has_update);
        assert_eq!(s.read(s.prog0.exefs["main"]).unwrap(), b"new main");
        assert_eq!(s.prog0.exefs.len(), 2);
        assert_eq!(s.read(s.prog0.romfs["a.pkz"]).unwrap(), b"update a");
        assert_eq!(s.read(s.prog0.romfs["movie/b.mp4"]).unwrap(), b"base b");
        let p1 = s.prog1.as_ref().unwrap();
        assert_eq!(s.read(p1.romfs["root_000.pkz"]).unwrap(), b"book root");
        let out = d.join("out");
        assert_eq!(s.extract(&s.prog0.romfs, &out, &mut |_, _, _, _| {}).unwrap(), (2, 2));
        assert_eq!(fs::read(out.join("movie").join("b.mp4")).unwrap(), b"base b");
        assert_eq!(s.extract(&s.prog0.romfs, &out, &mut |_, _, _, _| {}).unwrap(), (2, 0)); // resumes
                                                                                            // the update in a second .nup, the base alone in the first
        let (b, u) = (d.join("base.nup"), d.join("update.nup"));
        fs::write(&b, build_nup(&[(BAYO3_BASE_ID, 0, 0, base)])).unwrap();
        fs::write(&u, build_nup(&[(BAYO3_BASE_ID | 0x800, 0x20000, 1, upd)])).unwrap();
        assert!(!NupSet::open(&[b.clone()]).unwrap().has_update);
        let s = NupSet::open(&[b, u]).unwrap();
        assert!(s.has_update && s.prog1.is_none());
        assert_eq!(s.read(s.prog0.exefs["main"]).unwrap(), b"new main");
        assert_eq!(s.read(s.prog0.romfs["a.pkz"]).unwrap(), b"update a");
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn a_nup_game_takes_a_nup_update_only() {
        use crate::switch::{classify_dump, DumpSource};
        let d = tmp("classify");
        let (g, u, n) = (d.join("g.nup"), d.join("u.NUP"), d.join("u.nsp"));
        for f in [&g, &u, &n] {
            fs::write(f, b"x").unwrap();
        }
        assert!(matches!(classify_dump(&g, None), Ok(DumpSource::Nup(v)) if v.len() == 1));
        assert!(matches!(classify_dump(&g, Some(&u)), Ok(DumpSource::Nup(v)) if v.len() == 2));
        assert!(classify_dump(&g, Some(&n)).is_err());
        assert!(classify_dump(&n, Some(&u)).is_err());
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn damaged_or_foreign_packages_are_refused() {
        let d = tmp("bad");
        let base: &[(&str, &[u8])] = &[("romfs/a.pkz", b"base a")];
        let good = build_nup(&[(BAYO3_BASE_ID, 0, 0, base)]);
        let f = d.join("x.nup");
        let mut bad = good.clone();
        bad[0x90] ^= 1; // the table of contents
        fs::write(&f, &bad).unwrap();
        assert!(Nup::open(&f).err().unwrap().contains("hash"));
        let mut bad = good.clone();
        *bad.last_mut().unwrap() ^= 1; // a file's bytes
        fs::write(&f, &bad).unwrap();
        let s = NupSet::open(&[f.clone()]).unwrap();
        assert!(s.read(s.prog0.romfs["a.pkz"]).unwrap_err().contains("damaged"));
        fs::write(&f, &good[..good.len() - 1]).unwrap();
        assert!(Nup::open(&f).is_err());
        fs::write(&f, build_nup(&[(0x0100_0000_0000_1000, 0, 0, base)])).unwrap();
        assert!(NupSet::open(&[f]).err().unwrap().contains("0100000000001000"));
        let _ = fs::remove_dir_all(&d);
    }
}
