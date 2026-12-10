#pragma once

#include <larp/gpu/host.hpp>
#include <larp/gpu/object.hpp>
#include <d3d12.h>
#include <optional>
#include <vector>

namespace larp::gpu::query {

constexpr UINT64 default_samples = 1u << 20;
HRESULT WINAPI create(const object::Object* device, const D3D12_QUERY_HEAP_DESC* desc,
                      const object::Iid* iid, const object::Object** out);
std::optional<UINT> occlusion_count(const object::Object* heap);

UINT64 occlusion_value(const object::Object* heap, UINT index);

// Logical title queries can hold several native draw lists, including draws
// separated by a memory wait. A single native measurement serves every
// query active on a draw.
class Tracker {
public:
    void begin(const object::Object* heap, UINT index);
    void end(const object::Object* heap, UINT index);
    void close();

    [[nodiscard]] bool capture(const Host& host, ID3D12GraphicsCommandList& list);
    void resolve(ID3D12GraphicsCommandList& list) const;
    [[nodiscard]] std::optional<UINT64> samples() const;
    void drawn(bool submitted, std::optional<UINT64> measured);

private:
    struct Open {
        const object::Object* heap;
        UINT index;
        UINT64 samples = 0;
        bool attempted = false;
        bool drawn = false;
        bool lost = false;
    };

    std::vector<Open> open_;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> slot_;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
};

} // namespace larp::gpu::query