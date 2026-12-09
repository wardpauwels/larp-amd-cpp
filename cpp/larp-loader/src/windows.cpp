// Loading a prepared image as a real Windows module and binding it.
#include <algorithm>
#include <cstring>
#include <format>
#include <set>

#include "internal.hpp"
#include "larp/core/logging.hpp"
#include "larp/core/path.hpp"
#include "larp/core/policy.hpp"

namespace larp::loader {

namespace path = core::path;
namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t SCN_MEM_EXECUTE = 0x2000'0000;

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

// `std::fs::read`.
std::expected<std::vector<std::uint8_t>, std::uint32_t> read_file(const fs::path& p) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return std::unexpected(GetLastError());
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size.QuadPart));
    std::size_t done = 0;
    while (done < out.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, 1u << 30));
        if (!ReadFile(f, out.data() + done, want, &got, nullptr)) {
            const DWORD e = GetLastError();
            CloseHandle(f);
            return std::unexpected(e);
        }
        if (got == 0) {
            break;
        }
        done += got;
    }
    CloseHandle(f);
    out.resize(done);
    return out;
}

// `std::fs::write`: create or truncate, then write everything.
std::uint32_t write_file(const fs::path& p, std::span<const std::uint8_t> bytes) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    std::size_t done = 0;
    while (done < bytes.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1u << 30));
        if (!WriteFile(f, bytes.data() + done, want, &wrote, nullptr)) {
            const DWORD e = GetLastError();
            CloseHandle(f);
            return e;
        }
        if (wrote == 0) {
            CloseHandle(f);
            return path::WRITE_ZERO;
        }
        done += wrote;
    }
    CloseHandle(f);
    return 0;
}

Result<void> write_if_changed(const fs::path& file, std::span<const std::uint8_t> bytes) {
    if (auto existing = read_file(file); existing && existing->size() == bytes.size() &&
                                         std::memcmp(existing->data(), bytes.data(), bytes.size()) == 0) {
        return {};
    }
    fs::path tmp = file;
    tmp.replace_extension(L"tmp");
    if (std::uint32_t e = write_file(tmp, bytes)) {
        return std::unexpected(Error(path::io_error(e)).context("writing " + path::display(tmp)));
    }
    if (std::uint32_t e = path::rename(tmp, file)) {
        return std::unexpected(Error(path::io_error(e)).context("renaming to " + path::display(file)));
    }
    return {};
}

// Protects and restores each slot on its own: import tables can sit in
// sections with different protections (delay-load tables in `.didat`).
SlotResult<void> write_slot(std::size_t* slot, std::uint32_t rva, std::size_t value) {
    DWORD old = 0;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
        return std::unexpected(SlotError{SlotError::Kind::Unwritable, rva, GetLastError()});
    }
    *reinterpret_cast<volatile std::size_t*>(slot) = value;
    DWORD ignored = 0;
    VirtualProtect(slot, 8, old, &ignored);
    return {};
}

Result<void> map_dll(const std::string& name_in, const fs::path& title_dir, const fs::path& cache_dir,
                     const std::function<bool(const std::string&)>& wanted, std::set<std::string>& seen,
                     TitleDlls& loaded);

Result<void> map_imports(const pe::ImageInfo& info, const fs::path& title_dir, const fs::path& cache_dir,
                         const std::function<bool(const std::string&)>& wanted, std::set<std::string>& seen,
                         TitleDlls& loaded) {
    for (const auto* list : {&info.imports, &info.delay_imports}) {
        for (const auto& module : *list) {
            if (auto r = map_dll(module.dll, title_dir, cache_dir, wanted, seen, loaded); !r) {
                return r;
            }
        }
    }
    return {};
}

