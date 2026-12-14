module;

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Playback.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

export module ncm_smtc.smtc.winrt;

import ncm_smtc.core.log;
import ncm_smtc.core.state;
import ncm_smtc.core.types;

namespace ncm_smtc::smtc::detail {

using winrt::Windows::Foundation::TimeSpan;
using winrt::Windows::Media::MediaPlaybackAutoRepeatMode;
using winrt::Windows::Media::MediaPlaybackStatus;
using winrt::Windows::Media::SystemMediaTransportControlsButton;

constexpr std::array<std::pair<PlaybackStatus, MediaPlaybackStatus>, 5> kStatusMap{{
    {PlaybackStatus::Closed, MediaPlaybackStatus::Closed},
    {PlaybackStatus::Changing, MediaPlaybackStatus::Changing},
    {PlaybackStatus::Stopped, MediaPlaybackStatus::Stopped},
    {PlaybackStatus::Playing, MediaPlaybackStatus::Playing},
    {PlaybackStatus::Paused, MediaPlaybackStatus::Paused},
}};

constexpr std::array<std::pair<RepeatMode, MediaPlaybackAutoRepeatMode>, 3> kRepeatMap{{
    {RepeatMode::None, MediaPlaybackAutoRepeatMode::None},
    {RepeatMode::Track, MediaPlaybackAutoRepeatMode::Track},
    {RepeatMode::List, MediaPlaybackAutoRepeatMode::List},
}};

constexpr std::array<std::pair<SystemMediaTransportControlsButton, SmtcCommandKind>, 4> kButtonMap{{
    {SystemMediaTransportControlsButton::Play, SmtcCommandKind::Play},
    {SystemMediaTransportControlsButton::Pause, SmtcCommandKind::Pause},
    {SystemMediaTransportControlsButton::Next, SmtcCommandKind::Next},
    {SystemMediaTransportControlsButton::Previous, SmtcCommandKind::Previous},
}};

/// Translates internal `PlaybackStatus` to WinRT `MediaPlaybackStatus`.
constexpr auto to_winrt_status(PlaybackStatus status) noexcept -> MediaPlaybackStatus {
    const auto it = std::ranges::find(kStatusMap, status,
                                      &std::pair<PlaybackStatus, MediaPlaybackStatus>::first);
    return it != kStatusMap.end() ? it->second : MediaPlaybackStatus::Closed;
}

/// Translates internal `RepeatMode` to WinRT `MediaPlaybackAutoRepeatMode`.
constexpr auto to_winrt_repeat(RepeatMode mode) noexcept -> MediaPlaybackAutoRepeatMode {
    const auto it = std::ranges::find(kRepeatMap, mode,
                                      &std::pair<RepeatMode, MediaPlaybackAutoRepeatMode>::first);
    return it != kRepeatMap.end() ? it->second : MediaPlaybackAutoRepeatMode::None;
}

/// Translates WinRT `MediaPlaybackAutoRepeatMode` back to internal `RepeatMode`.
constexpr auto from_winrt_repeat(MediaPlaybackAutoRepeatMode mode) noexcept -> RepeatMode {
    const auto it = std::ranges::find(kRepeatMap, mode,
                                      &std::pair<RepeatMode, MediaPlaybackAutoRepeatMode>::second);
    return it != kRepeatMap.end() ? it->first : RepeatMode::None;
}

/// Maps a WinRT SMTC hardware/flyout button enum to `SmtcCommandKind`.
constexpr auto map_button(SystemMediaTransportControlsButton button) noexcept
    -> std::optional<SmtcCommandKind> {
    const auto it = std::ranges::find(
        kButtonMap, button, &std::pair<SystemMediaTransportControlsButton, SmtcCommandKind>::first);
    return it != kButtonMap.end() ? std::optional{it->second} : std::nullopt;
}

/// Converts milliseconds to WinRT 100-nanosecond `TimeSpan` (clamping negatives to zero).
/// e.g. 1500 -> 15'000'000 ticks (1.5s)
inline auto ms_to_timespan(std::int64_t ms) noexcept -> TimeSpan {
    return std::chrono::duration_cast<TimeSpan>(std::chrono::milliseconds(ms < 0 ? 0 : ms));
}

/// Converts WinRT 100-nanosecond `TimeSpan` to integer milliseconds.
/// e.g. 60'500'000 ticks -> 6050ms
inline auto timespan_to_ms(TimeSpan ts) noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(ts).count();
}

} // namespace ncm_smtc::smtc::detail

export namespace ncm_smtc::smtc {

/// C++/WinRT SMTC controller backed by a headless `MediaPlayer` with its `CommandManager`
/// disabled so all metadata, timeline, and control events are driven manually.
///
/// NOTE: Requires COM MTA (`winrt::init_apartment(multi_threaded)`) prior to construction.
/// Event callbacks fire on WinRT thread-pool threads.
class WinRtSmtcController final : public ISmtcSink {
public:
    using CommandHandler = std::function<void(const SmtcCommand&)>;

