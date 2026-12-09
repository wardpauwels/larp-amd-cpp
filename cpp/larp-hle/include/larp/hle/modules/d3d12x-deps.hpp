// Link contract for the pending C++ GPU and XMem modules used by d3d12x.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace larp::gpu {

namespace object {
struct Iid;
struct Object;
}

namespace device {
struct VirtualMemory;
extern const object::Iid IID;
std::int32_t configure_virtual_memory(VirtualMemory* config);
std::int32_t create(const void* adapter, const std::uint32_t* parameters,
                    const object::Iid* iid, const object::Object** out);
}

namespace root {
struct Desc;
struct VersionedDesc;
std::int32_t serialize(const Desc* desc, std::uint32_t version, void** blob, void** error);
std::int32_t serialize_versioned(const VersionedDesc* desc, void** blob, void** error);
std::int32_t create_deserializer(const std::uint8_t* blob, std::size_t size, const object::Iid* iid, void** out);
}

namespace resource {
using AllocRoutine = void* (*)(std::size_t, std::uint64_t);
using FreeRoutine = void (*)(void*, std::uint64_t);
void use_allocator(AllocRoutine alloc, FreeRoutine free);
}

namespace pipeline {
void use_pipeline_cache(std::filesystem::path dir);
void feed_watchdog_at(std::uintptr_t address);
}

namespace shader_cache {
void use_shader_cache(std::filesystem::path dir);
}

void on_failure(void (*report)(std::string_view));

} // namespace larp::gpu

namespace larp::hle::xmem {
void* XMemAlloc(std::size_t size, std::uint64_t attributes);
void XMemFree(void* address, std::uint64_t attributes);
}
