// Native mod DLL/ASI loader and MFG Unlocker loader for `larp`.
//
// - `LARP_MFG_UNLOCKER=1` or `LARP_MFG_UNLOCKER_DLL=<path>`: loads MFG
//   Unlocker (`winmm.dll`) before the D3D12 device or Streamline initializes,
//   unlocking DLSS Frame Generation / MFG on RTX 30-series GPUs.
// - Built-in `mods\` loader: loads every `.dll` / `.asi` in `<larp-root>\mods`,
//   `<exe-dir>\mods`, and `%LOCALAPPDATA%\larp\mods` (deduplicated by
//   filename). Set `LARP_NO_MODS=1` to disable.
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <set>

#include "app.hpp"
#include "larp/core/logging.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::app::mods {

namespace rust = core::rust;
namespace logging = core::logging;

namespace {

constexpr std::string_view TARGET = "larp::mods";
std::atomic<bool> MFG_LOADED{false};

// 0, or the Windows error code.
std::uint32_t load_library(const path& p) {
    HMODULE handle = LoadLibraryW(p.c_str());
    if (handle == nullptr) {
        return GetLastError();
    }
    return 0;
}

bool env_is_one(const char* name) {
    auto v = rust::env_var(name);
    return v && rust::trim(*v) == "1";
}

std::optional<path> find_mfg_dll() {
    if (auto explicit_dll = rust::env_var_os(L"LARP_MFG_UNLOCKER_DLL"); explicit_dll && !explicit_dll->empty()) {
        return path(*explicit_dll);
    }
    if (!env_is_one("LARP_MFG_UNLOCKER")) {
        return std::nullopt;
    }
    std::vector<path> candidates;
    if (auto exe = current_exe()) {
        if (auto bin_dir = parent(*exe)) {
            candidates.push_back(join(join(*bin_dir, "mfg"), "winmm.dll"));
            if (auto root = parent(*bin_dir)) {
                candidates.push_back(join(join(*root, "mfg"), "winmm.dll"));
            }
        }
    }
    if (auto local = rust::env_var_os(L"LOCALAPPDATA")) {
        path l(*local);
        candidates.push_back(join(join(join(l, "larp"), "mfg"), "winmm.dll"));
        candidates.push_back(join(join(join(l, "darner"), "mfg"), "winmm.dll"));
    }
    for (const path& c : candidates) {
        if (core::path::is_file(c)) {
            return c;
        }
    }
    return std::nullopt;
}

} // namespace

bool mfg_loaded() { return MFG_LOADED.load(std::memory_order_relaxed); }

void load_mfg() {
    auto dll = find_mfg_dll();
    if (!dll) {
        if (env_is_one("LARP_MFG_UNLOCKER")) {
            logging::warn(TARGET,
                          "LARP_MFG_UNLOCKER=1 set, but winmm.dll was not found in mfg\\, %LOCALAPPDATA%\\larp\\mfg\\, "
                          "or %LOCALAPPDATA%\\darner\\mfg\\");
        }
        return;
    }
    std::uint32_t code = load_library(*dll);
    if (code == 0) {
        MFG_LOADED.store(true, std::memory_order_relaxed);
        logging::info(TARGET, {logging::display("path", display(*dll))}, "MFG Unlocker loaded (Backspace opens its menu)");
        eprintln("MFG Unlocker loaded ({}). Backspace opens its menu.", display(*dll));
    } else {
        logging::warn(TARGET, {logging::display("path", display(*dll)), logging::field("error", code)},
                      "MFG Unlocker failed to load");
        eprintln("MFG Unlocker did not load (Windows error {}): running without it.", code);
    }
}

void load_mods() {
    if (env_is_one("LARP_NO_MODS")) {
        return;
    }
    std::vector<path> dirs;
    if (auto exe = current_exe()) {
        if (auto bin_dir = parent(*exe)) {
            if (auto root = parent(*bin_dir)) {
                dirs.push_back(join(*root, "mods"));
            }
            dirs.push_back(join(*bin_dir, "mods"));
        }
    }
    if (auto local = rust::env_var_os(L"LOCALAPPDATA")) {
        dirs.push_back(join(join(path(*local), "larp"), "mods"));
    }

    std::set<std::string> seen_names;
    std::vector<path> dlls;
    for (const path& dir : dirs) {
        std::error_code ec;
        std::filesystem::directory_iterator it(dir, ec);
        if (ec) {
            continue;
        }
        std::vector<path> found;
        for (; it != std::filesystem::directory_iterator(); it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            path p = join(dir, it->path().filename().native());
            if (!core::path::is_file(p)) {
                continue;
            }
            auto ext = extension(p);
            if (!ext) {
                continue;
            }
            std::string e = rust::from_utf16_lossy(*ext);
            // `OsStr::eq_ignore_ascii_case` on the extension itself.
            if (rust::eq_ignore_ascii_case(e, "dll") || rust::eq_ignore_ascii_case(e, "asi")) {
                found.push_back(std::move(p));
            }
        }
        std::stable_sort(found.begin(), found.end(),
                         [](const path& a, const path& b) { return wtf8_less(a.native(), b.native()); });
        for (path& p : found) {
            if (auto name = file_name(p)) {
                if (seen_names.insert(ascii_lower(rust::from_utf16_lossy(*name))).second) {
                    dlls.push_back(std::move(p));
                }
            }
        }
    }

    for (const path& dll : dlls) {
        std::string name = rust::from_utf16_lossy(file_stem(dll).value_or(L""));
        std::uint32_t code = load_library(dll);
        if (code == 0) {
            logging::info(TARGET, {logging::display("mod_name", name), logging::display("path", display(dll))},
                          "mod loaded");
            eprintln("Mod {} loaded ({}).", name, display(dll));
        } else {
            logging::warn(TARGET,
                          {logging::display("mod_name", name), logging::display("path", display(dll)),
                           logging::field("error", code)},
                          "mod failed to load");
            eprintln("Mod {} did not load (Windows error {}): running without it.", name, code);
        }
    }
}

} // namespace larp::app::mods
