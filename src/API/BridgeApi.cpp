#include "API/BridgeApi.h"

#include <cassert>

#include "Bridge/MessageBridge.h"
#include "Core/Ids.h"
#include "Core/Json.h"

namespace OSFUI::API
{
	namespace
	{
		constexpr std::size_t kMaxPendingSendsPerView = 64;
		constexpr std::size_t kMaxQueuedReplies = 256;

	}

	bool IsUnreservedEndpointName(std::string_view a_name)
	{
		if (a_name.empty() || a_name.size() > 128) return false;
		if (a_name.size() >= Ids::kBuiltInModId.size() &&
			Ids::EqualsCaseInsensitiveAscii(a_name.substr(0, Ids::kBuiltInModId.size()),
				Ids::kBuiltInModId) &&
			(a_name.size() == Ids::kBuiltInModId.size() ||
				a_name[Ids::kBuiltInModId.size()] == '.')) return false;
		static constexpr std::array kPlatformEndpoints{
			"close", "setVisible", "menu.open", "menu.close", "setViewHidden",
			"papyrus.call", "ping"
		};
		return std::ranges::find(kPlatformEndpoints, a_name) == kPlatformEndpoints.end();
	}

	BridgeApi& BridgeApi::Get()
	{
		static BridgeApi* const instance = new BridgeApi;
		return *instance;
	}

	bool BridgeApi::IsReady() noexcept { return m_bridgeAvailable.load(); }

	bool BridgeApi::CanRegisterEndpointLocked(const std::string& a_name, std::string_view a_caller) const
	{
		if (!IsUnreservedEndpointName(a_name)) {
			REX::WARN("BridgeApi: refused {}('{}') — invalid or reserved", a_caller, a_name.substr(0, 128));
			return false;
		}
		if (m_sends.contains(a_name) || m_requests.contains(a_name) || m_papyrusEndpoints.contains(StringUtil::ToLowerAscii(a_name))) {
			REX::WARN("BridgeApi: refused {}('{}') — endpoint already registered", a_caller, a_name);
			return false;
		}
		return true;
	}

	bool BridgeApi::RegisterSend(const char* a_name, SendFn a_handler, void* a_user) noexcept
	{
		try {
			if (!a_name || !a_handler) return false;
			const std::string name(a_name);
			std::lock_guard lock(m_mutex);
			if (!CanRegisterEndpointLocked(name, "RegisterSend")) return false;
			m_sends[name] = { a_handler, a_user };
			m_dirty = true;
			if (m_bridge) m_hasRuntimeWork.store(true, std::memory_order_release);
			return true;
		} catch (...) { return false; }
	}

	bool BridgeApi::RegisterRequest(const char* a_name, RequestFn a_handler, void* a_user) noexcept
	{
		try {
			if (!a_name || !a_handler) return false;
			const std::string name(a_name);
			std::lock_guard lock(m_mutex);
			if (!CanRegisterEndpointLocked(name, "RegisterRequest")) return false;
			m_requests[name] = { a_handler, a_user };
			m_dirty = true;
			if (m_bridge) m_hasRuntimeWork.store(true, std::memory_order_release);
			return true;
		} catch (...) { return false; }
	}

	bool BridgeApi::RegisterRelativePointer(const char* a_viewId,
		RelativePointerFn a_handler, void* a_user) noexcept
	{
		try {
			if (!a_viewId || !a_handler || !Ids::IsValidQualifiedViewId(a_viewId)) return false;
			std::lock_guard lock(m_mutex);
			return m_relativePointers.emplace(StringUtil::ToLowerAscii(a_viewId),
				RelativePointerRegistration{ a_handler, a_user }).second;
		} catch (...) { return false; }
	}

	void BridgeApi::UnregisterRelativePointer(const char* a_viewId) noexcept
	{
		try {
			if (!a_viewId) return;
			std::lock_guard dispatchLock(m_callbackDispatchMutex);
			std::lock_guard lock(m_mutex);
			m_relativePointers.erase(StringUtil::ToLowerAscii(a_viewId));
		} catch (...) {}
	}

	bool BridgeApi::HasRelativePointer(std::string_view a_viewId)
	{
		std::lock_guard lock(m_mutex);
		return m_relativePointers.contains(a_viewId);
	}

