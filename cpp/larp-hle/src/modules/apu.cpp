#include "larp/hle/modules/apu.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/modules/audio.hpp"

#include <opus.h>

#include <windows.h>
#include <malloc.h>

namespace larp::hle::apu {

namespace {

namespace log = core::logging;
constexpr std::string_view TARGET = "larp_hle::modules::apu";

constexpr HRESULT QUEUE_FULL = static_cast<HRESULT>(0x8AC81000u);
constexpr HRESULT INVALID_COMMAND = static_cast<HRESULT>(0x8AC81002u);
constexpr HRESULT INVALID_STREAM = static_cast<HRESULT>(0x8AC81003u);
constexpr HRESULT ALREADY_ACTIVE = static_cast<HRESULT>(0x8AC81005u);
constexpr HRESULT BAD_PACKET = static_cast<HRESULT>(0x8AC81008u);

// Processing kinds (`XApuProcessType`).
constexpr std::uint32_t DECODE_OPUS = 1;
constexpr std::uint32_t DECODE_CONVERT_OPUS = 2;
constexpr std::uint32_t CONVERT_PCM = 3;

constexpr std::uint32_t ACTIVATE = 1;
constexpr std::uint32_t DEACTIVATE = 2;
constexpr std::uint32_t PROCESS = 3;
constexpr std::uint32_t NOTIFY = 4;
constexpr std::uint32_t RESET = 5;

// Command options: signal the connection's event when the result is ready;
// give out converted frames without waiting for a whole output; (with a
// reset) reset the decoder only.
constexpr std::uint32_t SIGNAL = 1;
constexpr std::uint32_t FLUSH = 2;
constexpr std::uint32_t RESET_DECODER = 4;
// Connect options.
constexpr std::uint32_t DEINTERLEAVED_INPUT = 2;
constexpr std::uint32_t DEINTERLEAVED_OUTPUT = 4;
constexpr std::uint32_t RESULT_EVENT = 8;

// The longest Opus packet duration at 48 kHz (120 ms).
constexpr std::size_t MAX_FRAMES = 5760;

// `XApuStateOptions`.
constexpr std::uint32_t OUTPUT_READY = 1;
constexpr std::uint32_t NEED_MORE_INPUT = 2;
constexpr std::uint32_t MORE_OUTPUT_AVAILABLE = 4;

// The pitches the converter takes (1/8 to 8/1).
constexpr float PITCH_MIN = 0.125f;
constexpr float PITCH_MAX = 8.0f;

struct OpusDeleter {
    void operator()(::OpusDecoder* d) const { opus_decoder_destroy(d); }
};

// A libopus decoder at 48 kHz, as the Rust crate's `OpusDecoder`.
class Decoder {
public:
    static std::unique_ptr<Decoder> make(std::size_t channels) {
        int error = 0;
        ::OpusDecoder* raw = opus_decoder_create(48000, static_cast<int>(channels), &error);
        if (raw == nullptr || error != OPUS_OK) {
            if (raw) {
                opus_decoder_destroy(raw);
            }
            return nullptr;
        }
        auto d = std::unique_ptr<Decoder>(new Decoder());
        d->dec_.reset(raw);
        d->channels_ = channels;
        return d;
    }

    std::size_t channels() const { return channels_; }

    void reset_state() { opus_decoder_ctl(dec_.get(), OPUS_RESET_STATE); }

    // Frames decoded, or nothing for an error. `pcm` holds `frame_size`
    // frames of the decoder's channels.
    std::optional<std::size_t> decode(const std::uint8_t* data, std::size_t len, std::size_t frame_size, float* pcm) {
        int n = opus_decode_float(dec_.get(), len == 0 ? nullptr : data, static_cast<opus_int32>(len),
                                  pcm, static_cast<int>(frame_size), 0);
        if (n < 0) {
            return std::nullopt;
        }
        return static_cast<std::size_t>(n);
    }

private:
    Decoder() = default;
    std::unique_ptr<::OpusDecoder, OpusDeleter> dec_;
    std::size_t channels_ = 0;
};

// A stream's sample-rate converter: `pitch` input frames per output frame,
// read between neighbouring input frames (linear), the pitch moving toward
// each command's target by its ramp rate per output frame.
struct Converter {
    std::size_t channels;
    float start_pitch;
    float pitch;
    // Input frames not used up yet (interleaved), and where in them the next
    // output frame is read.
    std::vector<float> input;
    double pos = 0.0;
    // Converted frames not given out yet (interleaved).
    std::deque<float> output;

