// A port of the Windows half of Rust's library/std/src/path.rs (prefix
// parsing, `Components` both ways, `push`) and of the std::fs calls larp
// makes, so paths split, join and print as they did in Rust.
#include "larp/core/path.hpp"

#include "larp/core/rust.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::core::path {

namespace {

bool is_sep(wchar_t c) {
    return c == L'\\' || c == L'/';
}

bool is_verbatim_sep(wchar_t c) {
    return c == L'\\';
}

std::wstring_view as_view(const path& p) {
    return p.native();
}

std::pair<std::wstring_view, std::wstring_view> next_prefix_component(std::wstring_view p, bool verbatim) {
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (verbatim ? is_verbatim_sep(p[i]) : is_sep(p[i])) {
            return {p.substr(0, i), p.substr(i + 1)};
        }
    }
    return {p, {}};
}

std::optional<wchar_t> parse_drive(std::wstring_view p) {
    if (p.size() >= 2 && p[1] == L':' && p[0] < 0x80 && std::isalpha(static_cast<unsigned char>(p[0]))) {
        wchar_t d = p[0];
        return d >= L'a' && d <= L'z' ? static_cast<wchar_t>(d - 32) : d;
    }
    return std::nullopt;
}

std::optional<wchar_t> parse_drive_exact(std::wstring_view p) {
    if (p.size() <= 2 || is_verbatim_sep(p[2])) {
        return parse_drive(p);
    }
    return std::nullopt;
}

enum class State : std::uint8_t { Prefix = 0, StartDir = 1, Body = 2, Done = 3 };

// Rust's `Components`, iterable from both ends.
struct Components {
    std::wstring_view path;
    std::optional<Prefix> prefix;
    bool has_physical_root;
    State front = State::Prefix;
    State back = State::Body;

    explicit Components(std::wstring_view p) : path(p), prefix(parse_prefix(p)) {
        std::wstring_view rest = prefix ? p.substr(prefix->len()) : p;
        has_physical_root = !rest.empty() && is_sep(rest[0]);
    }

    std::size_t prefix_len() const { return prefix ? prefix->len() : 0; }
    bool prefix_verbatim() const { return prefix && prefix->is_verbatim(); }
    std::size_t prefix_remaining() const { return front == State::Prefix ? prefix_len() : 0; }

    bool sep(wchar_t c) const { return prefix_verbatim() ? is_verbatim_sep(c) : is_sep(c); }

    bool has_root() const { return has_physical_root || (prefix && prefix->has_implicit_root()); }

    bool include_cur_dir() const {
        if (has_root()) {
            return false;
        }
        std::wstring_view rest = path.substr(prefix_remaining());
        if (rest.empty() || rest[0] != L'.') {
            return false;
        }
        return rest.size() == 1 || sep(rest[1]);
    }

    std::size_t len_before_body() const {
        std::size_t root = front <= State::StartDir && has_physical_root ? 1 : 0;
        std::size_t cur_dir = front <= State::StartDir && include_cur_dir() ? 1 : 0;
        return prefix_remaining() + root + cur_dir;
    }

    bool finished() const { return front == State::Done || back == State::Done || front > back; }

    std::optional<Component> single(std::wstring_view comp) const {
        if (comp == L".") {
            if (prefix_verbatim()) {
                return Component{Kind::CurDir, comp};
            }
            return std::nullopt;
        }
        if (comp == L"..") {
            return Component{Kind::ParentDir, comp};
        }
        if (comp.empty()) {
            return std::nullopt;
        }
        return Component{Kind::Normal, comp};
    }

    std::pair<std::size_t, std::optional<Component>> next_component() const {
        for (std::size_t i = 0; i < path.size(); ++i) {
            if (sep(path[i])) {
                return {i + 1, single(path.substr(0, i))};
            }
        }
        return {path.size(), single(path)};
    }

    std::pair<std::size_t, std::optional<Component>> next_component_back() const {
        std::size_t start = len_before_body();
        std::wstring_view body = path.substr(start);
        for (std::size_t i = body.size(); i-- > 0;) {
            if (sep(body[i])) {
                std::wstring_view comp = body.substr(i + 1);
                return {comp.size() + 1, single(comp)};
            }
        }
        return {body.size(), single(body)};
    }

