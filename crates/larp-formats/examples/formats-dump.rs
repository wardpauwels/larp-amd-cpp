//! Prints what larp-formats makes of generated inputs, one line per case, so
//! the output can be compared byte for byte with the C++ port's
//! `cpp/tools/formats-dump.cpp`, which draws the same cases from the same
//! generator.
//!
//! `formats-dump MODE SEED COUNT` with MODE `texture`, `bcpack`,
//! `bcpack-tables`, `gfx` or `xma`; `formats-dump gfx-file [SEED COUNT] FILE...`
//! and `formats-dump xma-file CHANNELS RATE [SEED COUNT] FILE...` read real
//! files (and damaged copies of them when SEED and COUNT are given).

use std::fmt::Write as _;
use std::io::Write as _;

use larp_formats::{bcpack, gfx, texture, xma};

/// xorshift64*, the same sequence as the C++ tool.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(2685821657736338717)
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
    fn bytes(&mut self, len: usize, density: u64) -> Vec<u8> {
        (0..len)
            .map(|_| {
                let v = self.next() as u8;
                match density {
                    0 => v,
                    1 => v & self.next() as u8,
                    2 => {
                        if self.below(16) == 0 {
                            v
                        } else {
                            0
                        }
                    }
                    _ => v | self.next() as u8,
                }
            })
            .collect()
    }
}

fn fnv1a(bytes: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &c in bytes {
        h = (h ^ u64::from(c)).wrapping_mul(0x100000001b3);
    }
    h
}

fn hash_i16(v: &[i16]) -> u64 {
    let bytes: Vec<u8> = v.iter().flat_map(|s| s.to_le_bytes()).collect();
    fnv1a(&bytes)
}

/// A copy with a few bytes changed and sometimes cut short.
fn damage(original: &[u8], rng: &mut Rng) -> Vec<u8> {
    let mut d = original.to_vec();
    if d.is_empty() {
        return d;
    }
    let changes = 1 + rng.below(8);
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
    if rng.below(10) == 0 {
        let n = rng.below(d.len() as u64) as usize;
        d.truncate(n);
    }
    d
}

// Texture.

fn tex_error(e: texture::Error) -> &'static str {
    match e {
        texture::Error::Invalid => "Invalid",
        texture::Error::Unsupported => "Unsupported",
        texture::Error::TooSmall => "TooSmall",
    }
}

fn dimension(rng: &mut Rng) -> texture::Dimension {
    match rng.below(3) {
        0 => texture::Dimension::Tex1d,
        1 => texture::Dimension::Tex2d,
        _ => texture::Dimension::Tex3d,
    }
}

fn dim_name(d: texture::Dimension) -> u32 {
    match d {
        texture::Dimension::Tex1d => 1,
        texture::Dimension::Tex2d => 2,
        texture::Dimension::Tex3d => 3,
    }
}

const SWIZZLES: [u32; 16] = [0, 1, 2, 5, 6, 9, 10, 17, 18, 21, 22, 23, 24, 25, 26, 27];

fn swizzle(rng: &mut Rng) -> texture::Swizzle {
    if rng.below(10) == 0 {
        texture::Swizzle(rng.below(32) as u32)
    } else {
        texture::Swizzle(SWIZZLES[rng.below(16) as usize])
    }
}

fn side(rng: &mut Rng) -> u32 {
    match rng.below(10) {
        0 => 0,
        1 => 1 + rng.below(2048) as u32,
        2 => 1 + rng.below(5) as u32,
        _ => 1 + rng.below(130) as u32,
    }
}

fn layout_text(out: &mut String, l: &texture::Layout) {
    let _ = write!(
        out,
        " block {:?} thick {} slices {} slice_size {} size {} align {} tail {} addr {}",
        l.block,
        l.thick,
        l.slices,
        l.slice_size,
        l.size,
        l.alignment,
        l.first_tail_mip,
        l.addressable()
    );
    for (k, m) in l.mips.iter().enumerate() {
        let _ = write!(
            out,
            " [{} {}x{}x{} p{} r{} dp{} @{}",
            k, m.width, m.height, m.depth, m.pitch, m.rows, m.depth_pitch, m.offset
        );
        if let Some(t) = m.tail {
            let _ = write!(out, " t{},{},{}", t.offset, t.x, t.y);
        }
        let _ = write!(
            out,
            " sd{} bf{}]",
            l.subresource_depth(k as u32),
            l.bytes_from(k as u32)
        );
    }
}

