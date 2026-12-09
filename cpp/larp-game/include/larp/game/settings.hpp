// The title's graphics settings the layer offers the player (the settings
// file and the menu over the game, `larp_hle::settings`): where each lies in
// the title's settings block, its type, the values offered, and when a change
// reaches the picture.
//
// The block (0x6F8 bytes) is the one `frame_settings_mgr_apply` takes and
// makes current: a profile part at +0x10 and the system part at +0x450, whose
// graphics part is at +0x460, its advanced graphics part at +0x4E0 and its
// video part at +0x628. Offsets here are of the block, as read in the
// title's code.
//
// C++ port of crates/larp-game/src/settings.rs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace larp::game::settings {

// The size of a settings block.
inline constexpr size_t BLOCK_SIZE = 0x6F8;

// How a field is stored.
enum class Kind : uint8_t {
    // One byte, 0 or 1.
    Bool,
    U32,
    I32,
    F32,
};

// What an option sets. Rust's enum with data: `tag` says which variant, and
// the fields of `Field` and `OutputSize` are set for those two only.
struct Target {
    enum class Tag : uint8_t {
        // A field of the title's settings block, at `at`, of `kind`.
        Field,
        // The render size while an upscaler of ours answers the title's, as
        // a part of the output size (`apps/larp` `fsr_render_size`).
        UpscalerScale,
        // The driver's low latency mode (`larp_gpu::reflex`): 0 off, 1 on,
        // 2 on with boost.
        Reflex,
        // AMD Radeon Anti-Lag 2 (`larp_gpu::antilag`): 0 off, 1 on.
        AntiLag2,
        // What answers the title's upscaler (`larp_gpu::dlss`): 0 the
        // title's own, 1 DLSS, 2 FSR.
        Upscaler,
        // The upscaled picture's sharpening (`larp_gpu::sharpen`): 0 off
        // to 1.
        Sharpening,
        // Live exposure brightness offset in EV (`larp_gpu::planes`): -2.0 to +2.0.
        Exposure,
        // The window as a borderless one over its monitor
        // (`larp_gpu::host::ask_borderless`): 0 off, 1 on.
        Borderless,
        // The pictures frame generation makes to each of the title's frames
        // (`larp_gpu::dlssfg`): 0 none, 1 to 3.
        FrameGeneration,
        // What generates them (`larp_gpu::dlssfg`): 1 DLSS, 2 FSR.
        FrameGenerator,
        // The levels below the title's choice every streamed texture is asked
        // for (`larp_gpu::cardmem` `ask_texture_drop`): 0 to 2.
        TextureDetail,
        // The title's first-person view (`larp_hle::firstperson`): 0 off,
        // 1 on.
        FirstPerson,
        // Mouse and keyboard as in Darner (`larp_hle` `gameinput::mnk`): 0 off, 1 on.
        DarnerMouse,
        // Display language for the layer's menu, overlay and advisor
        // (`larp_core::i18n`): index into `LANGUAGE_TAGS`, or none for auto.
        Language,
        // A size, two u32 fields of the title's settings block: the width at
        // `width_at`, the height at `height_at`. Its choices' values are
        // `size()`'s.
        OutputSize,
    };
    Tag tag = Tag::Field;
    size_t at = 0;
    Kind kind = Kind::Bool;
    size_t width_at = 0;
    size_t height_at = 0;

    static constexpr Target field(size_t at, Kind kind) { return {Tag::Field, at, kind, 0, 0}; }
    static constexpr Target output_size(size_t width_at, size_t height_at) {
        return {Tag::OutputSize, 0, Kind::Bool, width_at, height_at};
    }
    static constexpr Target plain(Tag tag) { return {tag, 0, Kind::Bool, 0, 0}; }

    // The text of what the layer does with one of its own options left at
    // default; nullopt for a field of the title's, whose default is the
    // title's value.
    std::optional<std::string_view> layer_default() const;

    // Whether it sets fields of the title's settings block (else it is one of
    // the layer's own options).
    bool in_block() const { return tag == Tag::Field || tag == Tag::OutputSize; }
};

// A size as one number, a `Choice`'s value for `Target::OutputSize`:
// width x 65536 + height. Both sides are below 65536, so the number is below
// 2^32 and a double holds it exactly; `size_of` gives the two back.
constexpr double size(uint32_t width, uint32_t height) {
    return double(uint64_t(width) * 65536 + uint64_t(height));
}

// The width and the height of a number made by `size`.
std::pair<uint32_t, uint32_t> size_of(double v);

// When a changed value reaches the game.
struct When {
    enum class Tag : uint8_t {
        // While it runs: the title does not list the field among those whose
        // change needs a restart (`frame_settings_needs_restart_cmp`), and
        // the change goes the way the title's own changes go (its settings
        // manager's set, then its commit at the manager's update).
        Now,
        // While it runs, by the title's frame reset: the title lists the
        // field among those whose change it keeps apart
        // (`frame_settings_needs_restart_cmp`). Its settings manager's set
        // puts such a change into its restart-pending block and asks for a
        // frame reset; at the next frame boundary the render thread commits
        // the block, gives the alias pool back, runs the 48 callbacks that
        // make the targets, pools and passes again from the current
        // settings, and builds the pool anew (the frame reset). The change
        // goes to the same set as one that takes effect at once.
        Reset,
        // At the next start, for the reason given: the field's only reader
        // runs once.
        Start,
    };
    Tag tag = Tag::Now;
    // Start only.
    std::string_view reason;

    static constexpr When now() { return {Tag::Now, {}}; }
    static constexpr When reset() { return {Tag::Reset, {}}; }
    static constexpr When start(std::string_view reason) { return {Tag::Start, reason}; }
};

// The page of the menu and the section of the file.
enum class Page : uint8_t {
    // Fields whose effect was read in the title's code, and the layer's own
    // option.
    Picture,
    // Fields the title reads whose effect on this host is not known.
    Untested,
};

// One value offered: its text in the file and the menu, and the number
// stored (as the field's kind; for one of the layer's own options, as its
// `Target` says).
struct Choice {
    std::string_view text;
    double value;
};

// One option of the file and the menu.
struct Setting {
    // The file's key (ours, not the title's).
    std::string_view key;
    Page page;
    std::string_view label;
    // What it does, in one line.
    std::string_view about;
    Target target;
    std::vector<Choice> choices;
    When when;
    // An environment variable that sets the same thing and wins over the file.
    std::optional<std::string_view> env;
};

// Every option, in the order of the file and the menu. Left out of the
// title's graphics, advanced graphics and video parts: what the layer's
// presentation decides on this host (adapter and output, the other
// resolutions, refresh rate, the window, triple buffering) and the HDR
// fields (the layer's swap chain is not an HDR one).
extern const std::vector<Setting> SETTINGS;

}  // namespace larp::game::settings
