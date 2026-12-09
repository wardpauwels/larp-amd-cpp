// The dump of `hook`, a child module of the copy of src/prompts/hook.rs: the
// title is a pair of fake functions that answer with the text the test sets.
// The C++ twin is cpp/tools/game-dump.cpp.
use std::ffi::{CStr, c_char, c_void};
use std::sync::Mutex;
use std::sync::atomic::{AtomicUsize, Ordering};

use super::*;
use crate::{Rng, fnv};

static ANSWER: Mutex<Option<Vec<u8>>> = Mutex::new(None);
static FLAG: AtomicUsize = AtomicUsize::new(0);

/// A UI runtime string holding `text`: its block is aligned, and the flag
/// bits are set.
fn block(text: &[u8]) -> UiString {
    let words = (12 + text.len() + 1).div_ceil(4);
    let words: &'static mut [u32] = Box::leak(vec![0u32; words].into_boxed_slice());
    let base = words.as_mut_ptr().cast::<u8>();
    // SAFETY: the block has 12 + len + 1 bytes of room.
    unsafe {
        std::ptr::copy_nonoverlapping(text.as_ptr(), base.add(12), text.len());
    }
    UiString(base as usize | FLAG.load(Ordering::Relaxed))
}

unsafe extern "system" fn fake_build(_this: *mut c_void, out: *mut UiString, _location: *const Location) {
    let answer = ANSWER.lock().unwrap().clone();
    let string = match answer {
        Some(text) => block(&text),
        None => UiString(0),
    };
    // SAFETY: the caller's answer string.
    unsafe { out.write(string) };
}

unsafe extern "system" fn fake_assign(out: *mut UiString, text: *const c_char) {
    // SAFETY: the hook passes a NUL-terminated string.
    let bytes = unsafe { CStr::from_ptr(text) }.to_bytes().to_vec();
    // SAFETY: the caller's answer string.
    unsafe { out.write(block(&bytes)) };
}

fn text_of(string: UiString) -> String {
    // SAFETY: a block made here.
    match unsafe { UiText::read(string) } {
        Some(text) => format!("Some({:?})", text.as_str()),
        None => "None".to_string(),
    }
}

fn parse_text(parsed: &Option<InMemory>) -> String {
    match parsed {
        Some(m) => format!("Some(InMemory {{ address: {}, len: {}, tag: {:?} }})", m.address, m.len, m.tag),
        None => "None".to_string(),
    }
}

fn random_text(rng: &mut Rng) -> String {
    let address = match rng.below(6) {
        0 => format!("{:x}", rng.next()),
        1 => format!("{:X}", rng.below(1 << 40)),
        2 => "0".to_string(),
        3 => format!("+{:x}", rng.below(1 << 20) + 1),
        4 => "zz".to_string(),
        _ => String::new(),
    };
    let len = match rng.below(8) {
        0 => rng.below(20).to_string(),
        1 => "8".to_string(),
        2 => "262144".to_string(),
        3 => "262145".to_string(),
        4 => format!("{}", rng.below(30000)),
        5 => "-5".to_string(),
        6 => "x".to_string(),
        _ => format!("+{}", rng.below(30000)),
    };
    let tag = ["a", "b:c", "", "darner:x"][rng.below(4) as usize];
    match rng.below(8) {
        0 => format!("memory:${address},{len}"),
        1 => format!("memory:{address},{len},0:{tag}"),
        2 => format!("memory:${address},{len},0,5:{tag}"),
        3 => format!("memory:${address}:{tag}"),
        _ => format!("memory:${address},{len},0:{tag}"),
    }
}

fn memory_text(bytes: &[u8], tag: &str, variant: u64) -> Vec<u8> {
    let address = bytes.as_ptr().addr();
    let len = bytes.len();
    match variant {
        0 => format!("memory:${address:016X},{},0:{tag}", len + 1).into_bytes(),
        1 => format!("memory:$0,{len},0:{tag}").into_bytes(),
        2 => format!("memory:${address:x},{len},7:{tag}").into_bytes(),
        3 => {
            let mut text = format!("memory:${address:016X},{len},0:{tag}").into_bytes();
            text.push(0xFF);
            text
        }
        4 => Vec::new(),
        5 => vec![b'x'; 600],
        6 => format!("memory:${:016X},{len},0:{tag}", address + 1).into_bytes(),
        _ => format!("memory:${address:016X},{len},0:{tag}").into_bytes(),
    }
}

