// The DXIL validator in `dxil.dll` (see validator.hpp).
#include "emit/validator.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "larp/core/rust.hpp"

namespace larp::shader::emit::validator {

namespace {

using Hresult = std::int32_t;

struct Guid {
    std::uint32_t a;
    std::uint16_t b, c;
    std::uint8_t d[8];
};

constexpr Guid CLSID_DXC_VALIDATOR{0x8ca3'e215, 0xf728, 0x4cf3, {0x8c, 0xdd, 0x88, 0xaf, 0x91, 0x75, 0x87, 0xa1}};
constexpr Guid IID_IDXC_VALIDATOR{0xa6e8'2bd2, 0x1fd7, 0x4826, {0x98, 0x11, 0x28, 0x57, 0xe7, 0x97, 0xf4, 0x9a}};
// `DxcValidatorFlags_InPlaceEdit`: sign the container we pass.
constexpr std::uint32_t IN_PLACE_EDIT = 1;

using CreateInstance = Hresult(__stdcall*)(const Guid*, const Guid*, void**);

// A COM object: a pointer to a table of method pointers.
using Object = void* const**;

template <class F>
F method(void* obj, std::size_t slot) {
    auto table = *static_cast<void* const**>(obj);
    F f;
    std::memcpy(&f, &table[slot], sizeof f);
    return f;
}

void release(void* obj) {
    if (obj) method<std::uint32_t(__stdcall*)(void*)>(obj, 2)(obj);
}

constexpr std::uint8_t IUNKNOWN[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
constexpr std::uint8_t IDXC_BLOB[16] = {0x08, 0xfb, 0xa5, 0x8b, 0x95, 0x51, 0xe2, 0x40,
                                        0xac, 0x58, 0x0d, 0x98, 0x9c, 0x3a, 0x01, 0x02};

struct Blob;
struct BlobVtable {
    Hresult(__stdcall* qi)(Blob*, const std::uint8_t*, void**);
    std::uint32_t(__stdcall* add_ref)(Blob*);
    std::uint32_t(__stdcall* release)(Blob*);
    std::uint8_t*(__stdcall* ptr)(Blob*);
    std::size_t(__stdcall* len)(Blob*);
};

// An `IDxcBlob` over our bytes; lives on the caller's stack.
struct Blob {
    const BlobVtable* vtable;
    std::uint8_t* data;
    std::size_t len;
};

Hresult __stdcall blob_qi(Blob* self, const std::uint8_t* iid, void** out) {
    if (std::memcmp(iid, IUNKNOWN, 16) == 0 || std::memcmp(iid, IDXC_BLOB, 16) == 0) {
        *out = self;
        return 0;
    }
    *out = nullptr;
    return static_cast<Hresult>(0x8000'4002u);  // E_NOINTERFACE
}
std::uint32_t __stdcall blob_ref(Blob*) { return 1; }
std::uint8_t* __stdcall blob_ptr(Blob* self) { return self->data; }
std::size_t __stdcall blob_len(Blob* self) { return self->len; }

const BlobVtable BLOB_VTABLE{blob_qi, blob_ref, blob_ref, blob_ptr, blob_len};

}  // namespace

std::optional<std::filesystem::path> Validator::default_path() {
    if (auto p = core::rust::env_var_os(L"LARP_DXIL")) return std::filesystem::path(*p);
    std::filesystem::path kits = LR"(C:\Program Files (x86)\Windows Kits\10\bin)";
    std::error_code ec;
    std::filesystem::directory_iterator it(kits, ec);
    if (ec) return std::nullopt;
    std::vector<std::filesystem::path> versions;
    for (const auto& e : it) {
        auto p = e.path() / LR"(x64\dxil.dll)";
        if (std::filesystem::exists(p, ec)) versions.push_back(p);
    }
    if (versions.empty()) return std::nullopt;
    std::sort(versions.begin(), versions.end());
    return versions.back();
}

std::expected<Validator, std::string> Validator::load(const std::optional<std::filesystem::path>& path) {
    std::wstring name = path ? path->wstring() : std::wstring(L"dxil.dll");
    HMODULE module = LoadLibraryW(name.c_str());
    if (!module) return std::unexpected(std::format("cannot load {}", core::rust::from_utf16_lossy(name + L'\0')));
    FARPROC proc = GetProcAddress(module, "DxcCreateInstance");
    if (!proc) return std::unexpected(std::string("dxil.dll lacks DxcCreateInstance"));
    CreateInstance create;
    std::memcpy(&create, &proc, sizeof create);
    void* object = nullptr;
    Hresult hr = create(&CLSID_DXC_VALIDATOR, &IID_IDXC_VALIDATOR, &object);
    if (hr < 0 || !object) {
        return std::unexpected(std::format("DxcCreateInstance(validator) failed: {:#x}", static_cast<std::uint32_t>(hr)));
    }
    return Validator(object);
}

Validator& Validator::operator=(Validator&& o) noexcept {
    if (this != &o) {
        release(object_);
        object_ = std::exchange(o.object_, nullptr);
    }
    return *this;
}

Validator::~Validator() { release(object_); }

std::expected<void, std::string> Validator::validate(std::span<std::uint8_t> container) {
    Blob blob{&BLOB_VTABLE, container.data(), container.size()};
    void* result = nullptr;
    auto validate_fn = method<Hresult(__stdcall*)(void*, Blob*, std::uint32_t, void**)>(object_, 3);
    Hresult hr = validate_fn(object_, &blob, IN_PLACE_EDIT, &result);
    if (hr < 0 || !result) return std::unexpected(std::format("Validate failed: {:#x}", static_cast<std::uint32_t>(hr)));
    Hresult status = 0;
    method<Hresult(__stdcall*)(void*, Hresult*)>(result, 3)(result, &status);
    std::string text;
    if (status < 0) {
        void* errors = nullptr;
        if (method<Hresult(__stdcall*)(void*, void**)>(result, 5)(result, &errors) >= 0 && errors) {
            auto ptr = method<const std::uint8_t*(__stdcall*)(void*)>(errors, 3)(errors);
            auto len = method<std::size_t(__stdcall*)(void*)>(errors, 4)(errors);
            std::string s = core::rust::from_utf8_lossy(std::string_view(reinterpret_cast<const char*>(ptr), len));
            while (!s.empty() && s.back() == '\0') s.pop_back();
            text = std::string(core::rust::trim(s));
            release(errors);
        }
        if (text.empty()) text = std::format("rejected ({:#x})", static_cast<std::uint32_t>(status));
    }
    release(result);
    if (status < 0) return std::unexpected(text);
    return {};
}

}  // namespace larp::shader::emit::validator
