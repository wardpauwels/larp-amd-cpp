// Static data of the title's moved out of its image, with room behind it.
//
// A table the title's code indexes has the size its build gave it, and its
// neighbours in `.data` begin where it ends. To give it more elements it is
// moved: a block of ours near the image takes its bytes, zeroes follow them,
// and every instruction that addresses the table is aimed at the block. The
// elements the title knows keep their places relative to each other, so code
// that names one of them by its own address (an unrolled loop over all of
// them) is as right as it was.
//
// What addresses a table is found in the code itself, not listed by the
// caller: x86-64 code reaches static data through a RIP-relative operand, so
// every 32-bit field of the code that, read as such a displacement, lands in
// a moved range is a candidate, and the instruction around it (decoded from
// the start of its function, which the image's function table gives) says
// whether it is one. The caller says how many references each range has in
// the build it was written for; with another count nothing is moved. The same
// holds if anything else could reach a range: an absolute pointer the image's
// relocations name, or an operand that carries the range's offset from the
// image base as a displacement.
//
// What this cannot see is a range reached from an address outside it (a
// member of a larger object, addressed from the object's start), and pointers
// the title computes at run time and keeps: the caller answers for those
// (`Moved::extra` takes the first kind, site by site).
#include <algorithm>
#include <cstring>
#include <format>
#include <tuple>

#include "internal.hpp"
#include "larp/core/logging.hpp"
#include "x86.hpp"

namespace larp::loader {

std::string MoveError::message() const {
    switch (kind) {
        case Kind::Headers:
            return "the image's headers cannot be read";
        case Kind::Sites:
            return std::format("range {} (title+{:#x}) has {} references in this image, not {}", range, at, found,
                               expected);
        case Kind::Pointer:
            return std::format("an absolute pointer at title+{:#x} points into range {}", at, range);
        case Kind::ImageRelative:
            return std::format("the operand at title+{:#x} may address range {} from the image base", at, range);
        case Kind::Extra:
            return std::format("the instruction at title+{:#x} named for range {} has no RIP-relative operand", at,
                               range);
        case Kind::NoRoom:
            return std::format("no room near the image for {:#x} bytes", bytes);
        case Kind::Reach:
            return std::format("the block of ours is out of reach of the reference at title+{:#x}", at);
        case Kind::Protect:
            return std::format("the code at title+{:#x} cannot be made writable", at);
    }
    return {};
}

namespace {

struct Layout {
    // Executable sections, as offsets in the image: [start, end).
    std::vector<std::pair<std::uint32_t, std::uint32_t>> code;
    // The function table: (begin, end), sorted.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> functions;
    // Offsets in the image of its absolute 64-bit pointers.
    std::vector<std::uint32_t> pointers;
};

std::uint16_t u16_at(std::size_t base, std::size_t at) {
    std::uint16_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(base + at), 2);
    return v;
}
std::uint32_t u32_at(std::size_t base, std::size_t at) {
    std::uint32_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(base + at), 4);
    return v;
}

