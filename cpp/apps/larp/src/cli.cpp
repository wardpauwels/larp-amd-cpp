#include "cli.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::app::cli {

namespace rust = core::rust;

namespace {

// --- clap's colours: everything is written with them, and taken off for a
// stream that is not a terminal ---

constexpr const char* RESET = "\x1b[0m";
std::string bold(std::string_view s) { return "\x1b[1m" + std::string(s) + RESET; }
std::string yellow(std::string_view s) { return "\x1b[33m" + std::string(s) + RESET; }
std::string green(std::string_view s) { return "\x1b[32m" + std::string(s) + RESET; }
std::string heading(std::string_view s) { return "\x1b[1m\x1b[4m" + std::string(s) + RESET; }

std::string strip_colors(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\x1b' && i + 1 < s.size() && s[i + 1] == '[') {
            std::size_t j = i + 2;
            while (j < s.size() && ((s[j] >= '0' && s[j] <= '9') || s[j] == ';')) {
                ++j;
            }
            if (j < s.size() && s[j] == 'm') {
                i = j;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

// --- the arguments ---

enum class Kind : std::uint8_t { Flag, Option, Positional };
enum class Type : std::uint8_t { Str, Path, U64, U32, Usize, Choice };

struct Arg {
    std::string id;
    std::string long_name;
    std::string value_name;
    Kind kind = Kind::Flag;
    bool required = false;
    bool multiple = false;
    bool last = false;
    Type type = Type::Str;
    std::vector<std::string> choices;

    // clap's `Display` of the argument.
    std::string display() const {
        switch (kind) {
        case Kind::Flag:
            return "--" + long_name;
        case Kind::Option:
            return "--" + long_name + " <" + value_name + ">";
        case Kind::Positional:
            return (required ? "<" + value_name + ">" : "[" + value_name + "]") + (multiple ? "..." : "");
        }
        return {};
    }
};

struct Command {
    std::string name;
    std::vector<Arg> args; // as declared; the global --lang is not among them
};

Arg flag(std::string id, std::string long_name) {
    Arg a;
    a.id = std::move(id);
    a.long_name = std::move(long_name);
    return a;
}
Arg option(std::string id, std::string long_name, std::string value_name, Type type, bool multiple = false) {
    Arg a = flag(std::move(id), std::move(long_name));
    a.kind = Kind::Option;
    a.value_name = std::move(value_name);
    a.type = type;
    a.multiple = multiple;
    return a;
}
Arg positional(std::string id, std::string value_name, Type type, bool required, bool multiple, bool last = false) {
    Arg a;
    a.id = std::move(id);
    a.kind = Kind::Positional;
    a.value_name = std::move(value_name);
    a.type = type;
    a.required = required;
    a.multiple = multiple;
    a.last = last;
    return a;
}

Arg lang_arg() { return option("lang", "lang", "TAG", Type::Str); }

std::vector<Command> make_commands() {
    std::vector<Command> c;
    c.push_back({"inspect",
                 {positional("file", "FILE", Type::Path, true, false), flag("imports", "imports"),
                  flag("exports", "exports")}});
    c.push_back({"census",
                 {positional("paths", "PATHS", Type::Path, false, true), flag("strict", "strict"),
                  flag("missing", "missing")}});
    c.push_back({"lib-exports", {positional("lib", "LIB", Type::Path, true, false), flag("list", "list")}});
    c.push_back({"shader-info",
                 {positional("paths", "PATHS", Type::Path, false, true), flag("verbose", "verbose"),
                  flag("disasm", "disasm")}});
    c.push_back({"translate",
                 {positional("paths", "PATHS", Type::Path, false, true), flag("validate", "validate"),
                  flag("pipelines", "pipelines"), flag("list", "list"), option("jobs", "jobs", "JOBS", Type::Usize)}});
    Arg unimpl = option("unimplemented", "unimplemented", "UNIMPLEMENTED", Type::Choice);
    unimpl.choices = {"trap", "zero"};
    Arg console = option("console", "console", "CONSOLE", Type::Choice);
    console.choices = {"series-x", "series-s"};
    c.push_back({"run",
                 {positional("exe", "EXE", Type::Path, true, false), unimpl, flag("strict", "strict"),
                  flag("execute", "execute"), console, option("stream_budget", "stream-budget", "MB", Type::U64),
                  option("card_budget", "card-budget", "MB", Type::U64),
                  positional("title_args", "TITLE_ARGS", Type::Str, false, true, true)}});
    c.push_back({"config", {}});
    c.push_back({"zip-logs", {}});
    c.push_back({"nv-profile",
                 {option("mb", "mb", "MB", Type::U32), flag("remove", "remove"),
                  option("exes", "exe", "EXE", Type::Str, true)}});
    return c;
}

struct Help {
    const char* name;
    const char* text;
};
const Help HELP[] = {
#include "cli_help.inc"
};

std::string help_text(std::string_view name, std::string_view bin) {
    for (const Help& h : HELP) {
        if (name == h.name) {
            std::string_view in = h.text;
            std::string_view from = "larp.exe";
            std::string out;
            std::size_t at = 0;
            for (;;) {
                std::size_t hit = in.find(from, at);
                if (hit == std::string_view::npos) {
                    break;
                }
                out.append(in, at, hit - at);
                out += bin;
                at = hit + from.size();
            }
            out.append(in, at, std::string_view::npos);
            return out;
        }
    }
    return {};
}

// --- strsim's Jaro, which clap suggests with ---

double jaro(std::string_view a_text, std::string_view b_text) {
    auto chars = [](std::string_view s) {
        std::vector<char32_t> v;
        std::size_t pos = 0;
        while (pos < s.size()) {
            v.push_back(rust::next_char(s, pos));
        }
        return v;
    };
    std::vector<char32_t> a = chars(a_text);
    std::vector<char32_t> b = chars(b_text);
    std::size_t a_len = a.size();
    std::size_t b_len = b.size();
    if (a_len == 0 && b_len == 0) {
        return 1.0;
    }
    if (a_len == 0 || b_len == 0) {
        return 0.0;
    }
    std::size_t search_range = std::max(a_len, b_len) / 2;
    search_range = search_range > 0 ? search_range - 1 : 0;
    std::vector<bool> a_flags(a_len, false);
    std::vector<bool> b_flags(b_len, false);
    std::size_t matches = 0;
    for (std::size_t i = 0; i < a_len; ++i) {
        std::size_t min_bound = i > search_range ? i - search_range : 0;
        std::size_t max_bound = std::min(b_len, i + search_range + 1);
        for (std::size_t j = 0; j < max_bound; ++j) {
            if (min_bound <= j && a[i] == b[j] && !b_flags[j]) {
                a_flags[i] = true;
                b_flags[j] = true;
                ++matches;
                break;
            }
        }
    }
    std::size_t transpositions = 0;
    if (matches != 0) {
        std::size_t bi = 0;
        for (std::size_t i = 0; i < a_len; ++i) {
            if (!a_flags[i]) {
                continue;
            }
            while (bi < b_len && !b_flags[bi]) {
                ++bi;
            }
            if (bi < b_len) {
                if (a[i] != b[bi]) {
                    ++transpositions;
                }
                ++bi;
            }
        }
    }
    transpositions /= 2;
    if (matches == 0) {
        return 0.0;
    }
    double m = static_cast<double>(matches);
    return (m / static_cast<double>(a_len) + m / static_cast<double>(b_len) +
            static_cast<double>(matches - transpositions) / m) /
           3.0;
}

// clap's `did_you_mean`: the candidate nearest to `v` (the last of the best on
// a tie) with a confidence over 0.7.
std::optional<std::string> did_you_mean(std::string_view v, const std::vector<std::string>& candidates) {
    std::vector<std::pair<double, std::string>> scored;
    for (const auto& c : candidates) {
        double j = jaro(v, c);
        if (j > 0.7) {
            scored.emplace_back(j, c);
        }
    }
    if (scored.empty()) {
        return std::nullopt;
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    return scored.back().second;
}

// `<u64 as FromStr>` and its kin: an optional `+`, digits that fit. The text
// of the error, or nothing.
std::optional<std::string> parse_uint(std::string_view s, std::uint64_t max, std::uint64_t& value) {
    if (s.empty()) {
        return "cannot parse integer from empty string";
    }
    std::string_view digits = s;
    if (digits[0] == '+') {
        digits.remove_prefix(1);
    }
    if (digits.empty()) {
        return "invalid digit found in string";
    }
    std::uint64_t acc = 0;
    bool overflow = false;
    for (char c : digits) {
        if (c < '0' || c > '9') {
            return "invalid digit found in string";
        }
        if (!overflow) {
            auto d = static_cast<std::uint64_t>(c - '0');
            if (acc > (max - d) / 10) {
                overflow = true;
            } else {
                acc = acc * 10 + d;
            }
        }
    }
    if (overflow) {
        return "number too large to fit in target type";
    }
    value = acc;
    return std::nullopt;
}

// --- messages ---

struct Message {
    std::string body;
    std::vector<std::string> tips;
    std::optional<std::string> usage; // with its heading
};

std::string tip(std::string_view text) { return "  " + green("tip:") + " " + std::string(text); }

std::string render_error(const Message& m) {
    std::string out = "\x1b[1m\x1b[31merror:\x1b[0m " + m.body + "\n";
    if (!m.tips.empty()) {
        out += '\n';
        for (const auto& t : m.tips) {
            out += t + "\n";
        }
    }
    if (m.usage) {
        out += "\n" + *m.usage + "\n";
    }
    out += "\nFor more information, try '" + bold("--help") + "'.\n";
    return out;
}

std::string possible_values(const Arg& a) {
    std::string s = "\n  [possible values: ";
    for (std::size_t i = 0; i < a.choices.size(); ++i) {
        s += (i ? ", " : "") + green(a.choices[i]);
    }
    return s + "]";
}

class Parser {
public:
    Parser(std::string_view bin, std::string_view version, bool color_stdout, bool color_stderr)
        : bin_(bin), version_(version), color_stdout_(color_stdout), color_stderr_(color_stderr) {}

    std::variant<Cli, Exit> run(const std::vector<std::wstring>& args);

private:
    std::vector<Command> commands_ = make_commands();
    std::string bin_;
    std::string version_;
    bool color_stdout_;
    bool color_stderr_;

    // The state of the parse.
    const Command* cmd_ = nullptr; // nullptr: the program itself
    bool have_sub_ = false;
    bool is_help_ = false;
    bool after_dd_ = false;
    std::size_t positional_at_ = 0;
    std::vector<std::string> present_;                         // ids given, in order
    std::map<std::string, std::vector<std::string>> values_;   // by id
    std::map<std::string, std::vector<std::wstring>> paths_;   // by id, as given
    std::vector<std::string> help_names_;

    Exit exit_out(int code, bool to_stderr, std::string text) const {
        bool color = to_stderr ? color_stderr_ : color_stdout_;
        return Exit{code, to_stderr, color ? std::move(text) : strip_colors(text)};
    }
    Exit fail(const Message& m) const { return exit_out(2, true, render_error(m)); }

    const Command* find_command(std::string_view name) const {
        for (const Command& c : commands_) {
            if (c.name == name) {
                return &c;
            }
        }
        return nullptr;
    }

    std::vector<std::string> subcommand_names() const {
        std::vector<std::string> names;
        for (const Command& c : commands_) {
            names.push_back(c.name);
        }
        names.push_back("help");
        return names;
    }

    // The arguments the current command takes: its own and the global one.
    std::vector<Arg> args_of(const Command* c) const {
        std::vector<Arg> v;
        if (c) {
            v = c->args;
        }
        v.push_back(lang_arg());
        return v;
    }

    std::optional<Arg> find_long(std::string_view name) const {
        for (const Arg& a : args_of(cmd_)) {
            if (a.kind != Kind::Positional && a.long_name == name) {
                return a;
            }
        }
        return std::nullopt;
    }

    bool given(const std::string& id) const {
        return std::find(present_.begin(), present_.end(), id) != present_.end();
    }

    // The usage of a command (with its heading): in full when `used` is
    // empty, else for the arguments given.
    std::string usage(const Command* c, const std::vector<std::string>& used, bool full = true) const;

    Exit unexpected_argument(const std::string& text, bool flaglike) const;
    // Takes one value of `a`; an error ends the parse.
    std::optional<Exit> take_value(const Arg& a, const std::wstring& raw);
    std::optional<Exit> positional_value(const std::wstring& tok, const std::string& text);
    bool looks_known_flag(const std::wstring& nx) const;
};

std::string Parser::usage(const Command* c, const std::vector<std::string>& used, bool full) const {
    std::string out = heading("Usage:") + " " + bold(c ? bin_ + " " + c->name : bin_);
    if (!c) {
        return out + " [OPTIONS] <COMMAND>";
    }
    auto is_used = [&](const Arg& a) { return std::find(used.begin(), used.end(), a.id) != used.end(); };
    if (used.empty() && full) {
        out += " [OPTIONS]";
    } else {
        std::vector<std::string> displayed;
        const auto all = args_of(c);
        for (const auto& id : used) {
            const auto arg = std::find_if(all.begin(), all.end(), [&](const Arg& a) { return a.id == id; });
            if (arg == all.end() || std::find(displayed.begin(), displayed.end(), id) != displayed.end()) {
                continue;
            }
            displayed.push_back(id);
            const Arg& a = *arg;
            if (a.kind == Kind::Positional || !is_used(a)) {
                continue;
            }
            out += " " + bold("--" + a.long_name);
            if (a.kind == Kind::Option) {
                out += " <" + a.value_name + ">";
            }
        }
    }
    for (const Arg& a : c->args) {
        if (a.kind != Kind::Positional) {
            continue;
        }
        std::string dots = a.multiple ? "..." : "";
        if (a.required || is_used(a)) {
            out += " " + (a.last ? bold("--") + " " : std::string{}) + "<" + a.value_name + ">" + dots;
        } else if (a.last) {
            out += " " + bold("[--") + " <" + a.value_name + ">" + dots + bold("]");
        } else {
            out += " [" + a.value_name + "]" + dots;
        }
    }
    return out;
}

Exit Parser::unexpected_argument(const std::string& text, bool flaglike) const {
    Message m;
    m.body = "unexpected argument '" + yellow(text) + "' found";
    std::vector<std::string> used = present_;
    bool similar = false;
    if (flaglike && text.rfind("--", 0) == 0) {
        std::string name = text.substr(2);
        if (std::size_t eq = name.find('='); eq != std::string::npos) {
            name = name.substr(0, eq);
        }
        std::vector<std::string> longs;
        for (const Arg& a : args_of(cmd_)) {
            if (a.kind != Kind::Positional) {
                longs.push_back(a.long_name);
            }
        }
        longs.push_back("help");
        if (!cmd_) {
            longs.push_back("version");
        }
        if (auto s = did_you_mean(name, longs)) {
            m.tips.push_back(tip("a similar argument exists: '" + green("--" + *s) + "'"));
            if (auto a = find_long(*s)) {
                used.push_back(a->id);
            }
            similar = true;
        }
    }
    bool has_positionals = false;
    bool has_last = false;
    if (cmd_) {
        for (const Arg& a : cmd_->args) {
            if (a.kind == Kind::Positional) {
                has_positionals = true;
                has_last = has_last || a.last;
            }
        }
    }
    if (flaglike && has_positionals && (!similar || has_last)) {
        m.tips.push_back(tip("to pass '" + yellow(text) + "' as a value, use '" + green("-- " + text) + "'"));
    }
    if (!similar && cmd_) {
        for (const Arg& a : cmd_->args) {
            if (a.kind == Kind::Positional && !a.last) {
                std::erase(used, a.id);
            }
        }
    }
    m.usage = usage(cmd_, used, !(has_last && text.starts_with("--") && !similar && given("exe")));
    return fail(m);
}

std::optional<Exit> Parser::take_value(const Arg& a, const std::wstring& raw) {
    std::string v = rust::from_utf16_lossy(raw);
    if (a.type == Type::Path && v.empty()) {
        Message m;
        m.body = "a value is required for '" + yellow(a.display()) + "' but none was supplied";
        return fail(m);
    }
    if (a.type == Type::Choice) {
        if (std::find(a.choices.begin(), a.choices.end(), v) == a.choices.end()) {
            Message m;
            m.body = "invalid value '" + yellow(v) + "' for '" + bold(a.display()) + "'" + possible_values(a);
            if (auto s = did_you_mean(v, a.choices)) {
                m.tips.push_back(tip("a similar value exists: '" + green(*s) + "'"));
            }
            return fail(m);
        }
    } else if (a.type == Type::U64 || a.type == Type::U32 || a.type == Type::Usize) {
        std::uint64_t n = 0;
        auto e = parse_uint(v, ~0ull, n);
        if (a.type == Type::U32) {
            std::int64_t signed_value = 0;
            auto digits = std::string_view(v);
            if (digits.starts_with("+")) {
                digits.remove_prefix(1);
            }
            auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), signed_value);
            if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size() &&
                (signed_value < 0 || signed_value > 0xFFFFFFFFLL)) {
                e = std::format("{} is not in 0..=4294967295", signed_value);
            } else if (parsed.ec == std::errc::result_out_of_range ||
                       (!e && n > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))) {
                e = "number too large to fit in target type";
            }
        }
        if (e) {
            Message m;
            m.body = "invalid value '" + yellow(v) + "' for '" + bold(a.display()) + "': " + *e;
            return fail(m);
        }
    }
    values_[a.id].push_back(v);
    if (a.type == Type::Path) {
        paths_[a.id].push_back(raw);
    }
    return std::nullopt;
}

// A value that is not a flag, after the subcommand.
std::optional<Exit> Parser::positional_value(const std::wstring& tok, const std::string& text) {
    std::vector<const Arg*> pos;
    for (const Arg& a : cmd_->args) {
        if (a.kind == Kind::Positional && (!a.last || after_dd_)) {
            pos.push_back(&a);
        }
    }
    const Arg* target = nullptr;
    if (after_dd_) {
        for (const Arg* a : pos) {
            if (a->last) {
                target = a;
            }
        }
    }
    if (!target) {
        // the ones that are not `last`
        std::vector<const Arg*> plain;
        for (const Arg* a : pos) {
            if (!a->last) {
                plain.push_back(a);
            }
        }
        if (positional_at_ >= plain.size()) {
            Message m;
            m.body = "unexpected argument '" + yellow(text) + "' found";
            m.usage = usage(cmd_, {});
            return fail(m);
        }
        target = plain[positional_at_];
        if (!target->multiple) {
            ++positional_at_;
        }
    }
    if (auto err = take_value(*target, tok)) {
        return err;
    }
    if (!given(target->id)) {
        present_.push_back(target->id);
    }
    return std::nullopt;
}

// Whether `nx`, which follows an option, is a flag the command knows.
bool Parser::looks_known_flag(const std::wstring& nx) const {
    if (nx == L"--") {
        return true;
    }
    if (nx[1] == L'-') {
        std::wstring name = nx.substr(2);
        if (std::size_t eq = name.find(L'='); eq != std::wstring::npos) {
            name = name.substr(0, eq);
        }
        std::string n8 = rust::from_utf16_lossy(name);
        return n8 == "help" || (!cmd_ && n8 == "version") || find_long(n8).has_value();
    }
    return nx[1] == L'h' || (!cmd_ && nx[1] == L'V');
}

std::variant<Cli, Exit> Parser::run(const std::vector<std::wstring>& args) {
    if (args.empty()) {
        return exit_out(2, true, help_text("", bin_));
    }
    auto lossy = [](const std::wstring& w) { return rust::from_utf16_lossy(w); };

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::wstring& tok = args[i];
        std::string text = lossy(tok);

        if (!after_dd_ && tok == L"--" && have_sub_) {
            after_dd_ = true;
            continue;
        }

        bool flaglike = !after_dd_ && tok.size() >= 2 && tok[0] == L'-';
        if (flaglike && is_help_) {
            help_names_.push_back(text);
            continue;
        }

        if (flaglike && tok[1] == L'-') {
            std::wstring name_w = tok.substr(2);
            std::optional<std::wstring> inline_value;
            if (std::size_t eq = name_w.find(L'='); eq != std::wstring::npos) {
                inline_value = name_w.substr(eq + 1);
                name_w = name_w.substr(0, eq);
            }
            std::string name = lossy(name_w);
            if (name == "help" && !inline_value) {
                return exit_out(0, false, help_text(cmd_ ? cmd_->name : "", bin_));
            }
            if (name == "version" && !cmd_ && !inline_value) {
                return exit_out(0, false, "larp " + version_ + "\n");
            }
            auto a = find_long(name);
            if (!a) {
                return unexpected_argument(text, true);
            }
            bool seen = given(a->id);
            if (seen && !a->multiple) {
                Message m;
                m.body = "the argument '" + yellow(a->display()) + "' cannot be used multiple times";
                m.usage = usage(cmd_, {});
                return fail(m);
            }
            if (a->kind == Kind::Flag) {
                if (inline_value) {
                    Message m;
                    m.body = "unexpected value '" + yellow(lossy(*inline_value)) + "' for '" + bold(a->display()) +
                             "' found; no more were expected";
                    std::vector<std::string> used = present_;
                    used.push_back(a->id);
                    m.usage = usage(cmd_, used);
                    return fail(m);
                }
                present_.push_back(a->id);
                values_[a->id].push_back("1");
                continue;
            }
            std::wstring value;
            if (inline_value) {
                value = *inline_value;
            } else {
                bool have = i + 1 < args.size();
                if (have) {
                    const std::wstring& nx = args[i + 1];
                    if (nx.size() >= 2 && nx[0] == L'-') {
                        if (!looks_known_flag(nx)) {
                            return unexpected_argument(lossy(nx), true);
                        }
                        have = false;
                    }
                }
                if (!have) {
                    Message m;
                    m.body = "a value is required for '" + yellow(a->display()) + "' but none was supplied";
                    if (a->type == Type::Choice) {
                        m.body += possible_values(*a);
                    }
                    return fail(m);
                }
                value = args[++i];
            }
            if (auto err = take_value(*a, value)) {
                return *err;
            }
            if (!seen) {
                present_.push_back(a->id);
            }
            continue;
        }

        if (flaglike) {
            // a cluster of short flags: -h, and -V on the program
            for (std::size_t k = 1; k < tok.size(); ++k) {
                if (tok[k] == L'h') {
                    return exit_out(0, false, help_text(cmd_ ? cmd_->name : "", bin_));
                }
                if (tok[k] == L'V' && !cmd_) {
                    return exit_out(0, false, "larp " + version_ + "\n");
                }
                std::size_t units = (tok[k] >= 0xD800 && tok[k] < 0xDC00 && k + 1 < tok.size()) ? 2 : 1;
                return unexpected_argument("-" + lossy(tok.substr(k, units)), true);
            }
        }

        // a plain value
        if (!have_sub_) {
            if (const Command* c = find_command(text)) {
                cmd_ = c;
                have_sub_ = true;
                continue;
            }
            if (text == "help") {
                is_help_ = true;
                have_sub_ = true;
                continue;
            }
            Message m;
            m.body = "unrecognized subcommand '" + yellow(text) + "'";
            if (auto s = did_you_mean(text, subcommand_names())) {
                m.tips.push_back(tip("a similar subcommand exists: '" + green(*s) + "'"));
            }
            m.usage = usage(nullptr, {});
            return fail(m);
        }
        if (is_help_) {
            help_names_.push_back(text);
            continue;
        }
        if (auto err = positional_value(tok, text)) {
            return *err;
        }
    }

