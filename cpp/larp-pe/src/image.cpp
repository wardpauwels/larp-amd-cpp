// C++ port of crates/larp-pe/src/image.rs and lib.rs, with the parts of the
// `object` crate (0.41: FileKind, PeFile, SectionTable, DataDirectories,
// ImportTable, DelayLoadImportTable, ExportTable, pdb_info) that it calls.
// Checks, their order and their error texts follow `object`, so both builds
// accept and reject the same files with the same message.
#include <algorithm>
#include <cstring>
#include <format>
#include <limits>

#include "bytes.hpp"
#include "larp/pe/layout.hpp"
#include "larp/pe/pe.hpp"

namespace larp::pe {

using detail::Bytes;
using detail::ByteSpan;
using detail::le16;
using detail::le32;
using detail::le64;
using detail::read_bytes_at;
using detail::utf8_lossy;

std::string PeError::message() const {
    return (kind == Kind::Unsupported ? "unsupported image: " : "malformed image: ") + detail;
}

std::string to_string(const ImportSymbol& symbol) {
    if (auto* n = std::get_if<ImportByName>(&symbol)) {
        return n->name;
    }
    return std::format("#{}", std::get<ImportByOrdinal>(symbol).ordinal);
}

std::string CodeViewInfo::symbol_key() const {
    const auto& g = guid;
    uint32_t d1 = le32(g.data());
    uint16_t d2 = le16(g.data() + 4);
    uint16_t d3 = le16(g.data() + 6);
    std::string s = std::format("{:08X}{:04X}{:04X}", d1, d2, d3);
    for (size_t i = 8; i < 16; ++i) {
        s += std::format("{:02X}", g[i]);
    }
    s += std::format("{:X}", age);
    return s;
}

namespace detail {

std::string utf8_lossy(ByteSpan bytes) {
    static constexpr char REPLACEMENT[] = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(bytes.size());
    const size_t n = bytes.size();
    size_t i = 0;
    while (i < n) {
        const uint8_t b = bytes[i];
        if (b < 0x80) {
            out.push_back(char(b));
            ++i;
            continue;
        }
        size_t need = 0;
        uint8_t lo = 0x80, hi = 0xBF;
        if (b >= 0xC2 && b <= 0xDF) {
            need = 1;
        } else if (b == 0xE0) {
            need = 2, lo = 0xA0;
        } else if ((b >= 0xE1 && b <= 0xEC) || b == 0xEE || b == 0xEF) {
            need = 2;
        } else if (b == 0xED) {
            need = 2, hi = 0x9F;
        } else if (b == 0xF0) {
            need = 3, lo = 0x90;
        } else if (b >= 0xF1 && b <= 0xF3) {
            need = 3;
        } else if (b == 0xF4) {
            need = 3, hi = 0x8F;
        } else {
            out += REPLACEMENT;
            ++i;
            continue;
        }
        size_t j = i + 1, k = 0;
        for (; k < need && j < n; ++k, ++j) {
            const uint8_t c = bytes[j];
            const bool ok = k == 0 ? (c >= lo && c <= hi) : (c >= 0x80 && c <= 0xBF);
            if (!ok) {
                break;
            }
        }
        if (k == need) {
            out.append(reinterpret_cast<const char*>(bytes.data() + i), j - i);
        } else {
            out += REPLACEMENT;
        }
        i = j;
    }
    return out;
}

}  // namespace detail

namespace {

std::unexpected<PeError> malformed(std::string detail) {
    return std::unexpected(PeError::malformed(std::move(detail)));
}

constexpr uint16_t IMAGE_NT_OPTIONAL_HDR32_MAGIC = 0x10b;
constexpr uint16_t IMAGE_NT_OPTIONAL_HDR64_MAGIC = 0x20b;
constexpr uint32_t IMAGE_NT_SIGNATURE = 0x00004550;  // "PE\0\0"
constexpr size_t DOS_HEADER_SIZE = 64;
constexpr size_t NT_HEADERS32_SIZE = 4 + 20 + 96;   // without data directories
constexpr size_t NT_HEADERS64_SIZE = 4 + 20 + 112;  // without data directories
constexpr size_t OPTIONAL_HEADER64_SIZE = 112;
constexpr size_t SECTION_HEADER_SIZE = 40;
constexpr size_t IMPORT_DESCRIPTOR_SIZE = 20;
constexpr size_t DELAY_DESCRIPTOR_SIZE = 32;
constexpr size_t EXPORT_DIRECTORY_SIZE = 40;
constexpr size_t DEBUG_DIRECTORY_SIZE = 28;
constexpr uint32_t IMAGE_DEBUG_TYPE_CODEVIEW = 2;
constexpr size_t IMAGE_DIRECTORY_ENTRY_EXPORT = 0;
constexpr size_t IMAGE_DIRECTORY_ENTRY_DEBUG = 6;
constexpr size_t IMAGE_DIRECTORY_ENTRY_TLS = 9;
constexpr size_t IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT = 13;
constexpr uint64_t IMAGE_ORDINAL_FLAG64 = 0x8000000000000000ull;

// Upper bound on TLS callbacks we are willing to walk (defends against garbage).
constexpr size_t MAX_TLS_CALLBACKS = 1024;

constexpr uint8_t BIGOBJ_CLASS_ID[16] = {0xC7, 0xA1, 0xBA, 0xD1, 0xEE, 0xBA, 0xA9, 0x4B,
                                         0xAF, 0x20, 0xFA, 0xF6, 0x6A, 0xA4, 0xDC, 0xB8};

// `object::FileKind::parse` with the features larp builds it with (pe, coff,
// archive): the kind's Debug name, or the error.
Result<std::string> file_kind(ByteSpan data) {
    auto magic = read_bytes_at(data, 0, 16);
    if (!magic) {
        return malformed("Could not read file magic");
    }
    const uint8_t* m = magic->data();
    if (std::memcmp(m, "!<arch>\n", 8) == 0 || std::memcmp(m, "!<thin>\n", 8) == 0) {
        return "Archive";
    }
    if (m[0] == 'M' && m[1] == 'Z') {
        // pe::optional_header_magic; any failure there is "Unknown MS-DOS file".
        auto dos = read_bytes_at(data, 0, DOS_HEADER_SIZE);
        if (dos) {
            uint32_t lfanew = le32(dos->data() + 0x3C);
            auto nt = read_bytes_at(data, lfanew, NT_HEADERS32_SIZE);
            if (nt && le32(nt->data()) == IMAGE_NT_SIGNATURE) {
                uint16_t opt_magic = le16(nt->data() + 24);
                if (opt_magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
                    return "Pe32";
                }
                if (opt_magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
                    return "Pe64";
                }
            }
        }
        return malformed("Unknown MS-DOS file");
    }
    const uint16_t first = le16(m);
    switch (first) {
        case 0x01c4:  // arm
        case 0xaa64:  // arm64
        case 0xa641:  // arm64ec
        case 0x01f0:  // ppc
        case 0x01f1:
        case 0x01f2:
        case 0x014c:  // x86
        case 0x8664:  // x86-64
            return "Coff";
        default:
            break;
    }
    if (m[0] == 0 && m[1] == 0 && m[2] == 0xff && m[3] == 0xff && m[5] == 0) {
        if (m[4] == 0) {
            return "CoffImport";
        }
        if (m[4] == 2) {
            auto header = read_bytes_at(data, 0, 32);
            if (header && std::memcmp(header->data() + 12, BIGOBJ_CLASS_ID, 16) == 0) {
                return "CoffBig";
            }
            return malformed("Unknown anon object file");
        }
    }
    return malformed("Unknown file magic");
}

struct SectionHeader {
    ByteSpan raw_name;  // up to the first NUL
    uint32_t virtual_size;
    uint32_t virtual_address;
    uint32_t size_of_raw_data;
    uint32_t pointer_to_raw_data;
    uint32_t characteristics;

