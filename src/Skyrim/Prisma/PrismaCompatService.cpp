#include "Skyrim/Prisma/PrismaCompatService.h"

#include "Core/Json.h"
#include "Core/Log.h"
#include "Skyrim/Prisma/PrismaControlMap.h"
#include "Skyrim/Prisma/PrismaPathUtil.h"
#include "Views/ViewManifest.h"

#include <algorithm>

namespace OSFUI::Skyrim
{
	namespace
	{
		// The callbacks belong to other plugins. Keep exceptions local so the
		// rest of the host notification batch (including failures) still runs.
		void InvokeCallback(std::string_view a_viewId, const char* a_kind, auto a_callback, auto... a_args)
		{
			if (!a_callback) return;
			try {
				a_callback(a_args...);
			} catch (...) {
				REX::WARN("PrismaCompat: {} callback threw for view '{}'", a_kind, a_viewId);
			}
		}

		ViewManifest MakePrismaManifest(std::string a_viewId, std::string a_htmlPath, int a_order)
		{
			ViewManifest manifest;
			manifest.id = std::move(a_viewId);
			manifest.mod = std::string(kPrismaViewModPrefix);
			manifest.title = manifest.id;
			manifest.entry = std::move(a_htmlPath);
			manifest.kind = ViewKind::Hud;
			manifest.capturesInput = false;
			manifest.pausesGame = false;
			manifest.openOnStart = false;
			manifest.order = a_order;
			manifest.prisma = true;
			return manifest;
		}
	}

	PrismaCompatService& PrismaCompatService::Get()
	{
		static PrismaCompatService* const instance = new PrismaCompatService;
		return *instance;
	}

	void PrismaCompatService::SetEnabled(bool a_enabled) noexcept
	{
		std::scoped_lock lock(m_mutex);
		m_enabled = a_enabled;
	}

	bool PrismaCompatService::IsEnabled() const noexcept
	{
		std::scoped_lock lock(m_mutex);
		return m_enabled;
	}

	PRISMA_UI_API::IVPrismaUI2* PrismaCompatService::Interface(PRISMA_UI_API::InterfaceVersion a_version) noexcept
	{
		if (!IsEnabled()) {
			REX::WARN("PrismaCompat: RequestPluginAPI refused because Compat.PrismaCompat=false in OSKUI.ini");
			return nullptr;
		}
		if (a_version != PRISMA_UI_API::InterfaceVersion::V1 &&
			a_version != PRISMA_UI_API::InterfaceVersion::V2) {
			REX::WARN("PrismaCompat: unsupported RequestPluginAPI interface version {}", static_cast<unsigned>(a_version));
			return nullptr;
		}
		return this;
	}

	PrismaCompatService::ViewRecord* PrismaCompatService::FindViewLocked(PRISMA_UI_API::PrismaView a_handle)
	{
		const auto it = m_views.find(a_handle);
		return it == m_views.end() ? nullptr : &it->second;
	}

	const PrismaCompatService::ViewRecord* PrismaCompatService::FindViewLocked(PRISMA_UI_API::PrismaView a_handle) const
	{
		const auto it = m_views.find(a_handle);
		return it == m_views.end() ? nullptr : &it->second;
	}

	void PrismaCompatService::QueueBindListenersLocked(const ViewRecord& a_rec)
	{
		for (const auto& [name, _] : a_rec.listeners) {
			const nlohmann::json msg{
				{ "kind", "prisma.bind" },
				{ "name", name },
			};
			m_commands.push_back(Command{
				.kind = Command::Kind::PostWeb,
				.viewId = a_rec.viewId,
				.payload = Json::Dump(msg),
			});
		}
	}

