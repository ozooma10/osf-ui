#include "Bridge/MessageBridge.h"

#include <atomic>

#include "Core/GameSession.h"
#include "Core/StringUtil.h"
#include "Core/Version.h"
#include "Core/Ids.h"
#include "Core/Log.h"
#include "Core/Json.h"

namespace OSFUI
{
	namespace
	{
		constexpr std::size_t kMaxRequestIdLength = 64;

		// Echoes truncate on a UTF-8 codepoint boundary.
		constexpr std::size_t kMaxEndpointNameLength = 128;

		// Pre-hello; oldest dropped on overflow.
		constexpr std::size_t kMaxQueuedEventsPerView = 64;

		constexpr std::size_t kMaxPendingRequestsPerView = 64;

		// Process-wide so a late answer can never settle a request on a recreated bridge.
		std::atomic<std::uint64_t> g_nextDeferToken{ 1 };

		[[nodiscard]] std::string_view BoundedEchoView(std::string_view a_s, std::size_t a_limit = kMaxEndpointNameLength)
		{
			return a_s.substr(0, StringUtil::Utf8TruncateLen(a_s, a_limit));
		}

		[[nodiscard]] std::string BoundedEcho(std::string_view a_s, std::size_t a_limit = kMaxEndpointNameLength)
		{
			return std::string{ BoundedEchoView(a_s, a_limit) };
		}

		[[nodiscard]] std::string OwnerQualifiedEndpoint(std::string_view a_sourceViewId, std::string_view a_name)
		{
			const auto mod = Ids::ModOf(a_sourceViewId);
			if (mod.empty()) return {};
			return std::format("{}.{}", mod, a_name);
		}

		class ScopeExit
		{
		public:
			explicit ScopeExit(std::function<void()> a_fn) : m_fn(std::move(a_fn)) {}
			~ScopeExit() { m_fn(); }

			ScopeExit(const ScopeExit&) = delete;
			ScopeExit& operator=(const ScopeExit&) = delete;

		private:
			std::function<void()> m_fn;
		};

		// Trace pushes here; replies are included in the request trace.
		bool IsTracedState(std::string_view a_key)
		{
			return a_key == "views";
		}
	}

	MessageBridge::MessageBridge(SendFn a_send) :
		m_send(std::move(a_send))
	{}

	void MessageBridge::RegisterSend(std::string a_name, SendHandler a_handler)
	{
		if (m_requests.contains(a_name)) {
			REX::WARN("MessageBridge: [content] refused send endpoint '{}' — name already registered", a_name);
			return;
		}
		m_sends[std::move(a_name)] = std::move(a_handler);
	}

	bool MessageBridge::RegisterRequest(std::string a_name, RequestHandler a_handler)
	{
		if (m_sends.contains(a_name)) {
			REX::WARN("MessageBridge: [content] refused request endpoint '{}' — name already registered", a_name);
			return false;
		}
		// BridgeApi rejects duplicate registrations; internal handlers can be replaced.
		m_requests[std::move(a_name)] = std::move(a_handler);
		return true;
	}

	void MessageBridge::RemoveEndpoint(const std::string& a_name)
	{
		m_sends.erase(a_name);
		m_requests.erase(a_name);
	}

	void MessageBridge::SetEndpointFallback(FallbackProbe a_probe, FallbackHandler a_send, FallbackHandler a_request)
	{
		m_fallbackProbe = std::move(a_probe);
		m_fallbackSend = std::move(a_send);
		m_fallbackRequest = std::move(a_request);
	}

