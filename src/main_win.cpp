#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellapi.h>
#include <winrt/base.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

import ncm_smtc.app.bridge;
import ncm_smtc.core.cli;
import ncm_smtc.core.log;
import ncm_smtc.core.types;

namespace {

constexpr wchar_t kWindowClassName[] = L"NcmSmtcHiddenWindow";

std::atomic<bool> g_stop_requested{false};
std::atomic<ncm_smtc::app::Bridge*> g_active_bridge{nullptr};

struct LocalFreeDeleter {
    auto operator()(wchar_t** ptr) const noexcept -> void {
        if (ptr != nullptr) {
            LocalFree(ptr);
        }
    }
};

auto request_bridge_stop() noexcept -> void {
    g_stop_requested.store(true, std::memory_order_release);
    if (auto* bridge = g_active_bridge.load(std::memory_order_acquire)) {
        bridge->request_stop();
    }
}

auto parse_command_line_utf8() -> std::vector<std::string> {
    std::vector<std::string> out;
    int argc = 0;
    const std::unique_ptr<wchar_t*, LocalFreeDeleter> argv(
        CommandLineToArgvW(GetCommandLineW(), &argc));
    if (!argv || argc <= 1) {
        return out;
    }

    out.reserve(static_cast<std::size_t>(argc - 1));
    for (int i = 1; i < argc; ++i) {
        out.push_back(ncm_smtc::utf16_to_utf8(argv.get()[i]));
    }
    return out;
}

auto default_log_file_utf8() -> std::string {
    const DWORD needed = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (needed == 0) {
        return {};
    }
    std::wstring buf(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(L"LOCALAPPDATA", buf.data(), needed);
    if (written == 0 || written >= needed) {
        return {};
    }
    buf.resize(written);
    const auto path = std::filesystem::path(buf) / L"ncm-smtc" / L"ncm-smtc.log";
    return ncm_smtc::utf16_to_utf8(path.wstring());
}

auto CALLBACK hidden_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) -> LRESULT {
    switch (msg) {
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wparam != FALSE) {
                request_bridge_stop();
                PostQuitMessage(0);
            }
            return 0;
        case WM_CLOSE:
            request_bridge_stop();
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

} // namespace

auto WINAPI WinMain(HINSTANCE hinstance, HINSTANCE, LPSTR, int) -> int {
    const auto owned_args = parse_command_line_utf8();
    std::vector<std::string_view> args;
    args.reserve(owned_args.size());
    for (const auto& arg : owned_args) {
        args.emplace_back(arg);
    }

    const auto parsed = ncm_smtc::cli::parse_args(args);
    if (!parsed) {
        return 2;
    }

    if (parsed->show_help || parsed->show_version) {
        return 0;
    }

    ncm_smtc::log::set_level(parsed->log_level);
    if (!parsed->log_file.empty()) {
        if (auto res = ncm_smtc::log::set_log_file(parsed->log_file); !res) {
            return 1;
        }
    } else if (const auto fallback_log = default_log_file_utf8(); !fallback_log.empty()) {
        static_cast<void>(ncm_smtc::log::set_log_file(fallback_log));
    }

    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = hidden_wnd_proc;
    wc.hInstance = hinstance;
    wc.lpszClassName = kWindowClassName;
    const ATOM cls = RegisterClassExW(&wc);

    HWND hwnd = nullptr;
    if (cls != 0) {
        hwnd = CreateWindowExW(0, kWindowClassName, L"ncm-smtc", WS_OVERLAPPED, 0, 0, 0, 0, nullptr,
                               nullptr, hinstance, nullptr);
    }

    ncm_smtc::app::Bridge bridge(*parsed);
    g_active_bridge.store(&bridge, std::memory_order_release);

    if (hwnd == nullptr) {
        bridge.run(g_stop_requested);
        g_active_bridge.store(nullptr, std::memory_order_release);
        if (cls != 0) {
            UnregisterClassW(kWindowClassName, hinstance);
        }
        ncm_smtc::log::close_log_file();
        return 0;
    }

    {
        std::jthread worker([&bridge, hwnd] {
            bridge.run(g_stop_requested);
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        });

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        request_bridge_stop();
    }

    g_active_bridge.store(nullptr, std::memory_order_release);
    UnregisterClassW(kWindowClassName, hinstance);
    ncm_smtc::log::close_log_file();
    return 0;
}
