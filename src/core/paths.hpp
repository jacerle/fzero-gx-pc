#pragma once

#include <filesystem>

namespace fzgx {

struct AppPaths {
    std::filesystem::path config_dir;
    std::filesystem::path data_dir;
    std::filesystem::path config_file;
    std::filesystem::path card_slot_a_dir;
    std::filesystem::path card_slot_b_dir;
    std::filesystem::path shaders_dir;
    std::filesystem::path assets_dir;
    std::filesystem::path assets_base_dir;
    std::filesystem::path assets_arcade_hd_dir;
    std::filesystem::path assets_manifest_file;
    std::filesystem::path logs_dir;
};

AppPaths resolve_app_paths();
bool ensure_app_directories(const AppPaths& paths, std::string* error_out = nullptr);

} // namespace fzgx
