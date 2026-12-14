module;

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

export module ncm_smtc.core.cli;

import ncm_smtc.core.types;

namespace ncm_smtc::cli::detail {

constexpr std::array<std::pair<std::string_view, LogLevel>, 4> kLogLevels{{
    {"debug", LogLevel::Debug},
    {"info", LogLevel::Info},
    {"warn", LogLevel::Warn},
    {"error", LogLevel::Error},
}};

/// Parses a base-10 integer within `[min_val, max_val]` without allowing trailing characters.
/// e.g. parse_int<int>("-300", "--timeline-offset-ms", -5000, 5000) -> -300
/// @param text Raw token text to parse.
/// @param flag_name Flag name included in error diagnostics.
/// @param min_val Inclusive lower bound.
/// @param max_val Inclusive upper bound.
template <typename Int>
[[nodiscard]] auto parse_int(std::string_view text, std::string_view flag_name, Int min_val,
                             Int max_val) -> std::expected<Int, std::string> {
    Int value = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        return std::unexpected(std::format("invalid integer for {}: '{}'", flag_name, text));
    }
    if (value < min_val || value > max_val) {
        return std::unexpected(std::format("value for {} out of range [{}, {}]: {}", flag_name,
                                           min_val, max_val, value));
    }
    return value;
}

/// Converts a lowercase level name into LogLevel via table lookup.
/// e.g. "debug" -> LogLevel::Debug
/// @param text Raw level name.
[[nodiscard]] auto parse_log_level(std::string_view text) -> std::expected<LogLevel, std::string> {
    const auto it =
        std::ranges::find(kLogLevels, text, &std::pair<std::string_view, LogLevel>::first);
    if (it == kLogLevels.end()) {
        return std::unexpected(
            std::format("invalid log level '{}'; expected debug|info|warn|error", text));
    }
    return it->second;
}

/// Declarative descriptor for a single CLI option used by the table-driven parser.
struct OptionSpec {
    std::string_view short_name;
    std::string_view long_name;
    bool takes_value = false;
    bool early_exit = false;
    auto (*apply)(AppConfig&, std::string_view) -> std::expected<void, std::string> = nullptr;

    constexpr auto matches(std::string_view name) const noexcept -> bool {
        return (!short_name.empty() && name == short_name) ||
               (!long_name.empty() && name == long_name);
    }
};

constexpr std::array<OptionSpec, 8> kOptions{{
    {
        .short_name = "-h",
        .long_name = "--help",
        .takes_value = false,
        .early_exit = true,
        .apply = [](AppConfig& cfg, std::string_view) -> std::expected<void, std::string> {
            cfg.show_help = true;
            return {};
        },
    },
    {
        .short_name = "-v",
        .long_name = "--version",
        .takes_value = false,
        .early_exit = true,
        .apply = [](AppConfig& cfg, std::string_view) -> std::expected<void, std::string> {
            cfg.show_version = true;
            return {};
        },
    },
    {
        .short_name = "",
        .long_name = "--keep-builtin-smtc",
        .takes_value = false,
        .early_exit = false,
        .apply = [](AppConfig& cfg, std::string_view) -> std::expected<void, std::string> {
            cfg.keep_builtin_smtc = true;
            return {};
        },
    },
    {
        .short_name = "-p",
        .long_name = "--port",
        .takes_value = true,
        .early_exit = false,
        .apply = [](AppConfig& cfg, std::string_view val) -> std::expected<void, std::string> {
            auto parsed = parse_int<std::uint16_t>(val, "--port", 1, 65534);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            cfg.port = *parsed;
            return {};
        },
    },
    {
        .short_name = "",
        .long_name = "--reconnect-ms",
        .takes_value = true,
        .early_exit = false,
        .apply = [](AppConfig& cfg, std::string_view val) -> std::expected<void, std::string> {
            auto parsed = parse_int<std::uint32_t>(val, "--reconnect-ms", 100, 60000);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            cfg.reconnect_interval_ms = *parsed;
            return {};
        },
    },
    {
        .short_name = "",
        .long_name = "--timeline-offset-ms",
        .takes_value = true,
        .early_exit = false,
        .apply = [](AppConfig& cfg, std::string_view val) -> std::expected<void, std::string> {
            auto parsed = parse_int<std::int64_t>(val, "--timeline-offset-ms", -5000, 5000);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            cfg.timeline_offset_ms = *parsed;
            return {};
        },
    },
    {
        .short_name = "",
        .long_name = "--log-level",
        .takes_value = true,
        .early_exit = false,
        .apply = [](AppConfig& cfg, std::string_view val) -> std::expected<void, std::string> {
            auto parsed = parse_log_level(val);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            cfg.log_level = *parsed;
            return {};
        },
    },
    {
        .short_name = "",
        .long_name = "--log-file",
        .takes_value = true,
        .early_exit = false,
        .apply = [](AppConfig& cfg, std::string_view val) -> std::expected<void, std::string> {
            if (val.empty()) {
                return std::unexpected("log file path must not be empty");
            }
            cfg.log_file = std::string(val);
            return {};
        },
    },
}};