	void MessageBridge::HandleWebMessage(std::string_view a_viewId, std::string_view a_json)
	{
		m_currentSource = std::string(a_viewId);
		m_currentRequestId.clear();
		m_currentName.clear();
		m_settled = false;
		m_inMessage = true;
		m_sendDelivered = false;
		m_trace.clear();

		// Reset on exit so a later Respond/Reject cannot settle an abandoned request.
		const ScopeExit cleanup([this] {
			m_inMessage = false;
			if (Log::DebugEnabled()) {
				const auto result = m_trace.empty() ? std::string_view{ "(nothing)" } : std::string_view{ m_trace };
				if (m_sendDelivered) {
					REX::TRACE("MessageBridge: '{}' from view '{}' -> {}", m_currentName, m_currentSource, result);
				} else {
					REX::DEBUG("MessageBridge: '{}' from view '{}' -> {}", m_currentName, m_currentSource, result);
				}
			}
			m_currentSource.clear();
			m_currentRequestId.clear();
			m_currentName.clear();
			m_settled = false;
			m_sendDelivered = false;
			m_trace.clear();
		});

		const auto msg = Json::Parse(a_json);
		if (!msg || !msg->is_object()) {
			// No correlation id: report via logs and the view console.
			RejectInvalid(a_viewId, "malformed message");
			return;
		}

		const auto kindIt = msg->find("kind");
		if (kindIt == msg->end() || !kindIt->is_string()) {
			RejectInvalid(a_viewId, "kind is required and must be a string");
			return;
		}
		const auto& kind = kindIt->get_ref<const std::string&>();
		const auto nameIt = msg->find("name");
		if (nameIt == msg->end() || !nameIt->is_string()) {
			RejectInvalid(a_viewId, "name is required and must be a string", { { "kind", BoundedEcho(kind) } });
			return;
		}
		const auto& rawName = nameIt->get_ref<const std::string&>();
		const auto name = BoundedEcho(rawName);
		m_currentName = name;

		if (kind != "send" && kind != "request") {
			RejectInvalid(a_viewId, "kind must be \"send\" or \"request\"", { { "kind", BoundedEcho(kind) }, { "name", name } });
			return;
		}
		if (rawName.empty() || rawName.size() > kMaxEndpointNameLength) {
			RejectInvalid(a_viewId, std::format("name is required and must be at most {} bytes", kMaxEndpointNameLength), { { "kind", kind } });
			return;
		}

		// Keep routing fields outside the payload so page data cannot overwrite them.
		const auto payloadIt = msg->find("payload");
		if (payloadIt == msg->end() || !payloadIt->is_object()) {
			RejectInvalid(a_viewId, "payload is required and must be an object", { { "kind", kind }, { "name", name } });
			return;
		}
		const auto& payload = *payloadIt;

		const auto idIt = msg->find("id");

		if (kind == "send") {
			if (idIt != msg->end()) {
				RejectInvalid(a_viewId, "send messages carry no id — use a request", { { "name", name } });
				return;
			}
			m_sendDelivered = DispatchSend(name, payload);
			return;
		}

		if (idIt == msg->end() || !idIt->is_string()) {
			RejectInvalid(a_viewId, "requests carry a string id", { { "name", name } });
			return;
		}
		const auto& id = idIt->get_ref<const std::string&>();
		if (id.empty() || id.size() > kMaxRequestIdLength) {
			RejectInvalid(a_viewId, std::format("request id must be 1-{} characters", kMaxRequestIdLength), { { "name", name } });
			return;
		}
		DispatchRequest(name, id, payload);
	}

	MessageBridge::ResolvedEndpoint MessageBridge::ResolveEndpoint(const std::string& a_name) const
	{
		for (const auto& candidate : { OwnerQualifiedEndpoint(m_currentSource, a_name), a_name }) {
			if (candidate.empty()) continue;
			if (m_sends.contains(candidate)) return { candidate, FallbackEndpointKind::kSend, false };
			if (m_requests.contains(candidate)) return { candidate, FallbackEndpointKind::kRequest, false };
			if (m_fallbackProbe) {
				const auto kind = m_fallbackProbe(m_currentSource, candidate);
				if (kind != FallbackEndpointKind::kNone) return { candidate, kind, true };
			}
		}
		return {};
	}

	bool MessageBridge::DispatchSend(const std::string& a_name, const nlohmann::json& a_payload)
	{
		if (a_name == "osfui.hello") {
			HandleHello(m_currentSource);
			NoteTracedReply("ready+state");
			return true;
		}
		const auto endpoint = ResolveEndpoint(a_name);
		if (endpoint.kind == FallbackEndpointKind::kRequest) {
			ReportProtocolFault(m_currentSource, "wrong-endpoint-kind", "use request() for this endpoint", { { "name", a_name } });
			NoteTracedReply("wrong-endpoint-kind");
			return false;
		}
		if (endpoint.kind == FallbackEndpointKind::kSend) {
			if (endpoint.fallback) {
				if (m_fallbackSend) m_fallbackSend(endpoint.name, a_payload, *this);
			} else m_sends.at(endpoint.name)(a_payload, *this);
			return true;
		}
		WarnUnknownEndpointOnce(a_name, "dropped send");
		ReportProtocolFault(m_currentSource, "unknown-endpoint", "no such endpoint", { { "name", a_name } });
		NoteTracedReply("unknown-endpoint");
		return false;
	}

