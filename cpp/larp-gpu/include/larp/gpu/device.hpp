#pragma once

#include <larp/gpu/object.hpp>

#include <cstdint>

namespace larp::gpu::device {

extern const object::Iid IID;

struct VirtualMemory {
    std::uint32_t flags;
    std::uint32_t page_table_pages;
    std::uint32_t preserved_bytes;
    std::uint64_t lowest;
    std::uint64_t highest;
};

static_assert(sizeof(VirtualMemory) == 0x20);
static_assert(offsetof(VirtualMemory, lowest) == 0x10);

std::int32_t configure_virtual_memory(VirtualMemory* config);
std::int32_t create(const void* adapter, const std::uint32_t* parameters,
                    const object::Iid* iid, const object::Object** out);

const object::Object* title_device();
bool is_device(const object::Iid* iid);
bool newer();

} // namespace larp::gpu::device
