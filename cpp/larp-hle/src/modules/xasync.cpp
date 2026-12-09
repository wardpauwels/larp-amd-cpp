#include "larp/hle/modules/xasync.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "larp/hle/arc.hpp"
#include "larp/hle/modules/placement.hpp"
#include "larp/tracy/tracy.hpp"

namespace larp::hle::xasync {

using xgameruntime::Guid;
using xgameruntime::Interface;
using xgameruntime::Methods;
using xgameruntime::Object;

const Guid PROVIDER = {0x073b7dcb, 0x1fcf, 0x4030, {0x94, 0xbe, 0xe3, 0xc9, 0xeb, 0x62, 0x34, 0x28}};

namespace {

constexpr std::uint32_t INFINITE_WAIT = UINT32_MAX;

enum class Mode : std::uint8_t { Manual, ThreadPool, Serialized, Immediate };

std::optional<Mode> mode_from_raw(std::uint32_t mode) {
    switch (mode) {
    case 0: return Mode::Manual;
    case 1: return Mode::ThreadPool;
    case 2: return Mode::Serialized;
    case 3: return Mode::Immediate;
    default: return std::nullopt;
    }
}

// A title callback and its context (addresses, so tasks can cross threads).
struct Task {
    std::uintptr_t context;
    std::uintptr_t callback;

    Task(void* ctx, Callback cb) : context(reinterpret_cast<std::uintptr_t>(ctx)), callback(reinterpret_cast<std::uintptr_t>(cb)) {}

    void run(bool canceled) const {
        auto cb = reinterpret_cast<Callback>(callback);
        cb(reinterpret_cast<void*>(context), canceled);
    }
};

} // namespace

} // namespace larp::hle::xasync

namespace larp::hle::xasync {

namespace {

struct Port;

// The thread pool behind thread-pool ports: idle workers are reused, and a
// new one starts whenever more tasks wait than workers idle, so a callback
// that blocks on another never starves it. Workers stay for reuse.
struct Pool {
    // Queued tasks and the number of idle workers.
    std::mutex lock;
    std::deque<Task> tasks;
    std::size_t idle = 0;
    std::condition_variable ready;

    void submit(Task task) {
        std::unique_lock guard(lock);
        tasks.push_back(task);
        if (tasks.size() > idle) {
            std::thread([this] {
                tracy::thread_name("xasync: worker");
                placement::title_thread();
                work();
            }).detach();
        } else {
            ready.notify_one();
        }
    }

    void work() {
        std::unique_lock guard(lock);
        for (;;) {
            while (tasks.empty()) {
                idle += 1;
                ready.wait(guard);
                idle -= 1;
            }
            Task task = tasks.front();
            tasks.pop_front();
            guard.unlock();
            task.run(false);
            guard.lock();
        }
    }
};

Pool& pool() {
    static Pool* POOL = new Pool();
    return *POOL;
}

struct Port : Counted {
    Mode mode;
    std::mutex tasks_lock;
    std::deque<Task> tasks;
    std::condition_variable ready;

    explicit Port(Mode m) : mode(m) {}

    static Arc<Port> make_port(Mode mode) {
        Arc<Port> port = Arc<Port>::make(mode);
        if (mode == Mode::Serialized) {
            // The worker ends once it holds the last reference (every queue
            // using the port is closed) and nothing is left to run.
            Arc<Port> worker = port;
            std::thread([worker]() mutable {
                tracy::thread_name("xasync: serialized port");
                placement::title_thread();
                for (;;) {
                    auto task = worker->take(1000, [] { return false; });
                    if (task) {
                        task->run(false);
                    } else if (worker->strong_count() == 1) {
                        break;
                    }
                }
            }).detach();
        }
        return port;
    }