	void MessageBridge::DispatchRequest(const std::string& a_name, const std::string& a_id, const nlohmann::json& a_payload)
	{
		m_currentRequestId = a_id;
		const auto endpoint = ResolveEndpoint(a_name);
		if (endpoint.kind == FallbackEndpointKind::kSend) {
			Reject("wrong-endpoint-kind", "use send() for this endpoint");
			return;
		}
		if (endpoint.kind == FallbackEndpointKind::kNone) {
			WarnUnknownEndpointOnce(a_name, "rejected request");
			Reject("unknown-endpoint", "no such endpoint");
			return;
		}
		const auto owned = std::ranges::count_if(m_pending, [&](const auto& item) {
			return item.second.view == m_currentSource;
		});
		if (owned >= kMaxPendingRequestsPerView) {
			REX::WARN("MessageBridge: [content] view '{}' has {} requests in flight — refusing '{}'", m_currentSource, owned, a_name);
			Reject("request-capacity", "too many requests are already in flight for this view");
			return;
		}
		if (endpoint.fallback) {
			if (m_fallbackRequest) m_fallbackRequest(endpoint.name, a_payload, *this);
		} else m_requests.at(endpoint.name)(a_payload, *this);
		if (!m_settled) {
			REX::ERROR("MessageBridge: request endpoint '{}' returned without settling", a_name);
			Reject("internal", "the endpoint did not answer");
		}
	}

	void MessageBridge::HandleHello(std::string_view a_viewId)
	{
		// Preserve pre-hello events here; only OnViewCreated discards an old queue.
		m_gates[std::string(a_viewId)].greeted = true;

		SendReady(a_viewId);
		// greeted is already set so PublishState delivers during replay.
		if (m_onHello) {
			m_onHello(a_viewId);
		}
		// Open events only after replay so listener-raised events cannot overtake the backlog.
		auto& live = m_gates[std::string(a_viewId)];
		auto queued = std::move(live.queued);
		live.queued.clear();
		live.eventsOpen = true;
		for (const auto& event : queued) {
			m_send(a_viewId, event.encoded);
		}
		REX::DEBUG("MessageBridge: view '{}' greeted — ready, state replay, {} queued event(s), events open", a_viewId, queued.size());
	}

	void MessageBridge::Respond(const nlohmann::json& a_payload)
	{
		if (m_currentRequestId.empty()) {
			REX::WARN("MessageBridge: Respond() outside a request ('{}')", m_currentName);
			return;
		}
		if (m_settled) {
			REX::WARN("MessageBridge: '{}' settled twice — ignoring the second answer", m_currentName);
			return;
		}
		m_settled = true;
		if (!m_currentSource.empty()) {
			m_send(m_currentSource, EncodeReply(m_currentRequestId, Json::Dump(a_payload)));
		}
		NoteTracedReply("reply");
	}

	void MessageBridge::Reject(std::string_view a_code, std::string_view a_message)
	{
		if (m_currentRequestId.empty()) {
			// Sends have no reply channel.
			REX::WARN("MessageBridge: Reject('{}') outside a request ('{}')", a_code, m_currentName);
			return;
		}
		if (m_settled) {
			REX::WARN("MessageBridge: '{}' settled twice — ignoring the second answer", m_currentName);
			return;
		}
		m_settled = true;
		if (!m_currentSource.empty()) {
			m_send(m_currentSource, EncodeError(m_currentRequestId, a_code, a_message));
		}
		if (m_inMessage && Log::DebugEnabled()) NoteTracedReply(std::string("error:") + std::string(a_code));
	}

	MessageBridge::DeferToken MessageBridge::Defer(std::chrono::milliseconds a_timeout)
	{
		if (m_currentRequestId.empty() || m_settled) {
			REX::WARN("MessageBridge: Defer() outside an unsettled request ('{}')", m_currentName);
			return 0;
		}
		m_settled = true;
		// Different pages can reuse request IDs.
		const DeferToken token = g_nextDeferToken.fetch_add(1, std::memory_order_relaxed);
		m_pending[token] = Pending{
			.view = m_currentSource,
			.requestId = m_currentRequestId,
			.name = m_currentName,
			.deadline = std::chrono::steady_clock::now() + a_timeout,
		};
		NoteTracedReply("deferred");
		return token;
	}

