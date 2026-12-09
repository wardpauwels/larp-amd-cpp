#include "larp/core/policy.hpp"

#include <vector>

#include "larp/core/path.hpp"

namespace larp::core::policy {

namespace {

namespace fs = std::filesystem;

// The source tree this was built from: this file is cpp/larp-core/src/.
fs::path compiled_workspace_root() {
    std::wstring dir(*path::parent(fs::path(__FILE__).native()));
    return path::join(path::join(path::join(fs::path(dir), L".."), L".."), L"..");
}

fs::path normalize(const fs::path& p) {
    std::wstring out;
    for (const path::Component& c : path::components(p.native())) {
        if (c.kind == path::Kind::CurDir) {
            continue;
        }
        if (c.kind == path::Kind::ParentDir) {
            path::pop(out);
            continue;
        }
        path::push(out, std::wstring(c.as_os_str()));
    }
    return fs::path(std::move(out));
}

// The absolute path with every part that exists resolved, so `..` and links
// cannot hide where it really is.
std::expected<fs::path, PolicyError> resolve(const fs::path& p) {
    fs::path absolute;
    if (path::is_absolute(p.native())) {
        absolute = p;
    } else {
        auto cwd = path::current_dir();
        if (!cwd) {
            return std::unexpected(PolicyError{PolicyError::Kind::Io, p, {}, cwd.error()});
        }
        absolute = path::join(*cwd, std::wstring_view(p.native()));
    }

    std::wstring_view existing = absolute.native();
    std::vector<std::wstring> rest;
    for (;;) {
        auto canon = path::canonicalize(fs::path(existing));
        if (canon) {
            std::wstring out = canon->native();
            for (auto it = rest.rbegin(); it != rest.rend(); ++it) {
                path::push(out, *it);
            }
            return normalize(fs::path(std::move(out)));
        }
        auto up = path::parent(existing);
        auto name = path::file_name(existing);
        if (!up || !name) {
            return std::unexpected(PolicyError{PolicyError::Kind::Io, p, {}, canon.error()});
        }
        rest.emplace_back(*name);
        existing = *up;
    }
}

} // namespace

std::string PolicyError::message() const {
    if (kind == Kind::InsideRepo) {
        return "refusing to use " + path::display(path) +
               " for game-derived data: it is inside the larp source tree (" + path::display(root) +
               "). Keep game files, caches and outputs outside the repository";
    }
    return "cannot resolve " + path::display(path) + ": " + path::io_error(code);
}

Error PolicyError::to_error() const {
    Error e(message());
    if (kind == Kind::Io) {
        e.chain.push_back(path::io_error(code));
    }
    return e;
}

std::expected<void, PolicyError> ensure_outside_repo(const std::filesystem::path& p) {
    auto resolved = resolve(p);
    if (!resolved) {
        return std::unexpected(resolved.error());
    }

    if (auto root = path::canonicalize(compiled_workspace_root());
        root && path::is_file(path::join(*root, ROOT_MARKER)) && path::starts_with(resolved->native(), root->native())) {
        return std::unexpected(PolicyError{PolicyError::Kind::InsideRepo, p, *root});
    }

    std::optional<std::wstring_view> ancestor = std::wstring_view(resolved->native());
    for (; ancestor; ancestor = path::parent(*ancestor)) {
        fs::path dir{std::wstring(*ancestor)};
        if (path::is_file(path::join(dir, ROOT_MARKER))) {
            return std::unexpected(PolicyError{PolicyError::Kind::InsideRepo, p, dir});
        }
    }
    return {};
}

} // namespace larp::core::policy
