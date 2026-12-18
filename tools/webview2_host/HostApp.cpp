#include "HostApp.h"
#ifdef OSFUI_PROFILE_TRACE
#include "BridgeTrace.h"
#include "CaptureTrace.h"
#endif
#include "EmbeddedScripts.h"
#include "FormControls.h"
#include "DocumentNavigation.h"
#include "CaptureTiming.h"
#include "PublicationCadence.h"
#include "CaptureVisibility.h"

#include "Core/Ids.h"
#include "Core/Json.h"
#include "BrowserRetryableFailure.h"
#include "BrowserHostTransport.h"
#include "BrowserLocalUri.h"
#include "BrowserContentPolicy.h"
#include "BrowserMessages.h"
#include "BrowserPageMessages.h"
#include "Wv2CdpInput.h"
#include "BrowserProtocol.h"
#include "BrowserTextureRing.h"
#include "Win32Util.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <DispatcherQueue.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

#include "LanguageTag.h"
#include <wrl.h>
#include <wrl/client.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/base.h>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using nlohmann::json;

namespace osfui::webview2
{
	using namespace osfui::browser;
	namespace
	{
		using osfui::win32::ToUtf8;
		using osfui::win32::ToWide;

		namespace Json = OSFUI::Json;

		namespace msg = osfui::browser::msg;

		struct Logger
		{
			PipeWriter&   outbound; // forwarding never performs pipe I/O on the logging thread
			std::ofstream file;
			std::mutex    mutex;

			void Open(const std::filesystem::path& a_path)
			{
				if (a_path.empty()) return;
				std::error_code ec;
				std::filesystem::create_directories(a_path.parent_path(), ec);
				if (std::filesystem::exists(a_path, ec)) {
					auto old = a_path;
					old.replace_extension(".old.log");
					std::filesystem::rename(a_path, old, ec);
				}
				file.open(a_path, std::ios::out | std::ios::trunc);
			}

			// level: 0 info, 1 warn, 2 error
			void Log(int a_level, const std::string& a_text)
			{
				{
					std::scoped_lock lock(mutex);
					if (file.is_open()) {
						SYSTEMTIME localTime{};
						::GetLocalTime(&localTime);
						file << std::format("[{:02}-{:02} {:02}:{:02}:{:02}.{:03}] [{}] {}\n",
							localTime.wMonth, localTime.wDay, localTime.wHour, localTime.wMinute,
							localTime.wSecond, localTime.wMilliseconds,
							a_level == 2 ? "ERROR" : a_level == 1 ? "WARN" : "info", a_text);
						file.flush();
					}
				}
				// Warnings/errors also reach the game's own log; info only via InfoFwd.
				if (a_level > 0) {
					Forward(a_level, a_text);
				}
			}

			void Forward(int a_level, const std::string& a_text)
			{
				outbound.Enqueue(Json::Dump(msg::ToJson(msg::Log{ .level = a_level, .text = a_text })));
			}

			void Info(const std::string& a_text) { Log(0, a_text); }
			// Info that also reaches the game log (milestones).
			void InfoFwd(const std::string& a_text)
			{
				Log(0, a_text);
				Forward(0, a_text);
			}
			void Warn(const std::string& a_text) { Log(1, a_text); }
			void Error(const std::string& a_text) { Log(2, a_text); }
		};

		struct App
		{
			static constexpr std::size_t kMaxGameMessages = 1024;
			static constexpr std::size_t kGameMessagesPerDrain = 128;

			HANDLE      gameProcess{ nullptr };
			HANDLE      wakeEvent{ nullptr };
#ifdef OSFUI_PROFILE_TRACE
			std::unique_ptr<BridgeTrace> bridgeTrace;
#endif
			HostTransport transport{ kMaxGameMessages, {
				.onWake = [this] { if (wakeEvent) ::SetEvent(wakeEvent); },
				.onWriteFailed = [this] { if (wakeEvent) ::SetEvent(wakeEvent); },
				.onOverflow = [this] {
					quit.store(true, std::memory_order_release);
					log.Error(std::format(
						"game-message queue exceeded {} messages; closing the browser host",
						kMaxGameMessages));
				},
				.onMalformed = [this] { log.Warn("dropping unparseable pipe message"); },
			} };
			Logger      log{ transport.Outbound() };
			std::atomic_bool quit{ false };
			bool             rendererFatal{ false };  // STA thread only; first failure wins
			std::string      byeReason;  // overrides the default bye reason (STA thread only); first reason wins

