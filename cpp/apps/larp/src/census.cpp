// Which imports titles need and which the runtime covers.
#include <algorithm>
#include <fstream>
#include <map>
#include <set>

#include "app.hpp"
#include "walk.hpp"
#include "larp/hle/hle.hpp"
#include "larp/pe/pe.hpp"

namespace larp::app {
namespace {

struct PathLess {
    bool operator()(const path& a, const path& b) const { return a.compare(b) < 0; }
};
using Paths = std::set<path, PathLess>;
using Import = std::pair<std::string, std::string>;

struct DllStats {
    std::set<pe::ImportSymbol> functions;
    std::size_t hle = 0, host = 0, missing = 0;
    Paths images;
};

bool looks_like_pe(const path& file) {
    std::ifstream input(file, std::ios::binary);
    char magic[2];
    return input.read(magic, sizeof magic) && magic[0] == 'M' && magic[1] == 'Z';
}

} // namespace

Result census_run(std::vector<path> paths, bool strict, bool list_missing) {
    auto roots = default_paths(std::move(paths));
    if (!roots) {
        return std::unexpected(roots.error());
    }
    const hle::HleResolver resolver(strict ? hle::HostPolicy::none() : hle::HostPolicy::standard());
    std::size_t images = 0;
    std::vector<std::pair<path, std::string>> failed;
    std::map<std::string, DllStats> dlls;
    std::map<Import, Paths> missing;
    auto scan = [&](const path& file) {
        if (!looks_like_pe(file)) {
            return;
        }
        auto data = read_file(file);
        if (!data) {
            failed.emplace_back(file, core::path::io_error(data.error()));
            return;
        }
        auto info = pe::ImageInfo::parse(*data);
        if (!info) {
            failed.emplace_back(file, info.error().message());
            return;
        }
        ++images;
        for (const auto* modules : {&info->imports, &info->delay_imports}) {
            for (const auto& module : *modules) {
                auto key = ascii_lower(module.dll);
                auto& stats = dlls[key];
                stats.images.insert(file);
                for (const auto& entry : module.entries) {
                    const auto kind = resolver.classify(module.dll, entry.symbol);
                    if (!kind && list_missing) {
                        missing[{key, pe::to_string(entry.symbol)}].insert(file);
                    }
                    if (!stats.functions.insert(entry.symbol).second) {
                        continue;
                    }
                    if (kind == hle::Provenance::Hle) {
                        ++stats.hle;
                    } else if (kind == hle::Provenance::Host) {
                        ++stats.host;
                    } else {
                        ++stats.missing;
                    }
                }
            }
        }
    };
    for (const auto& root : *roots) {
        walk_files(root, scan);
    }
    println("{} images scanned, {} unreadable", images, failed.size());
    for (const auto& [file, error] : failed) {
        println("  skipped {}: {}", display(file), error);
    }
    println("\n{:<56} {:>6} {:>6} {:>6} {:>8} {:>7}", "dll", "funcs", "hle", "host", "missing", "images");
    std::size_t functions = 0, hle_count = 0, host_count = 0, missing_count = 0;
    for (const auto& [dll, stats] : dlls) {
        println("{} {:>6} {:>6} {:>6} {:>8} {:>7}", pad_right(dll, 56), stats.functions.size(),
                stats.hle, stats.host, stats.missing, stats.images.size());
        functions += stats.functions.size();
        hle_count += stats.hle;
        host_count += stats.host;
        missing_count += stats.missing;
    }
    println("{:<56} {:>6} {:>6} {:>6} {:>8}", "TOTAL", functions, hle_count, host_count, missing_count);
    if (list_missing) {
        std::vector<std::pair<Import, std::size_t>> rows;
        for (const auto& [key, users] : missing) {
            rows.emplace_back(key, users.size());
        }
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });
        println("\nmissing (by number of images using it)");
        for (const auto& [key, count] : rows) {
            println("  {:>4}  {}!{}", count, key.first, key.second);
        }
    }
    return {};
}

} // namespace larp::app
