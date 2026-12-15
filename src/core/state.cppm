module;

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

export module ncm_smtc.core.state;

import ncm_smtc.core.types;

export namespace ncm_smtc {

/// Abstract SMTC output boundary implemented by WinRtSmtcController (and mocks in unit tests).
class ISmtcSink {
public:
    virtual ~ISmtcSink() = default;

    virtual auto set_enabled(bool enabled) -> void = 0;
    virtual auto set_playback_status(PlaybackStatus status) -> void = 0;
    virtual auto set_metadata(const TrackMetadata& metadata) -> void = 0;
    virtual auto set_timeline(std::int64_t position_ms, std::int64_t duration_ms) -> void = 0;
    virtual auto set_playback_rate(double rate) -> void = 0;
    virtual auto set_shuffle(bool enabled) -> void = 0;
    virtual auto set_repeat(RepeatMode mode) -> void = 0;
};

/// Result of translating a NetEase `playingMode` string into SMTC shuffle/repeat properties.
struct PlayModeMapping {
    bool shuffle = false;
    RepeatMode repeat = RepeatMode::List;
};

namespace detail {

constexpr std::array<std::pair<std::string_view, PlayModeMapping>, 9> kPlayModeTable{{
    {"playRandom", {.shuffle = true, .repeat = RepeatMode::List}},
    {"playAi", {.shuffle = true, .repeat = RepeatMode::List}},
    {"playHeart", {.shuffle = true, .repeat = RepeatMode::List}},
    {"playOneCycle", {.shuffle = false, .repeat = RepeatMode::Track}},
    {"playOne", {.shuffle = false, .repeat = RepeatMode::Track}},
    {"singleLoop", {.shuffle = false, .repeat = RepeatMode::Track}},
    {"playOrder", {.shuffle = false, .repeat = RepeatMode::None}},
    {"playCycle", {.shuffle = false, .repeat = RepeatMode::List}},
    {"playLoop", {.shuffle = false, .repeat = RepeatMode::List}},
}};

// NOTE: NetEase uses inverted enum values between Redux and native audio events:
//   Redux `playing.playingState`:  1 = Paused, 2 = Playing
//   Native `audioplayer.onPlayState`: 1 = Playing, 2 = Paused, 3 = idle/stopped
constexpr std::array<std::pair<int, PlaybackStatus>, 2> kReduxStateTable{{
    {1, PlaybackStatus::Paused},
    {2, PlaybackStatus::Playing},
}};

// NOTE: Native state 3 is intentionally mapped to Paused so Windows SMTC and external
// lyric apps do not dismiss the session when NetEase releases WASAPI after a pause.
constexpr std::array<std::pair<int, PlaybackStatus>, 3> kNativeStateTable{{
    {1, PlaybackStatus::Playing},
    {2, PlaybackStatus::Paused},
    {3, PlaybackStatus::Paused},
}};

template <typename Key, typename Value, std::size_t N>
constexpr auto lookup(const std::array<std::pair<Key, Value>, N>& table, Key key) noexcept
    -> std::optional<Value> {
    const auto it = std::ranges::find(table, key, &std::pair<Key, Value>::first);
    return it != table.end() ? std::optional<Value>{it->second} : std::nullopt;
}

} // namespace detail

/// Maps a NetEase `playingMode` identifier to SMTC shuffle/repeat flags (defaults to list loop).
/// e.g. "playRandom" -> {shuffle=true, repeat=List}, "playOne" -> {shuffle=false, repeat=Track}
/// @param mode NetEase Redux `playing.playingMode` string.
constexpr auto map_ncm_play_mode(std::string_view mode) noexcept -> PlayModeMapping {
    return detail::lookup(detail::kPlayModeTable, mode)
        .value_or(PlayModeMapping{.shuffle = false, .repeat = RepeatMode::List});
}

/// Maps NetEase Redux `playing.playingState` to PlaybackStatus.
/// e.g. 1 -> Paused, 2 -> Playing, 99 -> std::nullopt
/// @param state Integer value of `playing.playingState`.
[[nodiscard]] constexpr auto map_redux_playing_state(int state) noexcept
    -> std::optional<PlaybackStatus> {
    return detail::lookup(detail::kReduxStateTable, state);
}

/// Maps native `audioplayer.onPlayState` arg[2] to PlaybackStatus.
/// e.g. 1 -> Playing, 2 -> Paused, 3 -> Paused, 0 -> std::nullopt
/// @param state Integer value of native `onPlayState` arg[2].
[[nodiscard]] constexpr auto map_native_play_state(int state) noexcept
    -> std::optional<PlaybackStatus> {
    return detail::lookup(detail::kNativeStateTable, state);
}

/// Tuning knobs governing SMTC timeline throttling, drift correction, and latency compensation.
struct TimelinePolicy {
    std::int64_t drift_threshold_ms = 120;
    std::int64_t periodic_resync_ms = 5000;
    std::int64_t post_seek_stale_window_ms = 350;
    std::int64_t post_seek_stale_distance_ms = 1000;
    /// Signed offset (ms) added when emitting SMTC position (negative delays SMTC to match
    /// speakers).
    std::int64_t timeline_offset_ms = 0;
};

/// Reconciles asynchronous NetEase Redux snapshots and 33Hz native audio events into minimal,
/// lyric-accurate SMTC updates.
///
/// Internal tracking stays in NetEase's native timeline coordinates so drift detection remains
/// unbiased; `policy_.timeline_offset_ms` is applied only when publishing to `ISmtcSink` and
/// inverted when translating an SMTC user seek back to NetEase.
class PlayerStateMachine {
public:
    /// @param sink Target SMTC backend receiving deduplicated state updates.
    /// @param policy Timeline drift, stale-frame, and offset policy.
    explicit PlayerStateMachine(ISmtcSink& sink, TimelinePolicy policy = {})
        : sink_(sink), policy_(policy) {}

