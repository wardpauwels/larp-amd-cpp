#include "larp/hle/runtime.hpp"
#include "larp/hle/firstperson.hpp"
#include "larp/hle/modules/audio.hpp"
#include "larp/hle/modules/dsp.hpp"

#include <opus.h>

#include <array>
#include <bit>
#include <fcntl.h>
#include <io.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <format>

int wmain(int argc, wchar_t** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "usage: hle-dump MANIFEST [RAW_OPUS_PACKET]\n";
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
    std::cout << frames << '\n';
    for (float sample : std::span(pcm).first(static_cast<std::size_t>(frames))) {
        std::cout << std::format("{:08x}\n", std::bit_cast<std::uint32_t>(sample));
    }
    return std::cout ? 0 : 1;
}
