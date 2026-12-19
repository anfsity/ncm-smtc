module;

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

export module ncm_smtc.app.bridge;

import ncm_smtc.cdp.protocol;
import ncm_smtc.cdp.winhttp;
import ncm_smtc.core.log;
import ncm_smtc.core.state;
import ncm_smtc.core.types;
import ncm_smtc.smtc.winrt;

namespace ncm_smtc::app::detail {

constexpr std::string_view kBindingName = "__ncmSmtcPush";

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
constexpr char kBootstrapScriptBytes[] = {
#embed "bootstrap.js"
};
#pragma clang diagnostic pop

constexpr std::string_view kBootstrapScript{kBootstrapScriptBytes, sizeof(kBootstrapScriptBytes)};
static_assert(!kBootstrapScript.empty(),
              std::string_view{"src/app/bootstrap.js must not be empty"});

// NOTE: `LegacyHacker` is a transpiled JS class/constructor (`typeof === 'function'`), so probing
// both `'function'` and `'object'` locates it without hardcoding webpack-minified variable names.
constexpr std::string_view kProbeLegacyHackerFn = R"JS(function() {
  if (this && (typeof this === 'object' || typeof this === 'function') && this.REGISTER_CALL_STUB) {
    if (!window.__ncmSmtcBridge) {
      return false;
    }
    window.__ncmSmtcBridge.legacyHacker = this;
    return true;
  }
  return false;
})JS";

enum class InjectOutcome : std::uint8_t {
    Ready,
    ContextReloaded,
};

/// Scans newly buffered CDP events starting at `scanned_index` for a default-context reload.
auto has_renderer_reload(const std::vector<std::string>& events, std::size_t& scanned_index)
    -> bool {
    for (std::size_t i = scanned_index; i < events.size(); ++i) {
        auto parsed = cdp::parse_cdp_message(events[i], kBindingName);
        if (parsed && *parsed && std::holds_alternative<cdp::RendererReloadedEvent>(**parsed)) {
            scanned_index = events.size();
            return true;
        }
    }
    scanned_index = events.size();
    return false;
}

/// Maps a `TransportAction` to the JS dispatch verb expected by `bootstrap.js`.
constexpr auto transport_action_name(TransportAction action) noexcept -> std::string_view {
    switch (action) {
        case TransportAction::Play:
            return "play";
        case TransportAction::Pause:
            return "pause";
        case TransportAction::Next:
            return "next";
        case TransportAction::Previous:
            return "prev";
    }
    std::unreachable();
}

/// Maps a `RepeatMode` to the JS dispatch mode name expected by `bootstrap.js`.
constexpr auto repeat_mode_name(RepeatMode mode) noexcept -> std::string_view {
    switch (mode) {
        case RepeatMode::None:
            return "none";
        case RepeatMode::Track:
            return "track";
        case RepeatMode::List:
            return "list";
    }
    std::unreachable();
}

/// Returns a monotonic steady-clock timestamp in milliseconds for drift and debounce calculations.
auto monotonic_ms() noexcept -> std::int64_t {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

} // namespace ncm_smtc::app::detail

export namespace ncm_smtc::app {

/// Orchestrates the reconnectable CDP <-> Windows SMTC bridge lifecycle.
class Bridge {
public:
    /// @param config Runtime configuration (CDP port, reconnect interval, timeline offset, etc.).
    explicit Bridge(AppConfig config) : config_(std::move(config)) {}

    Bridge(const Bridge&) = delete ("Bridge owns active connection synchronization state");
    auto operator=(const Bridge&)
        -> Bridge& = delete ("Bridge owns active connection synchronization state");

    /// Signals the bridge loop to exit and closes any active WebSocket to unblock reads promptly.
    auto request_stop() noexcept -> void {
        stop_requested_.store(true, std::memory_order_release);
        std::scoped_lock _(ws_mutex_);
        if (active_ws_ != nullptr) {
            active_ws_->close();
        }
    }

