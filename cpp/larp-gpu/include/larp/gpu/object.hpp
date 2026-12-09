#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <span>

namespace larp::gpu::object {

struct Iid {
    GUID value;

    friend bool operator==(const Iid& left, const Iid& right) {
        return IsEqualGUID(left.value, right.value) != FALSE;
    }
};

using Method = void (WINAPI*)();

struct Object {
    const Method* table;
    UINT bits = 0;
    mutable std::atomic<UINT> refs{0};
};

static_assert(sizeof(Iid) == 16);
static_assert(sizeof(Object) == 16);
static_assert(offsetof(Object, refs) == 12);

UINT WINAPI add_ref(const Object* object);
UINT WINAPI release(const Object* object);
UINT drop_reference(const Object* object);
void clear_private_data(const Object* object);
HRESULT answer(const Object* found, const Object** out);
bool is(const Iid* iid, std::span<const Iid> known);
void initialize_table(std::span<Method> table, bool d3d12_object = true);

template<class T>
Method method(T operand) {
    return std::bit_cast<Method>(operand);
}

} // namespace larp::gpu::object
