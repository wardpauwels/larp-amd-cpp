// Runs a title's original x86-64 code natively, inside our process.
//
// C++ port of crates/larp-loader. Xbox Series X|S executables are x86-64
// PE32+ images built for a Zen 2 CPU, so the machine code needs no
// translation. What differs is the platform underneath, so the loader's job
// is to:
//
//  1. `prepare()` a lightly patched copy of the image (pure): mark it as a
//     DLL, remove its entry point and import directory, and detach its TLS
//     callbacks, so the Windows loader maps it, relocates it, allocates its
//     static TLS and registers its unwind tables, but runs none of its code
//     and resolves none of its imports;
//  2. load that copy as a real module (debuggers, profilers, crash dumps and
//     stack walks all see it);
//  3. map the DLLs the title ships beside it the same way (`load_title_dlls`);
//  4. bind every import ourselves through an `ImportResolver`, our runtime
//     (`larp-hle`), the host or the title's DLLs, and route anything
//     unresolved to a generated stub that reports exactly what was called;
//  5. initialise the title's DLLs, then run TLS callbacks and the entry point
//     on a thread with the stack size the image asks for; from then on, pass
//     every thread start and end on to the attached images.
//
// The Rust crate decodes x86 with iced-x86; this port uses Zydis. Rust's
// `anyhow::Result` is `std::expected<T, core::Error>`.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "larp/core/error.hpp"
#include "larp/pe/pe.hpp"

struct _EXCEPTION_POINTERS;
struct _CONTEXT;

namespace larp::loader {

using core::Error;
template <class T>
using Result = std::expected<T, Error>;

// `DLL_PROCESS_ATTACH`, for TLS callbacks (a macro of <windows.h>, so spelled otherwise).
inline constexpr std::uint32_t dll_process_attach = 1;
// `DLL_PROCESS_DETACH`.
inline constexpr std::uint32_t dll_process_detach = 0;

// ---------------------------------------------------------------- resolve

// Who provides a bound import.
enum class Provenance : std::uint8_t {
    // Our implementation of the console API.
    Hle,
    // The host's own implementation (e.g. Windows API sets that behave the
    // same on console and PC).
    Host,
    // A DLL the title ships, mapped like the executable.
    Title,
};

struct Resolution {
    // Nobody implements it when false; the loader installs a reporting stub.
    bool found = false;
    std::size_t address = 0;
    Provenance provenance = Provenance::Hle;

    static Resolution missing() { return {}; }
    static Resolution at(std::size_t address, Provenance provenance) { return {true, address, provenance}; }
    friend bool operator==(const Resolution&, const Resolution&) = default;
};

// Supplies an address for each `dll!symbol` the title imports. `dll` is
// passed exactly as written in the image; implementations should compare
// case-insensitively.
class ImportResolver {
public:
    virtual ~ImportResolver() = default;
    virtual Resolution resolve(std::string_view dll, const pe::ImportSymbol& symbol) const = 0;
};

// ---------------------------------------------------------------- prepare

struct PrepareError {
    enum class Kind : std::uint8_t { Pe, Patch };
    Kind kind = Kind::Patch;
    pe::PeError pe{};
    std::string patch;

    std::string message() const;
};

using Hash = std::array<std::uint8_t, 32>;
// BLAKE3, as the `blake3` crate's `Hash::to_hex`.
std::string hash_hex(const Hash& hash);
Hash blake3_hash(std::span<const std::uint8_t> bytes);

// A patched copy of an image plus everything we need from the original.
struct PreparedImage {
    // Parsed from the *original* bytes: imports, TLS callbacks and entry
    // point as the title expects them.
    pe::ImageInfo info;
    // The patched bytes to hand to the Windows loader.
    std::vector<std::uint8_t> bytes;
    // BLAKE3 of the original bytes: identifies the exact build.
    Hash original_hash{};

