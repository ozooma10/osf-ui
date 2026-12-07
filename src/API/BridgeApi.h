#pragma once

#include <atomic>
#include <chrono>
#include <deque>
#include "Core/StringUtil.h"
#include <mutex>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "OSFUI.h"
#include "Views/ViewRequestQueue.h"

namespace OSFUI
{
	class MessageBridge;
}

namespace OSFUI::API
{
	// True for a valid, non-platform endpoint.
	[[nodiscard]] bool IsUnreservedEndpointName(std::string_view a_name);

	class BridgeApi final : public IUI
	{
	public:
		[[nodiscard]] static BridgeApi& Get();

		bool          IsReady() noexcept override;
		bool          RegisterSend(const char* a_name, SendFn a_handler, void* a_user) noexcept override;
		bool          RegisterRelativePointer(const char* a_viewId, RelativePointerFn a_handler, void* a_user) noexcept override;
		void          UnregisterRelativePointer(const char* a_viewId) noexcept override;
		bool          RegisterViewLifecycle(const char* a_viewId, ViewLifecycleFn a_handler, void* a_user) noexcept override;
		void          UnregisterViewLifecycle(const char* a_viewId) noexcept override;
		bool          RegisterRequest(const char* a_name, RequestFn a_handler, void* a_user) noexcept override;
		bool          EmitEvent(const char* a_viewId, const char* a_type, const char* a_payloadJson) noexcept override;
		bool          SetState(const char* a_modId, const char* a_key, const char* a_payloadJson) noexcept override;
		bool          RequestMenu(const char* a_viewId, bool a_open) noexcept override;
		bool          RegisterView(const char* a_viewId) noexcept override;
		// Settings launcher open; loading and frame retention stay in Runtime.
		bool          RequestLauncherOpen(const char* a_viewId, std::uint64_t a_requestId) noexcept;
		// Shared internal inbox for native, browser, and game-input requests.
		ViewRequestQueue& ViewRequests() { return m_viewRequests; }
		void SetViewCatalog(const std::vector<std::string>& a_viewIds);
		void SetViewInstantiated(std::string_view a_viewId, bool a_instantiated);

		struct ViewStateOp
		{
			std::string    mod;
			std::string    key;
			nlohmann::json value;
		};
		struct PendingBatch
		{
			std::vector<ViewRequestQueue::Operation> presentation;
			std::vector<ViewStateOp>              state;
			std::vector<std::string>              viewRegistrations;
		};
		[[nodiscard]] PendingBatch TakePendingBatch();
		// Consume callback-published state without taking newly queued requests.
		[[nodiscard]] std::vector<ViewStateOp> TakePendingState();

		bool ClaimPapyrusEndpoint(std::string_view a_name);
		void ReleasePapyrusEndpoint(std::string_view a_name);
		void AttachBridge(MessageBridge& a_bridge);
		void SetBridgeAvailability(bool a_available);
		void PumpRuntimeCallbacks();
		void RemoveOwnedEndpoint(const char* a_name, void* a_owner);
		// Frozen V1 ABI only.
		using LegacyReadyFn = void (*)(void* a_user) noexcept;
		void SetLegacyReadyCallback(LegacyReadyFn a_callback, void* a_user) noexcept;
		// Also used by the frozen V1 ABI adapter.
		void ReplyRequest(std::uint64_t, const char*) noexcept;
		void RejectRequest(std::uint64_t, const char*, const char*) noexcept;

		[[nodiscard]] bool HasRelativePointer(std::string_view a_viewId);
		bool DispatchRelativePointer(std::string_view a_viewId, RelativePointerPhase a_phase, float a_dx = 0.0f, float a_dy = 0.0f, float a_wheel = 0.0f);

		bool DispatchViewLifecycle(const std::string& a_viewId, ViewLifecyclePhase a_phase);

