#include "larp/hle/modules/xnetworking.hpp"

#include "larp/core/logging.hpp"
#include "larp/hle/modules/xasync.hpp"

namespace larp::hle::xnetworking {

using namespace xgameruntime;
namespace log = core::logging;

const Guid PROVIDER = {0x37e56907, 0x2f10, 0x41e8, {0xb7, 0x2f, 0x36, 0xed, 0xb1, 0x85, 0x33, 0x1a}};
const Guid IID_2026 = {0xbf2346b2, 0x39af, 0x4658, {0xb5, 0xea, 0x44, 0x71, 0x3c, 0x7e, 0x83, 0xb3}};

namespace {

// The documented default for the preferred local UDP multiplayer port.
constexpr std::uint16_t UDP_PORT = 3074;

// Initialized, no connectivity (level 1), cost unknown (0).
constexpr ConnectivityHint OFFLINE = {1, 0, 0, true, false, false, false};

using This = const Object*;

HRESULT udp_port(This, std::uint16_t* out) { return put(out, UDP_PORT); }

// Tells our port queries apart from other calls on the same block.
const std::uint8_t PORT = 0;

HRESULT udp_port_async(This, xasync::AsyncBlock* block) {
    return xasync::finished_with(block, &PORT, xasync::bytes(UDP_PORT));
}
HRESULT udp_port_result(This, xasync::AsyncBlock* block, std::uint16_t* out) {
    return xasync::result(block, &PORT, out);
}

const std::uint8_t SECURITY = 0;

// The allow list comes from the service: unreachable offline.
HRESULT security_info_async(This, const char* url, xasync::AsyncBlock* block) {
    log::debug("larp_hle::modules::xnetworking", {log::field("url", text(url).value_or(""))},
               "security information: offline");
    return xasync::finished(block, &SECURITY, UNREACHABLE);
}
HRESULT security_info_size(This, xasync::AsyncBlock* block, std::size_t* out) {
    return xasync::XAsyncGetResultSize(block, out);
}
HRESULT security_info_result(This, xasync::AsyncBlock* block, std::size_t size, std::size_t* used,
                             std::uint8_t* buffer, const void**) {
    return xasync::XAsyncGetResult(block, &SECURITY, size, buffer, used);
}

// No security information can exist offline, so no certificate passes.
HRESULT verify_certificate(This, void*, const void*) { return UNREACHABLE; }

HRESULT connectivity_hint(This, ConnectivityHint* out) { return put(out, OFFLINE); }

// The hint never changes offline, so the callback never runs.
HRESULT register_hint(This, const void*, void*, const void*, std::uint64_t* out) { return put(out, token()); }
bool unregister(This, std::uint64_t, bool) { return true; }

const Methods<18> VTABLE = {{
    slot(&missing<0>),
    slot(&add_ref),
    slot(&add_ref),
    slot(&udp_port),             // 0x18
    slot(&udp_port_async),       // 0x20
    slot(&udp_port_result),      // 0x28
    slot(&missing<6>),           // 0x30 port changed
    slot(&missing<7>),           // 0x38
    slot(&security_info_async),  // 0x40
    slot(&security_info_size),   // 0x48
    slot(&security_info_result), // 0x50
    slot(&missing<11>),          // 0x58 the same for UTF-16 URLs
    slot(&missing<12>),          // 0x60
    slot(&missing<13>),          // 0x68
    slot(&verify_certificate),   // 0x70
    slot(&connectivity_hint),    // 0x78
    slot(&register_hint),        // 0x80 hint changed (never)
    slot(&unregister),           // 0x88
}};

} // namespace

const Object OBJECT{VTABLE.slots, "networking"};

namespace {
const Interface LIST[] = {{PROVIDER, PROVIDER, &OBJECT}, {PROVIDER, IID_2026, &OBJECT}};
}
const std::span<const Interface> INTERFACES(LIST);

} // namespace larp::hle::xnetworking
