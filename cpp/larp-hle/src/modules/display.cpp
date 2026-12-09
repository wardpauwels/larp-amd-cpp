#include "larp/hle/modules/display.hpp"

#include <powrprof.h>

#include "larp/core/logging.hpp"
#include "larp/hle/deps.hpp"

namespace larp::hle::display {

using namespace xgameruntime;
namespace log = core::logging;

constexpr std::string_view TARGET = "larp_hle::modules::display";

// HDR mode; asked for with this interface id since 2020.
const Guid HDR_PROVIDER = {0x03f0fe74, 0xfdd9, 0x4e5c, {0xb6, 0x30, 0xf9, 0x33, 0x9c, 0x47, 0xac, 0xc5}};
const Guid HDR_IID = {0x35f07670, 0x706e, 0x4bfb, {0x94, 0x76, 0x09, 0x07, 0x98, 0xc5, 0xeb, 0xf3}};
// Launching URIs and screen timeout deferrals; the interface id is the
// provider's.
const Guid SHELL = {0x1b339674, 0x328d, 0x4283, {0xa2, 0x00, 0x31, 0x71, 0xf1, 0x8d, 0x36, 0x39}};
// Screenshots and clips.
const Guid CAPTURE_PROVIDER = {0xa4f1aee2, 0x4bf1, 0x4485, {0xb0, 0x08, 0xa7, 0xc2, 0x6d, 0x52, 0xac, 0x27}};
// As the title (2026) asks for it.
const Guid CAPTURE_IID_2026 = {0x22e672d7, 0xb4e3, 0x406c, {0xbd, 0x50, 0x8f, 0x0d, 0x25, 0x23, 0x6f, 0x9e}};

namespace {

using This = const Object*;

// 1: enabled (HDR10 when `LARP_HDR=1` and the display is in HDR), 2: disabled.
std::uint32_t try_enable_hdr(This, std::uint32_t preference, void* info) {
    float v[3];
    if (gpu::hdr_display_info(v)) {
        if (info != nullptr) {
            // XDisplayHdrModeInfo: three f32 luminances.
            auto* out = static_cast<float*>(info);
            out[0] = v[0];
            out[1] = v[1];
            out[2] = v[2];
        }
        log::info(TARGET,
                  {log::field("preference", preference), log::debug_field("min", core::rust::debug_f32(v[0])),
                   log::debug_field("max", core::rust::debug_f32(v[1])),
                   log::debug_field("max_full", core::rust::debug_f32(v[2]))},
                  "HDR mode: enabled (HDR10)");
        return 1;
    }
    log::debug(TARGET, {log::field("preference", preference)}, "HDR mode: disabled (SDR presentation)");
    return 2;
}

// Nothing launches URIs for the title.
HRESULT launch_uri(This, const void*, const char* uri) {
    log::debug(TARGET, {log::field("uri", text(uri).value_or(""))}, "URI: not launched");
    return NOT_SUPPORTED;
}

HRESULT last_error() {
    DWORD code = GetLastError();
    return static_cast<HRESULT>(0x80070000u | (code & 0xffff));
}

// A deferral keeps the host display on, as on the console, through a power
// request; the handle is that request.
HRESULT acquire_deferral(This, void** out) {
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    wchar_t reason[] = L"Title display deferral";
    REASON_CONTEXT context{};
    context.Version = POWER_REQUEST_CONTEXT_VERSION;
    context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    context.Reason.SimpleReasonString = reason;
    HANDLE request = PowerCreateRequest(&context);
    if (request == INVALID_HANDLE_VALUE) {
        return last_error();
    }
    if (PowerSetRequest(request, PowerRequestDisplayRequired) == 0) {
        HRESULT hr = last_error();
        CloseHandle(request);
        return hr;
    }
    return put(out, static_cast<void*>(request));
}

void close_deferral(This, void* handle) {
    if (handle != nullptr) {
        PowerClearRequest(handle, PowerRequestDisplayRequired);
        CloseHandle(handle);
    }
}

// Screenshots fail as if capture were unavailable.
HRESULT take_screenshot(This, const void*, void*) {
    log::debug(TARGET, "screenshot: not taken");
    return NOT_SUPPORTED;
}

const Methods<5> HDR_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref), slot(&missing<3>),
                                slot(&try_enable_hdr)}}; // 0x20
const Methods<6> SHELL_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                  slot(&launch_uri),       // 0x18
                                  slot(&acquire_deferral), // 0x20
                                  slot(&close_deferral)}}; // 0x28
const Methods<6> CAPTURE_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                    slot(&missing<3>),      // 0x18 diagnostic screenshot
                                    slot(&missing<4>),      // 0x20 diagnostic clip
                                    slot(&take_screenshot)}}; // 0x28

const Object HDR_OBJECT{HDR_VTABLE.slots, "hdr"};
const Object SHELL_OBJECT{SHELL_VTABLE.slots, "shell"};
const Object CAPTURE_OBJECT{CAPTURE_VTABLE.slots, "capture"};

const Interface LIST[] = {
    {HDR_PROVIDER, HDR_IID, &HDR_OBJECT},
    {SHELL, SHELL, &SHELL_OBJECT},
    {CAPTURE_PROVIDER, CAPTURE_IID_2026, &CAPTURE_OBJECT},
};

} // namespace

const std::span<const Interface> INTERFACES(LIST);

} // namespace larp::hle::display
