// Reading the signatures and pipeline state of a container (see signature.hpp).
#include "emit/signature.hpp"

#include <algorithm>
#include <bit>
#include <string_view>

#include "larp/core/rust.hpp"

namespace larp::shader::emit {

Result<std::vector<container::SigElement>> signature(Bytes part) {
    auto count = u32_at(part, 0);
    if (!count) return std::unexpected(count.error());
    auto base = u32_at(part, 4);
    if (!base) return std::unexpected(base.error());
    std::vector<container::SigElement> out;
    out.reserve(*count);
    for (std::size_t i = 0; i < *count; ++i) {
        std::size_t at = std::size_t{*base} + 32 * i;
        auto name_at = u32_at(part, at + 4);
        if (!name_at) return std::unexpected(name_at.error());
        if (*name_at > part.size()) return std::unexpected(ShaderError::malformed("signature name out of bounds"));
        auto rest = part.subspan(*name_at);
        auto zero = std::find(rest.begin(), rest.end(), std::uint8_t{0});
        std::string_view name(reinterpret_cast<const char*>(rest.data()), static_cast<std::size_t>(zero - rest.begin()));
        if (at + 24 >= part.size()) return std::unexpected(ShaderError::malformed("truncated"));
        std::uint8_t mask = part[at + 24];
        auto minp = u32_at(part, at + 28);
        if (!minp) return std::unexpected(minp.error());
        if (*minp != 0) return std::unexpected(ShaderError::unsupported(0, "a minimum-precision signature element"));
        auto stream = u32_at(part, at);
        if (!stream) return std::unexpected(stream.error());
        if (*stream != 0) return std::unexpected(ShaderError::unsupported(0, "a signature element of another stream"));
        auto sv = u32_at(part, at + 12);
        if (!sv) return std::unexpected(sv.error());
        std::uint8_t kind = 0;
        switch (*sv) {
        case 0: kind = 0; break;
        case 1: kind = 3; break;
        case 2: kind = 6; break;
        case 3: kind = 7; break;
        case 4: kind = 4; break;
        case 5: kind = 5; break;
        case 6: kind = 1; break;
        case 7: kind = 10; break;
        case 8: kind = 2; break;
        case 9: kind = 13; break;
        case 10: kind = 12; break;
        case 64: kind = 16; break;
        case 65: kind = 17; break;
        case 66: kind = 14; break;
        case 67: kind = 19; break;
        case 68: kind = 18; break;
        case 69: kind = 20; break;
        case 70: kind = 15; break;
        case 23: kind = 28; break;
        case 25: kind = 30; break;
        default: return std::unexpected(ShaderError::unsupported(0, "a system value in the signature"));
        }
        auto raw = u32_at(part, at + 16);
        if (!raw) return std::unexpected(raw.error());
        std::uint8_t comp = 0;
        if (kind == 13) {
            comp = 5;
        } else if (*raw == 1 || *raw == 4) {
            comp = 5;
        } else if (*raw == 2 || *raw == 5) {
            comp = 4;
        } else if (*raw == 3 || *raw == 6) {
            comp = 9;
        } else {
            return std::unexpected(ShaderError::unsupported(
                0, *raw == 0 ? "a signature element of unknown type" : "a 64-bit signature element"));
        }
        auto reg = u32_at(part, at + 20);
        if (!reg) return std::unexpected(reg.error());
        auto index = u32_at(part, at + 8);
        if (!index) return std::unexpected(index.error());
        container::SigElement e;
        e.name = core::rust::from_utf8_lossy(name);
        e.index = *index;
        e.kind = kind;
        e.comp = comp;
        e.interp = 0;
        if (*reg != UINT32_MAX) e.row = *reg;
        e.col = static_cast<std::uint8_t>(std::min(std::countr_zero(mask), 3));
        e.cols = static_cast<std::uint8_t>(std::max(std::popcount(mask), 1));
        e.usage = 0;
        e.half = *raw >= 4 && *raw <= 6;
        out.push_back(std::move(e));
    }
    return out;
}

std::optional<std::map<InterpKey, std::uint8_t>> psv_interps(Bytes d, bool inputs) {
    auto at32 = [&](std::size_t at) -> std::optional<std::size_t> {
        auto v = u32_at(d, at);
        if (!v) return std::nullopt;
        return std::size_t{*v};
    };
    auto checked_add = [](std::size_t a, std::size_t b) -> std::optional<std::size_t> {
        if (a > SIZE_MAX - b) return std::nullopt;
        return a + b;
    };
    auto checked_mul = [](std::size_t a, std::size_t b) -> std::optional<std::size_t> {
        if (a != 0 && b > SIZE_MAX / a) return std::nullopt;
        return a * b;
    };
    auto info_sz = at32(0);
    if (!info_sz) return std::nullopt;
    if (*info_sz < 36 || 4 + *info_sz > d.size()) return std::nullopt;
    if (4 + 29 >= d.size()) return std::nullopt;
    std::size_t in_el = d[4 + 28], out_el = d[4 + 29];
    std::size_t pos = 4 + *info_sz;
    auto res_cnt = at32(pos);
    if (!res_cnt) return std::nullopt;
    pos += 4;
    if (*res_cnt > 0) {
        auto res_sz = at32(pos);
        if (!res_sz) return std::nullopt;
        auto n = checked_mul(*res_cnt, *res_sz);
        if (!n) return std::nullopt;
        auto p = checked_add(pos, 4);
        if (!p) return std::nullopt;
        p = checked_add(*p, *n);
        if (!p) return std::nullopt;
        pos = *p;
    }
    auto str_len = at32(pos);
    if (!str_len) return std::nullopt;
    {
        auto p = checked_add(pos, 4);
        if (!p) return std::nullopt;
        p = checked_add(*p, *str_len);
        if (!p) return std::nullopt;
        pos = *p;
    }
    auto idx_cnt = at32(pos);
    if (!idx_cnt) return std::nullopt;
    {
        auto n = checked_mul(*idx_cnt, 4);
        if (!n) return std::nullopt;
        auto p = checked_add(pos, 4);
        if (!p) return std::nullopt;
        p = checked_add(*p, *n);
        if (!p) return std::nullopt;
        pos = *p;
    }
    if (pos >= d.size()) return std::map<InterpKey, std::uint8_t>{};
    auto el_sz = at32(pos);
    if (!el_sz) return std::nullopt;
    pos += 4;
    if (*el_sz < 14) return std::nullopt;
    std::size_t start = inputs ? 0 : in_el;
    std::size_t count = inputs ? in_el : out_el;
    auto end = checked_add(start, count);
    if (!end) return std::nullopt;
    auto span = checked_mul(*end, *el_sz);
    if (!span) return std::nullopt;
    auto last = checked_add(pos, *span);
    if (!last || *last > d.size()) return std::nullopt;
    std::map<InterpKey, std::uint8_t> out;
    for (std::size_t k = start; k < *end; ++k) {
        const std::uint8_t* e = d.data() + pos + k * *el_sz;
        bool alloc = (e[10] >> 6 & 1) != 0;
        InterpKey key;
        if (alloc) {
            key = InterpKey{true, e[9], static_cast<std::uint8_t>((e[10] >> 4) & 3), 0};
        } else {
            key = InterpKey{false, 0, 0, e[11]};
        }
        out.insert_or_assign(key, e[13]);
    }
    return out;
}

}  // namespace larp::shader::emit