	void MessageBridge::RespondTo(DeferToken a_token, const nlohmann::json& a_payload)
	{
		RespondJsonTo(a_token, Json::Dump(a_payload));
	}

	std::optional<MessageBridge::Pending> MessageBridge::TakePending(DeferToken a_token)
	{
		// A load can interrupt either callback pump. Leave the request in
		// m_pending so ResetSession rejects it after the page cache reset.
		if (GameSession::ResetPending()) return std::nullopt;
		const auto it = m_pending.find(a_token);
		if (it == m_pending.end()) {
			REX::DEBUG("MessageBridge: dropped a settlement for '{}' — already settled, expired, or its view is gone", a_token);
			return std::nullopt;
		}
		auto pending = std::move(it->second);
		m_pending.erase(it);
		return pending;
	}

	void MessageBridge::RespondJsonTo(DeferToken a_token, std::string_view a_payloadJson)
	{
		const auto pending = TakePending(a_token);
		if (!pending) return;
		if (!pending->view.empty()) {
			m_send(pending->view, EncodeReply(pending->requestId, a_payloadJson));
		}
		NoteTracedReply("reply");
	}

	void MessageBridge::RejectTo(DeferToken a_token, std::string_view a_code, std::string_view a_message)
	{
		const auto pending = TakePending(a_token);
		if (!pending) return;
		if (!pending->view.empty()) {
			m_send(pending->view, EncodeError(pending->requestId, a_code, a_message));
		}
		if (m_inMessage && Log::DebugEnabled()) NoteTracedReply(std::string("error:") + std::string(a_code));
	}

	void MessageBridge::Emit(std::string_view a_viewId, std::string_view a_name, const nlohmann::json& a_payload)
	{
		EmitJson(a_viewId, a_name, Json::Dump(a_payload));
	}

	void MessageBridge::EmitJson(std::string_view a_viewId, std::string_view a_name, std::string_view a_payloadJson)
	{
		if (a_viewId.empty()) {
			return;
		}
		DeliverEvent(a_viewId, EncodeEvent(a_name, a_payloadJson), a_name);
	}

	void MessageBridge::Emit(const std::unordered_set<std::string>& a_viewIds, std::string_view a_name, const nlohmann::json& a_payload, bool a_sessionScoped)
	{
		EmitJson(a_viewIds, a_name, Json::Dump(a_payload), a_sessionScoped);
	}

	void MessageBridge::EmitJson(const std::unordered_set<std::string>& a_viewIds, std::string_view a_name, std::string_view a_payloadJson, bool a_sessionScoped)
	{
		if (a_viewIds.empty()) {
			return;
		}
		const auto encoded = EncodeEvent(a_name, a_payloadJson);
		for (const auto& id : a_viewIds) {
			if (!id.empty()) {
				DeliverEvent(id, encoded, a_name, a_sessionScoped);
			}
		}
	}

	void MessageBridge::DeliverEvent(std::string_view a_viewId, const std::string& a_encoded, std::string_view a_name, bool a_sessionScoped)
	{
		const auto found = m_gates.find(a_viewId);
		auto& gate = found != m_gates.end() ? found->second : m_gates[std::string(a_viewId)];
		if (!gate.eventsOpen) {
			if (gate.queued.size() >= kMaxQueuedEventsPerView) {
				gate.queued.pop_front();
				REX::WARN("MessageBridge: view '{}' has not greeted yet — dropped the oldest queued event "
						  "to make room for '{}'", a_viewId, a_name);
			}
			gate.queued.push_back({ a_encoded, a_sessionScoped });
			return;
		}
		NoteTracedReply(a_name);
		m_send(a_viewId, a_encoded);
	}

	void MessageBridge::PublishState(std::string_view a_viewId, std::string_view a_mod, std::string_view a_key,
		const nlohmann::json& a_value, bool a_sessionScoped)
	{
		if (IsGreeted(a_viewId)) DeliverState(a_viewId, a_mod, a_key, EncodeState(a_mod, a_key, Json::Dump(a_value), a_sessionScoped));
	}

	void MessageBridge::PublishJsonState(std::string_view a_viewId, std::string_view a_mod, std::string_view a_key,
		std::string_view a_valueJson)
	{
		// A document gets the current retained state when it greets.
		if (IsGreeted(a_viewId)) DeliverState(a_viewId, a_mod, a_key, EncodeState(a_mod, a_key, a_valueJson));
	}

