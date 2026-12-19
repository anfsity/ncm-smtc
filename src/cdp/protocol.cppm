module;

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <glaze/glaze.hpp>

export module ncm_smtc.cdp.protocol;

import ncm_smtc.core.types;

namespace ncm_smtc::cdp::detail {

constexpr glz::opts kLooseRead{.error_on_unknown_keys = false};

struct EmptyParams {};

struct AddBindingParams {
    std::string name;
};

struct EvaluateParams {
    std::string expression;
    bool returnByValue = true;
    bool awaitPromise = false;
};

struct GetPropertiesParams {
    std::string objectId;
    bool ownProperties = true;
};

struct CallFunctionOnParams {
    std::string objectId;
    std::string functionDeclaration;
    bool returnByValue = true;
};

template <typename Params>
struct CdpRequest {
    std::uint64_t id = 0;
    std::string method;
    Params params{};
};

struct RemoteObjectValue {
    std::string type;
    std::optional<std::string> objectId;
    std::optional<glz::raw_json> value;
};

struct PropertyDescriptor {
    std::string name;
    std::optional<RemoteObjectValue> value;
};

struct EvaluateResultPayload {
    std::optional<RemoteObjectValue> result;
};

struct GetPropertiesResultPayload {
    std::vector<PropertyDescriptor> result;
    std::vector<PropertyDescriptor> internalProperties;
};

struct RpcIdEnvelope {
    std::optional<std::uint64_t> id;
    std::optional<glz::raw_json> result;
};

struct BindingCallParams {
    std::string name;
    std::string payload;
};

struct ContextAuxData {
    bool isDefault = false;
};

struct ExecutionContextDesc {
    std::int64_t id = 0;
    std::optional<ContextAuxData> auxData;
};

struct ExecutionContextCreatedParams {
    std::optional<ExecutionContextDesc> context;
};

struct IncomingMessageEnvelope {
    std::optional<std::uint64_t> id;
    std::optional<std::string> method;
    std::optional<glz::raw_json> params;
};

struct PushEnvelope {
    std::string src;
    std::string name;
    glz::raw_json payload;
};

struct SnapshotPayload {
    std::string play_id;
    std::string track_id;
    std::string title;
    std::vector<std::string> artists;
    std::string album_title;
    std::string album_artist;
    std::string cover_url;
    std::int64_t duration_ms = 0;
    std::optional<int> playing_state;
    std::optional<std::string> playing_mode;
    std::optional<double> playing_speed;
};

/// Deserializes `json` into `T` while ignoring unrecognized keys.
template <typename T>
[[nodiscard]] auto read_loose(std::string_view json) -> std::expected<T, std::string> {
    T out{};
    if (const auto ec = glz::read<kLooseRead>(out, json); ec) {
        return std::unexpected(glz::format_error(ec, json));
    }
    return out;
}

/// Serializes a CDP JSON-RPC request frame.
/// e.g. build_request(1, "Runtime.enable", {}) -> {"id":1,"method":"Runtime.enable","params":{}}
template <typename Params>
auto build_request(std::uint64_t id, std::string_view method, Params params) -> std::string {
    CdpRequest<Params> req{
        .id = id,
        .method = std::string(method),
        .params = std::move(params),
    };
    return glz::write_json(req).value_or("{}");
}

} // namespace ncm_smtc::cdp::detail

export namespace ncm_smtc::cdp {

/// Single target entry returned by CEF `GET /json/list`.
struct CdpTarget {
    std::string id;
    std::string type;
    std::string title;
    std::string url;
    std::string webSocketDebuggerUrl;
};

/// Named payload emitted by `bootstrap.js` for `audioplayer.onLoad`.
struct AudioLoadEvent {
    std::string play_id;
    double duration_sec = 0.0;
};

/// Named payload emitted by `bootstrap.js` for `audioplayer.onPlayProgress`.
struct PlayProgressEvent {
    std::string play_id;
    double position_sec = 0.0;
    double buffered_ratio = 0.0;
};

/// Named payload emitted by `bootstrap.js` for `audioplayer.onPlayState`.
struct NativePlayStateEvent {
    std::string play_id;
    std::string tag;
    int state = 0;
};

/// Named payload emitted by `bootstrap.js` for `audioplayer.onSeek`.
struct SeekEvent {
    std::string play_id;
    double target_sec = 0.0;
};

/// Named payload emitted by `bootstrap.js` for `audioplayer.onBuffering`.
struct BufferingEvent {
    std::string play_id;
    bool is_buffering = false;
};

/// Deduplicated track and playback snapshot emitted by `bootstrap.js` on Redux store updates.
struct TrackSnapshotEvent {
    std::string play_id;
    TrackMetadata metadata;
    std::optional<int> redux_playing_state;
    std::optional<std::string> playing_mode;
    std::optional<double> playing_speed;
};

/// Emitted when CDP reports a new default execution context (page reload / navigation).
struct RendererReloadedEvent {
    std::int64_t context_id = 0;
};

using BridgeEvent = std::variant<AudioLoadEvent, PlayProgressEvent, NativePlayStateEvent, SeekEvent,
                                 BufferingEvent, TrackSnapshotEvent, RendererReloadedEvent>;

/// Matched JSON-RPC reply envelope containing the raw `result` JSON object.
struct RpcResponse {
    std::uint64_t id = 0;
    std::string result_json;
};

} // namespace ncm_smtc::cdp

