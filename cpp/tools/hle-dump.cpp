#include "larp/hle/runtime.hpp"
#include "larp/hle/firstperson.hpp"
#include "larp/hle/modules/audio.hpp"
#include "larp/hle/modules/apu.hpp"
#include "larp/hle/modules/dsp.hpp"
#include "larp/hle/modules/files.hpp"
#include "larp/hle/modules/waits.hpp"
#include "larp/hle/modules/xasync.hpp"
#include "larp/hle/deps.hpp"

#include <opus.h>

#include <algorithm>
#include <array>
#include <barrier>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <io.h>

#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <thread>
#include <format>

namespace {

struct WaitProbe {
    std::uintptr_t caller_offset = 0;
    std::uint32_t milliseconds = 0;
    unsigned calls = 0;
};

WaitProbe wait_probe;

bool write_opus_tone(const std::filesystem::path& path) {
    int error = OPUS_OK;
    const std::unique_ptr<OpusEncoder, decltype(&opus_encoder_destroy)> encoder(
        opus_encoder_create(48000, 1, OPUS_APPLICATION_AUDIO, &error), opus_encoder_destroy);
    if (!encoder || error != OPUS_OK ||
        opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(96000)) != OPUS_OK) {
        return false;
    }
    std::array<float, 960> pcm{};
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        pcm[i] = 0.4f * std::sin(static_cast<float>(i) * 0.057595865f); // 440 Hz at 48 kHz
    }
    std::array<unsigned char, 1500> packet{};
    const auto size = opus_encode_float(encoder.get(), pcm.data(), static_cast<int>(pcm.size()),
                                        packet.data(), static_cast<opus_int32>(packet.size()));
    if (size <= 0) {
        return false;
    }
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(packet.data()), size);
    output.close();
    return static_cast<bool>(output);
}

bool dump_wait() {
    const auto module = larp::hle::waits::module();
    const auto sleep = std::find_if(module.exports.begin(), module.exports.end(),
                                    [](const auto& entry) { return entry.name == "Sleep"; });
    if (sleep == module.exports.end()) {
        return false;
    }
    const auto invoke = reinterpret_cast<void (*)(std::uint32_t)>(sleep->address);
    invoke(0);
    if (wait_probe.calls != 1 || wait_probe.caller_offset != 0 || wait_probe.milliseconds != 0) {
        return false;
    }
    larp::hle::runtime::set_main_image(1);
    invoke(1);
    larp::hle::runtime::set_main_image(0);
    if (wait_probe.calls != 2 || wait_probe.caller_offset == 0 || wait_probe.milliseconds != 1) {
        return false;
    }
    std::cout << "sleep 2\n";
    return true;
}