    /// Runs the connect -> observe -> reconnect loop until `external_stop` or `request_stop()`.
    /// @param external_stop Atomic flag flipped by Ctrl+C / console close handlers.
    auto run(const std::atomic<bool>& external_stop) -> void {
        smtc::WinRtSmtcController smtc;
        TimelinePolicy policy;
        policy.timeline_offset_ms = config_.timeline_offset_ms;
        PlayerStateMachine state(smtc, policy);

        smtc.set_command_handler(
            [this, &state](const SmtcCommand& cmd) { handle_smtc_command(cmd, state); });

        log::info("ncm-smtc started (CDP port={}, timeline_offset={}ms, disable_builtin_smtc={})",
                  config_.port, config_.timeline_offset_ms, !config_.keep_builtin_smtc);

        bool waiting_logged = false;

        while (!should_stop(external_stop)) {
            auto session_result = run_single_session(state, external_stop);
            if (!session_result) {
                if (!waiting_logged) {
                    log::info("waiting for NetEase Cloud Music on 127.0.0.1:{} ({})", config_.port,
                              session_result.error());
                    waiting_logged = true;
                } else {
                    log::debug("reconnect probe failed: {}", session_result.error());
                }
            } else {
                waiting_logged = false;
            }

            {
                std::scoped_lock _(state_mutex_);
                state.on_disconnected();
            }

            sleep_interruptible(config_.reconnect_interval_ms, external_stop);
        }

        smtc.set_command_handler({});
        log::info("ncm-smtc stopped");
    }

private:
    auto should_stop(const std::atomic<bool>& external_stop) const noexcept -> bool {
        return stop_requested_.load(std::memory_order_acquire) ||
               external_stop.load(std::memory_order_acquire);
    }

    auto sleep_interruptible(std::uint32_t total_ms, const std::atomic<bool>& external_stop) const
        -> void {
        constexpr std::uint32_t kStepMs = 100;
        std::uint32_t elapsed = 0;
        while (elapsed < total_ms && !should_stop(external_stop)) {
            const auto slice = std::min(kStepMs, total_ms - elapsed);
            std::this_thread::sleep_for(std::chrono::milliseconds(slice));
            elapsed += slice;
        }
    }

    /// Sends one CDP request during bootstrap and buffers interleaved async events into
    /// `deferred_events` until the matching `expected_id` reply arrives.
    /// FIXME(cdp): add a per-RPC timeout so a hung renderer cannot stall bootstrap indefinitely.
    [[nodiscard]] auto cdp_call(cdp::WebSocketClient& ws, std::uint64_t expected_id,
                                std::string_view request_json,
                                std::vector<std::string>& deferred_events)
        -> std::expected<std::string, std::string> {
        if (auto sent = ws.send_text(request_json); !sent) {
            return std::unexpected(sent.error());
        }

        for (;;) {
            auto msg = ws.receive_text();
            if (!msg) {
                return std::unexpected(msg.error());
            }
            if (auto resp = cdp::try_parse_rpc_response(*msg)) {
                if (resp->id == expected_id) {
                    return std::move(resp->result_json);
                }
                continue;
            }
            deferred_events.push_back(std::move(*msg));
        }
    }

    /// Walks `window.channel.registerCall`'s CDP `[[Scopes]]` closure chain to bind NetEase's
    /// internal `LegacyHacker` class onto `window.__ncmSmtcBridge.legacyHacker`, enabling exact
    /// `player.onaction` dispatch and free-slot native listener inspection.
    [[nodiscard]] auto try_bind_legacy_hacker(cdp::WebSocketClient& ws,
                                              std::vector<std::string>& deferred_events) -> bool {
        const auto eval_id = next_id();
        auto eval_res =
            cdp_call(ws, eval_id,
                     cdp::build_runtime_evaluate(
                         eval_id, "window.channel && window.channel.registerCall", false, false),
                     deferred_events);
        if (!eval_res) {
            return false;
        }
        const auto fn_obj_id = cdp::extract_remote_object_id(*eval_res);
        if (!fn_obj_id) {
            return false;
        }

        const auto props_id = next_id();
        auto props_res = cdp_call(
            ws, props_id, cdp::build_get_properties(props_id, *fn_obj_id, false), deferred_events);
        if (!props_res) {
            return false;
        }
        const auto scopes_id = cdp::find_internal_property_object_id(*props_res, "[[Scopes]]");
        if (!scopes_id) {
            return false;
        }

        const auto scopes_props_id = next_id();
        auto scopes_res =
            cdp_call(ws, scopes_props_id,
                     cdp::build_get_properties(scopes_props_id, *scopes_id, true), deferred_events);
        if (!scopes_res) {
            return false;
        }

        for (const auto& scope_obj_id : cdp::list_property_object_ids(*scopes_res)) {
            const auto scope_vars_id = next_id();
            auto vars_res = cdp_call(ws, scope_vars_id,
                                     cdp::build_get_properties(scope_vars_id, scope_obj_id, true),
                                     deferred_events);
            if (!vars_res) {
                continue;
            }
            for (const auto& var_obj_id : cdp::list_property_object_ids(*vars_res)) {
                const auto call_id = next_id();
                auto probe_res = cdp_call(
                    ws, call_id,
                    cdp::build_call_function_on(call_id, var_obj_id, detail::kProbeLegacyHackerFn),
                    deferred_events);
                if (probe_res && cdp::extract_remote_bool(*probe_res).value_or(false)) {
                    log::debug("bound LegacyHacker for player.onaction and free-slot lookup");
                    return true;
                }
            }
        }

        return false;
    }