fn texture_mode(rng: &mut Rng, count: u64, out: &mut impl std::io::Write) {
    let mut line = String::new();
    for dxgi in 0..131 {
        match texture::format(dxgi) {
            Some(f) => {
                let _ = write!(line, " {dxgi}:{},{},{}", f.bytes, f.block, f.stencil);
            }
            None => {
                let _ = write!(line, " {dxgi}:-");
            }
        }
    }
    let _ = writeln!(out, "formats{line}");
    for i in 0..count {
        let dimension = dimension(rng);
        let desc = texture::Desc {
            dimension,
            width: side(rng),
            height: side(rng),
            depth: if rng.below(12) == 0 {
                0
            } else if dimension == texture::Dimension::Tex3d {
                1 + rng.below(40) as u32
            } else {
                1 + rng.below(6) as u32
            },
            mips: if rng.below(4) == 0 {
                rng.below(13) as u32
            } else {
                1 + rng.below(4) as u32
            },
            element_bytes: [1, 2, 4, 8, 16, 1, 4, 8, 3, 0][rng.below(10) as usize],
            block: if rng.below(4) == 0 { 4 } else { 1 },
            samples: [1, 1, 1, 1, 1, 1, 1, 2, 4, 0][rng.below(10) as usize],
            swizzle: swizzle(rng),
        };
        let mut line = format!(
            "T{i} d{} {}x{}x{} m{} e{} b{} s{} sw{} ->",
            dim_name(desc.dimension),
            desc.width,
            desc.height,
            desc.depth,
            desc.mips,
            desc.element_bytes,
            desc.block,
            desc.samples,
            desc.swizzle.0
        );
        let layout = match texture::Layout::new(&desc) {
            Ok(l) => l,
            Err(e) => {
                let _ = writeln!(out, "{line} err {}", tex_error(e));
                continue;
            }
        };
        layout_text(&mut line, &layout);
        let _ = writeln!(out, "{line}");
        // Offsets of a few elements of each mip, some past its edges.
        let mut line = format!("T{i} offsets");
        for mip in 0..=layout.mips.len() as u32 {
            for _ in 0..3 {
                let (x, y, z) = (
                    rng.below(1 + 2 * u64::from(desc.width.max(1))) as u32,
                    rng.below(1 + 2 * u64::from(desc.height.max(1))) as u32,
                    rng.below(1 + 2 * u64::from(desc.depth.max(1))) as u32,
                );
                match layout.offset(mip, x, y, z) {
                    Ok(v) => {
                        let _ = write!(line, " {v}");
                    }
                    Err(e) => {
                        let _ = write!(line, " {}", tex_error(e));
                    }
                }
            }
        }
        let _ = writeln!(out, "{line}");
        if layout.size > 8 << 20 {
            continue;
        }
        let density = rng.below(4);
        let tiled = rng.bytes(layout.size as usize, density);
        let eb = desc.element_bytes as usize;
        for mip in 0..=layout.mips.len() {
            let (w, h) = layout
                .mips
                .get(mip)
                .map_or((1, 1), |m| (m.width as usize, m.height as usize));
            let depth = layout.subresource_depth(mip as u32) as usize;
            let mut slices = vec![0u32];
            if desc.dimension != texture::Dimension::Tex3d {
                slices.push(desc.depth.saturating_sub(1));
                slices.push(desc.depth);
            }
            for slice in slices {
                let row = w * eb;
                let row_pitch = row + rng.below(4) as usize * eb.max(1);
                let depth_pitch = if depth <= 1 && rng.below(2) == 0 {
                    0
                } else {
                    row_pitch * h + rng.below(3) as usize
                };
                let mut need =
                    depth.saturating_sub(1) * depth_pitch + (h.max(1) - 1) * row_pitch + row;
                if rng.below(8) == 0 {
                    need = need.saturating_sub(1);
                }
                if need > 8 << 20 {
                    let _ = writeln!(out, "T{i} m{mip} s{slice} big");
                    continue;
                }
                let mut linear = vec![0xccu8; need];
                let d = layout.detile(
                    &tiled,
                    mip as u32,
                    slice,
                    &mut linear,
                    row_pitch,
                    depth_pitch,
                );
                let mut back = tiled.clone();
                let t = layout.tile(
                    &mut back,
                    mip as u32,
                    slice,
                    &linear,
                    row_pitch,
                    depth_pitch,
                );
                // A tiled buffer one byte short.
                let short = layout.detile(
                    &tiled[..tiled.len().saturating_sub(1)],
                    mip as u32,
                    slice,
                    &mut linear.clone(),
                    row_pitch,
                    depth_pitch,
                );
                let r = |r: Result<(), texture::Error>| r.map_or_else(tex_error, |()| "ok");
                let _ = writeln!(
                    out,
                    "T{i} m{mip} s{slice} rp{row_pitch} dp{depth_pitch} n{need} detile {} {:016x} tile {} {:016x} short {}",
                    r(d),
                    fnv1a(&linear),
                    r(t),
                    fnv1a(&back),
                    r(short)
                );
            }
        }
    }
    for i in 0..count {
        let dimension = dimension(rng);
        let desc = texture::TextureDesc {
            dimension,
            width: side(rng),
            height: side(rng),
            depth_or_array: 1 + rng.below(8) as u32,
            mips: rng.below(14) as u32,
            format: rng.below(131) as u32,
            samples: [1, 1, 1, 2, 4, 0][rng.below(6) as usize],
            swizzle: swizzle(rng),
        };
        let mut line = format!(
            "X{i} d{} {}x{}x{} m{} f{} s{} sw{} ->",
            dim_name(desc.dimension),
            desc.width,
            desc.height,
            desc.depth_or_array,
            desc.mips,
            desc.format,
            desc.samples,
            desc.swizzle.0
        );
        match texture::Texture::new(&desc) {
            Ok(t) => {
                let _ = write!(line, " size {} align {}", t.size, t.alignment);
                for p in &t.planes {
                    let _ = write!(line, " | @{} st{}", p.offset, p.stencil);
                    layout_text(&mut line, &p.layout);
                }
            }
            Err(e) => {
                let _ = write!(line, " err {}", tex_error(e));
            }
        }
        let _ = writeln!(out, "{line}");
    }
}