			~App()
			{
				transport.Stop();
				if (gameProcess) ::CloseHandle(gameProcess);
				if (wakeEvent) ::CloseHandle(wakeEvent);
			}

			// STA thread only.
			void RequestQuit(std::string_view a_reason)
			{
				if (byeReason.empty()) byeReason = a_reason;
				quit.store(true);
				if (wakeEvent) ::SetEvent(wakeEvent);
			}

			std::uint64_t nextHeartbeatAt{ 0 };  // STA thread only

			bool                  initialized{ false };
			HWND                  gameTopLevel{ nullptr };
			std::filesystem::path viewsRoot, legacyViewsRoot, userData;
			std::uint32_t         width{ 1 }, height{ 1 };
			std::uint32_t         viewportWidth{ 1 }, viewportHeight{ 1 };
			bool                  devMode{ false };
			std::string           language;  // game language code from init; empty keeps the WebView2 default
			bool                  windowActive{ true };

			HWND bootstrapWindow{ nullptr };
			HWND hostWindow{ nullptr };

			struct View
			{
				std::string id;
				std::uint64_t generation{ 0 };
				std::wstring modId;
				std::wstring viewName;
				HWND        window{ nullptr };
				winrt::Windows::UI::Composition::ContainerVisual visual{ nullptr };
				ComPtr<ICoreWebView2Controller>            controller;
				ComPtr<ICoreWebView2CompositionController> compositionController;
				ComPtr<ICoreWebView2>                      webView;
				ComPtr<ICoreWebView2DevToolsProtocolEventReceiver> consoleReceiver;
				ComPtr<ICoreWebView2DevToolsProtocolEventReceiver> exceptionReceiver;
				struct EventTokens
				{
					std::optional<EventRegistrationToken> navigationStarting;
					std::optional<EventRegistrationToken> frameNavigationStarting;
					std::optional<EventRegistrationToken> webResourceRequested;
					std::optional<EventRegistrationToken> cursorChanged;
					std::optional<EventRegistrationToken> gotFocus;
					std::optional<EventRegistrationToken> webMessageReceived;
					std::optional<EventRegistrationToken> newWindowRequested;
					std::optional<EventRegistrationToken> navigationCompleted;
					std::optional<EventRegistrationToken> contentLoading;
					std::optional<EventRegistrationToken> domContentLoaded;
					std::optional<EventRegistrationToken> processFailed;
					std::optional<EventRegistrationToken> consoleEvent;
					std::optional<EventRegistrationToken> exceptionEvent;
				} tokens;
				bool controllerRequested{ false };
				bool securityReady{ false };
				bool hidden{ true };
				bool newWindowBlockedWarned{ false };
				bool navigationBlockedWarned{ false };
				bool frameNavigationBlockedWarned{ false };
				PageMessageGate pageGate;
				std::uint32_t logicalHeight{ kDefaultLogicalHeight };
				bool legacy{};
				bool prisma{};
				DocumentNavigation documentNavigation;
				int mouseX{}, mouseY{};
				bool          revealPending{ false };
				std::uint64_t revealDeadline{ 0 };
				std::string   revealToken;
				std::uint64_t pendingPresentationEpoch{ 0 };
				int  order{ 0 };
				bool domSeen{ false };
				bool captureWarm{ false }; // first launcher capture since navigation has been published
				std::wstring currentUrl;
				std::optional<std::wstring> pendingNavigate;
				PendingMessages queuedPostWeb;
				std::uint8_t mouseButtons{ 0 }; // Bit i = pipe button i.
				CdpInputState cdp;
			};
			std::vector<std::unique_ptr<View>> views;  // creation order (= z tie-break)
			CdpInputQueue::Clock::time_point nextCdpCheck{ CdpInputQueue::Clock::time_point::max() };
			std::uint64_t nextViewGeneration{ 1 };
			View* inputTarget{ nullptr };  // mouse/focus/synthetic-key target
			bool  captureStarted{ false };
			bool          focusGranted{ false };
			bool          pointerInputEnabled{ true };
			int           capturedMouseX{ 0 }, capturedMouseY{ 0 };
			std::uint64_t syntheticMouseRecoveryCount{ 0 };
			static constexpr std::size_t kMaxEgressWarnsPerView = 32;
			std::unordered_map<std::string, std::unordered_set<std::string>> egressWarned;
			std::uint64_t cdpKeyEvents{ 0 }, cdpTextEvents{ 0 };

