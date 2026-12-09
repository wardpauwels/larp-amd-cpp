#include "larp/hle/modules/audio.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/formats/xma.hpp"
#include "larp/hle/util.hpp"

#include <windows.h>
#include <malloc.h>

namespace larp::hle::audio {

namespace {

namespace log = core::logging;
namespace rust = core::rust;
namespace xma = formats::xma;
using Clock = std::chrono::steady_clock;
constexpr std::string_view TARGET = "larp_hle::modules::audio";


std::uint64_t elapsed_ms(Clock::time_point since) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count());
}

// An opt-in `LARP_*` switch: set (`1`, `on`, `true`) means on; unset, `0`,
// `off` or `false` means off.
bool env_switch_on(std::string_view name) {
    auto v = rust::env_var(name);
    if (!v) {
        return false;
    }
    std::string_view t = rust::trim(*v);
    return !t.empty() && t != "0" && !rust::eq_ignore_ascii_case(t, "off") && !rust::eq_ignore_ascii_case(t, "false");
}

// --- The APU heap ---

struct Block {
    std::size_t size;
    std::uint32_t apu;
    // The size of the host allocation.
    std::size_t layout_size;
    // From the non-cached heap (`APU_ALLOC_NONCACHED`).
    bool non_cached;
    // Held in the process's working set (`LARP_AUDIO_LOCK`).
    bool locked;
};

struct Heap {
    // By host address.
    std::map<std::uintptr_t, Block> blocks;
    // Host address by device address.
    std::map<std::uint32_t, std::uintptr_t> by_apu;
    // Free device address ranges, start to end, merged with neighbours.
    std::map<std::uint32_t, std::uint32_t> free;
    // Set by `ApuCreateHeap` or the first allocation: the heap exists.
    bool created = false;
    // The cached and non-cached sizes `ApuCreateHeap` was given (0 for a heap
    // made by the first allocation).
    std::uint32_t sizes[2] = {0, 0};

    // First fit in the free ranges.
    std::optional<std::uint32_t> take(std::uint32_t size, std::uint32_t align);
    void give_back(std::uint32_t start, std::uint32_t end);
};

std::mutex HEAP_LOCK;
Heap HEAP;

// Device addresses start above 0, which means "none" to titles.
constexpr std::uint32_t APU_BASE = 0x00010000;

std::optional<std::uint32_t> Heap::take(std::uint32_t size, std::uint32_t align) {
    if (free.empty() && !created) {
        free.emplace(APU_BASE, UINT32_MAX);
    }
    created = true;
    std::uint32_t found_start = 0, found_end = 0, found_apu = 0;
    bool found = false;
    for (const auto& [start, end] : free) {
        // `checked_next_multiple_of`.
        if (align == 0) {
            continue; // Rust panics on 0; titles pass at least 4.
        }
        std::uint64_t apu64 = start;
        std::uint32_t rem = start % align;
        if (rem != 0) {
            apu64 += align - rem;
        }
        if (apu64 > UINT32_MAX) {
            continue;
        }
        std::uint64_t stop = apu64 + size;
        if (stop > UINT32_MAX) {
            continue;
        }
        if (stop <= end) {
            found = true;
            found_start = start;
            found_end = end;
            found_apu = static_cast<std::uint32_t>(apu64);
            break;
        }
    }
    if (!found) {
        return std::nullopt;
    }
    free.erase(found_start);
    if (found_start < found_apu) {
        free.emplace(found_start, found_apu);
    }
    if (found_apu + size < found_end) {
        free.emplace(found_apu + size, found_end);
    }
    return found_apu;
}

void Heap::give_back(std::uint32_t start, std::uint32_t end) {
    auto it = free.lower_bound(start);
    if (it != free.begin()) {
        auto before = std::prev(it);
        if (before->second == start) {
            start = before->first;
            free.erase(before);
        }
    }
    if (auto after = free.find(end); after != free.end()) {
        end = after->second;
        free.erase(after);
    }
    free.emplace(start, end);
}

// Why the APU heap could not give a block.
struct HeapRefusal {
    enum class Kind { NoDeviceRange, HostAllocator } kind;
    std::size_t size = 0;
    std::size_t align = 0;
    std::size_t len_bytes = 0;

    // Reports the refusal. Called with no lock held.
    void report() const {
        switch (kind) {
        case Kind::NoDeviceRange:
            log::warn(TARGET, {log::field("size", size), log::field("align", align)},
                      "no free APU device-address range fits the request");
            break;
        case Kind::HostAllocator:
            log::warn(TARGET, {log::field("len_bytes", len_bytes)}, "host allocator refused APU heap allocation");
            break;
        }
    }
};

// Whether APU heap blocks stay in the process's working set
// (`LARP_AUDIO_LOCK=1`: yes). The title's XMA input and rings live on this
// heap; when a long session has paged most of larp's committed memory out, a
// burst of new voices (a camera move) waits on those pages and the mixer
// misses its deadline, which is heard as crackle. Locking the heap keeps those
// pages resident. Off until asked; at most 1 GiB is locked.
bool audio_lock() {
    static const bool ON = env_switch_on("LARP_AUDIO_LOCK");
    return ON;
}

// Locked APU heap bytes so far (`LARP_AUDIO_LOCK`).
std::atomic<std::size_t> AUDIO_LOCKED{0};
constexpr std::size_t AUDIO_LOCK_CAP = std::size_t{1} << 30;

std::size_t saturating_add(std::size_t a, std::size_t b) { return a > SIZE_MAX - b ? SIZE_MAX : a + b; }

// Holds a newly allocated APU heap block in the working set; false if the
// switch is off, the cap is full, or Windows refused.
bool lock_audio_pages(void* ptr, std::size_t size) {
    if (!audio_lock() || size == 0) {
        return false;
    }
    std::size_t held = AUDIO_LOCKED.load(std::memory_order_relaxed);
    if (saturating_add(held, size) > AUDIO_LOCK_CAP) {
        log::warn(TARGET, {log::field("size", size), log::field("held", held)},
                  "audio heap block not locked: 1 GiB cap");
        return false;
    }
    // Grow the working-set quota so VirtualLock can keep these pages.
    HANDLE process = GetCurrentProcess();
    SIZE_T min = 0, max = 0;
    if (GetProcessWorkingSetSize(process, &min, &max) != 0) {
        std::size_t need = std::max(size > SIZE_MAX / 2 ? SIZE_MAX : size * 2, std::size_t{64} << 20);
        std::size_t new_min = saturating_add(min, need);
        std::size_t new_max = saturating_add(std::max<std::size_t>(max, new_min), need);
        SetProcessWorkingSetSize(process, new_min, new_max);
    }
    bool ok = VirtualLock(ptr, size) != 0;
    if (ok) {
        AUDIO_LOCKED.fetch_add(size, std::memory_order_relaxed);
        if (size >= (1u << 20)) {
            log::info(TARGET, {log::field("mb", size >> 20)}, "audio heap kept in the working set (LARP_AUDIO_LOCK)");
        }
    } else {
        log::warn(TARGET, {log::field("size", size)}, "VirtualLock of an audio heap block was refused");
    }
    return ok;
}