    void trim_left() {
        while (!path.empty()) {
            auto [size, comp] = next_component();
            if (comp) {
                return;
            }
            path = path.substr(size);
        }
    }

    void trim_right() {
        while (path.size() > len_before_body()) {
            auto [size, comp] = next_component_back();
            if (comp) {
                return;
            }
            path = path.substr(0, path.size() - size);
        }
    }

    std::wstring_view as_path() const {
        Components c = *this;
        if (c.front == State::Body) {
            c.trim_left();
        }
        if (c.back == State::Body) {
            c.trim_right();
        }
        return c.path;
    }

    std::optional<Component> next() {
        while (!finished()) {
            switch (front) {
            case State::Prefix:
                front = State::StartDir;
                if (prefix_len() > 0) {
                    Component c{Kind::Prefix, path.substr(0, prefix_len()), *prefix};
                    path = path.substr(prefix_len());
                    return c;
                }
                break;
            case State::StartDir:
                front = State::Body;
                if (has_physical_root) {
                    path = path.substr(1);
                    return Component{Kind::RootDir, {}};
                } else if (prefix) {
                    if (prefix->has_implicit_root() && !prefix->is_verbatim()) {
                        return Component{Kind::RootDir, {}};
                    }
                } else if (include_cur_dir()) {
                    path = path.substr(1);
                    return Component{Kind::CurDir, L"."};
                }
                break;
            case State::Body:
                if (!path.empty()) {
                    auto [size, comp] = next_component();
                    path = path.substr(size);
                    if (comp) {
                        return comp;
                    }
                } else {
                    front = State::Done;
                }
                break;
            case State::Done:
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    std::optional<Component> next_back() {
        while (!finished()) {
            switch (back) {
            case State::Body:
                if (path.size() > len_before_body()) {
                    auto [size, comp] = next_component_back();
                    path = path.substr(0, path.size() - size);
                    if (comp) {
                        return comp;
                    }
                } else {
                    back = State::StartDir;
                }
                break;
            case State::StartDir:
                back = State::Prefix;
                if (has_physical_root) {
                    path = path.substr(0, path.size() - 1);
                    return Component{Kind::RootDir, {}};
                } else if (prefix) {
                    if (prefix->has_implicit_root() && !prefix->is_verbatim()) {
                        return Component{Kind::RootDir, {}};
                    }
                } else if (include_cur_dir()) {
                    path = path.substr(0, path.size() - 1);
                    return Component{Kind::CurDir, L"."};
                }
                break;
            case State::Prefix:
                back = State::Done;
                if (prefix_len() > 0) {
                    return Component{Kind::Prefix, path, *prefix};
                }
                return std::nullopt;
            case State::Done:
                return std::nullopt;
            }
        }
        return std::nullopt;
    }
};

// Rust's `fill_utf16_buf`: calls `f(buffer, size)` until the answer fits.
template <class F>
std::expected<std::wstring, std::uint32_t> fill_utf16_buf(F f) {
    std::wstring buf(512, L'\0');
    for (;;) {
        SetLastError(0);
        DWORD k = f(buf.data(), static_cast<DWORD>(buf.size()));
        if (k == 0 && GetLastError() != 0) {
            return std::unexpected(GetLastError());
        }
        if (k == buf.size() && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
            buf.resize(buf.size() * 2);
        } else if (k > buf.size()) {
            buf.resize(k);
        } else {
            buf.resize(k);
            return buf;
        }
    }
}

// Rust's `maybe_verbatim`: a path for the wide Windows calls, made verbatim
// (\\?\) when it is long or not already absolute.
std::expected<std::wstring, std::uint32_t> maybe_verbatim(const path& p) {
    std::wstring s = p.native();
    constexpr std::size_t LEGACY_MAX_PATH = 248;
    auto starts = [&](std::wstring_view pre) { return std::wstring_view(s).starts_with(pre); };
    if (starts(L"\\\\?\\") || starts(L"\\??\\") || s.empty()) {
        return s;
    }
    // Rust counts the terminating NUL in the length.
    if (s.size() + 1 < LEGACY_MAX_PATH) {
        if (s.size() >= 2 && s[1] == L':' && !is_sep(s[0]) && (s.size() == 2 || is_sep(s[2]))) {
            return s;
        }
        if (s.size() >= 2 && is_sep(s[0]) && is_sep(s[1])) {
            return s;
        }
    }
    auto full = fill_utf16_buf([&](wchar_t* buf, DWORD size) { return GetFullPathNameW(s.c_str(), size, buf, nullptr); });
    if (!full) {
        return std::unexpected(full.error());
    }
    std::wstring_view a = *full;
    std::wstring out;
    if (a.size() >= 3 && a[1] == L':' && a[2] == L'\\') {
        out = L"\\\\?\\";
    } else if (a.starts_with(L"\\\\.\\") || a.starts_with(L"\\\\?\\")) {
    } else if (a.starts_with(L"\\\\")) {
        a.remove_prefix(2);
        out = L"\\\\?\\UNC\\";
    }
    out += a;
    return out;
}

// Rust's `File::open` with no access and backup semantics, as metadata and
// canonicalize use it.
std::expected<HANDLE, std::uint32_t> open_any(const path& p) {
    auto wide = maybe_verbatim(p);
    if (!wide) {
        return std::unexpected(wide.error());
    }
    HANDLE h = CreateFileW(wide->c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return std::unexpected(GetLastError());
    }
    return h;
}

// The attributes `fs::metadata` reads (following links), if it can.
std::optional<DWORD> attributes(const path& p) {
    auto h = open_any(p);
    if (h) {
        BY_HANDLE_FILE_INFORMATION info;
        bool ok = GetFileInformationByHandle(*h, &info);
        CloseHandle(*h);
        if (!ok) {
            return std::nullopt;
        }
        return info.dwFileAttributes;
    }
    if (h.error() == ERROR_SHARING_VIOLATION || h.error() == ERROR_ACCESS_DENIED) {
        auto wide = maybe_verbatim(p);
        WIN32_FILE_ATTRIBUTE_DATA data;
        if (wide && GetFileAttributesExW(wide->c_str(), GetFileExInfoStandard, &data)) {
            return data.dwFileAttributes;
        }
    }
    return std::nullopt;
}

bool not_found(std::uint32_t e) {
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_INVALID_DRIVE ||
           e == ERROR_BAD_NETPATH || e == ERROR_BAD_NET_NAME;
}

std::uint32_t mkdir(const path& p) {
    auto wide = maybe_verbatim(p);
    if (!wide) {
        return wide.error();
    }
    return CreateDirectoryW(wide->c_str(), nullptr) ? 0 : GetLastError();
}

} // namespace

std::size_t Prefix::len() const {
    switch (kind) {
    case PrefixKind::Verbatim: return 4 + first.size();
    case PrefixKind::VerbatimUNC: return 8 + first.size() + (second.empty() ? 0 : 1 + second.size());
    case PrefixKind::VerbatimDisk: return 6;
    case PrefixKind::UNC: return 2 + first.size() + (second.empty() ? 0 : 1 + second.size());
    case PrefixKind::DeviceNS: return 4 + first.size();
    case PrefixKind::Disk: return 2;
    }
    return 0;
}

bool Prefix::is_verbatim() const {
    return kind == PrefixKind::Verbatim || kind == PrefixKind::VerbatimUNC || kind == PrefixKind::VerbatimDisk;
}

bool Prefix::has_implicit_root() const {
    return kind != PrefixKind::Disk;
}

bool Prefix::is_drive() const {
    return kind == PrefixKind::Disk;
}

bool operator==(const Prefix& a, const Prefix& b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case PrefixKind::VerbatimDisk:
    case PrefixKind::Disk: return a.drive == b.drive;
    case PrefixKind::Verbatim:
    case PrefixKind::DeviceNS: return a.first == b.first;
    case PrefixKind::VerbatimUNC:
    case PrefixKind::UNC: return a.first == b.first && a.second == b.second;
    }
    return false;
}

std::optional<Prefix> parse_prefix(std::wstring_view p) {
    // Rust matches the first eight units with '/' read as '\'.
    std::wstring head(p.substr(0, 8));
    for (auto& c : head) {
        if (c == L'/') {
            c = L'\\';
        }
    }
    std::size_t index = 0;
    auto strip = [&](std::wstring_view pre) {
        if (std::wstring_view(head).substr(index).starts_with(pre)) {
            index += pre.size();
            return true;
        }
        return false;
    };
    if (strip(L"\\\\")) {
        std::size_t at = index;
        if (strip(L"?\\") && p.substr(0, index).find(L'/') == std::wstring_view::npos) {
            if (strip(L"UNC\\")) {
                auto [server, rest] = next_prefix_component(p.substr(index), true);
                auto [share, _] = next_prefix_component(rest, true);
                return Prefix{PrefixKind::VerbatimUNC, server, share};
            }
            std::wstring_view rest = p.substr(index);
            if (auto drive = parse_drive_exact(rest)) {
                return Prefix{PrefixKind::VerbatimDisk, {}, {}, *drive};
            }
            auto [name, _] = next_prefix_component(rest, true);
            return Prefix{PrefixKind::Verbatim, name};
        }
        index = at;
        if (strip(L".\\")) {
            auto [name, _] = next_prefix_component(p.substr(index), false);
            return Prefix{PrefixKind::DeviceNS, name};
        }
        auto [server, rest] = next_prefix_component(p.substr(index), false);
        auto [share, _] = next_prefix_component(rest, false);
        if (!server.empty() && !share.empty()) {
            return Prefix{PrefixKind::UNC, server, share};
        }
        return std::nullopt;
    }
    if (auto drive = parse_drive(p)) {
        return Prefix{PrefixKind::Disk, {}, {}, *drive};
    }
    return std::nullopt;
}

std::wstring_view Component::as_os_str() const {
    switch (kind) {
    case Kind::Prefix: return text;
    case Kind::RootDir: return L"\\";
    case Kind::CurDir: return L".";
    case Kind::ParentDir: return L"..";
    case Kind::Normal: return text;
    }
    return {};
}

bool operator==(const Component& a, const Component& b) {
    if (a.kind != b.kind) {
        return false;
    }
    if (a.kind == Kind::Prefix) {
        return a.prefix == b.prefix;
    }
    return a.kind != Kind::Normal || a.text == b.text;
}

std::vector<Component> components(std::wstring_view p) {
    std::vector<Component> out;
    Components c(p);
    while (auto comp = c.next()) {
        out.push_back(*comp);
    }
    return out;
}

bool has_root(std::wstring_view p) {
    return Components(p).has_root();
}

bool is_absolute(std::wstring_view p) {
    return has_root(p) && parse_prefix(p).has_value();
}

std::optional<std::wstring_view> parent(std::wstring_view p) {
    Components c(p);
    auto comp = c.next_back();
    if (comp && (comp->kind == Kind::Normal || comp->kind == Kind::CurDir || comp->kind == Kind::ParentDir)) {
        return c.as_path();
    }
    return std::nullopt;
}

std::optional<std::wstring_view> file_name(std::wstring_view p) {
    auto comp = Components(p).next_back();
    if (comp && comp->kind == Kind::Normal) {
        return comp->text;
    }
    return std::nullopt;
}

bool starts_with(std::wstring_view p, std::wstring_view base) {
    Components a(p);
    Components b(base);
    for (;;) {
        auto y = b.next();
        if (!y) {
            return true;
        }
        auto x = a.next();
        if (!x || !(*x == *y)) {
            return false;
        }
    }
}

void push(std::wstring& buf, std::wstring_view p) {
    bool need_sep = !buf.empty() && !is_sep(buf.back());
    Components comps(buf);
    if (comps.prefix_len() > 0 && comps.prefix_len() == buf.size() && comps.prefix->is_drive()) {
        need_sep = false;
    }
    if (is_absolute(p) || parse_prefix(p).has_value()) {
        buf.clear();
    } else if (comps.prefix_verbatim() && !p.empty()) {
        // A verbatim path takes no `.` or `..`: they are applied here.
        std::vector<Component> parts = components(buf);
        for (const Component& c : components(p)) {
            switch (c.kind) {
            case Kind::RootDir:
                parts.resize(std::min<std::size_t>(parts.size(), 1));
                parts.push_back(c);
                break;
            case Kind::CurDir: break;
            case Kind::ParentDir:
                if (!parts.empty() && parts.back().kind == Kind::Normal) {
                    parts.pop_back();
                }
                break;
            default: parts.push_back(c); break;
            }
        }
        std::wstring res;
        bool sep_next = false;
        for (const Component& c : parts) {
            if (sep_next && c.kind != Kind::RootDir) {
                res += L'\\';
            }
            res += c.as_os_str();
            if (c.kind == Kind::RootDir) {
                sep_next = false;
            } else if (c.kind == Kind::Prefix) {
                sep_next = !c.prefix.is_drive() && c.prefix.len() > 0;
            } else {
                sep_next = true;
            }
        }
        // `parts` points into `buf` and `p`; build before replacing.
        buf = std::move(res);
        return;
    } else if (has_root(p)) {
        std::size_t keep = Components(buf).prefix_remaining();
        buf.resize(keep);
    } else if (need_sep) {
        buf += L'\\';
    }
    buf += p;
}

bool pop(std::wstring& buf) {
    auto p = parent(buf);
    if (!p) {
        return false;
    }
    buf.resize(p->size());
    return true;
}

path join(const path& base, std::wstring_view p) {
    std::wstring buf = base.native();
    // `p` may view into `base`'s storage; take a copy.
    push(buf, std::wstring(p));
    return path(std::move(buf));
}

path join(const path& base, std::string_view p) {
    return join(base, rust::to_utf16(p));
}

std::string display(const path& p) {
    return rust::from_utf16_lossy(as_view(p));
}

std::expected<path, std::uint32_t> canonicalize(const path& p) {
    auto h = open_any(p);
    if (!h) {
        return std::unexpected(h.error());
    }
    auto name = fill_utf16_buf(
        [&](wchar_t* buf, DWORD size) { return GetFinalPathNameByHandleW(*h, buf, size, VOLUME_NAME_DOS); });
    CloseHandle(*h);
    if (!name) {
        return std::unexpected(name.error());
    }
    return path(std::move(*name));
}

std::expected<path, std::uint32_t> current_dir() {
    auto dir = fill_utf16_buf([](wchar_t* buf, DWORD size) { return GetCurrentDirectoryW(size, buf); });
    if (!dir) {
        return std::unexpected(dir.error());
    }
    return path(std::move(*dir));
}

bool is_file(const path& p) {
    auto a = attributes(p);
    return a && !(*a & FILE_ATTRIBUTE_DIRECTORY);
}

bool is_dir(const path& p) {
    auto a = attributes(p);
    return a && (*a & FILE_ATTRIBUTE_DIRECTORY);
}

std::uint32_t create_dir_all(const path& p) {
    if (components(as_view(p)).empty()) {
        return 0;
    }
    std::uint32_t e = mkdir(p);
    if (e == 0) {
        return 0;
    }
    if (!not_found(e)) {
        return is_dir(p) ? 0 : e;
    }
    auto up = parent(as_view(p));
    if (!up) {
        return TREE_ERROR;
    }
    if (std::uint32_t pe = create_dir_all(path(std::wstring(*up)))) {
        return pe;
    }
    e = mkdir(p);
    if (e == 0 || is_dir(p)) {
        return 0;
    }
    return e;
}

std::string io_error(std::uint32_t code) {
    if (code == TREE_ERROR) {
        return "failed to create whole tree";
    }
    if (code == WRITE_ZERO) {
        return "failed to write whole buffer";
    }
    return rust::os_error(code);
}

namespace {

constexpr DWORD SHARE_ALL = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
// From the Windows 10 SDK headers, spelled out so that no particular
// _WIN32_WINNT is needed.
constexpr int FILE_RENAME_INFO_EX_CLASS = 22;      // FileRenameInfoEx
constexpr int FILE_DISPOSITION_INFO_EX_CLASS = 21; // FileDispositionInfoEx
constexpr DWORD RENAME_REPLACE_IF_EXISTS = 0x1;
constexpr DWORD RENAME_POSIX_SEMANTICS = 0x2;
constexpr DWORD DISPOSITION_DELETE = 0x1;
constexpr DWORD DISPOSITION_POSIX_SEMANTICS = 0x2;
constexpr DWORD DISPOSITION_IGNORE_READONLY = 0x10;

// FILE_RENAME_INFO with Flags: the name starts at byte 20.
struct RenameInfo {
    DWORD flags;
    HANDLE root;
    DWORD length;
    WCHAR name[1];
};
static_assert(offsetof(RenameInfo, name) == 20);

} // namespace

std::expected<File, std::uint32_t> File::create_new(const path& p) {
    auto wide = maybe_verbatim(p);
    if (!wide) {
        return std::unexpected(wide.error());
    }
    // Rust: GENERIC_WRITE, every share mode, CREATE_NEW, and for create_new
    // FILE_FLAG_OPEN_REPARSE_POINT (a link at the path is not followed).
    HANDLE h = CreateFileW(wide->c_str(), GENERIC_WRITE, SHARE_ALL, nullptr, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return std::unexpected(GetLastError());
    }
    return File(h);
}

std::uint32_t File::write_all(const void* data, std::size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size > 0) {
        DWORD done = 0;
        DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size, 0xFFFFFFFF));
        if (!WriteFile(handle_, p, chunk, &done, nullptr)) {
            DWORD e = GetLastError();
            // Rust's Interrupted retry does not apply on Windows; a broken
            // pipe on a file does not happen.
            return e;
        }
        if (done == 0) {
            return WRITE_ZERO;
        }
        p += done;
        size -= done;
    }
    return 0;
}

