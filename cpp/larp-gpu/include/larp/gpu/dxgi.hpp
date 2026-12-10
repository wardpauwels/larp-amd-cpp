#pragma once

#include <larp/gpu/object.hpp>

namespace larp::gpu::dxgi {

bool is_device(const object::Iid* iid);
const object::Object* title_device();

enum class Console { series_x, series_s };
void set_console(Console console);

} // namespace larp::gpu::dxgi