// `base` is a mapped PE32+ image: the headers of a mapped image, each read
// inside its first page or where the headers say a directory lies.
std::optional<Layout> read_layout(std::size_t base) {
    if (u16_at(base, 0) != 0x5A4D) {
        return std::nullopt;
    }
    const std::size_t pe = u32_at(base, 0x3C);
    if (u32_at(base, pe) != 0x4550 || u16_at(base, pe + 24) != 0x20B) {
        return std::nullopt;
    }
    const std::size_t sections = u16_at(base, pe + 6);
    const std::size_t optional = pe + 24;
    const std::size_t first = optional + u16_at(base, pe + 20);
    auto directory = [&](std::size_t i) {
        return std::pair<std::uint32_t, std::uint32_t>(u32_at(base, optional + 112 + 8 * i),
                                                       u32_at(base, optional + 112 + 8 * i + 4));
    };
    Layout out;
    for (std::size_t s = 0; s < sections; ++s) {
        const std::size_t at = first + 40 * s;
        if ((u32_at(base, at + 36) & 0x2000'0000) != 0) {
            const std::uint32_t start = u32_at(base, at + 12);
            out.code.emplace_back(start, start + u32_at(base, at + 8));
        }
    }
    {
        const auto [table, size] = directory(3);
        for (std::size_t i = 0; i < size / 12; ++i) {
            const std::uint32_t b = u32_at(base, std::size_t{table} + 12 * i);
            const std::uint32_t e = u32_at(base, std::size_t{table} + 12 * i + 4);
            if (b < e) {
                out.functions.emplace_back(b, e);
            }
        }
        std::sort(out.functions.begin(), out.functions.end());
    }
    {
        const auto [relocations, size] = directory(5);
        std::size_t at = relocations;
        const std::size_t end = at + size;
        while (at + 8 <= end) {
            const std::uint32_t page = u32_at(base, at);
            const std::size_t block = u32_at(base, at + 4);
            if (block < 8) {
                break;
            }
            for (std::size_t e = at + 8; e < at + block; e += 2) {
                const std::uint16_t entry = u16_at(base, e);
                // IMAGE_REL_BASED_DIR64
                if ((entry >> 12) == 10) {
                    out.pointers.push_back(page + (entry & 0xFFF));
                }
            }
            at += block;
        }
    }
    return out;
}

using Range = std::tuple<std::uint32_t, std::uint32_t, std::size_t>;

// The range of `ranges` (sorted by offset) that holds `rva`.
std::optional<std::size_t> holder(const std::vector<Range>& ranges, std::uint32_t rva) {
    auto it = std::partition_point(ranges.begin(), ranges.end(), [&](const Range& r) { return std::get<0>(r) <= rva; });
    if (it == ranges.begin()) {
        return std::nullopt;
    }
    const auto [begin, len, index] = *(it - 1);
    if (rva - begin < len) {
        return index;
    }
    return std::nullopt;
}

// Decodes `[begin, end)` of the image and calls `each` with every
// instruction. Padding between functions is skipped, and after bytes that are
// no instruction the decoding goes on one byte further (code outside the
// function table lies between its functions with nothing to say where it
// starts).
template <class F>
void decode_range(std::size_t base, std::uint32_t begin, std::uint32_t end, F&& each) {
    std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(base + begin), end - begin);
    std::size_t at = 0;
    x86::Insn ins;
    while (at < bytes.size()) {
        if (bytes[at] == 0xCC) {
            ++at;
            continue;
        }
        x86::Decoder decoder(bytes.subspan(at), base + begin + at);
        std::size_t good = 0;
        while (decoder.can_decode()) {
            if (!decoder.decode(ins)) {
                break;
            }
            each(ins);
            good = decoder.position();
        }
        at += std::max<std::size_t>(good, 1);
    }
}

// The displacement field of an instruction's explicit memory operand, if it
// is 32 bits: its offset from the instruction's start.
std::optional<std::uint32_t> disp32_offset(const x86::Insn& ins) {
    if (ins.ins.raw.disp.size == 32) {
        return ins.ins.raw.disp.offset;
    }
    return std::nullopt;
}

}  // namespace

