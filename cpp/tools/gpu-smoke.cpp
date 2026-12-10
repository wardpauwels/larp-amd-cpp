#include "gpu-query-smoke.hpp"

#include <d3dcompiler.h>
#include <larp/tracy/tracy.hpp>

#include <larp/gpu/allocators.hpp>
#include <larp/gpu/barriers.hpp>
#include <larp/gpu/cardmem.hpp>
#include <larp/gpu/descriptor.hpp>
#include <larp/gpu/device.hpp>
#include <larp/gpu/dxgi.hpp>
#include <larp/gpu/fence.hpp>
#include <larp/gpu/frame.hpp>
#include <larp/gpu/host.hpp>
#include <larp/gpu/heapfeed.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/pager.hpp>
#include <larp/gpu/queue.hpp>
#include <larp/gpu/regions.hpp>
#include <larp/gpu/resource.hpp>
#include <larp/gpu/resource_layout.hpp>
#include <larp/gpu/root.hpp>
#include <larp/gpu/query.hpp>
#include <larp/gpu/signature.hpp>
#include <larp/gpu/slotfree.hpp>
#include <larp/gpu/sparse.hpp>
#include <larp/gpu/texheap.hpp>
#include <larp/gpu/title_descriptor.hpp>
#include <larp/gpu/title_list.hpp>
#include <larp/gpu/title_resource.hpp>

#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>

