#include "larp/hle/modules/xgameui.hpp"

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/modules/xasync.hpp"

namespace larp::hle::xgameui {

using namespace xgameruntime;
namespace log = core::logging;

constexpr std::string_view TARGET = "larp_hle::modules::xgameui";

const Guid PROVIDER = {0xdfcd4649, 0x4ff8, 0x4043, {0xba, 0x07, 0x35, 0xd6, 0x07, 0xdf, 0x98, 0xb0}};
const Guid IID_2026 = {0xeaf669df, 0x5542, 0x4590, {0x99, 0xa3, 0x8d, 0xc0, 0x61, 0xf8, 0x37, 0xcc}};

std::string limit(const std::string& typed, std::uint32_t max) {
    if (max == 0) {
        return typed;
    }
    std::string out;
    std::size_t pos = 0, count = 0;
    while (pos < typed.size() && count < max) {
        char32_t c = core::rust::next_char(typed, pos);
        core::rust::push_char(out, c);
        ++count;
    }
    return out;
}

namespace {

using This = const Object*;

const std::uint8_t PROFILE = 0;
const std::uint8_t TEXT = 0;

HRESULT profile_card_async(This, xasync::AsyncBlock* block, const void*, std::uint64_t xuid) {
    log::debug(TARGET, {log::field("xuid", xuid)}, "profile card: nothing to show");
    return xasync::finished(block, &PROFILE, S_OK);
}
HRESULT profile_card_result(This, xasync::AsyncBlock* block) {
    return xasync::XAsyncGetResult(block, &PROFILE, 0, nullptr, nullptr);
}

namespace dialog {

constexpr int EDIT = 100;
constexpr UINT EM_SETSEL_ = 0xb1;
constexpr UINT EM_LIMITTEXT_ = 0xc5;

// The dialog's state, behind its user data while it runs.
struct Entry {
    std::uint32_t max;
    std::optional<std::string> typed;
};

INT_PTR CALLBACK procedure(HWND dlg, UINT message, WPARAM wparam, LPARAM lparam) {
    HWND edit = GetDlgItem(dlg, EDIT);
    switch (message) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, GWLP_USERDATA, lparam);
        auto* entry = reinterpret_cast<Entry*>(lparam);
        SendMessageW(edit, EM_LIMITTEXT_, entry->max, 0);
        SendMessageW(edit, EM_SETSEL_, 0, -1);
        SetFocus(edit);
        return 0; // focus set here
    }
    case WM_COMMAND: {
        auto* entry = reinterpret_cast<Entry*>(GetWindowLongPtrW(dlg, GWLP_USERDATA));
        switch (static_cast<int>(wparam & 0xffff)) {
        case IDOK: {
            std::vector<wchar_t> buffer(static_cast<std::size_t>(GetWindowTextLengthW(edit)) + 1);
            int n = GetWindowTextW(edit, buffer.data(), static_cast<int>(buffer.size()));
            entry->typed = core::rust::from_utf16_lossy(std::wstring_view(buffer.data(), static_cast<std::size_t>(std::max(n, 0))));
            EndDialog(dlg, 1);
            break;
        }
        case IDCANCEL: EndDialog(dlg, 0); break;
        default: return 0;
        }
        return 1;
    }
    default: return 0;
    }
}

