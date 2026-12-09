// What larp-hle calls in the crates that are not in C++ yet (larp-gpu,
// larp-loader, larp-game): declared here in the shape of their Rust API, to be
// defined by the ports of those crates. `src/deps_stubs.cpp` holds do-nothing
// definitions for programs that link larp-hle without them (hle-dump).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace larp::gpu {

// `larp_gpu::on_frame_thread`: `callback` runs on each of the layer's frame
// threads as it starts.
void on_frame_thread(void (*callback)());
// `larp_gpu::on_report`: `callback` runs at each periodic report.
void on_report(void (*callback)());

// A kernel write into title memory begins / ended (`kernel_write_begins`,
// `kernel_wrote`).
void kernel_write_begins(std::uintptr_t address, std::size_t len);
void kernel_wrote(std::uintptr_t address, std::size_t len);

// Held while a kernel read writes into title memory: no change of the
// runtime's takes a view under these bytes away meanwhile.
class MemoryReading {
public:
    MemoryReading(std::uintptr_t address, std::size_t len);
    ~MemoryReading();
    MemoryReading(const MemoryReading&) = delete;
    MemoryReading& operator=(const MemoryReading&) = delete;

private:
    void* token_;
};

} // namespace larp::gpu

namespace larp::gpu::framewaits {

// `larp_gpu::framewaits::title_sleep`: the title's `Sleep` of `ms` from `place`
// (an offset into its image, 0 for a caller above the title); `sleep` does the
// wait.
void title_sleep(std::uintptr_t place, std::uint32_t ms, void (*sleep)(std::uint32_t));

} // namespace larp::gpu::framewaits

namespace larp::gpu {

// `larp_gpu::hdr::display_info`: the luminances of the display in use, if it is
// in HDR: min, max, max full frame (nits).
bool hdr_display_info(float out[3]);
// `larp_gpu::alt_enter`: the layer's fullscreen toggle; true if it took the
// message.
bool alt_enter(void* hwnd, std::uint32_t message, std::uint64_t wparam, std::int64_t lparam);
// `larp_gpu::pipeline::save_pipeline_cache`: compiled host pipelines kept for
// the next run.
void save_pipeline_cache();

} // namespace larp::gpu

namespace larp::loader {

// `larp_loader::log_crash`: reports to the crash log.
void log_crash(std::string_view message);

} // namespace larp::loader

namespace larp::gpu::console {

// `larp_gpu::console`: the model the user chose.
enum class Console { SeriesX, SeriesS };
Console current();
inline const char* name(Console c) { return c == Console::SeriesX ? "Xbox Series X" : "Xbox Series S"; }

} // namespace larp::gpu::console
