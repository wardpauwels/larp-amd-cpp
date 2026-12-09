// Prints what larp-game makes of its tables and of generated inputs, one line
// per case, so the output can be compared byte for byte with the Rust crate's
// crates/larp-game/examples/game-dump.rs, which draws the same cases from the
// same generator. Every random draw happens in the order the Rust tool makes
// it (C++ leaves the order of function arguments open, so each draw is a
// statement of its own).
//
// game-dump tables SEED COUNT: the tables (builds, hooks, mips, settings) and
// the small functions over them.
// game-dump sgd5 SEED COUNT: generated SGD5 files, deflate streams of stored
// and fixed-Huffman blocks, some of them damaged.
// game-dump sgd5-file FILE...: real SGD5 files.
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "larp/core/rust.hpp"
#include "larp/game/debug.hpp"
#include "larp/game/game.hpp"
#include "larp/game/hooks.hpp"
#include "larp/game/mips.hpp"
#include "larp/game/settings.hpp"
#include "larp/game/sgd5.hpp"
#include "game-dump.hpp"

namespace game = larp::game;
namespace debug = larp::game::debug;
namespace sgd5 = larp::game::sgd5;
namespace settings = larp::game::settings;
namespace rust = larp::core::rust;

namespace {

using dump::Bytes;
using dump::Rng;
using dump::fnv;
using dump::hex16;
using dump::line;
using dump::f64text;

template <class T>
std::string some(const T* p) {
    return p == nullptr ? "None" : "Some(" + debug::text(*p) + ")";
}

std::string build_text(const game::KnownBuild& b) {
    return "KnownBuild { label: " + rust::debug_str(b.label) + ", blake3: " + rust::debug_str(b.blake3) +
           ", key_prompts: HookOffsets { movie_address_builder: PointerOffset(" +
           std::to_string(b.key_prompts.movie_address_builder.value) +
           "), string_assign: CodeOffset(" + std::to_string(b.key_prompts.string_assign.value) + ") } }";
}

std::string build_some(const game::KnownBuild* b) {
    return b == nullptr ? "None" : "Some(" + build_text(*b) + ")";
}

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = char(c - 32);
        }
    }
    return out;
}

std::string size_pair(std::pair<uint32_t, uint32_t> p) {
    return "(" + std::to_string(p.first) + ", " + std::to_string(p.second) + ")";
}

void tables(uint64_t seed, uint64_t count) {
    Rng rng{seed | 1};
    {
        std::string text = "builds [";
        bool first = true;
        for (const game::KnownBuild& b : game::KNOWN_BUILDS) {
            text += first ? "" : ", ";
            first = false;
            text += build_text(b);
        }
        line(text + "]");
    }
    for (const game::KnownBuild& build : game::KNOWN_BUILDS) {
        const std::string up = upper(build.blake3);
        line("identify " + build_some(game::identify(up)));
        line("hooks " + some(game::hooks::hooks(up)));
        line("mips " + some(game::mips::mips(up)));
    }
    line("identify " + build_some(game::identify("00")));
    line("identify " + build_some(game::identify("")));
    line("hooks " + some(game::hooks::hooks("00")));
    line("mips " + some(game::mips::mips("00")));
    line("block size " + std::to_string(settings::BLOCK_SIZE));
    line("settings " + std::to_string(settings::SETTINGS.size()));
    for (const settings::Setting& s : settings::SETTINGS) {
        line(debug::text(s));
        const auto def = s.target.layer_default();
        std::string text = "  default ";
        text += def ? "Some(" + rust::debug_str(*def) + ")" : "None";
        text += std::string(" in_block ") + (s.target.in_block() ? "true" : "false");
        line(text);
        for (const settings::Choice& c : s.choices) {
            const auto [w, h] = settings::size_of(c.value);
            line("  " + f64text(c.value) + " -> " + std::to_string(w) + " " + std::to_string(h));
        }
    }
    for (uint64_t k = 0; k < count; ++k) {
        const uint32_t width = uint32_t(rng.below(65536));
        const uint32_t height = uint32_t(rng.below(65536));
        const double v = settings::size(width, height);
        line("size " + std::to_string(width) + " " + std::to_string(height) + " = " + f64text(v) +
             " -> " + size_pair(settings::size_of(v)));
        const uint64_t a = rng.next();
        double value;
        switch (rng.below(5)) {
            case 0:
                value = double(a);
                break;
            case 1:
                value = double(a >> 20) + 0.5;
                break;
            case 2:
                value = -double(a >> 40);
                break;
            case 3:
                value = double(a) * 1e5;
                break;
            default:
                value = std::nan("");
                break;
        }
        line("size_of " + f64text(value) + " -> " + size_pair(settings::size_of(value)));
        const size_t rva = size_t(rng.below(uint64_t(1) << 33));
        size_t tail;
        if (rng.below(3) == 0) {
            tail = size_t(rng.below(uint64_t(1) << 33));
        } else {
            tail = rva + size_t(rng.below(1 << 20));
        }
        const Bytes bytes = rng.bytes(6);
        game::hooks::AudioMixUnlock mix{};
        mix.rva = rva;
        std::copy(bytes.begin(), bytes.end(), mix.bytes.begin());
        mix.tail = tail;
        line("patched " + std::to_string(rva) + " " + std::to_string(tail) + " -> " + debug::text(mix.patched()));
    }
}

