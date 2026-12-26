#include "assets/avlz.hpp"
#include "assets/gma_model.hpp"
#include "assets/gx_texture.hpp"
#include "assets/u8_arc.hpp"
#include "audio/audio_engine.hpp"
#include "boot/boot.h"
#include "decomp_port/cheats_bridge.h"
#include "core/config.hpp"
#include "core/paths.hpp"
#include "core/shader_presets.hpp"
#include "disc/asset_extractor.hpp"
#include "disc/disc_image.hpp"
#include "input/input_manager.hpp"
#include "platform/platform_services.hpp"
#include "save/gci_card.hpp"
#include "ui/overlay.hpp"
#include "video/gx_state.hpp"
#include "video/sofdec_player.hpp"
#include "video/vulkan_renderer.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>
#include <zstd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <utility>

#if defined(__linux__)
#include <csignal>
#include <dlfcn.h>
#include <execinfo.h>
#include <unistd.h>
#endif

extern "C" {
extern int16_t mode_current;
extern int16_t mode_current_submode;
extern uint32_t game_total_frame_count;
}

namespace {

int run_headless_smoke() {
    using namespace fzgx;

    const AppPaths paths = resolve_app_paths();
    std::string err;
    if (!ensure_app_directories(paths, &err)) {
        std::cerr << "[smoke] Directory setup failed: " << err << "\n";
        return 1;
    }

    AppConfig cfg;
    if (!load_config(paths.config_file, cfg, &err)) {
        std::cerr << "[smoke] Config load failed: " << err << "\n";
        return 1;
    }

    GciCardManager card;
    card.mount_slot(0, cfg.card_slot_a_dir.empty() ? paths.card_slot_a_dir : std::filesystem::path(cfg.card_slot_a_dir));
    card.mount_slot(1, cfg.card_slot_b_dir.empty() ? paths.card_slot_b_dir : std::filesystem::path(cfg.card_slot_b_dir));

    InputManager input;
    DiscImage disc;
    AudioEngine audio;
    bind_platform_services(&disc, &input, &card, &audio);

    std::string vk_summary;
    VulkanRenderer::headless_probe(vk_summary);

    LibrashaderBridge libra;
    libra.try_load_library(cfg.librashader_dll_path);
    const auto presets = preinstalled_shader_presets();
    size_t presets_found = 0;
    size_t presets_validated = 0;
    for (const auto& p : presets) {
        const auto p_path = resolve_preinstalled_preset_path(p.id);
        if (p_path.empty()) {
            std::cerr << "[smoke] Missing pre-installed shader preset: " << p.id << "\n";
            return 1;
        }
        ++presets_found;
        if (libra.is_library_loaded()) {
            std::string p_err;
            if (!libra.validate_preset_file(p_path, &p_err)) {
                std::cerr << "[smoke] Invalid librashader preset '" << p.id << "': " << p_err << "\n";
                return 1;
            }
            ++presets_validated;
        }
    }

    std::cout << "[smoke] fzero-gx-pc (" << FZGX_GIT_SHA << ") headless check\n";
    std::cout << "[smoke] Config dir: " << paths.config_dir << "\n";
    std::cout << "[smoke] RVZ Zstandard: v" << ZSTD_versionString() << "\n";
    std::cout << "[smoke] FFmpeg Sofdec: " << (SofdecPlayer::is_ffmpeg_supported() ? "Enabled" : "Disabled") << "\n";
    std::cout << "[smoke] Card Slot A: " << card.slot_dir(0) << " (" << card.files(0).size() << " .gci)\n";
    std::cout << "[smoke] Card Slot B: " << card.slot_dir(1) << " (" << card.files(1).size() << " .gci)\n";
    std::cout << "[smoke] Vulkan probe: " << vk_summary << "\n";
    std::cout << "[smoke] librashader: " << libra.status_message()
              << " (presets: " << presets_found << " found, " << presets_validated << " validated)\n";
    return 0;
}

#if defined(__linux__)
void crash_signal_handler(int sig, siginfo_t* info, void* /*ucontext*/) {
    std::fprintf(stderr, "\n[crash] Signal %d at addr %p\n", sig, info ? info->si_addr : nullptr);
    void* frames[32];
    int count = backtrace(frames, 32);
    for (int i = 0; i < count; ++i) {
        Dl_info dli{};
        if (dladdr(frames[i], &dli) && dli.dli_fbase) {
            const uintptr_t rel = reinterpret_cast<uintptr_t>(frames[i]) - reinterpret_cast<uintptr_t>(dli.dli_fbase);
            std::fprintf(stderr, "  #%02d %p (offset 0x%lx in %s %s)\n",
                         i, frames[i], static_cast<unsigned long>(rel),
                         dli.dli_fname ? dli.dli_fname : "?",
                         dli.dli_sname ? dli.dli_sname : "?");
        } else {
            std::fprintf(stderr, "  #%02d %p\n", i, frames[i]);
        }
    }
    std::fflush(stderr);
    _exit(128 + sig);
}

void install_crash_handler() {
    static char alt_stack_mem[65536];
    stack_t ss{};
    ss.ss_sp = alt_stack_mem;
    ss.ss_size = sizeof(alt_stack_mem);
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);