    Converter(std::size_t channels_, float start_pitch_) : channels(channels_) {
        start_pitch = std::isfinite(start_pitch_) ? std::clamp(start_pitch_, PITCH_MIN, PITCH_MAX) : 1.0f;
        pitch = start_pitch;
    }

    void reset() { *this = Converter(channels, start_pitch); }

    // Converts as far as the input reaches (an output frame needs the input
    // frame after its position); the input frames used up.
    // shortcut: linear interpolation, not the hardware's filter.
    std::size_t run(float target, float ramp) {
        std::size_t frames = input.size() / channels;
        target = std::isfinite(target) ? std::clamp(target, PITCH_MIN, PITCH_MAX) : pitch;
        ramp = std::fabs(ramp);
        while (static_cast<std::size_t>(pos) + 1 < frames) {
            std::size_t i = static_cast<std::size_t>(pos);
            float t = static_cast<float>(pos - static_cast<double>(i));
            for (std::size_t c = 0; c < channels; ++c) {
                float a = input[i * channels + c];
                float b = input[(i + 1) * channels + c];
                output.push_back(a + (b - a) * t);
            }
            pos += static_cast<double>(pitch);
            // No ramp: straight to the target.
            if (ramp == 0.0f) {
                pitch = target;
            } else if (pitch < target) {
                pitch = std::fmin(pitch + ramp, target);
            } else {
                pitch = std::fmax(pitch - ramp, target);
            }
        }
        std::size_t used = std::min(static_cast<std::size_t>(pos), frames);
        input.erase(input.begin(), input.begin() + static_cast<std::ptrdiff_t>(used * channels));
        pos -= static_cast<double>(used);
        return used;
    }
};

} // namespace

struct Connection;

namespace {

// An active stream: its Opus decoder (decoding kinds) and its converter
// (converting kinds).
struct Stream {
    std::unique_ptr<Decoder> decoder;
    std::optional<Converter> converter;
};

struct State {
    std::vector<std::optional<Stream>> streams;
    // Results not yet dequeued, per stream.
    std::vector<std::uint32_t> queued;
    std::deque<ApuResult> results;
    std::uint32_t commands = 0;
    std::uint32_t dequeued = 0;
};

} // namespace

struct Connection {
    std::uint8_t* memory;
    HANDLE event;
    std::uint32_t options;
    std::uint32_t per_stream;
    // `XApuProcessType`, and the frames of each converted output.
    std::uint32_t process;
    std::size_t chunk;
    std::mutex lock;
    State state;
};

namespace {

#ifdef LARP_DIAGNOSTICS
void opus_log(const Connection* connection, std::size_t stream, std::optional<std::uint32_t> frames) {
    const auto interval = audio::voice_log_ms();
    if (!interval) {
        return;
    }

    using Clock = std::chrono::steady_clock;
    static std::mutex lock;
    static std::optional<Clock::time_point> last_report;
    static std::map<std::pair<std::uintptr_t, std::size_t>, std::uint64_t> totals;
    const auto key = std::pair{reinterpret_cast<std::uintptr_t>(connection), stream};
    std::lock_guard guard(lock);
    if (!frames) {
        totals.erase(key);
        return;
    }
    totals[key] += *frames;
    const auto now = Clock::now();
    if (last_report && static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - *last_report).count()) < *interval) {
        return;
    }
    last_report = now;
    for (const auto& [id, count] : totals) {
        log::info(TARGET, {log::display("connection", std::format("{:#x}", id.first)),
                           log::field("stream", id.second), log::field("frames", count)},
                  "Opus stream position");
    }
}
#endif