			ComPtr<ID3D11Device>         device;
			ComPtr<ID3D11Device5>        device5;
			ComPtr<ID3D11DeviceContext>  context;
			ComPtr<ID3D11DeviceContext4> context4;
			LUID                         graphicsAdapterLuid{};

			winrt::Windows::System::DispatcherQueueController dispatcher{ nullptr };
			winrt::Windows::UI::Composition::Compositor compositor{ nullptr };
			winrt::Windows::UI::Composition::ContainerVisual rootVisual{ nullptr };
			winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice captureDevice{ nullptr };
			winrt::Windows::Graphics::Capture::GraphicsCaptureItem captureItem{ nullptr };
			winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool framePool{ nullptr };
			winrt::Windows::Graphics::Capture::GraphicsCaptureSession captureSession{ nullptr };
			winrt::event_token frameToken{};
			// Capture callbacks, ring publication and game-message handling share the host STA.
			bool              captureClosing{ true };
			unsigned          captureCallbackFailures{};
			CaptureVisibility captureVisibility;
			std::uint32_t      captureCadenceHz{ 0 };
			CaptureTiming     captureTiming;
			PublicationCadence publicationCadence;
#ifdef OSFUI_PROFILE_TRACE
			CaptureTrace      captureTrace;
			std::int64_t      pendingTraceSourceTime{};
#endif

			TextureRing                ring;
			bool                       lastFrameComplete{ false };
			std::uint64_t              presentationEpoch{ 0 };
			std::uint64_t consumeLagDrops{ 0 };
			ComPtr<ID3D11Texture2D> pendingCapture; // one owned latest-wins copy
			std::optional<std::uint64_t> pendingCaptureEpoch;
			struct CaptureOpening
			{
				std::string view;
				std::uint64_t epoch{ 0 };
				std::uint64_t settleUntil{ 0 };
			} captureOpening;

			ComPtr<ICoreWebView2Environment> environment;
			bool environmentRequested{ false };

			bool Send(const json& a_msg, std::unique_ptr<PipeWriter::HandleBatch> a_handles = {})
			{
				if (Json::Get(a_msg, "type", "") == msg::Console::kType &&
					Json::Get(a_msg, "json", "").size() > 1024u * 1024u) {
					log.Warn("dropping console message larger than 1 MiB");
					return false;
				}
				return SendWire(Json::Dump(a_msg), std::move(a_handles));
			}

			bool SendWire(std::string a_wire, std::unique_ptr<PipeWriter::HandleBatch> a_handles)
			{
				const auto result = transport.SendWire(std::move(a_wire), std::move(a_handles));
				if (result == PipeWriter::Result::Queued) return true;
				if (result == PipeWriter::Result::InvalidPayload) {
					log.Warn("dropping oversized outbound message");
					return false;
				}
				captureClosing = true;
				RequestQuit(result == PipeWriter::Result::Full ? "pipe-queue-full" : "pipe-write");
				return false;
			}
			static constexpr std::string_view kRevealSentinelPrefix = "__osfuiRevealReady:";
			static constexpr std::uint64_t kRevealTimeoutMs = 300;
			static constexpr std::uint64_t kColdOpenSettleMs = 100;

			void FailHost(std::string_view a_stage, HRESULT a_hr, std::string_view a_description, std::string_view a_view = {})
			{
				captureClosing = true;
				if (!rendererFatal) {
					rendererFatal = true;
					log.Error(a_view.empty()
						? std::format("{}: {} (0x{:08X})", a_stage, a_description, static_cast<unsigned>(a_hr))
						: std::format("{} (view '{}'): {} (0x{:08X})", a_stage, a_view, a_description, static_cast<unsigned>(a_hr)));
					Send(msg::ToJson(msg::Fatal{ .stage = std::string(a_stage), .view = std::string(a_view),
						.description = std::string(a_description), .code = static_cast<std::uint32_t>(a_hr) }));
				}
				RequestQuit(a_stage);
			}

