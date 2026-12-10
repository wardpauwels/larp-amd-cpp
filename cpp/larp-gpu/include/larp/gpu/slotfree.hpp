#pragma once

#include <windows.h>

#include <deque>
#include <mutex>
#include <set>
#include <vector>

namespace larp::gpu::slotfree {

inline constexpr UINT64 frames_before_stamp = 3;
inline constexpr std::size_t queue_limit = 65536;

class DeferredReturns {
public:
    explicit DeferredReturns(std::size_t limit = queue_limit) : limit_(limit) {}

    struct Ready {
        std::vector<UINT64> slots;
        UINT64 early = 0;
    };

    bool defer(UINT64 slot, UINT64 frame, void (*prepare)(UINT64) = nullptr);
    [[nodiscard]] bool held(UINT64 slot);
    [[nodiscard]] Ready advance(UINT64 frame, UINT64 started, UINT64 finished);
    void returning(UINT64 slot);

private:
    struct Waiting {
        UINT64 slot;
        UINT64 frame;
        UINT64 stamp = 0;
    };

    std::mutex mutex_;
    std::deque<Waiting> waiting_;
    std::set<UINT64> held_;
    const std::size_t limit_;
};

using Push = UINT64 (WINAPI*)(UINT64);
void placed(Push push);
void defer(UINT64 slot);
bool held(UINT64 slot);
void send();

} // namespace larp::gpu::slotfree
