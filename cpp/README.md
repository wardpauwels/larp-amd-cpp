# C++ port

Rust remains the release build. The current C++ app target is
`cpp\out\larp-partial.exe`. It supports several standalone commands, and
the largest remaining dependency for running a title is the C++ graphics
runtime (`larp-gpu`). HLE and app startup also have work left before the full
runtime can link and run.

Build (Visual Studio 2022 with the C++ tools, C++23):

```
cpp\build.cmd
```

Output goes to `cpp\out` (not committed).

## Migration status

Snapshot of the checkout on 2026-12-09. A parity result applies to the inputs
and entry points exercised by that check.

| Rust workspace component | C++ progress | Evidence and remaining work |
|---|---|---|
| larp-pe | Ported PE/COFF reading, layout and import libraries. | Real-file and damaged-input dump parity recorded. [Details](#larp-pe) |
| larp-formats | Ported texture layouts, BCPack, GFx and XMA. | Generated cases match, including XMA samples. Title BCPack, GFx and XMA assets still need coverage. [Details](#larp-formats) |
| larp-core | Ported config, paths, policy, locales, input helpers, errors and logging. | Dump parity recorded for release and diagnostics. Logging and locale differences are documented below. [Details](#larp-core) |
| larp-tracy | Ported profiling wrappers and the enabled/disabled client builds. | Standalone comparisons include profiler events. Full-app profiling configuration still needs coverage. [Details](#larp-tracy) |
| larp-pipeline | Ported converter cache, BLAKE3 keys and cache writes. | Standalone cache and diagnostics parity recorded. The GPU pipeline callers still need integration. [Details](#larp-pipeline) |
| larp-shader | Partial port with DXBC/DXIL, BVH, GFX10, native programs, IR, structuring, resource and I/O analysis, and DXIL emission code. | Container and constant parity recorded. GFX10/native/SSA comparisons are wired up. Emitted-shader parity, validation and host pipeline checks remain open. [Details](#larp-shader) |
| larp-loader | Ported image preparation, relocations and imports, TLS/thread handling, detours and crash support. | Dump parity recorded. Live title execution and runtime behavior still need checks. [Details](#larp-loader) |
| larp-game | Ported build identification, hook/mip/subrender tables, settings, SGD5, prompt redraws, GDI fonts and hook installation through larp-loader. | The targeted MSVC build passed. `cpp\test-game.cmd` passed with seed 11 and the prebuilt C++ dump across 500 table cases, 3,000 generated SGD5 cases and one synthetic SGD5 file. Real title input, prompt redraw and GDI font parity, and live hook installation remain unverified. |
| larp-gpu | C++ crate pending. | The Rust D3D12 backend still provides graphics, presentation and GPU memory services. See the [GPU work](#gpu-work) below. |
| larp-hle | Partial port. Registry, files, lifecycle, audio/DSP and several Xbox runtime APIs have C++ implementations. | The standalone synthetic fixture passes. GameInput, kernel overrides, XMem, DirectStorage, XG, media, sockets, saves and settings remain open. The D3D12 bridge also needs GPU definitions. [HLE status and codec results](larp-hle/STATUS.md) |
| apps/larp | Partial executable supports config, PE/import-library and shader inspection, log bundles and NVIDIA profile handling. | `run`, `translate` and `census` are unavailable in the executable. Runtime linkage, title hooks and batch translation still need work. [App status and test coverage](apps/larp/README.md) |

### GPU work

The [Rust GPU module inventory](../crates/larp-gpu/src/lib.rs) covers these main
areas:

| Area | Work for the C++ runtime |
|---|---|
| D3D12 objects and submission | Device and DXGI, queues, allocators and lists, fences, descriptors, root and command signatures, queries, barriers and indirect commands. |
| Resources and streaming | Heaps, residency and paging, title memory and XMem callbacks, sparse resources, texture layouts and views, streamed mips, staging and copyback. |
| Pipelines and shaders | Pipeline creation, translation and replacement, shader and pipeline caches, ray tracing and BVH integration. |
| Presentation and vendor features | Frame pacing, fullscreen/borderless and HDR, overlay and capture, upscaling and frame generation, Reflex and Anti-Lag. |
| Profiling and diagnostics | GPU memory and frame reports, Tracy events, PIX and optional Aftermath. |

### Cutover checklist

- [ ] Restore a clean full C++ build. The local workspace build log records
  MSVC C1902 in `larp-shader`. An isolated HLE build produced its archive and
  dump tool. The current workspace build was not rerun for this snapshot.
- [ ] Link the loader, HLE and GPU runtime into the application. Exercise
  title startup, import resolution and `census`, cache setup and title hooks,
  execution, shutdown and crash reporting.
- [ ] Finish batch translation and shader validation, then check host D3D12
  pipeline creation and cache behavior against the Rust build.
- [ ] Verify a running title on supported hardware. Cover rendering and
  presentation, input and prompts, audio, saves and streaming, plus the
  graphics options supported by the Rust build.
- [ ] Check release, diagnostics and profiling builds, including optional
  Aftermath support. Verify packaging and update the
  [root build instructions](../README.md) when the C++ executable is ready
  to ship.

### Build dependencies

- Tracy and BLAKE3 default to Cargo's registry. Use `TRACY_DIR` and
  `BLAKE3_DIR` to supply standalone copies of the Tracy client and official
  C BLAKE3 sources.
- zlib 1.4 (for `zlib-rs`), Zydis 4.1.1 with the Zycore it pins (for
  `iced-x86`) and libopus 1.5.2 (for `opus-pure`) are downloaded from their
  official releases by `cpp\fetch-deps.ps1` into `cpp\out\deps`, each checked
  against a SHA-256 written in the script. `build.cmd` runs it.
- `object` was replaced by code of our own (the parts larp-pe uses), written
  before this rule.
- The app builds replacement shaders with DXC. The C++ build generates locale
  catalogs from the shared `locales/` inputs.

## How a port is checked

Each crate gets a tool that prints everything the crate reads, written twice with
the same output format: once in C++ (`cpp/tools`) and once against the Rust crate
(`crates/<crate>/examples`). The two outputs must be byte for byte the same, on
real files and on damaged copies (`--fuzz`), which also covers the error paths.
Where a crate reads no files of its own (larp-formats), both tools draw the same
generated cases from one seeded generator (xorshift64*) instead.

Parity scripts:
`cpp\test-pe.cmd`, `cpp\test-formats.cmd`, `cpp\test-core.cmd`,
`cpp\test-tracy.cmd`, `cpp\test-pipeline.cmd`, `cpp\test-shader.cmd`,
`cpp\test-loader.cmd`, `cpp\test-game.cmd`, `cpp\test-hle.cmd` and `cpp\test-app.cmd`.
The HLE test uses the prebuilt C++ dump. The app test uses prebuilt C++
libraries and can build the Rust references with `-BuildRust`. Set
`LARP_GAME_DUMP_CPP` to a prebuilt C++ `game-dump.exe` to run the game
comparison without rebuilding the C++ workspace. The runner builds the
[Rust example](../crates/larp-game/examples/game-dump.rs) in either mode.
The full build retry stopped in larp-shader with MSVC C1902 before reaching
larp-game. The Rust larp-game unit suite passed all 61 tests.
The separate [Rust audio test harness](../tools/audio-tests/README.md)
also needs equivalent coverage for the C++ audio path.

### larp-loader

Run `cpp\test-loader.cmd [extra-PE-file]` to compare the Rust and C++ loader
dumps. The default build and the build with `LARP_DIAGNOSTICS=1` passed the
comparison. The default run with an extra PE matched five real files and 2,560
damaged copies. A separate preparation run matched all 4,361 System32
executables and DLLs in its corpus. The script also compares leaf-function
decoding, console instruction emulation, and relative call targets.

Live title execution, runtime detours, thread notifications, and crash
reporting still need end-to-end verification.

### larp-pe

`pe-dump` (`cpp/tools/pe-dump.cpp`, `crates/larp-pe/examples/pe-dump.rs`), on
2026-12-08:

- 6,074 real files (every DLL, EXE and SYS in System32, 300 from SysWOW64, the
  Windows SDK import libraries, the game's executable and DLLs, larp's own bin):
  80 MB of output, identical.
- 36,000 damaged copies of 8 files (kernel32, d3d12, advapi32, three game DLLs,
  two import libraries; seeds 1, 77, 4242, 1,500 copies each): identical,
  28 different error messages reached.

```
cargo build --release -p larp-pe --example pe-dump
cpp\build.cmd
target\release\examples\pe-dump.exe @files.txt > rust.txt
cpp\out\pe-dump.exe @files.txt > cpp.txt
fc /b rust.txt cpp.txt
```

### larp-formats

`formats-dump` (`cpp/tools/formats-dump.cpp`,
`crates/larp-formats/examples/formats-dump.rs`), on 2026-12-08. Each mode takes
a seed and a count:

- `texture`: random layouts over every swizzle mode, dimension, element size,
  mip count and sample count (about 1 in 5 valid); each mip's fields, element
  offsets, and detile and tile of every mip and array slice into and out of
  linear rows of random pitches, hashed; then whole `Texture` descriptions by
  DXGI format.
- `bcpack`: streams of all six formats (and unsupported ones) against the
  built-in tables and the old BC7 reading, decoded and hashed.
- `bcpack-tables`: damaged table files, parsed, then streams decoded with them.
- `gfx`: generated movies (shapes, sprites, placements, class tables, buttons;
  some damaged): looks, timelines, sprites, classes, and copies with shapes
  written by `shape()` put in, read back.
- `xma`: packet buffers with chained frames walked and decoded, frames read at
  random offsets, raw frames (half with a well-formed start) decoded, the carry
  into a second decoder and the flush; samples hashed.

Seeds 11, 101, 202 and a random one, 2,000 to 20,000 cases per mode: identical
output. Some 800 different decoded XMA frames match sample for sample, so the
inverse transform and the windows give the same floats. The C++ code keeps
every float operation in the Rust order, and the loops that call sin, cos or pow
are kept scalar.

Not covered by real data yet: no BCPack, GFx or XMA files from the game are on
disk (they sit inside its archives). `gfx-file` and `xma-file` modes are ready
for them; larp's `LARP_XMA_DUMP` (a diagnostics build) saves XMA input.

```
cpp\test-formats.cmd
```

### larp-core

`core-dump` (`cpp/tools/core-dump.cpp`, `crates/larp-core/examples/core-dump.rs`),
on 2026-12-08. `cpp\test-core.cmd` builds both (each also as a diagnostics
build: the Cargo feature `diagnostics`, the C++ macro `LARP_DIAGNOSTICS`) and
`cpp\test-core.ps1` runs 65 cases, comparing stdout and stderr byte for byte:

- `pad`: every control's fallback key and place, the letter table, and the
  keyboard-layout mapping of all 256 keys under four layouts.
- `i18n`: every message key of `locales/en.json` (and missing ones) in all seven
  languages, with widths, placeholders and fallbacks; 30 language tags; the
  start-up choice over explicit values × `LARP_LANGUAGE`; templates; character
  and display widths.
- `policy`: 31 paths inside and outside the repository: relative, `..`,
  verbatim `\\?\`, forward slashes, other case, missing drives and paths, a
  file, `NUL`, a pipe, a UNC share. The Windows error texts come from the system
  on both sides.
- `config`: 11 environments (`LOCALAPPDATA`, `XDG_CACHE_HOME`, `HOME`, none,
  empty values, explicit, relative, inside the repository, under a file, on a
  missing drive) × 11 subdirectories, created in a fresh sandbox per tool.
- `log`: 25 `LARP_LOG`/`RUST_LOG`/`NO_COLOR` settings, empty ones included,
  for both builds: the `tracing-subscriber` filter (targets, field names, level
  names and numbers, malformed directives), the ANSI and plain formats, message
  escaping and field values (floats, NaN, -0, f32, control characters, CJK).
  Timestamps are replaced before comparing.

What differs from the Rust API:

- Logging is plain calls, `larp::core::info(target, fields, fmt, args...)`,
  instead of the `tracing` macros. Only the `fmt` subscriber larp sets up is
  ported, not spans or other subscribers.
- Errors are `std::expected` with `larp::core::Error` (anyhow's context chain;
  `full()` is `{:#}`) or `PolicyError`.
- The keys `VK_BACK` and so on are `KEY_BACK` and so on, because `<windows.h>`
  defines `VK_*` macros.
- The locale catalogs are generated at build time by `cpp/tools/locales-gen.cpp`,
  a port of the crate's `build.rs`, with the same checks.

Known gaps, unreachable from larp's own filters: field values in directives
(`[{name=regex}]`) are compared as text and never validated as regexes, the
directive parser counts all non-ASCII characters as alphanumeric, and the
generator's blank check covers ASCII whitespace only.

```
cpp\test-core.cmd
```

### larp-tracy

The C++ larp-tracy calls Tracy's C API the way the Rust client crate does:
`cpp/larp-tracy/include/larp/tracy/tracy.hpp`. The Rust `tracy` feature is
the macro `LARP_TRACY`, and with it the program links `larp-tracy-on.lib`.
That library holds the same Tracy client the Rust build compiles: Tracy 0.14.1
from tracy-client-sys 0.30.1 in Cargo's registry (`TRACY_DIR` to use another
copy), with the same defines. The macros `LARP_TRACY_ZONE`,
`LARP_TRACY_ZONE_TEXT`, `LARP_TRACY_ZONE_FINE`, `LARP_TRACY_LOCATION`,
`LARP_TRACY_FRAME_MARK_NAMED`, `LARP_TRACY_PLOT` and `LARP_TRACY_MESSAGE`
stand for the Rust ones; texts use `std::format`.

`tracy-dump` (`cpp/tools/tracy-dump.cpp`,
`crates/larp-tracy/examples/tracy-dump.rs`) is built without Tracy and with
it, on 2026-12-08. `cpp\test-tracy.cmd` runs 25 cases:

- 85 `LARP_TRACY_WAIT` values read as an `f64` (signs, `inf`, `nan`,
  exponents, overflow, subnormals, halfway cases, other digits).
- Both builds without a profiler, with `LARP_TRACY_WAIT` and
  `LARP_TRACY_FINE` values: what the tool sees, and the waiting messages.
- The Tracy builds with a profiler: `cpp/tools/tracy-catch.cpp`, a small
  profiler of our own on Tracy's protocol headers and LZ4 decoder. It does the
  handshake, reads the stream, and asks for the names the client sends only as
  pointers. Then it prints every zone (static and named), text, value, plot,
  message, frame mark, thread name and card row (255 rows, the 256th refused;
  their zones and clock times). Times, pointers, thread ids and source
  files/lines are left out. Rust and C++ send the same, with and without the
  fine zones.

Differences, none of which larp's own calls reach:

- A zone text is cut at 255 bytes piece by piece, as in Rust, one piece per
  field. Rust also folds a literal argument (`"é"` in
  `format_args!("{}{}", a, "é")`) into the text around it, and writes padding
  one fill character at a time. C++ does neither, so a text cut inside such a
  piece can end differently.
- `thread_name` stops at a NUL. Rust panics there.
- Rust's runtime names the main thread "main" (its description); a C++
  program does not. The C++ larp must do it in `main`. tracy-dump does.
- The Rust build gives Tracy a lock for `dbghelp.dll` that it shares with
  Rust's own backtraces (`TRACY_DBGHELP_LOCK`). C++ has no Rust backtraces,
  so it gives none.

The test sets `TRACY_SYMBOL_OFFLINE_RESOLVE=1`. Tracy loads symbols on a
thread of its own at start, and a tool that ends at once can cut that short.
Tracy then prints "SymInitialize FAILED" in either language, at random.

larp-core gained `rust::eprint` (stderr as `eprint!` writes it) and
`rust::parse_f64` (`<f64 as FromStr>`); `cpp\test-core.cmd` still passes.

```
cpp\test-tracy.cmd
```

### larp-pipeline

`cpp/larp-pipeline/include/larp/pipeline/pipeline.hpp`: `Converter` (a virtual
class for the Rust trait), `CacheKey` and `Cache`. Keys are BLAKE3 of the
converter id, a zero byte, the version (little-endian) and the input, from the
official C BLAKE3 in the `blake3` 1.8.7 crate (`BLAKE3_DIR` to use another
copy). `build.cmd` builds it as `blake3.lib`, with its SSE2, SSE4.1, AVX2 and
AVX-512 code picked at run time as in Rust. Outputs are written to a
temporary file and renamed, as in Rust.

larp-core's `path` gained what `std::fs` does for this, the way Rust's std
does it on Windows: `File::create_new` (with `write_all`), `rename` (falling
back to a POSIX rename by handle) and `remove_file` (falling back to a POSIX
delete). `rust::from_utf8_lossy` is `String::from_utf8_lossy`.

`pipeline-dump` (`cpp/tools/pipeline-dump.cpp`,
`crates/larp-pipeline/examples/pipeline-dump.rs`), on 2026-12-08.
`cpp\test-pipeline.cmd` runs 33 cases:

- The keys of 31 input lengths (0 to past a mebibyte, at every BLAKE3 chunk
  and tree edge near the start) for 5 converter ids and versions.
- A cache opened at many roots (fresh, already filled, deep, a trailing
  slash, forward slashes, `\?\`, relative, Unicode; in the repository and
  on a file, which are refused). In each: misses, hits, a failing converter,
  an output taken by a directory, a two-digit directory taken by a file and a
  read-only output; then every file and directory left. Paths, error
  messages and the call counts match.
- The same with the diagnostics logger (Rust: `larp-core/diagnostics`), as a
  release build stops the `cache: hit` trace events.

C++ builds larp-pipeline without Tracy; a Tracy build of the app builds
`cache.cpp` again with `TRACYDEFS`.

```
cpp\test-pipeline.cmd
```

### larp-shader

The crate's modules depend on one another in circles (`ir` and
`emit::sites`, `native` and `emit::by_hash`), so most of it is ported as one
piece. The modules that stand alone come first:

- `dxbc` (the container), `dxil` (the program in a `DXIL` or `STAT` part) and
  `bvh` (ray-tracing constants), with `ShaderError`:
  `cpp/larp-shader/include/larp/shader/`. Verified on 2026-12-08.
- The checkout also contains `gfx10` decoding and disassembly, native
  program parsing, IR and analysis passes, and the emitter, including
  lowering, bitcode, sampler handling and validator code. Per-program
  emission is wired into the app's translation code. Batch translation,
  validation integration and live GPU use remain pending.

`shader-dump` (`cpp/tools/shader-dump.cpp`,
`crates/larp-shader/examples/shader-dump.rs`). `cpp\test-shader.cmd` compares:

- The bvh constants and every shader kind.
- Every file of a larp install's shader cache (48,138 on the test PC), each a
  host DXBC container after a short header: the container, its parts, and
  the DXIL program in each `DXIL` part.
- 20,000 damaged copies of 40 of them, which reach every container error.
- The current script also compares generated GFX10 instructions and programs
  and dumps native programs and SSA from `created-shaders.bin`. The recorded
  results above cover the container and constant checks.

The shader cache key: the Rust crate keys kept translations on a digest of its
own Rust sources (`build.rs`, `src_hash.rs`). The C++ port will key on a
digest of its C++ sources instead, so C++ and Rust builds keep separate
translations and a C++ build translates every shader once.

The translator's input shaders (as the title gives them) are not in that
cache. Running the game with `LARP_SHADER_SAVE=<folder>` writes them
(`.cdxil`), which the translator's own test will need.

```
cpp\test-shader.cmd
```
