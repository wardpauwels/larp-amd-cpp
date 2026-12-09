// The command line, parsed as clap's derive in apps/larp/src/main.rs parses
// it: the same arguments, the same help screens and the same messages for a
// wrong one (clap's own texts, its suggestions, its colours on a terminal).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "out.hpp"

namespace larp::app::cli {

enum class Unimplemented : std::uint8_t { Trap, Zero };
enum class Console : std::uint8_t { SeriesX, SeriesS };

struct Inspect {
    path file;
    bool imports = false;
    bool exports = false;
};
struct Census {
    std::vector<path> paths;
    bool strict = false;
    bool missing = false;
};
struct LibExports {
    path lib;
    bool list = false;
};
struct ShaderInfo {
    std::vector<path> paths;
    bool verbose = false;
    bool disasm = false;
};
struct Translate {
    std::vector<path> paths;
    bool validate = false;
    bool pipelines = false;
    bool list = false;
    std::optional<std::uint64_t> jobs;
};
struct Run {
    path exe;
    Unimplemented unimplemented = Unimplemented::Trap;
    bool strict = false;
    bool execute = false;
    Console console = Console::SeriesX;
    std::optional<std::uint64_t> stream_budget;
    std::optional<std::uint64_t> card_budget;
    std::vector<std::string> title_args;
};
struct ConfigCmd {};
struct ZipLogs {};
struct NvProfile {
    std::optional<std::uint32_t> mb;
    bool remove = false;
    std::vector<std::string> exes;
};

struct Cli {
    std::optional<std::string> lang;
    std::variant<Inspect, Census, LibExports, ShaderInfo, Translate, Run, ConfigCmd, ZipLogs, NvProfile> command;
};

// What the command line asks the program to do instead of a command: print
// `text` to stdout or stderr and exit with `code`.
struct Exit {
    int code = 0;
    bool to_stderr = false;
    std::string text;
};

// `args` are the arguments after the program's name; `bin` its file name.
// Colours are used where the stream is a terminal (as clap does).
std::variant<Cli, Exit> parse(const std::vector<std::wstring>& args, std::string_view bin, std::string_view version,
                              bool color_stdout, bool color_stderr);

// Whether clap would colour output to the stream: a terminal, unless
// `NO_COLOR` or `CLICOLOR=0`; `CLICOLOR_FORCE` forces it.
bool use_color(bool is_stdout);

} // namespace larp::app::cli
