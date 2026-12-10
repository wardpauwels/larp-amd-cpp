#pragma once

#include <larp/gpu/host.hpp>

#include <cstdint>
#include <optional>
#include <utility>

namespace larp::gpu::sparse {

inline constexpr UINT64 tile_size = D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;

enum class BufferClass { positions, structures, geometry };

[[nodiscard]] std::optional<UINT64> round_up_to_chunk(UINT64 size, UINT64 chunk);
// Returns an inclusive range. An empty span pins the byte at its start.
[[nodiscard]] std::optional<std::pair<UINT, UINT>> span_chunks(UINT64 width, UINT64 chunk, UINT64 at, UINT64 len);
[[nodiscard]] D3D12_TILED_RESOURCES_TIER tiled_tier(const Host& host);

class Buffer;

class Span {
public:
    Span(Span&&) noexcept = default;
    Span& operator=(Span&& other) noexcept;
    ~Span();

private:
    friend class Buffer;
    Span(std::shared_ptr<Buffer> buffer, UINT first, UINT last);
    void release() noexcept;

    std::shared_ptr<Buffer> buffer_;
    UINT first_;
    UINT last_;
};

struct Residency {
    UINT reserved_chunks;
    UINT mapped_chunks;
};

class Buffer : public std::enable_shared_from_this<Buffer> {
public:
    // DXGI_ERROR_UNSUPPORTED allows a caller to fall back to a committed buffer.
    static std::expected<std::shared_ptr<Buffer>, HRESULT> create(
        const Host& host, UINT64 size, UINT64 chunk, D3D12_RESOURCE_STATES state, BufferClass kind);

    ~Buffer();
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    [[nodiscard]] ID3D12Resource& resource() const { return *resource_.Get(); }
    [[nodiscard]] UINT64 width() const { return width_; }
    [[nodiscard]] Residency residency() const;

    // Hold each span until the submission that uses it has completed.
    // The host maps pending chunks before executing a list on any of its queues.
    [[nodiscard]] std::expected<Span, HRESULT> span(UINT64 at, UINT64 len);

private:
    friend class Span;
    Buffer(std::shared_ptr<Registry> registry, Microsoft::WRL::ComPtr<ID3D12Resource> resource,
           UINT64 width, UINT64 chunk);

    std::shared_ptr<Registry> registry_;
    Microsoft::WRL::ComPtr<ID3D12Resource> resource_;
    UINT64 width_;
    UINT64 chunk_;
};

} // namespace larp::gpu::sparse
