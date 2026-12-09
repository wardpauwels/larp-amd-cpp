// The console's audio hardware (`AcpHal.dll`):
//
// * the APU heap: host memory with 32-bit device addresses;
// * SHAPE context arrays allocated from it;
// * the audio coprocessor's command and message queues, where every command
//   completes at once and is acknowledged as the hardware would;
// * the XMA decoder: enabled XMA contexts are decoded on a thread of ours
//   into their output rings, like the hardware does.
//
// SHAPE's other units (rate conversion, EQ, filters, mixing through
// flowgraphs) are not emulated, so voices that need them stay silent. Mixed
// audio leaves through the host's WASAPI, which titles and middleware reach
// through COM like on PC. fmod's console build sets up the coprocessor inside
// `System_Create` and waits there for its first command to be acknowledged;
// the title uses only XMA contexts.
#pragma once

#include <cstdint>
#include <optional>

#include "larp/hle/hle.hpp"

namespace larp::hle::audio {

// `ApuHeapState`.
struct ApuHeapState {
    std::uint32_t bytes_free = 0;
    std::uint32_t bytes_allocated = 0;
    std::uint32_t bytes_lost = 0;
    std::uint32_t largest_free_block = 0;
    std::uint32_t allocations = 0;
};

#pragma pack(push, 1)
// Six counts (rate conversion, EQ/compression, filter/volume, DMA, XMA,
// PCM), then the six arrays and their device addresses.
struct ShapeContexts {
    std::uint32_t counts[6];
    void* arrays[6];
    std::uint32_t apu[6];
};

struct Message {
    std::uint32_t kind;
    std::uint32_t dropped;
    std::uint32_t usec;
    std::uint8_t data[16];
};
#pragma pack(pop)

struct Acp;

// Sizes the heap once, before anything is allocated from it. The console
// reserves both parts up front; we allocate per block, so the sizes only
// decide whether the call is valid.
HRESULT ApuCreateHeap(std::uint32_t cached, std::uint32_t non_cached);
// The host address of a device address, null outside the heap.
void* ApuMapApuAddress(std::uint32_t apu);
HRESULT ApuAlloc(void** out, std::uint32_t* apu, std::uint32_t size, std::uint32_t align, std::uint32_t flags);
// `ApuHeapGetState(state out, APU_ALLOC_CACHED or _NONCACHED)`.
HRESULT ApuHeapGetState(ApuHeapState* state, std::uint32_t flags);
void ApuFree(void* ptr);
std::uint32_t ApuMapVirtualAddress(const void* ptr);
bool ApuIsVirtualAddressValid(const void* ptr, std::uint32_t align);
HRESULT AcpHalAllocateShapeContexts(ShapeContexts* contexts);
HRESULT AcpHalReleaseShapeContexts();
HRESULT AcpHalCreate(Acp** out);

// The interface object: its method table, then our state.
struct AcpMethods {
    HRESULT (*connect)(Acp*, std::uint32_t, std::uint32_t);
    HRESULT (*disconnect)(Acp*);
    HRESULT (*submit)(Acp*, std::uint32_t, std::uint64_t, std::uint32_t, const void*, std::uint32_t);
    bool (*pop_message)(Acp*, Message*);
    std::uint32_t (*message_count)(Acp*);
    void (*release)(Acp*);
    // So that a method a newer title adds logs instead of jumping into
    // whatever follows the table.
    HRESULT (*spare[8])(Acp*);
};

// The method table of an object `AcpHalCreate` made (its first word).
inline const AcpMethods& acp_methods(Acp* acp) { return **reinterpret_cast<const AcpMethods* const*>(acp); }

#ifdef LARP_DIAGNOSTICS
// Measures how long `Sleep(1)` takes in diagnostics builds (1 ms vs 15.6 ms).
void timing_probe();
// The ms of `LARP_VOICE_LOG=<ms>`, shared with the Opus decoder's log.
std::optional<std::uint64_t> voice_log_ms();
#endif

HleModule module();

} // namespace larp::hle::audio