void unlock_audio_pages(void* ptr, std::size_t size) {
    VirtualUnlock(ptr, size);
    AUDIO_LOCKED.fetch_sub(size, std::memory_order_relaxed);
}

// Zeroed host memory and its device address.
std::expected<std::pair<std::uint8_t*, std::uint32_t>, HeapRefusal> heap_alloc(std::size_t size, std::size_t align,
                                                                               bool non_cached) {
    std::unique_lock guard(HEAP_LOCK);
    Heap& heap = HEAP;
    std::size_t layout_size = std::max<std::size_t>(size, 1);
    std::size_t layout_align = std::max<std::size_t>(align, 16);
    bool fits = (layout_align & (layout_align - 1)) == 0 &&
                layout_size <= static_cast<std::size_t>(INTPTR_MAX) - (layout_align - 1) && layout_size <= UINT32_MAX;
    std::optional<std::uint32_t> apu;
    if (fits) {
        apu = heap.take(static_cast<std::uint32_t>(layout_size), static_cast<std::uint32_t>(align));
    }
    if (!apu) {
        return std::unexpected(HeapRefusal{HeapRefusal::Kind::NoDeviceRange, size, align, 0});
    }
    auto* ptr = static_cast<std::uint8_t*>(_aligned_malloc(layout_size, layout_align));
    if (ptr == nullptr) {
        heap.give_back(*apu, *apu + static_cast<std::uint32_t>(layout_size));
        return std::unexpected(HeapRefusal{HeapRefusal::Kind::HostAllocator, 0, 0, layout_size});
    }
    std::memset(ptr, 0, layout_size);
    bool locked = lock_audio_pages(ptr, layout_size);
    heap.blocks.insert_or_assign(reinterpret_cast<std::uintptr_t>(ptr),
                                 Block{size, *apu, layout_size, non_cached, locked});
    heap.by_apu.insert_or_assign(*apu, reinterpret_cast<std::uintptr_t>(ptr));
    // The big ones are named in the log: they are the title's audio memory
    // given out of our allocator, which the memory line counts as ours.
    if (size >= (std::size_t{32} << 20)) {
        log::info(TARGET,
                  {log::field("mb", size >> 20),
                   log::debug_field("at", std::format("{:#x}", reinterpret_cast<std::uintptr_t>(ptr)))},
                  "audio memory for the title from our allocator");
    }
    return std::pair{ptr, *apu};
}

void heap_free(void* p) {
    std::unique_lock guard(HEAP_LOCK);
    Heap& heap = HEAP;
    auto it = heap.blocks.find(reinterpret_cast<std::uintptr_t>(p));
    if (it == heap.blocks.end()) {
        return;
    }
    Block block = it->second;
    heap.blocks.erase(it);
    heap.by_apu.erase(block.apu);
    heap.give_back(block.apu, block.apu + static_cast<std::uint32_t>(block.layout_size));
    guard.unlock();
    if (block.locked) {
        unlock_audio_pages(p, block.layout_size);
    }
    _aligned_free(p);
}

// The device address of any byte of a heap block, 0 elsewhere.
std::uint32_t heap_map(std::uintptr_t ptr) {
    std::lock_guard guard(HEAP_LOCK);
    auto it = HEAP.blocks.upper_bound(ptr);
    if (it == HEAP.blocks.begin()) {
        return 0;
    }
    --it;
    if (ptr < it->first + std::max<std::size_t>(it->second.size, 1)) {
        return it->second.apu + static_cast<std::uint32_t>(ptr - it->first);
    }
    return 0;
}

// The host address of a device address, if a heap block holds it.
std::uint8_t* heap_unmap(std::uint32_t apu) {
    std::lock_guard guard(HEAP_LOCK);
    auto it = HEAP.by_apu.upper_bound(apu);
    if (it == HEAP.by_apu.begin()) {
        return nullptr;
    }
    --it;
    std::uint32_t start = it->first;
    std::uintptr_t host = it->second;
    const Block& block = HEAP.blocks.at(host);
    // `start.saturating_add(block.size.max(1) as u32)`.
    std::uint64_t limit = std::uint64_t{start} + static_cast<std::uint32_t>(std::max<std::size_t>(block.size, 1));
    if (limit > UINT32_MAX) {
        limit = UINT32_MAX;
    }
    if (apu < limit) {
        return reinterpret_cast<std::uint8_t*>(host + (apu - start));
    }
    return nullptr;
}

bool heap_range_fits(std::size_t size, std::size_t offset, std::size_t len) {
    return offset <= SIZE_MAX - len && offset + len <= size;
}

// `len` bytes of title memory at a device address, if one heap block holds
// them all.
std::optional<std::span<std::uint8_t>> heap_bytes(std::uint32_t apu, std::size_t len) {
    std::lock_guard guard(HEAP_LOCK);
    auto it = HEAP.by_apu.upper_bound(apu);
    if (it == HEAP.by_apu.begin()) {
        return std::nullopt;
    }
    --it;
    std::size_t offset = apu - it->first;
    std::uintptr_t host = it->second;
    if (!heap_range_fits(HEAP.blocks.at(host).size, offset, len)) {
        return std::nullopt;
    }
    return std::span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(host + offset), len);
}

// --- SHAPE context arrays ---

// Bytes per context: rate conversion, DMA and XMA as fmod clears them; the
// others (not seen yet) get a generous upper bound.
constexpr std::size_t CONTEXT_BYTES[6] = {32, 256, 256, 16, 64, 256};

std::mutex CONTEXTS_LOCK;
std::optional<std::array<std::uintptr_t, 6>> CONTEXTS;

// --- The XMA decoder ---
//
// An XMA context (16 words in the shared context array) names up to two input
// buffers of 2 KiB packets, a ring of 256-byte output blocks the hardware
// fills with 16-bit PCM, and the read offset the title advances by command.
// Words and bit fields, as titles write them:
// 0: input 0 size in packets (0-11), loop count (12-19, 255 forever), valid
//    inputs (20-21), output size in blocks (22-26), write block (27-31,
//    hardware);
// 1: input 1 size (0-11), loop end subframe (12-13), loop start subframes to
//    skip (17-19), subframes to skip at the start (24-26), sample rate
//    (27-28: 24, 32, 44.1, 48 kHz), stereo (29), output writable (31);
// 2: read position in bits (0-25), error status (26-30), error (31);
// 3: loop start in bits (0-25); 4: loop end in bits (0-25), current input
//    (31); 5, 6: input addresses; 7: output address; 8: overlap buffer; 9:
//    read block (0-4).
// Titles read back only the write block, "writable" and the read block, and
// take whatever lies between read and write.
//
// The overlap buffer (word 8) is how one voice's consecutive contexts go on
// from each other: the title copies it from one to the next. A context with
// one keeps what its decoder carries when its input runs out, instead of
// flushing it into the output; a context enabled with one written so goes on
// from it, so the seam is not decoded from a cold state.
//
// The title sizes the buffer for the hardware's own state, which need not
// hold our decoder's carry (half a frame per channel, about 1 KiB stereo):
// writing it all could run past the buffer into the title's memory, or not fit
// the buffer's heap block and be lost. So the carry itself stays with us, and
// the buffer holds only a small marker naming it (`CARRY_MARK_BYTES`):
// whether the title passes the buffer's address on or copies its bytes, the
// marker reaches the next context.
//
// shortcut: a voice that ends on a context with an overlap buffer loses its
// last half frame (5 ms at 48 kHz), which the next context would have added
// to.