namespace detail {

std::expected<Searched, MoveError> search(std::size_t base, std::span<const Moved> moved) {
    auto layout = read_layout(base);
    if (!layout) {
        return std::unexpected(MoveError{MoveError::Kind::Headers});
    }
    std::vector<Range> ranges;
    for (std::size_t i = 0; i < moved.size(); ++i) {
        ranges.emplace_back(moved[i].rva, moved[i].len, i);
    }
    std::sort(ranges.begin(), ranges.end());
    std::uint32_t lowest, highest;
    if (ranges.empty()) {
        Searched out;
        out.code = std::move(layout->code);
        return out;
    }
    lowest = std::get<0>(ranges.front());
    highest = std::get<0>(ranges.back()) + std::get<1>(ranges.back());

    for (std::uint32_t at : layout->pointers) {
        // A relocated pointer of the image.
        std::uint64_t to;
        std::memcpy(&to, reinterpret_cast<const void*>(base + at), 8);
        if (to >= base) {
            const std::uint64_t rva = to - base;
            if (rva <= UINT32_MAX) {
                if (auto range = holder(ranges, static_cast<std::uint32_t>(rva))) {
                    MoveError e{MoveError::Kind::Pointer};
                    e.at = at;
                    e.range = *range;
                    return std::unexpected(e);
                }
            }
        }
    }

    // Candidates: fields that as a RIP-relative displacement (with the 0, 1,
    // 2 or 4 bytes of an immediate behind them) or as an offset from the
    // image base land in a range.
    std::vector<std::uint32_t> candidates;
    const std::uint32_t span_len = highest - lowest;
    for (const auto& [section_start, section_end] : layout->code) {
        const std::size_t length = section_end > section_start ? section_end - section_start : 0;
        const auto* code = reinterpret_cast<const std::uint8_t*>(base + section_start);
        for (std::size_t i = 0; i + 4 <= length; ++i) {
            std::uint32_t value;
            std::memcpy(&value, code + i, 4);
            const std::uint32_t next = section_start + static_cast<std::uint32_t>(i + 4) + value;
            // One compare for the common case: nowhere near.
            if (next - (lowest - 4) >= span_len + 4 && value - lowest >= span_len) {
                continue;
            }
            bool hit = holder(ranges, value).has_value();
            for (std::uint32_t tail : {0u, 1u, 2u, 4u}) {
                if (hit) {
                    break;
                }
                hit = holder(ranges, next + tail).has_value();
            }
            if (hit) {
                candidates.push_back(section_start + static_cast<std::uint32_t>(i));
            }
        }
    }

    // The instructions around them, function by function.
    std::vector<Site> sites;
    std::vector<std::uint32_t> counts(moved.size(), 0);
    std::uint32_t done_until = 0;
    std::size_t c = 0;
    while (c < candidates.size()) {
        const std::uint32_t at = candidates[c];
        if (at < done_until) {
            ++c;
            continue;
        }
        const std::pair<std::uint32_t, std::uint32_t>* section = nullptr;
        for (const auto& s : layout->code) {
            if (s.first <= at && at < s.second) {
                section = &s;
                break;
            }
        }
        if (!section) {
            ++c;
            continue;
        }
        const auto fi = static_cast<std::size_t>(
            std::partition_point(layout->functions.begin(), layout->functions.end(),
                                 [&](const auto& f) { return f.first <= at; }) -
            layout->functions.begin());
        std::uint32_t begin, end;
        if (fi > 0 && at < layout->functions[fi - 1].second) {
            begin = layout->functions[fi - 1].first;
            end = layout->functions[fi - 1].second;
        } else {
            begin = fi > 0 ? std::max(layout->functions[fi - 1].second, section->first) : section->first;
            end = fi < layout->functions.size() ? std::min(layout->functions[fi].first, section->second) : section->second;
        }
        std::optional<std::pair<std::uint32_t, std::size_t>> image_relative;
        decode_range(base, begin, end, [&](const x86::Insn& ins) {
            const std::uint32_t rva = static_cast<std::uint32_t>(ins.ip - base);
            const ZydisDecodedOperand* mem = x86::memory_operand(ins);
            if (!mem) {
                return;
            }
            if (x86::ip_relative_memory(ins)) {
                const std::uint64_t to = x86::ip_relative_address(ins, *mem) - base;
                if (to <= UINT32_MAX) {
                    if (auto range = holder(ranges, static_cast<std::uint32_t>(to))) {
                        if (auto offset = disp32_offset(ins)) {
                            sites.push_back({rva + *offset, *range});
                            ++counts[*range];
                        }
                    }
                }
            } else if (mem->mem.base != ZYDIS_REGISTER_NONE || mem->mem.index != ZYDIS_REGISTER_NONE) {
                if (disp32_offset(ins)) {
                    const auto displacement = static_cast<std::uint32_t>(mem->mem.disp.value);
                    if (auto range = holder(ranges, displacement)) {
                        if (!image_relative) {
                            image_relative = {rva, *range};
                        }
                    }
                }
            }
        });
        if (image_relative) {
            MoveError e{MoveError::Kind::ImageRelative};
            e.at = image_relative->first;
            e.range = image_relative->second;
            return std::unexpected(e);
        }
        done_until = end;
        ++c;
    }

    for (std::size_t i = 0; i < moved.size(); ++i) {
        if (counts[i] != moved[i].sites) {
            MoveError e{MoveError::Kind::Sites};
            e.range = i;
            e.at = moved[i].rva;
            e.found = counts[i];
            e.expected = moved[i].sites;
            return std::unexpected(e);
        }
    }

    // The instructions that reach a range from outside it, as the caller names them.
    std::vector<Site> outside;
    for (std::size_t range = 0; range < moved.size(); ++range) {
        const Moved& m = moved[range];
        for (std::uint32_t at : m.extra) {
            std::optional<std::uint32_t> field;
            // An instruction of the mapped image, by the table.
            std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(base + at), 15);
            x86::Decoder decoder(bytes, base + at);
            x86::Insn ins;
            if (decoder.decode(ins) && x86::ip_relative_memory(ins)) {
                if (auto offset = disp32_offset(ins)) {
                    field = at + *offset;
                }
            }
            if (!field) {
                MoveError e{MoveError::Kind::Extra};
                e.at = at;
                e.range = range;
                return std::unexpected(e);
            }
            outside.push_back({*field, range});
        }
        for (const auto& [field, value] : m.fields) {
            std::int32_t current;
            std::memcpy(&current, reinterpret_cast<const void*>(base + field), 4);
            if (current != value) {
                MoveError e{MoveError::Kind::Extra};
                e.at = field;
                e.range = range;
                return std::unexpected(e);
            }
            outside.push_back({field, range});
        }
    }
    sites.insert(sites.end(), outside.begin(), outside.end());
    Searched out;
    out.sites = std::move(sites);
    out.lowest = lowest;
    out.highest = highest;
    out.code = std::move(layout->code);
    return out;
}

}  // namespace detail

