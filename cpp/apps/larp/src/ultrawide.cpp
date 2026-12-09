#include "ultrawide.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>

#include "larp/core/logging.hpp"
#include "app.hpp"
#include "larp/loader/loader.hpp"

namespace larp::app::ultrawide {

namespace logging = core::logging;

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::string_view TARGET = "larp::ultrawide";

// `rel32` from the end of an instruction at image offset `next` to `to`.
std::array<std::uint8_t, 4> rel(std::size_t to, std::size_t next) {
    auto v = static_cast<std::int32_t>(static_cast<std::int64_t>(to) - static_cast<std::int64_t>(next));
    auto u = static_cast<std::uint32_t>(v);
    return {static_cast<std::uint8_t>(u), static_cast<std::uint8_t>(u >> 8), static_cast<std::uint8_t>(u >> 16),
            static_cast<std::uint8_t>(u >> 24)};
}

void extend(Bytes& c, std::initializer_list<std::uint8_t> v) { c.insert(c.end(), v.begin(), v.end()); }
template <std::size_t N>
void extend(Bytes& c, const std::array<std::uint8_t, N>& v) {
    c.insert(c.end(), v.begin(), v.end());
}
void le32(Bytes& c, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        c.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}
void lef32(Bytes& c, float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    le32(c, v);
}

// `f32 as u32`: saturating, NaN is 0.
std::uint32_t sat_u32(float f) {
    if (!(f > 0.0f)) {
        return 0;
    }
    if (f >= 4294967296.0f) {
        return 0xFFFFFFFFu;
    }
    return static_cast<std::uint32_t>(f);
}

// Slot 1 (`1664x936 @ 60 Hz`) of the title's 5-entry display mode table
// (`+0x615c0c0`). Repurposed for custom/ultrawide modes so `FUN_145c46eb0`
// finds an exact match while keeping `3840x2160` intact.
const Site CUSTOM_MODE{0x0615C0D0,
                       "display mode table slot 1 (ultrawide mode)",
                       {0x80, 0x06, 0x00, 0x00, 0xa8, 0x03, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}};

Bytes custom_mode_code(std::uint32_t width, std::uint32_t height) {
    Bytes c;
    le32(c, width);
    le32(c, height);
    le32(c, 60);
    le32(c, 1);
    return c;
}

// `+0x5e13216` inside `FUN_145e131e0`: `vmovss [DAT_148013340], xmm0` -
// overwrites true `width / height` aspect with a hardcoded 4:3/16:9 float.
// NOP-ing preserves true Hor+ aspect ratio for 21:9 / 32:9 monitors.
const Site ASPECT_SNAP{0x05E13216,
                       "ultrawide aspect-ratio snap (keep true Hor+ width/height)",
                       {0xc5, 0xfa, 0x11, 0x05, 0x22, 0x01, 0x20, 0x02}};

// `+0x247af25`: back-buffer pool leftover check (`jbe +1 ; int3` unless <= 2 MiB
// remains unused). Changed to `jmp +1` so single-plane ultrawide targets fit in
// the stock 64 MiB Series X pool without tripping `int3`.
const Site POOL_CHECK{0x0247AF25,
                      "back-buffer pool leftover check",
                      {0x48, 0x3d, 0xff, 0xff, 0x1f, 0x00, 0x76, 0x01, 0xcc}};

Bytes pool_check_code() {
    Bytes c = POOL_CHECK.bytes;
    c[6] = 0xeb; // jmp +1
    return c;
}

// `+0x1de410a..+0x1de4137`: UI root layout size (`+0x92d7924/+0x92d7928`).
// Set to `(output * 2160 / height)` (e.g. `5160x2160` at `3440x1440`) so HUD,
// phone screen, nearby missions, minimap, and pause map render at 4K vertical
// scale with unstretched 21:9 proportions (ReVIctory PR #49).
const Site UI_ROOT_SITE{0x01DE410A,
                        "UI root layout size",
                        {0x48, 0x8d, 0x86, 0x34, 0x01, 0x00, 0x00, 0x48, 0x81, 0xc6, 0x38, 0x01, 0x00, 0x00, 0x80,
                         0x3d, 0xd5, 0xf7, 0xb5, 0x08, 0x00, 0x49, 0x0f, 0x44, 0xc7, 0x49, 0x0f, 0x44, 0xf6, 0x8b,
                         0x00, 0x89, 0x05, 0xf5, 0x37, 0x4f, 0x07, 0x8b, 0x06, 0x89, 0x05, 0xf1, 0x37, 0x4f, 0x07}};

Bytes ui_root_code_impl(std::uint32_t width, std::uint32_t height) {
    Bytes c;
    std::uint32_t vals[2] = {width, height};
    for (std::size_t i = 0; i < 2; ++i) {
        extend(c, {0xc7, 0x05});
        extend(c, rel(detail::UI_ROOT_SIZE + 4 * i, UI_ROOT_SITE.at + c.size() + 8));
        le32(c, vals[i]);
    }
    c.resize(UI_ROOT_SITE.bytes.size(), 0x90);
    return c;
}

// Keep the screen map target sized to the output resolution (not the scaled UI
// root) so map blips stay aligned with the map geometry.
const Site MAP_SIZE_HEIGHT{0x01833FE3,
                           "screen map height from output",
                           {0xc5, 0xf2, 0x2a, 0x0d, 0x3d, 0x39, 0xaa, 0x07}};
const Site MAP_SIZE_WIDTH{0x01833FED,
                          "screen map width from output",
                          {0xc5, 0xfa, 0x2a, 0x05, 0x2f, 0x39, 0xaa, 0x07}};
const Site MAP_SIZE_CHECK{0x02A61641, "screen map size check against output", {0xff, 0x50, 0x30}};

Bytes repoint_load(const Site& site, std::size_t to) {
    Bytes c(site.bytes.begin(), site.bytes.begin() + 4);
    extend(c, rel(to, site.at + 8));
    return c;
}

// Pause-map cursor alignment sites (reticle, hover picking, waypoint clicks).
constexpr std::size_t MAP_CURSOR_SET_PROP = 0x023247B0;
constexpr std::size_t MAP_CURSOR_RSI_HELPER_OFF = 0x0b;
constexpr std::size_t MAP_CURSOR_RDI_HELPER_OFF = 0x15;
constexpr std::size_t MAP_CURSOR_RCX_XMM6_HELPER_OFF = 0x26;
constexpr std::size_t MAP_CURSOR_DATA_WH_OFF = 0x40;
constexpr std::size_t MAP_CURSOR_PX_TO_UI_OFF = 0x12;

const Site MAP_CURSOR_NORM{
    0x02324330,
    "pause-map cursor normalized getter and physical helpers",
    {0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x30, 0x48, 0x89, 0xcf, 0x48, 0x8b, 0x49, 0x30, 0x48, 0x89, 0xd6, 0xe8,
     0x7a, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x5c, 0x24, 0x28, 0x48, 0x89, 0xc1, 0x48, 0x89, 0xda, 0xe8, 0xea, 0x64,
     0xfb, 0xff, 0xc5, 0xfb, 0x10, 0x87, 0x40, 0x01, 0x00, 0x00, 0xc5, 0xfb, 0x10, 0x0b, 0xc5, 0xf8, 0x5e, 0xc1,
     0xc5, 0xf8, 0x13, 0x06, 0x48, 0x83, 0xc4, 0x30, 0x5b, 0x5f, 0x5e, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
     0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc}};
const Site MAP_CURSOR_NORM_TO_PX{
    0x02324770,
    "pause-map cursor norm-to-px and safezone UI transform",
    {0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x30, 0x4c, 0x89, 0xc6, 0x48, 0x89, 0xd7, 0xe8, 0x3e, 0xfc, 0xff, 0xff,
     0x48, 0x8d, 0x5c, 0x24, 0x28, 0x48, 0x89, 0xc1, 0x48, 0x89, 0xda, 0xe8, 0xae, 0x60, 0xfb, 0xff, 0xc5, 0xfb,
     0x10, 0x06, 0xc5, 0xfb, 0x10, 0x0b, 0xc5, 0xf0, 0x59, 0xc0, 0xc5, 0xf8, 0x13, 0x07, 0x48, 0x83, 0xc4, 0x30,
     0x5b, 0x5f, 0x5e, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc}};
const Site MAP_CURSOR_SET_UI{
    0x02324701,
    "pause-map cursor UI binding transform",
    {0xc5, 0xfa, 0x10, 0x0b, 0x48, 0x8d, 0xb7, 0x40, 0x01, 0x00, 0x00, 0x48, 0x89, 0xf1, 0xe8, 0x9c, 0x00, 0x00,
     0x00, 0xc5, 0xfa, 0x10, 0x4b, 0x04, 0x48, 0x8d, 0x8f, 0x44, 0x01, 0x00, 0x00, 0xe8, 0x8b, 0x00, 0x00, 0x00}};
const Site MAP_CURSOR_PASS_PHYS{0x0232474A, "pause-map cursor physical handoff", {0xc5, 0xfb, 0x10, 0x06}};
const Site MAP_CURSOR_GET_PHYS{0x023240FA,
                               "pause-map cursor physical getter",
                               {0xc5, 0xfb, 0x10, 0x87, 0x40, 0x01, 0x00, 0x00}};
const Site MAP_CURSOR_UNPROJECT_PHYS{0x02324F1D,
                                     "pause-map cursor physical unproject",
                                     {0xc5, 0xfb, 0x10, 0x87, 0x40, 0x01, 0x00, 0x00}};
const Site MAP_CURSOR_HOVER_PHYS{0x02322FEC,
                                 "pause-map cursor physical hover",
                                 {0xc5, 0xfb, 0x10, 0x86, 0x40, 0x01, 0x00, 0x00}};
const Site MAP_CURSOR_MARKER_PHYS{0x0232415D,
                                  "pause-map cursor physical marker click",
                                  {0xc5, 0xfb, 0x10, 0xb1, 0x40, 0x01, 0x00, 0x00}};

Bytes map_cursor_norm_code_impl(std::uint32_t width, std::uint32_t height) {
    std::size_t at = MAP_CURSOR_NORM.at;
    std::size_t data_wh = at + MAP_CURSOR_DATA_WH_OFF;
    Bytes c;
    c.reserve(MAP_CURSOR_NORM.bytes.size());
    extend(c, {0x48, 0x8b, 0x81, 0xa8, 0x00, 0x00, 0x00}); // mov rax, [rcx+0xa8]
    extend(c, {0x48, 0x89, 0x02});                         // mov [rdx], rax
    c.push_back(0xc3);                                     // ret
    assert(c.size() == MAP_CURSOR_RSI_HELPER_OFF);
    extend(c, {0xc5, 0xfb, 0x10, 0x86, 0xa8, 0x00, 0x00, 0x00}); // vmovsd xmm0, [rsi+0xa8]
    extend(c, {0xeb, 0x08});                                     // jmp +8
    assert(c.size() == MAP_CURSOR_RDI_HELPER_OFF);
    extend(c, {0xc5, 0xfb, 0x10, 0x87, 0xa8, 0x00, 0x00, 0x00}); // vmovsd xmm0, [rdi+0xa8]
    extend(c, {0xc5, 0xf8, 0x59, 0x05});                         // vmulps xmm0, xmm0, [rip+data_wh]
    extend(c, rel(data_wh, at + c.size() + 4));
    c.push_back(0xc3); // ret
    assert(c.size() == MAP_CURSOR_RCX_XMM6_HELPER_OFF);
    extend(c, {0xc5, 0xfb, 0x10, 0xb1, 0xa8, 0x00, 0x00, 0x00}); // vmovsd xmm6, [rcx+0xa8]
    extend(c, {0xc5, 0xc8, 0x59, 0x35});                         // vmulps xmm6, xmm6, [rip+data_wh]
    extend(c, rel(data_wh, at + c.size() + 4));
    c.push_back(0xc3); // ret
    assert(c.size() <= MAP_CURSOR_DATA_WH_OFF);
    c.resize(MAP_CURSOR_DATA_WH_OFF, 0xcc);
    lef32(c, static_cast<float>(width));
    lef32(c, static_cast<float>(height));
    lef32(c, 0.0f);
    lef32(c, 0.0f);
    assert(c.size() == MAP_CURSOR_NORM.bytes.size());
    return c;
}

Bytes map_cursor_norm_to_px_code_impl(float inv_scale, float off_x, float off_y) {
    std::size_t at = MAP_CURSOR_NORM_TO_PX.at;
    std::size_t data_wh_target = MAP_CURSOR_NORM.at + MAP_CURSOR_DATA_WH_OFF;
    std::size_t data_scale = at + 0x30;
    std::size_t data_off = at + 0x38;
    Bytes c;
    c.reserve(MAP_CURSOR_NORM_TO_PX.bytes.size());
    extend(c, {0xc4, 0xc1, 0x7b, 0x10, 0x00}); // vmovsd xmm0, [r8]
    extend(c, {0xc5, 0xf8, 0x59, 0x05});       // vmulps xmm0, xmm0, [rip+data_wh_target]
    extend(c, rel(data_wh_target, at + c.size() + 4));
    extend(c, {0xc5, 0xfb, 0x11, 0x02}); // vmovsd [rdx], xmm0
    c.push_back(0xc3);                   // ret
    assert(c.size() == MAP_CURSOR_PX_TO_UI_OFF);
    extend(c, {0xc5, 0xfb, 0x10, 0x0b}); // vmovsd xmm1, [rbx]
    extend(c, {0xc5, 0xf0, 0x59, 0x0d}); // vmulps xmm1, xmm1, [rip+data_scale]
    extend(c, rel(data_scale, at + c.size() + 4));
    extend(c, {0xc5, 0xfb, 0x10, 0x15}); // vmovsd xmm2, [rip+data_off]
    extend(c, rel(data_off, at + c.size() + 4));
    extend(c, {0xc5, 0xf0, 0x58, 0xca});       // vaddps xmm1, xmm1, xmm2
    extend(c, {0xc5, 0xfb, 0x11, 0x4b, 0xf8}); // vmovsd [rbx-8], xmm1
    c.push_back(0xc3);                         // ret
    assert(c.size() == 0x30);
    lef32(c, inv_scale);
    lef32(c, inv_scale);
    lef32(c, off_x);
    lef32(c, off_y);
    assert(c.size() == MAP_CURSOR_NORM_TO_PX.bytes.size());
    return c;
}

Bytes map_cursor_set_ui_code_impl() {
    std::size_t at = MAP_CURSOR_SET_UI.at;
    std::size_t px_to_ui = MAP_CURSOR_NORM_TO_PX.at + MAP_CURSOR_PX_TO_UI_OFF;
    Bytes c;
    c.reserve(MAP_CURSOR_SET_UI.bytes.size());
    c.push_back(0xe8);
    extend(c, rel(px_to_ui, at + c.size() + 4));
    extend(c, {0x48, 0x8d, 0xb7, 0x40, 0x01, 0x00, 0x00}); // lea rsi, [rdi+0x140]
    extend(c, {0x48, 0x89, 0xf1});                         // mov rcx, rsi
    c.push_back(0xe8);
    extend(c, rel(MAP_CURSOR_SET_PROP, at + c.size() + 4));
    extend(c, {0xc5, 0xfa, 0x10, 0x4b, 0xfc}); // vmovss xmm1, [rbx-4]
    extend(c, {0x48, 0x8d, 0x4e, 0x04});       // lea rcx, [rsi+4]
    c.push_back(0xe8);
    extend(c, rel(MAP_CURSOR_SET_PROP, at + c.size() + 4));
    c.resize(MAP_CURSOR_SET_UI.bytes.size(), 0x90);
    return c;
}

Bytes map_cursor_call_phys_code(std::size_t site_at, std::size_t helper_target) {
    Bytes c;
    c.push_back(0xe8);
    extend(c, rel(helper_target, site_at + 5));
    extend(c, {0x90, 0x90, 0x90});
    return c;
}

bool apply_site(std::size_t base, const Site& site, const Bytes& replacement) {
    // The mapped retail image, before any title thread runs; `patch` verifies
    // the exact expected bytes before writing.
    auto r = loader::patch(base + site.at, site.bytes, replacement);
    if (r) {
        logging::info(TARGET, "ultrawide: patched {} at title+{:#x}", site.what, site.at);
        return true;
    }
    logging::warn(TARGET, "ultrawide: {} at title+{:#x} not patched: {}", site.what, site.at, r.error().message());
    return false;
}

} // namespace