constexpr std::uint32_t ENABLE_XMA = 5;
constexpr std::uint32_t ENABLE_XMAS = 6;
constexpr std::uint32_t DISABLE_XMA = 7;
constexpr std::uint32_t DISABLE_XMAS = 8;
constexpr std::uint32_t ADVANCE_XMA_READ = 18;

constexpr std::size_t BLOCK_BYTES = 256;
constexpr std::size_t SAMPLES_PER_BLOCK = BLOCK_BYTES / 2;
// Error status: the input ran out.
constexpr std::uint32_t INPUT_INVALID = 4;

// The marker in an overlap buffer: a tag, the channel count, three bytes
// unused, then the key of the carry we keep for it.
constexpr std::uint8_t CARRY_TAG[4] = {'V', 'X', 'O', '2'};
constexpr std::size_t CARRY_MARK_BYTES = 16;
// Carries kept at most; past this the oldest go (a voice that never went on
// from its buffer).
constexpr std::size_t CARRIES_KEPT = 1024;

// The carries named by overlap-buffer markers, by key; keys only grow, so the
// first is the oldest.
struct Carries {
    std::uint64_t next = 1;
    std::map<std::uint64_t, xma::Carry> kept;
};
std::mutex CARRIES_LOCK;
Carries CARRIES;

struct Taken {
    std::size_t blocks = 0;
    std::uint32_t takes = 0;
    std::uint32_t partial_takes = 0;
};

// A worker's private view of the shared words, captured under `ring`.
struct ContextWords {
    std::array<std::uint32_t, 16> w{};

    std::uint32_t get(std::size_t word) const { return w[word]; }
    std::uint32_t field(std::size_t word, std::uint32_t shift, std::uint32_t bits) const {
        return (get(word) >> shift) & ((1u << bits) - 1);
    }
    void set_field(std::size_t word, std::uint32_t shift, std::uint32_t bits, std::uint32_t value) {
        std::uint32_t mask = ((1u << bits) - 1) << shift;
        w[word] = (get(word) & ~mask) | ((value << shift) & mask);
    }
    std::size_t channels() const { return 1 + field(1, 29, 1); }
    std::uint32_t rate() const {
        static constexpr std::uint32_t RATES[4] = {24000, 32000, 44100, 48000};
        return RATES[field(1, 27, 2)];
    }
};

// The carry key a marker names, if `bytes` hold one for `channels`.
std::optional<std::uint64_t> carry_mark(std::span<const std::uint8_t> bytes, std::size_t channels) {
    if (std::memcmp(bytes.data(), CARRY_TAG, 4) == 0 && std::size_t{bytes[4]} == channels) {
        std::uint64_t key;
        std::memcpy(&key, bytes.data() + 8, 8);
        return key;
    }
    return std::nullopt;
}

// Keeps what `decoder` carries for the context's overlap buffer: whether it
// was kept (there is a buffer, in the heap, with room for the marker).
bool save_carry(const ContextWords& context, const xma::Decoder& decoder) {
    std::uint32_t address = context.get(8);
    std::size_t channels = decoder.channels();
    if (address == 0) {
        return false;
    }
    auto out_opt = heap_bytes(address, CARRY_MARK_BYTES);
    if (!out_opt) {
        return false;
    }
    std::span<std::uint8_t> out = *out_opt;
    std::lock_guard guard(CARRIES_LOCK);
    // A marker already there names a carry nobody went on from: replaced.
    if (auto old = carry_mark(out, channels)) {
        CARRIES.kept.erase(*old);
    }
    std::uint64_t key = CARRIES.next;
    CARRIES.next += 1;
    CARRIES.kept.emplace(key, decoder.carry());
    while (CARRIES.kept.size() > CARRIES_KEPT) {
        CARRIES.kept.erase(CARRIES.kept.begin());
    }
    std::memcpy(out.data(), CARRY_TAG, 4);
    out[4] = static_cast<std::uint8_t>(channels);
    std::memset(out.data() + 5, 0, 3);
    std::memcpy(out.data() + 8, &key, 8);
    return true;
}

// A decoder that goes on from the carry the context's overlap buffer names, if
// a context of the same channels kept one there; the marker is cleared and the
// carry dropped, so a buffer is gone on from once.
std::optional<xma::Decoder> resume_carry(const ContextWords& context, std::size_t channels, std::uint32_t rate) {
    std::uint32_t address = context.get(8);
    if (address == 0) {
        return std::nullopt;
    }
    auto bytes = heap_bytes(address, CARRY_MARK_BYTES);
    if (!bytes) {
        return std::nullopt;
    }
    auto key = carry_mark(*bytes, channels);
    if (!key) {
        return std::nullopt;
    }
    std::memset(bytes->data(), 0, 4);
    xma::Carry carry;
    {
        std::lock_guard guard(CARRIES_LOCK);
        auto it = CARRIES.kept.find(*key);
        if (it == CARRIES.kept.end()) {
            return std::nullopt;
        }
        carry = std::move(it->second);
        CARRIES.kept.erase(it);
    }
    xma::Decoder decoder(channels, rate);
    if (decoder.resume(carry)) {
        return decoder;
    }
    return std::nullopt;
}

// What a voice did, for the debug log when it is disabled.
struct Trace {
    Clock::time_point since;
    // Samples per channel written to the ring.
    std::size_t produced = 0;
    std::uint32_t frames = 0;
    std::uint32_t bad_frames = 0;
    // The loudest sample written.
    std::int16_t peak = 0;
    // Milliseconds after enabling when the input ran out.
    std::optional<std::uint64_t> ended_ms;
};

struct Voice {
    std::optional<xma::Decoder> decoder;
    std::deque<std::int16_t> pcm;
    // Samples per channel still to drop (start or loop subframe skips).
    std::size_t skip = 0;
    bool ended = false;
    Trace trace;
};

// The mixer's read command must not wait for decoding: it only takes `ring`,
// held only for live context snapshots and masked word updates. All accesses
// to shared context words use it; volatile alone does not synchronize a read
// with the mixer's writes. Decoding uses a local snapshot. A decoder pass
// takes `voice` for one block before moving to the next context, so an empty
// voice gets a turn before another is filled. When both locks are needed,
// take `voice` before `ring`.
struct Slot {
    std::mutex voice_lock;
    std::optional<Voice> voice;
    std::mutex ring_lock;
    Taken ring;
};

// A context's words in title memory.
struct Context {
    volatile std::uint32_t* words;

    std::uint32_t get(std::size_t word) const { return words[word]; }
    void set(std::size_t word, std::uint32_t value) const { words[word] = value; }
    std::uint32_t field(std::size_t word, std::uint32_t shift, std::uint32_t bits) const {
        return (get(word) >> shift) & ((1u << bits) - 1);
    }
    void set_field(std::size_t word, std::uint32_t shift, std::uint32_t bits, std::uint32_t value) const {
        std::uint32_t mask = ((1u << bits) - 1) << shift;
        set(word, (get(word) & ~mask) | ((value << shift) & mask));
    }
    // The caller holds this slot's ring lock.
    ContextWords snapshot() const {
        ContextWords c;
        for (std::size_t i = 0; i < 16; ++i) {
            c.w[i] = get(i);
        }
        return c;
    }
};

