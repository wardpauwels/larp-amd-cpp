//! Exercises larp-shader for a byte-for-byte comparison with the C++ port
//! (`cpp/tools/shader-dump.cpp`, same output):
//!
//!   shader-dump FILE... | @LIST           what the parsers make of each file
//!   shader-dump --ir BUNDLE START COUNT VERBOSE  native programs and their
//!                                         SSA forms of the containers of a
//!                                         created-shaders.bin
//!   shader-dump --fuzz SEED COUNT FILE... COUNT damaged copies of each file,
//!                                         one line each (a hash of the dump
//!                                         and its last container line)
//!
//! A file is parsed as a DXBC container from its start and, if it holds
//! "DXBC" later (a shader cache entry), from there too. The DXIL program of
//! each `DXIL` and `STAT` part is parsed as well. Byte ranges are shown by
//! length and FNV-1a.

use std::fmt::Write as _;
use std::io::Write as _;

use larp_shader::{Container, DxilProgram, FourCC, bvh};

fn fnv1a(bytes: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &c in bytes {
        h = (h ^ u64::from(c)).wrapping_mul(0x100000001b3);
    }
    h
}

fn container(out: &mut String, data: &[u8], at: usize) {
    let c = match Container::parse(&data[at..]) {
        Ok(c) => c,
        Err(e) => {
            let _ = writeln!(out, "container at {at}: {e} / {e:?}");
            return;
        }
    };
    let digest: String = c.digest.iter().map(|b| format!("{b:02x}")).collect();
    let _ = writeln!(
        out,
        "container at {at}: version {}.{} size {} digest {digest} parts {} raw {} {:016x}",
        c.version.0,
        c.version.1,
        c.size,
        c.parts.len(),
        c.raw.len(),
        fnv1a(c.raw)
    );
    for (i, p) in c.parts.iter().enumerate() {
        let _ = writeln!(
            out,
            "  part {i} {} {:?} at {} size {} {:016x}",
            p.fourcc,
            p.fourcc,
            p.offset,
            p.data.len(),
            fnv1a(p.data)
        );
        if p.fourcc != FourCC::DXIL && p.fourcc != FourCC::STAT {
            continue;
        }
        match DxilProgram::parse(p.data) {
            Ok(d) => {
                let x = d.xbox_extras();
                let _ = writeln!(
                    out,
                    "    program {:?} sm {}.{} dxil {:#x} bitcode {} {:016x} prefix {} {:016x} trailer {} {:016x} \
                     standard {} xdat {} xbop {} {:?}",
                    d.kind,
                    d.shader_model.0,
                    d.shader_model.1,
                    d.dxil_version,
                    d.bitcode.len(),
                    fnv1a(d.bitcode),
                    d.prefix.len(),
                    fnv1a(d.prefix),
                    d.trailer.len(),
                    fnv1a(d.trailer),
                    d.is_standard_layout(),
                    x.xdat,
                    x.xbop,
                    x
                );
            }
            Err(e) => {
                let _ = writeln!(out, "    program: {e} / {e:?}");
            }
        }
    }
    for f in [
        FourCC::DXIL,
        FourCC::STAT,
        FourCC::RTS0,
        FourCC::PSV0,
        FourCC::HASH,
        FourCC::ILDB,
    ] {
        if let Some(p) = c.part(f) {
            let _ = writeln!(out, "  first {f} at {}", p.offset);
        }
    }
}

fn dump(data: &[u8]) -> String {
    let mut out = String::new();
    let _ = writeln!(out, "size {} {:016x}", data.len(), fnv1a(data));
    container(&mut out, data, 0);
    if let Some(at) = data.windows(4).skip(1).position(|w| w == b"DXBC") {
        container(&mut out, data, at + 1);
    }
    out
}

/// xorshift64*, the same sequence as the C++ tool.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(2685821657736338717)
    }
}

/// A copy with a few bytes changed (mostly in the headers) and sometimes cut short.
fn damage(original: &[u8], rng: &mut Rng) -> Vec<u8> {
    let mut d = original.to_vec();
    if d.is_empty() {
        return d;
    }
    let changes = 1 + rng.next() % 8;
    for _ in 0..changes {
        let r = rng.next();
        let window = if r & 1 != 0 {
            d.len() as u64
        } else {
            (d.len() as u64).min(256)
        };
        let at = ((r >> 8) % window) as usize;
        d[at] = rng.next() as u8;
    }
    if rng.next().is_multiple_of(10) {
        let n = (rng.next() % d.len() as u64) as usize;
        d.truncate(n);
    }
    d
}