    /// Applies a Redux track/state snapshot and returns true if the active track identity changed.
    /// @param metadata Track display fields from Redux.
    /// @param redux_playing_state Optional Redux `playingState` (1=Paused, 2=Playing).
    /// @param playing_mode Optional Redux `playingMode` string.
    /// @param playing_speed Optional playback speed multiplier (> 0).
    /// @param now_ms Monotonic timestamp in milliseconds.
    /// @param play_id Optional NetEase playback session ID from Redux `playing.playId`.
    auto on_track_snapshot(const TrackMetadata& metadata, std::optional<int> redux_playing_state,
                           std::optional<std::string_view> playing_mode,
                           std::optional<double> playing_speed, std::int64_t now_ms,
                           std::string_view play_id = {}) -> bool {
        if (!play_id.empty()) {
            play_id_ = std::string(play_id);
        }

        const bool track_changed =
            metadata.track_id != metadata_.track_id || metadata.title != metadata_.title;
        const bool display_changed = !metadata.same_display_fields(metadata_);

        if (track_changed) {
            duration_ms_ = metadata.duration_ms > 0 ? metadata.duration_ms : 0;
        } else if (metadata.duration_ms > 0 && duration_ms_ <= 0) {
            duration_ms_ = metadata.duration_ms;
        }

        if (display_changed) {
            metadata_ = metadata;
            if (duration_ms_ > 0) {
                metadata_.duration_ms = duration_ms_;
            }
            if (track_changed) {
                timeline_pushed_ = false;
                last_position_ms_ = 0;
                pending_anchor_sync_ = true;
                seek_filter_active_ = false;
            }
            const bool should_enable = !metadata_.title.empty();
            if (should_enable != enabled_) {
                enabled_ = should_enable;
                sink_.set_enabled(enabled_);
            }
            if (enabled_) {
                // NOTE: Update SMTC timeline (EndTime / Position) BEFORE set_metadata() so
                // consumers reacting to MediaPropertiesChanged immediately see the new track's
                // duration instead of the previous track's EndTime.
                if (track_changed || duration_ms_ > 0) {
                    push_timeline(last_position_ms_, now_ms);
                }
                sink_.set_metadata(metadata_);
            }
        }

        if (playing_mode) {
            const auto mapped = map_ncm_play_mode(*playing_mode);
            if (!shuffle_.has_value() || *shuffle_ != mapped.shuffle) {
                shuffle_ = mapped.shuffle;
                sink_.set_shuffle(mapped.shuffle);
            }
            if (!repeat_.has_value() || *repeat_ != mapped.repeat) {
                repeat_ = mapped.repeat;
                sink_.set_repeat(mapped.repeat);
            }
        }

        if (playing_speed && *playing_speed > 0.0) {
            if (!rate_.has_value() || std::abs(*rate_ - *playing_speed) > 1e-4) {
                rate_ = *playing_speed;
                sink_.set_playback_rate(*rate_);
                if (enabled_ && duration_ms_ > 0) {
                    push_timeline(last_position_ms_, now_ms);
                }
            }
        }

        if (redux_playing_state) {
            if (const auto status = map_redux_playing_state(*redux_playing_state)) {
                apply_status(*status, now_ms);
            }
        }

        return track_changed;
    }

