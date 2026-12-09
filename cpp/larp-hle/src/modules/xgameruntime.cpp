#include "larp/hle/modules/xgameruntime.hpp"

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>

#include "larp/core/logging.hpp"
#include "larp/hle/modules/display.hpp"
#include "larp/hle/modules/speech.hpp"
#include "larp/hle/modules/storage.hpp"
#include "larp/hle/modules/xasync.hpp"
#include "larp/hle/modules/xgame.hpp"
#include "larp/hle/modules/xgameui.hpp"
#include "larp/hle/modules/xnetworking.hpp"
#include "larp/hle/modules/xpackage.hpp"
#include "larp/hle/modules/xstore.hpp"
#include "larp/hle/modules/xsystem.hpp"
#include "larp/hle/modules/xuser.hpp"

namespace larp::hle::xgameruntime {

namespace log = core::logging;
constexpr std::string_view TARGET = "larp_hle::modules::xgameruntime";

std::string Guid::to_string() const {
    return std::format("{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
                       data1, data2, data3, data4[0], data4[1], data4[2], data4[3], data4[4],
                       data4[5], data4[6], data4[7]);
}

std::uint32_t add_ref(const Object*) { return 1; }

void detail::log_missing(const Object* self, std::size_t slot) {
    log::warn(TARGET, {log::field("area", self->area), log::display("slot", std::format("{:#x}", slot * 8))},
              "runtime: method not implemented");
}

HRESULT put_string(std::string_view value, std::size_t size, std::uint8_t* buffer, std::size_t* used) {
    if (!buffer || size <= value.size()) {
        return E_NOT_SUFFICIENT_BUFFER;
    }
    if (!value.empty()) {
        std::memcpy(buffer, value.data(), value.size());
    }
    buffer[value.size()] = 0;
    if (used) {
        *used = value.size() + 1;
    }
    return S_OK;
}

std::optional<std::string> text(const char* s) {
    if (s) {
        return core::rust::from_utf8_lossy(s);
    }
    return std::nullopt;
}

std::uint64_t token() {
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

HRESULT XGameRuntimeInitialize() {
    log::debug(TARGET, "XGameRuntimeInitialize: called");
    return S_OK;
}

void XGameRuntimeUninitialize() { log::debug(TARGET, "XGameRuntimeUninitialize: called"); }

HRESULT InitializeApiImpl(std::uint64_t version, std::uint64_t build) {
    log::debug(TARGET, {log::field("version", version), log::field("build", build)}, "InitializeApiImpl: called");
    return S_OK;
}

HRESULT InitializeApiImplEx(std::uint64_t version, std::uint64_t build, std::uint64_t flags) {
    log::debug(TARGET, {log::field("version", version), log::field("build", build), log::field("flags", flags)},
               "InitializeApiImplEx: called");
    return S_OK;
}

HRESULT InitializeApiImplEx2(std::uint64_t version, std::uint64_t build, std::uint64_t flags, const void* options) {
    log::debug(TARGET,
               {log::field("version", version), log::field("build", build), log::field("flags", flags),
                log::debug_field("options", std::format("{:#x}", reinterpret_cast<std::uintptr_t>(options)))},
               "InitializeApiImplEx2: called");
    return S_OK;
}

void UninitializeApiImpl() { log::debug(TARGET, "UninitializeApiImpl: called"); }

HRESULT QueryApiImpl(const Guid* provider, const Guid* iid, void** out) {
    if (!provider || !iid) {
        return NOT_SUPPORTED;
    }
    if (out) {
        const std::span<const Interface> areas[] = {
            xasync::INTERFACES, xuser::INTERFACES, xsystem::INTERFACES, xgame::INTERFACES,
            storage::INTERFACES, xnetworking::INTERFACES, xpackage::INTERFACES, display::INTERFACES,
            xstore::INTERFACES, xgameui::INTERFACES, speech::INTERFACES,
        };
        for (auto area : areas) {
            for (const Interface& entry : area) {
                if (entry.provider == *provider && entry.iid == *iid) {
                    *out = const_cast<Object*>(entry.object);
                    return S_OK;
                }
            }
        }
    }
    static std::mutex mutex;
    static std::vector<std::pair<Guid, Guid>> queried;
    const auto key = std::pair{*provider, *iid};
    std::lock_guard lock(mutex);
    if (std::find(queried.begin(), queried.end(), key) == queried.end()) {
        queried.push_back(key);
        log::warn(TARGET, {log::display("provider", provider->to_string()), log::display("iid", iid->to_string())},
                  "runtime: API area not implemented");
    }
    return NOT_SUPPORTED;
}

void XErrorReport(HRESULT hr, const char* message) {
    log::warn(TARGET,
              {log::display("hr", std::format("{:#010x}", static_cast<std::uint32_t>(hr))),
               log::display("message", text(message).value_or(""))},
              "XErrorReport: the title reports an error");
}

HleModule module() {
    return {"xgameruntime", {"xgameruntime.dll"},
            {LARP_HLE_EXPORT(XGameRuntimeInitialize), LARP_HLE_EXPORT(XGameRuntimeUninitialize),
             LARP_HLE_EXPORT(InitializeApiImpl), LARP_HLE_EXPORT(InitializeApiImplEx),
             LARP_HLE_EXPORT(InitializeApiImplEx2), LARP_HLE_EXPORT(UninitializeApiImpl),
             LARP_HLE_EXPORT(QueryApiImpl), LARP_HLE_EXPORT(XErrorReport)}};
}

} // namespace larp::hle::xgameruntime
