// `larp nv-profile`: NVIDIA's shader heap for the game, through the driver's
// own profiles.
//
// Ported from Darner (`nvprofile.rs`, GPL-3.0-or-later).
// The driver keeps the compiled code of every pipeline in a heap of 512 MiB by
// default. Setting `0x001ABC0F` to 1024 or 2048 MiB prevents `0x887A0005`
// (`-2005270523`) Device Lost crashes without needing NVIDIA Profile
// Inspector manually.
#include <cstring>
#include <memory>

#include "app.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::app::nvprofile {

namespace rust = core::rust;

namespace {

constexpr std::size_t UNICODE_LEN = 2048;
using Unicode = std::uint16_t[UNICODE_LEN];

constexpr std::int32_t OK = 0;
constexpr std::int32_t SETTING_NOT_FOUND = -160;
constexpr std::int32_t PROFILE_NOT_FOUND = -163;
constexpr std::int32_t EXECUTABLE_NOT_FOUND = -166;
constexpr std::int32_t INVALID_USER_PRIVILEGE = -137;

template <class T>
constexpr std::uint32_t version(std::uint32_t v) {
    return static_cast<std::uint32_t>(sizeof(T)) | (v << 16);
}

struct Profile {
    std::uint32_t version;
    Unicode name;
    std::uint32_t gpu_support;
    std::uint32_t is_predefined;
    std::uint32_t num_apps;
    std::uint32_t num_settings;
};

struct Application {
    std::uint32_t version;
    std::uint32_t is_predefined;
    Unicode app_name;
    Unicode friendly_name;
    Unicode launcher;
};

struct Setting {
    std::uint32_t version;
    Unicode name;
    std::uint32_t id;
    std::uint32_t kind;
    std::uint32_t location;
    std::uint32_t is_current_predefined;
    std::uint32_t is_predefined_valid;
    std::uint8_t predefined[4100];
    std::uint8_t current[4100];
};

static_assert(sizeof(Profile) == 4116);
static_assert(sizeof(Application) == 12296);
static_assert(sizeof(Setting) == 12320);

void to_unicode(std::string_view s, Unicode& out) {
    std::memset(out, 0, sizeof out);
    std::wstring wide = rust::to_utf16(s);
    for (std::size_t i = 0; i < wide.size() && i < UNICODE_LEN - 1; ++i) {
        out[i] = static_cast<std::uint16_t>(wide[i]);
    }
}

std::string from_unicode(const Unicode& s) {
    std::size_t end = 0;
    while (end < UNICODE_LEN && s[end] != 0) {
        ++end;
    }
    std::wstring w;
    for (std::size_t i = 0; i < end; ++i) {
        w.push_back(static_cast<wchar_t>(s[i]));
    }
    return rust::from_utf16_lossy(w);
}

template <class T>
std::unique_ptr<T> zeroed() {
    auto p = std::make_unique<T>();
    std::memset(p.get(), 0, sizeof(T));
    return p;
}

using Session = void*;
using Handle = void*;

struct Api {
    std::int32_t(__cdecl* create_session)(Session*);
    std::int32_t(__cdecl* destroy_session)(Session);
    std::int32_t(__cdecl* load_settings)(Session);
    std::int32_t(__cdecl* save_settings)(Session);
    std::int32_t(__cdecl* find_profile)(Session, const std::uint16_t*, Handle*);
    std::int32_t(__cdecl* create_profile)(Session, Profile*, Handle*);
    std::int32_t(__cdecl* delete_profile)(Session, Handle);
    std::int32_t(__cdecl* create_application)(Session, Handle, Application*);
    std::int32_t(__cdecl* find_application)(Session, const std::uint16_t*, Handle*, Application*);
    std::int32_t(__cdecl* set_setting)(Session, Handle, Setting*);
    std::int32_t(__cdecl* get_setting)(Session, Handle, std::uint32_t, Setting*);
    std::int32_t(__cdecl* get_profile_info)(Session, Handle, Profile*);
};

std::expected<Api, Error> load_api() {
    HMODULE module = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) {
        return std::unexpected(Error("nvapi64.dll is not on this PC: no NVIDIA driver, nothing to do"));
    }
    auto query = reinterpret_cast<void*(__cdecl*)(std::uint32_t)>(GetProcAddress(module, "nvapi_QueryInterface"));
    if (query == nullptr) {
        return std::unexpected(Error("nvapi64.dll has no nvapi_QueryInterface"));
    }
    std::string missing;
    auto get = [&](std::uint32_t id, const char* what) -> void* {
        void* f = query(id);
        if (f == nullptr && missing.empty()) {
            missing = std::string("this NVIDIA driver does not give ") + what;
        }
        return f;
    };
    void* initialize = get(0x0150E828, "NvAPI_Initialize");
    if (initialize == nullptr) {
        return std::unexpected(Error(missing));
    }
    std::int32_t status = reinterpret_cast<std::int32_t(__cdecl*)()>(initialize)();
    if (status != OK) {
        return std::unexpected(Error(std::format("NvAPI_Initialize failed ({}): no NVIDIA card in use?", status)));
    }
    Api api{};
    // Struct fields are initialised in this order, each lookup stopping at
    // the first the driver does not give.
    struct Slot {
        void** field;
        std::uint32_t id;
        const char* what;
    };
    const Slot slots[] = {
        {reinterpret_cast<void**>(&api.create_session), 0x0694D52E, "NvAPI_DRS_CreateSession"},
        {reinterpret_cast<void**>(&api.destroy_session), 0xDAD9CFF8, "NvAPI_DRS_DestroySession"},
        {reinterpret_cast<void**>(&api.load_settings), 0x375DBD6B, "NvAPI_DRS_LoadSettings"},
        {reinterpret_cast<void**>(&api.save_settings), 0xFCBC7E14, "NvAPI_DRS_SaveSettings"},
        {reinterpret_cast<void**>(&api.find_profile), 0x7E4A9A0B, "NvAPI_DRS_FindProfileByName"},
        {reinterpret_cast<void**>(&api.create_profile), 0xCC176068, "NvAPI_DRS_CreateProfile"},
        {reinterpret_cast<void**>(&api.delete_profile), 0x17093206, "NvAPI_DRS_DeleteProfile"},
        {reinterpret_cast<void**>(&api.create_application), 0x4347A9DE, "NvAPI_DRS_CreateApplication"},
        {reinterpret_cast<void**>(&api.find_application), 0xEEE566B2, "NvAPI_DRS_FindApplicationByName"},
        {reinterpret_cast<void**>(&api.set_setting), 0x577DD202, "NvAPI_DRS_SetSetting"},
        {reinterpret_cast<void**>(&api.get_setting), 0x73BF8338, "NvAPI_DRS_GetSetting"},
        {reinterpret_cast<void**>(&api.get_profile_info), 0x61CD6FD6, "NvAPI_DRS_GetProfileInfo"},
    };
    for (const Slot& s : slots) {
        *s.field = get(s.id, s.what);
        if (*s.field == nullptr) {
            return std::unexpected(Error(missing));
        }
    }
    return api;
}