	private:
		BridgeApi() = default;
		~BridgeApi() = default;
		BridgeApi(const BridgeApi&) = delete;
		BridgeApi& operator=(const BridgeApi&) = delete;

		struct Registration
		{
			SendFn fn{ nullptr };
			void*     user{ nullptr };
		};
		struct RelativePointerRegistration
		{
			RelativePointerFn fn{ nullptr };
			void*             user{ nullptr };
		};
		struct ViewLifecycleRegistration
		{
			ViewLifecycleFn fn{ nullptr };
			void*           user{ nullptr };
		};
		struct PendingSend
		{
			std::uint64_t sequence;
			std::string view;
			std::string type;
			std::string payloadJson;
		};

		struct RequestRegistration
		{
			RequestFn fn{ nullptr };
			void* user{ nullptr };
		};
		// Queued for the main-thread pump; stale tokens are ignored.
		struct QueuedReply
		{
			std::uint64_t token{ 0 };  // MessageBridge::Defer()'s token
			std::string payloadJson;
			bool        rejected{ false };
			std::string code;
			std::string message;
		};

		static void ReplyThunk(std::uint64_t, const char*) noexcept;
		static void RejectThunk(std::uint64_t, const char*, const char*) noexcept;
		void QueueReply(QueuedReply) noexcept;
		void DispatchRequest(const std::string&, const RequestRegistration&, const nlohmann::json&, MessageBridge&);
		// Requires m_mutex. Reject reserved names and names already in use.
		[[nodiscard]] bool CanRegisterEndpointLocked(const std::string& a_name, std::string_view a_caller) const;
		std::unordered_set<std::string> m_papyrusEndpoints;
		std::mutex                                    m_mutex;
		// Wait for active callbacks; recursive locking lets a callback unregister itself.
		std::recursive_mutex                          m_callbackDispatchMutex;
		std::unordered_map<std::string, Registration>        m_sends;
		std::unordered_map<std::string, RequestRegistration> m_requests;
		bool                                          m_dirty{ false };  // endpoint set changed since apply
		std::vector<std::string> m_removedEndpoints;
		std::unordered_map<std::string, RelativePointerRegistration, StringUtil::FoldedHash, StringUtil::FoldedEqual> m_relativePointers;  // exact view owner, first-wins
		std::unordered_map<std::string, ViewLifecycleRegistration, StringUtil::FoldedHash, StringUtil::FoldedEqual> m_viewLifecycles;  // exact view owner, first-wins
		std::vector<QueuedReply>                       m_queuedReplies;
		using ViewIds = std::unordered_set<std::string, StringUtil::FoldedHash, StringUtil::FoldedEqual>;
		std::unordered_map<std::string, std::deque<PendingSend>, StringUtil::FoldedHash, StringUtil::FoldedEqual> m_pendingSends;
		ViewIds m_checkSendViews;
		std::uint64_t m_nextSendSequence{};
		ViewRequestQueue                              m_viewRequests;
		ViewIds                                       m_knownViews;         // boot-discovered qualified view ids
		ViewIds                                       m_instantiatedViews;  // views with an instantiated document
		bool                                          m_viewCatalogReady{ false };
		std::vector<ViewStateOp>                      m_pendingStateOps;    // SetState writes, drained by Runtime
		std::vector<std::string>                      m_pendingViewRegs;    // RegisterView ids, drained by Runtime
		MessageBridge*                                m_bridge{ nullptr };  // non-owning; attached once by Runtime
		LegacyReadyFn                                 m_legacyReadyCb{ nullptr };
		void*                                         m_legacyReadyUser{ nullptr };
		std::atomic_bool                              m_legacyReadyFired{ false };
		std::atomic_bool                              m_bridgeAvailable{ false };
		std::atomic_bool                              m_hasPendingState{ false };
		std::atomic_bool                              m_hasPendingViewRegs{ false };
		std::atomic_bool                              m_hasRuntimeWork{ false };
	};
}