    /// Injects `bootstrap.js`, binds `LegacyHacker` (retrying on cold start until the app bundle
    /// wraps `window.channel.registerCall`), attaches native listeners onto free slots, and
    /// optionally disables NetEase's built-in SMTC. Returns `ContextReloaded` immediately if a
    /// page navigation invalidates the execution context mid-injection.
    [[nodiscard]] auto inject_observer(cdp::WebSocketClient& ws,
                                       std::vector<std::string>& deferred_events,
                                       const std::atomic<bool>& external_stop)
        -> std::expected<detail::InjectOutcome, std::string> {
        std::size_t scanned = 0;

        const auto bind_id = next_id();
        if (auto r = cdp_call(ws, bind_id, cdp::build_add_binding(bind_id, detail::kBindingName),
                              deferred_events);
            !r) {
            return std::unexpected(r.error());
        }

        const auto boot_id = next_id();
        auto boot_res =
            cdp_call(ws, boot_id, cdp::build_runtime_evaluate(boot_id, detail::kBootstrapScript),
                     deferred_events);
        if (!boot_res) {
            return std::unexpected(boot_res.error());
        }
        if (detail::has_renderer_reload(deferred_events, scanned)) {
            return detail::InjectOutcome::ContextReloaded;
        }

        const bool redux_ready = cdp::extract_remote_bool(*boot_res).value_or(false);
        if (!redux_ready) {
            log::debug("Redux store not mounted yet; bootstrap.js retry polling is active");
        }

        bool bound = try_bind_legacy_hacker(ws, deferred_events);
        if (detail::has_renderer_reload(deferred_events, scanned)) {
            return detail::InjectOutcome::ContextReloaded;
        }
        if (!bound && !redux_ready) {
            // On cold start `app.chunk.js` may not have wrapped `channel.registerCall` yet.
            constexpr int kMaxBindRetries = 15;
            for (int attempt = 0; attempt < kMaxBindRetries && !should_stop(external_stop);
                 ++attempt) {
                sleep_interruptible(400, external_stop);
                if (should_stop(external_stop)) {
                    break;
                }
                const bool found = try_bind_legacy_hacker(ws, deferred_events);
                if (detail::has_renderer_reload(deferred_events, scanned)) {
                    return detail::InjectOutcome::ContextReloaded;
                }
                if (found) {
                    bound = true;
                    break;
                }
            }
        }
        if (!bound) {
            log::warn("LegacyHacker not found in registerCall scopes; using native/DOM fallbacks");
        }

        const auto attach_id = next_id();
        constexpr std::string_view kAttachNativeExpr =
            "window.__ncmSmtcBridge && window.__ncmSmtcBridge.attachNativeListeners()";
        if (auto r =
                cdp_call(ws, attach_id, cdp::build_runtime_evaluate(attach_id, kAttachNativeExpr),
                         deferred_events);
            !r) {
            return std::unexpected(r.error());
        }
        if (detail::has_renderer_reload(deferred_events, scanned)) {
            return detail::InjectOutcome::ContextReloaded;
        }

        if (!config_.keep_builtin_smtc) {
            const auto disable_id = next_id();
            constexpr std::string_view kDisableExpr =
                "window.legacyNativeCmder && window.legacyNativeCmder.call && "
                "window.legacyNativeCmder.call('player.setSMTCEnable', false)";
            if (auto r =
                    cdp_call(ws, disable_id, cdp::build_runtime_evaluate(disable_id, kDisableExpr),
                             deferred_events);
                !r) {
                log::warn("failed to disable built-in SMTC: {}", r.error());
            } else {
                log::info("disabled NetEase built-in SMTC");
            }
        }

        return detail::InjectOutcome::Ready;
    }