			template <class Fn>
			HRESULT GuardComCallback(std::string_view a_stage, std::string_view a_view, Fn&& a_fn) noexcept
			{
				try {
					if constexpr (std::is_same_v<std::invoke_result_t<Fn>, HRESULT>) {
						return a_fn();
					} else {
						a_fn();
						return S_OK;
					}
				} catch (const winrt::hresult_error& e) {
					try {
						FailHost(a_stage, e.code().value, ToUtf8(e.message()), a_view);
					} catch (...) {
						RequestQuit(a_stage);
					}
					return S_OK;
				} catch (const std::exception& e) {
					try {
						FailHost(a_stage, E_FAIL, e.what(), a_view);
					} catch (...) {
						RequestQuit(a_stage);
					}
					return S_OK;
				} catch (...) {
					RequestQuit(a_stage);
					return S_OK;
				}
			}

			View* FindViewGeneration(const std::string& a_id, const std::uint64_t a_generation)
			{
				auto* view = FindView(a_id);
				return (view && view->generation == a_generation) ? view : nullptr;
			}

#include "HostGraphics.inl"
#include "HostCapture.inl"
#include "CdpInput.inl"
#include "MouseInput.inl"
#include "ViewPresentation.inl"
#include "ViewController.inl"
#include "GameMessages.inl"

			void DrainGameMessages()
			{
				BoundedQueue<json>::Item item;
				std::size_t drained = 0;
				while (!quit.load() && drained < kGameMessagesPerDrain && transport.TryPop(item)) {
					HandleGameMessage(item.value);
					++drained;
				}
				if (transport.PendingInbound() != 0) ::SetEvent(wakeEvent);
			}

			void CloseWebResources()
			{
				quit.store(true, std::memory_order_release);
				focusGranted = false;
				captureClosing = true;
				if (framePool) {
					try { framePool.FrameArrived(frameToken); }
					catch (const winrt::hresult_error& e) {
						log.Warn(std::format("capture frame callback removal failed (hr=0x{:08X})",
							static_cast<std::uint32_t>(e.code().value)));
					}
				}
				if (captureSession) {
					try { captureSession.Close(); }
					catch (const winrt::hresult_error& e) {
						log.Warn(std::format("capture-session close failed (hr=0x{:08X})",
							static_cast<std::uint32_t>(e.code().value)));
					}
					captureSession = nullptr;
				}
				captureCadenceHz = 0;
				if (const auto error = captureTiming.Disable()) {
					log.Warn(std::format("WGC timing policy restore failed ({})", error));
				}
				if (framePool) {
					try { framePool.Close(); }
					catch (const winrt::hresult_error& e) {
						log.Warn(std::format("capture-pool close failed (hr=0x{:08X})",
							static_cast<std::uint32_t>(e.code().value)));
					}
					framePool = nullptr;
				}
				captureItem = nullptr;
				captureOpening = {};
				ring.Release();
				// Extract views before STA COM teardown so re-entrant WebView2 completion
				// callbacks miss FindViewGeneration and hit the orphan-close path.
				auto dyingViews = std::move(views);
				views.clear();
				inputTarget = nullptr;
				for (auto& view : dyingViews) {
					DestroyOneView(*view);
				}
				environment.Reset();
				captureStarted = false;
			}

