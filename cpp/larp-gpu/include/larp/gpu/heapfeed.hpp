#pragma once

#include <larp/gpu/regions.hpp>
#include <larp/gpu/host.hpp>

#include <list>
#include <memory>
#include <mutex>
#include <span>

namespace larp::gpu::heapfeed {

// The caller guards the feed lock while replacing card-owned ranges or using
// this result to snapshot title bytes. Intervals are half-open.
class UploadRanges {
public:
    using Range = RegionRanges::Range;

    void cards_own(std::span<const Range> ranges);
    [[nodiscard]] std::vector<Range> written(Range heap, std::size_t address, std::size_t length) const;

private:
    std::vector<Range> owned_;
};

// Mirrors announced title writes into one GPU buffer. Hold the title range
// reserved for the feed's lifetime. Flush the pending snapshots before the
// consumer submits its GPU work.
class Feed {
public:
    using Buffer = Microsoft::WRL::ComPtr<ID3D12Resource>;

    [[nodiscard]] static std::expected<std::unique_ptr<Feed>, HRESULT>
    create(const Host& host, std::size_t base, std::size_t length);

    void cards_own(std::span<const UploadRanges::Range> ranges);
    HRESULT written(std::size_t address, std::size_t length);
    HRESULT flush();
    [[nodiscard]] ID3D12Resource* buffer() const { return buffer_.Get(); }

private:
    struct Upload {
        Buffer buffer;
        std::vector<UploadRanges::Range> ranges;
    };

    Feed(const Host& host, UploadRanges::Range range, Buffer buffer);
    HRESULT send(const std::list<Upload>& batch);

    Host host_;
    UploadRanges::Range range_;
    Buffer buffer_;
    std::mutex send_mutex_;
    std::mutex mutex_;
    UploadRanges writable_;
    std::list<Upload> pending_;
};

} // namespace larp::gpu::heapfeed
