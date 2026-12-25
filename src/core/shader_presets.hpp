#pragma once

#include "core/config.hpp"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace fzgx {

struct PreinstalledShaderPreset {
    std::string_view id;
    std::string_view display_name;
    std::string_view description;
    std::string_view relative_slangp_path;
    bool force_480p_input{false};
    int min_internal_scale{2};
    int max_internal_scale{8};
    bool disable_fsr{true};
};

struct EffectiveShaderPipeline {
    int effective_internal_scale{2};
    bool force_480p_input{false};
    bool effective_fsr_enabled{false};
    bool internal_scale_managed{false};
    bool fsr_managed{false};
    const PreinstalledShaderPreset* active_preset{nullptr};
    std::string summary;
};

std::span<const PreinstalledShaderPreset> preinstalled_shader_presets();
const PreinstalledShaderPreset* find_preinstalled_shader_preset(std::string_view id);

// Returns the directory containing bundled pre-installed .slangp presets (or empty if not found).
std::filesystem::path resolve_bundled_shaders_dir();

// Resolves the absolute filesystem path for a pre-installed preset ID (or empty if not found).
std::filesystem::path resolve_preinstalled_preset_path(std::string_view id);

// Resolves whichever .slangp path is active for the current config (pre-installed ID or custom path).
std::filesystem::path resolve_active_librashader_preset_path(const AppConfig& config);

// Computes the safe, auto-managed internal resolution and FSR state for the active shader config.
// Ensures users cannot misconfigure a pre-installed shader preset with incompatible scaling or FSR.
EffectiveShaderPipeline resolve_effective_shader_pipeline(const AppConfig& config);

// Selects a pre-installed librashader preset and resets per-preset overrides to its curated defaults.
bool select_preinstalled_librashader_preset(AppConfig& config, std::string_view id);

} // namespace fzgx
