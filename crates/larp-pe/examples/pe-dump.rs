//! pe-dump: prints everything larp-pe reads from files, in the same format as
//! cpp/tools/pe-dump.cpp, so the C++ port can be diffed against this crate.
//!
//!   pe-dump FILE...                     a dump of each file
//!   pe-dump @LIST                       the files named in LIST, one per line
//!   pe-dump --fuzz SEED COUNT FILE...   COUNT damaged copies of each file, one
//!                                       hash of the dump per copy

use std::fmt::Write as _;
use std::io::Write as _;

use larp_pe::implib::{ImportLibrary, LibImportKind};
use larp_pe::{ImageInfo, ImportModule, ImportSymbol, layout};

fn opt_u32(v: Option<u32>) -> String {
    v.map_or_else(|| "-".into(), |v| format!("{v:x}"))
}

fn opt_size(v: Option<usize>) -> String {
    v.map_or_else(|| "-".into(), |v| format!("{v:x}"))
}

fn symbol_text(s: &ImportSymbol) -> String {
    match s {
        ImportSymbol::Name { hint, name } => format!("name {name} hint {hint}"),
        ImportSymbol::Ordinal(o) => format!("ordinal {o} ({s})"),
    }
}

fn dump_modules(out: &mut String, what: &str, modules: &[ImportModule]) {
    for m in modules {
        let _ = writeln!(out, "{what} {} ({})", m.dll, m.entries.len());
        for e in &m.entries {
            let _ = writeln!(out, "  {} iat {:x}", symbol_text(&e.symbol), e.iat_slot_rva);
        }
    }
}

fn dump(data: &[u8]) -> String {
    let mut out = String::new();
    match ImageInfo::parse(data) {
        Err(e) => {
            let _ = writeln!(out, "image error: {e}");
        }
        Ok(i) => {
            let _ = writeln!(
                out,
                "image machine {:04x} chars {:04x} time {} subsystem {} {} dllchars {:04x} base {:x} size {:x} entry {:x} stack {:x}/{:x}",
                i.machine,
                i.characteristics,
                i.timestamp,
                i.subsystem,
                i.subsystem_name(),
                i.dll_characteristics,
                i.image_base,
                i.size_of_image,
                i.entry_rva,
                i.stack_reserve,
                i.stack_commit
            );
            let _ = writeln!(
                out,
                "flags dll {} relocs {} exceptions {} load_config {} import_count {}",
                i.is_dll(),
                i.has_relocations,
                i.has_exception_table,
                i.has_load_config,
                i.import_count()
            );
            for s in &i.sections {
                let _ = writeln!(
                    out,
                    "section {} rva {:x} vsize {:x} offset {:x} size {:x} chars {:08x} -> {} {} {}",
                    s.name,
                    s.rva,
                    s.virtual_size,
                    s.file_offset,
                    s.file_size,
                    s.characteristics,
                    opt_u32(i.rva_to_file_offset(s.rva)),
                    opt_u32(
                        i.rva_to_file_offset(s.rva.wrapping_add(s.virtual_size).wrapping_sub(1))
                    ),
                    opt_u32(i.rva_to_file_offset(s.rva.wrapping_add(s.virtual_size)))
                );
            }
            let _ = writeln!(
                out,
                "entry -> {}",
                opt_u32(i.rva_to_file_offset(i.entry_rva))
            );
            dump_modules(&mut out, "import", &i.imports);
            dump_modules(&mut out, "delay", &i.delay_imports);
            for e in &i.exports {
                let _ = writeln!(
                    out,
                    "export {} ordinal {} rva {} forward {}",
                    e.name.as_deref().unwrap_or("-"),
                    e.ordinal,
                    opt_u32(e.rva),
                    e.forward.as_deref().unwrap_or("-")
                );
            }
            if let Some(t) = &i.tls {
                let _ = write!(
                    out,
                    "tls dir {:x} callbacks {:x}:",
                    t.directory_rva, t.callbacks_va
                );
                for r in &t.callback_rvas {
                    let _ = write!(out, " {r:x}");
                }
                out.push('\n');
            }
            if let Some(cv) = &i.codeview {
                let _ = writeln!(
                    out,
                    "codeview {} age {} key {}",
                    cv.pdb_path,
                    cv.age,
                    cv.symbol_key()
                );
            }
        }
    }
    let _ = write!(
        out,
        "layout opt {} file {} dirs",
        opt_size(layout::optional_header_offset(data)),
        opt_size(layout::file_header_offset(data))
    );
    for d in 0..16 {
        let _ = write!(out, " {}", opt_size(layout::data_directory_offset(data, d)));
    }
    out.push('\n');

    match ImportLibrary::parse(data) {
        Err(e) => {
            let _ = writeln!(out, "implib error: {e}");
        }
        Ok(lib) => {
            let _ = writeln!(
                out,
                "implib imports {} other {}",
                lib.imports.len(),
                lib.other_members
            );
            for imp in &lib.imports {
                let kind = match imp.kind {
                    LibImportKind::Code => "code",
                    LibImportKind::Data => "data",
                    LibImportKind::Const => "const",
                };
                let _ = writeln!(out, "  {} {} {kind}", imp.dll, symbol_text(&imp.export));
            }
        }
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

fn fnv1a(text: &str) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &c in text.as_bytes() {
        h = (h ^ u64::from(c)).wrapping_mul(0x100000001b3);
    }
    h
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
            (d.len() as u64).min(1024)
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

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut stdout = std::io::stdout().lock();
    if args.len() >= 3 && args[0] == "--fuzz" {
        let mut rng = Rng(args[1].parse::<u64>().unwrap_or(0) | 1);
        let count: u64 = args[2].parse().unwrap_or(0);
        for path in &args[3..] {
            let original = std::fs::read(path).unwrap_or_default();
            for n in 0..count {
                let copy = damage(&original, &mut rng);
                let text = dump(&copy);
                let first_line = text.lines().next().unwrap_or("");
                let _ = writeln!(stdout, "{path} {n} {:016x} {first_line}", fnv1a(&text));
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
        let text = format!("== {path} ({} bytes)\n", data.len()) + &dump(&data);
        let _ = stdout.write_all(text.as_bytes());
    }
}
