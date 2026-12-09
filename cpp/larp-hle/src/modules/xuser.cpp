#include "larp/hle/modules/xuser.hpp"

#include "larp/core/logging.hpp"
#include "larp/hle/modules/xasync.hpp"

namespace larp::hle::xuser {

using namespace xgameruntime;
namespace log = core::logging;

const Guid PROVIDER = {0x01acd177, 0x91f9, 0x4763, {0xa3, 0x8e, 0xcc, 0xbb, 0x55, 0xce, 0x32, 0xe0}};
const Guid IID = {0xeb9bf948, 0x18dc, 0x4d82, {0xbb, 0xcc, 0x40, 0xe0, 0xa8, 0x09, 0xc4, 0xc0}};
const Guid GAMERTAG_IID = {0xcef4fac0, 0x7676, 0x4a94, {0xa1, 0x19, 0x4c, 0x43, 0xf9, 0xeb, 0x5b, 0x74}};
const Guid DEVICE_PROVIDER = {0x7d824997, 0x10dc, 0x45ab, {0x86, 0xb7, 0x27, 0x37, 0x76, 0x7c, 0x0b, 0xf1}};
const Guid DEVICE_IID = {0x0cc6a956, 0xe7e1, 0x4fdf, {0x93, 0x41, 0x9d, 0x5d, 0xa6, 0x49, 0xeb, 0xc8}};

namespace {

constexpr std::string_view GAMERTAG = "Player";

// The only user; a handle is its address, duplicating and closing are free.
struct User {
    std::uint8_t unused;
};
const User USER{};
using Handle = const User*;

Handle user() { return &USER; }

HRESULT found(bool is_found, Handle* out) { return is_found ? put(out, user()) : USER_NOT_FOUND; }

using This = const Object*;

HRESULT duplicate(This, Handle, Handle* out) { return put(out, user()); }
void close(This, Handle) {}
std::int32_t compare(This, Handle a, Handle b) { return a != b ? 1 : 0; }

// The async provider for adding a user: done at once, the result is a handle.
HRESULT add_provider(std::uint32_t op, const xasync::ProviderData* data) {
    constexpr std::uint32_t BEGIN = 0;
    constexpr std::uint32_t GET_RESULT = 2;
    switch (op) {
    case BEGIN: xasync::XAsyncComplete(data->block, S_OK, sizeof(Handle)); break;
    case GET_RESULT: return put(static_cast<Handle*>(data->buffer), user());
    default: break;
    }
    return S_OK;
}

// Tells our add calls apart from other async calls on the same block.
const std::uint8_t ADD = 0;

// Any options add the one user, silently.
HRESULT add_async(This, std::uint32_t options, xasync::AsyncBlock* block) {
    log::debug("larp_hle::modules::xuser", {log::field("options", options)}, "XUserAddAsync: the offline local user");
    return xasync::XAsyncBegin(block, nullptr, &ADD, nullptr, add_provider);
}
HRESULT add_result(This, xasync::AsyncBlock* block, Handle* out) {
    return xasync::XAsyncGetResult(block, &ADD, sizeof(Handle), out, nullptr);
}
HRESULT get_local_id(This, Handle, std::uint64_t* out) { return put(out, LOCAL_ID); }
HRESULT find_by_local_id(This, std::uint64_t id, Handle* out) { return found(id == LOCAL_ID, out); }
HRESULT get_id(This, Handle, std::uint64_t* out) { return put(out, XUID); }
HRESULT find_by_id(This, std::uint64_t id, Handle* out) { return found(id == XUID, out); }
HRESULT get_is_guest(This, Handle, bool* out) { return put(out, false); }
// 0: signed in.
HRESULT get_state(This, Handle, std::uint32_t* out) { return put(out, std::uint32_t{0}); }
// The user's gamertag as the component asked for (`XUserGamertagComponent`): it
// has no suffix, so the modern suffix is empty and every other component is the
// name itself.
HRESULT get_gamertag(This, Handle, std::uint32_t component, std::size_t size, std::uint8_t* buffer,
                     std::size_t* used) {
    constexpr std::uint32_t MODERN_SUFFIX = 2;
    return put_string(component == MODERN_SUFFIX ? std::string_view() : GAMERTAG, size, buffer, used);
}
// Granted; deny reason 0 (none).
HRESULT check_privilege(This, Handle, std::uint32_t, std::uint32_t, bool* has, std::uint32_t* reason) {
    if (reason != nullptr) {
        *reason = 0;
    }
    return put(has, true);
}

// 3: adult.
HRESULT get_age_group(This, Handle, std::uint32_t* out) { return put(out, std::uint32_t{3}); }

const std::uint8_t RESOLVE = 0;
const std::uint8_t TOKEN = 0;

// Every privilege is granted, so there is nothing to resolve.
HRESULT resolve_privilege_async(This, Handle, std::uint32_t, std::uint32_t, xasync::AsyncBlock* block) {
    return xasync::finished(block, &RESOLVE, S_OK);
}
HRESULT resolve_privilege_result(This, xasync::AsyncBlock* block) {
    return xasync::XAsyncGetResult(block, &RESOLVE, 0, nullptr, nullptr);
}

HRESULT token_async(This, Handle, std::uint32_t, const char*, const char* url, std::size_t, const void*, std::size_t,
                    const void*, xasync::AsyncBlock* block) {
    log::debug("larp_hle::modules::xuser", {log::field("url", text(url).value_or(""))}, "token and signature: offline");
    return xasync::finished(block, &TOKEN, FAILED_TO_GET_TOKEN);
}
HRESULT token_size(This, xasync::AsyncBlock* block, std::size_t* out) { return xasync::XAsyncGetResultSize(block, out); }
HRESULT token_result(This, xasync::AsyncBlock* block, std::size_t size, void* buffer, const void**, std::size_t* used) {
    return xasync::XAsyncGetResult(block, &TOKEN, size, buffer, used);
}

// The user never changes and no device is ever associated, so these callbacks
// are never called.
HRESULT register_event(This, const void*, void*, const void*, std::uint64_t* out) { return put(out, token()); }
bool unregister(This, std::uint64_t, bool) { return true; }

// No input device belongs to a user.
HRESULT find_for_device(This, const void*, Handle*) { return USER_NOT_FOUND; }

// Unset slots (no title seen calls them): maximum users, gamer pictures, the
// UTF-16 token calls, issue resolution.
const Methods<35> VTABLE = {{
    slot(&missing<0>),             // 0x00 QueryInterface
    slot(&add_ref),                // 0x08 AddRef
    slot(&add_ref),                // 0x10 Release: the object is static
    slot(&duplicate),              // 0x18
    slot(&close),                  // 0x20
    slot(&compare),                // 0x28
    slot(&missing<6>),             // 0x30 maximum users
    slot(&add_async),              // 0x38
    slot(&add_result),             // 0x40
    slot(&get_local_id),           // 0x48
    slot(&find_by_local_id),       // 0x50
    slot(&get_id),                 // 0x58
    slot(&find_by_id),             // 0x60
    slot(&get_is_guest),           // 0x68
    slot(&get_state),              // 0x70
    slot(&get_gamertag),           // 0x78 older gamertag slot
    slot(&missing<16>),            // 0x80 gamer picture: begin
    slot(&missing<17>),            // 0x88 result size
    slot(&missing<18>),            // 0x90 result
    slot(&get_age_group),          // 0x98
    slot(&check_privilege),        // 0xa0
    slot(&resolve_privilege_async), // 0xa8 with UI
    slot(&resolve_privilege_result), // 0xb0
    slot(&token_async),            // 0xb8 token and signature
    slot(&token_size),             // 0xc0
    slot(&token_result),           // 0xc8
    slot(&missing<26>),            // 0xd0 the same, UTF-16: begin
    slot(&missing<27>),            // 0xd8 result size
    slot(&missing<28>),            // 0xe0 result
    slot(&missing<29>),            // 0xe8 resolve issue with UI: begin
    slot(&missing<30>),            // 0xf0 result
    slot(&missing<31>),            // 0xf8 the same, UTF-16: begin
    slot(&missing<32>),            // 0x100 result
    slot(&register_event),         // 0x108 change event
    slot(&unregister),             // 0x110
}};

const Methods<4> GAMERTAG_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                     slot(&get_gamertag)}}; // 0x18

const Methods<6> DEVICE_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                   slot(&find_for_device), // 0x18
                                   slot(&register_event),  // 0x20 device association changed
                                   slot(&unregister)}};    // 0x28

} // namespace

const Object OBJECT{VTABLE.slots, "user"};
const Object GAMERTAG_OBJECT{GAMERTAG_VTABLE.slots, "user gamertag"};
const Object DEVICE_OBJECT{DEVICE_VTABLE.slots, "user devices"};

namespace {
const Interface LIST[] = {
    {PROVIDER, IID, &OBJECT},
    // The title (2026) asks with the provider's id; its thunks call the same
    // slots with the same arguments (0x108/0x110 change events).
    {PROVIDER, PROVIDER, &OBJECT},
    {PROVIDER, GAMERTAG_IID, &GAMERTAG_OBJECT},
    {DEVICE_PROVIDER, DEVICE_IID, &DEVICE_OBJECT},
};
}
const std::span<const Interface> INTERFACES(LIST);

} // namespace larp::hle::xuser