    /// Updates exact decoded track duration when `audioplayer.onLoad` fires.
    /// @param play_id Native playback session ID.
    /// @param duration_sec Decoded track duration in seconds.
    /// @param now_ms Monotonic timestamp in milliseconds.
    auto on_audio_load(std::string_view play_id, double duration_sec, std::int64_t now_ms) -> void {
        if (!play_id.empty()) {
            play_id_ = std::string(play_id);
        }
        const auto ms = to_ms(duration_sec);
        if (ms > 0) {
            duration_ms_ = ms;
            metadata_.duration_ms = ms;
        }
        pending_anchor_sync_ = true;
        if (enabled_ && duration_ms_ > 0) {
            push_timeline(last_position_ms_, now_ms);
        }
    }

    /// Handles native `audioplayer.onPlayState` transitions and snaps paused resting position
    /// once NetEase finishes its ~600ms audio fade-out.
    /// @param play_id Native playback session ID.
    /// @param native_state Native play state enum (1=Playing, 2=Paused, 3=idle).
    /// @param now_ms Monotonic timestamp in milliseconds.
    auto on_native_play_state(std::string_view play_id, int native_state, std::int64_t now_ms)
        -> void {
        if (!play_id.empty()) {
            play_id_ = std::string(play_id);
        }
        if (const auto status = map_native_play_state(native_state)) {
            const bool unchanged = (*status == status_);
            apply_status(*status, now_ms);
            if (unchanged && *status == PlaybackStatus::Paused && enabled_ && duration_ms_ > 0 &&
                apply_offset(last_position_ms_) != last_pushed_smtc_pos_ms_) {
                push_timeline(last_position_ms_, now_ms);
            }
        }
    }

