#include "larp/hle/modules/speech.hpp"

#include <cstring>

#include "larp/core/logging.hpp"
#include "larp/hle/modules/xasync.hpp"

namespace larp::hle::speech {

using namespace xgameruntime;
namespace log = core::logging;

// Closed captions, high contrast, speech to text and synthesis.
const Guid PROVIDER = {0x3e241977, 0x6237, 0x41e9, {0x85, 0x59, 0x10, 0x2c, 0x2d, 0x99, 0x83, 0xf1}};
// Unchanged since 2020.
const Guid IID = {0xd722b373, 0x8c4d, 0x4692, {0x9e, 0x51, 0xd6, 0xad, 0x9b, 0x37, 0xaa, 0x7d}};

namespace {

// A WAVE file of 16 kHz mono 16-bit PCM with no samples.
constexpr std::uint8_t SILENCE[44] = {'R', 'I', 'F', 'F', 0x24, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                                      0x10, 0, 0, 0, 0x01, 0, 0x01, 0, 0x80, 0x3e, 0, 0, 0, 0x7d, 0, 0,
                                      0x02, 0, 0x10, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};

// Synthesizers and streams hold nothing, so their handles are fixed addresses
// and closing them is free.
const std::uint8_t SYNTHESIZER = 0;
const std::uint8_t STREAM = 0;

using This = const Object*;

HRESULT enumerate_voices(This, void*, const void*) { return S_OK; }
HRESULT create(This, const std::uint8_t** out) { return put(out, &SYNTHESIZER); }
HRESULT close(This, const std::uint8_t*) { return S_OK; }
HRESULT set_default_voice(This, const std::uint8_t*) { return S_OK; }
HRESULT set_custom_voice(This, const std::uint8_t*, const char*) { return S_OK; }
HRESULT create_stream(This, const std::uint8_t*, const char* words, const std::uint8_t** out) {
    log::debug("larp_hle::modules::speech", {log::field("text", text(words).value_or(""))}, "speech: silent");
    return put(out, &STREAM);
}
HRESULT stream_size(This, const std::uint8_t*, std::size_t* out) { return put(out, sizeof(SILENCE)); }
HRESULT stream_data(This, const std::uint8_t*, std::size_t size, std::uint8_t* buffer, std::size_t* used) {
    if (buffer == nullptr || size < sizeof(SILENCE)) {
        return E_NOT_SUFFICIENT_BUFFER;
    }
    std::memcpy(buffer, SILENCE, sizeof(SILENCE));
    if (used != nullptr) {
        *used = sizeof(SILENCE);
    }
    return S_OK;
}

const Methods<22> VTABLE = {{
    slot(&missing<0>),
    slot(&add_ref),
    slot(&add_ref),
    slot(&missing<3>),  // 0x18 closed captions
    slot(&missing<4>),  // 0x20
    slot(&missing<5>),  // 0x28 high contrast
    slot(&missing<6>),  // 0x30 speech to text
    slot(&missing<7>),  // 0x38
    slot(&enumerate_voices), // 0x40
    slot(&create),           // 0x48
    slot(&close),            // 0x50
    slot(&set_default_voice), // 0x58
    slot(&set_custom_voice),  // 0x60
    slot(&create_stream),     // 0x68 from text
    slot(&close),             // 0x70 a stream
    slot(&stream_size),       // 0x78
    slot(&stream_data),       // 0x80
    slot(&missing<17>),       // 0x88 speech to text
    slot(&missing<18>),       // 0x90
    slot(&missing<19>),       // 0x98
    slot(&missing<20>),       // 0xa0
    slot(&create_stream),     // 0xa8 from SSML
}};

} // namespace

const Object OBJECT{VTABLE.slots, "accessibility"};

namespace {
const Interface LIST[] = {{PROVIDER, IID, &OBJECT}};
}
const std::span<const Interface> INTERFACES(LIST);

} // namespace larp::hle::speech
