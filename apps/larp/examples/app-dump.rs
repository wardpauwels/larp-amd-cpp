//! app-dump: prints what apps/larp does by itself (not what the crates under it
//! do), in the same format as cpp/tools/app-dump.cpp, so the C++ port can be
//! diffed against this program.
//!
//!   app-dump inspect FILE...|@LIST    `larp inspect` (with --imports --exports) of each file
//!   app-dump lib FILE...|@LIST        `larp lib-exports`, with and without --list
//!   app-dump names OWN EXTRA...       the executable names nv-profile goes by (OWN `-`: none)
//!   app-dump limit TEXT...            the LARP_VIEW_LIMIT reading of each text
//!   app-dump ui-pool W H ...          the UI pool size for each resolution
//!   app-dump zip-logs                 `larp zip-logs`: run it from a copy of this program in <root>\bin
//!   app-dump mods                     the MFG Unlocker and mod loaders, as `larp run --execute` calls them
//!   app-dump ultrawide W H S STOCK    applies the ultrawide patches to an image made of STOCK (the C++ tool's `ultrawide-stock`)
//!   app-dump smbios SEED COUNT        advisor's SMBIOS reading of COUNT generated tables
//!
//! The modules are the program's own files, included as they are. What a module
//! keeps private is checked by the unit tests it carries (`cargo test -p larp`);
//! `view_limit_from_env` (main.rs) and `parse_smbios_ram_below_rated`
//! (advisor.rs) are private to files that cannot be included, so they are copied
//! below, verbatim.
#![allow(dead_code)]

#[path = "../src/inspect.rs"]
mod inspect;
#[path = "../src/mods.rs"]
mod mods;
#[path = "../src/nvprofile.rs"]
mod nvprofile;
#[path = "../src/ultrawide.rs"]
mod ultrawide;
#[path = "../src/ziplogs.rs"]
mod ziplogs;

use std::ffi::OsString;
use std::path::PathBuf;

/// main.rs, verbatim.
fn view_limit_from_env(value: Option<&str>) -> Option<u32> {
    value.and_then(|value| value.trim().parse().ok())
}

/// hooks.rs, verbatim.
fn ui_pool_bytes_for(w: u32, h: u32) -> u32 {
    let surface_64k = |sw: u32, sh: u32| -> u64 {
        u64::from(sw.div_ceil(128)) * u64::from(sh.div_ceil(128)) * 65_536
    };
    let total = surface_64k(3840, 2160) * 2 + surface_64k(w, h) * 2;
    total.next_multiple_of(2 << 20) as u32
}

/// Parses raw SMBIOS table bytes (after the 8-byte `RawSMBIOSData` header)
/// for Type 17 (Memory Device) entries running meaningfully below their rated
/// speed.
fn parse_smbios_ram_below_rated(data: &[u8]) -> Option<(u16, u16)> {
    let mut i = 0usize;
    let mut worst: Option<(u16, u16)> = None;
    while i + 4 <= data.len() {
        let kind = data[i];
        let len = data[i + 1] as usize;
        if len < 4 || i + len > data.len() {
            break;
        }
        // SMBIOS Type 17: Memory Device
        // Offset 0x0C: Size (u16; 0 = empty slot, 0xFFFF = unknown)
        // Offset 0x15: Speed (rated MT/s, u16)
        // Offset 0x20: Configured Memory Speed (MT/s, u16, SMBIOS 2.7+)
        if kind == 17 && len >= 0x22 {
            let mem_size = u16::from_le_bytes([data[i + 0x0C], data[i + 0x0D]]);
            let rated = u16::from_le_bytes([data[i + 0x15], data[i + 0x16]]);
            let configured = u16::from_le_bytes([data[i + 0x20], data[i + 0x21]]);
            if mem_size != 0
                && mem_size != 0xFFFF
                && (2400..20000).contains(&rated)
                && configured >= 1600
                && configured.saturating_add(200) < rated
            {
                worst = Some(match worst {
                    Some((c, r)) if c <= configured => (c, r),
                    _ => (configured, rated),
                });
            }
        }
        // Advance past formatted area + double-NUL string section.
        let mut j = i + len;
        let mut terminated = false;
        while j + 1 < data.len() {
            if data[j] == 0 && data[j + 1] == 0 {
                j += 2;
                terminated = true;
                break;
            }
            j += 1;
        }
        if !terminated {
            break;
        }
        i = j;
    }
    worst
}


struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }
}

fn type17(mem_size: u16, rated: u16, configured: u16, strings: &[u8]) -> Vec<u8> {
    let mut t = vec![0u8; 0x28];
    t[0] = 17;
    t[1] = t.len() as u8;
    t[0x0C..0x0E].copy_from_slice(&mem_size.to_le_bytes());
    t[0x15..0x17].copy_from_slice(&rated.to_le_bytes());
    t[0x20..0x22].copy_from_slice(&configured.to_le_bytes());
    if strings.is_empty() {
        t.extend_from_slice(&[0, 0]);
    } else {
        t.extend_from_slice(strings);
        t.push(0);
    }
    t
}

fn expand(args: &[OsString]) -> Vec<OsString> {
    let mut files = Vec::new();
    for a in args {
        match a.to_str().and_then(|s| s.strip_prefix('@')) {
            Some(list) => {
                let text = std::fs::read_to_string(list).expect("the list");
                files.extend(text.lines().filter(|l| !l.is_empty()).map(OsString::from));
            }
            None => files.push(a.clone()),
        }
    }
    files
}