    Cli cli;
    if (auto it = values_.find("lang"); it != values_.end()) {
        cli.lang = it->second.back();
    }

    if (!have_sub_) {
        Message m;
        m.body = "'" + yellow(bin_) + "' requires a subcommand but one was not provided\n  [subcommands: ";
        std::vector<std::string> names = subcommand_names();
        for (std::size_t k = 0; k < names.size(); ++k) {
            m.body += (k ? ", " : "") + green(names[k]);
        }
        m.body += "]";
        m.usage = usage(nullptr, {});
        return fail(m);
    }

    if (is_help_) {
        const Command* at = nullptr;
        std::string name;
        for (const std::string& n : help_names_) {
            if (!at && name.empty()) {
                if (const Command* c = find_command(n)) {
                    at = c;
                    name = c->name;
                    continue;
                }
                if (n == "help") {
                    name = "help";
                    continue;
                }
            }
            Message m;
            m.body = "unrecognized subcommand '" + yellow(n) + "'";
            if (name == "help") {
                return exit_out(2, true, "\x1b[1m\x1b[31merror:\x1b[0m " + m.body + "\n\n" +
                                         heading("Usage:") + " " + bold(bin_ + " help") + " [COMMAND]...\n");
            }
            m.usage = usage(at, {});
            return fail(m);
        }
        return exit_out(0, false, help_text(name, bin_));
    }