	PRISMA_UI_API::PrismaView PrismaCompatService::CreateView(
		const char* htmlPath, void (*onDomReadyCallback)(PRISMA_UI_API::PrismaView)) noexcept
	{
		try {
			if (!htmlPath) {
				REX::ERROR("PrismaCompat: CreateView(null) rejected");
				return 0;
			}
			const auto normalized = NormalizePrismaHtmlPath(htmlPath);
			if (!normalized) {
				REX::ERROR("PrismaCompat: CreateView('{}') rejected invalid path", htmlPath);
				return 0;
			}

			std::scoped_lock lock(m_mutex);
			if (!m_enabled) return 0;

			const PRISMA_UI_API::PrismaView handle = m_nextHandle++;
			std::string viewId = PrismaViewIdForHandle(handle);

			ViewRecord rec;
			rec.handle = handle;
			rec.viewId = viewId;
			rec.normalizedPath = *normalized;
			rec.onDomReady = onDomReadyCallback;
			rec.hidden = false;
			m_views.emplace(handle, rec);

			m_commands.push_back(Command{
				.kind = Command::Kind::Create,
				.viewId = std::move(viewId),
				.path = *normalized,
				.order = 0,
			});
			REX::INFO("PrismaCompat: CreateView('{}') -> handle {} ({})", *normalized, handle, rec.viewId);
			return handle;
		} catch (const std::exception& e) {
			REX::ERROR("PrismaCompat: CreateView exception: {}", e.what());
			return 0;
		} catch (...) {
			return 0;
		}
	}

