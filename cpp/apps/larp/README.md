# C++ larp application

From PowerShell, run `cpp\build.cmd` to build the libraries and the app.
`cpp\apps\larp\build.cmd` rebuilds the app against the existing libraries.
The current executable is `cpp\out\larp-partial.exe`. It includes config,
PE and import-library inspection, shader inspection, log bundles, and
NVIDIA profile handling. The replacement shader build uses the Windows SDK's
DXC or the compiler selected by `DXC`.

| Rust app code | C++ dependencies and status |
| --- | --- |
| `main.rs`, `advisor.rs`, `mods.rs`, `nvprofile.rs`, `ziplogs.rs` | `larp-core`, `larp-tracy`, and Windows APIs. The advisor and mod loaders await the title startup path. |
| `inspect.rs` | `larp-pe` and BLAKE3. |
| `shader.rs` | Uses the shared shader source scanner for packed SGD5 records and raw DXBC containers. DXIL and native inspection use `larp-shader`. |
| `census.rs` | `larp-pe` and the `larp-hle` resolver. Compiles to an object pending HLE linkage. |
| `run.rs` | Image preparation, manifest storage and drive mounts, import binding, and late title DLL loading compile against the loader and HLE headers. The executable launch path still needs runtime linkage, shader and storage cache setup, console and card configuration, startup hooks, and execution and shutdown integration. |
| `translate.rs` | Shared source scanning and the per-program IR, structure, resource, I/O and DXIL emission stages are ported. Batch scheduling, deduplication, reporting, live-quad retry, replacements, view limits, DXIL validation integration, and D3D12 pipeline checks are pending. |
| `hooks.rs`, `ultrawide.rs` | Constant-buffer alignment, audio mix lock, range allocator, UI pool sizing and ultrawide patching compile against the build tables and loader headers. Installation into the title startup path and live-game verification are pending. |
| Other hooks and `mips.rs`, `heap_events.rs`, `subrender.rs`, `copyback.rs`, `pieces.rs` | Remaining title runtime work. Build tables come from `larp-game`, patching comes from `larp-loader`, and rendering, memory and diagnostics cross `larp-hle` into `larp-gpu`. |

`run`, `translate` and `census` are unavailable in the partial executable.
The loader and HLE libraries are required for runtime linkage. Full title
execution and shader replacement parity also require the C++ graphics runtime.

Run `cpp\test-app.cmd -BuildRust` to build the Rust references and
compare them against the C++ app and dump tool. The test compares exit status
and raw stdout/stderr for the CLI and dump modes. ZIP payloads are compared
byte for byte. The ZIP messages and mod logs normalize the temporary paths
and timestamps. Runtime coverage still requires the title and compatible
hardware. The test exercises NVIDIA argument handling and status only.

## Hand-over: where the port stands

Verified against the Rust program (`cpp\test-app.cmd -BuildRust`, all byte for byte):
the command line (193 cases in `tests\cli-cases.txt`: help, errors, suggestions, exit
codes, plain and coloured), `inspect`, `lib-exports`, `config`, `nv-profile` status,
`zip-logs` (output and zip bytes), the mod and MFG loaders, nv-profile exe names, the
`LARP_VIEW_LIMIT` reading, advisor's SMBIOS reading (generated tables), and the
ultrawide patches (12 resolutions, patched bytes and logs; the Rust patcher accepts
all 15 transcribed stock sites). The unit tests of the Rust modules are ported in
`app-dump selftest`. Last full run before the ultrawide section was added: PASS; the
ultrawide section was checked by hand and then added to the script, not yet re-run
inside it.

Not checked, because it needs the game or crates that are not in C++ yet: `run`,
`census`, `translate`, `shader-info` output, every hook, the ultrawide patches against
the real executable, and `nv-profile --mb/--remove` (they write driver settings).

How the checks work, so they can be extended:
- `cpp\tools\app-dump.cpp` and `apps\larp\examples\app-dump.rs` take the same modes
  and print the same text. The Rust example includes the app's own modules with
  `#[path]`; what is private there (`view_limit_from_env`, `parse_smbios_ram_below_rated`)
  is copied verbatim into the example. Private functions are otherwise covered by the
  ported unit tests only.
- To check a new module that patches the title (hooks, subrender, ...): do as the
  ultrawide mode does. The C++ tool lists the stock bytes of every site, both tools
  apply the patches to an image of those bytes (`VirtualAlloc`, RWX) and print the
  sites afterwards; Rust refusing a site means the transcription is wrong.
- The CLI is a small clap work-alike in `src\cli.cpp`; the help screens are generated
  from the Rust build by `gen-help.ps1` (`src\cli_help.inc`). Add a command to
  `make_commands`, the dispatch in `main.cpp`, and cases to `tests\cli-cases.txt`.
- The version string is `LARP_RELEASE_VERSION`, else `git describe`; the test builds
  the C++ side with the Rust binary's version.

Next, in order: `subrender`, `copyback`, `pieces` (loader and game headers exist),
then `mips`, `heap_events` and the rest of `hooks` (need `larp-hle`/`larp-gpu`
interfaces), then `run`, `census`, `translate`. `census.cpp`, `hooks.cpp`, `run.cpp`,
`title_dlls.cpp`, `translate.cpp`, `shader*.cpp` and `agility.cpp` were written by
another session; check with it before overlapping. Nothing is committed; the files
are staged.