class Drs {
public:
    static std::expected<std::unique_ptr<Drs>, Error> open() {
        auto api = load_api();
        if (!api) {
            return std::unexpected(api.error());
        }
        std::unique_ptr<Drs> drs(new Drs(*api));
        std::int32_t status = drs->api_.create_session(&drs->session_);
        if (status != OK) {
            drs->session_ = nullptr;
            return std::unexpected(Error(std::format("NvAPI_DRS_CreateSession failed ({})", status)));
        }
        status = drs->api_.load_settings(drs->session_);
        if (status != OK) {
            return std::unexpected(Error(std::format("NvAPI_DRS_LoadSettings failed ({})", status)));
        }
        return drs;
    }

    ~Drs() {
        if (session_ != nullptr) {
            api_.destroy_session(session_);
        }
    }
    Drs(const Drs&) = delete;
    Drs& operator=(const Drs&) = delete;

    std::expected<std::optional<Handle>, Error> find_profile(std::string_view name) {
        Unicode n;
        to_unicode(name, n);
        Handle handle = nullptr;
        std::int32_t status = api_.find_profile(session_, n, &handle);
        if (status == OK) {
            return std::optional<Handle>(handle);
        }
        if (status == PROFILE_NOT_FOUND) {
            return std::optional<Handle>();
        }
        return std::unexpected(Error(std::format("NvAPI_DRS_FindProfileByName failed ({})", status)));
    }

