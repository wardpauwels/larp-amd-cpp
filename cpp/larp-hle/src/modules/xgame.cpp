#include "larp/hle/modules/xgame.hpp"

#include <shellapi.h>

#include <algorithm>
#include <thread>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/modules/lifecycle.hpp"
#include "larp/hle/runtime.hpp"

namespace larp::hle::xgame {

using namespace xgameruntime;
namespace log = core::logging;

constexpr std::string_view TARGET = "larp_hle::modules::xgame";

// Title id and launching another title.
const Guid TITLE_PROVIDER = {0x973a344e, 0x24bf, 0x4d0f, {0x84, 0x57, 0x56, 0xc5, 0x34, 0x89, 0x2b, 0x29}};
// As Minecraft (2022) asks for it.
const Guid TITLE_IID = {0x2549f142, 0x6419, 0x4a06, {0x97, 0xb5, 0x93, 0x1a, 0xab, 0x7c, 0x2f, 0x34}};
// Feature checks; the interface id is the provider's, as for the next two.
const Guid FEATURES = {0x8836fe87, 0xedb9, 0x4fe3, {0x8d, 0xad, 0x05, 0xf0, 0xd2, 0xcd, 0x5b, 0x40}};
const Guid INVITES = {0x0651aae2, 0x4012, 0x4077, {0xbf, 0x84, 0x8b, 0x90, 0x97, 0x09, 0x0e, 0x2c}};
const Guid EVENTS = {0xbbfbdcc7, 0xbfe7, 0x409b, {0xa5, 0xca, 0xed, 0xf0, 0x54, 0x96, 0x0b, 0x4d}};

namespace {

using This = const Object*;

HRESULT title_id(This, std::uint32_t* out) { return put(out, runtime::title().id); }

std::vector<std::wstring> our_arguments() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> out;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            out.emplace_back(argv[i]);
        }
        LocalFree(argv);
    }
    return out;
}

// As documented: the title ends (suspended first, as on any end) and the game
// starts again in a new process; this never returns.
void launch_new_game(This, const char* exe_c, const char* args_c, const void*) {
    auto exe = text(exe_c).value_or("");
    auto args = text(args_c).value_or("");
    log::info(TARGET, {log::field("exe", exe), log::field("args", args)}, "XLaunchNewGame: relaunching");
    std::wstring current;
    if (auto base = runtime::main_image()) {
        if (auto p = runtime::image_path(*base)) {
            current = p->native();
        }
    }
    auto command = relaunch_args(our_arguments(), current, exe, args);
    lifecycle::end_title("XLaunchNewGame", [command = std::move(command)] { lifecycle::relaunch(command); });
    for (;;) {
        std::this_thread::sleep_for(std::chrono::hours(24));
    }
}

constexpr std::uint32_t AVAILABLE_LIST[20] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 19, 20};

bool is_feature_available(This, std::uint32_t feature) {
    return std::find(std::begin(AVAILABLE_LIST), std::end(AVAILABLE_LIST), feature) != std::end(AVAILABLE_LIST);
}

// Nothing raises these events offline, so the callback never runs.
HRESULT register_event(This, const void*, void*, const void*, std::uint64_t* out) { return put(out, token()); }
bool unregister(This, std::uint64_t, bool) { return true; }

// Accepted and dropped; the name goes to the debug log.
HRESULT write_event(This, const void*, const char*, const char*, const char* name, const char*, const char*) {
    if (name != nullptr) {
        log::trace(TARGET, {log::display("name", core::rust::from_utf8_lossy(name))}, "game event: dropped");
    }
    return S_OK;
}

const Methods<5> TITLE_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                  slot(&title_id),        // 0x18
                                  slot(&launch_new_game), // 0x20
}};
const Methods<4> FEATURES_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                     slot(&is_feature_available)}}; // 0x18
const Methods<5> INVITES_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                    slot(&register_event), // 0x18
                                    slot(&unregister)}};   // 0x20
const Methods<4> EVENTS_VTABLE = {{slot(&missing<0>), slot(&add_ref), slot(&add_ref),
                                   slot(&write_event)}}; // 0x18

const Object TITLE_OBJECT{TITLE_VTABLE.slots, "title"};
const Object FEATURES_OBJECT{FEATURES_VTABLE.slots, "features"};
const Object INVITES_OBJECT{INVITES_VTABLE.slots, "invites"};
const Object EVENTS_OBJECT{EVENTS_VTABLE.slots, "events"};

const Interface LIST[] = {
    {TITLE_PROVIDER, TITLE_IID, &TITLE_OBJECT},
    {FEATURES, FEATURES, &FEATURES_OBJECT},
    {INVITES, INVITES, &INVITES_OBJECT},
    {EVENTS, EVENTS, &EVENTS_OBJECT},
};

} // namespace

const std::span<const Interface> INTERFACES(LIST);
const std::span<const std::uint32_t> AVAILABLE(AVAILABLE_LIST);

std::vector<std::wstring> relaunch_args(std::vector<std::wstring> ours, const std::wstring& current,
                                        std::string_view exe, std::string_view args) {
    std::vector<std::wstring> out;
    for (auto& a : ours) {
        if (a == L"--") {
            break;
        }
        out.push_back(std::move(a));
    }
    if (!exe.empty()) {
        auto it = std::find(out.begin(), out.end(), current);
        if (it != out.end()) {
            *it = core::rust::to_utf16(exe);
        }
    }
    if (!core::rust::trim(args).empty()) {
        out.push_back(L"--");
        std::size_t pos = 0;
        std::string word;
        auto flush = [&] {
            if (!word.empty()) {
                out.push_back(core::rust::to_utf16(word));
                word.clear();
            }
        };
        while (pos < args.size()) {
            char32_t c = core::rust::next_char(args, pos);
            if (core::rust::is_whitespace(c)) {
                flush();
            } else {
                core::rust::push_char(word, c);
            }
        }
        flush();
    }
    return out;
}

} // namespace larp::hle::xgame
