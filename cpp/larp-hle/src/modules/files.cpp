// Virtual drives over host folders. A path on a virtual drive (`X:\..`,
// `X:/..`, `X:`, `\\?\X:\..`) is rewritten to the host folder behind it and
// handed to the host's own function; any other path goes to the host
// unchanged. A rewritten narrow path goes to the host's wide twin, never to
// our wide wrapper, which would rewrite the host path a second time.
#include "larp/hle/modules/files.hpp"

#include <atomic>
#include <bit>
#include <cstring>
#include <mutex>
#include <vector>

#include "larp/core/logging.hpp"
#include "larp/hle/deps.hpp"
#include "larp/hle/host.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace larp::hle::files {

namespace log = core::logging;
namespace {

constexpr std::string_view TARGET = "larp_hle::modules::files";

using Handle = void*;
using File = void*;

struct Drive {
    wchar_t letter;
    std::wstring root; // absolute, no trailing separator (a drive root keeps its own)
};

std::mutex g_mutex;
std::vector<Drive> g_drives;

bool is_sep(wchar_t c) { return c == L'\\' || c == L'/'; }

std::wstring root_wide(const std::filesystem::path& root) {
    std::error_code ec;
    auto abs = std::filesystem::absolute(root, ec);
    std::wstring wide = (ec ? root : abs).native();
    while (wide.size() > 3 && is_sep(wide.back())) {
        wide.pop_back();
    }
    return wide;
}

constexpr std::wstring_view VERBATIM = L"\\\\?\\";

// Host paths from this length on take the `\\?\` form, which lifts the host's
// MAX_PATH limit.
constexpr std::size_t LONG = 248;

std::wstring verbatim(const std::wstring& root, std::wstring_view tail) {
    std::wstring out;
    if (root.starts_with(VERBATIM)) {
        out = root;
    } else if (root.starts_with(L"\\\\")) {
        out = std::wstring(VERBATIM) + L"UNC\\" + root.substr(2);
    } else {
        out = std::wstring(VERBATIM) + root;
    }
    while (!out.empty() && out.back() == L'\\') {
        out.pop_back();
    }
    std::vector<std::wstring_view> parts;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= tail.size(); ++i) {
        if (i == tail.size() || is_sep(tail[i])) {
            auto part = tail.substr(start, i - start);
            start = i + 1;
            if (part.empty() || part == L".") {
            } else if (part == L"..") {
                if (!parts.empty()) {
                    parts.pop_back();
                }
            } else {
                parts.push_back(part);
            }
        }
    }
    for (auto part : parts) {
        out.push_back(L'\\');
        out.append(part);
    }
    return out;
}

// A title's wide path: the host path when it is on a virtual drive, else the
// title's own pointer.
struct Wide {
    const wchar_t* path;
    std::optional<std::wstring> host;
    const wchar_t* ptr() const { return host ? host->c_str() : path; }
};

std::wstring lossy(std::wstring_view w) { return std::wstring(w); }

std::string narrow_utf8(std::wstring_view w) {
    if (w.empty()) {
        return {};
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void trace(std::wstring_view path, const std::optional<std::wstring>& host) {
    if (!log::enabled(log::Level::Trace, TARGET)) {
        return;
    }
    std::string msg = "title path: passed to the host";
    if (host) {
        log::trace(TARGET, {log::display("path", narrow_utf8(path)),
                            log::field("host", narrow_utf8(std::wstring_view(*host).substr(0, host->size() - 1)))},
                   "title path: passed to the host");
    } else {
        log::trace(TARGET, {log::display("path", narrow_utf8(path))}, "title path: passed to the host");
    }
}

Wide wide(const wchar_t* path) {
    if (!path) {
        return {path, std::nullopt};
    }
    std::wstring slice(path);
    auto host = translate(slice);
    trace(slice, host);
    return {path, std::move(host)};
}

// A narrow path (ANSI code page) on a virtual drive, as a wide host path.
std::optional<std::wstring> narrow(const char* path) {
    if (!path) {
        return std::nullopt;
    }
    std::string_view bytes(path);
    auto body = bytes.starts_with("\\\\?\\") ? bytes.substr(4) : bytes;
    if (!(body.size() >= 2 && body[1] == ':' && ((body[0] | 0x20) >= 'a' && (body[0] | 0x20) <= 'z'))) {
        if (log::enabled(log::Level::Trace, TARGET)) {
            log::trace(TARGET, {log::display("path", std::string(bytes))}, "title path: passed to the host");
        }
        return std::nullopt;
    }
    int len = static_cast<int>(bytes.size());
    int n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), len, nullptr, 0);
    if (n < 0) {
        return std::nullopt;
    }
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), len, w.data(), n);
    auto host = translate(w);
    trace(w, host);
    return host;
}