    struct sigaction sa{};
    sa.sa_sigaction = crash_signal_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGABRT, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);
}
#endif

int run_headless_boot(const char* rom_path_override,
                      int max_frames,
                      bool auto_advance,
                      const std::vector<int>& dump_gx_frames,
                      const char* card_dir_override) {
    using namespace fzgx;
#if defined(__linux__)
    install_crash_handler();
#endif
    std::cout << "[headless-boot] Build: " << FZGX_GIT_SHA << "\n";

    const AppPaths paths = resolve_app_paths();
    std::string err;
    ensure_app_directories(paths, &err);

    AppConfig cfg;
    load_config(paths.config_file, cfg, &err);

    const std::string rom_path =
        (rom_path_override && rom_path_override[0] != '\0') ? std::string(rom_path_override) : cfg.rom_path;

    DiscImage disc;
    AssetManifest manifest{};
    if (!rom_path.empty()) {
        std::filesystem::path arcade_dir;
        if (cfg.use_arcade_hd_textures && has_valid_arcade_hd_assets(paths)) {
            arcade_dir = paths.assets_arcade_hd_dir;
        }
        if (!disc.mount(rom_path, cfg.mod_override_dir, &err, arcade_dir)) {
            std::cerr << "[headless-boot] Disc mount failed: " << err << "\n";
            return 1;
        }
        std::cout << "[headless-boot] Mounted " << disc.header().game_id
                  << " (" << disc.file_count() << " FST files) from " << rom_path << "\n";
    } else if (has_valid_base_assets(paths, &manifest)) {
        std::filesystem::path arcade_dir;
        if (cfg.use_arcade_hd_textures && has_valid_arcade_hd_assets(paths)) {
            arcade_dir = paths.assets_arcade_hd_dir;
        }
        if (!disc.mount_extracted(paths.assets_base_dir, arcade_dir, cfg.mod_override_dir, &err,
                                  manifest.base_game_id.empty() ? "GFZE01" : manifest.base_game_id,
                                  manifest.base_internal_title.empty() ? "F-ZERO GX" : manifest.base_internal_title)) {
            std::cerr << "[headless-boot] Extracted assets mount failed: " << err << "\n";
            return 1;
        }
        std::cout << "[headless-boot] Mounted extracted " << disc.header().game_id
                  << " (" << disc.file_count() << " FST files) from " << paths.assets_base_dir << "\n";
    } else {
        std::cerr << "[headless-boot] No ROM path specified/configured and no extracted assets found.\n";
        return 1;
    }

    GciCardManager card;
    if (card_dir_override && card_dir_override[0] != '\0') {
        const std::filesystem::path base(card_dir_override);
        std::error_code ec;
        std::filesystem::create_directories(base / "slot_a", ec);
        std::filesystem::create_directories(base / "slot_b", ec);
        card.mount_slot(0, base / "slot_a");
        card.mount_slot(1, base / "slot_b");
    } else {
        card.mount_slot(0, cfg.card_slot_a_dir.empty() ? paths.card_slot_a_dir : std::filesystem::path(cfg.card_slot_a_dir));
        card.mount_slot(1, cfg.card_slot_b_dir.empty() ? paths.card_slot_b_dir : std::filesystem::path(cfg.card_slot_b_dir));
    }

    InputManager input;
    AudioEngine audio;
    bind_platform_services(&disc, &input, &card, &audio);

    int frames = 0;
    int16_t last_mode = -1;
    int16_t last_submode = -1;
    set_vi_retrace_hook([&frames, &last_mode, &last_submode, &input, &audio, max_frames, auto_advance, &dump_gx_frames] {
        ++frames;
        if (auto_advance) {
            PadState p{};
            p.connected = true;
            // Scripted input sequence:
            //  - Tap A, Left, A, START in rotation every 30 frames to pass Progressive,
            //    Memory Card New File, Name Entry ("A" + START -> Left -> A -> Save GCI),
            //    Title Screen (START), Main Menu (Grand Prix -> Ruby Cup -> Machine -> Mute City).
            if (frames >= 320) {
                const int step = (frames - 320) / 30;
                const int phase = (frames - 320) % 30;
                if (phase < 3) {
                    switch (step % 4) {
                    case 0: p.buttons = static_cast<uint16_t>(kGcBtnA); break;
                    case 1: p.buttons = static_cast<uint16_t>(kGcBtnStart); break;
                    case 2: p.buttons = static_cast<uint16_t>(kGcBtnLeft); break;
                    case 3: p.buttons = static_cast<uint16_t>(kGcBtnA); break;
                    }
                }
            }
            input.set_synthetic_pad(0, p);
        }
        const int16_t cur_mode = ::mode_current;
        const int16_t cur_sub = ::mode_current_submode;
        if (std::find(dump_gx_frames.begin(), dump_gx_frames.end(), frames) != dump_gx_frames.end()) {
            const auto gx_frame = global_gx_state().completed_frame();
            std::cout << "[gx-dump] frame=" << frames << " items=" << gx_frame.items.size()
                      << " verts=" << gx_frame.vertices.size()
                      << " efb_copies=" << gx_frame.efb_copy_count
                      << " init_clear=(" << gx_frame.initial_clear_rgba[0] << ","
                      << gx_frame.initial_clear_rgba[1] << "," << gx_frame.initial_clear_rgba[2] << ","
                      << gx_frame.initial_clear_rgba[3] << ")\n";
            size_t shown = 0;
            size_t idx_item = 0;
            for (const auto& it : gx_frame.items) {
                if (it.type == GxCommandItem::Type::EfbCopy) {
                    const auto& ec = it.efb_copy;
                    std::cout << "  [" << idx_item << "] efb_copy target=" << ec.target_efb_id
                              << " src=(" << ec.src_x << "," << ec.src_y << "," << ec.src_w << "x" << ec.src_h << ")"
                              << " dst=(" << ec.dst_w << "x" << ec.dst_h << ") fmt=" << ec.copy_fmt
                              << " clear=" << (ec.clear_efb ? 1 : 0)
                              << " clr=(" << ec.clear_rgba[0] << "," << ec.clear_rgba[1] << ","
                              << ec.clear_rgba[2] << "," << ec.clear_rgba[3] << ")\n";
                    ++idx_item;
                    continue;
                }
                const auto& d = it.draw;
                const bool is_efb_draw =
                    (d.tex_ids[0] >= static_cast<int32_t>(GxStateProcessor::kEfbTexIdBase)) ||
                    (d.tex_ids[1] >= static_cast<int32_t>(GxStateProcessor::kEfbTexIdBase));
                const bool is_fill = (d.tev.stages[0].tex_map == 0xFFu && d.index_count == 6);
                if (shown < 20 || is_efb_draw || is_fill) {
                    GxStateProcessor::LiveTextureDesc desc{};
                    const bool found = global_gx_state().lookup_texture(d.tex_ids[0], desc);
                    const auto& st0 = d.tev.stages[0];
                    const uint32_t c0 = d.chan_ctrl[0];
                    const uint32_t lmask = ((c0 >> 2) & 0xFu) | (((c0 >> 11) & 0xFu) << 4);
                    std::cout << "  [" << idx_item << "] draw tex0=" << d.tex_ids[0]
                              << (found ? ("(" + std::to_string(desc.width) + "x" + std::to_string(desc.height) +
                                           " fmt=" + std::to_string(desc.gx_fmt) + ")")
                                        : (d.tex_ids[0] >= static_cast<int32_t>(GxStateProcessor::kEfbTexIdBase)
                                               ? "(EFB)"
                                               : "(unreg)"))
                              << " tex1=" << d.tex_ids[1]
                              << " blend=" << static_cast<int>(d.blend)
                              << " cu=" << (d.blend_state.color_update ? 1 : 0)
                              << " au=" << (d.blend_state.alpha_update ? 1 : 0)
                              << " acmp=" << static_cast<int>(d.tev.alpha_comp0) << "/" << static_cast<int>(d.tev.alpha_comp1)
                              << " xf=" << (d.use_xf_lighting ? 1 : 0)
                              << " lit=" << (((c0 >> 1) & 1u) != 0u ? 1 : 0)
                              << " lmask=0x" << std::hex << lmask << std::dec
                              << " stages=" << d.tev.num_stages
                              << " st0(map=" << int(st0.tex_map)
                              << ",cin=" << int(st0.color_in[0]) << "," << int(st0.color_in[1]) << ","
                              << int(st0.color_in[2]) << "," << int(st0.color_in[3])
                              << ",ain=" << int(st0.alpha_in[0]) << "," << int(st0.alpha_in[1]) << ","
                              << int(st0.alpha_in[2]) << "," << int(st0.alpha_in[3]) << ")"
                              << " k0a=" << d.tev.konst_regs[0][3]
                              << " idx=" << d.index_count << "\n";
                    if (is_efb_draw && d.tev.num_stages >= 2) {
                        const auto& st1 = d.tev.stages[1];
                        std::cout << "      st1(map=" << int(st1.tex_map) << ",tc=" << int(st1.tex_coord)
                                  << ",cin=" << int(st1.color_in[0]) << "," << int(st1.color_in[1]) << ","
                                  << int(st1.color_in[2]) << "," << int(st1.color_in[3])
                                  << ",cbias=" << int(st1.color_bias) << ",cop=" << int(st1.color_op)
                                  << ",ain=" << int(st1.alpha_in[0]) << "," << int(st1.alpha_in[1]) << ","
                                  << int(st1.alpha_in[2]) << "," << int(st1.alpha_in[3])
                                  << ",abias=" << int(st1.alpha_bias) << ",aop=" << int(st1.alpha_op)
                                  << ",tsw=" << int(st1.tex_swap) << ")\n";
                    }
                    ++shown;
                }
                ++idx_item;
            }
            std::cout << std::flush;
        }
        if (cur_mode != last_mode || cur_sub != last_submode || frames == 1 || (frames % 60) == 0) {
            const auto gx_frame = global_gx_state().completed_frame();
            const auto ast = audio.status();
            std::cout << "[headless-boot] frame=" << frames
                      << " game_frame=" << ::game_total_frame_count
                      << " mode=" << cur_mode
                      << " submode=" << cur_sub
                      << " gx_frames=" << global_gx_state().frames_ended()
                      << " gx_draws=" << gx_frame.items.size()
                      << " gx_verts=" << gx_frame.vertices.size()
                      << " gx_fifo=" << global_gx_state().last_fifo_bytes()
                      << " gx_errs=" << global_gx_state().fifo_error_count()
                      << " pcm=" << ast.game_pcm_nonzero_frames << "/" << ast.game_pcm_total_frames
                      << " peak=" << ast.game_pcm_peak << "\n" << std::flush;
            last_mode = cur_mode;
            last_submode = cur_sub;
        }
        if (max_frames > 0 && frames >= max_frames) {
            const auto ast = audio.status();
            std::cout << "[headless-boot] Reached target " << frames << " frames cleanly!"
                      << " (gx_fifo_errs=" << global_gx_state().fifo_error_count()
                      << ", audio pcm_nonzero=" << ast.game_pcm_nonzero_frames
                      << "/" << ast.game_pcm_total_frames
                      << ", peak=" << ast.game_pcm_peak << ")\n" << std::flush;
            std::exit(0);
        }
    });

    const FzgxBootResult res = fzgx_boot_main(fzgx_main_module_entry);
    std::cout << "[headless-boot] fzgx_boot_main returned " << static_cast<int>(res)
              << " after " << frames << " frames.\n";
    return res == FZGX_BOOT_ENTRY_RETURNED ? 0 : 1;
}

