#include <larp/gpu/object.hpp>

#include <dxgi.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <vector>

namespace larp::gpu::object {
namespace {

using Bytes = std::array<unsigned char, sizeof(Iid)>;
using Key = std::pair<UINT_PTR, Bytes>;
std::mutex private_mutex;
std::map<Key, std::vector<unsigned char>> private_data;

Key private_key(const Object* object, const Iid& id) {
    Key key{reinterpret_cast<UINT_PTR>(object), {}};
    std::memcpy(key.second.data(), &id, sizeof(id));
    return key;
}

HRESULT WINAPI get_private_data(const Object* object, const Iid* id, UINT* size, unsigned char* data) {
    if (!id || !size) return E_INVALIDARG;
    std::scoped_lock lock(private_mutex);
    const auto found = private_data.find(private_key(object, *id));
    const UINT room = *size;
    if (found == private_data.end()) {
        *size = 0;
        return DXGI_ERROR_NOT_FOUND;
    }
    const auto& value = found->second;
    *size = static_cast<UINT>(value.size());
    if (!data) return S_OK;
    if (room < *size) return DXGI_ERROR_MORE_DATA;
    std::copy(value.begin(), value.end(), data);
    return S_OK;
}

HRESULT WINAPI set_private_data(const Object* object, const Iid* id, UINT size, const unsigned char* data) {
    if (!id) return E_INVALIDARG;
    std::scoped_lock lock(private_mutex);
    const auto key = private_key(object, *id);
    if (!data) {
        private_data.erase(key);
        return S_OK;
    }
    try {
        private_data.insert_or_assign(key, std::vector<unsigned char>(data, data + size));
        return S_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

HRESULT WINAPI missing() { return E_NOTIMPL; }
HRESULT WINAPI set_name(const Object*, const wchar_t*) { return S_OK; }

} // namespace

UINT WINAPI add_ref(const Object* object) {
    return object->refs.fetch_add(1, std::memory_order_relaxed) + 1;
}

UINT drop_reference(const Object* object) {
    auto refs = object->refs.load(std::memory_order_acquire);
    while (refs != 0 && !object->refs.compare_exchange_weak(refs, refs - 1, std::memory_order_acq_rel)) {}
    return refs;
}

UINT WINAPI release(const Object* object) {
    const auto previous = drop_reference(object);
    return previous == 0 ? 0 : previous - 1;
}

void clear_private_data(const Object* object) {
    std::scoped_lock lock(private_mutex);
    const auto address = reinterpret_cast<UINT_PTR>(object);
    auto entry = private_data.lower_bound({address, {}});
    while (entry != private_data.end() && entry->first.first == address) entry = private_data.erase(entry);
}

HRESULT answer(const Object* found, const Object** out) {
    if (!out) return E_POINTER;
    *out = found;
    if (!found) return E_NOINTERFACE;
    add_ref(found);
    return S_OK;
}

bool is(const Iid* iid, std::span<const Iid> known) {
    return iid && std::find(known.begin(), known.end(), *iid) != known.end();
}

void initialize_table(std::span<Method> table, bool d3d12_object) {
    std::fill(table.begin(), table.end(), method(missing));
    table[1] = method(add_ref);
    table[2] = method(release);
    if (!d3d12_object) return;
    table[3] = method(get_private_data);
    table[4] = method(set_private_data);
    table[6] = method(set_name);
}

} // namespace larp::gpu::object
