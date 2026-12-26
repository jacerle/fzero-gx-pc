#include "core/perf_logger.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <system_error>

namespace fzgx {

namespace {

float sorted_percentile(const std::vector<float>& sorted, double p) {
    if (sorted.empty()) {
        return 0.0f;
    }
    const double clamped = std::clamp(p, 0.0, 1.0);
    const size_t idx = static_cast<size_t>(std::ceil(clamped * static_cast<double>(sorted.size()))) ;
    const size_t clamped_idx = idx == 0 ? 0 : std::min(idx - 1, sorted.size() - 1);
    return sorted[clamped_idx];
}

float ms_to_fps(float ms) {
    return ms > 0.001f ? (1000.0f / ms) : 0.0f;
}

std::string sanitize_csv_meta(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        if (ch == '\r' || ch == '\n') {
            ch = ' ';
        }
    }
    return out;
}

} // namespace

PerfStats compute_perf_stats(const std::vector<PerfFrameSample>& samples, float spike_threshold_ms) {
    PerfStats stats{};
    stats.spike_threshold_ms = std::max(1.0f, spike_threshold_ms);
    if (samples.empty()) {
        return stats;
    }

    std::vector<float> frame_ms;
    std::vector<float> in_to_pres_ms;
    frame_ms.reserve(samples.size());
    in_to_pres_ms.reserve(samples.size());

    double sum_frame = 0.0;
    double sum_sim = 0.0;
    double sum_wait = 0.0;
    double sum_record = 0.0;
    double sum_present = 0.0;
    double sum_in_to_pres = 0.0;
    double sum_ev_to_pres = 0.0;
    float max_ev_to_pres = 0.0f;
    uint64_t ev_count = 0;
    uint64_t spikes = 0;

    for (const auto& s : samples) {
        const float fm = std::max(0.0f, s.frame_ms);
        frame_ms.push_back(fm);
        sum_frame += fm;
        if (fm >= stats.spike_threshold_ms) {
            ++spikes;
        }

        sum_sim += std::max(0.0f, s.sim_ms);
        sum_wait += std::max(0.0f, s.render_wait_ms);
        sum_record += std::max(0.0f, s.render_record_ms);
        sum_present += std::max(0.0f, s.present_ms);

        const float itp = std::max(0.0f, s.input_to_present_ms);
        in_to_pres_ms.push_back(itp);
        sum_in_to_pres += itp;

        if (s.event_to_present_ms >= 0.0f) {
            sum_ev_to_pres += s.event_to_present_ms;
            if (s.event_to_present_ms > max_ev_to_pres) {
                max_ev_to_pres = s.event_to_present_ms;
            }
            ++ev_count;
        }
    }

    std::sort(frame_ms.begin(), frame_ms.end());
    std::sort(in_to_pres_ms.begin(), in_to_pres_ms.end());

    const double n = static_cast<double>(samples.size());
    stats.sample_count = samples.size();
    stats.spike_count = spikes;

    stats.avg_frame_ms = static_cast<float>(sum_frame / n);
    stats.p50_frame_ms = sorted_percentile(frame_ms, 0.50);
    stats.p95_frame_ms = sorted_percentile(frame_ms, 0.95);
    stats.p99_frame_ms = sorted_percentile(frame_ms, 0.99);
    const float p999_frame_ms = sorted_percentile(frame_ms, 0.999);
    stats.max_frame_ms = frame_ms.back();

    stats.avg_fps = ms_to_fps(stats.avg_frame_ms);
    stats.one_percent_low_fps = ms_to_fps(stats.p99_frame_ms);
    stats.point_one_percent_low_fps = ms_to_fps(p999_frame_ms);

    stats.avg_sim_ms = static_cast<float>(sum_sim / n);
    stats.avg_render_wait_ms = static_cast<float>(sum_wait / n);
    stats.avg_render_record_ms = static_cast<float>(sum_record / n);
    stats.avg_present_ms = static_cast<float>(sum_present / n);

    stats.avg_input_to_present_ms = static_cast<float>(sum_in_to_pres / n);
    stats.p99_input_to_present_ms = sorted_percentile(in_to_pres_ms, 0.99);
    stats.max_input_to_present_ms = in_to_pres_ms.back();

    stats.event_sample_count = ev_count;
    if (ev_count > 0) {
        stats.avg_event_to_present_ms = static_cast<float>(sum_ev_to_pres / static_cast<double>(ev_count));
        stats.max_event_to_present_ms = max_ev_to_pres;
    }
    return stats;
}

std::string format_perf_summary(const PerfStats& stats) {
    char buf[512];
    std::snprintf(
        buf, sizeof(buf),
        "frames=%llu avg=%.1f FPS (%.2f ms) 1%%low=%.1f FPS (p99=%.2f ms) 0.1%%low=%.1f FPS max=%.2f ms "
        "spikes(>=%.1fms)=%llu | sim=%.2fms wait=%.2fms rec=%.2fms pres=%.2fms | "
        "in->pres=%.2fms (p99=%.2fms) ev->pres=%.2fms (n=%llu)",
        static_cast<unsigned long long>(stats.sample_count),
        stats.avg_fps, stats.avg_frame_ms,
        stats.one_percent_low_fps, stats.p99_frame_ms,
        stats.point_one_percent_low_fps, stats.max_frame_ms,
        stats.spike_threshold_ms, static_cast<unsigned long long>(stats.spike_count),
        stats.avg_sim_ms, stats.avg_render_wait_ms, stats.avg_render_record_ms, stats.avg_present_ms,
        stats.avg_input_to_present_ms, stats.p99_input_to_present_ms,
        stats.avg_event_to_present_ms, static_cast<unsigned long long>(stats.event_sample_count));
    return std::string(buf);
}

