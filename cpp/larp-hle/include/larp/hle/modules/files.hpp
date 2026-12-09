// Virtual drives over host folders: on the console, title storage is a drive
// of its own, and titles build paths on that assumption. Every title import
// that takes a path is bound here (see files.cpp).
#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "larp/hle/hle.hpp"

namespace larp::hle::files {

// Gives the host folder `root` a drive letter (the same one if it already has
// one): the highest letter neither the host nor another mount uses.
std::optional<char> mount(const std::filesystem::path& root);

// Gives the host folder `root` a drive letter the console fixes. A host drive
// of that letter is hidden from the title.
void mount_at(char letter, const std::filesystem::path& root);

// The host path, NUL-terminated, for `path` (without its NUL) if it is on a
// virtual drive.
std::optional<std::wstring> translate(const std::wstring& path);

HleModule module();

} // namespace larp::hle::files
