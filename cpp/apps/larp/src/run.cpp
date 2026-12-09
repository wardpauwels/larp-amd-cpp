#include "run.hpp"
#include "title_dlls.hpp"

#include "larp/hle/modules/files.hpp"
#include "larp/hle/modules/lifecycle.hpp"
#include "larp/hle/runtime.hpp"

namespace larp::app {

loader::Result<PreparedRun> prepare_run(const path& exe) {
    hle::lifecycle::wait_for_previous();
    auto config = core::Config::load();
    if (!config) {
        return std::unexpected(config.error());
    }
    auto original = read_file(exe);
    if (!original) {
        return std::unexpected(io_error("reading " + display(exe), original.error()));
    }
    auto prepared = loader::prepare(*original);
    if (!prepared) {
        return std::unexpected(Error(prepared.error().message()));
    }
    auto hash = loader::hash_hex(prepared->original_hash);
    const auto* build = game::identify(hash);
    println("build          {} ({})", build ? build->label : "unknown", hash);
    auto images = config->cache_subdir("images");
    if (!images) {
        return std::unexpected(images.error());
    }
    return PreparedRun{std::move(*config), std::move(*prepared), std::move(*images), std::move(hash), build};
}

Result mount_run_title(const core::Config& config, const path& title_dir) {
    std::string manifest;
    if (auto bytes = read_file(join(title_dir, "MicrosoftGame.config")); bytes && !bytes->empty()) {
        auto text = std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        // Rust's read_to_string fails on invalid UTF-8.
        if (core::rust::from_utf8_lossy(text) == text) {
            manifest.assign(text);
        }
    }
    auto title = hle::runtime::Title::from_manifest(manifest);
    auto storage = config.data_subdir(std::format("{:08X}/storage", title.id));
    if (!storage) {
        return std::unexpected(storage.error());
    }
    println("title          {:08X}, storage {} ({} MB)", title.id, display(*storage), title.storage_bytes >> 20);
    hle::files::mount_at('G', title_dir);
    auto temp = config.data_subdir(std::format("{:08X}/temp", title.id));
    if (!temp) {
        return std::unexpected(temp.error());
    }
    hle::files::mount_at('T', *temp);
    title.storage = std::move(*storage);
    hle::runtime::set_title(std::move(title));
    return {};
}

loader::Result<loader::TitleDlls> bind_run_image(const cli::Run& options, const loader::LoadedImage& image,
                                               const path& title_dir, const path& images) {
    const auto host = options.strict ? hle::HostPolicy::none() : hle::HostPolicy::standard();
    auto wanted = [&](const std::string& dll) { return title_dll(host, dll); };
    auto dlls = loader::load_title_dlls(image.info(), title_dir, images, wanted);
    if (!dlls) {
        return std::unexpected(dlls.error());
    }
    for (const auto& [name, dll] : *dlls) {
        println("title dll      {} at {:#x}", name, dll.base());
        hle::runtime::set_image_path(dll.base(), join(title_dir, name));
    }

    auto policy = options.unimplemented == cli::Unimplemented::Trap ? loader::UnimplementedPolicy::Trap
                                                                    : loader::UnimplementedPolicy::ReturnZero;
    const RuntimeResolver runtime(host);
    const loader::WithTitleDlls resolver(runtime, *dlls);
    for (const auto& [name, dll] : *dlls) {
        auto report = dll.bind_imports(resolver, policy);
        if (!report) {
            return std::unexpected(report.error());
        }
        show_bind_report(name, *report);
    }
    auto report = image.bind_imports(resolver, policy);
    if (!report) {
        return std::unexpected(report.error());
    }
    show_bind_report(core::rust::from_utf16_lossy(file_name(options.exe).value_or(L"")), *report);
    return dlls;
}

} // namespace larp::app