	bool BridgeApi::DispatchRelativePointer(std::string_view a_viewId,
		RelativePointerPhase a_phase, float a_dx, float a_dy, float a_wheel)
	{
		std::lock_guard dispatchLock(m_callbackDispatchMutex);
		RelativePointerRegistration registration;
		{
			std::lock_guard lock(m_mutex);
			const auto found = m_relativePointers.find(a_viewId);
			if (found == m_relativePointers.end()) return false;
			registration = found->second;
		}
		const std::string view(a_viewId);
		registration.fn(view.c_str(), a_phase, a_dx, a_dy, a_wheel, registration.user);
		return true;
	}

	bool BridgeApi::RegisterViewLifecycle(const char* a_viewId,
		ViewLifecycleFn a_handler, void* a_user) noexcept
	{
		try {
			if (!a_viewId || !a_handler || !Ids::IsValidQualifiedViewId(a_viewId)) return false;
			std::lock_guard lock(m_mutex);
			return m_viewLifecycles.emplace(StringUtil::ToLowerAscii(a_viewId),
				ViewLifecycleRegistration{ a_handler, a_user }).second;
		} catch (...) { return false; }
	}

	void BridgeApi::UnregisterViewLifecycle(const char* a_viewId) noexcept
	{
		try {
			if (!a_viewId) return;
			std::lock_guard dispatchLock(m_callbackDispatchMutex);
			std::lock_guard lock(m_mutex);
			m_viewLifecycles.erase(StringUtil::ToLowerAscii(a_viewId));
		} catch (...) {}
	}

	bool BridgeApi::DispatchViewLifecycle(const std::string& a_viewId,
		ViewLifecyclePhase a_phase)
	{
		std::lock_guard dispatchLock(m_callbackDispatchMutex);
		ViewLifecycleRegistration registration;
		{
			std::lock_guard lock(m_mutex);
			const auto found = m_viewLifecycles.find(a_viewId);
			if (found == m_viewLifecycles.end()) return false;
			registration = found->second;
		}
		registration.fn(a_viewId.c_str(), a_phase, registration.user);
		return true;
	}

	bool BridgeApi::EmitEvent(const char* a_viewId, const char* a_type,
		const char* a_payloadJson) noexcept
	{
		try {
			if (!a_viewId || !a_type || !a_type[0] || !a_payloadJson ||
				!Ids::IsValidQualifiedViewId(a_viewId) || std::string_view(a_type).size() > 128 ||
				std::string_view(a_payloadJson).size() > 1024u * 1024u) return false;
			auto parsed = Json::Parse(a_payloadJson);
			if (!parsed) return false;
			auto canonicalPayload = Json::Dump(*parsed);
			std::lock_guard lock(m_mutex);
			const auto foundPending = m_pendingSends.find(a_viewId);
			auto& pending = foundPending != m_pendingSends.end() ? foundPending->second : m_pendingSends[a_viewId];
			if (pending.size() == kMaxPendingSendsPerView) pending.pop_front();
			if (pending.empty() && (m_instantiatedViews.contains(a_viewId) || (m_viewCatalogReady && !m_knownViews.contains(a_viewId)))) {
				m_checkSendViews.emplace(a_viewId);
				if (m_bridgeAvailable.load(std::memory_order_relaxed)) m_hasRuntimeWork.store(true, std::memory_order_release);
			}
			pending.push_back({ m_nextSendSequence++, {}, a_type, std::move(canonicalPayload) });
			return true;
		} catch (...) { return false; }
	}

	bool BridgeApi::SetState(const char* a_modId, const char* a_key,
		const char* a_payloadJson) noexcept
	{
		try {
			if (!a_modId || !a_key || !a_key[0] || !a_payloadJson ||
				!Ids::IsValidModId(a_modId) || std::string_view(a_key).size() > 128) return false;
			auto parsed = Json::Parse(a_payloadJson);
			if (!parsed) return false;
			std::lock_guard lock(m_mutex);
			if (m_pendingStateOps.size() >= 256) return false;
			m_pendingStateOps.push_back({ a_modId, a_key, std::move(*parsed) });
			m_hasPendingState.store(true, std::memory_order_release);
			return true;
		} catch (...) { return false; }
	}

