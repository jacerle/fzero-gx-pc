#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace fzgx {

enum class AspectRatioMode {
    Auto = 0,
    Ratio4_3 = 1,
    Ratio16_9 = 2,
    Ratio16_10 = 3,
    Ratio21_9 = 4,
};

enum class HudLayoutMode {
    SafeCentered = 0,
    EdgeAnchored = 1,
};

enum class VsyncMode {
    Off = 0,
    Fifo = 1,
    Mailbox = 2,
};

enum class ShaderBackendMode {
    None = 0,
    BuiltinCrt = 1,
    Librashader = 2,
};

enum class BuiltinCrtMode {
    VgaHighRes = 0,  // High-res PC/VGA CRT monitor (subtle decoupled scanlines)
    EdtvBvm480p = 1, // 480p EDTV / Sony BVM look (distinct 480-line Gaussian scanlines over supersampled 3D)
};

struct BuiltinCrtSettings {
    BuiltinCrtMode mode{BuiltinCrtMode::VgaHighRes};
    float scanline_strength{0.22f};
    float mask_strength{0.22f};
    float curvature{0.04f};
    float vignette{0.12f};
    float brightness{1.08f};
    float halation{0.25f};
    float convergence{0.25f};
    int scanline_lines{0}; // 0 = Auto (VGA high-res or 480p BVM), else 240..1080
};

BuiltinCrtSettings make_vga_crt_settings();
BuiltinCrtSettings make_edtv_bvm_crt_settings();

struct CheatSettings {
    bool unlock_all_vehicles{false}; // All 41 machines (including AX racers)
    bool unlock_all_parts{false};    // All 75 custom garage parts
    bool unlock_all_courses{false};  // All cups, courses (incl. Diamond & AX), and Master class
    bool unlock_all_story{false};    // All 9 Story chapters & difficulties
    bool unlock_all_extras{false};   // All 41 pilot ending movies & shop music
    bool max_tickets{false};         // 99,999 tickets (credits)
    bool infinite_energy{false};     // Full boost/energy bar for Player 1 in races
};

struct ControllerPortConfig {
    bool enabled{true};
    std::string device_name{"Auto"};
    bool prefer_gc_adapter{false};
    float stick_deadzone{0.12f};
    float stick_outer_gate{0.95f};
    float stick_sensitivity{1.0f};
    float stick_response_curve{1.0f};
    float cstick_deadzone{0.15f};
    float cstick_sensitivity{1.0f};
    float trigger_analog_deadzone{0.05f};
    float trigger_digital_threshold{0.85f};
    bool rumble_enabled{true};
    // Maps logical GC button index (0..11) to SDL_GamepadButton integer value
    // (-1 = default mapping, -2 = explicitly unbound)
    std::vector<int> button_map{};
};

struct AppConfig {
    // ROM & Paths
    std::string rom_path{};
    std::string mod_override_dir{};
    std::string card_slot_a_dir{};
    std::string card_slot_b_dir{};
    bool first_run_completed{false};
    bool use_arcade_hd_textures{true};

    // Video & Aspect
    int internal_resolution_scale{2}; // 1x..8x (1x = 640x480 base)
    AspectRatioMode aspect_ratio{AspectRatioMode::Auto};
    HudLayoutMode hud_mode{HudLayoutMode::SafeCentered};
    int target_fps{60}; // 60, 120, 144, 240, 0 = Uncapped
    bool frame_interpolation{true};
    VsyncMode vsync{VsyncMode::Fifo};
    bool fullscreen{false};
    int window_width{1280};
    int window_height{720};

    // Shaders & Post-FX
    ShaderBackendMode shader_backend{ShaderBackendMode::Librashader};
    std::string librashader_dll_path{};
    std::string librashader_preset_id{"newpixie-crt-highres"}; // Empty = custom librashader_preset_path
    std::string librashader_preset_path{};
    bool librashader_feed_480p{false};
    std::map<std::string, float> librashader_params{};
    BuiltinCrtSettings builtin_crt{};
    bool fsr_enabled{false};
    float fsr_sharpness{0.75f}; // 0.0 (soft) .. 1.0 (crisp RCAS sharpening)

    // Audio & FMV
    float master_volume{1.0f};
    float music_volume{0.85f};
    float sfx_volume{0.90f};
    bool mute_audio{false};

    // Overlay & Misc
    std::string overlay_hotkey{"F1"};
    bool pause_when_overlay_open{true};
    bool show_fps_hud{true};
    bool show_detailed_perf_hud{false};
    bool perf_logging_enabled{false};
    float perf_spike_threshold_ms{25.0f};

    // Cheats
    CheatSettings cheats{};

    // Controllers (Ports 1..4)
    std::vector<ControllerPortConfig> controllers{};
};

AppConfig make_default_config();
bool load_config(const std::filesystem::path& file_path, AppConfig& out_config, std::string* error_out = nullptr);
bool save_config(const std::filesystem::path& file_path, const AppConfig& config, std::string* error_out = nullptr);

const char* to_string(AspectRatioMode mode);
const char* to_string(HudLayoutMode mode);
const char* to_string(VsyncMode mode);
const char* to_string(ShaderBackendMode mode);
const char* to_string(BuiltinCrtMode mode);


float resolve_aspect_ratio(AspectRatioMode mode, uint32_t viewport_width, uint32_t viewport_height);

} // namespace fzgx
