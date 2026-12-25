#include "disc/asset_extractor.hpp"
#include "disc/disc_image.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <nlohmann/json.hpp>
#include <system_error>
#include <vector>

namespace fzgx {

using json = nlohmann::json;

namespace {

std::string normalize_rel_path(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (!path.empty() && path.front() == '/') {
        path.erase(path.begin());
    }
    std::string lower;
    lower.reserve(path.size());
    for (unsigned char c : path) {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }
    return lower;
}

bool ends_with_ci(const std::string& s, const char* suffix) {
    const size_t sl = std::strlen(suffix);
    if (s.size() < sl) {
        return false;
    }
    for (size_t i = 0; i < sl; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[s.size() - sl + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

bool is_safe_relative_path(const std::string& rel) {
    if (rel.empty() || rel.front() == '/') {
        return false;
    }
    std::filesystem::path p(rel);
    if (p.is_absolute()) {
        return false;
    }
    for (const auto& part : p) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

bool replace_directory_atomically(const std::filesystem::path& staging_dir,
                                  const std::filesystem::path& target_dir,
                                  std::string* error_out) {
    std::error_code ec;
    const auto backup_dir = target_dir.parent_path() / (target_dir.filename().string() + ".old");
    std::filesystem::remove_all(backup_dir, ec);
    ec.clear();

    const bool had_target = std::filesystem::exists(target_dir, ec);
    if (had_target) {
        std::filesystem::rename(target_dir, backup_dir, ec);
        if (ec) {
            if (error_out) {
                *error_out = "Failed moving previous assets directory aside: " + ec.message();
            }
            return false;
        }
    }

    std::filesystem::rename(staging_dir, target_dir, ec);
    if (ec) {
        if (error_out) {
            *error_out = "Failed activating extracted assets directory: " + ec.message();
        }
        if (had_target) {
            std::error_code restore_ec;
            std::filesystem::rename(backup_dir, target_dir, restore_ec);
        }
        return false;
    }

    if (had_target) {
        std::filesystem::remove_all(backup_dir, ec);
    }
    return true;
}

bool extract_filtered_fst(const std::filesystem::path& disc_path,
                          const std::filesystem::path& target_dir,
                          const std::function<bool(const FstEntry&)>& filter,
                          const AssetProgressCallback& progress_cb,
                          DiscHeaderInfo& out_header,
                          uint64_t& out_files,
                          uint64_t& out_bytes,
                          std::string* error_out) {
    DiscImage disc;
    if (!disc.mount(disc_path, {}, error_out)) {
        return false;
    }
    out_header = disc.header();

    std::vector<FstEntry> selected;
    uint64_t total_bytes = 0;
    for (const auto& entry : disc.files()) {
        if (entry.is_dir) {
            continue;
        }
        if (filter && !filter(entry)) {
            continue;
        }
        selected.push_back(entry);
        total_bytes += entry.size;
    }

    if (selected.empty()) {
        if (error_out) {
            *error_out = "No matching files found in disc image '" + disc_path.filename().string() + "'.";
        }
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(target_dir.parent_path(), ec);
    if (ec) {
        if (error_out) {
            *error_out = "Failed creating assets parent directory: " + ec.message();
        }
        return false;
    }

    const auto staging_dir = target_dir.parent_path() / (target_dir.filename().string() + ".tmp");
    std::filesystem::remove_all(staging_dir, ec);
    ec.clear();
    std::filesystem::create_directories(staging_dir, ec);
    if (ec) {
        if (error_out) {
            *error_out = "Failed creating staging directory: " + ec.message();
        }
        return false;
    }

    auto cleanup_staging = [&]() {
        std::error_code rm_ec;
        std::filesystem::remove_all(staging_dir, rm_ec);
    };

    AssetExtractionProgress prog{};
    prog.files_total = selected.size();
    prog.bytes_total = total_bytes;

    std::vector<uint8_t> buf;
    for (const auto& entry : selected) {
        const std::string norm = normalize_rel_path(entry.path);
        if (!is_safe_relative_path(norm)) {
            cleanup_staging();
            if (error_out) {
                *error_out = "Unsafe FST path encountered: " + entry.path;
            }
            return false;
        }

        prog.current_file = norm;
        if (progress_cb && !progress_cb(prog)) {
            cleanup_staging();
            if (error_out) {
                *error_out = "Extraction cancelled.";
            }
            return false;
        }

        buf.clear();
        if (!disc.read_file(entry.path, buf)) {
            cleanup_staging();
            if (error_out) {
                *error_out = "Failed reading '" + entry.path + "' from disc image.";
            }
            return false;
        }

        const auto dst_path = staging_dir / norm;
        std::filesystem::create_directories(dst_path.parent_path(), ec);
        if (ec) {
            cleanup_staging();
            if (error_out) {
                *error_out = "Failed creating directory for '" + norm + "': " + ec.message();
            }
            return false;
        }

        std::ofstream out(dst_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            cleanup_staging();
            if (error_out) {
                *error_out = "Failed opening output file '" + dst_path.string() + "'.";
            }
            return false;
        }
        if (!buf.empty()) {
            out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            if (!out) {
                cleanup_staging();
                if (error_out) {
                    *error_out = "Failed writing '" + norm + "' (check free disk space).";
                }
                return false;
            }
        }

        ++prog.files_done;
        prog.bytes_done += buf.size();
    }

    if (progress_cb) {
        progress_cb(prog);
    }

    if (!replace_directory_atomically(staging_dir, target_dir, error_out)) {
        cleanup_staging();
        return false;
    }

    out_files = prog.files_done;
    out_bytes = prog.bytes_done;
    return true;
}

} // namespace

bool is_arcade_hd_texture_path(const std::string& fst_path) {
    return ends_with_ci(fst_path, ".tpl") || ends_with_ci(fst_path, ".tpl.lz");
}

bool load_asset_manifest(const std::filesystem::path& manifest_path, AssetManifest& out_manifest) {
    out_manifest = {};
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifest_path, ec)) {
        return false;
    }
    std::ifstream in(manifest_path);
    if (!in) {
        return false;
    }
    try {
        json j;
        in >> j;
        out_manifest.has_base = j.value("has_base", false);
        out_manifest.base_game_id = j.value("base_game_id", std::string{});
        out_manifest.base_internal_title = j.value("base_internal_title", std::string{});
        out_manifest.base_source_format = j.value("base_source_format", std::string{});
        out_manifest.base_file_count = j.value("base_file_count", static_cast<uint64_t>(0));
        out_manifest.base_total_bytes = j.value("base_total_bytes", static_cast<uint64_t>(0));

        out_manifest.has_arcade_hd = j.value("has_arcade_hd", false);
        out_manifest.arcade_game_id = j.value("arcade_game_id", std::string{});
        out_manifest.arcade_internal_title = j.value("arcade_internal_title", std::string{});
        out_manifest.arcade_source_format = j.value("arcade_source_format", std::string{});
        out_manifest.arcade_file_count = j.value("arcade_file_count", static_cast<uint64_t>(0));
        out_manifest.arcade_total_bytes = j.value("arcade_total_bytes", static_cast<uint64_t>(0));
        return true;
    } catch (...) {
        out_manifest = {};
        return false;
    }
}

bool save_asset_manifest(const std::filesystem::path& manifest_path,
                         const AssetManifest& manifest,
                         std::string* error_out) {
    try {
        if (manifest_path.has_parent_path()) {
            std::filesystem::create_directories(manifest_path.parent_path());
        }
        json j = {
            {"schema_version", 1},
            {"has_base", manifest.has_base},
            {"base_game_id", manifest.base_game_id},
            {"base_internal_title", manifest.base_internal_title},
            {"base_source_format", manifest.base_source_format},
            {"base_file_count", manifest.base_file_count},
            {"base_total_bytes", manifest.base_total_bytes},
            {"has_arcade_hd", manifest.has_arcade_hd},
            {"arcade_game_id", manifest.arcade_game_id},
            {"arcade_internal_title", manifest.arcade_internal_title},
            {"arcade_source_format", manifest.arcade_source_format},
            {"arcade_file_count", manifest.arcade_file_count},
            {"arcade_total_bytes", manifest.arcade_total_bytes},
        };
        std::ofstream out(manifest_path, std::ios::trunc);
        if (!out) {
            if (error_out) {
                *error_out = "Failed writing asset manifest: " + manifest_path.string();
            }
            return false;
        }
        out << j.dump(2) << "\n";
        return static_cast<bool>(out);
    } catch (const std::exception& ex) {
        if (error_out) {
            *error_out = std::string("Failed serializing asset manifest: ") + ex.what();
        }
        return false;
    }
}

bool has_valid_base_assets(const AppPaths& paths, AssetManifest* out_manifest) {
    AssetManifest m{};
    if (!load_asset_manifest(paths.assets_manifest_file, m)) {
        return false;
    }
    if (!m.has_base || m.base_file_count == 0) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(paths.assets_base_dir, ec) ||
        std::filesystem::is_empty(paths.assets_base_dir, ec)) {
        return false;
    }
    if (out_manifest) {
        *out_manifest = std::move(m);
    }
    return true;
}

bool has_valid_arcade_hd_assets(const AppPaths& paths, AssetManifest* out_manifest) {
    AssetManifest m{};
    if (!load_asset_manifest(paths.assets_manifest_file, m)) {
        return false;
    }
    if (!m.has_arcade_hd || m.arcade_file_count == 0) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(paths.assets_arcade_hd_dir, ec) ||
        std::filesystem::is_empty(paths.assets_arcade_hd_dir, ec)) {
        return false;
    }
    if (out_manifest) {
        *out_manifest = std::move(m);
    }
    return true;
}

bool extract_base_game_assets(const std::filesystem::path& disc_path,
                              const AppPaths& paths,
                              const AssetProgressCallback& progress_cb,
                              std::string* error_out) {
    DiscHeaderInfo header{};
    uint64_t files = 0;
    uint64_t bytes = 0;
    if (!extract_filtered_fst(disc_path, paths.assets_base_dir, nullptr, progress_cb,
                              header, files, bytes, error_out)) {
        return false;
    }

    AssetManifest manifest{};
    load_asset_manifest(paths.assets_manifest_file, manifest);
    manifest.has_base = true;
    manifest.base_game_id = header.game_id;
    manifest.base_internal_title = header.internal_title;
    manifest.base_source_format = header.container_format;
    manifest.base_file_count = files;
    manifest.base_total_bytes = bytes;
    return save_asset_manifest(paths.assets_manifest_file, manifest, error_out);
}

bool extract_arcade_hd_assets(const std::filesystem::path& arcade_disc_path,
                              const AppPaths& paths,
                              const AssetProgressCallback& progress_cb,
                              std::string* error_out) {
    DiscHeaderInfo header{};
    uint64_t files = 0;
    uint64_t bytes = 0;
    auto filter = [](const FstEntry& e) { return is_arcade_hd_texture_path(e.path); };
    if (!extract_filtered_fst(arcade_disc_path, paths.assets_arcade_hd_dir, filter, progress_cb,
                              header, files, bytes, error_out)) {
        return false;
    }

    AssetManifest manifest{};
    load_asset_manifest(paths.assets_manifest_file, manifest);
    manifest.has_arcade_hd = true;
    manifest.arcade_game_id = header.game_id;
    manifest.arcade_internal_title = header.internal_title;
    manifest.arcade_source_format = header.container_format;
    manifest.arcade_file_count = files;
    manifest.arcade_total_bytes = bytes;
    return save_asset_manifest(paths.assets_manifest_file, manifest, error_out);
}

} // namespace fzgx
