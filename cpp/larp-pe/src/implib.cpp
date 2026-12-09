// C++ port of crates/larp-pe/src/implib.rs, with the parts of the `object`
// crate (0.41: ArchiveFile, ArchiveMember, coff::ImportFile) that it calls.
//
// One difference: `object` also reads AIX big and z/OS archives. Import
// libraries are never either, so those are refused here as an unknown archive.
#include "larp/pe/implib.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

#include "bytes.hpp"

namespace larp::pe::implib {

using detail::Bytes;
using detail::ByteSpan;
using detail::le16;
using detail::le32;
using detail::read_bytes_at;
using detail::utf8_lossy;

namespace {

std::unexpected<PeError> malformed(std::string detail) {
    return std::unexpected(PeError::malformed(std::move(detail)));
}

constexpr size_t MEMBER_HEADER_SIZE = 60;
constexpr size_t IMPORT_OBJECT_HEADER_SIZE = 20;

bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

// `object`'s parse_u64_digits (radix 10): digits up to a space or the end.
std::optional<uint64_t> parse_u64_digits(ByteSpan digits) {
    if (!digits.empty() && digits[0] == ' ') {
        return std::nullopt;
    }
    uint64_t result = 0;
    for (uint8_t c : digits) {
        if (c == ' ') {
            return result;
        }
        if (!is_digit(c)) {
            return std::nullopt;
        }
        const uint64_t x = c - '0';
        if (result > (std::numeric_limits<uint64_t>::max() - x) / 10) {
            return std::nullopt;
        }
        result = result * 10 + x;
    }
    return result;
}

// A name `/123` in the GNU/COFF long-names member: up to `/\n` or NUL.
std::optional<ByteSpan> parse_sysv_extended_name(ByteSpan digits, ByteSpan names) {
    auto offset = parse_u64_digits(digits);
    if (!offset || *offset > names.size()) {
        return std::nullopt;
    }
    ByteSpan name_data = names.subspan(size_t(*offset));
    auto end = std::find_if(name_data.begin(), name_data.end(), [](uint8_t c) { return c == '\n' || c == 0; });
    if (end == name_data.end()) {
        return std::nullopt;
    }
    const size_t len = size_t(end - name_data.begin());
    if (*end == '\n') {
        if (len < 1 || name_data[len - 1] != '/') {
            return std::nullopt;
        }
        return name_data.first(len - 1);
    }
    return name_data.first(len);
}

struct Member {
    ByteSpan name;
    uint64_t offset;  // 0 for a thin member
    uint64_t size;