std::optional<Stream> make_stream(std::uint32_t process, std::uint32_t channels_in, float start_pitch) {
    if (!(channels_in >= 1 && channels_in <= 2)) {
        return std::nullopt;
    }
    std::size_t channels = channels_in;
    Stream s;
    if (process != CONVERT_PCM) {
        s.decoder = Decoder::make(channels);
        if (!s.decoder) {
            return std::nullopt;
        }
    }
    if (process != DECODE_OPUS) {
        s.converter.emplace(channels, start_pitch);
    }
    return s;
}

// Back to as activated: the decoder and the converter, or with
// `XApuCommandOptions::Decoder` the decoder only.
void reset_stream(Stream& s, bool decoder_only) {
    if (s.decoder) {
        s.decoder->reset_state();
    }
    if (s.converter && !decoder_only) {
        s.converter->reset();
    }
}

std::string hex_bytes(const std::vector<std::uint8_t>& bytes) {
    std::string out = "[";
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i) {
            out += ", ";
        }
        out += std::format("{:02x}", bytes[i]);
    }
    return out + "]";
}

// The first commands of each outcome are logged (CodeFloe #243: music silent
// while voices and effects play, with nothing in the log): the first packet
// decoded, and the first 16 refused with what they were.
void report(const CommandId& id, std::uint32_t process, const ApuResult& result) {
    static std::atomic<bool> DECODED{false};
    static std::atomic<std::uint32_t> REFUSED{0};
    std::uint32_t kind = id.kind, stream = id.stream;
    HRESULT error = result.error;
    std::uint32_t frames = result.frames, bytes = result.input_length;
    const std::uint8_t* input = result.input;
    if (error == S_OK) {
        if (kind == PROCESS && frames > 0 && !DECODED.exchange(true, std::memory_order_relaxed)) {
            log::info(TARGET, {log::field("process", process), log::field("frames", frames), log::field("bytes", bytes)},
                      "audio decoder: first packet decoded");
        }
        return;
    }
    if (REFUSED.fetch_add(1, std::memory_order_relaxed) >= 16) {
        return;
    }
    std::vector<std::uint8_t> head;
    if (input != nullptr && bytes != 0) {
        head.assign(input, input + std::min<std::size_t>(bytes, 8));
    }
    log::warn(TARGET,
              {log::field("kind", kind), log::field("stream", stream), log::field("process", process),
               log::debug_field("error", std::format("{:#x}", static_cast<std::uint32_t>(error))),
               log::field("bytes", bytes), log::debug_field("head", hex_bytes(head))},
              "audio decoder: command refused (the first 16 are logged)");
}

// Decodes one packet into the command's output buffer, keeping the frames from
// `first_frame` on, at most `frame_count` of them.
void process_packet(Decoder& decoder, std::uint32_t options, const Process& command, ApuResult& result) {
    std::size_t channels = decoder.channels();
    const std::uint8_t* input = command.input;
    std::uint32_t input_length = command.input_length;
    std::uint8_t* output = command.output;
    std::uint32_t output_length = command.output_length;
    result.input = input;
    result.input_length = input_length;
    result.output = output;
    if (input == nullptr || output == nullptr || input_length == 0) {
        result.error = E_INVALIDARG;
        return;
    }
    std::vector<float> pcm(MAX_FRAMES * channels, 0.0f);
    auto decoded_opt = decoder.decode(input, input_length, MAX_FRAMES, pcm.data());
    if (!decoded_opt) {
        result.error = BAD_PACKET;
        return;
    }
    std::size_t decoded = *decoded_opt;
    std::size_t first = std::min<std::size_t>(command.first_frame, decoded);
    std::size_t frames = std::min({decoded - first, static_cast<std::size_t>(command.frame_count),
                                   static_cast<std::size_t>(output_length) / (4 * channels)});
    const float* kept = pcm.data() + first * channels;
    std::size_t bytes = frames * channels * 4;
    if (bytes > 0) {
        // Writing raw bytes avoids requiring 4-byte alignment on the title's
        // output pointer.
        if ((options & DEINTERLEAVED_OUTPUT) != 0 && channels == 2) {
            std::uint8_t* left = output;
            std::uint8_t* right = output + frames * 4;
            for (std::size_t i = 0; i < frames; ++i) {
                std::memcpy(left + i * 4, &kept[2 * i], 4);
                std::memcpy(right + i * 4, &kept[2 * i + 1], 4);
            }
        } else {
            std::memcpy(output, kept, frames * channels * 4);
        }
    }
    result.frames = static_cast<std::uint32_t>(frames);
    result.output_length = static_cast<std::uint32_t>(bytes);
}

