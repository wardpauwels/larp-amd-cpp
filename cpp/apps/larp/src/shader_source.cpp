#include "shader_source.hpp"

#include <algorithm>
#include <array>
#include <format>

#include "larp/shader/dxbc.hpp"

namespace larp::app {

std::string ShaderSource::label() const {
    if (const auto* raw = std::get_if<RawShaderSource>(&source_)) {
        return std::format("@{:#x}", raw->offset);
    }
    const auto& record = std::get<game::sgd5::Record>(source_);
    return std::format("@{:#x} {}", record.offset, record.name.value_or("?"));
}

std::optional<std::span<const std::uint8_t>> ShaderSource::bytes(std::vector<std::uint8_t>& unpacked) const {
    if (const auto* raw = std::get_if<RawShaderSource>(&source_)) {
        return raw->data;
    }
    auto bytes = std::get<game::sgd5::Record>(source_).unpack();
    if (!bytes) {
        return std::nullopt;
    }
    unpacked = std::move(*bytes);
    return std::span<const std::uint8_t>(unpacked);
}

std::vector<ShaderSource> shader_sources(std::span<const std::uint8_t> data) {
    std::vector<ShaderSource> sources;
    namespace sgd5 = game::sgd5;
    if (sgd5::is_sgd5(data)) {
        for (const auto& record : sgd5::records(data)) {
            sources.emplace_back(record);
        }
    }
    constexpr std::array<std::uint8_t, 4> magic{'D', 'X', 'B', 'C'};
    for (auto at = data.begin();;) {
        at = std::search(at, data.end(), magic.begin(), magic.end());
        if (at == data.end()) {
            break;
        }
        auto offset = static_cast<std::size_t>(at - data.begin());
        if (auto parsed = shader::Container::parse(data.subspan(offset))) {
            sources.emplace_back(RawShaderSource{offset, data.subspan(offset, parsed->size)});
        }
        at += magic.size();
    }
    return sources;
}

} // namespace larp::app
