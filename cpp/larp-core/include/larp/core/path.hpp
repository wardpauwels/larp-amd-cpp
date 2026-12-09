// Rust's `std::path` on Windows, for paths held as `std::filesystem::path`:
// the parts it sees in a path (prefix, root, `.`, `..`, names), joining,
// parents, `starts_with`, and the file-system calls larp makes on paths,
// each answering as the Rust standard library does. Not in the Rust crate;
// `std::filesystem` splits and joins paths by other rules, and every crate
// of the port that prints or compares paths needs Rust's.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace larp::core::path {

using std::filesystem::path;

enum class PrefixKind : std::uint8_t {
    Verbatim,     // \\?\name
    VerbatimUNC,  // \\?\UNC\server\share
    VerbatimDisk, // \\?\C:
    DeviceNS,     // \\.\name
    UNC,          // \\server\share
    Disk,         // C:
};

struct Prefix {
    PrefixKind kind;
    std::wstring_view first;  // the name, or server
    std::wstring_view second; // the share
    wchar_t drive = 0;        // upper case

    std::size_t len() const;
    bool is_verbatim() const;
    bool has_implicit_root() const;
    bool is_drive() const;
    friend bool operator==(const Prefix& a, const Prefix& b);
};

std::optional<Prefix> parse_prefix(std::wstring_view p);

enum class Kind : std::uint8_t { Prefix, RootDir, CurDir, ParentDir, Normal };

struct Component {
    Kind kind;
    std::wstring_view text; // the prefix as written, or the name
    Prefix prefix{};

    // `Component::as_os_str`.
    std::wstring_view as_os_str() const;
    friend bool operator==(const Component& a, const Component& b);
};

// `Path::components`, collected.
std::vector<Component> components(std::wstring_view p);

bool has_root(std::wstring_view p);
bool is_absolute(std::wstring_view p);
// `Path::parent` and `file_name`: views into `p`.
std::optional<std::wstring_view> parent(std::wstring_view p);
std::optional<std::wstring_view> file_name(std::wstring_view p);
bool starts_with(std::wstring_view p, std::wstring_view base);
// `PathBuf::push` and `pop`.
void push(std::wstring& buf, std::wstring_view p);
bool pop(std::wstring& buf);
// `Path::join`.
path join(const path& base, std::wstring_view p);
path join(const path& base, std::string_view p);

// `Path::display`: UTF-8, an unpaired surrogate as U+FFFD.
std::string display(const path& p);

// The file system, as Rust's `std::fs` calls it. Errors are Windows error
// codes.
std::expected<path, std::uint32_t> canonicalize(const path& p);
std::expected<path, std::uint32_t> current_dir();
bool is_file(const path& p);
bool is_dir(const path& p);
// `fs::create_dir_all`: 0, a Windows error code, or `TREE_ERROR` for
// "failed to create whole tree".
inline constexpr std::uint32_t TREE_ERROR = 0xFFFFFFFF;
std::uint32_t create_dir_all(const path& p);
// `Write::write_all` when a write wrote nothing: "failed to write whole
// buffer".
inline constexpr std::uint32_t WRITE_ZERO = 0xFFFFFFFE;
// How Rust shows an error code from these: `rust::os_error`, or the message
// for `TREE_ERROR` and `WRITE_ZERO`.
std::string io_error(std::uint32_t code);

// A file open for writing, closed when destroyed.
class File {
public:
    // `OpenOptions::new().write(true).create_new(true).open(p)`.
    static std::expected<File, std::uint32_t> create_new(const path& p);

    File(File&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }
    File& operator=(File&&) = delete;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { close(); }

    // `Write::write_all`: 0, a Windows error code, or `WRITE_ZERO`.
    std::uint32_t write_all(const void* data, std::size_t size);
    void close();

private:
    explicit File(void* handle) : handle_(handle) {}
    void* handle_;
};

// `fs::rename`: MoveFileExW replacing the target, and on "access denied" a
// POSIX rename by handle, as Rust does. 0 or a Windows error code.
std::uint32_t rename(const path& from, const path& to);
// `fs::remove_file`: DeleteFileW, and on "access denied" a POSIX delete by
// handle that ignores the read-only attribute. 0 or a Windows error code.
std::uint32_t remove_file(const path& p);

} // namespace larp::core::path
