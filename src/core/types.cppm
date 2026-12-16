module;

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

export module ncm_smtc.core.types;

export namespace ncm_smtc {

/// Logging severity threshold ordered from most verbose to least verbose.
enum class LogLevel : std::uint8_t {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
};

/// Runtime configuration parsed from CLI flags.
struct AppConfig {
    std::uint16_t port = 19222;
    bool keep_builtin_smtc = false;
    std::uint32_t reconnect_interval_ms = 2000;
    /// Timeline shift (ms) applied when publishing SMTC position.
    /// NOTE: NetEase's audio engine + WASAPI/DSP pipeline reports PCM progress ~300-500ms ahead
    /// of audible output and in-app lyric scrolling.
    std::int64_t timeline_offset_ms = -500;
    LogLevel log_level = LogLevel::Info;
    std::string log_file;
    bool show_help = false;
    bool show_version = false;
};

/// Transport playback state mirroring WinRT MediaPlaybackStatus.
enum class PlaybackStatus : std::uint8_t {
    Closed = 0,
    Changing = 1,
    Stopped = 2,
    Playing = 3,
    Paused = 4,
};

/// Auto-repeat mode mirroring WinRT MediaPlaybackAutoRepeatMode.
enum class RepeatMode : std::uint8_t {
    None = 0,
    Track = 1,
    List = 2,
};

/// Track display metadata extracted from NetEase Redux state.
struct TrackMetadata {
    std::string track_id;
    std::string title;
    std::vector<std::string> artists;
    std::string album_title;
    std::string album_artist;
    std::string cover_url;
    std::int64_t duration_ms = 0;

    auto operator==(const TrackMetadata&) const -> bool = default;

    /// Joins `artists` with " / " for SMTC display.
    /// e.g. {"そらる", "まふまふ"} -> "そらる / まふまふ"
    auto formatted_artists() const -> std::string {
        std::string out;
        for (std::size_t i = 0; i < artists.size(); ++i) {
            if (i > 0) {
                out += " / ";
            }
            out += artists[i];
        }
        return out;
    }

    /// Compares user-visible fields while ignoring minor duration jitter between Redux and onLoad.
    /// @param other Metadata snapshot to compare against.
    auto same_display_fields(const TrackMetadata& other) const -> bool {
        return track_id == other.track_id && title == other.title && artists == other.artists &&
               album_title == other.album_title && album_artist == other.album_artist &&
               cover_url == other.cover_url;
    }
};

/// Overloaded callable adapter for exhaustive `std::visit` dispatch on `std::variant`.
template <typename... Fs>
struct Overloaded : Fs... {
    using Fs::operator()...;
};

template <typename... Fs>
Overloaded(Fs...) -> Overloaded<Fs...>;

/// Transport button action emitted by Windows SMTC.
enum class TransportAction : std::uint8_t {
    Play,
    Pause,
    Next,
    Previous,
};

/// Target position payload for an inbound SMTC seek request.
struct SeekCommand {
    std::int64_t position_ms = 0;
};

/// Toggle payload for an inbound SMTC shuffle request.
struct SetShuffleCommand {
    bool enabled = false;
};

/// Mode payload for an inbound SMTC repeat request.
struct SetRepeatCommand {
    RepeatMode mode = RepeatMode::None;
};

/// Multiplier payload for an inbound SMTC playback rate request.
struct SetPlaybackRateCommand {
    double rate = 1.0;
};

/// Inbound user control event emitted by Windows SMTC.
using SmtcCommand = std::variant<TransportAction, SeekCommand, SetShuffleCommand, SetRepeatCommand,
                                 SetPlaybackRateCommand>;

/// Decodes a UTF-8 byte sequence into Windows UTF-16 (`std::wstring`), replacing malformed bytes
/// with U+FFFD and encoding supplementary code points as surrogate pairs.
/// e.g. "前前前世" -> L"\u524D\u524D\u524D\u4E16", "🎵" -> L"\uD83C\uDFB5"
/// @param input UTF-8 encoded string view.
auto utf8_to_utf16(std::string_view input) -> std::wstring {
    std::wstring out;
    out.reserve(input.size());

    std::size_t i = 0;
    const std::size_t n = input.size();
    while (i < n) {
        const auto c = static_cast<unsigned char>(input[i]);
        std::uint32_t cp = 0;
        std::size_t extra = 0;

        if (c < 0x80) {
            cp = c;
            extra = 0;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F;
            extra = 1;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F;
            extra = 2;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07;
            extra = 3;
        } else {
            out.push_back(L'\uFFFD');
            ++i;
            continue;
        }

        if (i + extra >= n) {
            out.push_back(L'\uFFFD');
            break;
        }

        bool valid = true;
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto cc = static_cast<unsigned char>(input[i + k]);
            if ((cc & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            cp = (cp << 6) | (cc & 0x3F);
        }

        if (!valid || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            out.push_back(L'\uFFFD');
            ++i;
            continue;
        }

        i += extra + 1;
        if (cp <= 0xFFFF) {
            out.push_back(static_cast<wchar_t>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

/// Encodes a Windows UTF-16 string into UTF-8, combining valid surrogate pairs and replacing
/// unpaired surrogates with U+FFFD.
/// e.g. L"\uD83C\uDFB5" -> "\xF0\x9F\x8E\xB5" ("🎵")
/// @param input UTF-16 string view.
auto utf16_to_utf8(std::wstring_view input) -> std::string {
    std::string out;
    out.reserve(input.size());

    for (std::size_t i = 0; i < input.size(); ++i) {
        std::uint32_t cp = static_cast<std::uint16_t>(input[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i + 1 < input.size()) {
                const std::uint32_t low = static_cast<std::uint16_t>(input[i + 1]);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                    ++i;
                } else {
                    cp = 0xFFFD;
                }
            } else {
                cp = 0xFFFD;
            }
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }

        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

} // namespace ncm_smtc
