#include <larp/gpu/device.hpp>
#include <larp/gpu/dxgi.hpp>
#include <larp/gpu/fence.hpp>
#include <larp/gpu/frame.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/queue.hpp>
#include <larp/gpu/query.hpp>
#include <larp/gpu/title_descriptor.hpp>
#include <larp/gpu/title_list.hpp>
#include <larp/gpu/title_resource.hpp>
#include <larp/gpu/resource_layout.hpp>
#include <larp/gpu/root.hpp>
#include <larp/gpu/signature.hpp>

#include <d3d12.h>
#include <dxgi.h>

#include <cstring>

namespace larp::gpu::device {

const object::Iid IID{__uuidof(ID3D12Device)};

namespace {

using object::Iid;
using object::Object;
using object::method;

const std::array supported{
    IID, Iid{__uuidof(ID3D12Device1)}, Iid{__uuidof(ID3D12Device2)}, Iid{__uuidof(ID3D12Device3)},
    Iid{__uuidof(ID3D12Device4)}, Iid{__uuidof(ID3D12Device5)}, Iid{__uuidof(ID3D12Device6)},
    Iid{__uuidof(ID3D12Device7)}, Iid{__uuidof(ID3D12Device8)}, Iid{__uuidof(ID3D12Device11)},
};
std::atomic<bool> newer_device{false};

struct Device {
    Object object;
    UINT64 null_constant_buffer = 0;
    std::array<UINT, 16> out_of_line{1};
};

static_assert(sizeof(Device) == 0x58);
static_assert(offsetof(Device, out_of_line) == 0x18);

struct FeatureLevels {
    UINT count;
    const UINT* requested;
    UINT highest;
};

constexpr std::array<UINT, 16> options{1, 1, 2, 3, 3, 1, 1, 1, 3, 40, 0, 0, 0, 0, 1, 2};
constexpr UINT highest_level = D3D_FEATURE_LEVEL_12_2;

HRESULT WINAPI query_interface(const Object* self, const Iid* iid, const Object** out) {
    if (dxgi::is_device(iid)) return object::answer(dxgi::title_device(), out);
    return object::answer(is_device(iid) ? self : nullptr, out);
}

UINT WINAPI node_count(const Object*) { return 1; }

HRESULT feature_levels(void* data) {
    FeatureLevels query{};
    std::memcpy(&query, data, sizeof(query));
    if (!query.requested) return E_INVALIDARG;
    bool found = false;
    UINT highest = 0;
    for (UINT index = 0; index < query.count; ++index) {
        const auto level = query.requested[index];
        if (level <= highest_level && (!found || level > highest)) {
            found = true;
            highest = level;
        }
    }
    if (!found) return DXGI_ERROR_UNSUPPORTED;
    std::memcpy(static_cast<unsigned char*>(data) + offsetof(FeatureLevels, highest), &highest, sizeof(highest));
    return S_OK;
}

HRESULT WINAPI check_feature_support(const Object*, UINT feature, void* data, UINT size) {
    constexpr std::array sizes{
        sizeof(options), sizeof(UINT[4]), sizeof(FeatureLevels), sizeof(UINT[3]), sizeof(UINT[4]),
    };
    if (feature >= sizes.size()) return E_NOTIMPL;
    if (!data || size != sizes[feature]) return E_INVALIDARG;
    if (feature == 0) {
        std::memcpy(data, options.data(), size);
        return S_OK;
    }
    if (feature == 2) return feature_levels(data);

    std::array<UINT, 4> words{};
    std::memcpy(words.data(), data, size);
    if (feature == 1) {
        if (words[0] != 0) return E_INVALIDARG;
        words = {0, 0, 1, 1};
    } else if (feature == 3) {
        words[1] = 0x7fff'ffff;
        words[2] = 0xffff;
    } else {
        const UINT samples = words[1];
        words[3] = samples == 1 || samples == 2 || samples == 4 || samples == 8 ? 1u : 0u;
    }
    std::memcpy(data, words.data(), size);
    return S_OK;
}

HRESULT WINAPI unknown_pipeline(const Object*, const void*, const Iid*, const Object** out) {
    if (out) *out = nullptr;
    return E_NOTIMPL;
}

HRESULT WINAPI ignore() { return S_OK; }

const auto functions = [] {
    std::array<object::Method, 160> table{};
    object::initialize_table(table);
    table[0] = method(query_interface);
    table[7] = method(node_count);
    table[8] = method(create_title_queue);
    table[9] = method(create_title_allocator);
    table[12] = method(create_title_list);
    table[13] = method(check_feature_support);
    table[14] = method(descriptors::create_heap);
    table[15] = method(descriptors::increment);
    table[16] = method(root::create);
    table[17] = method(descriptors::create_cbv);
    table[18] = method(descriptors::create_srv);
    table[19] = method(descriptors::create_uav);
    table[20] = method(descriptors::create_rtv);
    table[21] = method(descriptors::create_dsv);
    table[22] = method(descriptors::create_sampler);
    table[23] = method(descriptors::copy);
    table[24] = method(descriptors::copy_simple);
    table[25] = method(resource::allocation_info);
    table[26] = method(resource::custom_heap_properties);
    table[27] = method(resource::create_committed);
    table[28] = method(resource::create_heap);
    table[29] = method(resource::create_placed);
    table[36] = method(create_title_fence);
    table[38] = method(resource::copyable_footprints);
    table[39] = method(query::create);
    table[41] = method(signature::create);
    table[48] = method(create_title_queue_x);
    table[57] = method(unknown_pipeline);
    table[61] = method(descriptors::create_sampler_x);
    table[67] = method(unknown_pipeline);
    table[69] = method(ignore);
    table[70] = method(descriptors::create_placed_srv);
    table[71] = method(descriptors::create_placed_uav);
    table[73] = method(create_title_list_x);
    table[76] = method(resource::create_committed);
    table[78] = method(frame::set_interval);
    table[79] = method(frame::schedule);
    table[80] = method(frame::wait);
    table[81] = method(frame::statistics);
    table[108] = method(resource::allocation_info2);
    table[127] = method(resource::create_committed3);
    table[133] = method(resource::create_at_address);
    return table;
}();

const Device device{{functions.data()}};

} // namespace

const Object* title_device() { return &device.object; }

bool is_device(const Iid* iid) { return object::is(iid, supported); }

bool newer() { return newer_device.load(std::memory_order_relaxed); }

std::int32_t create(const void*, const std::uint32_t* parameters, const Iid* iid, const Object** out) {
    if (!parameters || !iid) return E_INVALIDARG;
    if (!is_device(iid)) return E_NOINTERFACE;
    if (!out) return S_FALSE;
    if (*iid == supported.back()) newer_device.store(true, std::memory_order_relaxed);
    return object::answer(title_device(), out);
}

std::int32_t configure_virtual_memory(VirtualMemory* config) {
    if (!config) return E_INVALIDARG;
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    config->lowest = reinterpret_cast<UINT64>(info.lpMinimumApplicationAddress);
    config->highest = reinterpret_cast<UINT64>(info.lpMaximumApplicationAddress);
    return S_OK;
}

} // namespace larp::gpu::device