Result<void> map_dll(const std::string& name_in, const fs::path& title_dir, const fs::path& cache_dir,
                     const std::function<bool(const std::string&)>& wanted, std::set<std::string>& seen,
                     TitleDlls& loaded) {
    const std::string name = lower_ascii(name_in);
    const fs::path file = path::join(title_dir, name);
    if (!seen.insert(name).second || !wanted(name) || !path::is_file(file)) {
        return {};
    }
    auto original = read_file(file);
    if (!original) {
        return std::unexpected(Error(path::io_error(original.error())).context("reading " + path::display(file)));
    }
    auto prepared = prepare(*original);
    if (!prepared) {
        return std::unexpected(Error(prepared.error().message()).context("preparing " + path::display(file)));
    }
    auto image = load(*prepared, cache_dir);
    if (!image) {
        return std::unexpected(std::move(image.error()).context("loading " + path::display(file)));
    }
    if (auto r = map_imports(image->info(), title_dir, cache_dir, wanted, seen, loaded); !r) {
        return r;
    }
    loaded.emplace_back(name, std::move(*image));
    return {};
}

}  // namespace

std::string SlotError::message() const {
    switch (kind) {
        case Kind::OutsideImage:
            return std::format("{:#x} is outside the image", rva);
        case Kind::Misaligned:
            return std::format("the pointer slot at {:#x} is not 8-byte aligned", rva);
        case Kind::NotData:
            return std::format("the pointer slot at {:#x} is not in a data section", rva);
        case Kind::NotCode:
            return std::format("{:#x} is not in a code section", rva);
        case Kind::Unwritable:
            return std::format("the page of the slot at {:#x} could not be made writable: {}", rva,
                               core::rust::os_error(code));
    }
    return {};
}

Result<LoadedImage> load(const PreparedImage& prepared, const fs::path& dir) {
    if (auto ok = core::ensure_outside_repo(dir); !ok) {
        return std::unexpected(ok.error().to_error());
    }
    if (std::uint32_t e = path::create_dir_all(dir)) {
        return std::unexpected(Error(path::io_error(e)).context("creating " + path::display(dir)));
    }
    const fs::path file = path::join(dir, prepared.file_name());
    if (auto r = write_if_changed(file, prepared.bytes); !r) {
        return std::unexpected(std::move(r.error()));
    }

    // The image has no entry point and no imports, so loading it runs no title code.
    HMODULE module = LoadLibraryExW(file.c_str(), nullptr, 0);
    if (!module) {
        return std::unexpected(Error(std::format(
            "LoadLibraryExW({}) failed: {}{}", path::display(file), detail::last_error_text(),
            prepared.info.has_relocations ? "" : " (image has no relocations; its preferred base may be taken)")));
    }
    LoadedImage loaded;
    loaded.module_ = module;
    loaded.path_ = file;
    loaded.info_ = prepared.info;
    // A DLL indexes its TLS properly; only an exe assumes index 0.
    if (!loaded.info_.is_dll()) {
        // Just mapped, and no title code has run.
        if (auto r = detail::tls_redirect(loaded.base(), loaded.info_); !r) {
            return std::unexpected(std::move(r.error()));
        }
    }
    core::logging::debug("larp_loader::windows",
                         {core::logging::debug_field("base", std::format("{:#x}", loaded.base())),
                          core::logging::debug_field("preferred", std::format("{:#x}", loaded.info_.image_base)),
                          core::logging::display("path", path::display(loaded.path_))},
                         "image mapped");
    detail::threads_mapped(loaded);
    return loaded;
}

Result<TitleDlls> load_title_dlls(const pe::ImageInfo& main, const fs::path& title_dir, const fs::path& cache_dir,
                                  const std::function<bool(const std::string&)>& wanted) {
    TitleDlls loaded;
    std::set<std::string> seen;
    if (auto r = map_imports(main, title_dir, cache_dir, wanted, seen, loaded); !r) {
        return std::unexpected(std::move(r.error()));
    }
    return loaded;
}

Result<TitleDlls> load_title_dll(const std::string& name, const fs::path& title_dir, const fs::path& cache_dir,
                                 const std::function<bool(const std::string&)>& wanted) {
    TitleDlls loaded;
    std::set<std::string> seen;
    if (auto r = map_dll(name, title_dir, cache_dir, wanted, seen, loaded); !r) {
        return std::unexpected(std::move(r.error()));
    }
    return loaded;
}

