#include "hooks.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <span>
#include <string>

#include "larp/core/logging.hpp"
#include "larp/game/hooks.hpp"
#include "larp/loader/loader.hpp"

namespace larp::app::hooks {
namespace {

namespace log = core::logging;
constexpr std::string_view target = "larp::hooks";

std::atomic<bool> audio_no_output{false};
std::atomic<std::size_t> slot_ensure{0};
std::atomic<std::size_t> range_enter{0}, range_leave{0}, range_lock{0};

std::uint64_t slot_ensuring(std::uint64_t owner, std::uint64_t size, std::uint64_t slot) {
    using Lock = void (*)(std::size_t);
    using Ensure = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t);
    auto enter = reinterpret_cast<Lock>(range_enter.load(std::memory_order_acquire));
    auto leave = reinterpret_cast<Lock>(range_leave.load(std::memory_order_acquire));
    auto lock = range_lock.load(std::memory_order_acquire);
    auto original = reinterpret_cast<Ensure>(slot_ensure.load(std::memory_order_acquire));
    // The title's recursive lock also covers the size check before allocation.
    enter(lock);
    auto result = original(owner, size, slot);
    leave(lock);
    return result;
}

void audio_output_mode(loader::callhook::Regs* regs) {
    const bool on = (regs->rdx & 0xFF) != 0;
    const bool was = audio_no_output.exchange(on, std::memory_order_relaxed);
    if (on && !was) {
        log::warn(target, "audio: the title found no audio output it could use and runs without sound "
                          "(it may stay silent until the playback device changes or the game restarts)");
    } else if (!on && was) {
        log::info(target, "audio: the title has an output again");
    }
}

std::string debug_bytes(std::span<const std::uint8_t> bytes) {
    std::string value = "[";
    for (auto byte : bytes) {
        if (value.size() != 1) {
            value += ", ";
        }
        value += std::format("{:02x}", byte);
    }
    value += ']';
    return value;
}

} // namespace

void constant_uploads(std::string_view hash, std::size_t base) {
    const auto* table = game::hooks::hooks(hash);
    if (!table || table->constant_alignments.empty()) {
        log::warn(target, "hook: none for this build (constant buffer uploads): tables' constant views are copied");
        return;
    }
    constexpr std::array<std::uint8_t, 6> stock{0x41, 0xB8, 0x10, 0, 0, 0};
    constexpr std::array<std::uint8_t, 6> aligned{0x41, 0xB8, 0, 1, 0, 0};
    std::size_t placed = 0;
    for (auto rva : table->constant_alignments) {
        if (auto result = loader::patch(base + rva, stock, aligned)) {
            ++placed;
        } else {
            log::warn(target, "hook: constant alignment at title+{:#x} not patched: {}", rva, result.error().message());
        }
    }
    log::debug(target, "hook: {} of {} constant buffer uploads allocate on 256 bytes of the transient pool "
                       "(bound in place)", placed, table->constant_alignments.size());
}

void audio_mix_unlock(std::string_view hash, std::size_t base) {
    const auto* table = game::hooks::hooks(hash);
    if (!table || !table->audio_mix_unlock) {
        log::warn(target, "hook: none for this build (audio mix lock): without a playback device the title's audio "
                          "stalls and it breaks");
        return;
    }
    const auto& patch = *table->audio_mix_unlock;
    const auto& function = patch.no_output;
    if (auto result = loader::callhook::hook_entry(base + function.rva, function.entry, audio_output_mode); !result) {
        log::warn(target, "hook: audio output mode not watched: {}", result.error().full());
    }

    // Verify the exact unlock epilogue before redirecting the early return to it.
    const std::span tail(reinterpret_cast<const std::uint8_t*>(base + patch.tail), patch.tail_bytes.size());
    if (!std::ranges::equal(tail, patch.tail_bytes)) {
        log::warn(target, "hook: audio mix lock not patched: the unlocking exit at title+{:#x} is {}, expected {}",
                  patch.tail, debug_bytes(tail), debug_bytes(patch.tail_bytes));
        return;
    }
    const auto code = patch.patched();
    if (!code) {
        log::warn(target, "hook: audio mix lock not patched: the unlocking exit is out of a jump's reach");
        return;
    }
    if (auto result = loader::patch(base + patch.rva, patch.bytes, *code)) {
        log::debug(target, "hook: the audio mix gives the stream lock back when it has no output stream");
    } else {
        log::warn(target, "hook: audio mix lock at title+{:#x} not patched: {}", patch.rva, result.error().message());
    }
}

void range_allocator(std::string_view hash, std::size_t base) {
    const auto* table = game::hooks::hooks(hash);
    if (!table || !table->range_allocator) {
        log::warn(target, "hook: none for this build (range allocator): its race can hang the title");
        return;
    }
    const auto& range = *table->range_allocator;
    range_enter.store(base + range.lock_fn, std::memory_order_release);
    range_leave.store(base + range.unlock_fn, std::memory_order_release);
    range_lock.store(base + range.lock, std::memory_order_release);
    const auto& function = range.slot_ensure;
    auto placed = loader::detour(base + function.rva, function.entry, function.rip_relative,
                                reinterpret_cast<std::size_t>(&slot_ensuring), slot_ensure);
    if (placed) {
        log::info(target, "hook: range allocator's slot_ensure at title+{:#x} runs under its lock", function.rva);
    } else {
        log::warn(target, "hook: range allocator's slot_ensure at title+{:#x} not placed: {}; its race can hang the title",
                  function.rva, placed.error().message());
    }
}

} // namespace larp::app::hooks
