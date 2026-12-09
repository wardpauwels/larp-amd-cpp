// Rust's `Arc`, for the objects whose handles are raw pointers handed to
// the title (`Arc::into_raw`, `Arc::from_raw`, `increment_strong_count`).
#pragma once

#include <atomic>
#include <cstddef>
#include <utility>

namespace larp::hle {

// Base of an object an `Arc` owns: the count is in it, so a raw pointer to
// the object is all a handle needs.
class Counted {
public:
    Counted() = default;
    Counted(const Counted&) = delete;
    Counted& operator=(const Counted&) = delete;

    std::size_t strong_count() const { return strong_.load(std::memory_order_acquire); }

private:
    template <class T>
    friend class Arc;
    std::atomic<std::size_t> strong_{1};
};

// An owning reference. `T` derives from `Counted`.
template <class T>
class Arc {
public:
    Arc() = default;
    ~Arc() { reset(); }
    Arc(const Arc& other) : ptr_(other.ptr_) { increment(ptr_); }
    Arc(Arc&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
    Arc& operator=(const Arc& other) {
        if (this != &other) {
            Arc copy(other);
            std::swap(ptr_, copy.ptr_);
        }
        return *this;
    }
    Arc& operator=(Arc&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = std::exchange(other.ptr_, nullptr);
        }
        return *this;
    }

    template <class... A>
    static Arc make(A&&... args) {
        Arc a;
        a.ptr_ = new T(std::forward<A>(args)...);
        return a;
    }
    // `Arc::from_raw`: takes over one reference.
    static Arc from_raw(const T* raw) {
        Arc a;
        a.ptr_ = const_cast<T*>(raw);
        return a;
    }
    // `Arc::increment_strong_count`.
    static void increment_strong_count(const T* raw) { increment(const_cast<T*>(raw)); }
    // `Arc::decrement_strong_count`.
    static void decrement_strong_count(const T* raw) { Arc::from_raw(raw).reset(); }

    // `Arc::into_raw`: the reference goes to the caller.
    const T* into_raw() { return std::exchange(ptr_, nullptr); }
    // `Arc::as_ptr`.
    const T* as_ptr() const { return ptr_; }

    T* get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    T& operator*() const { return *ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

    void reset() {
        if (ptr_ != nullptr) {
            T* p = std::exchange(ptr_, nullptr);
            if (p->strong_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                delete p;
            }
        }
    }

    friend bool operator==(const Arc& a, const Arc& b) { return a.ptr_ == b.ptr_; }

private:
    static void increment(T* p) {
        if (p != nullptr) {
            p->strong_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    T* ptr_ = nullptr;
};

} // namespace larp::hle
