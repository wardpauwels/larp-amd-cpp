// The parts of `larp zip-logs` the checks reach.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "out.hpp"

namespace larp::app {

std::string sanitize_text(std::string_view input);
std::uint32_t crc32(std::span<const std::uint8_t> data);
// The text of a log or settings file whatever its encoding.
std::string decode_text(std::span<const std::uint8_t> bytes);
void add_text_file(std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& entries, std::string zip_name,
                   const path& p);
std::vector<std::uint8_t> zip_bytes(const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& entries);

} // namespace larp::app