int run_inspect_asset(const char* rom_path, const char* fst_path) {
    using namespace fzgx;

    DiscImage disc;
    std::string err;
    if (!disc.mount(rom_path, {}, &err)) {
        std::cerr << "[inspect] Mount failed: " << err << "\n";
        return 1;
    }

    std::vector<uint8_t> bytes;
    if (!disc.read_file(fst_path, bytes)) {
        std::cerr << "[inspect] FST file not found: " << fst_path << "\n";
        return 1;
    }

    std::string path_str(fst_path);
    auto ends_ci = [&](const char* sfx) {
        const size_t sl = std::strlen(sfx);
        if (path_str.size() < sl) return false;
        for (size_t i = 0; i < sl; ++i) {
            if (std::tolower(static_cast<unsigned char>(path_str[path_str.size() - sl + i])) !=
                std::tolower(static_cast<unsigned char>(sfx[i]))) {
                return false;
            }
        }
        return true;
    };

    std::cout << "[inspect] Disc: " << disc.header().game_id << " (" << disc.file_count() << " FST files)\n";
    std::cout << "[inspect] File: " << fst_path << " (" << bytes.size() << " bytes)\n";

    if (ends_ci(".arc") || ends_ci(".arc.lz")) {
        U8Archive arc;
        if (!arc.load(bytes, true, &err)) {
            std::cerr << "[inspect] U8 ARC failed: " << err << "\n";
            return 1;
        }
        std::cout << "[inspect] U8 ARC: " << arc.file_count() << " files\n";
        for (const auto& e : arc.entries()) {
            if (e.is_dir) continue;
            std::cout << "  - " << e.path << " (" << e.size << " bytes)\n";
            if (e.path.ends_with(".gma") || e.path.ends_with(".gma.lz")) {
                GmaArchive gma;
                if (gma.load(arc.entry_bytes(e), true, &err)) {
                    std::cout << "      GMA: " << gma.valid_model_count() << " models, "
                              << gma.total_submesh_count() << " submeshes, "
                              << gma.total_triangle_count() << " tris\n";
                } else {
                    std::cout << "      GMA ERR: " << err << "\n";
                }
            } else if (e.path.ends_with(".tpl") || e.path.ends_with(".tpl.lz")) {
                TplArchive tpl;
                if (tpl.load(arc.entry_bytes(e), true, &err)) {
                    std::cout << "      TPL: " << tpl.valid_texture_count() << "/"
                              << tpl.textures().size() << " valid textures\n";
                } else {
                    std::cout << "      TPL ERR: " << err << "\n";
                }
            }
        }
        return 0;
    }

    if (ends_ci(".gma") || ends_ci(".gma.lz")) {
        GmaArchive gma;
        if (!gma.load(bytes, true, &err)) {
            std::cerr << "[inspect] GMA failed: " << err << "\n";
            return 1;
        }
        std::cout << "[inspect] GMA: " << gma.valid_model_count() << "/" << gma.models().size()
                  << " valid models, " << gma.total_submesh_count() << " submeshes, "
                  << gma.total_triangle_count() << " triangles\n";
        return 0;
    }

    if (ends_ci(".tpl") || ends_ci(".tpl.lz")) {
        TplArchive tpl;
        if (!tpl.load(bytes, true, &err)) {
            std::cerr << "[inspect] TPL failed: " << err << "\n";
            return 1;
        }
        std::cout << "[inspect] TPL: " << tpl.valid_texture_count() << "/" << tpl.textures().size()
                  << " valid textures\n";
        return 0;
    }

    if (ends_ci(".lz")) {
        std::vector<uint8_t> out;
        if (!decompress_avlz(bytes, out, &err)) {
            std::cerr << "[inspect] AV-LZSS failed: " << err << "\n";
            return 1;
        }
        std::cout << "[inspect] AV-LZSS decompressed: " << out.size() << " bytes\n";
        return 0;
    }

    return 0;
}

