// Read-only analysis of PE32+ (x86-64) images and COFF import libraries.
//
// C++ port of crates/larp-pe (lib.rs, image.rs). Xbox Series X|S titles are
// ordinary x86-64 PE32+ images (the console CPU is a Zen 2), so the same
// parser serves titles, console system DLLs and host binaries alike. This
// library never modifies anything; patching lives in larp-loader, which uses
// the raw offsets exported from layout.hpp.
//
// The Rust crate parses through the `object` crate (0.41); the checks and the
// error texts of the parts it uses are reproduced here, so a file the Rust
// build accepts or rejects is accepted or rejected the same way.
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace larp::pe {

// `IMAGE_FILE_MACHINE_AMD64`.
inline constexpr uint16_t MACHINE_AMD64 = 0x8664;

// Errors produced while parsing an image or import library.
struct PeError {
    enum class Kind {
        // The file is a valid PE but not one we handle (e.g. 32-bit or ARM64).
        Unsupported,
        // The file is truncated or internally inconsistent.
        Malformed,
    };
    Kind kind;
    std::string detail;

    static PeError unsupported(std::string detail) { return {Kind::Unsupported, std::move(detail)}; }
    static PeError malformed(std::string detail) { return {Kind::Malformed, std::move(detail)}; }

    // "unsupported image: ..." or "malformed image: ...", as the Rust Display.
    std::string message() const;
};

template <class T>
using Result = std::expected<T, PeError>;

// An import by name (with its hint) or by ordinal. Ordered as the Rust enum
// derives it: every name before every ordinal; names by hint, then by bytes.
struct ImportByName {
    uint16_t hint = 0;
    std::string name;
    auto operator<=>(const ImportByName&) const = default;
};
struct ImportByOrdinal {
    uint16_t ordinal = 0;
    auto operator<=>(const ImportByOrdinal&) const = default;
};
using ImportSymbol = std::variant<ImportByName, ImportByOrdinal>;

// The name, or `#ordinal` (Rust's Display).
std::string to_string(const ImportSymbol& symbol);

struct SectionInfo {
    std::string name;
    uint32_t rva = 0;
    uint32_t virtual_size = 0;
    uint32_t file_offset = 0;
    uint32_t file_size = 0;
    uint32_t characteristics = 0;
};

struct ImportEntry {
    ImportSymbol symbol;
    // RVA of the 8-byte IAT slot the loader must fill in.
    uint32_t iat_slot_rva = 0;
};

// One imported DLL and the functions taken from it.
struct ImportModule {
    // DLL name exactly as written in the image (case preserved).
    std::string dll;
    std::vector<ImportEntry> entries;
};

struct ExportInfo {
    std::optional<std::string> name;
    uint16_t ordinal = 0;
    // Empty for forwarded exports.
    std::optional<uint32_t> rva;
    // "dll.name" or "dll.#ordinal" for forwarded exports.
    std::optional<std::string> forward;
};

struct TlsInfo {
    // RVA of `IMAGE_TLS_DIRECTORY64`.
    uint32_t directory_rva = 0;
    // VA (at the preferred base) of the callback array, 0 if none.
    uint64_t callbacks_va = 0;
    // Callback RVAs, in call order.
    std::vector<uint32_t> callback_rvas;
};

// CodeView (RSDS) record: identifies the exact build that produced an image.
struct CodeViewInfo {
    std::string pdb_path;
    std::array<uint8_t, 16> guid{};
    uint32_t age = 0;

    // The key symbol servers use: GUID (Windows byte order) + age.
    std::string symbol_key() const;
};

// Everything we need to know about a PE32+ image, extracted in one pass.
struct ImageInfo {
    uint16_t machine = 0;
    // `IMAGE_FILE_HEADER::Characteristics`.
    uint16_t characteristics = 0;
    uint32_t timestamp = 0;
    uint16_t subsystem = 0;
    // `IMAGE_OPTIONAL_HEADER64::DllCharacteristics`.
    uint16_t dll_characteristics = 0;
    uint64_t image_base = 0;
    uint32_t size_of_image = 0;
    uint32_t entry_rva = 0;
    uint64_t stack_reserve = 0;
    uint64_t stack_commit = 0;
    std::vector<SectionInfo> sections;
    std::vector<ImportModule> imports;
    std::vector<ImportModule> delay_imports;
    std::vector<ExportInfo> exports;
    std::optional<TlsInfo> tls;
    bool has_relocations = false;
    bool has_exception_table = false;
    bool has_load_config = false;
    std::optional<CodeViewInfo> codeview;

    // Parses a complete PE32+ x86-64 image from its file bytes.
    static Result<ImageInfo> parse(std::span<const uint8_t> data);

    bool is_dll() const;
    // Maps an RVA to an offset in the file, if it is backed by file data.
    std::optional<uint32_t> rva_to_file_offset(uint32_t rva) const;
    size_t import_count() const;
    const char* subsystem_name() const;
};

}  // namespace larp::pe

template <>
struct std::hash<larp::pe::ImportSymbol> {
    size_t operator()(const larp::pe::ImportSymbol& s) const noexcept {
        if (auto* n = std::get_if<larp::pe::ImportByName>(&s)) {
            return std::hash<std::string>{}(n->name) ^ (size_t{n->hint} << 1);
        }
        return std::hash<uint32_t>{}(0x10000u | std::get<larp::pe::ImportByOrdinal>(s).ordinal);
    }
};