// One command of a converting kind: its frames (an Opus packet decoded, from
// `first_frame` on and at most `frame_count`, or the title's float PCM) go
// into the converter, and a whole output of converted frames comes out once
// there is one (all there is, with `Flush`).
void convert(Stream& self, const Connection& connection, const Process& command, ApuResult& result) {
    if (!self.converter) {
        result.error = INVALID_STREAM;
        return;
    }
    Converter& converter = *self.converter;
    std::size_t channels = converter.channels;
    const std::uint8_t* input = command.input;
    std::uint32_t input_length = command.input_length;
    std::uint8_t* output = command.output;
    std::uint32_t output_length = command.output_length;
    result.input = input;
    result.input_length = input_length;
    result.output = output;
    if (input == nullptr || output == nullptr) {
        result.error = E_INVALIDARG;
        return;
    }
    std::vector<float> frames;
    if (self.decoder) {
        std::vector<float> pcm(MAX_FRAMES * channels, 0.0f);
        auto decoded_opt = self.decoder->decode(input, input_length, MAX_FRAMES, pcm.data());
        if (!decoded_opt) {
            result.error = BAD_PACKET;
            return;
        }
        std::size_t decoded = *decoded_opt;
        std::size_t first = std::min<std::size_t>(command.first_frame, decoded);
        std::size_t count = std::min<std::size_t>(decoded - first, command.frame_count);
        frames.assign(pcm.begin() + static_cast<std::ptrdiff_t>(first * channels),
                      pcm.begin() + static_cast<std::ptrdiff_t>((first + count) * channels));
    } else {
        std::size_t whole = input_length / 4;
        std::vector<float> samples(whole);
        if (whole) {
            std::memcpy(samples.data(), input, whole * 4);
        }
        std::size_t count = samples.size() / channels;
        if ((connection.options & DEINTERLEAVED_INPUT) != 0 && channels == 2) {
            for (std::size_t i = 0; i < count; ++i) {
                frames.push_back(samples[i]);
                frames.push_back(samples[count + i]);
            }
        } else {
            frames.assign(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(count * channels));
        }
    }
    std::size_t unconverted_before = converter.input.size() / channels;
    converter.input.insert(converter.input.end(), frames.begin(), frames.end());
    std::size_t used = converter.run(command.target_pitch, command.pitch_ramp);
    std::size_t used_here = std::min(used, unconverted_before + frames.size() / channels);

    std::size_t chunk = connection.chunk;
    bool deinterleaved = (connection.options & DEINTERLEAVED_OUTPUT) != 0 && channels == 2;
    std::size_t ready = converter.output.size() / channels;
    bool flush = (command.id.options & FLUSH) != 0;
    std::size_t give = ready >= chunk ? chunk : (flush ? ready : 0);
    // Room: a deinterleaved output has its second channel at `chunk`.
    std::size_t room = output_length / 4;
    std::size_t limit;
    if (deinterleaved) {
        limit = std::min(room > chunk ? room - chunk : 0, chunk);
    } else {
        limit = room / channels;
    }
    give = std::min(give, limit);
    std::vector<float> out(converter.output.begin(), converter.output.begin() + static_cast<std::ptrdiff_t>(give * channels));
    converter.output.erase(converter.output.begin(), converter.output.begin() + static_cast<std::ptrdiff_t>(give * channels));
    // Inside the title's output buffer of `output_length` bytes (checked
    // against `room` above), written as bytes: it need not be aligned.
    auto write = [&](std::size_t at, float v) { std::memcpy(output + at * 4, &v, 4); };
    for (std::size_t i = 0; i < give; ++i) {
        if (deinterleaved) {
            write(i, out[2 * i]);
            write(chunk + i, out[2 * i + 1]);
        } else {
            for (std::size_t c = 0; c < channels; ++c) {
                write(i * channels + c, out[i * channels + c]);
            }
        }
    }
    std::size_t left = converter.output.size() / channels;
    result.frames = static_cast<std::uint32_t>(give);
    if (give == 0) {
        result.output_length = 0;
    } else if (deinterleaved) {
        result.output_length = static_cast<std::uint32_t>((chunk + give) * 4);
    } else {
        result.output_length = static_cast<std::uint32_t>(give * channels * 4);
    }
    result.pitch = converter.pitch;
    result.state = (give > 0 ? OUTPUT_READY : 0u) | (left >= chunk ? MORE_OUTPUT_AVAILABLE : NEED_MORE_INPUT);
    // As u16s: converted frames kept, input frames converted by this command,
    // an internal value, input frames kept unconverted.
    std::uint64_t kept = converter.input.size() / channels;
    result.state_data = std::min<std::uint64_t>(left, 0xffff) | (std::min<std::uint64_t>(used_here, 0xffff) << 16) |
                        (std::min<std::uint64_t>(kept, 0xffff) << 48);
}

} // namespace

