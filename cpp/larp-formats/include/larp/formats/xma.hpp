// XMA2, the console's hardware audio codec: mono or stereo WMA Pro frames of
// 512 samples per channel, packed into 2048-byte packets.
//
// C++ port of crates/larp-formats/src/xma.rs.
//
// A packet starts with a 32-bit header (MSB first): the number of frames that
// begin in it (6 bits), the number of bits that finish the previous frame
// before the first new one (15), metadata (3) and how many packets of other
// streams follow before this stream's next packet (8). Every frame starts
// with its length in bits (15) and ends with a "more frames" bit.
//
// The frame decoder follows FFmpeg's wmaprodec.c (LGPL-2.1-or-later, used
// under GPL-3.0-or-later) restricted to what XMA needs: at most two channels,
// four subframe sizes (512 down to 128), no LFE channel.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace larp::formats::xma {

inline constexpr size_t PACKET_BYTES = 2048;
// Samples per channel in one frame.
inline constexpr size_t FRAME_SAMPLES = 512;
// Samples per channel in one subframe, the unit of skips and loop ends.
inline constexpr size_t SUBFRAME_SAMPLES = 128;

struct Error {
    const char* message;
    // "XMA: ..." (Rust's Display).
    std::string to_string() const { return std::string("XMA: ") + message; }
};

template <class T>
using Result = std::expected<T, Error>;

// Packets.

// A packet's header fields.
struct Packet {
    uint32_t frames = 0;
    uint32_t first_frame_bit = 0;
    uint32_t skip = 0;
};

std::optional<Packet> packet(std::span<const uint8_t> data, size_t index);

// One frame's bits gathered out of its packets.
struct Frame {
    // The frame from its length field on, MSB first.
    std::vector<uint8_t> data;
    size_t bits = 0;
    // Bit offset in the buffer where it starts, and where the next frame
    // starts (nullopt when the buffer has no further frame).
    size_t start = 0;
    std::optional<size_t> next;
};

// Reads the frame starting at bit `start` (a frame start inside a packet's
// payload) of `data`, a buffer of whole packets of one stream.
std::optional<Frame> read_frame(std::span<const uint8_t> data, size_t start);

// What a Decoder carries from one frame into the next.
struct Carry {
    // Each channel's last block length (unused channels as new).
    std::array<uint16_t, 2> block_len{};
    // Half a frame per channel, interleaved.
    std::vector<int16_t> samples;
    bool operator==(const Carry&) const = default;
};

namespace detail {

inline constexpr size_t BLOCK_SIZES = 3;
inline constexpr size_t MAX_BANDS = 29;
inline constexpr size_t MAX_SUBFRAMES = 32;

struct Channel {
    size_t prev_block_len = FRAME_SAMPLES;
    bool transmit_coefs = false;
    size_t num_subframes = 0;
    std::array<size_t, MAX_SUBFRAMES> subframe_len{};
    size_t cur_subframe = 0;
    size_t decoded_samples = 0;
    int32_t quant_step = 0;
    bool reuse_sf = false;
    int32_t scale_factor_step = 1;
    int32_t max_scale_factor = 0;
    std::array<std::array<int32_t, MAX_BANDS>, 2> saved_scale_factors{};
    size_t scale_factor_idx = 0;
    // Which of the two saved sets is in use for this subframe.
    size_t scale_factors = 0;
    size_t table_idx = 0;
    size_t num_vec_coeffs = 0;
    std::array<float, FRAME_SAMPLES> coeffs{};
    // The frame's output, then half a frame of overlap for the next one.
    std::array<float, FRAME_SAMPLES + FRAME_SAMPLES / 2> out{};
};

struct Bits;

// Half-length inverse MDCT as FFmpeg defines it (exposed for tests).
void imdct_half(std::span<const float> input, std::span<float> out, float scale);

}  // namespace detail

// Decodes the frames of one mono or stereo stream.
class Decoder {
public:
    // What the decoder needs from the stream format: the channel count and
    // the sample rate, which sets the scale factor band layout.
    Decoder(size_t channels, uint32_t sample_rate);

    size_t channels() const { return channels_; }

    // Forgets the overlap with earlier frames (a new stream or a seek).
    void reset();

    // Decodes one frame (frame.data, frame.bits) and appends FRAME_SAMPLES
    // interleaved samples per channel to `out`.
    Result<void> decode(std::span<const uint8_t> data, size_t bits, std::vector<int16_t>& out);

    // What this decoder carries into its next frame, for a stream that goes
    // on in another decoder: each channel's last block length and the half
    // frame of overlap still to be added to.
    Carry carry() const;

    // Goes on from what another decoder of the same channels carried; one of
    // other channels is not taken.
    bool resume(const Carry& carry);

    // The overlap left after the last frame, then silence: half a frame of
    // samples per channel.
    void flush(std::vector<int16_t>& out);

private:
    Result<void> frame(detail::Bits& b, size_t len);
    Result<size_t> subframe_length(detail::Bits& b, size_t offset) const;
    Result<void> tile_header(detail::Bits& b);
    Result<void> channel_transform(detail::Bits& b);
    Result<void> coefficients(detail::Bits& b, size_t c);
    Result<void> scale_factors(detail::Bits& b);
    Result<void> subframe(detail::Bits& b);
    void inverse_channel_transform();

    size_t channels_;
    std::array<size_t, detail::BLOCK_SIZES> num_sfb_{};
    std::array<std::array<size_t, detail::MAX_BANDS + 1>, detail::BLOCK_SIZES> sfb_offsets_{};
    std::array<std::array<std::array<size_t, detail::MAX_BANDS>, detail::BLOCK_SIZES>, detail::BLOCK_SIZES>
        sf_offsets_{};
    std::array<detail::Channel, 2> ch_{};
    // Per subframe.
    size_t subframe_len_ = FRAME_SAMPLES;
    size_t channels_for_cur_subframe_ = 0;
    std::array<size_t, 2> channel_indexes_{0, 1};
    size_t num_bands_ = 0;
    size_t table_idx_ = 0;
    uint32_t esc_len_ = 0;
    bool transmit_num_vec_coeffs_ = false;
    bool transform_ = false;
    std::array<bool, detail::MAX_BANDS> transform_band_{};
    bool parsed_all_subframes_ = false;
};

}  // namespace larp::formats::xma