// BCPack.

fn bc_case(
    rng: &mut Rng,
    tables: &bcpack::Tables,
    tag: &str,
    i: u64,
    out: &mut impl std::io::Write,
) {
    let bc = [1u8, 3, 4, 5, 6, 7, 1, 7, 6, 2, 0][rng.below(11) as usize];
    let block = if bc == 1 || bc == 4 { 8 } else { 16 };
    let blocks = 1 + rng.below(64) as usize;
    let dst_len = match rng.below(40) {
        0 => 0,
        1 => blocks * block + 1,
        _ => blocks * block,
    };
    let src_len = rng.below(blocks as u64 * 40 + 64) as usize;
    let density = rng.below(4);
    let src = rng.bytes(src_len, density);
    let mut dst = vec![0u8; dst_len];
    let r = bcpack::decode(bc, &src, &mut dst, tables);
    let _ = writeln!(
        out,
        "{tag}{i} bc{bc} n{dst_len} src{src_len}/{density} {} {:016x}",
        r.map_or_else(|e| e.to_string(), |()| "ok".to_string()),
        fnv1a(&dst)
    );
}

fn bcpack_mode(rng: &mut Rng, count: u64, out: &mut impl std::io::Write) {
    let builtin = bcpack::Tables::parse_with(bcpack::IDENTITY[1], false).unwrap();
    let old = bcpack::Tables::parse_with(bcpack::IDENTITY[1], true).unwrap();
    for i in 0..count {
        let tables = if rng.below(8) == 0 { &old } else { &builtin };
        bc_case(rng, tables, "B", i, out);
    }
}

