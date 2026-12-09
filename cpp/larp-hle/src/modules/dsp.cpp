#include "larp/hle/modules/dsp.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/util.hpp"

namespace larp::hle::dsp {

namespace {

namespace log = core::logging;
constexpr std::string_view TARGET = "larp_hle::modules::dsp";


constexpr std::uint32_t CONVOLUTION = 1;
// Option bits that need a stereo stream, and one convolution refuses.
constexpr std::uint32_t STEREO_OPTIONS = 2 | 8;
constexpr std::uint32_t NOT_FOR_CONVOLUTION = 4;

constexpr std::size_t BLOCK_SIZE = 1024;
constexpr std::size_t FFT_SIZE = 2048;
constexpr std::size_t HALF_BINS = 1024;
constexpr std::uint32_t FFT_LOG2 = 11;
constexpr std::uint32_t IR_SENTINEL = 0xFFFFACE1u;
constexpr float IFFT_SCALE = 2.0f / static_cast<float>(FFT_SIZE);

// Whether mono convolutions are computed (`LARP_DSP_CONVOLVE=0`: their
// outputs are silence, as before the DSP was computed; the speakers in the
// world, TVs and phone calls, go quiet). An idea from the Gimzzy build
// (GPL-3.0), against crackling sound.
bool convolve_on() {
    static const bool ON = [] {
        auto v = util::env_os("LARP_DSP_CONVOLVE");
        return !v || *v != L"0";
    }();
    return ON;
}

// What the computed convolutions are scaled by on top of the title's own
// gains (`LARP_DSP_GAIN`, 0 to 4; default 1): below 1 for loud TVs and phone
// calls that clip.
float dsp_gain() {
    static const float GAIN = [] {
        auto v = core::rust::env_var("LARP_DSP_GAIN");
        if (!v) {
            return 1.0f;
        }
        auto g = util::parse_f32(core::rust::trim(*v));
        if (!g || !std::isfinite(*g)) {
            return 1.0f;
        }
        return std::clamp(*g, 0.0f, 4.0f);
    }();
    return GAIN;
}

struct Complex {
    float re = 0.0f;
    float im = 0.0f;

    Complex conj() const { return {re, -im}; }
    Complex mul(Complex rhs) const { return {re * rhs.re - im * rhs.im, re * rhs.im + im * rhs.re}; }
    void mul_add_to(Complex rhs, Complex& acc) const {
        acc.re += re * rhs.re - im * rhs.im;
        acc.im += re * rhs.im + im * rhs.re;
    }
};

struct FftPlan {
    std::array<std::uint16_t, FFT_SIZE> bit_rev{};
    std::vector<Complex> fwd_twiddles;
    std::vector<Complex> inv_twiddles;
};

const FftPlan& fft_plan() {
    static const FftPlan PLAN = [] {
        FftPlan plan;
        constexpr std::uint32_t shift = 16 - FFT_LOG2;
        for (std::size_t i = 0; i < FFT_SIZE; ++i) {
            auto v = static_cast<std::uint16_t>(i);
            std::uint16_t r = 0;
            for (int b = 0; b < 16; ++b) {
                r = static_cast<std::uint16_t>((r << 1) | ((v >> b) & 1));
            }
            plan.bit_rev[i] = static_cast<std::uint16_t>(r >> shift);
        }
        plan.fwd_twiddles.reserve(FFT_SIZE - 1);
        plan.inv_twiddles.reserve(FFT_SIZE - 1);
        for (std::uint32_t stage = 0; stage < FFT_LOG2; ++stage) {
            std::size_t half = std::size_t{1} << stage;
            double len = static_cast<double>(half << 1);
            for (std::size_t k = 0; k < half; ++k) {
                double angle = 2.0 * 3.14159265358979323846264338327950288 * static_cast<double>(k) / len;
                double sin = std::sin(angle);
                double cos = std::cos(angle);
                plan.fwd_twiddles.push_back({static_cast<float>(cos), static_cast<float>(-sin)});
                plan.inv_twiddles.push_back({static_cast<float>(cos), static_cast<float>(sin)});
            }
        }
        return plan;
    }();
    return PLAN;
}

// In-place radix-2 DIT FFT (unnormalized for both forward and inverse).
void fft(std::array<Complex, FFT_SIZE>& buf, bool inverse) {
    const FftPlan& plan = fft_plan();
    for (std::size_t i = 0; i < FFT_SIZE; ++i) {
        std::size_t j = plan.bit_rev[i];
        if (i < j) {
            std::swap(buf[i], buf[j]);
        }
    }
    const std::vector<Complex>& twiddles_all = inverse ? plan.inv_twiddles : plan.fwd_twiddles;
    for (std::uint32_t stage = 0; stage < FFT_LOG2; ++stage) {
        std::size_t half = std::size_t{1} << stage;
        std::size_t step = half << 1;
        const Complex* twiddles = &twiddles_all[half - 1];
        for (std::size_t block_start = 0; block_start < FFT_SIZE; block_start += step) {
            for (std::size_t k = 0; k < half; ++k) {
                std::size_t i0 = block_start + k;
                std::size_t i1 = i0 + half;
                Complex t = buf[i1].mul(twiddles[k]);
                Complex u = buf[i0];
                buf[i0] = {u.re + t.re, u.im + t.im};
                buf[i1] = {u.re - t.re, u.im - t.im};
            }
        }
    }
}

struct ConvolutionState {
    std::vector<Complex> ir_partitions;
    std::size_t num_partitions = 0;
    std::vector<Complex> ring;
    std::size_t ring_head = 0;
    std::unique_ptr<std::array<Complex, FFT_SIZE>> fft_buf;

