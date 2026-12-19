#pragma once

#include "Skyrim/Prisma/PrismaAPI.h"
#include "Views/ViewManifest.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace OSFUI::Skyrim
{
	class PrismaCompatService final : public PRISMA_UI_API::IVPrismaUI2
	{
	public:
		static PrismaCompatService& Get();

		void SetEnabled(bool a_enabled) noexcept;
		[[nodiscard]] bool IsEnabled() const noexcept;

		[[nodiscard]] PRISMA_UI_API::IVPrismaUI2* Interface(PRISMA_UI_API::InterfaceVersion a_version) noexcept;

		struct RuntimeHost
		{
			virtual ~RuntimeHost() = default;
			virtual void InstantiatePrismaView(const ViewManifest& a_manifest) = 0;
			virtual void SetViewHidden(std::string_view a_viewId, bool a_hidden) = 0;
			virtual bool FocusPrismaView(std::string_view a_viewId, bool a_pauseGame, bool a_disableFocusMenu) = 0;
			virtual void UnfocusPrismaView(std::string_view a_viewId) = 0;
			virtual void SetViewOrder(std::string_view a_viewId, int a_order) = 0;
			virtual void DestroyPrismaView(std::string_view a_viewId) = 0;
			virtual void PostToWeb(std::string_view a_viewId, std::string_view a_json) = 0;
			virtual void OpenDevTools(std::string_view a_viewId) = 0;
			virtual void RegisterConsoleForwarder(std::string_view a_viewId) = 0;
			virtual void DeliverVrKey(std::string_view a_viewId, std::uint32_t a_vk, bool a_down) = 0;
			virtual void DeliverVrChar(std::string_view a_viewId, std::uint32_t a_codePoint) = 0;
		};

		// Called on the UI runtime tick.
		void Pump(RuntimeHost& a_host);
		bool HandleWebMessage(std::string_view a_viewId, std::string_view a_json);
		void HandleConsole(std::string_view a_viewId, int a_level, std::string_view a_message, bool a_logToFile);
		void OnViewLoad(std::string_view a_viewId, bool a_failed);
		[[nodiscard]] std::optional<ViewManifest> RetryManifest(std::string_view a_viewId);
		[[nodiscard]] std::vector<ViewManifest> RehydrateAll();
		void ForgetFailedView(std::string_view a_viewId);
		void DispatchGamepadEdge(std::string_view a_viewId, std::uint32_t a_xinputCode, bool a_down);
		void SyncActiveFocus(std::optional<std::string_view> a_activeViewId);
		[[nodiscard]] int ActiveScrollPixelSize(std::string_view a_viewId) const;
		void EnqueueVrChar(std::uint32_t a_codePoint);
		void EnqueueVrVKey(std::uint32_t a_vk, bool a_down);

		// PRISMA_UI_API::IVPrismaUI1 (slots 0..20)
		PRISMA_UI_API::PrismaView CreateView(const char* htmlPath, void (*onDomReadyCallback)(PRISMA_UI_API::PrismaView)) noexcept override;
		void Invoke(PRISMA_UI_API::PrismaView view, const char* script, void (*callback)(const char*)) noexcept override;
		void InteropCall(PRISMA_UI_API::PrismaView view, const char* functionName, const char* argument) noexcept override;
		void RegisterJSListener(PRISMA_UI_API::PrismaView view, const char* functionName, void (*callback)(const char*)) noexcept override;
		bool HasFocus(PRISMA_UI_API::PrismaView view) noexcept override;
		bool Focus(PRISMA_UI_API::PrismaView view, bool pauseGame = false, bool disableFocusMenu = false) noexcept override;
		void Unfocus(PRISMA_UI_API::PrismaView view) noexcept override;
		void Show(PRISMA_UI_API::PrismaView view) noexcept override;
		void Hide(PRISMA_UI_API::PrismaView view) noexcept override;
		bool IsHidden(PRISMA_UI_API::PrismaView view) noexcept override;
		int GetScrollingPixelSize(PRISMA_UI_API::PrismaView view) noexcept override;
		void SetScrollingPixelSize(PRISMA_UI_API::PrismaView view, int pixelSize) noexcept override;
		bool IsValid(PRISMA_UI_API::PrismaView view) noexcept override;
		void Destroy(PRISMA_UI_API::PrismaView view) noexcept override;
		void SetOrder(PRISMA_UI_API::PrismaView view, int order) noexcept override;
		int GetOrder(PRISMA_UI_API::PrismaView view) noexcept override;
		void CreateInspectorView(PRISMA_UI_API::PrismaView view) noexcept override;
		void SetInspectorVisibility(PRISMA_UI_API::PrismaView view, bool visible) noexcept override;
		bool IsInspectorVisible(PRISMA_UI_API::PrismaView view) noexcept override;
		void SetInspectorBounds(PRISMA_UI_API::PrismaView view, float posX, float posY, unsigned int width, unsigned int height) noexcept override;
		bool HasAnyActiveFocus() noexcept override;

		// PRISMA_UI_API::IVPrismaUI2 (slot 21)
		void RegisterConsoleCallback(PRISMA_UI_API::PrismaView view, void (*callback)(PRISMA_UI_API::PrismaView, PRISMA_UI_API::ConsoleMessageLevel, const char*)) noexcept override;

		// Slot 22 (concrete implementation only)
		virtual ~PrismaCompatService() = default;

	private:
		PrismaCompatService() = default;

		struct Command
		{
			enum class Kind
			{
				Create,
				Show,
				Hide,
				Focus,
				Unfocus,
				Order,
				Destroy,
				PostWeb,
				OpenInspector,
				RefreshControls,
				VrChar,
				VrKey,
			};
			Kind kind{ Kind::Create };
			std::string viewId;
			std::string path;
			std::string payload;
			int order{ 0 };
			bool pauseGame{ false };
			bool disableFocusMenu{ false };
			std::uint32_t vrCode{ 0 };
			bool vrDown{ false };
		};

		using DomReadyFn = void (*)(PRISMA_UI_API::PrismaView);
		using InvokeFn = void (*)(const char*);
		using JsListenerFn = void (*)(const char*);
		using ConsoleFn = void (*)(PRISMA_UI_API::PrismaView, PRISMA_UI_API::ConsoleMessageLevel, const char*);

		struct ViewRecord
		{
			PRISMA_UI_API::PrismaView handle{ 0 };
			std::string viewId;
			std::string normalizedPath;
			DomReadyFn onDomReady{ nullptr };
			bool domReadyFired{ false };
			bool loaded{ false };
			bool hidden{ false };
			bool focusRequested{ false };
			bool focused{ false };
			bool pauseGame{ false };
			bool disableFocusMenu{ false };
			int order{ 0 };
			int scrollPixelSize{ 100 };
			bool inspectorCreated{ false };
			bool inspectorVisible{ false };
			std::unordered_map<std::string, JsListenerFn> listeners;
			ConsoleFn onConsole{ nullptr };
		};

		ViewRecord* FindViewLocked(PRISMA_UI_API::PrismaView a_handle);
		const ViewRecord* FindViewLocked(PRISMA_UI_API::PrismaView a_handle) const;
		void QueueBindListenersLocked(const ViewRecord& a_rec);
		void ResetDocumentLocked(ViewRecord& a_rec);

		mutable std::mutex m_mutex;
		bool m_enabled{ false };
		std::uint64_t m_nextHandle{ 1 };
		std::uint64_t m_nextInvokeId{ 1 };
		std::unordered_map<PRISMA_UI_API::PrismaView, ViewRecord> m_views;
		std::unordered_map<std::string, InvokeFn> m_pendingInvokes;
		std::vector<Command> m_commands;
	};
}
