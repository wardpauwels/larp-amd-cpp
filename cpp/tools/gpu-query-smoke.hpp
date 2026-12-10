#pragma once

#include <d3dcompiler.h>

#include <larp/gpu/device.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/query.hpp>
#include <larp/gpu/queue.hpp>
#include <larp/gpu/root.hpp>
#include <larp/gpu/title_list.hpp>
#include <larp/gpu/title_resource.hpp>

#include <array>
#include <bit>
#include <cstdio>
#include <limits>
#include <memory>

namespace larp::gpu::smoke {

inline HostWorkRecorder prepare_occlusion_draw(ID3D12Device& device) {
    using Microsoft::WRL::ComPtr;
    constexpr char source[] = R"(
float4 vertex(uint id : SV_VertexID) : SV_Position {
    float2 xy = float2((id << 1) & 2, id & 2);
    return float4(xy * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 pixel() : SV_Target {
    return float4(1, 0, 0, 1);
}
)";
    ComPtr<ID3DBlob> vs, ps;
    if (FAILED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "vertex", "vs_5_1", 0, 0,
                          vs.GetAddressOf(), nullptr)) ||
        FAILED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "pixel", "ps_5_1", 0, 0,
                          ps.GetAddressOf(), nullptr))) return {};
    const auto root = root::create_host_signature(device, {});
    if (!root) return {};

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root->Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.BlendState.RenderTarget[0] = {
        FALSE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_ZERO,
        D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL,
    };
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    desc.SampleMask = (std::numeric_limits<UINT>::max)();
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    const auto pipeline = create_graphics_pipeline(device, desc);
    if (!pipeline) return {};

    constexpr D3D12_HEAP_PROPERTIES heap{
        D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1,
    };
    constexpr UINT edge = 8;
    D3D12_RESOURCE_DESC color_desc{};
    color_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    color_desc.Width = edge;
    color_desc.Height = edge;
    color_desc.DepthOrArraySize = 1;
    color_desc.MipLevels = 1;
    color_desc.Format = desc.RTVFormats[0];
    color_desc.SampleDesc.Count = 1;
    color_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> target;
    if (FAILED(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color_desc,
        D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(target.GetAddressOf())))) return {};
    const D3D12_DESCRIPTOR_HEAP_DESC view_desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ComPtr<ID3D12DescriptorHeap> view;
    if (FAILED(device.CreateDescriptorHeap(&view_desc, IID_PPV_ARGS(view.GetAddressOf())))) return {};
    device.CreateRenderTargetView(target.Get(), nullptr, view->GetCPUDescriptorHandleForHeapStart());

    return [pipeline = *pipeline, signature = *root, view = std::move(view), target = std::move(target)]
        (ID3D12GraphicsCommandList7& command) {
        const D3D12_VIEWPORT viewport{0, 0, edge, edge, 0, 1};
        const D3D12_RECT scissor{0, 0, edge, edge};
        const auto color = view->GetCPUDescriptorHandleForHeapStart();
        (void)target; // Retain the resource behind the RTV until submission finishes.
        command.RSSetViewports(1, &viewport);
        command.RSSetScissorRects(1, &scissor);
        command.OMSetRenderTargets(1, &color, FALSE, nullptr);
        command.SetPipelineState(pipeline.Get());
        command.SetGraphicsRootSignature(signature.Get());
        command.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        command.DrawInstanced(3, 1, 0, 0);
    };
}

