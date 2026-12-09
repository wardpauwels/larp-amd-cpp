#![allow(dead_code, unused)]
//! Prints what larp-game makes of its tables and of generated inputs, one line
//! per case, so the output can be compared byte for byte with the C++ port's
//! cpp/tools/game-dump.cpp, which draws the same cases from the same
//! generator. Every random draw happens in the order the C++ tool makes it.
//!
//! `game-dump tables SEED COUNT`: the tables (builds, hooks, mips, settings)
//! and the small functions over them, `COUNT` generated cases of each.
//! `game-dump sgd5 SEED COUNT`: generated SGD5 files, deflate streams of
//! stored and fixed-Huffman blocks, some of them damaged.
//! `game-dump sgd5-file FILE...`: real SGD5 files.
//! `game-dump prompts SEED COUNT`, `font SEED COUNT`, `hook SEED COUNT`: the
//! button prompts, which are private to the crate. test-game.cmd copies the
//! sources of `prompts` (src/prompts.rs and src/prompts/*.rs) into `gen/`
//! before the build, and this example compiles the copies as its own modules,
//! each with a `dump` module added (`*_dump.rs`) that can reach what is
//! private.

#[cfg(windows)]
#[path = "gen/prompts.rs"]
mod prompts;

use larp_game::hooks::{self, AudioMixUnlock};
use larp_game::sgd5;
use larp_game::{identify, mips, settings, KNOWN_BUILDS};

/// xorshift64*, the same sequence as the C++ tool.
pub struct Rng(pub u64);

impl Rng {
    pub fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(2685821657736338717)
    }
    pub fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
    pub fn bytes(&mut self, len: usize) -> Vec<u8> {
        (0..len).map(|_| self.next() as u8).collect()
    }
}

/// FNV-1a, 64 bits.
pub fn fnv(bytes: &[u8]) -> u64 {
    let mut h = 0xcbf2_9ce4_8422_2325u64;
    for &b in bytes {
        h ^= u64::from(b);
        h = h.wrapping_mul(0x100_0000_01b3);
    }
    h
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mode = args.first().map(String::as_str).unwrap_or("");
    let number = |i: usize| -> u64 { args.get(i).and_then(|s| s.parse().ok()).unwrap_or(1) };
    match mode {
        "tables" => tables(number(1), number(2)),
        "sgd5" => sgd5_cases(number(1), number(2)),
        #[cfg(windows)]
        "prompts" => prompts::dump::run(number(1), number(2)),
        #[cfg(windows)]
        "font" => prompts::dump::run_font(number(1), number(2)),
        #[cfg(windows)]
        "hook" => prompts::dump::run_hook(number(1), number(2)),
        "sgd5-file" => {
            for path in &args[1..] {
                let file = std::fs::read(path).expect("a readable file");
                println!("file {}", path);
                dump_file(&file);
            }
        }
        _ => {
            eprintln!("game-dump tables|sgd5|prompts|font|hook SEED COUNT, game-dump sgd5-file FILE...");
            std::process::exit(2);
        }
    }
}

fn tables(seed: u64, count: u64) {
    let mut rng = Rng(seed | 1);
    println!("builds {:?}", KNOWN_BUILDS);
    for build in KNOWN_BUILDS {
        let upper = build.blake3.to_ascii_uppercase();
        println!("identify {:?}", identify(&upper));
        println!("hooks {:?}", hooks::hooks(&upper));
        println!("mips {:?}", mips::mips(&upper));
    }
    println!("identify {:?}", identify("00"));
    println!("identify {:?}", identify(""));
    println!("hooks {:?}", hooks::hooks("00"));
    println!("mips {:?}", mips::mips("00"));
    println!("block size {}", settings::BLOCK_SIZE);
    println!("settings {}", settings::SETTINGS.len());
    for s in settings::SETTINGS {
        println!("{:?}", s);
        println!("  default {:?} in_block {}", s.target.layer_default(), s.target.in_block());
        for c in s.choices {
            let (w, h) = settings::size_of(c.value);
            println!("  {:?} -> {} {}", c.value, w, h);
        }
    }
    for _ in 0..count {
        let width = rng.below(65536) as u32;
        let height = rng.below(65536) as u32;
        let v = settings::size(width, height);
        println!("size {} {} = {:?} -> {:?}", width, height, v, settings::size_of(v));
        let a = rng.next();
        let value = match rng.below(5) {
            0 => a as f64,
            1 => (a >> 20) as f64 + 0.5,
            2 => -((a >> 40) as f64),
            3 => (a as f64) * 1e5,
            _ => f64::NAN,
        };
        println!("size_of {:?} -> {:?}", value, settings::size_of(value));
        let rva = rng.below(1 << 33) as usize;
        let tail = if rng.below(3) == 0 {
            rng.below(1 << 33) as usize
        } else {
            rva.wrapping_add(rng.below(1 << 20) as usize)
        };
        let bytes = rng.bytes(6);
        let mix = AudioMixUnlock {
            rva,
            bytes: bytes.try_into().unwrap(),
            tail,
            tail_bytes: [0; 30],
            no_output: hooks::Function { rva: 0, entry: &[], rip_relative: &[] },
        };
        println!("patched {} {} -> {:?}", rva, tail, mix.patched());
    }
}

// ---- SGD5 -----------------------------------------------------------------

/// A bit stream, least significant bit first.
struct Bits {
    out: Vec<u8>,
    used: u32,
}

