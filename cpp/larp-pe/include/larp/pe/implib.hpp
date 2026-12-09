// COFF import libraries (`.lib`).
//
// C++ port of crates/larp-pe/src/implib.rs. An umbrella import library tells
// us which DLL provides each API that a console title may link against. That
// is the map the runtime needs to decide which of our implementations answers
// which import.
#pragma once

#include <compare>
#include <cstddef>
#include <string>
#include <vector>

#include "larp/pe/pe.hpp"

namespace larp::pe::implib {

enum class LibImportKind { Code, Data, Const };

// One `dll!export` pair described by an import library.
struct LibImport {
    std::string dll;
    ImportSymbol export_;
    LibImportKind kind = LibImportKind::Code;
    auto operator<=>(const LibImport&) const = default;
};

// Result of reading an import library.
struct ImportLibrary {
    std::vector<LibImport> imports;
    // Members that are not short-format import objects (regular objects,
    // long-format import descriptors). Reported so nothing is silently lost.
    size_t other_members = 0;

    static Result<ImportLibrary> parse(std::span<const uint8_t> data);
};

}  // namespace larp::pe::implib
