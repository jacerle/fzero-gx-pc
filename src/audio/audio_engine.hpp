#pragma once

#include "audio/adx_decoder.hpp"
#include "core/config.hpp"

#include <SDL3/SDL.h>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace fzgx {

struct AudioStatus {
    bool device_open{false};
    std::string device_name{"Uninitialized"};
    bool adx_playing{false};
    bool adx_paused{false};
    bool adx_loop{true};
    std::string adx_label;
    AdxInfo adx_info{};
    uint32_t adx_current_sample{0};
    size_t fmv_buffered_frames{0};
    size_t game_pcm_buffered_frames{0};
    uint64_t game_pcm_total_frames{0};
    uint64_t game_pcm_nonzero_frames{0};
    float game_pcm_peak{0.0f};
    uint64_t game_pcm_underruns{0};
    uint64_t game_pcm_overruns{0};
};

class AudioEngine {
public:
    static constexpr uint32_t kOutputSampleRate = 48000;

    AudioEngine() = default;
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool initialize(std::string* error_out = nullptr);
    void shutdown();

    void apply_config(const AppConfig& config);
    void set_volumes(float master, float music, float sfx, bool muted);

    bool play_adx(std::vector<uint8_t> adx_bytes, const std::string& label, bool loop = true, std::string* error_out = nullptr);
    void stop_adx();
    void set_adx_paused(bool paused);
    void set_adx_loop(bool loop);

    // Interleaved 48 kHz stereo float32 frames pushed from SofdecPlayer
    void push_fmv_pcm(const float* stereo_frames, size_t frame_count);
    void clear_fmv_pcm();

    // Interleaved stereo s16 PCM pushed from GameCube AI DMA (typically 32 kHz or 48 kHz)
    void push_game_pcm(const int16_t* stereo_samples, size_t frame_count,
                       uint32_t sample_rate_hz, bool big_endian = false);
    void clear_game_pcm();

    // Renders `frame_count` stereo 48 kHz float32 frames from the active audio queues.
    void mix_frames(float* out_stereo, size_t frame_count);

    AudioStatus status() const;

private:
    static void SDLCALL sdl_audio_callback(void* userdata,
                                           SDL_AudioStream* stream,
                                           int additional_amount,
                                           int total_amount);

    SDL_AudioStream* stream_{nullptr};
    bool device_open_{false};
    std::string device_name_{"Uninitialized"};

    std::atomic<float> master_vol_{1.0f};
    std::atomic<float> music_vol_{0.85f};
    std::atomic<float> sfx_vol_{0.90f};
    std::atomic<bool> muted_{false};

    mutable std::mutex mutex_;
    AdxDecoder adx_;
    bool adx_playing_{false};
    bool adx_paused_{false};
    bool adx_loop_{true};
    std::string adx_label_;

    std::deque<float> fmv_pcm_queue_;
    std::deque<float> game_pcm_queue_;
    double game_resample_frac_{0.0};
    float game_prev_l_{0.0f};
    float game_prev_r_{0.0f};
    float game_last_out_l_{0.0f};
    float game_last_out_r_{0.0f};
    bool game_primed_{false};
    bool game_had_underrun_{false};
    uint64_t game_pcm_total_frames_{0};
    uint64_t game_pcm_nonzero_frames_{0};
    float game_pcm_peak_{0.0f};
    uint64_t game_pcm_underruns_{0};
    uint64_t game_pcm_overruns_{0};
    std::vector<float> scratch_adx_;
};

} // namespace fzgx
