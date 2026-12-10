#include <larp/gpu/query.hpp>

#include <larp/gpu/device.hpp>
#include <larp/gpu/resource.hpp>

#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>

namespace larp::gpu::query {
namespace {

using object::Iid;
using object::Object;
using object::method;


const std::array supported{
    Iid{__uuidof(ID3D12QueryHeap)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

struct Heap {
    Object object;
    D3D12_QUERY_HEAP_DESC desc;
    std::unique_ptr<std::atomic<UINT64>[]> answers;
};

static_assert(offsetof(Heap, object) == 0);

HRESULT WINAPI query_interface(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, supported) ? self : nullptr, out);
}

HRESULT WINAPI parent(const Object*, const Iid* iid, const Object** out) {
    return object::answer(device::is_device(iid) ? device::title_device() : nullptr, out);
}

UINT WINAPI release(const Object* self) {
    const auto previous = object::drop_reference(self);
    if (previous == 1) {
        object::clear_private_data(self);
        delete reinterpret_cast<Heap*>(const_cast<Object*>(self));
    }
    return previous == 0 ? 0 : previous - 1;
}

const auto functions = [] {
    std::array<object::Method, 24> table{};
    object::initialize_table(table);
    table[0] = method(query_interface);
    table[2] = method(release);
    table[7] = method(parent);
    return table;
}();

} // namespace

HRESULT WINAPI create(const Object*, const D3D12_QUERY_HEAP_DESC* desc, const Iid* iid, const Object** out) {
    if (!desc) return E_INVALIDARG;
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    try {
        std::unique_ptr<std::atomic<UINT64>[]> answers;
        if (desc->Type == D3D12_QUERY_HEAP_TYPE_OCCLUSION && desc->Count != 0) {
            answers = std::make_unique<std::atomic<UINT64>[]>(desc->Count);
            for (UINT index = 0; index < desc->Count; ++index) {
                answers[index].store(default_samples, std::memory_order_relaxed);
            }
        }
        auto* heap = new Heap{{functions.data()}, *desc, std::move(answers)};
        return object::answer(&heap->object, out);
    } catch (const std::bad_alloc&) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
}

std::optional<UINT> occlusion_count(const Object* self) {
    if (!self || self->table != functions.data()) return std::nullopt;
    const auto& desc = reinterpret_cast<const Heap*>(self)->desc;
    if (desc.Type != D3D12_QUERY_HEAP_TYPE_OCCLUSION) return std::nullopt;
    return desc.Count;
}

namespace {

std::atomic<UINT64>* occlusion_answer(const Object* heap, UINT index) {
    const auto capacity = occlusion_count(heap);
    if (!capacity || index >= *capacity) return nullptr;
    return &reinterpret_cast<const Heap*>(heap)->answers[index];
}

void publish(const Object* heap, UINT index, UINT64 samples) {
    if (const auto answer = occlusion_answer(heap, index)) {
        answer->store(samples, std::memory_order_release);
    }
}

} // namespace

UINT64 occlusion_value(const Object* heap, UINT index) {
    const auto answer = occlusion_answer(heap, index);
    return answer ? answer->load(std::memory_order_acquire) : default_samples;
}

void Tracker::begin(const Object* heap, UINT index) {
    if (!occlusion_answer(heap, index)) return;
    std::erase_if(open_, [=](const Open& query) { return query.heap == heap && query.index == index; });
    constexpr auto max_open = 64;
    if (open_.size() == max_open) {
        publish(heap, index, default_samples);
        return;
    }
    try {
        open_.push_back({heap, index});
    } catch (const std::bad_alloc&) {
        publish(heap, index, default_samples);
    }
}

void Tracker::end(const Object* heap, UINT index) {
    const auto found = std::find_if(open_.begin(), open_.end(), [=](const Open& query) {
        return query.heap == heap && query.index == index;
    });
    if (found == open_.end()) {
        publish(heap, index, default_samples);
        return;
    }
    publish(heap, index, found->lost || (found->attempted && !found->drawn) ? default_samples : found->samples);
    open_.erase(found);
}

void Tracker::close() {
    for (const auto& query : open_) publish(query.heap, query.index, default_samples);
    open_.clear();
}

bool Tracker::capture(const Host& host, ID3D12GraphicsCommandList& list) {
    if (open_.empty()) return false;
    if (!slot_) {
        const D3D12_QUERY_HEAP_DESC desc{D3D12_QUERY_HEAP_TYPE_OCCLUSION, 1, 0};
        Microsoft::WRL::ComPtr<ID3D12QueryHeap> slot;
        if (FAILED(host.device->CreateQueryHeap(&desc, IID_PPV_ARGS(slot.GetAddressOf())))) return false;
        auto readback = create_readback_buffer(host, sizeof(UINT64));
        if (!readback) return false;
        slot_ = std::move(slot);
        readback_ = std::move(*readback);
    }
    list.BeginQuery(slot_.Get(), D3D12_QUERY_TYPE_OCCLUSION, 0);
    return true;
}

void Tracker::resolve(ID3D12GraphicsCommandList& list) const {
    list.EndQuery(slot_.Get(), D3D12_QUERY_TYPE_OCCLUSION, 0);
    list.ResolveQueryData(slot_.Get(), D3D12_QUERY_TYPE_OCCLUSION, 0, 1, readback_.Get(), 0);
}

std::optional<UINT64> Tracker::samples() const {
    const D3D12_RANGE bytes{0, sizeof(UINT64)};
    void* data = nullptr;
    if (FAILED(readback_->Map(0, &bytes, &data))) return std::nullopt;
    UINT64 result = 0;
    std::memcpy(&result, data, sizeof(result));
    const D3D12_RANGE empty{0, 0};
    readback_->Unmap(0, &empty);
    return result;
}

void Tracker::drawn(bool submitted, std::optional<UINT64> measured) {
    for (auto& query : open_) {
        query.attempted = true;
        query.drawn |= submitted;
        query.lost |= submitted && !measured;
        if (measured) query.samples += *measured;
    }
}

} // namespace larp::gpu::query
