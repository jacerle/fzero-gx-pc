#include "ui/overlay.hpp"
#include "core/shader_presets.hpp"

#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <utility>

namespace fzgx {

namespace {

void copy_string_to_buf(const std::string& src, char* dst, size_t dst_size) {
    if (dst_size == 0) return;
    const size_t n = std::min(src.size(), dst_size - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool icontains(const std::string& haystack, const char* needle) {
    if (!needle || needle[0] == '\0') return true;
    std::string h = haystack;
    std::string n = needle;
    std::transform(h.begin(), h.end(), h.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return h.find(n) != std::string::npos;
}

bool ends_with_ci(const std::string& s, const char* suffix) {
    const size_t sl = std::strlen(suffix);
    if (s.size() < sl) return false;
    for (size_t i = 0; i < sl; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[s.size() - sl + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

bool has_asset_ext(const std::string& path, const char* ext_no_lz, const char* ext_lz) {
    return ends_with_ci(path, ext_no_lz) || ends_with_ci(path, ext_lz);
}

std::string make_companion_tpl_stem(std::string gma_path) {
    if (ends_with_ci(gma_path, ".gma.lz")) {
        gma_path.resize(gma_path.size() - 7);
    } else if (ends_with_ci(gma_path, ".gma")) {
        gma_path.resize(gma_path.size() - 4);
    }
    return gma_path;
}

} // namespace

OverlayUI::OverlayUI(SDL_Window* window,
                     AppPaths paths,
                     AppConfig& config,
                     DiscImage& disc,
                     GciCardManager& card,
                     InputManager& input,
                     AudioEngine& audio,
                     SofdecPlayer& sofdec,
                     VulkanRenderer& renderer,
                     PerfLogger& perf,
                     bool allow_auto_boot)
    : window_(window),
      paths_(std::move(paths)),
      config_(config),
      disc_(disc),
      card_(card),
      input_(input),
      audio_(audio),
      sofdec_(sofdec),
      renderer_(renderer),
      perf_(perf) {
    refresh_asset_manifest();
    if (has_valid_base_assets(paths_, &asset_manifest_)) {
        if (try_mount_extracted_assets()) {
            config_.first_run_completed = true;
            show_asset_setup_ = false;
            overlay_open_ = !allow_auto_boot;
            if (allow_auto_boot) {
                boot_requested_ = true;
            }
        } else {
            show_asset_setup_ = true;
            overlay_open_ = true;
        }
    } else if (!config_.rom_path.empty() && config_.first_run_completed) {
        try_mount_configured_rom();
        if (disc_.is_mounted() && allow_auto_boot) {
            overlay_open_ = false;
            boot_requested_ = true;
        } else {
            show_asset_setup_ = true;
            overlay_open_ = true;
        }
    } else {
        show_asset_setup_ = true;
        overlay_open_ = true;
    }
}

OverlayUI::~OverlayUI() {
    if (extract_thread_.joinable()) {
        extract_thread_.request_stop();
        extract_thread_.join();
    }
    if (sha1_thread_.joinable()) {
        sha1_thread_.request_stop();
        sha1_thread_.join();
    }
}

bool OverlayUI::consume_boot_request() {
    return std::exchange(boot_requested_, false);
}

void OverlayUI::tick_background_tasks() {
    std::string rom_pick;
    std::string extract_base_pick;
    std::string extract_arcade_pick;
    std::string mod_pick;
    std::string preset_pick;
    std::string libra_pick;
    {
        std::lock_guard lock(dialog_mutex_);
        // A running game reads the mounted disc: direct disc mounts wait until it stops.
        if (!game_running_) {
            rom_pick.swap(pending_rom_pick_);
        }
        extract_base_pick.swap(pending_extract_base_pick_);
        extract_arcade_pick.swap(pending_extract_arcade_pick_);
        mod_pick.swap(pending_mod_dir_pick_);
        preset_pick.swap(pending_preset_pick_);
        libra_pick.swap(pending_libra_lib_pick_);
    }

    if (!extract_base_pick.empty()) {
        start_asset_extraction(extract_base_pick, false);
    }
    if (!extract_arcade_pick.empty()) {
        start_asset_extraction(extract_arcade_pick, true);
    }
    if (!rom_pick.empty()) {
        config_.rom_path = rom_pick;
        config_dirty_ = true;
        try_mount_configured_rom();
    }
    if (!mod_pick.empty()) {
        config_.mod_override_dir = mod_pick;
        config_dirty_ = true;
        if (game_running_) {
            assets_need_restart_ = true;
        } else if (has_valid_base_assets(paths_)) {
            try_mount_extracted_assets();
        } else if (!config_.rom_path.empty()) {
            try_mount_configured_rom();
        }
    }
    if (!preset_pick.empty()) {
        config_.librashader_preset_id.clear();
        config_.librashader_preset_path = preset_pick;
        config_.shader_backend = ShaderBackendMode::Librashader;
        config_.librashader_params.clear();
        config_dirty_ = true;
        renderer_.apply_video_config(config_);
        renderer_.reload_librashader(config_);
    }
    if (!libra_pick.empty()) {
        config_.librashader_dll_path = libra_pick;
        config_dirty_ = true;
        renderer_.reload_librashader(config_);
    }

    if (extract_finished_dirty_.exchange(false)) {
        refresh_asset_manifest();
        if (extract_finished_ok_.load()) {
            if (game_running_) {
                assets_need_restart_ = true;
            } else if (has_valid_base_assets(paths_)) {
                try_mount_extracted_assets();
            }
        }
    }
}

void OverlayUI::refresh_asset_manifest() {
    load_asset_manifest(paths_.assets_manifest_file, asset_manifest_);
}

bool OverlayUI::try_mount_extracted_assets() {
    error_banner_.clear();
    status_banner_.clear();
    dol_info_.reset();
    inspected_rel_.reset();
    inspected_rel_name_.clear();

    AssetManifest manifest{};
    if (!has_valid_base_assets(paths_, &manifest)) {
        return false;
    }
    asset_manifest_ = manifest;

    std::filesystem::path arcade_dir;
    if (config_.use_arcade_hd_textures && has_valid_arcade_hd_assets(paths_)) {
        arcade_dir = paths_.assets_arcade_hd_dir;
    }

    std::string err;
    if (disc_.mount_extracted(paths_.assets_base_dir,
                              arcade_dir,
                              config_.mod_override_dir,
                              &err,
                              manifest.base_game_id.empty() ? "GFZE01" : manifest.base_game_id,
                              manifest.base_internal_title.empty() ? "F-ZERO GX" : manifest.base_internal_title)) {
        status_banner_ = "Mounted extracted " + disc_.header().game_id +
                         " (" + disc_.header().compression_name + ") - " +
                         std::to_string(disc_.file_count()) + " FST entries.";
        return true;
    }
    error_banner_ = err;
    return false;
}

void OverlayUI::start_asset_extraction(const std::filesystem::path& source_iso, bool arcade_hd) {
    if (extract_running_.load()) {
        return;
    }
    if (extract_thread_.joinable()) {
        extract_thread_.join();
    }
    extract_running_.store(true);
    extract_is_arcade_.store(arcade_hd);
    extract_finished_ok_.store(false);
    extract_finished_dirty_.store(false);
    extract_progress_.store(0.0f);
    extract_files_done_.store(0);
    extract_files_total_.store(0);
    extract_bytes_done_.store(0);
    extract_bytes_total_.store(0);
    {
        std::lock_guard lock(extract_mutex_);
        extract_current_file_.clear();
        extract_status_msg_.clear();
        extract_error_msg_.clear();
    }

    const AppPaths paths = paths_;
    extract_thread_ = std::jthread([this, source_iso, arcade_hd, paths](std::stop_token st) {
        std::string err;
        auto cb = [this, &st](const AssetExtractionProgress& p) -> bool {
            extract_files_done_.store(p.files_done);
            extract_files_total_.store(p.files_total);
            extract_bytes_done_.store(p.bytes_done);
            extract_bytes_total_.store(p.bytes_total);
            if (p.bytes_total > 0) {
                extract_progress_.store(static_cast<float>(p.bytes_done) / static_cast<float>(p.bytes_total));
            } else if (p.files_total > 0) {
                extract_progress_.store(static_cast<float>(p.files_done) / static_cast<float>(p.files_total));
            }
            {
                std::lock_guard lock(extract_mutex_);
                extract_current_file_ = p.current_file;
            }
            return !st.stop_requested();
        };

        const bool ok = arcade_hd
                            ? extract_arcade_hd_assets(source_iso, paths, cb, &err)
                            : extract_base_game_assets(source_iso, paths, cb, &err);
        {
            std::lock_guard lock(extract_mutex_);
            if (ok) {
                extract_status_msg_ = arcade_hd
                                          ? "F-Zero AX high-resolution textures extracted successfully."
                                          : "F-Zero GX game assets extracted successfully.";
            } else {
                extract_error_msg_ = err.empty() ? "Extraction failed." : err;
            }
        }
        extract_finished_ok_.store(ok);
        extract_running_.store(false);
        extract_finished_dirty_.store(true);
    });
}

void OverlayUI::try_mount_configured_rom() {
    error_banner_.clear();
    status_banner_.clear();
    dol_info_.reset();
    inspected_rel_.reset();
    inspected_rel_name_.clear();
    if (config_.rom_path.empty()) {
        return;
    }
    std::filesystem::path arcade_dir;
    if (config_.use_arcade_hd_textures && has_valid_arcade_hd_assets(paths_)) {
        arcade_dir = paths_.assets_arcade_hd_dir;
    }
    std::string err;
    if (disc_.mount(config_.rom_path, config_.mod_override_dir, &err, arcade_dir)) {
        const auto& h = disc_.header();
        status_banner_ = "Mounted " + h.game_id + " (" + h.container_format + "/" +
                         h.compression_name + ") - " + std::to_string(disc_.file_count()) + " FST entries.";
        if (!h.is_fzero_gx_usa) {
            error_banner_ = "Warning: Expected USA GFZE01, found " + h.game_id + ".";
        }
        std::vector<uint8_t> dol_bytes;
        if (disc_.read_dol(dol_bytes)) {
            DolInfo parsed{};
            if (parse_dol_header(dol_bytes, parsed)) {
                dol_info_ = std::move(parsed);
            }
        }
    } else {
        error_banner_ = err;
    }
}

void OverlayUI::start_sha1_verification(bool logical_disc_stream) {
    if (sha1_running_.load()) {
        return;
    }
    if (sha1_thread_.joinable()) {
        sha1_thread_.join();
    }
    sha1_running_.store(true);
    sha1_progress_.store(0.0f);
    {
        std::lock_guard lock(sha1_mutex_);
        sha1_result_hex_.clear();
        sha1_error_.clear();
    }

    const std::filesystem::path raw_path = config_.rom_path;
    sha1_thread_ = std::jthread([this, logical_disc_stream, raw_path](std::stop_token st) {
        std::string hex;
        auto cb = [&](uint64_t done, uint64_t total) -> bool {
            if (total > 0) {
                sha1_progress_.store(static_cast<float>(done) / static_cast<float>(total));
            }
            return !st.stop_requested();
        };
        const bool ok = logical_disc_stream && disc_.is_mounted()
                            ? disc_.compute_logical_sha1(hex, cb)
                            : DiscImage::compute_sha1(raw_path, hex, cb);
        std::lock_guard lock(sha1_mutex_);
        if (ok) {
            sha1_result_hex_ = hex;
        } else if (!st.stop_requested()) {
            sha1_error_ = "Failed computing SHA-1.";
        }
        sha1_running_.store(false);
    });
}

void OverlayUI::start_rom_file_picker() {
    static const SDL_DialogFileFilter filters[] = {
        {"GameCube Disc Images", "iso;gcm;rvz;wia"},
        {"All Files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* filelist, int) {
            if (!userdata || !filelist || !filelist[0]) return;
            auto* self = static_cast<OverlayUI*>(userdata);
            std::lock_guard lock(self->dialog_mutex_);
            self->pending_rom_pick_ = filelist[0];
        },
        this, window_, filters, 2,
        config_.rom_path.empty() ? nullptr : config_.rom_path.c_str(), false);
}

void OverlayUI::start_extract_base_iso_picker() {
    static const SDL_DialogFileFilter filters[] = {
        {"GameCube Disc Images", "iso;gcm;rvz;wia"},
        {"All Files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* filelist, int) {
            if (!userdata || !filelist || !filelist[0]) return;
            auto* self = static_cast<OverlayUI*>(userdata);
            std::lock_guard lock(self->dialog_mutex_);
            self->pending_extract_base_pick_ = filelist[0];
        },
        this, window_, filters, 2, nullptr, false);
}

void OverlayUI::start_extract_arcade_iso_picker() {
    static const SDL_DialogFileFilter filters[] = {
        {"Triforce / GameCube Disc Images", "iso;gcm;rvz;wia"},
        {"All Files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* filelist, int) {
            if (!userdata || !filelist || !filelist[0]) return;
            auto* self = static_cast<OverlayUI*>(userdata);
            std::lock_guard lock(self->dialog_mutex_);
            self->pending_extract_arcade_pick_ = filelist[0];
        },
        this, window_, filters, 2, nullptr, false);
}

void OverlayUI::start_mod_dir_picker() {
    SDL_ShowOpenFolderDialog(
        [](void* userdata, const char* const* filelist, int) {
            if (!userdata || !filelist || !filelist[0]) return;
            auto* self = static_cast<OverlayUI*>(userdata);
            std::lock_guard lock(self->dialog_mutex_);
            self->pending_mod_dir_pick_ = filelist[0];
        },
        this, window_,
        config_.mod_override_dir.empty() ? nullptr : config_.mod_override_dir.c_str(), false);
}

void OverlayUI::start_preset_file_picker() {
    static const SDL_DialogFileFilter filters[] = {
        {"RetroArch Slang Shader Preset", "slangp"},
        {"All Files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* filelist, int) {
            if (!userdata || !filelist || !filelist[0]) return;
            auto* self = static_cast<OverlayUI*>(userdata);
            std::lock_guard lock(self->dialog_mutex_);
            self->pending_preset_pick_ = filelist[0];
        },
        this, window_, filters, 2,
        paths_.shaders_dir.string().c_str(), false);
}

void OverlayUI::start_librashader_lib_picker() {
    static const SDL_DialogFileFilter filters[] = {
        {"Shared Library", "so;dll;dylib"},
        {"All Files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* filelist, int) {
            if (!userdata || !filelist || !filelist[0]) return;
            auto* self = static_cast<OverlayUI*>(userdata);
            std::lock_guard lock(self->dialog_mutex_);
            self->pending_libra_lib_pick_ = filelist[0];
        },
        this, window_, filters, 2, nullptr, false);
}

void OverlayUI::draw() {
    if (config_.show_fps_hud) {
        draw_hud_badge();
    }
    if (!overlay_open_) {
        return;
    }
    if (show_asset_setup_) {
        draw_first_run_wizard();
    } else {
        draw_settings_window();
    }
}

void OverlayUI::draw_extraction_progress_ui() {
    if (extract_running_.load()) {
        const float p = extract_progress_.load();
        const uint64_t f_done = extract_files_done_.load();
        const uint64_t f_tot = extract_files_total_.load();
        const double mb_done = static_cast<double>(extract_bytes_done_.load()) / (1024.0 * 1024.0);
        const double mb_tot = static_cast<double>(extract_bytes_total_.load()) / (1024.0 * 1024.0);
        char overlay_txt[128];
        std::snprintf(overlay_txt, sizeof(overlay_txt),
                      "%s: %llu / %llu files (%.1f / %.1f MiB)",
                      extract_is_arcade_.load() ? "Extracting Arcade HD" : "Extracting GameCube Assets",
                      static_cast<unsigned long long>(f_done),
                      static_cast<unsigned long long>(f_tot),
                      mb_done, mb_tot);
        ImGui::ProgressBar(p, ImVec2(-1.0f, 0.0f), overlay_txt);
        std::string cur_file;
        {
            std::lock_guard lock(extract_mutex_);
            cur_file = extract_current_file_;
        }
        if (!cur_file.empty()) {
            ImGui::TextDisabled("Current: %s", cur_file.c_str());
        }
        if (ImGui::Button("Cancel Extraction")) {
            extract_thread_.request_stop();
        }
    } else {
        std::lock_guard lock(extract_mutex_);
        if (!extract_status_msg_.empty()) {
            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f), "%s", extract_status_msg_.c_str());
        }
        if (!extract_error_msg_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", extract_error_msg_.c_str());
        }
    }
}

void OverlayUI::draw_hud_badge() {
    const auto& d = renderer_.diagnostics();
    ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##HudBadge", nullptr, flags)) {
        std::string mode_lbl;
        if (sofdec_.is_playing()) {
            mode_lbl = sofdec_.label();
        } else if (renderer_.gx_backend().has_scene()) {
            const auto& gx = renderer_.gx_backend();
            mode_lbl = gx.scene_label() + " (" + std::to_string(gx.total_triangles()) + " tris)";
        } else if (disc_.is_mounted()) {
            mode_lbl = disc_.header().game_id;
        } else {
            mode_lbl = "Calibration Mode";
        }
        ImGui::Text("FPS: %.1f (%.2f ms) | GX %ux%u | %s | %s | [%s / Guide: Menu]",
                    d.current_fps, d.avg_frame_ms, d.internal_width, d.internal_height,
                    mode_lbl.c_str(), FZGX_GIT_SHA, config_.overlay_hotkey.c_str());
        if (perf_.is_logging()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f), "[REC]");
        }
        if (config_.show_detailed_perf_hud) {
            const PerfStats rs = perf_.rolling_stats();
            if (rs.event_sample_count > 0) {
                ImGui::Text("1%%Low: %.1f | P99: %.2fms | In->Pres: %.2fms | Ev->Pres: %.2fms | Sim: %.2fms | Wait: %.2fms | Spikes: %llu",
                            rs.one_percent_low_fps, rs.p99_frame_ms,
                            rs.avg_input_to_present_ms, rs.avg_event_to_present_ms,
                            rs.avg_sim_ms, rs.avg_render_wait_ms,
                            static_cast<unsigned long long>(rs.spike_count));
            } else {
                ImGui::Text("1%%Low: %.1f | P99: %.2fms | In->Pres: %.2fms | Sim: %.2fms | Wait: %.2fms | Spikes: %llu",
                            rs.one_percent_low_fps, rs.p99_frame_ms,
                            rs.avg_input_to_present_ms,
                            rs.avg_sim_ms, rs.avg_render_wait_ms,
                            static_cast<unsigned long long>(rs.spike_count));
            }
        }
    }
    ImGui::End();
}

void OverlayUI::draw_first_run_wizard() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(720.0f, 520.0f), ImGuiCond_FirstUseEver);

