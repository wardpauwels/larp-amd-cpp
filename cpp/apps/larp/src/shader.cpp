// Survey shader containers, console additions and native code.
#include <algorithm>
#include <map>
#include <variant>

#include "app.hpp"
#include "walk.hpp"
#include "shader_source.hpp"
#include "larp/shader/dxil.hpp"
#include "larp/shader/gfx10.hpp"
#include "larp/shader/native.hpp"

namespace larp::app {
namespace {

namespace s = shader;
std::string opcode(const s::gfx10::Instruction& i) {
    return std::format("{} {:#x}", s::gfx10::debug(i.encoding), i.opcode);
}

std::string instruction(const s::gfx10::Instruction& i, bool wave64) {
    std::string words;
    for (auto word : i.words) {
        if (!words.empty()) {
            words += ' ';
        }
        words += std::format("{:08X}", word);
    }
    auto name = i.name() ? i.text(wave64) : "<" + opcode(i) + ">";
    return std::format("    {:06x}: {:<44} {}", i.offset, words, name);
}

std::uint64_t code_key(s::Bytes code) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (auto byte : code) {
        hash = (hash ^ byte) * 0x100000001b3ULL;
    }
    return hash;
}

struct Totals {
    std::size_t containers = 0, files = 0, dxil = 0, bitcode = 0, standard = 0, xdat = 0, xbop = 0;
    std::size_t native = 0, decoded = 0, instructions = 0;
    std::map<s::HwStage, std::size_t> stages;
    std::map<std::string, std::size_t> kinds, native_errors, unnamed;
    std::map<std::string_view, std::size_t> decode_errors;

    void file(const path& p, bool verbose, bool disasm);
    void report() const;
};

void Totals::file(const path& p, bool verbose, bool disasm) {
    if (file_len(p).value_or(0) > max_shader_file) {
        eprintln("skipping large file {}", display(p));
        return;
    }
    auto data = read_file(p);
    if (!data) {
        return;
    }
    const auto before = containers;
    for (const auto& source : shader_sources(*data)) {
        std::vector<std::uint8_t> unpacked;
        auto bytes = source.bytes(unpacked);
        if (!bytes) {
            eprintln("corrupt record {}{}", display(p), source.label());
            continue;
        }
        const auto container = s::Container::parse(*bytes);
        if (!container) {
            continue;
        }
        ++containers;
        std::string line = "no parsable DXIL program";
        std::vector<std::string> listing;
        if (const auto* part = container->part(s::FourCC::DXIL)) {
            ++dxil;
            if (auto program = s::DxilProgram::parse(part->data)) {
                ++bitcode;
                standard += program->is_standard_layout();
                auto extras = program->xbox_extras();
                xdat += extras.xdat;
                xbop += extras.xbop;
                auto kind = program->kind.debug();
                ++kinds[kind];
                line = std::format("{} sm{}.{} bitcode {} B, xdat {}, xbop {}", kind,
                                   program->shader_model.first, program->shader_model.second,
                                   program->bitcode.size(), extras.xdat, extras.xbop);
            }
            auto programs = s::native_programs(part->data);
            if (!programs) {
                auto error = programs.error().to_string();
                ++native_errors[error];
                line += ", native: " + error;
            } else if (!programs->empty()) {
                ++native;
                line += ", native";
                for (const auto& n : *programs) {
                    ++stages[n.stage];
                    line += std::format(" {} {} B", s::debug(n.stage), n.code.size());
                    auto insts = s::gfx10::decode(n.code);
                    if (!insts) {
                        auto error = insts.error();
                        ++decode_errors[error.kind == s::ShaderError::Kind::Isa ? error.text : "other"];
                        line += " (" + error.to_string() + ")";
                        continue;
                    }
                    ++decoded;
                    instructions += insts->size();
                    if (disasm) {
                        listing.push_back(std::format("    code {} B, FNV-1a {:#018x}", n.code.size(), code_key(n.code)));
                        for (const auto& param : n.layout) {
                            listing.push_back("    " + param.debug());
                        }
                        for (const auto& resource : n.used) {
                            listing.push_back("    " + resource.debug());
                        }
                    }
                    for (const auto& inst : *insts) {
                        if (!inst.name()) {
                            ++unnamed[opcode(inst)];
                        }
                        if (disasm) {
                            listing.push_back(instruction(inst, n.wave64));
                        }
                    }
                }
            }
        }
        if (verbose) {
            println("{}{}: {}", display(p), source.label(), line);
            for (const auto& entry : listing) {
                println("{}", entry);
            }
        }
    }
    files += containers != before;
}

void Totals::report() const {
    println("containers found       {} (in {} files)", containers, files);
    println("  with DXIL part       {}", dxil);
    println("  with LLVM bitcode    {}", bitcode);
    println("  PC-standard layout   {}", standard);
    println("  XDAT prefix          {}", xdat);
    println("  xbop trailer         {}", xbop);
    for (const auto& [kind, count] : kinds) {
        println("  {:<20} {}", kind, count);
    }
    println("  with native code     {}", native);
    for (const auto& [stage, count] : stages) {
        println("    {:<18} {}", s::debug(stage), count);
    }
    for (const auto& [error, count] : native_errors) {
        println("  native unreadable    {}: {}", count, error);
    }
    if (native != 0) {
        println("  decoded programs     {} ({} instructions)", decoded, instructions);
        for (const auto& [error, count] : decode_errors) {
            println("  decode failed        {}: {}", count, error);
        }
        std::vector<std::pair<std::string, std::size_t>> ranked(unnamed.begin(), unnamed.end());
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });
        for (std::size_t i = 0; i < std::min<std::size_t>(10, ranked.size()); ++i) {
            println("  opcode not in table  {} x{}", ranked[i].first, ranked[i].second);
        }
    }
    if (containers == 0) {
        println("(none found: shaders may sit in compressed or encrypted archives)");
    }
}

} // namespace

Result shader_run(std::vector<path> paths, bool verbose, bool disasm) {
    auto roots = default_paths(std::move(paths));
    if (!roots) {
        return std::unexpected(roots.error());
    }
    Totals totals;
    for (const auto& root : *roots) {
        walk_files(root, [&](const path& file) { totals.file(file, verbose, disasm); });
    }
    totals.report();
    return {};
}
} // namespace larp::app
