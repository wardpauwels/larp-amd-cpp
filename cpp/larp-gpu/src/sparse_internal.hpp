#pragma once

#include <larp/gpu/host.hpp>

namespace larp::gpu::sparse {

std::expected<std::shared_ptr<Registry>, HRESULT> create_registry(const Host& host);

// Called while the host submission lock is held, before executing command lists.
HRESULT flush(Registry& registry);

} // namespace larp::gpu::sparse
