// C++ port of crates/larp-pe/src/layout.rs (the functions).
#include "larp/pe/layout.hpp"

#include <limits>

#include "bytes.hpp"

namespace larp::pe::layout {

namespace {
std::optional<size_t> checked_add(size_t a, size_t b) {
    if (a > std::numeric_limits<size_t>::max() - b) {
        return std::nullopt;
    }
    return a + b;
}
}  // namespace

std::optional<uint32_t> read_u32(std::span<const uint8_t> data, size_t at) {
    auto end = checked_add(at, 4);
    if (!end || *end > data.size()) {
        return std::nullopt;
    }
    return detail::le32(data.data() + at);
}

std::optional<uint64_t> read_u64(std::span<const uint8_t> data, size_t at) {
    auto end = checked_add(at, 8);
    if (!end || *end > data.size()) {
        return std::nullopt;
    }
    return detail::le64(data.data() + at);
}

std::optional<size_t> optional_header_offset(std::span<const uint8_t> data) {
    auto lfanew = read_u32(data, DOS_E_LFANEW);
    if (!lfanew) {
        return std::nullopt;
    }
    return checked_add(size_t(*lfanew), NT_SIGNATURE_SIZE + FILE_HEADER_SIZE);
}

std::optional<size_t> file_header_offset(std::span<const uint8_t> data) {
    auto lfanew = read_u32(data, DOS_E_LFANEW);
    if (!lfanew) {
        return std::nullopt;
    }
    return checked_add(size_t(*lfanew), NT_SIGNATURE_SIZE);
}

std::optional<size_t> data_directory_offset(std::span<const uint8_t> data, size_t index) {
    auto opt = optional_header_offset(data);
    if (!opt) {
        return std::nullopt;
    }
    auto count_at = checked_add(*opt, OPT_NUMBER_OF_RVA_AND_SIZES);
    if (!count_at) {
        return std::nullopt;
    }
    auto count = read_u32(data, *count_at);
    if (!count || index >= size_t(*count)) {
        return std::nullopt;
    }
    auto first = checked_add(*opt, OPT_DATA_DIRECTORY);
    if (!first || index > std::numeric_limits<size_t>::max() / DATA_DIRECTORY_SIZE) {
        return std::nullopt;
    }
    return checked_add(*first, index * DATA_DIRECTORY_SIZE);
}

}  // namespace larp::pe::layout
