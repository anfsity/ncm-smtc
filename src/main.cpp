#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winrt/base.h>

#include <atomic>
#include <cstdio>
#include <string_view>
#include <vector>

import ncm_smtc.app.bridge;
import ncm_smtc.core.cli;
import ncm_smtc.core.log;
import ncm_smtc.core.types;

namespace {

#ifndef NCM_SMTC_VERSION
#define NCM_SMTC_VERSION "0.1.0"
#endif

constexpr std::string_view kVersion = NCM_SMTC_VERSION;

std::atomic<bool> g_stop_requested{false};
std::atomic<ncm_smtc::app::Bridge*> g_active_bridge{nullptr};

/// Handles Ctrl+C, Ctrl+Break, and console close by waking the bridge for graceful teardown.
auto WINAPI console_ctrl_handler(DWORD ctrl_type) -> BOOL {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
            g_stop_requested.store(true, std::memory_order_release);
            if (auto* bridge = g_active_bridge.load(std::memory_order_acquire)) {
                bridge->request_stop();
            }
            return TRUE;
        default:
            return FALSE;
    }
}

} // namespace

auto main(int argc, char** argv) -> int {
    // Switch console I/O to UTF-8 so CJK/Japanese track metadata does not garble under CP936.
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    std::vector<std::string_view> args;
    args.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0U);
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    const auto parsed = ncm_smtc::cli::parse_args(args);
    if (!parsed) {
        std::fprintf(stderr, "error: %s\n\n%.*s", parsed.error().c_str(),
                     static_cast<int>(ncm_smtc::cli::usage_text().size()),
                     ncm_smtc::cli::usage_text().data());
        return 2;
    }

    if (parsed->show_help) {
        std::fwrite(ncm_smtc::cli::usage_text().data(), 1, ncm_smtc::cli::usage_text().size(),
                    stdout);
        return 0;
    }

    if (parsed->show_version) {
        std::fprintf(stdout, "ncm-smtc %.*s\n", static_cast<int>(kVersion.size()), kVersion.data());
        return 0;
    }

    ncm_smtc::log::set_level(parsed->log_level);
    // TODO(app): default to %LOCALAPPDATA%\ncm-smtc\ncm-smtc.log when running headless/tray mode.
    if (!parsed->log_file.empty()) {
        if (auto res = ncm_smtc::log::set_log_file(parsed->log_file); !res) {
            std::fprintf(stderr, "error: %s\n", res.error().c_str());
            return 1;
        }
    }

    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    ncm_smtc::app::Bridge bridge(*parsed);
    g_active_bridge.store(&bridge, std::memory_order_release);
    bridge.run(g_stop_requested);
    g_active_bridge.store(nullptr, std::memory_order_release);

    ncm_smtc::log::close_log_file();
    return 0;
}
