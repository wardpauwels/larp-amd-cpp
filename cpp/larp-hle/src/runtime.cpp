#include "larp/hle/runtime.hpp"

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

#include "larp/core/path.hpp"
#include "larp/core/rust.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

namespace larp::hle::runtime {

namespace fs = std::filesystem;
namespace rust = core::rust;
namespace cpath = core::path;

namespace {

std::atomic<std::uintptr_t> MAIN_IMAGE_BASE{0};

std::mutex IMAGE_LOCK;
std::vector<std::pair<std::uintptr_t, fs::path>> IMAGE_PATHS;

std::optional<TitleDllLoader> TITLE_DLL_LOADER;
std::mutex TITLE_LOCK;
std::optional<Title> TITLE;

} // namespace

void set_main_image(std::uintptr_t base) { MAIN_IMAGE_BASE.store(base, std::memory_order_release); }

std::optional<std::uintptr_t> main_image() {
    auto base = MAIN_IMAGE_BASE.load(std::memory_order_acquire);
    if (base == 0) {
        return std::nullopt;
    }
    return base;
}

void set_image_path(std::uintptr_t base, const fs::path& path) {
    // `std::path::absolute`.
    fs::path absolute = path;
    {
        std::wstring buffer(32768, L'\0');
        DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
        if (n != 0 && n < buffer.size()) {
            buffer.resize(n);
            absolute = buffer;
        }
    }
    std::lock_guard guard(IMAGE_LOCK);
    std::erase_if(IMAGE_PATHS, [&](const auto& e) { return e.first == base; });
    IMAGE_PATHS.emplace_back(base, std::move(absolute));
}

void forget_image(std::uintptr_t base) {
    std::lock_guard guard(IMAGE_LOCK);
    std::erase_if(IMAGE_PATHS, [&](const auto& e) { return e.first == base; });
}

std::optional<fs::path> image_path(std::uintptr_t base) {
    std::lock_guard guard(IMAGE_LOCK);
    for (const auto& [b, p] : IMAGE_PATHS) {
        if (b == base) {
            return p;
        }
    }
    return std::nullopt;
}

std::optional<std::uintptr_t> image_named(std::string_view file) {
    std::lock_guard guard(IMAGE_LOCK);
    std::wstring wanted = rust::to_utf16(file);
    for (const auto& [b, p] : IMAGE_PATHS) {
        auto name = cpath::file_name(p.native());
        if (!name) {
            continue;
        }
        // `OsStr::eq_ignore_ascii_case`.
        if (name->size() != wanted.size()) {
            continue;
        }
        bool same = true;
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            wchar_t a = (*name)[i];
            wchar_t c = wanted[i];
            if (a >= L'A' && a <= L'Z') {
                a = static_cast<wchar_t>(a + 32);
            }
            if (c >= L'A' && c <= L'Z') {
                c = static_cast<wchar_t>(c + 32);
            }
            if (a != c) {
                same = false;
                break;
            }
        }
        if (same) {
            return b;
        }
    }
    return std::nullopt;
}

void set_title_dll_loader(TitleDllLoader loader) {
    std::lock_guard guard(TITLE_LOCK);
    if (!TITLE_DLL_LOADER) {
        TITLE_DLL_LOADER = std::move(loader);
    }
}

TitleDllResult load_title_dll(std::string_view file) {
    TitleDllLoader loader;
    {
        std::lock_guard guard(TITLE_LOCK);
        if (!TITLE_DLL_LOADER) {
            return {};
        }
        loader = *TITLE_DLL_LOADER;
    }
    return loader(file);
}

