//! loader-dump: prints what larp-loader computes, in the same format as
//! cpp/tools/loader-dump.cpp, so the C++ port can be diffed against this crate.
//!
//!   loader-dump FILE...                     `prepare` on each file
//!   loader-dump @LIST                       the files named in LIST, one per line
//!   loader-dump --fuzz SEED COUNT FILE...   `prepare` on COUNT damaged copies of each file
//!   loader-dump --map SEED COUNT DLL...     function_ends, the data search and move_data on DLLs
//!                                           the system maps (code and data of real programs)
//!   loader-dump --emulate SEED COUNT [--full]   the console instructions' emulation on
//!                                           generated instructions and registers
//!   loader-dump --patch                     detour, replace, patch, call_site, call_stub
//!   loader-dump --misc SEED COUNT           the small pure helpers (is_call_to)
//!   loader-dump --decode                    synthetic leaf-function decoding
//!   loader-dump --console                   fixed console emulation cases
//!   loader-dump --thunks                    linked and generated hooks
//!   loader-dump --load TITLE CACHE          map, bind test imports and install replay
//!
//! The crate's private modules are compiled into this program itself (they are
//! `pub(crate)` in the library), which is why the module list below mirrors
//! src/lib.rs.
#![allow(warnings)]
#![allow(clippy::all, clippy::pedantic, clippy::nursery, clippy::restriction)]

#[path = "../src/after.rs"]
mod after;
#[path = "../src/callhook.rs"]
pub mod callhook;
#[path = "../src/console_insn.rs"]
mod console_insn;
#[path = "../src/crash.rs"]
mod crash;
#[path = "../src/detour.rs"]
mod detour;
#[path = "../src/hooks.rs"]
mod hooks;
#[path = "../src/prepare.rs"]
pub mod prepare;
#[path = "../src/relocate.rs"]
mod relocate;
#[path = "../src/replay.rs"]
mod replay;
#[path = "../src/resolve.rs"]
pub mod resolve;
#[path = "../src/stacks.rs"]
mod stacks;
#[path = "../src/threads.rs"]
mod threads;
#[path = "../src/thunks.rs"]
mod thunks;
#[path = "../src/tls.rs"]
mod tls;
#[cfg(feature = "diagnostics")]
#[path = "../src/tls_watch.rs"]
mod tls_watch;
#[path = "../src/windows.rs"]
mod windows;

pub use crash::{
    locate, log_crash, log_crashes_to, note_title_output, report_crashes, report_unhandled,
};
pub use after::call_after;
pub use detour::{DetourError, call_site, call_stub, detour, near_data, patch, replace};
pub use prepare::{PrepareError, PreparedImage, prepare};
pub use relocate::{MoveError, Moved, function_ends, move_data};
pub use replay::{MAX_ADDED, detour_found, replay_bytes, replay_dirty, replay_for, replay_install, replayed};
pub use hooks::{watchdog_heartbeat, watchdog_quit_flag};
pub use resolve::{ImportResolver, Provenance, Resolution};
pub use stacks::{dump_stacks, dump_stacks_on_schedule};
pub use threads::disable_thread_calls;
pub use thunks::UnimplementedPolicy;
pub use tls::title_tls_index;
pub use windows::{
    BindReport, LoadedImage, MissingImport, SlotError, WithTitleDlls, load, load_title_dll,
    load_title_dlls,
};

pub const DLL_PROCESS_ATTACH: u32 = 1;
pub const DLL_PROCESS_DETACH: u32 = 0;

use std::fmt::Write as _;
use std::io::Write as _;
use std::sync::atomic::{AtomicUsize, Ordering};

use windows_sys::Win32::Foundation::HMODULE;
use windows_sys::Win32::System::Diagnostics::Debug::CONTEXT;
use windows_sys::Win32::System::LibraryLoader::{DONT_RESOLVE_DLL_REFERENCES, LoadLibraryExW};
use windows_sys::Win32::System::Memory::{
    MEM_COMMIT, MEM_RESERVE, PAGE_EXECUTE_READWRITE, PAGE_NOACCESS, VirtualAlloc, VirtualProtect,
};
use windows_sys::Win32::System::Threading::{GetCurrentThread, SetThreadAffinityMask};

// xorshift64*, the same sequence as pe-dump.
struct Rng {
    s: u64,
}

impl Rng {
    fn next(&mut self) -> u64 {
        self.s ^= self.s >> 12;
        self.s ^= self.s << 25;
        self.s ^= self.s >> 27;
        self.s.wrapping_mul(2685821657736338717)
    }
}

fn fnv1a(text: &str) -> u64 {
    let mut h = 0xcbf29ce484222325u64;
    for &c in text.as_bytes() {
        h = (h ^ u64::from(c)).wrapping_mul(0x100000001b3);
    }
    h
}

fn fnv_bytes(bytes: &[u8]) -> u64 {
    let mut h = 0xcbf29ce484222325u64;
    for &c in bytes {
        h = (h ^ u64::from(c)).wrapping_mul(0x100000001b3);
    }
    h
}

fn hex(bytes: &[u8]) -> String {
    let mut s = String::new();
    for b in bytes {
        let _ = write!(s, "{b:02x}");
    }
    s
}

// ------------------------------------------------------------------ prepare

fn summary(data: &[u8]) -> String {
    match prepare(data) {
        Err(e) => format!("prepare error: {e}\n"),
        Ok(p) => {
            let changed = if p.bytes.len() == data.len() {
                p.bytes.iter().zip(data).filter(|(a, b)| a != b).count()
            } else {
                usize::MAX
            };
            format!(
                "prepared {} hash {} out {} len {} changed {} imports {} delay {} tls {} entry {:x}\n",
                p.file_name(),
                p.original_hash.to_hex(),
                blake3::hash(&p.bytes).to_hex(),
                p.bytes.len(),
                changed,
                p.info.imports.len(),
                p.info.delay_imports.len(),
                p.info.tls.is_some(),
                p.info.entry_rva
            )
        }
    }
}

