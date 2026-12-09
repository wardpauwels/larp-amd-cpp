// Immediate samplers (the Rust `emit::sampler`): the console's four sampler
// words (`SQ_IMG_SAMP_WORD0-3`) as a D3D12 static sampler.
#pragma once

#include <array>
#include <cstdint>

namespace larp::shader::emit {

// A static sampler in D3D12 terms: `D3D12_FILTER`, `D3D12_TEXTURE_ADDRESS_MODE`,
// `D3D12_COMPARISON_FUNC` and `D3D12_STATIC_BORDER_COLOR` values.
struct StaticSampler {
    std::uint32_t filter = 0;
    // U, V, W.
    std::array<std::uint32_t, 3> address{};
    float mip_lod_bias = 0;
    std::uint32_t max_anisotropy = 0;
    std::uint32_t comparison = 0;
    std::uint32_t border = 0;
    float min_lod = 0;
    float max_lod = 0;
    friend bool operator==(const StaticSampler&, const StaticSampler&) = default;

    // Decodes the four sampler words.
    static StaticSampler from_words(const std::array<std::uint32_t, 4>& w);
};

}  // namespace larp::shader::emit
