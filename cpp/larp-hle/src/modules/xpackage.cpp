#include "larp/hle/modules/xpackage.hpp"

#include <filesystem>
#include <format>
#include <mutex>

#include "larp/core/logging.hpp"
#include "larp/hle/modules/xasync.hpp"
#include "larp/hle/runtime.hpp"

namespace larp::hle::xpackage {

using namespace xgameruntime;
namespace log = core::logging;

constexpr std::string_view TARGET = "larp_hle::modules::xpackage";

const Guid PROVIDER = {0xaf406016, 0xe850, 0x4aa8, {0xa8, 0x8d, 0x2f, 0x3d, 0xcb, 0x9d, 0xac, 0x7e}};
const Guid IID_2026 = {0x0b9d556e, 0xab70, 0x43f4, {0xba, 0xa0, 0x99, 0x99, 0xac, 0x4c, 0xb0, 0x40}};

std::string identifier() { return std::format("{:08X}", runtime::title().id); }

namespace {

bool is_ours(const char* id) {
    auto t = text(id);
    return t && *t == identifier();
}

std::uint64_t size_of_dir(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::directory_iterator it(dir, ec), end;
    if (ec) {
        return 0;
    }
    std::uint64_t total = 0;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            break;
        }
        std::error_code e2;
        if (it->is_directory(e2) && !e2) {
            total += size_of_dir(it->path());
        } else {
            auto size = it->file_size(e2);
            if (!e2) {
                total += size;
            }
        }
    }
    return total;
}

// Bytes in the package folder, counted once.
std::uint64_t package_bytes() {
    static std::once_flag once;
    static std::uint64_t bytes = 0;
    std::call_once(once, [] {
        if (auto base = runtime::main_image()) {
            if (auto exe = runtime::image_path(*base)) {
                if (exe->has_parent_path()) {
                    bytes = size_of_dir(exe->parent_path());
                }
            }
        }
    });
    return bytes;
}

using This = const Object*;

HRESULT current_identifier(This, std::size_t size, std::uint8_t* buffer) {
    return put_string(identifier(), size, buffer, nullptr);
}

bool is_packaged(This) { return true; }

// Installation monitors all watch the same finished installation, so the
// handle is a fixed address.
const std::uint8_t MONITOR = 0;
const void* monitor() { return &MONITOR; }

HRESULT create_monitor(This, const char* id, std::uint32_t, const void*, std::uint32_t, const void*, const void** out) {
    if (!is_ours(id)) {
        return NO_PACKAGE;
    }
    return put(out, monitor());
}
void close_monitor(This, const void*) {}

void progress(This, const void*, Progress* out) {
    auto bytes = package_bytes();
    put(out, Progress{bytes, bytes, bytes, true, true});
}

// The installation is complete, so progress never changes.
HRESULT register_progress(This, const void*, void*, const void*, std::uint64_t* out) { return put(out, token()); }

// 0: ready. Every selector counts as installed (see the Rust module's note).
HRESULT find_availability(This, const char* id, std::uint32_t, const void*, std::uint32_t* out) {
    if (!is_ours(id)) {
        return NO_PACKAGE;
    }
    return put(out, std::uint32_t{0});
}

HRESULT change_order(This, const char* id, std::uint32_t, const void*) { return is_ours(id) ? S_OK : NO_PACKAGE; }

const std::uint8_t INSTALL = 0;

// Everything is installed: done at once, the result is a monitor.
HRESULT install_chunks_async(This, const char* id, std::uint32_t, const void*, std::uint32_t, bool,
                             xasync::AsyncBlock* block) {
    xasync::Outcome result = is_ours(id) ? xasync::Outcome(xasync::bytes(monitor())) : std::unexpected(NO_PACKAGE);
    return xasync::finished_with(block, &INSTALL, std::move(result));
}
HRESULT install_chunks_result(This, xasync::AsyncBlock* block, const void** out) {
    return xasync::result(block, &INSTALL, out);
}