	void MessageBridge::DeliverState(std::string_view a_viewId, std::string_view a_mod, std::string_view a_key, std::string_view a_encoded)
	{
		if (Log::DebugEnabled() && !m_inMessage && IsTracedState(a_key)) {
			REX::DEBUG("MessageBridge: state '{}/{}' -> view '{}'", a_mod, a_key, a_viewId);
		} else if (m_inMessage && Log::DebugEnabled()) {
			NoteTracedReply(std::format("state:{}", a_key));
		}
		m_send(a_viewId, a_encoded);
	}

	void MessageBridge::PublishState(const std::unordered_set<std::string>& a_viewIds, std::string_view a_mod,
		std::string_view a_key, const nlohmann::json& a_value, bool a_sessionScoped)
	{
		std::string encoded;
		for (const auto& id : a_viewIds) {
			if (!IsGreeted(id)) continue;
			if (encoded.empty()) encoded = EncodeState(a_mod, a_key, Json::Dump(a_value), a_sessionScoped);
			DeliverState(id, a_mod, a_key, encoded);
		}
	}

	void MessageBridge::SendReady(std::string_view a_viewId)
	{
		if (a_viewId.empty()) {
			return;
		}
		const nlohmann::json payload{
			{ "game", kGameName },
			{ "plugin", kPluginName },
			{ "version", kOsfuiReleaseVersion },
			{ "protocolVersion", kBridgeProtocolVersion },
			{ "view", std::string(a_viewId) },
			{ "mod", std::string(Ids::ModOf(a_viewId)) },
		};
		std::string message;
		const auto payloadJson = Json::Dump(payload);
		message.reserve(payloadJson.size() + 32);
		message += R"({"kind":"ready","payload":)";
		message += payloadJson;
		message += '}';
		m_send(a_viewId, message);
		REX::DEBUG("MessageBridge: ready -> view '{}'", a_viewId);
	}

	void MessageBridge::OnViewCreated(std::string_view a_viewId)
	{
		OnViewDestroyed(a_viewId);  // retire the previous document and all its deferred tokens
		auto& gate = m_gates[std::string(a_viewId)];
		gate.greeted = false;
		gate.eventsOpen = false;
		gate.queued.clear();
	}