	void BridgeApi::SetLegacyReadyCallback(LegacyReadyFn a_callback, void* a_user) noexcept
	{
		try {
			std::lock_guard dispatchLock(m_callbackDispatchMutex);
			std::lock_guard lock(m_mutex);
			m_legacyReadyCb = a_callback;
			m_legacyReadyUser = a_user;
			m_legacyReadyFired = false;
		} catch (...) {}
	}

	bool BridgeApi::RequestMenu(const char* a_viewId, bool a_open) noexcept
	{
		try {
			if (!a_viewId || !Ids::IsValidQualifiedViewId(a_viewId)) return false;
			std::lock_guard lock(m_mutex);
			const auto id = m_knownViews.find(a_viewId);
			if (id == m_knownViews.end()) return false;
			m_viewRequests.EnqueueView(*id, a_open);
			return true;
		} catch (...) { return false; }
	}

	bool BridgeApi::RequestLauncherOpen(const char* a_viewId, std::uint64_t a_requestId) noexcept
	{
		try {
			if (!a_requestId || !a_viewId || !Ids::IsValidQualifiedViewId(a_viewId)) return false;
			std::lock_guard lock(m_mutex);
			const auto id = m_knownViews.find(a_viewId);
			if (id == m_knownViews.end()) return false;
			m_viewRequests.EnqueueLauncherOpen(*id, a_requestId);
			return true;
		} catch (...) { return false; }
	}

	void BridgeApi::SetViewCatalog(const std::vector<std::string>& a_viewIds)
	{
		std::lock_guard lock(m_mutex);
		m_knownViews.clear();
		m_knownViews.insert(a_viewIds.begin(), a_viewIds.end());
		m_instantiatedViews.clear();
		m_viewCatalogReady = true;
		for (const auto& [view, _] : m_pendingSends) m_checkSendViews.insert(view);
		if (!m_checkSendViews.empty() && m_bridgeAvailable.load(std::memory_order_relaxed)) {
			m_hasRuntimeWork.store(true, std::memory_order_release);
		}
	}

	void BridgeApi::SetViewInstantiated(std::string_view a_viewId, bool a_instantiated)
	{
		std::lock_guard lock(m_mutex);
		const auto known = m_knownViews.find(a_viewId);
		const std::string id = known != m_knownViews.end() ? *known : std::string(a_viewId);
		if (a_instantiated) {
			m_instantiatedViews.emplace(id);
			if (m_pendingSends.contains(id)) {
				m_checkSendViews.insert(id);
				if (m_bridgeAvailable.load(std::memory_order_relaxed)) m_hasRuntimeWork.store(true, std::memory_order_release);
			}
			m_legacyReadyFired = false;
		}
		else {
			m_instantiatedViews.erase(id);
		}
	}

	bool BridgeApi::RegisterView(const char* a_viewId) noexcept
	{
		try {
			if (!a_viewId || !Ids::IsValidQualifiedViewId(a_viewId) || !Ids::IsValidModId(Ids::ModOf(a_viewId))) return false;
			std::lock_guard lock(m_mutex);
			m_pendingViewRegs.emplace_back(a_viewId);
			m_hasPendingViewRegs.store(true, std::memory_order_release);
			return true;
		} catch (...) { return false; }
	}

	BridgeApi::PendingBatch BridgeApi::TakePendingBatch()
	{
		PendingBatch batch;
		batch.presentation = m_viewRequests.Take();
		if (!m_hasPendingState.load(std::memory_order_acquire) &&
			!m_hasPendingViewRegs.load(std::memory_order_acquire)) {
			return batch;
		}
		std::lock_guard lock(m_mutex);
		batch.state.swap(m_pendingStateOps);
		batch.viewRegistrations.swap(m_pendingViewRegs);
		m_hasPendingState.store(false, std::memory_order_release);
		m_hasPendingViewRegs.store(false, std::memory_order_release);
		return batch;
	}

	std::vector<BridgeApi::ViewStateOp> BridgeApi::TakePendingState()
	{
		std::vector<ViewStateOp> state;
		if (!m_hasPendingState.load(std::memory_order_acquire)) {
			return state;
		}
		std::lock_guard lock(m_mutex);
		state.swap(m_pendingStateOps);
		m_hasPendingState.store(false, std::memory_order_release);
		return state;
	}

