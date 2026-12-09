// Turns a title's image into something the Windows loader maps but does not
// run. Pure byte manipulation.
#include <cstring>
#include <format>
#include <limits>

#include "blake3.h"
#include "internal.hpp"
#include "larp/pe/layout.hpp"

namespace larp::loader {

namespace layout = pe::layout;

std::string PrepareError::message() const {
    if (kind == Kind::Pe) {
        return pe.message();
    }
    return "cannot patch image: " + patch;
}

Hash blake3_hash(std::span<const std::uint8_t> bytes) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    blake3_hasher_update(&h, bytes.data(), bytes.size());
    Hash out{};
    blake3_hasher_finalize(&h, out.data(), out.size());
    return out;
}

std::string hash_hex(const Hash& hash) {
    static constexpr char DIGITS[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (std::uint8_t b : hash) {
        out += DIGITS[b >> 4];
        out += DIGITS[b & 15];
    }
    return out;
}

std::string PreparedImage::file_name() const { return "larp-image-" + hash_hex(original_hash).substr(0, 16) + ".dll"; }

namespace {

// Size of an IMAGE_IMPORT_DESCRIPTOR in the PE file.
constexpr std::uint32_t IMPORT_DESCRIPTOR_SIZE = 20;

std::unexpected<PrepareError> patch_error(std::string what) {
    PrepareError e;
    e.kind = PrepareError::Kind::Patch;
    e.patch = std::move(what);
    return std::unexpected(std::move(e));
}

std::expected<void, PrepareError> write(std::span<std::uint8_t> bytes, std::size_t at, const void* v, std::size_t len) {
    if (at > bytes.size() || len > bytes.size() - at) {
        return patch_error("header field outside of file");
    }
    std::memcpy(bytes.data() + at, v, len);
    return {};
}
std::expected<void, PrepareError> write_u16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t v) {
    return write(bytes, at, &v, 2);
}
std::expected<void, PrepareError> write_u32(std::span<std::uint8_t> bytes, std::size_t at, std::uint32_t v) {
    return write(bytes, at, &v, 4);
}
std::expected<void, PrepareError> write_u64(std::span<std::uint8_t> bytes, std::size_t at, std::uint64_t v) {
    return write(bytes, at, &v, 8);
}

// Every `IMAGE_REL_BASED_DIR64` base relocation: (file offset of its entry,
// RVA it patches). Empty if the image has no readable relocation table.
std::vector<std::pair<std::size_t, std::uint32_t>> dir64_relocations(std::span<const std::uint8_t> bytes,
                                                                    const pe::ImageInfo& info) {
    constexpr std::uint16_t DIR64 = 10;
    std::vector<std::pair<std::size_t, std::uint32_t>> out;
    auto d = layout::data_directory_offset(bytes, layout::dir::BASERELOC);
    if (!d) {
        return out;
    }
    auto rva = layout::read_u32(bytes, *d);
    auto size = layout::read_u32(bytes, *d + 4);
    if (!rva || !size) {
        return out;
    }
    std::optional<std::uint32_t> start = info.rva_to_file_offset(*rva);
    if (start && *size == 0) {
        start.reset();
    }
    if (!start) {
        return out;
    }
    std::size_t at = *start;
    const std::size_t end = std::size_t{*start} + *size;
    while (at + 8 <= end) {
        auto page = layout::read_u32(bytes, at);
        auto block32 = layout::read_u32(bytes, at + 4);
        if (!page || !block32) {
            break;
        }
        const std::size_t block = *block32;
        if (block < 8 || at + block > end) {
            break;
        }
        for (std::size_t entry = at + 8; entry < at + block; entry += 2) {
            if (entry > bytes.size() || bytes.size() - entry < 2) {
                break;
            }
            const std::uint16_t e = static_cast<std::uint16_t>(bytes[entry] | (bytes[entry + 1] << 8));
            if ((e >> 12) == DIR64) {
                out.emplace_back(entry, static_cast<std::uint32_t>(*page + (e & 0xFFF)));
            }
        }
        at += block;
    }
    return out;
}

}  // namespace

