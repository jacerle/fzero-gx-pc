#include "core/shader_presets.hpp"

#include <algorithm>
#include <array>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace fzgx {

namespace {

constexpr std::array<PreinstalledShaderPreset, 4> kPreinstalledPresets = {{
    {
        "crt-hyllian-highres",
        "CRT-Hyllian (High-Res / BVM)",
        "Crisp 480-line BVM scanlines & phosphor mask over supersampled high-res 3D.",
        "crt-hyllian-highres.slangp",
        false,
        2,
        8,
        true,
    },
    {
        "crt-lottes-highres",
        "CRT-Lottes (High-Res Arcade)",
        "Warm arcade aperture-grille mask, bloom & scanlines; fast for 120-240 FPS.",
        "crt-lottes-highres.slangp",
        false,
        2,
        8,
        true,
    },
    {
        "newpixie-crt-highres",
        "NewPixie-CRT (High-Res 3D)",
        "Resolution-independent phosphor glow & subtle curved glass at full internal res.",
        "newpixie-crt-highres.slangp",
        false,
        2,
        8,
        true,
    },
    {
        "crtsim-composite",
        "CRTSim (2003 Composite TV)",
        "Nostalgic NTSC composite bleed, shadow mask & bloom (auto-feeds 480p).",
        "crtsim-composite.slangp",
        true,
        1,
        1,
        true,
    },
}};

std::filesystem::path executable_directory() {
#if defined(_WIN32)
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(buf).parent_path();
    }
#elif defined(__APPLE__)
    char buf[4096]{};
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) == 0) {
        std::error_code ec;
        auto canon = std::filesystem::weakly_canonical(buf, ec);
        return (ec ? std::filesystem::path(buf) : canon).parent_path();
    }
#else
    char buf[4096]{};
    const ssize_t len = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        buf[len] = '\0';
        return std::filesystem::path(buf).parent_path();
    }
#endif
    return {};
}

bool is_valid_preset_dir(const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(dir / kPreinstalledPresets[0].relative_slangp_path, ec);
}

} // namespace

std::span<const PreinstalledShaderPreset> preinstalled_shader_presets() {
    return kPreinstalledPresets;
}

const PreinstalledShaderPreset* find_preinstalled_shader_preset(std::string_view id) {
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& preset : kPreinstalledPresets) {
        if (preset.id == id) {
            return &preset;
        }
    }
    return nullptr;
}

std::filesystem::path resolve_bundled_shaders_dir() {
    std::vector<std::filesystem::path> candidates;
    const auto exe_dir = executable_directory();
    if (!exe_dir.empty()) {
        candidates.push_back(exe_dir / "shaders" / "presets");
        candidates.push_back(exe_dir.parent_path() / "share" / "fzero-gx-pc" / "shaders" / "presets");
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    candidates.push_back("/app/share/fzero-gx-pc/shaders/presets");
    candidates.push_back("/usr/share/fzero-gx-pc/shaders/presets");
#endif
    candidates.push_back(std::filesystem::current_path() / "shaders" / "presets");
#ifdef FZGX_SOURCE_SHADERS_PRESETS_DIR
    candidates.push_back(std::filesystem::path(FZGX_SOURCE_SHADERS_PRESETS_DIR));
#endif

    for (const auto& dir : candidates) {
        if (is_valid_preset_dir(dir)) {
            return dir;
        }
    }
    return {};
}

std::filesystem::path resolve_preinstalled_preset_path(std::string_view id) {
    const auto* preset = find_preinstalled_shader_preset(id);
    if (!preset) {
        return {};
    }
    const auto dir = resolve_bundled_shaders_dir();
    if (dir.empty()) {
        return {};
    }
    const auto full = dir / preset->relative_slangp_path;
    std::error_code ec;
    return std::filesystem::exists(full, ec) ? full : std::filesystem::path{};
}

std::filesystem::path resolve_active_librashader_preset_path(const AppConfig& config) {
    if (!config.librashader_preset_id.empty()) {
        return resolve_preinstalled_preset_path(config.librashader_preset_id);
    }
    if (!config.librashader_preset_path.empty()) {
        return std::filesystem::path(config.librashader_preset_path);
    }
    return {};
}

EffectiveShaderPipeline resolve_effective_shader_pipeline(const AppConfig& config) {
    EffectiveShaderPipeline out{};
    const int user_scale = std::clamp(config.internal_resolution_scale, 1, 8);
    out.effective_internal_scale = user_scale;
    out.effective_fsr_enabled = config.fsr_enabled;

    if (config.shader_backend != ShaderBackendMode::Librashader) {
        if (config.shader_backend == ShaderBackendMode::BuiltinCrt && config.fsr_enabled) {
            out.effective_fsr_enabled = false;
            out.fsr_managed = true;
            out.summary = "Built-in CRT active: FSR auto-disabled to prevent double-sharpening.";
        }
        return out;
    }

    const auto* preset = find_preinstalled_shader_preset(config.librashader_preset_id);
    out.active_preset = preset;
    if (!preset) {
        out.force_480p_input = config.librashader_feed_480p;
        if (out.force_480p_input) {
            out.effective_internal_scale = 1;
            out.internal_scale_managed = (user_scale != 1);
        }
        return out;
    }

    out.force_480p_input = preset->force_480p_input;
    if (preset->force_480p_input) {
        out.effective_internal_scale = 1;
        out.internal_scale_managed = true;
    } else {
        const int clamped = std::clamp(user_scale, preset->min_internal_scale, preset->max_internal_scale);
        out.effective_internal_scale = clamped;
        out.internal_scale_managed = (clamped != user_scale);
    }

    if (preset->disable_fsr && config.fsr_enabled) {
        out.effective_fsr_enabled = false;
        out.fsr_managed = true;
    } else if (preset->disable_fsr) {
        out.effective_fsr_enabled = false;
    }

    if (preset->force_480p_input) {
        out.summary = std::string("Auto-configured by ") + std::string(preset->display_name) +
                      ": 480p NTSC feed, FSR off.";
    } else {
        out.summary = std::string("Auto-configured by ") + std::string(preset->display_name) +
                      ": " + std::to_string(out.effective_internal_scale) + "x supersampled internal (" +
                      std::to_string(out.effective_internal_scale * 480) + "p), FSR off.";
    }
    return out;
}

bool select_preinstalled_librashader_preset(AppConfig& config, std::string_view id) {
    const auto* preset = find_preinstalled_shader_preset(id);
    if (!preset) {
        return false;
    }
    config.shader_backend = ShaderBackendMode::Librashader;
    config.librashader_preset_id = std::string(preset->id);
    config.librashader_feed_480p = preset->force_480p_input;
    config.librashader_params.clear();
    return true;
}

} // namespace fzgx