fn report(r: anyhow::Result<()>) {
    if let Err(e) = r {
        println!("error: {e:#}");
    }
}

fn main() {
    let mut args: Vec<OsString> = std::env::args_os().skip(1).collect();
    if args.is_empty() {
        std::process::exit(2);
    }
    let mode = args.remove(0);
    match mode.to_str().unwrap_or("") {
        "inspect" => {
            for f in expand(&args) {
                println!("== {}", f.to_string_lossy());
                report(inspect::run(&PathBuf::from(&f), true, true));
            }
        }
        "lib" => {
            for f in expand(&args) {
                println!("== {}", f.to_string_lossy());
                report(inspect::lib_exports(&PathBuf::from(&f), false));
                report(inspect::lib_exports(&PathBuf::from(&f), true));
            }
        }
        "names" => {
            let own = args.first().map(|a| a.to_string_lossy().into_owned()).filter(|a| a != "-");
            let extra: Vec<String> = args.iter().skip(1).map(|a| a.to_string_lossy().into_owned()).collect();
            for n in nvprofile::exe_names(own.as_deref(), &extra) {
                println!("{n:?}");
            }
        }
        "limit" => {
            for a in &args {
                let s = a.to_string_lossy();
                match view_limit_from_env(Some(&s)) {
                    Some(v) => println!("{s:?} -> Some({v})"),
                    None => println!("{s:?} -> None"),
                }
            }
        }
        "ui-pool" => {
            for pair in args.chunks_exact(2) {
                let w: u32 = pair[0].to_string_lossy().parse().expect("width");
                let h: u32 = pair[1].to_string_lossy().parse().expect("height");
                println!("{w}x{h}: {}", ui_pool_bytes_for(w, h));
            }
        }
        "ultrawide" => {
            use windows_sys::Win32::System::Memory::{
                MEM_COMMIT, MEM_RESERVE, PAGE_EXECUTE_READWRITE, VirtualAlloc,
            };
            larp_core::logging::init();
            let a = |i: usize| args[i].to_string_lossy().into_owned();
            let (w, h): (u32, u32) = (a(0).parse().unwrap(), a(1).parse().unwrap());
            let series_s = a(2) == "1";
            const IMAGE: usize = 0x0940_0000;
            let base = unsafe {
                VirtualAlloc(std::ptr::null(), IMAGE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)
            } as *mut u8;
            let mut sites = Vec::new();
            for line in std::fs::read_to_string(a(3)).unwrap().lines() {
                let Some((at, hex)) = line.split_once(' ') else { continue };
                let at = usize::from_str_radix(at, 16).unwrap();
                for i in 0..hex.len() / 2 {
                    unsafe { *base.add(at + i) = u8::from_str_radix(&hex[2 * i..2 * i + 2], 16).unwrap() };
                }
                sites.push((at, hex.len() / 2));
            }
            println!("is_non_16_9 {}", ultrawide::is_non_16_9(w, h));
            ultrawide::apply(base as usize, series_s, (w, h));
            for (at, len) in sites {
                let hex: String = (0..len).map(|i| format!("{:02x}", unsafe { *base.add(at + i) })).collect();
                println!("{at:x} {hex}");
            }
        }
        "zip-logs" => report(ziplogs::run()),
        "mods" => {
            larp_core::logging::init();
            mods::load_mfg();
            mods::load_mods();
            println!("mfg_loaded {}", mods::mfg_loaded());
        }
        "smbios" => {
            let seed: u64 = args[0].to_string_lossy().parse().unwrap_or(0);
            let count: u64 = args[1].to_string_lossy().parse().unwrap_or(0);
            let mut rng = Rng(seed | 1);
            for n in 0..count {
                let mut table: Vec<u8> = Vec::new();
                let parts = rng.next() % 8;
                for _ in 0..parts {
                    let r = rng.next();
                    if r % 3 == 0 {
                        let len = rng.next() % 40;
                        for _ in 0..len {
                            table.push(rng.next() as u8);
                        }
                    } else {
                        const SIZES: [u16; 4] = [0, 0xFFFF, 4096, 16384];
                        const SPEEDS: [u16; 13] =
                            [0, 1600, 2133, 2400, 2666, 3200, 3600, 4800, 6000, 19999, 20000, 0xFF00, 0xFFFF];
                        let size = SIZES[(rng.next() % 4) as usize];
                        let rated = SPEEDS[(rng.next() % 13) as usize];
                        let configured = SPEEDS[(rng.next() % 13) as usize];
                        let strings: &[u8] = if rng.next() & 1 != 0 { b"DIMM\0" } else { b"" };
                        let mut t = type17(size, rated, configured, strings);
                        if rng.next() % 7 == 0 && !t.is_empty() {
                            t.pop();
                        }
                        table.extend_from_slice(&t);
                    }
                }
                match parse_smbios_ram_below_rated(&table) {
                    Some((c, r)) => println!("{n} {} -> Some(({c}, {r}))", table.len()),
                    None => println!("{n} {} -> None", table.len()),
                }
            }
        }
        _ => std::process::exit(2),
    }
}
