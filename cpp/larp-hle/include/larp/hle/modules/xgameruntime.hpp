// `xgameruntime.dll`: the console game runtime (XGame*, XUser*, XTaskQueue*...).
//
// Titles rarely import it. A stub linked into the title loads the DLL with
// `LoadLibraryExA` (answered with a pseudo handle, see `kernel`), looks up the
// `*ApiImpl` functions and `XErrorReport` with `GetProcAddress`, and
// initialises. Each runtime API call then asks `QueryApiImpl` for a COM-style
// object of its area (provider and interface GUIDs), calls one method and
// releases it. Until an area is implemented its query fails, and the call
// returns that error without touching the object. An area's interface id
// changes when its method table does, so each object answers only the ids
// whose slots we know. Implemented, as an offline retail console with one
// signed-in user: task queues and async blocks (`xasync`), the user (`xuser`),
// system information (`xsystem`), title id, feature checks, invites and events
// (`xgame`), persistent local storage (`storage`), game saves (`xgamesave`),
// networking (`xnetworking`), the package (`xpackage`), the store (`xstore`),
// system dialogs (`xgameui`), speech (`speech`), HDR, URIs, display deferrals
// and screenshots (`display`).
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "larp/hle/hle.hpp"

namespace larp::hle::xgameruntime {

// `HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)`.
inline constexpr HRESULT NOT_SUPPORTED = static_cast<HRESULT>(0x80070032u);

struct Guid {
    std::uint32_t data1;
    std::uint16_t data2;
    std::uint16_t data3;
    std::uint8_t data4[8];

    friend bool operator==(const Guid& a, const Guid& b);
    // `{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}`.
    std::string to_string() const;
};

inline bool operator==(const Guid& a, const Guid& b) {
    return a.data1 == b.data1 && a.data2 == b.data2 && a.data3 == b.data3 &&
           std::equal(a.data4, a.data4 + 8, b.data4);
}

// A runtime object as title code calls it: its first word points at the
// method table. Ours are static, so reference counting is a no-op.
struct Object {
    const void* const* vtable;
    // Named in the log when a title calls a method we lack.
    std::string_view area;
};

// An object's method table, by slot (`QueryInterface`, `AddRef`, `Release`,
// then the area's methods from offset 0x18).
template <std::size_t N>
struct Methods {
    const void* slots[N];
};

// A method table entry.
template <class F>
const void* slot(F* f) {
    return reinterpret_cast<const void*>(f);
}

// A (provider, interface id) pair a title may ask for, and our object.
struct Interface {
    Guid provider;
    Guid iid;
    const Object* object;
};

// `AddRef` and `Release`.
std::uint32_t add_ref(const Object*);

// A slot nobody has needed yet; logged with its area. Wrong for a slot that
// returns `bool` or a value.
template <std::size_t SLOT>
HRESULT missing(const Object* self);

// Writes `value` through `out` if it is non-null.
template <class T>
HRESULT put(T* out, T value) {
    if (out == nullptr) {
        return static_cast<HRESULT>(0x80070057u); // E_INVALIDARG
    }
    *out = value;
    return S_OK;
}

// Copies `text` and a NUL into the title's `size`-byte buffer and reports the
// bytes used, as the runtime's string getters do.
HRESULT put_string(std::string_view text, std::size_t size, std::uint8_t* buffer, std::size_t* used);

// The title's NUL-terminated string, if any.
std::optional<std::string> text(const char* s);

// A new registration token for callbacks we never call (events nobody raises
// offline).
std::uint64_t token();

HRESULT XGameRuntimeInitialize();
void XGameRuntimeUninitialize();
HRESULT InitializeApiImpl(std::uint64_t version, std::uint64_t build);
HRESULT InitializeApiImplEx(std::uint64_t version, std::uint64_t build, std::uint64_t flags);
HRESULT InitializeApiImplEx2(std::uint64_t version, std::uint64_t build, std::uint64_t flags, const void* options);
void UninitializeApiImpl();
// The object for an implemented (provider, interface id); others fail, each
// pair logged once.
HRESULT QueryApiImpl(const Guid* provider, const Guid* iid, void** out);
void XErrorReport(HRESULT hr, const char* message);

HleModule module();

namespace detail {
void log_missing(const Object* self, std::size_t slot);
}

template <std::size_t SLOT>
HRESULT missing(const Object* self) {
    detail::log_missing(self, SLOT);
    return static_cast<HRESULT>(0x80004001u); // E_NOTIMPL
}

} // namespace larp::hle::xgameruntime