    // File offset and size of the data: the smaller of the raw and virtual sizes.
    std::pair<uint32_t, uint32_t> pe_file_range() const {
        return {pointer_to_raw_data, std::min(virtual_size, size_of_raw_data)};
    }

    std::optional<std::pair<uint32_t, uint32_t>> pe_file_range_at(uint32_t va) const {
        if (va < virtual_address) {
            return std::nullopt;
        }
        const uint32_t offset = va - virtual_address;
        auto [section_offset, section_size] = pe_file_range();
        if (offset >= section_size || section_offset > std::numeric_limits<uint32_t>::max() - offset) {
            return std::nullopt;
        }
        return std::pair{section_offset + offset, section_size - offset};
    }
};

struct SectionTable {
    std::vector<SectionHeader> sections;

    // The data from `va` to the end of the first section holding it; sections
    // whose data is not in the file are skipped.
    std::optional<ByteSpan> pe_data_at(ByteSpan data, uint32_t va) const {
        for (const auto& s : sections) {
            if (auto range = s.pe_file_range_at(va)) {
                if (auto bytes = read_bytes_at(data, range->first, range->second)) {
                    return bytes;
                }
            }
        }
        return std::nullopt;
    }

    // The whole data of the first section holding `va`, and that section's address.
    std::optional<std::pair<ByteSpan, uint32_t>> pe_data_containing(ByteSpan data, uint32_t va) const {
        for (const auto& s : sections) {
            if (va < s.virtual_address) {
                continue;
            }
            const uint32_t offset = va - s.virtual_address;
            auto [section_offset, section_size] = s.pe_file_range();
            if (offset < section_size) {
                if (auto bytes = read_bytes_at(data, section_offset, section_size)) {
                    return std::pair{*bytes, s.virtual_address};
                }
            }
        }
        return std::nullopt;
    }
};

struct DataDirectory {
    uint32_t virtual_address;
    uint32_t size;
};

// `PeFile64::parse`: the headers, the data directories and the section table.
struct PeFile {
    ByteSpan data;
    ByteSpan nt;  // the NT headers without the data directories
    std::vector<DataDirectory> directories;
    SectionTable sections;

