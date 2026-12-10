#pragma once

#include <larp/gpu/object.hpp>

namespace larp::gpu {

struct TitleQueueDesc {
    UINT kind;
    INT priority;
    UINT flags;
    UINT nodes;
};

struct TitleQueueDescX {
    UINT kind;
    UINT flags;
    UINT engine_or_pipe;
    UINT queue;
};

HRESULT WINAPI create_title_queue(const object::Object* device, const TitleQueueDesc* desc,
                                  const object::Iid* iid, const object::Object** out);
HRESULT WINAPI create_title_queue_x(const object::Object* device, const TitleQueueDescX* desc,
                                    const object::Iid* iid, const object::Object** out);

class TitleFence;
void signal_title_fence(TitleFence& fence, UINT64 value);
void drain_title_queues();

} // namespace larp::gpu
