#include <larp/gpu/slotfree.hpp>

#include <larp/gpu/frame.hpp>
#include <larp/gpu/host.hpp>
#include <larp/gpu/title_descriptor.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>

namespace larp::gpu::slotfree {
namespace {

DeferredReturns queue;
std::atomic<Push> callback{nullptr};
std::atomic_flag early_reported;

} // namespace

bool DeferredReturns::defer(UINT64 slot, UINT64 frame, void (*prepare)(UINT64)) {
    std::scoped_lock lock(mutex_);
    const auto [inserted, fresh] = held_.insert(slot);
    if (!fresh) return false;
    try {
        waiting_.push_back({slot, frame});
    } catch (...) {
        held_.erase(inserted);
        throw;
    }
    if (prepare) prepare(slot);
    return true;
}

bool DeferredReturns::held(UINT64 slot) {
    std::scoped_lock lock(mutex_);
    return held_.contains(slot);
}

DeferredReturns::Ready DeferredReturns::advance(UINT64 frame, UINT64 started, UINT64 finished) {
    Ready ready;
    std::scoped_lock lock(mutex_);
    for (auto& waiting : waiting_) {
        if (waiting.stamp != 0) continue;
        if (frame < waiting.frame || frame - waiting.frame < frames_before_stamp) break;
        waiting.stamp = (std::max)(UINT64{1}, started);
    }

    std::size_t count = 0;
    for (const auto& waiting : waiting_) {
        const bool reached = waiting.stamp != 0 && finished >= waiting.stamp;
        if (!reached && waiting_.size() - count <= limit_) break;
        if (!reached) ++ready.early;
        ++count;
    }
    ready.slots.reserve(count);
    while (count != 0) {
        ready.slots.push_back(waiting_.front().slot);
        waiting_.pop_front();
        --count;
    }
    return ready;
}

void DeferredReturns::returning(UINT64 slot) {
    std::scoped_lock lock(mutex_);
    held_.erase(slot);
}

void placed(Push push) {
    callback.store(push, std::memory_order_release);
}

void defer(UINT64 slot) {
    if (!slot) return;
    queue.defer(slot, frame::current(), descriptors::clear_shader_record);
    send();
}

bool held(UINT64 slot) { return queue.held(slot); }

void send() {
    const auto push = callback.load(std::memory_order_acquire);
    if (!push) return;
    const auto progress = host_submission_progress();
    auto ready = queue.advance(frame::current(), progress.started, progress.finished);
    if (ready.early != 0 && !early_reported.test_and_set(std::memory_order_relaxed)) {
        std::fputs("freed view slots: more than 65536 wait to go back to the title's pool; the oldest go back before "
                   "their lists have finished (said once)\n", stderr);
    }
    for (const auto slot : ready.slots) {
        queue.returning(slot);
        push(slot);
    }
}

} // namespace larp::gpu::slotfree