namespace {

// Each element of an XML text as its path from the root (`Game/TitleId`)
// and its trimmed text up to the first child, the predefined entities
// decoded; comments, CDATA sections, declarations and attributes are
// skipped.
std::vector<std::pair<std::string, std::string>> elements(std::string_view text) {
    std::vector<std::pair<std::string, std::string>> out;
    std::vector<std::string_view> path;
    std::string_view rest = text;
    for (;;) {
        std::size_t open = rest.find('<');
        if (open == std::string_view::npos) {
            break;
        }
        rest = rest.substr(open);
        std::size_t end;
        if (rest.starts_with("<!--")) {
            std::size_t e = rest.find("-->");
            if (e == std::string_view::npos) {
                break;
            }
            end = e + 3;
        } else if (rest.starts_with("<![CDATA[")) {
            std::size_t e = rest.find("]]>");
            if (e == std::string_view::npos) {
                break;
            }
            end = e + 3;
        } else {
            std::size_t e = rest.find('>');
            if (e == std::string_view::npos) {
                break;
            }
            end = e + 1;
        }
        std::string_view tag = rest.substr(1, end - 2);
        rest = rest.substr(end);
        if (tag.starts_with('!') || tag.starts_with('?')) {
            continue;
        }
        if (tag.starts_with('/')) {
            std::string_view name = rust::trim(tag.substr(1));
            for (std::size_t i = path.size(); i-- > 0;) {
                if (path[i] == name) {
                    path.resize(i);
                    break;
                }
            }
            continue;
        }
        bool closed = tag.ends_with('/');
        std::string_view trimmed = tag;
        while (trimmed.ends_with('/')) {
            trimmed.remove_suffix(1);
        }
        // `split_whitespace().next()`.
        std::string_view name;
        {
            std::size_t pos = 0;
            std::size_t start = std::string_view::npos;
            while (pos < trimmed.size()) {
                std::size_t at = pos;
                char32_t c = rust::next_char(trimmed, pos);
                if (rust::is_whitespace(c)) {
                    if (start != std::string_view::npos) {
                        name = trimmed.substr(start, at - start);
                        break;
                    }
                } else if (start == std::string_view::npos) {
                    start = at;
                }
            }
            if (name.empty() && start != std::string_view::npos) {
                name = trimmed.substr(start);
            }
        }
        path.push_back(name);
        std::size_t next = rest.find('<');
        std::string_view body = rust::trim(rest.substr(0, next == std::string_view::npos ? rest.size() : next));
        std::string decoded(body);
        static constexpr std::pair<std::string_view, std::string_view> entities[] = {
            {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}};
        for (const auto& [entity, c] : entities) {
            std::string replaced;
            std::size_t at = 0;
            for (;;) {
                std::size_t f = decoded.find(entity, at);
                if (f == std::string::npos) {
                    break;
                }
                replaced.append(decoded, at, f - at);
                replaced.append(c);
                at = f + entity.size();
            }
            replaced.append(decoded, at, std::string::npos);
            decoded = std::move(replaced);
        }
        std::string joined;
        for (std::size_t i = 0; i < path.size(); ++i) {
            if (i) {
                joined += '/';
            }
            joined += path[i];
        }
        out.emplace_back(std::move(joined), std::move(decoded));
        if (closed) {
            path.pop_back();
        }
    }
    return out;
}

// `u32::from_str_radix(s, 16)`.
std::optional<std::uint32_t> parse_hex_u32(std::string_view s) {
    if (s.starts_with('+')) {
        s.remove_prefix(1);
    }
    if (s.empty()) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (char c : s) {
        int d;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            d = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            d = c - 'A' + 10;
        } else {
            return std::nullopt;
        }
        value = value * 16 + static_cast<std::uint64_t>(d);
        if (value > 0xFFFFFFFFull) {
            return std::nullopt;
        }
    }
    return static_cast<std::uint32_t>(value);
}

} // namespace

Title Title::from_manifest(std::string_view text) {
    auto elems = elements(text);
    auto get = [&](std::string_view path) -> const std::string* {
        for (const auto& [p, t] : elems) {
            if (p == path) {
                return &t;
            }
        }
        return nullptr;
    };
    Title title;
    if (const std::string* v = get("Game/TitleId")) {
        if (auto id = parse_hex_u32(*v)) {
            title.id = *id;
        }
    }
    if (const std::string* v = get("Game/StoreId")) {
        title.store_id = *v;
    }
    if (const std::string* v = get("Game/PersistentLocalStorage/SizeMB")) {
        if (auto mb = rust::parse_usize(*v)) {
            title.storage_bytes = *mb << 20;
        }
    }
    return title;
}

fs::path with_file_name(const fs::path& p, std::wstring_view name) {
    std::wstring buf = p.native();
    if (cpath::file_name(buf)) {
        cpath::pop(buf);
    }
    cpath::push(buf, name);
    return fs::path(buf);
}

fs::path Title::saves() const { return with_file_name(storage, L"saves"); }

fs::path Title::settings_file() const { return with_file_name(storage, L"settings.ini"); }

void set_title(Title title) {
    std::lock_guard guard(TITLE_LOCK);
    TITLE = std::move(title);
}

Title title() {
    std::lock_guard guard(TITLE_LOCK);
    return TITLE.value_or(Title{});
}

void use_console_timers() {
    PROCESS_POWER_THROTTLING_STATE keep{};
    keep.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    keep.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    keep.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &keep, sizeof(keep));
    timeBeginPeriod(1);
}

} // namespace larp::hle::runtime