    /// Runs `inject_observer`, drains buffered events into `state`, and retries up to 5 times if
    /// the renderer navigates mid-injection.
    [[nodiscard]] auto inject_and_drain(cdp::WebSocketClient& ws, PlayerStateMachine& state,
                                        const std::atomic<bool>& external_stop)
        -> std::expected<void, std::string> {
        constexpr int kMaxReloadReinjects = 5;
        for (int attempt = 0; attempt < kMaxReloadReinjects && !should_stop(external_stop);
             ++attempt) {
            std::vector<std::string> inject_events;
            auto outcome = inject_observer(ws, inject_events, external_stop);
            if (!outcome) {
                return std::unexpected(outcome.error());
            }

            bool reloaded = (*outcome == detail::InjectOutcome::ContextReloaded);
            for (const auto& msg : inject_events) {
                reloaded |= process_inbound_message(msg, state);
            }
            if (!reloaded) {
                return {};
            }
            log::info("renderer context reloaded during injection; re-injecting observer");
        }

        if (should_stop(external_stop)) {
            return {};
        }
        return std::unexpected("renderer reloaded repeatedly during injection");
    }

    /// Discovers NetEase's main page, attaches CDP, injects the observer, and pumps inbound events
    /// (automatically re-injecting if the renderer execution context reloads).
    [[nodiscard]] auto run_single_session(PlayerStateMachine& state,
                                          const std::atomic<bool>& external_stop)
        -> std::expected<void, std::string> {
        auto body = cdp::http_get_localhost(config_.port, "/json/list");
        if (!body) {
            return std::unexpected(body.error());
        }

        auto targets = cdp::parse_targets(*body);
        if (!targets) {
            return std::unexpected(targets.error());
        }

        auto target = cdp::select_main_page(*targets);
        if (!target) {
            return std::unexpected("main NetEase page target not found in /json/list");
        }

        auto ws = cdp::WebSocketClient::connect(target->webSocketDebuggerUrl);
        if (!ws) {
            return std::unexpected(ws.error());
        }

        log::info("connected to NetEase page '{}' ({})", target->title, target->url);

        {
            std::scoped_lock _(ws_mutex_);
            active_ws_ = ws->get();
        }
        struct ActiveWsGuard {
            Bridge* self;
            ~ActiveWsGuard() {
                std::scoped_lock _(self->ws_mutex_);
                self->active_ws_ = nullptr;
            }
        };
        const ActiveWsGuard _{this};

        // Ignore the initial Runtime.executionContextCreated emitted during Runtime.enable.
        std::vector<std::string> enable_events;
        const auto enable_id = next_id();
        if (auto r = cdp_call(**ws, enable_id, cdp::build_runtime_enable(enable_id), enable_events);
            !r) {
            return std::unexpected(r.error());
        }

        if (auto r = inject_and_drain(**ws, state, external_stop); !r) {
            return std::unexpected(r.error());
        }

        while (!should_stop(external_stop)) {
            auto msg = (*ws)->receive_text();
            if (!msg) {
                if (!should_stop(external_stop)) {
                    log::warn("CDP connection closed: {}", msg.error());
                }
                break;
            }
            if (process_inbound_message(*msg, state)) {
                log::info("renderer context reloaded; re-injecting observer");
                if (auto r = inject_and_drain(**ws, state, external_stop); !r) {
                    log::warn("re-injection after reload failed: {}", r.error());
                    break;
                }
            }
        }

        return {};
    }

    /// Decodes a single CDP WebSocket frame and feeds it into `PlayerStateMachine`.
    /// Returns true if a default renderer reload occurred and the caller should re-inject.
    auto process_inbound_message(std::string_view raw_json, PlayerStateMachine& state) -> bool {
        auto parsed = cdp::parse_cdp_message(raw_json, detail::kBindingName);
        if (!parsed) {
            log::debug("ignoring malformed CDP message: {}", parsed.error());
            return false;
        }
        if (!*parsed) {
            return false;
        }

        const auto now_ms = detail::monotonic_ms();
        bool reinject = false;
        std::scoped_lock _(state_mutex_);

        std::visit(Overloaded{
                       [&](const cdp::RendererReloadedEvent&) { reinject = true; },
                       [&](const cdp::AudioLoadEvent& ev) {
                           log::debug("audioplayer.onLoad play_id={} duration={:.3f}s", ev.play_id,
                                      ev.duration_sec);
                           state.on_audio_load(ev.play_id, ev.duration_sec, now_ms);
                       },
                       [&](const cdp::PlayProgressEvent& ev) {
                           state.on_play_progress(ev.play_id, ev.position_sec, ev.buffered_ratio,
                                                  now_ms);
                       },
                       [&](const cdp::NativePlayStateEvent& ev) {
                           log::debug("audioplayer.onPlayState play_id={} tag={} state={}",
                                      ev.play_id, ev.tag, ev.state);
                           state.on_native_play_state(ev.play_id, ev.state, now_ms);
                       },
                       [&](const cdp::SeekEvent& ev) {
                           log::debug("audioplayer.onSeek play_id={} target={:.3f}s", ev.play_id,
                                      ev.target_sec);
                           state.on_seek(ev.play_id, ev.target_sec, now_ms);
                       },
                       [&](const cdp::BufferingEvent& ev) {
                           log::debug("audioplayer.onBuffering play_id={} buffering={}", ev.play_id,
                                      ev.is_buffering);
                           state.on_buffering(ev.play_id, ev.is_buffering, now_ms);
                       },
                       [&](const cdp::TrackSnapshotEvent& ev) {
                           std::optional<std::string_view> mode;
                           if (ev.playing_mode) {
                               mode = *ev.playing_mode;
                           }
                           const bool changed =
                               state.on_track_snapshot(ev.metadata, ev.redux_playing_state, mode,
                                                       ev.playing_speed, now_ms, ev.play_id);
                           if (changed && !ev.metadata.title.empty()) {
                               log::info("track: {} - {}", ev.metadata.title,
                                         ev.metadata.formatted_artists());
                           }
                       },
                   },
                   **parsed);

        return reinject;
    }

