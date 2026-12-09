//! Exercises larp-pipeline for a byte-for-byte comparison with the C++ port
//! (`cpp/tools/pipeline-dump.cpp`, same output):
//!
//! - `pipeline-dump keys`: cache keys of generated inputs, from empty to
//!   past a mebibyte (every BLAKE3 chunk and tree boundary near the start),
//!   for a few converter ids and versions.
//! - `pipeline-dump cache ROOT`: opens a cache at ROOT and runs conversions
//!   through it: misses, hits, a failing converter, a target taken by a
//!   directory, a prefix directory taken by a file. Then lists what ROOT
//!   holds. Logs (`LARP_LOG`) go to stderr.

use std::fmt::Write as _;
use std::io::Write as _;
use std::path::Path;
use std::sync::atomic::{AtomicU32, Ordering};

use larp_pipeline::{Cache, CacheKey, Converter};

/// Reverses its input; counts its calls.
struct Reverse(AtomicU32);

impl Converter for Reverse {
    fn id(&self) -> &'static str {
        "test.reverse"
    }
    fn version(&self) -> u32 {
        1
    }
    fn convert(&self, input: &[u8]) -> anyhow::Result<Vec<u8>> {
        self.0.fetch_add(1, Ordering::Relaxed);
        Ok(input.iter().rev().copied().collect())
    }
}

/// Fails, with a cause.
struct Fail;

impl Converter for Fail {
    fn id(&self) -> &'static str {
        "test.fail"
    }
    fn version(&self) -> u32 {
        7
    }
    fn convert(&self, input: &[u8]) -> anyhow::Result<Vec<u8>> {
        Err(anyhow::anyhow!("no {} bytes", input.len()).context("refusing"))
    }
}

/// Any id and version, the input unchanged.
struct Named(&'static str, u32);

impl Converter for Named {
    fn id(&self) -> &'static str {
        self.0
    }
    fn version(&self) -> u32 {
        self.1
    }
    fn convert(&self, input: &[u8]) -> anyhow::Result<Vec<u8>> {
        Ok(input.to_vec())
    }
}

fn input(len: usize, seed: u8) -> Vec<u8> {
    (0..len)
        .map(|i| (i as u32).wrapping_mul(31).wrapping_add(seed as u32) as u8)
        .collect()
}

fn keys_mode(out: &mut String) {
    let lens = [
        0usize, 1, 63, 64, 65, 127, 128, 1023, 1024, 1025, 2047, 2048, 2049, 3072, 3073, 4095,
        4096, 4097, 5120, 8191, 8192, 8193, 16383, 16384, 16385, 31744, 65535, 65536, 65537,
        1048576, 1048579,
    ];
    let converters = [
        Named("texture.detile", 1),
        Named("", 0),
        Named("a", u32::MAX),
        Named("shader.translate", 0x0102_0304),
        Named("é设置", 42),
    ];
    for c in &converters {
        for &len in &lens {
            let key = CacheKey::new(c, &input(len, len as u8));
            let _ = writeln!(out, "{:?} v{} {len} {}", c.id(), c.version(), key.to_hex());
        }
    }
}

/// Every file and directory under `dir`, sorted, with file sizes.
fn list(dir: &Path, prefix: &str, out: &mut Vec<String>) {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        let path = entry.path();
        let shown = format!("{prefix}{name}");
        if path.is_dir() {
            out.push(format!("{shown}/"));
            list(&path, &format!("{shown}/"), out);
        } else {
            let len = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
            out.push(format!("{shown} {len}"));
        }
    }
}

fn cache_mode(root: &str, out: &mut String) {
    larp_core::logging::init();
    let cache = match Cache::open(root) {
        Ok(c) => c,
        Err(e) => {
            let _ = writeln!(out, "open -> {e:#}");
            return;
        }
    };
    let _ = writeln!(out, "open -> ok");
    let reverse = Reverse(AtomicU32::new(0));
    let show = |out: &mut String, what: &str, r: anyhow::Result<std::path::PathBuf>| match r {
        Ok(p) => {
            let body = std::fs::read(&p).unwrap_or_default();
            let _ = writeln!(
                out,
                "{what} -> {} {:?}",
                p.display(),
                String::from_utf8_lossy(&body)
            );
        }
        Err(e) => {
            let _ = writeln!(out, "{what} -> {e:#}");
        }
    };
    for text in ["hello", "", "hello", "world", "", "设置"] {
        let r = cache.get_or_convert(&reverse, text.as_bytes());
        show(out, &format!("reverse {text:?}"), r);
        let _ = writeln!(out, "  calls {}", reverse.0.load(Ordering::Relaxed));
    }
    let r = cache.get_or_convert(&Fail, b"abc");
    show(out, "fail", r);

    // The output's place is taken by a directory: the rename fails, and the
    // temporary file goes again.
    let blocked = cache.path_for(&CacheKey::new(&reverse, b"blocked"));
    let _ = std::fs::create_dir_all(&blocked);
    let r = cache.get_or_convert(&reverse, b"blocked");
    show(out, "blocked", r);

    // The two-digit directory is taken by a file.
    let key = CacheKey::new(&reverse, b"prefixed");
    let prefix = cache
        .path_for(&key)
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_default();
    if !prefix.exists() {
        let _ = std::fs::write(&prefix, b"x");
    }
    let r = cache.get_or_convert(&reverse, b"prefixed");
    show(out, "prefixed", r);

    // A read-only file where the output goes is a hit.
    let ro = cache.path_for(&CacheKey::new(&reverse, b"readonly"));
    if let Some(dir) = ro.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    let _ = std::fs::write(&ro, b"kept");
    if let Ok(m) = std::fs::metadata(&ro) {
        let mut p = m.permissions();
        p.set_readonly(true);
        let _ = std::fs::set_permissions(&ro, p);
    }
    let r = cache.get_or_convert(&reverse, b"readonly");
    show(out, "readonly", r);

    let mut files = Vec::new();
    list(Path::new(root), "", &mut files);
    files.sort();
    for f in files {
        let _ = writeln!(out, "has {f}");
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut out = String::new();
    match args.first().map(String::as_str) {
        Some("keys") => keys_mode(&mut out),
        Some("cache") if args.len() == 2 => cache_mode(&args[1], &mut out),
        _ => {
            eprintln!("usage: pipeline-dump keys | cache ROOT");
            std::process::exit(2);
        }
    }
    let _ = std::io::stdout().write_all(out.as_bytes());
}
