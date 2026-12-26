#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fzgx {

struct PerfFrameSample {
    uint64_t frame_index{0};
    double elapsed_seconds{0.0};
    uint32_t game_frame{0};
    int16_t mode{0};
    int16_t submode{0};
    bool is_interpolated{false};

    // Total wall-clock frame delta (ms)
    float frame_ms{0.0f};
    // Game CPU simulation time between retraces (ms); 0 when idle or interpolated
    float sim_ms{0.0f};
    // SDL event pump + InputManager::poll() time (ms)
    float input_poll_ms{0.0f};
    // Vulkan fence wait + swapchain acquire time (ms)
    float render_wait_ms{0.0f};
    // Command buffer recording + vkQueueSubmit time (ms)
    float render_record_ms{0.0f};
    // vkQueuePresentKHR time (ms)
    float present_ms{0.0f};

    // Host input poll completion -> vkQueuePresentKHR return (ms)
    float input_to_present_ms{0.0f};
    // Earliest input event timestamp (SDL_Event::common.timestamp) -> present return (ms),
    // or -1.0f if no discrete input event occurred during this frame.
    float event_to_present_ms{-1.0f};

    uint32_t gx_draws{0};
    uint32_t gx_verts{0};
    uint32_t gx_efb_copies{0};
};

struct PerfSessionMetadata {
    std::string build_sha;
    std::string gpu_name;
    std::string present_mode;
    std::string shader_mode;
    uint32_t internal_width{0};
    uint32_t internal_height{0};
    uint32_t swapchain_width{0};
    uint32_t swapchain_height{0};
    int target_fps{60};
};

struct PerfStats {
    uint64_t sample_count{0};
    uint64_t spike_count{0};
    float spike_threshold_ms{25.0f};

    float avg_fps{0.0f};
    float one_percent_low_fps{0.0f};
    float point_one_percent_low_fps{0.0f};

    float avg_frame_ms{0.0f};
    float p50_frame_ms{0.0f};
    float p95_frame_ms{0.0f};
    float p99_frame_ms{0.0f};
    float max_frame_ms{0.0f};

    float avg_sim_ms{0.0f};
    float avg_render_wait_ms{0.0f};
    float avg_render_record_ms{0.0f};
    float avg_present_ms{0.0f};

    float avg_input_to_present_ms{0.0f};
    float p99_input_to_present_ms{0.0f};
    float max_input_to_present_ms{0.0f};

    uint64_t event_sample_count{0};
    float avg_event_to_present_ms{0.0f};
    float max_event_to_present_ms{0.0f};
};

// Computes percentile/average/spike statistics from a sequence of frame samples.
PerfStats compute_perf_stats(const std::vector<PerfFrameSample>& samples, float spike_threshold_ms);

// Formats a concise one-line human-readable performance summary.
std::string format_perf_summary(const PerfStats& stats);

// Builds a timestamped default CSV log filename under logs_dir.
std::filesystem::path make_default_perf_log_path(const std::filesystem::path& logs_dir);

class PerfLogger {
public:
    static constexpr size_t kRollingWindowSize = 300;
    static constexpr size_t kFlushIntervalFrames = 60;

    PerfLogger() = default;
    ~PerfLogger();

    PerfLogger(const PerfLogger&) = delete;
    PerfLogger& operator=(const PerfLogger&) = delete;

    void set_spike_threshold_ms(float threshold_ms);
    float spike_threshold_ms() const { return spike_threshold_ms_; }

    // Starts writing per-frame CSV rows to `csv_path`. Creates parent directories if needed.
    bool start_logging(const std::filesystem::path& csv_path,
                       const PerfSessionMetadata& meta,
                       std::string* error_out = nullptr);

    // Flushes, writes summary footer, closes file, and returns final session stats.
    PerfStats stop_logging();

    bool is_logging() const { return file_.is_open(); }
    const std::filesystem::path& active_log_path() const { return active_path_; }

    // Records one frame sample into the rolling window and (if active) the CSV log.
    void record_frame(const PerfFrameSample& sample);

    // Resets rolling telemetry window (does not affect an active CSV session).
    void reset_rolling();

    // Rolling stats over the last kRollingWindowSize frames (for HUD / Overlay).
    PerfStats rolling_stats() const;

    // Session stats accumulated since start_logging().
    PerfStats session_stats() const;

    uint64_t session_frame_count() const { return session_samples_.size(); }
    uint64_t rolling_spike_count() const { return rolling_spikes_; }
    uint64_t session_spike_count() const { return session_spikes_; }

private:
    void flush_buffer();

    float spike_threshold_ms_{25.0f};

    // Rolling window for real-time HUD & Overlay display
    std::deque<PerfFrameSample> rolling_;
    uint64_t rolling_spikes_{0};

    // Active CSV logging session
    std::ofstream file_;
    std::filesystem::path active_path_;
    std::string write_buf_;
    size_t buffered_rows_{0};
    std::vector<PerfFrameSample> session_samples_;
    uint64_t session_spikes_{0};
};

} // namespace fzgx