    // File name for the patched copy, unique per original build.
    std::string file_name() const;
};

// Produces the patched copy. The changes are:
//
//  * `IMAGE_FILE_DLL` set, entry point cleared: the OS maps it like a DLL and
//    calls nothing;
//  * import directory points to its empty terminator and the bound-import
//    directory is cleared: we bind the original slots using `info.imports`;
//  * TLS callback pointer cleared: the OS still allocates static TLS for the
//    image, but callbacks only run when we call them (after binding); its
//    base relocation is made a no-op so the 0 survives a rebase;
//  * `FORCE_INTEGRITY` cleared, checksum zeroed: the copy is unsigned.
std::expected<PreparedImage, PrepareError> prepare(std::span<const std::uint8_t> original);

// ---------------------------------------------------------------- detour

struct DetourError {
    enum class Kind : std::uint8_t { Length, Displacement, OtherCode, NoRoom, Reach, Protect };
    Kind kind;
    std::size_t value;

    std::string message() const;
};
template <class T>
using DetourResult = std::expected<T, DetourError>;

// Puts `hook` in place of the function at `target`, whose first bytes are
// `displaced`, and stores in `original` what to call for the function as it
// was (same signature), before the first call can reach the hook.
// `rip_relative` holds the offsets in `displaced` of the 32-bit displacements
// of RIP-relative operands. On an error the function is as it was.
//
// `target` is the start of a function in mapped code whose first
// `displaced.size()` bytes are whole instructions that no branch targets and
// that hold no relative branch; `hook` has the function's signature and lives
// as long as the process; no thread is executing those bytes (the write over
// them is not atomic: detours go in before the title runs).
DetourResult<void> detour(std::size_t target, std::span<const std::uint8_t> displaced,
                          std::span<const std::size_t> rip_relative, std::size_t hook,
                          std::atomic<std::size_t>& original);

// Puts `hook` in place of the function at `target` for good: the function's
// entry jumps to the hook (directly, or through a relay in a page of ours when
// the hook is out of a 32-bit jump's reach) and nothing that can run the
// function as it was is kept. `entry` names the function's first bytes,
// compared with the image before anything is written, so another build is
// refused and not broken. On an error the function is as it was.
DetourResult<void> replace(std::size_t target, std::span<const std::uint8_t> entry, std::size_t hook);

// Makes the call at `target` (the five bytes `old`: `E8` and a 32-bit
// displacement) call `hook` in place of the function it named; the arguments
// and the return are the instruction's own. On an error the code is as it was.
DetourResult<void> call_site(std::size_t target, const std::array<std::uint8_t, 5>& old, std::size_t hook);

// `len` zeroed, writable bytes of ours that a 32-bit displacement in code near
// `target` reaches, for a table of the title's moved out of its image (`patch`
// then aims the instructions that address it). Never freed.
DetourResult<std::size_t> near_data(std::size_t target, std::size_t len);

// Writes `new_bytes` over the bytes `old` of title code at `target` (whole
// instructions of the same length). On an error the code is as it was.
DetourResult<void> patch(std::size_t target, std::span<const std::uint8_t> old,
                         std::span<const std::uint8_t> new_bytes);

// Puts `stub` (position-independent code that ends in `ret` and leaves every
// register the title's code at `target` still needs) in a page of ours near
// `target` and writes a call to it over the instructions `old` there (whole
// instructions, five bytes or more; what is left of them becomes no-ops).
DetourResult<void> call_stub(std::size_t target, std::span<const std::uint8_t> old,
                             std::span<const std::uint8_t> stub);

// ---------------------------------------------------------------- after

// Something of ours done right after one call in the title's code returns,
// whatever the function called takes and returns. The call (`E8 rel32`) is
// aimed at a stub that names the site and jumps to a thunk. See after.cpp.
using AfterFn = void (*)(std::size_t first_argument, std::size_t cookie);
DetourResult<void> call_after(std::size_t target, const std::array<std::uint8_t, 5>& old, AfterFn after,
                              std::size_t cookie);

// ---------------------------------------------------------------- relocate

// A range of the image's data to move.
struct Moved {
    // Where it is in the image, and its length there.
    std::uint32_t rva = 0;
    std::uint32_t len = 0;
    // The bytes it gets in the block of ours, `len` or more: the rest is
    // zeroes behind it.
    std::uint32_t room = 0;
    // How many instructions of the build address it.
    std::uint32_t sites = 0;
    // Instructions that reach it from an address outside it: the offset in
    // the image of each one's RIP-relative operand's instruction.
    std::span<const std::uint32_t> extra;
    // Displacements that reach it from a register holding an address outside
    // it: the offset in the image of each 32-bit field, and its value.
    std::span<const std::pair<std::uint32_t, std::int32_t>> fields;
};

struct MoveError {
    enum class Kind : std::uint8_t { Headers, Sites, Pointer, ImageRelative, Extra, NoRoom, Reach, Protect };
    Kind kind;
    // Sites, Pointer, ImageRelative, Extra: the range's index.
    std::size_t range = 0;
    // Sites: the range's RVA; Pointer, ImageRelative, Extra, Reach, Protect: the offset in the image.
    std::uint32_t at = 0;
    // Sites: the references found, and the count the caller gave.
    std::uint32_t found = 0;
    std::uint32_t expected = 0;
    // NoRoom: the bytes asked for.
    std::size_t bytes = 0;