// The description, an edit box with the default text, OK and Cancel, from an
// in-memory template (dialog units, the system font); Enter accepts, Esc
// cancels; nothing if dismissed.
std::optional<std::string> ask(const std::string& title, const std::string& description, const std::string& dflt,
                               std::uint32_t max) {
    std::vector<std::uint16_t> t;
    auto dword = [&](std::uint32_t v) {
        t.push_back(static_cast<std::uint16_t>(v));
        t.push_back(static_cast<std::uint16_t>(v >> 16));
    };
    auto text = [&](const std::string& s) {
        for (wchar_t c : core::rust::to_utf16(s)) {
            if (c != 0) {
                t.push_back(static_cast<std::uint16_t>(c));
            }
        }
        t.push_back(0);
    };
    std::uint32_t style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    std::uint32_t flags = DS_MODALFRAME | DS_CENTER | DS_SETFOREGROUND;
    dword(style | flags);
    dword(WS_EX_TOPMOST);
    for (int v : {4, 0, 0, 240, 62, 0, 0}) { // items, x, y, cx, cy, no menu, default class
        t.push_back(static_cast<std::uint16_t>(v));
    }
    text(title);
    auto item = [&](std::uint32_t st, std::uint16_t r0, std::uint16_t r1, std::uint16_t r2, std::uint16_t r3,
                    std::uint16_t id, std::uint16_t cls, const std::string& caption) {
        if (t.size() % 2 == 1) {
            t.push_back(0); // items start on a DWORD
        }
        dword(WS_CHILD | WS_VISIBLE | st);
        dword(0);
        for (std::uint16_t v : {r0, r1, r2, r3, id, std::uint16_t{0xffff}, cls}) {
            t.push_back(static_cast<std::uint16_t>(v));
        }
        text(caption);
        t.push_back(0); // no creation data
    };
    constexpr std::uint16_t button = 0x80, edit = 0x81, label = 0x82;
    std::uint32_t tab = WS_TABSTOP;
    item(0, 7, 7, 226, 10, 0xffff, label, description);
    item(WS_BORDER | tab | ES_AUTOHSCROLL, 7, 20, 226, 12, EDIT, edit, dflt);
    item(BS_DEFPUSHBUTTON | tab, 129, 40, 50, 14, IDOK, button, "OK");
    item(BS_PUSHBUTTON | tab, 183, 40, 50, 14, IDCANCEL, button, "Cancel");
    // The template must start on a DWORD.
    std::vector<std::uint32_t> tmpl;
    for (std::size_t i = 0; i < t.size(); i += 2) {
        std::uint32_t hi = i + 1 < t.size() ? t[i + 1] : 0;
        tmpl.push_back(static_cast<std::uint32_t>(t[i]) | (hi << 16));
    }
    Entry entry{max, std::nullopt};
    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<const DLGTEMPLATE*>(tmpl.data()), nullptr,
                            procedure, reinterpret_cast<LPARAM>(&entry));
    return entry.typed;
}

} // namespace dialog

// The title treats `E_ABORT` as cancelled and goes on; any other failure as an
// error.
HRESULT text_entry_async(This, xasync::AsyncBlock* block, const char* title_c, const char* description_c,
                         const char* default_c, std::uint32_t, std::uint32_t max_length) {
    auto title = text(title_c).value_or("");
    auto description = text(description_c).value_or("");
    auto dflt = text(default_c).value_or("");
    log::debug(TARGET,
               {log::field("title", title), log::field("description", description),
                log::field("max_length", max_length)},
               "text entry: asked");
    return xasync::pending_with(block, &TEXT, [=]() -> xasync::Outcome {
        auto typed = dialog::ask(title, description, dflt, max_length);
        if (typed) {
            std::size_t count = 0, pos = 0;
            while (pos < typed->size()) {
                core::rust::next_char(*typed, pos);
                ++count;
            }
            log::debug(TARGET, {log::field("length", count)}, "text entry: done");
            auto limited = limit(*typed, max_length);
            std::vector<std::uint8_t> bytes(limited.begin(), limited.end());
            bytes.push_back(0);
            return bytes;
        }
        log::debug(TARGET, "text entry: cancelled");
        return std::unexpected(E_ABORT);
    });
}
// Bytes of the result, its NUL included.
HRESULT text_entry_size(This, xasync::AsyncBlock* block, std::uint32_t* out) {
    std::size_t size = 0;
    HRESULT hr = xasync::XAsyncGetResultSize(block, &size);
    if (hr < 0) {
        return hr;
    }
    return put(out, static_cast<std::uint32_t>(size));
}
HRESULT text_entry_result(This, xasync::AsyncBlock* block, std::uint32_t size, char* buffer, std::uint32_t* used) {
    std::size_t written = 0;
    HRESULT hr = xasync::XAsyncGetResult(block, &TEXT, size, buffer, &written);
    if (hr < 0 || used == nullptr) {
        return hr;
    }
    return put(used, static_cast<std::uint32_t>(written));
}

const Methods<20> VTABLE = {{
    slot(&missing<0>),
    slot(&add_ref),
    slot(&add_ref),
    slot(&missing<3>),  // 0x18 message dialog
    slot(&missing<4>),  // 0x20
    slot(&missing<5>),  // 0x28 send invite
    slot(&missing<6>),  // 0x30
    slot(&profile_card_async),  // 0x38
    slot(&profile_card_result), // 0x40
    slot(&missing<9>),  // 0x48 achievements
    slot(&missing<10>), // 0x50
    slot(&missing<11>), // 0x58 player picker
    slot(&missing<12>), // 0x60
    slot(&missing<13>), // 0x68
    slot(&missing<14>), // 0x70 error dialog
    slot(&missing<15>), // 0x78
    slot(&missing<16>), // 0x80 notification position
    slot(&text_entry_async),  // 0x88
    slot(&text_entry_size),   // 0x90
    slot(&text_entry_result), // 0x98
}};

} // namespace

const Object OBJECT{VTABLE.slots, "game ui"};

namespace {
const Interface LIST[] = {{PROVIDER, IID_2026, &OBJECT}};
}
const std::span<const Interface> INTERFACES(LIST);

} // namespace larp::hle::xgameui
