// C++ port of crates/larp-formats/src/xma.rs (see xma.hpp).
//
// Every float operation is written in the order the Rust code does it, so the
// samples come out with the same bits. Loops that call sin, cos or pow are
// kept scalar: a vectorized math call may round differently from the CRT's.
#include "larp/formats/xma.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>

#include "xma_tables.hpp"

namespace larp::formats::xma {

using namespace tables;
using detail::BLOCK_SIZES;
using detail::Channel;
using detail::MAX_BANDS;
using detail::MAX_SUBFRAMES;

namespace {

using Bytes = std::span<const uint8_t>;

constexpr size_t PACKET_BITS = PACKET_BYTES * 8;
constexpr size_t HEADER_BITS = 32;
constexpr uint32_t LENGTH_BITS = 15;
// 512 >> 2: the smallest subframe.
constexpr size_t MIN_SUBFRAME = SUBFRAME_SAMPLES;

Error err(const char* m) { return Error{m}; }

// Bit positions in a buffer of packets, skipping each packet's header and the
// packets of other streams.
struct Cursor {
    Bytes data;
    size_t pos;

    std::optional<uint32_t> bit() {
        if (pos % PACKET_BITS == 0) {
            // Leaving a packet: jump over the other streams' packets.
            const size_t previous = pos / PACKET_BITS;
            if (previous > 0) {
                const auto p = packet(data, previous - 1);
                if (!p) {
                    return std::nullopt;
                }
                pos = (previous + p->skip) * PACKET_BITS;
            }
            pos += HEADER_BITS;
        }
        if (pos / 8 >= data.size()) {
            return std::nullopt;
        }
        const uint8_t byte = data[pos / 8];
        const uint32_t b = (byte >> (7 - pos % 8)) & 1;
        pos += 1;
        return b;
    }

    std::optional<uint32_t> bits(uint32_t n) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < n; ++k) {
            const auto b = bit();
            if (!b) {
                return std::nullopt;
            }
            v = (v << 1) | *b;
        }
        return v;
    }
};

// Where the frame after the one at start..end begins: right after it, unless
// it was the last frame to begin in its packet and the rest of that packet is
// padding.
std::optional<size_t> next_frame(Bytes data, size_t start, size_t end) {
    const size_t index = start / PACKET_BITS;
    const auto header = packet(data, index);
    if (!header) {
        return std::nullopt;
    }
    size_t at = index * PACKET_BITS + HEADER_BITS + header->first_frame_bit;
    uint32_t number = 0;
    while (at < start) {
        Cursor cursor{data, at};
        const auto bits = cursor.bits(LENGTH_BITS);
        // The same rule as read_frame: a length that does not cover its own
        // field is not a frame. A zero length would never move `at`, so a
        // damaged packet would loop here for good.
        if (!bits || *bits <= LENGTH_BITS) {
            return std::nullopt;
        }
        at += *bits;
        number += 1;
    }
    const bool last = number + 1 >= header->frames;
    // A frame that ends in a packet where no frame begins (the tail of a frame
    // that crossed packets, then padding) is the last one before the next
    // packet that has frames.
    bool ends_in_packet_without_frames = false;
    if (end / PACKET_BITS != index && end % PACKET_BITS != 0) {
        const auto p = packet(data, end / PACKET_BITS);
        if (!p) {
            return std::nullopt;
        }
        ends_in_packet_without_frames = p->frames == 0;
    }
    if (end % PACKET_BITS == 0 || (last && end / PACKET_BITS == index) || ends_in_packet_without_frames) {
        // The next frame begins in the next packet of this stream that has
        // one; a packet with none (a frame spans all of it) holds no start.
        const auto cur = packet(data, (end - 1) / PACKET_BITS);
        if (!cur) {
            return std::nullopt;
        }
        size_t next = (end - 1) / PACKET_BITS + 1 + cur->skip;
        auto h = packet(data, next);
        if (!h) {
            return std::nullopt;
        }
        while (h->frames == 0) {
            next += 1 + h->skip;
            h = packet(data, next);
            if (!h) {
                return std::nullopt;
            }
        }
        end = next * PACKET_BITS + HEADER_BITS + h->first_frame_bit;
    }
    if (end / 8 < data.size()) {
        return end;
    }
    return std::nullopt;
}

uint32_t log2(size_t v) { return uint32_t(std::bit_width(std::max<size_t>(v, 1)) - 1); }

}  // namespace

