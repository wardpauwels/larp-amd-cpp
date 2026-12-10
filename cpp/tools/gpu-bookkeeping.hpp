#pragma once

#include <larp/gpu/barriers.hpp>
#include <larp/gpu/descriptor.hpp>
#include <larp/gpu/heapfeed.hpp>
#include <larp/gpu/pager.hpp>
#include <larp/gpu/regions.hpp>
#include <larp/gpu/sparse.hpp>

#include <array>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

inline void dump_bookkeeping() {
    using namespace larp::gpu;
    constexpr UINT missing = (std::numeric_limits<UINT>::max)();
    UINT random = 424242;
    const auto next = [&](UINT bound) {
        random = random * 1'664'525u + 1'013'904'223u;
        return (random >> 8) % bound;
    };
    const auto print_ranges = [](const char* label, const std::vector<RegionRanges::Range>& ranges) {
        std::printf("%s", label);
        for (const auto& [from, to] : ranges) std::printf(" %zu-%zu", from, to);
        std::puts("");
    };
    DynamicDescriptorSlots slots(700, 48);
    RegionRanges regions;
    pager::PageBlocks buddy(257);
    std::vector<std::pair<UINT, unsigned>> blocks;
    heapfeed::UploadRanges feed;

    for (unsigned step = 0; step < 2048; ++step) {
        if (next(2) == 0) {
            const auto count = next(15);
            std::printf("take %u %u\n", count, slots.take(count).value_or(missing));
        } else {
            const auto first = 700 + next(50);
            const auto count = next(10);
            (void)slots.release(first, count);
            std::printf("release %u %u\n", first, count);
        }

        const auto address = next(128);
        const auto length = next(32);
        if (next(4) == 0) {
            std::printf("region add %d\n", regions.add(address, length));
        } else {
            std::printf("region query %d %d\n", regions.contains(address, length), regions.meets(address, length));
        }
        print_ranges("parts", regions.parts(address, address + length));

        const auto order = next(9);
        if (next(2) == 0 && !blocks.empty()) {
            const auto index = next(static_cast<UINT>(blocks.size()));
            const auto [page, old_order] = blocks[index];
            blocks[index] = blocks.back();
            blocks.pop_back();
            buddy.give(page, old_order);
            std::printf("give %u %u\n", page, old_order);
        } else {
            const auto page = buddy.take(order);
            if (page) blocks.emplace_back(*page, order);
            std::printf("block %u %u\n", order, page.value_or(missing));
        }
        const auto bytes = next(1 << 20);
        const auto mask = static_cast<std::uint16_t>(next(65536));
        const auto count = pager::small_slots(bytes);
        std::printf("small %u %u %u\n", count, pager::block_order(bytes), pager::first_free_slots(mask, count).value_or(missing));

        const auto from = next(100);
        const auto written_length = next(100);
        std::array<RegionRanges::Range, 6> own{};
        for (auto& [start, end] : own) {
            start = next(100);
            end = start + next(20);
        }
        feed.cards_own(own);
        print_ranges("uploads", feed.written({10, 80}, from, written_length));

        const auto layout = next(32);
        constexpr std::array accesses{D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_ACCESS_COPY_SOURCE,
                                      D3D12_BARRIER_ACCESS_COPY_DEST, D3D12_BARRIER_ACCESS_NO_ACCESS};
        constexpr std::array syncs{D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_SYNC_COMPUTE_SHADING};
        const auto access = accesses[next(static_cast<UINT>(accesses.size()))];
        const auto sync = syncs[next(static_cast<UINT>(syncs.size()))];
        const auto depth = next(2) == 0;
        const auto adjusted = translate_texture_barrier_side(layout, access, sync, depth);
        std::printf("side %u %u %u %u %d\n", static_cast<UINT>(adjusted.layout), static_cast<UINT>(adjusted.access),
                    static_cast<UINT>(adjusted.sync), static_cast<UINT>(initial_texture_layout(layout, depth)),
                    texture_layout_holds(static_cast<D3D12_BARRIER_LAYOUT>(layout), access));
        const auto state = next(0x1ff'ffff);
        const auto mip = next(5);
        const auto subresource = next(30);
        const std::array entries{
            SubresourceLayout{{missing, 0, 0, 0, 0, 0}, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE},
            SubresourceLayout{{mip, 2, 1, 2, 0, 2}, static_cast<D3D12_BARRIER_LAYOUT>(layout)},
        };
        const auto resolved = resolve_subresource_layout({4, 3, 2}, D3D12_BARRIER_LAYOUT_COMMON, entries, subresource);
        std::printf("layout %u %u\n", static_cast<UINT>(legacy_texture_layout(state)),
                    resolved ? static_cast<UINT>(*resolved) : missing);
    }

    constexpr auto unknown = (std::numeric_limits<UINT64>::max)();
    for (const UINT64 chunk : {UINT64{0}, sparse::tile_size, 3 * sparse::tile_size}) {
        for (const UINT64 bytes : {UINT64{0}, UINT64{1}, sparse::tile_size, sparse::tile_size + 1, unknown - 1, unknown}) {
            const auto width = sparse::round_up_to_chunk(bytes, chunk);
            std::printf("width %llu %llu %llu\n", chunk, bytes, width.value_or(unknown));
        }
    }
    for (unsigned step = 0; step < 2048; ++step) {
        const auto chunk = static_cast<UINT64>(next(4)) * sparse::tile_size;
        const auto width = static_cast<UINT64>(next(8)) * sparse::tile_size;
        const auto at = static_cast<UINT64>(next(10)) * (sparse::tile_size / 2);
        const auto length = next(2) == 0 ? unknown : static_cast<UINT64>(next(1 << 20));
        const auto mapped = sparse::span_chunks(width, chunk, at, length);
        std::printf("span %u %u\n", mapped ? mapped->first : missing, mapped ? mapped->second : missing);
    }

    for (UINT state :{0x1000u, 0x2000u, 0xffff'ffffu, 0x400'0040u, 0x100'0000u}) {
        std::printf("legacy %u %u\n", state, static_cast<UINT>(legacy_texture_layout(state)));
    }
    for (std::uint64_t physical : {0, 4, 8, 10, 16}) {
        for (std::uint64_t process : {0, 6, 12}) {
            std::printf("budget %llu\n", static_cast<unsigned long long>(pager::auto_stream_budget(0, process << 30, physical << 30)));
        }
    }
}