    WinRtSmtcController() {
        player_.CommandManager().IsEnabled(false);
        smtc_ = player_.SystemMediaTransportControls();

        smtc_.IsEnabled(false);
        smtc_.IsPlayEnabled(true);
        smtc_.IsPauseEnabled(true);
        smtc_.IsNextEnabled(true);
        smtc_.IsPreviousEnabled(true);
        smtc_.IsStopEnabled(false);
        smtc_.IsFastForwardEnabled(false);
        smtc_.IsRewindEnabled(false);
        smtc_.PlaybackStatus(winrt::Windows::Media::MediaPlaybackStatus::Closed);

        using winrt::Windows::Media::AutoRepeatModeChangeRequestedEventArgs;
        using winrt::Windows::Media::PlaybackPositionChangeRequestedEventArgs;
        using winrt::Windows::Media::PlaybackRateChangeRequestedEventArgs;
        using winrt::Windows::Media::ShuffleEnabledChangeRequestedEventArgs;
        using winrt::Windows::Media::SystemMediaTransportControls;
        using winrt::Windows::Media::SystemMediaTransportControlsButtonPressedEventArgs;

        btn_token_ = smtc_.ButtonPressed(
            [this](const SystemMediaTransportControls&,
                   const SystemMediaTransportControlsButtonPressedEventArgs& args) {
                if (const auto kind = detail::map_button(args.Button())) {
                    emit_command(SmtcCommand{.kind = *kind});
                }
            });

        seek_token_ = smtc_.PlaybackPositionChangeRequested(
            [this](const SystemMediaTransportControls&,
                   const PlaybackPositionChangeRequestedEventArgs& args) {
                emit_command(SmtcCommand{
                    .kind = SmtcCommandKind::Seek,
                    .position_ms = detail::timespan_to_ms(args.RequestedPlaybackPosition()),
                });
            });

        rate_token_ = smtc_.PlaybackRateChangeRequested(
            [this](const SystemMediaTransportControls&,
                   const PlaybackRateChangeRequestedEventArgs& args) {
                emit_command(SmtcCommand{
                    .kind = SmtcCommandKind::SetPlaybackRate,
                    .playback_rate = args.RequestedPlaybackRate(),
                });
            });

        shuffle_token_ = smtc_.ShuffleEnabledChangeRequested(
            [this](const SystemMediaTransportControls&,
                   const ShuffleEnabledChangeRequestedEventArgs& args) {
                emit_command(SmtcCommand{
                    .kind = SmtcCommandKind::SetShuffle,
                    .shuffle = args.RequestedShuffleEnabled(),
                });
            });

        repeat_token_ = smtc_.AutoRepeatModeChangeRequested(
            [this](const SystemMediaTransportControls&,
                   const AutoRepeatModeChangeRequestedEventArgs& args) {
                emit_command(SmtcCommand{
                    .kind = SmtcCommandKind::SetRepeat,
                    .repeat = detail::from_winrt_repeat(args.RequestedAutoRepeatMode()),
                });
            });
    }

    ~WinRtSmtcController() override {
        try {
            if (smtc_) {
                smtc_.ButtonPressed(btn_token_);
                smtc_.PlaybackPositionChangeRequested(seek_token_);
                smtc_.PlaybackRateChangeRequested(rate_token_);
                smtc_.ShuffleEnabledChangeRequested(shuffle_token_);
                smtc_.AutoRepeatModeChangeRequested(repeat_token_);
                smtc_.PlaybackStatus(winrt::Windows::Media::MediaPlaybackStatus::Closed);
                smtc_.IsEnabled(false);
            }
            player_.Close();
        } catch (const winrt::hresult_error& err) {
            log::warn("SMTC cleanup failed: hr=0x{:08x}",
                      static_cast<std::uint32_t>(err.code().value));
        }
    }

    WinRtSmtcController(const WinRtSmtcController&) =
        delete ("WinRtSmtcController owns live WinRT SMTC event tokens");
    auto operator=(const WinRtSmtcController&)
        -> WinRtSmtcController& = delete ("WinRtSmtcController owns live WinRT SMTC event tokens");

    /// Installs or clears the callback invoked when Windows sends SMTC control requests.
    /// @param handler Thread-safe callback; pass an empty function to detach before teardown.
    auto set_command_handler(CommandHandler handler) -> void {
        std::scoped_lock _(handler_mutex_);
        handler_ = std::move(handler);
    }

    /// Shows or hides the SMTC session in Windows Quick Settings / media overlay.
    /// @param enabled True to expose the session, false to hide it.
    auto set_enabled(bool enabled) -> void override {
        try {
            smtc_.IsEnabled(enabled);
        } catch (const winrt::hresult_error& err) {
            log_winrt_error("set_enabled", err);
        }
    }

    /// Publishes current playback status (Playing, Paused, Closed, etc.) to SMTC.
    /// @param status New transport status.
    auto set_playback_status(PlaybackStatus status) -> void override {
        try {
            smtc_.PlaybackStatus(detail::to_winrt_status(status));
        } catch (const winrt::hresult_error& err) {
            log_winrt_error("set_playback_status", err);
        }
    }

