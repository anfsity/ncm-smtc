#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <boost/ut.hpp>

import ncm_smtc.core.state;
import ncm_smtc.core.types;

namespace {

using namespace ncm_smtc;

struct MockSmtcSink final : ISmtcSink {
    bool enabled = false;
    int enabled_calls = 0;

    PlaybackStatus status = PlaybackStatus::Closed;
    std::vector<PlaybackStatus> status_history;

    TrackMetadata metadata;
    int metadata_calls = 0;

    struct TimelinePush {
        std::int64_t pos_ms = 0;
        std::int64_t dur_ms = 0;
    };
    std::vector<TimelinePush> timeline_pushes;
    std::vector<std::string> call_order;

    double rate = 1.0;
    int rate_calls = 0;

    bool shuffle = false;
    int shuffle_calls = 0;

    RepeatMode repeat = RepeatMode::None;
    int repeat_calls = 0;

    auto set_enabled(bool value) -> void override {
        enabled = value;
        ++enabled_calls;
    }

    auto set_playback_status(PlaybackStatus next) -> void override {
        status = next;
        status_history.push_back(next);
    }

    auto set_metadata(const TrackMetadata& next) -> void override {
        metadata = next;
        ++metadata_calls;
        call_order.push_back("metadata:" + next.title);
    }

    auto set_timeline(std::int64_t pos_ms, std::int64_t dur_ms) -> void override {
        timeline_pushes.push_back({.pos_ms = pos_ms, .dur_ms = dur_ms});
        call_order.push_back("timeline:" + std::to_string(pos_ms) + "/" + std::to_string(dur_ms));
    }

    auto set_playback_rate(double next) -> void override {
        rate = next;
        ++rate_calls;
    }

    auto set_shuffle(bool value) -> void override {
        shuffle = value;
        ++shuffle_calls;
    }

    auto set_repeat(RepeatMode mode) -> void override {
        repeat = mode;
        ++repeat_calls;
    }
};

} // namespace