bool is_non_16_9(std::uint32_t w, std::uint32_t h) {
    if (w == 0 || h == 0) {
        return false;
    }
    double aspect = static_cast<double>(w) / static_cast<double>(h);
    return std::fabs(aspect - (16.0 / 9.0)) > 0.02;
}

namespace detail {

std::vector<std::uint8_t> ui_root_code(std::uint32_t width, std::uint32_t height) {
    return ui_root_code_impl(width, height);
}

bool map_cursor_ui_transform(std::uint32_t width, std::uint32_t height, float& inv_scale, float& off_x, float& off_y) {
    float scale = std::fmin(static_cast<float>(width) / 3840.0f, static_cast<float>(height) / 2160.0f);
    float inv = 1.0f / scale;
    float ox = 1920.0f - static_cast<float>(width) * 0.5f * inv;
    float oy = 1080.0f - static_cast<float>(height) * 0.5f * inv;
    if (std::fabs(inv - 1.0f) <= 1e-4f && std::fabs(ox) <= 1e-2f && std::fabs(oy) <= 1e-2f) {
        return false;
    }
    inv_scale = inv;
    off_x = ox;
    off_y = oy;
    return true;
}

std::vector<std::uint8_t> map_cursor_norm_code(std::uint32_t width, std::uint32_t height) {
    return map_cursor_norm_code_impl(width, height);
}
std::vector<std::uint8_t> map_cursor_norm_to_px_code(float inv_scale, float off_x, float off_y) {
    return map_cursor_norm_to_px_code_impl(inv_scale, off_x, off_y);
}
std::vector<std::uint8_t> map_cursor_set_ui_code() { return map_cursor_set_ui_code_impl(); }
std::vector<std::uint8_t> map_size_height_repoint() { return repoint_load(MAP_SIZE_HEIGHT, OUTPUT_HEIGHT_KEPT); }
std::vector<std::uint8_t> map_size_width_repoint() { return repoint_load(MAP_SIZE_WIDTH, OUTPUT_WIDTH_KEPT); }
std::size_t ui_root_site_at() { return UI_ROOT_SITE.at; }
std::size_t ui_root_site_len() { return UI_ROOT_SITE.bytes.size(); }
std::size_t map_cursor_norm_len() { return MAP_CURSOR_NORM.bytes.size(); }
std::size_t map_cursor_norm_to_px_len() { return MAP_CURSOR_NORM_TO_PX.bytes.size(); }
std::size_t map_cursor_set_ui_len() { return MAP_CURSOR_SET_UI.bytes.size(); }

} // namespace detail

