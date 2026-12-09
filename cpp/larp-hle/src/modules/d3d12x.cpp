#include "larp/hle/modules/d3d12x.hpp"

#include <cstdlib>

#include "larp/loader/loader.hpp"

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

namespace larp::hle::d3d12x {
namespace {

[[noreturn]] void host_gpu_failed(std::string_view what) {
    loader::log_crash(std::string("larp: host GPU failure: ") + std::string(what));
    TerminateProcess(GetCurrentProcess(), 0x887a0005u);
    std::abort();
}

HRESULT create_device(const void* adapter, const std::uint32_t* parameters,
                      const gpu::object::Iid* iid, const gpu::object::Object** out) {
    gpu::resource::use_allocator(xmem::XMemAlloc, xmem::XMemFree);
    gpu::on_failure(host_gpu_failed);
    return gpu::device::create(adapter, parameters, iid, out);
}

} // namespace

void use_shader_cache(std::filesystem::path dir) {
    auto pipelines = dir;
    pipelines.replace_filename(L"pipelines");
    gpu::pipeline::use_pipeline_cache(std::move(pipelines));
    gpu::shader_cache::use_shader_cache(std::move(dir));
}

void feed_watchdog_at(std::uintptr_t address) { gpu::pipeline::feed_watchdog_at(address); }

HleModule module() {
    return {"d3d12x", {"d3d12_xs.dll"},
            {hle_export("D3D12ConfigureVirtualMemoryX", &gpu::device::configure_virtual_memory),
             hle_export("D3D12XboxCreateDevice", &create_device),
             hle_export("D3D12SerializeRootSignature", &gpu::root::serialize),
             hle_export("D3D12SerializeVersionedRootSignature", &gpu::root::serialize_versioned),
             hle_export("D3D12CreateRootSignatureDeserializer", &gpu::root::create_deserializer),
             hle_export("IID_ID3D12Device", &gpu::device::IID)}};
}

} // namespace larp::hle::d3d12x