namespace ncm_smtc::cdp::detail {

using EventDecoder = auto (*)(std::string_view) -> std::expected<BridgeEvent, std::string>;

struct EventRoute {
    std::string_view name;
    EventDecoder decode = nullptr;
};

/// Decodes a named-field JSON object directly into `Event` using `kLooseRead`, tolerating extra
/// or omitted fields across NetEase minor versions.
template <typename Event>
auto decode_struct_event(std::string_view body) -> std::expected<BridgeEvent, std::string> {
    auto parsed = read_loose<Event>(body);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }
    return BridgeEvent{std::move(*parsed)};
}

/// Decodes Redux snapshot JSON object -> `TrackSnapshotEvent`.
auto decode_snapshot(std::string_view body) -> std::expected<BridgeEvent, std::string> {
    auto snap = read_loose<SnapshotPayload>(body);
    if (!snap) {
        return std::unexpected(snap.error());
    }
    return BridgeEvent{TrackSnapshotEvent{
        .play_id = std::move(snap->play_id),
        .metadata =
            TrackMetadata{
                .track_id = std::move(snap->track_id),
                .title = std::move(snap->title),
                .artists = std::move(snap->artists),
                .album_title = std::move(snap->album_title),
                .album_artist = std::move(snap->album_artist),
                .cover_url = std::move(snap->cover_url),
                .duration_ms = snap->duration_ms,
            },
        .redux_playing_state = snap->playing_state,
        .playing_mode = std::move(snap->playing_mode),
        .playing_speed = snap->playing_speed,
    }};
}

constexpr std::array<EventRoute, 6> kEventRoutes{{
    {"audioplayer.onPlayProgress", &decode_struct_event<PlayProgressEvent>},
    {"audioplayer.onLoad", &decode_struct_event<AudioLoadEvent>},
    {"audioplayer.onPlayState", &decode_struct_event<NativePlayStateEvent>},
    {"audioplayer.onSeek", &decode_struct_event<SeekEvent>},
    {"audioplayer.onBuffering", &decode_struct_event<BufferingEvent>},
    {"redux.snapshot", &decode_snapshot},
}};

} // namespace ncm_smtc::cdp::detail