HRESULT XApuConnect(const ConnectInput* input_ptr, ConnectOutput* output, Connection** handle) {
    if (input_ptr == nullptr || output == nullptr || handle == nullptr) {
        return E_INVALIDARG;
    }
    const ConnectInput& input = *input_ptr;
    if (!(input.streams >= 1 && input.streams <= 500) ||
        !(input.commands_per_stream >= 1 && input.commands_per_stream <= 16) || input.memory == 0) {
        return E_INVALIDARG;
    }
    // Converted outputs come in one of these sizes; decoding alone has none.
    auto converted_size = [&] {
        std::uint32_t f = input.frames_per_output;
        return f == 256 || f == 480 || f == 512 || f == 960 || f == 1024;
    };
    switch (input.process) {
    case DECODE_OPUS:
        if (input.frames_per_output != 0) {
            return E_INVALIDARG;
        }
        break;
    case DECODE_CONVERT_OPUS:
    case CONVERT_PCM:
        if (!converted_size()) {
            return E_INVALIDARG;
        }
        break;
    default:
        log::warn(TARGET, {log::field("process", input.process)}, "audio decoder: unknown processing kind");
        return E_NOTIMPL;
    }
    auto* memory = static_cast<std::uint8_t*>(_aligned_malloc(input.memory, 16));
    if (memory == nullptr) {
        return E_OUTOFMEMORY;
    }
    std::memset(memory, 0, input.memory);
    HANDLE event = nullptr;
    if ((input.options & RESULT_EVENT) != 0) {
        // A plain auto-reset event, no name.
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event == nullptr) {
            _aligned_free(memory);
            return E_OUTOFMEMORY;
        }
    }
    std::size_t streams = input.streams;
    log::info(TARGET,
              {log::field("streams", streams), log::field("memory", input.memory), log::field("options", input.options)},
              "audio decoder connected");
    auto* connection = new Connection{};
    connection->memory = memory;
    connection->event = event;
    connection->options = input.options;
    connection->per_stream = input.commands_per_stream;
    connection->process = input.process;
    connection->chunk = input.frames_per_output;
    connection->state.streams.resize(streams);
    connection->state.queued.assign(streams, 0);
    output->memory = memory;
    output->result_event = event;
    *handle = connection;
    return S_OK;
}

HRESULT XApuDisconnect(Connection* handle) {
    if (handle == nullptr) {
        return E_INVALIDARG;
    }
    if (handle->event != nullptr) {
        CloseHandle(handle->event);
    }
    _aligned_free(handle->memory);
    delete handle;
    return S_OK;
}

