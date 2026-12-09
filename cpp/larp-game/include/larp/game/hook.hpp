// Hands the redrawn icon movie to the title. Windows only.
//
// The UI runtime asks one title function, through a pointer, for the address
// of every movie it loads. `install` puts `movie_address` in that pointer. The
// streaming store hands a movie over as an address in memory; when that movie
// is the icon movie, a redrawn copy is kept. A movie that later loads the icon
// movie by name is answered with the copy's address; one that asks while the
// copy is still being drawn gets the original. Nothing else about a request
// changes.
//
// C++ port of crates/larp-game/src/prompts/hook.rs. It places the hook through
// larp-loader's LoadedImage.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "larp/game/prompts.hpp"
#include "larp/loader/loader.hpp"

namespace larp::game::prompts::hook {

// Why the hook was not placed.
struct Refused {
    enum class Kind : uint8_t { NotATitlePointer, AlreadyPlaced, Slot };
    Kind kind = Kind::NotATitlePointer;
    // Slot only.
    std::optional<loader::SlotError> slot;

    // The text of the error, as Rust's `{}` writes it.
    std::string message() const;
};

// Replaces the title's movie address pointer with `movie_address`, which
// answers with the icon movie redrawn in `style`. The pointer is read and
// checked, and the title's functions kept, before it is written.
//
// `image` is the mapped and bound image of the build `offsets` belong to, and
// no title thread runs yet.
std::expected<void, Refused> install(const loader::LoadedImage& image, HookOffsets offsets, Style style);

// What the module works with, shared with the tests.
namespace detail {

// A UI runtime string: a pointer to a block, with flags in its low bits.
struct UiString {
    size_t value;
};

// The start of what the UI runtime passes to describe the movie it wants: the
// kind of request and the movie's name. The parent's path follows, and is not
// read.
struct Location {
    uint32_t kind;
    UiString name;
};

static_assert(offsetof(Location, kind) == 0 && offsetof(Location, name) == 8);

// The size of the buffer a string's text is read into: text of 511 bytes and
// its NUL at most.
inline constexpr size_t TEXT_BUFFER_BYTES = 512;
// The largest movie copied: the icon movie is 28 KB (Series 1.0.2.1), and a
// larger one costs a copy and a parse on the loading thread for nothing.
inline constexpr size_t LARGEST_MOVIE_BYTES = size_t(256) << 10;

// The requests the hook acts on, by the kind the record names.
enum class Request : uint8_t {
    // Kind 0: the streaming store has just read the movie into memory.
    HandedOver,
    // Kind 3: a movie loads another movie by name.
    LoadedByAMovie,
};
std::optional<Request> request_of(uint32_t kind);

// A movie in memory, as the title's address text names it:
// `memory:$<address, hex>,<length>,<number>:<tag>`.
struct InMemory {
    size_t address = 0;
    size_t len = 0;
    std::string_view tag;
    bool operator==(const InMemory&) const = default;
};

// nullopt when the text names no movie, or one shorter than a movie's header
// or larger than this module copies.
std::optional<InMemory> parse_in_memory(std::string_view text);

// The address text for one of our movies, tagged with the name the movie was
// asked for by.
std::optional<std::string> address_text(std::span<const uint8_t> movie, std::string_view name);

// The text of a UI runtime string, read into a buffer of our own: nullopt when
// it is empty, does not fit the buffer with its NUL, or is not UTF-8.
std::optional<std::string> read_text(UiString string);

using BuildAddress = void (*)(void*, UiString*, const Location*);
using AssignString = void (*)(UiString*, const char*);

// Sets the title's own functions, as `install` does before the pointer is
// replaced; false when they are set already.
bool set_title(BuildAddress build_address, AssignString assign_string);

// Sets what the icon movie is redrawn as, as `install` does; false when it is
// set already.
bool set_style(Style style);

// How many movies are kept: redrawn, refused and stored (for the tests).
struct Counts {
    size_t drawn;
    size_t refused;
    size_t stored;
};
Counts counts();

// The hook the title's pointer is given.
void movie_address(void* self, UiString* out, const Location* location);

}  // namespace detail

}  // namespace larp::game::prompts::hook