    uint16_t machine() const { return le16(nt.data() + 4); }
    uint32_t timestamp() const { return le32(nt.data() + 8); }
    uint16_t characteristics() const { return le16(nt.data() + 22); }
    const uint8_t* opt() const { return nt.data() + 24; }
    uint32_t address_of_entry_point() const { return le32(opt() + 16); }
    uint64_t image_base() const { return le64(opt() + 24); }
    uint32_t size_of_image() const { return le32(opt() + 56); }
    uint16_t subsystem() const { return le16(opt() + 68); }
    uint16_t dll_characteristics() const { return le16(opt() + 70); }
    uint64_t size_of_stack_reserve() const { return le64(opt() + 72); }
    uint64_t size_of_stack_commit() const { return le64(opt() + 80); }

    // `DataDirectories::get`: entries with an address of 0 are absent.
    std::optional<DataDirectory> data_directory(size_t index) const {
        if (index >= directories.size() || directories[index].virtual_address == 0) {
            return std::nullopt;
        }
        return directories[index];
    }

    // `ImageDataDirectory::data`.
    Result<ByteSpan> directory_data(const DataDirectory& d) const {
        auto at = sections.pe_data_at(data, d.virtual_address);
        if (!at) {
            return malformed("Invalid data dir virtual address");
        }
        if (d.size > at->size()) {
            return malformed("Invalid data dir size");
        }
        return at->first(d.size);
    }

    static Result<PeFile> parse(ByteSpan data) {
        PeFile f;
        f.data = data;
        auto dos = read_bytes_at(data, 0, DOS_HEADER_SIZE);
        if (!dos) {
            return malformed("Invalid DOS header size or alignment");
        }
        if (le16(dos->data()) != 0x5A4D) {
            return malformed("Invalid DOS magic");
        }
        uint64_t offset = le32(dos->data() + 0x3C);
        auto nt = read_bytes_at(data, offset, NT_HEADERS64_SIZE);
        if (!nt) {
            return malformed("Invalid PE headers offset or size");
        }
        offset += NT_HEADERS64_SIZE;
        f.nt = *nt;
        if (le32(nt->data()) != IMAGE_NT_SIGNATURE) {
            return malformed("Invalid PE magic");
        }
        if (le16(nt->data() + 24) != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            return malformed("Invalid PE optional header magic");
        }
        const uint16_t size_of_optional_header = le16(nt->data() + 20);
        if (size_of_optional_header < OPTIONAL_HEADER64_SIZE) {
            return malformed("PE optional header size is too small");
        }
        const uint64_t optional_data_size = size_of_optional_header - OPTIONAL_HEADER64_SIZE;
        auto optional_data = read_bytes_at(data, offset, optional_data_size);
        if (!optional_data) {
            return malformed("Invalid PE optional header size");
        }
        offset += optional_data_size;
        const uint64_t number = le32(f.opt() + 108);
        if (number * 8 > optional_data->size()) {
            return malformed("Invalid PE number of RVA and sizes");
        }
        for (uint64_t i = 0; i < number; ++i) {
            const uint8_t* d = optional_data->data() + i * 8;
            f.directories.push_back({le32(d), le32(d + 4)});
        }
        const uint64_t number_of_sections = le16(nt->data() + 6);
        auto table = read_bytes_at(data, offset, number_of_sections * SECTION_HEADER_SIZE);
        if (!table) {
            return malformed("Invalid COFF/PE section headers");
        }
        for (uint64_t i = 0; i < number_of_sections; ++i) {
            const uint8_t* s = table->data() + i * SECTION_HEADER_SIZE;
            const void* nul = std::memchr(s, 0, 8);
            const size_t name_len = nul ? size_t(static_cast<const uint8_t*>(nul) - s) : 8;
            f.sections.sections.push_back({
                ByteSpan(s, name_len),
                le32(s + 8),
                le32(s + 12),
                le32(s + 16),
                le32(s + 20),
                le32(s + 36),
            });
        }
        return f;
    }
};

// The import tables and the delay-load table differ only in where names live
// and in their error texts.
struct NameTable {
    Bytes section;
    uint32_t section_address;
    bool delay;

