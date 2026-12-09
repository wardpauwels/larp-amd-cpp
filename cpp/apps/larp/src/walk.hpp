#pragma once

#include <filesystem>

#include "out.hpp"

namespace larp::app {

// Like WalkDir's defaults: follow a root symlink to a directory, skip
// symlinks below it, and ignore entries that cannot be read.
template <class Visit>
void walk_files(const path& root, const Visit& visit) {
    std::error_code ec;
    auto status = std::filesystem::status(root, ec);
    if (std::filesystem::is_regular_file(status)) {
        if (std::filesystem::is_regular_file(std::filesystem::symlink_status(root, ec))) {
            visit(root);
        }
        return;
    }
    if (!std::filesystem::is_directory(status)) {
        return;
    }

    struct Directory {
        path name;
        std::filesystem::directory_iterator iterator;
    };
    const std::filesystem::directory_iterator end;
    std::vector<Directory> stack;
    stack.push_back({root, std::filesystem::directory_iterator(root, ec)});
    while (!stack.empty()) {
        auto& current = stack.back();
        if (current.iterator == end) {
            stack.pop_back();
            continue;
        }
        const auto entry = *current.iterator;
        auto name = join(current.name, entry.path().filename().native());
        current.iterator.increment(ec);
        auto type = entry.symlink_status(ec);
        if (std::filesystem::is_regular_file(type)) {
            visit(name);
        } else if (std::filesystem::is_directory(type)) {
            auto sub = std::filesystem::directory_iterator(name, ec);
            stack.push_back({std::move(name), std::move(sub)});
        }
    }
}

} // namespace larp::app
