#include "larp/hle/modules/lifecycle.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/deps.hpp"
#include "larp/hle/modules/gameinput/mnk.hpp"
#include "larp/hle/modules/gameinput/mouse.hpp"
#include "larp/hle/modules/placement.hpp"
#include "larp/hle/modules/theme.hpp"
#include "larp/tracy/tracy.hpp"

namespace larp::hle::lifecycle {

namespace log = core::logging;

namespace {

constexpr std::string_view TARGET = "larp_hle::modules::lifecycle";

using Routine = void(__stdcall*)(std::uint8_t quiesced, void* context);

struct Entry {
    std::size_t id;
    Routine routine;
    std::uintptr_t context;
};

// Registration id, routine and context of each suspend routine.
std::mutex g_mutex;
std::vector<Entry> g_routines;

// How long the console lets suspend routines run before it ends the title.
constexpr auto SUSPEND_DEADLINE = std::chrono::seconds(1);

constexpr std::uint32_t ERROR_INVALID_PARAMETER_ = 87;

std::uint32_t RegisterAppStateChangeNotification(Routine routine, void* context, std::size_t* registration) {
    if (routine == nullptr || registration == nullptr) {
        return ERROR_INVALID_PARAMETER_;
    }
    static std::atomic<std::size_t> next{1};
    auto id = next.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard lock(g_mutex);
        g_routines.push_back({id, routine, reinterpret_cast<std::uintptr_t>(context)});
    }
    *registration = id;
    return 0;
}

void UnregisterAppStateChangeNotification(std::size_t registration) {
    std::lock_guard lock(g_mutex);
    std::erase_if(g_routines, [&](const Entry& e) { return e.id == registration; });
}

// The window procedure a title window had before ours.
const wchar_t* const TITLE_PROC = L"larp.wndproc";

// A console title sizes its window to its render target, which can exceed the
// host's screen. A top-level window larger than the work area is shrunk to
// fit, keeping its proportions, and centred.
void fit(HWND parent, int& x, int& y, int& width, int& height) {
    RECT area{};
    BOOL known = SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    int fw, fh;
    fit_into(area, width, height, &fw, &fh);
    if (parent != nullptr || !known || (fw == width && fh == height)) {
        return;
    }
    log::debug(TARGET, {log::field("width", width), log::field("height", height),
                        log::debug_field("to", std::format("({}, {})", fw, fh))},
               "title window: fitted to the screen");
    x = area.left + (area.right - area.left - fw) / 2;
    y = area.top + (area.bottom - area.top - fh) / 2;
    width = fw;
    height = fh;
}

// Mouse and keyboard's share of the window's messages: a value answers the
// message, the title does not see it.
std::optional<LRESULT> mouse_and_keyboard(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    namespace mnk = gameinput::mnk;
    if (!mnk::enabled()) {
        return std::nullopt;
    }
    switch (message) {
    case WM_INPUT:
        if (mnk::mouse_captured()) {
            mnk::on_raw_input(lparam);
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if (mnk::native_mouse_enabled() && (lparam & 0xffff) == HTCLIENT) {
            SetCursor(mnk::mouse_captured() ? nullptr : LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
            return 1;
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        if (mnk::on_button(message)) {
            return 0;
        }
        break;
    case WM_KILLFOCUS:
    case WM_NCDESTROY: mnk::on_focus_lost(); break;
    case WM_MOVE:
    case WM_SIZE: mnk::refresh_cursor_clip(hwnd); break;
    case WM_KEYDOWN:
        if ((lparam & (1 << 30)) == 0) {
            auto key = static_cast<std::uint32_t>(wparam);
            if (key == mnk::VK_TOGGLE) {
                mnk::toggle_capture();
                return 0;
            }
            if (key == mnk::VK_SENS_DOWN && mnk::native_mouse_enabled()) {
                mnk::adjust_mouse_sensitivity(1.0f / 1.15f);
            } else if (key == mnk::VK_SENS_UP && mnk::native_mouse_enabled()) {
                mnk::adjust_mouse_sensitivity(1.15f);
            }
        }
        break;
    default: break;
    }
    return std::nullopt;
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    // A user close (close button, Alt+F4, window or taskbar menu); a console
    // title never sees one, nor a WM_CLOSE from it.
    if (message == WM_SYSCOMMAND && (wparam & 0xFFF0) == SC_CLOSE) {
        end_title("window closed", [] {});
        return 0;
    }
    // Alt or F10 puts a window into menu mode, which stops the title; a console
    // has no window menu. The mouse still opens it from the title bar.
    if (message == WM_SYSCOMMAND && (wparam & 0xFFF0) == SC_KEYMENU) {
        return 0;
    }
    if (message == WM_SETTINGCHANGE) {
        theme::apply_for_setting(hwnd, lparam);
    }
    // Alt+Enter is the layer's (a console title has no such key).
    if (gpu::alt_enter(hwnd, message, wparam, lparam)) {
        return 0;
    }
    // Darner's mouse and keyboard (`LARP_MNK=1`) take the window's mouse and key
    // messages in place of the built-in mouse and keyboard.
    if (auto answer = mouse_and_keyboard(hwnd, message, wparam, lparam)) {
        return *answer;
    }
    if (!gameinput::mnk::enabled() && gameinput::mouse::handle_window_message(hwnd, message, wparam, lparam)) {
        return 0;
    }
    // The procedure `hook` stored, called the way the system would.
    auto title = reinterpret_cast<WNDPROC>(GetPropW(hwnd, TITLE_PROC));
    if (message == WM_NCDESTROY) {
        RemovePropW(hwnd, TITLE_PROC);
    }
    return CallWindowProcW(title, hwnd, message, wparam, lparam);
}

// Puts our procedure in front of the title's.
void hook(HWND hwnd) {
    if (hwnd == nullptr) {
        return;
    }
    // The title's procedure is stored before ours can run.
    auto title = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    SetPropW(hwnd, TITLE_PROC, reinterpret_cast<HANDLE>(title));
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&window_proc));
    theme::apply(hwnd);
    gameinput::mnk::register_raw_mouse(hwnd);
}

HWND __stdcall CreateWindowExW_(std::uint32_t ex_style, const wchar_t* cls, const wchar_t* name, std::uint32_t style,
                                int x, int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance,
                                const void* param) {
    fit(parent, x, y, width, height);
    HWND hwnd = ::CreateWindowExW(ex_style, cls, name, style, x, y, width, height, parent, menu, instance,
                                  const_cast<void*>(param));
    hook(hwnd);
    return hwnd;
}

HWND __stdcall CreateWindowExA_(std::uint32_t ex_style, const char* cls, const char* name, std::uint32_t style,
                                int x, int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance,
                                const void* param) {
    fit(parent, x, y, width, height);
    HWND hwnd = ::CreateWindowExA(ex_style, cls, name, style, x, y, width, height, parent, menu, instance,
                                  const_cast<void*>(param));
    hook(hwnd);
    return hwnd;
}

// Set in the environment of a relaunched `larp`: an inherited handle of the
// process it replaces.
constexpr const wchar_t* RELAUNCHED_FROM = L"LARP_RELAUNCHED_FROM";

void end() {
    // Compiled host pipelines kept for the next run.
    gpu::save_pipeline_cache();
    // Ends this process, as the console ends a suspended title.
    TerminateProcess(GetCurrentProcess(), 0);
}

// The Rust `Command` quoting of one argument.
void append_arg(std::wstring& cmd, const std::wstring& arg) {
    if (!cmd.empty()) {
        cmd.push_back(L' ');
    }
    bool quote = arg.empty() || arg.find_first_of(L" \t") != std::wstring::npos;
    if (quote) {
        cmd.push_back(L'"');
    }
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else {
            if (c == L'"') {
                cmd.append(backslashes, L'\\');
                cmd.push_back(L'\\');
            }
            backslashes = 0;
        }
        cmd.push_back(c);
    }
    if (quote) {
        cmd.append(backslashes, L'\\');
        cmd.push_back(L'"');
    }
}

} // namespace

