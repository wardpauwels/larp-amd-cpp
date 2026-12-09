#include <map>

#include "app.hpp"
#include "blake3.h"
#include "larp/pe/implib.hpp"
#include "larp/pe/layout.hpp"
#include "larp/pe/pe.hpp"

namespace larp::app {

namespace {

const char* yes(bool b) { return b ? "yes" : "no"; }

std::string dll_flags(std::uint16_t v) {
    namespace f = pe::layout::dll_flags;
    const std::pair<std::uint16_t, const char*> names[] = {
        {f::HIGH_ENTROPY_VA, "high-entropy-va"}, {f::DYNAMIC_BASE, "dynamic-base"}, {f::FORCE_INTEGRITY, "force-integrity"},
        {f::NX_COMPAT, "nx"},                    {f::APPCONTAINER, "appcontainer"}, {f::GUARD_CF, "cfg"},
    };
    std::string set;
    for (const auto& [flag, name] : names) {
        if (v & flag) {
            if (!set.empty()) {
                set += ", ";
            }
            set += name;
        }
    }
    return set.empty() ? std::string() : "  (" + set + ")";
}

std::string trim_nul(std::string_view s) {
    while (!s.empty() && s.back() == '\0') {
        s.remove_suffix(1);
    }
    return std::string(s);
}

} // namespace

Result inspect_run(const path& file, bool list_imports, bool list_exports) {
    auto data = read_file(file);
    if (!data) {
        return std::unexpected(io_error("reading " + display(file), data.error()));
    }
    auto parsed = pe::ImageInfo::parse(*data);
    if (!parsed) {
        return std::unexpected(Error(parsed.error().message()).context("parsing " + display(file)));
    }
    const pe::ImageInfo& info = *parsed;

    println("file           {}", display(file));
    std::uint8_t digest[BLAKE3_OUT_LEN];
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    blake3_hasher_update(&hasher, data->data(), data->size());
    blake3_hasher_finalize(&hasher, digest, sizeof digest);
    std::string hex;
    for (std::uint8_t b : digest) {
        hex += std::format("{:02x}", b);
    }
    println("blake3         {}", hex);
    if (info.codeview) {
        println("pdb            {}  (key {})", info.codeview->pdb_path, info.codeview->symbol_key());
    }
    println("kind           {}", info.is_dll() ? "dll" : "exe");
    println("subsystem      {} ({})", info.subsystem, info.subsystem_name());
    println("image base     {:#x}  size {:#x}", info.image_base, info.size_of_image);
    println("entry rva      {:#x}", info.entry_rva);
    println("stack          reserve {:#x} commit {:#x}", info.stack_reserve, info.stack_commit);
    println("dll flags      {:#06x}{}", info.dll_characteristics, dll_flags(info.dll_characteristics));
    println("relocations    {}   exception table {}   load config {}", yes(info.has_relocations),
            yes(info.has_exception_table), yes(info.has_load_config));
    if (info.tls) {
        println("tls            {} callback(s)", info.tls->callback_rvas.size());
    }

    println("\nsections");
    for (const auto& s : info.sections) {
        println("  {} rva {:#010x} vsize {:#010x} raw {:#010x} flags {:#010x}", pad_right(trim_nul(s.name), 8), s.rva,
                s.virtual_size, s.file_size, s.characteristics);
    }

    println("\nimports        {} functions from {} DLLs", info.import_count(), info.imports.size());
    for (const auto& m : info.imports) {
        println("  {} {}", pad_right(m.dll, 48), pad_left(std::to_string(m.entries.size()), 5));
        if (list_imports) {
            for (const auto& e : m.entries) {
                println("      {}", pe::to_string(e.symbol));
            }
        }
    }
    if (!info.delay_imports.empty()) {
        println("\ndelay-load imports");
        for (const auto& m : info.delay_imports) {
            println("  {} {}", pad_right(m.dll, 48), pad_left(std::to_string(m.entries.size()), 5));
            if (list_imports) {
                for (const auto& e : m.entries) {
                    println("      {}", pe::to_string(e.symbol));
                }
            }
        }
    }

    println("\nexports        {}", info.exports.size());
    if (list_exports) {
        for (const auto& e : info.exports) {
            std::string name = e.name ? *e.name : "(by ordinal)";
            std::string ord = pad_left(std::to_string(e.ordinal), 5);
            if (e.forward) {
                println("  {}  {} -> {}", ord, name, *e.forward);
            } else if (e.rva) {
                println("  {}  {}  {:#x}", ord, name, *e.rva);
            } else {
                println("  {}  {}", ord, name);
            }
        }
    }
    return {};
}

Result lib_exports(const path& lib, bool list) {
    auto data = read_file(lib);
    if (!data) {
        return std::unexpected(io_error("reading " + display(lib), data.error()));
    }
    auto parsed = pe::implib::ImportLibrary::parse(*data);
    if (!parsed) {
        return std::unexpected(Error(parsed.error().message()).context("parsing " + display(lib)));
    }
    std::map<std::string, std::vector<std::string>> by_dll;
    for (const auto& i : parsed->imports) {
        by_dll[ascii_lower(i.dll)].push_back(pe::to_string(i.export_));
    }
    println("{} exports from {} DLLs ({} other members)", parsed->imports.size(), by_dll.size(),
            parsed->other_members);
    for (const auto& [dll, names] : by_dll) {
        println("{} {}", pad_right(dll, 60), pad_left(std::to_string(names.size()), 5));
        if (list) {
            for (const auto& n : names) {
                println("    {}", n);
            }
        }
    }
    return {};
}

} // namespace larp::app