    if (ImGui::Begin("F-Zero GX PC - Asset Setup", nullptr,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextWrapped(
            "Welcome to F-Zero GX PC.\n"
            "No copyrighted game assets are included with this application. "
            "Extract your legally dumped F-Zero GX GameCube image (.iso / .gcm / .rvz / .wia) once "
            "into this installation, and optionally overlay high-resolution textures from an "
            "F-Zero AX (Triforce arcade) image.");
        ImGui::TextDisabled("Install directory: %s", paths_.assets_dir.string().c_str());
        ImGui::Separator();

        const bool base_ready = has_valid_base_assets(paths_);
        const bool arcade_ready = has_valid_arcade_hd_assets(paths_);
        const bool busy = extract_running_.load();

        ImGui::SeparatorText("1. F-Zero GX GameCube Assets (Required)");
        if (base_ready) {
            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f),
                               "Installed: %s (%llu files, %.1f MiB)",
                               asset_manifest_.base_game_id.c_str(),
                               static_cast<unsigned long long>(asset_manifest_.base_file_count),
                               static_cast<double>(asset_manifest_.base_total_bytes) / (1024.0 * 1024.0));
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f), "Not installed yet.");
        }
        ImGui::BeginDisabled(busy);
        if (ImGui::Button(base_ready ? "Re-extract from GameCube ISO..." : "Extract from GameCube ISO...",
                          ImVec2(280.0f, 34.0f))) {
            start_extract_base_iso_picker();
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        ImGui::SeparatorText("2. F-Zero AX Arcade High-Res Textures (Optional)");
        if (arcade_ready) {
            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f),
                               "Installed: %s (%llu texture files, %.1f MiB)",
                               asset_manifest_.arcade_game_id.c_str(),
                               static_cast<unsigned long long>(asset_manifest_.arcade_file_count),
                               static_cast<double>(asset_manifest_.arcade_total_bytes) / (1024.0 * 1024.0));
        } else {
            ImGui::TextDisabled("Optional: select a Triforce F-Zero AX .iso / .gcm / .rvz to extract HD .tpl textures.");
        }
        ImGui::BeginDisabled(busy);
        if (ImGui::Button(arcade_ready ? "Re-extract from Arcade ISO..." : "Extract from Arcade ISO (HD Textures)...",
                          ImVec2(310.0f, 34.0f))) {
            start_extract_arcade_iso_picker();
        }
        ImGui::EndDisabled();
        if (arcade_ready) {
            ImGui::SameLine();
            if (ImGui::Checkbox("Enable Arcade HD Textures", &config_.use_arcade_hd_textures)) {
                config_dirty_ = true;
                save_config(paths_.config_file, config_);
                if (base_ready && !game_running_) {
                    try_mount_extracted_assets();
                }
            }
        }

        ImGui::Spacing();
        draw_extraction_progress_ui();

        if (!status_banner_.empty()) {
            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f), "%s", status_banner_.c_str());
        }
        if (!error_banner_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", error_banner_.c_str());
        }

        ImGui::Separator();
        ImGui::BeginDisabled(!base_ready || busy);
        if (ImGui::Button("Launch F-Zero GX", ImVec2(220.0f, 38.0f))) {
            config_.first_run_completed = true;
            save_config(paths_.config_file, config_);
            if (try_mount_extracted_assets()) {
                show_asset_setup_ = false;
                overlay_open_ = false;
                boot_requested_ = true;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("Open Settings / Direct ISO Mode", ImVec2(250.0f, 38.0f))) {
            config_.first_run_completed = true;
            save_config(paths_.config_file, config_);
            show_asset_setup_ = false;
            overlay_open_ = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Quit", ImVec2(90.0f, 38.0f))) {
            quit_requested_ = true;
        }
    }
    ImGui::End();
}

