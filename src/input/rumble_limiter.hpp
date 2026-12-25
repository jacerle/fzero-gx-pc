#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fzgx {

// Rate-limits and deduplicates SDL gamepad rumble commands per controller port.
//
// GameCube titles (including F-Zero GX's rumble.c) call PADControlMotor at up to
// 60 Hz, both repeating steady states and alternating ON/OFF every frame for
// RUMBLE_HALF PWM. Forwarding every call to SDL_RumbleGamepad can flood USB/BT
// controller HID queues and cause motor latching or input lag.
//
// Contract:
//  - Quantizes intensity to 32 levels so fine float jitter does not spam commands.
//  - Deduplicates identical active states until the SDL duration nears expiry.
//  - Caps non-stop state changes to at most one per kMinChangeIntervalMs (30 ms).
//  - Never delays a stop (0, 0) when the motor is currently active.
class RumbleLimiter {
public:
    static constexpr uint32_t kLevels = 32;
    static constexpr uint64_t kMinChangeIntervalMs = 30;
    static constexpr uint64_t kRefreshMarginMs = 5000;
    static constexpr uint32_t kMaxDurationMs = 0xFFFFu;

    struct Decision {
        bool should_send{false};
        uint16_t low_freq{0};
        uint16_t high_freq{0};
        uint32_t duration_ms{0};
    };

    static uint16_t quantize(float intensity) {
        const float clamped = std::clamp(intensity, 0.0f, 1.0f);
        const auto level = static_cast<uint32_t>(std::lround(clamped * static_cast<float>(kLevels)));
        if (level == 0) {
            return 0;
        }
        if (level >= kLevels) {
            return 0xFFFFu;
        }
        return static_cast<uint16_t>((level * 0xFFFFu) / kLevels);
    }

    Decision decide(float low_freq, float high_freq, uint32_t duration_ms, uint64_t now_ms) {
        const uint32_t clamped_dur = std::min(duration_ms, kMaxDurationMs);
        const uint16_t target_lo = (clamped_dur == 0) ? 0 : quantize(low_freq);
        const uint16_t target_hi = (clamped_dur == 0) ? 0 : quantize(high_freq);

        // If a previous finite rumble duration has elapsed, SDL has already stopped the motor.
        if (is_active() && now_ms >= active_until_ms_) {
            sent_lo_ = 0;
            sent_hi_ = 0;
        }

        const bool want_stop = (target_lo == 0 && target_hi == 0);
        if (want_stop) {
            if (!is_active()) {
                return {};
            }
            sent_lo_ = 0;
            sent_hi_ = 0;
            last_send_ms_ = now_ms;
            active_until_ms_ = now_ms;
            has_sent_ = true;
            return {true, 0, 0, 0};
        }

        const bool interval_elapsed =
            !has_sent_ || now_ms < last_send_ms_ || (now_ms - last_send_ms_) >= kMinChangeIntervalMs;

        if (target_lo == sent_lo_ && target_hi == sent_hi_) {
            // Only refresh an identical active hold when its SDL timer is approaching expiry.
            const uint64_t remaining = (active_until_ms_ > now_ms) ? (active_until_ms_ - now_ms) : 0;
            const uint64_t refresh_margin = std::min<uint64_t>(kRefreshMarginMs, last_duration_ms_ / 4);
            if (remaining > refresh_margin || !interval_elapsed) {
                return {};
            }
            last_send_ms_ = now_ms;
            last_duration_ms_ = clamped_dur;
            active_until_ms_ = now_ms + clamped_dur;
            has_sent_ = true;
            return {true, target_lo, target_hi, clamped_dur};
        }

        if (!interval_elapsed) {
            return {};
        }

        sent_lo_ = target_lo;
        sent_hi_ = target_hi;
        last_send_ms_ = now_ms;
        last_duration_ms_ = clamped_dur;
        active_until_ms_ = now_ms + clamped_dur;
        has_sent_ = true;
        return {true, target_lo, target_hi, clamped_dur};
    }

    bool is_active() const { return sent_lo_ != 0 || sent_hi_ != 0; }
    uint16_t sent_low() const { return sent_lo_; }
    uint16_t sent_high() const { return sent_hi_; }

    void reset() { *this = RumbleLimiter{}; }

private:
    uint16_t sent_lo_{0};
    uint16_t sent_hi_{0};
    uint64_t last_send_ms_{0};
    uint32_t last_duration_ms_{0};
    uint64_t active_until_ms_{0};
    bool has_sent_{false};
};

} // namespace fzgx