bool dump_files(const std::filesystem::path& manifest, std::string_view expected) {
    namespace files = larp::hle::files;
    const auto absolute = std::filesystem::absolute(manifest);
    files::mount_at('q', absolute.parent_path());
    const auto module = files::module();
    const auto lookup = [&](std::string_view name) {
        const auto entry = std::find_if(module.exports.begin(), module.exports.end(),
                                        [&](const auto& candidate) { return candidate.name == name; });
        return entry == module.exports.end() ? std::uintptr_t{} : entry->address;
    };
    const auto get_attributes = reinterpret_cast<decltype(&::GetFileAttributesW)>(lookup("GetFileAttributesW"));
    const auto open = reinterpret_cast<decltype(&::CreateFileW)>(lookup("CreateFileW"));
    const auto read = reinterpret_cast<decltype(&::ReadFile)>(lookup("ReadFile"));
    if (!get_attributes || !open || !read) {
        return false;
    }
    const auto path = L"Q:" + absolute.filename().native();
    const auto nonexistent = path + L"/child";
    const auto file = get_attributes(path.c_str());
    const auto directory = get_attributes(L"q:\\");
    // A file cannot serve as the directory above another path component.
    const auto missing = get_attributes(nonexistent.c_str());
    if (file == INVALID_FILE_ATTRIBUTES || (file & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        directory == INVALID_FILE_ATTRIBUTES || (directory & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        missing != INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    HANDLE raw = open(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return false;
    }
    const std::unique_ptr<void, decltype(&::CloseHandle)> handle(raw, CloseHandle);
    bool eof = false;
    while (!eof) {
        std::array<char, 256> buffer{};
        DWORD count = 0;
        if (!read(handle.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr) ||
            count > buffer.size() || count > expected.size() ||
            expected.substr(0, count) != std::string_view(buffer.data(), count)) {
            return false;
        }
        expected.remove_prefix(count);
        eof = count == 0;
    }
    HANDLE absent = open(nonexistent.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const auto open_error = GetLastError();
    if (absent != INVALID_HANDLE_VALUE) {
        CloseHandle(absent);
        return false;
    }
    char byte{};
    DWORD count = 1;
    const auto failed = read(INVALID_HANDLE_VALUE, &byte, 1, &count, nullptr);
    const auto read_error = GetLastError();
    if (!expected.empty() || open_error == ERROR_SUCCESS || failed || read_error != ERROR_INVALID_HANDLE || count != 0) {
        return false;
    }
    std::cout << "files open read eof " << open_error << ' ' << read_error << '\n';
    return true;
}

bool dump_async() {
    namespace async = larp::hle::xasync;
    const async::Queue* queue = nullptr;
    if (async::XTaskQueueCreate(0, 0, &queue) != S_OK) {
        return false;
    }
    const std::unique_ptr<const async::Queue, decltype(&async::XTaskQueueCloseHandle)> owner(
        queue, async::XTaskQueueCloseHandle);
    async::AsyncBlock block{};
    block.queue = queue;
    unsigned callbacks = 0;
    block.context = &callbacks;
    block.callback = [](async::AsyncBlock* completed) {
        ++*static_cast<unsigned*>(completed->context);
    };
    const std::uint32_t expected = 0x12345678;
    if (async::finished_with(&block, &expected, async::bytes(expected)) != S_OK ||
        !async::XTaskQueueDispatch(queue, async::COMPLETION, 0) || callbacks != 1 ||
        async::XTaskQueueDispatch(queue, async::COMPLETION, 0) ||
        async::XAsyncGetResult(&block, &expected, 0, nullptr, nullptr) != E_NOT_SUFFICIENT_BUFFER) {
        return false;
    }

    std::array<larp::hle::HRESULT, 2> status{};
    std::array<std::uint32_t, 2> value{};
    std::barrier ready(2);
    const auto get = [&](std::size_t i) {
        ready.arrive_and_wait();
        status[i] = async::result(&block, &expected, &value[i]);
    };
    std::thread first(get, 0);
    std::thread second(get, 1);
    first.join();
    second.join();
    const std::size_t winner = status[0] == S_OK ? 0 : 1;
    if (status[winner] != S_OK || status[1 - winner] != E_ILLEGAL_METHOD_CALL || value[winner] != expected) {
        return false;
    }

    block.callback = nullptr;
    std::promise<void> release_old;
    auto old_gate = release_old.get_future().share();
    auto old_worker = std::make_shared<int>(0);
    std::weak_ptr<int> old_finished = old_worker;
    if (async::pending_with(&block, &expected, [old_gate, old_worker] {
            old_gate.wait();
            return async::bytes(*old_worker);
        }) != S_OK) {
        return false;
    }
    old_worker.reset();
    async::XAsyncCancel(&block);
    const auto canceled_status = async::XAsyncGetStatus(&block, false);
    std::promise<void> release_new;
    auto new_gate = release_new.get_future().share();
    const auto began = async::pending_with(&block, &value, [new_gate, expected] {
        new_gate.wait();
        return async::bytes(expected);
    });
    release_old.set_value();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!old_finished.expired() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool reusable = began == S_OK && old_finished.expired() &&
                          async::XAsyncGetStatus(&block, false) == E_PENDING;
    release_new.set_value();
    std::uint32_t reused = 0;
    if (began != S_OK || async::XAsyncGetStatus(&block, true) != S_OK ||
        async::result(&block, &value, &reused) != S_OK || reused != expected ||
        canceled_status != E_ABORT || !reusable) {
        return false;
    }

    // Termination must cancel the callback whether the timer has expired
    // or the task is still queued on the manual port.
    auto flag = std::make_unique<std::promise<bool>>();
    auto canceled = flag->get_future();
    auto* context = flag.release();
    const auto on_work = [](void* raw, bool was_canceled) {
        const std::unique_ptr<std::promise<bool>> promise(static_cast<std::promise<bool>*>(raw));
        promise->set_value(was_canceled);
    };
    if (async::XTaskQueueSubmitDelayedCallback(queue, async::WORK, 25, context, on_work) != S_OK) {
        delete context;
        return false;
    }
    if (async::XTaskQueueTerminate(queue, true, nullptr, nullptr) != S_OK ||
        canceled.wait_for(std::chrono::seconds(2)) != std::future_status::ready || !canceled.get() ||
        async::XTaskQueueDispatch(queue, async::WORK, 0)) {
        return false;
    }
    std::cout << "async 12345678 canceled reused\n";
    return true;
}

bool dump_pcm_conversion() {
    namespace apu = larp::hle::apu;
    constexpr std::uint32_t frames = 200;
    constexpr std::uint32_t chunk = 256;
    const apu::ConnectInput config{3, 1, 1, 4096, chunk, 4};
    apu::ConnectOutput buffers{};
    apu::Connection* handle = nullptr;
    if (apu::XApuConnect(&config, &buffers, &handle) != S_OK) {
        return false;
    }
    const std::unique_ptr<apu::Connection, decltype(&apu::XApuDisconnect)> connection(
        handle, apu::XApuDisconnect);
    auto* input = static_cast<std::uint8_t*>(buffers.memory);
    auto* output = input + 2048;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float samples[]{static_cast<float>(i), -static_cast<float>(i)};
        std::memcpy(input + i * sizeof(samples), samples, sizeof(samples));
    }
    const auto run = [&](const apu::CommandId& id) {
        apu::ApuResult result{};
        std::uint32_t total = 0;
        if (apu::XApuEnqueueCommand(handle, &id, &total) != S_OK ||
            apu::XApuDequeueResult(handle, &result) != S_OK ||
            result.id.sequence != id.sequence || result.id.context != id.context ||
            result.id.kind != id.kind || result.id.options != id.options ||
            result.output_length > 2048 || result.output_length % 4 != 0 ||
            result.error != S_OK) {
            return false;
        }
        std::cout << std::format("apu {} {} {} {} {} {:08x}\n", total, result.state,
                                 result.state_data, result.frames, result.output_length,
                                 std::bit_cast<std::uint32_t>(result.pitch));
        for (std::uint32_t offset = 0; offset < result.output_length; offset += 4) {
            std::uint32_t sample = 0;
            std::memcpy(&sample, output + offset, sizeof(sample));
            std::cout << std::format("{:08x}\n", sample);
        }
        return true;
    };
    const apu::Activate activate{{1, 0, 1, 0, 0x1234}, 2, 0, nullptr, 1.0f, 0, nullptr};
    apu::Process process{{3, 0, 2, 0, 0x5678}, 0.125f, 1.5f, 0, frames,
                         frames * 8, input, 2048, output};
    if (!run(activate.id) || !run(process.id)) {
        return false;
    }
    ++process.id.sequence;
    if (!run(process.id)) {
        return false;
    }
    ++process.id.sequence;
    process.id.options = 2;
    process.input_length = 0;
    return run(process.id);
}

} // namespace

// The standalone probe records the arguments passed to the GPU wait hook and
// invokes the host wait callback. The runtime links the GPU's implementation.
void larp::gpu::framewaits::title_sleep(std::uintptr_t place, std::uint32_t ms,
                                       void (*sleep)(std::uint32_t)) {
    wait_probe = {place, ms, wait_probe.calls + 1};
    sleep(ms);
}

// File metadata does not use GPU memory notifications. These symbols are
// needed by the file module's other exports when linking the standalone dump.
void larp::gpu::kernel_write_begins(std::uintptr_t, std::size_t) {}
void larp::gpu::kernel_wrote(std::uintptr_t, std::size_t) {}
larp::gpu::MemoryReading::MemoryReading(std::uintptr_t, std::size_t) : token_(nullptr) {}
larp::gpu::MemoryReading::~MemoryReading() = default;
void larp::gpu::on_frame_thread(void (*)()) {}
void larp::gpu::on_report(void (*)()) {}

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wstring_view(argv[1]) == L"--write-opus-tone") {
        return write_opus_tone(argv[2]) ? 0 : 1;
    }
    if (argc < 2 || argc > 3) {
        std::cerr << "usage: hle-dump MANIFEST [RAW_OPUS_PACKET]\n"
                     "       hle-dump --write-opus-tone PACKET\n";
        return 2;
    }
    std::ifstream input(std::filesystem::path(argv[1]), std::ios::binary);
    if (!input || _setmode(_fileno(stdout), _O_BINARY) < 0) {
        return 1;
    }
    std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const auto title = larp::hle::runtime::Title::from_manifest(bytes);
    std::cout << std::format("{:08x}\n{}\n{}\n", title.id, title.storage_bytes, title.store_id);
    namespace audio = larp::hle::audio;
    void* buffer = nullptr;
    std::uint32_t address = 0;
    if (audio::ApuAlloc(&buffer, &address, 256, 128, 1) != S_OK) {
        return 1;
    }
    const auto* interior = static_cast<const std::uint8_t*>(buffer) + 64;
    std::cout << std::format("{:08x} {:08x}\n", address, audio::ApuMapVirtualAddress(interior));
    audio::ApuFree(buffer);
    namespace camera = larp::hle::firstperson;
    std::uint32_t mode = 1;
    camera::set(true);
    camera::selecting(&mode);
    std::cout << mode << ' ';
    camera::set(false);
    camera::selecting(&mode);
    std::cout << mode << '\n';
    namespace dsp = larp::hle::dsp;
    std::array<std::uint8_t, 0x10000> memory{};
    std::array<float, 2048> ir{};
    ir[8] = 1.0f;
    std::array<float, 1024> samples{}, output{};
    samples[0] = 1.0f;
    dsp::Dsp* engine = nullptr;
    dsp::Stream* stream = nullptr;
    const dsp::Status* status = nullptr;
    const dsp::StreamDesc desc{1, 0, 1024, 1, 2048, ir.data()};
    const dsp::Command command{{0.25f, 0.75f}, samples.data(), output.data(), 0};
    std::uint32_t ticket = 0;
    if (dsp::XDspConnectWithMaximumStreamLimit(memory.data(), 0x10000, 1, 1, 1, &engine) != S_OK ||
        dsp::XDspActivate(engine, &desc, &status, &stream) != S_OK ||
        dsp::XDspSubmitCommand(stream, &command, &ticket) != S_OK) {
        return 1;
    }
    std::cout << ticket << '\n';
    for (float sample : output) {
        std::cout << std::format("{:08x}\n", std::bit_cast<std::uint32_t>(sample));
    }
    dsp::XDspDeactivate(stream);
    dsp::XDspDisconnect(engine);
    if (!dump_pcm_conversion() || !dump_wait() || !dump_files(argv[1], bytes) || !dump_async()) {
        return 1;
    }
    // Standard 20 ms CELT silence packet when no packet file is provided.
    std::string packet("\xf8\xff\xfe", 3);
    if (argc == 3) {
        std::ifstream packet_file(std::filesystem::path(argv[2]), std::ios::binary);
        if (!packet_file) {
            return 1;
        }
        packet.assign(std::istreambuf_iterator<char>(packet_file), std::istreambuf_iterator<char>());
        if (packet.empty() || packet.size() > 65535) {
            return 1;
        }
    }
    int error = OPUS_OK;
    std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)> decoder(
        opus_decoder_create(48000, 1, &error), opus_decoder_destroy);
    if (!decoder || error != OPUS_OK) {
        return 1;
    }
    std::array<float, 5760> pcm{};
    const int frames = opus_decode_float(decoder.get(), reinterpret_cast<const unsigned char*>(packet.data()),
                                         static_cast<opus_int32>(packet.size()), pcm.data(),
                                         static_cast<int>(pcm.size()), 0);
    if (frames < 0) {
        return 1;
    }
    std::cout << "opus\n" << frames << '\n';
    for (float sample : std::span(pcm).first(static_cast<std::size_t>(frames))) {
        std::cout << std::format("{:08x}\n", std::bit_cast<std::uint32_t>(sample));
    }
    return std::cout ? 0 : 1;
}