    bool submit(Task task, const std::atomic<bool>& terminated) {
        switch (mode) {
        case Mode::Immediate:
            if (terminated.load(std::memory_order_acquire)) {
                return false;
            }
            task.run(false);
            return true;
        case Mode::ThreadPool:
            if (terminated.load(std::memory_order_acquire)) {
                return false;
            }
            pool().submit(task);
            return true;
        case Mode::Manual:
        case Mode::Serialized: {
            std::unique_lock guard(tasks_lock);
            if (terminated.load(std::memory_order_acquire)) {
                return false;
            }
            tasks.push_back(task);
            guard.unlock();
            ready.notify_one();
            return true;
        }
        }
        return false;
    }

    // The next queued task, waiting up to `timeout_ms`, or until `ended`
    // (checked whenever the port is woken) says no task will come.
    template <class Ended>
    std::optional<Task> take(std::uint32_t timeout_ms, Ended ended) {
        std::unique_lock guard(tasks_lock);
        auto stop = [&] { return !tasks.empty() || ended(); };
        if (timeout_ms == INFINITE_WAIT) {
            ready.wait(guard, stop);
        } else {
            ready.wait_for(guard, std::chrono::milliseconds(timeout_ms), stop);
        }
        if (tasks.empty()) {
            return std::nullopt;
        }
        Task task = tasks.front();
        tasks.pop_front();
        return task;
    }
};

} // namespace

// A queue handle is `Arc::into_raw` of this; duplicating and closing a handle
// add and drop a reference.
struct Queue : Counted {
    Arc<Port> ports[2];
    std::mutex monitors_lock;
    struct Monitor {
        std::uint64_t id;
        std::uintptr_t context;
        std::uintptr_t callback;
    };
    std::vector<Monitor> monitors;
    std::atomic<bool> terminated{false};

    Queue(Arc<Port> work, Arc<Port> completion) {
        ports[0] = std::move(work);
        ports[1] = std::move(completion);
    }

    static Arc<Queue> make_queue(Arc<Port> work, Arc<Port> completion) {
        return Arc<Queue>::make(std::move(work), std::move(completion));
    }

    HRESULT submit(const Arc<Queue>& self, std::uint32_t port, std::uint32_t delay_ms, Task task) {
        if (port > COMPLETION) {
            return E_INVALIDARG;
        }
        if (terminated.load(std::memory_order_acquire)) {
            return E_ABORT;
        }
        if (delay_ms == 0) {
            if (!deliver(self, port, task)) {
                return E_ABORT;
            }
        } else {
            Arc<Queue> queue = self;
            std::thread([queue, port, delay_ms, task] {
                // (It delivers: the title's monitor callbacks, and an
                // immediate port's task.)
                placement::title_thread();
                std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
                if (!queue->deliver(queue, port, task)) {
                    task.run(true);
                }
            }).detach();
        }
        return S_OK;
    }

