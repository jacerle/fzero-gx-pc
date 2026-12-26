#include "audio/audio_engine.hpp"

#include <algorithm>
#include <cstring>

namespace fzgx {

AudioEngine::~AudioEngine() {
    shutdown();
}

bool AudioEngine::initialize(std::string* error_out) {
    shutdown();
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            if (error_out) {
                *error_out = std::string("SDL_InitSubSystem(AUDIO) failed: ") + SDL_GetError();
            }
            device_name_ = "Unavailable";
            return false;
        }
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = 2;
    spec.freq = static_cast<int>(kOutputSampleRate);

    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, sdl_audio_callback, this);
    if (!stream_) {
        if (error_out) {
            *error_out = std::string("SDL_OpenAudioDeviceStream failed: ") + SDL_GetError();
        }
        device_name_ = "Unavailable";
        return false;
    }

    SDL_AudioDeviceID dev_id = SDL_GetAudioStreamDevice(stream_);
    const char* name = SDL_GetAudioDeviceName(dev_id);
    device_name_ = name ? name : "SDL3 Playback Device";
    device_open_ = true;
    SDL_ResumeAudioStreamDevice(stream_);
    return true;
}

void AudioEngine::shutdown() {
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    device_open_ = false;
    device_name_ = "Stopped";
}

void AudioEngine::apply_config(const AppConfig& config) {
    set_volumes(config.master_volume, config.music_volume, config.sfx_volume, config.mute_audio);
}

void AudioEngine::set_volumes(float master, float music, float sfx, bool muted) {
    master_vol_.store(std::clamp(master, 0.0f, 1.0f));
    music_vol_.store(std::clamp(music, 0.0f, 1.0f));
    sfx_vol_.store(std::clamp(sfx, 0.0f, 1.0f));
    muted_.store(muted);
}

bool AudioEngine::play_adx(std::vector<uint8_t> adx_bytes,
                           const std::string& label,
                           bool loop,
                           std::string* error_out) {
    std::lock_guard lock(mutex_);
    if (!adx_.open(std::move(adx_bytes), error_out)) {
        adx_playing_ = false;
        return false;
    }
    adx_label_ = label;
    adx_loop_ = loop;
    adx_paused_ = false;
    adx_playing_ = true;
    return true;
}

void AudioEngine::stop_adx() {
    std::lock_guard lock(mutex_);
    adx_playing_ = false;
    adx_paused_ = false;
    adx_label_.clear();
}

void AudioEngine::set_adx_paused(bool paused) {
    std::lock_guard lock(mutex_);
    adx_paused_ = paused;
}

void AudioEngine::set_adx_loop(bool loop) {
    std::lock_guard lock(mutex_);
    adx_loop_ = loop;
}

