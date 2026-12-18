#include "Skyrim/API/PapyrusSession.h"
#include "Bridge/MessageBridge.h"
#include "Skyrim/API/PapyrusSerialize.h"

#include "API/BridgeApi.h"
#include "API/PapyrusNames.h"
#include "Core/Ids.h"
#include "Core/Json.h"
#include "Core/Log.h"
#include "Core/StringUtil.h"
#include "Core/Version.h"

#include "RE/B/BSFixedString.h"
#include "RE/B/BSTSmartPointer.h"
#include "RE/F/FunctionArguments.h"
#include "RE/F/FormTypes.h"
#include "RE/I/IFunctionArguments.h"
#include "RE/I/IObjectHandlePolicy.h"
#include "RE/I/IVirtualMachine.h"
#include "RE/T/TESForm.h"
#include "RE/V/Variable.h"
#include "RE/V/VirtualMachine.h"

#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace OSFUI::API::Papyrus
{
	namespace
	{
		constexpr std::size_t kMaxRegistrations = 512;
		constexpr std::size_t kMaxPendingEvents = 512;
		constexpr std::size_t kMaxPendingStates = 1024;
		constexpr std::size_t kMaxEndpointLen = 128;

		constexpr std::string_view kSendCallback = "OnOSKUISend";
		constexpr std::string_view kRequestCallback = "OnOSKUIRequest";

		struct EndpointEntry
		{
			ViewEndpointKind kind{ ViewEndpointKind::kNone };
			std::string      modId;
			std::string      name;
			bool             isStatic{ false };
			std::string      scriptName;
			RE::VMHandle     handle{ 0 };
		};

		// Dynamic IFunctionArguments implementation for `papyrus.call` scalar arguments.
		class DynamicStaticArgs final : public RE::BSScript::IFunctionArguments
		{
		public:
			explicit DynamicStaticArgs(std::vector<StaticCallArg> a_args) : m_args(std::move(a_args)) {}

			bool operator()(RE::BSScrapArray<RE::BSScript::Variable>& a_dst) const override
			{
				a_dst.resize(static_cast<std::uint32_t>(m_args.size()));
				for (std::size_t i = 0; i < m_args.size(); ++i) {
					const auto& arg = m_args[i];
					auto& slot = a_dst[static_cast<std::uint32_t>(i)];
					if (const auto* s = std::get_if<std::string>(&arg)) {
						slot.SetString(*s);
					} else if (const auto* iv = std::get_if<std::int32_t>(&arg)) {
						slot.SetSInt(*iv);
					} else if (const auto* fv = std::get_if<float>(&arg)) {
						slot.SetFloat(*fv);
					} else if (const auto* bv = std::get_if<bool>(&arg)) {
						slot.SetBool(*bv);
					}
				}
				return true;
			}

		private:
			std::vector<StaticCallArg> m_args;
		};

		std::mutex g_mutex;
		std::unordered_map<std::string, EndpointEntry, StringUtil::FoldedHash, StringUtil::FoldedEqual> g_endpoints;
		ReplyTokens g_pendingTokens;
		PendingBatch g_pending;
		std::atomic_bool g_loadSuspended{ false };
		std::atomic_uint64_t g_sessionId{ 1 };

		[[nodiscard]] bool IsReservedEndpoint(std::string_view a_name) noexcept
		{
			return a_name.empty() || a_name.size() > kMaxEndpointLen ||
				StringUtil::EqualsCaseInsensitiveAscii(a_name, "close") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_name, "setVisible") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_name, "ping") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_name, "menu.open") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_name, "menu.close") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_name, "setViewHidden") ||
				StringUtil::EqualsCaseInsensitiveAscii(a_name, "papyrus.call") ||
				(a_name.size() >= 5 && StringUtil::EqualsCaseInsensitiveAscii(a_name.substr(0, 5), "osfui")) ||
				(a_name.size() >= 5 && StringUtil::EqualsCaseInsensitiveAscii(a_name.substr(0, 5), "oskui"));
		}

		[[nodiscard]] nlohmann::json SerializeForm(const RE::TESForm* a_form)
		{
			if (!a_form) return nullptr;
			nlohmann::json obj{ { "formId", static_cast<std::uint32_t>(a_form->GetFormID()) } };
			obj["formType"] = RE::FormTypeToString(a_form->GetFormType());
			if (const char* name = a_form->GetName(); name && name[0] != '\0') {
				obj["name"] = name;
			}
			if (const char* edid = a_form->GetFormEditorID(); edid && edid[0] != '\0') {
				obj["editorId"] = edid;
			}
			return obj;
		}

		void ResetSessionLocked()
		{
			for (const auto& [name, _] : g_endpoints) BridgeApi::Get().ReleasePapyrusEndpoint(name);
			g_endpoints.clear();
			g_pendingTokens.Clear();
			g_pending.states.clear();
			g_pending.events.clear();
			g_pending.replies.clear();
			g_pending.sessionReset = true;
			g_sessionId.fetch_add(1, std::memory_order_acq_rel);
		}

		std::int32_t RegisterEndpointImpl(
			ViewEndpointKind a_kind,
			bool a_isStatic,
			RE::TESForm* a_receiver,
			std::string_view a_scriptName,
			std::string_view a_modId,
			std::string_view a_name)
		{
			const auto session = g_sessionId.load(std::memory_order_acquire);
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) return -1;

			RE::VMHandle handle = 0;
			std::string scriptName;
			if (a_isStatic) {
				if (a_scriptName.empty() || !PapyrusNames::IsIdentifier(a_scriptName)) return -1;
				RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> typeInfo;
				if (!vm->GetScriptObjectType(RE::BSFixedString(a_scriptName), typeInfo) || !typeInfo) {
					return -1;
				}
				scriptName = std::string(a_scriptName);
			} else {
				if (!a_receiver) return -1;
				auto* policy = vm->GetObjectHandlePolicy();
				if (!policy) return -1;
				handle = policy->GetHandleForObject(a_receiver->GetFormType(), a_receiver);
				if (!handle || handle == policy->EmptyHandle()) return -1;
				if (!a_scriptName.empty()) {
					scriptName = std::string(a_scriptName);
				}
			}

			const auto modLower = StringUtil::ToLowerAscii(a_modId);
			if (!Ids::IsValidModId(modLower)) return -2;
			if (IsReservedEndpoint(a_name)) return -3;
			const auto fullName = std::format("{}.{}", modLower, a_name);
			if (fullName.size() > kMaxEndpointLen) return -3;

			std::scoped_lock lock(g_mutex);
			if (session != g_sessionId.load(std::memory_order_acquire)) return -1;
			if (const auto it = g_endpoints.find(fullName); it != g_endpoints.end()) {
				const auto& existing = it->second;
				const bool sameOwner = existing.kind == a_kind &&
					existing.isStatic == a_isStatic &&
					(a_isStatic
						? StringUtil::EqualsCaseInsensitiveAscii(existing.scriptName, scriptName)
						: existing.handle == handle &&
							StringUtil::EqualsCaseInsensitiveAscii(existing.scriptName, scriptName));
				return sameOwner ? 1 : -4;
			}
			if (g_endpoints.size() >= kMaxRegistrations) return -5;

			const auto it = g_endpoints.emplace(fullName, EndpointEntry{
				.kind = a_kind,
				.modId = modLower,
				.name = std::string(a_name),
				.isStatic = a_isStatic,
				.scriptName = std::move(scriptName),
				.handle = handle,
			}).first;
			try {
				if (BridgeApi::Get().ClaimPapyrusEndpoint(fullName)) return 1;
			} catch (...) {
				g_endpoints.erase(it);
				throw;
			}
			g_endpoints.erase(it);
			return -4;
		}

		bool EnqueueReply(std::string_view a_tokenStr, bool a_rejected,
			std::string_view a_code, std::string_view a_message, nlohmann::json a_value, std::uint32_t a_formId = 0)
		{
			const auto token = Skyrim::PapyrusCodec::ParseReplyToken(a_tokenStr);
			if (!token) return false;
			std::scoped_lock lock(g_mutex);
			return g_pendingTokens.Settle(ViewReply{
				.token = *token,
				.rejected = a_rejected,
				.code = std::string(a_code),
				.message = std::string(a_message),
				.value = std::move(a_value),
				.formId = a_formId,
			}, g_pending);
		}

		bool EnqueueEvent(std::string_view a_modId, std::string_view a_event, nlohmann::json a_args)
		{
			const auto modLower = StringUtil::ToLowerAscii(a_modId);
			const auto evLower = StringUtil::ToLowerAscii(a_event);
			if (!Ids::IsValidModId(modLower) || evLower.empty() || evLower.size() > 128) return false;
			std::scoped_lock lock(g_mutex);
			if (g_pending.events.size() >= kMaxPendingEvents) return false;
			g_pending.events.push_back(ViewEvent{
				.mod = modLower,
				.name = evLower,
				.args = std::move(a_args),
			});
			return true;
		}

		bool EnqueueState(std::string_view a_modId, std::string_view a_key, nlohmann::json a_value)
		{
			const auto modLower = StringUtil::ToLowerAscii(a_modId);
			if (!Ids::IsValidModId(modLower) || a_key.empty() || a_key.size() > 128) return false;
			std::scoped_lock lock(g_mutex);
			if (g_pending.states.size() >= kMaxPendingStates) return false;
			g_pending.states.push_back(ViewState{
				.mod = modLower,
				.key = std::string(a_key),
				.value = std::move(a_value),
			});
			return true;
		}

		// Native Papyrus functions bound on script "OSKUI".
		bool Pap_IsAvailable(RE::StaticFunctionTag*) { return true; }
		std::int32_t Pap_GetVersion(RE::StaticFunctionTag*)
		{
			return static_cast<std::int32_t>(
				kOsfuiReleaseVersionMajor * 10000u + kOsfuiReleaseVersionMinor * 100u + kOsfuiReleaseVersionPatch);
		}
		std::string Pap_GetVersionString(RE::StaticFunctionTag*) { return kOsfuiReleaseVersion; }

		bool Pap_Open(RE::StaticFunctionTag*, std::string a_viewId)
		{
			return BridgeApi::Get().RequestMenu(StringUtil::ToLowerAscii(a_viewId).c_str(), true);
		}
		bool Pap_Close(RE::StaticFunctionTag*, std::string a_viewId)
		{
			return BridgeApi::Get().RequestMenu(StringUtil::ToLowerAscii(a_viewId).c_str(), false);
		}

		std::int32_t Pap_RegisterSend(RE::StaticFunctionTag*, RE::TESForm* a_receiver, std::string a_scriptName,
			std::string a_modId, std::string a_name)
		{
			return RegisterEndpointImpl(ViewEndpointKind::kSend, false, a_receiver, a_scriptName, a_modId, a_name);
		}
		std::int32_t Pap_RegisterSendStatic(RE::StaticFunctionTag*, std::string a_script,
			std::string a_modId, std::string a_name)
		{
			return RegisterEndpointImpl(ViewEndpointKind::kSend, true, nullptr, a_script, a_modId, a_name);
		}
		std::int32_t Pap_RegisterRequest(RE::StaticFunctionTag*, RE::TESForm* a_receiver, std::string a_scriptName,
			std::string a_modId, std::string a_name)
		{
			return RegisterEndpointImpl(ViewEndpointKind::kRequest, false, a_receiver, a_scriptName, a_modId, a_name);
		}
		std::int32_t Pap_RegisterRequestStatic(RE::StaticFunctionTag*, std::string a_script,
			std::string a_modId, std::string a_name)
		{
			return RegisterEndpointImpl(ViewEndpointKind::kRequest, true, nullptr, a_script, a_modId, a_name);
		}

		bool Pap_ReplyJson(RE::StaticFunctionTag*, std::string a_token, std::string a_json)
		{
			auto parsed = Skyrim::PapyrusCodec::ParseBoundedJson(a_json);
			if (!parsed) return false;
			return EnqueueReply(a_token, false, {}, {}, std::move(*parsed));
		}
		bool Pap_ReplyString(RE::StaticFunctionTag*, std::string a_token, std::string a_value)
		{
			return EnqueueReply(a_token, false, {}, {}, nlohmann::json(std::move(a_value)));
		}
		bool Pap_ReplyInt(RE::StaticFunctionTag*, std::string a_token, std::int32_t a_value)
		{
			return EnqueueReply(a_token, false, {}, {}, nlohmann::json(a_value));
		}
		bool Pap_ReplyFloat(RE::StaticFunctionTag*, std::string a_token, float a_value)
		{
			if (!std::isfinite(a_value)) return false;
			return EnqueueReply(a_token, false, {}, {}, nlohmann::json(a_value));
		}
		bool Pap_ReplyBool(RE::StaticFunctionTag*, std::string a_token, bool a_value)
		{
			return EnqueueReply(a_token, false, {}, {}, nlohmann::json(a_value));
		}
		bool Pap_ReplyForm(RE::StaticFunctionTag*, std::string a_token, RE::TESForm* a_form)
		{
			return EnqueueReply(a_token, false, {}, {}, nullptr, a_form ? a_form->GetFormID() : 0);
		}
		bool Pap_Reject(RE::StaticFunctionTag*, std::string a_token, std::string a_code, std::string a_message)
		{
			return EnqueueReply(a_token, true, a_code.empty() ? "rejected" : a_code, a_message, nullptr);
		}

		bool Pap_EmitEventJson(RE::StaticFunctionTag*, std::string a_modId, std::string a_event, std::string a_payloadJson)
		{
			auto parsed = Skyrim::PapyrusCodec::ParseBoundedJson(a_payloadJson);
			if (!parsed) return false;
			nlohmann::json args = parsed->is_array() ? std::move(*parsed) : nlohmann::json::array({ std::move(*parsed) });
			return EnqueueEvent(a_modId, a_event, std::move(args));
		}
		bool Pap_EmitEventString(RE::StaticFunctionTag*, std::string a_modId, std::string a_event, std::string a_text)
		{
			return EnqueueEvent(a_modId, a_event, nlohmann::json::array({ std::move(a_text) }));
		}

		bool Pap_SetStateJson(RE::StaticFunctionTag*, std::string a_modId, std::string a_key, std::string a_valueJson)
		{
			auto parsed = Skyrim::PapyrusCodec::ParseBoundedJson(a_valueJson);
			if (!parsed) return false;
			return EnqueueState(a_modId, a_key, std::move(*parsed));
		}
		bool Pap_SetStateString(RE::StaticFunctionTag*, std::string a_modId, std::string a_key, std::string a_value)
		{
			return EnqueueState(a_modId, a_key, nlohmann::json(std::move(a_value)));
		}
		bool Pap_SetStateInt(RE::StaticFunctionTag*, std::string a_modId, std::string a_key, std::int32_t a_value)
		{
			return EnqueueState(a_modId, a_key, nlohmann::json(a_value));
		}
		bool Pap_SetStateFloat(RE::StaticFunctionTag*, std::string a_modId, std::string a_key, float a_value)
		{
			if (!std::isfinite(a_value)) return false;
			return EnqueueState(a_modId, a_key, nlohmann::json(a_value));
		}
		bool Pap_SetStateBool(RE::StaticFunctionTag*, std::string a_modId, std::string a_key, bool a_value)
		{
			return EnqueueState(a_modId, a_key, nlohmann::json(a_value));
		}
	}

	bool RegisterSkyrimNatives(RE::BSScript::IVirtualMachine* a_vm)
	{
		if (!a_vm) return false;
		{
			std::scoped_lock lock(g_mutex);
			ResetSessionLocked();  // Old handles are invalid. Keep any active load suspended.
		}
		BindNatives(*a_vm);
		return true;
	}

	void OnSessionEvent(SessionEvent a_event)
	{
		std::scoped_lock lock(g_mutex);
		if (a_event != SessionEvent::PostLoad) ResetSessionLocked();
		g_loadSuspended.store(SuspendsDispatch(a_event), std::memory_order_release);
	}

	void PruneRequests(const MessageBridge& a_bridge)
	{
		std::scoped_lock lock(g_mutex);
		g_pendingTokens.Prune([&](auto token) { return a_bridge.HasPending(token); });
	}

	void BindNatives(RE::BSScript::IVirtualMachine& a_vm)
	{
		constexpr std::string_view cls = kPlatformScriptName;
		a_vm.RegisterFunction("IsAvailable", cls, Pap_IsAvailable);
		a_vm.RegisterFunction("GetVersion", cls, Pap_GetVersion);
		a_vm.RegisterFunction("GetVersionString", cls, Pap_GetVersionString);
		a_vm.RegisterFunction("Open", cls, Pap_Open);
		a_vm.RegisterFunction("Close", cls, Pap_Close);
		a_vm.RegisterFunction("RegisterSend", cls, Pap_RegisterSend);
		a_vm.RegisterFunction("RegisterSendStatic", cls, Pap_RegisterSendStatic);
		a_vm.RegisterFunction("RegisterRequest", cls, Pap_RegisterRequest);
		a_vm.RegisterFunction("RegisterRequestStatic", cls, Pap_RegisterRequestStatic);
		a_vm.RegisterFunction("ReplyJson", cls, Pap_ReplyJson);
		a_vm.RegisterFunction("ReplyString", cls, Pap_ReplyString);
		a_vm.RegisterFunction("ReplyInt", cls, Pap_ReplyInt);
		a_vm.RegisterFunction("ReplyFloat", cls, Pap_ReplyFloat);
		a_vm.RegisterFunction("ReplyBool", cls, Pap_ReplyBool);
		a_vm.RegisterFunction("ReplyForm", cls, Pap_ReplyForm);
		a_vm.RegisterFunction("Reject", cls, Pap_Reject);
		a_vm.RegisterFunction("EmitEventJson", cls, Pap_EmitEventJson);
		a_vm.RegisterFunction("EmitEventString", cls, Pap_EmitEventString);
		a_vm.RegisterFunction("SetStateJson", cls, Pap_SetStateJson);
		a_vm.RegisterFunction("SetStateString", cls, Pap_SetStateString);
		a_vm.RegisterFunction("SetStateInt", cls, Pap_SetStateInt);
		a_vm.RegisterFunction("SetStateFloat", cls, Pap_SetStateFloat);
		a_vm.RegisterFunction("SetStateBool", cls, Pap_SetStateBool);
		REX::INFO("PapyrusApi: bound OSKUI Skyrim native functions");
	}

	void Install()
	{
		// Session resets are wired via SKSE messaging (kPreLoadGame/kNewGame) and MenuEventSink (Main Menu).
	}

	void OnMainMenuOpened()
	{
		std::scoped_lock lock(g_mutex);
		ResetSessionLocked();
	}

	StaticDispatchResult DispatchStaticFunction(
		std::string_view a_script, std::string_view a_function, const std::vector<StaticCallArg>& a_args)
	{
		if (g_loadSuspended.load(std::memory_order_acquire)) return StaticDispatchResult::kVmUnavailable;
		if (StringUtil::EqualsCaseInsensitiveAscii(a_script, kPlatformScriptName) ||
			StringUtil::EqualsCaseInsensitiveAscii(a_script, "OSFUI")) {
			return StaticDispatchResult::kTargetRejected;
		}
		auto* tasks = SKSE::GetTaskInterface();
		if (!tasks) return StaticDispatchResult::kVmUnavailable;

		const auto expectedSession = g_sessionId.load(std::memory_order_acquire);
		std::string script(a_script);
		std::string func(a_function);
		auto args = a_args;

		tasks->AddTask([script = std::move(script), func = std::move(func), args = std::move(args), expectedSession]() mutable {
			if (g_loadSuspended.load(std::memory_order_acquire) ||
				g_sessionId.load(std::memory_order_acquire) != expectedSession) {
				return;
			}
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback;
			auto* fnArgs = new DynamicStaticArgs(std::move(args));
			vm->DispatchStaticCall(RE::BSFixedString(script), RE::BSFixedString(func), fnArgs, callback);
		});
		return StaticDispatchResult::kQueued;
	}

	ViewEndpoint ResolveViewEndpoint(std::string_view a_name)
	{
		std::scoped_lock lock(g_mutex);
		const auto it = g_endpoints.find(a_name);
		if (it == g_endpoints.end()) return {};
		return ViewEndpoint{
			.kind = it->second.kind,
			.modId = it->second.modId,
			.name = it->second.name,
		};
	}

	bool OnViewSend(std::string_view a_modId, std::string_view a_name,
		const std::vector<Value>& a_args, std::string_view a_sourceViewId)
	{
		if (g_loadSuspended.load(std::memory_order_acquire)) return false;
		const auto key = std::format("{}.{}", StringUtil::ToLowerAscii(a_modId), a_name);

		const auto expectedSession = g_sessionId.load(std::memory_order_acquire);
		EndpointEntry entry;
		{
			std::scoped_lock lock(g_mutex);
			const auto it = g_endpoints.find(key);
			if (it == g_endpoints.end() || it->second.kind != ViewEndpointKind::kSend) return false;
			entry = it->second;
		}

		auto* tasks = SKSE::GetTaskInterface();
		if (!tasks) return false;

		auto payloadJson = Skyrim::PapyrusCodec::EncodeArgsJson(a_args);
		std::string sourceView(a_sourceViewId);

		tasks->AddTask([entry = std::move(entry), payloadJson = std::move(payloadJson),
						sourceView = std::move(sourceView), expectedSession]() {
			if (g_loadSuspended.load(std::memory_order_acquire) ||
				g_sessionId.load(std::memory_order_acquire) != expectedSession) {
				return;
			}
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback;
			auto* fnArgs = RE::MakeFunctionArguments(
				RE::BSFixedString(entry.name), RE::BSFixedString(payloadJson), RE::BSFixedString(sourceView));
			if (entry.isStatic) {
				vm->DispatchStaticCall(RE::BSFixedString(entry.scriptName), RE::BSFixedString(kSendCallback), fnArgs, callback);
			} else if (!entry.scriptName.empty()) {
				vm->DispatchMethodCall(entry.handle, RE::BSFixedString(entry.scriptName), RE::BSFixedString(kSendCallback), fnArgs, callback);
			} else {
				vm->SendEvent(entry.handle, RE::BSFixedString(kSendCallback), fnArgs);
			}
		});
		return true;
	}

	StaticDispatchResult OnViewRequest(std::string_view a_modId, std::string_view a_name,
		const std::vector<Value>& a_args, std::string_view a_sourceViewId, std::uint64_t a_deferToken)
	{
		if (g_loadSuspended.load(std::memory_order_acquire)) return StaticDispatchResult::kVmUnavailable;
		auto* tasks = SKSE::GetTaskInterface();
		if (!tasks) return StaticDispatchResult::kVmUnavailable;
		const auto key = std::format("{}.{}", StringUtil::ToLowerAscii(a_modId), a_name);

		const auto expectedSession = g_sessionId.load(std::memory_order_acquire);
		EndpointEntry entry;
		{
			std::scoped_lock lock(g_mutex);
			const auto it = g_endpoints.find(key);
			if (it == g_endpoints.end() || it->second.kind != ViewEndpointKind::kRequest) {
				return StaticDispatchResult::kTargetRejected;
			}
			entry = it->second;
			if (expectedSession != g_sessionId.load() || !g_pendingTokens.Reserve(a_deferToken, g_pending)) {
				return StaticDispatchResult::kVmUnavailable;
			}
		}
		auto payloadJson = Skyrim::PapyrusCodec::EncodeArgsJson(a_args);
		std::string sourceView(a_sourceViewId);
		std::string tokenStr = std::to_string(a_deferToken);

		tasks->AddTask([entry = std::move(entry), payloadJson = std::move(payloadJson),
						sourceView = std::move(sourceView), tokenStr = std::move(tokenStr), a_deferToken, expectedSession]() {
			{
				std::scoped_lock lock(g_mutex);
				if (g_loadSuspended.load() || g_sessionId.load() != expectedSession ||
					!g_pendingTokens.Contains(a_deferToken)) return;
			}
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) {
				EnqueueReply(tokenStr, true, "dispatch-failed", "Papyrus VM unavailable", nullptr);
				return;
			}
			bool dispatched = true;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback;
			auto* fnArgs = RE::MakeFunctionArguments(
				RE::BSFixedString(entry.name), RE::BSFixedString(payloadJson),
				RE::BSFixedString(sourceView), RE::BSFixedString(tokenStr));
			if (entry.isStatic) {
				dispatched = vm->DispatchStaticCall(RE::BSFixedString(entry.scriptName), RE::BSFixedString(kRequestCallback), fnArgs, callback);
			} else if (!entry.scriptName.empty()) {
				dispatched = vm->DispatchMethodCall(entry.handle, RE::BSFixedString(entry.scriptName), RE::BSFixedString(kRequestCallback), fnArgs, callback);
			} else {
				vm->SendEvent(entry.handle, RE::BSFixedString(kRequestCallback), fnArgs);
			}
			if (!dispatched) EnqueueReply(tokenStr, true, "dispatch-failed", "Papyrus request could not be dispatched", nullptr);
		});
		return StaticDispatchResult::kQueued;
	}

	PendingBatch TakePendingBatch()
	{
		PendingBatch batch;
		{
			std::scoped_lock lock(g_mutex);
			batch = std::exchange(g_pending, {});
		}
		for (auto& reply : batch.replies) {
			if (reply.formId) reply.value = SerializeForm(RE::TESForm::LookupByID(reply.formId));
		}
		return batch;
	}
}
