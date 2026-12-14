module;

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

export module ncm_smtc.core.log;

import ncm_smtc.core.types;

namespace ncm_smtc::log::detail {

constexpr std::array<std::pair<LogLevel, std::string_view>, 4> kLevelTags{{
    {LogLevel::Debug, "DEBUG"},
    {LogLevel::Info, "INFO "},
    {LogLevel::Warn, "WARN "},
    {LogLevel::Error, "ERROR"},
}};

/// Append-only UTF-8 file sink with single-backup size rotation (`<path>` -> `<path>.old`).
struct FileSink {
    std::filesystem::path path;
    std::ofstream stream;
    std::uint64_t written_bytes = 0;
    std::uint64_t max_bytes = 2U * 1024U * 1024U;
    bool enabled = false;

    auto close() noexcept -> void {
        if (stream.is_open()) {
            stream.flush();
            stream.close();
        }
        enabled = false;
        written_bytes = 0;
    }

    auto rotate_if_needed() -> void {
        if (!enabled || written_bytes < max_bytes) {
            return;
        }
        stream.flush();
        stream.close();

        std::error_code ec;
        auto backup = path;
        backup += ".old";
        std::filesystem::remove(backup, ec);
        ec.clear();
        std::filesystem::rename(path, backup, ec);

        stream.open(path, std::ios::binary | std::ios::app);
        written_bytes = 0;
        enabled = stream.is_open();
    }
};

std::atomic<LogLevel> g_level{LogLevel::Info};
std::mutex g_mutex;
FileSink g_file_sink;

/// Maps a LogLevel enum to its fixed-width 5-char display tag.
/// e.g. LogLevel::Info -> "INFO "
constexpr auto level_tag(LogLevel level) noexcept -> std::string_view {
    const auto it =
        std::ranges::find(kLevelTags, level, &std::pair<LogLevel, std::string_view>::first);
    return it != kLevelTags.end() ? it->second : std::string_view{"INFO "};
}

/// Formats the current wall clock in the local timezone (falls back to UTC if TZDB is unavailable).
/// e.g. "2026-12-14 23:44:13.135"
auto format_local_timestamp() -> std::string {
    const auto now =
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    try {
        const auto local = std::chrono::current_zone()->to_local(now);
        return std::format("{:%Y-%m-%d %H:%M:%S}", local);
    } catch (...) {
        return std::format("{:%Y-%m-%d %H:%M:%S}", now);
    }
}

} // namespace ncm_smtc::log::detail

export namespace ncm_smtc::log {

/// Sets the global minimum severity level emitted by subsequent log calls.
/// @param level Minimum LogLevel to emit.
auto set_level(LogLevel level) noexcept -> void {
    detail::g_level.store(level, std::memory_order_relaxed);
}

/// Returns the current global minimum log level.
auto current_level() noexcept -> LogLevel {
    return detail::g_level.load(std::memory_order_relaxed);
}

/// Opens a UTF-8 log file to mirror stderr output, creating parent directories and rotating an
/// oversized existing log to `<path>.old`. Passing an empty path disables file logging.
/// @param path_utf8 Destination file path in UTF-8.
/// @param max_bytes Rotation threshold in bytes (clamped to at least 4 KiB).
[[nodiscard]] auto set_log_file(std::string_view path_utf8,
                                std::uint64_t max_bytes = 2U * 1024U * 1024U)
    -> std::expected<void, std::string> {
    std::scoped_lock _(detail::g_mutex);
    detail::g_file_sink.close();

    if (path_utf8.empty()) {
        return {};
    }

    const std::filesystem::path target(utf8_to_utf16(path_utf8));
    std::error_code ec;
    if (const auto parent = target.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return std::unexpected(
                std::format("failed to create log directory '{}': {}", path_utf8, ec.message()));
        }
    }

    std::uint64_t existing_size = 0;
    if (std::filesystem::exists(target, ec) && !ec) {
        const auto sz = std::filesystem::file_size(target, ec);
        if (!ec) {
            existing_size = sz;
        }
    }

    detail::g_file_sink.path = target;
    detail::g_file_sink.max_bytes = std::max<std::uint64_t>(max_bytes, 4096U);
    detail::g_file_sink.written_bytes = existing_size;

    if (existing_size >= detail::g_file_sink.max_bytes) {
        auto backup = target;
        backup += ".old";
        std::filesystem::remove(backup, ec);
        ec.clear();
        std::filesystem::rename(target, backup, ec);
        detail::g_file_sink.written_bytes = 0;
    }

    detail::g_file_sink.stream.open(target, std::ios::binary | std::ios::app);
    if (!detail::g_file_sink.stream.is_open()) {
        return std::unexpected(std::format("failed to open log file '{}'", path_utf8));
    }

    detail::g_file_sink.enabled = true;
    return {};
}

/// Flushes and closes the active file sink, if any.
auto close_log_file() noexcept -> void {
    std::scoped_lock _(detail::g_mutex);
    detail::g_file_sink.close();
}

/// Formats and writes one timestamped UTF-8 log line to stderr and the optional file sink.
/// @param level Severity of this entry.
/// @param fmt `std::format` format string.
/// @param args Format arguments.
template <typename... Args>
auto write(LogLevel level, std::format_string<Args...> fmt, Args&&... args) -> void {
    if (static_cast<int>(level) < static_cast<int>(current_level())) {
        return;
    }

    const auto stamp = detail::format_local_timestamp();
    const auto body = std::format(fmt, std::forward<Args>(args)...);
    const auto line = std::format("{} [{}] {}\n", stamp, detail::level_tag(level), body);

    std::scoped_lock _(detail::g_mutex);
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fflush(stderr);

    if (detail::g_file_sink.enabled) {
        detail::g_file_sink.rotate_if_needed();
        if (detail::g_file_sink.enabled) {
            detail::g_file_sink.stream.write(line.data(),
                                             static_cast<std::streamsize>(line.size()));
            detail::g_file_sink.stream.flush();
            detail::g_file_sink.written_bytes += line.size();
        }
    }
}

/// Emits a Debug-level log entry.
template <typename... Args>
auto debug(std::format_string<Args...> fmt, Args&&... args) -> void {
    write(LogLevel::Debug, fmt, std::forward<Args>(args)...);
}

/// Emits an Info-level log entry.
template <typename... Args>
auto info(std::format_string<Args...> fmt, Args&&... args) -> void {
    write(LogLevel::Info, fmt, std::forward<Args>(args)...);
}

/// Emits a Warn-level log entry.
template <typename... Args>
auto warn(std::format_string<Args...> fmt, Args&&... args) -> void {
    write(LogLevel::Warn, fmt, std::forward<Args>(args)...);
}

/// Emits an Error-level log entry.
template <typename... Args>
auto error(std::format_string<Args...> fmt, Args&&... args) -> void {
    write(LogLevel::Error, fmt, std::forward<Args>(args)...);
}

} // namespace ncm_smtc::log