void fit_into(const RECT& area, int width, int height, int* out_width, int* out_height) {
    int aw = area.right - area.left, ah = area.bottom - area.top;
    if (width <= 0 || height <= 0 || aw <= 0 || ah <= 0 || (width <= aw && height <= ah)) {
        *out_width = width;
        *out_height = height;
        return;
    }
    double scale = std::min(static_cast<double>(aw) / width, static_cast<double>(ah) / height);
    *out_width = static_cast<int>(width * scale);
    *out_height = static_cast<int>(height * scale);
}

void end_title(const char* why, std::function<void()> then) {
    static std::atomic<bool> ending{false};
    if (ending.exchange(true)) {
        return;
    }
    std::vector<Entry> suspend;
    {
        std::lock_guard lock(g_mutex);
        suspend = g_routines;
    }
    log::info(TARGET, {log::field("routines", suspend.size())}, "title: suspending ({})", why);
    // Whoever comes first (the routines or the deadline) runs `then`; the other
    // waits for it, so the process never ends halfway through.
    struct Shared {
        std::mutex mutex;
        std::function<void()> then;
    };
    auto shared = std::make_shared<Shared>();
    shared->then = std::move(then);
    auto finish = [shared](const char* how) {
        std::lock_guard lock(shared->mutex);
        log::info(TARGET, "title: ending ({})", how);
        if (auto t = std::move(shared->then)) {
            shared->then = nullptr;
            t();
        }
        end();
    };
    // Not on the calling thread: titles hand the suspend to their window thread
    // and wait for it inside the routine.
    std::thread([suspend = std::move(suspend), finish] {
        tracy::thread_name("larp: title suspend routines");
        placement::title_thread();
        for (auto& e : suspend) {
            e.routine(1, reinterpret_cast<void*>(e.context));
        }
        finish("suspended");
    }).detach();
    std::thread([finish] {
        std::this_thread::sleep_for(SUSPEND_DEADLINE);
        finish("did not finish suspending in time");
    }).detach();
}