fn bcpack_tables_mode(rng: &mut Rng, count: u64, out: &mut impl std::io::Write) {
    for i in 0..count {
        let mut bytes = bcpack::IDENTITY[1].to_vec();
        for _ in 0..1 + rng.below(4) {
            let at = rng.below(bytes.len() as u64) as usize;
            bytes[at] = rng.next() as u8;
        }
        if rng.below(20) == 0 {
            let n = rng.below(bytes.len() as u64) as usize;
            bytes.truncate(n);
        }
        let old = rng.below(4) == 0;
        match bcpack::Tables::parse_with(&bytes, old) {
            Ok(t) => {
                let _ = writeln!(out, "P{i} ok");
                for k in 0..4 {
                    bc_case(rng, &t, &format!("P{i}."), k, out);
                }
            }
            Err(e) => {
                let _ = writeln!(out, "P{i} {e}");
            }
        }
    }
}

// GFx.

fn tag(code: u16, body: &[u8], long: bool) -> Vec<u8> {
    let mut bytes = Vec::new();
    if long || body.len() >= 0x3f {
        bytes.extend(((code << 6) | 0x3f).to_le_bytes());
        bytes.extend((body.len() as u32).to_le_bytes());
    } else {
        bytes.extend(((code << 6) | body.len() as u16).to_le_bytes());
    }
    bytes.extend(body);
    bytes
}

fn point(rng: &mut Rng, wide: bool) -> gfx::Point {
    let span = if wide { 1 << 20 } else { 2000 };
    let mut v = || {
        if rng.below(60) == 0 {
            [i32::MIN, i32::MAX, -1, 0][rng.below(4) as usize]
        } else {
            rng.below(2 * span + 1) as i32 - span as i32
        }
    };
    gfx::Point { x: v(), y: v() }
}

fn contours(rng: &mut Rng) -> Vec<gfx::Contour> {
    let wide = rng.below(6) == 0;
    (0..rng.below(4))
        .map(|_| {
            let start = point(rng, wide);
            let mut edges: Vec<gfx::Edge> = (0..rng.below(6))
                .map(|_| {
                    if rng.below(3) == 0 {
                        gfx::Edge::Curve {
                            control: point(rng, wide),
                            to: point(rng, wide),
                        }
                    } else {
                        let to = if rng.below(8) == 0 {
                            start
                        } else {
                            point(rng, wide)
                        };
                        gfx::Edge::Line(to)
                    }
                })
                .collect();
            if rng.below(10) != 0 {
                edges.push(gfx::Edge::Line(start));
            }
            gfx::Contour { start, edges }
        })
        .collect()
}

fn placement_tag(rng: &mut Rng) -> Vec<u8> {
    let depth = (rng.below(6) as u16).to_le_bytes();
    let ch = (rng.below(40) as u16).to_le_bytes();
    let long = rng.below(4) == 0;
    match rng.below(9) {
        0 => tag(1, &[], long),
        1 => tag(4, &[ch[0], ch[1], depth[0], depth[1], 0], long),
        2 => tag(5, &[ch[0], ch[1], depth[0], depth[1]], long),
        3 => tag(28, &depth, long),
        4 => tag(70, &[0, 0, depth[0], depth[1]], long),
        5 => tag(
            26,
            &[rng.next() as u8, depth[0], depth[1], ch[0], ch[1]],
            long,
        ),
        6 => {
            let n = rng.below(6) as usize;
            let body = rng.bytes(n, 0);
            tag(26, &body, long)
        }
        7 => tag(
            26,
            &[
                [0b10, 0b11, 0x42, 0b01][rng.below(4) as usize],
                depth[0],
                depth[1],
                ch[0],
                ch[1],
            ],
            long,
        ),
        _ => {
            let n = rng.below(10) as usize;
            let body = rng.bytes(n, 0);
            tag(rng.below(80) as u16, &body, long)
        }
    }
}