std::expected<std::vector<std::size_t>, MoveError> move_data(std::size_t base, std::span<const Moved> moved) {
    auto searched = detail::search(base, moved);
    if (!searched) {
        return std::unexpected(searched.error());
    }
    if (moved.empty()) {
        return std::vector<std::size_t>{};
    }
    const auto& [sites, lowest, highest, code] = *searched;

    // The block: each range's bytes, zeroes behind them. A range keeps its
    // address modulo 64: the code stores to some of them with instructions
    // that fault on an address not aligned.
    auto span_of = [](const Moved& m) {
        const std::size_t want = std::size_t{m.rva & 63} + std::max(m.room, m.len);
        return (want + 63) / 64 * 64;
    };
    std::size_t total = 0;
    for (const Moved& m : moved) {
        total += span_of(m);
    }
    auto block = detail::near_block(base + lowest, highest - lowest, total);
    if (!block) {
        MoveError e{MoveError::Kind::NoRoom};
        e.bytes = total;
        return std::unexpected(e);
    }
    const auto block_address = reinterpret_cast<std::size_t>(*block);
    std::vector<std::size_t> homes;
    homes.reserve(moved.size());
    std::size_t next = block_address;
    for (const Moved& m : moved) {
        homes.push_back(next + (m.rva & 63));
        next += span_of(m);
    }
    std::vector<std::pair<std::uint32_t, std::int32_t>> aimed;
    for (const auto& s : sites) {
        const std::int64_t delta = static_cast<std::int64_t>(homes[s.range]) -
                                   static_cast<std::int64_t>(base + moved[s.range].rva);
        std::int32_t old;
        std::memcpy(&old, reinterpret_cast<const void*>(base + s.field), 4);
        const std::int64_t value = std::int64_t{old} + delta;
        if (value < INT32_MIN || value > INT32_MAX) {
            MoveError e{MoveError::Kind::Reach};
            e.at = s.field;
            return std::unexpected(e);
        }
        aimed.emplace_back(s.field, static_cast<std::int32_t>(value));
    }

    // The image's code, made writable section by section for the fields found
    // in it and given its protection back; the ranges' bytes copied before any
    // instruction can address the block; no title code runs, by contract.
    for (std::size_t i = 0; i < moved.size(); ++i) {
        std::memcpy(reinterpret_cast<void*>(homes[i]), reinterpret_cast<const void*>(base + moved[i].rva), moved[i].len);
    }
    for (const auto& [section_start, section_end] : code) {
        const std::size_t start = base + section_start;
        const std::size_t length = section_end > section_start ? section_end - section_start : 0;
        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(start), length, PAGE_EXECUTE_READWRITE, &old)) {
            MoveError e{MoveError::Kind::Protect};
            e.at = section_start;
            return std::unexpected(e);
        }
        for (const auto& [field, value] : aimed) {
            if (section_start <= field && field < section_end) {
                std::memcpy(reinterpret_cast<void*>(base + field), &value, 4);
            }
        }
        VirtualProtect(reinterpret_cast<void*>(start), length, old, &old);
        detail::flush_code(reinterpret_cast<void*>(start), length);
    }
    core::logging::debug("larp_loader::relocate",
                         {core::logging::field("ranges", moved.size()), core::logging::field("references", aimed.size()),
                          core::logging::debug_field("block", std::format("{:#x}", block_address)),
                          core::logging::field("bytes", total)},
                         "title data: moved");
    return homes;
}