void OverlayUI::draw_settings_window() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(880.0f, 620.0f), ImGuiCond_FirstUseEver);

    bool open = overlay_open_;
    if (ImGui::Begin("F-Zero GX PC - Global Settings", &open)) {
        if (ImGui::BeginTabBar("SettingsTabs")) {
            if (ImGui::BeginTabItem("General & ROM")) {
                tab_general_rom();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Disc & Assets")) {
                tab_disc_assets();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("3D GX Viewer")) {
                tab_gx_viewer();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Video & Aspect")) {
                tab_video_aspect();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Shaders & Post-FX")) {
                tab_shaders();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Controllers")) {
                tab_controllers();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Audio & FMV")) {
                tab_audio_fmv();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Cheats")) {
                tab_cheats();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::Separator();
        if (ImGui::Button("Save Config")) {
            std::string err;
            if (save_config(paths_.config_file, config_, &err)) {
                config_dirty_ = false;
                status_banner_ = "Saved config to " + paths_.config_file.string();
            } else {
                error_banner_ = err;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset Defaults")) {
            const std::string kept_rom = config_.rom_path;
            config_ = make_default_config();
            config_.rom_path = kept_rom;
            config_.first_run_completed = true;
            config_dirty_ = true;
            audio_.apply_config(config_);
            renderer_.apply_video_config(config_);
            renderer_.reload_librashader(config_);
        }
        ImGui::SameLine();
        if (ImGui::Button("Close Overlay (F1)")) {
            open = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Quit App")) {
            quit_requested_ = true;
        }
        if (config_dirty_) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f), "(Unsaved changes)");
        }
    }
    ImGui::End();
    overlay_open_ = open;
}

void OverlayUI::tab_general_rom() {
    ImGui::Text("Config File: %s", paths_.config_file.string().c_str());

    ImGui::SeparatorText("Installed Game Assets");
    const bool base_ready = has_valid_base_assets(paths_);
    const bool arcade_ready = has_valid_arcade_hd_assets(paths_);
    const bool busy = extract_running_.load();

    if (base_ready) {
        ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f),
                           "GameCube Base: %s (%llu files, %.1f MiB)",
                           asset_manifest_.base_game_id.c_str(),
                           static_cast<unsigned long long>(asset_manifest_.base_file_count),
                           static_cast<double>(asset_manifest_.base_total_bytes) / (1024.0 * 1024.0));
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f), "GameCube Base: Not extracted");
    }

    if (arcade_ready) {
        ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f),
                           "Arcade HD Textures: %s (%llu texture files, %.1f MiB)",
                           asset_manifest_.arcade_game_id.c_str(),
                           static_cast<unsigned long long>(asset_manifest_.arcade_file_count),
                           static_cast<double>(asset_manifest_.arcade_total_bytes) / (1024.0 * 1024.0));
    } else {
        ImGui::TextDisabled("Arcade HD Textures: Not extracted");
    }

    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Extract / Re-extract GameCube ISO...")) {
        start_extract_base_iso_picker();
    }
    ImGui::SameLine();
    if (ImGui::Button("Extract / Re-extract Arcade HD ISO...")) {
        start_extract_arcade_iso_picker();
    }
    ImGui::EndDisabled();

    if (arcade_ready) {
        if (ImGui::Checkbox("Use F-Zero AX High-Resolution Textures", &config_.use_arcade_hd_textures)) {
            config_dirty_ = true;
            save_config(paths_.config_file, config_);
            if (game_running_) {
                assets_need_restart_ = true;
            } else if (base_ready) {
                try_mount_extracted_assets();
            } else if (!config_.rom_path.empty()) {
                try_mount_configured_rom();
            }
        }
    }

    draw_extraction_progress_ui();
    if (assets_need_restart_) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f),
                           "Updated assets/overlays will take effect the next time F-Zero GX is launched.");
    }

    ImGui::SeparatorText("Mod Overrides & Direct ISO Mount (Advanced)");
    char rom_buf[512]{};
    copy_string_to_buf(config_.rom_path, rom_buf, sizeof(rom_buf));
    if (ImGui::InputText("ROM Path (.rvz/.iso/.gcm)", rom_buf, sizeof(rom_buf))) {
        config_.rom_path = rom_buf;
        config_dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse##rom")) {
        start_rom_file_picker();
    }

    char mod_buf[512]{};
    copy_string_to_buf(config_.mod_override_dir, mod_buf, sizeof(mod_buf));
    if (ImGui::InputText("Mod Override Dir", mod_buf, sizeof(mod_buf))) {
        config_.mod_override_dir = mod_buf;
        config_dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse##mod")) {
        start_mod_dir_picker();
    }

    ImGui::BeginDisabled(game_running_);
    if (ImGui::Button("Mount / Remount Disc")) {
        try_mount_configured_rom();
    }
    ImGui::SameLine();
    if (ImGui::Button("Verify Logical ISO SHA-1") && !config_.rom_path.empty()) {
        start_sha1_verification(disc_.is_mounted());
    }
    ImGui::EndDisabled();

    if (sha1_running_.load()) {
        ImGui::ProgressBar(sha1_progress_.load(), ImVec2(-1.0f, 0.0f), "Computing Logical SHA-1...");
    } else {
        std::lock_guard lock(sha1_mutex_);
        if (!sha1_result_hex_.empty()) {
            ImGui::Text("Logical ISO SHA-1: %s", sha1_result_hex_.c_str());
        } else if (!sha1_error_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", sha1_error_.c_str());
        }
    }

    if (!status_banner_.empty()) {
        ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.50f, 1.0f), "%s", status_banner_.c_str());
    }
    if (!error_banner_.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", error_banner_.c_str());
    }

    if (disc_.is_mounted()) {
        const auto& h = disc_.header();
        ImGui::SeparatorText("Mounted Disc Info");
        ImGui::Text("Game ID: %s | Format: %s (%s) | Title: %s",
                    h.game_id.c_str(), h.container_format.c_str(),
                    h.compression_name.c_str(), h.internal_title.c_str());
        ImGui::Text("Logical ISO: %.2f MiB | Chunk: %u KiB | DOL: 0x%X | FST Entries: %zu",
                    static_cast<double>(h.logical_iso_size) / (1024.0 * 1024.0),
                    h.chunk_size / 1024u, h.dol_offset, disc_.file_count());
    }

    ImGui::SeparatorText("Game");
    if (game_running_) {
        ImGui::Text("Game running (native main.dol boot).");
    } else {
        // The SHA-1 worker reads the disc on another thread; the game must not share it.
        ImGui::BeginDisabled(!disc_.is_mounted() || sha1_running_.load());
        if (ImGui::Button("Boot Game")) {
            boot_requested_ = true;
        }
        ImGui::EndDisabled();
    }
    if (!boot_status_.empty()) {
        ImGui::TextWrapped("%s", boot_status_.c_str());
    }

    ImGui::SeparatorText("Virtual Memory Cards (Dolphin GCI Folders)");
    ImGui::Text("Slot A (%zu files): %s", card_.files(0).size(), card_.slot_dir(0).string().c_str());
    ImGui::Text("Slot B (%zu files): %s", card_.files(1).size(), card_.slot_dir(1).string().c_str());
    if (ImGui::Button("Rescan Memory Cards")) {
        card_.refresh_slot(0);
        card_.refresh_slot(1);
    }

    ImGui::SeparatorText("Overlay Behavior");
    if (ImGui::Checkbox("Show FPS & Diagnostics Badge", &config_.show_fps_hud)) config_dirty_ = true;
    if (ImGui::Checkbox("Pause Simulation While Overlay Open", &config_.pause_when_overlay_open)) config_dirty_ = true;
}

void OverlayUI::open_gma_bytes(std::span<const uint8_t> gma_bytes,
                               const std::optional<std::vector<uint8_t>>& tpl_bytes,
                               const std::string& label) {
    GmaArchive gma;
    std::string err;
    if (!gma.load(gma_bytes, true, &err)) {
        asset_action_status_ = "GMA load failed (" + label + "): " + err;
        return;
    }

    TplArchive tpl;
    const TplArchive* tpl_ptr = nullptr;
    if (tpl_bytes.has_value() && !tpl_bytes->empty()) {
        std::string tpl_err;
        if (tpl.load(*tpl_bytes, true, &tpl_err)) {
            tpl_ptr = &tpl;
        }
    }

    sofdec_.close();
    audio_.clear_fmv_pcm();
    renderer_.clear_fmv_frame();

    if (renderer_.gx_backend().upload_gma_scene(gma, tpl_ptr, label, &err)) {
        const auto& gx = renderer_.gx_backend();
        asset_action_status_ = "Loaded 3D GMA: " + label + " (" +
                               std::to_string(gma.valid_model_count()) + " models, " +
                               std::to_string(gx.total_triangles()) + " tris" +
                               (tpl_ptr ? ", " + std::to_string(tpl_ptr->valid_texture_count()) + " textures)" : ", untextured)");
        overlay_open_ = false;
    } else {
        asset_action_status_ = "GX upload failed (" + label + "): " + err;
    }
}

void OverlayUI::open_tpl_bytes(std::span<const uint8_t> tpl_bytes, const std::string& label) {
    TplArchive tpl;
    std::string err;
    if (!tpl.load(tpl_bytes, true, &err)) {
        asset_action_status_ = "TPL load failed (" + label + "): " + err;
        return;
    }
    inspected_tpl_name_ = label;
    inspected_tpl_ = std::move(tpl);
    asset_action_status_ = "Loaded TPL: " + label + " (" +
                           std::to_string(inspected_tpl_->valid_texture_count()) + "/" +
                           std::to_string(inspected_tpl_->textures().size()) + " valid textures)";
}

