// Exercises the C++ larp-pipeline for a byte-for-byte comparison with the
// Rust crate (`crates/larp-pipeline/examples/pipeline-dump.rs`, same output):
//
// - `pipeline-dump keys`: cache keys of generated inputs, from empty to past
//   a mebibyte, for a few converter ids and versions.
// - `pipeline-dump cache ROOT`: opens a cache at ROOT and runs conversions
//   through it, then lists what ROOT holds. Logs (`LARP_LOG`) go to stderr.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include <fcntl.h>
#include <io.h>

#include "larp/core/logging.hpp"
#include "larp/core/path.hpp"
#include "larp/core/rust.hpp"
#include "larp/pipeline/pipeline.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {

using namespace larp;
namespace fs = std::filesystem;
namespace rust = core::rust;
namespace path = core::path;
using pipeline::Cache;
using pipeline::CacheKey;
using pipeline::Converter;
using pipeline::Error;
using Bytes = std::vector<std::uint8_t>;

// Reverses its input; counts its calls.
class Reverse final : public Converter {
public:
    mutable std::atomic<std::uint32_t> calls{0};
    std::string_view id() const override { return "test.reverse"; }
    std::uint32_t version() const override { return 1; }
    std::expected<Bytes, Error> convert(std::span<const std::uint8_t> input) const override {
        calls.fetch_add(1, std::memory_order_relaxed);
        return Bytes(input.rbegin(), input.rend());
    }
};

// Fails, with a cause.
class Fail final : public Converter {
public:
    std::string_view id() const override { return "test.fail"; }
    std::uint32_t version() const override { return 7; }
    std::expected<Bytes, Error> convert(std::span<const std::uint8_t> input) const override {
        return std::unexpected(Error(std::format("no {} bytes", input.size())).context("refusing"));
    }
};

// Any id and version, the input unchanged.
class Named final : public Converter {
public:
    Named(std::string_view id, std::uint32_t version) : id_(id), version_(version) {}
    std::string_view id() const override { return id_; }
    std::uint32_t version() const override { return version_; }
    std::expected<Bytes, Error> convert(std::span<const std::uint8_t> input) const override {
        return Bytes(input.begin(), input.end());
    }

private:
    std::string_view id_;
    std::uint32_t version_;
};

Bytes input(std::size_t len, std::uint8_t seed) {
    Bytes v(len);
    for (std::size_t i = 0; i < len; ++i) {
        v[i] = static_cast<std::uint8_t>(static_cast<std::uint32_t>(i) * 31u + seed);
    }
    return v;
}

std::span<const std::uint8_t> bytes(std::string_view s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

void keys_mode(std::string& out) {
    static constexpr std::size_t LENS[] = {
        0,    1,    63,   64,   65,    127,   128,   1023,  1024,  1025,  2047,  2048,  2049,    3072,    3073, 4095,
        4096, 4097, 5120, 8191, 8192,  8193,  16383, 16384, 16385, 31744, 65535, 65536, 65537, 1048576, 1048579,
    };
    const Named converters[] = {
        Named("texture.detile", 1),
        Named("", 0),
        Named("a", std::numeric_limits<std::uint32_t>::max()),
        Named("shader.translate", 0x01020304),
        Named("\xC3\xA9\xE8\xAE\xBE\xE7\xBD\xAE", 42),
    };
    for (const Named& c : converters) {
        for (std::size_t len : LENS) {
            CacheKey key(c, input(len, static_cast<std::uint8_t>(len)));
            out += std::format("{} v{} {} {}\n", rust::debug_str(c.id()), c.version(), len, key.to_hex());
        }
    }
}

// Every file and directory under `dir`, with file sizes.
void list(const fs::path& dir, const std::string& prefix, std::vector<std::string>& out) {
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    if (ec) {
        return;
    }
    for (const auto& entry : it) {
        std::string name = rust::from_utf16_lossy(entry.path().filename().native());
        std::string shown = prefix + name;
        if (path::is_dir(entry.path())) {
            out.push_back(shown + "/");
            list(entry.path(), shown + "/", out);
        } else {
            std::uintmax_t len = fs::file_size(entry.path(), ec);
            out.push_back(std::format("{} {}", shown, ec ? 0 : len));
        }
    }
}

std::string read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void write_file(const fs::path& p, std::string_view data) {
    std::ofstream f(p, std::ios::binary);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

fs::path parent_of(const fs::path& p) {
    auto parent = path::parent(p.native());
    return parent ? fs::path(std::wstring(*parent)) : fs::path();
}

void cache_mode(const std::wstring& root_arg, std::string& out) {
    core::logging::init();
    fs::path root(root_arg);
    auto opened = Cache::open(root);
    if (!opened) {
        out += std::format("open -> {}\n", opened.error().full());
        return;
    }
    const Cache& cache = *opened;
    out += "open -> ok\n";
    Reverse reverse;
    auto show = [&](const std::string& what, const std::expected<fs::path, Error>& r) {
        if (r) {
            std::string body = read_all(*r);
            out += std::format("{} -> {} {}\n", what, path::display(*r), rust::debug_str(rust::from_utf8_lossy(body)));
        } else {
            out += std::format("{} -> {}\n", what, r.error().full());
        }
    };
    for (std::string_view text : {"hello", "", "hello", "world", "", "\xE8\xAE\xBE\xE7\xBD\xAE"}) {
        auto r = cache.get_or_convert(reverse, bytes(text));
        show("reverse " + rust::debug_str(text), r);
        out += std::format("  calls {}\n", reverse.calls.load(std::memory_order_relaxed));
    }
    Fail fail;
    show("fail", cache.get_or_convert(fail, bytes("abc")));

    // The output's place is taken by a directory.
    std::error_code ec;
    fs::path blocked = cache.path_for(CacheKey(reverse, bytes("blocked")));
    path::create_dir_all(blocked);
    show("blocked", cache.get_or_convert(reverse, bytes("blocked")));

    // The two-digit directory is taken by a file.
    fs::path prefix = parent_of(cache.path_for(CacheKey(reverse, bytes("prefixed"))));
    if (!fs::exists(prefix, ec)) {
        write_file(prefix, "x");
    }
    show("prefixed", cache.get_or_convert(reverse, bytes("prefixed")));

    // A read-only file where the output goes is a hit.
    fs::path ro = cache.path_for(CacheKey(reverse, bytes("readonly")));
    path::create_dir_all(parent_of(ro));
    write_file(ro, "kept");
    DWORD attrs = GetFileAttributesW(ro.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        SetFileAttributesW(ro.c_str(), attrs | FILE_ATTRIBUTE_READONLY);
    }
    show("readonly", cache.get_or_convert(reverse, bytes("readonly")));

    std::vector<std::string> files;
    list(root, "", files);
    std::sort(files.begin(), files.end());
    for (const std::string& f : files) {
        out += std::format("has {}\n", f);
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    std::string out;
    std::wstring mode = argc > 1 ? argv[1] : L"";
    if (mode == L"keys") {
        keys_mode(out);
    } else if (mode == L"cache" && argc == 3) {
        cache_mode(argv[2], out);
    } else {
        rust::eprint("usage: pipeline-dump keys | cache ROOT\n");
        return 2;
    }
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