fn movie(rng: &mut Rng, shapes: &mut Vec<u16>) -> Vec<u8> {
    let mut tags = Vec::new();
    for _ in 0..rng.below(14) {
        match rng.below(8) {
            0 | 1 => {
                let id = rng.below(12) as u16;
                shapes.push(id);
                // A placeholder of some bytes; written shapes replace them.
                let n = rng.below(24) as usize;
                let density = rng.below(4);
                let mut body = id.to_le_bytes().to_vec();
                body.extend(rng.bytes(n, density));
                tags.push(tag(32, &body, rng.below(3) == 0));
            }
            2 => {
                let mut body = (rng.below(40) as u16).to_le_bytes().to_vec();
                body.extend((rng.below(5) as u16).to_le_bytes());
                for _ in 0..rng.below(8) {
                    body.extend(placement_tag(rng));
                }
                if rng.below(4) != 0 {
                    body.extend(tag(0, &[], false));
                }
                tags.push(tag(39, &body, rng.below(3) == 0));
            }
            3 => {
                let n = rng.below(4);
                let mut body = (n as u16).to_le_bytes().to_vec();
                for k in 0..n {
                    body.extend((rng.below(40) as u16).to_le_bytes());
                    body.extend(format!("class{k}.{}", rng.below(1000)).as_bytes());
                    body.push(0);
                }
                if rng.below(5) == 0 {
                    body.pop();
                }
                tags.push(tag(76, &body, false));
            }
            4 => tags.push(tag([7, 34][rng.below(2) as usize], &[1, 0, 0, 0], false)),
            _ => tags.push(placement_tag(rng)),
        }
    }
    if rng.below(6) != 0 {
        tags.push(tag(0, &[], false));
    }
    let field_bits = [0u8, 5, 11, 15, 31][rng.below(5) as usize];
    let rect_bytes = (5 + 4 * usize::from(field_bits)).div_ceil(8);
    let mut bytes = b"GFX\x0a\0\0\0\0".to_vec();
    bytes.push(field_bits << 3);
    bytes.extend(rng.bytes(rect_bytes - 1, 0));
    bytes.extend([0, 30, 1, 0]);
    bytes.extend(tags.concat());
    let len = (bytes.len() as u32).to_le_bytes();
    bytes[4..8].copy_from_slice(&len);
    bytes
}

fn change_text(c: gfx::Change) -> String {
    match c {
        gfx::Change::Place(v) => format!("P{v}"),
        gfx::Change::Mask(v) => format!("K{v}"),
        gfx::Change::Replace(v) => format!("R{v}"),
        gfx::Change::Modify => "mod".into(),
        gfx::Change::Remove => "rm".into(),
        gfx::Change::Unread => "un".into(),
    }
}

fn placements_text(out: &mut String, p: &[gfx::Placement]) {
    for p in p {
        let _ = write!(out, " {}:{}:{}", p.frame, p.depth.0, change_text(p.change));
    }
}

fn look_text(look: Option<gfx::ShapeLook>) -> String {
    match look {
        None => "-".into(),
        Some(l) => {
            let rgba = l.rgba.map_or("none".to_string(), |c| format!("{c:?}"));
            format!("{},{}..{},{} {rgba}", l.low.x, l.low.y, l.high.x, l.high.y)
        }
    }
}