std::wstring widen(const char* mode) {
    std::wstring out;
    if (mode) {
        for (const char* p = mode; *p; ++p) {
            out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*p)));
        }
    }
    return out;
}

template <class F, FixedString Name>
F k32() {
    return host<F, "kernel32.dll", Name>();
}
template <class F, FixedString Name>
F crt() {
    return host<F, "ucrtbase.dll", Name>();
}

namespace exports {

Handle CreateFileW(const wchar_t* path, std::uint32_t access, std::uint32_t share, const void* security,
                   std::uint32_t disposition, std::uint32_t flags, Handle tmpl) {
    auto p = wide(path);
    return k32<Handle(__stdcall*)(const wchar_t*, std::uint32_t, std::uint32_t, const void*, std::uint32_t,
                                  std::uint32_t, Handle),
               "CreateFileW">()(p.ptr(), access, share, security, disposition, flags, tmpl);
}

Handle CreateFileA(const char* path, std::uint32_t access, std::uint32_t share, const void* security,
                   std::uint32_t disposition, std::uint32_t flags, Handle tmpl) {
    if (auto p = narrow(path)) {
        return k32<Handle(__stdcall*)(const wchar_t*, std::uint32_t, std::uint32_t, const void*, std::uint32_t,
                                      std::uint32_t, Handle),
                   "CreateFileW">()(p->c_str(), access, share, security, disposition, flags, tmpl);
    }
    return k32<Handle(__stdcall*)(const char*, std::uint32_t, std::uint32_t, const void*, std::uint32_t,
                                  std::uint32_t, Handle),
               "CreateFileA">()(path, access, share, security, disposition, flags, tmpl);
}

Handle CreateFile2(const wchar_t* path, std::uint32_t access, std::uint32_t share, std::uint32_t disposition,
                   const void* params) {
    auto p = wide(path);
    return k32<Handle(__stdcall*)(const wchar_t*, std::uint32_t, std::uint32_t, std::uint32_t, const void*),
               "CreateFile2">()(p.ptr(), access, share, disposition, params);
}

std::int32_t DeleteFileA(const char* path) {
    if (auto p = narrow(path)) {
        return k32<std::int32_t(__stdcall*)(const wchar_t*), "DeleteFileW">()(p->c_str());
    }
    return k32<std::int32_t(__stdcall*)(const char*), "DeleteFileA">()(path);
}

std::int32_t DeleteFileW(const wchar_t* path) {
    auto p = wide(path);
    return k32<std::int32_t(__stdcall*)(const wchar_t*), "DeleteFileW">()(p.ptr());
}

std::int32_t RemoveDirectoryW(const wchar_t* path) {
    auto p = wide(path);
    return k32<std::int32_t(__stdcall*)(const wchar_t*), "RemoveDirectoryW">()(p.ptr());
}

std::int32_t SetFileAttributesW(const wchar_t* path, std::uint32_t attributes) {
    auto p = wide(path);
    return k32<std::int32_t(__stdcall*)(const wchar_t*, std::uint32_t), "SetFileAttributesW">()(p.ptr(),
                                                                                               attributes);
}

std::uint32_t GetFileAttributesA(const char* path) {
    if (auto p = narrow(path)) {
        return k32<std::uint32_t(__stdcall*)(const wchar_t*), "GetFileAttributesW">()(p->c_str());
    }
    return k32<std::uint32_t(__stdcall*)(const char*), "GetFileAttributesA">()(path);
}

std::int32_t CreateDirectoryW(const wchar_t* path, const void* security) {
    auto p = wide(path);
    return k32<std::int32_t(__stdcall*)(const wchar_t*, const void*), "CreateDirectoryW">()(p.ptr(), security);
}

std::int32_t GetFileAttributesExW(const wchar_t* path, std::int32_t level, void* info) {
    auto p = wide(path);
    return k32<std::int32_t(__stdcall*)(const wchar_t*, std::int32_t, void*), "GetFileAttributesExW">()(
        p.ptr(), level, info);
}

std::uint32_t GetFileAttributesW(const wchar_t* path) {
    auto p = wide(path);
    return k32<std::uint32_t(__stdcall*)(const wchar_t*), "GetFileAttributesW">()(p.ptr());
}

std::int32_t GetDiskFreeSpaceExW(const wchar_t* path, std::uint64_t* available, std::uint64_t* total,
                                 std::uint64_t* free) {
    auto p = wide(path);
    return k32<std::int32_t(__stdcall*)(const wchar_t*, std::uint64_t*, std::uint64_t*, std::uint64_t*),
               "GetDiskFreeSpaceExW">()(p.ptr(), available, total, free);
}

// Wants a volume root: a virtual drive answers for the host volume its folder
// is on.
std::int32_t GetDiskFreeSpaceW(const wchar_t* root, std::uint32_t* sectors_per_cluster,
                               std::uint32_t* bytes_per_sector, std::uint32_t* free_clusters,
                               std::uint32_t* clusters) {
    auto p = wide(root);
    if (p.host && p.host->size() >= 3 && (*p.host)[1] == L':' && is_sep((*p.host)[2])) {
        const wchar_t letter = (*p.host)[0], colon = (*p.host)[1], sep = (*p.host)[2];
        *p.host = std::wstring{letter, colon, sep};
    }
    return k32<std::int32_t(__stdcall*)(const wchar_t*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                        std::uint32_t*),
               "GetDiskFreeSpaceW">()(p.ptr(), sectors_per_cluster, bytes_per_sector, free_clusters, clusters);
}

Handle FindFirstFileW(const wchar_t* path, void* data) {
    auto p = wide(path);
    return k32<Handle(__stdcall*)(const wchar_t*, void*), "FindFirstFileW">()(p.ptr(), data);
}

Handle FindFirstFileExW(const wchar_t* path, std::int32_t level, void* data, std::int32_t search, void* filter,
                        std::uint32_t flags) {
    auto p = wide(path);
    return k32<Handle(__stdcall*)(const wchar_t*, std::int32_t, void*, std::int32_t, void*, std::uint32_t),
               "FindFirstFileExW">()(p.ptr(), level, data, search, filter, flags);
}

std::int32_t MoveFileExW(const wchar_t* from, const wchar_t* to, std::uint32_t flags) {
    auto f = wide(from);
    auto t = wide(to);
    return k32<std::int32_t(__stdcall*)(const wchar_t*, const wchar_t*, std::uint32_t), "MoveFileExW">()(
        f.ptr(), t.ptr(), flags);
}

std::int32_t SetCurrentDirectoryA(const char* path) {
    if (auto p = narrow(path)) {
        return k32<std::int32_t(__stdcall*)(const wchar_t*), "SetCurrentDirectoryW">()(p->c_str());
    }
    return k32<std::int32_t(__stdcall*)(const char*), "SetCurrentDirectoryA">()(path);
}

// The C runtime (ucrtbase, which the title's CRT imports bind to).

File _wfopen(const wchar_t* path, const wchar_t* mode) {
    auto p = wide(path);
    return crt<File (*)(const wchar_t*, const wchar_t*), "_wfopen">()(p.ptr(), mode);
}

std::int32_t _wfopen_s(File* out, const wchar_t* path, const wchar_t* mode) {
    auto p = wide(path);
    return crt<std::int32_t (*)(File*, const wchar_t*, const wchar_t*), "_wfopen_s">()(out, p.ptr(), mode);
}

File _wfsopen(const wchar_t* path, const wchar_t* mode, std::int32_t share) {
    auto p = wide(path);
    return crt<File (*)(const wchar_t*, const wchar_t*, std::int32_t), "_wfsopen">()(p.ptr(), mode, share);
}

// Kernel reads into title memory. The destination is opened first (see the
// Rust module's comment); consumers are told once the bytes are in.
std::int32_t ReadFile(void* file, std::uint8_t* buffer, std::uint32_t len, std::uint32_t* read,
                      void* overlapped) {
    gpu::kernel_write_begins(reinterpret_cast<std::uintptr_t>(buffer), len);
    std::int32_t done;
    DWORD error;
    {
        gpu::MemoryReading held(reinterpret_cast<std::uintptr_t>(buffer), len);
        done = k32<std::int32_t(__stdcall*)(void*, std::uint8_t*, std::uint32_t, std::uint32_t*, void*),
                   "ReadFile">()(file, buffer, len, read, overlapped);
        error = GetLastError();
    }
    // An overlapped read still under way gets its bytes later; its consumers
    // are told now. Said with the count, at each power of two.
    if (done == 0 && error == ERROR_IO_PENDING) {
        static std::atomic<std::uint64_t> pending{0};
        auto n = pending.fetch_add(1, std::memory_order_relaxed) + 1;
        if (std::has_single_bit(n)) {
            log::warn(TARGET,
                      {log::field("n", n), log::field("len", len),
                       log::debug_field("buffer", std::format("{:#x}", reinterpret_cast<std::uintptr_t>(buffer)))},
                      "ReadFile: an overlapped read into title memory completes later; its consumers are told "
                      "before its bytes are in");
        }
    }
    gpu::kernel_wrote(reinterpret_cast<std::uintptr_t>(buffer), len);
    SetLastError(error);
    return done;
}

// The host CRT reads large requests straight into the caller's buffer through
// the kernel, whose write fails on a guarded block. So the bytes are read
// beside, a chunk at a time, and copied in from user mode.
std::size_t fread(std::uint8_t* buffer, std::size_t size, std::size_t count, File stream) {
    auto read = crt<std::size_t (*)(std::uint8_t*, std::size_t, std::size_t, File), "fread">();
    std::size_t total = (size != 0 && count > SIZE_MAX / size) ? SIZE_MAX : size * count;
    if (!buffer || total == 0) {
        return read(buffer, size, count, stream);
    }
    constexpr std::size_t CHUNK = std::size_t{1} << 20;
    std::vector<std::uint8_t> beside(std::min(total, CHUNK));
    std::size_t done = 0;
    while (done < total) {
        std::size_t want = std::min(total - done, CHUNK);
        std::size_t n = read(beside.data(), 1, want, stream);
        if (n > 0) {
            gpu::kernel_write_begins(reinterpret_cast<std::uintptr_t>(buffer) + done, n);
            std::memcpy(buffer + done, beside.data(), n);
            gpu::kernel_wrote(reinterpret_cast<std::uintptr_t>(buffer) + done, n);
            done += n;
        }
        if (n < want) {
            break;
        }
    }
    return done / size;
}

File fopen(const char* path, const char* mode) {
    if (auto p = narrow(path)) {
        auto m = widen(mode);
        return crt<File (*)(const wchar_t*, const wchar_t*), "_wfopen">()(p->c_str(), m.c_str());
    }
    return crt<File (*)(const char*, const char*), "fopen">()(path, mode);
}

std::int32_t fopen_s(File* out, const char* path, const char* mode) {
    if (auto p = narrow(path)) {
        auto m = widen(mode);
        return crt<std::int32_t (*)(File*, const wchar_t*, const wchar_t*), "_wfopen_s">()(out, p->c_str(),
                                                                                           m.c_str());
    }
    return crt<std::int32_t (*)(File*, const char*, const char*), "fopen_s">()(out, path, mode);
}

// `_open(path, flags[, mode])` is variadic; on x64 the optional integer
// travels in the same register either way.
std::int32_t _open(const char* path, std::int32_t flags, std::int32_t mode) {
    if (auto p = narrow(path)) {
        return crt<std::int32_t (*)(const wchar_t*, std::int32_t, std::int32_t), "_wopen">()(p->c_str(), flags,
                                                                                            mode);
    }
    return crt<std::int32_t (*)(const char*, std::int32_t, std::int32_t), "_open">()(path, flags, mode);
}

std::int32_t _wopen(const wchar_t* path, std::int32_t flags, std::int32_t mode) {
    auto p = wide(path);
    return crt<std::int32_t (*)(const wchar_t*, std::int32_t, std::int32_t), "_wopen">()(p.ptr(), flags, mode);
}

std::int32_t _wstat64(const wchar_t* path, void* stat) {
    auto p = wide(path);
    return crt<std::int32_t (*)(const wchar_t*, void*), "_wstat64">()(p.ptr(), stat);
}

std::int32_t _stat64i32(const char* path, void* stat) {
    if (auto p = narrow(path)) {
        return crt<std::int32_t (*)(const wchar_t*, void*), "_wstat64i32">()(p->c_str(), stat);
    }
    return crt<std::int32_t (*)(const char*, void*), "_stat64i32">()(path, stat);
}

std::int32_t remove(const char* path) {
    if (auto p = narrow(path)) {
        return crt<std::int32_t (*)(const wchar_t*), "_wremove">()(p->c_str());
    }
    return crt<std::int32_t (*)(const char*), "remove">()(path);
}

std::int32_t _wchmod(const wchar_t* path, std::int32_t mode) {
    auto p = wide(path);
    return crt<std::int32_t (*)(const wchar_t*, std::int32_t), "_wchmod">()(p.ptr(), mode);
}

std::int32_t _wutime64(const wchar_t* path, void* times) {
    auto p = wide(path);
    return crt<std::int32_t (*)(const wchar_t*, void*), "_wutime64">()(p.ptr(), times);
}

// The C++ library: `std::basic_filebuf::open` goes through `_Fiopen`.

constexpr std::string_view FIOPEN = "?_Fiopen@std@@YAPEAU_iobuf@@PEBDHH@Z";
constexpr std::string_view FIOPEN_WIDE = "?_Fiopen@std@@YAPEAU_iobuf@@PEB_WHH@Z";

File fiopen_wide(const wchar_t* path, std::int32_t mode, std::int32_t protection) {
    auto p = wide(path);
    return host<File (*)(const wchar_t*, std::int32_t, std::int32_t), "msvcp140.dll",
                "?_Fiopen@std@@YAPEAU_iobuf@@PEB_WHH@Z">()(p.ptr(), mode, protection);
}

File fiopen(const char* path, std::int32_t mode, std::int32_t protection) {
    if (auto p = narrow(path)) {
        return host<File (*)(const wchar_t*, std::int32_t, std::int32_t), "msvcp140.dll",
                    "?_Fiopen@std@@YAPEAU_iobuf@@PEB_WHH@Z">()(p->c_str(), mode, protection);
    }
    return host<File (*)(const char*, std::int32_t, std::int32_t), "msvcp140.dll",
                "?_Fiopen@std@@YAPEAU_iobuf@@PEBDHH@Z">()(path, mode, protection);
}

} // namespace exports

