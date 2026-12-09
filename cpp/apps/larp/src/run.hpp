#pragma once

#include "app.hpp"
#include "cli.hpp"
#include "larp/core/config.hpp"
#include "larp/game/game.hpp"
#include "larp/loader/loader.hpp"

namespace larp::app {

struct PreparedRun {
    core::Config config;
    loader::PreparedImage executable;
    path images;
    std::string hash;
    const game::KnownBuild* build;
};

// The relaunch wait and image preparation precede graphics cache setup.
loader::Result<PreparedRun> prepare_run(const path& exe);

// Call after mapping the image and publishing its main-module path and arguments.
Result mount_run_title(const core::Config& config, const path& title_dir);

// Call after the console model and GPU memory budget have been selected.
loader::Result<loader::TitleDlls> bind_run_image(const cli::Run& options, const loader::LoadedImage& image,
                                               const path& title_dir, const path& images);

} // namespace larp::app