// One host frame: SDL events, input, overlay, FMV, render. Runs from the idle loop, and from
// VIWaitForRetrace (retrace hook) while a booted game owns the thread.
class HostLoop {
public:
    HostLoop(SDL_Window* window,
             fzgx::AppConfig& config,
             fzgx::InputManager& input,
             fzgx::AudioEngine& audio,
             fzgx::DiscImage& disc,
             fzgx::SofdecPlayer& sofdec,
             fzgx::VulkanRenderer& renderer,
             fzgx::OverlayUI& overlay)
        : window_(window), config_(config), input_(input), audio_(audio), disc_(disc), sofdec_(sofdec),
          renderer_(renderer), overlay_(overlay) {}

    // Returns false once the user asked to quit. `pace` applies the configured FPS cap; a
    // running game is paced by VIWaitForRetrace instead.
    bool run_frame(bool pace) {
        using namespace fzgx;

        const auto frame_start = std::chrono::steady_clock::now();
        const double dt_s = std::chrono::duration<double>(frame_start - last_tp_).count();
        last_tp_ = frame_start;

        float orbit_dx = 0.0f;
        float orbit_dy = 0.0f;
        float pan_dx = 0.0f;
        float pan_dy = 0.0f;
        float wheel_delta = 0.0f;

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            ImGui_ImplSDL3_ProcessEvent(&ev);
            input_.handle_sdl_event(ev);

            if (ev.type == SDL_EVENT_QUIT) {
                quit_ = true;
            } else if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
                       ev.type == SDL_EVENT_WINDOW_RESIZED) {
                renderer_.on_window_resized();
                int w = 0;
                int h = 0;
                SDL_GetWindowSize(window_, &w, &h);
                if (!config_.fullscreen && w > 0 && h > 0) {
                    config_.window_width = w;
                    config_.window_height = h;
                }
            } else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
                if (ev.key.scancode == SDL_SCANCODE_F1) {
                    overlay_.toggle_overlay();
                } else if (ev.key.scancode == SDL_SCANCODE_F11) {
                    config_.fullscreen = !config_.fullscreen;
                    SDL_SetWindowFullscreen(window_, config_.fullscreen);
                }
            } else if (!overlay_.is_overlay_open() && renderer_.gx_backend().has_scene() &&
                       !ImGui::GetIO().WantCaptureMouse) {
                if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                    if ((ev.motion.state & SDL_BUTTON_LMASK) != 0) {
                        orbit_dx += ev.motion.xrel;
                        orbit_dy += ev.motion.yrel;
                    } else if ((ev.motion.state & (SDL_BUTTON_RMASK | SDL_BUTTON_MMASK)) != 0) {
                        pan_dx += ev.motion.xrel;
                        pan_dy += ev.motion.yrel;
                    }
                } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                    wheel_delta += ev.wheel.y;
                }
            }
        }

        if (input_.poll_overlay_gamepad_toggle()) {
            overlay_.toggle_overlay();
        }

        overlay_.tick_background_tasks();
        input_.poll(config_);

        if (!overlay_.is_overlay_open() && renderer_.gx_backend().has_scene()) {
            const bool* keys = SDL_GetKeyboardState(nullptr);
            float mf = 0.0f, mr = 0.0f, mu = 0.0f;
            if (keys && !ImGui::GetIO().WantCaptureKeyboard) {
                if (keys[SDL_SCANCODE_W]) mf += 1.0f;
                if (keys[SDL_SCANCODE_S]) mf -= 1.0f;
                if (keys[SDL_SCANCODE_D]) mr += 1.0f;
                if (keys[SDL_SCANCODE_A]) mr -= 1.0f;
                if (keys[SDL_SCANCODE_E]) mu += 1.0f;
                if (keys[SDL_SCANCODE_Q]) mu -= 1.0f;
            }
            renderer_.gx_backend().update_camera(
                dt_s, input_.port_state(0),
                orbit_dx, orbit_dy, pan_dx, pan_dy, wheel_delta,
                mf, mr, mu);
        }

        if (sofdec_.is_playing()) {
            was_fmv_playing_ = true;
            if (sofdec_.update(dt_s, audio_) && sofdec_.frame_serial() != last_fmv_serial_) {
                last_fmv_serial_ = sofdec_.frame_serial();
                renderer_.upload_fmv_frame(sofdec_.latest_rgba().data(), sofdec_.width(), sofdec_.height());
            }
        } else if (was_fmv_playing_) {
            was_fmv_playing_ = false;
            last_fmv_serial_ = 0;
            renderer_.clear_fmv_frame();
        }

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        overlay_.draw();

        const bool hide_cursor = config_.fullscreen && !overlay_.is_menu_visible();
        if (hide_cursor) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_None);
            if (cursor_visible_) {
                SDL_HideCursor();
                cursor_visible_ = false;
            }
        } else if (!cursor_visible_) {
            SDL_ShowCursor();
            cursor_visible_ = true;
        }

        ImGui::Render();

        const double elapsed_s = std::chrono::duration<double>(frame_start - start_tp_).count();
        renderer_.render_frame(
            config_,
            input_.port_state(0),
            disc_.is_mounted(),
            elapsed_s,
            true);

        if (pace && config_.target_fps > 0 && config_.vsync != VsyncMode::Fifo) {
            const auto target_dur = std::chrono::duration<double>(1.0 / static_cast<double>(config_.target_fps));
            const auto elapsed_frame = std::chrono::steady_clock::now() - frame_start;
            if (elapsed_frame < target_dur) {
                std::this_thread::sleep_for(target_dur - elapsed_frame);
            }
        }
        return !quit_ && !overlay_.should_quit();
    }

