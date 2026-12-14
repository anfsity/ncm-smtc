#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include <boost/ut.hpp>

import ncm_smtc.core.cli;
import ncm_smtc.core.log;
import ncm_smtc.core.types;

auto register_cli_tests() -> void {
    using namespace boost::ut;
    using namespace ncm_smtc;

    suite<"cli"> _ = [] {
        "defaults when no args"_test = [] {
            const std::array<std::string_view, 0> args{};
            const auto cfg = cli::parse_args(args);
            expect(cfg.has_value());
            expect(cfg->port == 19222_u);
            expect(!cfg->keep_builtin_smtc);
            expect(cfg->reconnect_interval_ms == 2000_u);
            expect(cfg->timeline_offset_ms == -500_l);
            expect(cfg->log_level == LogLevel::Info);
            expect(cfg->log_file.empty());
            expect(!cfg->show_help);
            expect(!cfg->show_version);
        };

        "parses port, flags, reconnect interval, timeline offset, log level, and log file"_test =
            [] {
                const std::array<std::string_view, 10> args{
                    "-p",
                    "9333",
                    "--keep-builtin-smtc",
                    "--reconnect-ms=500",
                    "--timeline-offset-ms",
                    "-420",
                    "--log-level",
                    "debug",
                    "--log-file",
                    "logs/ncm.log",
                };
                const auto cfg = cli::parse_args(args);
                expect(cfg.has_value());
                expect(cfg->port == 9333_u);
                expect(cfg->keep_builtin_smtc);
                expect(cfg->reconnect_interval_ms == 500_u);
                expect(cfg->timeline_offset_ms == -420_l);
                expect(cfg->log_level == LogLevel::Debug);
                expect(cfg->log_file == std::string{"logs/ncm.log"});
            };

        "supports --opt=VALUE syntax"_test = [] {
            const std::array<std::string_view, 2> args{"--port=12345", "--log-file=out.log"};
            const auto cfg = cli::parse_args(args);
            expect(cfg.has_value());
            expect(cfg->port == 12345_u);
            expect(cfg->log_file == std::string{"out.log"});
        };

        "handles help and version flags"_test = [] {
            const std::array<std::string_view, 1> help_args{"--help"};
            const auto help_cfg = cli::parse_args(help_args);
            expect(help_cfg.has_value());
            expect(help_cfg->show_help);

            const std::array<std::string_view, 1> ver_args{"-v"};
            const auto ver_cfg = cli::parse_args(ver_args);
            expect(ver_cfg.has_value());
            expect(ver_cfg->show_version);

            expect(cli::usage_text().find("--log-file") != std::string_view::npos);
        };

        "rejects invalid values, empty log file, and unexpected inline values"_test = [] {
            const std::array<std::string_view, 2> zero_port{"--port", "0"};
            expect(!cli::parse_args(zero_port).has_value());

            const std::array<std::string_view, 2> high_port{"--port", "65535"};
            expect(!cli::parse_args(high_port).has_value());

            const std::array<std::string_view, 2> bad_port{"--port", "abc"};
            expect(!cli::parse_args(bad_port).has_value());

            const std::array<std::string_view, 1> missing_val{"--port"};
            expect(!cli::parse_args(missing_val).has_value());

            const std::array<std::string_view, 2> bad_level{"--log-level", "verbose"};
            expect(!cli::parse_args(bad_level).has_value());

            const std::array<std::string_view, 1> empty_log{"--log-file="};
            expect(!cli::parse_args(empty_log).has_value());

            const std::array<std::string_view, 1> flag_with_val{"--keep-builtin-smtc=true"};
            expect(!cli::parse_args(flag_with_val).has_value());

            const std::array<std::string_view, 2> bad_offset{"--timeline-offset-ms", "99999"};
            expect(!cli::parse_args(bad_offset).has_value());

            const std::array<std::string_view, 1> unknown{"--nope"};
            expect(!cli::parse_args(unknown).has_value());
        };

        "mirrors UTF-8 log entries to a file sink"_test = [] {
            const auto tmp_path = std::filesystem::temp_directory_path() / "ncm_smtc_test_log.txt";
            std::error_code ec;
            std::filesystem::remove(tmp_path, ec);

            const auto path_utf8 = utf16_to_utf8(tmp_path.wstring());
            const auto opened = log::set_log_file(path_utf8);
            expect(opened.has_value());

            log::info("log-test: 前前前世 - そらる");
            log::close_log_file();

            std::ifstream in(tmp_path, std::ios::binary);
            const std::string content((std::istreambuf_iterator<char>(in)),
                                      std::istreambuf_iterator<char>());
            in.close();
            std::filesystem::remove(tmp_path, ec);

            expect(content.find("log-test: 前前前世 - そらる") != std::string::npos);
        };
    };
}