fn movie_text(bytes: &[u8], rng: &mut Rng) -> String {
    let mut out = String::new();
    let header: Option<&[u8; 8]> = bytes.first_chunk();
    let _ = write!(
        out,
        "names {}",
        header.is_some_and(|h| gfx::names_movie(h, bytes.len()))
    );
    let Some(m) = gfx::Movie::parse(bytes) else {
        out.push_str(" parse -");
        return out;
    };
    let mut counts: Vec<(u16, usize)> = m.shape_counts().iter().map(|(&k, &v)| (k, v)).collect();
    counts.sort();
    let _ = write!(out, " buttons {} counts {counts:?}", m.defines_buttons());
    for &(id, _) in &counts {
        let _ = write!(out, " look{id} {}", look_text(m.shape_look(id)));
    }
    let _ = write!(
        out,
        " look? {}",
        look_text(m.shape_look(rng.below(20) as u16))
    );
    match m.timeline() {
        Some(t) => {
            out.push_str(" timeline");
            placements_text(&mut out, &t);
        }
        None => out.push_str(" timeline -"),
    }
    match m.sprites() {
        Some(s) => {
            for s in s {
                let _ = write!(out, " sprite{}", s.id);
                placements_text(&mut out, &s.placements);
            }
        }
        None => out.push_str(" sprites -"),
    }
    match m.classes() {
        Some(c) => {
            for (id, name) in c {
                let _ = write!(out, " class{id}={:016x}/{}", fnv1a(name), name.len());
            }
        }
        None => out.push_str(" classes -"),
    }
    // Replace some shapes with new bodies.
    let mut bodies = Vec::new();
    for _ in 0..rng.below(4) {
        let id = if !counts.is_empty() && rng.below(4) != 0 {
            counts[rng.below(counts.len() as u64) as usize].0
        } else {
            rng.below(12) as u16
        };
        let rgba = [rng.next() as u8, 7, 8, 9];
        match gfx::shape(id, rgba, &contours(rng)) {
            Some(b) => bodies.push(b),
            None => out.push_str(" shape -"),
        }
    }
    match m.replace_shapes(&bodies) {
        Some(r) => {
            let _ = write!(out, " replaced {} {:016x}", r.len(), fnv1a(&r));
            // The replaced shapes read back.
            if let Some(again) = gfx::Movie::parse(&r) {
                let mut ids: Vec<u16> = again.shape_counts().keys().copied().collect();
                ids.sort();
                for id in ids {
                    let _ = write!(out, " back{id} {}", look_text(again.shape_look(id)));
                }
            }
        }
        None => out.push_str(" replaced -"),
    }
    out
}

fn gfx_mode(rng: &mut Rng, count: u64, out: &mut impl std::io::Write) {
    for i in 0..count {
        let mut shapes = Vec::new();
        let mut bytes = movie(rng, &mut shapes);
        if rng.below(3) == 0 {
            bytes = damage(&bytes, rng);
        }
        let text = movie_text(&bytes, rng);
        let _ = writeln!(out, "G{i} {} {:016x} {text}", bytes.len(), fnv1a(&bytes));
    }
}

fn gfx_file_mode(rng: &mut Rng, count: u64, files: &[String], out: &mut impl std::io::Write) {
    for path in files {
        let original = std::fs::read(path).unwrap_or_default();
        let text = movie_text(&original, rng);
        let _ = writeln!(out, "{path} {:016x}", fnv1a(text.as_bytes()));
        let _ = writeln!(out, "  {text}");
        for n in 0..count {
            let copy = damage(&original, rng);
            let text = movie_text(&copy, rng);
            let _ = writeln!(
                out,
                "{path} {n} {:016x} {:016x}",
                fnv1a(&copy),
                fnv1a(text.as_bytes())
            );
        }
    }
}

// XMA.

const PACKET_BITS: usize = xma::PACKET_BYTES * 8;

fn set_bits(data: &mut [u8], pos: usize, n: u32, value: u32) {
    for i in 0..n as usize {
        let at = (pos + i) / 8;
        if at >= data.len() {
            return;
        }
        let bit = 7 - (pos + i) % 8;
        if value >> (n as usize - 1 - i) & 1 == 1 {
            data[at] |= 1 << bit;
        } else {
            data[at] &= !(1 << bit);
        }
    }
}

fn frame_text(f: &xma::Frame) -> String {
    format!(
        "{}@{}->{} {:016x}",
        f.bits,
        f.start,
        f.next.map_or("-".to_string(), |n| n.to_string()),
        fnv1a(&f.data)
    )
}