// ---- SGD5 -----------------------------------------------------------------

// A bit stream, least significant bit first.
struct Bits {
    Bytes out;
    uint32_t used = 0;
    void bit(uint32_t b) {
        if (used == 0) {
            out.push_back(0);
        }
        out.back() |= uint8_t(b << used);
        used = (used + 1) % 8;
    }
    // A value, least significant bit first (the fields of a block).
    void value(uint32_t v, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            bit((v >> i) & 1);
        }
    }
    // A Huffman code, most significant bit first.
    void code(uint32_t v, uint32_t n) {
        for (uint32_t i = n; i-- > 0;) {
            bit((v >> i) & 1);
        }
    }
    // A literal or the end of block symbol of the fixed code.
    void symbol(uint32_t s) {
        if (s <= 143) {
            code(0x30 + s, 8);
        } else if (s <= 255) {
            code(0x190 + s - 144, 9);
        } else if (s <= 279) {
            code(s - 256, 7);
        } else {
            code(0xC0 + s - 280, 8);
        }
    }
};

void push_u16(Bytes& out, uint16_t v) {
    out.push_back(uint8_t(v));
    out.push_back(uint8_t(v >> 8));
}

void push_u32(Bytes& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(uint8_t(v >> (8 * i)));
    }
}

// Some data and a raw deflate stream of it.
std::pair<Bytes, Bytes> deflated(Rng& rng) {
    const size_t size = size_t(rng.below(300));
    if (rng.below(3) == 0) {
        // Stored blocks.
        Bytes data = rng.bytes(size);
        Bytes stream;
        size_t at = 0;
        for (;;) {
            const size_t take = std::min(size_t(rng.below(120)), data.size() - at);
            const bool last = at + take == data.size();
            stream.push_back(last ? 1 : 0);
            push_u16(stream, uint16_t(take));
            push_u16(stream, uint16_t(~uint16_t(take)));
            stream.insert(stream.end(), data.begin() + ptrdiff_t(at), data.begin() + ptrdiff_t(at + take));
            at += take;
            if (last) {
                break;
            }
        }
        return {data, stream};
    }
    // One fixed-Huffman block of literals and runs of the last byte.
    Bytes data;
    Bits bits;
    bits.value(1, 1);
    bits.value(1, 2);
    while (data.size() < size) {
        if (!data.empty() && rng.below(3) == 0) {
            const uint32_t run = 3 + uint32_t(rng.below(8));
            bits.symbol(254 + run);
            bits.code(0, 5);
            const uint8_t last = data.back();
            for (uint32_t i = 0; i < run; ++i) {
                data.push_back(last);
            }
        } else {
            const uint8_t b = uint8_t(rng.next());
            bits.symbol(b);
            data.push_back(b);
        }
    }
    bits.symbol(256);
    return {data, bits.out};
}

