#pragma once

#include <cstddef>
#include <string_view>

namespace larp::app::hooks {

// These patches are placed before the title starts, using the table for its hash.
void constant_uploads(std::string_view hash, std::size_t base);
void audio_mix_unlock(std::string_view hash, std::size_t base);
void range_allocator(std::string_view hash, std::size_t base);

} // namespace larp::app::hooks