template <class F>
HleExport exp(std::string_view name, F* f) {
    return {name, reinterpret_cast<std::uintptr_t>(f)};
}

} // namespace

std::optional<char> mount(const std::filesystem::path& root) {
    auto wide = root_wide(root);
    std::lock_guard lock(g_mutex);
    for (auto& d : g_drives) {
        if (d.root == wide) {
            return static_cast<char>(d.letter);
        }
    }
    DWORD host = GetLogicalDrives();
    for (char l = 'Z'; l >= 'D'; --l) {
        bool used = (host >> (l - 'A')) & 1;
        for (auto& d : g_drives) {
            used = used || d.letter == static_cast<wchar_t>(l);
        }
        if (!used) {
            log::debug(TARGET, {log::display("drive", std::string(1, l)), log::display("root", root.string())},
                       "virtual drive: mounted");
            g_drives.push_back({static_cast<wchar_t>(l), std::move(wide)});
            return l;
        }
    }
    return std::nullopt;
}

void mount_at(char letter, const std::filesystem::path& root) {
    if (letter >= 'a' && letter <= 'z') {
        letter = static_cast<char>(letter - 'a' + 'A');
    }
    if (letter < 'A' || letter > 'Z') {
        return;
    }
    bool hides_host_drive = ((GetLogicalDrives() >> (letter - 'A')) & 1) != 0;
    log::debug(TARGET,
               {log::display("drive", std::string(1, letter)), log::display("root", root.string()),
                log::field("hides_host_drive", hides_host_drive)},
               "virtual drive: mounted");
    std::lock_guard lock(g_mutex);
    std::erase_if(g_drives, [&](const Drive& d) { return d.letter == static_cast<wchar_t>(letter); });
    g_drives.push_back({static_cast<wchar_t>(letter), root_wide(root)});
}

