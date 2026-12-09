// The dump of `prompts`, a child module of the copy of src/prompts.rs (so it
// reaches what is private there). The C++ twin is cpp/tools/game-dump.cpp.
use std::collections::{HashMap, HashSet};

use larp_core::pad::PadControl;
use larp_formats::gfx::{self, Contour, Edge, Movie, Point};

use super::*;
use crate::{Rng, fnv};

// ---- the movies the tests of the module build by hand ------------------------

const END: u16 = 0;
const SHOW_FRAME: u16 = 1;
const PLACE_OBJECT_2: u16 = 26;
const DEFINE_SHAPE_3: u16 = 32;
const DEFINE_SPRITE: u16 = 39;
const PLACE_OBJECT_3: u16 = 70;
const SYMBOL_CLASS: u16 = 76;
const FIRST_SPRITE: u16 = 60_000;

pub fn tag(code: u16, body: &[u8]) -> Vec<u8> {
    let mut bytes = ((code << 6) | 0x3F).to_le_bytes().to_vec();
    bytes.extend(u32::try_from(body.len()).unwrap().to_le_bytes());
    bytes.extend(body);
    bytes
}

fn place(depth: u16, shape: u16) -> Vec<u8> {
    let mut body = vec![0b110];
    body.extend(depth.to_le_bytes());
    body.extend(shape.to_le_bytes());
    tag(PLACE_OBJECT_2, &body)
}

fn mask(depth: u16, shape: u16) -> Vec<u8> {
    let mut body = vec![0x46];
    body.extend(depth.to_le_bytes());
    body.extend(shape.to_le_bytes());
    tag(PLACE_OBJECT_2, &body)
}

fn picture(id: u16) -> Vec<u8> {
    [id.to_le_bytes(), [0xAB, 0xCD]].concat()
}

fn movie(shapes: &[u16], sprites: &[(u16, Vec<Vec<u8>>)], classes: &[(u16, String)]) -> Vec<u8> {
    let mut bytes = b"GFX\x0b\0\0\0\0\0\0\x1e\x01\0".to_vec();
    for &shape in shapes {
        bytes.extend(tag(DEFINE_SHAPE_3, &picture(shape)));
    }
    for (id, own) in sprites {
        let mut body = [id.to_le_bytes(), [0, 0]].concat();
        body.extend(own.concat());
        body.extend(tag(END, &[]));
        bytes.extend(tag(DEFINE_SPRITE, &body));
    }
    let mut table = u16::try_from(classes.len()).unwrap().to_le_bytes().to_vec();
    for (id, name) in classes {
        table.extend(id.to_le_bytes());
        table.extend(name.bytes());
        table.push(0);
    }
    bytes.extend(tag(SYMBOL_CLASS, &table));
    bytes.extend(tag(END, &[]));
    let len = u32::try_from(bytes.len()).unwrap().to_le_bytes();
    bytes[4..8].copy_from_slice(&len);
    bytes
}

pub struct Parts {
    pub shapes: Vec<u16>,
    pub sprites: Vec<(u16, Vec<Vec<u8>>)>,
    pub classes: Vec<(u16, String)>,
}

impl Parts {
    pub fn movie(&self) -> Vec<u8> {
        movie(&self.shapes, &self.sprites, &self.classes)
    }
}

pub fn parts(icons: &[(u32, Vec<u16>)]) -> Parts {
    let mut shapes: Vec<u16> = icons.iter().flat_map(|(_, shapes)| shapes.clone()).collect();
    shapes.sort_unstable();
    shapes.dedup();
    let sprite = |index: usize| FIRST_SPRITE + u16::try_from(index).unwrap();
    let sprites = icons
        .iter()
        .enumerate()
        .map(|(index, (_, shapes))| {
            let placed = (1..).zip(shapes).map(|(depth, &shape)| place(depth, shape));
            (sprite(index), placed.collect())
        })
        .collect();
    let classes = icons
        .iter()
        .enumerate()
        .map(|(index, (number, _))| (sprite(index), format!("icon_{number}")))
        .collect();
    Parts { shapes, sprites, classes }
}

// ---- generators ---------------------------------------------------------------

fn value(rng: &mut Rng) -> f64 {
    (rng.below(2001) as f64 - 500.0) / 1000.0
}