// Nothing to download.
HRESULT estimate_download(This, const char* id, std::uint32_t, const void*, std::uint64_t* bytes, bool* confirm) {
    if (!is_ours(id)) {
        return NO_PACKAGE;
    }
    if (confirm != nullptr) {
        *confirm = false;
    }
    return put(bytes, std::uint64_t{0});
}

// Accepted but nothing is removed (the package folder is the user's).
HRESULT uninstall_chunks(This, const char* id, std::uint32_t, const void*) { return is_ours(id) ? S_OK : NO_PACKAGE; }

// Mount handles only come from mounting another package, and there is none.
HRESULT mount_path(This, const void*, std::size_t, std::uint8_t*) { return E_INVALIDARG; }
void close_mount(This, const void*) {}

// Only other packages are uninstalled this way, and none is installed.
bool uninstall_package(This, const char* id) {
    log::debug(TARGET, {log::field("id", text(id).value_or(""))}, "package uninstall: refused");
    return false;
}

const std::uint8_t MOUNT = 0;

HRESULT mount_async(This, const char* id, xasync::AsyncBlock* block) {
    log::debug(TARGET, {log::field("id", text(id).value_or(""))}, "package mount: not installed");
    return xasync::finished(block, &MOUNT, NO_PACKAGE);
}
HRESULT mount_result(This, xasync::AsyncBlock* block, const void** out) { return xasync::result(block, &MOUNT, out); }

// Titles enumerate content packages (kind 1); there are none.
HRESULT enumerate(This, std::uint32_t kind, std::uint32_t, void*, const void*) {
    log::debug(TARGET, {log::field("kind", kind)}, "packages: enumerated, none installed");
    return S_OK;
}

const Methods<40> VTABLE = {{
    slot(&missing<0>),
    slot(&add_ref),
    slot(&add_ref),
    slot(&current_identifier),    // 0x18
    slot(&is_packaged),           // 0x20
    slot(&create_monitor),        // 0x28
    slot(&close_monitor),         // 0x30
    slot(&progress),              // 0x38
    slot(&missing<8>),            // 0x40 update a monitor
    slot(&register_progress),     // 0x48
    slot(&missing<10>),           // 0x50 unregister it
    slot(&missing<11>),           // 0x58 user locale
    slot(&find_availability),     // 0x60
    slot(&missing<13>),           // 0x68 enumerate chunk availability
    slot(&change_order),          // 0x70
    slot(&missing<15>),           // 0x78 install chunks
    slot(&install_chunks_async),  // 0x80
    slot(&install_chunks_result), // 0x88
    slot(&estimate_download),     // 0x90
    slot(&uninstall_chunks),      // 0x98
    slot(&missing<20>),           // 0xa0
    slot(&missing<21>),           // 0xa8
    slot(&missing<22>),           // 0xb0
    slot(&missing<23>),           // 0xb8 mount (deprecated)
    slot(&missing<24>),           // 0xc0 mount path size
    slot(&mount_path),            // 0xc8
    slot(&close_mount),           // 0xd0
    slot(&missing<27>),           // 0xd8
    slot(&missing<28>),           // 0xe0 enumerate packages (older)
    slot(&missing<29>),           // 0xe8
    slot(&missing<30>),           // 0xf0
    slot(&missing<31>),           // 0xf8
    slot(&missing<32>),           // 0x100
    slot(&missing<33>),           // 0x108
    slot(&uninstall_package),     // 0x110
    slot(&missing<35>),           // 0x118
    slot(&missing<36>),           // 0x120
    slot(&mount_async),           // 0x128
    slot(&mount_result),          // 0x130
    slot(&enumerate),             // 0x138
}};

} // namespace

const Object OBJECT{VTABLE.slots, "package"};

namespace {
const Interface LIST[] = {{PROVIDER, IID_2026, &OBJECT}};
}
const std::span<const Interface> INTERFACES(LIST);

} // namespace larp::hle::xpackage
