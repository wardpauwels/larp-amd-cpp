// XTaskQueue and XAsync: the runtime's callback queues and async-call blocks,
// served as the task-queue provider's object from `QueryApiImpl`.
//
// As documented for the public API: a queue has a work port and a completion
// port, each dispatched manually (the title calls dispatch), on a thread pool,
// serialised on one thread, or immediately on the submitting thread. A null
// queue handle means the process queue. An async block's system area holds its
// status and result size, so both stay readable after our state for the call
// is gone.
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <vector>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xasync {

// The task-queue provider; it is also the interface id titles ask for.
extern const xgameruntime::Guid PROVIDER;


inline constexpr std::uint32_t WORK = 0;
inline constexpr std::uint32_t COMPLETION = 1;

// A queue handle is a pointer to this.
struct Queue;
struct AsyncBlock;
struct ProviderData {
    AsyncBlock* block;
    std::size_t buffer_size;
    void* buffer;
    void* context;
};

using Callback = void (*)(void*, bool);
using MonitorCallback = void (*)(void*, const Queue*, std::uint32_t);
using TerminatedCallback = void (*)(void*);
using CompletionRoutine = void (*)(AsyncBlock*);
using Provider = HRESULT (*)(std::uint32_t, const ProviderData*);
using Work = HRESULT (*)(AsyncBlock*);

// An async block: what the title fills in, then the system area.
struct AsyncBlock {
    const Queue* queue;
    void* context;
    CompletionRoutine callback;
    // Ours: [unused, status, result size, unused].
    std::size_t internal[4];
};

HRESULT XTaskQueueCreate(std::uint32_t work, std::uint32_t completion, const Queue** out);
// A port handle points at the port, which its queue keeps alive.
HRESULT XTaskQueueGetPort(const Queue* handle, std::uint32_t port, const void** out);
HRESULT XTaskQueueCreateComposite(const void* work, const void* completion, const Queue** out);
HRESULT XTaskQueueDuplicateHandle(const Queue* handle, const Queue** out);
void XTaskQueueCloseHandle(const Queue* handle);
// Runs one queued callback of a manual port; false if none came in time, or
// none can come: the queue was terminated (which ends a wait under way, as a
// dispatcher thread's loop expects).
bool XTaskQueueDispatch(const Queue* handle, std::uint32_t port, std::uint32_t timeout_ms);
HRESULT XTaskQueueSubmitDelayedCallback(const Queue* handle, std::uint32_t port, std::uint32_t delay_ms,
                                        void* context, Callback callback);
// Cancels what is still queued (callbacks see `canceled`), refuses new work,
// then calls `callback`.
HRESULT XTaskQueueTerminate(const Queue* handle, bool wait, void* context, TerminatedCallback callback);
HRESULT XTaskQueueRegisterMonitor(const Queue* handle, void* context, MonitorCallback callback, std::uint64_t* token);
void XTaskQueueUnregisterMonitor(const Queue* handle, std::uint64_t token);
// A new handle to the process queue, if there is one.
bool XTaskQueueGetCurrentProcessTaskQueue(const Queue** out);
void XTaskQueueSetCurrentProcessTaskQueue(const Queue* handle);

HRESULT XAsyncBegin(AsyncBlock* block, void* context, const void* identity, const std::uint8_t* identity_name,
                    Provider provider);
// Queues the provider's `DoWork` on the block's work port.
HRESULT XAsyncSchedule(AsyncBlock* block, std::uint32_t delay_ms);
// Records the result (the first one wins), wakes waiters and queues the
// completion routine on the block's completion port.
void XAsyncComplete(AsyncBlock* block, HRESULT result, std::size_t required_size);
HRESULT XAsyncGetStatus(AsyncBlock* block, bool wait);
HRESULT XAsyncGetResultSize(AsyncBlock* block, std::size_t* out);
// Asks the provider to cancel; the call fails with `E_ABORT` unless the
// provider completed it first.
void XAsyncCancel(AsyncBlock* block);
// Has the provider write the result into `buffer`, then ends the call.
HRESULT XAsyncGetResult(AsyncBlock* block, const void* identity, std::size_t buffer_size, void* buffer,
                        std::size_t* used);
// Runs `work` on the block's work port as an async call of its own; its return
// value is the call's result.
HRESULT XAsyncRun(AsyncBlock* block, Work work);

// The result of a call that has no data of its own: bytes, or the error.
using Outcome = std::expected<std::vector<std::uint8_t>, HRESULT>;

// Starts a call on `block` that is already over: it completes with `hr` and no
// result data, through the block's completion port as usual.
HRESULT finished(AsyncBlock* block, const void* identity, HRESULT hr);
// Like `finished`, with the bytes `XAsyncGetResult` hands out for `identity`
// (an error has none).
HRESULT finished_with(AsyncBlock* block, const void* identity, Outcome result);
// Like `finished_with`, but the result comes from `work`, run on a thread of
// ours; the call stays pending until it returns (a dialog, say).
HRESULT pending_with(AsyncBlock* block, const void* identity, std::function<Outcome()> work);

// The result of a call begun with `finished_with` for `identity`, as a `T`
// written through `out`.
template <class T>
HRESULT result(AsyncBlock* block, const void* identity, T* out) {
    return XAsyncGetResult(block, identity, sizeof(T), out, nullptr);
}

// The bytes of a value, for `finished_with`.
template <class T>
std::vector<std::uint8_t> bytes(const T& value) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&value);
    return std::vector<std::uint8_t>(p, p + sizeof(T));
}

extern const xgameruntime::Object OBJECT;
// Its interface id is the provider's.
extern const std::span<const xgameruntime::Interface> INTERFACES;

} // namespace larp::hle::xasync