    Result<ByteSpan> data(ByteSpan file) const {
        if (offset == 0) {
            return ByteSpan{};
        }
        auto bytes = read_bytes_at(file, offset, size);
        if (!bytes) {
            return malformed("Archive member size is too large");
        }
        return *bytes;
    }
};

// `ArchiveMember::parse`: the header at `offset`, which is moved past the member.
Result<Member> parse_member(ByteSpan data, uint64_t& offset, ByteSpan names, bool thin) {
    auto header = read_bytes_at(data, offset, MEMBER_HEADER_SIZE);
    if (!header) {
        return malformed("Invalid archive member header");
    }
    offset += MEMBER_HEADER_SIZE;
    const uint8_t* h = header->data();
    if (h[58] != '`' || h[59] != '\n') {
        return malformed("Invalid archive terminator");
    }
    auto header_file_size = parse_u64_digits(ByteSpan(h + 48, 10));
    if (!header_file_size) {
        return malformed("Invalid archive member size");
    }
    uint64_t file_offset = offset;
    uint64_t file_size = *header_file_size;

    const ByteSpan raw_name(h, 16);
    ByteSpan name;
    if (h[0] == '/' && is_digit(h[1])) {
        auto n = parse_sysv_extended_name(raw_name.subspan(1), names);
        if (!n) {
            return malformed("Invalid archive extended name offset");
        }
        name = *n;
    } else if (std::memcmp(h, "#1/", 3) == 0 && is_digit(h[3])) {
        // BSD: the name is the first `len` bytes of the member's data.
        auto len = parse_u64_digits(raw_name.subspan(3));
        std::optional<ByteSpan> name_data;
        if (len && *len <= file_size) {
            name_data = read_bytes_at(data, file_offset, *len);
        }
        if (!name_data) {
            return malformed("Invalid archive extended name length");
        }
        file_size -= *len;
        file_offset += *len;
        auto nul = std::find(name_data->begin(), name_data->end(), uint8_t(0));
        name = name_data->first(size_t(nul - name_data->begin()));
    } else if (h[0] == '/') {
        auto space = std::find(raw_name.begin(), raw_name.end(), uint8_t(' '));
        name = raw_name.first(size_t(space - raw_name.begin()));
    } else {
        auto end = std::find(raw_name.begin(), raw_name.end(), uint8_t('/'));
        if (end == raw_name.end()) {
            end = std::find(raw_name.begin(), raw_name.end(), uint8_t(' '));
        }
        name = raw_name.first(size_t(end - raw_name.begin()));
    }

    auto is = [&](const char* s) { return name.size() == std::strlen(s) && std::memcmp(name.data(), s, name.size()) == 0; };
    if (thin && !is("/") && !is("//") && !is("/SYM64/")) {
        return Member{name, 0, file_size};
    }

    if (offset > std::numeric_limits<uint64_t>::max() - *header_file_size) {
        return malformed("Archive member size is too large");
    }
    offset += *header_file_size;
    if ((*header_file_size & 1) != 0 && offset != std::numeric_limits<uint64_t>::max()) {
        offset += 1;
    }
    return Member{name, file_offset, file_size};
}

bool name_is(const Member& m, const char* s) {
    return m.name.size() == std::strlen(s) && std::memcmp(m.name.data(), s, m.name.size()) == 0;
}

// A short import object (`IMPORT_OBJECT_HEADER` and its names), or nothing if
// the member is anything else.
std::optional<LibImport> parse_import_file(ByteSpan bytes) {
    if (bytes.size() < IMPORT_OBJECT_HEADER_SIZE) {
        return std::nullopt;
    }
    const uint8_t* h = bytes.data();
    if (le16(h) != 0 || le16(h + 2) != 0xffff || le16(h + 4) != 0) {
        return std::nullopt;
    }
    const uint32_t size_of_data = le32(h + 12);
    const uint16_t ordinal_or_hint = le16(h + 16);
    const uint16_t flags = le16(h + 18);
    auto body = read_bytes_at(bytes, IMPORT_OBJECT_HEADER_SIZE, size_of_data);
    if (!body) {
        return std::nullopt;
    }
    Bytes data{*body};
    auto symbol = data.read_string();
    if (!symbol) {
        return std::nullopt;
    }
    auto dll = data.read_string();
    if (!dll) {
        return std::nullopt;
    }
    const uint16_t name_type = (flags >> 2) & 0b111;
    std::optional<ByteSpan> export_name;
    if (name_type == 4) {
        export_name = data.read_string();
        if (!export_name) {
            return std::nullopt;
        }
    }

    LibImport import;
    switch (flags & 0b11) {
        case 0:
            import.kind = LibImportKind::Code;
            break;
        case 1:
            import.kind = LibImportKind::Data;
            break;
        case 2:
            import.kind = LibImportKind::Const;
            break;
        default:
            return std::nullopt;
    }
    // Unmangles a name by removing a `?`, `@` or `_` prefix.
    auto strip_prefix = [](ByteSpan s) {
        return (!s.empty() && (s[0] == '?' || s[0] == '@' || s[0] == '_')) ? s.subspan(1) : s;
    };
    std::optional<ByteSpan> name;
    switch (name_type) {
        case 0:  // IMPORT_OBJECT_ORDINAL
            break;
        case 1:  // IMPORT_OBJECT_NAME
            name = *symbol;
            break;
        case 2:  // IMPORT_OBJECT_NAME_NO_PREFIX
            name = strip_prefix(*symbol);
            break;
        case 3: {  // IMPORT_OBJECT_NAME_UNDECORATE
            ByteSpan s = strip_prefix(*symbol);
            auto at = std::find(s.begin(), s.end(), uint8_t('@'));
            name = s.first(size_t(at - s.begin()));
            break;
        }
        case 4:  // IMPORT_OBJECT_NAME_EXPORTAS
            name = export_name;
            break;
        default:
            return std::nullopt;
    }
    import.dll = utf8_lossy(*dll);
    if (name) {
        import.export_ = ImportByName{0, utf8_lossy(*name)};
    } else {
        import.export_ = ImportByOrdinal{ordinal_or_hint};
    }
    return import;
}

}  // namespace

Result<ImportLibrary> ImportLibrary::parse(std::span<const uint8_t> data) {
    // `ArchiveFile::parse`.
    const uint64_t len = data.size();
    auto magic = read_bytes_at(data, 0, 8);
    if (!magic) {
        return malformed("Invalid archive size");
    }
    bool thin;
    if (std::memcmp(magic->data(), "!<thin>\n", 8) == 0) {
        thin = true;
    } else if (std::memcmp(magic->data(), "!<arch>\n", 8) == 0) {
        thin = false;
    } else {
        return malformed("Unsupported archive identifier");
    }
    uint64_t tail = 8;
    uint64_t members_offset = tail;
    ByteSpan names;

    // The symbol tables and the long-names member come first; members start after them.
    auto next = [&](uint64_t& at) -> Result<std::optional<Member>> {
        if (at >= len) {
            return std::nullopt;
        }
        auto m = parse_member(data, at, names, thin);
        if (!m) {
            return std::unexpected(m.error());
        }
        return *m;
    };
    auto take_names = [&](const Member& m) -> Result<void> {
        auto d = m.data(data);
        if (!d) {
            return std::unexpected(d.error());
        }
        names = *d;
        return {};
    };

    auto first = next(tail);
    if (!first) {
        return std::unexpected(first.error());
    }
    if (*first) {
        const Member& m = **first;
        if (name_is(m, "/")) {
            members_offset = tail;
            auto second = next(tail);
            if (!second) {
                return std::unexpected(second.error());
            }
            if (*second) {
                if (name_is(**second, "//")) {
                    if (auto r = take_names(**second); !r) {
                        return std::unexpected(r.error());
                    }
                    members_offset = tail;
                } else if (name_is(**second, "/")) {
                    // COFF: a second symbol table, then maybe long names and EC symbols.
                    members_offset = tail;
                    auto third = next(tail);
                    if (!third) {
                        return std::unexpected(third.error());
                    }
                    if (*third && name_is(**third, "//")) {
                        if (auto r = take_names(**third); !r) {
                            return std::unexpected(r.error());
                        }
                        members_offset = tail;
                        third = next(tail);
                        if (!third) {
                            return std::unexpected(third.error());
                        }
                    }
                    if (*third && name_is(**third, "/<ECSYMBOLS>/")) {
                        members_offset = tail;
                    }
                }
            }
        } else if (name_is(m, "/SYM64/")) {
            members_offset = tail;
            auto second = next(tail);
            if (!second) {
                return std::unexpected(second.error());
            }
            if (*second && name_is(**second, "//")) {
                if (auto r = take_names(**second); !r) {
                    return std::unexpected(r.error());
                }
                members_offset = tail;
            }
        } else if (name_is(m, "//")) {
            if (auto r = take_names(m); !r) {
                return std::unexpected(r.error());
            }
            members_offset = tail;
        } else if (name_is(m, "__.SYMDEF") || name_is(m, "__.SYMDEF SORTED") || name_is(m, "__.SYMDEF_64") ||
                   name_is(m, "__.SYMDEF_64 SORTED")) {
            members_offset = tail;
        }
    }

    ImportLibrary lib;
    uint64_t offset = members_offset;
    while (offset < len) {
        auto member = parse_member(data, offset, names, thin);
        if (!member) {
            return std::unexpected(member.error());
        }
        auto bytes = member->data(data);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        if (auto import = parse_import_file(*bytes)) {
            lib.imports.push_back(std::move(*import));
        } else {
            lib.other_members += 1;
        }
    }
    std::sort(lib.imports.begin(), lib.imports.end());
    lib.imports.erase(std::unique(lib.imports.begin(), lib.imports.end()), lib.imports.end());
    return lib;
}

}  // namespace larp::pe::implib