/// Splits `--name=value` into `{name, value}`; leaves short flags or bare options untouched.
/// e.g. "--port=19222" -> {"--port", "19222"}, "-p" -> {"-p", std::nullopt}
/// @param arg Single argv token.
auto split_option(std::string_view arg)
    -> std::pair<std::string_view, std::optional<std::string_view>> {
    if (arg.starts_with("--")) {
        if (const auto eq = arg.find('='); eq != std::string_view::npos) {
            return {arg.substr(0, eq), arg.substr(eq + 1)};
        }
    }
    return {arg, std::nullopt};
}

} // namespace ncm_smtc::cli::detail

export namespace ncm_smtc::cli {

/// Returns the formatted CLI help text shown for `-h` / `--help` and usage errors.
constexpr auto usage_text() noexcept -> std::string_view {
    return "Usage: ncm-smtc [options]\n"
           "\n"
           "Options:\n"
           "  -p, --port <1-65534>         CEF remote debugging port (default: 19222)\n"
           "      --keep-builtin-smtc      Do not disable NetEase built-in SMTC on connect\n"
           "      --reconnect-ms <ms>      Reconnect interval in ms (default: 2000)\n"
           "      --timeline-offset-ms <ms>\n"
           "                               SMTC timeline offset in ms, -5000..5000 (default: "
           "-500)\n"
           "      --log-level <level>      Log level: debug|info|warn|error (default: info)\n"
           "      --log-file <path>        Mirror UTF-8 logs to a file (auto-rotates at 2 MiB)\n"
           "  -v, --version                Print version and exit\n"
           "  -h, --help                   Show this help message\n";
}

/// Parses command-line arguments (excluding argv[0]) into an AppConfig using `kOptions`.
/// e.g. {"-p", "9333", "--timeline-offset-ms=-350"} -> AppConfig{.port=9333,
/// .timeline_offset_ms=-350}
/// @param args Slice of CLI tokens after the executable name.
[[nodiscard]] auto parse_args(std::span<const std::string_view> args)
    -> std::expected<AppConfig, std::string> {
    AppConfig cfg;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto [name, inline_value] = detail::split_option(args[i]);
        const auto it =
            std::ranges::find_if(detail::kOptions, [name](const detail::OptionSpec& spec) {
                return spec.matches(name);
            });
        if (it == detail::kOptions.end()) {
            return std::unexpected(std::format("unknown option: '{}'", args[i]));
        }

        std::string_view value;
        if (it->takes_value) {
            if (inline_value) {
                value = *inline_value;
            } else if (i + 1 < args.size()) {
                value = args[++i];
            } else {
                return std::unexpected(std::format("missing value for option {}", name));
            }
        } else if (inline_value) {
            return std::unexpected(std::format("option {} does not take a value", name));
        }

        if (auto res = it->apply(cfg, value); !res) {
            return std::unexpected(res.error());
        }
        if (it->early_exit) {
            return cfg;
        }
    }

    return cfg;
}

} // namespace ncm_smtc::cli