std::optional<std::wstring> translate(const std::wstring& path) {
    std::wstring_view rest = path;
    std::wstring_view prefix;
    if (rest.starts_with(VERBATIM)) {
        prefix = VERBATIM;
        rest.remove_prefix(VERBATIM.size());
    }
    if (rest.size() < 2 || rest[1] != L':') {
        return std::nullopt;
    }
    wchar_t letter = rest[0];
    if (!((letter >= L'a' && letter <= L'z') || (letter >= L'A' && letter <= L'Z'))) {
        return std::nullopt;
    }
    if (letter >= L'a') {
        letter = static_cast<wchar_t>(letter - L'a' + L'A');
    }
    std::wstring root;
    {
        std::lock_guard lock(g_mutex);
        auto it = std::find_if(g_drives.begin(), g_drives.end(), [&](const Drive& d) { return d.letter == letter; });
        if (it == g_drives.end()) {
            return std::nullopt;
        }
        root = it->root;
    }
    auto tail = rest.substr(2);
    if (prefix.empty() && root.size() + tail.size() >= LONG) {
        auto out = verbatim(root, tail);
        out.push_back(L'\0');
        return out;
    }
    std::wstring out(prefix);
    out += root;
    // `X:` and `X:name` are relative to the root.
    if (tail.empty() || !is_sep(tail[0])) {
        out.push_back(L'\\');
    }
    bool is_verbatim = !prefix.empty();
    for (wchar_t c : tail) {
        out.push_back(is_verbatim && c == L'/' ? L'\\' : c);
    }
    out.push_back(L'\0');
    return out;
}