private:
    SDL_Window* window_;
    fzgx::AppConfig& config_;
    fzgx::InputManager& input_;
    fzgx::AudioEngine& audio_;
    fzgx::DiscImage& disc_;
    fzgx::SofdecPlayer& sofdec_;
    fzgx::VulkanRenderer& renderer_;
    fzgx::OverlayUI& overlay_;
    std::chrono::steady_clock::time_point start_tp_{std::chrono::steady_clock::now()};
    std::chrono::steady_clock::time_point last_tp_{start_tp_};
    uint64_t last_fmv_serial_{0};
    bool was_fmv_playing_{false};
    bool cursor_visible_{true};
    bool quit_{false};
};

// Boots the native main.dol path. The game owns the thread until its entry returns; each
// VIWaitForRetrace runs one host frame. Quitting mid-game ends the process from the hook,
// since retail game code has no way back to the idle loop.
void run_game_boot(HostLoop& host,
                   const fzgx::AppConfig& config,
                   fzgx::VulkanRenderer& renderer,
                   fzgx::OverlayUI& overlay,
                   const std::function<void()>& shutdown_app) {
    overlay.set_game_running(true);
    overlay.set_boot_status({});
    renderer.gx_backend().set_external_live_active(true);
    fzgx::set_vi_retrace_hook([&host, &config, &shutdown_app] {
        fzgx::global_gx_state().set_interpolation_alpha(1.0f);
        if (!host.run_frame(false)) {
            shutdown_app();
            std::exit(0);
        }
        const FzgxCheatFlags cheat_flags{
            config.cheats.unlock_all_vehicles,
            config.cheats.unlock_all_parts,
            config.cheats.unlock_all_courses,
            config.cheats.unlock_all_story,
            config.cheats.unlock_all_extras,
            config.cheats.max_tickets,
            config.cheats.infinite_energy,
        };
        fzgx_cheats_apply(&cheat_flags);
    });
    fzgx::set_vi_interp_hook([&host, &config, &shutdown_app](float alpha) -> bool {
        if (!config.frame_interpolation || (config.target_fps > 0 && config.target_fps <= 60)) {
            return false;
        }
        fzgx::global_gx_state().set_interpolation_alpha(alpha);
        if (!host.run_frame(true)) {
            shutdown_app();
            std::exit(0);
        }
        return true;
    });
    const FzgxBootResult result = fzgx_boot_main(fzgx_main_module_entry);
    fzgx::set_vi_interp_hook({});
    fzgx::set_vi_retrace_hook({});
    fzgx::global_gx_state().set_interpolation_alpha(1.0f);
    renderer.gx_backend().set_external_live_active(false);
    overlay.set_game_running(false);

    std::string status;
    switch (result) {
    case FZGX_BOOT_NO_DISC:
        status = "Boot failed: no disc image is mounted.";
        break;
    case FZGX_BOOT_NO_ENTRY:
        status = "SDK booted in retail order (OSInit, DVDInit, VIInit, PADInit). main_rel does not "
                 "compile natively yet, so there is no game entry to run.";
        break;
    case FZGX_BOOT_ENTRY_RETURNED:
        status = "Game entry returned.";
        break;
    }
    std::cout << "[boot] " << status << "\n";
    overlay.set_boot_status(std::move(status));
}

} // namespace

