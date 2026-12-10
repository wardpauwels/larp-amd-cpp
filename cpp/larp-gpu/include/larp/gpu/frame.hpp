#pragma once

#include <larp/gpu/object.hpp>

namespace larp::gpu::frame {

UINT64 current();

HRESULT WINAPI set_interval(const object::Object* device, const object::Object* output, UINT length,
                            UINT period, UINT flags);
HRESULT WINAPI schedule(const object::Object* device, UINT kind, UINT offset, const void* list, UINT flags);
HRESULT WINAPI wait(const object::Object* device, UINT kind, UINT timeout_ms, const void* list, UINT flags, UINT64* token);
HRESULT WINAPI statistics(const object::Object* device, UINT64 token, UINT kinds, UINT* count, void* out);

} // namespace larp::gpu::frame
