#include <larp/gpu/queue.hpp>

#include <larp/gpu/device.hpp>
#include <larp/gpu/fence.hpp>
#include <larp/gpu/host.hpp>
#include <larp/gpu/query.hpp>
#include <larp/gpu/title_list.hpp>

#include <d3d12.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

namespace larp::gpu {
namespace {

using object::Iid;
using object::Object;
using object::method;

struct FenceWait {
    object::Retained reference;
    TitleFence* fence;
    UINT64 value;
};

struct FenceSignal {
    object::Retained reference;
    TitleFence* fence;
    UINT64 value;
};


struct Submission {
    struct Entry {
        const Object* source;
        TitleRecording recording;
    };

    std::vector<Entry> lists;
    std::vector<std::size_t> order;
    std::size_t next_list = 0;
    std::size_t next_step = 0;
    std::size_t replay_from = 0;
    query::Tracker queries;

    bool complete() const { return next_list == order.size(); }

    const std::vector<ListStep>& steps() const { return lists[order[next_list]].recording.steps; }

    void append(const Object* source) {
        if (!source) return;
        const auto existing = std::find_if(lists.begin(), lists.end(), [=](const Entry& entry) {
            return entry.source == source;
        });
        if (existing != lists.end()) {
            const auto index = static_cast<std::size_t>(existing - lists.begin());
            if (index >= replay_from) {
                order.push_back(index);
            } else {
                static bool warned = false;
                if (!std::exchange(warned, true)) {
                    std::fputs("command lists: a list named twice by a submission that waits for memory values runs once "
                               "(said once)\n", stderr);
                }
            }
            return;
        }

        auto recording = take_title_list(source);
        order.push_back(lists.size());
        lists.push_back({source, std::move(recording)});
        if (std::any_of(lists.back().recording.steps.begin(), lists.back().recording.steps.end(),
                        [](const ListStep& step) { return std::holds_alternative<MemoryWait>(step); })) {
            replay_from = lists.size();
        }
    }

