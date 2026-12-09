#include <atomic>
#include <format>

#include "blake3.h"
#include "larp/core/logging.hpp"
#include "larp/core/path.hpp"
#include "larp/core/policy.hpp"
#include "larp/pipeline/pipeline.hpp"
#include "larp/tracy/tracy.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::pipeline {

namespace fs = std::filesystem;
namespace path = core::path;

CacheKey::CacheKey(const Converter& converter, std::span<const std::uint8_t> input) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    std::string_view id = converter.id();
    blake3_hasher_update(&h, id.data(), id.size());
    const std::uint8_t zero = 0;
    blake3_hasher_update(&h, &zero, 1);
    std::uint32_t v = converter.version();
    const std::uint8_t le[4] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8),
                                static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 24)};
    blake3_hasher_update(&h, le, 4);
    blake3_hasher_update(&h, input.data(), input.size());
    blake3_hasher_finalize(&h, hash_.data(), hash_.size());
}

std::string CacheKey::to_hex() const {
    static constexpr char DIGITS[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (std::uint8_t b : hash_) {
        out += DIGITS[b >> 4];
        out += DIGITS[b & 15];
    }
    return out;
}

std::expected<Cache, Error> Cache::open(fs::path root) {
    if (auto ok = core::ensure_outside_repo(root); !ok) {
        return std::unexpected(ok.error().to_error());
    }
    if (std::uint32_t e = path::create_dir_all(root)) {
        return std::unexpected(Error(path::io_error(e)).context("creating " + path::display(root)));
    }
    return Cache(std::move(root));
}

fs::path Cache::path_for(const CacheKey& key) const {
    std::string hex = key.to_hex();
    return path::join(path::join(root_, std::string_view(hex).substr(0, 2)), std::string_view(hex).substr(2));
}

namespace {

// `<dir>/.tmp-<process id>-<n>`, n counting up in the process.
fs::path tempfile_in(const fs::path& dir) {
    static std::atomic<std::uint64_t> counter{0};
    std::uint64_t n = counter.fetch_add(1, std::memory_order_relaxed);
    return path::join(dir, std::format(".tmp-{}-{}", GetCurrentProcessId(), n));
}

Error io(std::uint32_t code) { return Error(path::io_error(code)); }

} // namespace

std::expected<fs::path, Error> Cache::get_or_convert(const Converter& converter,
                                                     std::span<const std::uint8_t> input) const {
    std::optional<tracy::Zone> looking(LARP_TRACY_ZONE("cache: look up"));
    CacheKey key(converter, input);
    fs::path out = path_for(key);
    bool found = path::is_file(out);
    looking.reset();
    if (found) {
        core::logging::trace("larp_pipeline::cache",
                             {core::logging::field("converter", converter.id()), core::logging::display("key", key.to_hex())},
                    "cache: hit");
        return out;
    }
    auto output = converter.convert(input);
    if (!output) {
        return std::unexpected(std::move(output.error())
                                   .context(std::format("converter {} v{}", converter.id(), converter.version())));
    }
    tracy::Zone zone = LARP_TRACY_ZONE("cache: write");
    // The hashed path always has a parent.
    fs::path dir(std::wstring(*path::parent(out.native())));
    if (std::uint32_t e = path::create_dir_all(dir)) {
        return std::unexpected(io(e));
    }
    // Write-then-rename so readers never see partial output.
    fs::path tmp = tempfile_in(dir);
    auto file = path::File::create_new(tmp);
    if (!file) {
        return std::unexpected(io(file.error()));
    }
    std::uint32_t written = file->write_all(output->data(), output->size());
    file->close();
    std::uint32_t published = written ? written : path::rename(tmp, out);
    if (published) {
        path::remove_file(tmp);
        return std::unexpected(io(published));
    }
    return out;
}

} // namespace larp::pipeline