    /// Processes ~33Hz `audioplayer.onPlayProgress` ticks with three stages:
    /// 1. Drops stale in-flight frames arriving right after a seek so the bar does not bounce.
    /// 2. Re-anchors SMTC on the first tick where audio genuinely advances after
    /// seek/resume/buffer.
    /// 3. Throttles steady playback to push only when drift >= `drift_threshold_ms` or after
    ///    `periodic_resync_ms`.
    /// @param play_id Native playback session ID.
    /// @param position_sec Current playback position in seconds.
    /// @param buffered_ratio Download buffer progress in [0, 1] (unused for timeline).
    /// @param now_ms Monotonic timestamp in milliseconds.
    auto on_play_progress(std::string_view play_id, double position_sec, double /*buffered_ratio*/,
                          std::int64_t now_ms) -> void {
        if (!play_id.empty()) {
            play_id_ = std::string(play_id);
        }

        const auto raw_ms = to_ms(position_sec);
        const auto pos_ms =
            std::clamp<std::int64_t>(raw_ms, 0, duration_ms_ > 0 ? duration_ms_ : raw_ms);

        if (seek_filter_active_) {
            if (now_ms - seek_clock_ms_ <= policy_.post_seek_stale_window_ms) {
                if (std::abs(pos_ms - seek_target_ms_) >= policy_.post_seek_stale_distance_ms) {
                    return;
                }
            } else {
                seek_filter_active_ = false;
            }
        }

        const std::int64_t prev_pos_ms = last_position_ms_;
        const bool pos_advanced = pos_ms > prev_pos_ms;
        last_position_ms_ = pos_ms;

        if (!enabled_ || duration_ms_ <= 0) {
            return;
        }

        if (!timeline_pushed_) {
            push_timeline(pos_ms, now_ms);
            return;
        }

        const auto desired_smtc_ms = apply_offset(pos_ms);

        // NetEase keeps emitting progress frames while paused as download buffer grows
        // (and during its ~600ms fade-out). Avoid spamming SMTC while paused.
        if (status_ != PlaybackStatus::Playing) {
            if (std::abs(desired_smtc_ms - last_pushed_smtc_pos_ms_) >=
                policy_.drift_threshold_ms) {
                push_timeline(pos_ms, now_ms);
            }
            return;
        }

        if (pending_anchor_sync_ && pos_advanced) {
            pending_anchor_sync_ = false;
            seek_filter_active_ = false;
            push_timeline(pos_ms, now_ms);
            return;
        }

        // Compare SMTC's actual interpolated position against `desired_smtc_ms` (both in
        // offset-adjusted coordinates) so clamping at 0ms during track start never hides drift.
        const double rate = rate_.value_or(1.0);
        const std::int64_t elapsed_ms = std::max<std::int64_t>(0, now_ms - last_push_clock_ms_);
        const std::int64_t predicted_smtc_ms =
            last_pushed_smtc_pos_ms_ + static_cast<std::int64_t>(std::llround(elapsed_ms * rate));
        const std::int64_t drift_ms = std::abs(desired_smtc_ms - predicted_smtc_ms);

        if (drift_ms >= policy_.drift_threshold_ms || elapsed_ms >= policy_.periodic_resync_ms) {
            push_timeline(pos_ms, now_ms);
        }
    }

    /// Handles a client-side `audioplayer.onSeek` event and arms post-seek re-anchoring.
    /// @param play_id Native playback session ID.
    /// @param target_sec Seek destination reported by NetEase in seconds.
    /// @param now_ms Monotonic timestamp in milliseconds.
    auto on_seek(std::string_view play_id, double target_sec, std::int64_t now_ms) -> void {
        if (!play_id.empty()) {
            play_id_ = std::string(play_id);
        }
        const auto pos_ms = std::max<std::int64_t>(0, to_ms(target_sec));
        begin_seek_sync(pos_ms, now_ms);
    }

    /// Optimistically applies an inbound SMTC seek request and returns the corresponding native
    /// NetEase seek target (with `timeline_offset_ms` inverted).
    /// e.g. with offset=-300ms: requested_smtc_ms=60000 -> native target 60300ms, SMTC shows
    /// 60000ms
    /// @param requested_smtc_ms Target position requested by the user in SMTC coordinates.
    /// @param now_ms Monotonic timestamp in milliseconds.
    auto on_user_seek_requested(std::int64_t requested_smtc_ms, std::int64_t now_ms)
        -> std::int64_t {
        const auto native_target = requested_smtc_ms - policy_.timeline_offset_ms;
        const auto clamped = std::clamp<std::int64_t>(
            native_target, 0,
            duration_ms_ > 0 ? duration_ms_ : std::max<std::int64_t>(0, native_target));
        begin_seek_sync(clamped, now_ms);
        return clamped;
    }

    /// Tracks `audioplayer.onBuffering` and re-anchors timeline once buffering finishes.
    /// @param play_id Native playback session ID.
    /// @param is_buffering True when audio playback paused for buffering.
    /// @param now_ms Monotonic timestamp in milliseconds.
    auto on_buffering(std::string_view play_id, bool is_buffering, std::int64_t now_ms) -> void {
        if (!play_id.empty()) {
            play_id_ = std::string(play_id);
        }
        const bool finished_buffering = buffering_ && !is_buffering;
        buffering_ = is_buffering;
        if (finished_buffering && enabled_ && duration_ms_ > 0) {
            pending_anchor_sync_ = true;
            push_timeline(last_position_ms_, now_ms);
        }
    }

