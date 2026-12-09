// `larp zip-logs`: bundles the latest logs and settings into a single `.zip`
// with the Windows username stripped out for safe bug reporting.
#include <algorithm>
#include <chrono>
#include <filesystem>

#include "app.hpp"
#include "ziplogs.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::app {

namespace rust = core::rust;
using Entries = std::vector<std::pair<std::string, std::vector<std::uint8_t>>>;

namespace {

std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    std::string out;
    std::size_t at = 0;
    for (;;) {
        std::size_t hit = s.find(from, at);
        if (hit == std::string::npos) {
            break;
        }
        out.append(s, at, hit - at);
        out += to;
        at = hit + from.size();
    }
    out.append(s, at, std::string::npos);
    return out;
}

void put16(std::vector<std::uint8_t>& v, std::uint16_t x) {
    v.push_back(static_cast<std::uint8_t>(x));
    v.push_back(static_cast<std::uint8_t>(x >> 8));
}

void put32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    for (int i = 0; i < 4; ++i) {
        v.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
    }
}

} // namespace

std::string sanitize_text(std::string_view input) {
    std::string out(input);
    if (auto user = rust::env_var("USERNAME")) {
        if (user->size() >= 2) {
            out = replace_all(std::move(out), "C:\\Users\\" + *user, "C:\\Users\\<user>");
            out = replace_all(std::move(out), "c:\\users\\" + *user, "c:\\users\\<user>");
            out = replace_all(std::move(out), "C:/Users/" + *user, "C:/Users/<user>");
        }
    }
    return out;
}

std::uint32_t crc32(std::span<const std::uint8_t> data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint8_t b : data) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) {
            std::uint32_t mask = 0u - (crc & 1);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

std::string decode_text(std::span<const std::uint8_t> bytes) {
    auto utf16 = [](std::span<const std::uint8_t> rest, bool big) {
        std::wstring words;
        for (std::size_t i = 0; i + 1 < rest.size(); i += 2) {
            std::uint16_t w = big ? static_cast<std::uint16_t>(rest[i] << 8 | rest[i + 1])
                                  : static_cast<std::uint16_t>(rest[i + 1] << 8 | rest[i]);
            words.push_back(static_cast<wchar_t>(w));
        }
        std::string text = rust::from_utf16_lossy(words);
        if (rest.size() % 2 != 0) {
            rust::push_char(text, 0xFFFD);
        }
        return text;
    };
    auto as_chars = [](std::span<const std::uint8_t> s) {
        return std::string_view(reinterpret_cast<const char*>(s.data()), s.size());
    };
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        return utf16(bytes.subspan(2), false);
    }
    if (bytes.size() >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) {
        return utf16(bytes.subspan(2), true);
    }
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
        return rust::from_utf8_lossy(as_chars(bytes.subspan(3)));
    }
    return rust::from_utf8_lossy(as_chars(bytes));
}

void add_text_file(Entries& entries, std::string zip_name, const path& p) {
    if (auto bytes = read_file(p)) {
        std::string clean = sanitize_text(decode_text(*bytes));
        entries.emplace_back(std::move(zip_name), std::vector<std::uint8_t>(clean.begin(), clean.end()));
    }
}

std::vector<std::uint8_t> zip_bytes(const Entries& entries) {
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> central;
    std::uint32_t offset = 0;
    for (const auto& [name, data] : entries) {
        std::uint32_t crc = crc32(data);
        auto size = static_cast<std::uint32_t>(data.size());
        std::vector<std::uint8_t> local;
        put32(local, 0x04034B50u);
        put16(local, 20);
        put16(local, 0);
        put16(local, 0);
        put16(local, 0);
        put16(local, 0);
        put32(local, crc);
        put32(local, size);
        put32(local, size);
        put16(local, static_cast<std::uint16_t>(name.size()));
        put16(local, 0);
        local.insert(local.end(), name.begin(), name.end());
        out.insert(out.end(), local.begin(), local.end());
        out.insert(out.end(), data.begin(), data.end());

        put32(central, 0x02014B50u);
        put16(central, 20);
        put16(central, 20);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, crc);
        put32(central, size);
        put32(central, size);
        put16(central, static_cast<std::uint16_t>(name.size()));
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, 0);
        put32(central, offset);
        central.insert(central.end(), name.begin(), name.end());

        offset += static_cast<std::uint32_t>(local.size() + data.size());
    }
    std::uint32_t cd_offset = offset;
    auto cd_size = static_cast<std::uint32_t>(central.size());
    out.insert(out.end(), central.begin(), central.end());
    auto count = static_cast<std::uint16_t>(entries.size());
    put32(out, 0x06054B50u);
    put16(out, 0);
    put16(out, 0);
    put16(out, count);
    put16(out, count);
    put32(out, cd_size);
    put32(out, cd_offset);
    put16(out, 0);
    return out;
}