int main(int argc, char* argv[]) {
    bool boot_on_start = false;
    bool allow_auto_boot = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::cout
                << "Usage: fzero-gx-pc [options]\n"
                << "  -h, --help                                   Show this help and exit\n"
                << "  --headless-smoke                             Run headless subsystem smoke check\n"
                << "  --headless-boot [rom] [frames] [flags...]    Boot game headlessly\n"
                << "      --auto-advance                           Inject menu/race auto-advance inputs\n"
                << "      --dump-gx-frame <N>                      Dump GX commands on frame N\n"
                << "      --card-dir <dir>                         Override memory card directory\n"
                << "  --inspect-asset <rom> <fst_path>             Inspect a disc FST asset\n"
                << "  --boot                                       Auto-boot immediately on GUI start\n"
                << "  --no-auto-boot                               Disable auto-boot on GUI start\n";
            return 0;
        }
        if (std::strcmp(argv[i], "--headless-smoke") == 0) {
            return run_headless_smoke();
        }
        if (std::strcmp(argv[i], "--headless-boot") == 0) {
            const char* rom = nullptr;
            int max_frames = 180;
            bool auto_advance = false;
            std::vector<int> dump_gx_frames;
            const char* card_dir = nullptr;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                rom = argv[++i];
            }
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                max_frames = std::atoi(argv[++i]);
            }
            while (i + 1 < argc) {
                if (std::strcmp(argv[i + 1], "--auto-advance") == 0) {
                    auto_advance = true;
                    ++i;
                } else if (std::strcmp(argv[i + 1], "--dump-gx-frame") == 0 && i + 2 < argc) {
                    dump_gx_frames.push_back(std::atoi(argv[i + 2]));
                    i += 2;
                } else if (std::strcmp(argv[i + 1], "--card-dir") == 0 && i + 2 < argc) {
                    card_dir = argv[i + 2];
                    i += 2;
                } else {
                    break;
                }
            }
            return run_headless_boot(rom, max_frames, auto_advance, dump_gx_frames, card_dir);
        }
        if (std::strcmp(argv[i], "--inspect-asset") == 0 && i + 2 < argc) {
            return run_inspect_asset(argv[i + 1], argv[i + 2]);
        }
        if (std::strcmp(argv[i], "--boot") == 0) {
            boot_on_start = true;
        }
        if (std::strcmp(argv[i], "--no-auto-boot") == 0) {
            allow_auto_boot = false;
        }
    }

    using namespace fzgx;

    const AppPaths paths = resolve_app_paths();
    std::string err;
    ensure_app_directories(paths, &err);

    AppConfig config;
    load_config(paths.config_file, config, &err);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
        return 1;
    }

    SDL_WindowFlags win_flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (config.fullscreen) {
        win_flags |= SDL_WINDOW_FULLSCREEN;
    }

    SDL_Window* window = SDL_CreateWindow(
        "F-Zero GX PC",
        config.window_width,
        config.window_height,
        win_flags);
    if (!window) {
        std::cerr << "SDL_CreateWindow failed: " << SDL_GetError() << "\n";
        SDL_Quit();
        return 1;
    }

    GciCardManager card;
    card.mount_slot(0, config.card_slot_a_dir.empty() ? paths.card_slot_a_dir : std::filesystem::path(config.card_slot_a_dir));
    card.mount_slot(1, config.card_slot_b_dir.empty() ? paths.card_slot_b_dir : std::filesystem::path(config.card_slot_b_dir));

    InputManager input;
    input.refresh_devices();

    AudioEngine audio;
    if (!audio.initialize(&err)) {
        std::cerr << "AudioEngine warning: " << err << "\n";
    }
    audio.apply_config(config);

    DiscImage disc;
    SofdecPlayer sofdec;
    bind_platform_services(&disc, &input, &card, &audio);
    bind_sofdec_hooks(SofdecBridgeHooks{
        .open = [&disc, &sofdec, &audio](const char* fst_path) -> bool {
            if (!fst_path || !disc.is_mounted()) {
                return false;
            }
            std::string path(fst_path);
            if (!path.empty() && path[0] != '/') {
                path.insert(path.begin(), '/');
            }
            std::vector<uint8_t> bytes;
            if (!disc.read_file(path, bytes)) {
                return false;
            }
            audio.clear_fmv_pcm();
            std::string fmv_err;
            return sofdec.open_from_memory(std::move(bytes), path, &fmv_err);
        },
        .close = [&sofdec, &audio]() {
            sofdec.close();
            audio.clear_fmv_pcm();
        },
        .pause = [&sofdec](bool paused) {
            sofdec.set_paused(paused);
        },
        .is_playing = [&sofdec]() -> bool {
            return sofdec.is_playing();
        },
        .is_paused = [&sofdec]() -> bool {
            return sofdec.is_paused();
        },
        .get_info = [&sofdec](uint32_t* w, uint32_t* h, int32_t* cur_frame, int32_t* total_frames) -> bool {
            if (w) *w = sofdec.width() > 0 ? sofdec.width() : 640u;
            if (h) *h = sofdec.height() > 0 ? sofdec.height() : 448u;
            if (cur_frame) *cur_frame = static_cast<int32_t>(sofdec.current_time_sec() * 29.97);
            if (total_frames) {
                const int32_t dur_frames = static_cast<int32_t>(sofdec.duration_sec() * 29.97);
                *total_frames = dur_frames > 0 ? dur_frames : 300;
            }
            return sofdec.is_playing();
        },
    });

    VulkanRenderer renderer;
    if (!renderer.initialize(window, config, &err)) {
        std::cerr << "VulkanRenderer::initialize failed: " << err << "\n";
        audio.shutdown();
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    OverlayUI overlay(window, paths, config, disc, card, input, audio, sofdec, renderer, allow_auto_boot);
    HostLoop host(window, config, input, audio, disc, sofdec, renderer, overlay);

    const std::function<void()> shutdown_app = [&] {
        sofdec.close();
        audio.shutdown();
        save_config(paths.config_file, config);
        renderer.shutdown();
        SDL_DestroyWindow(window);
        SDL_Quit();
    };

    while (host.run_frame(true)) {
        if ((overlay.consume_boot_request() || std::exchange(boot_on_start, false)) && disc.is_mounted()) {
            run_game_boot(host, config, renderer, overlay, shutdown_app);
        }
    }

    shutdown_app();
    return 0;
}