    std::expected<std::optional<std::pair<Handle, std::string>>, Error> profile_of(std::string_view exe) {
        Unicode n;
        to_unicode(exe, n);
        Handle handle = nullptr;
        auto app = zeroed<Application>();
        app->version = version<Application>(1);
        std::int32_t status = api_.find_application(session_, n, &handle, app.get());
        if (status == OK) {
            auto name = profile_name(handle);
            if (!name) {
                return std::unexpected(name.error());
            }
            return std::optional<std::pair<Handle, std::string>>({handle, *name});
        }
        if (status == EXECUTABLE_NOT_FOUND) {
            return std::optional<std::pair<Handle, std::string>>();
        }
        return std::unexpected(Error(std::format("NvAPI_DRS_FindApplicationByName({}) failed ({})", exe, status)));
    }

    std::expected<std::string, Error> profile_name(Handle handle) {
        auto info = zeroed<Profile>();
        info->version = version<Profile>(1);
        std::int32_t status = api_.get_profile_info(session_, handle, info.get());
        if (status != OK) {
            return std::unexpected(Error(std::format("NvAPI_DRS_GetProfileInfo failed ({})", status)));
        }
        return from_unicode(info->name);
    }

    std::expected<std::optional<std::uint32_t>, Error> heap(Handle profile) {
        auto setting = zeroed<Setting>();
        setting->version = version<Setting>(1);
        std::int32_t status = api_.get_setting(session_, profile, SHADER_HEAP_SETTING, setting.get());
        if (status == OK) {
            std::uint32_t v;
            std::memcpy(&v, setting->current, 4);
            return std::optional<std::uint32_t>(v);
        }
        if (status == SETTING_NOT_FOUND) {
            return std::optional<std::uint32_t>();
        }
        return std::unexpected(Error(std::format("NvAPI_DRS_GetSetting failed ({})", status)));
    }

    Result set_heap(Handle profile, std::uint32_t bytes) {
        auto setting = zeroed<Setting>();
        setting->version = version<Setting>(1);
        setting->id = SHADER_HEAP_SETTING;
        setting->kind = 0; // NVDRS_DWORD_TYPE
        std::memcpy(setting->current, &bytes, 4);
        std::int32_t status = api_.set_setting(session_, profile, setting.get());
        if (status != OK) {
            return std::unexpected(Error(std::format("NvAPI_DRS_SetSetting failed ({})", status)));
        }
        return {};
    }

    std::expected<Handle, Error> create_profile(std::string_view name) {
        auto profile = zeroed<Profile>();
        profile->version = version<Profile>(1);
        to_unicode(name, profile->name);
        Handle handle = nullptr;
        std::int32_t status = api_.create_profile(session_, profile.get(), &handle);
        if (status != OK) {
            return std::unexpected(Error(std::format("NvAPI_DRS_CreateProfile failed ({})", status)));
        }
        return handle;
    }

    Result add_app(Handle profile, std::string_view exe) {
        auto app = zeroed<Application>();
        app->version = version<Application>(1);
        to_unicode(exe, app->app_name);
        to_unicode(exe, app->friendly_name);
        std::int32_t status = api_.create_application(session_, profile, app.get());
        if (status != OK) {
            return std::unexpected(Error(std::format("NvAPI_DRS_CreateApplication({}) failed ({})", exe, status)));
        }
        return {};
    }

    Result delete_profile(Handle profile) {
        std::int32_t status = api_.delete_profile(session_, profile);
        if (status != OK) {
            return std::unexpected(Error(std::format("NvAPI_DRS_DeleteProfile failed ({})", status)));
        }
        return {};
    }

    Result save() {
        std::int32_t status = api_.save_settings(session_);
        if (status == OK) {
            return {};
        }
        if (status == INVALID_USER_PRIVILEGE) {
            return std::unexpected(Error("the driver refused to save: run this from an administrator prompt "
                                         "(right-click Terminal or PowerShell, Run as administrator)"));
        }
        return std::unexpected(Error(std::format("NvAPI_DRS_SaveSettings failed ({})", status)));
    }

private:
    explicit Drs(const Api& api) : api_(api) {}
    Api api_;
    Session session_ = nullptr;
};

std::string describe(std::optional<std::uint32_t> value) {
    if (value) {
        return std::format("{} MiB (0x{:08X})", *value >> 20, *value);
    }
    return "not set (the driver's 512 MiB)";
}

} // namespace

std::uint32_t bytes_of(std::uint32_t mb) { return mb << 20; }