    bool advance() {
        bool moved = false;
        while (!complete()) {
            const auto& current = steps();
            while (next_step < current.size()) {
                const auto& step = current[next_step];
                if (const auto* wait = std::get_if<MemoryWait>(&step)) {
                    if (!wait->met()) return moved;
                } else {
                    try {
                        std::visit([&](const auto& operation) {
                            using T = std::remove_cvref_t<decltype(operation)>;
                            if constexpr (std::is_same_v<T, HostWork>) report_device_failure(operation.run(queries));
                            else if constexpr (std::is_same_v<T, TitleQueryControl>) operation.run(queries);
                            else if constexpr (std::is_same_v<T, MemoryCopy> || std::is_same_v<T, MemoryWrite> ||
                                               std::is_same_v<T, TitleQueryResolve>) operation.run();
                            else if constexpr (!std::is_same_v<T, MemoryWait>) report_device_failure(operation.run());
                        }, step);
                    } catch (const std::bad_alloc&) {
                        std::fputs("title queue: ran out of CPU memory preparing a D3D12 command\n", stderr);
                    }
                }
                ++next_step;
                moved = true;
            }
            queries.close();
            next_step = 0;
            ++next_list;
        }
        return true;
    }
};

using Operation = std::variant<FenceWait, FenceSignal, Submission>;

const std::array supported{
    Iid{__uuidof(ID3D12CommandQueue)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

struct TitleQueue {
    Object object;
    UINT kind;
    TitleQueueDesc desc;
    std::deque<Operation> operations;

    TitleQueue(const object::Method* functions, const TitleQueueDesc& description)
        : object{functions}, kind(description.kind), desc(description) {}
};

static_assert(offsetof(TitleQueue, kind) == 0x10);

std::mutex queues_mutex;
std::vector<TitleQueue*> queues;
std::condition_variable_any queues_changed;
std::optional<std::jthread> watcher;

TitleQueue& queue(const Object* self) {
    return *reinterpret_cast<TitleQueue*>(const_cast<Object*>(self));
}

bool advance(TitleQueue& pending) {
    bool moved = false;
    while (!pending.operations.empty()) {
        auto& next = pending.operations.front();
        if (const auto* wait = std::get_if<FenceWait>(&next)) {
            if (wait->fence->completed_value() < wait->value) break;
        } else if (const auto* signal = std::get_if<FenceSignal>(&next)) {
            signal->fence->set(signal->value);
        } else {
            auto& submission = std::get<Submission>(next);
            moved |= submission.advance();
            if (!submission.complete()) break;
        }
        pending.operations.pop_front();
        moved = true;
    }
    return moved;
}

void drain_locked() {
    bool moved;
    do {
        moved = false;
        for (auto* pending : queues) moved |= advance(*pending);
    } while (moved);
}

bool has_memory_wait() {
    return std::any_of(queues.begin(), queues.end(), [](const TitleQueue* pending) {
        if (pending->operations.empty()) return false;
        const auto* submission = std::get_if<Submission>(&pending->operations.front());
        if (!submission || submission->complete()) return false;
        const auto& steps = submission->steps();
        return submission->next_step < steps.size() &&
               std::holds_alternative<MemoryWait>(steps[submission->next_step]);
    });
}

void watch_memory_waits(std::stop_token stop) {
    std::unique_lock lock(queues_mutex);
    while (queues_changed.wait(lock, stop, has_memory_wait) && !stop.stop_requested()) {
        // A CPU store can satisfy the wait without making a queue API call.
        queues_changed.wait_for(lock, stop, std::chrono::milliseconds(1), [] { return !has_memory_wait(); });
        if (!stop.stop_requested()) drain_locked();
    }
}

void service_queues_locked() {
    drain_locked();
    if (!watcher && has_memory_wait()) {
        try {
            watcher.emplace(watch_memory_waits);
        } catch (const std::system_error&) {
            // Later submissions and fence signals still service the queues.
        }
    }
    queues_changed.notify_one();
}

HRESULT WINAPI query(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, supported) ? self : nullptr, out);
}

HRESULT WINAPI parent(const Object*, const Iid* iid, const Object** out) {
    return object::answer(device::is_device(iid) ? device::title_device() : nullptr, out);
}

UINT WINAPI release(const Object* self) {
    const auto previous = object::drop_reference(self);
    if (previous == 1) {
        auto& dying = queue(self);
        {
            std::scoped_lock lock(queues_mutex);
            std::erase(queues, &dying);
            queues_changed.notify_one();
        }
        object::clear_private_data(self);
        delete &dying;
    }
    return previous == 0 ? 0 : previous - 1;
}

void WINAPI execute(const Object* self, UINT count, const Object* const* lists) {
    if (!self || !lists || count == 0) return;
    std::scoped_lock lock(queues_mutex);
    auto& operations = queue(self).operations;
    try {
        Submission submission;
        submission.lists.reserve(count);
        submission.order.reserve(count);
        auto& pending = std::get<Submission>(operations.emplace_back(std::move(submission)));
        for (UINT index = 0; index < count; ++index) {
            pending.append(lists[index]);
        }
        service_queues_locked();
    } catch (const std::bad_alloc&) {
        // The title execute method has no result channel.
    }
}

void WINAPI execute_x(const Object* self, UINT count, const Object* const* lists, UINT64, UINT) {
    execute(self, count, lists);
}

template<class OperationType>
HRESULT fence_operation(const Object* self, const Object* reference, UINT64 value) {
    auto* fence = title_fence(reference);
    if (!fence) return E_INVALIDARG;
    std::scoped_lock lock(queues_mutex);
    try {
        queue(self).operations.emplace_back(OperationType{object::Retained(reference), fence, value});
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    service_queues_locked();
    return S_OK;
}

HRESULT WINAPI signal(const Object* self, const Object* fence, UINT64 value) {
    return fence_operation<FenceSignal>(self, fence, value);
}

HRESULT WINAPI wait(const Object* self, const Object* fence, UINT64 value) {
    return fence_operation<FenceWait>(self, fence, value);
}

HRESULT WINAPI signal2_x(const Object* self, const Object* fence, UINT64 value, const void*, const void*) {
    return signal(self, fence, value);
}

HRESULT WINAPI timestamp_frequency(const Object*, UINT64* out) {
    if (!out) return E_INVALIDARG;
    *out = 100000000;
    return S_OK;
}

void WINAPI desc(const Object* self, TitleQueueDesc* out) {
    if (out) *out = queue(self).desc;
}

void WINAPI marker(const Object*) {}

const auto make_functions = [](bool newer) {
    std::array<object::Method, 38> table{};
    object::initialize_table(table);
    const auto set = [&](std::size_t slot, object::Method body) {
        table[newer && slot >= 14 ? slot + 2 : slot] = body;
    };
    set(0, method(query));
    set(2, method(release));
    set(7, method(parent));
    set(10, method(execute));
    set(11, method(marker));
    set(12, method(marker));
    set(13, method(marker));
    set(14, method(signal));
    set(15, method(wait));
    set(16, method(timestamp_frequency));
    set(26, method(desc));
    set(32, method(signal2_x));
    set(33, method(execute_x));
    return table;
};

const auto old_functions = make_functions(false);
const auto new_functions = make_functions(true);

} // namespace

HRESULT WINAPI create_title_queue(const Object*, const TitleQueueDesc* desc, const Iid* iid, const Object** out) {
    if (!desc) return E_INVALIDARG;
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    const auto& functions = device::newer() ? new_functions : old_functions;
    try {
        auto created = std::make_unique<TitleQueue>(functions.data(), *desc);
        std::scoped_lock lock(queues_mutex);
        queues.push_back(created.get());
        return object::answer(&created.release()->object, out);
    } catch (const std::bad_alloc&) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
}

HRESULT WINAPI create_title_queue_x(const Object* device, const TitleQueueDescX* desc, const Iid* iid, const Object** out) {
    if (!desc) return E_INVALIDARG;
    const TitleQueueDesc translated{desc->kind, 0, desc->flags, 1};
    return create_title_queue(device, &translated, iid, out);
}

void signal_title_fence(TitleFence& fence, UINT64 value) {
    std::scoped_lock lock(queues_mutex);
    fence.set(value);
    service_queues_locked();
}

void drain_title_queues() {
    std::scoped_lock lock(queues_mutex);
    service_queues_locked();
}

} // namespace larp::gpu
