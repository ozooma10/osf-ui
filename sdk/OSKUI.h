// OSK UI native service for Skyrim SE / AE / GOG (SKSE).
// ABI-compatible with OSF UI 2.0; acquires OSKUI_RequestAPI from OSKUI.dll.
#pragma once

#include <cstdint>
#include <type_traits>
#include "REX/W32/KERNEL32.h"

static_assert(sizeof(void*) == 8, "OSKUI requires x64");

namespace OSKUI::API
{
	inline constexpr std::uint32_t kVersion = 0x00020000u;
	inline constexpr std::uint32_t kBaseVersion = 0x00020000u;
	inline constexpr wchar_t kModuleName[] = L"OSKUI.dll";
	inline constexpr char kRequestExportName[] = "OSKUI_RequestAPI";

	constexpr bool Supports(std::uint32_t have, std::uint32_t need) noexcept
	{
		return (have >> 16) == (need >> 16) && (have & 0xFFFFu) >= (need & 0xFFFFu);
	}

	using SendFn = void (*)(const char* name, const char* payloadJson, const char* sourceViewId, void* context) noexcept;

	enum class RelativePointerPhase : std::uint32_t
	{
		kBegin,
		kUpdate,
		kEnd,
		kCancel,
	};
	using RelativePointerFn = void (*)(const char* viewId, RelativePointerPhase phase, float dx, float dy, float wheel, void* context) noexcept;

	enum class ViewLifecyclePhase : std::uint32_t
	{
		kShown,
		kFrame,
		kHidden,
	};
	using ViewLifecycleFn = void (*)(const char* viewId, ViewLifecyclePhase phase, void* context) noexcept;

	struct Request
	{
		using ReplyFn = void (*)(std::uint64_t token, const char* json) noexcept;
		using RejectFn = void (*)(std::uint64_t token, const char* code, const char* message) noexcept;

		const char* name{};
		const char* payloadJson{};
		const char* sourceViewId{};

		void Reply(const char* json) const noexcept
		{
			if (m_reply) m_reply(m_token, json);
		}
		void Reject(const char* code, const char* message = "") const noexcept
		{
			if (m_reject) m_reject(m_token, code, message);
		}

		std::uint64_t m_token{};
		ReplyFn m_reply{};
		RejectFn m_reject{};
	};
	static_assert(std::is_standard_layout_v<Request> && std::is_trivially_copyable_v<Request>);

	using RequestFn = void (*)(const Request& request, void* context) noexcept;

	struct IUI
	{
		virtual bool IsReady() noexcept = 0;

		virtual bool RegisterSend(const char* name, SendFn callback, void* context) noexcept = 0;
		virtual bool RegisterRequest(const char* name, RequestFn callback, void* context) noexcept = 0;

		virtual bool EmitEvent(const char* viewId, const char* event, const char* payloadJson) noexcept = 0;
		virtual bool SetState(const char* modId, const char* key, const char* valueJson) noexcept = 0;

		virtual bool RequestMenu(const char* viewId, bool open) noexcept = 0;
		virtual bool RegisterView(const char* viewId) noexcept = 0;

		virtual bool RegisterRelativePointer(const char* viewId, RelativePointerFn callback, void* context) noexcept = 0;
		virtual void UnregisterRelativePointer(const char* viewId) noexcept = 0;
		virtual bool RegisterViewLifecycle(const char* viewId, ViewLifecycleFn callback, void* context) noexcept = 0;
		virtual void UnregisterViewLifecycle(const char* viewId) noexcept = 0;

	protected:
		~IUI() = default;
	};

	using AcquireFn = void* (*)(std::uint32_t version, std::uint32_t* outVersion) noexcept;

	inline IUI* RequestInterface(std::uint32_t version = kBaseVersion, std::uint32_t* outVersion = nullptr) noexcept
	{
		if (outVersion) *outVersion = 0;
		if (!Supports(version, kBaseVersion)) return nullptr;
		const auto module = REX::W32::GetModuleHandleW(kModuleName);
		if (!module) return nullptr;
		const auto fn = reinterpret_cast<AcquireFn>(REX::W32::GetProcAddress(module, kRequestExportName));
		if (!fn) return nullptr;
		std::uint32_t actual{};
		auto* api = fn(version, &actual);
		if (!api || !Supports(actual, version)) return nullptr;
		if (outVersion) *outVersion = actual;
		return static_cast<IUI*>(api);
	}

	class Client
	{
	public:
		// Acquires and caches the service after SKSE kPostPostLoad.
		bool Init(std::uint32_t version = kBaseVersion) noexcept
		{
			std::uint32_t actual{};
			auto* api = RequestInterface(version, &actual);
			return Attach(api, actual);
		}

		bool Attach(IUI* api, std::uint32_t version = kVersion) noexcept
		{
			m_api = api && Supports(version, kBaseVersion) ? api : nullptr;
			m_version = m_api ? version : 0;
			return m_api != nullptr;
		}

		[[nodiscard]] explicit operator bool() const noexcept { return m_api != nullptr; }
		[[nodiscard]] std::uint32_t Version() const noexcept { return m_version; }
		[[nodiscard]] bool Has(std::uint32_t version) const noexcept { return m_api && Supports(m_version, version); }
		[[nodiscard]] IUI* Raw() const noexcept { return m_api; }
		[[nodiscard]] bool IsReady() const noexcept { return m_api && m_api->IsReady(); }

		bool RegisterSend(const char* name, SendFn callback, void* context) const noexcept
		{
			return m_api && m_api->RegisterSend(name, callback, context);
		}
		bool RegisterRequest(const char* name, RequestFn callback, void* context) const noexcept
		{
			return m_api && m_api->RegisterRequest(name, callback, context);
		}
		bool EmitEvent(const char* viewId, const char* event, const char* payloadJson) const noexcept
		{
			return m_api && m_api->EmitEvent(viewId, event, payloadJson);
		}
		bool SetState(const char* modId, const char* key, const char* valueJson) const noexcept
		{
			return m_api && m_api->SetState(modId, key, valueJson);
		}
		bool RequestMenu(const char* viewId, bool open) const noexcept
		{
			return m_api && m_api->RequestMenu(viewId, open);
		}
		bool RegisterView(const char* viewId) const noexcept
		{
			return m_api && m_api->RegisterView(viewId);
		}
		bool RegisterRelativePointer(const char* viewId, RelativePointerFn callback, void* context) const noexcept
		{
			return m_api && m_api->RegisterRelativePointer(viewId, callback, context);
		}
		void UnregisterRelativePointer(const char* viewId) const noexcept
		{
			if (m_api) m_api->UnregisterRelativePointer(viewId);
		}
		bool RegisterViewLifecycle(const char* viewId, ViewLifecycleFn callback, void* context) const noexcept
		{
			return m_api && m_api->RegisterViewLifecycle(viewId, callback, context);
		}
		void UnregisterViewLifecycle(const char* viewId) const noexcept
		{
			if (m_api) m_api->UnregisterViewLifecycle(viewId);
		}

	private:
		IUI* m_api{};
		std::uint32_t m_version{};
	};
}
