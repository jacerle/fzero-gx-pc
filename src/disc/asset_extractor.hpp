#pragma once

#include "core/paths.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace fzgx {

struct AssetManifest {
    bool has_base{false};
    std::string base_game_id;
    std::string base_internal_title;
    std::string base_source_format;
    uint64_t base_file_count{0};
    uint64_t base_total_bytes{0};

    bool has_arcade_hd{false};
    std::string arcade_game_id;
    std::string arcade_internal_title;
    std::string arcade_source_format;
    uint64_t arcade_file_count{0};
    uint64_t arcade_total_bytes{0};
};

struct AssetExtractionProgress {
    uint64_t files_done{0};
    uint64_t files_total{0};
    uint64_t bytes_done{0};
    uint64_t bytes_total{0};
    std::string current_file;
};

using AssetProgressCallback = std::function<bool(const AssetExtractionProgress& progress)>;

bool load_asset_manifest(const std::filesystem::path& manifest_path, AssetManifest& out_manifest);
bool save_asset_manifest(const std::filesystem::path& manifest_path,
                         const AssetManifest& manifest,
                         std::string* error_out = nullptr);

// Returns true when extracted base GameCube assets exist and are recorded in manifest.json.
bool has_valid_base_assets(const AppPaths& paths, AssetManifest* out_manifest = nullptr);
// Returns true when extracted F-Zero AX arcade HD textures exist and are recorded in manifest.json.
bool has_valid_arcade_hd_assets(const AppPaths& paths, AssetManifest* out_manifest = nullptr);

// Returns true if an FST path is a texture asset eligible for F-Zero AX HD overlay extraction.
bool is_arcade_hd_texture_path(const std::string& fst_path);

// Extracts all FST files from a GameCube ISO/GCM/RVZ/WIA into paths.assets_base_dir.
// Writes to a temporary staging directory and atomically swaps on completion so cancellation
// or failure never corrupts an existing installation.
bool extract_base_game_assets(const std::filesystem::path& disc_path,
                              const AppPaths& paths,
                              const AssetProgressCallback& progress_cb = {},
                              std::string* error_out = nullptr);

// Extracts high-resolution texture assets (.tpl / .tpl.lz) from a Triforce F-Zero AX
// GameCube-format ISO/GCM/RVZ/WIA into paths.assets_arcade_hd_dir.
bool extract_arcade_hd_assets(const std::filesystem::path& arcade_disc_path,
                              const AppPaths& paths,
                              const AssetProgressCallback& progress_cb = {},
                              std::string* error_out = nullptr);

} // namespace fzgx
