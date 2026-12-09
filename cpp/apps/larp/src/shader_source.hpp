#pragma once

#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "larp/game/sgd5.hpp"

namespace larp::app {

inline constexpr std::uint64_t max_shader_file = 2ULL << 30;

struct RawShaderSource {
    std::size_t offset;
    std::span<const std::uint8_t> data;
};

class ShaderSource {
public:
    explicit ShaderSource(RawShaderSource raw) : source_(raw) {}
    explicit ShaderSource(game::sgd5::Record packed) : source_(packed) {}

    std::string label() const;
    // Raw data borrows the containing file. Packed data borrows the unpacked storage.
    std::optional<std::span<const std::uint8_t>> bytes(std::vector<std::uint8_t>& unpacked) const;

private:
    std::variant<RawShaderSource, game::sgd5::Record> source_;
};

// Packed SGD5 records first, then raw DXBC containers in file order. All
// views borrow the file, and raw views stop at each container's declared end.
std::vector<ShaderSource> shader_sources(std::span<const std::uint8_t> data);

} // namespace larp::app