std::expected<PreparedImage, PrepareError> prepare(std::span<const std::uint8_t> original) {
    auto parsed = pe::ImageInfo::parse(original);
    if (!parsed) {
        PrepareError e;
        e.kind = PrepareError::Kind::Pe;
        e.pe = std::move(parsed.error());
        return std::unexpected(std::move(e));
    }
    PreparedImage out;
    out.info = std::move(*parsed);
    const pe::ImageInfo& info = out.info;
    out.bytes.assign(original.begin(), original.end());
    std::span<std::uint8_t> bytes(out.bytes);

    auto fh = layout::file_header_offset(bytes);
    if (!fh) {
        return patch_error("no file header");
    }
    auto opt = layout::optional_header_offset(bytes);
    if (!opt) {
        return patch_error("no optional header");
    }

    const std::uint16_t characteristics = info.characteristics | layout::file_flags::DLL;
    if (auto r = write_u16(bytes, *fh + layout::FILE_HEADER_CHARACTERISTICS, characteristics); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = write_u32(bytes, *opt + layout::OPT_ADDRESS_OF_ENTRY_POINT, 0); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = write_u32(bytes, *opt + layout::OPT_CHECKSUM, 0); !r) {
        return std::unexpected(r.error());
    }
    const std::uint16_t dll_characteristics =
        static_cast<std::uint16_t>(info.dll_characteristics & ~layout::dll_flags::FORCE_INTEGRITY);
    if (auto r = write_u16(bytes, *opt + layout::OPT_DLL_CHARACTERISTICS, dll_characteristics); !r) {
        return std::unexpected(r.error());
    }

    // Windows 10 assigns static TLS to the prepared DLL when its empty import
    // table is present. The parser has already walked one descriptor per
    // module up to the null terminator, regardless of the recorded Size.
    if (auto at = layout::data_directory_offset(bytes, layout::dir::IMPORT)) {
        auto rva = layout::read_u32(bytes, *at);
        if (!rva) {
            return patch_error("no import RVA");
        }
        if (*rva != 0) {
            // u32::try_from(len), checked_mul, checked_add.
            const std::uint64_t count = info.imports.size();
            const std::uint64_t offset = count * IMPORT_DESCRIPTOR_SIZE;
            const std::uint64_t terminator = *rva + offset;
            if (count > std::numeric_limits<std::uint32_t>::max() || offset > std::numeric_limits<std::uint32_t>::max() ||
                terminator > std::numeric_limits<std::uint32_t>::max()) {
                return patch_error("import terminator RVA overflow");
            }
            if (auto r = write_u32(bytes, *at, static_cast<std::uint32_t>(terminator)); !r) {
                return std::unexpected(r.error());
            }
            if (auto r = write_u32(bytes, *at + 4, IMPORT_DESCRIPTOR_SIZE); !r) {
                return std::unexpected(r.error());
            }
        }
    }
    if (auto at = layout::data_directory_offset(bytes, layout::dir::BOUND_IMPORT)) {
        const std::uint8_t zero[layout::DATA_DIRECTORY_SIZE] = {};
        if (auto r = write(bytes, *at, zero, sizeof zero); !r) {
            return std::unexpected(r.error());
        }
    }

    if (info.tls && info.tls->callbacks_va != 0) {
        auto at = info.rva_to_file_offset(info.tls->directory_rva);
        if (!at) {
            return patch_error("TLS directory is not file-backed");
        }
        if (auto r = write_u64(bytes, std::size_t{*at} + layout::TLS64_ADDRESS_OF_CALLBACKS, 0); !r) {
            return std::unexpected(r.error());
        }
        // The field's base relocation would turn the 0 into `delta` whenever
        // the loader maps the copy away from its preferred base (Wine always
        // does for DYNAMIC_BASE images), and the loader then reads callbacks
        // from there. Make that entry a no-op.
        const std::uint32_t field_rva =
            info.tls->directory_rva + static_cast<std::uint32_t>(layout::TLS64_ADDRESS_OF_CALLBACKS);
        for (const auto& [entry, target] : dir64_relocations(bytes, info)) {
            if (target == field_rva) {
                if (auto r = write_u16(bytes, entry, 0); !r) {  // IMAGE_REL_BASED_ABSOLUTE
                    return std::unexpected(r.error());
                }
            }
        }
    }

    out.original_hash = blake3_hash(original);
    return out;
}

}  // namespace larp::loader