    // `ImportTable::import` / `DelayLoadImportTable::import`.
    Result<ImportSymbol> import(uint64_t thunk) const {
        if (thunk & IMAGE_ORDINAL_FLAG64) {
            return ImportByOrdinal{uint16_t(thunk)};
        }
        const uint32_t address = uint32_t(thunk) & 0x7fff'ffff;
        Bytes d = section;
        if (!d.skip(size_t(uint32_t(address - section_address)))) {
            return malformed(delay ? "Invalid PE delay load import thunk address" : "Invalid PE import thunk address");
        }
        auto hint = d.read_u16();
        if (!hint) {
            return malformed(delay ? "Missing PE delay load import thunk hint" : "Missing PE import thunk hint");
        }
        auto name = d.read_string();
        if (!name || name->empty()) {
            return malformed(delay ? "Missing PE delay load import thunk name" : "Missing PE import thunk name");
        }
        return ImportByName{*hint, utf8_lossy(*name)};
    }
};

// Pairs each name-table entry with its IAT slot. The IAT RVA is not checked
// by `object`, so every slot is checked to lie inside the image here.
Result<std::vector<ImportEntry>> entries(Bytes thunks, uint32_t iat_rva, uint32_t size_of_image, const NameTable& names) {
    std::vector<ImportEntry> out;
    for (;;) {
        auto thunk = thunks.read_u64();
        if (!thunk) {
            return malformed("Missing PE null import thunk");
        }
        if ((uint32_t(*thunk) & 0x7fff'ffff) == 0) {
            break;
        }
        const uint64_t offset = uint64_t(out.size()) * 8;
        const uint64_t rva = uint64_t(iat_rva) + offset;
        if (offset > std::numeric_limits<uint32_t>::max() || rva + 8 > size_of_image) {
            return malformed(std::format("IAT at {:#x} runs outside the image", iat_rva));
        }
        auto symbol = names.import(*thunk);
        if (!symbol) {
            return std::unexpected(symbol.error());
        }
        out.push_back({std::move(*symbol), uint32_t(rva)});
    }
    return out;
}

Result<std::vector<ImportModule>> parse_imports(const PeFile& file, uint32_t size_of_image) {
    std::vector<ImportModule> modules;
    auto dir = file.data_directory(layout::dir::IMPORT);
    if (!dir) {
        return modules;
    }
    // `ImportTable::from_sections`.
    const uint32_t import_address = dir->virtual_address;
    auto containing = file.sections.pe_data_containing(file.data, import_address);
    if (!containing) {
        return malformed("Invalid import data dir virtual address");
    }
    const Bytes import_section{containing->first};
    const uint32_t import_section_address = containing->second;
    NameTable names{import_section, import_section_address, false};
    const size_t descriptors_offset = size_t(uint32_t(import_address - import_section_address));
    // Names may sit in another section; the first descriptor's name says which.
    {
        Bytes d = import_section;
        if (d.skip(descriptors_offset)) {
            if (auto first = d.read_bytes(IMPORT_DESCRIPTOR_SIZE)) {
                const uint8_t* p = first->data();
                const bool null = le32(p) == 0 && le32(p + 4) == 0 && le32(p + 8) == 0 && le32(p + 12) == 0 &&
                                  le32(p + 16) == 0;
                if (!null) {
                    if (auto name_section = file.sections.pe_data_containing(file.data, le32(p + 12))) {
                        names.section = Bytes{name_section->first};
                        names.section_address = name_section->second;
                    }
                }
            }
        }
    }

    Bytes descriptors = import_section;
    if (!descriptors.skip(descriptors_offset)) {
        return malformed("Invalid PE import descriptor address");
    }
    for (;;) {
        auto desc = descriptors.read_bytes(IMPORT_DESCRIPTOR_SIZE);
        if (!desc) {
            return malformed("Missing PE null import descriptor");
        }
        const uint8_t* p = desc->data();
        const uint32_t original_first_thunk = le32(p);
        const uint32_t name_rva = le32(p + 12);
        const uint32_t first_thunk = le32(p + 16);
        if (original_first_thunk == 0 && le32(p + 4) == 0 && le32(p + 8) == 0 && name_rva == 0 && first_thunk == 0) {
            break;
        }
        const uint32_t iat_rva = first_thunk;
        // Prefer the unbound name table; fall back to the IAT for old linkers.
        const uint32_t int_rva = original_first_thunk == 0 ? iat_rva : original_first_thunk;
        auto dll = names.section.read_string_at(size_t(uint32_t(name_rva - names.section_address)));
        if (!dll) {
            return malformed("Invalid PE import descriptor name");
        }
        Bytes thunks = import_section;
        if (!thunks.skip(size_t(uint32_t(int_rva - import_section_address)))) {
            return malformed("Invalid PE import thunk table address");
        }
        auto list = entries(thunks, iat_rva, size_of_image, names);
        if (!list) {
            return std::unexpected(list.error());
        }
        modules.push_back({utf8_lossy(*dll), std::move(*list)});
    }
    return modules;
}

Result<std::vector<ImportModule>> parse_delay_imports(const PeFile& file, uint32_t size_of_image) {
    std::vector<ImportModule> modules;
    auto dir = file.data_directory(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT);
    if (!dir) {
        return modules;
    }
    const uint32_t import_address = dir->virtual_address;
    auto containing = file.sections.pe_data_containing(file.data, import_address);
    if (!containing) {
        return malformed("Invalid import data dir virtual address");
    }
    const NameTable table{Bytes{containing->first}, containing->second, true};
    Bytes descriptors = table.section;
    if (!descriptors.skip(size_t(uint32_t(import_address - table.section_address)))) {
        return malformed("Invalid PE delay-load import descriptor address");
    }
    for (;;) {
        auto desc = descriptors.read_bytes(DELAY_DESCRIPTOR_SIZE);
        if (!desc) {
            return malformed("Missing PE null delay-load import descriptor");
        }
        const uint8_t* p = desc->data();
        bool null = true;
        for (size_t i = 0; i < DELAY_DESCRIPTOR_SIZE; i += 4) {
            null = null && le32(p + i) == 0;
        }
        if (null) {
            break;
        }
        const uint32_t dll_name_rva = le32(p + 4);
        const uint32_t import_address_table_rva = le32(p + 12);
        const uint32_t import_name_table_rva = le32(p + 16);
        auto dll = table.section.read_string_at(size_t(uint32_t(dll_name_rva - table.section_address)));
        if (!dll) {
            return malformed("Invalid PE import descriptor name");
        }
        Bytes thunks = table.section;
        if (!thunks.skip(size_t(uint32_t(import_name_table_rva - table.section_address)))) {
            return malformed("Invalid PE delay load import thunk table address");
        }
        auto list = entries(thunks, import_address_table_rva, size_of_image, table);
        if (!list) {
            return std::unexpected(list.error());
        }
        modules.push_back({utf8_lossy(*dll), std::move(*list)});
    }
    return modules;
}

// `object`'s parse_ordinal: decimal digits that fit in a u16.
std::optional<uint16_t> parse_ordinal(ByteSpan digits) {
    if (digits.empty()) {
        return std::nullopt;
    }
    uint32_t result = 0;
    for (uint8_t c : digits) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        result = result * 10 + (c - '0');
        if (result > 0xffff) {
            return std::nullopt;
        }
    }
    return uint16_t(result);
}

Result<std::vector<ExportInfo>> parse_exports(const PeFile& file) {
    std::vector<ExportInfo> out;
    auto dir = file.data_directory(IMAGE_DIRECTORY_ENTRY_EXPORT);
    if (!dir) {
        return out;
    }
    const uint32_t va = dir->virtual_address;
    auto export_data = file.directory_data(*dir);
    if (!export_data) {
        return std::unexpected(export_data.error());
    }
    // `ExportTable::parse`.
    const Bytes data{*export_data};
    if (data.len() < EXPORT_DIRECTORY_SIZE) {
        return malformed("Invalid PE export dir size");
    }
    const uint8_t* d = data.s.data();
    const uint32_t base = le32(d + 16);
    if (base > 0xffff) {
        return malformed("Invalid PE export ordinal base");
    }
    const uint16_t ordinal_base = uint16_t(base);
    // A slice of `count` items of `size` bytes at `address` inside the directory's data.
    auto slice = [&](uint32_t address, size_t count, size_t size) -> std::optional<ByteSpan> {
        const size_t at = size_t(uint32_t(address - va));
        if (at > data.len() || count > (data.len() - at) / size) {
            return std::nullopt;
        }
        return data.s.subspan(at, count * size);
    };
    ByteSpan addresses;
    const uint32_t address_of_functions = le32(d + 28);
    if (address_of_functions != 0) {
        const size_t number = le32(d + 20);
        // Ordinals must fit in a u16, so this bounds every valid address index too.
        const size_t max_index = size_t(0xffff - ordinal_base);
        if (number > max_index + 1) {
            return malformed("Invalid PE export number of functions");
        }
        auto s = slice(address_of_functions, number, 4);
        if (!s) {
            return malformed("Invalid PE export address table");
        }
        addresses = *s;
    }
    ByteSpan names, name_ordinals;
    const uint32_t address_of_names = le32(d + 32);
    const uint32_t address_of_name_ordinals = le32(d + 36);
    if (address_of_names != 0) {
        if (address_of_name_ordinals == 0) {
            return malformed("Missing PE export ordinal table");
        }
        const size_t number = le32(d + 24);
        auto n = slice(address_of_names, number, 4);
        if (!n) {
            return malformed("Invalid PE export name pointer table");
        }
        auto o = slice(address_of_name_ordinals, number, 2);
        if (!o) {
            return malformed("Invalid PE export ordinal table");
        }
        names = *n;
        name_ordinals = *o;
    }

    // `ExportTable::exports`: every address slot, then the names given to them.
    struct Export {
        uint16_t ordinal;
        uint32_t address;  // when not forwarded
        std::optional<std::pair<ByteSpan, std::variant<ByteSpan, uint16_t>>> forward;
        std::optional<ByteSpan> name;
    };
    std::vector<Export> exports;
    const size_t count = addresses.size() / 4;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t address = le32(addresses.data() + i * 4);
        Export e{uint16_t(ordinal_base + i), address, std::nullopt, std::nullopt};
        const size_t forward_offset = size_t(uint32_t(address - va));
        if (forward_offset < data.len()) {
            auto forward = data.read_string_at(forward_offset);
            if (!forward) {
                return malformed("Invalid PE forwarded export address");
            }
            auto dot = std::find(forward->rbegin(), forward->rend(), uint8_t('.'));
            if (dot == forward->rend()) {
                return malformed("Missing PE forwarded export separator");
            }
            const size_t i_dot = size_t(forward->rend() - dot) - 1;
            const ByteSpan library = forward->first(i_dot);
            const ByteSpan rest = forward->subspan(i_dot + 1);
            if (!rest.empty() && rest[0] == '#') {
                auto ordinal = parse_ordinal(rest.subspan(1));
                if (!ordinal) {
                    return malformed("Invalid PE forwarded export ordinal");
                }
                e.forward = std::pair{library, std::variant<ByteSpan, uint16_t>(*ordinal)};
            } else if (rest.empty()) {
                return malformed("Missing PE forwarded export name");
            } else {
                e.forward = std::pair{library, std::variant<ByteSpan, uint16_t>(rest)};
            }
        }
        exports.push_back(e);
    }
    const size_t named = names.size() / 4;
    for (size_t i = 0; i < named; ++i) {
        const uint32_t name_pointer = le32(names.data() + i * 4);
        const uint16_t index = le16(name_ordinals.data() + i * 2);
        auto name = data.read_string_at(size_t(uint32_t(name_pointer - va)));
        if (!name) {
            return malformed("Invalid PE export name pointer");
        }
        if (index >= exports.size()) {
            return malformed("Invalid PE export ordinal");
        }
        exports[index].name = *name;
    }

