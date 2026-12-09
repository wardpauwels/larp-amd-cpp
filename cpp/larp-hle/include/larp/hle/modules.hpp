// Implementations, one module per area of the console API.
//
// Adding an API: write a function named exactly like the import, then list
// it with LARP_HLE_EXPORT in the module's `module()`.
#pragma once

#include <vector>

#include "larp/hle/hle.hpp"

namespace larp::hle::modules {

// Every module, in the order the registry searches them.
std::vector<HleModule> all();

// `LARP_TRAINER=1` (off by default): maps a shared controller page at
// `0x5A52_4F58_0000` for mod menus (Z-ROX) so controller navigation inside
// the menu is held back from the title.
bool trainer();

} // namespace larp::hle::modules
