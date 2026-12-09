#include "larp/hle/modules/theme.hpp"

#include <dwmapi.h>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/util.hpp"

namespace larp::hle::theme {

namespace log = core::logging;

Mode parse_mode(std::optional<std::string_view> text) {
    if (text) {
        auto t = core::rust::trim(*text);
        if (t == "1") {
            return Mode::Dark;
        }
        if (t == "0") {
            return Mode::Off;
        }
    }
    return Mode::Auto;
}

std::optional<bool> wants_dark(Mode mode, std::optional<std::uint32_t> apps_use_light_theme) {
    switch (mode) {
    case Mode::Off: return std::nullopt;
    case Mode::Dark: return true;
    case Mode::Auto: return apps_use_light_theme == std::optional<std::uint32_t>(0);
    }
    return std::nullopt;
}

namespace {

std::optional<std::uint32_t> apps_use_light_theme() {
    DWORD value = 0;
    DWORD size = 4;
    LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)",
                                  L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    if (status == 0) {
        return value;
    }
    return std::nullopt;
}

} // namespace

void apply(HWND hwnd) {
    auto setting = core::rust::env_var("LARP_DARK_TITLE");
    if (!setting) {
        setting = core::rust::env_var("DARNER_DARK_TITLE");
    }
    std::optional<std::string_view> view;
    if (setting) {
        view = *setting;
    }
    auto dark = wants_dark(parse_mode(view), apps_use_light_theme());
    if (!dark) {
        return;
    }
    BOOL value = *dark ? 1 : 0;
    auto set = [&](DWORD attribute) { return DwmSetWindowAttribute(hwnd, attribute, &value, 4) >= 0; };
    bool ok = set(DWMWA_USE_IMMERSIVE_DARK_MODE) || set(19);
    if (!ok) {
        return;
    }
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    log::debug("larp_hle::modules::theme", {log::field("dark", *dark)}, "title bar theme applied");
}

void apply_for_setting(HWND hwnd, LPARAM lparam) {
    if (lparam == 0) {
        return;
    }
    auto* ptr = reinterpret_cast<const wchar_t*>(lparam);
    std::size_t len = 0;
    while (len < 64 && ptr[len] != 0) {
        ++len;
    }
    if (std::wstring_view(ptr, len) == L"ImmersiveColorSet") {
        apply(hwnd);
    }
}

} // namespace larp::hle::theme