fn constants(out: &mut String) {
    let _ = writeln!(
        out,
        "bvh none {:#x} sort {:#x} barycentrics {:#x} type {} miss {:?}",
        bvh::NONE,
        bvh::BOX_SORT,
        bvh::RETURN_BARYCENTRICS,
        bvh::DESCRIPTOR_TYPE,
        bvh::MISS
    );
    for k in 0..6 {
        let _ = writeln!(out, "bvh vertex_map {k} {:#x}", bvh::vertex_map(k));
    }
    let mut kinds = String::new();
    for kind in 0u32..20 {
        let mut part = [0u8; 40];
        part[0..4].copy_from_slice(&(kind << 16 | 0x66).to_le_bytes());
        part[4..8].copy_from_slice(&10u32.to_le_bytes());
        part[8..12].copy_from_slice(b"DXIL");
        part[16..20].copy_from_slice(&16u32.to_le_bytes());
        part[20..24].copy_from_slice(&4u32.to_le_bytes());
        part[24..28].copy_from_slice(&[0x42, 0x43, 0xC0, 0xDE]);
        match DxilProgram::parse(&part) {
            Ok(d) => {
                let _ = write!(kinds, " {:?}", d.kind);
            }
            Err(e) => {
                let _ = write!(kinds, " {e}");
            }
        }
    }
    let _ = writeln!(out, "kinds{kinds}");
}

/// First-dword templates (mask, value): one per encoding, and one unknown.
const TEMPLATES: [(u32, u32); 19] = [
    (0xC000_0000, 0x8000_0000),
    (0xF000_0000, 0xB000_0000),
    (0xFF80_0000, 0xBE80_0000),
    (0xFF80_0000, 0xBF00_0000),
    (0xFF80_0000, 0xBF80_0000),
    (0x8000_0000, 0),
    (0xFE00_0000, 0x7E00_0000),
    (0xFE00_0000, 0x7C00_0000),
    (0xFC00_0000, 0x32 << 26),
    (0xFC00_0000, 0x33 << 26),
    (0xFC00_0000, 0x35 << 26),
    (0xFC00_0000, 0x36 << 26),
    (0xFC00_0000, 0x37 << 26),
    (0xFC00_0000, 0x38 << 26),
    (0xFC00_0000, 0x3A << 26),
    (0xFC00_0000, 0x3C << 26),
    (0xFC00_0000, 0x3D << 26),
    (0xFC00_0000, 0x3E << 26),
    (0xFC00_0000, 0x39 << 26),
];
const S_ENDPGM: u32 = 0xBF81_0000;

/// An instruction's first dword from template `t`, with a source field made
/// a literal, SDWA or DPP form one time in four.
fn first_word(t: usize, rng: &mut Rng) -> u32 {
    let (mask, value) = TEMPLATES[t];
    let mut w = (rng.next() as u32 & !mask) | value;
    let r = rng.next();
    if r % 4 == 0 && w >> 31 == 0 {
        w = (w & !0x1FF) | [0xFF, 0xF9, 0xFA, 0xE9, 0xEA][(r >> 8) as usize % 5];
    }
    w
}

/// Every decoded instruction with its fields and text in both wave sizes.
fn decoded(out: &mut String, words: &[u32]) -> Result<Vec<larp_shader::gfx10::Instruction>, ()> {
    let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    match larp_shader::gfx10::decode(&bytes) {
        Ok(list) => {
            for i in &list {
                let _ = writeln!(
                    out,
                    "{i:?}\n{:?}\n{:?}\n{}\n{}",
                    i.fields(false),
                    i.fields(true),
                    i.text(false),
                    i.text(true)
                );
            }
            Ok(list)
        }
        Err(e) => {
            let _ = writeln!(out, "{e} / {e:?}");
            Err(())
        }
    }
}