// Decode from a private snapshot without holding `ring`. Changes to
// cursor/error/input state are applied immediately, but only their bit fields
// are merged into the live words under the short ring lock. Never write back a
// whole stale snapshot over the mixer's updates.
struct DecoderContext {
    Context live;
    ContextWords words;
    std::mutex* ring;

    DecoderContext(Context live_, std::mutex& ring_) : live(live_), ring(&ring_) {
        std::lock_guard guard(ring_);
        words = live.snapshot();
    }
    std::uint32_t get(std::size_t word) const { return words.get(word); }
    std::uint32_t field(std::size_t word, std::uint32_t shift, std::uint32_t bits) const {
        return words.field(word, shift, bits);
    }
    std::size_t channels() const { return words.channels(); }
    std::uint32_t rate() const { return words.rate(); }
    void set_field(std::size_t word, std::uint32_t shift, std::uint32_t bits, std::uint32_t value) {
        words.set_field(word, shift, bits, value);
        std::lock_guard guard(*ring);
        // Word 0 is shared too: the mixer reads its ring-size field while
        // decoding changes its input-valid bits or loop count.
        live.set_field(word, shift, bits, value);
    }
};

void wake_decoder();

// Recheck the live read position. A mixer read during decoding may have freed
// room, so using the snapshot here could lose that update.
void publish(Context context, std::uint32_t size, std::uint32_t write, std::mutex& ring) {
    std::lock_guard guard(ring);
    context.set_field(0, 27, 5, write);
    // Keep our read-offset wrap fix too: an out-of-range read block must not
    // leave a looping stream filling forever.
    if (write == context.field(9, 0, 5) % size) {
        context.set_field(1, 31, 1, 0);
    }
}

// Decodes the next frame of the current input into `voice.pcm`; false when
// there is nothing left to decode.
bool decode(DecoderContext& context, Voice& voice) {
    std::uint32_t valid = context.field(0, 20, 2);
    if (voice.ended) {
        // The title can refill either input while the context stays enabled.
        // Flush the previous tail once and leave the ring idle until a valid
        // buffer is published. The decoder resets its overlap when flushed.
        if (valid == 0) {
            return false;
        }
        voice.ended = false;
        if (context.field(2, 26, 5) == INPUT_INVALID) {
            context.set_field(2, 26, 6, 0);
        }
    }
    std::size_t channels = context.channels();
    std::uint32_t current = context.field(4, 31, 1);
    if ((valid & (1u << current)) == 0) {
        if ((valid & (1u << (1 - current))) == 0) {
            // Out of input: what the decoder carries goes to the overlap
            // buffer for the context after this one (the decoder keeps it too,
            // should the title refill this one); without a buffer, the overlap
            // tail, then nothing.
            if (voice.decoder && !save_carry(context.words, *voice.decoder)) {
                std::vector<std::int16_t> tail;
                voice.decoder->flush(tail);
                voice.pcm.insert(voice.pcm.end(), tail.begin(), tail.end());
            }
            voice.ended = true;
            voice.trace.ended_ms = elapsed_ms(voice.trace.since);
            context.set_field(2, 26, 5, INPUT_INVALID);
            context.set_field(2, 31, 1, 1);
            return !voice.pcm.empty();
        }
        current = 1 - current;
        context.set_field(4, 31, 1, current);
        context.set_field(2, 0, 26, 0);
    }
    std::uint32_t address, packets;
    if (current == 0) {
        address = context.get(5);
        packets = context.field(0, 0, 12);
    } else {
        address = context.get(6);
        packets = context.field(1, 0, 12);
    }
    auto data = heap_bytes(address & ~0x7ffu, std::size_t{packets} * xma::PACKET_BYTES);
    if (!data) {
        context.set_field(0, 20 + current, 1, 0);
        return true;
    }
    std::size_t at = context.field(2, 0, 26);
    if (at < 32) {
        auto p = xma::packet(*data, 0);
        at = 32 + (p ? std::size_t{p->first_frame_bit} : 0);
    }
    auto frame = xma::read_frame(*data, at);
    if (!frame) {
        // This input is used up.
        context.set_field(0, 20 + current, 1, 0);
        return true;
    }
    if (!voice.decoder) {
        voice.decoder.emplace(channels, context.rate());
    }
    xma::Decoder& decoder = *voice.decoder;
    std::vector<std::int16_t> pcm;
    pcm.reserve(xma::FRAME_SAMPLES * channels);
    voice.trace.frames += 1;
    if (auto r = decoder.decode(frame->data, frame->bits, pcm); !r) {
        voice.trace.bad_frames += 1;
        if (voice.trace.bad_frames <= 2) {
            std::string head = "[";
            std::size_t n = std::min<std::size_t>(frame->data.size(), 8);
            for (std::size_t i = 0; i < n; ++i) {
                if (i) {
                    head += ", ";
                }
                head += std::to_string(frame->data[i]);
            }
            head += "]";
            std::string text = r.error().to_string();
            log::debug(TARGET,
                       {log::field("at", at), log::field("bits", frame->bits), log::debug_field("head", head),
                        log::display("e", text)},
                       "XMA frame did not decode");
        }
    }
    std::size_t next = frame->next.value_or(0);
    std::uint32_t loops = context.field(0, 12, 8);
    std::size_t loop_end = context.field(4, 0, 26);
    bool ends_loop = loop_end != 0 && (frame->start == loop_end ||
                                       (frame->start < loop_end && (!frame->next || loop_end < *frame->next)));
    bool looping = loops > 0 && ends_loop;
    if (looping) {
        std::size_t keep = (std::size_t{context.field(1, 12, 2)} + 1) * xma::SUBFRAME_SAMPLES * channels;
        if (pcm.size() > keep) {
            pcm.resize(keep);
        }
        next = context.field(3, 0, 26);
        if (loops != 255) {
            context.set_field(0, 12, 8, loops - 1);
        }
    }
    // What is still to skip is this frame's (the stream's first, or a loop's
    // first when it is its last too).
    std::size_t skip = std::min(voice.skip * channels, pcm.size());
    voice.skip -= skip / channels;
    voice.pcm.insert(voice.pcm.end(), pcm.begin() + static_cast<std::ptrdiff_t>(skip), pcm.end());
    if (looping) {
        // The loop's own skip is of its first frame, decoded next: not of this
        // one, its last.
        voice.skip = std::size_t{context.field(1, 17, 3)} * xma::SUBFRAME_SAMPLES;
    }
    if (next == 0) {
        context.set_field(0, 20 + current, 1, 0);
    }
    context.set_field(2, 0, 26, static_cast<std::uint32_t>(next));
    return true;
}

