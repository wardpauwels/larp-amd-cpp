//! Prints what larp-core makes of a set of inputs, so the output can be
//! compared byte for byte with the C++ port's `cpp/tools/core-dump.cpp`.
//!
//! - `core-dump log`: `logging::init()` (reading `LARP_LOG`, `RUST_LOG` and
//!   `NO_COLOR`), then events at every level for a set of targets, on stderr.
//! - `core-dump i18n KEYS_FILE`: languages, tag matching, the language chosen
//!   from `LARP_LANGUAGE` and the system, every key's text in every language,
//!   templates and display widths.
//! - `core-dump pad`: the stand-in gamepad's keys and letter places.
//! - `core-dump policy PATH...`: `ensure_outside_repo` of each path.
//! - `core-dump config SUB...`: `Config::load()` and its subdirectories.

use std::fmt::Display;
use std::io::Write as _;

use larp_core::{Config, i18n, pad};

/// Events at every level for one target.
macro_rules! events {
    ($target:literal) => {
        tracing::trace!(target: $target, "probe: trace from {}", $target);
        tracing::debug!(target: $target, "probe: debug from {}", $target);
        tracing::info!(target: $target, "probe: info from {}", $target);
        tracing::warn!(target: $target, "probe: warn from {}", $target);
        tracing::error!(target: $target, "probe: error from {}", $target);
        tracing::info!(target: $target, hash = 42, size = 1.5, name = "a \"b\"", shown = %"plain", "probe: fields");
        tracing::warn!(target: $target, count = 3u32, "");
        tracing::error!(target: $target, only = 7u8);
        tracing::info!(
            target: $target,
            flag = true,
            neg = -7i64,
            big = 1e16,
            tiny = 1.5e-7,
            whole = 2.0,
            nan = f64::NAN,
            inf = f64::NEG_INFINITY,
            zero = -0.0,
            f = 0.1f32,
            "probe: values {} {} {} {} {} {}",
            0.1,
            1e21,
            1e-7,
            100.0,
            -0.0,
            2.5f32
        );
        tracing::warn!(
            target: $target,
            text = "tab\t nl\n nul\0 quote' bs\\ esc\x1b nbsp\u{a0} accent e\u{301} cjk 设置 emoji 😀 private \u{e000}",
            "probe: esc\x1b[31m bell\x07 bs\x08 ff\x0c del\x7f c1\u{85} tab\t cjk 设置"
        );
    };
}

fn log_mode() {
    larp_core::logging::init();
    events!("larp");
    events!("larp_loader");
    events!("larp_loader::pe");
    events!("larp_gpu::frame");
    events!("larpx");
    events!("title");
    events!("other::deep::module");
}