    /// Clears all session state and disables the SMTC card when the CDP connection drops.
    auto on_disconnected() -> void {
        if (enabled_) {
            sink_.set_playback_status(PlaybackStatus::Closed);
            sink_.set_enabled(false);
        }
        enabled_ = false;
        status_ = PlaybackStatus::Closed;
        metadata_ = {};
        play_id_.clear();
        duration_ms_ = 0;
        last_position_ms_ = 0;
        timeline_pushed_ = false;
        pending_anchor_sync_ = false;
        seek_filter_active_ = false;
        buffering_ = false;
        shuffle_.reset();
        repeat_.reset();
        rate_.reset();
    }

    auto current_play_id() const noexcept -> const std::string& {
        return play_id_;
    }

    auto status() const noexcept -> PlaybackStatus {
        return status_;
    }

    auto position_ms() const noexcept -> std::int64_t {
        return last_position_ms_;
    }

    auto duration_ms() const noexcept -> std::int64_t {
        return duration_ms_;
    }

private:
    /// Converts floating-point seconds to clamped non-negative milliseconds.
    /// e.g. 60.496 -> 60496, -1.0 -> 0
    static auto to_ms(double seconds) noexcept -> std::int64_t {
        if (!std::isfinite(seconds) || seconds <= 0.0) {
            return 0;
        }
        return static_cast<std::int64_t>(std::llround(seconds * 1000.0));
    }

    auto begin_seek_sync(std::int64_t pos_ms, std::int64_t now_ms) -> void {
        last_position_ms_ = pos_ms;
        seek_target_ms_ = pos_ms;
        seek_clock_ms_ = now_ms;
        seek_filter_active_ = true;
        pending_anchor_sync_ = true;
        if (enabled_ && duration_ms_ > 0) {
            push_timeline(pos_ms, now_ms);
        }
    }

    auto apply_status(PlaybackStatus next, std::int64_t now_ms) -> void {
        if (next == status_) {
            return;
        }
        status_ = next;
        if (status_ == PlaybackStatus::Playing) {
            pending_anchor_sync_ = true;
        }
        sink_.set_playback_status(status_);
        if (enabled_ && duration_ms_ > 0) {
            push_timeline(last_position_ms_, now_ms);
        }
    }

    /// Shifts a native NetEase position by `timeline_offset_ms`, clamped to `[0, duration_ms_]`.
    /// e.g. with offset=-500ms: raw 200ms -> 0ms, raw 60500ms -> 60000ms
    auto apply_offset(std::int64_t raw_pos_ms) const noexcept -> std::int64_t {
        const auto shifted = raw_pos_ms + policy_.timeline_offset_ms;
        const auto upper = duration_ms_ > 0 ? duration_ms_ : std::max<std::int64_t>(0, shifted);
        return std::clamp<std::int64_t>(shifted, 0, upper);
    }

    /// Emits offset-compensated timeline position to SMTC and records the emitted value for drift.
    auto push_timeline(std::int64_t pos_ms, std::int64_t now_ms) -> void {
        const auto adjusted = apply_offset(pos_ms);
        sink_.set_timeline(adjusted, duration_ms_);
        timeline_pushed_ = true;
        last_pushed_smtc_pos_ms_ = adjusted;
        last_push_clock_ms_ = now_ms;
    }

    ISmtcSink& sink_;
    TimelinePolicy policy_;

    bool enabled_ = false;
    PlaybackStatus status_ = PlaybackStatus::Closed;
    TrackMetadata metadata_;
    std::string play_id_;
    std::int64_t duration_ms_ = 0;
    std::int64_t last_position_ms_ = 0;

    bool timeline_pushed_ = false;
    std::int64_t last_pushed_smtc_pos_ms_ = 0;
    std::int64_t last_push_clock_ms_ = 0;
    bool pending_anchor_sync_ = false;
    bool seek_filter_active_ = false;
    std::int64_t seek_target_ms_ = 0;
    std::int64_t seek_clock_ms_ = 0;
    bool buffering_ = false;

    std::optional<bool> shuffle_;
    std::optional<RepeatMode> repeat_;
    std::optional<double> rate_;
};

} // namespace ncm_smtc