void OverlayUI::open_arc_bytes(std::span<const uint8_t> arc_bytes, const std::string& label) {
    U8Archive arc;
    std::string err;
    if (!arc.load(arc_bytes, true, &err)) {
        asset_action_status_ = "U8 ARC load failed (" + label + "): " + err;
        return;
    }
    open_arc_name_ = label;
    open_arc_ = std::move(arc);
    asset_action_status_ = "Opened ARC: " + label + " (" +
                           std::to_string(open_arc_->file_count()) + " inner files)";
}

void OverlayUI::tab_disc_assets() {
    if (!disc_.is_mounted()) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f),
                           "No disc mounted. Select your F-Zero GX (.rvz / .iso / .gcm) in General & ROM.");
        return;
    }

    const auto& h = disc_.header();
    ImGui::Text("Disc: %s (%s / %s) | %zu FST entries",
                h.game_id.c_str(), h.container_format.c_str(),
                h.compression_name.c_str(), disc_.file_count());

    if (dol_info_.has_value()) {
        ImGui::Text("main.dol: Entry 0x%08X | Code %.1f KiB | Data %.1f KiB | BSS %.1f KiB | SHA-1 %.12s...",
                    dol_info_->entry_point,
                    static_cast<double>(dol_info_->total_code_bytes) / 1024.0,
                    static_cast<double>(dol_info_->total_data_bytes) / 1024.0,
                    static_cast<double>(dol_info_->bss_size) / 1024.0,
                    dol_info_->sha1_hex.c_str());
    }

    if (!asset_action_status_.empty()) {
        ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.55f, 1.0f), "%s", asset_action_status_.c_str());
    }

    ImGui::Separator();
    ImGui::SetNextItemWidth(220.0f);
    ImGui::InputTextWithHint("##asset_filter", "Filter path (e.g. bgm, car, mute, rel)...",
                             asset_filter_, sizeof(asset_filter_));
    ImGui::SameLine();
    ImGui::RadioButton("All", &asset_category_, 0); ImGui::SameLine();
    ImGui::RadioButton("3D (.gma)", &asset_category_, 1); ImGui::SameLine();
    ImGui::RadioButton("Tex (.tpl)", &asset_category_, 2); ImGui::SameLine();
    ImGui::RadioButton("Arc (.arc)", &asset_category_, 3); ImGui::SameLine();
    ImGui::RadioButton("ADX", &asset_category_, 4); ImGui::SameLine();
    ImGui::RadioButton("FMV", &asset_category_, 5); ImGui::SameLine();
    ImGui::RadioButton("REL", &asset_category_, 6);

    const bool has_subpanel = inspected_rel_.has_value() || open_arc_.has_value() || inspected_tpl_.has_value();
    const float table_h = has_subpanel ? 195.0f : 330.0f;
    if (ImGui::BeginTable("FstTable", 3,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                          ImGuiTableFlags_Resizable,
                          ImVec2(0.0f, table_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Disc Path", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 95.0f);
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 220.0f);
        ImGui::TableHeadersRow();

        int row_id = 0;
        for (const auto& entry : disc_.files()) {
            if (entry.is_dir) continue;
            if (!icontains(entry.path, asset_filter_)) continue;
            if (asset_category_ == 1 && !has_asset_ext(entry.path, ".gma", ".gma.lz")) continue;
            if (asset_category_ == 2 && !has_asset_ext(entry.path, ".tpl", ".tpl.lz")) continue;
            if (asset_category_ == 3 && !has_asset_ext(entry.path, ".arc", ".arc.lz")) continue;
            if (asset_category_ == 4 && !ends_with_ci(entry.path, ".adx")) continue;
            if (asset_category_ == 5 && !ends_with_ci(entry.path, ".sfd")) continue;
            if (asset_category_ == 6 && !ends_with_ci(entry.path, ".rel")) continue;

            ImGui::TableNextRow();
            ImGui::PushID(row_id++);

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(entry.path.c_str());

            ImGui::TableSetColumnIndex(1);
            if (entry.size >= 1024 * 1024) {
                ImGui::Text("%.2f MiB", static_cast<double>(entry.size) / (1024.0 * 1024.0));
            } else {
                ImGui::Text("%.1f KiB", static_cast<double>(entry.size) / 1024.0);
            }

            ImGui::TableSetColumnIndex(2);
            if (has_asset_ext(entry.path, ".gma", ".gma.lz")) {
                if (ImGui::SmallButton("View 3D")) {
                    std::vector<uint8_t> gma_bytes;
                    if (disc_.read_file(entry.path, gma_bytes)) {
                        const std::string stem = make_companion_tpl_stem(entry.path);
                        std::optional<std::vector<uint8_t>> tpl_bytes;
                        std::vector<uint8_t> tmp;
                        if (disc_.read_file(stem + ".tpl.lz", tmp) || disc_.read_file(stem + ".tpl", tmp)) {
                            tpl_bytes = std::move(tmp);
                        }
                        open_gma_bytes(gma_bytes, tpl_bytes, entry.path);
                    } else {
                        asset_action_status_ = "Failed reading " + entry.path;
                    }
                }
                ImGui::SameLine();
            } else if (has_asset_ext(entry.path, ".tpl", ".tpl.lz")) {
                if (ImGui::SmallButton("Inspect TPL")) {
                    std::vector<uint8_t> tpl_bytes;
                    if (disc_.read_file(entry.path, tpl_bytes)) {
                        open_tpl_bytes(tpl_bytes, entry.path);
                    } else {
                        asset_action_status_ = "Failed reading " + entry.path;
                    }
                }
                ImGui::SameLine();
            } else if (has_asset_ext(entry.path, ".arc", ".arc.lz")) {
                if (ImGui::SmallButton("Open ARC")) {
                    std::vector<uint8_t> arc_bytes;
                    if (disc_.read_file(entry.path, arc_bytes)) {
                        open_arc_bytes(arc_bytes, entry.path);
                    } else {
                        asset_action_status_ = "Failed reading " + entry.path;
                    }
                }
                ImGui::SameLine();
            } else if (ends_with_ci(entry.path, ".adx")) {
                if (ImGui::SmallButton("Play")) {
                    std::vector<uint8_t> bytes;
                    std::string err;
                    if (disc_.read_file(entry.path, bytes) &&
                        audio_.play_adx(std::move(bytes), entry.path, true, &err)) {
                        asset_action_status_ = "Playing ADX: " + entry.path;
                    } else {
                        asset_action_status_ = "ADX play failed: " + err;
                    }
                }
                ImGui::SameLine();
            } else if (ends_with_ci(entry.path, ".sfd")) {
                if (ImGui::SmallButton("Play FMV")) {
                    std::vector<uint8_t> bytes;
                    std::string err;
                    audio_.stop_adx();
                    audio_.clear_fmv_pcm();
                    if (disc_.read_file(entry.path, bytes) &&
                        sofdec_.open_from_memory(std::move(bytes), entry.path, &err)) {
                        asset_action_status_ = "Playing Sofdec FMV: " + entry.path + " (Press F1 to toggle menu)";
                        overlay_open_ = false;
                    } else {
                        asset_action_status_ = "FMV open failed: " + err;
                    }
                }
                ImGui::SameLine();
            } else if (ends_with_ci(entry.path, ".rel")) {
                if (ImGui::SmallButton("Inspect")) {
                    std::vector<uint8_t> bytes;
                    RelInfo rel{};
                    if (disc_.read_file(entry.path, bytes) && parse_rel_header(bytes, rel)) {
                        inspected_rel_ = std::move(rel);
                        inspected_rel_name_ = entry.path;
                    } else {
                        asset_action_status_ = "Failed parsing REL header: " + entry.path;
                    }
                }
                ImGui::SameLine();
            }

            if (ImGui::SmallButton("Extract")) {
                std::vector<uint8_t> bytes;
                if (disc_.read_file(entry.path, bytes)) {
                    const std::filesystem::path base =
                        config_.mod_override_dir.empty()
                            ? (paths_.data_dir / "extracted")
                            : std::filesystem::path(config_.mod_override_dir);
                    const std::filesystem::path out_file = base / entry.path;
                    std::error_code ec;
                    std::filesystem::create_directories(out_file.parent_path(), ec);
                    std::ofstream out(out_file, std::ios::binary);
                    if (out && out.write(reinterpret_cast<const char*>(bytes.data()),
                                         static_cast<std::streamsize>(bytes.size()))) {
                        asset_action_status_ = "Extracted to " + out_file.string();
                    } else {
                        asset_action_status_ = "Failed writing " + out_file.string();
                    }
                } else {
                    asset_action_status_ = "Failed reading " + entry.path + " from disc.";
                }
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (open_arc_.has_value()) {
        ImGui::SeparatorText(("U8 Archive Explorer: " + open_arc_name_).c_str());
        if (ImGui::SmallButton("Close Archive")) {
            open_arc_.reset();
        } else if (ImGui::BeginTable("ArcTable", 3,
                                     ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                                     ImVec2(0.0f, 130.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Archive Path", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 90.0f);
            ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 175.0f);
            ImGui::TableHeadersRow();

            int aid = 0;
            for (const auto& ae : open_arc_->entries()) {
                if (ae.is_dir) continue;
                ImGui::TableNextRow();
                ImGui::PushID(100000 + aid++);
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(ae.path.c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.1f KiB", static_cast<double>(ae.size) / 1024.0);
                ImGui::TableSetColumnIndex(2);

                if (has_asset_ext(ae.path, ".gma", ".gma.lz")) {
                    if (ImGui::SmallButton("View 3D")) {
                        const auto gspan = open_arc_->entry_bytes(ae);
                        const std::string stem = make_companion_tpl_stem(ae.path);
                        std::optional<std::vector<uint8_t>> tpl_bytes;
                        std::vector<uint8_t> tmp;
                        if (open_arc_->read_file(stem + ".tpl", tmp) ||
                            open_arc_->read_file(stem + ".tpl.lz", tmp)) {
                            tpl_bytes = std::move(tmp);
                        } else {
                            // Prefer a .tpl in the same directory (e.g. bfalcon_02.gma -> bfalcon_sv0.tpl),
                            // then fallback to the first .tpl in the archive.
                            const auto slash = ae.path.rfind('/');
                            const std::string dir = (slash != std::string::npos) ? ae.path.substr(0, slash + 1) : std::string{};
                            const U8Entry* fallback_tpl = nullptr;
                            for (const auto& cand : open_arc_->entries()) {
                                if (!cand.is_dir && has_asset_ext(cand.path, ".tpl", ".tpl.lz")) {
                                    if (!dir.empty() && cand.path.starts_with(dir)) {
                                        fallback_tpl = &cand;
                                        break;
                                    }
                                    if (!fallback_tpl) {
                                        fallback_tpl = &cand;
                                    }
                                }
                            }
                            if (fallback_tpl) {
                                auto sp = open_arc_->entry_bytes(*fallback_tpl);
                                tpl_bytes.emplace(sp.begin(), sp.end());
                            }
                        }
                        open_gma_bytes(gspan, tpl_bytes, open_arc_name_ + ":" + ae.path);
                    }
                    ImGui::SameLine();
                } else if (has_asset_ext(ae.path, ".tpl", ".tpl.lz")) {
                    if (ImGui::SmallButton("Inspect TPL")) {
                        open_tpl_bytes(open_arc_->entry_bytes(ae), open_arc_name_ + ":" + ae.path);
                    }
                    ImGui::SameLine();
                }

                if (ImGui::SmallButton("Extract")) {
                    const auto sp = open_arc_->entry_bytes(ae);
                    const std::filesystem::path base =
                        config_.mod_override_dir.empty()
                            ? (paths_.data_dir / "extracted" / "arc")
                            : (std::filesystem::path(config_.mod_override_dir) / "arc");
                    const std::filesystem::path out_file = base / ae.path;
                    std::error_code ec;
                    std::filesystem::create_directories(out_file.parent_path(), ec);
                    std::ofstream out(out_file, std::ios::binary);
                    if (out && out.write(reinterpret_cast<const char*>(sp.data()),
                                         static_cast<std::streamsize>(sp.size()))) {
                        asset_action_status_ = "Extracted ARC entry to " + out_file.string();
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    if (inspected_tpl_.has_value()) {
        ImGui::SeparatorText(("TPL Inspector: " + inspected_tpl_name_).c_str());
        if (ImGui::SmallButton("Close TPL Inspector")) {
            inspected_tpl_.reset();
        } else {
            const auto& texs = inspected_tpl_->textures();
            ImGui::SameLine();
            ImGui::Text("%zu entries (%zu valid)", texs.size(), inspected_tpl_->valid_texture_count());
            if (ImGui::BeginTable("TplTable", 4,
                                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                                  ImVec2(0.0f, 115.0f))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 45.0f);
                ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 95.0f);
                ImGui::TableSetupColumn("Format", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthFixed, 95.0f);
                ImGui::TableHeadersRow();
                for (size_t i = 0; i < texs.size(); ++i) {
                    const auto& t = texs[i];
                    ImGui::TableNextRow();
                    ImGui::PushID(200000 + static_cast<int>(i));
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%zu", i);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%ux%u", t.width, t.height);
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%s%s", gx_tex_fmt_name(t.format), t.valid ? "" : " (empty)");
                    ImGui::TableSetColumnIndex(3);
                    if (t.valid && ImGui::SmallButton("View")) {
                        std::string err;
                        if (renderer_.gx_backend().upload_tpl_preview(*inspected_tpl_, static_cast<int>(i),
                                                                      inspected_tpl_name_, &err)) {
                            overlay_open_ = false;
                        } else {
                            asset_action_status_ = err;
                        }
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }
    }

    if (inspected_rel_.has_value()) {
        const auto& r = *inspected_rel_;
        ImGui::SeparatorText(("REL Inspector: " + inspected_rel_name_).c_str());
        ImGui::Text("ID: %u | Version: %u | Sections: %u | BSS: 0x%X | SHA-1: %.16s...",
                    r.id, r.version, r.num_sections, r.bss_size, r.sha1_hex.c_str());
        if (ImGui::SmallButton("Close REL Inspector")) {
            inspected_rel_.reset();
        }
    }
}

void OverlayUI::tab_gx_viewer() {
    auto& gx = renderer_.gx_backend();
    if (ImGui::Button("Launch Live GX / EFB Test Scene")) {
        sofdec_.close();
        audio_.clear_fmv_pcm();
        renderer_.clear_fmv_frame();
        gx.enable_live_demo_scene();
        overlay_open_ = false;
        return;
    }

    if (!gx.has_scene()) {
        ImGui::TextWrapped(
            "No 3D GX model or texture is currently loaded in the viewport.\n"
            "Click 'Launch Live GX / EFB Test Scene' above to test live GX draws, multi-stage TEV, "
            "Hor+ projection, and mid-frame EFB copy-to-texture, or open 'Disc & Assets' to load a .gma/.tpl/.arc.");
        return;
    }

    auto& vs = gx.viewer_state();
    ImGui::SameLine();
    if (ImGui::Button("Return to Calibration Scene")) {
        gx.clear_scene();
        return;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset / Auto-Frame Camera")) {
        gx.auto_frame_camera();
    }

    ImGui::Text("Active Scene: %s", gx.scene_label().c_str());
    ImGui::Text("Models: %zu | Submeshes: %zu | Triangles: %zu | Textures: %zu | Max TEV Stages: %u | EFB Copies: %u",
                gx.model_summaries().size(), gx.total_submeshes(),
                gx.total_triangles(), gx.texture_summaries().size(),
                gx.last_max_tev_stages(), gx.last_efb_copies());

    ImGui::SeparatorText("Model & Camera");
    const auto& models = gx.model_summaries();
    std::string preview_lbl = "All Models";
    if (vs.selected_model_index >= 0 && static_cast<size_t>(vs.selected_model_index) < models.size()) {
        preview_lbl = models[static_cast<size_t>(vs.selected_model_index)].name;
    }
    if (ImGui::BeginCombo("Selected Model", preview_lbl.c_str())) {
        if (ImGui::Selectable("All Models", vs.selected_model_index == -1)) {
            vs.selected_model_index = -1;
            gx.auto_frame_camera();
        }
        for (size_t i = 0; i < models.size(); ++i) {
            if (!models[i].valid) continue;
            const std::string item = std::to_string(i) + ": " + models[i].name +
                                     " (" + std::to_string(models[i].triangle_count) + " tris)";
            if (ImGui::Selectable(item.c_str(), vs.selected_model_index == static_cast<int>(i))) {
                vs.selected_model_index = static_cast<int>(i);
                gx.auto_frame_camera();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::Checkbox("Auto-Rotate", &vs.auto_rotate);
    ImGui::SliderFloat("Field of View (deg)", &vs.fov_y_deg, 20.0f, 100.0f);
    ImGui::SliderFloat("Yaw (deg)", &vs.yaw_deg, -360.0f, 360.0f);
    ImGui::SliderFloat("Pitch (deg)", &vs.pitch_deg, -89.0f, 89.0f);
    ImGui::DragFloat("Orbit Distance", &vs.distance, 0.25f, 0.25f, 50000.0f);
    ImGui::ColorEdit3("Viewport Background", vs.background_color.data());

    ImGui::SeparatorText("GX TEV & Rasterizer State");
    int shade_idx = static_cast<int>(vs.shading_mode);
    const char* shade_items[] = {"GX TEV Shaded", "Unlit Textured", "View Normals", "Vertex / Material Flat"};
    if (ImGui::Combo("Shading Mode", &shade_idx, shade_items, 4)) {
        vs.shading_mode = static_cast<GxShadingMode>(shade_idx);
    }
    ImGui::Checkbox("Enable Textures", &vs.textures_enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Enable Lighting", &vs.lighting_enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Enable Fog", &vs.fog_enabled);
    ImGui::Checkbox("Transparent Pass", &vs.transparent_pass_enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Backface Culling", &vs.backface_culling_enabled);
    if (!gx.supports_wireframe()) {
        ImGui::BeginDisabled();
        bool wf = false;
        ImGui::Checkbox("Wireframe (GPU unsupported)", &wf);
        ImGui::EndDisabled();
    } else {
        ImGui::Checkbox("Wireframe", &vs.wireframe);
    }

    ImGui::TextDisabled("Controls when overlay closed: Left-Drag Orbit | Right-Drag Pan | Wheel Zoom | WASD/QE + Gamepad");
}

void OverlayUI::tab_video_aspect() {
    const auto& d = renderer_.diagnostics();
    ImGui::Text("GPU: %s | Present: %s | Offscreen: %ux%u | Swapchain: %ux%u",
                d.gpu_name.c_str(), d.active_present_mode.c_str(),
                d.internal_width, d.internal_height, d.swapchain_width, d.swapchain_height);
    ImGui::Separator();

    const EffectiveShaderPipeline pipeline = resolve_effective_shader_pipeline(config_);
    if (pipeline.force_480p_input) {
        ImGui::BeginDisabled();
        int forced_scale = 1;
        ImGui::SliderInt("Internal Resolution Scale", &forced_scale, 1, 8, "1x (480p - managed by shader)");
        ImGui::EndDisabled();
        ImGui::TextDisabled("%s", pipeline.summary.c_str());
    } else {
        if (ImGui::SliderInt("Internal Resolution Scale", &config_.internal_resolution_scale, 1, 8, "%dx (x 480p)")) {
            config_dirty_ = true;
            renderer_.apply_video_config(config_);
        }
        if (pipeline.internal_scale_managed && !pipeline.summary.empty()) {
            ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "%s", pipeline.summary.c_str());
        }
    }

    int ar_idx = static_cast<int>(config_.aspect_ratio);
    const char* ar_items[] = {"Auto (Match Window)", "4:3 (Original)", "16:9 (Widescreen)", "16:10", "21:9 (Ultrawide)"};
    if (ImGui::Combo("Aspect Ratio (Hor+)", &ar_idx, ar_items, 5)) {
        config_.aspect_ratio = static_cast<AspectRatioMode>(ar_idx);
        config_dirty_ = true;
        renderer_.apply_video_config(config_);
    }

    int hud_idx = static_cast<int>(config_.hud_mode);
    const char* hud_items[] = {"Safe Centered (4:3/16:9)", "Edge Anchored"};
    if (ImGui::Combo("Race HUD Anchoring", &hud_idx, hud_items, 2)) {
        config_.hud_mode = static_cast<HudLayoutMode>(hud_idx);
        config_dirty_ = true;
    }

    const int fps_options[] = {60, 120, 144, 240, 0};
    const char* fps_labels[] = {"60 FPS (Native Physics)", "120 FPS (Interpolated)", "144 FPS (Interpolated)",
                                "240 FPS (Interpolated)", "Uncapped"};
    int fps_idx = 0;
    for (int i = 0; i < 5; ++i) {
        if (config_.target_fps == fps_options[i]) fps_idx = i;
    }
    if (ImGui::Combo("Target Framerate", &fps_idx, fps_labels, 5)) {
        config_.target_fps = fps_options[fps_idx];
        config_dirty_ = true;
    }

    if (ImGui::Checkbox("Frame Interpolation (>60 FPS)", &config_.frame_interpolation)) {
        config_dirty_ = true;
    }

    int vsync_idx = static_cast<int>(config_.vsync);
    const char* vsync_items[] = {"Off (Immediate)", "VSync (FIFO)", "Fast Sync (Mailbox)"};
    if (ImGui::Combo("VSync Mode", &vsync_idx, vsync_items, 3)) {
        config_.vsync = static_cast<VsyncMode>(vsync_idx);
        config_dirty_ = true;
        renderer_.apply_video_config(config_);
    }

    if (ImGui::Checkbox("Fullscreen", &config_.fullscreen)) {
        config_dirty_ = true;
        SDL_SetWindowFullscreen(window_, config_.fullscreen);
    }

    if (!d.frame_time_history.empty()) {
        ImGui::PlotLines("Frame Time (ms)", d.frame_time_history.data(),
                         static_cast<int>(d.frame_time_history.size()), 0, nullptr, 0.0f, 33.3f, ImVec2(0, 70));
    }

    ImGui::SeparatorText("Performance & Telemetry");
    const PerfStats rs = perf_.rolling_stats();
    ImGui::Text("Rolling (last %llu frames): Avg %.1f FPS (%.2f ms) | 1%% Low: %.1f FPS | 0.1%% Low: %.1f FPS",
                static_cast<unsigned long long>(rs.sample_count),
                rs.avg_fps, rs.avg_frame_ms, rs.one_percent_low_fps, rs.point_one_percent_low_fps);
    ImGui::Text("Frametime: P50 %.2f ms | P95 %.2f ms | P99 %.2f ms | Max %.2f ms | Spikes (>=%.1f ms): %llu",
                rs.p50_frame_ms, rs.p95_frame_ms, rs.p99_frame_ms, rs.max_frame_ms,
                rs.spike_threshold_ms, static_cast<unsigned long long>(rs.spike_count));
    ImGui::Text("Stages: Game Sim %.2f ms | GPU/Fence Wait %.2f ms | Record/Submit %.2f ms | Present %.2f ms",
                rs.avg_sim_ms, rs.avg_render_wait_ms, rs.avg_render_record_ms, rs.avg_present_ms);
    if (rs.event_sample_count > 0) {
        ImGui::Text("Latency: Input->Present %.2f ms (P99 %.2f ms, Max %.2f ms) | Event->Present %.2f ms (Max %.2f ms, n=%llu)",
                    rs.avg_input_to_present_ms, rs.p99_input_to_present_ms, rs.max_input_to_present_ms,
                    rs.avg_event_to_present_ms, rs.max_event_to_present_ms,
                    static_cast<unsigned long long>(rs.event_sample_count));
    } else {
        ImGui::Text("Latency: Input->Present %.2f ms (P99 %.2f ms, Max %.2f ms) | Event->Present: (press a button/stick)",
                    rs.avg_input_to_present_ms, rs.p99_input_to_present_ms, rs.max_input_to_present_ms);
    }

    if (ImGui::SliderFloat("Spike Threshold (ms)", &config_.perf_spike_threshold_ms, 8.0f, 50.0f, "%.1f ms")) {
        perf_.set_spike_threshold_ms(config_.perf_spike_threshold_ms);
        config_dirty_ = true;
    }
    if (ImGui::Checkbox("Detailed Performance HUD (1% Low, Latency, Spikes)", &config_.show_detailed_perf_hud)) {
        config_dirty_ = true;
    }
    if (ImGui::Checkbox("Auto-start Performance CSV Logging on Launch", &config_.perf_logging_enabled)) {
        config_dirty_ = true;
    }

    if (perf_.is_logging()) {
        if (ImGui::Button("Stop Performance CSV Logging")) {
            const PerfStats final_stats = perf_.stop_logging();
            last_perf_summary_ = "Saved " + perf_.active_log_path().filename().string() + " | " + format_perf_summary(final_stats);
        }
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f), "Recording (%llu frames, %llu spikes) -> %s",
                           static_cast<unsigned long long>(perf_.session_frame_count()),
                           static_cast<unsigned long long>(perf_.session_spike_count()),
                           perf_.active_log_path().string().c_str());
    } else {
        if (ImGui::Button("Start Performance CSV Logging")) {
            PerfSessionMetadata meta{};
            meta.build_sha = FZGX_GIT_SHA;
            meta.gpu_name = d.gpu_name;
            meta.present_mode = d.active_present_mode;
            meta.shader_mode = to_string(config_.shader_backend);
            meta.internal_width = d.internal_width;
            meta.internal_height = d.internal_height;
            meta.swapchain_width = d.swapchain_width;
            meta.swapchain_height = d.swapchain_height;
            meta.target_fps = config_.target_fps;
            std::string log_err;
            const auto log_path = make_default_perf_log_path(paths_.logs_dir);
            if (!perf_.start_logging(log_path, meta, &log_err)) {
                error_banner_ = log_err;
            } else {
                last_perf_summary_.clear();
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Logs directory: %s", paths_.logs_dir.string().c_str());
    }
    if (!last_perf_summary_.empty()) {
        ImGui::TextWrapped("%s", last_perf_summary_.c_str());
    }
}

void OverlayUI::tab_shaders() {
    const auto& d = renderer_.diagnostics();
    const EffectiveShaderPipeline pipeline = resolve_effective_shader_pipeline(config_);
    ImGui::Text("Pipeline: Internal %ux%u -> Output %ux%u",
                d.internal_width, d.internal_height, d.swapchain_width, d.swapchain_height);

    int mode = static_cast<int>(config_.shader_backend);
    const char* modes[] = {"None (Sharp)", "Built-in CRT Shader (VGA / 480p BVM)", "librashader (.slangp)"};
    if (ImGui::Combo("Post-Processing Mode", &mode, modes, 3)) {
        config_.shader_backend = static_cast<ShaderBackendMode>(mode);
        if (config_.shader_backend == ShaderBackendMode::Librashader &&
            config_.librashader_preset_id.empty() &&
            config_.librashader_preset_path.empty()) {
            select_preinstalled_librashader_preset(config_, "newpixie-crt-highres");
        }
        config_dirty_ = true;
        renderer_.apply_video_config(config_);
        renderer_.reload_librashader(config_);
    }

    if (config_.shader_backend == ShaderBackendMode::None) {
        if (ImGui::Checkbox("AMD FSR 1.0 Upscaling (EASU + RCAS)", &config_.fsr_enabled)) {
            config_dirty_ = true;
        }
        if (config_.fsr_enabled) {
            if (ImGui::SliderFloat("FSR RCAS Sharpness", &config_.fsr_sharpness, 0.0f, 1.0f)) {
                config_dirty_ = true;
            }
        }
    } else {
        ImGui::BeginDisabled();
        bool fsr_off = false;
        ImGui::Checkbox("AMD FSR 1.0 Upscaling (Auto-disabled with CRT shaders)", &fsr_off);
        ImGui::EndDisabled();
    }

    if (config_.shader_backend == ShaderBackendMode::BuiltinCrt) {
        ImGui::SeparatorText("Built-in CRT Parameters");
        auto& c = config_.builtin_crt;
        int crt_profile = static_cast<int>(c.mode);
        const char* crt_profiles[] = {"High-Res PC/VGA Monitor", "480p EDTV / Sony BVM"};
        if (ImGui::Combo("CRT Profile", &crt_profile, crt_profiles, 2)) {
            c = (crt_profile == static_cast<int>(BuiltinCrtMode::EdtvBvm480p))
                    ? make_edtv_bvm_crt_settings()
                    : make_vga_crt_settings();
            config_dirty_ = true;
        }
        if (c.mode == BuiltinCrtMode::EdtvBvm480p) {
            ImGui::TextDisabled("Distinct 480-line BVM Gaussian scanlines over supersampled high-res 3D.");
        }
        const char* auto_label =
            (c.mode == BuiltinCrtMode::EdtvBvm480p) ? "Auto (480p BVM)" : "Auto (VGA High-Res)";
        const char* line_label = (c.scanline_lines == 0) ? auto_label : "%d lines";
        if (ImGui::SliderInt("Scanline Density", &c.scanline_lines, 0, 1080, line_label)) {
            if (c.scanline_lines > 0 && c.scanline_lines < 240) {
                c.scanline_lines = 240;
            }
            config_dirty_ = true;
        }
        if (ImGui::SliderFloat("Scanline Strength", &c.scanline_strength, 0.0f, 1.0f)) config_dirty_ = true;
        if (ImGui::SliderFloat("Aperture Grille Mask", &c.mask_strength, 0.0f, 1.0f)) config_dirty_ = true;
        if (ImGui::SliderFloat("Phosphor Halation (Glow)", &c.halation, 0.0f, 1.0f)) config_dirty_ = true;
        if (ImGui::SliderFloat("RGB Convergence", &c.convergence, 0.0f, 1.0f)) config_dirty_ = true;
        if (ImGui::SliderFloat("Screen Curvature", &c.curvature, 0.0f, 0.25f)) config_dirty_ = true;
        if (ImGui::SliderFloat("Vignette", &c.vignette, 0.0f, 1.0f)) config_dirty_ = true;
        if (ImGui::SliderFloat("Brightness", &c.brightness, 0.8f, 1.6f)) config_dirty_ = true;
        if (ImGui::Button("Reset to Profile Defaults")) {
            c = (c.mode == BuiltinCrtMode::EdtvBvm480p)
                    ? make_edtv_bvm_crt_settings()
                    : make_vga_crt_settings();
            config_dirty_ = true;
        }
    }

    if (config_.shader_backend == ShaderBackendMode::Librashader) {
        ImGui::SeparatorText("Pre-installed librashader Presets");
        const auto presets = preinstalled_shader_presets();
        const auto* active_preinstalled = find_preinstalled_shader_preset(config_.librashader_preset_id);
        const char* preview_name = active_preinstalled
                                       ? active_preinstalled->display_name.data()
                                       : "Custom (.slangp)...";

        if (ImGui::BeginCombo("Shader Preset", preview_name)) {
            for (const auto& p : presets) {
                const bool selected = (active_preinstalled != nullptr && active_preinstalled->id == p.id);
                if (ImGui::Selectable(p.display_name.data(), selected)) {
                    select_preinstalled_librashader_preset(config_, p.id);
                    config_dirty_ = true;
                    renderer_.apply_video_config(config_);
                    renderer_.reload_librashader(config_);
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            const bool is_custom = (active_preinstalled == nullptr);
            if (ImGui::Selectable("Custom (.slangp)...", is_custom)) {
                config_.librashader_preset_id.clear();
                config_dirty_ = true;
                renderer_.apply_video_config(config_);
                renderer_.reload_librashader(config_);
            }
            ImGui::EndCombo();
        }

        if (active_preinstalled) {
            ImGui::TextWrapped("%s", active_preinstalled->description.data());
            if (!pipeline.summary.empty()) {
                ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.55f, 1.0f), "%s", pipeline.summary.c_str());
            }
        } else {
            if (ImGui::Checkbox("Feed 480p Resolution to Custom Preset (Classic TV Shaders)", &config_.librashader_feed_480p)) {
                config_dirty_ = true;
                renderer_.apply_video_config(config_);
            }
            char preset_buf[512]{};
            copy_string_to_buf(config_.librashader_preset_path, preset_buf, sizeof(preset_buf));
            if (ImGui::InputText("Custom Preset (.slangp)", preset_buf, sizeof(preset_buf))) {
                config_.librashader_preset_path = preset_buf;
                config_dirty_ = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Browse##preset")) {
                start_preset_file_picker();
            }
            if (ImGui::Button("Reload Custom Preset")) {
                renderer_.apply_video_config(config_);
                renderer_.reload_librashader(config_);
            }
        }

        const auto& lib = renderer_.librashader();
        if (!lib.is_library_loaded()) {
            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.30f, 1.0f), "Runtime: %s", lib.status_message().c_str());
        } else {
            ImGui::TextDisabled("Runtime: %s", lib.status_message().c_str());
        }

        auto& params = renderer_.librashader().params();
        if (!params.empty()) {
            ImGui::SeparatorText("Preset Runtime Parameters");
            if (ImGui::Button("Reset Preset Parameters")) {
                config_.librashader_params.clear();
                config_dirty_ = true;
                renderer_.reload_librashader(config_);
            }
            for (auto& p : params) {
                if (ImGui::SliderFloat(p.description.c_str(), &p.current, p.minimum, p.maximum)) {
                    renderer_.librashader().set_param(p.name, p.current);
                    config_.librashader_params[p.name] = p.current;
                    config_dirty_ = true;
                }
            }
        }

        const ImGuiTreeNodeFlags adv_flags = lib.is_library_loaded() ? 0 : ImGuiTreeNodeFlags_DefaultOpen;
        if (ImGui::CollapsingHeader("Advanced: librashader Library Path", adv_flags)) {
            char dll_buf[512]{};
            copy_string_to_buf(config_.librashader_dll_path, dll_buf, sizeof(dll_buf));
            if (ImGui::InputText("librashader Library (.so/.dll)", dll_buf, sizeof(dll_buf))) {
                config_.librashader_dll_path = dll_buf;
                config_dirty_ = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Browse##lib")) {
                start_librashader_lib_picker();
            }
            if (ImGui::Button("Reload librashader Runtime")) {
                renderer_.reload_librashader(config_);
            }
        }
    }
}

void OverlayUI::tab_controllers() {
    const char* port_names[] = {"Port 1", "Port 2", "Port 3", "Port 4"};
    if (ImGui::Combo("GameCube Port", &selected_port_, port_names, 4)) {
        if (rebinding_button_idx_ >= 0) {
            rebinding_button_idx_ = -1;
            input_.cancel_button_capture();
        }
    }

    auto& pc = config_.controllers[static_cast<size_t>(selected_port_)];
    if (pc.button_map.size() < kNumGcButtons) {
        pc.button_map.resize(kNumGcButtons, kButtonMapDefault);
    }
    const auto& state = input_.port_state(selected_port_);

    if (ImGui::Checkbox("Port Enabled", &pc.enabled)) config_dirty_ = true;
    ImGui::SameLine();
    ImGui::Text("Active Device: %s", state.device_label.c_str());

    const auto devices = input_.connected_device_names();
    if (ImGui::BeginCombo("Input Device", pc.device_name.c_str())) {
        if (ImGui::Selectable("Auto", pc.device_name == "Auto")) {
            pc.device_name = "Auto";
            config_dirty_ = true;
        }
        if (ImGui::Selectable("Keyboard", pc.device_name == "Keyboard")) {
            pc.device_name = "Keyboard";
            config_dirty_ = true;
        }
        for (const auto& d : devices) {
            if (ImGui::Selectable(d.c_str(), pc.device_name == d)) {
                pc.device_name = d;
                config_dirty_ = true;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SeparatorText("Analog Calibration & Sensitivity");
    if (ImGui::SliderFloat("Main Stick Sensitivity", &pc.stick_sensitivity, 0.25f, 2.00f, "%.2fx")) {
        config_dirty_ = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Scales analog stick deflection. Lower (< 1.0) softens twitchy steering; higher (> 1.0) reaches full turn earlier.");
    }
    if (ImGui::SliderFloat("Main Stick Response Curve", &pc.stick_response_curve, 0.50f, 2.50f, "%.2f")) {
        config_dirty_ = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("1.00 = Linear. Higher (> 1.0) gives finer control near center while still reaching 100%% steering at full tilt.");
    }
    if (ImGui::SliderFloat("Main Stick Deadzone", &pc.stick_deadzone, 0.0f, 0.40f)) config_dirty_ = true;
    if (ImGui::SliderFloat("Main Stick Outer Gate", &pc.stick_outer_gate, 0.65f, 1.15f)) config_dirty_ = true;
    if (ImGui::SliderFloat("C-Stick Deadzone", &pc.cstick_deadzone, 0.0f, 0.40f)) config_dirty_ = true;
    if (ImGui::SliderFloat("C-Stick Sensitivity", &pc.cstick_sensitivity, 0.25f, 2.00f, "%.2fx")) {
        config_dirty_ = true;
    }
    if (ImGui::SliderFloat("L/R Analog Deadzone", &pc.trigger_analog_deadzone, 0.0f, 0.30f)) config_dirty_ = true;
    if (ImGui::SliderFloat("L/R Full-Click Threshold", &pc.trigger_digital_threshold, 0.30f, 1.0f)) config_dirty_ = true;
    if (ImGui::Button("Reset Calibration")) {
        pc.stick_deadzone = 0.12f;
        pc.stick_outer_gate = 0.95f;
        pc.stick_sensitivity = 1.0f;
        pc.stick_response_curve = 1.0f;
        pc.cstick_deadzone = 0.15f;
        pc.cstick_sensitivity = 1.0f;
        pc.trigger_analog_deadzone = 0.05f;
        pc.trigger_digital_threshold = 0.85f;
        config_dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Rumble Enabled", &pc.rumble_enabled)) config_dirty_ = true;
    ImGui::SameLine();
    if (ImGui::Button("Test Rumble")) {
        input_.test_rumble(selected_port_);
    }

    ImGui::SeparatorText("Button Remapping");

    // Complete or cancel interactive gamepad button capture.
    if (rebinding_button_idx_ >= 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            rebinding_button_idx_ = -1;
            input_.cancel_button_capture();
        } else if (auto captured = input_.take_captured_button()) {
            if (static_cast<size_t>(rebinding_button_idx_) < pc.button_map.size()) {
                pc.button_map[static_cast<size_t>(rebinding_button_idx_)] = static_cast<int>(*captured);
                config_dirty_ = true;
            }
            rebinding_button_idx_ = -1;
        }
    }

    ImGui::TextDisabled("Quick Presets:");
    ImGui::SameLine();
    if (ImGui::SmallButton("GameCube Default")) {
        pc.button_map.assign(kNumGcButtons, kButtonMapDefault);
        rebinding_button_idx_ = -1;
        input_.cancel_button_capture();
        config_dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Xbox Ergonomic (Boost=B)")) {
        pc.button_map.assign(kNumGcButtons, kButtonMapDefault);
        pc.button_map[0] = static_cast<int>(SDL_GAMEPAD_BUTTON_SOUTH);          // A (Accelerate) -> Xbox A
        pc.button_map[1] = static_cast<int>(SDL_GAMEPAD_BUTTON_WEST);           // B (Brake)      -> Xbox X
        pc.button_map[2] = static_cast<int>(SDL_GAMEPAD_BUTTON_NORTH);          // X (Side Atk)   -> Xbox Y
        pc.button_map[3] = static_cast<int>(SDL_GAMEPAD_BUTTON_EAST);           // Y (Boost)      -> Xbox B
        pc.button_map[4] = static_cast<int>(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER); // Z (Spin Atk)   -> Xbox RB
        rebinding_button_idx_ = -1;
        input_.cancel_button_capture();
        config_dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Xbox Shoulder Boost (Boost=RB)")) {
        pc.button_map.assign(kNumGcButtons, kButtonMapDefault);
        pc.button_map[0] = static_cast<int>(SDL_GAMEPAD_BUTTON_SOUTH);          // A (Accelerate) -> Xbox A
        pc.button_map[1] = static_cast<int>(SDL_GAMEPAD_BUTTON_WEST);           // B (Brake)      -> Xbox X
        pc.button_map[2] = static_cast<int>(SDL_GAMEPAD_BUTTON_EAST);           // X (Side Atk)   -> Xbox B
        pc.button_map[3] = static_cast<int>(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER); // Y (Boost)      -> Xbox RB
        pc.button_map[4] = static_cast<int>(SDL_GAMEPAD_BUTTON_NORTH);          // Z (Spin Atk)   -> Xbox Y
        rebinding_button_idx_ = -1;
        input_.cancel_button_capture();
        config_dirty_ = true;
    }

    if (rebinding_button_idx_ >= 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f),
                           "Listening for gamepad button for GC %s (%s)... Press any button on your controller or Esc to cancel.",
                           gc_button_name(static_cast<size_t>(rebinding_button_idx_)),
                           gc_button_action_hint(static_cast<size_t>(rebinding_button_idx_)));
    }

    static constexpr SDL_GamepadButton kSelectableButtons[] = {
        SDL_GAMEPAD_BUTTON_SOUTH,
        SDL_GAMEPAD_BUTTON_EAST,
        SDL_GAMEPAD_BUTTON_WEST,
        SDL_GAMEPAD_BUTTON_NORTH,
        SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
        SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
        SDL_GAMEPAD_BUTTON_BACK,
        SDL_GAMEPAD_BUTTON_START,
        SDL_GAMEPAD_BUTTON_LEFT_STICK,
        SDL_GAMEPAD_BUTTON_RIGHT_STICK,
        SDL_GAMEPAD_BUTTON_DPAD_UP,
        SDL_GAMEPAD_BUTTON_DPAD_DOWN,
        SDL_GAMEPAD_BUTTON_DPAD_LEFT,
        SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
    };

    if (ImGui::BeginTable("button_remap_table", 4,
                          ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("GC Button", ImGuiTableColumnFlags_WidthFixed, 95.0f);
        ImGui::TableSetupColumn("F-Zero GX Action", ImGuiTableColumnFlags_WidthFixed, 165.0f);
        ImGui::TableSetupColumn("Mapped Gamepad Button", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Bind", ImGuiTableColumnFlags_WidthFixed, 125.0f);
        ImGui::TableHeadersRow();

        for (size_t b = 0; b < kNumGcButtons; ++b) {
            ImGui::PushID(static_cast<int>(b));
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            const bool is_pressed = (state.buttons & gc_button_bit(b)) != 0;
            if (is_pressed) {
                ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f), "%s", gc_button_name(b));
            } else {
                ImGui::TextUnformatted(gc_button_name(b));
            }

            ImGui::TableSetColumnIndex(1);
            ImGui::TextDisabled("%s", gc_button_action_hint(b));

            ImGui::TableSetColumnIndex(2);
            const int raw_val = pc.button_map[b];
            const SDL_GamepadButton resolved = resolve_mapped_sdl_button(pc, b);
            std::string preview;
            if (raw_val == kButtonMapDefault) {
                preview = std::string("Default (") + sdl_gamepad_button_label(gc_default_sdl_button(b)) + ")";
            } else if (raw_val == kButtonMapUnbound) {
                preview = "Unbound";
            } else {
                preview = sdl_gamepad_button_label(resolved);
            }

            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##map", preview.c_str())) {
                const std::string def_label =
                    std::string("Default (") + sdl_gamepad_button_label(gc_default_sdl_button(b)) + ")";
                if (ImGui::Selectable(def_label.c_str(), raw_val == kButtonMapDefault)) {
                    pc.button_map[b] = kButtonMapDefault;
                    config_dirty_ = true;
                }
                if (ImGui::Selectable("Unbound", raw_val == kButtonMapUnbound)) {
                    pc.button_map[b] = kButtonMapUnbound;
                    config_dirty_ = true;
                }
                ImGui::Separator();
                for (SDL_GamepadButton cand : kSelectableButtons) {
                    const int cand_int = static_cast<int>(cand);
                    if (ImGui::Selectable(sdl_gamepad_button_label(cand), raw_val == cand_int)) {
                        pc.button_map[b] = cand_int;
                        config_dirty_ = true;
                    }
                }
                ImGui::EndCombo();
            }

            ImGui::TableSetColumnIndex(3);
            const bool is_listening = (rebinding_button_idx_ == static_cast<int>(b));
            if (is_listening) {
                if (ImGui::SmallButton("Cancel")) {
                    rebinding_button_idx_ = -1;
                    input_.cancel_button_capture();
                }
            } else {
                if (ImGui::SmallButton("Bind...")) {
                    rebinding_button_idx_ = static_cast<int>(b);
                    input_.begin_button_capture();
                }
            }
            if (raw_val != kButtonMapDefault) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Reset")) {
                    pc.button_map[b] = kButtonMapDefault;
                    config_dirty_ = true;
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::SeparatorText("Live State Monitor");
    {
        const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
        constexpr float kRadius = 42.0f;
        const ImVec2 center(canvas_pos.x + kRadius + 4.0f, canvas_pos.y + kRadius + 4.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddCircleFilled(center, kRadius, IM_COL32(28, 32, 42, 255), 32);
        dl->AddCircle(center, kRadius, IM_COL32(110, 120, 145, 255), 32, 1.5f);
        dl->AddCircle(center, kRadius * std::clamp(pc.stick_deadzone, 0.0f, 0.9f),
                      IM_COL32(180, 90, 90, 160), 24, 1.0f);
        dl->AddLine(ImVec2(center.x - kRadius, center.y), ImVec2(center.x + kRadius, center.y),
                    IM_COL32(70, 80, 95, 160));
        dl->AddLine(ImVec2(center.x, center.y - kRadius), ImVec2(center.x, center.y + kRadius),
                    IM_COL32(70, 80, 95, 160));
        const ImVec2 dot(center.x + state.norm_stick_x * kRadius,
                         center.y - state.norm_stick_y * kRadius);
        dl->AddLine(center, dot, IM_COL32(90, 210, 255, 220), 2.0f);
        dl->AddCircleFilled(dot, 5.0f, IM_COL32(90, 230, 255, 255), 16);
        ImGui::Dummy(ImVec2(kRadius * 2.0f + 12.0f, kRadius * 2.0f + 8.0f));
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::Text("Main Stick: (%+.2f, %+.2f) -> GC (%d, %d)",
                    state.norm_stick_x, state.norm_stick_y, state.stick_x, state.stick_y);
        ImGui::Text("C-Stick:    (%+.2f, %+.2f) -> GC (%d, %d)",
                    state.norm_substick_x, state.norm_substick_y, state.substick_x, state.substick_y);
        ImGui::ProgressBar(state.norm_trigger_l, ImVec2(180.0f, 0.0f),
                           (state.buttons & kGcBtnL) ? "L Trigger [CLICK]" : "L Trigger (Analog)");
        ImGui::SameLine();
        ImGui::ProgressBar(state.norm_trigger_r, ImVec2(180.0f, 0.0f),
                           (state.buttons & kGcBtnR) ? "R Trigger [CLICK]" : "R Trigger (Analog)");
        std::string pressed_names;
        for (size_t b = 0; b < kNumGcButtons; ++b) {
            if ((state.buttons & gc_button_bit(b)) != 0) {
                if (!pressed_names.empty()) pressed_names += " ";
                pressed_names += gc_button_name(b);
            }
        }
        ImGui::Text("Active Buttons: %s (0x%04X)",
                    pressed_names.empty() ? "None" : pressed_names.c_str(), state.buttons);
        ImGui::EndGroup();
    }
}

void OverlayUI::tab_audio_fmv() {
    const AudioStatus st = audio_.status();
    ImGui::Text("SDL3 Audio Device: %s (%s)", st.device_name.c_str(), st.device_open ? "Active" : "Closed");
    ImGui::Text("FFmpeg Sofdec (.sfd) Support: %s", SofdecPlayer::is_ffmpeg_supported() ? "Enabled" : "Disabled");
    ImGui::Separator();

    bool vol_changed = false;
    vol_changed |= ImGui::Checkbox("Mute All Audio", &config_.mute_audio);
    vol_changed |= ImGui::SliderFloat("Master Volume", &config_.master_volume, 0.0f, 1.0f);
    vol_changed |= ImGui::SliderFloat("Music Volume (ADX / FMV)", &config_.music_volume, 0.0f, 1.0f);
    vol_changed |= ImGui::SliderFloat("SFX / Engine Volume (AX)", &config_.sfx_volume, 0.0f, 1.0f);
    if (vol_changed) {
        config_dirty_ = true;
        audio_.apply_config(config_);
    }

    ImGui::SeparatorText("CRI ADX Music Player");
    if (st.adx_playing) {
        ImGui::Text("Now Playing: %s (%u Hz, %u ch)",
                    st.adx_label.c_str(), st.adx_info.sample_rate, st.adx_info.channels);
        const float prog = st.adx_info.total_samples > 0
                               ? static_cast<float>(st.adx_current_sample) /
                                     static_cast<float>(st.adx_info.total_samples)
                               : 0.0f;
        ImGui::ProgressBar(prog, ImVec2(-1.0f, 0.0f));
        if (ImGui::Button(st.adx_paused ? "Resume ADX" : "Pause ADX")) {
            audio_.set_adx_paused(!st.adx_paused);
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop ADX")) {
            audio_.stop_adx();
        }
        ImGui::SameLine();
        bool loop = st.adx_loop;
        if (ImGui::Checkbox("Loop Track", &loop)) {
            audio_.set_adx_loop(loop);
        }
    } else {
        ImGui::TextDisabled("No ADX track playing. Pick any .adx file in the Disc & Assets tab.");
    }

    ImGui::SeparatorText("CRI Sofdec (.sfd) FMV Player");
    ImGui::Text("Status: %s", sofdec_.status_message().c_str());
    if (sofdec_.is_playing()) {
        if (sofdec_.duration_sec() > 0.0) {
            ImGui::ProgressBar(static_cast<float>(sofdec_.current_time_sec() / sofdec_.duration_sec()),
                               ImVec2(-1.0f, 0.0f));
        }
        if (ImGui::Button(sofdec_.is_paused() ? "Resume FMV" : "Pause FMV")) {
            sofdec_.set_paused(!sofdec_.is_paused());
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop FMV")) {
            sofdec_.close();
            audio_.clear_fmv_pcm();
            renderer_.clear_fmv_frame();
        }
    } else {
        ImGui::TextDisabled("No .sfd movie playing. Pick any .sfd file in the Disc & Assets tab.");
    }
}

void OverlayUI::tab_cheats() {
    auto& ch = config_.cheats;
    bool changed = false;

    ImGui::TextWrapped(
        "Enable or disable gameplay and unlock cheats. Toggling a cheat off restores your "
        "previous session values; note that saving to a Memory Card while unlocks or max "
        "tickets are enabled will persist them to that save file.");
    ImGui::Separator();

    ImGui::SeparatorText("Unlocks & Progression");
    changed |= ImGui::Checkbox("Unlock All Vehicles (All 41 Machines, incl. AX Racers)", &ch.unlock_all_vehicles);
    changed |= ImGui::Checkbox("Unlock All Custom Garage Parts (All 75 Parts)", &ch.unlock_all_parts);
    changed |= ImGui::Checkbox("Unlock All Cups, Courses & Master Class (incl. Diamond & AX)", &ch.unlock_all_courses);
    changed |= ImGui::Checkbox("Unlock All Story Chapters & Difficulties", &ch.unlock_all_story);
    changed |= ImGui::Checkbox("Unlock All Pilot Ending Movies & Music", &ch.unlock_all_extras);

    ImGui::SeparatorText("Credits & Gameplay");
    changed |= ImGui::Checkbox("Max Tickets / Credits (99,999)", &ch.max_tickets);
    changed |= ImGui::Checkbox("Infinite Boost / Energy (Player 1)", &ch.infinite_energy);

    ImGui::Separator();
    if (ImGui::Button("Enable All Unlocks + Max Tickets")) {
        ch.unlock_all_vehicles = true;
        ch.unlock_all_parts = true;
        ch.unlock_all_courses = true;
        ch.unlock_all_story = true;
        ch.unlock_all_extras = true;
        ch.max_tickets = true;
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Disable All Cheats")) {
        ch = CheatSettings{};
        changed = true;
    }

    if (changed) {
        config_dirty_ = true;
    }
}

} // namespace fzgx