    // the required arguments
    std::vector<std::string> missing;
    for (const Arg& a : cmd_->args) {
        if (a.required && !given(a.id)) {
            missing.push_back(green(a.display()));
        }
    }
    if (!missing.empty()) {
        Message m;
        m.body = "the following required arguments were not provided:";
        for (const auto& x : missing) {
            m.body += "\n  " + x;
        }
        m.usage = usage(cmd_, present_, false);
        return fail(m);
    }

    auto get = [&](const std::string& id) -> const std::vector<std::string>* {
        auto it = values_.find(id);
        return it == values_.end() ? nullptr : &it->second;
    };
    auto has = [&](const std::string& id) { return values_.count(id) != 0; };
    auto num = [&](const std::string& id) -> std::optional<std::uint64_t> {
        if (auto v = get(id)) {
            std::uint64_t n = 0;
            parse_uint(v->back(), ~0ull, n);
            return n;
        }
        return std::nullopt;
    };
    auto paths = [&](const std::string& id) {
        std::vector<path> out;
        for (const auto& w : paths_[id]) {
            out.emplace_back(w);
        }
        return out;
    };

    const std::string& n = cmd_->name;
    if (n == "inspect") {
        cli.command = Inspect{path(paths_["file"].front()), has("imports"), has("exports")};
    } else if (n == "census") {
        cli.command = Census{paths("paths"), has("strict"), has("missing")};
    } else if (n == "lib-exports") {
        cli.command = LibExports{path(paths_["lib"].front()), has("list")};
    } else if (n == "shader-info") {
        cli.command = ShaderInfo{paths("paths"), has("verbose"), has("disasm")};
    } else if (n == "translate") {
        cli.command = Translate{paths("paths"), has("validate"), has("pipelines"), has("list"), num("jobs")};
    } else if (n == "run") {
        Run r;
        r.exe = path(paths_["exe"].front());
        if (auto u = get("unimplemented")) {
            r.unimplemented = u->back() == "zero" ? Unimplemented::Zero : Unimplemented::Trap;
        }
        r.strict = has("strict");
        r.execute = has("execute");
        if (auto c = get("console")) {
            r.console = c->back() == "series-s" ? Console::SeriesS : Console::SeriesX;
        }
        r.stream_budget = num("stream_budget");
        r.card_budget = num("card_budget");
        if (auto t = get("title_args")) {
            r.title_args = *t;
        }
        cli.command = std::move(r);
    } else if (n == "config") {
        cli.command = ConfigCmd{};
    } else if (n == "zip-logs") {
        cli.command = ZipLogs{};
    } else {
        NvProfile v;
        if (auto m = num("mb")) {
            v.mb = static_cast<std::uint32_t>(*m);
        }
        v.remove = has("remove");
        if (auto e = get("exes")) {
            v.exes = *e;
        }
        cli.command = std::move(v);
    }
    return cli;
}

} // namespace

bool use_color(bool is_stdout) {
    if (auto v = rust::env_var_os(L"NO_COLOR"); v && !v->empty()) {
        return false;
    }
    if (auto v = rust::env_var_os(L"CLICOLOR_FORCE"); v && !v->empty() && *v != L"0") {
        return true;
    }
    if (auto v = rust::env_var_os(L"CLICOLOR"); v && *v == L"0") {
        return false;
    }
    HANDLE h = GetStdHandle(is_stdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    DWORD mode;
    if (h == nullptr || h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode)) {
        return false;
    }
    SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    return true;
}

std::variant<Cli, Exit> parse(const std::vector<std::wstring>& args, std::string_view bin, std::string_view version,
                              bool color_stdout, bool color_stderr) {
    Parser p(bin, version, color_stdout, color_stderr);
    return p.run(args);
}

} // namespace larp::app::cli