	void BridgeApi::ReplyThunk(std::uint64_t token, const char* json) noexcept
	{
		Get().ReplyRequest(token, json);
	}
	void BridgeApi::RejectThunk(std::uint64_t token, const char* code,
		const char* message) noexcept { Get().RejectRequest(token, code, message); }

	// Any thread. The bridge filters late, duplicate and stale answers on the main thread.
	void BridgeApi::ReplyRequest(std::uint64_t token, const char* json) noexcept
	{
		try {
			const auto parsed = json ? Json::Parse(json) : std::nullopt;
			if (!parsed) {
				QueueReply({ .token = token, .rejected = true, .code = "invalid-response",
					.message = "plugin returned invalid JSON" });
			} else {
				QueueReply({ .token = token, .payloadJson = Json::Dump(*parsed) });
			}
		} catch (...) {}
	}

	void BridgeApi::RejectRequest(std::uint64_t token, const char* code,
		const char* message) noexcept
	{
		try {
			QueueReply({ .token = token, .rejected = true,
				.code = code && code[0] ? code : "plugin-error", .message = message ? message : "" });
		} catch (...) {}
	}

	void BridgeApi::QueueReply(QueuedReply a_reply) noexcept
	{
		try {
			if (a_reply.token == 0) return;
			std::lock_guard lock(m_mutex);
			if (m_queuedReplies.size() >= kMaxQueuedReplies) {
				REX::WARN("BridgeApi: dropped a plugin reply; {} replies already wait for the game thread", kMaxQueuedReplies);
				return;
			}
			m_queuedReplies.push_back(std::move(a_reply));
			if (m_bridgeAvailable.load(std::memory_order_relaxed)) m_hasRuntimeWork.store(true, std::memory_order_release);
		} catch (...) {}
	}

	void BridgeApi::DispatchRequest(const std::string& a_name,
		const RequestRegistration& a_registration, const nlohmann::json& a_payload,
		MessageBridge& a_bridge)
	{
		const std::string view(a_bridge.CurrentSource());
		const std::string payload = Json::Dump(a_payload);
		const auto token = a_bridge.Defer();
		if (token == 0) return;
		Request request;
		request.name = a_name.c_str();
		request.payloadJson = payload.c_str();
		request.sourceViewId = view.c_str();
		request.m_token = token;
		request.m_reply = &ReplyThunk;
		request.m_reject = &RejectThunk;
		a_registration.fn(request, a_registration.user);
	}

	bool BridgeApi::ClaimPapyrusEndpoint(std::string_view a_name)
	{
		std::lock_guard lock(m_mutex);
		const auto conflicts = [&](const auto& item) { return Ids::EqualsCaseInsensitiveAscii(item.first, a_name); };
		if (std::ranges::any_of(m_sends, conflicts) || std::ranges::any_of(m_requests, conflicts)) return false;
		return m_papyrusEndpoints.emplace(StringUtil::ToLowerAscii(a_name)).second;
	}

	void BridgeApi::ReleasePapyrusEndpoint(std::string_view a_name)
	{
		std::lock_guard lock(m_mutex);
		m_papyrusEndpoints.erase(StringUtil::ToLowerAscii(a_name));
	}

	void BridgeApi::AttachBridge(MessageBridge& a_bridge)
	{
		std::lock_guard lock(m_mutex);
		assert(!m_bridge);
		m_bridge = &a_bridge;
		if (m_dirty) m_hasRuntimeWork.store(true, std::memory_order_release);
	}

	void BridgeApi::SetBridgeAvailability(bool a_available)
	{
		if (m_bridgeAvailable.load(std::memory_order_acquire) == a_available) return;
		std::lock_guard lock(m_mutex);
		assert(!a_available || m_bridge);
		if (m_bridgeAvailable.exchange(a_available, std::memory_order_acq_rel) != a_available) {
			m_legacyReadyFired = false;
			if (!a_available) {
				m_queuedReplies.clear();  // discard replies queued before the host failed
			} else if (!m_checkSendViews.empty() || !m_queuedReplies.empty()) {
				m_hasRuntimeWork.store(true, std::memory_order_release);
			}
		}
		// A replacement page may call native endpoints before its load notification.
		// Keep those bounded replies across repeated unavailable frames. The bridge
		// still rejects old document tokens when availability returns.
	}