// Decode and publish at most one output block. The mixer can advance its read
// position throughout decoding; shared words are read from a snapshot.
bool step(Context context, Voice& voice, std::mutex& ring) {
    DecoderContext decoding(context, ring);
    std::uint32_t size = decoding.field(0, 22, 5);
    if (size == 0 || decoding.field(1, 31, 1) == 0) {
        return false;
    }
    // Preserve complete-block publication and the bounded empty-step guard for
    // skipped frames, input boundaries and malformed looping streams.
    for (int i = 0; i < 8; ++i) {
        if (voice.pcm.size() >= SAMPLES_PER_BLOCK || !decode(decoding, voice)) {
            break;
        }
    }
    if (voice.pcm.empty() || (voice.pcm.size() < SAMPLES_PER_BLOCK && !voice.ended)) {
        return false;
    }
    // Keep our out-of-range ring-offset fix. Only the decoder moves this write
    // position; samples are ready before the ring lock is taken.
    std::uint32_t write = decoding.field(0, 27, 5) % size;
    std::size_t address = std::size_t{decoding.get(7)} + std::size_t{write} * BLOCK_BYTES;
    auto out = heap_bytes(static_cast<std::uint32_t>(address), BLOCK_BYTES);
    if (!out) {
        return false;
    }
    for (std::size_t i = 0; i < BLOCK_BYTES / 2; ++i) {
        std::int16_t sample = 0;
        if (!voice.pcm.empty()) {
            sample = voice.pcm.front();
            voice.pcm.pop_front();
        }
        std::int16_t abs = sample == INT16_MIN ? INT16_MAX : static_cast<std::int16_t>(sample < 0 ? -sample : sample);
        voice.trace.peak = std::max(voice.trace.peak, abs);
        std::memcpy(out->data() + i * 2, &sample, 2);
    }
    voice.trace.produced += SAMPLES_PER_BLOCK / decoding.channels();
    publish(context, size, (write + 1) % size, ring);
    return true;
}

struct Xma {
    // Host address of the context array.
    std::uintptr_t array = 0;
    // One entry per context, with separate decoding and ring locks.
    std::unique_ptr<Slot[]> slots;
    std::size_t count = 0;

    std::optional<Context> context(std::uint32_t index) const {
        if (index < count && array != 0) {
            return Context{reinterpret_cast<volatile std::uint32_t*>(array + std::size_t{index} * 64)};
        }
        return std::nullopt;
    }
    void enable(std::uint32_t index) const;
    void disable(std::uint32_t index) const;
    void advance_read(std::uint32_t index, std::uint32_t blocks) const;
    void pump(std::vector<std::uint32_t>& busy) const;
};

// Written only when the context arrays are allocated or released.
std::shared_mutex XMA_LOCK;
Xma XMA;

std::string words_debug(const ContextWords& words) {
    std::string out = "[";
    for (int i = 0; i < 10; ++i) {
        if (i) {
            out += ", ";
        }
        out += rust::debug_str(std::format("{:08x}", words.w[i]));
    }
    return out + "]";
}

#ifdef LARP_DIAGNOSTICS
// `LARP_XMA_DUMP=<dir>`: saves the context words (`<n>-<index>.ctx`) and input
// buffer 0 (`.xma`) of the first 32 voices enabled, to test the decoder on a
// title's streams outside the title.
void dump_input(std::uint32_t index, const ContextWords& context) {
    static std::atomic<std::uint32_t> COUNT{0};
    auto dir = util::env_os("LARP_XMA_DUMP");
    if (!dir) {
        return;
    }
    std::uint32_t n = COUNT.fetch_add(1, std::memory_order_relaxed);
    if (n >= 32) {
        return;
    }
    std::filesystem::path base(*dir);
    std::vector<std::uint8_t> words;
    for (std::size_t w = 0; w < 16; ++w) {
        std::uint32_t v = context.get(w);
        for (int b = 0; b < 4; ++b) {
            words.push_back(static_cast<std::uint8_t>(v >> (8 * b)));
        }
    }
    auto input = heap_bytes(context.get(5) & ~0x7ffu, std::size_t{context.field(0, 0, 12)} * xma::PACKET_BYTES);
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    auto name = std::format("{:02}-{}", n, index);
    auto write = [&](const std::string& ext, const std::uint8_t* p, std::size_t len) {
        std::FILE* f = nullptr;
        if (_wfopen_s(&f, (base / rust::to_utf16(name + ext)).c_str(), L"wb") == 0 && f) {
            if (len) {
                std::fwrite(p, 1, len, f);
            }
            std::fclose(f);
        }
    };
    write(".ctx", words.data(), words.size());
    write(".xma", input ? input->data() : nullptr, input ? input->size() : 0);
}
#endif

void Xma::enable(std::uint32_t index) const {
    auto context_opt = context(index);
    if (!context_opt) {
        return;
    }
    Context ctx = *context_opt;
    Slot& slot = slots[index];
    std::unique_lock voice_guard(slot.voice_lock);
    ContextWords words;
    {
        std::lock_guard ring_guard(slot.ring_lock);
        ctx.set_field(2, 26, 6, 0);
        slot.ring = Taken{};
        words = ctx.snapshot();
    }
    log::debug(TARGET, {log::field("index", index), log::debug_field("words", words_debug(words))},
               "XMA voice enabled");
#ifdef LARP_DIAGNOSTICS
    dump_input(index, words);
#endif
    // Going on from the context before it, if that one kept its carry.
    auto decoder = resume_carry(words, words.channels(), words.rate());
    if (decoder) {
        log::debug(TARGET, {log::field("index", index)}, "XMA voice goes on from its overlap buffer");
    }
    Voice voice;
    voice.decoder = std::move(decoder);
    voice.skip = std::size_t{words.field(1, 24, 3)} * xma::SUBFRAME_SAMPLES;
    voice.ended = false;
    voice.trace.since = Clock::now();
    slot.voice = std::move(voice);
    voice_guard.unlock();
    wake_decoder();
}

void Xma::disable(std::uint32_t index) const {
    auto context_opt = context(index);
    if (!context_opt) {
        return;
    }
    Context ctx = *context_opt;
    Slot& slot = slots[index];
    std::optional<Voice> voice;
    Taken taken;
    ContextWords words;
    {
        std::lock_guard voice_guard(slot.voice_lock);
        std::lock_guard ring_guard(slot.ring_lock);
        voice = std::move(slot.voice);
        slot.voice.reset();
        taken = slot.ring;
        words = ctx.snapshot();
    }
    if (!voice) {
        return;
    }
    const Trace& t = voice->trace;
    std::string ended = t.ended_ms ? std::format("Some({})", *t.ended_ms) : "None";
    log::debug(TARGET,
               {log::field("index", index), log::field("ms", elapsed_ms(t.since)), log::field("produced", t.produced),
                log::field("taken", taken.blocks * SAMPLES_PER_BLOCK / words.channels()),
                log::field("takes", taken.takes), log::field("partial_takes", taken.partial_takes),
                log::field("frames", t.frames), log::field("bad_frames", t.bad_frames),
                log::field("peak", static_cast<int>(t.peak)), log::debug_field("input_ended_ms", ended),
                log::field("read_bit", words.field(2, 0, 26)),
                log::field("input_bits", static_cast<std::uint32_t>(words.field(0, 0, 12) * xma::PACKET_BYTES * 8))},
               "XMA voice disabled");
}