fn describe(out: UiString, buffers: &[Vec<u8>]) -> String {
    // SAFETY: a block made here.
    let Some(text) = (unsafe { UiText::read(out) }) else {
        return "None".to_string();
    };
    let Some(memory) = InMemory::parse(text.as_str()) else {
        return format!("Some({:?})", text.as_str());
    };
    let store = buffers.iter().position(|b| b.as_ptr().addr() == memory.address);
    match store {
        Some(index) => format!("memory store {index} len {} tag {:?}", memory.len, memory.tag),
        None => {
            if let Some((index, start)) = buffers
                .iter()
                .enumerate()
                .map(|(i, b)| (i, b.as_ptr().addr()))
                .find(|&(i, start)| memory.address > start && memory.address < start + buffers[i].len())
            {
                return format!(
                    "memory inside {index} +{} len {} tag {:?}",
                    memory.address - start,
                    memory.len,
                    memory.tag
                );
            }
            // SAFETY: the redrawn copy is kept for good, and `memory` names its length.
            let bytes = unsafe { std::slice::from_raw_parts(memory.address as *const u8, memory.len) };
            format!("memory copy len {} hash {:016x} tag {:?}", memory.len, fnv(bytes), memory.tag)
        }
    }
}

pub fn run(seed: u64, count: u64) {
    let mut rng = Rng(seed | 1);
    for _ in 0..count.min(40) {
        let text = random_text(&mut rng);
        println!("parse {:?} {}", text, parse_text(&InMemory::parse(&text)));
    }
    // The movies of the store.
    let mut buffers: Vec<Vec<u8>> = Vec::new();
    let movies = 2 + rng.below(3);
    for _ in 0..movies {
        let (_, bytes) = super::super::dump::icon_movie_case(&mut rng);
        buffers.push(bytes);
    }
    buffers.push(rng.bytes(40));
    let mut header = b"GFX\x0b".to_vec();
    header.extend(30u32.to_le_bytes());
    header.extend(rng.bytes(22));
    buffers.push(header);
    for (index, buffer) in buffers.iter().enumerate() {
        println!("buffer {index} len {} hash {:016x}", buffer.len(), fnv(buffer));
    }
    let tags = ["a", "b", "c", "d"];
    let flag_of = |rng: &mut Rng| rng.below(4) as usize;
    // Before the hook is placed it answers nothing.
    let mut out = UiString(0);
    let location = Location { kind: 0, name: UiString(0) };
    movie_address(std::ptr::null_mut(), &mut out, &location);
    println!("before {}", out.0);
    let style = if rng.below(2) == 0 { Style::KeyCaps } else { Style::PlayStation };
    println!("style {style:?}");
    println!("set title {}", TITLE.set(Title { build_address: fake_build, assign_string: fake_assign }).is_ok());
    println!("set style {}", STYLE.set(style).is_ok());
    for step in 0..count {
        FLAG.store(flag_of(&mut rng), Ordering::Relaxed);
        let index = rng.below(buffers.len() as u64) as usize;
        let tag = tags[rng.below(tags.len() as u64) as usize];
        let variant = if rng.below(4) == 0 { rng.below(8) } else { 7 };
        let kind = match rng.below(6) {
            0 | 1 => 0,
            2 | 3 => 3,
            4 => 1,
            _ => 5,
        };
        let name = match rng.below(6) {
            0 => None,
            1 => Some(vec![0xFF, 0xFE]),
            2 => Some(Vec::new()),
            3 => Some(b"icon\0x".to_vec()),
            _ => Some(format!("movie_{}", rng.below(5)).into_bytes()),
        };
        let answer = if rng.below(10) == 0 { None } else { Some(memory_text(&buffers[index], tag, variant)) };
        let given = answer.is_some();
        *ANSWER.lock().unwrap() = answer;
        let name_string = match &name {
            Some(text) => block(text),
            None => UiString(0),
        };
        let location = Location { kind, name: name_string };
        let mut out = UiString(0);
        movie_address(std::ptr::null_mut(), &mut out, &location);
        let kept = kept();
        let counts = (kept.drawn.len(), kept.refused.len(), kept.stored.len());
        drop(kept);
        println!(
            "step {step} kind {kind} buffer {index} tag {tag} variant {variant} given {given} name {:?} -> {} kept {:?}",
            name,
            describe(out, &buffers),
            counts
        );
    }
}
