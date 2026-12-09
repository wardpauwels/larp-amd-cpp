// Process-wide state the implementations need.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace larp::hle::runtime {

// Records where the title's main image is mapped. The title expects
// `GetModuleHandle(NULL)` and friends to return this, not our own exe.
void set_main_image(std::uintptr_t base);
std::optional<std::uintptr_t> main_image();

// Records the file a title image was mapped from: the title asks for its
// own path (`GetModuleFileName`) to find its data, and must not get our
// cache copy.
void set_image_path(std::uintptr_t base, const std::filesystem::path& path);
// Forgets a title image that was unmapped again.
void forget_image(std::uintptr_t base);
std::optional<std::filesystem::path> image_path(std::uintptr_t base);
// The title image whose original file is called `file` (any case).
std::optional<std::uintptr_t> image_named(std::string_view file);

// Maps a title DLL the title loads itself (`LoadLibrary`) and returns its
// base: `ok(nullopt)` if `file` is not one of the title's DLLs.
struct TitleDllResult {
    std::optional<std::uintptr_t> base;
    std::optional<std::string> error; // set: the Err of the Rust Result
};
using TitleDllLoader = std::function<TitleDllResult(std::string_view)>;
// Set once, by whoever mapped the title; later calls are ignored.
void set_title_dll_loader(TitleDllLoader loader);
TitleDllResult load_title_dll(std::string_view file);

// What the title's manifest (`MicrosoftGame.config` beside its executable)
// says about it, and where its persistent local storage lives.
struct Title {
    std::uint32_t id = 0;
    // The store's product id (empty if the manifest has none).
    std::string store_id;
    // Persistent local storage: our folder for it and the title's quota.
    // Game saves live beside it (`saves`).
    std::filesystem::path storage;
    std::uint64_t storage_bytes = 0;

    friend bool operator==(const Title&, const Title&) = default;

    // Id, store id and storage quota from the manifest (zero or empty where
    // it has none); the storage folder is left for the caller.
    static Title from_manifest(std::string_view text);
    // Where game saves live: next to persistent local storage, under the
    // data directory, never the cache.
    std::filesystem::path saves() const;
    // The layer's settings file for the title (`settings`): beside the saves.
    std::filesystem::path settings_file() const;
};

// `PathBuf::with_file_name`.
std::filesystem::path with_file_name(const std::filesystem::path& p, std::wstring_view name);

void set_title(Title title);
// The running title; the default (id 0, no storage) until set.
Title title();

// Gives the process the console's millisecond timers.
void use_console_timers();

} // namespace larp::hle::runtime
