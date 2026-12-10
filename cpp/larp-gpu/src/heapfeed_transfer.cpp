#include <larp/gpu/heapfeed.hpp>

#include <larp/gpu/allocators.hpp>
#include <larp/gpu/frame.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/resource.hpp>

#include <cstring>
#include <limits>
#include <new>

namespace larp::gpu::heapfeed {

Feed::Feed(const Host& host, UploadRanges::Range range, Buffer buffer)
    : host_(host), range_(range), buffer_(std::move(buffer)) {}

std::expected<std::unique_ptr<Feed>, HRESULT> Feed::create(const Host& host, std::size_t base, std::size_t length) {
    if (base == 0 || length == 0 || length > (std::numeric_limits<std::size_t>::max)() - base) {
        return std::unexpected(E_INVALIDARG);
    }
    auto buffer = create_default_buffer(host, length);
    if (!buffer) return std::unexpected(buffer.error());
    try {
        auto feed = std::unique_ptr<Feed>(new Feed(host, {base, base + length}, std::move(*buffer)));
        const auto hr = feed->written(base, length);
        if (FAILED(hr)) return std::unexpected(hr);
        return feed;
    } catch (const std::bad_alloc&) {
        return std::unexpected(E_OUTOFMEMORY);
    }
}

void Feed::cards_own(std::span<const UploadRanges::Range> ranges) {
    std::scoped_lock lock(mutex_);
    writable_.cards_own(ranges);
}

HRESULT Feed::written(std::size_t address, std::size_t length) {
    try {
        std::scoped_lock lock(mutex_);
        auto ranges = writable_.written(range_, address, length);
        if (ranges.empty()) return S_OK;
        std::size_t size = 0;
        for (const auto& [first, end] : ranges) size += end - first;

        auto upload = create_upload_buffer(host_, size);
        if (!upload) return upload.error();
        const D3D12_RANGE no_reads{0, 0};
        void* data = nullptr;
        const auto hr = (*upload)->Map(0, &no_reads, &data);
        if (FAILED(hr)) return hr;

        std::size_t offset = 0;
        for (const auto& [first, end] : ranges) {
            const auto bytes = end - first;
            auto* dest = static_cast<std::byte*>(data) + offset;
            SIZE_T read = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(first), dest, bytes, &read) ||
                read != bytes) {
                std::memset(dest, 0, bytes);
            }
            offset += bytes;
        }
        const D3D12_RANGE writes{0, size};
        (*upload)->Unmap(0, &writes);
        pending_.push_back({std::move(*upload), std::move(ranges)});
        return S_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

HRESULT Feed::flush() {
    std::scoped_lock send_lock(send_mutex_);
    std::list<Upload> batch;
    {
        std::scoped_lock lock(mutex_);
        batch.splice(batch.end(), pending_);
    }
    if (batch.empty()) return S_OK;

    const auto hr = send(batch);
    if (FAILED(hr)) {
        std::scoped_lock lock(mutex_);
        pending_.splice(pending_.begin(), batch);
    }
    return hr;
}

HRESULT Feed::send(const std::list<Upload>& batch) {
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_COPY;
    auto allocator = take_host_allocator(*host_.device.Get(), type, frame::current());
    if (!allocator) return allocator.error();
    const auto list = create_closed_list(*host_.device.Get(), type);
    if (!list) return list.error();
    auto hr = (*list)->Reset(allocator->get(), nullptr);
    if (FAILED(hr)) {
        allocator->invalidate();
        return hr;
    }

    D3D12_BUFFER_BARRIER order{};
    order.SyncBefore = order.SyncAfter = D3D12_BARRIER_SYNC_COPY;
    order.AccessBefore = order.AccessAfter = D3D12_BARRIER_ACCESS_COPY_DEST;
    order.pResource = buffer_.Get();
    order.Size = UINT64_MAX;
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_BUFFER;
    group.NumBarriers = 1;
    group.pBufferBarriers = &order;
    bool previous_write = false;
    for (const auto& copy : batch) {
        if (previous_write) (*list)->Barrier(1, &group);
        std::size_t offset = 0;
        for (const auto& [first, end] : copy.ranges) {
            (*list)->CopyBufferRegion(buffer_.Get(), first - range_.first, copy.buffer.Get(), offset, end - first);
            offset += end - first;
        }
        previous_write = true;
    }

    hr = (*list)->Close();
    allocator->closed();
    if (SUCCEEDED(hr)) hr = submit_host_list(host_.copy, *list->Get());
    if (FAILED(hr)) allocator->invalidate();
    return hr;
}

} // namespace larp::gpu::heapfeed
