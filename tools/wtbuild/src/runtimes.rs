//! `wtbuild runtimes --accept-licenses nvidia,amd,intel`: the vendors' upscaler files, which Witch Time never commits or
//! ships (NOTICE.md), downloaded on the player's PC once the player accepted that vendor's licence (the launcher's Get DLSS
//! / Get FSR 4 / Get XeSS, or RecompLauncher's ticks, which pass the flag to `wtbuild setup`). Each file comes from its
//! vendor's GitHub repository at one pinned commit, is checked against its SHA-256 and goes in the install folder, beside
//! witch-time(.exe): where runtime/nvn_vk_dlss.c, nvn_vk_fsr4.c, nvn_vk_xess.c and nvn_vk_fg.c look first. A file already
//! there with the pinned SHA-256 is not downloaded again; a vendor whose files are there in another version (the
//! player's own) is left as it is.

use crate::util::sha256_file;
use std::fs;
use std::path::Path;
use std::process::Command;

/// NVIDIA's DLSS SDK v310.9.16 (DLSS and DLSS frame generation).
const DLSS_REPO: (&str, &str) = ("NVIDIA/DLSS", "9981c6350dc58c0ce21f024fd65e31e851c31689");
/// AMD's FidelityFX SDK v2.4.0: FSR 4.1.2 and its frame generation, for Vulkan.
const FSR_REPO: (&str, &str) = ("GPUOpen-LibrariesAndSDKs/FidelityFX-SDK", "7539ae8b6568ad29ed78a753404351daf3b5cca7");
/// Intel's XeSS SDK v3.0.2: XeSS Super Resolution 2.0.2 (libxess.dll, which has the Vulkan interface).
const XESS_REPO: (&str, &str) = ("intel/xess", "8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0");

/// a file of a vendor's repository: its path there, its SHA-256, its name in the install folder
struct File(&'static str, &'static str, &'static str);

const NVIDIA_LICENSE: File = File(
    "LICENSE.txt",
    "d4216e39ebef5f9b50a6712ebb37beeb5379862a67733a9999c651f21592aaf0",
    "LICENSE-NVIDIA-RTX-SDKS.txt",
);
#[cfg(windows)]
const NVIDIA: &[File] = &[
    File(
        "lib/Windows_x86_64/rel/nvngx_dlss.dll",
        "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e",
        "nvngx_dlss.dll",
    ),
    File(
        "lib/Windows_x86_64/rel/nvngx_dlssg.dll",
        "8d59d49b36410dd6b62fef2503a5871d347415bd85d943fa0848563a95dd50c7",
        "nvngx_dlssg.dll",
    ),
    NVIDIA_LICENSE,
];
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
const NVIDIA: &[File] = &[
    // (frame generation is Windows only here: nvn_vk_fg.c)
    File(
        "lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.16",
        "30982c937afed85c96b8d313323de9a650a2eec6de1bb0f714b21750f4ce98f6",
        "libnvidia-ngx-dlss.so.310.9.16",
    ),
    NVIDIA_LICENSE,
];
#[cfg(not(any(windows, all(target_os = "linux", target_arch = "x86_64"))))]
const NVIDIA: &[File] = &[];

#[cfg(windows)]
const AMD: &[File] = &[
    File(
        "Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.dll",
        "38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9",
        "amd_fidelityfx_loader_vk.dll",
    ),
    File(
        "Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll",
        "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7",
        "amd_fidelityfx_upscaler_vk.dll",
    ),
    File(
        "Kits/FidelityFX/signedbin/amd_fidelityfx_framegeneration_vk.dll",
        "d002dabff8c5e71eaa715fc99438cd4dc81230262a7897b16bc402efec3498b4",
        "amd_fidelityfx_framegeneration_vk.dll",
    ),
    File(
        "Kits/FidelityFX/docs/license.md",
        "32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb",
        "LICENSE-AMD-FSR-SDK.md",
    ),
];
// FSR 4 runs on Windows only (nvn_vk_fsr4.c)
#[cfg(not(windows))]
const AMD: &[File] = &[];

#[cfg(windows)]
const INTEL: &[File] = &[
    File(
        "bin/libxess.dll",
        "251659dd84a3e84de67c886a4186e01f3eca49b00641906fe38bb6b807e5d5b7",
        "libxess.dll",
    ),
    File(
        "LICENSE.txt",
        "784be42c39a4a4d03cf85d88e15e59d75828fca773ce45b8dbfffbd7eaf208df",
        "LICENSE-INTEL-XESS-SDK.txt",
    ),
];
// XeSS runs on Windows only (nvn_vk_xess.c)
#[cfg(not(windows))]
const INTEL: &[File] = &[];

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Vendor {
    Nvidia,
    Amd,
    Intel,
}

impl Vendor {
    fn repo(self) -> (&'static str, &'static str) {
        match self {
            Vendor::Nvidia => DLSS_REPO,
            Vendor::Amd => FSR_REPO,
            Vendor::Intel => XESS_REPO,
        }
    }
    fn files(self) -> &'static [File] {
        match self {
            Vendor::Nvidia => NVIDIA,
            Vendor::Amd => AMD,
            Vendor::Intel => INTEL,
        }
    }
    fn what(self) -> &'static str {
        match self {
            Vendor::Nvidia => "NVIDIA DLSS (DLSS SDK v310.9.16)",
            Vendor::Amd => "AMD FSR 4 (FSR SDK v2.4.0)",
            Vendor::Intel => "Intel XeSS (XeSS SDK v3.0.2)",
        }
    }
}