    std::string message() const;
};

// Moves each range of `moved` to memory of ours near the image and aims the
// code that addresses it there. Returns where each range now is. On an error
// nothing was changed, but for `Protect`.
//
// `base` is the title's image, mapped, of the build `moved` was written for;
// no title code runs yet, and none has run that could have kept an address
// inside a range.
std::expected<std::vector<std::size_t>, MoveError> move_data(std::size_t base, std::span<const Moved> moved);

// The end of each function of `starts` (offsets in the image), from the
// image's function table, or for a leaf function (which the table does not
// have) from its first `ret`; nothing where neither gives one.
std::vector<std::optional<std::uint32_t>> function_ends(std::size_t base, std::span<const std::uint32_t> starts);

namespace detail {
struct Site {
    std::uint32_t field;
    std::size_t range;
};
struct Searched {
    std::vector<Site> sites;
    std::uint32_t lowest = 0;
    std::uint32_t highest = 0;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> code;  // [start, end)
};
std::expected<Searched, MoveError> search(std::size_t base, std::span<const Moved> moved);
}  // namespace detail

// ---------------------------------------------------------------- replay

// The most slots that can be added.
inline constexpr std::size_t MAX_ADDED = 16;

// A title function run again for threads the title was not built for. See
// replay.cpp.
DetourResult<void> detour_found(std::size_t target, std::size_t end, std::size_t hook,
                                std::atomic<std::size_t>& original);
// Says which TLS bytes the thunk and its helpers read: the title's TLS index,
// and the offsets of the flag and the index bytes in its block.
void replay_bytes(std::uint32_t tls_index, std::size_t flag_at, std::size_t index_at);
// The index bytes of the added slots' threads.
void replay_for(std::span<const std::uint8_t> index_bytes);
// Says where the three rows of the slots' dirty words are.
void replay_dirty(const std::array<std::size_t, 3>& rows);
// Calls run again since the process started.
std::size_t replayed();

struct ReplayFunction {
    std::size_t start;
    std::size_t end;
    // The dirty bits it sets in the added slots instead of running again, or 0.
    std::uint32_t dirty;
};
// Detours each function to the replay thunk. Returns the ones that could not
// be detoured, with why. `replay_bytes` is called first.
std::vector<std::pair<std::size_t, DetourError>> replay_install(std::span<const ReplayFunction> functions);

// ---------------------------------------------------------------- hooks

// The address of the title's watchdog heartbeat in the image at `base` whose
// original BLAKE3 is `hash`; nothing for another build.
std::optional<std::size_t> watchdog_heartbeat(std::size_t base, const Hash& hash);
// The address of the title's watchdog quit flag, when the watchdog's trap is
// where it was found; nothing for another build.
std::optional<std::size_t> watchdog_quit_flag(std::size_t base, const Hash& hash);

// ---------------------------------------------------------------- thunks

// What an unimplemented import does when called.
enum class UnimplementedPolicy : std::uint8_t {
    // Log, break into an attached debugger, then abort. The default: silently
    // continuing usually crashes later and further from the cause.
    Trap,
    // Log once per import and return 0. Useful to push through bring-up.
    ReturnZero,
};

// ---------------------------------------------------------------- tls

// The slot of the thread's TLS array that holds the title's static TLS block
// (`gs:[0x58]` then `[index]`). Nothing before the image is mapped, or if it
// has no static TLS.
std::optional<std::uint32_t> title_tls_index();

// ---------------------------------------------------------------- windows

struct MissingImport {
    std::string dll;
    std::string symbol;
    friend bool operator==(const MissingImport&, const MissingImport&) = default;
};

// Outcome of `LoadedImage::bind_imports`.
struct BindReport {
    std::size_t hle = 0;
    std::size_t host = 0;
    std::size_t title = 0;
    std::vector<MissingImport> missing;
};

// Why an address in an image could not be used for a hook.
struct SlotError {
    enum class Kind : std::uint8_t { OutsideImage, Misaligned, NotData, NotCode, Unwritable };
    Kind kind;
    std::uint32_t rva = 0;
    // Unwritable: the Windows error.
    std::uint32_t code = 0;