export namespace ncm_smtc::cdp {

/// Parses the JSON array returned by CEF `GET /json/list` into `CdpTarget` entries.
/// @param json_body Raw HTTP response body from `/json/list`.
[[nodiscard]] auto parse_targets(std::string_view json_body)
    -> std::expected<std::vector<CdpTarget>, std::string> {
    return detail::read_loose<std::vector<CdpTarget>>(json_body);
}

/// Picks NetEase's main renderer page (`orpheus://orpheus/pub/app.html`), falling back to the
/// first non-transient debuggable `page` target (skipping empty URLs, `about:blank`, and
/// `start.html` launcher pages) if `app.html` is absent.
/// @param targets Parsed targets from `/json/list`.
[[nodiscard]] auto select_main_page(std::span<const CdpTarget> targets)
    -> std::optional<CdpTarget> {
    const auto is_page = [](const CdpTarget& t) {
        return t.type == "page" && !t.webSocketDebuggerUrl.empty();
    };
    const auto is_transient = [](const CdpTarget& t) {
        return t.url.empty() || t.url == "about:blank" ||
               t.url.find("/start.html") != std::string::npos;
    };
    if (const auto it = std::ranges::find_if(targets,
                                             [&](const CdpTarget& t) {
                                                 return is_page(t) &&
                                                        t.url.find("app.html") != std::string::npos;
                                             });
        it != targets.end()) {
        return *it;
    }
    if (const auto it = std::ranges::find_if(
            targets, [&](const CdpTarget& t) { return is_page(t) && !is_transient(t); });
        it != targets.end()) {
        return *it;
    }
    return std::nullopt;
}

/// Builds a `Runtime.enable` CDP request.
/// @param id Monotonic JSON-RPC request ID.
auto build_runtime_enable(std::uint64_t id) -> std::string {
    return detail::build_request(id, "Runtime.enable", detail::EmptyParams{});
}

/// Builds a `Runtime.addBinding` CDP request exposing `window.<binding_name>(payload)` in JS.
/// @param id Monotonic JSON-RPC request ID.
/// @param binding_name Global JS callback name to register.
auto build_add_binding(std::uint64_t id, std::string_view binding_name) -> std::string {
    return detail::build_request(id, "Runtime.addBinding",
                                 detail::AddBindingParams{.name = std::string(binding_name)});
}

/// Builds a `Runtime.evaluate` CDP request.
/// @param id Monotonic JSON-RPC request ID.
/// @param expression JavaScript source to evaluate in the page context.
/// @param await_promise Wait for returned Promise resolution when true.
/// @param return_by_value Return JSON value instead of a RemoteObject handle when true.
auto build_runtime_evaluate(std::uint64_t id, std::string_view expression,
                            bool await_promise = false, bool return_by_value = true)
    -> std::string {
    return detail::build_request(id, "Runtime.evaluate",
                                 detail::EvaluateParams{
                                     .expression = std::string(expression),
                                     .returnByValue = return_by_value,
                                     .awaitPromise = await_promise,
                                 });
}

/// Builds a `Runtime.getProperties` CDP request for inspecting RemoteObject fields or `[[Scopes]]`.
/// @param id Monotonic JSON-RPC request ID.
/// @param object_id RemoteObject ID from a prior CDP response.
/// @param own_properties Restrict results to own properties when true.
auto build_get_properties(std::uint64_t id, std::string_view object_id, bool own_properties = true)
    -> std::string {
    return detail::build_request(id, "Runtime.getProperties",
                                 detail::GetPropertiesParams{
                                     .objectId = std::string(object_id),
                                     .ownProperties = own_properties,
                                 });
}

/// Builds a `Runtime.callFunctionOn` CDP request invoking `function_declaration` with `this` bound
/// to `object_id`.
/// @param id Monotonic JSON-RPC request ID.
/// @param object_id Target RemoteObject ID.
/// @param function_declaration JavaScript function expression.
auto build_call_function_on(std::uint64_t id, std::string_view object_id,
                            std::string_view function_declaration) -> std::string {
    return detail::build_request(id, "Runtime.callFunctionOn",
                                 detail::CallFunctionOnParams{
                                     .objectId = std::string(object_id),
                                     .functionDeclaration = std::string(function_declaration),
                                     .returnByValue = true,
                                 });
}

/// Extracts `{id, result_json}` if `raw_json` is a JSON-RPC reply; returns nullopt for events.
/// e.g. `{"id":4,"result":{"result":{"objectId":"o1"}}}` -> RpcResponse{.id=4, ...}
/// @param raw_json Raw WebSocket text frame.
[[nodiscard]] auto try_parse_rpc_response(std::string_view raw_json) -> std::optional<RpcResponse> {
    auto env = detail::read_loose<detail::RpcIdEnvelope>(raw_json);
    if (!env || !env->id) {
        return std::nullopt;
    }
    return RpcResponse{
        .id = *env->id,
        .result_json = env->result ? std::move(env->result->str) : std::string{},
    };
}

/// Extracts `result.objectId` from a `Runtime.evaluate` / `Runtime.callFunctionOn` result object.
/// @param result_json Raw JSON of the RPC `result` field.
[[nodiscard]] auto extract_remote_object_id(std::string_view result_json)
    -> std::optional<std::string> {
    auto payload = detail::read_loose<detail::EvaluateResultPayload>(result_json);
    if (!payload || !payload->result || !payload->result->objectId) {
        return std::nullopt;
    }
    return std::move(*payload->result->objectId);
}

/// Extracts a boolean `result.value` from a `Runtime.evaluate` / `Runtime.callFunctionOn` result.
/// @param result_json Raw JSON of the RPC `result` field.
[[nodiscard]] auto extract_remote_bool(std::string_view result_json) -> std::optional<bool> {
    auto payload = detail::read_loose<detail::EvaluateResultPayload>(result_json);
    if (!payload || !payload->result || !payload->result->value) {
        return std::nullopt;
    }
    bool flag = false;
    if (glz::read_json(flag, payload->result->value->str)) {
        return std::nullopt;
    }
    return flag;
}

/// Finds a named entry in `internalProperties` (e.g. `"[[Scopes]]"`) and returns its `objectId`.
/// @param result_json Raw JSON of a `Runtime.getProperties` `result` field.
/// @param property_name Internal property name to match.
[[nodiscard]] auto find_internal_property_object_id(std::string_view result_json,
                                                    std::string_view property_name)
    -> std::optional<std::string> {
    auto payload = detail::read_loose<detail::GetPropertiesResultPayload>(result_json);
    if (!payload) {
        return std::nullopt;
    }
    const auto it = std::ranges::find_if(
        payload->internalProperties, [property_name](const detail::PropertyDescriptor& prop) {
            return prop.name == property_name && prop.value && prop.value->objectId;
        });
    if (it == payload->internalProperties.end()) {
        return std::nullopt;
    }
    return std::move(*it->value->objectId);
}

/// Collects non-empty `objectId` strings from a `Runtime.getProperties` `result` array.
/// @param result_json Raw JSON of a `Runtime.getProperties` `result` field.
auto list_property_object_ids(std::string_view result_json) -> std::vector<std::string> {
    std::vector<std::string> out;
    auto payload = detail::read_loose<detail::GetPropertiesResultPayload>(result_json);
    if (!payload) {
        return out;
    }
    for (auto& prop : payload->result) {
        if (prop.value && prop.value->objectId && !prop.value->objectId->empty()) {
            out.push_back(std::move(*prop.value->objectId));
        }
    }
    return out;
}

/// Decodes an inbound CDP WebSocket frame into a typed `BridgeEvent`, handling both
/// `Runtime.executionContextCreated` (default page context reloads) and `Runtime.bindingCalled`
/// envelopes routed through `kEventRoutes`. Returns nullopt for unrelated CDP messages.
/// e.g. Runtime.bindingCalled("audioplayer.onSeek", {"play_id":"p","target_sec":60}) -> SeekEvent
/// @param raw_json Raw JSON frame received from the CDP WebSocket.
/// @param expected_binding_name Binding name registered via `Runtime.addBinding`.
[[nodiscard]] auto parse_cdp_message(std::string_view raw_json,
                                     std::string_view expected_binding_name = "__ncmSmtcPush")
    -> std::expected<std::optional<BridgeEvent>, std::string> {
    auto env = detail::read_loose<detail::IncomingMessageEnvelope>(raw_json);
    if (!env) {
        return std::unexpected(env.error());
    }
    if (!env->method || !env->params) {
        return std::nullopt;
    }

    if (*env->method == "Runtime.executionContextCreated") {
        auto ctx = detail::read_loose<detail::ExecutionContextCreatedParams>(env->params->str);
        if (!ctx) {
            return std::unexpected(ctx.error());
        }
        if (ctx->context && ctx->context->auxData && ctx->context->auxData->isDefault) {
            return std::optional<BridgeEvent>{
                RendererReloadedEvent{.context_id = ctx->context->id}};
        }
        return std::nullopt;
    }

    if (*env->method != "Runtime.bindingCalled") {
        return std::nullopt;
    }

    auto binding = detail::read_loose<detail::BindingCallParams>(env->params->str);
    if (!binding) {
        return std::unexpected(binding.error());
    }
    if (binding->name != expected_binding_name) {
        return std::nullopt;
    }

    auto push = detail::read_loose<detail::PushEnvelope>(binding->payload);
    if (!push) {
        return std::unexpected(push.error());
    }

    const auto route =
        std::ranges::find(detail::kEventRoutes, push->name, &detail::EventRoute::name);
    if (route == detail::kEventRoutes.end()) {
        return std::nullopt;
    }

    auto decoded = route->decode(push->payload.str);
    if (!decoded) {
        return std::unexpected(decoded.error());
    }
    return std::optional<BridgeEvent>{std::move(*decoded)};
}

} // namespace ncm_smtc::cdp
