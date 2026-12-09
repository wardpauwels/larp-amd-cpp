// C++ port of crates/larp-game/src/settings.rs.
#include "larp/game/settings.hpp"

namespace larp::game::settings {

std::optional<std::string_view> Target::layer_default() const {
    switch (tag) {
        case Tag::Field:
        case Tag::OutputSize:
            return std::nullopt;
        case Tag::Upscaler:
            return "DLSS where the card has it, else FSR";
        case Tag::UpscalerScale:
            return "performance";
        case Tag::Sharpening:
            return "off";
        case Tag::Exposure:
            return "0.0 EV";
        case Tag::Borderless:
            return "as the window is (Alt+Enter switches)";
        case Tag::Reflex:
            return "on";
        case Tag::AntiLag2:
            return "off";
        case Tag::FrameGeneration:
            return "off";
        case Tag::FrameGenerator:
            return "DLSS where the card has it, else FSR";
        case Tag::TextureDetail:
            return "full";
        case Tag::Language:
            return "English";
        case Tag::FirstPerson:
            return "off";
        case Tag::DarnerMouse:
            return "off";
    }
    return std::nullopt;
}

std::pair<uint32_t, uint32_t> size_of(double v) {
    // Rust's `as u64` saturates, and a negative or NaN value becomes 0.
    const uint64_t n = !(v > 0.0) ? 0 : (v >= 18446744073709551616.0 ? UINT64_MAX : uint64_t(v));
    return {uint32_t(n >> 16), uint32_t(n & 0xFFFF)};
}

namespace {

constexpr Choice c(std::string_view text, double value) {
    return {text, value};
}

const std::vector<Choice> SWITCH = {c("off", 0.0), c("on", 1.0)};
// The title's quality levels (its enum table 0x146D70D18 also has Custom 4
// and Special 5, which are not offered).
const std::vector<Choice> QUALITY = {c("low", 0.0), c("medium", 1.0), c("high", 2.0), c("ultra", 3.0)};

constexpr Target field(size_t at, Kind kind) {
    return Target::field(at, kind);
}

Setting untested(std::string_view key, std::string_view label, std::string_view about, size_t at, Kind kind,
                 std::vector<Choice> choices, When when) {
    return Setting{key, Page::Untested, label, about, field(at, kind), std::move(choices), when, std::nullopt};
}

}  // namespace

const std::vector<Setting> SETTINGS = {
    Setting{
        .key = "language",
        .page = Page::Picture,
        .label = "Language",
        .about = "Display language for the menu, performance overlay and advisor. Takes effect immediately.",
        .target = Target::plain(Target::Tag::Language),
        .choices = {
            c("en", 0.0),
            c("de", 1.0),
            c("fr", 2.0),
            c("pl", 3.0),
            c("tr", 4.0),
            c("zh-CN", 5.0),
            c("zh-TW", 6.0),
        },
        .when = When::now(),
        .env = "LARP_LANGUAGE",
    },
    Setting{
        .key = "resolution",
        .page = Page::Picture,
        .label = "Resolution",
        .about = "Output size the title renders at: its window, its back buffers and the targets sized from the output (the render size is a part of it).",
        // video.resolutionFullscreen: frame_settings_fill_device_cfg copies
        // it into the device config and takes the mode of that size from
        // the title's own fixed list (these five sizes; one not in it
        // becomes a listed one there, while the frame resets take the
        // setting as it is). rdev_init makes the window and the back
        // buffers at the config's size, once; nothing makes the back
        // buffers again for a changed size.
        .target = Target::output_size(0x654, 0x658),
        .choices = {
            c("3840x2160", size(3840, 2160)),
            c("5120x1440", size(5120, 1440)),
            c("3840x1600", size(3840, 1600)),
            c("3440x1440", size(3440, 1440)),
            c("2560x1440", size(2560, 1440)),
            c("2560x1080", size(2560, 1080)),
            c("1920x1080", size(1920, 1080)),
            c("1664x936", size(1664, 936)),
            c("1280x720", size(1280, 720)),
        },
        .when = When::start("the title makes its window and back buffers at this size once, at start"),
        .env = "LARP_RESOLUTION",
    },
    Setting{
        .key = "frame_rate",
        .page = Page::Picture,
        .label = "Frame-rate cap",
        .about = "Frames a second the title aims for: the frame interval it asks for and the least step of its game clock.",
        // video.frameRateLimit: frame_settings_apply_display_q makes the
        // target interval and the game timer's least step from it at
        // every apply.
        .target = field(0x660, Kind::U32),
        .choices = {c("30", 30.0), c("40", 40.0), c("60", 60.0)},
        .when = When::now(),
        .env = "LARP_FRAME_RATE",
    },
    Setting{
        .key = "upscaler",
        .page = Page::Picture,
        .label = "Upscaler",
        .about = "What upscales the picture: NVIDIA DLSS, or AMD FSR (FSR 4 on the AMD cards that have it, else FSR 3.1), in place of the title's own, which renders at two thirds of the output size (off).",
        .target = Target::plain(Target::Tag::Upscaler),
        .choices = {c("off", 0.0), c("dlss", 1.0), c("fsr", 2.0)},
        .when = When::reset(),
        .env = "LARP_UPSCALER",
    },
    Setting{
        .key = "upscaler_mode",
        .page = Page::Picture,
        .label = "Upscaler mode",
        .about = "Render size while DLSS or FSR upscales, each side as a part of the output's: native 1 (the upscaler only smooths edges: FSR native AA, DLAA), quality 0.667, balanced 0.58, performance 0.5, ultra performance 0.333, to the nearest multiple of 16 pixels.",
        .target = Target::plain(Target::Tag::UpscalerScale),
        .choices = {
            c("native", 1.0),
            c("quality", 2.0 / 3.0),
            c("balanced", 0.58),
            c("performance", 0.5),
            c("ultra performance", 1.0 / 3.0),
        },
        .when = When::reset(),
        .env = "LARP_UPSCALER_SCALE",
    },
    Setting{
        .key = "upscaler_sharpening",
        .page = Page::Picture,
        .label = "Upscaler sharpening",
        .about = "Sharpening of the upscaled picture: FSR's own under FSR, NVIDIA Image Scaling's under DLSS, none with the title's own upscaler. The title's own sharpening never runs with an upscaler.",
        .target = Target::plain(Target::Tag::Sharpening),
        .choices = {
            c("off", 0.0),
            c("0.1", 0.1),
            c("0.2", 0.2),
            c("0.3", 0.3),
            c("0.4", 0.4),
            c("0.5", 0.5),
            c("0.6", 0.6),
            c("0.7", 0.7),
            c("0.8", 0.8),
            c("0.9", 0.9),
            c("1", 1.0),
        },
        .when = When::now(),
        .env = "LARP_SHARPENING",
    },
    Setting{
        .key = "exposure",
        .page = Page::Picture,
        .label = "Exposure (EV)",
        .about = "Live brightness offset in EV for the finished picture (-2.0 to +2.0 EV). Works immediately without restarting.",
        .target = Target::plain(Target::Tag::Exposure),
        .choices = {
            c("-2.0", -2.0),
            c("-1.5", -1.5),
            c("-1.0", -1.0),
            c("-0.75", -0.75),
            c("-0.5", -0.5),
            c("-0.25", -0.25),
            c("0.0", 0.0),
            c("+0.25", 0.25),
            c("+0.5", 0.5),
            c("+0.75", 0.75),
            c("+1.0", 1.0),
            c("+1.5", 1.5),
            c("+2.0", 2.0),
        },
        .when = When::now(),
        .env = "LARP_EXPOSURE",
    },
    Setting{
        .key = "borderless",
        .page = Page::Picture,
        .label = "Borderless fullscreen",
        .about = "The window as a borderless one over its whole monitor (on), or a window with its frame (off). Alt+Enter switches too.",
        .target = Target::plain(Target::Tag::Borderless),
        .choices = {c("off", 0.0), c("on", 1.0)},
        .when = When::now(),
        .env = "LARP_BORDERLESS",
    },
    Setting{
        .key = "frame_generation",
        .page = Page::Picture,
        .label = "Frame generation",
        .about = "Pictures generated between the title's frames: one, two or three to each (2x to 4x; FSR makes one). Needs DLSS or FSR upscaling.",
        .target = Target::plain(Target::Tag::FrameGeneration),
        .choices = {c("off", 0.0), c("2x", 1.0), c("3x", 2.0), c("4x", 3.0)},
        .when = When::now(),
        .env = "LARP_FRAME_GENERATION",
    },
    Setting{
        .key = "frame_generator",
        .page = Page::Picture,
        .label = "Frame generator",
        .about = "What generates the pictures between the title's frames: NVIDIA DLSS frame generation, or AMD FSR's. Either works with either upscaler.",
        .target = Target::plain(Target::Tag::FrameGenerator),
        .choices = {c("dlss", 1.0), c("fsr", 2.0)},
        .when = When::now(),
        .env = "LARP_FRAME_GENERATOR",
    },
    Setting{
        .key = "reflex",
        .page = Page::Picture,
        .label = "NVIDIA Reflex",
        .about = "The driver starts each frame's game tick as late as the card can take the frame, so what the pad does shows sooner. Boost also holds the card at its highest clock. NVIDIA cards.",
        .target = Target::plain(Target::Tag::Reflex),
        .choices = {c("off", 0.0), c("on", 1.0), c("boost", 2.0)},
        .when = When::now(),
        .env = "LARP_REFLEX",
    },
    Setting{
        .key = "antilag2",
        .page = Page::Picture,
        .label = "AMD Anti-Lag 2",
        .about = "The driver starts each frame's game tick as late as the card can take the frame, so what the pad does shows sooner. AMD cards. Off by itself while frame generation runs.",
        .target = Target::plain(Target::Tag::AntiLag2),
        .choices = {c("off", 0.0), c("on", 1.0)},
        .when = When::now(),
        .env = "LARP_ANTILAG2",
    },
    Setting{
        .key = "texture_detail",
        .page = Page::Picture,
        .label = "Texture detail",
        .about = "Streamed textures one or two levels coarser than the title asks for, at every distance: each level down takes about three quarters off the nearest textures' memory on the card. For a card whose memory fills (the VRAM row of the panel, F9).",
        .target = Target::plain(Target::Tag::TextureDetail),
        .choices = {c("full", 0.0), c("1 level down", 1.0), c("2 levels down", 2.0)},
        .when = When::now(),
        .env = "LARP_TEXTURE_DETAIL",
    },
    Setting{
        .key = "first_person",
        .page = Page::Picture,
        .label = "First-person view",
        .about = "The view from the character's eyes, on foot and driving (the title has it, no control of its reaches it). F7 switches it too. Game build 1.0.2.1 only.",
        .target = Target::plain(Target::Tag::FirstPerson),
        .choices = SWITCH,
        .when = When::now(),
        .env = "LARP_FIRST_PERSON",
    },
    Setting{
        .key = "darner_mouse",
        .page = Page::Picture,
        .label = "Mouse and keyboard (Darner)",
        .about = "The mouse turns the camera 1:1 and keys come from bindings.ini (Darner's format). Click into the window to capture the mouse; F6 lets it go; [ and ] change the sensitivity. Off: the mouse turns the right stick as before.",
        .target = Target::plain(Target::Tag::DarnerMouse),
        .choices = SWITCH,
        .when = When::now(),
        .env = "LARP_MNK",
    },
    Setting{
        .key = "scaling_mode",
        .page = Page::Picture,
        .label = "Render scale (title's)",
        .about = "The title's own render size as a part of the output size; while DLSS or FSR upscales its size is used instead.",
        // advancedGraphics.scalingMode: frame_render_ratio_by_mode_q.
        .target = field(0x594, Kind::I32),
        .choices = {
            c("1/1", 0.0),
            c("1/2", 1.0),
            c("2/3", 2.0),
            c("3/4", 3.0),
            c("4/5", 4.0),
            c("5/6", 5.0),
            c("7/8", 6.0),
            c("9/10", 7.0),
            c("11/12", 8.0),
            c("14/15", 9.0),
            c("29/30", 10.0),
        },
        .when = When::reset(),
        .env = std::nullopt,
    },
    Setting{
        .key = "taa",
        .page = Page::Picture,
        .label = "Temporal anti-aliasing",
        .about = "The title's temporal anti-aliasing: 0 turns it off, above 0 on (1 is the title's default; automatically 0 when DLSS, FSR, or DittoSR is active unless overridden here or by LARP_KEEP_GAME_TAA=1).",
        // graphics.taa: frame_settings_apply_sharpen_taa_fsr (> 0, == 1).
        .target = field(0x4CC, Kind::I32),
        .choices = {c("0", 0.0), c("1", 1.0), c("2", 2.0)},
        .when = When::reset(),
        .env = std::nullopt,
    },
    Setting{
        .key = "motion_blur",
        .page = Page::Picture,
        .label = "Motion blur",
        .about = "The title's motion blur.",
        // advancedGraphics.motionBlur: frame_settings_apply_motion_blur.
        .target = field(0x56C, Kind::Bool),
        .choices = SWITCH,
        .when = When::reset(),
        .env = std::nullopt,
    },
    Setting{
        .key = "motion_blur_limit",
        .page = Page::Picture,
        .label = "Motion blur limit",
        .about = "Longest blur, the limit of the motion blur's length (the title's default is 16).",
        // advancedGraphics.motionBlurLimit: read every frame by
        // frame_settings_apply_motion_blur.
        .target = field(0x570, Kind::F32),
        .choices = {c("4", 4.0), c("8", 8.0), c("12", 12.0), c("16", 16.0), c("24", 24.0), c("32", 32.0)},
        .when = When::now(),
        .env = std::nullopt,
    },
    Setting{
        .key = "motion_blur_scale",
        .page = Page::Picture,
        .label = "Motion blur scale",
        .about = "Strength of the motion blur, a factor on its length (the title's default is 1).",
        .target = field(0x574, Kind::F32),
        .choices = {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0)},
        .when = When::now(),
        .env = std::nullopt,
    },
    Setting{
        .key = "gamma",
        .page = Page::Picture,
        .label = "Gamma",
        .about = "The picture's gamma, 2.4 at the title's default of 15 (gamma x 0.0533 + 1.6).",
        // graphics.gamma: frame_render_settings_init_q at the renderer's
        // start, and frame_settings_listener_gamma_q, a listener of the
        // settings manager's, at every apply that changes it.
        .target = field(0x490, Kind::U32),
        .choices = {
            c("0", 0.0), c("1", 1.0), c("2", 2.0), c("3", 3.0), c("4", 4.0), c("5", 5.0), c("6", 6.0), c("7", 7.0),
            c("8", 8.0), c("9", 9.0), c("10", 10.0), c("11", 11.0), c("12", 12.0), c("13", 13.0), c("14", 14.0),
            c("15", 15.0), c("16", 16.0), c("17", 17.0), c("18", 18.0), c("19", 19.0), c("20", 20.0), c("21", 21.0),
            c("22", 22.0), c("23", 23.0), c("24", 24.0), c("25", 25.0), c("26", 26.0), c("27", 27.0), c("28", 28.0),
            c("29", 29.0), c("30", 30.0),
        },
        .when = When::now(),
        .env = std::nullopt,
    },
    Setting{
        .key = "sync_interval",
        .page = Page::Picture,
        .label = "Sync interval",
        .about = "Display refreshes a frame; it sets the frame rate only while the frame-rate cap is 0.",
        // video.vSync: frame_settings_target_fps.
        .target = field(0x664, Kind::U32),
        .choices = {c("1", 1.0), c("2", 2.0), c("3", 3.0), c("4", 4.0)},
        .when = When::reset(),
        .env = std::nullopt,
    },
    untested("desired_fps", "Desired frame rate", "A frame rate the title keeps beside the cap; no reader of it was found.", 0x49c, Kind::U32, {c("30", 30.0), c("40", 40.0), c("60", 60.0)}, When::now()),
    untested("directional_shadow_quality", "Sun shadow quality", "Quality of the sun's shadows.", 0x4a0, Kind::I32, QUALITY, When::reset()),
    untested("global_illumination_quality", "Global illumination quality", "Quality of the global illumination.", 0x4a8, Kind::I32, QUALITY, When::reset()),
    untested("graphics_quality_preset", "Graphics quality preset", "The title's graphics preset number; no reader of it was found.", 0x4ac, Kind::F32, {c("0", 0.0), c("1", 1.0), c("2", 2.0), c("3", 3.0)}, When::now()),
    untested("lighting_quality", "Lighting quality", "Quality of the lighting.", 0x4b4, Kind::I32, QUALITY, When::now()),
    untested("local_shadow_quality", "Local shadow quality", "Quality of the shadows of local lights.", 0x4b8, Kind::I32, QUALITY, When::reset()),
    untested("mirror_quality", "Mirror quality", "Quality of mirror reflections.", 0x4bc, Kind::I32, QUALITY, When::reset()),
    untested("particle_quality", "Particle quality", "Quality of particles.", 0x4c0, Kind::I32, QUALITY, When::now()),
    untested("reflection_quality", "Reflection quality", "Quality of reflections.", 0x4c4, Kind::I32, QUALITY, When::reset()),
    untested("subsurface_scatter_quality", "Subsurface scattering", "Quality of subsurface scattering (skin and the like).", 0x4c8, Kind::I32, QUALITY, When::reset()),
    untested("tessellation", "Tessellation", "Tessellation level.", 0x4d0, Kind::I32, QUALITY, When::now()),
    untested("texture_quality", "Texture quality", "Texture quality; no reader of it was found.", 0x4d4, Kind::I32, QUALITY, When::now()),
    untested("volumetrics_quality", "Volumetrics quality", "Quality of volumetric effects (fog, light shafts).", 0x4d8, Kind::I32, QUALITY, When::now()),
    untested("water_quality", "Water quality", "Quality of water.", 0x4dc, Kind::I32, QUALITY, When::now()),
    untested("async_compute_enabled", "Asynchronous compute", "Lets the title run work on its asynchronous compute queue.", 0x4f0, Kind::Bool, SWITCH, When::now()),
    untested("alpha_transmission", "Light through thin surfaces", "Quality of light through thin surfaces (leaves, cloth).", 0x4f4, Kind::I32, QUALITY, When::now()),
    untested("bvh_quality", "Ray-tracing structure quality", "Quality of the ray-tracing structures.", 0x4f8, Kind::I32, QUALITY, When::now()),
    untested("damage_models_enabled", "Damage models", "Damage models of vehicles and objects.", 0x4fc, Kind::Bool, SWITCH, When::now()),
    untested("decal_quality", "Decal quality", "Quality of decals.", 0x500, Kind::I32, QUALITY, When::now()),
    untested("decoration_resolution_shift", "Decoration texture shift", "Resolution of decoration textures, as a power-of-two shift down.", 0x504, Kind::I32, {c("0", 0.0), c("1", 1.0), c("2", 2.0), c("3", 3.0)}, When::reset()),
    untested("deepsurface_quality", "Deep surface quality", "Quality of deep surfaces (snow, mud, sand that deforms).", 0x508, Kind::I32, QUALITY, When::reset()),
    untested("directional_screen_space_shadow_quality", "Sun screen-space shadows", "Quality of the sun's screen-space shadows.", 0x50c, Kind::F32, {c("0", 0.0), c("1", 1.0), c("2", 2.0), c("3", 3.0)}, When::now()),
    untested("fur_display_quality", "Fur display quality", "Quality of fur.", 0x514, Kind::I32, QUALITY, When::now()),
    untested("grass_lod", "Grass detail distance", "Distance scale of grass detail.", 0x518, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("hair_gpu_memory_budget", "Hair memory budget", "Memory budget of hair on the card.", 0x51c, Kind::I32, QUALITY, When::now()),
    untested("hair_simulation_quality", "Hair simulation quality", "Quality of the hair simulation.", 0x520, Kind::I32, QUALITY, When::now()),
    untested("lod_scale", "Object detail distance", "Distance scale of object detail.", 0x524, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("tex_lod_scale_global", "Texture distance, all", "Texture detail distance scale, all textures.", 0x528, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("tex_lod_scale_mat_high", "Texture distance, high mat.", "Texture detail distance scale, high-detail materials.", 0x52c, Kind::F32, {c("0.0625", 0.0625), c("0.125", 0.125), c("0.1875", 0.1875), c("0.25", 0.25), c("0.375", 0.375), c("0.5", 0.5), c("1", 1.0)}, When::now()),
    untested("tex_lod_scale_mat_med", "Texture distance, medium mat.", "Texture detail distance scale, medium-detail materials.", 0x530, Kind::F32, {c("0.125", 0.125), c("0.25", 0.25), c("0.375", 0.375), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("2", 2.0)}, When::now()),
    untested("tex_lod_scale_mat_low", "Texture distance, low mat.", "Texture detail distance scale, low-detail materials.", 0x534, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("tex_lod_scale_buildings", "Texture distance, buildings", "Texture detail distance scale, buildings.", 0x538, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("tex_lod_scale_objects", "Texture distance, objects", "Texture detail distance scale, objects.", 0x53c, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("tex_lod_scale_hd", "Texture distance, HD models", "Texture detail distance scale, high-detail models.", 0x540, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("tex_lod_scale_orphan_hd", "Texture distance, lone HD", "Texture detail distance scale, high-detail models without a parent.", 0x544, Kind::F32, {c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("tex_lod_scale_lod", "Texture distance, distant", "Texture detail distance scale, distant models.", 0x548, Kind::F32, {c("0.5", 0.5), c("1", 1.0), c("1.5", 1.5), c("2", 2.0), c("3", 3.0), c("4", 4.0), c("8", 8.0)}, When::now()),
    untested("tex_lod_scale_slod1", "Texture distance, far 1", "Texture detail distance scale, far models, level 1.", 0x54c, Kind::F32, {c("1", 1.0), c("2", 2.0), c("3", 3.0), c("4", 4.0), c("6", 6.0), c("8", 8.0), c("16", 16.0)}, When::now()),
    untested("tex_lod_scale_slod2", "Texture distance, far 2", "Texture detail distance scale, far models, level 2.", 0x550, Kind::F32, {c("2", 2.0), c("4", 4.0), c("6", 6.0), c("8", 8.0), c("12", 12.0), c("16", 16.0), c("32", 32.0)}, When::now()),
    untested("tex_lod_scale_slod3", "Texture distance, far 3", "Texture detail distance scale, far models, level 3.", 0x554, Kind::F32, {c("4", 4.0), c("8", 8.0), c("12", 12.0), c("16", 16.0), c("24", 24.0), c("32", 32.0), c("64", 64.0)}, When::now()),
    untested("tex_lod_scale_slod4", "Texture distance, far 4", "Texture detail distance scale, far models, level 4.", 0x558, Kind::F32, {c("8", 8.0), c("16", 16.0), c("24", 24.0), c("32", 32.0), c("48", 48.0), c("64", 64.0), c("128", 128.0)}, When::now()),
    untested("small_cull_threshold", "Small object cull size", "Size under which small objects are not drawn.", 0x55c, Kind::F32, {c("0", 0.0), c("0.5", 0.5), c("1", 1.0), c("2", 2.0), c("4", 4.0)}, When::now()),
    untested("max_tex_upgrades_per_frame", "Texture upgrades a frame", "Texture detail upgrades the streamer makes a frame at most.", 0x560, Kind::I32, {c("1", 1.0), c("2", 2.0), c("5", 5.0), c("10", 10.0), c("20", 20.0), c("40", 40.0)}, When::now()),
    untested("texture_streaming_quality", "Texture streaming quality", "Quality of texture streaming.", 0x564, Kind::I32, QUALITY, When::now()),
    untested("lens_flares_screen_res_div_exponent", "Lens flare resolution shift", "Resolution of lens flares, as a power-of-two division of the screen.", 0x568, Kind::I32, {c("0", 0.0), c("1", 1.0), c("2", 2.0), c("3", 3.0), c("4", 4.0)}, When::now()),
    untested("ped_max_texture_quality", "People texture limit", "Highest texture quality of people.", 0x57c, Kind::I32, QUALITY, When::now()),
    untested("ped_prop_max_texture_quality", "People props texture limit", "Highest texture quality of people's props.", 0x580, Kind::I32, QUALITY, When::now()),
    untested("pom_quality", "Parallax occlusion quality", "Quality of parallax occlusion mapping.", 0x584, Kind::I32, QUALITY, When::now()),
    untested("rt_directional_shadows", "Ray-traced sun shadows", "Ray-traced shadows of the sun.", 0x588, Kind::I32, QUALITY, When::now()),
    untested("rt_local_shadows", "Ray-traced local shadows", "Ray-traced shadows of local lights.", 0x58c, Kind::I32, QUALITY, When::now()),
    untested("rt_lod_light_shadows", "Ray-traced distant lights", "Ray-traced shadows of distant lights.", 0x590, Kind::Bool, SWITCH, When::now()),
    untested("rt_dynamic_shadows", "Ray-traced moving shadows", "Ray-traced shadows of moving objects.", 0x591, Kind::Bool, SWITCH, When::now()),
    untested("shadow_alpha_shadow_quality", "See-through shadow quality", "Quality of shadows of see-through surfaces.", 0x59c, Kind::I32, QUALITY, When::now()),
    untested("shadow_alpha_tinted_shadows", "Tinted see-through shadows", "Tinted shadows of see-through surfaces.", 0x5a0, Kind::Bool, SWITCH, When::now()),
    untested("shadow_grass_shadows", "Grass shadows", "Quality of grass shadows.", 0x5a4, Kind::I32, QUALITY, When::now()),
    untested("shadow_long_shadows", "Long shadows", "Long shadows.", 0x5a8, Kind::Bool, SWITCH, When::now()),
    untested("shadow_particle_shadows", "Particle shadows", "Shadows of particles.", 0x5a9, Kind::Bool, SWITCH, When::now()),
    untested("shadow_soft_shadows", "Soft shadows", "Soft shadows.", 0x5ac, Kind::I32, QUALITY, When::reset()),
    untested("sharpen_intensity", "Sharpening strength (adv.)", "A second sharpening strength, of the advanced part; no reader of it was found.", 0x5b4, Kind::F32, {c("0", 0.0), c("0.25", 0.25), c("0.5", 0.5), c("0.75", 0.75), c("1", 1.0), c("1.25", 1.25), c("1.5", 1.5), c("2", 2.0)}, When::now()),
    untested("ssro_sample_count", "Screen-space samples", "Samples of the screen-space reflection and occlusion.", 0x5b8, Kind::I32, {c("1", 1.0), c("2", 2.0), c("4", 4.0), c("8", 8.0)}, When::now()),
    untested("transfer_queues_enabled", "Transfer queues", "Lets the title use its transfer queues.", 0x5c4, Kind::Bool, SWITCH, When::now()),
    untested("tree_quality", "Tree quality", "Quality of trees.", 0x5c8, Kind::I32, QUALITY, When::now()),
    untested("tree_tessellation_enabled", "Tree tessellation", "Tessellation of trees.", 0x5cc, Kind::Bool, SWITCH, When::now()),
    untested("imposter_quality", "Imposter quality", "Quality of imposters (flat stand-ins for distant objects).", 0x5d0, Kind::I32, QUALITY, When::now()),
    untested("vehicle_lod_bias", "Vehicle detail bias", "Detail bias of vehicles.", 0x5d4, Kind::F32, {c("-1", -1.0), c("-0.5", -0.5), c("0", 0.0), c("0.5", 0.5), c("1", 1.0)}, When::now()),
    untested("vehicle_max_texture_quality", "Vehicle texture limit", "Highest texture quality of vehicles.", 0x5d8, Kind::I32, QUALITY, When::now()),
    untested("vehicle_hd_count", "High-detail vehicles", "Vehicles in high detail at once.", 0x5dc, Kind::I32, {c("0", 0.0), c("1", 1.0), c("2", 2.0), c("3", 3.0), c("4", 4.0), c("6", 6.0), c("8", 8.0)}, When::now()),
    untested("volumetrics_lighting_quality", "Volumetric lighting quality", "Quality of the lighting of volumetric effects.", 0x5e0, Kind::I32, QUALITY, When::reset()),
    untested("volumetrics_raymarch_resolution_unclamped", "Volumetric full resolution", "Ray marching of volumetric effects at an unclamped resolution.", 0x5e8, Kind::Bool, SWITCH, When::reset()),
    untested("water_lighting_quality", "Water lighting quality", "Quality of the lighting of water.", 0x5ec, Kind::I32, QUALITY, When::reset()),
    untested("water_reflection_res_x", "Water reflection width", "Width of the water reflection.", 0x5f0, Kind::I32, {c("256", 256.0), c("512", 512.0), c("1024", 1024.0), c("2048", 2048.0)}, When::now()),
    untested("water_reflection_res_y", "Water reflection height", "Height of the water reflection.", 0x5f4, Kind::I32, {c("128", 128.0), c("256", 256.0), c("512", 512.0), c("1024", 1024.0)}, When::now()),
    untested("water_reflection_ssr", "Water screen-space reflection", "Screen-space reflections on water.", 0x5f8, Kind::Bool, SWITCH, When::now()),
    untested("water_simulation_quality", "Water simulation quality", "Quality of the water simulation.", 0x604, Kind::I32, QUALITY, When::reset()),
    untested("water_surface_wave_sim_quality", "Water wave simulation", "Quality of the water surface wave simulation.", 0x608, Kind::I32, QUALITY, When::now()),
    untested("water_tessellation_quality", "Water tessellation", "Tessellation of water.", 0x60c, Kind::I32, QUALITY, When::now()),
    untested("weapon_max_texture_quality", "Weapon texture limit", "Highest texture quality of weapons.", 0x610, Kind::I32, QUALITY, When::now()),
    untested("world_height_shadow_quality", "Height-map shadow quality", "Quality of the world height-map shadows.", 0x614, Kind::F32, {c("0", 0.0), c("1", 1.0), c("2", 2.0), c("3", 3.0)}, When::now()),
    untested("map_msaa", "Map multisampling", "Multisampling of the map.", 0x618, Kind::Bool, SWITCH, When::now()),
    untested("vrs_enabled", "Variable-rate shading", "Variable-rate shading.", 0x619, Kind::Bool, SWITCH, When::now()),
    untested("timecycle_quality", "Time-of-day quality", "Quality of the time-of-day effects.", 0x61c, Kind::I32, QUALITY, When::now()),
    untested("manual_mip_bias", "Texture level bias", "Texture level bias added by hand (below 0 sharper, above 0 blurrier).", 0x620, Kind::F32, {c("-2", -2.0), c("-1", -1.0), c("-0.5", -0.5), c("0", 0.0), c("0.5", 0.5), c("1", 1.0)}, When::now()),
};

}  // namespace larp::game::settings
