#include "gpu-bookkeeping.hpp"

#include <larp/gpu/device.hpp>
#include <larp/gpu/resource_layout.hpp>
#include <larp/gpu/title_descriptor.hpp>

#include <array>
#include <bit>
#include <cstdio>
#include <string_view>
#include <fcntl.h>
#include <io.h>

int main(int argc, char** argv) {
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 1;

    if (argc == 2 && std::string_view(argv[1]) == "--bookkeeping") {
        dump_bookkeeping();
        return 0;
    }
    if (argc != 1) return 1;
    namespace object = larp::gpu::object;
    namespace device = larp::gpu::device;
    namespace resource = larp::gpu::resource;
    const std::uint32_t parameters[]{0x0002'0004};
    const object::Object* title = nullptr;
    if (device::create(nullptr, parameters, &device::IID, &title) != S_OK || !title) return 1;

    const auto feature = std::bit_cast<HRESULT (WINAPI*)(const object::Object*, UINT, void*, UINT)>(title->table[13]);
    std::array<UINT, 16> options{};
    if (feature(title, 0, options.data(), sizeof(options)) != S_OK) return 1;
    std::printf("options");
    for (const auto value : options) std::printf(" %u", value);
    std::puts("");

    const auto stride = std::bit_cast<decltype(&larp::gpu::descriptors::increment)>(title->table[15]);
    std::printf("strides");
    for (UINT kind = 0; kind < 5; ++kind) std::printf(" %u", stride(title, kind));
    std::puts("");

    const auto cbv = std::bit_cast<decltype(&larp::gpu::descriptors::create_cbv)>(title->table[17]);
    std::array<UINT, 8> descriptor{};
    for (const auto size : {256u, 16384u, 16385u}) {
        const std::array<UINT, 4> desc{0x98765400u, 0x1234u, size, 0};
        cbv(title, desc.data(), reinterpret_cast<UINT64>(descriptor.data()));
        std::printf("cbv %u %u %u %u\n", size, descriptor[0], descriptor[1], descriptor[2]);
    }
    const auto srv = std::bit_cast<decltype(&larp::gpu::descriptors::create_srv)>(title->table[18]);
    for (UINT index = 0; index < 2; ++index) {
        srv(title, nullptr, nullptr, reinterpret_cast<UINT64>(descriptor.data()));
        std::printf("srv %u %u %u\n", descriptor[0], descriptor[1], descriptor[2]);
    }

    const auto placed = std::bit_cast<decltype(&larp::gpu::descriptors::create_placed_srv)>(title->table[70]);
    std::array<UINT, 14> placed_buffer{1, 0xabcdef00u, 0, 0, 4096};
    std::array<UINT, 16> placed_desc{39, 1, 5768, 0x87654321u, 0, 0, 32, 0, 1, 0xdeadbeefu, 0x76543210u, 0x45};
    placed(title, placed_buffer.data(), placed_desc.data(), reinterpret_cast<UINT64>(descriptor.data()));
    std::printf("placed %u %u %u\n", descriptor[0], descriptor[1], descriptor[2]);
    placed_desc[3] = placed_desc[9] = placed_buffer[1] = 0;
    placed(title, placed_buffer.data(), placed_desc.data(), reinterpret_cast<UINT64>(descriptor.data()));
    std::printf("placed %u %u %u\n", descriptor[0], descriptor[1], descriptor[2]);

    resource::ResourceDesc texture{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, 7, 5, 1, 2, DXGI_FORMAT_BC1_UNORM, 1, 0, 0, 0};
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, 3> layouts{};
    std::array<UINT, 3> rows{};
    std::array<UINT64, 3> row_sizes{};
    UINT64 total = 0;
    const auto footprints = std::bit_cast<decltype(&resource::copyable_footprints)>(title->table[38]);
    footprints(title, &texture, 0, 2, 13, layouts.data(), rows.data(), row_sizes.data(), &total);
    std::printf("upload %llu\n", total);
    for (std::size_t index = 0; index < 2; ++index) {
        const auto& layout = layouts[index];
        std::printf("%llu %u %u %u %u %u %llu\n", layout.Offset, layout.Footprint.Width,
                    layout.Footprint.Height, layout.Footprint.Depth, layout.Footprint.RowPitch, rows[index], row_sizes[index]);
    }
    footprints(title, &texture, 2, 1, 0, layouts.data(), rows.data(), row_sizes.data(), &total);
    std::printf("invalid %llu %llu %u %llu\n", total, layouts[0].Offset, rows[0], row_sizes[0]);

    resource::ResourceDesc buffer{};
    buffer.dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.width = 65537;
    std::array<resource::ResourceDesc1, 2> resources{{{buffer, {}}, {texture, {}}}};
    std::array<D3D12_RESOURCE_ALLOCATION_INFO1, 2> each{};
    D3D12_RESOURCE_ALLOCATION_INFO allocation{};
    const auto allocate = std::bit_cast<decltype(&resource::allocation_info2)>(title->table[108]);
    allocate(&allocation, title, 0, static_cast<UINT>(resources.size()), resources.data(), each.data());
    std::printf("allocation %llu %llu\n", allocation.SizeInBytes, allocation.Alignment);
    for (const auto& entry : each) std::printf("%llu %llu %llu\n", entry.Offset, entry.Alignment, entry.SizeInBytes);
    return 0;
}