    std::string message() const;
};
template <class T>
using SlotResult = std::expected<T, SlotError>;

// A title image mapped into this process. A copy names the same mapping (no
// reference of its own): unload one copy only.
class LoadedImage {
public:
    std::size_t base() const { return reinterpret_cast<std::size_t>(module_); }
    // Parsed from the original image (imports, entry point, TLS callbacks).
    const pe::ImageInfo& info() const { return info_; }
    const std::filesystem::path& path() const { return path_; }

    // Address of an export of the image, if it has one by that name.
    std::optional<std::size_t> export_address(const std::string& name) const;
    // Address of an export, by name or ordinal.
    std::optional<std::size_t> export_symbol(const pe::ImportSymbol& symbol) const;

    // Fills every IAT slot of the image. Each import goes to `resolver`;
    // whatever it cannot resolve gets an unimplemented-import stub that
    // behaves according to `policy`.
    Result<BindReport> bind_imports(const ImportResolver& resolver, UnimplementedPolicy policy) const;

    // The IAT slot (RVA) of the import of a DLL whose name holds `dll` (any
    // case) and whose symbol name holds `symbol`, and the address it was
    // bound to; nothing if the image has no such import.
    std::optional<std::pair<std::uint32_t, std::size_t>> bound_import(std::string_view dll,
                                                                      std::string_view symbol) const;
    // Puts `hook` in the IAT slot `bound_import` finds, once imports are
    // bound; returns what the slot held (the function to call on). Nothing if
    // the image has no such import. The title must not run yet.
    Result<std::optional<std::size_t>> hook_import(std::string_view dll, std::string_view symbol,
                                                   std::size_t hook) const;

    // The address of the code at `rva`, in a code section.
    SlotResult<std::size_t> code_address(std::uint32_t rva) const;
    // The pointer in the slot at `rva`, read before a hook is placed there.
    SlotResult<std::size_t> read_pointer(std::uint32_t rva) const;
    // Puts `pointer` in the slot at `rva`, for a hook placed before the title runs.
    SlotResult<void> write_pointer(std::uint32_t rva, std::size_t pointer) const;

