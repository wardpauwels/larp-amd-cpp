// Offline conversion of the user's game data into host formats (the port of
// the Rust crate larp-pipeline).
//
// Everything here runs on the user's machine, reads the user's files and
// writes into the user's cache. Nothing produced here is ever committed:
// derived data is still game data.
//
// The unit of work is a Converter: bytes in, bytes out, deterministic.
// Results are stored in a content-addressed Cache keyed by converter id,
// converter version and input bytes, so re-running the pipeline after a game
// update or a converter fix only redoes what changed.
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/error.hpp"

namespace larp::pipeline {

using core::Error;

// A deterministic transformation of one input into one output. Converters
// may be used from several threads at once.
class Converter {
public:
    virtual ~Converter() = default;
    // Stable identifier, e.g. "texture.detile". Part of the cache key.
    virtual std::string_view id() const = 0;
    // Bump whenever the output for a given input changes.
    virtual std::uint32_t version() const = 0;
    virtual std::expected<std::vector<std::uint8_t>, Error> convert(std::span<const std::uint8_t> input) const = 0;
};

// Identifies one conversion result: BLAKE3 of the converter id, a zero
// byte, the version (little-endian) and the input.
class CacheKey {
public:
    CacheKey(const Converter& converter, std::span<const std::uint8_t> input);

    // 64 lowercase hex digits.
    std::string to_hex() const;
    const std::array<std::uint8_t, 32>& bytes() const { return hash_; }

    friend bool operator==(const CacheKey&, const CacheKey&) = default;

private:
    std::array<std::uint8_t, 32> hash_;
};

// Content-addressed store under the user's cache directory.
class Cache {
public:
    // Opens (creating) a cache at `root`. Refuses locations inside the repo.
    static std::expected<Cache, Error> open(std::filesystem::path root);

    // `<root>/<first two hex digits>/<the other 62>`.
    std::filesystem::path path_for(const CacheKey& key) const;

    // Returns the cached output for `input`, converting it first if needed.
    std::expected<std::filesystem::path, Error> get_or_convert(const Converter& converter,
                                                               std::span<const std::uint8_t> input) const;

    const std::filesystem::path& root() const { return root_; }

private:
    explicit Cache(std::filesystem::path root) : root_(std::move(root)) {}
    std::filesystem::path root_;
};

} // namespace larp::pipeline