// Moves the title's read block on, which frees output space.
void Xma::advance_read(std::uint32_t index, std::uint32_t blocks) const {
    auto context_opt = context(index);
    if (!context_opt) {
        return;
    }
    Context ctx = *context_opt;
    // Only short context snapshots/updates share this lock. The decoder never
    // holds it over decoding or copying output samples.
    {
        std::lock_guard guard(slots[index].ring_lock);
        Taken& taken = slots[index].ring;
        std::uint32_t size = std::max(ctx.field(0, 22, 5), 1u);
        // The count is the title's: reduced first, so the sum stays small.
        std::uint32_t read = (ctx.field(9, 0, 5) + blocks % size) % size;
        ctx.set_field(9, 0, 5, read);
        if (blocks > 0) {
            ctx.set_field(1, 31, 1, 1);
        }
        taken.blocks += blocks;
        taken.takes += 1;
        taken.partial_takes += blocks < size ? 1u : 0u;
    }
    wake_decoder();
}

// Fill enabled contexts one block per round, releasing the voice's lock
// between blocks. Reuse the worker's list between passes.
void Xma::pump(std::vector<std::uint32_t>& busy) const {
    auto start = Clock::now();
    busy.clear();
    for (std::uint32_t i = 0; i < count; ++i) {
        busy.push_back(i);
    }
    std::uint32_t active = 0;
    bool first = true;
    while (!busy.empty()) {
        std::erase_if(busy, [&](std::uint32_t index) {
            auto context_opt = context(index);
            if (!context_opt) {
                return true;
            }
            Slot& slot = slots[index];
            std::lock_guard guard(slot.voice_lock);
            if (!slot.voice) {
                return true;
            }
            active += first ? 1 : 0;
            return !step(*context_opt, *slot.voice, slot.ring_lock);
        });
        first = false;
    }
    auto took = elapsed_ms(start);
    if (took >= 4) {
        log::debug(TARGET, {log::field("active", active), log::field("ms", took)}, "slow XMA decoding pass");
    }
}

#ifdef LARP_DIAGNOSTICS
// `LARP_VOICE_LOG=<ms>`: every `ms`, a line per enabled voice with the samples
// per channel decoded into its ring and taken from it by the title since it
// was enabled. A voice heard while these stand still would hold a lip sync
// clip that follows its play position.
void voice_log(const Xma& xma) {
    static std::mutex lock;
    static std::optional<Clock::time_point> last;
    auto ms = voice_log_ms();
    if (!ms) {
        return;
    }
    {
        std::lock_guard guard(lock);
        if (last && elapsed_ms(*last) < *ms) {
            return;
        }
        last = Clock::now();
    }
    for (std::size_t index = 0; index < xma.count; ++index) {
        auto context = xma.context(static_cast<std::uint32_t>(index));
        if (!context) {
            continue;
        }
        Slot& slot = xma.slots[index];
        std::lock_guard voice_guard(slot.voice_lock);
        if (!slot.voice) {
            continue;
        }
        Taken taken;
        ContextWords words;
        {
            std::lock_guard ring_guard(slot.ring_lock);
            taken = slot.ring;
            words = context->snapshot();
        }
        std::size_t taken_samples = taken.blocks * SAMPLES_PER_BLOCK / words.channels();
        log::info(TARGET,
                  {log::field("index", index), log::field("ms", elapsed_ms(slot.voice->trace.since)),
                   log::field("produced", slot.voice->trace.produced), log::field("taken", taken_samples),
                   log::field("read_bit", words.field(2, 0, 26)), log::field("ended", slot.voice->ended)},
                  "XMA voice position");
    }
}
#endif

// A thread's park token: `unpark` makes the next (or current) `park_timeout`
// return at once.
struct Parker {
    std::mutex lock;
    std::condition_variable cv;
    bool token = false;

    void unpark() {
        {
            std::lock_guard guard(lock);
            token = true;
        }
        cv.notify_one();
    }
    void park_timeout(std::chrono::milliseconds d) {
        std::unique_lock guard(lock);
        cv.wait_for(guard, d, [&] { return token; });
        token = false;
    }
};

// `trim().parse::<i32>()`.
std::optional<std::int32_t> parse_i32(std::string_view s) {
    s = rust::trim(s);
    bool neg = false;
    if (!s.empty() && (s[0] == '+' || s[0] == '-')) {
        neg = s[0] == '-';
        s.remove_prefix(1);
    }
    if (s.empty()) {
        return std::nullopt;
    }
    long long value = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        value = value * 10 + (c - '0');
        if (value > 2147483648LL) {
            return std::nullopt;
        }
    }
    value = neg ? -value : value;
    if (value < INT32_MIN || value > INT32_MAX) {
        return std::nullopt;
    }
    return static_cast<std::int32_t>(value);
}

// Starts the decoding thread on the first enabled voice, and has it fill rings
// now: a voice just enabled or read from. The thread runs at
// `LARP_XMA_PRIORITY=<-2..2>` (not given: above normal). The GPU's helper and
// submission threads run above normal too (`LARP_HELPER_PRIORITY=1`), and on a
// CPU of 8 cores their ten-odd threads starved the decoder: a voice's output
// ring ran dry under a submission's load and the audio lagged and stuttered
// (#1970). At the helpers' level it takes its turn again; a user of many cores
// who rather keeps the decoder out of the way of everything sets 0.
void wake_decoder() {
    static Parker* parker = [] {
        auto* p = new Parker();
        int priority = 1;
        if (auto v = rust::env_var("LARP_XMA_PRIORITY")) {
            if (auto n = parse_i32(*v)) {
                priority = std::clamp(*n, -2, 2);
            }
        }
        log::info(TARGET, {log::field("priority", priority)}, "XMA decoder: thread (LARP_XMA_PRIORITY)");
        std::thread([p, priority] {
            if (priority != 0) {
                SetThreadPriority(GetCurrentThread(), priority);
            }
            SetThreadDescription(GetCurrentThread(), L"larp XMA decoder");
            std::vector<std::uint32_t> busy;
            for (;;) {
                {
                    std::shared_lock guard(XMA_LOCK);
#ifdef LARP_DIAGNOSTICS
                    voice_log(XMA);
#endif
                    XMA.pump(busy);
                }
                // A 256-byte output block lasts 2.7 ms at 48 kHz mono.
                p->park_timeout(std::chrono::milliseconds(2));
            }
        }).detach();
        return p;
    }();
    parker->unpark();
}

// Runs an XMA command; false for one this does not know.
template <class Word>
bool xma_command(std::uint32_t command, Word&& word) {
    std::shared_lock guard(XMA_LOCK);
    const Xma& xma = XMA;
    switch (command) {
    case ENABLE_XMA:
        xma.enable(word(0).value_or(UINT32_MAX));
        break;
    case DISABLE_XMA:
        xma.disable(word(0).value_or(UINT32_MAX));
        break;
    case ENABLE_XMAS:
    case DISABLE_XMAS:
        for (std::uint32_t i = 0; i < xma.count; ++i) {
            if ((word(i / 32).value_or(0) & (1u << (i % 32))) != 0) {
                if (command == ENABLE_XMAS) {
                    xma.enable(i);
                } else {
                    xma.disable(i);
                }
            }
        }
        break;
    case ADVANCE_XMA_READ:
        xma.advance_read(word(0).value_or(UINT32_MAX), word(1).value_or(0));
        break;
    default:
        return false;
    }
    return true;
}