    // Delivers `task` unless the queue was terminated; returns `false` if
    // terminated.
    bool deliver(const Arc<Queue>& self, std::uint32_t port, Task task) {
        if (!ports[port]->submit(task, terminated)) {
            return false;
        }
        // Copied out: a monitor may unregister itself.
        std::vector<Monitor> copy;
        {
            std::lock_guard guard(monitors_lock);
            copy = monitors;
        }
        for (const Monitor& m : copy) {
            auto callback = reinterpret_cast<MonitorCallback>(m.callback);
            callback(reinterpret_cast<void*>(m.context), self.as_ptr(), port);
        }
        return true;
    }
};

namespace {

// The process queue: unset until first used (then a thread-pool queue), set
// and empty once the title clears it.
std::mutex PROCESS_QUEUE_LOCK;
bool PROCESS_QUEUE_SET = false;
Arc<Queue> PROCESS_QUEUE;

Arc<Queue> process_queue() {
    std::lock_guard guard(PROCESS_QUEUE_LOCK);
    if (!PROCESS_QUEUE_SET) {
        PROCESS_QUEUE_SET = true;
        PROCESS_QUEUE = Queue::make_queue(Port::make_port(Mode::ThreadPool), Port::make_port(Mode::ThreadPool));
    }
    return PROCESS_QUEUE;
}

// A new reference to the queue behind `handle` (null: the process queue).
Arc<Queue> queue_of(const Queue* handle) {
    if (handle == nullptr) {
        return process_queue();
    }
    // A handle we returned, which the title has not closed.
    Arc<Queue>::increment_strong_count(handle);
    return Arc<Queue>::from_raw(handle);
}

} // namespace

HRESULT XTaskQueueCreate(std::uint32_t work, std::uint32_t completion, const Queue** out) {
    auto w = mode_from_raw(work);
    auto c = mode_from_raw(completion);
    if (!w || !c) {
        return E_INVALIDARG;
    }
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    Arc<Queue> queue = Queue::make_queue(Port::make_port(*w), Port::make_port(*c));
    *out = queue.into_raw();
    return S_OK;
}

HRESULT XTaskQueueGetPort(const Queue* handle, std::uint32_t port, const void** out) {
    Arc<Queue> queue = queue_of(handle);
    if (!queue) {
        return E_INVALIDARG;
    }
    if (port > COMPLETION || out == nullptr) {
        return E_INVALIDARG;
    }
    *out = queue->ports[port].as_ptr();
    return S_OK;
}

HRESULT XTaskQueueCreateComposite(const void* work, const void* completion, const Queue** out) {
    if (work == nullptr || completion == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    auto port = [](const void* p) {
        // A port handle from `XTaskQueueGetPort`, whose queue is open.
        Arc<Port>::increment_strong_count(static_cast<const Port*>(p));
        return Arc<Port>::from_raw(static_cast<const Port*>(p));
    };
    Arc<Queue> queue = Queue::make_queue(port(work), port(completion));
    *out = queue.into_raw();
    return S_OK;
}

HRESULT XTaskQueueDuplicateHandle(const Queue* handle, const Queue** out) {
    Arc<Queue> queue = queue_of(handle);
    if (queue && out != nullptr) {
        *out = queue.into_raw();
        return S_OK;
    }
    return E_INVALIDARG;
}

void XTaskQueueCloseHandle(const Queue* handle) {
    if (handle != nullptr) {
        // A handle we returned; this drops its reference.
        Arc<Queue>::decrement_strong_count(handle);
    }
}

bool XTaskQueueDispatch(const Queue* handle, std::uint32_t port_index, std::uint32_t timeout_ms) {
    Arc<Queue> queue = queue_of(handle);
    if (!queue) {
        return false;
    }
    if (port_index > COMPLETION) {
        return false;
    }
    Port& port = *queue->ports[port_index];
    if (port.mode != Mode::Manual) {
        return false;
    }
    auto task = port.take(timeout_ms, [&] { return queue->terminated.load(std::memory_order_acquire); });
    if (task) {
        task->run(false);
        return true;
    }
    return false;
}

HRESULT XTaskQueueSubmitDelayedCallback(const Queue* handle, std::uint32_t port, std::uint32_t delay_ms,
                                        void* context, Callback callback) {
    Arc<Queue> queue = queue_of(handle);
    if (queue && callback != nullptr) {
        return queue->submit(queue, port, delay_ms, Task(context, callback));
    }
    return E_INVALIDARG;
}

HRESULT XTaskQueueTerminate(const Queue* handle, bool /*wait*/, void* context, TerminatedCallback callback) {
    Arc<Queue> queue = queue_of(handle);
    if (!queue) {
        return E_INVALIDARG;
    }
    queue->terminated.store(true, std::memory_order_release);
    for (Arc<Port>& port : queue->ports) {
        std::vector<Task> pending;
        {
            std::lock_guard guard(port->tasks_lock);
            pending.assign(port->tasks.begin(), port->tasks.end());
            port->tasks.clear();
        }
        // Dispatches waiting on this queue end: nothing more will come.
        // (Those of other queues on the port see theirs is open and wait on.)
        // After the lock above, so none misses both flag and wake.
        port->ready.notify_all();
        for (const Task& task : pending) {
            task.run(true);
        }
    }
    if (callback != nullptr) {
        callback(context);
    }
    return S_OK;
}

namespace {
std::atomic<std::uint64_t> NEXT_TOKEN{1};
}

HRESULT XTaskQueueRegisterMonitor(const Queue* handle, void* context, MonitorCallback callback, std::uint64_t* token) {
    Arc<Queue> queue = queue_of(handle);
    if (!queue || callback == nullptr) {
        return E_INVALIDARG;
    }
    if (token == nullptr) {
        return E_INVALIDARG;
    }
    std::uint64_t id = NEXT_TOKEN.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard guard(queue->monitors_lock);
        queue->monitors.push_back({id, reinterpret_cast<std::uintptr_t>(context), reinterpret_cast<std::uintptr_t>(callback)});
    }
    *token = id;
    return S_OK;
}

void XTaskQueueUnregisterMonitor(const Queue* handle, std::uint64_t token) {
    Arc<Queue> queue = queue_of(handle);
    if (queue) {
        std::lock_guard guard(queue->monitors_lock);
        std::erase_if(queue->monitors, [&](const Queue::Monitor& m) { return m.id == token; });
    }
}

bool XTaskQueueGetCurrentProcessTaskQueue(const Queue** out) {
    Arc<Queue> found = process_queue();
    bool some = static_cast<bool>(found);
    if (out != nullptr) {
        *out = found ? Arc<Queue>(found).into_raw() : nullptr;
    }
    return some;
}

void XTaskQueueSetCurrentProcessTaskQueue(const Queue* handle) {
    Arc<Queue> next;
    if (handle != nullptr) {
        next = queue_of(handle);
    }
    std::lock_guard guard(PROCESS_QUEUE_LOCK);
    PROCESS_QUEUE_SET = true;
    PROCESS_QUEUE = std::move(next);
}

namespace {

constexpr std::uint32_t OP_BEGIN = 0;
constexpr std::uint32_t OP_DO_WORK = 1;
constexpr std::uint32_t OP_GET_RESULT = 2;
constexpr std::uint32_t OP_CANCEL = 3;
constexpr std::uint32_t OP_CLEANUP = 4;

// One call in flight, until its result is taken or it fails.
struct Call {
    Provider provider_fn;
    std::uintptr_t context;
    std::uintptr_t identity;
    std::mutex done_lock;
    bool done = false;
    std::condition_variable finished;

