#include "larp/hle/modules/xasync.hpp"

namespace larp::hle::xasync {

using xgameruntime::Guid;
using xgameruntime::Interface;
using xgameruntime::Methods;
using xgameruntime::Object;

const Guid PROVIDER = {0x073b7dcb, 0x1fcf, 0x4030, {0x94, 0xbe, 0xe3, 0xc9, 0xeb, 0x62, 0x34, 0x28}};

// The object `QueryApiImpl` returns. Each method takes the object first, then
// the API's arguments; slot offsets as titles call them.

namespace {

using This = const Object*;

HRESULT m_get_status(This, AsyncBlock* b, std::uint8_t wait) { return XAsyncGetStatus(b, wait != 0); }
HRESULT m_get_result_size(This, AsyncBlock* b, std::size_t* out) { return XAsyncGetResultSize(b, out); }
void m_cancel(This, AsyncBlock* b) { XAsyncCancel(b); }
HRESULT m_run(This, AsyncBlock* b, Work work) { return XAsyncRun(b, work); }
HRESULT m_begin(This, AsyncBlock* b, void* context, const void* identity, const std::uint8_t* name, Provider provider) {
    return XAsyncBegin(b, context, identity, name, provider);
}
HRESULT m_schedule(This, AsyncBlock* b, std::uint32_t delay) { return XAsyncSchedule(b, delay); }
void m_complete(This, AsyncBlock* b, HRESULT hr, std::size_t size) { XAsyncComplete(b, hr, size); }
HRESULT m_get_result(This, AsyncBlock* b, const void* identity, std::size_t size, void* buffer, std::size_t* used) {
    return XAsyncGetResult(b, identity, size, buffer, used);
}
HRESULT m_create(This, std::uint32_t work, std::uint32_t completion, const Queue** out) {
    return XTaskQueueCreate(work, completion, out);
}
HRESULT m_create_composite(This, const void* work, const void* completion, const Queue** out) {
    return XTaskQueueCreateComposite(work, completion, out);
}
HRESULT m_get_port(This, const Queue* q, std::uint32_t port, const void** out) { return XTaskQueueGetPort(q, port, out); }
HRESULT m_duplicate(This, const Queue* q, const Queue** out) { return XTaskQueueDuplicateHandle(q, out); }
bool m_dispatch(This, const Queue* q, std::uint32_t port, std::uint32_t timeout) {
    return XTaskQueueDispatch(q, port, timeout);
}
void m_close(This, const Queue* q) { XTaskQueueCloseHandle(q); }
HRESULT m_submit(This, const Queue* q, std::uint32_t port, void* context, Callback callback) {
    return XTaskQueueSubmitDelayedCallback(q, port, 0, context, callback);
}
HRESULT m_submit_delayed(This, const Queue* q, std::uint32_t port, std::uint32_t delay, void* context, Callback callback) {
    return XTaskQueueSubmitDelayedCallback(q, port, delay, context, callback);
}
HRESULT m_terminate(This, const Queue* q, std::uint8_t wait, void* context, TerminatedCallback callback) {
    return XTaskQueueTerminate(q, wait != 0, context, callback);
}
HRESULT m_register_monitor(This, const Queue* q, void* context, MonitorCallback callback, std::uint64_t* token) {
    return XTaskQueueRegisterMonitor(q, context, callback, token);
}
void m_unregister_monitor(This, const Queue* q, std::uint64_t token) { XTaskQueueUnregisterMonitor(q, token); }
bool m_get_process_queue(This, const Queue** out) { return XTaskQueueGetCurrentProcessTaskQueue(out); }
void m_set_process_queue(This, const Queue* q) { XTaskQueueSetCurrentProcessTaskQueue(q); }
// The runtime's debug check that the caller is not a time-critical thread,
// which every runtime call in a title makes first.
void m_check_thread(This) {}

using xgameruntime::add_ref;
using xgameruntime::missing;
using xgameruntime::slot;

const Methods<31> VTABLE = {{
    slot(&missing<0>),          // 0x00 QueryInterface
    slot(&add_ref),             // 0x08 AddRef
    slot(&add_ref),             // 0x10 Release: the object is static
    slot(&m_get_status),        // 0x18
    slot(&m_get_result_size),   // 0x20
    slot(&m_cancel),            // 0x28
    slot(&m_run),               // 0x30
    slot(&m_begin),             // 0x38
    slot(&missing<8>),          // 0x40
    slot(&m_schedule),          // 0x48
    slot(&m_complete),          // 0x50
    slot(&m_get_result),        // 0x58
    slot(&m_create),            // 0x60
    slot(&m_create_composite),  // 0x68
    slot(&m_get_port),          // 0x70
    slot(&m_duplicate),         // 0x78
    slot(&m_dispatch),          // 0x80
    slot(&m_close),             // 0x88
    slot(&m_submit),            // 0x90
    slot(&m_submit_delayed),    // 0x98
    slot(&missing<20>),         // 0xa0 register a wait handle
    slot(&missing<21>),         // 0xa8 unregister it
    slot(&m_terminate),         // 0xb0
    slot(&m_register_monitor),  // 0xb8
    slot(&m_unregister_monitor),// 0xc0
    slot(&m_get_process_queue), // 0xc8
    slot(&m_set_process_queue), // 0xd0
    slot(&missing<27>),         // 0xd8 thread time-sensitivity
    slot(&missing<28>),         // 0xe0
    slot(&m_check_thread),      // 0xe8
    slot(&missing<30>),         // 0xf0
}};

} // namespace

const Object OBJECT{VTABLE.slots, "task queue"};

namespace {
const Interface INTERFACE_LIST[] = {{PROVIDER, PROVIDER, &OBJECT}};
}

const std::span<const Interface> INTERFACES(INTERFACE_LIST);

} // namespace larp::hle::xasync