Resolution WithTitleDlls::resolve(std::string_view dll, const pe::ImportSymbol& symbol) const {
    Resolution found = inner_.resolve(dll, symbol);
    if (found.found) {
        return found;
    }
    for (const auto& [name, image] : dlls_) {
        if (core::rust::eq_ignore_ascii_case(name, dll)) {
            if (auto address = image.export_symbol(symbol)) {
                return Resolution::at(*address, Provenance::Title);
            }
            return Resolution::missing();
        }
    }
    return Resolution::missing();
}

std::optional<std::size_t> LoadedImage::export_address(const std::string& name) const {
    if (name.find('\0') != std::string::npos) {
        return std::nullopt;
    }
    FARPROC f = GetProcAddress(static_cast<HMODULE>(module_), name.c_str());
    if (!f) {
        return std::nullopt;
    }
    return reinterpret_cast<std::size_t>(f);
}

std::optional<std::size_t> LoadedImage::export_symbol(const pe::ImportSymbol& symbol) const {
    if (auto* n = std::get_if<pe::ImportByName>(&symbol)) {
        return export_address(n->name);
    }
    // MAKEINTRESOURCE-style ordinal lookup on a valid module.
    FARPROC f = GetProcAddress(static_cast<HMODULE>(module_),
                               reinterpret_cast<LPCSTR>(static_cast<std::size_t>(std::get<pe::ImportByOrdinal>(symbol).ordinal)));
    if (!f) {
        return std::nullopt;
    }
    return reinterpret_cast<std::size_t>(f);
}

Result<BindReport> LoadedImage::bind_imports(const ImportResolver& resolver, UnimplementedPolicy policy) const {
    BindReport report;
    std::vector<std::pair<std::uint32_t, std::size_t>> slots;
    slots.reserve(info_.import_count());
    struct Unresolved {
        std::uint32_t slot;
        const std::string* dll;
        const pe::ImportSymbol* symbol;
    };
    std::vector<Unresolved> unresolved;

    // Delay-load slots are bound eagerly too, so the title's own delay-load
    // helper (which would ask the host) never runs.
    for (const auto* list : {&info_.imports, &info_.delay_imports}) {
        for (const auto& module : *list) {
            for (const auto& entry : module.entries) {
                const Resolution r = resolver.resolve(module.dll, entry.symbol);
                if (r.found) {
                    switch (r.provenance) {
                        case Provenance::Hle: ++report.hle; break;
                        case Provenance::Host: ++report.host; break;
                        case Provenance::Title: ++report.title; break;
                    }
                    slots.emplace_back(entry.iat_slot_rva, r.address);
                } else {
                    unresolved.push_back({entry.iat_slot_rva, &module.dll, &entry.symbol});
                }
            }
        }
    }

    if (!unresolved.empty()) {
        auto block = detail::ThunkBlock::create(unresolved.size());
        if (!block) {
            return std::unexpected(std::move(block.error()));
        }
        for (const auto& u : unresolved) {
            // Leaked: lives as long as the process.
            auto* site = new detail::ImportSite{*u.dll, pe::to_string(*u.symbol), policy};
            auto address = block->emit(site);
            if (!address) {
                return std::unexpected(std::move(address.error()));
            }
            slots.emplace_back(u.slot, *address);
            report.missing.push_back({site->dll, site->symbol});
        }
        if (auto r = block->seal(); !r) {
            return std::unexpected(std::move(r.error()));
        }
    }

    if (auto r = write_slots(slots); !r) {
        return std::unexpected(std::move(r.error()));
    }
    return report;
}

std::optional<std::pair<std::uint32_t, std::size_t>> LoadedImage::bound_import(std::string_view dll,
                                                                               std::string_view symbol) const {
    const std::string wanted = lower_ascii(std::string(dll));
    for (const auto& m : info_.imports) {
        if (lower_ascii(m.dll).find(wanted) == std::string::npos) {
            continue;
        }
        for (const auto& e : m.entries) {
            if (auto* n = std::get_if<pe::ImportByName>(&e.symbol); n && n->name.find(symbol) != std::string::npos) {
                // The parser only yields slots inside the image, which are
                // readable once mapped.
                const auto* slot = reinterpret_cast<const volatile std::uint64_t*>(base() + e.iat_slot_rva);
                return std::pair<std::uint32_t, std::size_t>(e.iat_slot_rva, static_cast<std::size_t>(*slot));
            }
        }
    }
    return std::nullopt;
}