std::optional<Packet> packet(Bytes data, size_t index) {
    if (index > std::numeric_limits<size_t>::max() / PACKET_BYTES) {
        return std::nullopt;
    }
    const size_t start = index * PACKET_BYTES;
    if (start > data.size() || data.size() - start < 4) {
        return std::nullopt;
    }
    const uint8_t* b = data.data() + start;
    const uint32_t h = (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | uint32_t(b[3]);
    return Packet{h >> 26, (h >> 11) & 0x7fff, h & 0xff};
}

std::optional<Frame> read_frame(Bytes data, size_t start) {
    Cursor probe{data, start};
    const auto length = probe.bits(LENGTH_BITS);
    if (!length) {
        return std::nullopt;
    }
    const size_t bits = *length;
    if (bits <= LENGTH_BITS || bits == 0x7fff) {
        return std::nullopt;
    }
    std::vector<uint8_t> out;
    out.reserve((bits + 7) / 8);
    Cursor cursor{data, start};
    size_t rem_bytes = bits / 8;
    while (rem_bytes > 0) {
        if (cursor.pos % PACKET_BITS == 0) {
            const size_t previous = cursor.pos / PACKET_BITS;
            if (previous > 0) {
                const auto p = packet(data, previous - 1);
                if (!p) {
                    return std::nullopt;
                }
                cursor.pos = (previous + p->skip) * PACKET_BITS;
            }
            cursor.pos += HEADER_BITS;
        }
        const size_t in_packet = cursor.pos % PACKET_BITS;
        const size_t avail_bytes = (PACKET_BITS - in_packet) / 8;
        if (avail_bytes == 0) {
            const auto v = cursor.bits(8);
            if (!v) {
                return std::nullopt;
            }
            out.push_back(uint8_t(*v));
            rem_bytes -= 1;
            continue;
        }
        const size_t n = std::min(rem_bytes, avail_bytes);
        const size_t at = cursor.pos / 8;
        const size_t shift = cursor.pos & 7;
        if (shift == 0) {
            if (at > data.size() || data.size() - at < n) {
                return std::nullopt;
            }
            out.insert(out.end(), data.begin() + at, data.begin() + at + n);
        } else {
            if (at > data.size() || data.size() - at < n + 1) {
                return std::nullopt;
            }
            const size_t rshift = 8 - shift;
            for (size_t k = 0; k < n; ++k) {
                out.push_back(uint8_t((data[at + k] << shift) | (data[at + k + 1] >> rshift)));
            }
        }
        cursor.pos += n * 8;
        rem_bytes -= n;
    }
    const uint32_t tail = uint32_t(bits % 8);
    if (tail != 0) {
        const auto v = cursor.bits(tail);
        if (!v) {
            return std::nullopt;
        }
        out.push_back(uint8_t(*v << (8 - tail)));
    }
    const size_t end = cursor.pos;
    Frame f;
    f.data = std::move(out);
    f.bits = bits;
    f.start = start;
    f.next = next_frame(data, start, end);
    return f;
}

// Bitstream reading inside a frame.

struct detail::Bits {
    Bytes data;
    size_t pos;
    size_t end;

    uint32_t peek32() const {
        const size_t byte = pos >> 3;
        const size_t shift = pos & 7;
        uint8_t buf[8] = {};
        if (byte < data.size()) {
            std::memcpy(buf, data.data() + byte, std::min<size_t>(data.size() - byte, 8));
        }
        uint64_t raw = 0;
        for (uint8_t v : buf) {
            raw = (raw << 8) | v;
        }
        return uint32_t((raw << shift) >> 32);
    }

    uint32_t read(uint32_t n) {
        if (n == 0) {
            return 0;
        }
        // Rust release: shift amounts are taken modulo 32.
        const uint32_t v = peek32() >> ((32 - n) & 31);
        pos += n;
        return v;
    }

    bool bit() { return read(1) != 0; }

    int32_t signed_(uint32_t n) {
        const uint32_t s = (32 - n) & 31;
        return int32_t(read(n) << s) >> s;
    }

    size_t consumed() const { return pos; }
    bool overread() const { return pos > end; }
};

namespace {

using detail::Bits;

// First-level VLC lookup width in bits (2048 entries x 4 bytes = 8 KiB/table).
constexpr size_t VLC_PRIMARY_BITS = 11;
constexpr uint32_t VLC_SUBTABLE_FLAG = 0x8000'0000;
constexpr int32_t VLC_SYM_BIAS = 128;

// A two-level O(1) prefix code table built like FFmpeg's
// ff_vlc_init_from_lengths: codes are handed out in table order, each the
// next free one of its length.
struct Vlc {
    // Packed primary entries: leaf (len << 24) | ((sym + VLC_SYM_BIAS) & 0x00ff_ffff),
    // or subtable VLC_SUBTABLE_FLAG | (sub_bits << 24) | (base & 0x00ff_ffff).
    std::array<uint32_t, 1 << VLC_PRIMARY_BITS> primary{};
    std::vector<uint32_t> sub;

    struct Entry {
        uint32_t code;
        uint8_t len;
        int32_t symbol;
    };

    explicit Vlc(const std::vector<std::pair<int32_t, uint8_t>>& entries) {
        uint64_t code = 0;
        std::vector<Entry> codes;
        for (const auto& [symbol, len] : entries) {
            codes.push_back({uint32_t(code), len, symbol});
            code += uint64_t(1) << (32 - len);
        }
        auto pack_leaf = [](int32_t sym, uint8_t len) {
            const int32_t biased = sym + VLC_SYM_BIAS;
            return (uint32_t(len) << 24) | uint32_t(biased);
        };
        const size_t n = codes.size();
        constexpr size_t bucket_shift = 32 - VLC_PRIMARY_BITS;
        size_t idx = 0;
        for (size_t p = 0; p < primary.size(); ++p) {
            const uint64_t lo = uint64_t(p) << bucket_shift;
            const uint64_t hi = uint64_t(p + 1) << bucket_shift;
            while (idx + 1 < n && uint64_t(codes[idx + 1].code) <= lo) {
                ++idx;
            }
            const uint64_t next_start = idx + 1 < n ? uint64_t(codes[idx + 1].code) : uint64_t(1) << 32;
            if (next_start >= hi) {
                primary[p] = pack_leaf(codes[idx].symbol, codes[idx].len);
                continue;
            }
            size_t j = idx;
            uint8_t max_len = 0;
            while (j < n && uint64_t(codes[j].code) < hi) {
                max_len = std::max(max_len, codes[j].len);
                ++j;
            }
            const size_t sub_bits = size_t(max_len) - VLC_PRIMARY_BITS;
            const size_t sub_len = size_t(1) << sub_bits;
            const size_t base = sub.size();
            sub.resize(base + sub_len, 0);
            const size_t sub_shift = 32 - size_t(max_len);
            for (size_t k = idx; k < j; ++k) {
                const uint64_t s = std::max(uint64_t(codes[k].code), lo);
                const uint64_t e = std::min(k + 1 < n ? uint64_t(codes[k + 1].code) : uint64_t(1) << 32, hi);
                const size_t a = size_t((s - lo) >> sub_shift);
                const size_t b = size_t((e - lo) >> sub_shift);
                std::fill(sub.begin() + base + a, sub.begin() + base + b, pack_leaf(codes[k].symbol, codes[k].len));
            }
            primary[p] = VLC_SUBTABLE_FLAG | (uint32_t(sub_bits) << 24) | uint32_t(base);
        }
    }

    int32_t read(Bits& bits) const {
        const uint32_t v = bits.peek32();
        const size_t p = v >> (32 - VLC_PRIMARY_BITS);
        uint32_t e = primary[p];
        if (e & VLC_SUBTABLE_FLAG) {
            const uint32_t sub_bits = (e >> 24) & 0x7f;
            const size_t base = e & 0x00ff'ffff;
            const size_t i = (v << VLC_PRIMARY_BITS) >> (32 - sub_bits);
            e = sub.at(base + i);
        }
        bits.pos += e >> 24;
        return int32_t(e & 0x00ff'ffff) - VLC_SYM_BIAS;
    }
};

struct Codes {
    Vlc scale, scale_rl;
    std::array<Vlc, 2> coef;
    Vlc vec4, vec2, vec1;
};

template <size_t N>
std::vector<std::pair<int32_t, uint8_t>> pairs(const std::array<Code, N>& t, int32_t offset) {
    std::vector<std::pair<int32_t, uint8_t>> out;
    for (const Code& c : t) {
        out.emplace_back(int32_t(c.symbol) + offset, c.len);
    }
    return out;
}

template <size_t N>
std::vector<std::pair<int32_t, uint8_t>> zip(const std::array<uint16_t, N>& syms, const std::array<uint8_t, N>& lens,
                                             int32_t offset) {
    std::vector<std::pair<int32_t, uint8_t>> out;
    for (size_t k = 0; k < N; ++k) {
        out.emplace_back(int32_t(syms[k]) + offset, lens[k]);
    }
    return out;
}

const Codes& codes() {
    static const Codes c{
        Vlc(pairs(SCALE, -60)),
        Vlc(pairs(SCALE_RL, 0)),
        {Vlc(zip(COEF0_SYMS, COEF0_LENS, 0)), Vlc(pairs(COEF1, 0))},
        Vlc(zip(VEC4_SYMS, VEC4_LENS, -1)),
        Vlc(pairs(VEC2, -1)),
        Vlc(pairs(VEC1, 0)),
    };
    return c;
}

// ff_wma_get_large_val.
uint32_t large_value(Bits& bits) {
    uint32_t n = 8;
    if (bits.bit()) {
        n += 8;
        if (bits.bit()) {
            n += 8;
            if (bits.bit()) {
                n += 7;
            }
        }
    }
    return bits.read(n);
}

// The inverse transform.

// Everything imdct_half needs for one size `n` that does not depend on the
// coefficients: the pre-rotation exp(-iπk/n) and post-rotation
// exp(-iπ(4k+1)/4n) of each of the n/2 FFT points, the FFT's bit-reversed
// order and its butterfly rotations.
struct Rotations {
    std::vector<double> pre_re, pre_im, post_re, post_im;
    // Where the bit-reversal permutation puts each point.
    std::vector<uint16_t> reversed;
    // The butterfly rotations of every stage, the stage of length `len`
    // starting at len / 2 - 1.
    std::vector<double> twiddle_re, twiddle_im;

    explicit Rotations(size_t n) {
        constexpr double PI = std::numbers::pi;
        const size_t m = n / 2;
#pragma loop(no_vector)
        for (size_t k = 0; k < m; ++k) {
            const double a = -PI * double(k) / double(n);
            pre_re.push_back(std::cos(a));
            pre_im.push_back(std::sin(a));
        }
#pragma loop(no_vector)
        for (size_t k = 0; k < m; ++k) {
            const double a = -PI * double(4 * k + 1) / double(4 * n);
            post_re.push_back(std::cos(a));
            post_im.push_back(std::sin(a));
        }
        // The swaps of the in-place bit-reversal, applied to the identity.
        reversed.resize(m);
        for (size_t k = 0; k < m; ++k) {
            reversed[k] = uint16_t(k);
        }
        size_t j = 0;
        for (size_t i = 1; i < m; ++i) {
            size_t bit = m >> 1;
            while (j & bit) {
                j ^= bit;
                bit >>= 1;
            }
            j |= bit;
            if (i < j) {
                std::swap(reversed[i], reversed[j]);
            }
        }
        size_t len = 2;
        while (len <= m) {
            const double a = -2.0 * PI / double(len);
            const double ws = std::sin(a), wc = std::cos(a);
            double cr = 1.0, ci = 0.0;
            for (size_t k = 0; k < len / 2; ++k) {
                twiddle_re.push_back(cr);
                twiddle_im.push_back(ci);
                const double nr = cr * wc - ci * ws;
                const double ni = cr * ws + ci * wc;
                cr = nr;
                ci = ni;
            }
            len <<= 1;
        }
    }

    // The butterfly stages of an in-place radix-2 forward DFT
    // (exp(-2πi nk/N)) on points already in bit-reversed order.
    void butterflies(double* re, double* im, size_t m) const {
        size_t len = 2;
        while (len <= m) {
            const size_t half = len / 2;
            const double* wr = twiddle_re.data() + (half - 1);
            const double* wi = twiddle_im.data() + (half - 1);
            for (size_t start = 0; start + len <= m; start += len) {
                double* are = re + start;
                double* aim = im + start;
                double* bre = re + start + half;
                double* bim = im + start + half;
                // One block of butterflies: a + w·b into a, a − w·b into b.
                for (size_t k = 0; k < half; ++k) {
                    const double tr = bre[k] * wr[k] - bim[k] * wi[k];
                    const double ti = bre[k] * wi[k] + bim[k] * wr[k];
                    bre[k] = are[k] - tr;
                    bim[k] = aim[k] - ti;
                    are[k] = are[k] + tr;
                    aim[k] = aim[k] + ti;
                }
            }
            len <<= 1;
        }
    }
};

// Rotations for subframes of 128, 256 and 512 samples.
const std::array<Rotations, 3>& rotations() {
    static const std::array<Rotations, 3> r{Rotations(128), Rotations(256), Rotations(512)};
    return r;
}

constexpr int32_t QUANT_MIN = -64;
constexpr size_t QUANT_LEN = 320;

std::array<float, QUANT_LEN> make_quant_table() {
    std::array<float, QUANT_LEN> t{};
#pragma loop(no_vector)
    for (size_t i = 0; i < QUANT_LEN; ++i) {
        t[i] = std::pow(10.0f, float(int32_t(i) + QUANT_MIN) / 20.0f);
    }
    return t;
}

const std::array<float, QUANT_LEN>& quant_table() {
    static const std::array<float, QUANT_LEN> q = make_quant_table();
    return q;
}

// ff_sine_windows: the rising half of a sine window of length `n`.
std::vector<float> sine_window(size_t n) {
    std::vector<float> w(n);
#pragma loop(no_vector)
    for (size_t i = 0; i < n; ++i) {
        w[i] = float(std::sin((double(i) + 0.5) * std::numbers::pi / (2.0 * double(n))));
    }
    return w;
}

// Sine windows for blocks of 128, 256 and 512 samples.
const std::array<std::vector<float>, 3>& windows() {
    static const std::array<std::vector<float>, 3> w{sine_window(128), sine_window(256), sine_window(512)};
    return w;
}

// FFmpeg's vector_fmul_window in place: the first half of `block` holds the
// previous block's tail, the second half the current block's head.
void window_overlap(float* block, size_t size, const std::vector<float>& window) {
    const size_t len = size / 2;
    for (size_t k = 0; k < len; ++k) {
        const size_t i = k, j = 2 * len - 1 - k;
        const float s0 = block[i], s1 = block[2 * len - 1 - k];
        const float wi = window.at(i), wj = window.at(j);
        block[i] = s0 * wj - s1 * wi;
        block[j] = s0 * wi + s1 * wj;
    }
}

int16_t to_i16(float v) {
    const float r = std::round(v * 32768.0f);
    if (std::isnan(r)) {
        return 0;
    }
    return int16_t(std::clamp(r, -32768.0f, 32767.0f));
}

}  // namespace

// Half-length inverse MDCT as FFmpeg defines it (av_tx MDCT, inverse): `n`
// coefficients to the middle `n` samples of the 2n-sample window, negated and
// scaled by `scale`. Computed as a DCT-IV through an n/2-point complex FFT.
void detail::imdct_half(std::span<const float> input, std::span<float> out, float scale) {
    const size_t n = input.size();
    const size_t m = n / 2;
    std::optional<Rotations> built;
    const Rotations* rot = nullptr;
    const size_t which = size_t(uint32_t(log2(n) - 7));
    if (which < 3 && rotations()[which].pre_re.size() == m) {
        rot = &rotations()[which];
    } else {
        built.emplace(n);
        rot = &*built;
    }
    double stack[FRAME_SAMPLES];
    std::vector<double> heap;
    double* re;
    double* im;
    if (m <= FRAME_SAMPLES / 2) {
        re = stack;
        im = stack + m;
    } else {
        heap.resize(2 * m);
        re = heap.data();
        im = heap.data() + m;
    }
    // Pre-rotation, each point stored at its bit-reversed place, which is
    // where the FFT's input permutation would move it.
    for (size_t k = 0; k < m; ++k) {
        const double c = rot->pre_re[k], s = rot->pre_im[k];
        const size_t to = rot->reversed[k];
        const double a = double(input[2 * k]), b = double(input[n - 1 - 2 * k]);
        re[to] = a * c - b * s;
        im[to] = a * s + b * c;
    }
    rot->butterflies(re, im, m);
    for (size_t k = 0; k < m; ++k) {
        const double c = rot->post_re[k], s = rot->post_im[k];
        const double wr = re[k] * c - im[k] * s, wi = re[k] * s + im[k] * c;
        // DCT-IV: c[2k] = Re, c[n-1-2k] = -Im; output j is c[n-1-j].
        out[n - 1 - 2 * k] = float(wr) * scale;
        out[2 * k] = -float(wi) * scale;
    }
}

// The frame decoder.

Decoder::Decoder(size_t channels, uint32_t sample_rate) {
    channels_ = std::clamp<size_t>(channels, 1, 2);
    size_t rate;
    if (sample_rate > 44'100) {
        rate = 48'000;
    } else if (sample_rate > 32'000) {
        rate = 44'100;
    } else if (sample_rate > 24'000) {
        rate = 32'000;
    } else {
        rate = 24'000;
    }
    for (size_t i = 0; i < BLOCK_SIZES; ++i) {
        const size_t subframe_len = FRAME_SAMPLES >> i;
        auto& offsets = sfb_offsets_[i];
        size_t band = 1;
        for (size_t f = 0; f < MAX_BANDS - 1 && f < CRITICAL_FREQ.size(); ++f) {
            if (offsets[band - 1] >= subframe_len) {
                break;
            }
            const size_t offset = ((subframe_len * 2 * size_t(CRITICAL_FREQ[f])) / rate + 2) & ~size_t(3);
            if (offset > offsets[band - 1]) {
                offsets[band] = offset;
                band += 1;
            }
            if (offset >= subframe_len) {
                break;
            }
        }
        offsets[band - 1] = subframe_len;
        num_sfb_[i] = band - 1;
    }
    for (size_t i = 0; i < BLOCK_SIZES; ++i) {
        for (size_t b = 0; b < num_sfb_[i]; ++b) {
            const size_t offset = ((sfb_offsets_[i][b] + sfb_offsets_[i][b + 1] - 1) << i) >> 1;
            for (size_t x = 0; x < BLOCK_SIZES; ++x) {
                size_t v = 0;
                while (v + 1 < MAX_BANDS && (sfb_offsets_[x][v + 1] << x) < offset) {
                    v += 1;
                }
                sf_offsets_[i][x][b] = v;
            }
        }
    }
}

void Decoder::reset() { ch_ = {}; }

Result<void> Decoder::decode(Bytes data, size_t bits, std::vector<int16_t>& out) {
    // Past the data there are only zeros to read. A count beyond it would
    // never let a stereo tile header overread, and its loop takes no subframe
    // on zero bits, so it would spin for good.
    const size_t data_bits =
        data.size() > std::numeric_limits<size_t>::max() / 8 ? std::numeric_limits<size_t>::max() : data.size() * 8;
    Bits b{data, 0, std::min(bits, data_bits)};
    const size_t len = b.read(LENGTH_BITS);
    auto result = frame(b, len);
    if (!result) {
        // Whatever the frame held is lost; keep the stream's timing.
        for (size_t c = 0; c < channels_; ++c) {
            ch_[c].out.fill(0.0f);
        }
    }
    out.reserve(out.size() + FRAME_SAMPLES * channels_);
    if (channels_ == 2) {
        for (size_t i = 0; i < FRAME_SAMPLES; ++i) {
            out.push_back(to_i16(ch_[0].out[i]));
            out.push_back(to_i16(ch_[1].out[i]));
        }
    } else {
        for (size_t i = 0; i < FRAME_SAMPLES; ++i) {
            out.push_back(to_i16(ch_[0].out[i]));
        }
    }
    for (size_t c = 0; c < channels_; ++c) {
        auto& o = ch_[c].out;
        std::copy(o.begin() + FRAME_SAMPLES, o.end(), o.begin());
    }
    return result;
}

Carry Decoder::carry() const {
    Carry carry;
    carry.samples.reserve(FRAME_SAMPLES / 2 * channels_);
    for (size_t i = 0; i < FRAME_SAMPLES / 2; ++i) {
        for (size_t c = 0; c < channels_; ++c) {
            carry.samples.push_back(to_i16(ch_[c].out[i]));
        }
    }
    carry.block_len = {uint16_t(ch_[0].prev_block_len), uint16_t(ch_[1].prev_block_len)};
    return carry;
}

bool Decoder::resume(const Carry& carry) {
    if (carry.samples.size() != FRAME_SAMPLES / 2 * channels_) {
        return false;
    }
    reset();
    for (size_t c = 0; c < channels_; ++c) {
        const size_t len = carry.block_len[c];
        if (len < MIN_SUBFRAME || len > FRAME_SAMPLES || !std::has_single_bit(len)) {
            return false;
        }
        ch_[c].prev_block_len = len;
        for (size_t i = 0; i < FRAME_SAMPLES / 2; ++i) {
            ch_[c].out[i] = float(carry.samples[i * channels_ + c]) / 32768.0f;
        }
    }
    return true;
}

void Decoder::flush(std::vector<int16_t>& out) {
    for (size_t i = 0; i < FRAME_SAMPLES / 2; ++i) {
        for (size_t c = 0; c < channels_; ++c) {
            out.push_back(to_i16(ch_[c].out[i]));
        }
    }
    reset();
}

Result<void> Decoder::frame(Bits& b, size_t len) {
    if (auto r = tile_header(b); !r) {
        return r;
    }
    // Post-processing transform.
    if (channels_ > 1 && b.bit() && b.bit()) {
        b.read(uint32_t(channels_ * channels_ * 4));
    }
    // Dynamic range compression gain, unused.
    b.read(8);
    if (b.bit()) {
        // Trim at start and end, which only WMA Pro files apply.
        if (b.bit()) {
            b.read(log2(FRAME_SAMPLES * 2));
        }
        if (b.bit()) {
            b.read(log2(FRAME_SAMPLES * 2));
        }
    }
    parsed_all_subframes_ = false;
    for (size_t c = 0; c < channels_; ++c) {
        ch_[c].decoded_samples = 0;
        ch_[c].cur_subframe = 0;
        ch_[c].reuse_sf = false;
    }
    while (!parsed_all_subframes_) {
        if (auto r = subframe(b); !r) {
            return r;
        }
    }
    // FFmpeg flags `len != consumed + 2` but keeps the samples; so do we.
    if (b.overread() || b.consumed() > len) {
        return std::unexpected(err("frame overread"));
    }
    return {};
}

Result<size_t> Decoder::subframe_length(Bits& b, size_t offset) const {
    if (offset == FRAME_SAMPLES - MIN_SUBFRAME) {
        return MIN_SUBFRAME;
    }
    // Four subframe sizes: a 1-bit "not maximal", then 1 bit of shift.
    const uint32_t shift = b.bit() ? 1 + b.read(1) : 0;
    const size_t len = FRAME_SAMPLES >> shift;
    if (len < MIN_SUBFRAME) {
        return std::unexpected(err("subframe length"));
    }
    return len;
}

Result<void> Decoder::tile_header(Bits& b) {
    std::array<size_t, 2> num_samples{};
    std::array<bool, 2> contains{};
    size_t channels_for_cur_subframe = channels_;
    size_t min_channel_len = 0;
    for (size_t c = 0; c < channels_; ++c) {
        ch_[c].num_subframes = 0;
    }
    const bool fixed = b.bit();
    for (;;) {
        for (size_t c = 0; c < channels_; ++c) {
            contains[c] = num_samples[c] == min_channel_len &&
                          (fixed || channels_for_cur_subframe == 1 ||
                           min_channel_len == FRAME_SAMPLES - MIN_SUBFRAME || b.bit());
        }
        const auto len = subframe_length(b, min_channel_len);
        if (!len) {
            return std::unexpected(len.error());
        }
        const size_t subframe_len = *len;
        min_channel_len += subframe_len;
        for (size_t c = 0; c < channels_; ++c) {
            Channel& ch = ch_[c];
            if (contains[c]) {
                if (ch.num_subframes >= MAX_SUBFRAMES) {
                    return std::unexpected(err("too many subframes"));
                }
                ch.subframe_len[ch.num_subframes] = subframe_len;
                num_samples[c] += subframe_len;
                ch.num_subframes += 1;
                if (num_samples[c] > FRAME_SAMPLES) {
                    return std::unexpected(err("channel longer than a frame"));
                }
            } else if (num_samples[c] <= min_channel_len) {
                if (num_samples[c] < min_channel_len) {
                    channels_for_cur_subframe = 0;
                    min_channel_len = num_samples[c];
                }
                channels_for_cur_subframe += 1;
            }
        }
        if (min_channel_len >= FRAME_SAMPLES || b.overread()) {
            break;
        }
    }
    if (b.overread()) {
        return std::unexpected(err("tile header"));
    }
    return {};
}

Result<void> Decoder::channel_transform(Bits& b) {
    transform_ = false;
    if (channels_ == 1) {
        return {};
    }
    if (b.bit()) {
        return std::unexpected(err("channel transform bit"));
    }
    // One group holding every channel of the subframe.
    if (channels_for_cur_subframe_ == 2) {
        if (b.bit()) {
            if (b.bit()) {
                return std::unexpected(err("channel transform type"));
            }
        } else {
            transform_ = true;
        }
    }
    if (transform_) {
        if (!b.bit()) {
            for (size_t i = 0; i < num_bands_; ++i) {
                transform_band_[i] = b.bit();
            }
        } else {
            transform_band_.fill(true);
        }
    }
    return {};
}

Result<void> Decoder::coefficients(Bits& b, size_t c) {
    const Codes& cs = codes();
    const size_t table = b.bit() ? 1 : 0;
    const uint16_t* run = table == 1 ? COEF1_RUN.data() : COEF0_RUN.data();
    const float* level = table == 1 ? COEF1_LEVEL.data() : COEF0_LEVEL.data();
    const size_t run_len = table == 1 ? COEF1_RUN.size() : COEF0_RUN.size();
    const size_t subframe_len = subframe_len_;
    Channel& ch = ch_[c];
    bool rl_mode = false;
    size_t cur = 0;
    size_t num_zeros = 0;
    while ((transmit_num_vec_coeffs_ || !rl_mode) && cur + 3 < ch.num_vec_coeffs) {
        std::array<uint32_t, 4> vals{};
        const int32_t idx = cs.vec4.read(b);
        if (idx < 0) {
            for (size_t i = 0; i < 4; i += 2) {
                const int32_t idx2 = cs.vec2.read(b);
                if (idx2 < 0) {
                    for (size_t k = i; k < i + 2; ++k) {
                        uint32_t x = uint32_t(cs.vec1.read(b));
                        if (size_t(x) == VEC1.size() - 1) {
                            x += large_value(b);
                        }
                        vals[k] = x;
                    }
                } else {
                    vals[i] = uint32_t(idx2 >> 4);
                    vals[i + 1] = uint32_t(idx2 & 0xf);
                }
            }
        } else {
            vals = {uint32_t(idx >> 12), uint32_t((idx >> 8) & 0xf), uint32_t((idx >> 4) & 0xf), uint32_t(idx & 0xf)};
        }
        for (const uint32_t v : vals) {
            if (v != 0) {
                const bool negative = !b.bit();
                ch.coeffs.at(cur) = negative ? -float(v) : float(v);
                num_zeros = 0;
            } else {
                ch.coeffs.at(cur) = 0.0f;
                num_zeros += 1;
                rl_mode = rl_mode || num_zeros > (subframe_len >> 8);
            }
            cur += 1;
        }
        if (b.overread()) {
            return std::unexpected(err("vector coefficients"));
        }
    }
    if (cur < subframe_len) {
        std::fill(ch.coeffs.begin() + cur, ch.coeffs.begin() + subframe_len, 0.0f);
        // ff_wma_run_level_decode, version 1.
        const size_t mask = subframe_len - 1;
        size_t offset = cur;
        while (offset < subframe_len) {
            const int32_t code = cs.coef[table].read(b);
            if (code > 1) {
                if (size_t(code) >= run_len) {
                    std::abort();
                }
                offset += run[code];
                const bool negative = !b.bit();
                const float v = level[code];
                ch.coeffs[offset & mask] = negative ? -v : v;
            } else if (code == 1) {
                break;
            } else {
                const int32_t value = int32_t(large_value(b));
                if (b.bit()) {
                    if (b.bit()) {
                        if (b.bit()) {
                            // A broken escape ends the channel's
                            // coefficients, as in FFmpeg.
                            break;
                        }
                        offset += size_t(b.read(esc_len_)) + 4;
                    } else {
                        offset += size_t(b.read(2)) + 1;
                    }
                }
                const bool negative = !b.bit();
                ch.coeffs[offset & mask] = float(negative ? int32_t(0u - uint32_t(value)) : value);
            }
            if (b.overread()) {
                return std::unexpected(err("run level coefficients"));
            }
            offset += 1;
        }
    }
    return {};
}

Result<void> Decoder::scale_factors(Bits& b) {
    const Codes& cs = codes();
    for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
        const size_t c = channel_indexes_[i];
        const auto sf_offsets = sf_offsets_[table_idx_][ch_[c].table_idx];
        Channel& ch = ch_[c];
        const size_t target = 1 - ch.scale_factor_idx;
        ch.scale_factors = target;
        if (ch.reuse_sf) {
            const auto from = ch.saved_scale_factors[ch.scale_factor_idx];
            for (size_t band = 0; band < num_bands_ && band < MAX_BANDS; ++band) {
                ch.saved_scale_factors[target][band] = from.at(sf_offsets[band]);
            }
        }
        if (ch.cur_subframe == 0 || b.bit()) {
            if (!ch.reuse_sf) {
                ch.scale_factor_step = int32_t(b.read(2)) + 1;
                int32_t val = 45 / ch.scale_factor_step;
                for (size_t band = 0; band < num_bands_; ++band) {
                    val = int32_t(uint32_t(val) + uint32_t(cs.scale.read(b)));
                    ch.saved_scale_factors[target].at(band) = val;
                }
            } else {
                size_t band = 0;
                while (band < num_bands_) {
                    const int32_t idx = cs.scale_rl.read(b);
                    uint32_t skip;
                    int32_t val;
                    bool negative;
                    if (idx == 0) {
                        const uint32_t code = b.read(14);
                        skip = (code & 0x3f) >> 1;
                        val = int32_t(code >> 6);
                        negative = (code & 1) == 0;
                    } else if (idx == 1) {
                        break;
                    } else {
                        skip = SCALE_RL_RUN.at(size_t(idx));
                        val = SCALE_RL_LEVEL.at(size_t(idx));
                        negative = !b.bit();
                    }
                    band += skip;
                    if (band >= num_bands_) {
                        return std::unexpected(err("scale factor run"));
                    }
                    int32_t& sf = ch.saved_scale_factors[target].at(band);
                    sf = int32_t(uint32_t(sf) + uint32_t(negative ? -val : val));
                    band += 1;
                }
            }
            ch.scale_factor_idx = target;
            ch.table_idx = table_idx_;
            ch.reuse_sf = true;
        }
        const auto& sf = ch.saved_scale_factors[ch.scale_factors];
        int32_t most = 0;
        for (size_t band = 0; band < num_bands_; ++band) {
            most = band == 0 ? sf.at(band) : std::max(most, sf.at(band));
        }
        ch.max_scale_factor = most;
    }
    return {};
}

Result<void> Decoder::subframe(Bits& b) {
    size_t offset = FRAME_SAMPLES;
    size_t subframe_len = FRAME_SAMPLES;
    size_t total_samples = FRAME_SAMPLES * channels_;
    for (size_t c = 0; c < channels_; ++c) {
        const Channel& ch = ch_[c];
        if (offset > ch.decoded_samples) {
            offset = ch.decoded_samples;
            subframe_len = ch.subframe_len[std::min(ch.cur_subframe, MAX_SUBFRAMES - 1)];
        }
    }
    channels_for_cur_subframe_ = 0;
    for (size_t c = 0; c < channels_; ++c) {
        Channel& ch = ch_[c];
        total_samples -= ch.decoded_samples;
        if (offset == ch.decoded_samples && ch.cur_subframe < ch.num_subframes &&
            subframe_len == ch.subframe_len[ch.cur_subframe]) {
            total_samples -= subframe_len;
            ch.decoded_samples += subframe_len;
            channel_indexes_[channels_for_cur_subframe_] = c;
            channels_for_cur_subframe_ += 1;
        }
    }
    if (channels_for_cur_subframe_ == 0) {
        return std::unexpected(err("no channel in subframe"));
    }
    if (total_samples == 0) {
        parsed_all_subframes_ = true;
    }
    table_idx_ = log2(FRAME_SAMPLES / subframe_len);
    num_bands_ = num_sfb_.at(table_idx_);
    subframe_len_ = subframe_len;
    esc_len_ = log2(subframe_len - 1) + 1;

    // Extended header: fill bits.
    if (b.bit()) {
        size_t fill = b.read(2);
        if (fill == 0) {
            const uint32_t len = b.read(4);
            fill = size_t(b.read(len)) + 1;
        }
        b.pos += fill;
    }
    if (b.bit()) {
        return std::unexpected(err("reserved bit"));
    }
    if (auto r = channel_transform(b); !r) {
        return r;
    }

    bool transmit_coeffs = false;
    for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
        const size_t c = channel_indexes_[i];
        ch_[c].transmit_coefs = b.bit();
        transmit_coeffs = transmit_coeffs || ch_[c].transmit_coefs;
    }
    if (transmit_coeffs) {
        transmit_num_vec_coeffs_ = b.bit();
        if (transmit_num_vec_coeffs_) {
            const uint32_t num_bits = log2((subframe_len + 3) / 4) + 1;
            for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
                const size_t c = channel_indexes_[i];
                const size_t n = size_t(b.read(num_bits) << 2);
                if (n > subframe_len) {
                    return std::unexpected(err("vector coefficient count"));
                }
                ch_[c].num_vec_coeffs = n;
            }
        } else {
            for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
                ch_[channel_indexes_[i]].num_vec_coeffs = subframe_len;
            }
        }
        // Quantisation step (16-bit samples: 90 * 16 >> 4).
        int32_t quant_step = 90;
        int32_t step = b.signed_(6);
        quant_step += step;
        if (step == -32 || step == 31) {
            const bool negative = step == -32;
            int32_t quant = 0;
            while (b.pos + 5 < b.end) {
                step = int32_t(b.read(5));
                if (step != 31) {
                    break;
                }
                quant += 31;
            }
            quant_step += negative ? -(quant + step) : quant + step;
        }
        if (channels_for_cur_subframe_ == 1) {
            ch_[channel_indexes_[0]].quant_step = quant_step;
        } else {
            const uint32_t modifier_len = b.read(3);
            for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
                const size_t c = channel_indexes_[i];
                ch_[c].quant_step = quant_step;
                if (b.bit()) {
                    ch_[c].quant_step += modifier_len > 0 ? int32_t(b.read(modifier_len)) + 1 : 1;
                }
            }
        }
        if (auto r = scale_factors(b); !r) {
            return r;
        }
    }

    for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
        const size_t c = channel_indexes_[i];
        if (ch_[c].transmit_coefs && b.pos < b.end) {
            if (auto r = coefficients(b, c); !r) {
                return r;
            }
        } else {
            std::fill(ch_[c].coeffs.begin(), ch_[c].coeffs.begin() + subframe_len, 0.0f);
        }
    }

    // Where this subframe's samples go in the channel output.
    const size_t at = offset + FRAME_SAMPLES / 2;
    if (transmit_coeffs) {
        inverse_channel_transform();
        // Output in [-1, 1] for 16-bit streams.
        const float scale = 2.0f / float(subframe_len) / 32768.0f;
        const auto sfb = sfb_offsets_[table_idx_];
        std::array<float, FRAME_SAMPLES> tmp{};
        const auto& quants = quant_table();
        for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
            Channel& ch = ch_[channel_indexes_[i]];
            const auto sf = ch.saved_scale_factors[ch.scale_factors];
            for (size_t band = 0; band < num_bands_; ++band) {
                const size_t end = std::min(sfb[band + 1], subframe_len);
                const int32_t exp = ch.quant_step - (ch.max_scale_factor - sf[band]) * ch.scale_factor_step;
                const int64_t qi = int64_t(exp) - QUANT_MIN;
                float quant;
                if (qi >= 0 && qi < int64_t(QUANT_LEN)) {
                    quant = quants[size_t(qi)];
                } else {
                    quant = std::pow(10.0f, float(exp) / 20.0f);
                }
                for (size_t k = sfb[band]; k < end; ++k) {
                    tmp[k] = ch.coeffs[k] * quant;
                }
            }
            detail::imdct_half(std::span<const float>(tmp.data(), subframe_len),
                               std::span<float>(ch.out.data() + at, subframe_len), scale);
        }
    } else {
        for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
            auto& o = ch_[channel_indexes_[i]].out;
            std::fill(o.begin() + at, o.begin() + at + subframe_len, 0.0f);
        }
    }

    // Window and overlap-add with the previous block.
    for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
        Channel& ch = ch_[channel_indexes_[i]];
        size_t winlen = ch.prev_block_len;
        size_t start = at - winlen / 2;
        if (subframe_len < winlen) {
            start += (winlen - subframe_len) / 2;
            winlen = subframe_len;
        }
        if (start + winlen > ch.out.size()) {
            std::abort();
        }
        window_overlap(ch.out.data() + start, winlen, windows().at(log2(winlen) - 7));
        ch.prev_block_len = subframe_len;
    }

    for (size_t i = 0; i < channels_for_cur_subframe_; ++i) {
        Channel& ch = ch_[channel_indexes_[i]];
        if (ch.cur_subframe >= ch.num_subframes) {
            return std::unexpected(err("subframe overrun"));
        }
        ch.cur_subframe += 1;
    }
    if (b.overread()) {
        return std::unexpected(err("subframe overread"));
    }
    return {};
}

void Decoder::inverse_channel_transform() {
    if (!transform_ || channels_for_cur_subframe_ != 2) {
        return;
    }
    const auto sfb = sfb_offsets_[table_idx_];
    Channel& a = ch_[0];
    Channel& b = ch_[1];
    for (size_t band = 0; band < num_bands_; ++band) {
        const size_t lo = sfb[band], hi = std::min(sfb[band + 1], subframe_len_);
        if (transform_band_[band]) {
            for (size_t y = lo; y < hi; ++y) {
                const float l = a.coeffs[y], r = b.coeffs[y];
                a.coeffs[y] = l - r;
                b.coeffs[y] = l + r;
            }
        } else {
            for (size_t y = lo; y < hi; ++y) {
                a.coeffs[y] *= 181.0f / 128.0f;
                b.coeffs[y] *= 181.0f / 128.0f;
            }
        }
    }
}

}  // namespace larp::formats::xma