namespace {

Result write_zip(const path& dest, const Entries& entries) {
    HANDLE h = CreateFileW(dest.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return std::unexpected(io_error("creating " + display(dest), GetLastError()));
    }
    std::vector<std::uint8_t> bytes = zip_bytes(entries);
    const std::uint8_t* p = bytes.data();
    std::size_t left = bytes.size();
    while (left > 0) {
        DWORD done = 0;
        if (!WriteFile(h, p, static_cast<DWORD>(std::min<std::size_t>(left, 1u << 30)), &done, nullptr)) {
            DWORD e = GetLastError();
            CloseHandle(h);
            return std::unexpected(Error(core::path::io_error(e)));
        }
        if (done == 0) {
            CloseHandle(h);
            return std::unexpected(Error(core::path::io_error(core::path::WRITE_ZERO)));
        }
        p += done;
        left -= done;
    }
    CloseHandle(h);
    return {};
}

// `fs::read_dir(dir)` with `.flatten()`: the entries that could be read.
std::vector<path> read_dir(const path& dir) {
    std::vector<path> out;
    std::error_code ec;
    std::filesystem::directory_iterator it(dir, ec);
    if (ec) {
        return out;
    }
    for (; it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        out.push_back(join(dir, it->path().filename().native()));
    }
    return out;
}

} // namespace

Result ziplogs_run() {
    auto exe = current_exe();
    if (!exe) {
        return std::unexpected(io_error("locating larp.exe", exe.error()));
    }
    path bin_dir = parent(*exe).value_or(path("."));
    path root = parent(bin_dir).value_or(bin_dir);

    Entries entries;
    std::string version = "larp " + std::string(larp_version().value_or("source")) + "\n";
    entries.emplace_back("version.txt", std::vector<std::uint8_t>(version.begin(), version.end()));

    // 1. logs\*.log beside larp
    for (const path& dir : {join(root, "logs"), join(bin_dir, "logs")}) {
        for (const path& p : read_dir(dir)) {
            if (!core::path::is_file(p)) {
                continue;
            }
            auto ext = extension(p);
            if (ext && rust::eq_ignore_ascii_case(rust::from_utf16_lossy(*ext), "log")) {
                if (auto name = file_name(p)) {
                    add_text_file(entries, "logs/" + rust::from_utf16_lossy(*name), p);
                }
            }
        }
    }

    // 2. options.ini & controls.ini
    for (const char* name : {"options.ini", "controls.ini"}) {
        path p = join(root, name);
        if (core::path::is_file(p)) {
            add_text_file(entries, name, p);
        }
    }

    // 3. data\*\crashes.log & settings.ini
    path data_dir;
    if (auto d = rust::env_var_os(L"LARP_DATA_DIR")) {
        data_dir = path(*d);
    } else {
        data_dir = join(root, "data");
    }
    for (const path& sub : read_dir(data_dir)) {
        if (core::path::is_dir(sub)) {
            std::string title_id = rust::from_utf16_lossy(file_name(sub).value_or(L""));
            for (const char* fname : {"crashes.log", "settings.ini"}) {
                path p = join(sub, fname);
                if (core::path::is_file(p)) {
                    add_text_file(entries, "data/" + title_id + "/" + fname, p);
                }
            }
        }
    }

    auto stamp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                     .count();
    path out_dir = core::path::is_dir(join(root, "logs")) ? join(root, "logs") : root;
    path zip_path = join(out_dir, std::format("larp-logs-{}.zip", stamp));
    if (auto r = write_zip(zip_path, entries); !r) {
        return r;
    }

    for (const auto& [name, data] : entries) {
        println("in the zip: {}", name);
    }
    if (entries.empty()) {
        println("No log files found yet.");
    }
    std::uint64_t len = file_len(zip_path).value_or(0);
    println("Logs zipped ({} KB, Windows username stripped): {}", (len + 1023) / 1024, display(zip_path));
    return {};
}

} // namespace larp::app