/// `--accept-licenses`' value: vendors' names separated by commas
pub fn parse_list(text: &str) -> Result<Vec<Vendor>, String> {
    let mut out = Vec::new();
    for n in text.split(',').map(str::trim).filter(|n| !n.is_empty()) {
        let v = match n.to_ascii_lowercase().as_str() {
            "nvidia" => Vendor::Nvidia,
            "amd" => Vendor::Amd,
            "intel" => Vendor::Intel,
            _ => return Err(format!("--accept-licenses: {:?} is not nvidia, amd or intel", n)),
        };
        if !out.contains(&v) {
            out.push(v);
        }
    }
    Ok(out)
}

/// The vendors' files in `root` (the install folder); Err: the first vendor that failed, and why. Another vendor's
/// failure does not stop the rest.
pub fn fetch(root: &Path, vendors: &[Vendor], say: &mut dyn FnMut(&str)) -> Result<(), String> {
    let mut first_err = None;
    for &v in vendors {
        if let Err(e) = fetch_vendor(root, v, say) {
            say(&format!("runtimes: {}: {}", v.what(), e));
            first_err.get_or_insert(format!("{}: {}", v.what(), e));
        }
    }
    first_err.map_or(Ok(()), Err)
}

fn fetch_vendor(root: &Path, v: Vendor, say: &mut dyn FnMut(&str)) -> Result<(), String> {
    let files = v.files();
    if files.is_empty() {
        say(&format!("runtimes: {}: not used on this system", v.what()));
        return Ok(());
    }
    let pinned = |f: &File| sha256_file(&root.join(f.2)).map(|h| h == f.1).unwrap_or(false);
    // a program file of another version is the player's own: theirs stays, and nothing of this vendor's is mixed in
    if let Some(name) = files
        .iter()
        .filter(|f| !f.2.starts_with("LICENSE"))
        .find_map(|f| other_version(root, f, &pinned))
    {
        // (the launcher's get_runtimes shows this line on exit 0 by its "left as it is": keep those words)
        say(&format!("runtimes: {}: {} is already there in another version, left as it is", v.what(), name));
        return Ok(());
    }
    let (repo, commit) = v.repo();
    // every file downloaded and checked first, then all put in place: a failed download leaves no half set behind
    let mut ready = Vec::new();
    let mut failed = None;
    for f in files.iter().filter(|f| !pinned(f)) {
        // (a leading dot: the game and the launcher take any libnvidia-ngx-dlss.so* for the library)
        let part = root.join(format!(".{}.download", f.2));
        say(&format!("runtimes: downloading {} from github.com/{}", f.2, repo));
        let url = format!("https://raw.githubusercontent.com/{}/{}/{}", repo, commit, f.0);
        match download(&url, &part).and_then(|_| sha256_file(&part).map_err(|e| e.to_string())) {
            Ok(h) if h == f.1 => ready.push((part, root.join(f.2))),
            Ok(h) => failed = Some((part, format!("{}: its SHA-256 is {}, not the pinned {}", f.2, h, f.1))),
            Err(e) => failed = Some((part, format!("{}: {}", f.2, e))),
        }
        if failed.is_some() {
            break;
        }
    }
    if let Some((part, e)) = failed {
        let _ = fs::remove_file(part);
        for (p, _) in &ready {
            let _ = fs::remove_file(p);
        }
        return Err(e);
    }
    for (part, dest) in &ready {
        // (an older pinned copy in use by a running game cannot be replaced on Windows; the error says so)
        fs::rename(part, dest).map_err(|e| {
            let _ = fs::remove_file(part);
            format!("{}: {}", dest.display(), e)
        })?;
    }
    say(&format!("runtimes: {}: ready", v.what()));
    Ok(())
}