// --- The audio coprocessor ---

constexpr std::uint32_t LOAD_FLOWGRAPH = 1;
constexpr std::uint32_t REGISTER_MESSAGES = 2;
constexpr std::uint32_t UNREGISTER_MESSAGES = 3;

constexpr std::uint32_t FLOWGRAPH_COMPLETED = 0x02;
constexpr std::uint32_t COMMAND_COMPLETED = 0x10;
constexpr std::uint32_t DISCONNECTED = 0x80;

// Audio frames of 128 samples at 48 kHz.
constexpr std::uint64_t FRAMES_PER_SECOND = 375;

struct State {
    bool connected = false;
    // Message kinds the title registered for.
    std::uint32_t mask = 0;
    std::deque<Message> messages;
    // Queue size given to `connect`.
    std::size_t capacity = 0;
    // Messages lost to a full queue since the last one queued.
    std::uint32_t dropped = 0;
    Clock::time_point since = Clock::now();

    std::uint64_t usec() const {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - since).count());
    }
    std::uint32_t frame() const { return static_cast<std::uint32_t>(usec() * FRAMES_PER_SECOND / 1000000); }

    // Queues a registered message; a full queue drops it and counts it in the
    // next one that fits.
    void post(std::uint32_t kind, const std::uint8_t* data, std::size_t len) {
        if ((mask & kind) == 0) {
            return;
        }
        if (messages.size() >= capacity) {
            dropped = dropped == UINT32_MAX ? UINT32_MAX : dropped + 1;
            log::debug(TARGET, {log::field("kind", kind), log::field("dropped", dropped)},
                       "coprocessor message dropped");
            return;
        }
        Message message{};
        message.kind = kind;
        message.dropped = std::exchange(dropped, 0u);
        message.usec = static_cast<std::uint32_t>(usec());
        if (len) {
            std::memcpy(message.data, data, len);
        }
        messages.push_back(message);
    }
};

} // namespace

// The interface object: its method table, then our state.
struct Acp {
    const AcpMethods* vtable;
    std::mutex lock;
    State state;
};

namespace {

// Past the methods we know: a newer title's.
template <std::size_t SLOT>
HRESULT beyond(Acp*) {
    log::warn(TARGET, {log::debug_field("slot", std::format("{:#x}", SLOT))},
              "audio coprocessor method not implemented");
    return E_NOTIMPL;
}

struct Locked {
    std::unique_lock<std::mutex> guard;
    State* state;
    State* operator->() { return state; }
};

Locked state_of(Acp* self) { return Locked{std::unique_lock(self->lock), &self->state}; }

HRESULT connect(Acp* self, std::uint32_t commands, std::uint32_t messages) {
    if (commands == 0) {
        return E_INVALIDARG;
    }
    auto state = state_of(self);
    state->connected = true;
    state->capacity = messages;
    return S_OK;
}

HRESULT disconnect(Acp* self) {
    auto state = state_of(self);
    if (!state->connected) {
        return E_FAIL;
    }
    state->post(DISCONNECTED, nullptr, 0);
    state->connected = false;
    return S_OK;
}

// Done at once: message registrations take effect, a flowgraph completes
// unprocessed, a command with an id is acknowledged, and its notification word
// is set.
HRESULT submit(Acp* self, std::uint32_t command, std::uint64_t id, std::uint32_t /*frame*/, const void* data,
               std::uint32_t notification) {
    static std::mutex seen_lock;
    static std::uint64_t seen = 0;
    if (command < 64) {
        bool first = false;
        {
            std::lock_guard guard(seen_lock);
            if ((seen & (std::uint64_t{1} << command)) == 0) {
                seen |= std::uint64_t{1} << command;
                first = true;
            }
        }
        if (first) {
            log::info(TARGET, {log::field("command", command)}, "first coprocessor command of this kind");
        }
    }
    auto state = state_of(self);
    auto word = [&](std::size_t at) -> std::optional<std::uint32_t> {
        if (data == nullptr) {
            return std::nullopt;
        }
        std::uint32_t v;
        std::memcpy(&v, static_cast<const std::uint8_t*>(data) + at * 4, 4);
        return v;
    };
    switch (command) {
    case REGISTER_MESSAGES:
        state->mask |= word(0).value_or(0);
        break;
    case UNREGISTER_MESSAGES:
        state->mask &= ~word(0).value_or(0);
        break;
    case LOAD_FLOWGRAPH: {
        std::uint32_t flowgraph = word(1).value_or(0);
        std::uint8_t bytes[4];
        std::memcpy(bytes, &flowgraph, 4);
        state->post(FLOWGRAPH_COMPLETED, bytes, 4);
        break;
    }
    default:
        // shortcut: context updates and the other SHAPE units' commands are
        // acknowledged but not carried out; add them when a title sends them
        // (each kind is logged once above).
        xma_command(command, word);
        break;
    }
    if (id != 0) {
        std::uint8_t done[16] = {};
        std::memcpy(done, &command, 4);
        std::memcpy(done + 4, &id, 8);
        std::uint32_t frame = state->frame();
        std::memcpy(done + 12, &frame, 4);
        state->post(COMMAND_COMPLETED, done, 16);
    }
    if (notification != 0) {
        if (std::uint8_t* word_ptr = heap_unmap(notification)) {
            // A u32 in a heap block, which the title reads as volatile.
            *reinterpret_cast<volatile std::uint32_t*>(word_ptr) = 1;
        }
    }
    return S_OK;
}

bool pop_message(Acp* self, Message* out) {
    auto state = state_of(self);
    if (state->messages.empty()) {
        return false;
    }
    Message message = state->messages.front();
    state->messages.pop_front();
    if (out != nullptr) {
        std::memcpy(out, &message, sizeof(Message));
    }
    return true;
}

std::uint32_t message_count(Acp* self) { return static_cast<std::uint32_t>(state_of(self)->messages.size()); }

void release(Acp* self) { delete self; }

const AcpMethods ACP_METHODS = {
    connect,
    disconnect,
    submit,
    pop_message,
    message_count,
    release,
    {beyond<0x30>, beyond<0x38>, beyond<0x40>, beyond<0x48>, beyond<0x50>, beyond<0x58>, beyond<0x60>, beyond<0x68>},
};

} // namespace

HRESULT ApuCreateHeap(std::uint32_t cached, std::uint32_t non_cached) {
    constexpr HRESULT ALREADY_ALLOCATED = static_cast<HRESULT>(0x8ACA0001u);
    if (cached == 0) {
        return E_INVALIDARG;
    }
    std::lock_guard guard(HEAP_LOCK);
    if (HEAP.created) {
        return ALREADY_ALLOCATED;
    }
    HEAP.created = true;
    HEAP.sizes[0] = cached;
    HEAP.sizes[1] = non_cached;
    HEAP.free.insert_or_assign(APU_BASE, UINT32_MAX);
    return S_OK;
}