    /// Translates an inbound SMTC user control event into a `Runtime.evaluate` dispatch call.
    /// @param cmd Command emitted by Windows SMTC (runs on a WinRT thread-pool thread).
    /// @param state Shared state machine updated optimistically on seek.
    auto handle_smtc_command(const SmtcCommand& cmd, PlayerStateMachine& state) -> void {
        const std::string expr = std::visit(
            Overloaded{
                [](TransportAction action) {
                    return std::format(
                        "window.__ncmSmtcBridge && window.__ncmSmtcBridge.dispatch('{}')",
                        detail::transport_action_name(action));
                },
                [&](const SeekCommand& seek) {
                    const auto now_ms = detail::monotonic_ms();
                    std::int64_t native_target_ms = seek.position_ms;
                    std::string play_id;
                    {
                        std::scoped_lock _(state_mutex_);
                        native_target_ms = state.on_user_seek_requested(seek.position_ms, now_ms);
                        play_id = state.current_play_id();
                    }
                    const double sec = static_cast<double>(native_target_ms) / 1000.0;
                    log::debug("SMTC seek requested -> smtc={}ms native={:.3f}s (play_id={})",
                               seek.position_ms, sec, play_id);
                    return std::format(
                        "window.__ncmSmtcBridge && window.__ncmSmtcBridge.dispatch('seek', {:.6f})",
                        sec);
                },
                [](const SetShuffleCommand& shuffle) {
                    log::debug("SMTC shuffle requested -> {}", shuffle.enabled);
                    return std::format(
                        "window.__ncmSmtcBridge && window.__ncmSmtcBridge.dispatch('shuffle', {})",
                        shuffle.enabled ? "true" : "false");
                },
                [](const SetRepeatCommand& repeat) {
                    const std::string_view mode_name = detail::repeat_mode_name(repeat.mode);
                    log::debug("SMTC repeat requested -> {}", mode_name);
                    return std::format(
                        "window.__ncmSmtcBridge && window.__ncmSmtcBridge.dispatch('repeat', '{}')",
                        mode_name);
                },
                [](const SetPlaybackRateCommand& rate) {
                    log::debug("SMTC playback rate requested -> {:.3f}", rate.rate);
                    return std::format(
                        "window.__ncmSmtcBridge && window.__ncmSmtcBridge.dispatch('rate', {:.3f})",
                        rate.rate);
                },
            },
            cmd);

        const auto req = cdp::build_runtime_evaluate(next_id(), expr);
        std::scoped_lock _(ws_mutex_);
        if (active_ws_ == nullptr) {
            return;
        }
        if (auto res = active_ws_->send_text(req); !res) {
            log::warn("failed to dispatch SMTC command: {}", res.error());
        }
    }

    auto next_id() noexcept -> std::uint64_t {
        return next_cdp_id_.fetch_add(1, std::memory_order_relaxed);
    }

    AppConfig config_;
    std::atomic<bool> stop_requested_{false};
    std::atomic<std::uint64_t> next_cdp_id_{1};

    std::mutex ws_mutex_;
    cdp::WebSocketClient* active_ws_ = nullptr;
    std::mutex state_mutex_;
};

} // namespace ncm_smtc::app
