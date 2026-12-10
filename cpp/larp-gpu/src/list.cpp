#include <larp/gpu/list.hpp>
#include <larp/gpu/device.hpp>

#include <new>

namespace larp::gpu {

std::expected<Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>, HRESULT>
create_closed_list(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type) {
    Microsoft::WRL::ComPtr<ID3D12Device4> device4;
    HRESULT hr = device.QueryInterface(IID_PPV_ARGS(device4.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);

    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> list;
    hr = device4->CreateCommandList1(0, type, D3D12_COMMAND_LIST_FLAG_NONE,
                                    IID_PPV_ARGS(list.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);
    return list;
}

namespace {

using object::Iid;
using object::Object;
using object::method;

const std::array allocator_iids{
    Iid{__uuidof(ID3D12CommandAllocator)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

struct TitleAllocator {
    Object object;
    UINT kind;
};

static_assert(offsetof(TitleAllocator, kind) == 0x10);

HRESULT WINAPI allocator_query(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, allocator_iids) ? self : nullptr, out);
}

HRESULT WINAPI allocator_parent(const Object*, const Iid* iid, const Object** out) {
    return object::answer(device::is_device(iid) ? device::title_device() : nullptr, out);
}

UINT WINAPI allocator_release(const Object* self) {
    const auto previous = object::drop_reference(self);
    if (previous == 1) {
        object::clear_private_data(self);
        delete reinterpret_cast<const TitleAllocator*>(self);
    }
    return previous == 0 ? 0 : previous - 1;
}

// Command lists use host allocator leases independent of the title object.
HRESULT WINAPI allocator_reset(const Object*) { return S_OK; }

const auto allocator_functions = [] {
    std::array<object::Method, 24> table{};
    object::initialize_table(table);
    table[0] = method(allocator_query);
    table[2] = method(allocator_release);
    table[7] = method(allocator_parent);
    table[8] = method(allocator_reset);
    table[9] = method(allocator_reset);
    return table;
}();

} // namespace

HRESULT WINAPI create_title_allocator(const Object*, UINT kind, const Iid* iid, const Object** out) {
    if (!object::is(iid, allocator_iids)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    auto* created = new (std::nothrow) TitleAllocator{{allocator_functions.data()}, kind};
    if (!created) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    return object::answer(&created->object, out);
}

} // namespace larp::gpu
