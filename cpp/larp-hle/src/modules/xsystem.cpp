#include "larp/hle/modules/xsystem.hpp"

#include <cstring>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/deps.hpp"
#include "larp/hle/host.hpp"

namespace larp::hle::xsystem {

using namespace xgameruntime;
namespace log = core::logging;

const Guid PROVIDER = {0xe349bd1a, 0xfc20, 0x4e40, {0xb9, 0x9c, 0x41, 0x78, 0xcc, 0x6b, 0x40, 0x9f}};
// The interface as Minecraft (2022) asks for it; an older table ended before
// the device id.
const Guid IID = {0x6fd71f09, 0x7513, 0x49f0, {0x89, 0xbc, 0xbf, 0xaf, 0x5d, 0xf6, 0xf8, 0x52}};
// Analytics information; its interface id is the provider's.
const Guid ANALYTICS = {0xb884675d, 0xb738, 0x4a9c, {0x81, 0x5d, 0x9a, 0x9a, 0x1e, 0x0c, 0x6c, 0x9b}};
// The interface as the title (2026) asks for it.
const Guid IID_2026 = {0x1861cf2e, 0xe18b, 0x4834, {0xa9, 0xf5, 0xb4, 0xa4, 0xe6, 0xef, 0xb4, 0xcf}};

namespace {

// 38 characters (39 bytes with the NUL).
constexpr std::string_view CONSOLE_ID = "00000000000000000000000000000000000001";
// The retail sandbox.
constexpr std::string_view SANDBOX = "RETAIL";
// Base64 of 32 bytes: 44 characters (45 bytes with the NUL).
constexpr std::string_view DEVICE_ID = "VkljdG9yeSBvZmZsaW5lIGRldmljZSBpZGVudGl0eSE=";

using This = const Object*;

HRESULT console_id(This, std::size_t size, std::uint8_t* buffer, std::size_t* used) {
    return put_string(CONSOLE_ID, size, buffer, used);
}
HRESULT sandbox_id(This, std::size_t size, std::uint8_t* buffer, std::size_t* used) {
    return put_string(SANDBOX, size, buffer, used);
}
// The device id this title sees (titles see different ones).
HRESULT device_id(This, std::size_t size, std::uint8_t* buffer, std::size_t* used) {
    return put_string(DEVICE_ID, size, buffer, used);
}

constexpr Version OS = {10, 0, 22000, 0};

// A struct this large comes back through the caller's buffer, whose address is
// also the return value.
AnalyticsInfo* analytics_info(This, AnalyticsInfo* out) {
    AnalyticsInfo info{};
    info.os = OS;
    info.hosting_os = OS;
    strcpy_s(info.family, "Xbox");
    strcpy_s(info.form, gpu::console::name(gpu::console::current()));
    *out = info;
    return out;
}

const Methods<6> VTABLE = {{
    slot(&missing<0>),
    slot(&add_ref),
    slot(&add_ref),
    slot(&console_id), // 0x18, by the older table; titles seen do not call it
    slot(&sandbox_id), // 0x20
    slot(&device_id),  // 0x28
}};

const Methods<4> ANALYTICS_VTABLE = {{
    slot(&missing<0>),
    slot(&add_ref),
    slot(&add_ref),
    slot(&analytics_info), // 0x18
}};

// The device type is not a runtime call: code linked into the title reads
// `ConsoleMode` from this key (`RegOpenKeyW`, `RegQueryValueExW`) and takes a
// missing value for a PC.
using Key = void*;
const Key LOCAL_MACHINE = reinterpret_cast<Key>(0xffffffff80000002ull);
constexpr std::wstring_view KEY = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\OEM";
constexpr std::wstring_view VALUE = L"ConsoleMode";
constexpr std::uint32_t SUCCESS = 0;
constexpr std::uint32_t FILE_NOT_FOUND = 2;
constexpr std::uint32_t INVALID_PARAMETER = 87;
constexpr std::uint32_t MORE_DATA = 234;
constexpr std::uint32_t DWORD_ = 4;

// Stands for the key; never a host handle value.
const std::uint8_t OEM = 0;
Key oem() { return const_cast<std::uint8_t*>(&OEM); }

bool equals_ignore_case(const wchar_t* text, std::wstring_view expected) {
    if (text == nullptr) {
        return false;
    }
    std::string a = core::rust::from_utf16_lossy(text);
    std::string b = core::rust::from_utf16_lossy(expected);
    return core::rust::eq_ignore_ascii_case(a, b);
}

// Opens our key for its path; the key has no subkeys. Nothing: not ours, ask
// the host.
std::optional<std::uint32_t> open(Key root, const wchar_t* sub, Key* out) {
    if (root == oem()) {
        return FILE_NOT_FOUND;
    }
    if (root == LOCAL_MACHINE && equals_ignore_case(sub, KEY) && out != nullptr) {
        *out = oem();
        return SUCCESS;
    }
    return std::nullopt;
}

// Our titles import only these registry functions (and `RegOpenKeyExW`), so no
// other call can reach the host with our key.
std::uint32_t RegOpenKeyW_(Key root, const wchar_t* sub, Key* out) {
    if (auto r = open(root, sub, out)) {
        return *r;
    }
    return host<std::uint32_t(__stdcall*)(Key, const wchar_t*, Key*), "advapi32.dll", "RegOpenKeyW">()(root, sub, out);
}

std::uint32_t RegOpenKeyExW_(Key root, const wchar_t* sub, std::uint32_t options, std::uint32_t access, Key* out) {
    if (auto r = open(root, sub, out)) {
        return *r;
    }
    return host<std::uint32_t(__stdcall*)(Key, const wchar_t*, std::uint32_t, std::uint32_t, Key*), "advapi32.dll",
                "RegOpenKeyExW">()(root, sub, options, access, out);
}

std::uint32_t RegQueryValueExW_(Key key, const wchar_t* name, std::uint32_t* reserved, std::uint32_t* kind,
                                std::uint8_t* data, std::uint32_t* size) {
    if (key != oem()) {
        return host<std::uint32_t(__stdcall*)(Key, const wchar_t*, std::uint32_t*, std::uint32_t*, std::uint8_t*,
                                              std::uint32_t*),
                    "advapi32.dll", "RegQueryValueExW">()(key, name, reserved, kind, data, size);
    }
    if (!equals_ignore_case(name, VALUE)) {
        return FILE_NOT_FOUND;
    }
    if (data != nullptr && size == nullptr) {
        return INVALID_PARAMETER;
    }
    if (kind != nullptr) {
        *kind = DWORD_;
    }
    if (size == nullptr) {
        return SUCCESS;
    }
    std::uint32_t room = *size;
    *size = 4;
    if (data == nullptr) {
        return SUCCESS;
    }
    if (room < 4) {
        return MORE_DATA;
    }
    auto mode = console_mode(gpu::console::current() == gpu::console::Console::SeriesS);
    std::memcpy(data, &mode, 4);
    log::debug("larp_hle::modules::xsystem", {log::field("console", gpu::console::name(gpu::console::current()))},
               "device type: read");
    return SUCCESS;
}

std::uint32_t RegCloseKey_(Key key) {
    if (key == oem()) {
        return SUCCESS;
    }
    return host<std::uint32_t(__stdcall*)(Key), "advapi32.dll", "RegCloseKey">()(key);
}

} // namespace

const Object OBJECT{VTABLE.slots, "system"};
const Object ANALYTICS_OBJECT{ANALYTICS_VTABLE.slots, "analytics"};

namespace {
const Interface LIST[] = {{PROVIDER, IID, &OBJECT}, {PROVIDER, IID_2026, &OBJECT}, {ANALYTICS, ANALYTICS, &ANALYTICS_OBJECT}};
}
const std::span<const Interface> INTERFACES(LIST);

std::uint32_t console_mode(bool series_s) { return series_s ? 0x60 : 0x64; }

HleModule module() {
    HleModule m;
    m.name = "device type";
    m.dlls = {"advapi32.dll", "api-ms-win-core-registry-*"};
    m.exports = {
        hle_export("RegOpenKeyW", &RegOpenKeyW_),
        hle_export("RegOpenKeyExW", &RegOpenKeyExW_),
        hle_export("RegQueryValueExW", &RegQueryValueExW_),
        hle_export("RegCloseKey", &RegCloseKey_),
    };
    return m;
}

} // namespace larp::hle::xsystem