	void PrismaCompatService::Invoke(PRISMA_UI_API::PrismaView view, const char* script, void (*callback)(const char*)) noexcept
	{
		try {
			if (!script) return;
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec) {
				REX::WARN("PrismaCompat: Invoke({}) on invalid handle", view);
				return;
			}
			std::string invokeId;
			if (callback) {
				invokeId = std::format("i{}_{}", view, m_nextInvokeId++);
				m_pendingInvokes.emplace(invokeId, callback);
			}
			const nlohmann::json msg{
				{ "kind", "prisma.invoke" },
				{ "id", invokeId },
				{ "script", script },
			};
			m_commands.push_back(Command{
				.kind = Command::Kind::PostWeb,
				.viewId = rec->viewId,
				.payload = Json::Dump(msg),
			});
		} catch (...) {
		}
	}

	void PrismaCompatService::InteropCall(PRISMA_UI_API::PrismaView view, const char* functionName, const char* argument) noexcept
	{
		try {
			if (!functionName || !functionName[0]) return;
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec) {
				REX::WARN("PrismaCompat: InteropCall({}, '{}') on invalid handle", view, functionName);
				return;
			}
			const nlohmann::json msg{
				{ "kind", "prisma.interop" },
				{ "name", functionName },
				{ "arg", argument ? argument : "" },
			};
			m_commands.push_back(Command{
				.kind = Command::Kind::PostWeb,
				.viewId = rec->viewId,
				.payload = Json::Dump(msg),
			});
		} catch (...) {
		}
	}

	void PrismaCompatService::RegisterJSListener(PRISMA_UI_API::PrismaView view, const char* functionName, void (*callback)(const char*)) noexcept
	{
		try {
			if (!functionName || !functionName[0]) return;
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec) {
				REX::WARN("PrismaCompat: RegisterJSListener({}, '{}') on invalid handle", view, functionName);
				return;
			}
			rec->listeners[functionName] = callback;
			const nlohmann::json msg{
				{ "kind", "prisma.bind" },
				{ "name", functionName },
			};
			m_commands.push_back(Command{
				.kind = Command::Kind::PostWeb,
				.viewId = rec->viewId,
				.payload = Json::Dump(msg),
			});
		} catch (...) {
		}
	}

	bool PrismaCompatService::HasFocus(PRISMA_UI_API::PrismaView view) noexcept
	{
		std::scoped_lock lock(m_mutex);
		const auto* rec = FindViewLocked(view);
		return rec && rec->focused;
	}

	bool PrismaCompatService::Focus(PRISMA_UI_API::PrismaView view, bool pauseGame, bool disableFocusMenu) noexcept
	{
		try {
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec) {
				REX::WARN("PrismaCompat: Focus({}) failed — invalid handle", view);
				return false;
			}
			if (rec->hidden) {
				REX::WARN("PrismaCompat: Focus({}) refused — view is hidden", view);
				return false;
			}
			if (rec->focused || rec->focusRequested) {
				return false;
			}
			// A cold document may never load. Keep the current owner until
			// presentation accepts the replacement.
			for (auto& [_, other] : m_views) {
				other.focusRequested = false;
			}
			rec->focusRequested = true;
			rec->pauseGame = pauseGame;
			rec->disableFocusMenu = disableFocusMenu;
			// Supersede any unpumped transfer. For a cold view OnViewLoad
			// queues Focus after Show, even if both arrive in this tick.
			std::erase_if(m_commands, [](const auto& cmd) { return cmd.kind == Command::Kind::Focus; });
			if (rec->loaded) {
				m_commands.push_back(Command{
					.kind = Command::Kind::Focus,
					.viewId = rec->viewId,
					.pauseGame = pauseGame,
					.disableFocusMenu = disableFocusMenu,
				});
			}
			m_commands.push_back(Command{
				.kind = Command::Kind::RefreshControls,
				.viewId = rec->viewId,
			});
			return true;
		} catch (...) {
			return false;
		}
	}

	void PrismaCompatService::Unfocus(PRISMA_UI_API::PrismaView view) noexcept
	{
		try {
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec || (!rec->focused && !rec->focusRequested)) return;
			rec->focusRequested = false;
			rec->focused = false;
			m_commands.push_back(Command{
				.kind = Command::Kind::Unfocus,
				.viewId = rec->viewId,
			});
		} catch (...) {
		}
	}

	void PrismaCompatService::Show(PRISMA_UI_API::PrismaView view) noexcept
	{
		try {
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec || !rec->hidden) return;
			rec->hidden = false;
			m_commands.push_back(Command{
				.kind = Command::Kind::Show,
				.viewId = rec->viewId,
			});
		} catch (...) {
		}
	}

	void PrismaCompatService::Hide(PRISMA_UI_API::PrismaView view) noexcept
	{
		try {
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec) return;
			rec->focusRequested = false;
			if (rec->focused) {
				rec->focused = false;
				m_commands.push_back(Command{
					.kind = Command::Kind::Unfocus,
					.viewId = rec->viewId,
				});
			}
			if (rec->hidden) return;
			rec->hidden = true;
			m_commands.push_back(Command{
				.kind = Command::Kind::Hide,
				.viewId = rec->viewId,
			});
		} catch (...) {
		}
	}

	bool PrismaCompatService::IsHidden(PRISMA_UI_API::PrismaView view) noexcept
	{
		std::scoped_lock lock(m_mutex);
		const auto* rec = FindViewLocked(view);
		return !rec || rec->hidden;
	}

	int PrismaCompatService::GetScrollingPixelSize(PRISMA_UI_API::PrismaView view) noexcept
	{
		std::scoped_lock lock(m_mutex);
		const auto* rec = FindViewLocked(view);
		return rec ? rec->scrollPixelSize : 100;
	}

	void PrismaCompatService::SetScrollingPixelSize(PRISMA_UI_API::PrismaView view, int pixelSize) noexcept
	{
		std::scoped_lock lock(m_mutex);
		if (auto* rec = FindViewLocked(view)) {
			rec->scrollPixelSize = std::clamp(pixelSize, 1, 2000);
		}
	}

	bool PrismaCompatService::IsValid(PRISMA_UI_API::PrismaView view) noexcept
	{
		std::scoped_lock lock(m_mutex);
		return FindViewLocked(view) != nullptr;
	}

	void PrismaCompatService::Destroy(PRISMA_UI_API::PrismaView view) noexcept
	{
		try {
			std::scoped_lock lock(m_mutex);
			const auto it = m_views.find(view);
			if (it == m_views.end()) return;
			const std::string viewId = it->second.viewId;
			ResetDocumentLocked(it->second);
			m_views.erase(it);
			m_commands.push_back(Command{
				.kind = Command::Kind::Destroy,
				.viewId = viewId,
			});
			REX::INFO("PrismaCompat: Destroy({})", view);
		} catch (...) {
		}
	}

	void PrismaCompatService::SetOrder(PRISMA_UI_API::PrismaView view, int order) noexcept
	{
		try {
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec) return;
			rec->order = order;
			m_commands.push_back(Command{
				.kind = Command::Kind::Order,
				.viewId = rec->viewId,
				.order = order,
			});
		} catch (...) {
		}
	}

	int PrismaCompatService::GetOrder(PRISMA_UI_API::PrismaView view) noexcept
	{
		std::scoped_lock lock(m_mutex);
		const auto* rec = FindViewLocked(view);
		return rec ? rec->order : 0;
	}

	void PrismaCompatService::CreateInspectorView(PRISMA_UI_API::PrismaView view) noexcept
	{
		std::scoped_lock lock(m_mutex);
		if (auto* rec = FindViewLocked(view)) {
			rec->inspectorCreated = true;
		}
	}

	void PrismaCompatService::SetInspectorVisibility(PRISMA_UI_API::PrismaView view, bool visible) noexcept
	{
		try {
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(view);
			if (!rec) return;
			rec->inspectorVisible = visible;
			if (visible) {
				rec->inspectorCreated = true;
				m_commands.push_back(Command{
					.kind = Command::Kind::OpenInspector,
					.viewId = rec->viewId,
				});
			}
		} catch (...) {
		}
	}

	bool PrismaCompatService::IsInspectorVisible(PRISMA_UI_API::PrismaView view) noexcept
	{
		std::scoped_lock lock(m_mutex);
		const auto* rec = FindViewLocked(view);
		return rec && rec->inspectorVisible;
	}

	void PrismaCompatService::SetInspectorBounds(PRISMA_UI_API::PrismaView, float, float, unsigned int, unsigned int) noexcept
	{
		// Chromium DevTools opens in a separate OS window rather than an in-game Ultralight texture.
	}

	bool PrismaCompatService::HasAnyActiveFocus() noexcept
	{
		std::scoped_lock lock(m_mutex);
		for (const auto& [_, rec] : m_views) {
			if (rec.focused) return true;
		}
		return false;
	}

	void PrismaCompatService::RegisterConsoleCallback(
		PRISMA_UI_API::PrismaView view,
		void (*callback)(PRISMA_UI_API::PrismaView, PRISMA_UI_API::ConsoleMessageLevel, const char*)) noexcept
	{
		std::scoped_lock lock(m_mutex);
		if (auto* rec = FindViewLocked(view)) {
			rec->onConsole = callback;
		}
	}

	void PrismaCompatService::Pump(RuntimeHost& a_host)
	{
		std::vector<Command> batch;
		{
			std::scoped_lock lock(m_mutex);
			if (!m_enabled || m_commands.empty()) return;
			batch.swap(m_commands);
		}

		for (const auto& cmd : batch) {
			// Presentation drives the shared reveal deadline. Neither a cold
			// document nor a failing one may open or capture input.
			if (cmd.kind == Command::Kind::Show || cmd.kind == Command::Kind::Focus) {
				std::scoped_lock lock(m_mutex);
				const auto* rec = FindViewLocked(ParsePrismaHandleFromViewId(cmd.viewId).value_or(0));
				if (!rec || !rec->loaded || rec->hidden || (cmd.kind == Command::Kind::Focus && !rec->focusRequested)) continue;
			}
			switch (cmd.kind) {
				case Command::Kind::Create: {
					a_host.RegisterConsoleForwarder(cmd.viewId);
					a_host.InstantiatePrismaView(MakePrismaManifest(cmd.viewId, cmd.path, cmd.order));
					break;
				}
				case Command::Kind::Show:
					a_host.SetViewHidden(cmd.viewId, false);
					break;
				case Command::Kind::Hide:
					a_host.SetViewHidden(cmd.viewId, true);
					break;
				case Command::Kind::Focus: {
					const bool accepted = a_host.FocusPrismaView(cmd.viewId, cmd.pauseGame, cmd.disableFocusMenu);
					std::scoped_lock lock(m_mutex);
					for (auto& [_, rec] : m_views) {
						if (rec.viewId == cmd.viewId) rec.focusRequested = false;
						if (accepted) rec.focused = rec.viewId == cmd.viewId;
					}
					break;
				}
				case Command::Kind::Unfocus:
					a_host.UnfocusPrismaView(cmd.viewId);
					break;
				case Command::Kind::Order:
					a_host.SetViewOrder(cmd.viewId, cmd.order);
					break;
				case Command::Kind::Destroy:
					a_host.DestroyPrismaView(cmd.viewId);
					break;
				case Command::Kind::PostWeb:
					a_host.PostToWeb(cmd.viewId, cmd.payload);
					break;
				case Command::Kind::OpenInspector:
					a_host.OpenDevTools(cmd.viewId);
					break;
				case Command::Kind::RefreshControls: {
					const nlohmann::json msg{
						{ "kind", "prisma.controlMap" },
						{ "map", BuildSkyrimControlMapJson() },
					};
					a_host.PostToWeb(cmd.viewId, Json::Dump(msg));
					break;
				}
				case Command::Kind::VrChar:
					a_host.DeliverVrChar(cmd.viewId, cmd.vrCode);
					break;
				case Command::Kind::VrKey:
					a_host.DeliverVrKey(cmd.viewId, cmd.vrCode, cmd.vrDown);
					break;
			}
		}
	}

	bool PrismaCompatService::HandleWebMessage(std::string_view a_viewId, std::string_view a_json)
	{
		const auto handle = ParsePrismaHandleFromViewId(a_viewId);
		if (!handle) return false;
		const auto parsed = Json::Parse(a_json);
		const auto kind = parsed && parsed->is_object() ? Json::Get(*parsed, "kind", std::string{}) : std::string{};
		const bool isPrismaKind = kind.starts_with("prisma.");
		if (!isPrismaKind) {
			return true;
		}

		DomReadyFn domReadyCb = nullptr;
		JsListenerFn listenerCb = nullptr;
		std::string listenerArg;
		InvokeFn invokeCb = nullptr;
		std::string invokeResult;

		{
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(*handle);
			if (!rec) return true;

			if (kind == "prisma.created") {
				QueueBindListenersLocked(*rec);
				m_commands.push_back(Command{
					.kind = Command::Kind::RefreshControls,
					.viewId = rec->viewId,
				});
			} else if (kind == "prisma.ready") {
				if (!rec->domReadyFired) {
					rec->domReadyFired = true;
					domReadyCb = rec->onDomReady;
				}
			} else if (kind == "prisma.call") {
				const auto name = Json::Get(*parsed, "name", std::string{});
				listenerArg = Json::Get(*parsed, "arg", std::string{});
				if (const auto it = rec->listeners.find(name); it != rec->listeners.end()) {
					listenerCb = it->second;
				}
			} else if (kind == "prisma.invokeResult") {
				const auto id = Json::Get(*parsed, "id", std::string{});
				invokeResult = Json::Get(*parsed, "result", std::string{});
				if (const auto it = m_pendingInvokes.find(id); it != m_pendingInvokes.end()) {
					invokeCb = it->second;
					m_pendingInvokes.erase(it);
				}
			} else if (kind == "prisma.refreshControls") {
				m_commands.push_back(Command{
					.kind = Command::Kind::RefreshControls,
					.viewId = rec->viewId,
				});
			}
		}

		InvokeCallback(a_viewId, "DOM ready", domReadyCb, *handle);
		InvokeCallback(a_viewId, "JS listener", listenerCb, listenerArg.c_str());
		InvokeCallback(a_viewId, "invoke result", invokeCb, invokeResult.c_str());
		return true;
	}

	void PrismaCompatService::HandleConsole(std::string_view a_viewId, int a_level, std::string_view a_message, bool a_logToFile)
	{
		if (a_logToFile) {
			if (a_level == 2) REX::ERROR("PrismaView '{}' console: {}", a_viewId, a_message);
			else if (a_level == 1) REX::WARN("PrismaView '{}' console: {}", a_viewId, a_message);
			else REX::DEBUG("PrismaView '{}' console: {}", a_viewId, a_message);
		}
		const auto handle = ParsePrismaHandleFromViewId(a_viewId);
		if (!handle) return;

		ConsoleFn cb = nullptr;
		{
			std::scoped_lock lock(m_mutex);
			if (const auto* rec = FindViewLocked(*handle)) {
				cb = rec->onConsole;
			}
		}
		if (cb) {
			const auto lvl = (a_level >= 0 && a_level <= 4)
				? static_cast<PRISMA_UI_API::ConsoleMessageLevel>(a_level)
				: PRISMA_UI_API::ConsoleMessageLevel::Log;
			const std::string text(a_message);
			InvokeCallback(a_viewId, "console", cb, *handle, lvl, text.c_str());
		}
	}

	void PrismaCompatService::ResetDocumentLocked(ViewRecord& a_rec)
	{
		a_rec.domReadyFired = false;
		a_rec.loaded = false;
		a_rec.focusRequested = false;
		const auto prefix = std::format("i{}_", a_rec.handle);
		std::erase_if(m_pendingInvokes, [&](const auto& pair) { return pair.first.starts_with(prefix); });
		std::erase_if(m_commands, [&](const auto& cmd) {
			return cmd.viewId == a_rec.viewId && cmd.kind != Command::Kind::Create &&
				cmd.kind != Command::Kind::Order;
		});
	}

	void PrismaCompatService::OnViewLoad(std::string_view a_viewId, bool a_failed)
	{
		const auto handle = ParsePrismaHandleFromViewId(a_viewId);
		if (!handle) return;

		DomReadyFn cb = nullptr;
		{
			std::scoped_lock lock(m_mutex);
			auto* rec = FindViewLocked(*handle);
			if (!rec) return;
			if (a_failed) {
				ResetDocumentLocked(*rec);
				rec->focused = false;
				return;
			}
			if (!rec->loaded && !rec->hidden) {
				m_commands.push_back({ .kind = Command::Kind::Show, .viewId = rec->viewId });
				if (rec->focusRequested) {
					m_commands.push_back({ .kind = Command::Kind::Focus, .viewId = rec->viewId,
						.pauseGame = rec->pauseGame, .disableFocusMenu = rec->disableFocusMenu });
				}
			}
			rec->loaded = true;
			if (!rec->domReadyFired) {
				rec->domReadyFired = true;
				cb = rec->onDomReady;
			}
		}
		InvokeCallback(a_viewId, "DOM ready", cb, *handle);
	}

	std::optional<ViewManifest> PrismaCompatService::RetryManifest(std::string_view a_viewId)
	{
		const auto handle = ParsePrismaHandleFromViewId(a_viewId);
		if (!handle) return std::nullopt;
		std::scoped_lock lock(m_mutex);
		auto* rec = FindViewLocked(*handle);
		if (!rec) return std::nullopt;
		ResetDocumentLocked(*rec);
		return MakePrismaManifest(rec->viewId, rec->normalizedPath, rec->order);
	}

	std::vector<ViewManifest> PrismaCompatService::RehydrateAll()
	{
		std::scoped_lock lock(m_mutex);
		std::vector<ViewManifest> manifests;
		for (auto& [_, rec] : m_views) {
			ResetDocumentLocked(rec);
			rec.focused = false;
			manifests.push_back(MakePrismaManifest(rec.viewId, rec.normalizedPath, rec.order));
		}
		return manifests;
	}

	void PrismaCompatService::ForgetFailedView(std::string_view a_viewId)
	{
		const auto handle = ParsePrismaHandleFromViewId(a_viewId);
		if (!handle) return;
		std::scoped_lock lock(m_mutex);
		if (auto* rec = FindViewLocked(*handle)) {
			ResetDocumentLocked(*rec);
			m_views.erase(*handle);
		}
	}

	void PrismaCompatService::DispatchGamepadEdge(std::string_view a_viewId, std::uint32_t a_xinputCode, bool a_down)
	{
		if (!IsPrismaViewId(a_viewId)) return;
		const auto mapped = MapXInputToPrismaGamepad(a_xinputCode, a_down);
		if (!mapped) return;

		const nlohmann::json msg{
			{ "kind", "prisma.gamepad" },
			{ "down", mapped->down },
			{ "w3cButtonIndex", mapped->w3cButtonIndex },
			{ "skyrimIdCode", mapped->skyrimIdCode },
			{ "action", mapped->action },
		};
		std::scoped_lock lock(m_mutex);
		m_commands.push_back(Command{
			.kind = Command::Kind::PostWeb,
			.viewId = std::string(a_viewId),
			.payload = Json::Dump(msg),
		});
	}

	void PrismaCompatService::SyncActiveFocus(std::optional<std::string_view> a_activeViewId)
	{
		std::scoped_lock lock(m_mutex);
		for (auto& [_, rec] : m_views) {
			rec.focused = rec.loaded && !rec.hidden && a_activeViewId && rec.viewId == *a_activeViewId;
		}
	}

	int PrismaCompatService::ActiveScrollPixelSize(std::string_view a_viewId) const
	{
		const auto handle = ParsePrismaHandleFromViewId(a_viewId);
		if (!handle) return 100;
		std::scoped_lock lock(m_mutex);
		const auto* rec = FindViewLocked(*handle);
		return rec ? rec->scrollPixelSize : 100;
	}

	void PrismaCompatService::EnqueueVrChar(std::uint32_t a_codePoint)
	{
		std::scoped_lock lock(m_mutex);
		for (const auto& [_, rec] : m_views) {
			if (rec.focused) {
				m_commands.push_back(Command{
					.kind = Command::Kind::VrChar,
					.viewId = rec.viewId,
					.vrCode = a_codePoint,
				});
				return;
			}
		}
	}

	void PrismaCompatService::EnqueueVrVKey(std::uint32_t a_vk, bool a_down)
	{
		std::scoped_lock lock(m_mutex);
		for (const auto& [_, rec] : m_views) {
			if (rec.focused) {
				m_commands.push_back(Command{
					.kind = Command::Kind::VrKey,
					.viewId = rec.viewId,
					.vrCode = a_vk,
					.vrDown = a_down,
				});
				return;
			}
		}
	}
}
