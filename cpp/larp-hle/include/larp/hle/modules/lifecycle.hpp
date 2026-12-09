// The title's life cycle. A console title is never told it is closing:
// quitting it or launching a new game first suspends it (its suspend routines
// run, and it has a second to save) and then ends the process. Closing the
// title's window does the same here; a new launch then starts `larp` again,
// which waits for this process to be gone.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "larp/hle/hle.hpp"

namespace larp::hle::lifecycle {

// A width x height scaled down to fit the area, or unchanged if it fits (or is
// `CW_USEDEFAULT`).
void fit_into(const RECT& area, int width, int height, int* out_width, int* out_height);

// Suspends the title as the console does when it ends it, runs `then` (once),
// then ends the process. Returns at once; later calls do nothing.
void end_title(const char* why, std::function<void()> then);

// Starts `larp` again with `args` (after the title has suspended); the new
// process waits until this one has ended.
void relaunch(const std::vector<std::wstring>& args);

// In a relaunched `larp`: waits (30 s at most) for the process it replaces to
// be gone, so the two never share the title's files.
void wait_for_previous();

HleModule module();

} // namespace larp::hle::lifecycle