	void MessageBridge::OnViewDestroyed(std::string_view a_viewId)
	{
		m_gates.erase(std::string(a_viewId));
		// Ignore replies after a request has been removed.
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			if (it->second.view == a_viewId) {
				REX::DEBUG("MessageBridge: reaped in-flight request '{}' — view '{}' went away",
					it->second.name, a_viewId);
				it = m_pending.erase(it);
			} else {
				++it;
			}
		}
	}

	void MessageBridge::ResetSession()
	{
		for (auto& [_, gate] : m_gates) {
			std::erase_if(gate.queued, [](const QueuedEvent& event) { return event.sessionScoped; });
		}
		// The host has already queued cache invalidation on every surviving page.
		RejectAll("game-load", "the request was canceled by a game load");
	}

	void MessageBridge::RejectAll(std::string_view a_code, std::string_view a_message)
	{
		if (m_pending.empty()) return;
		auto pending = std::exchange(m_pending, {});
		REX::DEBUG("MessageBridge: rejected {} in-flight request(s) with '{}'", pending.size(), a_code);
		for (const auto& [_, req] : pending) {
			if (!req.view.empty()) {
				m_send(req.view, EncodeError(req.requestId, a_code, a_message));
			}
		}
	}

	void MessageBridge::Tick(std::chrono::steady_clock::time_point a_now)
	{
		if (m_pending.empty() || GameSession::ResetPending()) return;
		std::vector<DeferToken> expired;
		for (const auto& [token, request] : m_pending) {
			if (a_now >= request.deadline) expired.push_back(token);
		}
		// A fault callback can start a load or retire another request.
		for (const auto token : expired) {
			const auto pending = TakePending(token);
			if (!pending) continue;
			const auto& req = *pending;
			// Settle with the page's correlation id, not the runtime map token.
			if (!req.view.empty()) {
				m_send(req.view, EncodeError(req.requestId, "no-response", "the endpoint handler never answered"));
			}
			// Report missing handler replies without penalizing the view.
			ReportProtocolFault(req.view, "no-response",
				std::format("'{}' never answered before its deadline", req.name),
				{ { "name", req.name } }, /*a_viewFault*/ false);
		}
	}

	void MessageBridge::ReportProtocolFault(std::string_view a_viewId, std::string_view a_code, std::string_view a_message,
		const nlohmann::json& a_detail, bool a_viewFault)
	{
		REX::WARN("MessageBridge: [content] view '{}': {} — {}", a_viewId, a_code, a_message);
		if (m_protocolFaultSink) {
			m_protocolFaultSink(a_viewId, a_code, a_message, a_detail, a_viewFault);
		}
	}

	void MessageBridge::RejectInvalid(std::string_view a_viewId, std::string_view a_message, const nlohmann::json& a_detail)
	{
		ReportProtocolFault(a_viewId, "invalid-request", a_message, a_detail);
		NoteTracedReply("invalid-request");
	}

	void MessageBridge::WarnUnknownEndpointOnce(const std::string& a_name, std::string_view a_what)
	{
		constexpr std::size_t kMaxWarnedEndpoints = 512;
		if (m_warnedUnknownEndpoints.size() < kMaxWarnedEndpoints && m_warnedUnknownEndpoints.insert(a_name).second) {
			REX::WARN("MessageBridge: [content] {} to unknown endpoint '{}' (repeats for this endpoint are not logged)", a_what, a_name);
		}
	}

	void MessageBridge::NoteTracedReply(std::string_view a_what)
	{
		if (!m_inMessage || !Log::DebugEnabled()) {
			return;  // unsolicited push: not part of any message's trace
		}
		// Limit trace entries for handlers that reply repeatedly.
		constexpr std::size_t kMaxTraceLength = 160;
		if (m_trace.size() >= kMaxTraceLength) {
			if (!m_trace.ends_with("...")) {
				m_trace += ", ...";
			}
			return;
		}
		if (!m_trace.empty()) {
			m_trace += ", ";
		}
		m_trace.append(a_what);
	}

	// Insert serialized payloads directly to avoid copying JSON trees.

	std::string MessageBridge::EncodeEvent(std::string_view a_name, std::string_view a_payloadJson)
	{
		const auto name = BoundedEchoView(a_name, Ids::kMaxModIdLen + 1 + kMaxEndpointNameLength);
		std::string message;
		message.reserve(a_payloadJson.size() + name.size() + 40);
		message += R"({"kind":"event","name":)";
		Json::AppendEscapedString(message, name);
		message += R"(,"payload":)";
		message += a_payloadJson.empty() ? std::string_view{ "{}" } : a_payloadJson;
		message += '}';
		return message;
	}

	std::string MessageBridge::EncodeState(std::string_view a_mod, std::string_view a_key, std::string_view a_valueJson, bool a_sessionScoped)
	{
		const auto mod = BoundedEchoView(a_mod);
		const auto key = BoundedEchoView(a_key);
		std::string message;
		message.reserve(a_valueJson.size() + mod.size() + key.size() + 48);
		message += R"({"kind":"state","mod":)";
		Json::AppendEscapedString(message, mod);
		message += R"(,"key":)";
		Json::AppendEscapedString(message, key);
		if (a_sessionScoped) message += R"(,"sessionScoped":true)";
		message += R"(,"value":)";
		message += a_valueJson.empty() ? std::string_view{ "null" } : a_valueJson;
		message += '}';
		return message;
	}

	std::string MessageBridge::EncodeReply(std::string_view a_requestId, std::string_view a_payloadJson)
	{
		std::string message;
		message.reserve(a_payloadJson.size() + a_requestId.size() + 40);
		message += R"({"kind":"reply","id":)";
		Json::AppendEscapedString(message, a_requestId);
		message += R"(,"payload":)";
		message += a_payloadJson.empty() ? std::string_view{ "{}" } : a_payloadJson;
		message += '}';
		return message;
	}

	std::string MessageBridge::EncodeError(std::string_view a_requestId, std::string_view a_code, std::string_view a_message)
	{
		const auto code = BoundedEchoView(a_code);
		// Truncate on a UTF-8 codepoint boundary before escaping.
		const auto message = BoundedEchoView(a_message);
		std::string out;
		out.reserve(a_requestId.size() + code.size() + message.size() + 56);
		out += R"({"kind":"error","id":)";
		Json::AppendEscapedString(out, a_requestId);
		out += R"(,"payload":{"code":)";
		Json::AppendEscapedString(out, code);
		out += R"(,"message":)";
		Json::AppendEscapedString(out, message);
		out += "}}";
		return out;
	}
}
