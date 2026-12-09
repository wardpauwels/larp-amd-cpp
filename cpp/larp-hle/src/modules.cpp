#include "larp/hle/modules.hpp"

#include "larp/hle/modules/apu.hpp"
#include "larp/hle/modules/audio.hpp"
#include "larp/hle/modules/d3d12x.hpp"
#include "larp/hle/modules/dsp.hpp"
#include "larp/hle/modules/files.hpp"
#include "larp/hle/modules/lifecycle.hpp"
#include "larp/hle/modules/placement.hpp"
#include "larp/hle/modules/waits.hpp"
#include "larp/hle/modules/xgameruntime.hpp"
#include "larp/hle/modules/xsystem.hpp"
#include "larp/hle/util.hpp"

namespace larp::hle::modules {

std::vector<HleModule> all() {
    return {xgameruntime::module(), d3d12x::module(), audio::module(), dsp::module(), apu::module(),
            files::module(), lifecycle::module(), placement::module(), waits::module(), xsystem::module()};
}

bool trainer() {
    static const bool enabled = util::env_is_one("LARP_TRAINER") || util::env_is_one("DARNER_TRAINER");
    return enabled;
}

} // namespace larp::hle::modules