std::vector<std::optional<std::uint32_t>> function_ends(std::size_t base, std::span<const std::uint32_t> starts) {
    auto layout = read_layout(base);
    if (!layout) {
        return std::vector<std::optional<std::uint32_t>>(starts.size());
    }
    std::vector<std::optional<std::uint32_t>> out;
    for (std::uint32_t start : starts) {
        const auto i = static_cast<std::size_t>(
            std::partition_point(layout->functions.begin(), layout->functions.end(),
                                 [&](const auto& f) { return f.first < start; }) -
            layout->functions.begin());
        if (i < layout->functions.size() && layout->functions[i].first == start) {
            out.push_back(layout->functions[i].second);
            continue;
        }
        // A leaf function has no entry: it ends with its first `ret`, if no
        // function of the table lies in between.
        const std::uint32_t next_begin = i < layout->functions.size() ? layout->functions[i].first : UINT32_MAX;
        const std::uint32_t saturated = start > UINT32_MAX - 256 ? UINT32_MAX : start + 256;
        const std::uint32_t limit = std::min(next_begin, saturated);
        // `i.wrapping_sub(1)`: the function before, if any.
        if (i > 0 && layout->functions[i - 1].second > start) {
            out.push_back(std::nullopt);
            continue;
        }
        std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(base + start), limit - start);
        x86::Decoder decoder(bytes, start);
        std::optional<std::uint32_t> found;
        x86::Insn ins;
        while (decoder.can_decode()) {
            if (!decoder.decode(ins)) {
                break;
            }
            if (ins.mnemonic() == ZYDIS_MNEMONIC_RET && ins.ins.meta.branch_type == ZYDIS_BRANCH_TYPE_NEAR) {
                found = static_cast<std::uint32_t>(ins.next_ip());
                break;
            }
        }
        out.push_back(found);
    }
    return out;
}

}  // namespace larp::loader