    for (const auto& e : exports) {
        // An address of 0 marks an unused slot in the address table (a gap
        // in the ordinals), not an export at the image base.
        if (!e.forward && e.address == 0) {
            continue;
        }
        ExportInfo info;
        if (e.name) {
            info.name = utf8_lossy(*e.name);
        }
        info.ordinal = e.ordinal;
        if (!e.forward) {
            info.rva = e.address;
        } else if (auto* by_name = std::get_if<ByteSpan>(&e.forward->second)) {
            info.forward = utf8_lossy(e.forward->first) + "." + utf8_lossy(*by_name);
        } else {
            info.forward = std::format("{}.#{}", utf8_lossy(e.forward->first), std::get<uint16_t>(e.forward->second));
        }
        out.push_back(std::move(info));
    }
    return out;
}

Result<uint32_t> va_to_rva(uint64_t va, uint64_t image_base) {
    if (va < image_base || va - image_base > std::numeric_limits<uint32_t>::max()) {
        return malformed(std::format("VA 0x{:x} is outside the image", va));
    }
    return uint32_t(va - image_base);
}

Result<std::optional<TlsInfo>> parse_tls(const PeFile& file, uint64_t image_base) {
    auto dd = file.data_directory(IMAGE_DIRECTORY_ENTRY_TLS);
    if (!dd || dd->virtual_address == 0) {
        return std::nullopt;
    }
    const uint32_t directory_rva = dd->virtual_address;
    auto tls = file.sections.pe_data_at(file.data, directory_rva);
    if (!tls) {
        return malformed("TLS directory outside of sections");
    }
    auto callbacks_va = layout::read_u64(*tls, layout::TLS64_ADDRESS_OF_CALLBACKS);
    if (!callbacks_va) {
        return malformed("truncated TLS directory");
    }
    std::vector<uint32_t> callback_rvas;
    if (*callbacks_va != 0) {
        auto array_rva = va_to_rva(*callbacks_va, image_base);
        if (!array_rva) {
            return std::unexpected(array_rva.error());
        }
        auto array = file.sections.pe_data_at(file.data, *array_rva);
        if (!array) {
            return malformed("TLS callback array outside of sections");
        }
        const size_t slots = std::min(array->size() / 8, MAX_TLS_CALLBACKS);
        for (size_t i = 0; i < slots; ++i) {
            const uint64_t va = le64(array->data() + i * 8);
            if (va == 0) {
                break;
            }
            auto rva = va_to_rva(va, image_base);
            if (!rva) {
                return std::unexpected(rva.error());
            }
            callback_rvas.push_back(*rva);
        }
    }
    return TlsInfo{directory_rva, *callbacks_va, std::move(callback_rvas)};
}

// `PeFile::pdb_info`: the first CodeView record with an RSDS signature.
Result<std::optional<CodeViewInfo>> pdb_info(const PeFile& file) {
    auto dd = file.data_directory(IMAGE_DIRECTORY_ENTRY_DEBUG);
    if (!dd) {
        return std::nullopt;
    }
    auto debug_data = file.directory_data(*dd);
    if (!debug_data) {
        return std::unexpected(debug_data.error());
    }
    if (debug_data->size() % DEBUG_DIRECTORY_SIZE != 0) {
        return malformed("Invalid PE debug dir size");
    }
    for (size_t at = 0; at < debug_data->size(); at += DEBUG_DIRECTORY_SIZE) {
        const uint8_t* dir = debug_data->data() + at;
        if (le32(dir + 12) != IMAGE_DEBUG_TYPE_CODEVIEW) {
            continue;
        }
        auto raw = read_bytes_at(file.data, le32(dir + 24), le32(dir + 16));
        if (!raw) {
            return malformed("Invalid CodeView Info address");
        }
        Bytes info{*raw};
        auto sig = info.read_bytes(4);
        if (!sig) {
            return malformed("Invalid CodeView signature");
        }
        if (std::memcmp(sig->data(), "RSDS", 4) != 0) {
            continue;
        }
        auto guid = info.read_bytes(16);
        if (!guid) {
            return malformed("Invalid CodeView GUID");
        }
        auto age = info.read_u32();
        if (!age) {
            return malformed("Invalid CodeView Age");
        }
        auto path = info.read_string();
        if (!path) {
            return malformed("Invalid CodeView file path");
        }
        CodeViewInfo cv;
        cv.pdb_path = utf8_lossy(*path);
        std::copy(guid->begin(), guid->end(), cv.guid.begin());
        cv.age = *age;
        return cv;
    }
    return std::nullopt;
}

bool has_flag(uint16_t value, uint16_t flag) { return (value & flag) != 0; }

}  // namespace

