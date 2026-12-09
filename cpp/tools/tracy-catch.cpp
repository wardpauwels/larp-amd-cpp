// A Tracy profiler of our own, small: connects to a Tracy client (a
// tracy-dump built with Tracy), reads everything it sends until it ends,
// asks it for the names it sends only as pointers (static zone names, plot
// and frame names, thread names), and prints what was sent without what
// differs between runs (times, pointers, thread ids, source files and
// lines). The Rust and the C++ larp-tracy must give the same print.
//   tracy-catch PORT [SECONDS]
// Uses Tracy's own protocol headers and LZ4 decoder (the client's version,
// 0.14.1, protocol 82).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "common/TracyProtocol.hpp"
#include "common/TracyQueue.hpp"
#include "common/tracy_lz4.hpp"

using tracy::QueueType;

namespace {

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "tracy-catch: %s\n", why.c_str());
    std::exit(1);
}

class Conn {
public:
    explicit Conn(SOCKET s) : s_(s) {}
    void send(const void* p, int n) {
        const char* c = static_cast<const char*>(p);
        while (n > 0) {
            int k = ::send(s_, c, n, 0);
            if (k <= 0) {
                fail("send failed");
            }
            c += k;
            n -= k;
        }
    }
    // Reads exactly n bytes; false if the connection ended first.
    bool read(void* p, std::size_t n) {
        char* c = static_cast<char*>(p);
        while (n > 0) {
            int k = ::recv(s_, c, static_cast<int>(std::min<std::size_t>(n, 1 << 20)), 0);
            if (k == 0) {
                return false;
            }
            if (k < 0) {
                int e = WSAGetLastError();
                if (e == WSAETIMEDOUT) {
                    fail("timed out waiting for the client");
                }
                return false;
            }
            c += k;
            n -= static_cast<std::size_t>(k);
        }
        return true;
    }

private:
    SOCKET s_;
};

