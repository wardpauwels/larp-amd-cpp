// The dump of `font`, a child module of the copy of src/prompts/font.rs. The
// C++ twin is cpp/tools/game-dump.cpp.
use super::*;
use crate::Rng;

fn point(rng: &mut Rng) -> Vec<u8> {
    let x = rng.below(1 << 26) as i32 - (1 << 25);
    let y = rng.below(1 << 26) as i32 - (1 << 25);
    let mut bytes = x.to_le_bytes().to_vec();
    bytes.extend(y.to_le_bytes());
    bytes
}

fn outline(rng: &mut Rng) -> Vec<u8> {
    let mut bytes = Vec::new();
    let polygons = rng.below(4);
    for _ in 0..polygons {
        let mut body = Vec::new();
        let curves = rng.below(4);
        for _ in 0..curves {
            let kind: u16 = if rng.below(8) == 0 { 3 } else { 1 + rng.below(2) as u16 };
            let points = rng.below(5) as u16;
            body.extend(kind.to_le_bytes());
            body.extend(points.to_le_bytes());
            for _ in 0..points {
                body.extend(point(rng));
            }
        }
        let mut size = (16 + body.len()) as u32;
        match rng.below(8) {
            0 => size += 1 + rng.below(8) as u32,
            1 => size = size.saturating_sub(1 + rng.below(8) as u32),
            _ => {}
        }
        bytes.extend(size.to_le_bytes());
        bytes.extend(24u32.to_le_bytes());
        bytes.extend(point(rng));
        bytes.extend(body);
    }
    match rng.below(6) {
        0 => {
            let cut = rng.below(bytes.len() as u64 + 1) as usize;
            bytes.truncate(bytes.len() - cut);
        }
        1 => {
            if !bytes.is_empty() {
                let at = rng.below(bytes.len() as u64) as usize;
                bytes[at] ^= 1 << rng.below(8);
            }
        }
        _ => {}
    }
    bytes
}

pub fn run(seed: u64, count: u64) {
    let mut rng = Rng(seed | 1);
    let fonts = Fonts::open();
    for key in 0..=255u8 {
        if let Some(text) = super::super::key_label(key) {
            for c in text.chars() {
                println!("glyph U+{:04X} {}", u32::from(c), super::super::dump::glyph_text(&fonts.glyph(c)));
            }
        }
    }
    for _ in 0..count {
        let code = match rng.below(5) {
            0 => 0x20 + rng.below(0x5F) as u32,
            1 => 0x2190 + rng.below(0x70) as u32,
            2 => 0x2300 + rng.below(0x100) as u32,
            3 => rng.below(0x3000) as u32,
            _ => 0x1F000 + rng.below(0x800) as u32,
        };
        if let Some(c) = char::from_u32(code) {
            println!("glyph U+{:04X} {}", code, super::super::dump::glyph_text(&fonts.glyph(c)));
        }
        let bytes = outline(&mut rng);
        let found = contours(&bytes).map(|contours| Glyph { contours, advance_ems: 0.0 });
        println!("contours {} {}", bytes.len(), super::super::dump::glyph_text(&found));
    }
}