fn damage(original: &[u8], rng: &mut Rng) -> Vec<u8> {
    let mut d = original.to_vec();
    if d.is_empty() {
        return d;
    }
    let changes = 1 + rng.next() % 8;
    for _ in 0..changes {
        let r = rng.next();
        let window = if r & 1 != 0 { d.len() as u64 } else { (d.len() as u64).min(1024) };
        let at = (r >> 8) % window;
        d[at as usize] = rng.next() as u8;
    }
    if rng.next() % 10 == 0 {
        let n = (rng.next() % d.len() as u64) as usize;
        d.truncate(n);
    }
    d
}

// ---------------------------------------------------------------------- map

fn u16_at(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}
fn u32_at(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

struct Section {
    rva: u32,
    size: u32,
    exec: bool,
}

// The image `path` mapped by the system (not run), as bytes of memory.
unsafe fn map_system(path: &str) -> Option<usize> {
    let wide: Vec<u16> = path.encode_utf16().chain(std::iter::once(0)).collect();
    let h: HMODULE = unsafe { LoadLibraryExW(wide.as_ptr(), std::ptr::null_mut(), DONT_RESOLVE_DLL_REFERENCES) };
    if h.is_null() { None } else { Some(h as usize) }
}

fn dump_map(out: &mut String, path: &str, seed: u64, count: u64) {
    let _ = writeln!(out, "== {path}");
    let Some(base) = (unsafe { map_system(path) }) else {
        let _ = writeln!(out, "not loaded");
        return;
    };
    // SAFETY: a mapped image's headers.
    let head = unsafe { std::slice::from_raw_parts(base as *const u8, 0x1000) };
    let nt = u32_at(head, 0x3c) as usize;
    let sections_n = u16_at(head, nt + 6) as usize;
    let opt_size = u16_at(head, nt + 20) as usize;
    let opt = nt + 24;
    let image_size = u32_at(head, opt + 56);
    let exc_rva = u32_at(head, opt + 112 + 3 * 8);
    let exc_size = u32_at(head, opt + 112 + 3 * 8 + 4);
    let mut sections = Vec::new();
    for i in 0..sections_n {
        let s = opt + opt_size + i * 40;
        if s + 40 > head.len() {
            break;
        }
        let vsize = u32_at(head, s + 8);
        let rva = u32_at(head, s + 12);
        let raw = u32_at(head, s + 16);
        let flags = u32_at(head, s + 36);
        sections.push(Section { rva, size: vsize.max(raw.min(vsize)), exec: flags & 0x2000_0000 != 0 });
    }
    let _ = writeln!(out, "sections {} size {:x} functions {}", sections.len(), image_size, exc_size / 12);

    // function_ends: the first functions of the table, a few of them moved to
    // their second byte, and random places in code.
    let mut starts: Vec<u32> = Vec::new();
    let table = if exc_rva != 0 && exc_size >= 12 {
        // SAFETY: the exception directory of the mapped image.
        unsafe { std::slice::from_raw_parts((base + exc_rva as usize) as *const u8, exc_size as usize) }
    } else {
        &[][..]
    };
    let entries = table.len() / 12;
    for i in (0..entries).step_by((entries / 300).max(1)).take(300) {
        starts.push(u32_at(table, i * 12));
    }
    let mut rng = Rng { s: seed | 1 };
    let code: Vec<&Section> = sections.iter().filter(|s| s.exec && s.size > 64).collect();
    for _ in 0..100 {
        if code.is_empty() {
            break;
        }
        let s = code[(rng.next() % code.len() as u64) as usize];
        starts.push(s.rva + (rng.next() % u64::from(s.size - 16)) as u32);
    }
    starts.push(0);
    starts.push(image_size.wrapping_sub(1));
    // SAFETY: the mapped image at `base`.
    let ends = unsafe { function_ends(base, &starts) };
    let mut text = String::new();
    for (s, e) in starts.iter().zip(&ends) {
        let _ = match e {
            Some(e) => writeln!(text, "{s:x} {e:x}"),
            None => writeln!(text, "{s:x} -"),
        };
    }
    let _ = writeln!(out, "function_ends {} hash {:016x}", starts.len(), fnv1a(&text));
    for (s, e) in starts.iter().zip(&ends).take(8) {
        let _ = match e {
            Some(e) => writeln!(out, "  {s:x} {e:x}"),
            None => writeln!(out, "  {s:x} -"),
        };
    }

    // The data the code addresses: `lea r64, [rip+rel32]` into a section that is not code.
    let mut candidates: Vec<u32> = Vec::new();
    for s in code.iter().take(2) {
        // SAFETY: a section of the mapped image.
        let bytes = unsafe { std::slice::from_raw_parts((base + s.rva as usize) as *const u8, s.size as usize) };
        let limit = bytes.len().min(1 << 22);
        let mut i = 0;
        while i + 7 <= limit {
            if (bytes[i] == 0x48 || bytes[i] == 0x4C) && bytes[i + 1] == 0x8D && bytes[i + 2] & 0xC7 == 0x05 {
                let d = i32::from_le_bytes([bytes[i + 3], bytes[i + 4], bytes[i + 5], bytes[i + 6]]);
                let to = i64::from(s.rva) + i as i64 + 7 + i64::from(d);
                if to >= 0 && (to as u64) < u64::from(image_size) {
                    let to = to as u32;
                    if sections.iter().any(|d| !d.exec && to >= d.rva && to + 16 <= d.rva + d.size) {
                        candidates.push(to);
                    }
                }
            }
            i += 1;
        }
    }
    let _ = writeln!(out, "candidates {}", candidates.len());
    if candidates.is_empty() {
        return;
    }
    let mut used: Vec<u32> = Vec::new();
    for n in 0..count {
        let rva = candidates[(rng.next() % candidates.len() as u64) as usize];
        if used.iter().any(|&u| rva < u + 16 && u < rva + 16) {
            let _ = writeln!(out, "range {n} {rva:x} overlaps");
            continue;
        }
        let len = 1 + (rng.next() % 16) as u32;
        let mut moved = [Moved { rva, len, room: len + (rng.next() % 4) as u32, sites: 0, extra: &[], fields: &[] }];
        // The count is not known: asked with none, the search says how many it found.
        match unsafe { relocate::search(base, &moved) } {
            Err(relocate::MoveError::Sites(_, _, found, _)) => moved[0].sites = found,
            _ => {}
        }
        // SAFETY: the mapped image at `base`.
        match unsafe { relocate::search(base, &moved) } {
            Err(e) => {
                let _ = writeln!(out, "range {n} {rva:x}+{len:x} search error: {e}");
            }
            Ok((sites, lowest, highest, ranges)) => {
                let mut h = String::new();
                for s in &sites {
                    let _ = writeln!(h, "{:x} {}", s.field, s.range);
                }
                for r in &ranges {
                    let _ = writeln!(h, "{:x}-{:x}", r.start, r.end);
                }
                let _ = writeln!(
                    out,
                    "range {n} {rva:x}+{len:x} sites {} lowest {lowest:x} highest {highest:x} code {} hash {:016x}",
                    sites.len(),
                    ranges.len(),
                    fnv1a(&h)
                );
                // The wrong count is an error, the right one moves the data.
                let wrong = [Moved { sites: sites.len() as u32 + 1, ..moved[0] }];
                match unsafe { move_data(base, &wrong) } {
                    Err(e) => {
                        let _ = writeln!(out, "  wrong count: {e}");
                    }
                    Ok(_) => {
                        let _ = writeln!(out, "  wrong count: moved");
                    }
                }
                if sites.is_empty() {
                    continue;
                }
                let right = [Moved { sites: sites.len() as u32, ..moved[0] }];
                let original = unsafe {
                    std::slice::from_raw_parts((base + rva as usize) as *const u8, len as usize)
                }.to_vec();
                match unsafe { move_data(base, &right) } {
                    Err(e) => {
                        let _ = writeln!(out, "  move error: {e}");
                    }
                    Ok(homes) => {
                        used.push(rva);
                        let home = homes[0];
                        let mut h = String::new();
                        for s in &sites {
                            // SAFETY: the instruction's field, in the mapped image.
                            let d = unsafe { std::ptr::read_unaligned((base + s.field as usize) as *const i32) };
                            let aimed = (base + s.field as usize + 4).wrapping_add_signed(d as isize);
                            let _ = writeln!(h, "{:x} {:x}", s.field, aimed.wrapping_sub(home));
                        }
                        // SAFETY: the block holds the range's `len` bytes and the zeroes after.
                        let block = unsafe { std::slice::from_raw_parts(home as *const u8, len as usize) };
                        assert_eq!(block, original, "move_data changed the source bytes");
                        let _ = writeln!(out, "  moved homes {} hash {:016x} data preserved", homes.len(), fnv1a(&h));
                    }
                }
            }
        }
    }
}

// ------------------------------------------------------------------ emulate

const SCRATCH: usize = 0x5000;

fn norm(base: usize, v: u64) -> String {
    let v = v as usize;
    if v >= base && v <= base + 0x8000 {
        format!("@{:x}", v - base)
    } else {
        format!("{v:x}")
    }
}

fn pick_pointer(rng: &mut Rng, base: usize) -> u64 {
    match rng.next() % 6 {
        0 => rng.next(),
        1 => (base as u64) + (rng.next() % SCRATCH as u64),
        2 => (base as u64) + (rng.next() % (SCRATCH as u64 / 64)) * 64,
        3 => (base as u64) + SCRATCH as u64 - (rng.next() % 256),
        4 => rng.next() & 0xffff_ffff,
        _ => (base as u64) + (rng.next() % 0x8000),
    }
}

fn template(rng: &mut Rng) -> Vec<u8> {
    let r = rng.next();
    let mut b: Vec<u8> = Vec::new();
    match r % 16 {
        0 | 1 => {
            if r & 0x100 != 0 {
                b.push(0x67);
            }
            b.extend_from_slice(&[0x0F, 0x01, 0xFC]);
        }
        2..=4 => {
            // The zeroing loop: clzero, add rax,40h, cmp rax,reg, jb back.
            b.extend_from_slice(&[0x0F, 0x01, 0xFC, 0x48, 0x83, 0xC0, 0x40]);
            let reg = ((r >> 12) % 8) as u8;
            let ext = (r >> 16) & 1 != 0;
            b.push(if ext { 0x49 } else { 0x48 });
            if (r >> 20) & 1 != 0 {
                b.extend_from_slice(&[0x3B, 0xC0 | reg]);
            } else {
                b.extend_from_slice(&[0x39, 0xC0 | (reg << 3)]);
            }
            let back = if (r >> 24) % 8 == 0 { 0xF3 } else { 0xF4 };
            b.extend_from_slice(&[0x72, back]);
        }
        5 => b.extend_from_slice(&[0x0F, 0x01, 0xFD]),
        6 | 7 => {
            b.push(0xF3);
            if r & 0x100 != 0 {
                b.push(0x41);
            }
            b.extend_from_slice(&[0x0F, 0xC7, 0xF8 | ((r >> 12) & 7) as u8]);
        }
        8 => b.extend_from_slice(&[0x0F, 0x01, 0xFA]),
        9 => b.extend_from_slice(&[0x0F, 0x01, 0xFB]),
        10 | 11 => {
            // clwb: 66 [REX] 0F AE /6 with a memory operand.
            if r & 0x100 != 0 {
                b.push(0x66);
            }
            if r & 0x200 != 0 {
                b.push(0x40 | ((r >> 12) & 0xF) as u8);
            }
            b.extend_from_slice(&[0x0F, 0xAE]);
            let md = ((r >> 20) % 3) as u8;
            let rm = ((r >> 24) % 8) as u8;
            b.push((md << 6) | (6 << 3) | rm);
            if rm == 4 {
                b.push((r >> 28) as u8);
            }
            match md {
                0 if rm == 5 => b.extend_from_slice(&((r >> 32) as u32).to_le_bytes()),
                1 => b.push((r >> 36) as u8),
                2 => b.extend_from_slice(&((r >> 32) as u32).to_le_bytes()),
                _ => {}
            }
        }
        12 | 13 => {
            // extrq: 66 0F 78 /0 ib ib, or 66 0F 79 /r.
            b.push(0x66);
            if r & 0x100 != 0 {
                b.push(0x40 | ((r >> 12) & 0xF) as u8);
            }
            if r & 0x200 != 0 {
                b.extend_from_slice(&[0x0F, 0x78, 0xC0 | ((r >> 16) & 7) as u8, (r >> 24) as u8, (r >> 32) as u8]);
            } else {
                b.extend_from_slice(&[0x0F, 0x79, 0xC0 | ((r >> 16) & 0x3F) as u8]);
            }
        }
        14 => {
            // insertq: F2 0F 78 /r ib ib, or F2 0F 79 /r.
            b.push(0xF2);
            if r & 0x100 != 0 {
                b.push(0x40 | ((r >> 12) & 0xF) as u8);
            }
            if r & 0x200 != 0 {
                b.extend_from_slice(&[0x0F, 0x78, 0xC0 | ((r >> 16) & 0x3F) as u8, (r >> 24) as u8, (r >> 32) as u8]);
            } else {
                b.extend_from_slice(&[0x0F, 0x79, 0xC0 | ((r >> 16) & 0x3F) as u8]);
            }
        }
        _ => {
            for _ in 0..(1 + (r >> 8) % 15) {
                b.push(rng.next() as u8);
            }
        }
    }
    // Sometimes one byte of it is another.
    if rng.next() % 8 == 0 && !b.is_empty() {
        let at = (rng.next() % b.len() as u64) as usize;
        b[at] = rng.next() as u8;
    }
    b
}

fn dump_emulate(out: &mut String, seed: u64, count: u64, full: bool) {
    unsafe {
        SetThreadAffinityMask(GetCurrentThread(), 1);
    }
    let base = unsafe { VirtualAlloc(std::ptr::null(), SCRATCH, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) } as usize;
    if base == 0 {
        let _ = writeln!(out, "no memory");
        return;
    }
    let mut old = 0u32;
    unsafe { VirtualProtect((base + 0x2000) as *const _, 0x1000, PAGE_NOACCESS, &mut old) };
    let mut rng = Rng { s: seed | 1 };
    for n in 0..count {
        // The pages: a pattern, the instruction, and sometimes no access to the third.
        let mem = unsafe { std::slice::from_raw_parts_mut(base as *mut u8, SCRATCH) };
        for (i, m) in mem.iter_mut().enumerate() {
            if i / 0x1000 != 2 {
                *m = 0xA0 | (i as u8 & 0x0F);
            }
        }
        let code = template(&mut rng);
        let place = rng.next() % 5;
        let at = match place {
            0 => 0x100,
            1 => 0x1000 - code.len().min(0x1000) + (rng.next() % (code.len() as u64 + 1)) as usize % 4,
            2 => 0x1000 - (rng.next() % 16) as usize,
            3 => 0x2000 - code.len() - (rng.next() % 4) as usize,
            _ => 0x200 + (rng.next() % 0x100) as usize,
        };
        mem[at..at + code.len()].copy_from_slice(&code);
        for i in 0..8 {
            let value = rng.next() as u8;
            if at + code.len() + i < 0x2000 {
                mem[at + code.len() + i] = value;
            }
        }
        let mut ctx: CONTEXT = unsafe { std::mem::zeroed() };
        ctx.Rip = (base + at) as u64;
        ctx.EFlags = (rng.next() as u32) & 0x0CD5 | 2;
        ctx.Rax = pick_pointer(&mut rng, base);
        ctx.Rcx = pick_pointer(&mut rng, base);
        ctx.Rdx = pick_pointer(&mut rng, base);
        ctx.Rbx = pick_pointer(&mut rng, base);
        ctx.Rsp = pick_pointer(&mut rng, base);
        ctx.Rbp = pick_pointer(&mut rng, base);
        ctx.Rsi = pick_pointer(&mut rng, base);
        ctx.Rdi = pick_pointer(&mut rng, base);
        ctx.R8 = pick_pointer(&mut rng, base);
        ctx.R9 = pick_pointer(&mut rng, base);
        ctx.R10 = pick_pointer(&mut rng, base);
        ctx.R11 = pick_pointer(&mut rng, base);
        ctx.R12 = pick_pointer(&mut rng, base);
        ctx.R13 = pick_pointer(&mut rng, base);
        ctx.R14 = pick_pointer(&mut rng, base);
        ctx.R15 = pick_pointer(&mut rng, base);
        // The zeroing loop's limit stays in the scratch memory (or is no pointer).
        if rng.next() % 3 != 0 {
            let limit = (base as u64) + (rng.next() % (SCRATCH as u64 / 64) + 1) * 64;
            match rng.next() % 4 {
                0 => ctx.Rcx = limit,
                1 => ctx.Rdx = limit,
                2 => ctx.R8 = limit,
                _ => ctx.Rbx = limit,
            }
            if rng.next() % 2 == 0 {
                ctx.Rax = (base as u64) + (rng.next() % (SCRATCH as u64 / 64)) * 64;
            }
        }
        unsafe {
            for x in ctx.Anonymous.FltSave.XmmRegisters.iter_mut() {
                x.Low = rng.next();
                x.High = rng.next() as i64;
            }
        }
        let before = ctx;
        let mut masked = false;
        let rdpru = code.starts_with(&[0x0F, 0x01, 0xFD]);
        let ret = unsafe { console_insn::emulate(&mut ctx) };
        if rdpru && ctx.Rcx as u32 <= 1 {
            masked = true;
            ctx.Rax = 0;
            ctx.Rdx = 0;
        }
        let mut text = String::new();
        let _ = writeln!(text, "ret {ret} rip {} flags {:x}", norm(base, ctx.Rip), ctx.EFlags);
        let regs = [
            ctx.Rax, ctx.Rcx, ctx.Rdx, ctx.Rbx, ctx.Rsp, ctx.Rbp, ctx.Rsi, ctx.Rdi, ctx.R8, ctx.R9, ctx.R10, ctx.R11,
            ctx.R12, ctx.R13, ctx.R14, ctx.R15,
        ];
        for (i, r) in regs.iter().enumerate() {
            let _ = write!(text, " r{i}={}", norm(base, *r));
        }
        let _ = writeln!(text);
        unsafe {
            for (i, x) in ctx.Anonymous.FltSave.XmmRegisters.iter().enumerate() {
                let _ = write!(text, " x{i}={:x}:{:x}", x.Low, x.High as u64);
            }
        }
        let _ = writeln!(text);
        // The scratch memory (the third page may be unreadable; it is made readable).
        let mem = unsafe { std::slice::from_raw_parts(base as *const u8, SCRATCH) };
        let mut seen = mem[..0x2000].to_vec();
        seen.extend_from_slice(&mem[0x3000..]);
        let _ = writeln!(text, "mem {:016x} masked {masked}", fnv_bytes(&seen));
        let _ = before;
        if full {
            let _ = writeln!(out, "case {n} bytes {} at {at:x}", hex(&code));
            out.push_str(&text);
        } else {
            let _ = writeln!(out, "case {n} bytes {} ret {ret} hash {:016x}", hex(&code), fnv1a(&text));
        }
    }
}

// -------------------------------------------------------------------- patch

fn page_text(bytes: &[u8]) -> String {
    hex(bytes)
}

fn result_text(r: &Result<(), DetourError>) -> String {
    match r {
        Ok(()) => "ok".to_string(),
        Err(e) => format!("error: {e}"),
    }
}

fn dump_patch(out: &mut String) {
    // Four pages of code of ours to change: page 0 holds the "functions", page 3 the stubs' company.
    let base = unsafe { VirtualAlloc(std::ptr::null(), 0x4000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) } as usize;
    let mem = unsafe { std::slice::from_raw_parts_mut(base as *mut u8, 0x4000) };
    let func: [u8; 24] = [
        0x48, 0x89, 0x5C, 0x24, 0x08, // mov [rsp+8], rbx
        0x57, // push rdi
        0x48, 0x83, 0xEC, 0x20, // sub rsp, 20h
        0x48, 0x8D, 0x05, 0x10, 0x00, 0x00, 0x00, // lea rax, [rip+0x10]
        0x48, 0x8B, 0xD9, // mov rbx, rcx
        0x90, 0x90, 0x90, 0xC3,
    ];
    for f in 0..8usize {
        mem[f * 0x40..f * 0x40 + func.len()].copy_from_slice(&func);
    }
    let hook = base + 0x800;
    let original = AtomicUsize::new(0);
    let describe = |out: &mut String, what: &str, f: usize, len: usize| {
        let bytes = unsafe { std::slice::from_raw_parts((base + f * 0x40) as *const u8, len) };
        let _ = writeln!(out, "{what} code {}", page_text(bytes));
    };

    // detour
    let target = base;
    let r = unsafe { detour(target, &func[..10], &[], hook, &original) };
    let _ = writeln!(out, "detour 10: {}", result_text(&r));
    if r.is_ok() {
        let rel = i32::from_le_bytes(unsafe { std::slice::from_raw_parts((target + 1) as *const u8, 4) }.try_into().unwrap());
        let relay = (target + 5).wrapping_add_signed(rel as isize);
        let copy = original.load(Ordering::Relaxed);
        let entry = unsafe { std::slice::from_raw_parts(target as *const u8, 10) };
        let _ = writeln!(out, "  entry {} {}", hex(&entry[..1]), hex(&entry[5..]));
        let _ = writeln!(out, "  copy at relay+{}", copy.wrapping_sub(relay));
        let slot = unsafe { std::slice::from_raw_parts(relay as *const u8, 14 + 10 + 14) };
        let _ = writeln!(out, "  relay {} hook+{:x} {} {}", hex(&slot[..6]), u64::from_le_bytes(slot[6..14].try_into().unwrap()).wrapping_sub(base as u64), hex(&slot[14..24]), hex(&slot[24..30]));
        let _ = writeln!(out, "  back {:x}", u64::from_le_bytes(slot[14 + 10 + 6..].try_into().unwrap()).wrapping_sub(target as u64));
    }
    // with a RIP-relative operand at offset 13 of the function: 10 + 3 -> displaced 17 bytes.
    let target = base + 0x40;
    let r = unsafe { detour(target, &func[..17], &[13], hook, &original) };
    let _ = writeln!(out, "detour 17 rip: {}", result_text(&r));
    if r.is_ok() {
        let rel = i32::from_le_bytes(unsafe { std::slice::from_raw_parts((target + 1) as *const u8, 4) }.try_into().unwrap());
        let relay = (target + 5).wrapping_add_signed(rel as isize);
        let copy = original.load(Ordering::Relaxed);
        let entry = unsafe { std::slice::from_raw_parts(target as *const u8, 17) };
        let _ = writeln!(out, "  entry {} {}", hex(&entry[..1]), hex(&entry[5..]));
        let _ = writeln!(out, "  copy at relay+{}", copy.wrapping_sub(relay));
        let slot = unsafe { std::slice::from_raw_parts(relay as *const u8, 14 + 17 + 14) };
        let field = i32::from_le_bytes(slot[14 + 13..14 + 17].try_into().unwrap());
        let aimed = (copy + 13 + 4).wrapping_add_signed(field as isize);
        let _ = writeln!(out, "  aims at target+{}", aimed.wrapping_sub(target));
        let _ = writeln!(out, "  relay {} hook+{:x} {}", hex(&slot[..6]), u64::from_le_bytes(slot[6..14].try_into().unwrap()).wrapping_sub(base as u64), hex(&slot[14..14 + 13]));
    }
    let r = unsafe { detour(base + 0x80, &func[..4], &[], hook, &original) };
    let _ = writeln!(out, "detour 4: {}", result_text(&r));
    let r = unsafe { detour(base + 0x80, &func[..20], &[], hook, &original) };
    let _ = writeln!(out, "detour 20: {}", result_text(&r));
    let r = unsafe { detour(base + 0x80, &func[..10], &[7], hook, &original) };
    let _ = writeln!(out, "detour rip at 7 of 10: {}", result_text(&r));
    let mut other = func;
    other[3] ^= 1;
    let r = unsafe { detour(base + 0x80, &other[..10], &[], hook, &original) };
    let _ = writeln!(out, "detour other code: {}", result_text(&r).replace(&format!("{:#x}", base + 0x80), "<target>"));
    describe(out, "after", 2, 10);

    // replace
    let r = unsafe { replace(base + 0xC0, &func[..10], hook) };
    let _ = writeln!(out, "replace 10: {}", result_text(&r));
    describe(out, "  after", 3, 10);
    let r = unsafe { replace(base + 0xC0, &func[..10], hook) };
    let _ = writeln!(out, "replace again: {}", result_text(&r).replace(&format!("{:#x}", base + 0xC0), "<target>"));
    let r = unsafe { replace(base + 0x100, &func[..3], hook) };
    let _ = writeln!(out, "replace 3: {}", result_text(&r));
    // A hook out of reach of a jump: a relay in a page of ours.
    let far = 0x7FF0_1234_5678usize;
    let r = unsafe { replace(base + 0x100, &func[..6], far) };
    let _ = writeln!(out, "replace far: {}", result_text(&r));
    if r.is_ok() {
        let rel = i32::from_le_bytes(unsafe { std::slice::from_raw_parts((base + 0x100 + 1) as *const u8, 4) }.try_into().unwrap());
        let relay = (base + 0x100 + 5).wrapping_add_signed(rel as isize);
        let slot = unsafe { std::slice::from_raw_parts(relay as *const u8, 14) };
        let _ = writeln!(out, "  entry tail {}", hex(unsafe { std::slice::from_raw_parts((base + 0x100 + 5) as *const u8, 1) }));
        let _ = writeln!(out, "  relay {}", hex(slot));
    }

    // call_site
    let mut call = [0xE8u8, 0x10, 0x20, 0x30, 0x00];
    mem[0x180..0x185].copy_from_slice(&call);
    let r = unsafe { call_site(base + 0x180, &call, hook) };
    let _ = writeln!(out, "call_site: {}", result_text(&r));
    let _ = writeln!(out, "  now {}", hex(unsafe { std::slice::from_raw_parts((base + 0x180) as *const u8, 5) }));
    let r = unsafe { call_site(base + 0x180, &call, hook) };
    let _ = writeln!(out, "call_site again: {}", result_text(&r).replace(&format!("{:#x}", base + 0x180), "<target>"));
    call[0] = 0xE9;
    mem[0x1C0..0x1C5].copy_from_slice(&call);
    let r = unsafe { call_site(base + 0x1C0, &call, hook) };
    let _ = writeln!(out, "call_site jmp: {}", result_text(&r).replace(&format!("{:#x}", base + 0x1C0), "<target>"));

    // patch
    mem[0x200..0x206].copy_from_slice(&[1, 2, 3, 4, 5, 6]);
    let r = unsafe { patch(base + 0x200, &[1, 2, 3], &[9, 8, 7]) };
    let _ = writeln!(out, "patch: {}", result_text(&r));
    let _ = writeln!(out, "  now {}", hex(&mem[0x200..0x206]));
    let r = unsafe { patch(base + 0x200, &[1, 2, 3], &[9, 8, 7]) };
    let _ = writeln!(out, "patch again: {}", result_text(&r).replace(&format!("{:#x}", base + 0x200), "<target>"));
    let r = unsafe { patch(base + 0x200, &[9, 8], &[9]) };
    let _ = writeln!(out, "patch length: {}", result_text(&r));
    let r = unsafe { patch(base + 0x200, &[], &[]) };
    let _ = writeln!(out, "patch empty: {}", result_text(&r));

    // call_stub
    let old: [u8; 7] = [0x48, 0x8D, 0x05, 1, 0, 0, 0];
    mem[0x240..0x247].copy_from_slice(&old);
    let stub = [0x48u8, 0x31, 0xC0, 0xC3];
    let r = unsafe { call_stub(base + 0x240, &old, &stub) };
    let _ = writeln!(out, "call_stub: {}", result_text(&r));
    if r.is_ok() {
        let rel = i32::from_le_bytes(unsafe { std::slice::from_raw_parts((base + 0x240 + 1) as *const u8, 4) }.try_into().unwrap());
        let at = (base + 0x240 + 5).wrapping_add_signed(rel as isize);
        let now = unsafe { std::slice::from_raw_parts((base + 0x240) as *const u8, 7) };
        let _ = writeln!(out, "  now {} {}", hex(&now[..1]), hex(&now[5..]));
        let _ = writeln!(out, "  stub {}", hex(unsafe { std::slice::from_raw_parts(at as *const u8, stub.len()) }));
    }
    let r = unsafe { call_stub(base + 0x280, &old[..4], &stub) };
    let _ = writeln!(out, "call_stub short: {}", result_text(&r));
    let big = [0x90u8; 0x80];
    let r = unsafe { call_stub(base + 0x280, &old, &big) };
    let _ = writeln!(out, "call_stub big: {}", result_text(&r));

    // near_data
    match detour::near_data(base + 0x300, 64) {
        Ok(p) => {
            let z = unsafe { std::slice::from_raw_parts(p as *const u8, 64) }.iter().all(|&b| b == 0);
            let near = (p as i64 - base as i64).abs() < 0x7000_0000;
            let _ = writeln!(out, "near_data: ok zeroed {z} near {near}");
        }
        Err(e) => {
            let _ = writeln!(out, "near_data: error {e}");
        }
    }
}

// --------------------------------------------------------------------- misc

fn dump_misc(out: &mut String, seed: u64, count: u64) {
    let mut rng = Rng { s: seed | 1 };
    for n in 0..count {
        let len = (rng.next() % 24) as usize;
        let mut code: Vec<u8> = (0..len).map(|_| rng.next() as u8).collect();
        let site = 0x1000 + (rng.next() % 64) as usize;
        if rng.next() % 2 == 0 && !code.is_empty() {
            code[0] = 0xE8;
        }
        // Half of them aim at the call's own target.
        let mut to = site + (rng.next() % 64) as usize;
        if rng.next() % 2 == 0 && code.len() >= 5 {
            to = (site as i64 + 5 + i64::from(i32::from_le_bytes([code[1], code[2], code[3], code[4]]))) as usize;
        }
        let r = callhook::is_call_to(&code, site, to);
        let _ = writeln!(out, "is_call_to {n} {} {site} {to:x} {r}", hex(&code));
    }
}

// --------------------------------------------------------------------- main

fn read_file(path: &str) -> Vec<u8> {
    std::fs::read(path).unwrap_or_default()
}

fn dump_decode(out: &mut String) {
    let mut image = vec![0x90u8; 0x600];
    image[..0x200].fill(0);
    image[..2].copy_from_slice(b"MZ");
    image[0x3c] = 0x40;
    image[0x40..0x42].copy_from_slice(b"PE");
    image[0x58..0x5a].copy_from_slice(&0x20bu16.to_le_bytes());
    image[0x200..0x208].copy_from_slice(&[0x48, 0x8d, 0x05, 0xc3, 0, 0, 0, 0xc3]);
    image[0x300..0x303].copy_from_slice(&[0xc2, 0x08, 0]);
    image[0x500..0x503].copy_from_slice(&[0x0f, 0x0b, 0xc3]);
    let starts = [0x200, 0x300, 0x400, 0x500];
    // SAFETY: headers and all 256-byte leaf windows lie inside image.
    let ends = unsafe { function_ends(image.as_ptr() as usize, &starts) };
    for (start, end) in starts.into_iter().zip(ends) {
        let end = end.map_or_else(|| "-".to_owned(), |end| format!("{end:x}"));
        let _ = writeln!(out, "leaf {start:x} {end}");
    }
}

fn dump_console(out: &mut String) {
    #[repr(align(64))]
    struct Code([u8; 64]);
    let mut code = Code([0; 64]);
    let examples: [&[u8]; 5] = [
        &[0x0f, 0x01, 0xfa],
        &[0x0f, 0x01, 0xfb],
        &[0x0f, 0x01, 0xfd],
        &[0x66, 0x0f, 0x78, 0xc0, 0x08, 4],
        &[0x0f, 0x0b],
    ];
    for (i, bytes) in examples.into_iter().enumerate() {
        code.0.fill(0);
        code.0[..bytes.len()].copy_from_slice(bytes);
        let mut ctx: CONTEXT = unsafe { std::mem::zeroed() };
        let start = code.0.as_ptr() as u64;
        ctx.Rip = start;
        ctx.Rax = 0xfedcb;
        ctx.Rcx = 2;
        ctx.Rdx = 0x1234;
        // SAFETY: the decoder's window lies within aligned, initialized code.
        // The entire context and its XMM register storage are initialized.
        let (handled, xmm) = unsafe {
            ctx.Anonymous.FltSave.XmmRegisters[0].Low = 0x76543210;
            ctx.Anonymous.FltSave.XmmRegisters[0].High = 1;
            let handled = console_insn::emulate(&mut ctx);
            (handled, ctx.Anonymous.FltSave.XmmRegisters[0])
        };
        let _ = writeln!(out, "console {i} {handled} {} {:x} {:x} {:x} {:x}",
                         ctx.Rip - start, ctx.Rax, ctx.Rdx, xmm.Low, xmm.High);
    }
}

struct ProbeResolver;

impl ImportResolver for ProbeResolver {
    fn resolve(&self, _: &str, _: &larp_pe::ImportSymbol) -> Resolution {
        Resolution::Missing
    }
}

fn dump_load(out: &mut String, file: &str, cache: &str) {
    let prepared = prepare(&read_file(file)).unwrap();
    let image = load(&prepared, std::path::Path::new(cache)).unwrap();
    let report = unsafe { image.bind_imports(&ProbeResolver, UnimplementedPolicy::ReturnZero) }.unwrap();
    assert!(!report.missing.is_empty(), "expected the title's imports to be bound to stubs");
    for entry in &report.missing {
        writeln!(out, "{} {}", entry.dll, entry.symbol).unwrap();
    }
    writeln!(out, "bound {} {} {} {}", report.hle, report.host, report.title, report.missing.len()).unwrap();
    let base = image.base();
    let rva = image.info().entry_rva;
    let end = unsafe { function_ends(base, &[rva]) }[0].expect("cannot find the title entry function");
    assert!(end > rva);
    let entry = base + rva as usize;
    let failed = unsafe { replay_install(&[(entry, base + end as usize, 0)]) };
    assert!(failed.is_empty(), "cannot install replay on the title entry function: {failed:?}");
    let rel = unsafe { ((entry + 1) as *const i32).read_unaligned() };
    let relay = (entry + 5).wrapping_add_signed(rel as isize);
    let stub = unsafe { ((relay + 6) as *const usize).read_unaligned() };
    let mut code = unsafe { std::slice::from_raw_parts(stub as *const u8, 24) }.to_vec();
    code[2..10].fill(0);
    code[12..20].fill(0);
    let relay_bytes = unsafe { std::slice::from_raw_parts(relay as *const u8, 6) };
    writeln!(out, "title replay {rva:x}..{end:x} {} {}", hex(relay_bytes), hex(&code)).unwrap();

}


fn dump_asm(out: &mut String, name: &str, address: usize, replay: bool) {
    use iced_x86::{Decoder, DecoderOptions, Mnemonic, OpKind, Register};

    writeln!(out, "{name}:").unwrap();
    let mut offset = 0;
    while offset < 512 {
        let bytes = unsafe { std::slice::from_raw_parts((address + offset) as *const u8, 15) };
        let mut decoder = Decoder::new(64, bytes, DecoderOptions::NONE);
        let ins = decoder.decode();
        assert!(!ins.is_invalid(), "cannot decode thunk");
        let fields = decoder.get_constant_offsets(&ins);
        let mut bytes = bytes[..ins.len()].to_vec();
        if ins.mnemonic() == Mnemonic::Call && ins.op0_kind() == OpKind::NearBranch64 {
            let at = fields.immediate_offset();
            bytes[at..at + fields.immediate_size()].fill(0);
        }
        if ins.mnemonic() == Mnemonic::Add && ins.memory_base() == Register::RIP {
            let at = fields.displacement_offset();
            bytes[at..at + fields.displacement_size()].fill(0);
        }
        writeln!(out, "{}", hex(&bytes)).unwrap();
        if if replay {
            ins.mnemonic() == Mnemonic::Ret
        } else {
            ins.mnemonic() == Mnemonic::Jmp && ins.op0_register() == Register::R11
        } {
            return;
        }
        offset += ins.len();
    }
    panic!("missing thunk terminator");
}

static THUNK_ARGUMENT: AtomicUsize = AtomicUsize::new(0);
static THUNK_COOKIE: AtomicUsize = AtomicUsize::new(0);

unsafe extern "C" fn record_before(regs: *mut callhook::Regs) {
    THUNK_ARGUMENT.store(unsafe { (*regs).rcx } as usize, Ordering::Relaxed);
}

fn record_after(first: usize, cookie: usize) {
    THUNK_ARGUMENT.store(first, Ordering::Relaxed);
    THUNK_COOKIE.store(cookie, Ordering::Relaxed);
}

unsafe extern "C" fn return_after(_: u64, _: *mut u64) {}

fn dump_generated_thunks(out: &mut String) {
    let page = unsafe {
        VirtualAlloc(std::ptr::null(), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)
    } as *mut u8;
    assert!(!page.is_null());
    let call = [0xe8, 0x17, 0, 0, 0];
    let caller = [0x48, 0x83, 0xec, 0x28, 0xe8, 0x17, 0, 0, 0, 0x48, 0x83, 0xc4, 0x28, 0xc3];
    let callee = [0x48, 0x8d, 0x41, 0x01, 0xc3];
    for start in [0, 64] {
        unsafe {
            std::ptr::copy_nonoverlapping(caller.as_ptr(), page.add(start), caller.len());
            std::ptr::copy_nonoverlapping(callee.as_ptr(), page.add(start + 32), callee.len());
        }
    }
    let base = page as usize;
    unsafe {
        callhook::redirect_call(base + 4, base + 32, record_before).unwrap();
        call_after(base + 68, &call, record_after, 29).unwrap();
    }
    let rel = unsafe { page.add(5).cast::<i32>().read_unaligned() };
    let before = (base + 9).wrapping_add_signed(rel as isize);
    let mut code = unsafe { std::slice::from_raw_parts(before as *const u8, 144) }.to_vec();
    code[65..73].fill(0);
    code[136..144].fill(0);
    writeln!(out, "callhook before {}", hex(&code)).unwrap();
    let after = callhook::after_stub(return_after).unwrap();
    assert_eq!(callhook::after_stub(return_after).unwrap(), after);
    let mut code = unsafe { std::slice::from_raw_parts(after as *const u8, 47) }.to_vec();
    code[25..33].fill(0);
    writeln!(out, "callhook return {}", hex(&code)).unwrap();
    type Caller = unsafe extern "C" fn(usize) -> usize;
    let before: Caller = unsafe { std::mem::transmute(base) };
    assert_eq!(unsafe { before(17) }, 18);
    assert_eq!(THUNK_ARGUMENT.load(Ordering::Relaxed), 17);
    let after: Caller = unsafe { std::mem::transmute(base + 64) };
    assert_eq!(unsafe { after(23) }, 24);
    assert_eq!(THUNK_ARGUMENT.load(Ordering::Relaxed), 23);
    assert_eq!(THUNK_COOKIE.load(Ordering::Relaxed), 29);
    writeln!(out, "synthetic before and after calls passed").unwrap();
    unsafe {
        windows_sys::Win32::System::Memory::VirtualFree(page.cast(), 0, windows_sys::Win32::System::Memory::MEM_RELEASE);
    }
}


fn dump_thunks(out: &mut String) {
    dump_generated_thunks(out);
    unsafe extern "C" {
        fn larp_replay_thunk();
        fn larp_after_thunk();
    }
    dump_asm(out, "replay", larp_replay_thunk as *const () as usize, true);
    dump_asm(out, "after", larp_after_thunk as *const () as usize, false);
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut out = String::new();
    if args.len() == 1 && args[0] == "--thunks" {
        dump_thunks(&mut out);
    } else if args.len() == 3 && args[0] == "--load" {
        dump_load(&mut out, &args[1], &args[2]);
    } else if args.len() == 1 && args[0] == "--decode" {
        dump_decode(&mut out);
    } else if args.len() == 1 && args[0] == "--console" {
        dump_console(&mut out);
    } else if args.len() >= 3 && args[0] == "--fuzz" {
        let mut rng = Rng { s: args[1].parse::<u64>().unwrap_or(0) | 1 };
        let count: u64 = args[2].parse().unwrap_or(0);
        for f in &args[3..] {
            let original = read_file(f);
            for n in 0..count {
                let copy = damage(&original, &mut rng);
                let text = summary(&copy);
                let first = text.split('\n').next().unwrap_or("");
                let _ = writeln!(out, "{f} {n} {:016x} {first}", fnv1a(&text));
            }
        }
    } else if args.len() >= 3 && args[0] == "--map" {
        let seed: u64 = args[1].parse().unwrap_or(0);
        let count: u64 = args[2].parse().unwrap_or(0);
        for f in &args[3..] {
            dump_map(&mut out, f, seed, count);
        }
    } else if args.len() >= 3 && args[0] == "--emulate" {
        let full = args.get(3).is_some_and(|a| a == "--full");
        dump_emulate(&mut out, args[1].parse().unwrap_or(0), args[2].parse().unwrap_or(0), full);
    } else if !args.is_empty() && args[0] == "--patch" {
        dump_patch(&mut out);
    } else if args.len() >= 3 && args[0] == "--misc" {
        dump_misc(&mut out, args[1].parse().unwrap_or(0), args[2].parse().unwrap_or(0));
    } else {
        let mut files = Vec::new();
        for a in &args {
            if let Some(list) = a.strip_prefix('@') {
                for line in std::fs::read_to_string(list).unwrap_or_default().lines() {
                    if !line.is_empty() {
                        files.push(line.to_string());
                    }
                }
            } else {
                files.push(a.clone());
            }
        }
        for path in &files {
            let data = read_file(path);
            let _ = writeln!(out, "== {path} ({} bytes)", data.len());
            out.push_str(&summary(&data));
        }
    }
    std::io::stdout().write_all(out.as_bytes()).unwrap();
}