std::vector<Site> stock_sites() {
    return {CUSTOM_MODE,         ASPECT_SNAP,       POOL_CHECK,         UI_ROOT_SITE,
            MAP_SIZE_HEIGHT,     MAP_SIZE_WIDTH,    MAP_SIZE_CHECK,     MAP_CURSOR_NORM,
            MAP_CURSOR_NORM_TO_PX, MAP_CURSOR_SET_UI, MAP_CURSOR_PASS_PHYS, MAP_CURSOR_GET_PHYS,
            MAP_CURSOR_UNPROJECT_PHYS, MAP_CURSOR_HOVER_PHYS, MAP_CURSOR_MARKER_PHYS};
}

void apply(std::size_t base, bool series_s, std::uint32_t w, std::uint32_t h) {
    std::size_t ok = 0;
    std::size_t total = 0;
    auto run = [&](const Site& site, const Bytes& code) {
        ++total;
        if (apply_site(base, site, code)) {
            ++ok;
        }
    };

    run(CUSTOM_MODE, custom_mode_code(w, h));
    run(ASPECT_SNAP, Bytes(ASPECT_SNAP.bytes.size(), 0x90));
    run(POOL_CHECK, pool_check_code());

    if (!series_s && h < 2160) {
        float rs = 2160.0f / static_cast<float>(h);
        std::uint32_t rw = sat_u32(std::roundf(static_cast<float>(w) * rs)) & ~1u;
        std::uint32_t rh = sat_u32(std::roundf(static_cast<float>(h) * rs)) & ~1u;
        run(UI_ROOT_SITE, ui_root_code_impl(rw, rh));
        run(MAP_SIZE_HEIGHT, repoint_load(MAP_SIZE_HEIGHT, detail::OUTPUT_HEIGHT_KEPT));
        run(MAP_SIZE_WIDTH, repoint_load(MAP_SIZE_WIDTH, detail::OUTPUT_WIDTH_KEPT));
        run(MAP_SIZE_CHECK, Bytes{0xff, 0x50, 0x18});
    }

    float inv_scale = 0, off_x = 0, off_y = 0;
    if (!series_s && detail::map_cursor_ui_transform(w, h, inv_scale, off_x, off_y)) {
        std::size_t rdi_helper = MAP_CURSOR_NORM.at + MAP_CURSOR_RDI_HELPER_OFF;
        std::size_t rsi_helper = MAP_CURSOR_NORM.at + MAP_CURSOR_RSI_HELPER_OFF;
        std::size_t rcx_xmm6_helper = MAP_CURSOR_NORM.at + MAP_CURSOR_RCX_XMM6_HELPER_OFF;
        run(MAP_CURSOR_NORM, map_cursor_norm_code_impl(w, h));
        run(MAP_CURSOR_NORM_TO_PX, map_cursor_norm_to_px_code_impl(inv_scale, off_x, off_y));
        run(MAP_CURSOR_SET_UI, map_cursor_set_ui_code_impl());
        run(MAP_CURSOR_PASS_PHYS, Bytes{0xc5, 0xfb, 0x10, 0x03});
        run(MAP_CURSOR_GET_PHYS, map_cursor_call_phys_code(MAP_CURSOR_GET_PHYS.at, rdi_helper));
        run(MAP_CURSOR_UNPROJECT_PHYS, map_cursor_call_phys_code(MAP_CURSOR_UNPROJECT_PHYS.at, rdi_helper));
        run(MAP_CURSOR_HOVER_PHYS, map_cursor_call_phys_code(MAP_CURSOR_HOVER_PHYS.at, rsi_helper));
        run(MAP_CURSOR_MARKER_PHYS, map_cursor_call_phys_code(MAP_CURSOR_MARKER_PHYS.at, rcx_xmm6_helper));
    }

    println("ultrawide      Hor+ {}x{} patches applied ({}/{} sites)", w, h, ok, total);
}