    HRESULT provider(std::uint32_t op, AsyncBlock* block, std::size_t size, void* buffer) const {
        ProviderData data{block, size, buffer, reinterpret_cast<void*>(context)};
        return provider_fn(op, &data);
    }
};

// Calls by block address.
std::mutex CALLS_LOCK;
std::unordered_map<std::uintptr_t, std::shared_ptr<Call>> CALLS;

std::shared_ptr<Call> call_of(AsyncBlock* block) {
    std::lock_guard guard(CALLS_LOCK);
    auto it = CALLS.find(reinterpret_cast<std::uintptr_t>(block));
    return it == CALLS.end() ? nullptr : it->second;
}

// The block's status and result-size words.
struct Words {
    std::atomic_ref<std::size_t> status;
    std::atomic_ref<std::size_t> size;
};

Words words(AsyncBlock* block) { return Words{std::atomic_ref<std::size_t>(block->internal[1]), std::atomic_ref<std::size_t>(block->internal[2])}; }

HRESULT status_of(AsyncBlock* block) {
    return static_cast<HRESULT>(static_cast<std::uint32_t>(words(block).status.load(std::memory_order_acquire)));
}

void release_call(AsyncBlock* block) {
    // Unlocked before the provider runs: it may call back into us.
    std::shared_ptr<Call> removed;
    {
        std::lock_guard guard(CALLS_LOCK);
        auto it = CALLS.find(reinterpret_cast<std::uintptr_t>(block));
        if (it != CALLS.end()) {
            removed = std::move(it->second);
            CALLS.erase(it);
        }
    }
    if (removed) {
        removed->provider(OP_CLEANUP, block, 0, nullptr);
    }
}

void complete_routine(void* raw, bool /*canceled*/) {
    auto* block = static_cast<AsyncBlock*>(raw);
    if (CompletionRoutine routine = block->callback) {
        routine(block);
    }
}

void complete_call(const std::shared_ptr<Call>& call, AsyncBlock* block, HRESULT result, std::size_t required_size) {
    if (result == E_PENDING) {
        return;
    }
    std::unique_lock done(call->done_lock);
    if (call->done) {
        return;
    }
    // Read before publishing: once the status is set, the title may free the
    // block.
    const Queue* handle = block->queue;
    CompletionRoutine routine = block->callback;
    Words w = words(block);
    if (result < 0 || required_size == 0) {
        release_call(block);
    }
    w.size.store(required_size, std::memory_order_release);
    w.status.store(static_cast<std::size_t>(static_cast<std::uint32_t>(result)), std::memory_order_release);
    call->done = true;
    call->finished.notify_all();
    done.unlock();
    if (routine != nullptr) {
        Task task(block, complete_routine);
        Arc<Queue> queue = queue_of(handle);
        if (queue && queue->submit(queue, COMPLETION, 0, task) == S_OK) {
            // queued
        } else {
            task.run(true);
        }
    }
}

// Like `XAsyncComplete`, but only completes the call if `block` still refers
// to the exact `expected_context` (guards against a worker finishing after
// cancel + block reuse at the same address).
void complete_with_context(AsyncBlock* block, std::uintptr_t expected_context, HRESULT result, std::size_t required_size) {
    auto call = call_of(block);
    if (!call) {
        return;
    }
    if (call->context != expected_context) {
        return;
    }
    complete_call(call, block, result, required_size);
}

void work_callback(void* raw, bool canceled) {
    auto* block = static_cast<AsyncBlock*>(raw);
    auto call = call_of(block);
    if (!call) {
        return;
    }
    HRESULT hr = canceled ? E_ABORT : call->provider(OP_DO_WORK, block, 0, nullptr);
    if (hr != E_PENDING) {
        XAsyncComplete(block, hr, 0);
    }
}

} // namespace

HRESULT XAsyncBegin(AsyncBlock* block, void* context, const void* identity, const std::uint8_t* /*identity_name*/,
                    Provider provider) {
    if (provider == nullptr) {
        return E_INVALIDARG;
    }
    if (block == nullptr) {
        return E_INVALIDARG;
    }
    auto call = std::make_shared<Call>();
    call->provider_fn = provider;
    call->context = reinterpret_cast<std::uintptr_t>(context);
    call->identity = reinterpret_cast<std::uintptr_t>(identity);
    {
        std::lock_guard guard(CALLS_LOCK);
        if (CALLS.contains(reinterpret_cast<std::uintptr_t>(block))) {
            return E_INVALIDARG;
        }
        Words w = words(block);
        w.status.store(static_cast<std::size_t>(static_cast<std::uint32_t>(E_PENDING)), std::memory_order_release);
        w.size.store(0, std::memory_order_release);
        CALLS.emplace(reinterpret_cast<std::uintptr_t>(block), call);
    }
    // A failed begin fails the call, so the completion routine still runs.
    HRESULT hr = call->provider(OP_BEGIN, block, 0, nullptr);
    if (hr < 0) {
        XAsyncComplete(block, hr, 0);
    }
    return S_OK;
}

HRESULT XAsyncSchedule(AsyncBlock* block, std::uint32_t delay_ms) {
    if (block == nullptr || !call_of(block)) {
        return E_INVALIDARG;
    }
    // A block in flight is valid.
    const Queue* handle = block->queue;
    Arc<Queue> queue = queue_of(handle);
    if (queue) {
        return queue->submit(queue, WORK, delay_ms, Task(block, work_callback));
    }
    return E_INVALIDARG;
}

void XAsyncComplete(AsyncBlock* block, HRESULT result, std::size_t required_size) {
    auto call = call_of(block);
    if (!call) {
        return;
    }
    complete_call(call, block, result, required_size);
}

HRESULT XAsyncGetStatus(AsyncBlock* block, bool wait) {
    if (block == nullptr) {
        return E_INVALIDARG;
    }
    if (wait) {
        if (auto call = call_of(block)) {
            std::unique_lock done(call->done_lock);
            call->finished.wait(done, [&] { return call->done; });
        }
    }
    return status_of(block);
}

HRESULT XAsyncGetResultSize(AsyncBlock* block, std::size_t* out) {
    if (block == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    HRESULT hr = status_of(block);
    // Any nonnegative completion carries a result, not just S_OK: S_FALSE is a
    // success code too and a provider may return data with it.
    if (hr >= 0) {
        *out = words(block).size.load(std::memory_order_acquire);
    }
    return hr;
}

void XAsyncCancel(AsyncBlock* block) {
    if (auto call = call_of(block)) {
        call->provider(OP_CANCEL, block, 0, nullptr);
        XAsyncComplete(block, E_ABORT, 0);
    }
}

HRESULT XAsyncGetResult(AsyncBlock* block, const void* identity, std::size_t buffer_size, void* buffer,
                        std::size_t* used) {
    if (block == nullptr) {
        return E_INVALIDARG;
    }
    HRESULT hr = status_of(block);
    std::size_t size = words(block).size.load(std::memory_order_acquire);
    if (hr < 0 || size == 0) {
        if (hr >= 0 && used != nullptr) {
            *used = 0;
        }
        return hr;
    }
    // Validate and remove atomically so two concurrent callers cannot race
    // `OP_GET_RESULT` against `OP_CLEANUP`, while leaving the call intact on
    // retriable validation errors (`E_INVALIDARG`, `E_NOT_SUFFICIENT_BUFFER`).
    std::shared_ptr<Call> call;
    {
        std::lock_guard guard(CALLS_LOCK);
        auto it = CALLS.find(reinterpret_cast<std::uintptr_t>(block));
        if (it == CALLS.end()) {
            return E_ILLEGAL_METHOD_CALL;
        }
        if (it->second->identity != reinterpret_cast<std::uintptr_t>(identity)) {
            return E_INVALIDARG;
        }
        if (buffer_size < size || buffer == nullptr) {
            return E_NOT_SUFFICIENT_BUFFER;
        }
        call = std::move(it->second);
        CALLS.erase(it);
    }
    hr = call->provider(OP_GET_RESULT, block, buffer_size, buffer);
    if (used != nullptr) {
        *used = size;
    }
    call->provider(OP_CLEANUP, block, 0, nullptr);
    return hr;
}

HRESULT finished(AsyncBlock* block, const void* identity, HRESULT hr) {
    return finished_with(block, identity, hr < 0 ? Outcome(std::unexpected(hr)) : Outcome(std::vector<std::uint8_t>{}));
}

namespace {

// The boxed result of `finished_with`, until cleanup frees it.
HRESULT finished_provider(std::uint32_t op, const ProviderData* data) {
    auto* result = static_cast<Outcome*>(data->context);
    switch (op) {
    case OP_CLEANUP:
        delete result;
        break;
    case OP_BEGIN: {
        // Copied out: completing may clean up.
        HRESULT hr;
        std::size_t len;
        if (result->has_value()) {
            hr = S_OK;
            len = (*result)->size();
        } else {
            hr = result->error();
            len = 0;
        }
        XAsyncComplete(data->block, hr, len);
        break;
    }
    case OP_GET_RESULT:
        // The runtime checked the buffer's size.
        if (result->has_value() && !(*result)->empty()) {
            std::memmove(data->buffer, (*result)->data(), (*result)->size());
        }
        break;
    default:
        break;
    }
    return S_OK;
}

} // namespace

HRESULT finished_with(AsyncBlock* block, const void* identity, Outcome result) {
    auto* context = new Outcome(std::move(result));
    HRESULT hr = XAsyncBegin(block, context, identity, nullptr, finished_provider);
    if (hr < 0) {
        // Refused before the call existed, so no cleanup will come.
        delete context;
    }
    return hr;
}

namespace {

struct PendingData : Counted {
    std::mutex inner_lock;
    std::function<Outcome()> work;
    bool has_work = true;
    std::vector<std::uint8_t> bytes;
    std::atomic<bool> cleaned{false};
};

HRESULT pending_provider(std::uint32_t op, const ProviderData* data) {
    auto* state = static_cast<PendingData*>(data->context);
    switch (op) {
    case OP_CLEANUP: {
        // The owned `Arc` reference from `pending_with`.
        Arc<PendingData> arc = Arc<PendingData>::from_raw(state);
        arc->cleaned.store(true, std::memory_order_release);
        break;
    }
    case OP_BEGIN: {
        // `state` is alive while `OP_BEGIN` runs; increment before handing an
        // owned `Arc` to the worker thread so cancellation (`OP_CLEANUP`)
        // cannot free it underneath us.
        Arc<PendingData>::increment_strong_count(state);
        Arc<PendingData> worker_state = Arc<PendingData>::from_raw(state);
        std::function<Outcome()> work;
        bool has_work;
        {
            std::lock_guard guard(worker_state->inner_lock);
            has_work = worker_state->has_work;
            worker_state->has_work = false;
            work = std::move(worker_state->work);
        }
        std::uintptr_t block = reinterpret_cast<std::uintptr_t>(data->block);
        std::uintptr_t context = reinterpret_cast<std::uintptr_t>(worker_state.as_ptr());
        std::thread([worker_state, work = std::move(work), has_work, block, context]() mutable {
            tracy::thread_name("xasync: asynchronous work");
            // (Its completion can run the title's callback on this thread.)
            placement::title_thread();
            Outcome result = has_work ? work() : Outcome(std::unexpected(E_ABORT));
            if (worker_state->cleaned.load(std::memory_order_acquire)) {
                return;
            }
            HRESULT hr;
            std::size_t len;
            if (result.has_value()) {
                hr = S_OK;
                len = result->size();
            } else {
                hr = result.error();
                len = 0;
            }
            if (result.has_value()) {
                std::lock_guard guard(worker_state->inner_lock);
                worker_state->bytes = std::move(*result);
            }
            // `worker_state` stays alive across `complete_with_context`, so
            // `context` cannot alias a newer call at the same `block`.
            complete_with_context(reinterpret_cast<AsyncBlock*>(block), context, hr, len);
        }).detach();
        break;
    }
    case OP_GET_RESULT: {
        // The runtime checked the buffer's size.
        std::lock_guard guard(state->inner_lock);
        if (!state->bytes.empty()) {
            std::memmove(data->buffer, state->bytes.data(), state->bytes.size());
        }
        break;
    }
    default:
        break;
    }
    return S_OK;
}

} // namespace

HRESULT pending_with(AsyncBlock* block, const void* identity, std::function<Outcome()> work) {
    Arc<PendingData> state = Arc<PendingData>::make();
    state->work = std::move(work);
    PendingData* context = const_cast<PendingData*>(state.into_raw());
    HRESULT hr = XAsyncBegin(block, context, identity, nullptr, pending_provider);
    if (hr < 0) {
        // Refused before the call existed; still ours.
        Arc<PendingData>::from_raw(context).reset();
    }
    return hr;
}

namespace {

HRESULT run_provider(std::uint32_t op, const ProviderData* data) {
    switch (op) {
    case OP_BEGIN:
        return XAsyncSchedule(data->block, 0);
    case OP_DO_WORK: {
        // The context is the `Work` given to `XAsyncRun`.
        auto work = reinterpret_cast<Work>(data->context);
        return work(data->block);
    }
    default:
        return S_OK;
    }
}

} // namespace

HRESULT XAsyncRun(AsyncBlock* block, Work work) {
    if (work == nullptr) {
        return E_INVALIDARG;
    }
    const void* identity = reinterpret_cast<const void*>(&XAsyncRun);
    return XAsyncBegin(block, reinterpret_cast<void*>(work), identity, nullptr, run_provider);
}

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