			bool SendHeartbeatIfDue()
			{
				const auto now = ::GetTickCount64();
				if (nextHeartbeatAt != 0 && now < nextHeartbeatAt) return true;
				if (!Send(msg::ToJson(msg::Heartbeat{}))) {
					quit.store(true, std::memory_order_release);
					return false;
				}
				nextHeartbeatAt = now + kHeartbeatIntervalMs;
				return true;
			}
			int Run()
			{
				// Establish timing before constructing the dispatcher/compositor and
				// browser processes. Applying it only after capture starts is too late
				// to avoid coarse startup pacing. Visibility takes over once initialized.
				EnableCaptureTiming();
				winrt::init_apartment(winrt::apartment_type::single_threaded);
				int exitCode = 0;
				try {
					if (CreateWindows() && InitializeComposition()) {
						const HANDLE waits[2] = { wakeEvent, gameProcess };
						const auto captureGameExit = [this] {
							if (::WaitForSingleObject(gameProcess, 0) != WAIT_OBJECT_0) {
								return false;
							}
							DWORD code = 0;
							if (!::GetExitCodeProcess(gameProcess, &code) || code == STILL_ACTIVE) {
								return false;
							}
							log.Info(std::format(
								"game process exited (code 0x{:08X}) - shutting down", code));
							return true;
						};
						while (!quit.load()) {
							if (!SendHeartbeatIfDue()) break;
							DWORD waitMs = AnyRevealPending() ? 50 : 1000;
							const auto now = ::GetTickCount64();
							if (captureOpening.settleUntil > now) {
								waitMs = static_cast<DWORD>((std::min)(std::uint64_t{ waitMs }, captureOpening.settleUntil - now));
							}
							if (const auto due = publicationCadence.WakeAt(); pendingCaptureEpoch && due) {
								const auto left = std::chrono::ceil<std::chrono::milliseconds>(*due - PublicationCadence::Clock::now()).count();
								waitMs = static_cast<DWORD>(std::clamp<std::int64_t>(left, 0, waitMs));
							}
#ifdef OSFUI_PROFILE_TRACE
							const auto waitStarted = bridgeTrace ? BridgeTrace::Tick() : 0;
#endif
							const DWORD wait = ::MsgWaitForMultipleObjectsEx(
								2, waits, waitMs,
								QS_ALLINPUT, MWMO_INPUTAVAILABLE);
#ifdef OSFUI_PROFILE_TRACE
							if (bridgeTrace) bridgeTrace->WaitReturned(waitStarted, BridgeTrace::Tick(), wait);
#endif
							if (wait == WAIT_OBJECT_0 + 1) {
								captureGameExit();
								break;
							}
							if (transport.Disconnected()) {
								if (!captureGameExit()) log.Info("game pipe closed - shutting down");
								break;
							}
							DrainGameMessages();
							if (quit.load()) break;
							TickReveals();
							MSG message{};
							// Limit callback processing so native commands can still revoke focus.
							for (std::size_t dispatched = 0; dispatched < 64 &&
								::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++dispatched) {
								::TranslateMessage(&message);
								::DispatchMessageW(&message);
							}
							// A static page may not produce another capture after its final paint.
							const auto due = publicationCadence.WakeAt();
							if (captureOpening.settleUntil || (due && PublicationCadence::Clock::now() >= *due)) {
								RetryPendingCapture();
							}
						}
					} else {
						exitCode = 5;
					}
				} catch (const winrt::hresult_error& e) {
					exitCode = 10;
					FailHost("host-loop", e.code().value, ToUtf8(e.message()));
				} catch (const std::exception& e) {
					exitCode = 10;
					FailHost("host-loop", E_FAIL, e.what());
				}

				// Mark shutdown before teardown so STA COM pumping inside CloseWebResources
				// cannot re-enter setup callbacks or resurrect WGC capture.
				quit.store(true, std::memory_order_release);
				if (transport.WriterFailure() == PipeWriter::Failure::Overflow) {
					log.Info("outbound pipe queue exceeded its message/byte limit - shutting down");
				} else if (transport.WriterFailure() == PipeWriter::Failure::Write) {
					log.Info("outbound pipe write failed: " + transport.LastErrorText());
				}
				Send(msg::ToJson(msg::Bye{
					.reason = !byeReason.empty() ? byeReason
						: exitCode == 0          ? "shutdown"
												 : "init-failed" }));
				transport.Stop(std::chrono::milliseconds{ 250 });
				CloseWebResources();
#ifdef OSFUI_PROFILE_TRACE
				if (!captureTrace.Save()) log.Warn("could not write WGC timing trace");
#endif
				if (dispatcher) {
					try { dispatcher.ShutdownQueueAsync(); }
					catch (const winrt::hresult_error& e) {
						log.Warn(std::format("dispatcher shutdown failed (hr=0x{:08X})",
							static_cast<std::uint32_t>(e.code().value)));
					}
					dispatcher = nullptr;
				}
				rootVisual = nullptr;
				compositor = nullptr;
				captureDevice = nullptr;
				ring.Detach();
				context4.Reset();
				context.Reset();
				device5.Reset();
				device.Reset();
				if (hostWindow) {
					::DestroyWindow(hostWindow);
					hostWindow = nullptr;
				}
				if (bootstrapWindow) {
					::DestroyWindow(bootstrapWindow);
					bootstrapWindow = nullptr;
				}
				log.Info(std::format("browser host exiting (code {})", exitCode));
				return exitCode;
			}
		};
	}