/// `--gfx10 SEED COUNT`: COUNT instructions of each template, each decoded
/// with 0 to 4 words after it, then `s_endpgm`; one line each (the shortest
/// that decodes as that one instruction and `s_endpgm`, and a hash of all).
/// Then COUNT random programs of 24 such instructions, half of them with a
/// far jump (`s_getpc_b64`, `s_add_u32`, `s_addc_u32`, `s_setpc_b64`).
fn gfx10_mode(seed: u64, count: u64, stdout: &mut impl std::io::Write) {
    let mut rng = Rng(seed | 1);
    for t in 0..TEMPLATES.len() {
        for s in 0..count {
            let mut words = [0u32; 5];
            words[0] = first_word(t, &mut rng);
            for w in &mut words[1..] {
                *w = rng.next() as u32;
            }
            let mut all = String::new();
            let mut first = String::from("none");
            for k in 1..=5 {
                let mut buf = words[..k].to_vec();
                buf.push(S_ENDPGM);
                if let Ok(list) = decoded(&mut all, &buf)
                    && first == "none"
                    && list.len() == 2
                    && list[0].words.len() == k
                {
                    first = format!("{k} {} | {}", list[0].text(false), list[0].text(true));
                }
            }
            let _ = writeln!(stdout, "{t} {s} {:016x} {first}", fnv1a(all.as_bytes()));
        }
    }
    for s in 0..count {
        let mut words: Vec<u32> = (0..24)
            .map(|_| {
                let t = (rng.next() % TEMPLATES.len() as u64) as usize;
                first_word(t, &mut rng)
            })
            .collect();
        if rng.next() % 2 == 0 {
            let n = (rng.next() % 50) as u32 * 2;
            let delta = (rng.next() % 64) as u32 * 4;
            let delta = if rng.next() % 2 == 0 { delta } else { delta.wrapping_neg() };
            let at = (rng.next() % 20) as usize;
            let op = if rng.next() % 2 == 0 { 0x8000_0000 } else { 0x8080_0000 };
            words.splice(
                at..at,
                [
                    0xBE80_1F00 | n << 16,
                    op | n << 16 | 0xFF << 8 | n,
                    delta,
                    0x8200_0000 | (n + 1) << 16 | 0x80 << 8 | (n + 1),
                    0xBE80_2000 | n,
                ],
            );
        }
        words.push(S_ENDPGM);
        let mut all = String::new();
        let summary = match decoded(&mut all, &words) {
            Ok(list) => format!("{} instructions", list.len()),
            Err(()) => all.lines().last().unwrap_or("").to_string(),
        };
        let _ = writeln!(stdout, "stream {s} {:016x} {summary}", fnv1a(all.as_bytes()));
    }
}

fn form(p: Option<larp_shader::ir::Program>, verbose: bool) -> String {
    match p {
        None => "None".into(),
        Some(p) if verbose => format!("{p:?}"),
        Some(p) => format!("{} {:016x}", p.blocks.len(), fnv1a(format!("{p:?}").as_bytes())),
    }
}