/// Walks the frames from the first packet and decodes them.
fn walk(data: &[u8], channels: usize, rate: u32, line: &mut String) -> Option<xma::Decoder> {
    let first = xma::packet(data, 0)?;
    let mut decoder = xma::Decoder::new(channels, rate);
    let mut at = Some(32 + first.first_frame_bit as usize);
    let mut pcm = Vec::new();
    let (mut frames, mut errors) = (0, 0);
    let mut errs = String::new();
    while let Some(frame) = at.and_then(|bit| xma::read_frame(data, bit)) {
        if frames >= 400 {
            break;
        }
        let r = decoder.decode(&frame.data, frame.bits, &mut pcm);
        if let Err(e) = r {
            errors += 1;
            let _ = write!(errs, " {frames}:{}", e.0);
        }
        frames += 1;
        at = frame.next;
    }
    let _ = write!(
        line,
        " ch{} frames {frames} errors {errors} pcm {} {:016x}{errs}",
        decoder.channels(),
        pcm.len(),
        hash_i16(&pcm)
    );
    Some(decoder)
}

fn carry_text(decoder: &mut xma::Decoder, line: &mut String) {
    let carry = decoder.carry();
    let mut other = xma::Decoder::new(decoder.channels(), 48_000);
    let resumed = other.resume(&carry);
    let (mut a, mut b) = (Vec::new(), Vec::new());
    decoder.flush(&mut a);
    other.flush(&mut b);
    let _ = write!(
        line,
        " carry {:?} {:016x} resume {resumed} flush {:016x} {:016x}",
        carry.block_len,
        hash_i16(&carry.samples),
        hash_i16(&a),
        hash_i16(&b)
    );
}

fn xma_mode(rng: &mut Rng, count: u64, out: &mut impl std::io::Write) {
    for i in 0..count {
        // Packets with plausible headers and chained frame lengths.
        let packets = 1 + rng.below(6) as usize;
        let density = rng.below(4);
        let mut data = rng.bytes(packets * xma::PACKET_BYTES, density);
        let mut first = 0;
        for p in 0..packets {
            let frames = rng.below(4) as u32;
            let ffb = if rng.below(8) == 0 {
                0x7fff
            } else {
                rng.below(600) as u32
            };
            let skip = if rng.below(8) == 0 {
                rng.below(2) as u32
            } else {
                0
            };
            let h = frames << 26 | ffb << 11 | (rng.below(8) as u32) << 8 | skip;
            data[p * xma::PACKET_BYTES..][..4].copy_from_slice(&h.to_be_bytes());
            if p == 0 {
                first = ffb as usize;
            }
        }
        let mut pos = 32 + first;
        for _ in 0..rng.below(8) {
            let len = 16 + rng.below(3000) as usize;
            set_bits(&mut data, pos, 15, len as u32);
            pos += len;
        }
        let channels = 1 + rng.below(2) as usize;
        let rate = [24_000, 32_000, 44_100, 48_000, 22_050][rng.below(5) as usize];
        let mut line = format!("A{i} p{packets} d{density}");
        for p in 0..=packets {
            match xma::packet(&data, p) {
                Some(h) => {
                    let _ = write!(line, " {}/{}/{}", h.frames, h.first_frame_bit, h.skip);
                }
                None => line.push_str(" -"),
            }
        }
        if let Some(mut decoder) = walk(&data, channels, rate, &mut line) {
            carry_text(&mut decoder, &mut line);
        }
        for _ in 0..6 {
            let start = rng.below((packets * PACKET_BITS) as u64) as usize;
            match xma::read_frame(&data, start) {
                Some(f) => {
                    let _ = write!(line, " rf {}", frame_text(&f));
                }
                None => {
                    let _ = write!(line, " rf{start} -");
                }
            }
        }
        let _ = writeln!(out, "{line}");
        // A raw frame straight into a decoder.
        let len = 1 + rng.below(700) as usize;
        let density = rng.below(4);
        let mut frame = rng.bytes(len, density);
        let bits = match rng.below(4) {
            0 => rng.below(70_000) as usize,
            _ => len * 8 - rng.below(8) as usize,
        };
        set_bits(&mut frame, 0, 15, bits as u32 & 0x7fff);
        if rng.below(2) == 0 {
            // A well-formed start: fixed tiling of one 512-sample subframe,
            // no trim, fill or reserved bits, coefficients sent.
            set_bits(&mut frame, 15, 2, 0b10);
            if channels == 1 {
                set_bits(&mut frame, 25, 3, 0);
                set_bits(&mut frame, 28, 1, 1);
            } else {
                set_bits(&mut frame, 17, 1, 0);
                set_bits(&mut frame, 26, 3, 0);
                set_bits(&mut frame, 29, 3, 0b001);
                set_bits(&mut frame, 32, 2, 0b11);
            }
        }
        let mut decoder = xma::Decoder::new(channels, rate);
        let mut pcm = Vec::new();
        let mut line = format!("F{i} n{len} b{bits}");
        for _ in 0..3 {
            let r = decoder.decode(&frame, bits, &mut pcm);
            let _ = write!(
                line,
                " {}",
                r.map_or_else(|e| e.to_string(), |()| "ok".to_string())
            );
        }
        let _ = write!(line, " {:016x}", hash_i16(&pcm));
        carry_text(&mut decoder, &mut line);
        let _ = writeln!(out, "{line}");
    }
}

