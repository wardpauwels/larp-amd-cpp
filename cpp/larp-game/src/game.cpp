// C++ port of crates/larp-game/src/lib.rs.
#include "larp/game/game.hpp"

#include "larp/game/types.hpp"

namespace larp::game {

const std::vector<KnownBuild> KNOWN_BUILDS = {KnownBuild{
    .label = "Xbox Series master",
    .blake3 = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93",
    .key_prompts =
        prompts::HookOffsets{
            .movie_address_builder = prompts::PointerOffset{0x62f'3388},
            .string_assign = prompts::CodeOffset{0xeb'ba60},
        },
}};

const KnownBuild* identify(std::string_view blake3_hex) {
    for (const KnownBuild& build : KNOWN_BUILDS) {
        if (eq_ignore_ascii_case(build.blake3, blake3_hex)) {
            return &build;
        }
    }
    return nullptr;
}

}  // namespace larp::game