void AudioEngine::push_fmv_pcm(const float* stereo_frames, size_t frame_count) {
    if (!stereo_frames || frame_count == 0) {
        return;
    }
    std::lock_guard lock(mutex_);
    // Cap buffered FMV audio to ~1 second (48000 stereo frames = 96000 floats)
    constexpr size_t kMaxFloats = kOutputSampleRate * 2;
    if (fmv_pcm_queue_.size() > kMaxFloats) {
        const size_t drop = fmv_pcm_queue_.size() - (kMaxFloats / 2);
        fmv_pcm_queue_.erase(fmv_pcm_queue_.begin(), fmv_pcm_queue_.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    fmv_pcm_queue_.insert(fmv_pcm_queue_.end(), stereo_frames, stereo_frames + frame_count * 2);
}

void AudioEngine::clear_fmv_pcm() {
    std::lock_guard lock(mutex_);
    fmv_pcm_queue_.clear();
}

void AudioEngine::push_game_pcm(const int16_t* stereo_samples, size_t frame_count,
                                uint32_t sample_rate_hz, bool big_endian) {
    if (!stereo_samples || frame_count == 0) {
        return;
    }
    const uint32_t in_rate = (sample_rate_hz == 48000u) ? 48000u : 32000u;
    const double step = static_cast<double>(in_rate) / static_cast<double>(kOutputSampleRate);

    auto read_sample = [&](size_t idx) -> float {
        uint16_t raw = static_cast<uint16_t>(stereo_samples[idx]);
        if (big_endian) {
            raw = static_cast<uint16_t>((raw >> 8) | (raw << 8));
        }
        return static_cast<float>(static_cast<int16_t>(raw)) / 32768.0f;
    };

    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < frame_count; ++i) {
        const float l = read_sample(i * 2);
        const float r = read_sample(i * 2 + 1);
        const float peak = std::max(std::abs(l), std::abs(r));
        ++game_pcm_total_frames_;
        if (peak > 1e-5f) {
            ++game_pcm_nonzero_frames_;
            if (peak > game_pcm_peak_) {
                game_pcm_peak_ = peak;
            }
        }
    }
    // Cap buffered game AI DMA audio to ~160 ms (7680 stereo frames = 15360 floats)
    constexpr size_t kTargetFrames = kOutputSampleRate * 60 / 1000; // 60 ms target fill
    constexpr size_t kMaxGameFloats = (kOutputSampleRate * 160 / 1000) * 2;
    if (game_pcm_queue_.size() > kMaxGameFloats) {
        const size_t target_floats = kTargetFrames * 2;
        const size_t drop = game_pcm_queue_.size() - target_floats;
        game_pcm_queue_.erase(game_pcm_queue_.begin(),
                              game_pcm_queue_.begin() + static_cast<std::ptrdiff_t>(drop & ~size_t{1}));
        ++game_pcm_overruns_;
    }

    // Gentle proportional drift compensation (±1.0% max, <0.17 semitones) keeps the queue centered
    // near kTargetFrames so 60.00 Hz VSync vs 59.94 Hz NTSC vs 48 kHz audio crystal never drifts
    // into an audible overrun drop or underrun dropout, and recovers headroom quickly after hitches.
    const double queued_frames = static_cast<double>(game_pcm_queue_.size() / 2);
    const double fill_err = (queued_frames - static_cast<double>(kTargetFrames)) /
                            static_cast<double>(kTargetFrames);
    const double drift_scale =
        game_primed_ ? (1.0 + std::clamp(fill_err * 0.008, -0.010, 0.010)) : 1.0;
    const double adj_step = step * drift_scale;

    // Linear interpolation from in_rate (32 kHz or 48 kHz) to kOutputSampleRate (48 kHz)
    double pos = game_resample_frac_;
    while (pos < static_cast<double>(frame_count) - 1e-9) {
        const ptrdiff_t i0 = static_cast<ptrdiff_t>(pos) - 1;
        const size_t i1 = static_cast<size_t>(pos);
        const float frac = static_cast<float>(pos - static_cast<double>(i1));
        const float l0 = (i0 < 0) ? game_prev_l_ : read_sample(static_cast<size_t>(i0) * 2);
        const float r0 = (i0 < 0) ? game_prev_r_ : read_sample(static_cast<size_t>(i0) * 2 + 1);
        const float l1 = read_sample(i1 * 2);
        const float r1 = read_sample(i1 * 2 + 1);
        game_pcm_queue_.push_back(l0 + (l1 - l0) * frac);
        game_pcm_queue_.push_back(r0 + (r1 - r0) * frac);
        pos += adj_step;
    }
    game_resample_frac_ = std::max(0.0, pos - static_cast<double>(frame_count));
    game_prev_l_ = read_sample((frame_count - 1) * 2);
    game_prev_r_ = read_sample((frame_count - 1) * 2 + 1);
}

void AudioEngine::clear_game_pcm() {
    std::lock_guard lock(mutex_);
    game_pcm_queue_.clear();
    game_resample_frac_ = 0.0;
    game_prev_l_ = 0.0f;
    game_prev_r_ = 0.0f;
    game_last_out_l_ = 0.0f;
    game_last_out_r_ = 0.0f;
    game_primed_ = false;
    game_had_underrun_ = false;
    game_pcm_total_frames_ = 0;
    game_pcm_nonzero_frames_ = 0;
    game_pcm_peak_ = 0.0f;
    game_pcm_underruns_ = 0;
    game_pcm_overruns_ = 0;
}

AudioStatus AudioEngine::status() const {
    std::lock_guard lock(mutex_);
    AudioStatus s{};
    s.device_open = device_open_;
    s.device_name = device_name_;
    s.adx_playing = adx_playing_;
    s.adx_paused = adx_paused_;
    s.adx_loop = adx_loop_;
    s.adx_label = adx_label_;
    s.adx_info = adx_.info();
    s.adx_current_sample = adx_.current_sample();
    s.fmv_buffered_frames = fmv_pcm_queue_.size() / 2;
    s.game_pcm_buffered_frames = game_pcm_queue_.size() / 2;
    s.game_pcm_total_frames = game_pcm_total_frames_;
    s.game_pcm_nonzero_frames = game_pcm_nonzero_frames_;
    s.game_pcm_peak = game_pcm_peak_;
    s.game_pcm_underruns = game_pcm_underruns_;
    s.game_pcm_overruns = game_pcm_overruns_;
    return s;
}

void SDLCALL AudioEngine::sdl_audio_callback(void* userdata,
                                             SDL_AudioStream* stream,
                                             int additional_amount,
                                             int) {
    if (!userdata || !stream || additional_amount <= 0) {
        return;
    }
    auto* self = static_cast<AudioEngine*>(userdata);
    const size_t total_frames = static_cast<size_t>(additional_amount) / (sizeof(float) * 2);
    if (total_frames == 0) {
        return;
    }

    constexpr size_t kChunkFrames = 1024;
    float mix_buf[kChunkFrames * 2];
    size_t remaining = total_frames;
    while (remaining > 0) {
        const size_t n = std::min(remaining, kChunkFrames);
        self->mix_frames(mix_buf, n);
        SDL_PutAudioStreamData(stream, mix_buf, static_cast<int>(n * 2 * sizeof(float)));
        remaining -= n;
    }
}

void AudioEngine::mix_frames(float* out_stereo, size_t frame_count) {
    std::memset(out_stereo, 0, frame_count * 2 * sizeof(float));

    const bool is_muted = muted_.load();
    const float master = master_vol_.load();
    const float music_gain = is_muted ? 0.0f : (master * music_vol_.load());
    const float game_gain = is_muted ? 0.0f : (master * std::max(music_vol_.load(), sfx_vol_.load()));

    std::lock_guard lock(mutex_);

    // Hold a 60 ms initial jitter pre-buffer (2880 stereo frames @ 48 kHz) before draining so
    // async SDL3/PipeWire callbacks (often 1024 frames = 21.3 ms) never starve between 59.94 Hz
    // VIWaitForRetrace bursts. After an unavoidable loading underrun, re-prime to at least 48 ms
    // AND always exceed `frame_count + 25 ms` so the re-primed callback can never immediately
    // underrun into a repeated stutter loop.
    constexpr size_t kPrebufferFrames = kOutputSampleRate * 60 / 1000;
    constexpr size_t kReprimeFrames = kOutputSampleRate * 48 / 1000;
    constexpr size_t kCallbackSafetyMargin = kOutputSampleRate * 25 / 1000;
    const size_t base_threshold = game_had_underrun_ ? kReprimeFrames : kPrebufferFrames;
    const size_t prime_threshold = std::max(base_threshold, frame_count + kCallbackSafetyMargin);
    const size_t avail_frames = game_pcm_queue_.size() / 2;
    if (!game_primed_ && avail_frames >= prime_threshold) {
        game_primed_ = true;
    }
    if (game_primed_) {
        const size_t take_frames = std::min(avail_frames, frame_count);
        for (size_t f = 0; f < take_frames; ++f) {
            const float l = game_pcm_queue_.front();
            game_pcm_queue_.pop_front();
            const float r = game_pcm_queue_.front();
            game_pcm_queue_.pop_front();
            game_last_out_l_ = l;
            game_last_out_r_ = r;
            out_stereo[f * 2 + 0] += l * game_gain;
            out_stereo[f * 2 + 1] += r * game_gain;
        }
        if (take_frames < frame_count) {
            // Underrun: smoothly decay the last sample to 0 instead of clicking, then re-prime.
            constexpr size_t kFadeFrames = 64;
            const size_t rem = frame_count - take_frames;
            const size_t fade = std::min(rem, kFadeFrames);
            for (size_t f = 0; f < fade; ++f) {
                const float t = 1.0f - static_cast<float>(f + 1) / static_cast<float>(fade);
                out_stereo[(take_frames + f) * 2 + 0] += game_last_out_l_ * t * game_gain;
                out_stereo[(take_frames + f) * 2 + 1] += game_last_out_r_ * t * game_gain;
            }
            game_last_out_l_ = 0.0f;
            game_last_out_r_ = 0.0f;
            game_primed_ = false;
            game_had_underrun_ = true;
            ++game_pcm_underruns_;
        }
    }

    if (adx_playing_ && !adx_paused_) {
        scratch_adx_.resize(frame_count * 2);
        const size_t decoded = adx_.read_frames_stereo_f32(
            scratch_adx_.data(), frame_count, kOutputSampleRate, adx_loop_);
        for (size_t i = 0; i < decoded * 2; ++i) {
            out_stereo[i] += scratch_adx_[i] * music_gain;
        }
        if (adx_.is_finished()) {
            adx_playing_ = false;
        }
    }

    if (!fmv_pcm_queue_.empty()) {
        const size_t avail_frames = fmv_pcm_queue_.size() / 2;
        const size_t take_frames = std::min(avail_frames, frame_count);
        for (size_t i = 0; i < take_frames * 2; ++i) {
            out_stereo[i] += fmv_pcm_queue_.front() * music_gain;
            fmv_pcm_queue_.pop_front();
        }
    }

    for (size_t i = 0; i < frame_count * 2; ++i) {
        out_stereo[i] = std::clamp(out_stereo[i], -1.0f, 1.0f);
    }
}

} // namespace fzgx