namespace {

bool check_title_device() {
    namespace device = larp::gpu::device;
    namespace object = larp::gpu::object;
    const std::uint32_t parameters[]{0x0002'0004};
    const object::Object* title_device = nullptr;
    if (device::configure_virtual_memory(nullptr) != E_INVALIDARG) return false;
    device::VirtualMemory memory{};
    if (device::configure_virtual_memory(&memory) != S_OK || memory.lowest == 0 || memory.highest <= memory.lowest) {
        return false;
    }
    const object::Iid unknown{};
    if (device::create(nullptr, parameters, &unknown, &title_device) != E_NOINTERFACE ||
        device::create(nullptr, parameters, &device::IID, nullptr) != S_FALSE ||
        device::create(nullptr, parameters, &device::IID, &title_device) != S_OK || !title_device) return false;

    const auto release = std::bit_cast<UINT (WINAPI*)(const object::Object*)>(title_device->table[2]);
    const auto feature = std::bit_cast<HRESULT (WINAPI*)(const object::Object*, UINT, void*, UINT)>(title_device->table[13]);
    std::array<UINT, 4> architecture{};
    const bool architecture_ok = feature(title_device, 1, architecture.data(), sizeof(architecture)) == S_OK &&
                                 architecture == std::array<UINT, 4>{0, 0, 1, 1};

    const auto create_fence = std::bit_cast<HRESULT (WINAPI*)(
        const object::Object*, UINT64, UINT, const object::Iid*, const object::Object**)>(title_device->table[36]);
    const object::Iid fence_iid{__uuidof(ID3D12Fence)};
    const object::Object* fence = nullptr;
    const HRESULT created = create_fence(title_device, 5, 0, &fence_iid, &fence);
    release(title_device);
    if (!architecture_ok || created != S_OK || !fence) return false;

    const auto completed = std::bit_cast<UINT64 (WINAPI*)(const object::Object*)>(fence->table[8]);
    const auto signal = std::bit_cast<HRESULT (WINAPI*)(const object::Object*, UINT64)>(fence->table[10]);
    const auto release_fence = std::bit_cast<UINT (WINAPI*)(const object::Object*)>(fence->table[2]);
    const bool correct = completed(fence) == 5 && signal(fence, 6) == S_OK && completed(fence) == 6;
    return release_fence(fence) == 0 && correct;
}

bool check_title_dxgi() {
    using larp::gpu::object::Iid;
    using larp::gpu::object::Object;
    using Query = HRESULT (WINAPI*)(const Object*, const Iid*, const Object**);
    using Release = UINT (WINAPI*)(const Object*);
    using Enumerate = HRESULT (WINAPI*)(const Object*, UINT, const Object**);
    const auto release = [](const Object* object) { std::bit_cast<Release>(object->table[2])(object); };
    const auto* device = larp::gpu::device::title_device();
    const auto query = std::bit_cast<Query>(device->table[0]);
    const Iid dxgi_iid{__uuidof(IDXGIDevice2)};
    const Iid adapter_iid{__uuidof(IDXGIAdapter)};
    const Object* dxgi = nullptr;
    if (query(device, &dxgi_iid, &dxgi) != S_OK || !dxgi) return false;

    const auto parent = std::bit_cast<Query>(dxgi->table[6]);
    const Object* adapter = nullptr;
    const auto found = parent(dxgi, &adapter_iid, &adapter);
    release(dxgi);
    if (found != S_OK || !adapter) return false;

    const auto describe = std::bit_cast<HRESULT (WINAPI*)(const Object*, DXGI_ADAPTER_DESC*)>(adapter->table[8]);
    const auto outputs = std::bit_cast<Enumerate>(adapter->table[7]);
    DXGI_ADAPTER_DESC x{}, s{};
    const auto x_result = describe(adapter, &x);
    larp::gpu::dxgi::set_console(larp::gpu::dxgi::Console::series_s);
    const auto s_result = describe(adapter, &s);
    larp::gpu::dxgi::set_console(larp::gpu::dxgi::Console::series_x);
    const Object* output = nullptr;
    const auto missing = outputs(adapter, 1, &output);
    const auto enumerated = outputs(adapter, 0, &output);
    release(adapter);
    if (enumerated != S_OK || !output) return false;

    struct Mode {
        DXGI_MODE_DESC desc;
        UINT flags;
    };
    const auto modes = std::bit_cast<HRESULT (WINAPI*)(const Object*, UINT, UINT, UINT*, Mode*)>(output->table[21]);
    UINT count = 0;
    Mode mode{};
    const bool display = modes(output, 0, 0, &count, &mode) == DXGI_ERROR_MORE_DATA &&
                         modes(output, 0, 0, &count, nullptr) == S_OK && count == 1 &&
                         modes(output, 0, 0, &count, &mode) == S_OK &&
                         mode.desc.Width == 3840 && mode.desc.Height == 2160 && mode.desc.RefreshRate.Numerator == 60;
    release(output);
    return display && x_result == S_OK && s_result == S_OK && missing == DXGI_ERROR_NOT_FOUND &&
           x.VendorId == 0x1002 && x.DedicatedVideoMemory == (SIZE_T{10} << 30) &&
           s.DedicatedVideoMemory == 0 && s.SharedSystemMemory == (SIZE_T{7776} << 20);
}

bool check_title_root_signature() {
    namespace root = larp::gpu::root;
    namespace object = larp::gpu::object;

    constexpr root::Desc desc{0, nullptr, 0, nullptr, 0x8000'0000u};
    void* raw_blob = nullptr;
    if (root::serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &raw_blob, nullptr) != S_OK || !raw_blob) return false;
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    blob.Attach(static_cast<ID3DBlob*>(raw_blob));

    constexpr root::VersionedDesc versioned{D3D_ROOT_SIGNATURE_VERSION_1_0, desc};
    raw_blob = nullptr;
    if (root::serialize_versioned(&versioned, &raw_blob, nullptr) != S_OK || !raw_blob) return false;
    Microsoft::WRL::ComPtr<ID3DBlob> versioned_blob;
    versioned_blob.Attach(static_cast<ID3DBlob*>(raw_blob));
    if (blob->GetBufferSize() != versioned_blob->GetBufferSize() ||
        std::memcmp(blob->GetBufferPointer(), versioned_blob->GetBufferPointer(), blob->GetBufferSize()) != 0) return false;

    const auto* bytes = static_cast<const std::uint8_t*>(blob->GetBufferPointer());
    const object::Iid deserializer_iid{__uuidof(ID3D12RootSignatureDeserializer)};
    void* raw_parser = nullptr;
    if (root::create_deserializer(bytes, blob->GetBufferSize(), &deserializer_iid, &raw_parser) != S_OK || !raw_parser) {
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D12RootSignatureDeserializer> parser;
    parser.Attach(static_cast<ID3D12RootSignatureDeserializer*>(raw_parser));
    if (parser->GetRootSignatureDesc()->Flags != D3D12_ROOT_SIGNATURE_FLAG_NONE) return false;

    const object::Iid root_iid{__uuidof(ID3D12RootSignature)};
    const object::Object* title_root = nullptr;
    const auto* device = larp::gpu::device::title_device();
    const auto create = std::bit_cast<HRESULT (WINAPI*)(
        const object::Object*, UINT, const std::uint8_t*, std::size_t, const object::Iid*, const object::Object**)>(
            device->table[16]);
    if (create(device, 0, bytes, blob->GetBufferSize(), &root_iid, &title_root) != S_OK || !title_root) return false;
    const auto saved = root::serialized_bytes(title_root);
    const bool match = saved.size() == blob->GetBufferSize() && std::memcmp(saved.data(), bytes, saved.size()) == 0;
    const auto release = std::bit_cast<UINT (WINAPI*)(const object::Object*)>(title_root->table[2]);
    return release(title_root) == 0 && match;
}

bool check_title_command_signature() {
    namespace object = larp::gpu::object;
    namespace signature = larp::gpu::signature;

    const auto* device = larp::gpu::device::title_device();
    const auto create = std::bit_cast<decltype(&signature::create)>(device->table[41]);
    const object::Iid iid{__uuidof(ID3D12CommandSignature)};
    signature::Argument argument{D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT, 4, 2, 1};
    const signature::Desc desc{20, 1, &argument, 0};
    const signature::Desc invalid{20, 1, nullptr, 0};
    if (create(device, &invalid, nullptr, &iid, nullptr) != E_INVALIDARG ||
        create(device, &desc, nullptr, &iid, nullptr) != S_FALSE) return false;

    const object::Object* title_signature = nullptr;
    if (create(device, &desc, nullptr, &iid, &title_signature) != S_OK || !title_signature) return false;
    const auto saved_argument = argument;
    argument.fill(0);
    const auto layout = signature::layout(title_signature);
    const bool match = layout && layout->stride == 20 && layout->arguments.size() == 1 &&
                       layout->arguments.front() == saved_argument;
    const auto release = std::bit_cast<UINT (WINAPI*)(const object::Object*)>(title_signature->table[2]);
    return release(title_signature) == 0 && match && !signature::layout(device);
}

bool check_title_frame_and_allocator() {
    namespace object = larp::gpu::object;
    const auto* device = larp::gpu::device::title_device();

    const auto create = std::bit_cast<HRESULT (WINAPI*)(
        const object::Object*, UINT, const object::Iid*, const object::Object**)>(device->table[9]);
    const object::Iid iid{__uuidof(ID3D12CommandAllocator)};
    const object::Object* allocator = nullptr;
    if (create(device, D3D12_COMMAND_LIST_TYPE_COPY, &iid, &allocator) != S_OK || !allocator) return false;
    const auto reset = std::bit_cast<HRESULT (WINAPI*)(const object::Object*)>(allocator->table[8]);
    const auto release = std::bit_cast<UINT (WINAPI*)(const object::Object*)>(allocator->table[2]);
    UINT kind = 0;
    std::memcpy(&kind, reinterpret_cast<const unsigned char*>(allocator) + 0x10, sizeof(kind));
    const auto result = reset(allocator);
    const auto refs = release(allocator);
    if (result != S_OK || refs != 0 || kind != D3D12_COMMAND_LIST_TYPE_COPY) return false;

    const auto stride = std::bit_cast<UINT (WINAPI*)(const object::Object*, UINT)>(device->table[15]);
    if (stride(device, 0) != 32 || stride(device, 1) != 16 || stride(device, 2) != 128 ||
        stride(device, 3) != 128 || stride(device, 4) != 0) return false;

    const auto set_interval = std::bit_cast<decltype(&larp::gpu::frame::set_interval)>(device->table[78]);
    const auto wait = std::bit_cast<decltype(&larp::gpu::frame::wait)>(device->table[80]);
    const auto statistics = std::bit_cast<decltype(&larp::gpu::frame::statistics)>(device->table[81]);
    const auto first = larp::gpu::frame::current();
    UINT64 token = 101;
    UINT count = 99;
    return set_interval(device, nullptr, 10000000, 0, 0) == S_OK &&
           wait(device, 0, 0, nullptr, 0, &token) == S_FALSE && token == 101 &&
           wait(device, 0, 0, nullptr, 2, &token) == S_FALSE && token == first + 1 &&
           wait(device, 1, 0, nullptr, 2, &token) == S_FALSE && token == first + 1 &&
           larp::gpu::frame::current() == first + 1 &&
           statistics(device, token, 0, &count, nullptr) == S_OK && count == 0;
}

bool check_title_resource_layouts() {
    namespace resource = larp::gpu::resource;
    const auto* device = larp::gpu::device::title_device();

    resource::ResourceDesc buffer{};
    buffer.dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.width = 65537;
    const auto allocate = std::bit_cast<decltype(&resource::allocation_info2)>(device->table[108]);
    std::array<resource::ResourceDesc1, 2> resources{{{buffer, {}}, {buffer, {}}}};
    resources[1].desc.width = 1;
    resources[1].desc.alignment = 262144;
    std::array<D3D12_RESOURCE_ALLOCATION_INFO1, 2> each{};
    D3D12_RESOURCE_ALLOCATION_INFO allocation{};
    if (allocate(&allocation, device, 0, 2, resources.data(), each.data()) != &allocation ||
        allocation.SizeInBytes != 327680 || allocation.Alignment != 262144 ||
        each[0].Offset != 0 || each[0].SizeInBytes != 131072 || each[1].Offset != 262144) return false;

    resource::ResourceDesc texture{};
    texture.dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture.width = 7;
    texture.height = 5;
    texture.depth_or_array_size = 1;
    texture.mip_levels = 2;
    texture.format = DXGI_FORMAT_BC1_UNORM;
    texture.sample_count = 1;
    const auto size = resource::footprint(texture);
    if (!size || size->Alignment != 4096 || size->SizeInBytes != 4096) return false;

    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, 3> layouts{};
    std::array<UINT, 3> rows{};
    std::array<UINT64, 3> row_sizes{};
    UINT64 total = 0;
    const auto footprints = std::bit_cast<decltype(&resource::copyable_footprints)>(device->table[38]);
    footprints(device, &texture, 0, 2, 13, layouts.data(), rows.data(), row_sizes.data(), &total);
    if (total != 1019 || layouts[0].Offset != 512 || layouts[1].Offset != 1024 ||
        layouts[0].Footprint.Width != 8 || layouts[0].Footprint.Height != 8 ||
        layouts[0].Footprint.RowPitch != 256 || rows[0] != 2 || rows[1] != 1 ||
        row_sizes[0] != 16 || row_sizes[1] != 8) return false;
    footprints(device, &texture, 2, 1, 0, layouts.data(), rows.data(), row_sizes.data(), &total);
    constexpr UINT64 invalid = (std::numeric_limits<UINT64>::max)();
    return total == invalid && layouts[0].Offset == invalid && row_sizes[0] == invalid;
}

bool check_title_memory_copy() {
    std::array<unsigned char, 5> data{1, 2, 3, 4, 5};
    const auto address = reinterpret_cast<UINT64>(data.data());
    larp::gpu::MemoryCopy{address + 1, address, 4}.run();
    const std::array<unsigned char, 5> expected{1, 1, 2, 3, 4};
    if (data != expected) return false;

    void* inaccessible = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    if (!inaccessible) return false;
    const auto inaccessible_address = reinterpret_cast<UINT64>(inaccessible);
    larp::gpu::MemoryCopy{address, inaccessible_address, data.size()}.run();
    larp::gpu::MemoryCopy{inaccessible_address, address, data.size()}.run();
    return VirtualFree(inaccessible, 0, MEM_RELEASE) && data == expected;
}

bool check_title_queue(bool newer) {
    namespace object = larp::gpu::object;
    const auto* device = larp::gpu::device::title_device();
    using Release = UINT (WINAPI*)(const object::Object*);
    const auto release = [](const object::Object* value) {
        if (value) std::bit_cast<Release>(value->table[2])(value);
    };
    using Ref = std::unique_ptr<const object::Object, decltype(release)>;
    if (newer) {
        constexpr std::uint32_t parameters[]{0x0002'0004};
        const object::Iid iid{__uuidof(ID3D12Device11)};
        const object::Object* created = nullptr;
        if (larp::gpu::device::create(nullptr, parameters, &iid, &created) != S_OK) return false;
        const Ref ref(created, release);
    }

    const auto create_queue = std::bit_cast<decltype(&larp::gpu::create_title_queue)>(device->table[8]);
    const auto create_allocator = std::bit_cast<decltype(&larp::gpu::create_title_allocator)>(device->table[9]);
    const auto create_list = std::bit_cast<decltype(&larp::gpu::create_title_list)>(device->table[12]);
    const auto create_fence = std::bit_cast<decltype(&larp::gpu::create_title_fence)>(device->table[36]);
    constexpr auto kind = D3D12_COMMAND_LIST_TYPE_DIRECT;
    const larp::gpu::TitleQueueDesc desc{kind, 0, 0, 1};
    const object::Iid queue_iid{__uuidof(ID3D12CommandQueue)};
    const object::Iid allocator_iid{__uuidof(ID3D12CommandAllocator)};
    const object::Iid list_iid{__uuidof(ID3D12GraphicsCommandList)};
    const object::Iid fence_iid{__uuidof(ID3D12Fence)};

    const object::Object* raw = nullptr;
    if (create_queue(device, &desc, &queue_iid, &raw) != S_OK) return false;
    const Ref producer(raw, release);
    if (create_queue(device, &desc, &queue_iid, &raw) != S_OK) return false;
    const Ref consumer(raw, release);
    if (create_allocator(device, kind, &allocator_iid, &raw) != S_OK) return false;
    const Ref allocator(raw, release);
    if (create_list(device, 0, kind, allocator.get(), nullptr, &list_iid, &raw) != S_OK) return false;
    const Ref list(raw, release);
    if (create_fence(device, 0, 0, &fence_iid, &raw) != S_OK) return false;
    const Ref dependency(raw, release);
    if (create_fence(device, 0, 0, &fence_iid, &raw) != S_OK) return false;
    const Ref done(raw, release);

    namespace resource = larp::gpu::resource;
    const auto create_heap = std::bit_cast<decltype(&resource::create_heap)>(device->table[28]);
    const auto create_placed = std::bit_cast<decltype(&resource::create_placed)>(device->table[29]);
    const auto create_committed = std::bit_cast<decltype(&resource::create_committed)>(device->table[27]);
    constexpr D3D12_HEAP_PROPERTIES heap_properties{D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                                   D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    constexpr D3D12_HEAP_DESC heap_desc{131072, heap_properties, 0, D3D12_HEAP_FLAG_NONE};
    const object::Iid heap_iid{__uuidof(ID3D12Heap)};
    const object::Iid res_iid{__uuidof(ID3D12Resource)};
    resource::ResourceDesc buffer_desc{};
    buffer_desc.dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.width = 16;

    if (create_heap(device, &heap_desc, &heap_iid, &raw) != S_OK) return false;
    Ref heap(raw, release);
    if (create_placed(device, heap.get(), 1, &buffer_desc, 0, nullptr, &res_iid, &raw) != E_INVALIDARG ||
        create_placed(device, heap.get(), 65536, &buffer_desc, 0, nullptr, &res_iid, &raw) != S_OK) return false;
    Ref placed(raw, release);
    heap.reset();
    if (create_committed(device, &heap_properties, 0, &buffer_desc, 0, nullptr, &res_iid, &raw) != S_OK) return false;
    const Ref committed(raw, release);
    using Map = HRESULT (WINAPI*)(const object::Object*, UINT, const D3D12_RANGE*, void**);
    const auto map = std::bit_cast<Map>(placed->table[8]);
    void* placed_data = nullptr;
    void* committed_data = nullptr;
    if (map(placed.get(), 0, nullptr, &placed_data) != S_OK || !placed_data ||
        map(committed.get(), 0, nullptr, &committed_data) != S_OK || !committed_data) return false;

    std::array<UINT64, 2> source{19, 21}, dest{}, zero{};
    const std::array<UINT64, 2> buffer_contents{100, 200};
    if (std::memcmp(placed_data, zero.data(), sizeof(zero)) != 0 ||
        std::memcmp(committed_data, zero.data(), sizeof(zero)) != 0) return false;
    std::memcpy(placed_data, buffer_contents.data(), sizeof(buffer_contents));
    LONG64 gate = 0;
    if (create_fence(device, 0, 0, &fence_iid, &raw) != S_OK) return false;
    const Ref before_gate_ref(raw, release);
    auto& before_gate = *larp::gpu::title_fence(before_gate_ref.get());
    if (newer) {
        const auto upload = std::bit_cast<unsigned char* (WINAPI*)(const object::Object*, UINT, UINT)>(list->table[148]);
        auto* allocation = upload(list.get(), static_cast<UINT>(sizeof(source)), 64);
        if (!allocation || reinterpret_cast<UINT_PTR>(allocation) % 64 != 0) return false;
        std::memcpy(allocation, source.data(), sizeof(source));
        raw = reinterpret_cast<const object::Object*>(allocation);
    } else {
        raw = reinterpret_cast<const object::Object*>(source.data());
    }

    const auto write_slot = newer ? 72u : 70u;
    const auto wait_slot = newer ? 74u : 72u;
    const auto copy_slot = newer ? 62u : 60u;
    const auto write = std::bit_cast<void (WINAPI*)(const object::Object*, UINT64, UINT64, UINT, UINT)>(list->table[write_slot]);
    const auto memory_wait = std::bit_cast<void (WINAPI*)(const object::Object*, UINT64, UINT, UINT64)>(list->table[wait_slot]);
    const auto copy = std::bit_cast<void (WINAPI*)(const object::Object*, UINT64, UINT64, UINT64, UINT)>(list->table[copy_slot]);
    const auto close = std::bit_cast<HRESULT (WINAPI*)(const object::Object*)>(list->table[9]);
    const auto reset = std::bit_cast<HRESULT (WINAPI*)(
        const object::Object*, const object::Object*, const object::Object*)>(list->table[10]);

    write(list.get(), before_gate.value_address(), 3, 0, 0);
    memory_wait(list.get(), reinterpret_cast<UINT64>(&gate), 3, 41);
    copy(list.get(), reinterpret_cast<UINT64>(dest.data()), reinterpret_cast<UINT64>(raw), sizeof(source), 0);
    const auto copy_buffer = std::bit_cast<void (WINAPI*)(
        const object::Object*, const object::Object*, UINT64, const object::Object*, UINT64, UINT64)>(list->table[15]);
    copy_buffer(list.get(), committed.get(), 0, placed.get(), 0, sizeof(buffer_contents));
    namespace query = larp::gpu::query;
    const auto create_query = std::bit_cast<decltype(&query::create)>(device->table[39]);
    const object::Iid query_iid{__uuidof(ID3D12QueryHeap)};
    const D3D12_QUERY_HEAP_DESC query_desc{D3D12_QUERY_HEAP_TYPE_OCCLUSION, 1, 0};
    const object::Object* query_heap = nullptr;
    if (create_query(device, &query_desc, &query_iid, &query_heap) != S_OK || !query_heap) return false;
    const Ref queries(query_heap, release);
    const auto resolve = std::bit_cast<void (WINAPI*)(const object::Object*, const object::Object*,
        UINT, UINT, UINT, const object::Object*, UINT64)>(list->table[30]);
    resolve(list.get(), queries.get(), D3D12_QUERY_TYPE_OCCLUSION, 0, 2, committed.get(), 0);
    resolve(list.get(), queries.get(), D3D12_QUERY_TYPE_BINARY_OCCLUSION, 0, 2, committed.get(), 8);
    const std::array<UINT64, 2> query_output{query::default_samples, buffer_contents[1]};
    std::array<UINT, 8> shader_record{};
    const auto shader_handle = reinterpret_cast<UINT64>(shader_record.data());
    const auto create_srv = std::bit_cast<decltype(&larp::gpu::descriptors::create_srv)>(device->table[18]);
    create_srv(device, placed.get(), nullptr, shader_handle);
    if (!larp::gpu::descriptors::shader_view(shader_handle)) return false;
    placed.reset();
    if (close(list.get()) != S_OK) return false;

    using QueueFence = HRESULT (WINAPI*)(const object::Object*, const object::Object*, UINT64);
    const auto signal = std::bit_cast<QueueFence>(producer->table[newer ? 16 : 14]);
    const auto wait = std::bit_cast<QueueFence>(consumer->table[newer ? 17 : 15]);
    const auto execute = std::bit_cast<void (WINAPI*)(const object::Object*, UINT, const object::Object* const*)>(
        consumer->table[10]);
    const auto* recorded = list.get();
    if (wait(consumer.get(), dependency.get(), 1) != S_OK) return false;
    execute(consumer.get(), 1, &recorded);
    if (signal(consumer.get(), done.get(), 2) != S_OK ||
        reset(list.get(), allocator.get(), nullptr) != S_OK || before_gate.completed_value() != 0 || dest[0] != 0) return false;
    if (signal(producer.get(), dependency.get(), 1) != S_OK || before_gate.completed_value() != 3 || dest[0] != 0 ||
        larp::gpu::title_fence(done.get())->completed_value() != 0) return false;
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) return false;
    auto& completed = *larp::gpu::title_fence(done.get());
    const auto registered = completed.set_event_on_completion(2, event);
    InterlockedExchange64(&gate, 41);
    const auto woke = WaitForSingleObject(event, 5000);
    // On a failed wait, synchronize with the worker before stack memory
    // and the registered event go away.
    larp::gpu::drain_title_queues();
    CloseHandle(event);
    if (registered != S_OK || woke != WAIT_OBJECT_0 || dest != source || completed.completed_value() != 2 ||
        std::memcmp(committed_data, query_output.data(), sizeof(query_output)) != 0 ||
        larp::gpu::descriptors::shader_view(shader_handle)) return false;

    if (create_list(device, 0, kind, allocator.get(), nullptr, &list_iid, &raw) != S_OK) return false;
    const Ref change(raw, release);
    UINT64 copied = 8, received = 0;
    copy(list.get(), reinterpret_cast<UINT64>(&received), reinterpret_cast<UINT64>(&copied), sizeof(copied), 0);
    write(change.get(), reinterpret_cast<UINT64>(&copied), 22, 0, 0);
    if (close(list.get()) != S_OK || close(change.get()) != S_OK) return false;

    const std::array repeated{list.get(), change.get(), list.get()};
    execute(consumer.get(), static_cast<UINT>(repeated.size()), repeated.data());
    return received == 22;
}

bool check_title_descriptor_heap() {
    namespace object = larp::gpu::object;
    namespace descriptors = larp::gpu::descriptors;
    const auto* device = larp::gpu::device::title_device();
    const auto create = std::bit_cast<decltype(&descriptors::create_heap)>(device->table[14]);
    const auto copy = std::bit_cast<decltype(&descriptors::copy)>(device->table[23]);
    const auto simple = std::bit_cast<decltype(&descriptors::copy_simple)>(device->table[24]);
    const auto rtv = std::bit_cast<decltype(&descriptors::create_rtv)>(device->table[20]);
    const auto dsv = std::bit_cast<decltype(&descriptors::create_dsv)>(device->table[21]);
    const object::Iid iid{__uuidof(ID3D12DescriptorHeap)};
    using Release = UINT (WINAPI*)(const object::Object*);
    using Start = UINT64 (WINAPI*)(const object::Object*);
    const auto release = [](const object::Object* object) {
        if (object) std::bit_cast<Release>(object->table[2])(object);
    };
    using Ref = std::unique_ptr<const object::Object, decltype(release)>;

    constexpr UINT kind = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    constexpr UINT stride = 128;
    alignas(64) std::array<unsigned char, 4 * stride> memory{};
    struct {
        descriptors::HeapDesc desc;
        UINT64 address;
        UINT64 bytes;
    } description{{kind, 4, 0, 0}, reinterpret_cast<UINT64>(memory.data()), memory.size()};
    const object::Object* value = nullptr;
    if (create(device, &description.desc, &iid, &value) != S_OK) return false;
    const Ref placed(value, release);

    description.address = 0;
    if (create(device, &description.desc, &iid, &value) != S_OK) return false;
    const Ref owned(value, release);
    const auto cpu = std::bit_cast<Start>(placed->table[9]);
    const auto gpu = std::bit_cast<Start>(placed->table[10]);
    const auto base = cpu(placed.get());
    const auto other = cpu(owned.get());
    if (gpu(placed.get()) != base || base != reinterpret_cast<UINT64>(memory.data()) || other == base || other % 64) {
        return false;
    }

    rtv(device, nullptr, nullptr, base);
    dsv(device, nullptr, nullptr, base + stride);
    simple(device, 2, base + stride, base, kind);
    const UINT64 from[]{base + stride, base + 2 * stride};
    const UINT64 to[]{other, other + 2 * stride};
    copy(device, 2, to, nullptr, 2, from, nullptr, kind);
    const auto read_tag = [](UINT64 handle) {
        UINT result = 0;
        std::memcpy(&result, reinterpret_cast<const void*>(handle), sizeof(result));
        return result;
    };
    return read_tag(other) == 0x5654'5276 && read_tag(other + stride) == 0 && read_tag(other + 2 * stride) == 0x5653'4476;
}

std::atomic<UINT64> returned_slot{0};

UINT64 WINAPI test_slot_push(UINT64 slot) {
    returned_slot.store(slot, std::memory_order_release);
    return slot;
}

bool check_slot_retirement() {
    namespace slotfree = larp::gpu::slotfree;
    slotfree::DeferredReturns slots(2);
    if (!slots.defer(16, 8) || !slots.defer(32, 9) || !slots.held(16) || slots.defer(16, 8)) return false;
    if (!slots.advance(10, 4, 4).slots.empty()) return false;
    if (!slots.advance(11, 5, 4).slots.empty()) return false;
    const auto first = slots.advance(11, 7, 5);
    if (first.slots != std::vector<UINT64>{16} || first.early != 0 || !slots.held(16)) return false;
    slots.returning(16);
    if (slots.held(16) || !slots.defer(48, 12) || !slots.defer(64, 12)) return false;
    const auto overflow = slots.advance(12, 9, 8);
    if (overflow.slots != std::vector<UINT64>{32} || overflow.early != 1) return false;

    std::array<UINT, 8> descriptor{0x45495676, 0, 0x40000000};
    const auto address = reinterpret_cast<UINT64>(descriptor.data());
    slotfree::placed(test_slot_push);
    slotfree::defer(address);
    const auto* device = larp::gpu::device::title_device();
    const auto start = larp::gpu::frame::current();
    if (larp::gpu::frame::set_interval(device, nullptr, 10000000, 0, 0) != S_OK) return false;
    for (UINT index = 0; index < slotfree::frames_before_stamp; ++index) {
        if (returned_slot.load(std::memory_order_acquire) || !slotfree::held(address) || descriptor[0] != 0 ||
            larp::gpu::frame::wait(device, 0, 0, nullptr, 2, nullptr) != S_FALSE) return false;
    }
    slotfree::placed(nullptr);
    return larp::gpu::frame::current() == start + slotfree::frames_before_stamp &&
           returned_slot.load(std::memory_order_acquire) == address && !slotfree::held(address);
}

bool check_title_fence() {
    larp::gpu::TitleFence fence(2, 1);
    const HANDLE reached = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!reached) return false;

    bool correct = fence.completed_value() == 2 && fence.flags() == 1 &&
                   fence.set_event_on_completion(3, reached) == S_OK &&
                   WaitForSingleObject(reached, 0) == WAIT_TIMEOUT;
    fence.set(3);
    correct = correct && WaitForSingleObject(reached, 0) == WAIT_OBJECT_0;
    ResetEvent(reached);
    fence.set(1);
    fence.set(3);
    correct = correct && WaitForSingleObject(reached, 0) == WAIT_TIMEOUT &&
              fence.set_event_on_completion(2, reached) == S_OK &&
              WaitForSingleObject(reached, 0) == WAIT_OBJECT_0 &&
              fence.set_event_on_completion(4, nullptr) == E_NOTIMPL;
    CloseHandle(reached);
    const auto settle = [](void* context) { static_cast<larp::gpu::TitleFence*>(context)->set(4); };
    return correct && fence.set_event_on_completion(4, nullptr, settle, &fence) == S_OK &&
           fence.completed_value() == 4;
}

bool check_host_allocator_leases(const larp::gpu::Host& host) {
    constexpr auto kind = D3D12_COMMAND_LIST_TYPE_COPY;
    auto& device = *host.device.Get();
    auto first = larp::gpu::take_host_allocator(device, kind, 1);
    auto second = larp::gpu::take_host_allocator(device, kind, 1);
    if (!first || !second || first->get() == second->get()) return false;
    first->closed();
    auto reuse = larp::gpu::take_host_allocator(device, kind, 1);
    if (!reuse || first->get() != reuse->get()) return false;

    const auto held = first->get();
    auto later = larp::gpu::take_host_allocator(device, kind, 2);
    if (!later || later->get() == held || later->get() == second->get()) return false;

    reuse = std::unexpected(E_FAIL);
    first = std::unexpected(E_FAIL);
    auto recycled = larp::gpu::take_host_allocator(device, kind, 2);
    return recycled && recycled->get() == held;
}

bool check_queue(const larp::gpu::HostQueue& queue, D3D12_COMMAND_LIST_TYPE type) {
    return queue.queue && queue.queue->GetDesc().Type == type &&
           queue.fence && queue.fence->GetCompletedValue() == 0;
}

bool check_barrier_layouts() {
    constexpr std::array<UINT, 3> shape{4, 3, 1};
    constexpr UINT all_subresources = (std::numeric_limits<UINT>::max)();
    constexpr std::array<larp::gpu::SubresourceLayout, 4> entries{{
        {{all_subresources, 0, 0, 0, 0, 0}, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE},
        {{2, 0, 0, 0, 0, 0}, D3D12_BARRIER_LAYOUT_RENDER_TARGET},
        {{1, 2, 1, 2, 0, 1}, D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS},
        {{0, 0, 0, 0, 0, 0}, D3D12_BARRIER_LAYOUT_COPY_SOURCE},
    }};
    const auto layout = [&](UINT index) {
        return larp::gpu::resolve_subresource_layout(shape, D3D12_BARRIER_LAYOUT_COMMON, entries, index);
    };
    if (layout(2) != D3D12_BARRIER_LAYOUT_RENDER_TARGET ||
        layout(9) != D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS ||
        layout(0) != D3D12_BARRIER_LAYOUT_COPY_SOURCE || layout(12) ||
        larp::gpu::resolve_subresource_layout({all_subresources, 2, 1}, D3D12_BARRIER_LAYOUT_COMMON, entries, 0)) {
        return false;
    }
    const auto reading = larp::gpu::translate_texture_barrier_side(
        D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_SYNC_PIXEL_SHADING, false);
    return reading.layout == D3D12_BARRIER_LAYOUT_GENERIC_READ &&
           reading.access == (D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           reading.sync == (D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_COPY) &&
           larp::gpu::texture_layout_holds(reading.layout, D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           !larp::gpu::texture_layout_holds(*layout(2), D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           !larp::gpu::texture_layout_holds(*layout(9), D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           larp::gpu::texture_layout_holds(*layout(0), D3D12_BARRIER_ACCESS_COPY_SOURCE);
}

bool check_texture_placement(const larp::gpu::Host& host) {
    if (larp::gpu::texture_heap_usage(host)) return false;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 4;
    desc.Height = 4;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    {
        const auto texture = larp::gpu::place_streamed_texture(
            host, desc, D3D12_RESOURCE_STATE_COMMON, std::nullopt, 0);
        const auto used = larp::gpu::texture_heap_usage(host);
        if (!texture || !used || texture->bytes == 0 || used->allocation_bytes != texture->bytes ||
            used->heap_bytes < used->allocation_bytes || texture->resource->GetDesc().Width != 4) return false;
    }
    const auto released = larp::gpu::texture_heap_usage(host);
    return released && released->allocation_bytes == 0;
}

bool check_card_memory() {
    constexpr UINT64 mib = UINT64{1} << 20;
    const auto figures = larp::gpu::card_memory_figures({4096 * mib, 1000 * mib, 0, 0}, 3072 * mib);
    if (figures.system != 4096 * mib || figures.target() != 2816 * mib ||
        figures.reserve() != 256 * mib || !figures.may_grow(64 * mib, 128 * mib, 1752 * mib) ||
        figures.may_grow(64 * mib, 128 * mib, 1752 * mib + 1)) return false;

    larp::gpu::CardMemoryPlacement placement;
    const larp::gpu::CardMemoryFigures last_bytes{30, 30, 16};
    std::barrier start(8);
    std::atomic<unsigned> winners{0};
    {
        std::vector<std::jthread> workers;
        workers.reserve(8);
        for (int i = 0; i < 8; ++i) {
            workers.emplace_back([&] {
                start.arrive_and_wait();
                if (placement.reserve(last_bytes, 8)) winners.fetch_add(1, std::memory_order_relaxed);
            });
        }
    }
    if (winners.load(std::memory_order_relaxed) != 1u || placement.reserve(last_bytes, 1) ||
        placement.reserve(larp::gpu::CardMemoryFigures{30, 30, 25}, 0) ||
        placement.reserve(last_bytes, (std::numeric_limits<UINT64>::max)())) return false;
    placement.reset();
    return placement.reserve(last_bytes, 8) && placement.reserve(std::nullopt, 1);
}

bool pager_read_pending;

bool pager_read_in_flight(const void*, std::size_t) {
    return pager_read_pending;
}

bool check_pager_arena() {
    using namespace larp::gpu::pager;
    constexpr auto pages = 8;
    const auto release = [](std::byte* ptr) { VirtualFree(ptr, 0, MEM_RELEASE); };
    const std::unique_ptr<std::byte, decltype(release)> base(
        static_cast<std::byte*>(VirtualAlloc(nullptr, pages * page_size, MEM_RESERVE, PAGE_NOACCESS)), release);
    if (!base) return false;

    Arena arena(base.get(), pages * page_size, pager_read_in_flight);
    const auto budget = 4 * page_size;
    const auto first = arena.take(0, false, budget);
    const auto second = arena.take(2 * slot_size, false, budget);
    const auto third = arena.take(1, true, budget);
    const auto block = arena.take(65537, false, budget);
    if (first != base.get() || second != base.get() + slot_size || third != base.get() + page_size ||
        block != base.get() + 2 * page_size || arena.used() != budget ||
        arena.take(1, false, slot_size) != first + 3 * slot_size ||
        arena.take(65536, true, budget) || arena.give(third, 1, false)) return false;

    first[0] = std::byte{1};
    block[65536] = std::byte{2};
    pager_read_pending = true;
    if (!arena.give(block, 65537, false) || arena.used() != 2 * page_size ||
        block[65536] != std::byte{2}) return false;
    const auto resting = arena.take(65537, false, budget);
    if (resting != base.get() + 4 * page_size) return false;
    pager_read_pending = false;
    if (!arena.give(resting, 65537, false)) return false;
    const auto reused = arena.take(65537, false, budget);
    if (reused != block || reused[65536] != std::byte{0}) return false;

    return arena.give(first, 0, false) && arena.give(second, 2 * slot_size, false) &&
        arena.give(first + 3 * slot_size, 1, false) && arena.give(third, 1, true) &&
        arena.give(reused, 65537, false) && arena.used() == 0;
}

bool check_title_pager() {
    using namespace larp::gpu::pager;
    constexpr auto pages = 8;
    const auto release_base = [](std::byte* ptr) { VirtualFree(ptr, 0, MEM_RELEASE); };
    const std::unique_ptr<std::byte, decltype(release_base)> base(
        static_cast<std::byte*>(VirtualAlloc(nullptr, pages * page_size, MEM_RESERVE, PAGE_NOACCESS)), release_base);
    if (!base) return false;

    std::mutex title_mutex;
    const auto enter = [](void* lock) { static_cast<std::mutex*>(lock)->lock(); };
    const auto leave = [](void* lock) { static_cast<std::mutex*>(lock)->unlock(); };
    std::uint64_t used = 0, budget = 768ull << 20, peak = 0;
    std::uint8_t starved = 0;
    std::array<std::uint64_t, 10> categories{1ull << 20, 32ull << 20, 33ull << 20, 384ull << 20};
    const TitleCounters counters{&title_mutex, enter, leave, &used, &budget, &peak, &starved, categories};
    const TitlePagerOptions options{.asked_budget = 384ull << 20, .paused = [] { return true; }};
    const auto pager = TitlePager::open(base.get(), pages * page_size, counters, options);
    if (!pager || budget != 384ull << 20 || categories[0] != 1ull << 20 || categories[1] != 32ull << 20 ||
        categories[2] != 165 * (1ull << 20) / 10 || categories[3] != 192ull << 20) return false;

    const auto start = reinterpret_cast<std::uintptr_t>(base.get());
    ResourceMap map{3, 1, 0, 0, 0};
    std::array<ResourceChunk, 4> chunks{{{0, 0, 0}, {0, 0, 9000}, {0, 0, 65537}, {0, 0, 64}}};
    if (!pager->allocate(map, chunks) || used != 4 * page_size || peak != used || map.base != start ||
        chunks[1].destination != start + slot_size || chunks[2].destination != start + 2 * page_size ||
        chunks[3].destination != start + page_size) return false;
    pager->release(map, chunks);
    if (used != 0) return false;

    ResourceMap refused{2, 0, 0, 0, 7};
    std::array<ResourceChunk, 2> too_large{{{0, 0, 0}, {0, 0, 16 * page_size}}};
    if (pager->allocate(refused, too_large) || used != 0 || refused.base != 7) return false;

    ResourceMap trim{1, 0, 0, 0, 0};
    std::array<ResourceChunk, 1> partial{{{0, 0, 62000}}};
    if (!pager->allocate(trim, partial) || trim.base != start || used != page_size) return false;
    trim.kept_slots = 2;
    pager->release(trim, partial);
    if (used != page_size) return false;
    trim.kept_slots = 0;
    partial.front().bytes = 2 * slot_size;
    pager->release(trim, partial);
    if (used != 0) return false;

    used = budget;
    partial.front().bytes = 100;
    if (!pager->allocate(trim, partial) || used != budget + page_size) return false;
    pager->release(trim, partial);
    if (used != budget || starved) return false;
    used = 768ull << 20;
    return !pager->allocate(trim, partial) && starved == 1;
}

bool check_region_ranges() {
    larp::gpu::RegionRanges regions;
    if (regions.contains(8, 0) || regions.meets(8, 8)) return false;
    for (std::size_t base = 16; base <= 144; base += 16) {
        if (!regions.add(base, 8)) return false;
    }
    if (regions.add(17, 1) || regions.add(145, 1) ||
        !regions.contains(16, 8) || !regions.contains(144, 8) ||
        regions.contains(24, 0) || regions.contains(148, 8) ||
        regions.meets(24, 8) || !regions.meets(23, 0) || !regions.meets(143, 2)) {
        return false;
    }
    const auto parts = regions.parts(133, 149);
    constexpr auto max = (std::numeric_limits<std::size_t>::max)();
    return parts == std::vector<larp::gpu::RegionRanges::Range>{{133, 136}, {144, 149}} &&
           regions.add(max - 3, 10) && regions.contains(max - 1, 4);
}

bool check_descriptor_slots(const larp::gpu::Host& host) {
    larp::gpu::DynamicDescriptorSlots slots(10, 4);
    auto resource = larp::gpu::create_upload_buffer(host, 1);
    if (!resource || slots.take(0) || slots.take(1) != 10u || slots.take(3) != 11u ||
        !slots.keep(10, *resource) || slots.take(1)) return false;

    const auto retired = slots.release(10, 1);
    if (retired.size() != 1 || retired.front().Get() != resource->Get() ||
        slots.keep(10, *resource) ||
        !slots.release(13, (std::numeric_limits<UINT>::max)()).empty()) return false;

    // The free slots at 13 and 10 cannot form a run across the heap boundary.
    if (slots.take(2)) return false;
    if (!slots.release(11, 1).empty() || slots.take(2) != 10u) return false;
    return slots.take(1) == 13u && !slots.take(1);
}

bool submit_and_wait(const larp::gpu::HostQueue& queue, ID3D12CommandList& list) {
    ID3D12CommandList* const lists[]{&list};
    queue.queue->ExecuteCommandLists(1, lists);
    if (FAILED(queue.queue->Signal(queue.fence.Get(), 1))) return false;
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    UINT64 completed = queue.fence->GetCompletedValue();
    while (completed == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
        completed = queue.fence->GetCompletedValue();
    }
    return completed == 1;
}

bool submit_title_texture_copy(const larp::gpu::object::Object* dest, const larp::gpu::object::Object* source) {
    using larp::gpu::object::Iid;
    using larp::gpu::object::Object;
    using Release = UINT (WINAPI*)(const Object*);
    const auto release = [](const Object* value) {
        if (value) std::bit_cast<Release>(value->table[2])(value);
    };
    using Ref = std::unique_ptr<const Object, decltype(release)>;
    const auto* device = larp::gpu::device::title_device();
    const auto create_queue = std::bit_cast<decltype(&larp::gpu::create_title_queue)>(device->table[8]);
    const auto create_allocator = std::bit_cast<decltype(&larp::gpu::create_title_allocator)>(device->table[9]);
    const auto create_list = std::bit_cast<decltype(&larp::gpu::create_title_list)>(device->table[12]);
    const auto desc = larp::gpu::TitleQueueDesc{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 1};
    const Iid queue_iid{__uuidof(ID3D12CommandQueue)};
    const Iid allocator_iid{__uuidof(ID3D12CommandAllocator)};
    const Iid list_iid{__uuidof(ID3D12GraphicsCommandList)};
    const Object* value = nullptr;
    if (create_queue(device, &desc, &queue_iid, &value) != S_OK) return false;
    const Ref queue(value, release);
    if (create_allocator(device, desc.kind, &allocator_iid, &value) != S_OK) return false;
    const Ref allocator(value, release);
    if (create_list(device, 0, desc.kind, allocator.get(), nullptr, &list_iid, &value) != S_OK) return false;
    const Ref list(value, release);

    const auto copy = std::bit_cast<void (WINAPI*)(const Object*, const Object*, const Object*)>(list->table[17]);
    const auto close = std::bit_cast<HRESULT (WINAPI*)(const Object*)>(list->table[9]);
    const auto execute = std::bit_cast<void (WINAPI*)(const Object*, UINT, const Object* const*)>(queue->table[10]);
    alignas(128) std::array<unsigned char, 128> record{};
    const auto handle = reinterpret_cast<UINT64>(record.data());
    const auto create_rtv = std::bit_cast<decltype(&larp::gpu::descriptors::create_rtv)>(device->table[20]);
    const auto clear = std::bit_cast<void (WINAPI*)(const Object*, UINT64, const float*, UINT, const D3D12_RECT*)>(
        list->table[52]);
    constexpr float color[]{1.0f, 0.0f, 1.0f, 1.0f};
    create_rtv(device, source, nullptr, handle);
    clear(list.get(), handle, color, 0, nullptr);

    D3D12_RESOURCE_BARRIER split{};
    split.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    split.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
    split.Transition = {reinterpret_cast<ID3D12Resource*>(const_cast<Object*>(source)), 1,
                        D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
    const auto legacy = std::bit_cast<UINT (WINAPI*)(const Object*, UINT, const D3D12_RESOURCE_BARRIER*)>(list->table[26]);
    if (legacy(list.get(), 1, &split) != 0) return false;

    D3D12_TEXTURE_BARRIER enhanced{
        D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_SYNC_PIXEL_SHADING,
        D3D12_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_ACCESS_SHADER_RESOURCE,
        D3D12_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE,
        split.Transition.pResource, {1, 0, 0, 0, 0, 0}, D3D12_TEXTURE_BARRIER_FLAG_NONE,
    };
    if (larp::gpu::device::newer()) {
        D3D12_BARRIER_GROUP group{};
        group.Type = D3D12_BARRIER_TYPE_TEXTURE;
        group.NumBarriers = 1;
        group.pTextureBarriers = &enhanced;
        const auto barriers = std::bit_cast<void (WINAPI*)(const Object*, UINT, const D3D12_BARRIER_GROUP*)>(list->table[146]);
        barriers(list.get(), 1, &group);
    } else {
        split.Flags = D3D12_RESOURCE_BARRIER_FLAG_END_ONLY;
        if (legacy(list.get(), 1, &split) != 0) return false;
    }
    if (larp::gpu::device::newer()) {
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = reinterpret_cast<ID3D12Resource*>(const_cast<Object*>(dest));
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = reinterpret_cast<ID3D12Resource*>(const_cast<Object*>(source));
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        constexpr D3D12_BOX box{0, 0, 0, 4, 4, 1};
        const auto copy_region = std::bit_cast<void (WINAPI*)(const Object*, const D3D12_TEXTURE_COPY_LOCATION*,
            UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*, UINT)>(list->table[85]);
        copy_region(list.get(), &to, 0, 0, 0, &from, &box, 0);
    } else {
        copy(list.get(), dest, source);
    }
    if (close(list.get()) != S_OK) return false;
    execute(queue.get(), 1, &value);
    if (!larp::gpu::device::newer()) return true;

    const auto reset = std::bit_cast<HRESULT (WINAPI*)(const Object*, const Object*, const Object*)>(list->table[10]);
    if (reset(list.get(), allocator.get(), nullptr) != S_OK) return false;
    namespace resources = larp::gpu::resource;
    const auto at_address = std::bit_cast<decltype(&resources::create_at_address)>(device->table[133]);
    const Iid buffer_iid{__uuidof(ID3D12Resource)};
    std::array<UINT, 32> upload{}, readback{};
    readback.fill(0xfeedface);
    for (UINT row = 0; row < 4; ++row) {
        for (UINT x = 0; x < 4; ++x) upload[row * 8 + x] = 0xff0000ffu | (row << 8) | (x << 16);
    }
    resources::ResourceDesc buffer_desc{};
    buffer_desc.dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.width = sizeof(upload);
    if (at_address(device, reinterpret_cast<UINT64>(upload.data()), &buffer_desc, 0, nullptr, &buffer_iid, &value) != S_OK) {
        return false;
    }
    const Ref upload_buffer(value, release);
    if (at_address(device, reinterpret_cast<UINT64>(readback.data()), &buffer_desc, 0, nullptr, &buffer_iid, &value) != S_OK) {
        return false;
    }
    const Ref readback_buffer(value, release);

    D3D12_TEXTURE_COPY_LOCATION texture_location{};
    texture_location.pResource = reinterpret_cast<ID3D12Resource*>(const_cast<Object*>(source));
    texture_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION upload_location{};
    upload_location.pResource = reinterpret_cast<ID3D12Resource*>(const_cast<Object*>(upload_buffer.get()));
    upload_location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    upload_location.PlacedFootprint = {0, {DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4, 1, 32}};
    auto readback_location = upload_location;
    readback_location.pResource = reinterpret_cast<ID3D12Resource*>(const_cast<Object*>(readback_buffer.get()));
    const auto copy_footprint = std::bit_cast<void (WINAPI*)(const Object*, const D3D12_TEXTURE_COPY_LOCATION*,
        UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*)>(list->table[16]);
    copy_footprint(list.get(), &texture_location, 0, 0, 0, &upload_location, nullptr);
    copy_footprint(list.get(), &readback_location, 0, 0, 0, &texture_location, nullptr);
    if (close(list.get()) != S_OK) return false;
    value = list.get();
    execute(queue.get(), 1, &value);

    for (UINT row = 0; row < 4; ++row) {
        for (UINT x = 0; x < 8; ++x) {
            const UINT expected = x < 4 ? upload[row * 8 + x] : 0xfeedface;
            if (readback[row * 8 + x] != expected) return false;
        }
    }
    return true;
}

bool check_mirrored_descriptors(const larp::gpu::object::Object* texture_object) {
    namespace object = larp::gpu::object;
    namespace resources = larp::gpu::resource;
    namespace descriptors = larp::gpu::descriptors;
    using Microsoft::WRL::ComPtr;
    using Release = UINT (WINAPI*)(const object::Object*);
    const auto release = [](const object::Object* value) {
        if (value) std::bit_cast<Release>(value->table[2])(value);
    };
    using Ref = std::unique_ptr<const object::Object, decltype(release)>;
    const auto host = larp::gpu::title_host();
    if (!host) return false;
    auto& device = *(*host)->device.Get();
    const auto* title = larp::gpu::device::title_device();
    const auto view_heap = std::bit_cast<decltype(&descriptors::create_heap)>(title->table[14]);
    const auto at_address = std::bit_cast<decltype(&resources::create_at_address)>(title->table[133]);
    const auto srv = std::bit_cast<decltype(&descriptors::create_srv)>(title->table[18]);
    const auto cbv = std::bit_cast<decltype(&descriptors::create_cbv)>(title->table[17]);
    const auto sampler = std::bit_cast<decltype(&descriptors::create_sampler_x)>(title->table[61]);
    const object::Iid heap_id{__uuidof(ID3D12DescriptorHeap)};
    const object::Iid buffer_id{__uuidof(ID3D12Resource)};
    struct HeapInput {
        descriptors::HeapDesc desc;
        UINT64 address = 0;
        UINT64 size = 0;
    };
    constexpr HeapInput view_desc{{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3, 1, 0}};
    constexpr HeapInput sampler_desc{{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 1, 1, 0}};
    const object::Object* output = nullptr;
    if (view_heap(title, &view_desc.desc, &heap_id, &output) != S_OK) return false;
    const Ref views(output, release);
    if (view_heap(title, &sampler_desc.desc, &heap_id, &output) != S_OK) return false;
    const Ref samplers(output, release);
    UINT cpu_value = 23;
    const resources::ResourceDesc buffer_desc{D3D12_RESOURCE_DIMENSION_BUFFER, 0, sizeof(cpu_value)};
    if (at_address(title, reinterpret_cast<UINT64>(&cpu_value), &buffer_desc, 0, nullptr, &buffer_id, &output) != S_OK) {
        return false;
    }
    const Ref cpu_buffer(output, release);
    const auto base = std::bit_cast<UINT64 (WINAPI*)(const object::Object*)>(views->table[9]);
    const auto view = base(views.get());

    D3D12_SHADER_RESOURCE_VIEW_DESC texture_srv{};
    texture_srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    texture_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    texture_srv.Texture2D.MipLevels = 1;
    auto texture_words = std::bit_cast<std::array<UINT, 10>>(texture_srv);
    srv(title, texture_object, texture_words.data(), view);

    D3D12_SHADER_RESOURCE_VIEW_DESC raw_srv{};
    raw_srv.Format = DXGI_FORMAT_R32_TYPELESS;
    raw_srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    raw_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    raw_srv.Buffer.NumElements = 1;
    raw_srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    const auto raw_words = std::bit_cast<std::array<UINT, 10>>(raw_srv);
    srv(title, cpu_buffer.get(), raw_words.data(), view + 32);

    alignas(256) UINT addend = 7;
    const auto address = reinterpret_cast<UINT64>(&addend);
    const std::array<UINT, 4> constant_words{static_cast<UINT>(address), static_cast<UINT>(address >> 32), sizeof(addend), 0};
    cbv(title, constant_words.data(), view + 64);
    std::array<UINT, 27> sampler_words{};
    sampler_words[6] = sampler_words[7] = sampler_words[8] = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler_words[16] = D3D12_COMPARISON_FUNC_NEVER;
    sampler(title, sampler_words.data(), base(samplers.get()));

    constexpr char shader[] = R"(
Texture2D<float4> image : register(t0);
ByteAddressBuffer numbers : register(t1);
ByteAddressBuffer strides : register(t2);
cbuffer Constants : register(b0) { uint extra; };
SamplerState sample_image : register(s0);
RWByteAddressBuffer result : register(u0);
[numthreads(1,1,1)] void main() {
    float red = image.SampleLevel(sample_image, float2(0.25, 0.25), 0).r;
    result.Store(0, numbers.Load(0) + strides.Load(4) + extra + uint(red * 255.0 + 0.5));
}
)";
    ComPtr<ID3DBlob> code, error;
    if (FAILED(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "main", "cs_5_1",
                         0, 0, code.GetAddressOf(), error.GetAddressOf()))) return false;
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, 2},
        {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, 0},
    };
    D3D12_ROOT_PARAMETER parameters[4]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[0].DescriptorTable = {2, ranges};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, ranges + 2};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[2].Descriptor = {0, 0};
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[3].Descriptor = {2, 0};
    const auto root = larp::gpu::root::create_host_signature(device, parameters);
    if (!root) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
    pipeline_desc.pRootSignature = root->Get();
    pipeline_desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
    const auto pipeline = larp::gpu::create_compute_pipeline(device, pipeline_desc);
    if (!pipeline) return false;

    constexpr D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                        D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 4;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ComPtr<ID3D12Resource> target;
    if (FAILED(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                              nullptr, IID_PPV_ARGS(target.GetAddressOf())))) return false;
    const auto readback = larp::gpu::create_readback_buffer(**host, 4);
    const auto texture = resources::host_texture(texture_object);
    if (!readback || !texture) return false;

    const auto title_allocator = std::bit_cast<decltype(&larp::gpu::create_title_allocator)>(title->table[9]);
    const auto title_list = std::bit_cast<decltype(&larp::gpu::create_title_list)>(title->table[12]);
    const object::Iid allocator_iid{__uuidof(ID3D12CommandAllocator)};
    const object::Iid list_iid{__uuidof(ID3D12GraphicsCommandList)};
    if (title_allocator(title, D3D12_COMMAND_LIST_TYPE_DIRECT, &allocator_iid, &output) != S_OK) return false;
    const Ref title_alloc(output, release);
    if (title_list(title, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, title_alloc.get(), nullptr, &list_iid, &output) != S_OK) {
        return false;
    }
    const Ref command(output, release);
    const auto set_heaps = std::bit_cast<void (WINAPI*)(const object::Object*, UINT, const object::Object* const*)>(
        command->table[32]);
    const object::Object* const title_heaps[]{samplers.get(), views.get()};
    set_heaps(command.get(), 2, title_heaps);
    const auto close = std::bit_cast<HRESULT (WINAPI*)(const object::Object*)>(command->table[9]);
    const auto reset = std::bit_cast<HRESULT (WINAPI*)(const object::Object*, const object::Object*, const object::Object*)>(
        command->table[10]);
    if (close(command.get()) != S_OK) return false;
    auto recorded = larp::gpu::take_title_list(command.get());
    if (reset(command.get(), title_alloc.get(), nullptr) != S_OK) return false;

    const auto dispatch = [&](UINT expected) {
        const auto bound_views = descriptors::bind_shader_heap(recorded.heaps[0].get());
        const auto bound_samplers = descriptors::bind_shader_heap(recorded.heaps[1].get());
        if (!bound_views || !bound_samplers) return false;
        const auto limits = descriptors::shader_heap_limits();
        if (bound_views->heap->GetDesc().NumDescriptors != limits.views ||
            bound_samplers->heap->GetDesc().NumDescriptors != limits.samplers ||
            bound_views->mirrored != 3 || bound_samplers->mirrored != 1 ||
            bound_views->staged_base != limits.title_end + 1 + (1u << 17) ||
            !bound_views->slot_strides || !bound_views->slot_shifts || !bound_views->dynamic_slots ||
            bound_samplers->dynamic_slots) return false;
        const auto dynamic = bound_views->dynamic_slots->take(1);
        if (!dynamic || *dynamic < limits.title_end + 2 || *dynamic >= bound_views->staged_base ||
            !bound_views->dynamic_slots->release(*dynamic, 1).empty()) return false;

        constexpr auto queue_type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ComPtr<ID3D12CommandAllocator> allocator;
        if (FAILED(device.CreateCommandAllocator(queue_type, IID_PPV_ARGS(allocator.GetAddressOf())))) return false;
        const auto native = larp::gpu::create_closed_list(device, queue_type);
        if (!native || FAILED((*native)->Reset(allocator.Get(), pipeline->Get()))) return false;
        auto& list = *native->Get();
        const auto bracket = larp::gpu::bracket_texture(*(*texture)->texture.Get(), {}, D3D12_BARRIER_LAYOUT_RENDER_TARGET,
                                                       D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
        D3D12_BARRIER_GROUP group{};
        group.Type = D3D12_BARRIER_TYPE_TEXTURE;
        group.NumBarriers = 1;
        group.pTextureBarriers = &bracket[0];
        list.Barrier(1, &group);
        ID3D12DescriptorHeap* const heaps[]{bound_views->heap, bound_samplers->heap};
        list.SetDescriptorHeaps(2, heaps);
        list.SetComputeRootSignature(root->Get());
        const auto gpu_view = bound_views->title_gpu(view);
        const auto gpu_sampler = bound_samplers->title_gpu(base(samplers.get()));
        if (!gpu_view || !gpu_sampler || bound_views->title_gpu(view + 1) || bound_views->title_gpu(view + 96)) return false;
        list.SetComputeRootDescriptorTable(0, *gpu_view);
        list.SetComputeRootDescriptorTable(1, *gpu_sampler);
        list.SetComputeRootUnorderedAccessView(2, target->GetGPUVirtualAddress());
        list.SetComputeRootShaderResourceView(3, bound_views->slot_strides);
        list.Dispatch(1, 1, 1);
        group.pTextureBarriers = &bracket[1];
        list.Barrier(1, &group);
        D3D12_RESOURCE_BARRIER target_barrier{};
        target_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        target_barrier.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
        list.ResourceBarrier(1, &target_barrier);
        list.CopyBufferRegion(readback->Get(), 0, target.Get(), 0, 4);
        std::swap(target_barrier.Transition.StateBefore, target_barrier.Transition.StateAfter);
        list.ResourceBarrier(1, &target_barrier);
        if (FAILED(list.Close()) || FAILED(larp::gpu::submit_host_list((*host)->direct, list))) return false;
        constexpr D3D12_RANGE read{0, 4}, empty{0, 0};
        void* data = nullptr;
        if (FAILED((*readback)->Map(0, &read, &data))) return false;
        UINT actual = 0;
        std::memcpy(&actual, data, sizeof(actual));
        (*readback)->Unmap(0, &empty);
        return actual == expected;
    };
    if (!dispatch(286)) return false;
    addend = 8;
    cpu_value = 24;
    auto buffer_words = std::bit_cast<std::array<UINT, 14>>(buffer_desc);
    const auto placed_srv = std::bit_cast<decltype(&descriptors::create_placed_srv)>(title->table[70]);
    std::array<UINT, 16> placed_words{};
    std::copy(raw_words.begin(), raw_words.end(), placed_words.begin());
    const auto buffer_address = reinterpret_cast<UINT64>(&cpu_value);
    placed_words[10] = static_cast<UINT>(buffer_address);
    placed_words[11] = static_cast<UINT>(buffer_address >> 32);
    placed_srv(title, buffer_words.data(), placed_words.data(), view + 32);
    resources::ResourceDesc texture_desc{};
    const auto get_desc = std::bit_cast<void (WINAPI*)(const object::Object*, resources::ResourceDesc*)>(texture_object->table[10]);
    const auto gpu_address = std::bit_cast<UINT64 (WINAPI*)(const object::Object*)>(texture_object->table[11]);
    get_desc(texture_object, &texture_desc);
    const auto texture_address = gpu_address(texture_object);
    auto texture_desc_words = std::bit_cast<std::array<UINT, 14>>(texture_desc);
    std::copy(texture_words.begin(), texture_words.end(), placed_words.begin());
    placed_words[10] = static_cast<UINT>(texture_address);
    placed_words[11] = static_cast<UINT>(texture_address >> 32);
    placed_srv(title, texture_desc_words.data(), placed_words.data(), view);
    return dispatch(288);
}

bool check_texture_barriers() {
    namespace object = larp::gpu::object;
    namespace resources = larp::gpu::resource;
    const auto runtime = larp::gpu::title_host();
    if (!runtime) return false;
    const auto& host = **runtime;
    auto& device = *host.device.Get();
    const auto* title = larp::gpu::device::title_device();
    const auto committed = std::bit_cast<decltype(&resources::create_committed)>(title->table[27]);
    const object::Iid iid{__uuidof(ID3D12Resource)};
    using Release = UINT (WINAPI*)(const object::Object*);
    const auto release = [](const object::Object* object) {
        if (object) std::bit_cast<Release>(object->table[2])(object);
    };
    using Ref = std::unique_ptr<const object::Object, decltype(release)>;
    constexpr D3D12_HEAP_PROPERTIES memory{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                           D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    constexpr auto state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    const resources::ResourceDesc title_desc{
        D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, 4, 4, 1, 2, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, 0,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
    };
    const object::Object* value = nullptr;
    if (committed(title, &memory, 0, &title_desc, state, nullptr, &iid, &value) != S_OK) return false;
    const Ref source(value, release);
    if (committed(title, &memory, 0, &title_desc, state, nullptr, &iid, &value) != S_OK) return false;
    const Ref dest(value, release);
    const auto src_texture = resources::host_texture(source.get());
    const auto dst_texture = resources::host_texture(dest.get());
    if (!src_texture || !dst_texture) return false;
    auto& resource = *(*dst_texture)->texture.Get();
    const auto desc = resource.GetDesc();

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 size = 0;
    device.GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &size);
    const auto readback = larp::gpu::create_readback_buffer(host, size);
    if (!readback) return false;

    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    if (FAILED(device.CreateCommandAllocator(type, IID_PPV_ARGS(allocator.GetAddressOf())))) return false;
    const auto list = larp::gpu::create_closed_list(device, type);
    if (!list || FAILED((*list)->Reset(allocator.Get(), nullptr))) return false;
    if (!submit_title_texture_copy(dest.get(), source.get())) return false;
    if (larp::gpu::device::newer() && !check_mirrored_descriptors(dest.get())) return false;
    const auto& layouts = (*src_texture)->subresources;
    if (layouts.size() != 2 || layouts[0] != D3D12_BARRIER_LAYOUT_RENDER_TARGET ||
        layouts[1] != D3D12_BARRIER_LAYOUT_GENERIC_READ) return false;


    const auto bracket = larp::gpu::bracket_texture(resource, {}, D3D12_BARRIER_LAYOUT_RENDER_TARGET,
                                                   D3D12_BARRIER_ACCESS_COPY_SOURCE);
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = 1;
    group.pTextureBarriers = &bracket[0];
    (*list)->Barrier(1, &group);
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = &resource;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = readback->Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;
    (*list)->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    group.pTextureBarriers = &bracket[1];
    (*list)->Barrier(1, &group);
    if (FAILED((*list)->Close()) || FAILED(larp::gpu::submit_host_list(host.direct, *list->Get()))) return false;

    void* data = nullptr;
    const D3D12_RANGE bytes{0, size};
    if (FAILED((*readback)->Map(0, &bytes, &data))) return false;
    constexpr std::array<UINT32, 4> expected{0xffff00ff, 0xffff00ff, 0xffff00ff, 0xffff00ff};
    const auto* pixels = static_cast<const std::byte*>(data) + footprint.Offset;
    bool match = true;
    for (UINT row = 0; row < desc.Height; ++row) {
        if (std::memcmp(pixels + row * footprint.Footprint.RowPitch, expected.data(), sizeof(expected)) != 0) {
            match = false;
            break;
        }
    }
    constexpr D3D12_RANGE empty{0, 0};
    (*readback)->Unmap(0, &empty);
    return match;
}

bool copy_buffer(const larp::gpu::Host& host) {
    constexpr std::array<UINT32, 4> expected{1, 0x12345678, 0, 0xffffffff};
    constexpr SIZE_T size = sizeof(expected);
    auto upload = larp::gpu::create_upload_buffer(host, size);
    auto readback = larp::gpu::create_readback_buffer(host, size);
    if (!upload || !readback) return false;

    void* data = nullptr;
    constexpr D3D12_RANGE empty{0, 0};
    constexpr D3D12_RANGE buffer_range{0, size};
    if (FAILED((*upload)->Map(0, &empty, &data))) return false;
    std::memcpy(data, expected.data(), size);
    (*upload)->Unmap(0, &buffer_range);

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_COPY;
    if (FAILED(host.device->CreateCommandAllocator(type, IID_PPV_ARGS(allocator.GetAddressOf())))) return false;
    const auto list = larp::gpu::create_closed_list(*host.device.Get(), type);
    if (!list || FAILED((*list)->Reset(allocator.Get(), nullptr))) return false;
    (*list)->CopyBufferRegion(readback->Get(), 0, upload->Get(), 0, size);
    if (FAILED((*list)->Close())) return false;

    if (!submit_and_wait(host.copy, *list->Get())) return false;

    if (FAILED((*readback)->Map(0, &buffer_range, &data))) return false;
    const bool match = std::memcmp(data, expected.data(), size) == 0;
    (*readback)->Unmap(0, &empty);
    return match;
}

bool check_sparse_buffers(const larp::gpu::Host& host) {
    using namespace larp::gpu;
    constexpr auto tile = sparse::tile_size;
    auto buffer = sparse::Buffer::create(host, 3 * tile + 1, tile, D3D12_RESOURCE_STATE_COMMON,
                                         sparse::BufferClass::positions);
    if (!buffer && buffer.error() == DXGI_ERROR_UNSUPPORTED) {
        std::puts("SKIP: tiled resources unavailable");
        return true;
    }
    if (!buffer || (*buffer)->width() != 4 * tile || (*buffer)->span(4 * tile, 1)) return false;

    const auto upload = create_upload_buffer(host, 2 * tile);
    const auto readback = create_readback_buffer(host, 2 * tile);
    if (!upload || !readback) return false;

    D3D12_RANGE empty{0, 0};
    D3D12_RANGE bytes{0, 2 * tile};
    void* data = nullptr;
    if (FAILED((*upload)->Map(0, &empty, &data))) return false;
    std::memset(data, 0xe9, tile);
    std::memset(static_cast<unsigned char*>(data) + tile, 0x31, tile);
    (*upload)->Unmap(0, &bytes);

    const auto submit = [&](const HostQueue& queue, auto&& record) {
        const auto type = queue.queue->GetDesc().Type;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        if (FAILED(host.device->CreateCommandAllocator(type, IID_PPV_ARGS(allocator.GetAddressOf())))) return false;
        const auto list = create_closed_list(*host.device.Get(), type);
        if (!list || FAILED((*list)->Reset(allocator.Get(), nullptr))) return false;
        record(*list->Get());
        return SUCCEEDED((*list)->Close()) && SUCCEEDED(submit_host_list(queue, *list->Get()));
    };

    {
        const auto cancelled = (*buffer)->span(0, tile);
        if (!cancelled || (*buffer)->residency().reserved_chunks != 1) return false;
    }
    if ((*buffer)->residency().reserved_chunks != 0) return false;

    auto surviving = (*buffer)->span(tile, 0);
    if (!surviving) return false;
    {
        auto pin = (*buffer)->span(2 * tile - 1, 2);
        if (!pin) return false;
        const auto pending = (*buffer)->residency();
        if (pending.reserved_chunks != 2 || pending.mapped_chunks != 0) return false;
        if (!submit(host.copy, [&](ID3D12GraphicsCommandList& list) {
                list.CopyBufferRegion(&(*buffer)->resource(), tile, upload->Get(), 0, 2 * tile);
            }) || (*buffer)->residency().mapped_chunks != 2) return false;
        if (!submit(host.compute, [&](ID3D12GraphicsCommandList& list) {
                list.CopyBufferRegion(readback->Get(), 0, &(*buffer)->resource(), tile, 2 * tile);
            })) return false;

        if (FAILED((*readback)->Map(0, &bytes, &data))) return false;
        const auto* read = static_cast<const unsigned char*>(data);
        const bool same = std::all_of(read, read + tile, [](auto byte) { return byte == 0xe9; }) &&
            std::all_of(read + tile, read + 2 * tile, [](auto byte) { return byte == 0x31; });
        (*readback)->Unmap(0, &empty);
        if (!same) return false;
    }

    const auto no_commands = [](ID3D12GraphicsCommandList&) {};
    std::this_thread::sleep_for(std::chrono::milliseconds(2010));
    if (!submit(host.direct, no_commands)) return false;
    const auto resident = (*buffer)->residency();
    if (resident.reserved_chunks != 1 || resident.mapped_chunks != 1) return false;

    surviving = std::unexpected(E_FAIL);
    buffer = std::unexpected(E_FAIL);
    const auto before = host.tiles_fence->GetCompletedValue();
    return submit(host.direct, no_commands) && host.tiles_fence->GetCompletedValue() == before + 1;
}

bool check_heap_feed(const larp::gpu::Host& host) {
    using namespace larp::gpu;
    constexpr auto size = 32;
    std::array<unsigned char, size> memory{};
    memory.fill(1);
    const auto base = reinterpret_cast<std::uintptr_t>(memory.data());
    auto feed = heapfeed::Feed::create(host, base, size);
    if (!feed) return false;

    const std::array<RegionRanges::Range, 1> owned{{{base + 8, base + 16}}};
    (*feed)->cards_own(owned);
    memory.fill(2);
    if (FAILED((*feed)->written(base + 4, 16))) return false;
    memory.fill(3);
    if (FAILED((*feed)->written(base + 6, 12))) return false;
    memory.fill(4);
    if (FAILED((*feed)->flush())) return false;

    const auto readback = create_readback_buffer(host, size);
    const auto list = create_closed_list(*host.device.Get(), D3D12_COMMAND_LIST_TYPE_COPY);
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    if (!readback || !list || FAILED(host.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY,
        IID_PPV_ARGS(allocator.GetAddressOf()))) || FAILED((*list)->Reset(allocator.Get(), nullptr))) return false;
    (*list)->CopyBufferRegion(readback->Get(), 0, (*feed)->buffer(), 0, size);
    if (FAILED((*list)->Close()) || FAILED(submit_host_list(host.copy, *list->Get()))) return false;
    const D3D12_RANGE range{0, size};
    void* data = nullptr;
    if (FAILED((*readback)->Map(0, &range, &data))) return false;
    const std::array<unsigned char, size> expected{
        1, 1, 1, 1, 2, 2, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1,
        3, 3, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    };
    const bool match = std::memcmp(data, expected.data(), size) == 0;
    const D3D12_RANGE no_writes{0, 0};
    (*readback)->Unmap(0, &no_writes);
    return match;
}

bool check_debug_messages(ID3D12Device* device, bool required) {
    Microsoft::WRL::ComPtr<ID3D12InfoQueue> messages;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(messages.GetAddressOf())))) {
        std::puts("D3D12 debug message queue unavailable");
        return !required;
    }

    for (UINT64 index = 0; index < messages->GetNumStoredMessages(); ++index) {
        SIZE_T size = 0;
        if (FAILED(messages->GetMessage(index, nullptr, &size))) return false;
        const auto buffer = std::make_unique<std::byte[]>(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.get());
        if (FAILED(messages->GetMessage(index, message, &size))) return false;
        if (message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
            message->Severity == D3D12_MESSAGE_SEVERITY_ERROR) {
            std::fprintf(stderr, "D3D12: %s\n", message->pDescription);
            return false;
        }
    }
    return true;
}

} // namespace