    /// Publishes Music display metadata and refreshes remote thumbnail only when `cover_url`
    /// changes so Windows does not re-download identical artwork on metadata updates.
    /// @param metadata Track title, artists, album, and cover URI.
    auto set_metadata(const TrackMetadata& metadata) -> void override {
        try {
            auto updater = smtc_.DisplayUpdater();
            updater.Type(winrt::Windows::Media::MediaPlaybackType::Music);

            auto music = updater.MusicProperties();
            music.Title(utf8_to_utf16(metadata.title));
            music.Artist(utf8_to_utf16(metadata.formatted_artists()));
            music.AlbumTitle(utf8_to_utf16(metadata.album_title));
            music.AlbumArtist(utf8_to_utf16(metadata.album_artist.empty()
                                                ? metadata.formatted_artists()
                                                : metadata.album_artist));

            if (metadata.cover_url != last_cover_url_) {
                last_cover_url_ = metadata.cover_url;
                std::string cover = metadata.cover_url;
                if (cover.starts_with("//")) {
                    cover.insert(0, "https:");
                }
                if (cover.starts_with("http://") || cover.starts_with("https://")) {
                    winrt::Windows::Foundation::Uri uri(utf8_to_utf16(cover));
                    updater.Thumbnail(winrt::Windows::Storage::Streams::
                                          RandomAccessStreamReference::CreateFromUri(uri));
                } else {
                    updater.Thumbnail(nullptr);
                }
            }

            updater.Update();
        } catch (const winrt::hresult_error& err) {
            log_winrt_error("set_metadata", err);
        }
    }

    /// Publishes seekable `[0, duration_ms]` bounds and current playback position to SMTC.
    /// @param position_ms Clamped playback cursor in milliseconds.
    /// @param duration_ms Total track length in milliseconds.
    auto set_timeline(std::int64_t position_ms, std::int64_t duration_ms) -> void override {
        try {
            winrt::Windows::Media::SystemMediaTransportControlsTimelineProperties timeline;
            const auto zero = detail::ms_to_timespan(0);
            const auto dur = detail::ms_to_timespan(duration_ms);
            const auto clamped_pos =
                position_ms > duration_ms && duration_ms > 0 ? duration_ms : position_ms;
            const auto pos = detail::ms_to_timespan(clamped_pos);

            timeline.StartTime(zero);
            timeline.MinSeekTime(zero);
            timeline.EndTime(dur);
            timeline.MaxSeekTime(dur);
            timeline.Position(pos);

            smtc_.UpdateTimelineProperties(timeline);
        } catch (const winrt::hresult_error& err) {
            log_winrt_error("set_timeline", err);
        }
    }

    /// Updates SMTC playback speed multiplier used by consumers to interpolate timeline position.
    /// @param rate Positive speed multiplier (e.g. `1.0`, `1.25`).
    auto set_playback_rate(double rate) -> void override {
        try {
            if (rate > 0.0) {
                smtc_.PlaybackRate(rate);
            }
        } catch (const winrt::hresult_error& err) {
            log_winrt_error("set_playback_rate", err);
        }
    }

    /// Updates SMTC shuffle toggle state.
    /// @param enabled True when shuffle is active.
    auto set_shuffle(bool enabled) -> void override {
        try {
            smtc_.ShuffleEnabled(enabled);
        } catch (const winrt::hresult_error& err) {
            log_winrt_error("set_shuffle", err);
        }
    }

    /// Updates SMTC auto-repeat mode indicator.
    /// @param mode Active repeat mode.
    auto set_repeat(RepeatMode mode) -> void override {
        try {
            smtc_.AutoRepeatMode(detail::to_winrt_repeat(mode));
        } catch (const winrt::hresult_error& err) {
            log_winrt_error("set_repeat", err);
        }
    }

private:
    static auto log_winrt_error(std::string_view op, const winrt::hresult_error& err) -> void {
        log::warn("SMTC {} failed: hr=0x{:08x} ({})", op,
                  static_cast<std::uint32_t>(err.code().value), utf16_to_utf8(err.message()));
    }

    auto emit_command(const SmtcCommand& cmd) -> void {
        CommandHandler copy;
        {
            std::scoped_lock _(handler_mutex_);
            copy = handler_;
        }
        if (copy) {
            copy(cmd);
        }
    }

    winrt::Windows::Media::Playback::MediaPlayer player_{};
    winrt::Windows::Media::SystemMediaTransportControls smtc_{nullptr};

    winrt::event_token btn_token_{};
    winrt::event_token seek_token_{};
    winrt::event_token rate_token_{};
    winrt::event_token shuffle_token_{};
    winrt::event_token repeat_token_{};

    std::string last_cover_url_;
    std::mutex handler_mutex_;
    CommandHandler handler_;
};

} // namespace ncm_smtc::smtc
