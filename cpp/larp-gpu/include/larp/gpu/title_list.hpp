#pragma once

#include <larp/gpu/object.hpp>

#include <memory>
#include <variant>
#include <vector>

namespace larp::gpu {

struct MemoryCopy {
    UINT64 dest;
    UINT64 source;
    UINT64 size;
    object::Retained dest_owner{};
    object::Retained source_owner{};
    void run() const;
};

struct MemoryWrite {
    UINT64 address;
    UINT64 value;
    UINT bytes;
    UINT flags;
    void run() const;
};

struct MemoryWait {
    UINT64 address;
    UINT64 reference;
    UINT comparison;
    bool wide;
    [[nodiscard]] bool met() const;
};

struct TextureCopy {
    const object::Object* dest;
    const object::Object* source;
    object::Retained dest_owner;
    object::Retained source_owner;
    HRESULT run() const;
};

using ListStep = std::variant<MemoryCopy, MemoryWrite, MemoryWait, TextureCopy>;
using UploadBlocks = std::vector<std::unique_ptr<unsigned char[]>>;

struct TitleRecording {
    std::vector<ListStep> steps;
    std::shared_ptr<const UploadBlocks> uploads;
};

struct TitleListDesc {
    UINT kind;
    UINT flags;
    UINT nodes;
    UINT barrier_batch;
};

HRESULT WINAPI create_title_list(const object::Object* device, UINT nodes, UINT kind,
                                 const object::Object* allocator, const object::Object* pipeline,
                                 const object::Iid* iid, const object::Object** out);
HRESULT WINAPI create_title_list_x(const object::Object* device, const TitleListDesc* desc,
                                   const object::Object* allocator, const object::Object* pipeline,
                                   const object::Iid* iid, const object::Object** out);
TitleRecording take_title_list(const object::Object* list);

} // namespace larp::gpu