void* ApuMapApuAddress(std::uint32_t apu) { return heap_unmap(apu); }

HRESULT ApuAlloc(void** out, std::uint32_t* apu, std::uint32_t size, std::uint32_t align, std::uint32_t flags) {
    if (out == nullptr || size == 0 || align < 4 || (align & (align - 1)) != 0) {
        return E_INVALIDARG;
    }
    constexpr std::uint32_t NON_CACHED = 2;
    auto block = heap_alloc(size, align, (flags & NON_CACHED) != 0);
    if (!block) {
        block.error().report();
        return E_OUTOFMEMORY;
    }
    *out = block->first;
    if (apu != nullptr) {
        *apu = block->second;
    }
    return S_OK;
}

// What the title allocated from that heap; free is what is left of the size it
// created the heap with (nothing for a heap made by the first allocation),
// lost what blocks were rounded up by.
// shortcut: blocks are separate host allocations, so the free space is one
// block, as large as all of it.
HRESULT ApuHeapGetState(ApuHeapState* state, std::uint32_t flags) {
    constexpr HRESULT NOT_ALLOCATED = static_cast<HRESULT>(0x8ACA0002u);
    bool non_cached;
    switch (flags) {
    case 1:
        non_cached = false;
        break;
    case 2:
        non_cached = true;
        break;
    default:
        return E_INVALIDARG;
    }
    if (state == nullptr) {
        return E_INVALIDARG;
    }
    std::lock_guard guard(HEAP_LOCK);
    if (!HEAP.created) {
        return NOT_ALLOCATED;
    }
    ApuHeapState s;
    std::uint64_t used = 0;
    auto sat = [](std::uint32_t a, std::uint32_t b) { return a > UINT32_MAX - b ? UINT32_MAX : a + b; };
    for (const auto& [host, block] : HEAP.blocks) {
        (void)host;
        if (block.non_cached != non_cached) {
            continue;
        }
        s.allocations += 1;
        s.bytes_allocated = sat(s.bytes_allocated, static_cast<std::uint32_t>(block.size));
        s.bytes_lost = sat(s.bytes_lost, static_cast<std::uint32_t>(block.layout_size - block.size));
        used += block.layout_size;
    }
    std::uint64_t total = HEAP.sizes[non_cached ? 1 : 0];
    s.bytes_free = static_cast<std::uint32_t>(total > used ? total - used : 0);
    s.largest_free_block = s.bytes_free;
    *state = s;
    return S_OK;
}

void ApuFree(void* ptr) { heap_free(ptr); }

std::uint32_t ApuMapVirtualAddress(const void* ptr) { return heap_map(reinterpret_cast<std::uintptr_t>(ptr)); }

bool ApuIsVirtualAddressValid(const void* ptr, std::uint32_t align) {
    std::uint32_t apu = heap_map(reinterpret_cast<std::uintptr_t>(ptr));
    return apu != 0 && (align == 0 || apu % align == 0);
}

HRESULT AcpHalAllocateShapeContexts(ShapeContexts* contexts) {
    if (contexts == nullptr) {
        return E_INVALIDARG;
    }
    std::unique_lock allocated(CONTEXTS_LOCK);
    if (CONTEXTS) {
        return E_FAIL;
    }
    std::uint32_t counts[6];
    std::memcpy(counts, contexts->counts, sizeof(counts));
    void* arrays[6] = {};
    std::uint32_t addresses[6] = {};
    for (int i = 0; i < 6; ++i) {
        if (counts[i] == 0) {
            continue;
        }
        auto block = heap_alloc(std::size_t{counts[i]} * CONTEXT_BYTES[i], 256, false);
        if (!block) {
            for (void* p : arrays) {
                heap_free(p);
            }
            allocated.unlock();
            block.error().report();
            return E_OUTOFMEMORY;
        }
        arrays[i] = block->first;
        addresses[i] = block->second;
    }
    std::memcpy(contexts->arrays, arrays, sizeof(arrays));
    std::memcpy(contexts->apu, addresses, sizeof(addresses));
    std::array<std::uintptr_t, 6> kept;
    for (int i = 0; i < 6; ++i) {
        kept[i] = reinterpret_cast<std::uintptr_t>(arrays[i]);
    }
    CONTEXTS = kept;
    std::unique_lock xma_guard(XMA_LOCK);
    XMA.array = reinterpret_cast<std::uintptr_t>(arrays[4]);
    XMA.count = counts[4];
    XMA.slots = std::make_unique<Slot[]>(counts[4]);
    return S_OK;
}

HRESULT AcpHalReleaseShapeContexts() {
    std::unique_lock guard(CONTEXTS_LOCK);
    if (!CONTEXTS) {
        return E_FAIL;
    }
    auto arrays = *CONTEXTS;
    CONTEXTS.reset();
    guard.unlock();
    {
        std::unique_lock xma_guard(XMA_LOCK);
        XMA = Xma{};
    }
    {
        std::lock_guard carries(CARRIES_LOCK);
        CARRIES.kept.clear();
    }
    for (std::uintptr_t p : arrays) {
        heap_free(reinterpret_cast<void*>(p));
    }
    return S_OK;
}

HRESULT AcpHalCreate(Acp** out) {
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    auto* acp = new Acp{};
    acp->vtable = &ACP_METHODS;
    *out = acp;
    return S_OK;
}

#ifdef LARP_DIAGNOSTICS
void timing_probe() {
    if (!log::enabled(log::Level::Trace, TARGET)) {
        return;
    }
    std::thread([] {
        SetThreadDescription(GetCurrentThread(), L"larp timing probe");
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            auto at = Clock::now();
            Sleep(1);
            float ms = std::chrono::duration<float>(Clock::now() - at).count() * 1000.0f;
            log::trace(TARGET, {log::field("ms", ms)}, "Sleep(1): took");
        }
    }).detach();
}

std::optional<std::uint64_t> voice_log_ms() {
    static const std::optional<std::uint64_t> MS = []() -> std::optional<std::uint64_t> {
        auto v = rust::env_var("LARP_VOICE_LOG");
        if (!v) {
            return std::nullopt;
        }
        auto n = rust::parse_usize(*v);
        if (!n || *n == 0) {
            return std::nullopt;
        }
        return *n;
    }();
    return MS;
}
#endif

HleModule module() {
    return HleModule{
        "audio",
        {"acphal.dll"},
        {
            LARP_HLE_EXPORT(AcpHalAllocateShapeContexts),
            LARP_HLE_EXPORT(AcpHalReleaseShapeContexts),
            LARP_HLE_EXPORT(AcpHalCreate),
            LARP_HLE_EXPORT(ApuAlloc),
            LARP_HLE_EXPORT(ApuCreateHeap),
            LARP_HLE_EXPORT(ApuFree),
            LARP_HLE_EXPORT(ApuHeapGetState),
            LARP_HLE_EXPORT(ApuIsVirtualAddressValid),
            LARP_HLE_EXPORT(ApuMapApuAddress),
            LARP_HLE_EXPORT(ApuMapVirtualAddress),
        },
    };
}

} // namespace larp::hle::audio