int main() {
    if constexpr (larp::tracy::ON) larp::tracy::wait_for_profiler();
    wchar_t require[2]{};
    const bool require_validation = GetEnvironmentVariableW(L"LARP_GPU_REQUIRE_VALIDATION", require, 2) == 1
        && require[0] == L'1';
    bool gbv = false;
    Microsoft::WRL::ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf())))) {
        debug->EnableDebugLayer();
        Microsoft::WRL::ComPtr<ID3D12Debug1> validation;
        if (SUCCEEDED(debug.As(&validation))) {
            validation->SetEnableGPUBasedValidation(TRUE);
            gbv = true;
        }
    }

    if (require_validation && !gbv) {
        std::fputs("FAIL: D3D12 GPU-based validation unavailable\n", stderr);
        return 1;
    }

    const auto host = larp::gpu::create_host();
    if (!host) {
        std::fprintf(stderr, "FAIL: create_host returned 0x%08lx\n", static_cast<unsigned long>(host.error()));
        return 1;
    }
    if (!check_queue(host->direct, D3D12_COMMAND_LIST_TYPE_DIRECT) ||
        !check_queue(host->compute, D3D12_COMMAND_LIST_TYPE_DIRECT) ||
        !check_queue(host->copy, D3D12_COMMAND_LIST_TYPE_COPY) ||
        !host->tiles_fence || host->tiles_fence->GetCompletedValue() != 0 ||
        host->rtv_descriptor_size == 0) {
        std::fputs("FAIL: unexpected queue, fence, or descriptor state\n", stderr);
        return 1;
    }
    if (!check_host_allocator_leases(*host)) {
        std::fputs("FAIL: frame-scoped command allocator leases\n", stderr);
        return 1;
    }
    if (!copy_buffer(*host)) {
        std::fputs("FAIL: GPU buffer copy\n", stderr);
        return 1;
    }
    if (!check_barrier_layouts()) {
        std::fputs("FAIL: barrier layouts\n", stderr);
        return 1;
    }
    if (!check_texture_placement(*host)) {
        std::fputs("FAIL: GPU texture placement\n", stderr);
        return 1;
    }
    if (!check_texture_barriers()) {
        std::fputs("FAIL: GPU texture barriers and readback\n", stderr);
        return 1;
    }
    if (!check_card_memory()) {
        std::fputs("FAIL: GPU memory budget\n", stderr);
        return 1;
    }
    if (!check_sparse_buffers(*host)) {
        std::fputs("FAIL: sparse buffer tile residency and cross-queue readback\n", stderr);
        return 1;
    }
    if (!check_heap_feed(*host)) {
        std::fputs("FAIL: graphics heap feed snapshots and readback\n", stderr);
        return 1;
    }
    if (!check_pager_arena()) {
        std::fputs("FAIL: streaming pager arena\n", stderr);
        return 1;
    }
    if (!check_title_pager()) {
        std::fputs("FAIL: resource map allocation, rollback and title budget accounting\n", stderr);
        return 1;
    }
    if (!check_region_ranges()) {
        std::fputs("FAIL: graphics region ranges\n", stderr);
        return 1;
    }
    if (!check_title_device() || !check_title_dxgi() || !check_title_root_signature() ||
        !check_title_command_signature()) {
        std::fputs("FAIL: title device, DXGI, root signature, command signature, or fence ABI\n", stderr);
        return 1;
    }
    if (!check_title_resource_layouts()) {
        std::fputs("FAIL: console resource footprints\n", stderr);
        return 1;
    }
    if (!check_title_frame_and_allocator()) {
        std::fputs("FAIL: title frame pacing and allocator ABI\n", stderr);
        return 1;
    }
    if (!check_title_memory_copy() || !check_title_queue(false) || !check_title_queue(true)) {
        std::fputs("FAIL: title queues and command-list memory operations\n", stderr);
        return 1;
    }
    if (!check_texture_barriers()) {
        std::fputs("FAIL: GPU enhanced barrier submission and readback\n", stderr);
        return 1;
    }
    if (!larp::gpu::smoke::check_query_samples()) {
        std::fputs("FAIL: measured title occlusion queries\n", stderr);
        return 1;
    }
    if (!check_title_descriptor_heap()) {
        std::fputs("FAIL: title descriptor heap and descriptor copies\n", stderr);
        return 1;
    }
    if (!check_slot_retirement()) {
        std::fputs("FAIL: descriptor slot retirement\n", stderr);
        return 1;
    }
    if (!check_title_fence()) {
        std::fputs("FAIL: title fence notifications\n", stderr);
        return 1;
    }
    if (!check_descriptor_slots(*host)) {
        std::fputs("FAIL: dynamic descriptor slots\n", stderr);
        return 1;
    }
    const auto title_host = larp::gpu::title_host();
    if (!title_host || !check_debug_messages(host->device.Get(), gbv) ||
        !check_debug_messages((*title_host)->device.Get(), gbv)) {
        std::fputs("FAIL: D3D12 debug validation\n", stderr);
        return 1;
    }
    if (gbv) std::puts("PASS: D3D12 debug layer and GPU-based validation");
    std::puts("PASS: D3D12 host and title GPU smoke checks");
}