Bytes sgd5_file(Rng& rng) {
    Bytes f;
    const auto append = [&](const Bytes& more) { f.insert(f.end(), more.begin(), more.end()); };
    size_t junk = size_t(rng.below(40));
    append(rng.bytes(junk));
    if (rng.below(4) != 0) {
        append({'S', 'G', 'D', '5'});
    }
    const uint64_t records = 1 + rng.below(4);
    for (uint64_t r = 0; r < records; ++r) {
        junk = size_t(rng.below(30));
        append(rng.bytes(junk));
        const size_t name_len = size_t(rng.below(24));
        Bytes name;
        for (size_t i = 0; i < name_len; ++i) {
            uint8_t b;
            if (rng.below(10) == 0) {
                b = uint8_t(rng.next());
            } else {
                b = uint8_t(33 + rng.below(94));
            }
            name.push_back(b);
        }
        uint8_t length_byte = uint8_t(name_len + 1);
        if (rng.below(8) == 0) {
            length_byte = uint8_t(length_byte + 1);
        }
        f.push_back(length_byte);
        append(name);
        f.push_back(0);
        uint8_t kind;
        if (rng.below(6) == 5) {
            kind = uint8_t(rng.next());
        } else {
            static constexpr uint8_t KINDS[] = {0x32, 0x41, 0x3c, 0x40, 0x42};
            kind = KINDS[rng.below(5)];
        }
        f.push_back(kind);
        auto [data, stream] = deflated(rng);
        size_t unpacked = data.size();
        switch (rng.below(10)) {
            case 0:
                if (!stream.empty()) {
                    const size_t at = size_t(rng.below(stream.size()));
                    stream[at] ^= uint8_t(1u << rng.below(8));
                }
                break;
            case 1: {
                const size_t cut = size_t(rng.below(stream.size() + 1));
                stream.resize(stream.size() - cut);
                break;
            }
            case 2:
                unpacked += 1 + size_t(rng.below(5));
                break;
            case 3: {
                const size_t less = 1 + size_t(rng.below(5));
                unpacked = unpacked > less ? unpacked - less : 0;
                break;
            }
            default:
                break;
        }
        const uint32_t n = uint32_t(stream.size() + 12);
        const uint32_t second = rng.below(20) == 0 ? n + 1 : n;
        push_u32(f, n);
        push_u32(f, 0x000DDCE7u);
        push_u32(f, second);
        push_u32(f, uint32_t(unpacked));
        append(stream);
    }
    junk = size_t(rng.below(20));
    append(rng.bytes(junk));
    return f;
}

void dump_file(const Bytes& file) {
    line("len " + std::to_string(file.size()) + " is_sgd5 " + (sgd5::is_sgd5(file) ? "true" : "false"));
    for (const sgd5::Record& r : sgd5::records(file)) {
        std::string unpacked;
        if (const auto bytes = r.unpack()) {
            unpacked = std::to_string(bytes->size()) + " " + hex16(fnv(*bytes));
        } else {
            unpacked = "None";
        }
        const std::string name = r.name ? "Some(" + rust::debug_str(*r.name) + ")" : "None";
        line("  record " + std::to_string(r.offset) + " " + name + " " + std::to_string(r.kind) + " unpack " +
             unpacked);
    }
}

void sgd5_cases(uint64_t seed, uint64_t count) {
    Rng rng{seed | 1};
    for (uint64_t c = 0; c < count; ++c) {
        const Bytes file = sgd5_file(rng);
        line("case " + std::to_string(c));
        dump_file(file);
    }
}

}  // namespace

int main(int argc, char** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    const std::string mode = argc > 1 ? argv[1] : "";
    const auto number = [&](int i) -> uint64_t { return i < argc ? std::strtoull(argv[i], nullptr, 10) : 1; };
    if (mode == "tables") {
        tables(number(2), number(3));
    } else if (mode == "sgd5") {
        sgd5_cases(number(2), number(3));
    } else if (mode == "prompts") {
        dump::run_prompts(number(2), number(3));
    } else if (mode == "font") {
        dump::run_font(number(2), number(3));
    } else if (mode == "hook") {
        dump::run_hook(number(2), number(3));
    } else if (mode == "sgd5-file") {
        for (int i = 2; i < argc; ++i) {
            std::ifstream in(argv[i], std::ios::binary);
            const Bytes file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            line(std::string("file ") + argv[i]);
            dump_file(file);
        }
    } else {
        std::fputs("game-dump tables|sgd5 SEED COUNT, game-dump sgd5-file FILE...\n", stderr);
        return 2;
    }
    return 0;
}