fn em_point(rng: &mut Rng) -> EmPoint {
    let x = value(rng);
    let y = value(rng);
    [x, y]
}

/// A glyph of `character` made from the seed alone, so that the order the
/// characters are asked in does not matter; `None` for `absent` in 1000.
pub fn glyph_for(seed: u64, character: char, absent: u64) -> Option<Glyph> {
    let mut rng = Rng((seed ^ u64::from(character).wrapping_mul(0x9E37_79B9_7F4A_7C15)) | 1);
    rng.next();
    rng.next();
    if rng.below(1000) < absent {
        return None;
    }
    let count = 1 + rng.below(3);
    let mut contours = Vec::new();
    for _ in 0..count {
        let start = em_point(&mut rng);
        let edges_count = 3 + rng.below(5);
        let mut edges = Vec::new();
        for _ in 0..edges_count {
            if rng.below(3) == 0 {
                let control = em_point(&mut rng);
                let to = em_point(&mut rng);
                edges.push(Edge::Curve { control, to });
            } else {
                let to = em_point(&mut rng);
                edges.push(Edge::Line(to));
            }
        }
        if rng.below(2) == 0 {
            edges.push(Edge::Line(start));
        }
        contours.push(Contour { start, edges });
    }
    let advance_ems = rng.below(1000) as f64 / 1000.0 + 0.2;
    Some(Glyph { contours, advance_ems })
}

fn icon_set(rng: &mut Rng) -> Vec<(u32, Vec<u16>)> {
    let mut icons: Vec<(u32, Vec<u16>)> = Vec::new();
    for &(number, _) in ICONS {
        if rng.below(30) == 0 {
            continue;
        }
        let first = 100 * u16::try_from(number).unwrap();
        let count = match rng.below(40) {
            0 => 2,
            1 => 4,
            2 => 1,
            _ => 3,
        };
        icons.push((number, (0..count).map(|i| first + i).collect()));
    }
    if rng.below(4) == 0 {
        icons.push((3, vec![1, 2]));
    }
    if rng.below(10) == 0 && icons.len() >= 2 {
        let a = rng.below(icons.len() as u64) as usize;
        let b = rng.below(icons.len() as u64) as usize;
        let shape = icons[b].1[0];
        icons[a].1[0] = shape;
    }
    icons
}

fn rect(left: i32, top: i32, right: i32, bottom: i32) -> Contour {
    let point = |x, y| Point { x, y };
    Contour {
        start: point(left, top),
        edges: [point(right, top), point(right, bottom), point(left, bottom), point(left, top)]
            .map(Edge::Line)
            .to_vec(),
    }
}

fn is_trigger(number: u32) -> bool {
    matches!(controls(number), Some([PadControl::LeftTrigger | PadControl::RightTrigger]))
}

fn random_rgba(rng: &mut Rng) -> [u8; 4] {
    let r = rng.next() as u8;
    let g = rng.next() as u8;
    let b = rng.next() as u8;
    let a = if rng.below(8) == 0 { rng.next() as u8 } else { 255 };
    [r, g, b, a]
}

