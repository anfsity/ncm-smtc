#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include <boost/ut.hpp>

import ncm_smtc.cdp.protocol;
import ncm_smtc.core.types;

auto register_cdp_protocol_tests() -> void {
    using namespace boost::ut;
    using namespace ncm_smtc;
    using namespace ncm_smtc::cdp;

    suite<"cdp_protocol"> _ = [] {
        "parses /json/list targets and selects app.html main page"_test = [] {
            constexpr std::string_view kTargetsJson = R"JSON([
              {
                "id": "worker-1",
                "type": "service_worker",
                "title": "sw",
                "url": "orpheus://orpheus/sw.js",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/worker-1"
              },
              {
                "id": "desktop-lyrics",
                "type": "page",
                "title": "Desktop Lyrics",
                "url": "orpheus://orpheus/pub/lyrics.html",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/lyrics"
              },
              {
                "id": "main-page",
                "type": "page",
                "title": "网易云音乐",
                "url": "orpheus://orpheus/pub/app.html",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/main-page",
                "description": ""
              }
            ])JSON";

            const auto targets = parse_targets(kTargetsJson);
            expect(targets.has_value());
            expect(targets->size() == 3_u);

            const auto main_page = select_main_page(*targets);
            expect(main_page.has_value());
            expect(main_page->id == std::string{"main-page"});
            expect(main_page->webSocketDebuggerUrl ==
                   std::string{"ws://127.0.0.1:19222/devtools/page/main-page"});
        };

        "skips transient startup and blank pages when selecting main page"_test = [] {
            constexpr std::string_view kStartupOnlyJson = R"JSON([
              {
                "id": "blank",
                "type": "page",
                "title": "",
                "url": "about:blank",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/blank"
              },
              {
                "id": "empty",
                "type": "page",
                "title": "",
                "url": "",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/empty"
              },
              {
                "id": "launcher",
                "type": "page",
                "title": "",
                "url": "orpheus://native/start.html?action=autorun",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/launcher"
              }
            ])JSON";
            const auto startup_targets = parse_targets(kStartupOnlyJson);
            expect(startup_targets.has_value());
            expect(!select_main_page(*startup_targets).has_value());

            constexpr std::string_view kStartupAndAppJson = R"JSON([
              {
                "id": "launcher",
                "type": "page",
                "title": "",
                "url": "orpheus://native/start.html?action=autorun",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/launcher"
              },
              {
                "id": "app",
                "type": "page",
                "title": "网易云音乐",
                "url": "orpheus://orpheus/pub/app.html",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/app"
              }
            ])JSON";
            const auto app_targets = parse_targets(kStartupAndAppJson);
            expect(app_targets.has_value());
            const auto selected_app = select_main_page(*app_targets);
            expect(selected_app.has_value());
            expect(selected_app->id == std::string{"app"});

            constexpr std::string_view kFallbackMainJson = R"JSON([
              {
                "id": "launcher",
                "type": "page",
                "title": "",
                "url": "orpheus://native/start.html",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/launcher"
              },
              {
                "id": "alt-main",
                "type": "page",
                "title": "网易云音乐",
                "url": "orpheus://orpheus/pub/main.html",
                "webSocketDebuggerUrl": "ws://127.0.0.1:19222/devtools/page/alt-main"
              }
            ])JSON";
            const auto fallback_targets = parse_targets(kFallbackMainJson);
            expect(fallback_targets.has_value());
            const auto selected_fallback = select_main_page(*fallback_targets);
            expect(selected_fallback.has_value());
            expect(selected_fallback->id == std::string{"alt-main"});
        };

        "parses named audioplayer.onLoad event and ignores extra future fields"_test = [] {
            constexpr std::string_view kMsg = R"JSON({
              "method": "Runtime.bindingCalled",
              "params": {
                "name": "__ncmSmtcPush",
                "payload": "{\"src\":\"native\",\"name\":\"audioplayer.onLoad\",\"payload\":{\"play_id\":\"20261214_play_1\",\"duration_sec\":194.01920833333332,\"future_field\":42}}"
              }
            })JSON";

            const auto parsed = parse_cdp_message(kMsg);
            expect(parsed.has_value());
            expect(parsed->has_value());
            expect(std::holds_alternative<AudioLoadEvent>(**parsed));
            const auto& ev = std::get<AudioLoadEvent>(**parsed);
            expect(ev.play_id == std::string{"20261214_play_1"});
            expect(ev.duration_sec > 194.01 && ev.duration_sec < 194.03);
        };

        "parses named audioplayer.onPlayProgress, onPlayState, onSeek, and onBuffering"_test = [] {
            constexpr std::string_view kProgress = R"JSON({
              "method": "Runtime.bindingCalled",
              "params": {
                "name": "__ncmSmtcPush",
                "payload": "{\"src\":\"native\",\"name\":\"audioplayer.onPlayProgress\",\"payload\":{\"play_id\":\"pid-1\",\"position_sec\":60.496,\"buffered_ratio\":0.3367}}"
              }
            })JSON";
            const auto prog = parse_cdp_message(kProgress);
            expect(prog.has_value() && prog->has_value());
            const auto& pe = std::get<PlayProgressEvent>(**prog);
            expect(pe.play_id == std::string{"pid-1"});
            expect(pe.position_sec > 60.49 && pe.position_sec < 60.50);
            expect(pe.buffered_ratio > 0.33 && pe.buffered_ratio < 0.34);

            constexpr std::string_view kState = R"JSON({
              "method": "Runtime.bindingCalled",
              "params": {
                "name": "__ncmSmtcPush",
                "payload": "{\"src\":\"native\",\"name\":\"audioplayer.onPlayState\",\"payload\":{\"play_id\":\"pid-1\",\"tag\":\"pause\",\"state\":2,\"extra\":true}}"
              }
            })JSON";
            const auto st = parse_cdp_message(kState);
            expect(st.has_value() && st->has_value());
            const auto& se = std::get<NativePlayStateEvent>(**st);
            expect(se.play_id == std::string{"pid-1"});
            expect(se.state == 2_i);

            constexpr std::string_view kSeek = R"JSON({
              "method": "Runtime.bindingCalled",
              "params": {
                "name": "__ncmSmtcPush",
                "payload": "{\"src\":\"native\",\"name\":\"audioplayer.onSeek\",\"payload\":{\"play_id\":\"pid-1\",\"target_sec\":60.0,\"extra_arg\":99}}"
              }
            })JSON";
            const auto sk = parse_cdp_message(kSeek);
            expect(sk.has_value() && sk->has_value());
            const auto& ske = std::get<SeekEvent>(**sk);
            expect(ske.target_sec == 60.0_d);

            constexpr std::string_view kBuf = R"JSON({
              "method": "Runtime.bindingCalled",
              "params": {
                "name": "__ncmSmtcPush",
                "payload": "{\"src\":\"native\",\"name\":\"audioplayer.onBuffering\",\"payload\":{\"play_id\":\"pid-1\",\"is_buffering\":true}}"
              }
            })JSON";
            const auto bf = parse_cdp_message(kBuf);
            expect(bf.has_value() && bf->has_value());
            const auto& bfe = std::get<BufferingEvent>(**bf);
            expect(bfe.is_buffering);
        };

        "detects default Runtime.executionContextCreated reloads and ignores isolated worlds"_test =
            [] {
                constexpr std::string_view kDefaultCtx = R"JSON({
                  "method": "Runtime.executionContextCreated",
                  "params": {
                    "context": {
                      "id": 7,
                      "origin": "orpheus://orpheus",
                      "auxData": { "isDefault": true, "type": "default" }
                    }
                  }
                })JSON";
                const auto reloaded = parse_cdp_message(kDefaultCtx);
                expect(reloaded.has_value() && reloaded->has_value());
                expect(std::holds_alternative<RendererReloadedEvent>(**reloaded));
                expect(std::get<RendererReloadedEvent>(**reloaded).context_id == 7_l);

                constexpr std::string_view kIsolatedCtx = R"JSON({
                  "method": "Runtime.executionContextCreated",
                  "params": {
                    "context": {
                      "id": 8,
                      "auxData": { "isDefault": false, "type": "isolated" }
                    }
                  }
                })JSON";
                const auto ignored = parse_cdp_message(kIsolatedCtx);
                expect(ignored.has_value() && !ignored->has_value());
            };

        "parses redux.snapshot with play_id and CJK/Japanese UTF-8 metadata"_test = [] {
            constexpr std::string_view kSnap = R"JSON({
              "method": "Runtime.bindingCalled",
              "params": {
                "name": "__ncmSmtcPush",
                "payload": "{\"src\":\"redux\",\"name\":\"redux.snapshot\",\"payload\":{\"play_id\":\"123456_ABC\",\"track_id\":\"123456\",\"title\":\"前前前世\",\"artists\":[\"そらる\",\"まふまふ\"],\"album_title\":\"After the Rain\",\"album_artist\":\"\",\"cover_url\":\"https://p1.music.126.net/cover.jpg?param=512y512\",\"duration_ms\":194019,\"playing_state\":2,\"playing_mode\":\"playRandom\",\"playing_speed\":1.0}}"
              }
            })JSON";

            const auto parsed = parse_cdp_message(kSnap);
            expect(parsed.has_value() && parsed->has_value());
            const auto& snap = std::get<TrackSnapshotEvent>(**parsed);
            expect(snap.play_id == std::string{"123456_ABC"});
            expect(snap.metadata.track_id == std::string{"123456"});
            expect(snap.metadata.title == std::string{"前前前世"});
            expect(snap.metadata.artists.size() == 2_u);
            expect(snap.metadata.formatted_artists() == std::string{"そらる / まふまふ"});
            expect(snap.metadata.cover_url ==
                   std::string{"https://p1.music.126.net/cover.jpg?param=512y512"});
            expect(snap.metadata.duration_ms == 194019_l);
            expect(snap.redux_playing_state.has_value() && *snap.redux_playing_state == 2_i);
            expect(snap.playing_mode.has_value() &&
                   *snap.playing_mode == std::string{"playRandom"});
            expect(snap.playing_speed.has_value() && *snap.playing_speed == 1.0_d);
        };

        "ignores unrelated CDP events and non-matching binding names"_test = [] {
            constexpr std::string_view kConsole =
                R"JSON({"method":"Runtime.consoleAPICalled","params":{"type":"log"}})JSON";
            const auto r1 = parse_cdp_message(kConsole);
            expect(r1.has_value() && !r1->has_value());

            constexpr std::string_view kOtherBinding =
                R"JSON({"method":"Runtime.bindingCalled","params":{"name":"other","payload":"{}"}})JSON";
            const auto r2 = parse_cdp_message(kOtherBinding);
            expect(r2.has_value() && !r2->has_value());
        };

        "builds valid CDP requests and parses RPC responses"_test = [] {
            const auto enable = build_runtime_enable(1);
            expect(enable.find("\"Runtime.enable\"") != std::string::npos);

            const auto bind = build_add_binding(2, "__ncmSmtcPush");
            expect(bind.find("\"Runtime.addBinding\"") != std::string::npos);
            expect(bind.find("__ncmSmtcPush") != std::string::npos);

            const auto eval = build_runtime_evaluate(3, "1+1");
            expect(eval.find("\"Runtime.evaluate\"") != std::string::npos);

            const auto resp = try_parse_rpc_response(
                R"JSON({"id":42,"result":{"result":{"type":"function","objectId":"obj-1"}}})JSON");
            expect(resp.has_value());
            expect(resp->id == 42_u);
            const auto obj_id = extract_remote_object_id(resp->result_json);
            expect(obj_id.has_value() && *obj_id == std::string{"obj-1"});

            const auto scopes_id = find_internal_property_object_id(
                R"JSON({
                  "result": [
                    {"name": "length", "value": {"type": "number", "value": 2}},
                    {"name": "name", "value": {"type": "string", "value": "registerCall"}},
                    {"name": "prototype", "value": {"type": "object", "objectId": "proto-1"}}
                  ],
                  "internalProperties": [
                    {"name": "[[Scopes]]", "value": {"type": "object", "objectId": "scopes-9"}}
                  ]
                })JSON",
                "[[Scopes]]");
            expect(scopes_id.has_value() && *scopes_id == std::string{"scopes-9"});

            const auto prop_ids = list_property_object_ids(
                R"JSON({
                  "result": [
                    {"name": "n", "value": {"type": "number", "value": 42}},
                    {"name": "s", "value": {"type": "string", "value": "hello"}},
                    {"name": "t", "value": {"type": "function", "objectId": "obj-t"}}
                  ]
                })JSON");
            expect(prop_ids.size() == 1_u);
            expect(prop_ids[0] == std::string{"obj-t"});

            expect(extract_remote_bool(R"JSON({"result":{"type":"boolean","value":true}})JSON") ==
                   true);
            expect(extract_remote_bool(R"JSON({"result":{"type":"boolean","value":false}})JSON") ==
                   false);
            expect(!extract_remote_bool(R"JSON({"result":{"type":"number","value":1}})JSON")
                        .has_value());
        };

        "round-trips UTF-8 and UTF-16 including CJK and supplementary planes"_test = [] {
            const std::string sample = "前前前世 - そらる / まふまふ 🎵";
            const std::wstring wide = utf8_to_utf16(sample);
            expect(utf16_to_utf8(wide) == sample);
        };

        "dispatches SmtcCommand sum type exhaustively via Overloaded"_test = [] {
            static_assert(std::is_trivially_copyable_v<SmtcCommand>);

            const auto describe = [](const SmtcCommand& cmd) -> std::string {
                return std::visit(Overloaded{
                                      [](TransportAction action) -> std::string {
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
                                          return "";
                                      },
                                      [](const SeekCommand& s) -> std::string {
                                          return "seek:" + std::to_string(s.position_ms);
                                      },
                                      [](const SetShuffleCommand& s) -> std::string {
                                          return s.enabled ? "shuffle:on" : "shuffle:off";
                                      },
                                      [](const SetRepeatCommand& r) -> std::string {
                                          return r.mode == RepeatMode::Track ? "repeat:track"
                                                                             : "repeat:other";
                                      },
                                      [](const SetPlaybackRateCommand& r) -> std::string {
                                          return r.rate > 1.0 ? "rate:fast" : "rate:normal";
                                      },
                                  },
                                  cmd);
            };

            expect(describe(TransportAction::Play) == std::string{"play"});
            expect(describe(TransportAction::Previous) == std::string{"prev"});
            expect(describe(SeekCommand{.position_ms = 42000}) == std::string{"seek:42000"});
            expect(describe(SetShuffleCommand{.enabled = true}) == std::string{"shuffle:on"});
            expect(describe(SetRepeatCommand{.mode = RepeatMode::Track}) ==
                   std::string{"repeat:track"});
            expect(describe(SetPlaybackRateCommand{.rate = 1.5}) == std::string{"rate:fast"});
        };
    };
}