    // Parses a partitioned frequency-domain IR for mono 1024-sample
    // convolution.
    static std::unique_ptr<ConvolutionState> from_desc(const StreamDesc& desc) {
        std::uint32_t kind = desc.kind, frames = desc.frames, channels = desc.channels, ir_floats = desc.ir_floats;
        const float* ir = desc.ir;
        if (kind != CONVOLUTION || channels != 1 || frames != BLOCK_SIZE || ir == nullptr) {
            return nullptr;
        }
        std::size_t num_partitions = static_cast<std::size_t>(ir_floats) / FFT_SIZE;
        if (num_partitions == 0) {
            return nullptr;
        }
        // The title provides at least `ir_floats` f32 values.
        if (std::bit_cast<std::uint32_t>(ir[(num_partitions - 1) * FFT_SIZE]) == IR_SENTINEL) {
            num_partitions -= 1;
        }
        if (num_partitions == 0) {
            return nullptr;
        }
        auto state = std::make_unique<ConvolutionState>();
        state->ir_partitions.reserve(num_partitions * HALF_BINS);
        for (std::size_t p = 0; p < num_partitions; ++p) {
            const float* part = ir + p * FFT_SIZE;
            for (std::size_t b = 0; b < HALF_BINS; ++b) {
                state->ir_partitions.push_back({part[2 * b], part[2 * b + 1]});
            }
        }
        state->num_partitions = num_partitions;
        state->ring.assign(num_partitions * HALF_BINS, Complex{});
        state->ring_head = 0;
        state->fft_buf = std::make_unique<std::array<Complex, FFT_SIZE>>();
        return state;
    }

