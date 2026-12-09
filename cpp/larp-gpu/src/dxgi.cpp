#include <larp/gpu/dxgi.hpp>

#include <larp/gpu/device.hpp>

#include <dxgi1_2.h>

#include <algorithm>
#include <string_view>

namespace larp::gpu::dxgi {
namespace {

using object::Iid;
using object::Object;
using object::method;

const std::array device_iids{Iid{__uuidof(IDXGIDevice)}, Iid{__uuidof(IDXGIDevice1)}, Iid{__uuidof(IDXGIDevice2)}};
const std::array adapter_iids{Iid{__uuidof(IDXGIAdapter)}, Iid{__uuidof(IDXGIAdapter1)}, Iid{__uuidof(IDXGIAdapter2)}};
const std::array factory_iids{Iid{__uuidof(IDXGIFactory)}, Iid{__uuidof(IDXGIFactory1)}, Iid{__uuidof(IDXGIFactory2)}};
const std::array output_iids{Iid{__uuidof(IDXGIOutput)}};

extern const Object device_object;
extern const Object adapter_object;
extern const Object factory_object;
extern const Object output_object;

std::atomic<Console> console{Console::series_x};

HRESULT query(const Iid* iid, std::span<const Iid> supported, const Object* found, const Object** out) {
    return object::answer(object::is(iid, supported) ? found : nullptr, out);
}

HRESULT WINAPI device_query(const Object* self, const Iid* iid, const Object** out) {
    if (device::is_device(iid)) return object::answer(device::title_device(), out);
    return query(iid, device_iids, self, out);
}
HRESULT WINAPI device_parent(const Object*, const Iid* iid, const Object** out) {
    return query(iid, adapter_iids, &adapter_object, out);
}
HRESULT WINAPI device_adapter(const Object*, const Object** out) {
    return object::answer(&adapter_object, out);
}

HRESULT WINAPI adapter_query(const Object* self, const Iid* iid, const Object** out) {
    return query(iid, adapter_iids, self, out);
}
HRESULT WINAPI adapter_parent(const Object*, const Iid* iid, const Object** out) {
    return query(iid, factory_iids, &factory_object, out);
}
HRESULT WINAPI adapter_outputs(const Object*, UINT index, const Object** out) {
    return index == 0 ? object::answer(&output_object, out) : DXGI_ERROR_NOT_FOUND;
}

static_assert(sizeof(DXGI_ADAPTER_DESC) == 0x130);

HRESULT WINAPI adapter_description(const Object*, DXGI_ADAPTER_DESC* out) {
    if (!out) return E_INVALIDARG;
    DXGI_ADAPTER_DESC description{};
    constexpr std::wstring_view name = L"larp console GPU";
    std::copy(name.begin(), name.end(), description.Description);
    description.VendorId = 0x1002;
    constexpr SIZE_T gib = SIZE_T{1} << 30;
    if (console.load(std::memory_order_relaxed) == Console::series_s) {
        description.SharedSystemMemory = SIZE_T{7776} << 20;
    } else {
        description.DedicatedVideoMemory = 10 * gib;
        description.SharedSystemMemory = 7 * gib / 2;
    }
    description.AdapterLuid.LowPart = 1;
    *out = description;
    return S_OK;
}

HRESULT WINAPI factory_query(const Object* self, const Iid* iid, const Object** out) {
    return query(iid, factory_iids, self, out);
}
HRESULT WINAPI factory_adapters(const Object*, UINT index, const Object** out) {
    return index == 0 ? object::answer(&adapter_object, out) : DXGI_ERROR_NOT_FOUND;
}

HRESULT WINAPI output_query(const Object* self, const Iid* iid, const Object** out) {
    return query(iid, output_iids, self, out);
}
HRESULT WINAPI output_parent(const Object*, const Iid* iid, const Object** out) {
    return query(iid, adapter_iids, &adapter_object, out);
}

struct Mode {
    DXGI_MODE_DESC mode;
    UINT flags;
};

static_assert(sizeof(Mode) == 32);

HRESULT WINAPI output_modes(const Object*, UINT, UINT, UINT* count, Mode* out) {
    if (!count) return E_INVALIDARG;
    if (!out) {
        *count = 1;
        return S_OK;
    }
    if (*count == 0) return DXGI_ERROR_MORE_DATA;
    *count = 1;
    *out = {{3840, 2160, {60, 1}, DXGI_FORMAT_UNKNOWN, DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE,
             DXGI_MODE_SCALING_UNSPECIFIED}, 0};
    return S_OK;
}

template<std::size_t Size>
std::array<object::Method, Size> dxgi_table(object::Method query_method) {
    std::array<object::Method, Size> table{};
    object::initialize_table(table, false);
    table[0] = query_method;
    return table;
}

const auto device_functions = [] {
    auto table = dxgi_table<32>(method(device_query));
    table[6] = method(device_parent);
    table[7] = method(device_adapter);
    return table;
}();
const auto adapter_functions = [] {
    auto table = dxgi_table<24>(method(adapter_query));
    table[6] = method(adapter_parent);
    table[7] = method(adapter_outputs);
    table[8] = method(adapter_description);
    return table;
}();
const auto factory_functions = [] {
    auto table = dxgi_table<32>(method(factory_query));
    table[7] = method(factory_adapters);
    table[12] = method(factory_adapters);
    return table;
}();
const auto output_functions = [] {
    auto table = dxgi_table<32>(method(output_query));
    table[6] = method(output_parent);
    table[21] = method(output_modes);
    return table;
}();

const Object device_object{device_functions.data()};
const Object adapter_object{adapter_functions.data()};
const Object factory_object{factory_functions.data()};
const Object output_object{output_functions.data()};

} // namespace

bool is_device(const Iid* iid) { return object::is(iid, device_iids); }
const Object* title_device() { return &device_object; }
void set_console(Console configured) { console.store(configured, std::memory_order_relaxed); }

} // namespace larp::gpu::dxgi
