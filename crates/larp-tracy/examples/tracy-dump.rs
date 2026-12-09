//! Exercises larp-tracy for a byte-for-byte comparison with the C++ port
//! (`cpp/tools/tracy-dump.cpp`, same output):
//!
//! - `tracy-dump parse FILE`: how each line of FILE reads as an `f64` (as
//!   `LARP_TRACY_WAIT` is read).
//! - `tracy-dump run`: waits for a profiler (`LARP_TRACY_WAIT`), then makes
//!   zones, texts, values, frame marks, plots, messages, thread names and
//!   card rows, and prints what can be seen from here. What a profiler is
//!   sent is compared by `cpp/tools/tracy-catch.cpp`, a profiler of its own.
//!
//! Every name and text starts with `probe` so the catcher can tell it apart.

use std::io::Write as _;

use larp_tracy::{CardRow, Zone};

/// This thread's description, as the system has it.
fn description() -> String {
    use windows_sys::Win32::Foundation::LocalFree;
    use windows_sys::Win32::System::Threading::{GetCurrentThread, GetThreadDescription};
    let mut text = std::ptr::null_mut();
    // SAFETY: this thread; the system allocates the text, freed below.
    unsafe {
        if GetThreadDescription(GetCurrentThread(), &mut text) < 0 || text.is_null() {
            return "-".to_string();
        }
        let mut len = 0;
        while *text.add(len) != 0 {
            len += 1;
        }
        let name = String::from_utf16_lossy(std::slice::from_raw_parts(text, len));
        LocalFree(text.cast());
        name
    }
}

/// Sets this thread's description.
fn describe(name: &str) {
    use windows_sys::Win32::System::Threading::{GetCurrentThread, SetThreadDescription};
    let wide: Vec<u16> = name.encode_utf16().chain([0]).collect();
    // SAFETY: this thread, a NUL-terminated name.
    unsafe {
        SetThreadDescription(GetCurrentThread(), wide.as_ptr());
    }
}

fn parse_mode(file: &str, out: &mut String) {
    use std::fmt::Write as _;
    let text = std::fs::read_to_string(file).unwrap_or_default();
    for line in text.lines() {
        match line.parse::<f64>() {
            Ok(v) => {
                let _ = writeln!(out, "{line:?} -> {v:?} {}", v.to_bits());
            }
            Err(_) => {
                let _ = writeln!(out, "{line:?} -> err");
            }
        }
    }
}

/// Texts, the long ones cut at 255 bytes. The pieces near the end are made
/// at run time: Rust puts a literal argument into the format string when
/// compiling, which C++ does not do.
fn texts(zone: &Zone) {
    let a254 = "a".repeat(254);
    let (e, b, eb, cjk) = (
        "é".to_string(),
        "b".to_string(),
        "éb".to_string(),
        "设b".to_string(),
    );
    zone.text(format_args!("probe text {} {}", 42, "abc"));
    zone.text(format_args!(
        "probe {{x}} {} {:>6}|{:<4}|{:^5}|{:08x}|{:+}|{:#x}|{:é>4}",
        "lit", 7, "ab", "c", 255, 5, 255, 1
    ));
    zone.text(format_args!("probe {}", "a".repeat(300)));
    zone.text(format_args!("{}", a254.clone() + "é"));
    zone.text(format_args!("{}{}", a254, eb));
    zone.text(format_args!("{}{}{}", a254, e, b));
    zone.text(format_args!("{}{}", "a".repeat(253), cjk));
    zone.text(format_args!("{}xyz{}", "a".repeat(250), b));
    zone.text(format_args!("{}é{}", a254, b));
    zone.text(format_args!(""));
    zone.text(format_args!("probe 设置 😀 {}", ""));
}

