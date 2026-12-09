// `larp`: the command-line front end.
//
// Every command reads the user's own files and writes only to stdout or to
// the user's cache directory (outside the repository).
#include <filesystem>

#include "app.hpp"
#include "cli.hpp"
#include "larp/core/config.hpp"
#include "larp/core/i18n.hpp"
#include "larp/core/logging.hpp"
#include "larp/core/policy.hpp"
#include "larp/tracy/tracy.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::app {

namespace rust = core::rust;

namespace {

Result show_config() {
    auto cfg = core::Config::load();
    if (!cfg) {
        return std::unexpected(cfg.error());
    }
    std::string game;
    if (cfg->game_dir) {
        std::error_code ec;
        bool exists = std::filesystem::exists(*cfg->game_dir, ec) && !ec;
        game = display(*cfg->game_dir) + (exists ? "" : "  (does not exist)");
    } else {
        game = "(not set)";
    }
    std::string_view tag = core::i18n::language();
    std::string_view lang_name = core::i18n::language_name(tag).value_or(tag);
    println("language    : {} ({})", tag, lang_name);
    println("game_dir    : {}", game);
    println("cache_dir   : {}", display(cfg->cache_dir));
    println("data_dir    : {}", display(cfg->data_dir));
    std::vector<path> all;
    if (cfg->game_dir) {
        all.push_back(*cfg->game_dir);
    }
    all.push_back(cfg->cache_dir);
    all.push_back(cfg->data_dir);
    for (const path& p : all) {
        if (auto r = core::ensure_outside_repo(p); !r) {
            println("POLICY VIOLATION: {}", r.error().message());
        }
    }
    return {};
}

} // namespace

namespace {

Result dispatch(const cli::Cli& c) {
    struct Visitor {
        Result operator()(const cli::Inspect& v) const { return inspect_run(v.file, v.imports, v.exports); }
        Result operator()(const cli::Census& v) const {
#ifdef LARP_APP_CENSUS
            return census_run(v.paths, v.strict, v.missing);
#else
            if (auto paths = default_paths(v.paths); !paths) {
                return std::unexpected(paths.error());
            }
            return not_ported("census");
#endif
        }
        Result operator()(const cli::LibExports& v) const { return lib_exports(v.lib, v.list); }
        Result operator()(const cli::ShaderInfo& v) const {
            return shader_run(v.paths, v.verbose || v.disasm, v.disasm);

        }
        Result operator()(const cli::Translate& v) const {
            if (auto paths = default_paths(v.paths); !paths) {
                return std::unexpected(paths.error());
            }
            return not_ported("translate");
        }
        Result operator()(const cli::Run& v) const {
            (void)v;
            return not_ported("run");
        }
        Result operator()(const cli::ConfigCmd&) const { return show_config(); }
        Result operator()(const cli::ZipLogs&) const { return ziplogs_run(); }
        Result operator()(const cli::NvProfile& v) const {
            std::optional<std::string> own;
            if (auto exe = current_exe()) {
                if (auto name = file_name(*exe)) {
                    own = rust::from_utf16_lossy(*name);
                }
            }
            auto names = nvprofile::exe_names(own ? std::optional<std::string_view>(*own) : std::nullopt, v.exes);
            if (v.remove) {
                return nvprofile::remove();
            }
            if (v.mb) {
                return nvprofile::install(*v.mb, names);
            }
            return nvprofile::status(names);
        }

        static Result not_ported(std::string_view name) {
            return std::unexpected(Error(std::format("`{}` is not in the C++ port yet", name)));
        }
    };
    return std::visit(Visitor{}, c.command);
}

} // namespace

} // namespace larp::app

int wmain(int argc, wchar_t** argv) {
    using namespace larp::app;
    namespace core = larp::core;
    core::logging::init();
    larp::tracy::thread_name("larp-main");
    larp::tracy::wait_for_profiler();

    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    std::string bin = "larp";
    if (argc > 0) {
        if (auto n = core::path::file_name(argv[0])) {
            bin = core::rust::from_utf16_lossy(*n);
        }
    }
    std::string version = std::string(larp_version().value_or("0.1.0"));
    bool color_out = cli::use_color(true);
    bool color_err = cli::use_color(false);
    auto parsed = cli::parse(args, bin, version, color_out, color_err);
    if (auto* ex = std::get_if<cli::Exit>(&parsed)) {
        if (ex->to_stderr) {
            core::rust::eprint(ex->text);
        } else {
            print(ex->text);
            flush();
        }
        return ex->code;
    }
    const cli::Cli& c = std::get<cli::Cli>(parsed);
    core::i18n::initialize(c.lang ? std::optional<std::string_view>(*c.lang) : std::nullopt);
    Result r = dispatch(c);
    flush();
    if (!r) {
        report_error(r.error());
        return 1;
    }
    return 0;
}