Result<std::optional<std::size_t>> LoadedImage::hook_import(std::string_view dll, std::string_view symbol,
                                                           std::size_t hook) const {
    auto bound = bound_import(dll, symbol);
    if (!bound) {
        return std::optional<std::size_t>{};
    }
    const std::pair<std::uint32_t, std::size_t> slot{bound->first, hook};
    if (auto r = write_slots(std::span(&slot, 1)); !r) {
        return std::unexpected(std::move(r.error()));
    }
    return std::optional<std::size_t>(bound->second);
}

std::optional<bool> LoadedImage::in_code(std::uint32_t rva, std::uint32_t len) const {
    const std::uint64_t end = std::uint64_t{rva} + len;
    if (end > UINT32_MAX) {
        return std::nullopt;
    }
    for (const auto& section : info_.sections) {
        const std::uint64_t section_end = std::uint64_t{section.rva} + section.virtual_size;
        if (section_end <= UINT32_MAX && rva >= section.rva && end <= section_end) {
            return (section.characteristics & SCN_MEM_EXECUTE) != 0;
        }
    }
    return std::nullopt;
}

SlotResult<std::size_t*> LoadedImage::pointer_slot(std::uint32_t rva) const {
    if (!(std::uint64_t{rva} + 8 <= info_.size_of_image)) {
        return std::unexpected(SlotError{SlotError::Kind::OutsideImage, rva});
    }
    if (rva % 8 != 0) {
        return std::unexpected(SlotError{SlotError::Kind::Misaligned, rva});
    }
    if (in_code(rva, 8) != std::optional<bool>(false)) {
        return std::unexpected(SlotError{SlotError::Kind::NotData, rva});
    }
    return reinterpret_cast<std::size_t*>(base() + rva);
}

SlotResult<std::size_t> LoadedImage::code_address(std::uint32_t rva) const {
    if (rva >= info_.size_of_image) {
        return std::unexpected(SlotError{SlotError::Kind::OutsideImage, rva});
    }
    if (in_code(rva, 1) != std::optional<bool>(true)) {
        return std::unexpected(SlotError{SlotError::Kind::NotCode, rva});
    }
    return base() + rva;
}

SlotResult<std::size_t> LoadedImage::read_pointer(std::uint32_t rva) const {
    auto slot = pointer_slot(rva);
    if (!slot) {
        return std::unexpected(slot.error());
    }
    return *reinterpret_cast<const volatile std::size_t*>(*slot);
}

SlotResult<void> LoadedImage::write_pointer(std::uint32_t rva, std::size_t pointer) const {
    auto slot = pointer_slot(rva);
    if (!slot) {
        return std::unexpected(slot.error());
    }
    return write_slot(*slot, rva, pointer);
}

Result<void> LoadedImage::write_slots(std::span<const std::pair<std::uint32_t, std::size_t>> slots) const {
    for (const auto& [rva, address] : slots) {
        auto* slot = reinterpret_cast<std::uint64_t*>(base() + rva);
        DWORD old = 0;
        if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
            return std::unexpected(
                Error(std::format("VirtualProtect(IAT slot {:#x}) failed: {}", rva, detail::last_error_text())));
        }
        // Inside the image, now writable, 8-byte aligned by the PE format.
        *reinterpret_cast<volatile std::uint64_t*>(slot) = address;
        DWORD ignored = 0;
        VirtualProtect(slot, 8, old, &ignored);
    }
    return {};
}

void LoadedImage::run_tls_callbacks(std::uint32_t reason) const { tls_callbacks(reason, nullptr); }

