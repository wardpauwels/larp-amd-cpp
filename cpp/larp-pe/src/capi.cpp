// C interface of the C++ larp-pe: the results packed into one buffer, in the
// format larp/pe/capi.h describes.
#include "larp/pe/capi.h"

#include <cstdlib>
#include <cstring>
#include <exception>

#include "larp/pe/implib.hpp"
#include "larp/pe/pe.hpp"

namespace {

using namespace larp::pe;

struct Writer {
    std::string out;

    void u8(uint8_t v) { out.push_back(char(v)); }
    void u16(uint16_t v) { put(&v, 2); }
    void u32(uint32_t v) { put(&v, 4); }
    void u64(uint64_t v) { put(&v, 8); }
    void str(const std::string& s) {
        u32(uint32_t(s.size()));
        out += s;
    }
    void put(const void* p, size_t n) { out.append(static_cast<const char*>(p), n); }  // x64: little-endian

    void symbol(const ImportSymbol& s) {
        if (auto* n = std::get_if<ImportByName>(&s)) {
            u8(0);
            u16(n->hint);
            str(n->name);
        } else {
            u8(1);
            u16(std::get<ImportByOrdinal>(s).ordinal);
        }
    }
    void modules(const std::vector<ImportModule>& ms) {
        u32(uint32_t(ms.size()));
        for (const auto& m : ms) {
            str(m.dll);
            u32(uint32_t(m.entries.size()));
            for (const auto& e : m.entries) {
                symbol(e.symbol);
                u32(e.iat_slot_rva);
            }
        }
    }
    void error(const PeError& e) {
        u8(e.kind == PeError::Kind::Unsupported ? 1 : 2);
        str(e.detail);
    }
};

larp_pe_buffer finish(const std::string& bytes) {
    larp_pe_buffer b{static_cast<uint8_t*>(std::malloc(bytes.size() ? bytes.size() : 1)), bytes.size()};
    if (!b.data) {
        std::abort();
    }
    std::memcpy(b.data, bytes.data(), bytes.size());
    return b;
}

// Nothing may unwind into Rust: a C++ exception (only out of memory here) ends
// the process, as an allocation failure does in Rust.
template <class F>
larp_pe_buffer guarded(F f) noexcept {
    try {
        Writer w;
        f(w);
        return finish(w.out);
    } catch (...) {
        std::abort();
    }
}

}  // namespace

extern "C" larp_pe_buffer larp_pe_parse_image(const uint8_t* data, size_t len) {
    return guarded([&](Writer& w) {
        auto r = ImageInfo::parse(std::span(data, len));
        if (!r) {
            w.error(r.error());
            return;
        }
        const ImageInfo& i = *r;
        w.u8(0);
        w.u16(i.machine);
        w.u16(i.characteristics);
        w.u32(i.timestamp);
        w.u16(i.subsystem);
        w.u16(i.dll_characteristics);
        w.u64(i.image_base);
        w.u32(i.size_of_image);
        w.u32(i.entry_rva);
        w.u64(i.stack_reserve);
        w.u64(i.stack_commit);
        w.u32(uint32_t(i.sections.size()));
        for (const auto& s : i.sections) {
            w.str(s.name);
            w.u32(s.rva);
            w.u32(s.virtual_size);
            w.u32(s.file_offset);
            w.u32(s.file_size);
            w.u32(s.characteristics);
        }
        w.modules(i.imports);
        w.modules(i.delay_imports);
        w.u32(uint32_t(i.exports.size()));
        for (const auto& e : i.exports) {
            w.u8(e.name ? 1 : 0);
            if (e.name) {
                w.str(*e.name);
            }
            w.u16(e.ordinal);
            w.u8(e.rva ? 1 : 0);
            if (e.rva) {
                w.u32(*e.rva);
            }
            w.u8(e.forward ? 1 : 0);
            if (e.forward) {
                w.str(*e.forward);
            }
        }
        w.u8(i.tls ? 1 : 0);
        if (i.tls) {
            w.u32(i.tls->directory_rva);
            w.u64(i.tls->callbacks_va);
            w.u32(uint32_t(i.tls->callback_rvas.size()));
            for (uint32_t r2 : i.tls->callback_rvas) {
                w.u32(r2);
            }
        }
        w.u8(i.has_relocations);
        w.u8(i.has_exception_table);
        w.u8(i.has_load_config);
        w.u8(i.codeview ? 1 : 0);
        if (i.codeview) {
            w.str(i.codeview->pdb_path);
            w.put(i.codeview->guid.data(), 16);
            w.u32(i.codeview->age);
        }
    });
}

extern "C" larp_pe_buffer larp_pe_parse_import_library(const uint8_t* data, size_t len) {
    return guarded([&](Writer& w) {
        auto r = implib::ImportLibrary::parse(std::span(data, len));
        if (!r) {
            w.error(r.error());
            return;
        }
        w.u8(0);
        w.u32(uint32_t(r->imports.size()));
        for (const auto& imp : r->imports) {
            w.str(imp.dll);
            w.symbol(imp.export_);
            w.u8(uint8_t(imp.kind));
        }
        w.u64(r->other_members);
    });
}

extern "C" void larp_pe_free(larp_pe_buffer buffer) { std::free(buffer.data); }