std::filesystem::path make_default_perf_log_path(const std::filesystem::path& logs_dir) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#if defined(_WIN32)
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    std::ostringstream oss;
    oss << "perf_" << std::put_time(&tm_buf, "%Y%m%d_%H%M%S") << ".csv";
    return logs_dir / oss.str();
}

PerfLogger::~PerfLogger() {
    if (is_logging()) {
        stop_logging();
    }
}

void PerfLogger::set_spike_threshold_ms(float threshold_ms) {
    spike_threshold_ms_ = std::clamp(threshold_ms, 1.0f, 200.0f);
    rolling_spikes_ = 0;
    for (const auto& s : rolling_) {
        if (s.frame_ms >= spike_threshold_ms_) {
            ++rolling_spikes_;
        }
    }
    session_spikes_ = 0;
    for (const auto& s : session_samples_) {
        if (s.frame_ms >= spike_threshold_ms_) {
            ++session_spikes_;
        }
    }
}

bool PerfLogger::start_logging(const std::filesystem::path& csv_path,
                               const PerfSessionMetadata& meta,
                               std::string* error_out) {
    if (is_logging()) {
        stop_logging();
    }

    std::error_code ec;
    if (csv_path.has_parent_path()) {
        std::filesystem::create_directories(csv_path.parent_path(), ec);
        if (ec) {
            if (error_out) {
                *error_out = "Failed to create log directory: " + ec.message();
            }
            return false;
        }
    }

    file_.open(csv_path, std::ios::out | std::ios::trunc);
    if (!file_.is_open()) {
        if (error_out) {
            *error_out = "Failed to open performance log file: " + csv_path.string();
        }
        return false;
    }

    active_path_ = csv_path;
    session_samples_.clear();
    session_samples_.reserve(4096);
    session_spikes_ = 0;
    write_buf_.clear();
    write_buf_.reserve(16384);
    buffered_rows_ = 0;

    file_ << "# fzero-gx-pc performance log | build=" << sanitize_csv_meta(meta.build_sha)
          << " | gpu=" << sanitize_csv_meta(meta.gpu_name)
          << " | internal=" << meta.internal_width << "x" << meta.internal_height
          << " | swapchain=" << meta.swapchain_width << "x" << meta.swapchain_height
          << " | present=" << sanitize_csv_meta(meta.present_mode)
          << " | shader=" << sanitize_csv_meta(meta.shader_mode)
          << " | target_fps=" << meta.target_fps
          << " | spike_ms=" << spike_threshold_ms_ << "\n";
    file_ << "frame_idx,elapsed_s,game_frame,mode,submode,is_interp,"
             "frame_ms,fps_inst,sim_ms,input_poll_ms,render_wait_ms,render_record_ms,present_ms,"
             "input_to_present_ms,event_to_present_ms,is_spike,gx_draws,gx_verts,gx_efb_copies\n";
    file_.flush();
    return true;
}

PerfStats PerfLogger::stop_logging() {
    const PerfStats stats = session_stats();
    if (file_.is_open()) {
        flush_buffer();
        file_ << "# SUMMARY " << format_perf_summary(stats) << "\n";
        file_.flush();
        file_.close();
    }
    return stats;
}

void PerfLogger::record_frame(const PerfFrameSample& sample) {
    const bool is_spike = sample.frame_ms >= spike_threshold_ms_;

    if (rolling_.size() >= kRollingWindowSize) {
        if (rolling_.front().frame_ms >= spike_threshold_ms_ && rolling_spikes_ > 0) {
            --rolling_spikes_;
        }
        rolling_.pop_front();
    }
    rolling_.push_back(sample);
    if (is_spike) {
        ++rolling_spikes_;
    }

    if (!file_.is_open()) {
        return;
    }

    session_samples_.push_back(sample);
    if (is_spike) {
        ++session_spikes_;
    }

    char line[320];
    const float fps_inst = ms_to_fps(sample.frame_ms);
    const int n = std::snprintf(
        line, sizeof(line),
        "%llu,%.6f,%u,%d,%d,%d,%.3f,%.2f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%u,%u,%u\n",
        static_cast<unsigned long long>(sample.frame_index),
        sample.elapsed_seconds,
        sample.game_frame,
        static_cast<int>(sample.mode),
        static_cast<int>(sample.submode),
        sample.is_interpolated ? 1 : 0,
        sample.frame_ms,
        fps_inst,
        sample.sim_ms,
        sample.input_poll_ms,
        sample.render_wait_ms,
        sample.render_record_ms,
        sample.present_ms,
        sample.input_to_present_ms,
        sample.event_to_present_ms,
        is_spike ? 1 : 0,
        sample.gx_draws,
        sample.gx_verts,
        sample.gx_efb_copies);
    if (n > 0) {
        write_buf_.append(line, static_cast<size_t>(std::min<int>(n, static_cast<int>(sizeof(line) - 1))));
        ++buffered_rows_;
        if (buffered_rows_ >= kFlushIntervalFrames) {
            flush_buffer();
        }
    }
}

void PerfLogger::reset_rolling() {
    rolling_.clear();
    rolling_spikes_ = 0;
}

PerfStats PerfLogger::rolling_stats() const {
    std::vector<PerfFrameSample> copy(rolling_.begin(), rolling_.end());
    return compute_perf_stats(copy, spike_threshold_ms_);
}

PerfStats PerfLogger::session_stats() const {
    return compute_perf_stats(session_samples_, spike_threshold_ms_);
}

void PerfLogger::flush_buffer() {
    if (file_.is_open() && !write_buf_.empty()) {
        file_.write(write_buf_.data(), static_cast<std::streamsize>(write_buf_.size()));
        file_.flush();
        write_buf_.clear();
        buffered_rows_ = 0;
    }
}

} // namespace fzgx