	int RunHost(const HostOptions& a_options)
	{
		App app;
		app.log.Open(a_options.logFile);
#ifdef OSFUI_PROFILE_TRACE
		if (a_options.traceBridge) {
			app.bridgeTrace = std::make_unique<BridgeTrace>();
			app.transport.SetWireObservers(
				[&app](const std::string& wire) { app.bridgeTrace->Wire(BridgeTrace::Read, wire); },
				[&app](const std::string& wire) { app.bridgeTrace->Wire(BridgeTrace::Write, wire); });
		}
		app.captureTrace.Open(a_options.logFile);
#endif

		const bool elevated = osfui::win32::IsProcessElevated();
		const auto exePath = osfui::win32::ModulePath();
		app.log.Info(std::format(
			"osfui_webview2_host starting (pid {}, game pid {}, pipe '{}', elevated={}, exe '{}')",
			::GetCurrentProcessId(), a_options.gamePid, ToUtf8(a_options.pipeName),
			elevated ? "yes" : "no", ToUtf8(exePath.native())));

		if (!app.transport.Connect(a_options.pipeName, 15000, a_options.gamePid)) {
			app.log.Error("pipe connect failed: " + app.transport.LastErrorText());
			return 2;
		}

		app.gameProcess = ::OpenProcess(
			PROCESS_DUP_HANDLE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
			FALSE, a_options.gamePid);
		if (!app.gameProcess) {
			const auto error = ::GetLastError();
			auto message = std::format("OpenProcess(game pid {}) failed ({})", a_options.gamePid, error);
			if (error == ERROR_ACCESS_DENIED) {
				message += std::format("access denied: the game is likely running elevated (as administrator) while this browser host is not (elevated={}); run the game/MO2 without administrator rights",
					elevated ? "yes" : "no");
			}
			app.log.Error(message);
			return 4;
		}

		app.wakeEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!app.wakeEvent) {
			app.log.Error(std::format("CreateEvent(wake) failed (Win32 error {})", ::GetLastError()));
			return 10;
		}
		app.transport.StartWriter();

		LPWSTR webView2RuntimeVersionRaw = nullptr;
		std::string webView2RuntimeVersion = "unknown";
		if (SUCCEEDED(::GetAvailableCoreWebView2BrowserVersionString(nullptr, &webView2RuntimeVersionRaw)) &&
			webView2RuntimeVersionRaw) {
			webView2RuntimeVersion = ToUtf8(webView2RuntimeVersionRaw);
			::CoTaskMemFree(webView2RuntimeVersionRaw);
		} else {
			app.log.Warn("WebView2 Runtime version unavailable; environment creation will report the failure to OSF Settings.");
		}
		if (!app.Send(osfui::browser::msg::ToJson(osfui::browser::msg::Hello{
				.protocolVersion = kBrowserHostProtocolVersion,
				.runtimeVersion = webView2RuntimeVersion,
				.backend = "webview2",
			}))) {
			app.log.Error("hello could not be queued");
			return 7;
		}
		app.log.Info("hello queued (WebView2 Runtime " + webView2RuntimeVersion + ")");

		app.transport.StartReader();
		int code = 10;
		try {
			code = app.Run();
		} catch (const winrt::hresult_error& e) {
			app.log.Error("unhandled browser-host failure: " + ToUtf8(e.message()));
		} catch (const std::exception& e) {
			app.log.Error(std::string("unhandled browser-host failure: ") + e.what());
		}
		// Run() normally stops both transport threads; this also covers the exception path.
		app.quit.store(true);
		::SetEvent(app.wakeEvent);
		app.transport.Stop();
#ifdef OSFUI_PROFILE_TRACE
		if (app.bridgeTrace && !app.bridgeTrace->Save(a_options.logFile.parent_path() / "bridge-host.csv")) return 11;
#endif
		return code;
	}
}
