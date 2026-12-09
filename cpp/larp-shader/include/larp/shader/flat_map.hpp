// A linear-probing hash map for small trivially copyable keys (the BDD tables
// of `structure` and similar lookups that dominate run time). Iteration order
// is unspecified; nothing that depends on it may use this.
#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace larp::shader {

// A 64-bit finalizer (MurmurHash3's fmix64) for probing quality.
constexpr std::uint64_t mix64(std::uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

template <class K, class V, class H = std::hash<K>>
class FlatMap {
public:
    FlatMap() = default;

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    void clear() {
        if (size_ == 0) return;
        std::fill(used_.begin(), used_.end(), std::uint8_t{0});
        size_ = 0;
    }

    const V* find(const K& k) const {
        if (size_ == 0) return nullptr;
        std::size_t mask = slots_.size() - 1;
        for (std::size_t i = slot(k) & mask;; i = (i + 1) & mask) {
            if (!used_[i]) return nullptr;
            if (slots_[i].first == k) return &slots_[i].second;
        }
    }
    V* find(const K& k) { return const_cast<V*>(std::as_const(*this).find(k)); }
    bool contains(const K& k) const { return find(k) != nullptr; }

    // Inserts `v` unless `k` is there; returns the stored value and whether it was inserted.
    std::pair<V*, bool> try_emplace(const K& k, const V& v) {
        grow_for(size_ + 1);
        std::size_t mask = slots_.size() - 1;
        for (std::size_t i = slot(k) & mask;; i = (i + 1) & mask) {
            if (!used_[i]) {
                used_[i] = 1;
                slots_[i] = {k, v};
                ++size_;
                return {&slots_[i].second, true};
            }
            if (slots_[i].first == k) return {&slots_[i].second, false};
        }
    }
    // Inserts or overwrites.
    void insert_or_assign(const K& k, const V& v) {
        auto [at, fresh] = try_emplace(k, v);
        if (!fresh) *at = v;
    }

    template <class F>
    void for_each(F&& f) const {
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (used_[i]) f(slots_[i].first, slots_[i].second);
        }
    }

private:
    std::size_t slot(const K& k) const { return static_cast<std::size_t>(mix64(static_cast<std::uint64_t>(H{}(k)))); }

    void grow_for(std::size_t n) {
        if (n * 2 <= slots_.size()) return;
        std::size_t cap = slots_.empty() ? 16 : slots_.size() * 2;
        while (n * 2 > cap) cap *= 2;
        std::vector<std::pair<K, V>> old = std::move(slots_);
        std::vector<std::uint8_t> old_used = std::move(used_);
        slots_.assign(cap, {});
        used_.assign(cap, 0);
        size_ = 0;
        std::size_t mask = cap - 1;
        for (std::size_t j = 0; j < old.size(); ++j) {
            if (!old_used[j]) continue;
            for (std::size_t i = slot(old[j].first) & mask;; i = (i + 1) & mask) {
                if (!used_[i]) {
                    used_[i] = 1;
                    slots_[i] = old[j];
                    ++size_;
                    break;
                }
            }
        }
    }

    std::vector<std::pair<K, V>> slots_;
    std::vector<std::uint8_t> used_;
    std::size_t size_ = 0;
};

} // namespace larp::shader