/// A movie of the fixtures' shape, its shapes drawn: like the title's (a
/// frame filling the cell, a shape, then the letter) or at random.
pub fn icon_movie_case(rng: &mut Rng) -> (Vec<(u32, Vec<u16>)>, Vec<u8>) {
    let icons = icon_set(rng);
    let mut p = parts(&icons);
    match rng.below(14) {
        0 => {
            if let Some(first) = p.sprites.first_mut() {
                first.1.insert(0, mask(5, 7777));
            }
        }
        1 => {
            if let Some((id, name)) = p.classes.first().cloned() {
                p.classes.push((id, name));
            }
        }
        2 => {
            if let Some(first) = p.sprites.first_mut() {
                first.1.push(tag(PLACE_OBJECT_3, &[0b110, 9, 0, 1, 0]));
            }
        }
        3 => p.classes.clear(),
        4 => {
            if !p.shapes.is_empty() {
                let shape = p.shapes[0];
                p.shapes.push(shape);
            }
        }
        5 => {
            if let Some(first) = p.sprites.first_mut() {
                first.1.push(tag(SHOW_FRAME, &[]));
                first.1.push(place(3, 8888));
            }
        }
        _ => {}
    }
    let fixture = p.movie();
    let Some(parsed) = Movie::parse(&fixture) else {
        return (icons, fixture);
    };
    let mut bodies = Vec::new();
    let mut seen = HashSet::new();
    for (number, shapes) in &icons {
        let title_like = rng.below(2) == 0;
        for (index, &shape) in shapes.iter().enumerate() {
            let (rgba, rectangle) = if title_like {
                let (next, front) = if is_trigger(*number) {
                    ([300, 320, 600, 960], [680, 320, 980, 960])
                } else {
                    ([200, 200, 1080, 1080], [440, 320, 840, 960])
                };
                match index {
                    0 => ([0xFF; 4], [0, 0, 1280, 1280]),
                    1 => ([10, 20, 30, 0xFF], next),
                    _ => ([10, 20, 30, 0xFF], front),
                }
            } else {
                let rgba = random_rgba(rng);
                let left = rng.below(600) as i32;
                let top = rng.below(600) as i32;
                let right = left + 1 + rng.below(1400) as i32;
                let bottom = top + 1 + rng.below(1400) as i32;
                (rgba, [left, top, right, bottom])
            };
            if !seen.insert(shape) {
                continue;
            }
            let [l, t, r, b] = rectangle;
            if let Some(body) = gfx::shape(shape, rgba, &[rect(l, t, r, b)]) {
                bodies.push(body);
            }
        }
    }
    let made = parsed.replace_shapes(&bodies).unwrap_or(fixture);
    (icons, made)
}

// ---- printing ------------------------------------------------------------------

fn em(p: EmPoint) -> String {
    format!("({:?},{:?})", p[0], p[1])
}

pub fn glyph_text(glyph: &Option<Glyph>) -> String {
    let Some(glyph) = glyph else {
        return "None".to_string();
    };
    let mut out = format!("Glyph adv {:?}", glyph.advance_ems);
    for contour in &glyph.contours {
        out += &format!(" [{}", em(contour.start));
        for edge in &contour.edges {
            match edge {
                Edge::Line(to) => out += &format!(" L{}", em(*to)),
                Edge::Curve { control, to } => out += &format!(" Q{}{}", em(*control), em(*to)),
            }
        }
        out += "]";
    }
    out
}

fn twips(contours: &Option<Vec<Contour>>) -> String {
    let Some(contours) = contours else {
        return "None".to_string();
    };
    let p = |p: Point| format!("({},{})", p.x, p.y);
    let mut out = "Some".to_string();
    for contour in contours {
        out += &format!(" [{}", p(contour.start));
        for edge in &contour.edges {
            match edge {
                Edge::Line(to) => out += &format!(" L{}", p(*to)),
                Edge::Curve { control, to } => out += &format!(" Q{}{}", p(*control), p(*to)),
            }
        }
        out += "]";
    }
    out
}

fn control_names(controls: &[PadControl]) -> String {
    format!("{controls:?}")
}

fn result_text(result: Result<Vec<u8>, Refusal>) -> String {
    match result {
        Ok(bytes) => format!("Ok {} {:016x}", bytes.len(), fnv(&bytes)),
        Err(refusal) => format!("Err({refusal:?})"),
    }
}

fn all_controls() -> Vec<PadControl> {
    let mut all: Vec<PadControl> = Vec::new();
    for (_, controls) in ICONS {
        for &control in *controls {
            if !all.contains(&control) {
                all.push(control);
            }
        }
    }
    all
}

const KEYS: [u8; 20] = [
    0x01, 0x02, 0x04, 0x05, 0x06, 0x08, 0x09, 0x0D, 0x10, 0x11, 0x12, 0x1B, 0x20, 0x25, 0x26, 0x27, 0x28, 0x30, 0x39,
    0x41,
];

fn random_key(rng: &mut Rng) -> u8 {
    if rng.below(3) == 0 {
        rng.next() as u8
    } else if rng.below(2) == 0 {
        0x41 + rng.below(26) as u8
    } else {
        KEYS[rng.below(KEYS.len() as u64) as usize]
    }
}

fn names(names: &Option<Vec<&str>>) -> String {
    format!("{names:?}")
}