Result<ImageInfo> ImageInfo::parse(std::span<const uint8_t> data) {
    auto kind = file_kind(data);
    if (!kind) {
        return std::unexpected(kind.error());
    }
    if (*kind != "Pe64") {
        return std::unexpected(PeError::unsupported(std::format("expected PE32+, found {}", *kind)));
    }
    auto parsed = PeFile::parse(data);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }
    const PeFile& file = *parsed;

    ImageInfo info;
    info.machine = file.machine();
    if (info.machine != MACHINE_AMD64) {
        return std::unexpected(PeError::unsupported(std::format("machine 0x{:04x} is not AMD64", info.machine)));
    }

    for (const auto& s : file.sections.sections) {
        info.sections.push_back({utf8_lossy(s.raw_name), s.virtual_address, s.virtual_size, s.pointer_to_raw_data,
                                 s.size_of_raw_data, s.characteristics});
    }

    auto dir_present = [&](size_t index) {
        auto d = file.data_directory(index);
        return d && d->virtual_address != 0 && d->size != 0;
    };

    const uint32_t size_of_image = file.size_of_image();
    auto imports = parse_imports(file, size_of_image);
    if (!imports) {
        return std::unexpected(imports.error());
    }
    auto delay_imports = parse_delay_imports(file, size_of_image);
    if (!delay_imports) {
        return std::unexpected(delay_imports.error());
    }
    auto exports = parse_exports(file);
    if (!exports) {
        return std::unexpected(exports.error());
    }
    auto tls = parse_tls(file, file.image_base());
    if (!tls) {
        return std::unexpected(tls.error());
    }
    auto codeview = pdb_info(file);
    if (!codeview) {
        return std::unexpected(codeview.error());
    }

    info.characteristics = file.characteristics();
    info.timestamp = file.timestamp();
    info.subsystem = file.subsystem();
    info.dll_characteristics = file.dll_characteristics();
    info.image_base = file.image_base();
    info.size_of_image = size_of_image;
    info.entry_rva = file.address_of_entry_point();
    info.stack_reserve = file.size_of_stack_reserve();
    info.stack_commit = file.size_of_stack_commit();
    info.imports = std::move(*imports);
    info.delay_imports = std::move(*delay_imports);
    info.exports = std::move(*exports);
    info.tls = std::move(*tls);
    info.has_relocations = dir_present(layout::dir::BASERELOC) &&
                           !has_flag(info.characteristics, layout::file_flags::RELOCS_STRIPPED);
    info.has_exception_table = dir_present(layout::dir::EXCEPTION);
    info.has_load_config = dir_present(layout::dir::LOAD_CONFIG);
    info.codeview = std::move(*codeview);
    return info;
}

