// The placing of the hook, in its own file: it is the only part of the module
// that needs a loaded image (larp-loader).
//
// C++ port of `install` of crates/larp-game/src/prompts/hook.rs.
#include "larp/game/hook.hpp"

namespace larp::game::prompts::hook {

std::string Refused::message() const {
    switch (kind) {
        case Kind::NotATitlePointer:
            return "the pointer does not lead to code of the image";
        case Kind::AlreadyPlaced:
            return "the hook is already placed";
        case Kind::Slot:
            return slot ? slot->message() : std::string();
    }
    return {};
}

std::expected<void, Refused> install(const loader::LoadedImage& image, HookOffsets offsets, Style style) {
    const auto slot_error = [](const loader::SlotError& e) {
        return std::unexpected(Refused{Refused::Kind::Slot, e});
    };
    const auto assign_string = image.code_address(offsets.string_assign.value);
    if (!assign_string) {
        return slot_error(assign_string.error());
    }
    const uint32_t slot = offsets.movie_address_builder.value;
    const auto build_address = image.read_pointer(slot);
    if (!build_address) {
        return slot_error(build_address.error());
    }
    if (*build_address < image.base() || *build_address - image.base() > UINT32_MAX) {
        return std::unexpected(Refused{Refused::Kind::NotATitlePointer, std::nullopt});
    }
    const auto builder_offset = uint32_t(*build_address - image.base());
    if (!image.code_address(builder_offset)) {
        return std::unexpected(Refused{Refused::Kind::NotATitlePointer, std::nullopt});
    }
    // Both addresses are code of the build the offsets belong to, checked to
    // lie in its code sections, and the types are those functions' arguments.
    if (!detail::set_title(reinterpret_cast<detail::BuildAddress>(*build_address),
                           reinterpret_cast<detail::AssignString>(*assign_string))) {
        return std::unexpected(Refused{Refused::Kind::AlreadyPlaced, std::nullopt});
    }
    if (!detail::set_style(style)) {
        return std::unexpected(Refused{Refused::Kind::AlreadyPlaced, std::nullopt});
    }
    const auto written = image.write_pointer(slot, reinterpret_cast<size_t>(&detail::movie_address));
    if (!written) {
        return slot_error(written.error());
    }
    return {};
}

}  // namespace larp::game::prompts::hook