pub fn run(seed: u64, count: u64) {
    let mut rng = Rng(seed | 1);
    println!("icons {}", ICONS.len());
    for &(number, controls) in ICONS {
        println!("icon {number} {}", control_names(controls));
    }
    for number in 0..300u32 {
        let found = controls(number);
        if found.is_some() || number < 3 {
            println!("controls {number} {:?}", found);
        }
    }
    for key in 0..=255u8 {
        println!("key {key} {:?}", key_label(key));
    }
    let all = all_controls();
    println!("before: {}", all.len());
    for &control in &all {
        println!("input_labels {:?} {}", control, names(&input_labels(&[control])));
    }
    // The letters the keyboard prints, and the keys bound.
    let mut printed = [0u8; 26];
    for (at, letter) in printed.iter_mut().enumerate() {
        *letter = if rng.below(4) == 0 { rng.next() as u8 } else { b'A' + (rng.below(26) as u8) };
        let _ = at;
    }
    let mut bound: Vec<(PadControl, Vec<u8>)> = Vec::new();
    for &control in &all {
        let entries = rng.below(3);
        for _ in 0..entries {
            let keys_count = rng.below(4);
            let mut keys = Vec::new();
            for _ in 0..keys_count {
                keys.push(random_key(&mut rng));
            }
            bound.push((control, keys));
        }
    }
    println!("printed {printed:?}");
    println!("bound {bound:?}");
    println!("use_printed {}", use_printed_letters(printed));
    println!("use_printed {}", use_printed_letters([b'A'; 26]));
    for key in 0..=255u8 {
        if (0x41..=0x5A).contains(&key) {
            println!("key {key} {:?}", key_label(key));
        }
    }
    for &control in &all {
        println!("labels_for {:?} {}", control, names(&labels_for(Some(&bound), &[control])));
        println!("labels_for {:?} {}", control, names(&labels_for(None, &[control])));
    }
    println!("use_bound {}", use_bound_keys(bound.clone()));
    println!("use_bound {}", use_bound_keys(Vec::new()));
    for &(number, controls) in ICONS {
        println!("input_labels {number} {}", names(&input_labels(controls)));
    }
    for case in 0..count {
        println!("case {case}");
        let gseed = rng.next();
        let absent = [0, 0, 0, 200, 1000][rng.below(5) as usize];
        // The name of a class.
        let name: Vec<u8> = match rng.below(5) {
            0 => format!("icon_{}", rng.below(400)).into_bytes(),
            1 => format!("a_b_{}", rng.next()).into_bytes(),
            2 => {
                let len = rng.below(8) as usize;
                (0..len).map(|_| b"_0123456789ab"[rng.below(13) as usize]).collect()
            }
            3 => b"icon_".to_vec(),
            _ => {
                let len = rng.below(6) as usize;
                rng.bytes(len)
            }
        };
        println!("  icon_number {:?} {:?}", name, icon_number(&name));
        // A label of a few keys.
        let key_count = 1 + rng.below(4);
        let mut keys: Vec<&str> = Vec::new();
        for _ in 0..key_count {
            let key = random_key(&mut rng);
            if let Some(text) = key_label(key) {
                keys.push(text);
            }
        }
        let glyphs: HashMap<char, Glyph> = keys
            .iter()
            .flat_map(|key| key.chars())
            .filter_map(|c| Some((c, glyph_for(gseed, c, absent)?)))
            .collect();
        println!("  label {:?} {}", keys, twips(&label(&keys, &glyphs)));
        // A movie.
        let (icons, bytes) = icon_movie_case(&mut rng);
        println!("  movie {} icons {} hash {:016x}", bytes.len(), icons.len(), fnv(&bytes));
        let glyph = |c: char| glyph_for(gseed, c, absent);
        println!("  key_caps {}", result_text(key_caps(&bytes, &glyph)));
        println!("  playstation {}", result_text(playstation::playstation(&bytes, &glyph)));
        // The movie cut short or damaged.
        if rng.below(4) == 0 && !bytes.is_empty() {
            let mut damaged = bytes.clone();
            let at = rng.below(damaged.len() as u64) as usize;
            damaged[at] ^= 1 << rng.below(8);
            println!("  damaged key_caps {}", result_text(key_caps(&damaged, &glyph)));
            println!("  damaged playstation {}", result_text(playstation::playstation(&damaged, &glyph)));
        }
    }
}

pub fn run_font(seed: u64, count: u64) {
    font::dump::run(seed, count);
}

pub fn run_hook(seed: u64, count: u64) {
    hook::dump::run(seed, count);
}