inline bool check_query_samples() {
    using object::Iid;
    using object::Object;
    using Release = UINT (WINAPI*)(const Object*);
    const auto release = [](const Object* value) {
        if (value) std::bit_cast<Release>(value->table[2])(value);
    };
    using Ref = std::unique_ptr<const Object, decltype(release)>;
    const auto host = title_host();
    if (!host) return false;
    const auto draw = prepare_occlusion_draw(*(*host)->device.Get());
    if (!draw) return false;

    const Iid queue_iid{__uuidof(ID3D12CommandQueue)}, allocator_iid{__uuidof(ID3D12CommandAllocator)},
        list_iid{__uuidof(ID3D12GraphicsCommandList)}, heap_iid{__uuidof(ID3D12QueryHeap)},
        buffer_iid{__uuidof(ID3D12Resource)};
    const auto* title = device::title_device();
    constexpr auto kind = D3D12_COMMAND_LIST_TYPE_DIRECT;
    const TitleQueueDesc queue_desc{kind, 0, 0, 1};
    const Object* raw = nullptr;
    if (create_title_queue(title, &queue_desc, &queue_iid, &raw) != S_OK) return false;
    const Ref queue(raw, release);
    if (create_title_allocator(title, kind, &allocator_iid, &raw) != S_OK) return false;
    const Ref allocator(raw, release);
    if (create_title_list(title, 0, kind, allocator.get(), nullptr, &list_iid, &raw) != S_OK) return false;
    const Ref list(raw, release);

    std::array<UINT64, 5> observed{};
    const D3D12_QUERY_HEAP_DESC heap_desc{D3D12_QUERY_HEAP_TYPE_OCCLUSION, static_cast<UINT>(observed.size()), 0};
    if (query::create(title, &heap_desc, &heap_iid, &raw) != S_OK) return false;
    const Ref heap(raw, release);
    resource::ResourceDesc buffer_desc{};
    buffer_desc.dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.width = sizeof(observed);
    if (resource::create_at_address(title, reinterpret_cast<UINT64>(observed.data()), &buffer_desc,
                                   0, nullptr, &buffer_iid, &raw) != S_OK) return false;
    const Ref output(raw, release);

    using Query = void (WINAPI*)(const Object*, const Object*, UINT, UINT);
    const auto begin = std::bit_cast<Query>(list->table[28]);
    const auto end = std::bit_cast<Query>(list->table[29]);
    constexpr auto type = D3D12_QUERY_TYPE_OCCLUSION;
    LONG64 gate = 0;
    begin(list.get(), heap.get(), type, 0);
    record_host_work(list.get(), HostWorkKind::draw, draw);
    begin(list.get(), heap.get(), type, 1);
    const auto wait_slot = device::newer() ? 74u : 72u;
    std::bit_cast<void (WINAPI*)(const Object*, UINT64, UINT, UINT64)>(list->table[wait_slot])(
        list.get(), reinterpret_cast<UINT64>(&gate), 3, 1);
    record_host_work(list.get(), HostWorkKind::draw, draw);
    end(list.get(), heap.get(), type, 1);
    end(list.get(), heap.get(), type, 0);
    begin(list.get(), heap.get(), type, 2);
    record_host_work(list.get(), HostWorkKind::draw, {});
    end(list.get(), heap.get(), type, 2);
    begin(list.get(), heap.get(), type, 3);
    end(list.get(), heap.get(), type, 3);
    begin(list.get(), heap.get(), type, 4);
    std::bit_cast<void (WINAPI*)(const Object*, const Object*, UINT, UINT, UINT, const Object*, UINT64)>(
        list->table[30])(list.get(), heap.get(), type, 0, static_cast<UINT>(observed.size()), output.get(), 0);
    if (std::bit_cast<HRESULT (WINAPI*)(const Object*)>(list->table[9])(list.get()) != S_OK) return false;

    const auto* recorded = list.get();
    std::bit_cast<void (WINAPI*)(const Object*, UINT, const Object* const*)>(queue->table[10])(queue.get(), 1, &recorded);
    const bool waiting = observed[0] == 0;
    InterlockedExchange64(&gate, 1);
    drain_title_queues();
    constexpr std::array<UINT64, 5> expected{128, 64, query::default_samples, 0, query::default_samples};
    if (!waiting || observed != expected) {
        std::fprintf(stderr, "occlusion results: %llu %llu %llu %llu %llu\n",
                     observed[0], observed[1], observed[2], observed[3], observed[4]);
        return false;
    }
    return true;
}

} // namespace larp::gpu::smoke
