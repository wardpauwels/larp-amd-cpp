// What a translation makes (the Rust `emit::HostShader` and `emit::UserData`).
#pragma once

#include <array>
#include <cstdint>
#include <tuple>
#include <utility>
#include <vector>

#include "emit/sampler.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/resource.hpp"

namespace larp::shader::emit {

// One dword of user data and the root parameter that fills it.
struct UserData {
    // Dword in the user-data buffer (the console's user-data index).
    std::uint32_t index = 0;
    // Root parameter index in the title's root signature.
    std::uint8_t slot = 0;
    // `Constants` or `Table`.
    RootType root;
    // Dword within the parameter.
    std::uint32_t dword = 0;
    friend bool operator==(const UserData&, const UserData&) = default;
};

// The entry of HostShader::slot_views that stands for every entry of its table.
inline constexpr std::uint32_t EVERY_ENTRY = UINT32_MAX;

// A translated shader and what the host binds for it (see the Rust docs).
struct HostShader {
    HwStage stage = HwStage::Vs;
    std::vector<std::uint8_t> dxil;
    std::vector<UserData> user_data;
    std::vector<std::array<std::uint32_t, 4>> samplers;
    std::vector<StaticSampler> static_samplers;
    std::vector<std::uint8_t> root_cbvs;
    std::vector<std::uint8_t> root_srvs;
    std::vector<std::uint8_t> root_uavs;
    std::vector<resource::RootIndexedView> root_indexed_views;
    std::vector<std::pair<std::uint8_t, std::uint32_t>> half_views;
    std::uint32_t half_accesses = 0;
    std::array<std::uint32_t, 2> lds_meetings{};
    std::vector<std::tuple<std::uint8_t, std::uint32_t, std::uint32_t, std::uint32_t>> constant_reads;
    std::vector<std::pair<std::uint8_t, std::uint32_t>> slot_views;
    friend bool operator==(const HostShader&, const HostShader&) = default;

    // Size of the user-data buffer the shader declares, in dwords (a multiple of 4).
    std::uint32_t user_data_dwords() const {
        std::uint32_t n = 0;
        for (const auto& u : user_data) n = std::max(n, u.index + 1);
        return (n + 3) / 4 * 4;
    }
};

}  // namespace larp::shader::emit
