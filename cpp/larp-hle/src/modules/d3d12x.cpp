#include "larp/hle/modules/d3d12x.hpp"

#include <cstdlib>

#include "larp/hle/modules/d3d12x-deps.hpp"
#include "larp/loader/loader.hpp"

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