void LoadedImage::tls_callbacks(std::uint32_t reason, void* reserved) const {
    if (!info_.tls) {
        return;
    }
    for (std::uint32_t rva : info_.tls->callback_rvas) {
        using TlsCallback = void(__stdcall*)(void*, std::uint32_t, void*);
        // The RVA came from the image's own TLS directory.
        auto callback = reinterpret_cast<TlsCallback>(base() + rva);
        callback(module_, reason, reserved);
    }
}

Result<void> LoadedImage::attach() const {
    if (notify(dll_process_attach, true, nullptr) == std::optional<std::int32_t>(0)) {
        return std::unexpected(Error("DllMain returned FALSE"));
    }
    detail::threads_attached(base());
    return {};
}

void LoadedImage::detach() const {
    detail::threads_detached(base());
    notify(dll_process_detach, true, nullptr);
}

std::optional<std::int32_t> LoadedImage::notify(std::uint32_t reason, bool dll_main, void* reserved) const {
    tls_callbacks(reason, reserved);
    if (!dll_main || !info_.is_dll() || info_.entry_rva == 0) {
        return std::nullopt;
    }
    using DllMain = std::int32_t(__stdcall*)(void*, std::uint32_t, void*);
    // The entry RVA came from the original image header.
    auto entry = reinterpret_cast<DllMain>(base() + info_.entry_rva);
    return entry(module_, reason, reserved);
}

void LoadedImage::unload() const {
    detail::threads_unmapped(base());
    FreeLibrary(static_cast<HMODULE>(module_));
}

// ------------------------------------------------------------ the main thread

struct MainThread::State {
    std::shared_ptr<const LoadedImage> image;
    TitleDlls dlls;
    void (*on_start)();
    Result<std::uint32_t> result = std::unexpected(Error("the title's thread has not finished"));
};

namespace {

DWORD WINAPI main_thread(LPVOID p) {
    // The thread's own reference to its state: it outlives a dropped `MainThread`.
    std::unique_ptr<std::shared_ptr<MainThread::State>> own(static_cast<std::shared_ptr<MainThread::State>*>(p));
    MainThread::State* state = own->get();
    SetThreadDescription(GetCurrentThread(), L"title-main");
    state->on_start();
#ifdef LARP_DIAGNOSTICS
    detail::arm_tls_watch();
#endif
    for (const auto& [name, dll] : state->dlls) {
        if (auto r = dll.attach(); !r) {
            state->result = std::unexpected(std::move(r.error()).context("attaching " + name));
            return 0;
        }
    }
    state->image->run_tls_callbacks(dll_process_attach);
    detail::threads_attached(state->image->base());
    using Entry = std::uint32_t(__stdcall*)(void*);
    // The entry RVA came from the original image header.
    auto entry = reinterpret_cast<Entry>(state->image->base() + state->image->info().entry_rva);
    state->result = entry(nullptr);
    return 0;
}

}  // namespace

MainThread::~MainThread() {
    if (handle_) {
        CloseHandle(handle_);
    }
}

Result<std::uint32_t> MainThread::join() {
    if (handle_) {
        WaitForSingleObject(handle_, INFINITE);
        CloseHandle(handle_);
        handle_ = nullptr;
    }
    return state_->result;
}

Result<MainThread> spawn_main(std::shared_ptr<const LoadedImage> image, TitleDlls dlls, void (*on_start)()) {
    if (image->info().entry_rva == 0) {
        return std::unexpected(Error("image has no entry point"));
    }
    const std::uint64_t reserve = std::max<std::uint64_t>(image->info().stack_reserve, std::uint64_t{1} << 20);
    auto state = std::make_shared<MainThread::State>();
    state->image = std::move(image);
    state->dlls = std::move(dlls);
    state->on_start = on_start;
    // The thread's stack is a reservation of the size the image asks for.
    auto* own = new std::shared_ptr<MainThread::State>(state);
    HANDLE thread = CreateThread(nullptr, static_cast<SIZE_T>(reserve), main_thread, own,
                                 STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) {
        delete own;
        return std::unexpected(Error(detail::last_error_text()).context("spawning title main thread"));
    }
    return MainThread(thread, std::move(state));
}

}  // namespace larp::loader