void File::close() {
    if (handle_) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
}

std::uint32_t rename(const path& from, const path& to) {
    auto old_wide = maybe_verbatim(from);
    if (!old_wide) {
        return old_wide.error();
    }
    auto new_wide = maybe_verbatim(to);
    if (!new_wide) {
        return new_wide.error();
    }
    if (MoveFileExW(old_wide->c_str(), new_wide->c_str(), MOVEFILE_REPLACE_EXISTING)) {
        return 0;
    }
    DWORD err = GetLastError();
    if (err != ERROR_ACCESS_DENIED) {
        return err;
    }
    // Moved again ignoring the read-only attribute: by handle, POSIX style.
    HANDLE f = CreateFileW(old_wide->c_str(), DELETE, SHARE_ALL, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return err;
    }
    std::size_t name_bytes = new_wide->size() * 2;
    if (name_bytes > 0xFFFFFFFF) {
        CloseHandle(f);
        return err;
    }
    std::size_t size = offsetof(RenameInfo, name) + name_bytes + 2;
    std::vector<std::uint64_t> storage((size + 7) / 8);
    auto* info = reinterpret_cast<RenameInfo*>(storage.data());
    info->flags = RENAME_REPLACE_IF_EXISTS | RENAME_POSIX_SEMANTICS;
    info->root = nullptr;
    info->length = static_cast<DWORD>(name_bytes);
    std::memcpy(info->name, new_wide->c_str(), name_bytes + 2);
    BOOL ok = SetFileInformationByHandle(f, static_cast<FILE_INFO_BY_HANDLE_CLASS>(FILE_RENAME_INFO_EX_CLASS), info,
                                         static_cast<DWORD>(size));
    DWORD after = ok ? 0 : GetLastError();
    CloseHandle(f);
    if (ok) {
        return 0;
    }
    return after == ERROR_DIR_NOT_EMPTY ? ERROR_DIR_NOT_EMPTY : err;
}

std::uint32_t remove_file(const path& p) {
    auto wide = maybe_verbatim(p);
    if (!wide) {
        return wide.error();
    }
    if (DeleteFileW(wide->c_str())) {
        return 0;
    }
    DWORD err = GetLastError();
    if (err == ERROR_ACCESS_DENIED) {
        HANDLE f = CreateFileW(wide->c_str(), DELETE, SHARE_ALL, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                               nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD flags = DISPOSITION_DELETE | DISPOSITION_POSIX_SEMANTICS | DISPOSITION_IGNORE_READONLY;
            BOOL ok = SetFileInformationByHandle(
                f, static_cast<FILE_INFO_BY_HANDLE_CLASS>(FILE_DISPOSITION_INFO_EX_CLASS), &flags, sizeof flags);
            CloseHandle(f);
            if (ok) {
                return 0;
            }
        }
    }
    return err;
}

} // namespace larp::core::path