auto register_state_tests() -> void {
    using namespace boost::ut;
    using namespace ncm_smtc;

    suite<"state"> _ = [] {
        "maps inverted Redux and Native play states without closing on pause"_test = [] {
            expect(map_redux_playing_state(1) == std::optional{PlaybackStatus::Paused});
            expect(map_redux_playing_state(2) == std::optional{PlaybackStatus::Playing});
            expect(!map_redux_playing_state(99).has_value());

            expect(map_native_play_state(1) == std::optional{PlaybackStatus::Playing});
            expect(map_native_play_state(2) == std::optional{PlaybackStatus::Paused});
            expect(map_native_play_state(3) == std::optional{PlaybackStatus::Paused});
            expect(!map_native_play_state(0).has_value());
        };

        "maps NetEase playingMode strings to shuffle and repeat"_test = [] {
            const auto rnd = map_ncm_play_mode("playRandom");
            expect(rnd.shuffle);
            expect(rnd.repeat == RepeatMode::List);

            const auto one = map_ncm_play_mode("playOneCycle");
            expect(!one.shuffle);
            expect(one.repeat == RepeatMode::Track);

            const auto one_legacy = map_ncm_play_mode("playOne");
            expect(!one_legacy.shuffle);
            expect(one_legacy.repeat == RepeatMode::Track);

            const auto order = map_ncm_play_mode("playOrder");
            expect(!order.shuffle);
            expect(order.repeat == RepeatMode::None);

            const auto cycle = map_ncm_play_mode("playCycle");
            expect(!cycle.shuffle);
            expect(cycle.repeat == RepeatMode::List);

            const auto loop = map_ncm_play_mode("playLoop");
            expect(!loop.shuffle);
            expect(loop.repeat == RepeatMode::List);
        };

        "throttles 33Hz progress ticks and resyncs on drift or periodic interval"_test = [] {
            MockSmtcSink sink;
            PlayerStateMachine sm(sink, {.drift_threshold_ms = 120, .periodic_resync_ms = 5000});

            TrackMetadata track{
                .track_id = "1001",
                .title = "前前前世",
                .artists = {"そらる", "まふまふ"},
                .album_title = "After the Rain",
                .album_artist = "",
                .cover_url = "https://example.com/a.jpg",
                .duration_ms = 194000,
            };

            expect(sm.on_track_snapshot(track, 2, "playRandom", 1.0, 1000, "pid-init"));
            expect(sm.current_play_id() == std::string{"pid-init"});
            expect(sink.enabled);
            expect(sink.status == PlaybackStatus::Playing);
            expect(sink.metadata_calls == 1_i);
            expect(sink.shuffle);
            expect(sink.repeat == RepeatMode::List);

            // Re-emitting same track with only state/duration jitter must not report track change.
            track.duration_ms = 194005;
            expect(!sm.on_track_snapshot(track, 2, "playRandom", 1.0, 1020));
            expect(sink.metadata_calls == 1_i);

            // First advancing tick re-anchors playback start.
            sm.on_play_progress("pid-1", 0.03, 0.5, 1030);
            const std::size_t anchored_pushes = sink.timeline_pushes.size();

            // Simulate 33Hz steady playback over ~3 seconds -> zero extra pushes.
            for (int tick = 1; tick <= 100; ++tick) {
                const std::int64_t dt = tick * 30;
                sm.on_play_progress("pid-1", 0.03 + static_cast<double>(dt) / 1000.0, 0.5,
                                    1030 + dt);
            }
            expect(eq(sink.timeline_pushes.size(), anchored_pushes));

            // Drift jump of 200ms (>= 120ms) -> immediate resync.
            sm.on_play_progress("pid-1", 3.25, 0.6, 4050);
            expect(eq(sink.timeline_pushes.size(), anchored_pushes + 1));
            expect(sink.timeline_pushes.back().pos_ms == 3250_l);

            // Periodic resync after >= 5s of steady playback.
            sm.on_play_progress("pid-1", 8.25, 0.8, 9050);
            expect(eq(sink.timeline_pushes.size(), anchored_pushes + 2));
            expect(sink.timeline_pushes.back().pos_ms == 8250_l);
        };

        "re-anchors after seek decode delay and drops stale pre-seek progress frames"_test = [] {
            MockSmtcSink sink;
            PlayerStateMachine sm(sink);

            TrackMetadata track;
            track.track_id = "1";
            track.title = "Song";
            track.duration_ms = 194000;
            sm.on_track_snapshot(track, 2, std::nullopt, 1.0, 1000);
            sm.on_play_progress("pid-1", 10.0, 0.3, 11000);

            // User drags in NetEase to 60.0s.
            sm.on_seek("pid-1", 60.0, 12000);
            const std::size_t after_seek = sink.timeline_pushes.size();
            expect(sink.timeline_pushes.back().pos_ms == 60000_l);

            // Stale in-flight frame from 10.03s within 350ms window must be ignored (no bounce).
            sm.on_play_progress("pid-1", 10.03, 0.3, 12030);
            expect(eq(sink.timeline_pushes.size(), after_seek));
            expect(sm.position_ms() == 60000_l);

            // Audio stalls 300ms decoding at 60.0s, then genuinely advances to 60.03s at t=12330ms:
            // anchor sync must fire immediately to eliminate the 300ms lyric lead.
            sm.on_play_progress("pid-1", 60.0, 0.4, 12300);
            sm.on_play_progress("pid-1", 60.03, 0.4, 12330);
            expect(sink.timeline_pushes.back().pos_ms == 60030_l);
        };

        "ignores paused buffer-growth ticks and handles pause fade-out cleanly"_test = [] {
            MockSmtcSink sink;
            PlayerStateMachine sm(sink);

            TrackMetadata track;
            track.track_id = "1";
            track.title = "Song";
            track.duration_ms = 180000;
            sm.on_track_snapshot(track, 2, std::nullopt, 1.0, 1000);
            sm.on_play_progress("pid-1", 10.0, 0.2, 11000);
            sm.on_native_play_state("pid-1", 2, 11050); // Native 2 == Paused
            expect(sink.status == PlaybackStatus::Paused);
            expect(sink.enabled);

            const std::size_t pushes_at_pause = sink.timeline_pushes.size();

            // NetEase keeps firing onPlayProgress while paused as download buffer grows.
            sm.on_play_progress("pid-1", 10.0, 0.4, 12000);
            sm.on_play_progress("pid-1", 10.0, 0.8, 13000);
            sm.on_play_progress("pid-1", 10.0, 1.0, 14000);
            expect(eq(sink.timeline_pushes.size(), pushes_at_pause));

            // Native state 3 while paused must keep SMTC Paused (not Stopped/Closed).
            sm.on_native_play_state("pid-1", 3, 14500);
            expect(sink.status == PlaybackStatus::Paused);
            expect(sink.enabled);

            // Optimistic SMTC seek while paused pushes updated timeline immediately.
            sm.on_user_seek_requested(60000, 15000);
            expect(eq(sink.timeline_pushes.size(), pushes_at_pause + 1));
            expect(sink.timeline_pushes.back().pos_ms == 60000_l);
        };

        "applies timeline_offset_ms on publish, corrects track-start clamp drift, and inverts on seek"_test =
            [] {
                MockSmtcSink sink;
                PlayerStateMachine sm(sink,
                                      {.drift_threshold_ms = 120, .timeline_offset_ms = -500});

                TrackMetadata track;
                track.track_id = "1";
                track.title = "Song";
                track.duration_ms = 180000;
                sm.on_track_snapshot(track, 2, std::nullopt, 1.0, 1000);

                // First advancing tick at 30ms clamps SMTC to 0ms.
                sm.on_play_progress("pid-1", 0.03, 0.5, 1030);
                expect(sink.timeline_pushes.back().pos_ms == 0_l);
                const std::size_t pushes_at_start = sink.timeline_pushes.size();

                // By t=1600ms (pos=600ms), SMTC would have interpolated to ~570ms if uncorrected,
                // whereas desired SMTC position is 100ms -> drift detection MUST resync to 100ms.
                sm.on_play_progress("pid-1", 0.60, 0.5, 1600);
                expect(sink.timeline_pushes.size() > pushes_at_start);
                expect(sink.timeline_pushes.back().pos_ms == 100_l);

                // Normal playback at 60.500s publishes 60.000s to match speaker output.
                sm.on_seek("pid-1", 60.50, 2000);
                expect(sink.timeline_pushes.back().pos_ms == 60000_l);

                // SMTC user seek to 40.000s converts back to 40.500s for NetEase native seek.
                const auto native_ms = sm.on_user_seek_requested(40000, 3000);
                expect(native_ms == 40500_l);
                expect(sink.timeline_pushes.back().pos_ms == 40000_l);
            };

        "pushes timeline when buffering ends and resets cleanly on disconnect"_test = [] {
            MockSmtcSink sink;
            PlayerStateMachine sm(sink);

            TrackMetadata track;
            track.track_id = "1";
            track.title = "Song";
            track.duration_ms = 120000;
            sm.on_track_snapshot(track, 2, std::nullopt, 1.0, 1000);
            sm.on_buffering("pid-1", true, 2000);
            const std::size_t before = sink.timeline_pushes.size();
            sm.on_buffering("pid-1", false, 3500);
            expect(eq(sink.timeline_pushes.size(), before + 1));

            sm.on_disconnected();
            expect(!sink.enabled);
            expect(sink.status == PlaybackStatus::Closed);
            expect(sm.current_play_id().empty());
            expect(sm.duration_ms() == 0_l);
        };

        "updates timeline duration before publishing metadata on track change"_test = [] {
            MockSmtcSink sink;
            PlayerStateMachine sm(sink);

            TrackMetadata track_a;
            track_a.track_id = "1";
            track_a.title = "TrackA";
            track_a.duration_ms = 235200;
            expect(sm.on_track_snapshot(track_a, 2, std::nullopt, 1.0, 1000));
            sm.on_play_progress("pid-a", 45.0, 0.5, 46000);

            sink.call_order.clear();

            TrackMetadata track_b;
            track_b.track_id = "2";
            track_b.title = "TrackB";
            track_b.duration_ms = 200800;
            expect(sm.on_track_snapshot(track_b, 2, std::nullopt, 1.0, 47000));

            expect(sink.call_order.size() >= 2_u);
            expect(sink.call_order[0] == std::string{"timeline:0/200800"});
            expect(sink.call_order[1] == std::string{"metadata:TrackB"});

            // Track change with unknown duration (0) must clear stale previous EndTime before
            // metadata fires, then update once audioplayer.onLoad reports decoded duration.
            sink.call_order.clear();
            TrackMetadata track_c;
            track_c.track_id = "3";
            track_c.title = "TrackC";
            track_c.duration_ms = 0;
            expect(sm.on_track_snapshot(track_c, 2, std::nullopt, 1.0, 48000));
            expect(sink.call_order.size() >= 2_u);
            expect(sink.call_order[0] == std::string{"timeline:0/0"});
            expect(sink.call_order[1] == std::string{"metadata:TrackC"});
            expect(sm.duration_ms() == 0_l);

            sm.on_audio_load("pid-c", 185.5, 48200);
            expect(sm.duration_ms() == 185500_l);
            expect(sink.timeline_pushes.back().dur_ms == 185500_l);
        };
    };
}