fn xma_file_mode(
    rng: &mut Rng,
    count: u64,
    channels: usize,
    rate: u32,
    files: &[String],
    out: &mut impl std::io::Write,
) {
    for path in files {
        let original = std::fs::read(path).unwrap_or_default();
        let mut line = path.clone();
        if let Some(mut d) = walk(&original, channels, rate, &mut line) {
            carry_text(&mut d, &mut line);
        }
        let _ = writeln!(out, "{line}");
        for n in 0..count {
            let copy = damage(&original, rng);
            let mut line = format!("{path} {n} {:016x}", fnv1a(&copy));
            if let Some(mut d) = walk(&copy, channels, rate, &mut line) {
                carry_text(&mut d, &mut line);
            }
            let _ = writeln!(out, "{line}");
        }
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let stdout = std::io::stdout();
    let mut out = std::io::BufWriter::new(stdout.lock());
    let num = |s: Option<&String>| s.and_then(|s| s.parse::<u64>().ok());
    let mode = args.first().map(String::as_str).unwrap_or("");
    match mode {
        "gfx-file" | "xma-file" => {
            let mut rest = &args[1..];
            let mut channels_rate = (2, 48_000);
            if mode == "xma-file" && rest.len() >= 2 {
                channels_rate = (
                    num(rest.first()).unwrap_or(2) as usize,
                    num(rest.get(1)).unwrap_or(48_000) as u32,
                );
                rest = &rest[2..];
            }
            let (mut seed, mut count) = (1, 0);
            if let (Some(s), Some(c)) = (num(rest.first()), num(rest.get(1))) {
                (seed, count) = (s | 1, c);
                rest = &rest[2..];
            }
            let mut rng = Rng(seed);
            if mode == "gfx-file" {
                gfx_file_mode(&mut rng, count, rest, &mut out);
            } else {
                xma_file_mode(
                    &mut rng,
                    count,
                    channels_rate.0,
                    channels_rate.1,
                    rest,
                    &mut out,
                );
            }
        }
        _ => {
            let (Some(seed), Some(count)) = (num(args.get(1)), num(args.get(2))) else {
                eprintln!("usage: formats-dump texture|bcpack|bcpack-tables|gfx|xma SEED COUNT");
                eprintln!("       formats-dump gfx-file [SEED COUNT] FILE...");
                eprintln!("       formats-dump xma-file CHANNELS RATE [SEED COUNT] FILE...");
                std::process::exit(2);
            };
            let mut rng = Rng(seed | 1);
            match mode {
                "texture" => texture_mode(&mut rng, count, &mut out),
                "bcpack" => bcpack_mode(&mut rng, count, &mut out),
                "bcpack-tables" => bcpack_tables_mode(&mut rng, count, &mut out),
                "gfx" => gfx_mode(&mut rng, count, &mut out),
                "xma" => xma_mode(&mut rng, count, &mut out),
                _ => {
                    eprintln!("unknown mode {mode}");
                    std::process::exit(2);
                }
            }
        }
    }
    let _ = out.flush();
}