    // Calls the image's TLS callbacks with `reason` (e.g. `DLL_PROCESS_ATTACH`).
    // Runs title code. Imports must be bound first.
    void run_tls_callbacks(std::uint32_t reason) const;
    // Initialises a DLL as the Windows loader would: its TLS callbacks, then
    // `DllMain(DLL_PROCESS_ATTACH)`. From then on it hears of every thread
    // start and end.
    Result<void> attach() const;
    // `DLL_PROCESS_DETACH` as `FreeLibrary` sends it (TLS callbacks, then
    // `DllMain`); the image hears of no more threads.
    void detach() const;
    // Runs the image's TLS callbacks with `reason`, then, if `dll_main` and the
    // image is a DLL with an entry point, its `DllMain`, whose result is
    // returned. `reserved` is the entry points' third argument.
    std::optional<std::int32_t> notify(std::uint32_t reason, bool dll_main, void* reserved) const;
    // Unmaps the image. No title code may be running or run later, and no
    // pointer into the image may be used afterwards.
    void unload() const;

private:
    friend Result<LoadedImage> load(const PreparedImage&, const std::filesystem::path&);
    void* module_ = nullptr;
    std::filesystem::path path_;
    pe::ImageInfo info_;

    std::optional<bool> in_code(std::uint32_t rva, std::uint32_t len) const;
    SlotResult<std::size_t*> pointer_slot(std::uint32_t rva) const;
    void tls_callbacks(std::uint32_t reason, void* reserved) const;
    Result<void> write_slots(std::span<const std::pair<std::uint32_t, std::size_t>> slots) const;
};

// Writes the prepared copy into `dir` and maps it with the Windows loader.
// `dir` receives derived game data, so it must be outside the repository.
Result<LoadedImage> load(const PreparedImage& prepared, const std::filesystem::path& dir);

using TitleDlls = std::vector<std::pair<std::string, LoadedImage>>;

// Maps the DLLs the title ships in `title_dir` that `main` imports, directly
// or through each other, in initialisation order (dependencies first). Only
// DLL names `wanted` accepts are considered, so DLLs the host or our runtime
// provide stay with them. Imports are not bound.
Result<TitleDlls> load_title_dlls(const pe::ImageInfo& main, const std::filesystem::path& title_dir,
                                  const std::filesystem::path& cache_dir,
                                  const std::function<bool(const std::string&)>& wanted);
// Maps the DLL `name` from `title_dir` like `load_title_dlls` does, with the
// title DLLs it imports (dependencies first, `name` last); empty if `wanted`
// refuses it or the folder has no such file.
Result<TitleDlls> load_title_dll(const std::string& name, const std::filesystem::path& title_dir,
                                 const std::filesystem::path& cache_dir,
                                 const std::function<bool(const std::string&)>& wanted);

// Resolves through `inner`, then through the exports of the title's DLLs.
class WithTitleDlls final : public ImportResolver {
public:
    WithTitleDlls(const ImportResolver& inner, const TitleDlls& dlls) : inner_(inner), dlls_(dlls) {}
    Resolution resolve(std::string_view dll, const pe::ImportSymbol& symbol) const override;

private:
    const ImportResolver& inner_;
    const TitleDlls& dlls_;
};

// The thread `spawn_main` starts; join it for the entry point's result.
class MainThread {
public:
    MainThread(MainThread&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)), state_(std::move(other.state_)) {}
    MainThread(const MainThread&) = delete;
    MainThread& operator=(const MainThread&) = delete;
    MainThread& operator=(MainThread&&) = delete;
    ~MainThread();

    // Waits for the thread; its entry point's return, or why it did not run.
    Result<std::uint32_t> join();

    struct State;

private:
    friend Result<MainThread> spawn_main(std::shared_ptr<const LoadedImage>, TitleDlls, void (*)());
    MainThread(void* handle, std::shared_ptr<State> state) : handle_(handle), state_(std::move(state)) {}
    void* handle_;
    std::shared_ptr<State> state_;
};

// Starts the title: on a new thread with the stack size from the image header,
// attaches `dlls` in order (see `LoadedImage::attach`), runs the image's TLS
// callbacks (`DLL_PROCESS_ATTACH`), then its original entry point. `on_start`
// runs first on that thread, before any title code. Runs title code. Imports
// of the image and of `dlls` must be bound.
Result<MainThread> spawn_main(std::shared_ptr<const LoadedImage> image, TitleDlls dlls, void (*on_start)());