HRESULT XApuEnqueueCommand(Connection* handle, const CommandId* command, std::uint32_t* total) {
    if (handle == nullptr || command == nullptr) {
        return E_INVALIDARG;
    }
    const Connection& connection = *handle;
    CommandId id;
    std::memcpy(&id, command, sizeof(id));
    std::lock_guard guard(handle->lock);
    State& state = handle->state;
    std::size_t stream = id.stream;
    if (stream >= state.streams.size()) {
        return INVALID_STREAM;
    }
    if (state.queued[stream] >= connection.per_stream) {
        return QUEUE_FULL;
    }
    ApuResult result{};
    result.id = id;
    result.state = 0;
    result.state_data = 0;
    result.usec = 0;
    result.error = S_OK;
    result.frames = 0;
    result.output_length = 0;
    result.output = nullptr;
    result.pitch = 1.0f;
    result.input_length = 0;
    result.input = nullptr;
    std::optional<Stream>& slot = state.streams[stream];
    switch (id.kind) {
    case ACTIVATE: {
        Activate activate;
        std::memcpy(&activate, command, sizeof(activate));
        std::uint32_t channels = activate.channels;
        float start_pitch = activate.start_pitch;
        log::debug(TARGET,
                   {log::field("stream", stream), log::field("channels", channels),
                    log::field("process", connection.process)},
                   "audio stream activated");
        if (slot) {
            result.error = ALREADY_ACTIVE;
        } else if (auto s = make_stream(connection.process, channels, start_pitch)) {
            slot = std::move(s);
            result.error = S_OK;
        } else {
            log::warn(TARGET,
                      {log::field("stream", stream), log::field("channels", channels),
                       log::field("process", connection.process)},
                      "audio decoder: a stream of these channels is not taken");
            result.error = E_INVALIDARG;
        }
        break;
    }
    case DEACTIVATE:
        slot.reset();
#ifdef LARP_DIAGNOSTICS
        opus_log(handle, stream, std::nullopt);
#endif
        break;
    case RESET:
        if (slot) {
            reset_stream(*slot, (id.options & RESET_DECODER) != 0);
        }
        break;
    case NOTIFY:
        break;
    case PROCESS: {
        Process p;
        std::memcpy(&p, command, sizeof(p));
        if (slot && slot->decoder && !slot->converter) {
            process_packet(*slot->decoder, connection.options, p, result);
        } else if (slot) {
            convert(*slot, connection, p, result);
        } else {
            result.error = INVALID_STREAM;
        }
#ifdef LARP_DIAGNOSTICS
        opus_log(handle, stream, result.frames);
#endif
        break;
    }
    default:
        return INVALID_COMMAND;
    }
    report(id, connection.process, result);
    state.queued[stream] += 1;
    state.commands += 1;
    state.results.push_back(result);
    if (total != nullptr) {
        *total = state.commands;
    }
    if ((id.options & SIGNAL) != 0 && connection.event != nullptr) {
        SetEvent(connection.event);
    }
    return S_OK;
}

HRESULT XApuDequeueResult(Connection* handle, ApuResult* out) {
    if (handle == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    std::lock_guard guard(handle->lock);
    State& state = handle->state;
    if (state.results.empty()) {
        return PENDING_RESULTS;
    }
    ApuResult result = state.results.front();
    state.results.pop_front();
    std::size_t stream = result.id.stream;
    state.queued[stream] -= 1;
    state.dequeued += 1;
    std::memcpy(out, &result, sizeof(result));
    return S_OK;
}

std::uint32_t XApuGetResultCount(Connection* handle, std::uint32_t* total) {
    if (handle == nullptr) {
        return 0;
    }
    std::lock_guard guard(handle->lock);
    if (total != nullptr) {
        *total = handle->state.dequeued;
    }
    return static_cast<std::uint32_t>(handle->state.results.size());
}

HleModule module() {
    return HleModule{
        "apu",
        {"xapu.dll"},
        {
            LARP_HLE_EXPORT(XApuConnect),
            LARP_HLE_EXPORT(XApuDisconnect),
            LARP_HLE_EXPORT(XApuEnqueueCommand),
            LARP_HLE_EXPORT(XApuDequeueResult),
            LARP_HLE_EXPORT(XApuGetResultCount),
        },
    };
}

} // namespace larp::hle::apu