fn i18n_mode(keys_file: &str, out: &mut String) {
    use std::fmt::Write as _;
    let keys: Vec<String> = std::fs::read_to_string(keys_file)
        .unwrap_or_default()
        .lines()
        .map(|l| l.trim_end_matches('\r').to_string())
        .filter(|l| !l.is_empty())
        .collect();
    for (tag, name) in i18n::languages() {
        let _ = writeln!(out, "language {tag} {name}");
    }
    let tags = [
        "en",
        "en-GB",
        "en_US.UTF-8",
        "de-AT",
        "fr-CA",
        "pl-PL",
        "tr-TR",
        "ZH_cn.UTF-8@Hans",
        "zh-Hant-TW",
        "zh-HK",
        "  zh-CN  ",
        "",
        "xx-YY",
        "zh",
        "ZH-hans-sg",
        "de_DE@euro",
        "-",
        "de-",
        "-de",
        "fr.",
        "@",
        "\u{3000}de\u{2003}",
        "PL",
        "tr-",
        "zh-Hant",
        "zh-TW-x",
        "en--GB",
        "e",
        "auto",
        "system",
    ];
    for tag in tags {
        let _ = writeln!(
            out,
            "tag {tag:?} -> {:?} {:?}",
            i18n::language_tag(tag),
            i18n::language_name(tag)
        );
    }
    // The language chosen at start-up: an explicit one, else LARP_LANGUAGE,
    // else English; `auto` and `system` ask the system.
    let explicit = [
        None,
        Some(""),
        Some("  "),
        Some("de"),
        Some("auto"),
        Some("SYSTEM"),
        Some("xx"),
        Some("zh_TW"),
    ];
    let env = [
        None,
        Some(""),
        Some("fr"),
        Some("auto"),
        Some("yy"),
        Some(" pl "),
    ];
    for e in env {
        // SAFETY: the tool is single-threaded.
        unsafe {
            match e {
                Some(v) => std::env::set_var(i18n::LANGUAGE, v),
                None => std::env::remove_var(i18n::LANGUAGE),
            }
        }
        for x in explicit {
            i18n::initialize(x);
            let _ = writeln!(out, "initialize {x:?} env {e:?} -> {}", i18n::language());
        }
    }
    for t in [
        None,
        Some(""),
        Some(" "),
        Some("de"),
        Some("auto"),
        Some("system"),
        Some("xx"),
        Some("zh-HK"),
    ] {
        i18n::set_language(t);
        let _ = writeln!(out, "set {t:?} -> {}", i18n::language());
    }
    let args: [&dyn Display; 3] = [&"A", &2, &"three"];
    let languages: Vec<&str> = i18n::languages().map(|(tag, _)| tag).collect();
    for tag in languages {
        i18n::set_language(Some(tag));
        for key in &keys {
            let text = i18n::text(key);
            let _ = writeln!(
                out,
                "{tag} {key} {:?} w{} f{:?} l{}",
                text,
                i18n::display_width(text),
                i18n::format(key, &args),
                i18n::lookup(key).is_some()
            );
        }
    }
    i18n::set_language(None);
    let templates = [
        "{1} of {0} ({0} again)",
        "missing {2}, named {name}, trailing {",
        "{+1}",
        "{01}",
        "{-1}",
        "{ 1}",
        "{18446744073709551615}",
        "{18446744073709551616}",
        "{}",
        "}{0}{",
        "{{0}}",
        "{0",
        "a{b{1}c}d",
        "{2}{2}{1}{0}",
        "",
        "日本{0}語",
    ];
    for t in templates {
        let _ = writeln!(
            out,
            "template {t:?} -> {:?} {:?}",
            i18n::format(t, &args),
            i18n::text(t)
        );
    }
    let mut widths = String::new();
    for cp in [
        0u32, 0x41, 0x7f, 0xe9, 0x10ff, 0x1100, 0x115f, 0x1160, 0x2e7f, 0x2e80, 0x303e, 0x303f,
        0x3040, 0xa4cf, 0xa4d0, 0xabff, 0xac00, 0xd7a3, 0xd7a4, 0xf8ff, 0xf900, 0xfaff, 0xfb00,
        0xfe0f, 0xfe10, 0xfe6f, 0xfe70, 0xfeff, 0xff00, 0xff60, 0xff61, 0xffdf, 0xffe0, 0xffe6,
        0xffe7, 0x1f600, 0x1ffff, 0x20000, 0x2fffd, 0x2fffe, 0x30000, 0x10ffff,
    ] {
        let c = char::from_u32(cp).unwrap_or('?');
        let _ = write!(widths, " {cp:x}:{}", i18n::char_width(c));
    }
    let _ = writeln!(out, "widths{widths}");
    for s in [
        "Settings",
        "Français / Türkçe / Łódź",
        "设置 Settings",
        "繁體中文",
        "ｈｅｌｌｏ",
        "",
        "😀",
    ] {
        let _ = writeln!(out, "width {s:?} {}", i18n::display_width(s));
    }
}

