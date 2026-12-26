#pragma once

#include <cstdint>
#include <functional>

namespace fzgx {

class AudioEngine;
class DiscImage;
class GciCardManager;
class InputManager;

struct SofdecBridgeHooks {
    std::function<bool(const char* fst_path)> open;
    std::function<void()> close;
    std::function<void(bool paused)> pause;
    std::function<bool()> is_playing;
    std::function<bool()> is_paused;
    std::function<bool(uint32_t* w, uint32_t* h, int32_t* cur_frame, int32_t* total_frames)> get_info;
};

// Host services behind include/fzgx_port/platform_api.h (and thus the native Dolphin SDK).
void bind_platform_services(DiscImage* disc, InputManager* input, GciCardManager* card, AudioEngine* audio);

// Binds SofdecPlayer callbacks from fzgx_video_ui without creating a circular link dependency.
void bind_sofdec_hooks(SofdecBridgeHooks hooks);

// Updates live video display parameters (aspect ratio, Hor+ toggle, internal resolution) for GX/Hor+ hooks.
void set_video_display_params(float aspect_ratio, bool hor_plus_enabled,
                              uint32_t internal_width, uint32_t internal_height);

// Runs at every VIWaitForRetrace, before the NTSC (59.94 Hz) pacing sleep: the host frame
// (events, input, overlay, render) while game code owns the thread. Empty clears it.
void set_vi_retrace_hook(std::function<void()> hook);

// Optional sub-frame interpolation hook called repeatedly during the 16.683 ms retrace wait
// with alpha in (0, 1) when >60 FPS render-frame interpolation is active.
void set_vi_interp_hook(std::function<bool(float alpha)> hook);

// Returns the most recent game CPU simulation duration (ms) between VIWaitForRetrace return and next entry.
float last_vi_game_sim_ms();

} // namespace fzgx
