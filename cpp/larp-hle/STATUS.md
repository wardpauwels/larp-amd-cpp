# larp-hle C++ port status

The port is in progress. The HLE section in cpp/build.cmd builds the static
archive, libopus 1.5.2, and the standalone C++ dump tool.
The shader and game compiles use embedded debug information (`/Z7`), as
the loader does, to avoid the shared compiler PDB that caused MSVC C1902.
With libopus sources and the C++ core, formats and Tracy libraries already
in `cpp\out`, `cpp\build.cmd hle` rebuilds the HLE archive and dump tool
independently. Set `LARP_DIAGNOSTICS=1` for both build and test commands to
exercise the diagnostics variant.

## Implemented code

- Registry and host import policy, title and image state, virtual drives and
  file APIs, thread placement, and wait interception.
- APU heap and SHAPE, XMA playback plumbing, Opus APU and sample-rate
  conversion, and DSP convolution.
- Runtime dispatch, task queues and async blocks, offline user, package,
  store, networking, system, title, display, speech, persistent storage, and
  system dialogs.
- Window lifecycle and theme, first-person camera mode, and rain height
  range snapshot.
- Direct3D HLE export bridge. Its GPU implementation and XMem allocator
  bindings remain link dependencies.
- DirectStorage destination overlap index. The DirectStorage scheduler
  and data path remain pending.

## Verification

Run `cpp\test-hle.cmd` after building the dump tool. The synthetic fixture
covers manifest parsing, APU heap address translation, camera modes, DSP
convolution, APU activate/process commands with a pitch ramp, buffered
stereo PCM output and flushing, and Win32 attributes, opening, reading,
EOF and error codes for mounted paths.
The XAsync probe checks manual completion dispatch, retry after a short
result buffer, exclusive result retrieval by concurrent callers, and
cancellation of a delayed callback when its queue terminates, and reuse of
an async block while its canceled worker finishes.
It invokes the registered Sleep hook. The C++ probe checks caller
attribution and forwarding to host Sleep through a stand-in GPU callback.
A supplied manifest replaces the synthetic default. A second argument
replaces the two default Opus packets with one raw packet.

Issue #3 option (b) keeps libopus 1.5.2 with the owner's approval. The test
compares every non-Opus byte and the Opus frame count exactly. Each Opus
sample must be finite and within one float32 epsilon (2^-23, approximately
1.19209e-7 absolute) of Rust. The silence packet matches exactly. The
generated 440 Hz packet has 960 samples and a maximum absolute error of
5.96046e-8. Both probes use the decoders directly. Separately, the formats
dump matched byte for byte on 3,000 generated XMA cases with seed 424242.
It also matched on four [FFmpeg XMA corpus files](https://samples.ffmpeg.org/game-formats/xma/)
and eight damaged variants per file (seed 424242). Extract each RIFF
`data` chunk and pass it to both formats dumps as
`xma-file CHANNELS RATE 424242 8 RAW_FILE`. `Title_Call.xma` and
`st000.xma` are stereo at 48 kHz. `M02_bvo01_14.xma` and
`U02_bvo01_08.xma` are mono at 44.1 kHz. All four originals produced PCM
without decoder errors. The dump limits the frame walk to 400 frames.
The project-specific title corpus is tracked in #14, broader audio
harness parity in #15, and live-title integration in #18.

## Remaining integration

GameInput and its device backends, kernel overrides, XMem, DirectStorage
queues and data processing, XG, media, socket overrides, game saves,
mouse hooks, and settings remain to be ported. GameInput mouse hooks are
also needed to link the window lifecycle path. The registry still covers
only the imported modules currently wired into the C++ port.

The bridge, HDR, wait attribution, GPU memory notifications, fullscreen
and the GPU report callbacks need the C++ larp-gpu definitions. Loader
integration, title lifecycle, live input, streaming, rendering, and
playback need an end-to-end link and a running title.

## Handover: where the port stands (read this to continue)

Rust source: `crates/larp-hle/src` (about 27.8k lines). Style and conventions:
one `include/larp/hle/modules/<name>.hpp` and `src/modules/<name>.cpp` per
Rust module; runtime-area objects use `xgameruntime::Methods<N>` vtables
(`slot(&fn)`, `missing<N>`), plain exports use `hle_export("Name", &fn)` or
`LARP_HLE_EXPORT`. Host functions come from `host<F, "dll", "Name">()`
(host.hpp). Logging targets are `larp_hle::modules::<name>`. windows.h is
included by hle.hpp, so `E_INVALIDARG`, `E_FAIL`, `S_OK` and the like are its
macros; do not redeclare them.

Done (written in C++, syntax-checked with `check.cmd`, wired in build.cmd):
registry, runtime (title manifest, image paths), util/arc/host helpers, dsp,
audio (APU heap, SHAPE, XMA thread, ACP), apu (libopus), xasync, placement,
files (virtual drives and file hooks), storage, speech, theme, waits
(`_ReturnAddress` replaces the Rust naked-asm `Sleep`), lifecycle, xgame,
xuser, xsystem (+ registry device type), xpackage, xgameui, xnetworking,
display, xstore, d3d12x, xgameruntime, firstperson, rainrange.

Not yet ported (Rust file, lines):
- kernel.rs (631), net.rs (879), media.rs (464), xg.rs (609), xmem.rs (1592),
  xgamesave.rs (924)
- dstorage.rs (1337), dstorage/store.rs (1250), dstorage/stats.rs (312);
  dstorage/destinations.rs is done
- gameinput.rs (1671) and gameinput/{mnk 928, mouse 693, playstation 1950,
  sdl 579, script 341, stats 482}; only mnk.hpp/mouse.hpp declarations exist,
  and lifecycle.cpp needs them (`enabled`, `mouse_captured`, `on_raw_input`,
  `native_mouse_enabled`, `on_button`, `on_focus_lost`, `refresh_cursor_clip`,
  `VK_TOGGLE`, `VK_SENS_DOWN/UP`, `toggle_capture`, `adjust_mouse_sensitivity`,
  `register_raw_mouse`, `mouse::handle_window_message`)
- mousehook, settings (+ settings/file, settings/menu), and the final
  `modules::all()` order (kernel, xgameruntime, gameinput, d3d12x, audio, dsp,
  xg, apu, media, dstorage, files, lifecycle, net, placement, waits, xmem,
  xsystem) and `trainer()` (env `LARP_TRAINER` or `DARNER_TRAINER` equal to 1)
- Calls into larp-gpu stay declared in `deps.hpp` (no C++ larp-gpu yet);
  larp-loader and larp-game now exist in C++, so replace the matching
  `deps.hpp` declarations with their real headers (`larp/loader/loader.hpp`:
  `log_crash`, `locate`, `disable_thread_calls`, `note_title_output`,
  `report_unhandled`; `larp/game/*.hpp` for settings, hooks, prompts).

The LARP_VOICE_LOG Opus stream-position diagnostics are ported. The
remaining audio suite coverage is tracked in #15.
Nothing here has run against a title.

Notes: use PowerShell for `cpp\build.cmd` and `cpp\larp-hle\check.cmd`
(Bash hangs on cmd). Edit build.cmd's larp-hle section with small targeted
edits; other sessions edit other sections. Do not modify Rust `src`. Stage
with `git add`; do not commit unless asked.