fn pad_mode(out: &mut String) {
    use std::fmt::Write as _;
    for &c in pad::PadControl::ALL {
        let key = pad::fallback_key(c);
        let _ = writeln!(
            out,
            "control {c:?} {key:#04x} {:?}",
            pad::letter_position(key)
        );
    }
    for (scan, letter) in pad::LETTER_POSITIONS {
        let _ = writeln!(out, "place {scan:#04x} {}", char::from(letter));
    }
    let mut line = String::from("positions");
    for vk in 0..=255u8 {
        if let Some(scan) = pad::letter_position(vk) {
            let _ = write!(line, " {vk}:{scan}");
        }
    }
    let _ = writeln!(out, "{line}");
    let azerty = |scan: u32| match scan {
        0x10 => u32::from(b'A'),
        0x11 => u32::from(b'Z'),
        0x1E => u32::from(b'Q'),
        0x2C => u32::from(b'W'),
        0x32 => 0xBC,
        0x12 => u32::from(b'E'),
        0x1F => u32::from(b'S'),
        0x20 => u32::from(b'D'),
        _ => 0,
    };
    let shifted = |scan: u32| scan + 0x30;
    let wide = |scan: u32| 0x100 + scan;
    for vk in 0..=255u8 {
        let a = pad::letter_in_layout(vk, azerty);
        let s = pad::letter_in_layout(vk, shifted);
        let w = pad::letter_in_layout(vk, wide);
        let z = pad::letter_in_layout(vk, |_| 0);
        if (a, s, w, z) != (vk, vk, vk, vk) {
            let _ = writeln!(out, "layout {vk} {a} {s} {w} {z}");
        }
    }
    let _ = writeln!(
        out,
        "keys {} {} {} {} {} {} {} {}",
        pad::VK_BACK,
        pad::VK_TAB,
        pad::VK_RETURN,
        pad::VK_ESCAPE,
        pad::VK_LEFT,
        pad::VK_UP,
        pad::VK_RIGHT,
        pad::VK_DOWN
    );
}

fn policy_mode(paths: &[String], out: &mut String) {
    use std::fmt::Write as _;
    let _ = writeln!(out, "marker {}", larp_core::policy::ROOT_MARKER);
    for p in paths {
        match larp_core::ensure_outside_repo(std::path::Path::new(p)) {
            Ok(()) => {
                let _ = writeln!(out, "{p} -> ok");
            }
            Err(e) => {
                let _ = writeln!(out, "{p} -> {e}");
            }
        }
    }
}

fn config_mode(subs: &[String], out: &mut String) {
    use std::fmt::Write as _;
    let config = match Config::load() {
        Ok(c) => c,
        Err(e) => {
            let _ = writeln!(out, "load -> {e:#}");
            return;
        }
    };
    let _ = writeln!(
        out,
        "load -> game {} cache {} data {}",
        config
            .game_dir
            .as_ref()
            .map_or("-".to_string(), |p| p.display().to_string()),
        config.cache_dir.display(),
        config.data_dir.display()
    );
    for sub in subs {
        match config.cache_subdir(sub) {
            Ok(p) => {
                let _ = writeln!(out, "cache {sub} -> {}", p.display());
            }
            Err(e) => {
                let _ = writeln!(out, "cache {sub} -> {e:#}");
            }
        }
        match config.data_subdir(sub) {
            Ok(p) => {
                let _ = writeln!(out, "data {sub} -> {}", p.display());
            }
            Err(e) => {
                let _ = writeln!(out, "data {sub} -> {e:#}");
            }
        }
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut out = String::new();
    match args.first().map(String::as_str) {
        Some("log") => log_mode(),
        Some("i18n") => i18n_mode(args.get(1).map_or("", String::as_str), &mut out),
        Some("pad") => pad_mode(&mut out),
        Some("policy") => policy_mode(&args[1..], &mut out),
        Some("config") => config_mode(&args[1..], &mut out),
        _ => {
            eprintln!(
                "usage: core-dump log | i18n KEYS_FILE | pad | policy PATH... | config SUB..."
            );
            std::process::exit(2);
        }
    }
    let _ = std::io::stdout().write_all(out.as_bytes());
}
