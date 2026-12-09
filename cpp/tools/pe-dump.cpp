// pe-dump: prints everything larp-pe reads from files, in the same format as
// crates/larp-pe/examples/pe-dump.rs, so the C++ port can be diffed against
// the Rust crate.
//
//   pe-dump FILE...                     a dump of each file
//   pe-dump @LIST                       the files named in LIST, one per line
//   pe-dump --fuzz SEED COUNT FILE...   COUNT damaged copies of each file, one
//                                       hash of the dump per copy
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "larp/pe/implib.hpp"
#include "larp/pe/layout.hpp"
#include "larp/pe/pe.hpp"

using namespace larp::pe;

namespace {

std::string opt_u32(std::optional<uint32_t> v) { return v ? std::format("{:x}", *v) : "-"; }
std::string opt_size(std::optional<size_t> v) { return v ? std::format("{:x}", *v) : "-"; }

std::string symbol_text(const ImportSymbol& s) {
    if (auto* n = std::get_if<ImportByName>(&s)) {
        return std::format("name {} hint {}", n->name, n->hint);
    }
    return std::format("ordinal {} ({})", std::get<ImportByOrdinal>(s).ordinal, to_string(s));
}

void dump_modules(std::string& out, const char* what, const std::vector<ImportModule>& modules) {
    for (const auto& m : modules) {
        out += std::format("{} {} ({})\n", what, m.dll, m.entries.size());
        for (const auto& e : m.entries) {
            out += std::format("  {} iat {:x}\n", symbol_text(e.symbol), e.iat_slot_rva);
        }
    }
}

std::string dump(std::span<const uint8_t> data) {
    std::string out;
    auto image = ImageInfo::parse(data);
    if (!image) {
        out += std::format("image error: {}\n", image.error().message());
    } else {
        const ImageInfo& i = *image;
        out += std::format(
            "image machine {:04x} chars {:04x} time {} subsystem {} {} dllchars {:04x} base {:x} size {:x} entry {:x} "
            "stack {:x}/{:x}\n",
            i.machine, i.characteristics, i.timestamp, i.subsystem, i.subsystem_name(), i.dll_characteristics,
            i.image_base, i.size_of_image, i.entry_rva, i.stack_reserve, i.stack_commit);
        out += std::format("flags dll {} relocs {} exceptions {} load_config {} import_count {}\n", i.is_dll(),
                           i.has_relocations, i.has_exception_table, i.has_load_config, i.import_count());
        for (const auto& s : i.sections) {
            out += std::format("section {} rva {:x} vsize {:x} offset {:x} size {:x} chars {:08x} -> {} {} {}\n",
                               s.name, s.rva, s.virtual_size, s.file_offset, s.file_size, s.characteristics,
                               opt_u32(i.rva_to_file_offset(s.rva)),
                               opt_u32(i.rva_to_file_offset(s.rva + s.virtual_size - 1)),
                               opt_u32(i.rva_to_file_offset(s.rva + s.virtual_size)));
        }
        out += std::format("entry -> {}\n", opt_u32(i.rva_to_file_offset(i.entry_rva)));
        dump_modules(out, "import", i.imports);
        dump_modules(out, "delay", i.delay_imports);
        for (const auto& e : i.exports) {
            out += std::format("export {} ordinal {} rva {} forward {}\n", e.name.value_or("-"), e.ordinal,
                               opt_u32(e.rva), e.forward.value_or("-"));
        }
        if (i.tls) {
            out += std::format("tls dir {:x} callbacks {:x}:", i.tls->directory_rva, i.tls->callbacks_va);
            for (uint32_t r : i.tls->callback_rvas) {
                out += std::format(" {:x}", r);
            }
            out += "\n";
        }
        if (i.codeview) {
            out += std::format("codeview {} age {} key {}\n", i.codeview->pdb_path, i.codeview->age,
                               i.codeview->symbol_key());
        }
    }
    out += std::format("layout opt {} file {} dirs", opt_size(layout::optional_header_offset(data)),
                       opt_size(layout::file_header_offset(data)));
    for (size_t d = 0; d < 16; ++d) {
        out += " " + opt_size(layout::data_directory_offset(data, d));
    }
    out += "\n";

    auto lib = implib::ImportLibrary::parse(data);
    if (!lib) {
        out += std::format("implib error: {}\n", lib.error().message());
    } else {
        out += std::format("implib imports {} other {}\n", lib->imports.size(), lib->other_members);
        for (const auto& imp : lib->imports) {
            static const char* kinds[] = {"code", "data", "const"};
            out += std::format("  {} {} {}\n", imp.dll, symbol_text(imp.export_), kinds[int(imp.kind)]);
        }
    }
    return out;
}

std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// xorshift64*, the same sequence as the Rust tool.
struct Rng {
    uint64_t s;
    uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 2685821657736338717ull;
    }
};

uint64_t fnv1a(const std::string& text) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : text) {
        h = (h ^ c) * 0x100000001b3ull;
    }
    return h;
}

// A copy with a few bytes changed (mostly in the headers) and sometimes cut short.
std::vector<uint8_t> damage(const std::vector<uint8_t>& original, Rng& rng) {
    std::vector<uint8_t> d = original;
    if (d.empty()) {
        return d;
    }
    const uint64_t changes = 1 + rng.next() % 8;
    for (uint64_t c = 0; c < changes; ++c) {
        const uint64_t r = rng.next();
        const uint64_t window = (r & 1) ? d.size() : std::min<uint64_t>(d.size(), 1024);
        const uint64_t at = (r >> 8) % window;
        d[at] = uint8_t(rng.next());
    }
    if (rng.next() % 10 == 0) {
        d.resize(size_t(rng.next() % d.size()));
    }
    return d;
}

}  // namespace

int main(int argc, char** argv) {
    _setmode(_fileno(stdout), _O_BINARY);  // plain LF line ends, as the Rust tool writes
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() >= 3 && args[0] == "--fuzz") {
        Rng rng{std::strtoull(args[1].c_str(), nullptr, 10) | 1};
        const uint64_t count = std::strtoull(args[2].c_str(), nullptr, 10);
        for (size_t f = 3; f < args.size(); ++f) {
            const auto original = read_file(args[f]);
            for (uint64_t n = 0; n < count; ++n) {
                const auto copy = damage(original, rng);
                const std::string text = dump(copy);
                const auto first_line = text.substr(0, text.find('\n'));
                std::printf("%s %llu %016llx %s\n", args[f].c_str(), (unsigned long long)n,
                            (unsigned long long)fnv1a(text), first_line.c_str());
            }
        }
        return 0;
    }
    std::vector<std::string> files;
    for (const auto& a : args) {
        if (!a.empty() && a[0] == '@') {
            std::ifstream list(a.substr(1));
            for (std::string line; std::getline(list, line);) {
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (!line.empty()) {
                    files.push_back(line);
                }
            }
        } else {
            files.push_back(a);
        }
    }
    for (const auto& path : files) {
        const auto data = read_file(path);
        std::string text = std::format("== {} ({} bytes)\n", path, data.size()) + dump(data);
        std::fwrite(text.data(), 1, text.size(), stdout);
    }
    return 0;
}
