// The console's audio decoder (`xapu.dll`): Opus packets in, float PCM out,
// and its sample-rate converter (Opus decoded then converted, or float PCM
// converted), driven by a pitch that ramps toward a target.
//
// A title connects once for one kind of processing, gets a block of memory for
// its packets and output, and then queues per-stream commands (activate,
// process, reset, deactivate) and dequeues one result per command. We decode
// each command when it is queued, so its result is ready at once; the order of
// results is the order of commands.
//
// The Opus decoder is libopus (the Rust crate's `opus-pure` is a pure-Rust
// port of it).
#pragma once

#include <cstdint>

#include "larp/hle/hle.hpp"

namespace larp::hle::apu {

struct Connection;

// No result yet, which titles poll for.
inline constexpr HRESULT PENDING_RESULTS = static_cast<HRESULT>(0x8AC81001u);

struct ConnectInput {
    std::uint32_t process;
    std::uint32_t streams;
    std::uint32_t commands_per_stream;
    std::uint32_t memory;
    std::uint32_t frames_per_output;
    std::uint32_t options;
};

struct ConnectOutput {
    void* memory;
    void* result_event;
};

#pragma pack(push, 1)
// What every command starts with, and what its result echoes.
struct CommandId {
    std::uint32_t kind;
    std::uint32_t stream;
    std::uint32_t sequence;
    std::uint32_t options;
    std::uint64_t context;
};

struct Activate {
    CommandId id;
    std::uint32_t channels;
    std::uint32_t init_length;
    const void* init;
    float start_pitch;
    std::uint32_t processing_length;
    void* processing;
};

struct Process {
    CommandId id;
    float pitch_ramp;
    float target_pitch;
    std::uint32_t first_frame;
    std::uint32_t frame_count;
    std::uint32_t input_length;
    const std::uint8_t* input;
    std::uint32_t output_length;
    std::uint8_t* output;
};

struct ApuResult {
    CommandId id;
    std::uint32_t state;
    std::uint64_t state_data;
    std::uint64_t usec;
    HRESULT error;
    std::uint32_t frames;
    std::uint32_t output_length;
    std::uint8_t* output;
    float pitch;
    std::uint32_t input_length;
    const std::uint8_t* input;
};
#pragma pack(pop)

HRESULT XApuConnect(const ConnectInput* input, ConnectOutput* output, Connection** handle);
HRESULT XApuDisconnect(Connection* handle);
HRESULT XApuEnqueueCommand(Connection* handle, const CommandId* command, std::uint32_t* total);
HRESULT XApuDequeueResult(Connection* handle, ApuResult* out);
std::uint32_t XApuGetResultCount(Connection* handle, std::uint32_t* total);

HleModule module();

} // namespace larp::hle::apu
