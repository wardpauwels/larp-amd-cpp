#pragma once

#include <mutex>

#include "larp/hle/hle.hpp"
#include "larp/loader/loader.hpp"

namespace larp::app {

class RuntimeResolver final : public loader::ImportResolver {
public:
    explicit RuntimeResolver(hle::HostPolicy policy) : hle_(std::move(policy)) {}
    loader::Resolution resolve(std::string_view dll, const pe::ImportSymbol& symbol) const override;

private:
    hle::HleResolver hle_;
};

// DLLs already provided by the runtime or Windows stay with those providers.
bool title_dll(const hle::HostPolicy& host, std::string_view dll);
void show_bind_report(std::string_view name, const loader::BindReport& report);

// The title's LoadLibrary callback, after the initial import binding.
class LateDlls {
public:
    LateDlls(hle::HostPolicy host, std::filesystem::path title_dir, std::filesystem::path cache_dir,
             loader::UnimplementedPolicy policy, loader::TitleDlls mapped);
    loader::Result<std::optional<std::size_t>> load(std::string_view file);

private:
    hle::HostPolicy host_;
    std::filesystem::path title_dir_;
    std::filesystem::path cache_dir_;
    loader::UnimplementedPolicy policy_;
    loader::TitleDlls mapped_;
    // DllMain can call LoadLibrary again on the same thread.
    std::recursive_mutex lock_;
};

} // namespace larp::app
