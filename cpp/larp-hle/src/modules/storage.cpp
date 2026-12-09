#include "larp/hle/modules/storage.hpp"

#include <format>

#include "larp/hle/modules/files.hpp"
#include "larp/hle/modules/xasync.hpp"
#include "larp/hle/runtime.hpp"

namespace larp::hle::storage {

using namespace xgameruntime;

const Guid PROVIDER = {0xf4faf4d4, 0x2d04, 0x4fce, {0xb3, 0xe0, 0x47, 0x4a, 0x71, 0x3a, 0x3e, 0x84}};
const Guid IID = {0xd29411df, 0x0794, 0x4553, {0x8b, 0x27, 0x95, 0xfc, 0x02, 0xd0, 0xf7, 0x5d}};
const Guid IID_2026 = {0x41a4e10c, 0x5a7e, 0x41d9, {0x8c, 0x37, 0x37, 0xbd, 0xe6, 0x2a, 0x07, 0xd6}};

namespace {

using This = const Object*;

// The path titles get: the root of a virtual drive over the folder. None (the
// path calls fail) before the title is set.
std::optional<std::string> folder() {
    auto storage = runtime::title().storage;
    if (storage.empty()) {
        return std::nullopt;
    }
    auto letter = files::mount(storage);
    if (!letter) {
        return std::nullopt;
    }
    return std::format("{}:\\", *letter);
}

HRESULT path_size(This, std::size_t* out) {
    if (auto path = folder()) {
        return put(out, path->size() + 1);
    }
    return NOT_SUPPORTED;
}

// A buffer too small for the path fails with `E_FAIL`, the documented Xbox
// result.
HRESULT path(This, std::size_t size, std::uint8_t* buffer, std::size_t* used) {
    auto p = folder();
    if (!p) {
        return NOT_SUPPORTED;
    }
    if (size <= p->size()) {
        return E_FAIL;
    }
    return put_string(*p, size, buffer, used);
}

std::uint64_t used_bytes(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::directory_iterator it(dir, ec), end;
    if (ec) {
        return 0;
    }
    std::uint64_t total = 0;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            break;
        }
        std::error_code e2;
        if (it->is_directory(e2) && !e2) {
            total += used_bytes(it->path());
        } else {
            auto size = it->file_size(e2);
            if (!e2) {
                total += size;
            }
        }
    }
    return total;
}

SpaceInfo space() {
    auto title = runtime::title();
    auto used = used_bytes(title.storage);
    auto free = title.storage_bytes > used ? title.storage_bytes - used : 0;
    // Writable now: the quota's rest, as far as the host disk allows.
    return {std::min(free, disk_free(title.storage)), free, used, title.storage_bytes};
}

HRESULT space_info(This, SpaceInfo* out) { return put(out, space()); }

// Tells our prompts apart from other calls on the same block.
const std::uint8_t PROMPT = 0;

// There is nobody to ask: granted when the quota has room, else declined.
HRESULT prompt_for_space(This, std::uint64_t bytes, xasync::AsyncBlock* block) {
    HRESULT hr = bytes <= space().total_free ? S_OK : E_ABORT;
    return xasync::finished(block, &PROMPT, hr);
}

HRESULT prompt_result(This, xasync::AsyncBlock* block) {
    return xasync::XAsyncGetResult(block, &PROMPT, 0, nullptr, nullptr);
}

const Methods<8> VTABLE = {{
    slot(&missing<0>),
    slot(&add_ref),
    slot(&add_ref),
    slot(&path_size),        // 0x18
    slot(&path),             // 0x20
    slot(&space_info),       // 0x28
    slot(&prompt_for_space), // 0x30
    slot(&prompt_result),    // 0x38
}};

} // namespace

const Object OBJECT{VTABLE.slots, "persistent local storage"};

namespace {
const Interface LIST[] = {{PROVIDER, IID, &OBJECT}, {PROVIDER, IID_2026, &OBJECT}};
}
const std::span<const Interface> INTERFACES(LIST);

std::uint64_t disk_free(const std::filesystem::path& dir) {
    std::wstring wide = dir.native();
    ULARGE_INTEGER free{};
    if (GetDiskFreeSpaceExW(wide.c_str(), &free, nullptr, nullptr)) {
        return free.QuadPart;
    }
    return UINT64_MAX;
}

} // namespace larp::hle::storage