HleModule module() {
    using namespace exports;
    HleModule m;
    m.name = "files";
    m.dlls = {"kernel32.dll",
              "kernelbase.dll",
              "api-ms-win-core-file-*",
              "api-ms-win-core-processenvironment-*",
              "ucrtbase.dll",
              "api-ms-win-crt-stdio-*",
              "api-ms-win-crt-filesystem-*",
              "api-ms-win-crt-time-*",
              "msvcp140.dll"};
    m.exports = {
        exp("ReadFile", &exports::ReadFile),
        exp("fread", &exports::fread),
        exp("CreateFileW", &exports::CreateFileW),
        exp("CreateFileA", &exports::CreateFileA),
        exp("CreateFile2", &exports::CreateFile2),
        exp("DeleteFileA", &exports::DeleteFileA),
        exp("DeleteFileW", &exports::DeleteFileW),
        exp("RemoveDirectoryW", &exports::RemoveDirectoryW),
        exp("SetFileAttributesW", &exports::SetFileAttributesW),
        exp("GetFileAttributesA", &exports::GetFileAttributesA),
        exp("CreateDirectoryW", &exports::CreateDirectoryW),
        exp("GetFileAttributesW", &exports::GetFileAttributesW),
        exp("GetFileAttributesExW", &exports::GetFileAttributesExW),
        exp("GetDiskFreeSpaceExW", &exports::GetDiskFreeSpaceExW),
        exp("GetDiskFreeSpaceW", &exports::GetDiskFreeSpaceW),
        exp("FindFirstFileW", &exports::FindFirstFileW),
        exp("FindFirstFileExW", &exports::FindFirstFileExW),
        exp("MoveFileExW", &exports::MoveFileExW),
        exp("SetCurrentDirectoryA", &exports::SetCurrentDirectoryA),
        exp("_wfopen", &exports::_wfopen),
        exp("_wfopen_s", &exports::_wfopen_s),
        exp("_wfsopen", &exports::_wfsopen),
        exp("fopen", &exports::fopen),
        exp("fopen_s", &exports::fopen_s),
        exp("_open", &exports::_open),
        exp("_wopen", &exports::_wopen),
        exp("_wstat64", &exports::_wstat64),
        exp("_stat64i32", &exports::_stat64i32),
        exp("remove", &exports::remove),
        exp("_wchmod", &exports::_wchmod),
        exp("_wutime64", &exports::_wutime64),
        {FIOPEN, reinterpret_cast<std::uintptr_t>(&exports::fiopen)},
        {FIOPEN_WIDE, reinterpret_cast<std::uintptr_t>(&exports::fiopen_wide)},
    };
    return m;
}

} // namespace larp::hle::files