/// The name of a file of `f`'s kind that is not the pinned one: `f` itself in another version, or on Linux any
/// libnvidia-ngx-dlss.so.<version> (runtime/nvn_vk_dlss.c dlss_file takes any).
fn other_version(root: &Path, f: &File, pinned: &dyn Fn(&File) -> bool) -> Option<String> {
    if let Some(i) = f.2.find(".so.") {
        let stem = &f.2[..i + 3];
        return fs::read_dir(root)
            .ok()?
            .flatten()
            .map(|e| e.file_name().to_string_lossy().into_owned())
            .find(|n| n.starts_with(stem) && (n != f.2 || !pinned(f)));
    }
    (root.join(f.2).exists() && !pinned(f)).then(|| f.2.to_string())
}

/// the system's curl (Windows 10 and 11 ship it in System32, taken by its full path), HTTPS only
fn download(url: &str, to: &Path) -> Result<(), String> {
    #[cfg(windows)]
    let curl = std::env::var("SystemRoot")
        .map(|r| format!("{}\\System32\\curl.exe", r))
        .unwrap_or_else(|_| "curl".into());
    #[cfg(not(windows))]
    let curl = "curl".to_string();
    let out = Command::new(&curl)
        .args([
            "-q",
            "-sSfL",
            "--proto",
            "=https",
            "--proto-redir",
            "=https",
            "--connect-timeout",
            "20",
            // a stalled connection (under 1 KB/s for a minute) gives up, and --retry tries again
            "--speed-limit",
            "1024",
            "--speed-time",
            "60",
            "--retry",
            "3",
            "-o",
        ])
        .arg(to)
        .arg(url)
        .output()
        .map_err(|e| format!("{} did not start: {}", curl, e))?;
    if out.status.success() {
        Ok(())
    } else {
        Err(format!("download failed: {}", String::from_utf8_lossy(&out.stderr).trim()))
    }
}

/// wtbuild runtimes --accept-licenses <nvidia,amd,intel> [--repo <folder>]
pub fn main(root: &Path, args: &[String]) -> i32 {
    let mut vendors = Vec::new();
    let mut it = args.iter();
    while let Some(a) = it.next() {
        let list = match a.split_once('=') {
            Some(("--accept-licenses", v)) => Some(v.to_string()),
            None if a == "--accept-licenses" => it.next().cloned(),
            _ => None,
        };
        if let Some(l) = list {
            match parse_list(&l) {
                Ok(v) => {
                    for x in v {
                        if !vendors.contains(&x) {
                            vendors.push(x);
                        }
                    }
                }
                Err(e) => {
                    eprintln!("wtbuild runtimes: {}", e);
                    return 2;
                }
            }
        }
    }
    if vendors.is_empty() {
        eprintln!("usage: wtbuild runtimes --accept-licenses <nvidia,amd,intel> [--repo <folder>]");
        return 2;
    }
    match fetch(root, &vendors, &mut |l| println!("{}", l)) {
        Ok(()) => 0,
        Err(_) => 1,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_vendor_lists() {
        assert_eq!(
            parse_list("nvidia, AMD,nvidia,intel").unwrap(),
            vec![Vendor::Nvidia, Vendor::Amd, Vendor::Intel]
        );
        assert!(parse_list("qualcomm").is_err());
    }

    #[test]
    fn pins_are_whole() {
        for v in [Vendor::Nvidia, Vendor::Amd, Vendor::Intel] {
            for f in v.files() {
                assert!(f.1.len() == 64 && f.1.bytes().all(|b| b.is_ascii_hexdigit()), "{}", f.2);
            }
        }
    }

    #[test]
    fn players_own_copy_is_left_alone() {
        let dir = std::env::temp_dir().join(format!("wt-runtimes-test-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        for v in [Vendor::Nvidia, Vendor::Amd, Vendor::Intel] {
            if let Some(f) = v.files().iter().find(|f| !f.2.starts_with("LICENSE")) {
                fs::write(dir.join(f.2), b"the player's own").unwrap();
            }
        }
        #[cfg(target_os = "linux")]
        fs::write(dir.join("libnvidia-ngx-dlss.so.1.2.3"), b"the player's own, another version").unwrap();
        let mut lines = Vec::new();
        assert!(fetch(&dir, &[Vendor::Nvidia, Vendor::Amd, Vendor::Intel], &mut |l| lines.push(l.to_string())).is_ok());
        assert!(lines.iter().all(|l| !l.contains("downloading")), "{:?}", lines);
        fs::remove_dir_all(&dir).unwrap();
    }
}
