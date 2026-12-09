#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <span>
#include <utility>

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

class Retained {
public:
    Retained() = default;
    explicit Retained(const Object* value) : value_(value) { if (value_) add_ref(value_); }
    // Used by registries whose lock protects the allocation until final
    // release, but where the last owner may already have dropped its count.
    static Retained try_acquire(const Object* value) {
        Retained result;
        if (!value) return result;
        auto refs = value->refs.load(std::memory_order_acquire);
        while (refs != 0) {
            if (value->refs.compare_exchange_weak(refs, refs + 1, std::memory_order_acq_rel)) {
                result.value_ = value;
                break;
            }
        }
        return result;
    }

    [[nodiscard]] const Object* get() const { return value_; }

    Retained(const Retained&) = delete;
    Retained& operator=(const Retained&) = delete;
    Retained(Retained&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Retained& operator=(Retained&& other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    ~Retained() {
        if (value_) std::bit_cast<decltype(&release)>(value_->table[2])(value_);
    }

private:
    const Object* value_ = nullptr;
};

template<class T>
Method method(T operand) {
    return std::bit_cast<Method>(operand);
}

} // namespace larp::gpu::object
