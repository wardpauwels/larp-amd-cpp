#include "title_dlls.hpp"

#include <algorithm>

#include "larp/hle/runtime.hpp"
#include "out.hpp"

namespace larp::app {

loader::Resolution RuntimeResolver::resolve(std::string_view dll, const pe::ImportSymbol& symbol) const {
    if (auto resolved = hle_.resolve(dll, symbol)) {
        auto source = resolved->provenance == hle::Provenance::Hle ? loader::Provenance::Hle
                                                                 : loader::Provenance::Host;
        return loader::Resolution::at(resolved->address, source);
    }
    return loader::Resolution::missing();
}

bool title_dll(const hle::HostPolicy& host, std::string_view dll) {
    return !host.allows(dll) && std::ranges::none_of(hle::registry(), [&](const auto& module) {
        return module.serves(dll);
    });
}

void show_bind_report(std::string_view name, const loader::BindReport& report) {
    println("bound          {}: {} hle, {} host, {} title, {} missing", name, report.hle, report.host,
            report.title, report.missing.size());
    for (const auto& import : report.missing) {
        println("  missing      {}!{}", import.dll, import.symbol);
    }
}

LateDlls::LateDlls(hle::HostPolicy host, std::filesystem::path title_dir, std::filesystem::path cache_dir,
                   loader::UnimplementedPolicy policy, loader::TitleDlls mapped)
    : host_(std::move(host)), title_dir_(std::move(title_dir)), cache_dir_(std::move(cache_dir)),
      policy_(policy), mapped_(std::move(mapped)) {}

loader::Result<std::optional<std::size_t>> LateDlls::load(std::string_view file) {
    namespace runtime = hle::runtime;
    std::lock_guard lock(lock_);
    if (auto base = runtime::image_named(file)) {
        return base;
    }
    auto wanted = [&](const std::string& name) {
        return title_dll(host_, name) && !runtime::image_named(name);
    };
    auto images = loader::load_title_dll(std::string(file), title_dir_, cache_dir_, wanted);
    if (!images) {
        return std::unexpected(images.error());
    }
    if (images->empty()) {
        return std::nullopt;
    }
    {
        const RuntimeResolver hle(host_);
        const loader::WithTitleDlls old(hle, mapped_);
        const loader::WithTitleDlls resolver(old, *images);
        for (const auto& [name, dll] : *images) {
            println("title dll      {} at {:#x} (loaded by the title)", name, dll.base());
            auto report = dll.bind_imports(resolver, policy_);
            if (!report) {
                return std::unexpected(report.error());
            }
            show_bind_report(name, *report);
            runtime::set_image_path(dll.base(), join(title_dir_, name));
        }
    }

    // Publish the mappings before DllMain, which may call this loader.
    mapped_.insert(mapped_.end(), images->begin(), images->end());
    for (std::size_t i = 0; i < images->size(); ++i) {
        const auto& [name, dll] = (*images)[i];
        auto attached = dll.attach();
        if (attached) {
            continue;
        }
        std::erase_if(mapped_, [&](const auto& mapped) {
            return std::ranges::any_of(*images, [&](const auto& entry) {
                return mapped.second.base() == entry.second.base();
            });
        });
        for (std::size_t j = i + 1; j > 0; --j) {
            (*images)[j - 1].second.detach();
        }
        for (const auto& [_, failed] : *images) {
            runtime::forget_image(failed.base());
            failed.unload();
        }
        return std::unexpected(std::move(attached.error()).context("attaching " + name));
    }
    return std::optional(images->back().second.base());
}

} // namespace larp::app