// ---------------------------------------------------------------- threads

// `DisableThreadLibraryCalls` for a title image; nothing if `base` is not one.
// Fails (false), as on Windows, for an image with static TLS.
std::optional<bool> disable_thread_calls(std::size_t base);

// ---------------------------------------------------------------- stacks

// Reads `LARP_STACKS` and, if set, starts a thread that prints every thread's
// stack at each listed time (seconds from now).
void dump_stacks_on_schedule();
// Prints every other thread's stack to stderr.
void dump_stacks();

// ---------------------------------------------------------------- crash

// Also appends every unhandled-exception report and terminate to `file`, so a
// crash can be read after the console is gone.
void log_crashes_to(std::filesystem::path file);
// Appends a failure that is not an exception (the host GPU's) to the crash
// log, with the title's last debug output, and prints it.
void log_crash(std::string_view text);
// Keeps a line of the title's debug output for the next crash report.
void note_title_output(std::string_view line);
// Installs the handlers; call once before running title code.
#ifdef LARP_DIAGNOSTICS
struct TlsWatchCounts {
    std::uint32_t threads_armed;
    std::uint32_t threads_not_set;
    std::uint32_t threads_not_firing;
    std::uint64_t hits;
    std::uint64_t small_hits;
};
TlsWatchCounts tls_watch_counts();
#endif
void report_crashes();
// For an unhandled-exception filter: reports the exception that is about to
// end the process, and appends it to the crash log.
void report_unhandled(const _EXCEPTION_POINTERS* info);
// `module+rva`, or the bare address.
std::string locate(std::size_t address);

// ---------------------------------------------------------------- callhook

namespace callhook {

// The general registers as the thunk saved them, lowest address first; `ret`
// is the return address on the stack (writable).
struct Regs {
    std::uint64_t r11, r10, r9, r8, rdx, rcx, rax, flags, ret;
};

// Called before the hooked code, with the saved registers.
using Before = void (*)(Regs*);
// Called when a function whose return an `after_stub` took returns: its `rax`,
// and the slot to write the real return address into.
using After = void (*)(std::uint64_t, std::uint64_t*);

// Whether `code` (5 bytes at address `site`) is `call target`.
bool is_call_to(std::span<const std::uint8_t> code, std::size_t site, std::size_t target);
// Redirects the `call target` at `site` to a thunk that runs `before`, then
// `target`. Refuses (and changes nothing) unless the 5 bytes there are that call.
Result<void> redirect_call(std::size_t site, std::size_t target, Before before);
// Turns the function entry at `entry`, whose first bytes must be `prologue`
// (whole instructions, position independent, at least 5 bytes), into a jump
// to a thunk that runs `before`, then the prologue, then the function from
// `entry + prologue.size()`. Refuses (and changes nothing) if the bytes differ.
Result<void> hook_entry(std::size_t entry, std::span<const std::uint8_t> prologue, Before before);
// Writes `new_bytes` over the code at `at` if the bytes there are `expected`.
Result<void> patch_bytes(std::size_t at, std::span<const std::uint8_t> expected,
                         std::span<const std::uint8_t> new_bytes);
// The address of a stub that calls `after`; one per routine, made once.
Result<std::size_t> after_stub(After after);

}  // namespace callhook

// ------------------------------------------------- console instructions

// Does the work of the instruction at `ctx.Rip` if it is one the console's
// processor has and this one may lack. Returns -1
// (`EXCEPTION_CONTINUE_EXECUTION`) when it did, `ctx` then holding the state
// the instruction would have left; 0 when it did not, `ctx` unchanged.
int emulate(_CONTEXT& ctx);

namespace detail {
// Whether the `clwb` write-back loop etc. of crash.cpp: see there.
}  // namespace detail

}  // namespace larp::loader