impl Bits {
    fn new() -> Self {
        Bits { out: Vec::new(), used: 0 }
    }
    fn bit(&mut self, b: u32) {
        if self.used == 0 {
            self.out.push(0);
        }
        *self.out.last_mut().unwrap() |= (b as u8) << self.used;
        self.used = (self.used + 1) % 8;
    }
    /// A value, least significant bit first (the fields of a block).
    fn value(&mut self, v: u32, n: u32) {
        for i in 0..n {
            self.bit((v >> i) & 1);
        }
    }
    /// A Huffman code, most significant bit first.
    fn code(&mut self, v: u32, n: u32) {
        for i in (0..n).rev() {
            self.bit((v >> i) & 1);
        }
    }
    /// A literal or the end of block symbol of the fixed code.
    fn symbol(&mut self, s: u32) {
        match s {
            0..=143 => self.code(0x30 + s, 8),
            144..=255 => self.code(0x190 + s - 144, 9),
            256..=279 => self.code(s - 256, 7),
            _ => self.code(0xC0 + s - 280, 8),
        }
    }
}

/// Some data and a raw deflate stream of it.
fn deflated(rng: &mut Rng) -> (Vec<u8>, Vec<u8>) {
    let size = rng.below(300) as usize;
    match rng.below(3) {
        0 => {
            // Stored blocks.
            let data = rng.bytes(size);
            let mut stream = Vec::new();
            let mut at = 0;
            loop {
                let take = (rng.below(120) as usize).min(data.len() - at);
                let last = at + take == data.len();
                stream.push(u8::from(last));
                stream.extend((take as u16).to_le_bytes());
                stream.extend((!(take as u16)).to_le_bytes());
                stream.extend(&data[at..at + take]);
                at += take;
                if last {
                    break;
                }
            }
            (data, stream)
        }
        _ => {
            // One fixed-Huffman block of literals and runs of the last byte.
            let mut data = Vec::new();
            let mut bits = Bits::new();
            bits.value(1, 1);
            bits.value(1, 2);
            while data.len() < size {
                if !data.is_empty() && rng.below(3) == 0 {
                    let run = 3 + rng.below(8) as u32;
                    bits.symbol(254 + run);
                    bits.code(0, 5);
                    let last = *data.last().unwrap();
                    for _ in 0..run {
                        data.push(last);
                    }
                } else {
                    let b = rng.next() as u8;
                    bits.symbol(u32::from(b));
                    data.push(b);
                }
            }
            bits.symbol(256);
            (data, bits.out)
        }
    }
}

fn sgd5_file(rng: &mut Rng) -> Vec<u8> {
    let mut f = Vec::new();
    let junk = rng.below(40) as usize;
    f.extend(rng.bytes(junk));
    if rng.below(4) != 0 {
        f.extend(b"SGD5");
    }
    let records = 1 + rng.below(4);
    for _ in 0..records {
        let junk = rng.below(30) as usize;
        f.extend(rng.bytes(junk));
        let name_len = rng.below(24) as usize;
        let mut name = Vec::new();
        for _ in 0..name_len {
            let b = if rng.below(10) == 0 { rng.next() as u8 } else { 33 + rng.below(94) as u8 };
            name.push(b);
        }
        let mut length_byte = (name_len + 1) as u8;
        if rng.below(8) == 0 {
            length_byte = length_byte.wrapping_add(1);
        }
        f.push(length_byte);
        f.extend(&name);
        f.push(0);
        let kind = if rng.below(6) == 5 { rng.next() as u8 } else { [0x32, 0x41, 0x3c, 0x40, 0x42][rng.below(5) as usize] };
        f.push(kind);
        let (data, mut stream) = deflated(rng);
        let mut unpacked = data.len();
        match rng.below(10) {
            0 => {
                if !stream.is_empty() {
                    let at = rng.below(stream.len() as u64) as usize;
                    stream[at] ^= 1 << rng.below(8);
                }
            }
            1 => {
                let cut = rng.below(stream.len() as u64 + 1) as usize;
                stream.truncate(stream.len() - cut);
            }
            2 => unpacked += 1 + rng.below(5) as usize,
            3 => unpacked = unpacked.saturating_sub(1 + rng.below(5) as usize),
            _ => {}
        }
        let n = (stream.len() + 12) as u32;
        let second = if rng.below(20) == 0 { n + 1 } else { n };
        f.extend(n.to_le_bytes());
        f.extend(0x000D_DCE7u32.to_le_bytes());
        f.extend(second.to_le_bytes());
        f.extend((unpacked as u32).to_le_bytes());
        f.extend(&stream);
    }
    let junk = rng.below(20) as usize;
    f.extend(rng.bytes(junk));
    f
}

fn dump_file(file: &[u8]) {
    println!("len {} is_sgd5 {}", file.len(), sgd5::is_sgd5(file));
    for r in sgd5::records(file) {
        let unpacked = match r.unpack() {
            Some(bytes) => format!("{} {:016x}", bytes.len(), fnv(&bytes)),
            None => "None".to_string(),
        };
        println!("  record {} {:?} {} unpack {}", r.offset, r.name, r.kind, unpacked);
    }
}

fn sgd5_cases(seed: u64, count: u64) {
    let mut rng = Rng(seed | 1);
    for case in 0..count {
        let file = sgd5_file(&mut rng);
        println!("case {}", case);
        dump_file(&file);
    }
}
