// The console's audio DSP (`chad.dll`): streams that convolve blocks of
// float samples with an impulse response (reverb), or run other block
// transforms, on a coprocessor.
//
// A title connects once with a memory block for the DSP, activates streams,
// and submits one command per block (gains, an input and an output buffer).
// Activation hands back a status block whose second word is the ticket of the
// last completed command and whose fourth is its result; the title checks it
// one block later and treats a late command as an overrun. Commands complete
// when submitted here.
//
// Mono 1024-sample convolution streams are computed on the CPU using
// partitioned frequency-domain convolution with a 2048-point radix-2 FFT.
// Unsupported stream kinds, channel counts, or block sizes output silence.
#pragma once

#include <cstdint>

#include "larp/hle/hle.hpp"

namespace larp::hle::dsp {

struct Dsp;
struct Stream;

#pragma pack(push, 1)
// What activation describes.
struct StreamDesc {
    std::uint32_t kind;
    std::uint32_t options;
    std::uint32_t frames;
    std::uint32_t channels;
    std::uint32_t ir_floats;
    const float* ir;
};
#pragma pack(pop)

// The status block a stream's owner polls.
struct Status {
    std::uint32_t submitted;
    std::uint32_t completed;
    std::uint32_t reserved;
    HRESULT result;
};

// One block of work.
struct Command {
    float gains[2];
    const float* input;
    float* output;
    std::uint64_t reserved;
};

HRESULT XDspConnectWithMaximumStreamLimit(void* base, std::uint32_t base_length, std::uint32_t ir_seconds,
                                          std::uint32_t max_streams, std::uint32_t max_channels, Dsp** out);
HRESULT XDspDisconnect(Dsp* dsp);
HRESULT XDspActivate(Dsp* dsp, const StreamDesc* desc, const Status** status, Stream** stream);
HRESULT XDspDeactivate(Stream* stream);
// Processes one block and publishes completion: mono 1024-sample convolution
// runs on the CPU; unsupported modes write silence.
HRESULT XDspSubmitCommand(Stream* stream, const Command* command, std::uint32_t* ticket);

HleModule module();

} // namespace larp::hle::dsp