fn run_mode(out: &mut String) {
    use std::fmt::Write as _;
    larp_tracy::wait_for_profiler();
    let _ = writeln!(
        out,
        "on {} connected {} fine {}",
        larp_tracy::ON,
        larp_tracy::connected(),
        larp_tracy::fine()
    );
    larp_tracy::thread_name("probe main");
    let _ = writeln!(out, "main description {:?}", description());

    {
        let zone = larp_tracy::zone!("probe static");
        let _ = writeln!(out, "static on {}", zone.on());
        zone.value(0);
        zone.value(u64::MAX);
        {
            let inner = larp_tracy::zone!("probe text", "probe made {} {}", 1, "x");
            let _ = writeln!(out, "text on {}", inner.on());
            texts(&inner);
        }
        let off = Zone::off();
        let _ = writeln!(out, "off on {}", off.on());
        off.text(format_args!("probe never"));
        off.value(1);
    }
    for pick in ["a", "b", "a"] {
        let location = match pick {
            "a" => larp_tracy::location!("probe pick a"),
            _ => larp_tracy::location!("probe pick other"),
        };
        let zone = Zone::at(location);
        let _ = writeln!(out, "pick {pick} on {}", zone.on());
    }
    {
        let fine = larp_tracy::zone_fine!("probe fine");
        let fine_text = larp_tracy::zone_fine!("probe fine text", "probe fine {}", 2);
        let fine_at = Zone::fine_at(larp_tracy::location!("probe fine at"));
        let _ = writeln!(
            out,
            "fine on {} {} {}",
            fine.on(),
            fine_text.on(),
            fine_at.on()
        );
    }
    for name in [
        "probe named é".to_string(),
        format!("probe {}", "n".repeat(300)),
        String::new(),
    ] {
        let zone = Zone::named(&name);
        zone.text(format_args!("probe in named"));
        let _ = writeln!(out, "named {} on {}", name.len(), zone.on());
    }
    larp_tracy::frame_mark();
    larp_tracy::frame_mark_named!("probe frames");
    larp_tracy::frame_mark_named!("probe frames");
    larp_tracy::frame_mark_named!("probe other frames");
    larp_tracy::frame_mark();
    larp_tracy::plot!("probe plot int", 5i32);
    larp_tracy::plot!("probe plot float", 1.5f32);
    larp_tracy::plot!("probe plot big", u64::MAX);
    larp_tracy::plot!("probe plot neg", i64::MIN);
    larp_tracy::plot!("probe plot int", -7i8);
    larp_tracy::plot!("probe plot nan", f64::NAN);
    larp_tracy::message!("probe message {}", 1);
    larp_tracy::message!("probe long {}", "m".repeat(1000));
    larp_tracy::message!("probe 设置");

    let a = std::thread::spawn(|| {
        larp_tracy::title_thread_name("probe title A");
        larp_tracy::title_thread_name("probe again A");
        let _zone = larp_tracy::zone!("probe on A");
        description()
    })
    .join()
    .unwrap_or_default();
    let b = std::thread::spawn(|| {
        describe("probe given B");
        larp_tracy::title_thread_name("probe title B");
        description()
    })
    .join()
    .unwrap_or_default();
    let c = std::thread::spawn(|| {
        larp_tracy::thread_name("probe named C");
        larp_tracy::thread_name("probe renamed C");
        let _zone = larp_tracy::zone!("probe on C");
        description()
    })
    .join()
    .unwrap_or_default();
    let _ = writeln!(out, "threads {a:?} {b:?} {c:?}");

    let mut rows: Vec<Option<CardRow>> = Vec::new();
    for i in 0..257i64 {
        rows.push(CardRow::new(
            &format!("probe card {i}"),
            1000 * i,
            1.0 + i as f32 * 0.25,
        ));
    }
    let made = rows.iter().filter(|r| r.is_some()).count();
    let _ = writeln!(out, "rows {made} last {}", rows[256].is_some());
    if let Some(row) = &rows[0] {
        row.sync(5000);
        row.begin("probe gpu a", 100);
        row.begin("probe gpu b", 110);
        row.end(120);
        row.end(130);
        row.sync(-1);
    }
    if let Some(row) = &rows[1] {
        row.begin("probe 设置", i64::MAX);
        row.end(i64::MIN);
    }
    let _ = writeln!(out, "done");
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut out = String::new();
    match args.first().map(String::as_str) {
        Some("parse") if args.len() == 2 => parse_mode(&args[1], &mut out),
        Some("run") => run_mode(&mut out),
        _ => {
            eprintln!("usage: tracy-dump parse FILE | run");
            std::process::exit(2);
        }
    }
    let _ = std::io::stdout().write_all(out.as_bytes());
}