void ui_pool_for_resolution(std::string_view hash, std::size_t base, bool series_s,
                            std::uint32_t w, std::uint32_t h) {
    constexpr std::string_view retail = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93";
    if (hash != retail) {
        return;
    }
    if (is_non_16_9(w, h)) {
        apply(base, series_s, w, h);
        return;
    }
    if ((!series_s && w == 3840 && h == 2160) || (series_s && w == 1920 && h == 1080)) {
        return;
    }
    constexpr std::array<std::uint8_t, 5> stock_s{0xB8, 0, 0, 0x20, 0x05};
    constexpr std::array<std::uint8_t, 5> stock_x{0xB9, 0, 0, 0, 0x04};
    const auto& stock = series_s ? stock_s : stock_x;
    const std::size_t rva = series_s ? 0x0247AD45 : 0x0247AD4A;
    auto pool = ui_pool_bytes_for(w, h);
    Bytes code{stock.front()};
    le32(code, pool);
    constexpr std::string_view target = "larp::hooks";
    if (auto result = loader::patch(base + rva, stock, code)) {
        logging::info(target, {logging::field("width", w), logging::field("height", h),
                               logging::field("pool_mb", pool >> 20)},
                      "hook: UI memory pool patched for custom resolution");
        println("resolution     UI memory pool adjusted to {} MiB for {}x{}", pool >> 20, w, h);
    } else {
        logging::warn(target, "hook: UI pool at title+{:#x} not patched: {}", rva, result.error().message());
    }
}

} // namespace larp::app::ultrawide