    void process(const float* input, float* output, const float gains[2]) {
        auto& buf = *fft_buf;
        for (std::size_t i = 0; i < BLOCK_SIZE; ++i) {
            buf[i] = {input[i], 0.0f};
        }
        std::fill(buf.begin() + BLOCK_SIZE, buf.begin() + FFT_SIZE, Complex{});

        fft(buf, false);

        std::size_t head_offset = ring_head * HALF_BINS;
        std::copy(buf.begin(), buf.begin() + HALF_BINS, ring.begin() + static_cast<std::ptrdiff_t>(head_offset));

        std::fill(buf.begin(), buf.begin() + HALF_BINS, Complex{});
        for (std::size_t k = 0; k < num_partitions; ++k) {
            std::size_t slot = (ring_head + num_partitions - k) % num_partitions;
            const Complex* x_part = &ring[slot * HALF_BINS];
            const Complex* ir_part = &ir_partitions[k * HALF_BINS];
            for (std::size_t b = 0; b < HALF_BINS; ++b) {
                x_part[b].mul_add_to(ir_part[b], buf[b]);
            }
        }

        ring_head = (ring_head + 1) % num_partitions;

        buf[HALF_BINS] = Complex{};
        for (std::size_t b = 1; b < HALF_BINS; ++b) {
            buf[FFT_SIZE - b] = buf[b].conj();
        }

        fft(buf, true);

        float gain_start = gains[0];
        float gain_step = (gains[1] - gains[0]) / static_cast<float>(BLOCK_SIZE);
        for (std::size_t i = 0; i < BLOCK_SIZE; ++i) {
            float gain = gain_start + gain_step * static_cast<float>(i);
            output[i] = buf[BLOCK_SIZE + i].re * IFFT_SCALE * gain;
        }
    }
};

bool valid(const StreamDesc& desc) {
    std::uint32_t kind = desc.kind, options = desc.options, frames = desc.frames, channels = desc.channels;
    bool shape;
    if (kind == CONVOLUTION) {
        shape = channels >= 1 && channels <= 2 && (frames == 0x200 || frames == 0x400) &&
                (options & NOT_FOR_CONVOLUTION) == 0;
    } else {
        shape = channels == 1 && (frames == 0x200 || frames == 0x400 || frames == 0x800);
    }
    return shape && ((options & STEREO_OPTIONS) == 0 || channels == 2);
}

} // namespace

struct Dsp {
    std::uint32_t max_streams;
    std::mutex lock;
    std::uint32_t active = 0;
};

struct Stream {
    Dsp* dsp;
    std::uint32_t frames;
    std::uint32_t channels;
    std::unique_ptr<Status> status;
    std::unique_ptr<ConvolutionState> convolution;
};

HRESULT XDspConnectWithMaximumStreamLimit(void* base, std::uint32_t base_length, std::uint32_t ir_seconds,
                                          std::uint32_t max_streams, std::uint32_t max_channels, Dsp** out) {
    if (base == nullptr || !(base_length >= 0x10000 && base_length <= 0x1F400000) || ir_seconds > 0x80 ||
        max_streams > 0x100 || max_channels > 2) {
        return E_INVALIDARG;
    }
    if (out == nullptr) {
        return E_POINTER;
    }
    log::debug(TARGET,
               {log::field("base_length", base_length), log::field("ir_seconds", ir_seconds),
                log::field("max_streams", max_streams), log::field("max_channels", max_channels)},
               "audio DSP: connected");
    auto* dsp = new Dsp{};
    dsp->max_streams = max_streams;
    *out = dsp;
    return S_OK;
}

HRESULT XDspDisconnect(Dsp* dsp) {
    if (dsp == nullptr) {
        return E_INVALIDARG;
    }
    delete dsp;
    return S_OK;
}

HRESULT XDspActivate(Dsp* dsp, const StreamDesc* desc_ptr, const Status** status, Stream** stream) {
    if (status == nullptr || stream == nullptr) {
        return E_POINTER;
    }
    if (dsp == nullptr || desc_ptr == nullptr) {
        return E_INVALIDARG;
    }
    StreamDesc desc;
    std::memcpy(&desc, desc_ptr, sizeof(desc));
    if (!valid(desc)) {
        return E_INVALIDARG;
    }
    log::trace(TARGET,
               {log::field("kind", desc.kind), log::field("options", desc.options), log::field("frames", desc.frames),
                log::field("channels", desc.channels)},
               "audio DSP stream: activated");
    {
        std::lock_guard guard(dsp->lock);
        if (dsp->active >= dsp->max_streams) {
            return E_OUTOFMEMORY;
        }
        dsp->active += 1;
    }
    auto* created = new Stream{};
    created->dsp = dsp;
    created->frames = desc.frames;
    created->channels = desc.channels;
    created->status = std::make_unique<Status>(Status{0, 0, 0, S_OK});
    created->convolution = ConvolutionState::from_desc(desc);
    *status = created->status.get();
    *stream = created;
    return S_OK;
}

HRESULT XDspDeactivate(Stream* stream) {
    if (stream == nullptr) {
        return E_INVALIDARG;
    }
    Dsp* dsp = stream->dsp;
    delete stream;
    std::lock_guard guard(dsp->lock);
    dsp->active -= 1;
    return S_OK;
}

HRESULT XDspSubmitCommand(Stream* stream, const Command* command, std::uint32_t* ticket) {
    if (stream == nullptr || command == nullptr) {
        return E_INVALIDARG;
    }
    if (command->output != nullptr) {
        if (stream->convolution && command->input != nullptr && convolve_on()) {
            float gain = dsp_gain();
            float gains[2] = {command->gains[0] * gain, command->gains[1] * gain};
            stream->convolution->process(command->input, command->output, gains);
        } else {
            std::size_t samples = static_cast<std::size_t>(stream->frames * stream->channels);
            std::memset(command->output, 0, samples * sizeof(float));
        }
    }
    Status& status = *stream->status;
    std::uint32_t next = status.submitted + 1;
    // The status block is read by title code on other threads; the release
    // fence ensures output samples are visible before `completed`.
    *reinterpret_cast<volatile std::uint32_t*>(&status.submitted) = next;
    *reinterpret_cast<volatile std::int32_t*>(&status.result) = S_OK;
    std::atomic_thread_fence(std::memory_order_release);
    *reinterpret_cast<volatile std::uint32_t*>(&status.completed) = next;
    if (ticket != nullptr) {
        *ticket = next;
    }
    return S_OK;
}

HleModule module() {
    return HleModule{
        "dsp",
        {"chad.dll"},
        {
            LARP_HLE_EXPORT(XDspConnectWithMaximumStreamLimit),
            LARP_HLE_EXPORT(XDspDisconnect),
            LARP_HLE_EXPORT(XDspActivate),
            LARP_HLE_EXPORT(XDspDeactivate),
            LARP_HLE_EXPORT(XDspSubmitCommand),
        },
    };
}

} // namespace larp::hle::dsp