std::optional<SOCKET> try_connect(const char* port) {
    for (const char* host : {"127.0.0.1", "::1"}) {
        addrinfo hints{};
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(host, port, &hints, &res) != 0) {
            continue;
        }
        for (addrinfo* a = res; a; a = a->ai_next) {
            SOCKET s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (s == INVALID_SOCKET) {
                continue;
            }
            if (connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) == 0) {
                freeaddrinfo(res);
                return s;
            }
            closesocket(s);
        }
        freeaddrinfo(res);
    }
    return std::nullopt;
}

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20 || c == 0x7f) {
            out += std::format("\\x{:02x}", c);
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

// What was sent, resolved at the end.
struct Event {
    std::string text;            // everything known when it came
    std::uint64_t srcloc = 0;    // a static zone's location, named at the end
    std::uint64_t name = 0;      // a plot's or frame's name
    enum { None, Zone, Plot, Frame } kind = None;
};

struct Catch {
    Conn& conn;
    std::map<std::uint32_t, std::vector<Event>> threads; // by thread id
    std::vector<std::uint32_t> thread_order;
    std::vector<Event> serial; // the serial queue: frame marks and card rows, in order
    std::uint32_t thread = 0;

    std::map<std::uint64_t, std::string> strings;      // StringData by pointer
    std::map<std::uint64_t, std::string> thread_names; // by thread id
    std::map<std::uint64_t, std::string> plot_names;
    std::map<std::uint64_t, std::string> frame_names;
    std::map<std::uint64_t, tracy::QueueSourceLocation> srclocs;
    std::set<std::pair<int, std::uint64_t>> asked;
    std::deque<std::uint64_t> srcloc_asked; // answered in order
    int pending = 0;
    bool terminated = false;

    std::string single, second, payload;

    void ask(tracy::ServerQuery type, std::uint64_t ptr) {
        if (!asked.insert({type, ptr}).second) {
            return;
        }
        tracy::ServerQueryPacket q{};
        q.type = type;
        q.ptr = ptr;
        q.extra = 0;
        conn.send(&q, sizeof q);
        ++pending;
        if (type == tracy::ServerQuerySourceLocation) {
            srcloc_asked.push_back(ptr);
        }
    }

    std::vector<Event>& here() {
        if (!threads.count(thread)) {
            thread_order.push_back(thread);
        }
        return threads[thread];
    }

    static std::string alloc_srcloc(const std::string& p) {
        if (p.size() < 8) {
            return "bad payload";
        }
        std::uint32_t color, line;
        std::memcpy(&color, p.data(), 4);
        std::memcpy(&line, p.data() + 4, 4);
        std::size_t f = p.find('\0', 8);
        std::size_t s = p.find('\0', f + 1);
        std::string function = p.substr(8, f - 8);
        std::string file = p.substr(f + 1, s - f - 1);
        std::string name = p.substr(s + 1);
        return std::format("color {} line {} function {} file {} name {}", color, line, quote(function), quote(file),
                           quote(name));
    }

    // One decompressed frame of items.
    void items(const char* p, const char* end) {
        while (p < end) {
            auto type = static_cast<std::uint8_t>(*p);
            if (type >= static_cast<std::uint8_t>(QueueType::NUM_TYPES)) {
                fail(std::format("unknown item type {}", type));
            }
            std::size_t size = tracy::QueueDataSize[type];
            tracy::QueueItem item{};
            std::memcpy(&item, p, size);
            p += size;
            auto take = [&](std::size_t len) {
                if (static_cast<std::size_t>(end - p) < len) {
                    fail("item past the end of a frame");
                }
                std::string s(p, len);
                p += len;
                return s;
            };
            auto len8 = [&] { return static_cast<std::size_t>(static_cast<std::uint8_t>(take(1)[0])); };
            auto len16 = [&] {
                std::uint16_t l;
                std::memcpy(&l, take(2).data(), 2);
                return static_cast<std::size_t>(l);
            };
            auto len32 = [&] {
                std::uint32_t l;
                std::memcpy(&l, take(4).data(), 4);
                return static_cast<std::size_t>(l);
            };
            std::uint64_t ptr = item.stringTransfer.ptr;
            switch (static_cast<QueueType>(type)) {
            case QueueType::SingleStringData8: single = take(len8()); break;
            case QueueType::SecondStringData8: second = take(len8()); break;
            case QueueType::SingleStringData: single = take(len16() + tracy::ProtocolOffset8Bit); break;
            case QueueType::SecondStringData: second = take(len16() + tracy::ProtocolOffset8Bit); break;
            case QueueType::StringData:
                strings[ptr] = take(len16());
                --pending;
                break;
            case QueueType::ThreadName:
                thread_names[ptr] = take(len16());
                --pending;
                break;
            case QueueType::PlotName:
                plot_names[ptr] = take(len16());
                --pending;
                break;
            case QueueType::FrameName:
                frame_names[ptr] = take(len16());
                --pending;
                break;
            case QueueType::SourceLocationPayload: payload = take(len16()); break;
            case QueueType::ExternalName:
            case QueueType::ExternalThreadName:
            case QueueType::FiberName: take(len16()); break;
            case QueueType::CallstackPayload: take(len16() * 8); break;
            case QueueType::FrameImageData:
            case QueueType::SymbolCode:
            case QueueType::SourceCode: take(len32()); break;
            case QueueType::CallstackAllocPayload: fail("callstack alloc payload");

            case QueueType::ThreadContext:
                thread = item.threadCtx.thread;
                ask(tracy::ServerQueryThreadString, thread);
                break;
            case QueueType::SourceLocation: {
                if (srcloc_asked.empty()) {
                    fail("a source location nobody asked for");
                }
                std::uint64_t at = srcloc_asked.front();
                srcloc_asked.pop_front();
                srclocs[at] = item.srcloc;
                if (item.srcloc.name) {
                    ask(tracy::ServerQueryString, item.srcloc.name);
                }
                --pending;
                break;
            }
            case QueueType::ZoneBegin:
            case QueueType::ZoneBegin32:
            case QueueType::ZoneBegin16: {
                std::uint64_t srcloc;
                std::memcpy(&srcloc, p - 8, 8); // the last field of each form
                ask(tracy::ServerQuerySourceLocation, srcloc);
                Event e;
                e.kind = Event::Zone;
                e.srcloc = srcloc;
                here().push_back(e);
                break;
            }
            case QueueType::ZoneBeginAllocSrcLoc: here().push_back({"zone-alloc " + alloc_srcloc(payload)}); break;
            case QueueType::ZoneEnd:
            case QueueType::ZoneEnd32:
            case QueueType::ZoneEnd16: here().push_back({"zone-end"}); break;
            case QueueType::ZoneText: here().push_back({"zone-text " + quote(single)}); break;
            case QueueType::ZoneName: here().push_back({"zone-name " + quote(single)}); break;
            case QueueType::ZoneValue: here().push_back({std::format("zone-value {}", item.zoneValue.value)}); break;
            case QueueType::ZoneColor: here().push_back({"zone-color"}); break;
            case QueueType::Message:
            case QueueType::MessageCallstack: {
                std::uint8_t meta = static_cast<std::uint8_t>(p[-1]);
                here().push_back({std::format("message meta {} {}", meta, quote(single))});
                break;
            }
            case QueueType::MessageColor:
            case QueueType::MessageColorCallstack: here().push_back({"message-color " + quote(single)}); break;
            case QueueType::PlotDataInt:
            case QueueType::PlotDataFloat:
            case QueueType::PlotDataDouble: {
                ask(tracy::ServerQueryPlotName, item.plotDataDouble.name);
                std::string value;
                if (type == static_cast<std::uint8_t>(QueueType::PlotDataDouble)) {
                    value = std::format("double {} bits {:016x}", item.plotDataDouble.val,
                                        std::bit_cast<std::uint64_t>(item.plotDataDouble.val));
                } else if (type == static_cast<std::uint8_t>(QueueType::PlotDataFloat)) {
                    value = std::format("float {}", item.plotDataFloat.val);
                } else {
                    value = std::format("int {}", item.plotDataInt.val);
                }
                Event e{value};
                e.kind = Event::Plot;
                e.name = item.plotDataDouble.name;
                here().push_back(e);
                break;
            }
            case QueueType::FrameMarkMsg:
            case QueueType::FrameMarkMsgStart:
            case QueueType::FrameMarkMsgEnd: {
                if (item.frameMark.name) {
                    ask(tracy::ServerQueryFrameName, item.frameMark.name);
                }
                Event e{type == static_cast<std::uint8_t>(QueueType::FrameMarkMsg) ? "frame" : "frame-start/end"};
                e.kind = Event::Frame;
                e.name = item.frameMark.name;
                // Frame marks go through the serial queue, with the card's.
                serial.push_back(e);
                break;
            }
            case QueueType::GpuNewContext: {
                const auto& g = item.gpuNewContext;
                serial.push_back({std::format("gpu-context {} gpu-time {} period {} bits {:08x} flags {} type {}",
                                           g.context, g.gpuTime, g.period, std::bit_cast<std::uint32_t>(g.period),
                                           static_cast<int>(g.flags), static_cast<int>(g.type))});
                break;
            }
            case QueueType::GpuContextName:
                serial.push_back({std::format("gpu-name {} {}", item.gpuContextName.context, quote(single))});
                break;
            case QueueType::GpuZoneBeginAllocSrcLocSerial:
            case QueueType::GpuZoneBeginAllocSrcLoc: {
                const auto& g = item.gpuZoneBeginLean;
                serial.push_back({std::format("gpu-begin {} query {} {}", g.context, g.queryId, alloc_srcloc(payload))});
                break;
            }
            case QueueType::GpuZoneBeginSerial:
            case QueueType::GpuZoneBegin: serial.push_back({"gpu-begin-static"}); break;
            case QueueType::GpuZoneEndSerial:
            case QueueType::GpuZoneEnd:
                serial.push_back({std::format("gpu-end {} query {}", item.gpuZoneEnd.context, item.gpuZoneEnd.queryId)});
                break;
            case QueueType::GpuTime:
                serial.push_back({std::format("gpu-time {} query {} time {}", item.gpuTime.context, item.gpuTime.queryId,
                                           item.gpuTime.gpuTime)});
                break;
            case QueueType::GpuTimeSync:
                serial.push_back(
                    {std::format("gpu-sync {} time {}", item.gpuTimeSync.context, item.gpuTimeSync.gpuTime)});
                break;
            case QueueType::Terminate: terminated = true; break;
            default: break; // times, keep-alives, system figures: not ours
            }
        }
    }

    std::string print() {
        std::string out;
        auto resolve = [&](const Event& e) {
            switch (e.kind) {
            case Event::Zone: {
                auto it = srclocs.find(e.srcloc);
                if (it == srclocs.end()) {
                    return std::string("zone-begin ?");
                }
                const auto& s = it->second;
                std::string name = s.name ? (strings.count(s.name) ? quote(strings[s.name]) : "?") : "-";
                return std::format("zone-begin {} color {} {} {}", name, s.r, s.g, s.b);
            }
            case Event::Plot:
                return std::format("plot {} {}", plot_names.count(e.name) ? quote(plot_names[e.name]) : "?", e.text);
            case Event::Frame:
                return std::format("{} {}", e.text,
                                   e.name == 0 ? "main" : (frame_names.count(e.name) ? quote(frame_names[e.name]) : "?"));
            default: return e.text;
            }
        };
        // Threads by name (the order they came in can differ), each in order.
        std::map<std::string, std::vector<std::uint32_t>> by_name;
        for (std::uint32_t t : thread_order) {
            by_name[thread_names.count(t) ? thread_names[t] : "?"].push_back(t);
        }
        for (const auto& [name, ids] : by_name) {
            for (std::uint32_t t : ids) {
                out += "thread " + quote(name) + "\n";
                for (const Event& e : threads[t]) {
                    out += "  " + resolve(e) + "\n";
                }
            }
        }
        out += "serial\n";
        for (const Event& e : serial) {
            out += "  " + resolve(e) + "\n";
        }
        return out;
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: tracy-catch PORT [SECONDS]\n");
        return 2;
    }
    const char* port = argv[1];
    double seconds = argc > 2 ? std::atof(argv[2]) : 30.0;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000);
    std::optional<SOCKET> sock;
    while (!(sock = try_connect(port))) {
        if (GetTickCount64() > deadline) {
            fail("no client to connect to");
        }
        Sleep(20);
    }
    DWORD timeout = static_cast<DWORD>(seconds * 1000);
    setsockopt(*sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
    Conn conn(*sock);

    conn.send(tracy::HandshakeShibboleth, tracy::HandshakeShibbolethSize);
    std::uint32_t version = tracy::ProtocolVersion;
    conn.send(&version, sizeof version);
    std::uint8_t status = 0;
    if (!conn.read(&status, 1) || status != tracy::HandshakeWelcome) {
        fail(std::format("handshake refused ({})", status));
    }
    tracy::WelcomeMessage welcome;
    if (!conn.read(&welcome, sizeof welcome)) {
        fail("no welcome");
    }
    if (!(welcome.flags & tracy::WelcomeFlag::OnDemand)) {
        fail("the client is not on demand");
    }
    tracy::OnDemandPayloadMessage on_demand;
    if (!conn.read(&on_demand, sizeof on_demand)) {
        fail("no on-demand payload");
    }

    // Tracy's server reads frames this way: one LZ4 stream, decoded into a
    // buffer three frames long that starts over past two.
    tracy::LZ4_streamDecode_t stream{};
    tracy::LZ4_setStreamDecode(&stream, nullptr, 0);
    std::vector<char> buffer(tracy::TargetFrameSize * 3);
    std::size_t offset = 0;
    std::vector<char> packed(tracy::LZ4Size);
    Catch c{conn};
    bool told = false;
    for (;;) {
        tracy::lz4sz_t size;
        if (!conn.read(&size, sizeof size)) {
            break;
        }
        if (size > tracy::LZ4Size || !conn.read(packed.data(), size)) {
            fail("bad frame");
        }
        int n = tracy::LZ4_decompress_safe_continue(&stream, packed.data(), buffer.data() + offset,
                                                     static_cast<int>(size), tracy::TargetFrameSize);
        if (n < 0) {
            fail("bad LZ4 data");
        }
        c.items(buffer.data() + offset, buffer.data() + offset + n);
        offset += static_cast<std::size_t>(n);
        if (offset > tracy::TargetFrameSize * 2) {
            offset = 0;
        }
        if (c.terminated && c.pending == 0 && !told) {
            tracy::ServerQueryPacket q{};
            q.type = tracy::ServerQueryTerminate;
            conn.send(&q, sizeof q);
            told = true;
        }
    }
    if (!c.terminated) {
        fail("the client never ended");
    }
    if (c.pending != 0) {
        fail(std::format("{} questions unanswered", c.pending));
    }
    std::string out = c.print();
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
