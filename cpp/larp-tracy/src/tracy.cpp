#include "larp/tracy/tracy.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>

#include "larp/core/rust.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::tracy {

namespace rust = larp::core::rust;

void wait_for_profiler() {
#ifdef LARP_TRACY
    std::optional<std::string> text = rust::env_var("LARP_TRACY_WAIT");
    if (!text) {
        return;
    }
    std::optional<double> seconds = rust::parse_f64(*text);
    if (!seconds) {
        return;
    }
    auto started = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    rust::eprint(std::format("tracy: waiting up to {} s for a profiler on 127.0.0.1 (LARP_TRACY_WAIT)\n",
                             rust::display_f64(*seconds)));
    while (!connected() && elapsed() < *seconds) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    rust::eprint(std::format("tracy: {} after {:.1f} s\n", connected() ? "profiler connected" : "no profiler",
                             elapsed()));
#endif
}

namespace detail {

std::atomic<std::uint8_t> fine_state{0};

bool fine_read() {
    std::optional<std::wstring> v = rust::env_var_os(L"LARP_TRACY_FINE");
    bool on = v && *v == L"1";
    fine_state.store(on ? 2 : 1, std::memory_order_relaxed);
    return on;
}

void push_text(std::string& out, std::string_view s) {
    constexpr std::size_t SIZE = 255;
    std::size_t room = SIZE - out.size();
    std::size_t take = std::min(s.size(), room);
    // Back to the start of a character (not a UTF-8 continuation byte).
    while (take < s.size() && take > 0 && (static_cast<unsigned char>(s[take]) & 0xC0) == 0x80) {
        --take;
    }
    out.append(s.substr(0, take));
}

void format_text(std::string& out, std::string_view fmt, std::format_args args) {
    // Rust writes each run of literal text and each field to the buffer on
    // its own, each cut to fit; so does this. Automatic argument numbers are
    // made explicit so that each field can be formatted alone.
    std::string literal;
    std::size_t next_arg = 0;
    std::size_t i = 0;
    auto flush = [&] {
        if (!literal.empty()) {
            push_text(out, literal);
            literal.clear();
        }
    };
    while (i < fmt.size()) {
        char c = fmt[i];
        if (c == '{' && i + 1 < fmt.size() && fmt[i + 1] == '{') {
            literal += '{';
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < fmt.size() && fmt[i + 1] == '}') {
            literal += '}';
            i += 2;
            continue;
        }
        if (c != '{') {
            literal += c;
            ++i;
            continue;
        }
        // A field: {[id][:spec]}, the spec perhaps with {} or {n} inside.
        std::size_t j = i + 1;
        std::string id;
        while (j < fmt.size() && fmt[j] >= '0' && fmt[j] <= '9') {
            id += fmt[j++];
        }
        if (id.empty()) {
            id = std::to_string(next_arg++);
        }
        std::string field = "{" + id;
        if (j < fmt.size() && fmt[j] == ':') {
            field += ':';
            ++j;
            while (j < fmt.size() && fmt[j] != '}') {
                if (fmt[j] == '{') {
                    std::size_t k = j + 1;
                    std::string nested;
                    while (k < fmt.size() && fmt[k] != '}') {
                        nested += fmt[k++];
                    }
                    if (nested.empty()) {
                        nested = std::to_string(next_arg++);
                    }
                    field += "{" + nested + "}";
                    j = k + 1;
                } else {
                    field += fmt[j++];
                }
            }
        }
        field += '}';
        i = j + 1;
        flush();
        push_text(out, std::vformat(field, args));
    }
    flush();
}

void message(std::string_view text) {
#ifdef LARP_TRACY
    ___tracy_emit_logString(TracyMessageSeverityInfo, 0, 0, text.size(), text.data());
#else
    (void)text;
#endif
}

} // namespace detail

void thread_name(std::string_view name) {
#ifdef LARP_TRACY
    std::string text(name.substr(0, name.find('\0')));
    ___tracy_set_thread_name(text.c_str());
#else
    (void)name;
#endif
}

#ifdef LARP_TRACY
namespace {

// Whether this thread has a description (a name) already.
bool described() {
    PWSTR text = nullptr;
    if (FAILED(GetThreadDescription(GetCurrentThread(), &text)) || text == nullptr) {
        return false;
    }
    bool named = *text != 0;
    LocalFree(text);
    return named;
}

} // namespace
#endif

void title_thread_name(std::string_view name) {
#ifdef LARP_TRACY
    thread_local bool asked = false;
    if (std::exchange(asked, true)) {
        return;
    }
    if (!described()) {
        thread_name(name);
    }
#else
    (void)name;
#endif
}

std::optional<CardRow> CardRow::make(std::string_view name, std::int64_t now, float tick_ns) {
#ifdef LARP_TRACY
    static std::mutex lock;
    static std::uint8_t index = 0;
    std::uint8_t context;
    {
        std::lock_guard guard(lock);
        if (index == 255) {
            return std::nullopt;
        }
        context = index++;
    }
    ___tracy_gpu_new_context_data data{};
    data.gpuTime = now;
    data.period = tick_ns;
    data.context = context;
    data.flags = 0;
    data.type = 4; // Direct3D12
    ___tracy_emit_gpu_new_context_serial(data);
    ___tracy_gpu_context_name_data named{};
    named.context = context;
    named.name = name.data();
    named.len = static_cast<std::uint16_t>(std::min<std::size_t>(name.size(), UINT16_MAX));
    ___tracy_emit_gpu_context_name_serial(named);
    return CardRow(context);
#else
    (void)name;
    (void)now;
    (void)tick_ns;
    return std::nullopt;
#endif
}

void CardRow::sync(std::int64_t now) const {
#ifdef LARP_TRACY
    ___tracy_gpu_time_sync_data data{};
    data.gpuTime = now;
    data.context = context_;
    ___tracy_emit_gpu_time_sync_serial(data);
#else
    (void)now;
#endif
}

void CardRow::begin(std::string_view name, std::int64_t at) {
#ifdef LARP_TRACY
    std::uint16_t id = next_.fetch_add(1, std::memory_order_relaxed);
    ___tracy_gpu_zone_begin_data begin{};
    begin.srcloc = ___tracy_alloc_srcloc_name(0, "", 0, "", 0, name.data(), name.size(), 0);
    begin.queryId = id;
    begin.context = context_;
    ___tracy_emit_gpu_zone_begin_alloc_serial(begin);
    ___tracy_gpu_time_data time{};
    time.gpuTime = at;
    time.queryId = id;
    time.context = context_;
    ___tracy_emit_gpu_time_serial(time);
#else
    (void)name;
    (void)at;
#endif
}

void CardRow::end(std::int64_t at) {
#ifdef LARP_TRACY
    std::uint16_t id = next_.fetch_add(1, std::memory_order_relaxed);
    ___tracy_gpu_zone_end_data end{};
    end.queryId = id;
    end.context = context_;
    ___tracy_emit_gpu_zone_end_serial(end);
    ___tracy_gpu_time_data time{};
    time.gpuTime = at;
    time.queryId = id;
    time.context = context_;
    ___tracy_emit_gpu_time_serial(time);
#else
    (void)at;
#endif
}

} // namespace larp::tracy