std::vector<std::string> exe_names(std::optional<std::string_view> own, const std::vector<std::string>& extra) {
    std::vector<std::string> names;
    std::vector<std::string> candidates{"larp.exe"};
    if (own) {
        candidates.emplace_back(*own);
    }
    candidates.insert(candidates.end(), extra.begin(), extra.end());
    for (const std::string& cand : candidates) {
        std::string_view name = cand;
        std::size_t cut = name.find_last_of("\\/");
        if (cut != std::string_view::npos) {
            name = name.substr(cut + 1);
        }
        name = rust::trim(name);
        if (name.empty()) {
            continue;
        }
        std::string full;
        std::string lower = ascii_lower(name);
        if (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".exe") == 0) {
            full = std::string(name);
        } else {
            full = std::string(name) + ".exe";
        }
        bool seen = false;
        for (const auto& n : names) {
            if (rust::eq_ignore_ascii_case(n, full)) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            names.push_back(std::move(full));
        }
    }
    return names;
}

Result status(const std::vector<std::string>& exes) {
    auto drs = Drs::open();
    if (!drs) {
        return std::unexpected(drs.error());
    }
    for (const auto& exe : exes) {
        auto p = (*drs)->profile_of(exe);
        if (!p) {
            return std::unexpected(p.error());
        }
        if (*p) {
            auto h = (*drs)->heap((*p)->first);
            if (!h) {
                return std::unexpected(h.error());
            }
            println("{}: profile \"{}\", shader heap {}", exe, (*p)->second, describe(*h));
        } else {
            println("{}: in no profile, shader heap not set (the driver's 512 MiB)", exe);
        }
    }
    return {};
}

std::optional<std::optional<std::uint32_t>> query_heap_mb(std::string_view exe) {
    auto drs = Drs::open();
    if (!drs) {
        return std::nullopt;
    }
    auto p = (*drs)->profile_of(exe);
    if (!p) {
        return std::nullopt;
    }
    std::optional<std::uint32_t> bytes;
    if (*p) {
        auto h = (*drs)->heap((*p)->first);
        if (!h) {
            return std::nullopt;
        }
        bytes = *h;
    }
    if (bytes) {
        return std::optional<std::optional<std::uint32_t>>(std::optional<std::uint32_t>(*bytes >> 20));
    }
    return std::optional<std::optional<std::uint32_t>>(std::optional<std::uint32_t>());
}

Result install(std::uint32_t mb, const std::vector<std::string>& exes) {
    if (mb != SIZES_MB[0] && mb != SIZES_MB[1]) {
        return std::unexpected(Error(std::format("--mb {}: use 1024 or 2048", mb)));
    }
    std::uint32_t bytes = bytes_of(mb);
    auto drs_r = Drs::open();
    if (!drs_r) {
        return std::unexpected(drs_r.error());
    }
    Drs& drs = **drs_r;
    auto found = drs.find_profile(PROFILE);
    if (!found) {
        return std::unexpected(found.error());
    }
    Handle ours = nullptr;
    if (*found) {
        ours = **found;
    } else {
        auto created = drs.create_profile(PROFILE);
        if (!created) {
            return std::unexpected(created.error());
        }
        ours = *created;
    }
    if (auto r = drs.set_heap(ours, bytes); !r) {
        return r;
    }
    for (const auto& exe : exes) {
        auto p = drs.profile_of(exe);
        if (!p) {
            return std::unexpected(p.error());
        }
        if (*p && (*p)->second == PROFILE) {
            println("{}: already in \"{}\"", exe, PROFILE);
        } else if (*p) {
            if (auto r = drs.set_heap((*p)->first, bytes); !r) {
                return r;
            }
            println("{}: is in the profile \"{}\"; the shader heap is set there (remove will not undo that one)", exe,
                    (*p)->second);
        } else {
            if (auto r = drs.add_app(ours, exe); !r) {
                return r;
            }
            println("{}: added to \"{}\"", exe, PROFILE);
        }
    }
    if (auto r = drs.save(); !r) {
        return r;
    }
    println("shader heap set to {} MiB. Start the game again for it to apply; `larp nv-profile --remove` takes it "
            "away.",
            mb);
    return {};
}

Result remove() {
    auto drs_r = Drs::open();
    if (!drs_r) {
        return std::unexpected(drs_r.error());
    }
    Drs& drs = **drs_r;
    auto found = drs.find_profile(PROFILE);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (*found) {
        if (auto r = drs.delete_profile(**found); !r) {
            return r;
        }
        if (auto r = drs.save(); !r) {
            return r;
        }
        println("removed the profile \"{}\"; the driver's own settings apply again", PROFILE);
    } else {
        println("there is no profile \"{}\": nothing to remove", PROFILE);
    }
    return {};
}

} // namespace larp::app::nvprofile
