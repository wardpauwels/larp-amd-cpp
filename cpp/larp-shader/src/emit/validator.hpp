// The DXIL validator in `dxil.dll` (`IDxcValidator`), for the offline batch
// (the Rust `emit::validator`). Translated shaders do not need it: they carry
// the container hash we compute.
//
// The DLL is found at `LARP_DXIL` if set, else the newest Windows SDK's
// `bin\<version>\x64\dxil.dll`, else wherever `LoadLibrary` finds it.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace larp::shader::emit::validator {

class Validator {
public:
    // Where `dxil.dll` is looked for.
    static std::optional<std::filesystem::path> default_path();
    // Loads `path`'s validator (or `dxil.dll` from the DLL search path).
    static std::expected<Validator, std::string> load(const std::optional<std::filesystem::path>& path);

    Validator(Validator&& o) noexcept : object_(std::exchange(o.object_, nullptr)) {}
    Validator& operator=(Validator&& o) noexcept;
    Validator(const Validator&) = delete;
    Validator& operator=(const Validator&) = delete;
    ~Validator();

    // Validates `container` and signs it in place; the error text if it is rejected.
    std::expected<void, std::string> validate(std::span<std::uint8_t> container);

private:
    explicit Validator(void* object) : object_(object) {}
    void* object_ = nullptr;
};

}  // namespace larp::shader::emit::validator