	void BridgeApi::RemoveOwnedEndpoint(const char* a_name, void* a_owner)
	{
		std::lock_guard lock(m_mutex);
		const auto send = m_sends.find(a_name);
		const auto request = m_requests.find(a_name);
		if (send != m_sends.end() && send->second.user == a_owner) m_sends.erase(send);
		else if (request != m_requests.end() && request->second.user == a_owner) m_requests.erase(request);
		else return;
		m_removedEndpoints.emplace_back(a_name);
		m_dirty = true;
		if (m_bridge) m_hasRuntimeWork.store(true, std::memory_order_release);
	}

	void BridgeApi::PumpRuntimeCallbacks()
	{
		if (m_hasRuntimeWork.load(std::memory_order_acquire)) {
			MessageBridge* bridge = nullptr;
			std::vector<std::pair<std::string, Registration>> sendsToRegister;
			std::vector<std::pair<std::string, RequestRegistration>> requestsToRegister;
			std::vector<PendingSend> sends;
			std::size_t deliveredDestinations{};
			std::vector<QueuedReply> replies;
			std::vector<std::string> removed;
			{
				std::lock_guard lock(m_mutex);
				bridge = m_bridge;
				if (bridge && m_dirty) {
					removed.swap(m_removedEndpoints);
					for (const auto& item : m_sends) {
						sendsToRegister.push_back(item);
					}
					for (const auto& item : m_requests) {
						requestsToRegister.push_back(item);
					}
					m_dirty = false;
				}
				const bool available = m_bridgeAvailable.load(std::memory_order_acquire);
				if (available) {
					for (const auto& view : m_checkSendViews) {
						auto pending = m_pendingSends.find(view);
						if (pending == m_pendingSends.end()) continue;
						const auto canonical = m_instantiatedViews.find(view);
						if (canonical != m_instantiatedViews.end()) {
							++deliveredDestinations;
							for (auto& send : pending->second) {
								send.view = *canonical;
								sends.push_back(std::move(send));
							}
						} else if (!m_viewCatalogReady || m_knownViews.contains(view)) {
							continue; // waking this destination again requires an instantiation or catalog change
						}
						m_pendingSends.erase(pending);
					}
					m_checkSendViews.clear();
					replies.swap(m_queuedReplies);
				}
				m_hasRuntimeWork.store((bridge && m_dirty) || (available && (!m_checkSendViews.empty() || !m_queuedReplies.empty())),
					std::memory_order_release);
			}
			if (bridge) {
				for (const auto& name : removed) bridge->RemoveEndpoint(name);
				for (const auto& [name, registration] : sendsToRegister) {
					bridge->RegisterSend(name, [name, registration](const nlohmann::json& payload,
						MessageBridge& source) {
						const auto json = Json::Dump(payload);
						const std::string view(source.CurrentSource());
						registration.fn(name.c_str(), json.c_str(), view.c_str(), registration.user);
					});
				}
				for (const auto& [name, registration] : requestsToRegister) {
					bridge->RegisterRequest(name, [this, name, registration](
						const nlohmann::json& payload, MessageBridge& source) {
						DispatchRequest(name, registration, payload, source);
					});
				}
				// Reconstruct producer FIFO order across destinations that became deliverable together.
				if (deliveredDestinations > 1) std::ranges::sort(sends, {}, &PendingSend::sequence);
				for (const auto& send : sends)
					bridge->EmitJson(send.view, send.type, send.payloadJson);
				for (const auto& reply : replies) {
					if (reply.rejected) {
						bridge->RejectTo(reply.token, reply.code, reply.message);
					} else {
						bridge->RespondJsonTo(reply.token, reply.payloadJson);
					}
				}
			}
		}
		if (!m_bridgeAvailable.load(std::memory_order_acquire) || m_legacyReadyFired.load(std::memory_order_acquire)) return;
		// Frozen V1 readiness callback; the dispatch lock makes replacing it wait for an in-flight call.
		std::lock_guard dispatchLock(m_callbackDispatchMutex);
		LegacyReadyFn ready = nullptr;
		void* readyUser = nullptr;
		{
			std::lock_guard lock(m_mutex);
			if (m_bridgeAvailable.load(std::memory_order_acquire) && !m_legacyReadyFired) {
				m_legacyReadyFired = true;
				ready = m_legacyReadyCb;
				readyUser = m_legacyReadyUser;
			}
		}
		if (ready) ready(readyUser);
	}
}
