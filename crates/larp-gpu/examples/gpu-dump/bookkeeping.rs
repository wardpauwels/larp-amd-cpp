#![allow(dead_code)]

use std::collections::BTreeSet;
use std::sync::atomic::{AtomicU32, AtomicUsize, Ordering::*};
use std::sync::{Mutex, RwLock};

mod larp_tracy {
    macro_rules! zone_fine { ($name:literal) => { () }; }
    pub(crate) use zone_fine;
}

mod tracing {
    macro_rules! no_warning { ($($tokens:tt)*) => { () }; }
    pub(crate) use no_warning as warn;
}

const PAGE: usize = 64 << 10;
const MAX_ORDER: usize = 20;

// @descriptor-give@
// @region-ranges@
// @heap-ranges@
// @pager@
// @barriers@
// @sparse@

struct HostHeap {
    sampler: bool,
    dynamic: u32,
    dynamic_base: u32,
    next: Mutex<(u32, Vec<bool>)>,
    free: AtomicU32,
    too_long: AtomicU32,
}

impl HostHeap {
    // @descriptor-take@

    fn put(&self, first: u32, count: u32) {
        let _ = give_back::<()>(&self.next, &[], self.dynamic_base, self.dynamic,
            first - self.dynamic_base, count, |given| {
                self.free.fetch_add(given, Relaxed);
                self.too_long.store(u32::MAX, Relaxed);
            });
    }
}

fn next(state: &mut u32, bound: u32) -> u32 {
    *state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
    (*state >> 8) % bound
}

fn print_ranges(label: &str, ranges: &[(usize, usize)]) {
    print!("{label}");
    for (from, to) in ranges {
        print!(" {from}-{to}");
    }
    println!();
}

fn main() {
    let mut random = 424242;
    let slots = HostHeap { sampler: false, dynamic: 48, dynamic_base: 700,
        next: Mutex::new((0, vec![false; 48])), free: AtomicU32::new(48), too_long: AtomicU32::new(u32::MAX) };
    let regions = RangeSet::<8>::new();
    let mut buddy = Buddy::new(257);
    let mut blocks = Vec::new();

    for _ in 0..2048 {
        if next(&mut random, 2) == 0 {
            let count = next(&mut random, 15);
            println!("take {count} {}", slots.dynamic(count).unwrap_or(u32::MAX));
        } else {
            let first = 700 + next(&mut random, 50);
            let count = next(&mut random, 10);
            slots.put(first, count);
            println!("release {first} {count}");
        }

        let address = next(&mut random, 128) as usize;
        let length = next(&mut random, 32) as usize;
        if next(&mut random, 4) == 0 {
            println!("region add {}", u8::from(regions.add(address, length)));
        } else {
            println!("region query {} {}", u8::from(regions.contains(address, length)),
                u8::from(regions.meets(address, length)));
        }
        print_ranges("parts", &regions.parts(address, address + length));

        let order = next(&mut random, 9) as usize;
        if next(&mut random, 2) == 0 && !blocks.is_empty() {
            let index = next(&mut random, blocks.len() as u32) as usize;
            let (page, order) = blocks.swap_remove(index);
            buddy.give(page, order);
            println!("give {page} {order}");
        } else {
            let page = buddy.take(order);
            if let Some(page) = page { blocks.push((page, order)); }
            println!("block {order} {}", page.unwrap_or(u32::MAX));
        }
        let bytes = u64::from(next(&mut random, 1 << 20));
        let mask = next(&mut random, 65536) as u16;
        let count = slots_for(bytes);
        println!("small {count} {} {}", order_for(bytes), first_fit(mask, count).unwrap_or(u32::MAX));

        let from = next(&mut random, 100) as usize;
        let length = next(&mut random, 100) as usize;
        let mut own = Vec::new();
        for _ in 0..6 {
            let start = next(&mut random, 100) as usize;
            let end = start + next(&mut random, 20) as usize;
            own.push((start, end));
        }
        let start = from.max(10);
        let end = (from + length).min(80);
        let uploads = if start < end { outside(start, end, &cards_own(&own)) } else { Vec::new() };
        print_ranges("uploads", &uploads);

        let layout = next(&mut random, 32);
        let access = match next(&mut random, 4) { 0 => 0x80, 1 => 0x800, 2 => 0x400, _ => 0x8000_0000 };
        let sync = match next(&mut random, 3) { 0 => 0, 1 => 1, _ => 0x80 };
        let depth = next(&mut random, 2) == 0;
        let (adjusted, access2, sync2) = side(layout, access, sync, depth);
        println!("side {adjusted} {access2} {sync2} {} {}", made_in(layout, depth), u8::from(holds(layout, access)));
        let state = next(&mut random, 0x1ff_ffff);
        let mip = next(&mut random, 5);
        let subresource = next(&mut random, 30);
        let entries = [([u32::MAX, 0, 0, 0, 0, 0], 6), ([mip, 2, 1, 2, 0, 2], layout)];
        let resolved = resolve_subresource_layout([4, 3, 2], 0, entries, subresource).unwrap_or(u32::MAX);
        println!("layout {} {resolved}", state_layout(state));
    }

    const TILE: u64 = 64 << 10;
    for chunk in [0, TILE, 3 * TILE] {
        for bytes in [0, 1, TILE, TILE + 1, u64::MAX - 1, u64::MAX] {
            println!("width {chunk} {bytes} {}", round_up_to_chunk(bytes, chunk).unwrap_or(u64::MAX));
        }
    }
    for _ in 0..2048 {
        let chunk = u64::from(next(&mut random, 4)) * TILE;
        let width = u64::from(next(&mut random, 8)) * TILE;
        let at = u64::from(next(&mut random, 10)) * (TILE / 2);
        let length = if next(&mut random, 2) == 0 { u64::MAX } else { u64::from(next(&mut random, 1 << 20)) };
        let (first, last) = span_chunks(width, chunk, at, length).unwrap_or((u32::MAX, u32::MAX));
        println!("span {first} {last}");
    }

    for state in [0x1000, 0x2000, 0xffff_ffff, 0x400_0040, 0x100_0000] {
        println!("legacy {state} {}", state_layout(state));
    }
    for physical_gib in [0, 4, 8, 10, 16] {
        for process_gib in [0, 6, 12] {
            println!("budget {}", auto_stream_budget(0, process_gib << 30, physical_gib << 30));
        }
    }
}
