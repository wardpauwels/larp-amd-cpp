// Raw byte offsets of PE32+ header fields, for code that patches images.
//
// C++ port of crates/larp-pe/src/layout.rs. All offsets are relative to the
// start of the structure named in the constant's prefix. They follow the
// published PE/COFF specification.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace larp::pe::layout {

// Offset of `e_lfanew` (u32) in the DOS header.
inline constexpr size_t DOS_E_LFANEW = 0x3C;

// Size of the `PE\0\0` signature that precedes the file header.
inline constexpr size_t NT_SIGNATURE_SIZE = 4;
// Size of `IMAGE_FILE_HEADER`.
inline constexpr size_t FILE_HEADER_SIZE = 20;

// `IMAGE_FILE_HEADER::Characteristics` (u16).
inline constexpr size_t FILE_HEADER_CHARACTERISTICS = 18;

// `IMAGE_OPTIONAL_HEADER64::AddressOfEntryPoint` (u32).
inline constexpr size_t OPT_ADDRESS_OF_ENTRY_POINT = 16;
// `IMAGE_OPTIONAL_HEADER64::CheckSum` (u32).
inline constexpr size_t OPT_CHECKSUM = 64;
// `IMAGE_OPTIONAL_HEADER64::DllCharacteristics` (u16).
inline constexpr size_t OPT_DLL_CHARACTERISTICS = 70;
// `IMAGE_OPTIONAL_HEADER64::NumberOfRvaAndSizes` (u32).
inline constexpr size_t OPT_NUMBER_OF_RVA_AND_SIZES = 108;
// First `IMAGE_DATA_DIRECTORY` entry (each is `{ rva: u32, size: u32 }`).
inline constexpr size_t OPT_DATA_DIRECTORY = 112;
// Size of one `IMAGE_DATA_DIRECTORY`.
inline constexpr size_t DATA_DIRECTORY_SIZE = 8;

// `IMAGE_TLS_DIRECTORY64::AddressOfCallBacks` (u64 VA).
inline constexpr size_t TLS64_ADDRESS_OF_CALLBACKS = 24;

// Data directory indices.
namespace dir {
inline constexpr size_t IMPORT = 1;
inline constexpr size_t EXCEPTION = 3;
inline constexpr size_t BASERELOC = 5;
inline constexpr size_t LOAD_CONFIG = 10;
inline constexpr size_t BOUND_IMPORT = 11;
inline constexpr size_t IAT = 12;
}  // namespace dir

// `IMAGE_FILE_HEADER::Characteristics` flags.
namespace file_flags {
inline constexpr uint16_t RELOCS_STRIPPED = 0x0001;
inline constexpr uint16_t DLL = 0x2000;
}  // namespace file_flags

// `IMAGE_OPTIONAL_HEADER64::DllCharacteristics` flags.
namespace dll_flags {
inline constexpr uint16_t HIGH_ENTROPY_VA = 0x0020;
inline constexpr uint16_t DYNAMIC_BASE = 0x0040;
inline constexpr uint16_t FORCE_INTEGRITY = 0x0080;
inline constexpr uint16_t NX_COMPAT = 0x0100;
inline constexpr uint16_t APPCONTAINER = 0x1000;
inline constexpr uint16_t GUARD_CF = 0x4000;
}  // namespace dll_flags

// `IMAGE_OPTIONAL_HEADER64::Subsystem` values.
namespace subsystem {
inline constexpr uint16_t WINDOWS_GUI = 2;
inline constexpr uint16_t WINDOWS_CUI = 3;
inline constexpr uint16_t XBOX = 14;
inline constexpr uint16_t XBOX_CODE_CATALOG = 17;
}  // namespace subsystem

std::optional<uint32_t> read_u32(std::span<const uint8_t> data, size_t at);
std::optional<uint64_t> read_u64(std::span<const uint8_t> data, size_t at);

// Offset of the optional header from the start of the file.
std::optional<size_t> optional_header_offset(std::span<const uint8_t> data);
// Offset of the file header from the start of the file.
std::optional<size_t> file_header_offset(std::span<const uint8_t> data);
// Offset of data directory `index` from the start of the file.
std::optional<size_t> data_directory_offset(std::span<const uint8_t> data, size_t index);

}  // namespace larp::pe::layout
