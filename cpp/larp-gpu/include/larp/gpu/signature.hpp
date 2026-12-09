#pragma once

#include <larp/gpu/object.hpp>

#include <optional>
#include <span>

namespace larp::gpu::signature {

using Argument = std::array<std::uint32_t, 4>;

struct Desc {
    std::uint32_t stride;
    std::uint32_t count;
    const Argument* arguments;
    std::uint32_t nodes;
};

struct Layout {
    std::uint32_t stride;
    std::span<const Argument> arguments;
};

HRESULT WINAPI create(const object::Object* device, const Desc* desc, const object::Object* root,
                      const object::Iid* iid, const object::Object** out);
std::optional<Layout> layout(const object::Object* self);

} // namespace larp::gpu::signature