void relaunch(const std::vector<std::wstring>& args) {
    HANDLE me = nullptr;
    // An inheritable duplicate of our own process handle.
    bool duplicated =
        DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &me, 0, TRUE, DUPLICATE_SAME_ACCESS) != 0;
    wchar_t exe[32768];
    DWORD n = GetModuleFileNameW(nullptr, exe, 32768);
    bool spawned = false;
    DWORD pid = 0;
    std::wstring error;
    if (n != 0 && n < 32768) {
        std::wstring cmd;
        append_arg(cmd, std::wstring(exe, n));
        for (auto& a : args) {
            append_arg(cmd, a);
        }
        if (duplicated) {
            SetEnvironmentVariableW(RELAUNCHED_FROM, std::to_wstring(reinterpret_cast<std::uintptr_t>(me)).c_str());
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr,
                           &si, &pi)) {
            spawned = true;
            pid = pi.dwProcessId;
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            error = core::rust::to_utf16(core::rust::os_error(GetLastError()));
        }
    } else {
        error = L"the executable's path is not known";
    }
    if (spawned) {
        std::string written = "[";
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (i) {
                written += ", ";
            }
            written += core::rust::debug_str(core::rust::from_utf16_lossy(args[i]));
        }
        written += "]";
        log::info(TARGET, {log::field("pid", pid), log::debug_field("args", written)}, "relaunch: started");
    } else {
        log::warn(TARGET, {log::display("e", core::rust::from_utf16_lossy(error))},
                  "relaunch: failed, the title just ends");
    }
}

void wait_for_previous() {
    auto text = core::rust::env_var("LARP_RELAUNCHED_FROM");
    if (!text) {
        return;
    }
    auto value = core::rust::parse_usize(*text);
    if (!value) {
        return;
    }
    // Removing our own variable before any other thread reads it.
    SetEnvironmentVariableW(RELAUNCHED_FROM, nullptr);
    auto handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(*value));
    WaitForSingleObject(handle, 30000);
    CloseHandle(handle);
}

HleModule module() {
    HleModule m;
    m.name = "lifecycle";
    m.dlls = {"api-ms-win-core-psm-appnotify-*", "ext-ms-win-rtcore-ntuser-window-*"};
    m.exports = {
        hle_export("RegisterAppStateChangeNotification", &RegisterAppStateChangeNotification),
        hle_export("UnregisterAppStateChangeNotification", &UnregisterAppStateChangeNotification),
        hle_export("CreateWindowExW", &CreateWindowExW_),
        hle_export("CreateWindowExA", &CreateWindowExA_),
    };
    return m;
}

} // namespace larp::hle::lifecycle