bool ImageInfo::is_dll() const { return has_flag(characteristics, layout::file_flags::DLL); }

std::optional<uint32_t> ImageInfo::rva_to_file_offset(uint32_t rva) const {
    for (const auto& s : sections) {
        if (rva < s.rva) {
            continue;
        }
        const uint32_t delta = rva - s.rva;
        // Raw data may be padded past the virtual size; that padding is
        // not part of the section in memory.
        const uint32_t backed = s.virtual_size == 0 ? s.file_size : std::min(s.virtual_size, s.file_size);
        if (delta >= backed) {
            continue;
        }
        // Header values are untrusted: an offset near 4 GiB overflows, and
        // then the next section is tried, as the Rust find_map does.
        if (s.file_offset > std::numeric_limits<uint32_t>::max() - delta) {
            continue;
        }
        return s.file_offset + delta;
    }
    return std::nullopt;
}

size_t ImageInfo::import_count() const {
    size_t n = 0;
    for (const auto& m : imports) {
        n += m.entries.size();
    }
    return n;
}

const char* ImageInfo::subsystem_name() const {
    using namespace layout::subsystem;
    switch (subsystem) {
        case WINDOWS_GUI:
            return "windows-gui";
        case WINDOWS_CUI:
            return "windows-cui";
        case XBOX:
            return "xbox";
        case XBOX_CODE_CATALOG:
            return "xbox-code-catalog";
        default:
            return "other";
    }
}

}  // namespace larp::pe