/// `s` in a fixed order: every field, then the decision-diagram nodes they reach.
fn structured(s: &larp_shader::structure::Structured) -> String {
    use larp_shader::structure::Bool;
    use std::fmt::Write as _;
    let mut out = String::new();
    let mut roots: Vec<Bool> = Vec::new();
    let ob = |b: &Option<Bool>| match b {
        Some(b) => format!("{b:?}"),
        None => "-".into(),
    };
    for e in &s.exits {
        let _ = write!(out, "{e:?};");
        if let larp_shader::structure::LaneExit::Branch { when, .. } = e {
            roots.push(*when);
        }
    }
    out.push_str("
guards");
    for g in &s.guards {
        out.push_str(" [");
        for x in g {
            let _ = write!(out, "{},", ob(x));
            roots.extend(x);
        }
        out.push(']');
    }
    out.push_str("
reach");
    for r in &s.reach {
        let _ = write!(out, " {r:?}");
        roots.push(*r);
    }
    let mut masks: Vec<_> = s.masks.iter().map(|(v, b)| (*v, *b)).collect();
    masks.sort();
    out.push_str("
masks");
    for (v, b) in masks {
        let _ = write!(out, " {v:?}={b:?}");
        roots.push(b);
    }
    let mut highs: Vec<_> = s.highs.iter().map(|(a, b)| (*a, *b)).collect();
    highs.sort();
    out.push_str("
highs");
    for (a, b) in highs {
        let _ = write!(out, " {a:?}={b:?}");
    }
    let mut active: Vec<_> = s.active.iter().copied().collect();
    active.sort();
    out.push_str("
active");
    for v in active {
        let _ = write!(out, " {v:?}");
    }
    let mut phi_masks: Vec<_> = s.phi_masks.iter().collect();
    phi_masks.sort_by_key(|e| *e.0);
    out.push_str("
phi_masks");
    for (v, bs) in phi_masks {
        let _ = write!(out, " {v:?}=");
        for b in bs {
            let _ = write!(out, "{b:?},");
            roots.push(*b);
        }
    }
    let mut wide: Vec<_> = s.wide.iter().copied().collect();
    wide.sort();
    let _ = write!(out, "
wide {wide:?}
wave_any");
    for w in &s.wave_any {
        let _ = write!(out, " {}", match w {
            Some(true) => "1",
            Some(false) => "0",
            None => "-",
        });
    }
    let mut scc_some: Vec<_> = s.scc_some.iter().map(|(a, b)| (*a, *b)).collect();
    scc_some.sort();
    out.push_str("
scc_some");
    for (v, b) in scc_some {
        let _ = write!(out, " {v:?}={b:?}");
        roots.push(b);
    }
    let mut left: Vec<_> = s.left.iter().map(|(a, b)| (*a, *b)).collect();
    left.sort();
    out.push_str("
left");
    for (k, b) in left {
        let _ = write!(out, " {k}={b:?}");
        roots.push(b);
    }
    let mut revived: Vec<_> = s.revived.iter().copied().collect();
    revived.sort();
    let mut leaks: Vec<_> = s.leaks.iter().copied().collect();
    leaks.sort();
    let _ = write!(out, "
revived {revived:?}
leaks {leaks:?}
nodes");
    let mut seen = std::collections::BTreeSet::new();
    while let Some(b) = roots.pop() {
        if !seen.insert(b) {
            continue;
        }
        if let Some((_, lo, hi)) = s.bools.node(b) {
            roots.push(lo);
            roots.push(hi);
        }
    }
    for b in seen {
        if let Some((atom, lo, hi)) = s.bools.node(b) {
            let _ = write!(out, " {b:?}:{atom:?},{lo:?},{hi:?}");
        }
    }
    out
}

/// `lanes` mode: each program as the translator builds it, structurised.
fn lanes_line(container: &[u8], p: &larp_shader::NativeProgram, verbose: bool) -> String {
    let ir = match larp_shader::spill::build(p) {
        Ok(ir) => ir,
        Err(e) => return format!("build {e} / {e:?}"),
    };
    match larp_shader::structure::structure(&ir) {
        Err(e) => format!("lanes {e} / {e:?}"),
        Ok(s) => {
            let text = structured(&s);
            let lanes = if verbose { format!("lanes {text}") } else { format!("lanes {:016x}", fnv1a(text.as_bytes())) };
            let res = match larp_shader::resource::track(&ir, &p.layout, p.stage, Some(&s)) {
                Err(e) => format!("res {e} / {e:?}"),
                Ok(r) if verbose => format!("res {r:?}"),
                Ok(r) => format!("res {:016x}", fnv1a(format!("{r:?}").as_bytes())),
            };
            // the ray-query sites: the program with its listed walks substituted
            let sites = match Container::parse(container) {
                Ok(c) => form(larp_shader::emit::sites::substituted(&c, p, &ir), verbose),
                Err(e) => format!("{e:?}"),
            };
            format!("{lanes} {res} sites {sites}")
        }
    }
}

fn ir_mode(path: &str, start: usize, count: usize, verbose: bool, lanes: bool, stdout: &mut impl std::io::Write) {
    let bundle = std::fs::read(path).unwrap_or_default();
    if !bundle.starts_with(b"VICPSHD1") {
        let _ = writeln!(stdout, "not a shader bundle");
        return;
    }
    let mut at = 8;
    let mut k = 0usize;
    while at + 4 <= bundle.len() && k < start + count {
        let len = u32::from_le_bytes(bundle[at..at + 4].try_into().unwrap()) as usize;
        let Some(container) = bundle.get(at + 4..at + 4 + len) else { break };
        at += 4 + len;
        k += 1;
        if k - 1 < start {
            continue;
        }
        let k = k - 1;
        let mut out = String::new();
        let programs = Container::parse(container).and_then(|c| {
            let dxil = c.part(FourCC::DXIL).ok_or(larp_shader::ShaderError::Malformed("no DXIL part"))?;
            larp_shader::native_programs(dxil.data)
        });
        let programs = match programs {
            Ok(p) => p,
            Err(e) => {
                let _ = writeln!(stdout, "{k} {e} / {e:?}");
                continue;
            }
        };
        let _ = writeln!(out, "{k} programs {}", programs.len());
        for (i, p) in programs.iter().enumerate() {
            let io = format!("{:?} {:?} {:?}", p.layout, p.used, p.io);
            let io = if verbose { io } else { format!("{:016x}", fnv1a(io.as_bytes())) };
            let _ = writeln!(
                out,
                "{k}.{i} {:?} {} {} io {io} code {} {:016x}",
                p.stage,
                p.wave64,
                p.vgprs,
                p.code.len(),
                fnv1a(&p.code)
            );
            if lanes {
                let _ = writeln!(out, "{k}.{i} {}", lanes_line(container, p, verbose));
                continue;
            }
            // the program as the translator builds it, where that differs: patched code
            // (export patches, rules by hash) or a spilled user-data table
            if larp_shader::spill::is_spilled(p) || p.patched_code() != p.code {
                match larp_shader::spill::build(p) {
                    Err(e) => {
                        let _ = writeln!(out, "{k}.{i} spill {e} / {e:?}");
                    }
                    Ok(ir) => {
                        let _ = writeln!(out, "{k}.{i} spill {}", form(Some(ir), verbose));
                    }
                }
            }
            match larp_shader::ir::build(&p.code, p.wave64, p.vgprs) {
                Err(e) => {
                    let _ = writeln!(out, "{k}.{i} ir {e} / {e:?}");
                }
                Ok(ir) => {
                    // (the stripped forms are the crate's own: checked through `translate`)
                    if std::env::var_os("LARP_DUMP_BUILD_ONLY").is_some() {
                        let _ = writeln!(out, "{k}.{i} ir {}", ir.blocks.len());
                    } else {
                        let _ = writeln!(out, "{k}.{i} ir {}", form(Some(ir), verbose));
                    }
                }
            }
        }
        let _ = stdout.write_all(out.as_bytes());
    }
}

/// `translate` mode: the host translation of each container of a bundle, as one line of
/// numbers and hashes (so the two ports can be compared).
fn translate_mode(path: &str, start: usize, count: usize, stdout: &mut impl std::io::Write) {
    let bundle = std::fs::read(path).unwrap_or_default();
    if !bundle.starts_with(b"VICPSHD1") {
        let _ = writeln!(stdout, "not a shader bundle");
        return;
    }
    let mut at = 8;
    let mut k = 0usize;
    while at + 4 <= bundle.len() && k < start + count {
        let len = u32::from_le_bytes(bundle[at..at + 4].try_into().unwrap()) as usize;
        let Some(container) = bundle.get(at + 4..at + 4 + len) else { break };
        at += 4 + len;
        k += 1;
        if k - 1 < start {
            continue;
        }
        let line = match larp_shader::emit::translate(container) {
            Ok(h) => {
                let mut t = String::new();
                let _ = write!(t, "{:?}", h.stage);
                for u in &h.user_data {
                    let _ = write!(t, " u{},{},{:?},{}", u.index, u.slot, u.root, u.dword);
                }
                for w in &h.samplers {
                    let _ = write!(t, " s{:x},{:x},{:x},{:x}", w[0], w[1], w[2], w[3]);
                }
                for s in &h.static_samplers {
                    let _ = write!(
                        t,
                        " ss{},{:?},{},{},{},{},{},{}",
                        s.filter,
                        s.address,
                        s.mip_lod_bias.to_bits(),
                        s.max_anisotropy,
                        s.comparison,
                        s.border,
                        s.min_lod.to_bits(),
                        s.max_lod.to_bits()
                    );
                }
                let _ = write!(t, " c{:?} r{:?} w{:?}", h.root_cbvs, h.root_srvs, h.root_uavs);
                for v in &h.root_indexed_views {
                    let _ = write!(t, " iv{},{},{},{},{}", v.table_slot, v.constant_slot, v.constant_dword, v.byte_offset, v.shift);
                }
                let _ = write!(t, " h{:?} a{} l{:?} k{:?} v{:?}", h.half_views, h.half_accesses, h.lds_meetings, h.constant_reads, h.slot_views);
                format!("{} {} {:016x} {:016x}", k - 1, h.dxil.len(), fnv1a(&h.dxil), fnv1a(t.as_bytes()))
            }
            Err(e) => format!("{} {e:?}", k - 1),
        };
        let _ = writeln!(stdout, "{line}");
    }
}

/// `rect` mode: the rectangle-list geometry shader of each container's own
/// signatures (its outputs as the vertex side, its inputs as the pixel side).
fn rect_mode(path: &str, start: usize, count: usize, stdout: &mut impl std::io::Write) {
    let bundle = std::fs::read(path).unwrap_or_default();
    if !bundle.starts_with(b"VICPSHD1") {
        let _ = writeln!(stdout, "not a shader bundle");
        return;
    }
    let mut at = 8;
    let mut k = 0usize;
    while at + 4 <= bundle.len() && k < start + count {
        let len = u32::from_le_bytes(bundle[at..at + 4].try_into().unwrap()) as usize;
        let Some(container) = bundle.get(at + 4..at + 4 + len) else { break };
        at += 4 + len;
        k += 1;
        if k - 1 < start {
            continue;
        }
        let line = match larp_shader::emit::rect_list_gs(container, Some(container)) {
            Ok(gs) => format!("{} {} {:016x}", k - 1, gs.len(), fnv1a(&gs)),
            Err(e) => format!("{} {e:?}", k - 1),
        };
        let _ = writeln!(stdout, "{line}");
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut stdout = std::io::stdout().lock();
    if args.len() == 4 && args[0] == "--translate" {
        let n = |i: usize| args[i].parse::<usize>().unwrap_or(0);
        translate_mode(&args[1], n(2), n(3), &mut stdout);
        return;
    }
    if args.len() == 4 && args[0] == "--rect" {
        let n = |i: usize| args[i].parse::<usize>().unwrap_or(0);
        rect_mode(&args[1], n(2), n(3), &mut stdout);
        return;
    }
    if args.len() == 5 && (args[0] == "--ir" || args[0] == "--lanes") {
        let n = |i: usize| args[i].parse::<usize>().unwrap_or(0);
        ir_mode(&args[1], n(2), n(3), n(4) != 0, args[0] == "--lanes", &mut stdout);
        return;
    }
    if args.len() == 3 && args[0] == "--gfx10" {
        let seed = args[1].parse::<u64>().unwrap_or(0);
        let count = args[2].parse::<u64>().unwrap_or(0);
        gfx10_mode(seed, count, &mut stdout);
        return;
    }
    if args.first().map(String::as_str) == Some("--constants") {
        let mut out = String::new();
        constants(&mut out);
        let _ = stdout.write_all(out.as_bytes());
        return;
    }
    if args.len() >= 3 && args[0] == "--fuzz" {
        let mut rng = Rng(args[1].parse::<u64>().unwrap_or(0) | 1);
        let count: u64 = args[2].parse().unwrap_or(0);
        for path in &args[3..] {
            let original = std::fs::read(path).unwrap_or_default();
            for n in 0..count {
                let copy = damage(&original, &mut rng);
                let text = dump(&copy);
                let last = text
                    .lines()
                    .rfind(|l| l.starts_with("container"))
                    .unwrap_or("");
                let _ = writeln!(stdout, "{path} {n} {:016x} {last}", fnv1a(text.as_bytes()));
            }
        }
        return;
    }
    let mut files = Vec::new();
    for a in &args {
        if let Some(list) = a.strip_prefix('@') {
            let text = std::fs::read_to_string(list).unwrap_or_default();
            files.extend(
                text.lines()
                    .map(str::trim_end)
                    .filter(|l| !l.is_empty())
                    .map(String::from),
            );
        } else {
            files.push(a.clone());
        }
    }
    for path in &files {
        let data = std::fs::read(path).unwrap_or_default();
        let _ = write!(stdout, "== {path}\n{}", dump(&data));
    }
}
