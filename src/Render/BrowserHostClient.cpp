#include "Render/BrowserHostClient.h"
#include "Render/BrowserBuild.h"
#include "Render/BrowserHostEnvironment.h"
#include "Render/BrowserHostRetirement.h"
#include "Render/BrowserHostRuntime.h"
#include "Render/SharedFrameConsumer.h"

#include <atomic>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Core/EngineGraphics.h"
#include "Core/Json.h"
#include "Core/Log.h"
#include "Core/Utf8Path.h"
#include "Core/Version.h"
#include "Input/BrowserKeyboard.h"
#include "Input/OverlayInputHook.h"

#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOMINMAX
#include <Windows.h>
#include <nlohmann/json.hpp>

#include "BrowserBoundedQueue.h"
#include "BrowserBrokerLaunch.h"
#include "BrowserMessages.h"
#include "Render/BrowserNotifications.h"
#include "BrowserPipe.h"
#include "BrowserProtocol.h"
#include "Win32Util.h"

using nlohmann::json;

namespace OSFUI
{
	namespace
	{
		using osfui::win32::ToUtf8;
		// Copy values while holding stateMutex; do not keep ViewRec references or string_views after unlocking.
		namespace msg = osfui::browser::msg;
	}

	struct BrowserHostClient::Impl
	{
		using Notify = BrowserNotification;

		BrowserHostConfig      config;
		BrowserHostEnvironment env;
		std::string            language;  // Resolved before Start; immutable while the worker runs.
		std::uint32_t          adapterLuidLow{ 0 }, adapterLuidHigh{ 0 };
		bool                   adapterLuidKnown{ false };
		bool                   retryWithSharedMemory{ false };  // Set before the replacement worker starts.

		WebMessageHandler       onWebMessage;
		LoadHandler             onLoad;
		FailureHandler          onFailure;
		CursorChangeHandler     onCursorChange;
		BackHandler             onBack;
		// Game-thread only (Drain/setters).
		std::unordered_map<std::string, ConsoleHandler>    consoleHandlers;  // viewId -> cb

		// Preserve creation order for equal z values; send later changes after the worker's snapshot.
		struct ViewRec
		{
			std::string id;
			std::string entry;
			bool legacy{};
			bool prisma{};
			bool        hidden{ true };
			bool settleColdOpen{ false };
			int         order{ 0 };
			// Scale the page's CSS height to the output height.
			std::uint32_t logicalHeight{ kDefaultViewHeight };
		};
		std::mutex           stateMutex;
		std::uint64_t        hostSession{};
		std::vector<ViewRec> views;
		std::string          inputTargetId;
		bool                 allHidden{ true };  // no visible view => incoming frames are released
		// Each show needs a new frame before becoming visible.
		std::uint64_t        presentationEpoch{ 0 };
		std::uint32_t        width{ 1 }, height{ 1 };
		std::uint32_t        viewportWidth{ 1 }, viewportHeight{ 1 };
		bool                 pointerInputEnabled{ true };
		bool                 focusRequested{ false };
		bool                 windowActive{ true };  // activation messages, reconciled against the foreground window each tick
		std::atomic_bool     windowActiveAtomic{ true };
		std::atomic_bool     hasViews{ false };

		// Failed persists until RestartAfterFailure.
		enum class Lifecycle : std::uint8_t
		{
			Stopped,
			Starting,
			Running,
			Stopping,
			Failed
		};

		osfui::browser::Pipe pipe;
		std::thread      worker;
		std::thread      writer;  // Spawned by the worker once connected; joined after the worker.
		std::atomic<Lifecycle> lifecycle{ Lifecycle::Stopped };
		HANDLE hostProcess{ nullptr };  // Written by the worker; retirement reads it only after joining the worker.

		BrowserNotifications notifications;

		std::shared_ptr<SharedFrameConsumer> frames{ std::make_shared<SharedFrameConsumer>() };

		void Push(Notify a_value)
		{
			if (!notifications.Push(std::move(a_value))) SignalDead("inbound browser notification queue exceeded its capacity");
		}

		static constexpr std::size_t kMaxOutbound = 512;
		osfui::browser::BoundedQueue<std::string> outbound{ kMaxOutbound };
		BrowserHostRetirement retirement{ kMaxOutbound }; // Runtime-owned; joins before Impl destruction. Replay: stateMutex.

		bool IsRunning() const { return lifecycle.load(std::memory_order_acquire) == Lifecycle::Running; }
		bool IsStarting() const { return lifecycle.load(std::memory_order_acquire) == Lifecycle::Starting; }

		void SignalDead(std::string_view a_reason, std::string_view a_permanentStage = {})
		{
			// Ignore failures after stopping or an earlier failure.
			auto prior = lifecycle.load(std::memory_order_acquire);
			bool failed = false;
			while (prior == Lifecycle::Starting || prior == Lifecycle::Running) {
				if (lifecycle.compare_exchange_weak(prior, Lifecycle::Failed, std::memory_order_acq_rel)) {
					failed = true;
					break;
				}
			}
			if (failed) {
				REX::ERROR("BrowserHostClient: {}", a_reason);
				if (a_permanentStage.empty()) Push(Notify{ .kind = Notify::Kind::Dead });
				else Push(Notify{ .kind = Notify::Kind::Fatal, .text = std::string(a_permanentStage),
					.detail = std::string(a_reason), .unsignedCode = static_cast<std::uint32_t>(E_INVALIDARG) });
			}
			outbound.Close();
			pipe.Close();
		}

		std::string CoalesceKey(const json& a_msg)
		{
			return osfui::browser::GameMessageCoalesceKey(
				Json::Get(a_msg, "type", ""),
				Json::Get(a_msg, "kind", ""),
				Json::Get(a_msg, "view", ""));
		}

		bool EnqueueWire(std::string a_wire, std::string a_key, bool a_queueBeforeConnect)
		{
			// Rehydration starts as soon as retirement is requested. Preserve its
			// messages separately so the old writer can never consume the replay.
			// SendOrQueue callers hold stateMutex, which serializes the replay.
			if (a_queueBeforeConnect && lifecycle.load(std::memory_order_acquire) == Lifecycle::Stopping) {
				return retirement.Push(std::move(a_wire), std::move(a_key));
			}
			if (!a_queueBeforeConnect && !IsRunning()) {
				return false;
			}
			const auto result = outbound.Push(std::move(a_wire), std::move(a_key));
			if (result == decltype(outbound)::PushResult::Full) {
				SignalDead(std::format(
					"outbound IPC message queue exceeded {} messages", kMaxOutbound));
				return false;
			}
			return result != decltype(outbound)::PushResult::Closed;
		}

		void Send(const json& a_msg) { if (IsRunning()) EnqueueWire(Json::Dump(a_msg), CoalesceKey(a_msg), false); }

		void SendMouse(const msg::Mouse& a_mouse)
		{
			if (!IsRunning()) return;
			EnqueueWire(msg::Encode(a_mouse),
				osfui::browser::GameMessageCoalesceKey(msg::Mouse::kType, a_mouse.kind), false);
		}

		// Queue the connection snapshot before any events. Requires stateMutex.
		void SendOrQueue(const json& a_msg) { EnqueueWire(Json::Dump(a_msg), CoalesceKey(a_msg), true); }

		bool PublishConnected(std::vector<osfui::browser::BoundedQueue<std::string>::Item> a_bootstrap)
		{
			// Prepend before Running: a Send that observes Running is ordered after the snapshot.
			// Allow bootstrap headroom above kMaxOutbound so a full pre-connect/replay queue cannot
			// kill a healthy helper on connect; stop or failure still closes the queue.
			if (!outbound.SetBootstrap(std::move(a_bootstrap))) return false;
			auto expected = Lifecycle::Starting;
			return lifecycle.compare_exchange_strong(expected, Lifecycle::Running, std::memory_order_acq_rel);
		}

		void WriterMain()
		{
			try {
				decltype(outbound)::Item item;
				while (outbound.WaitPop(item)) {
					const auto result = pipe.WriteMessage(item.value);
					if (result == osfui::browser::Pipe::WriteResult::InvalidPayload) {
						REX::WARN("BrowserHostClient: dropped oversized outbound message");
					}
					if (result == osfui::browser::Pipe::WriteResult::Disconnected) {
						SignalDead("outbound pipe writer failed: " + pipe.LastErrorText());
						return;
					}
				}
			} catch (const std::exception& e) {
				SignalDead(std::format("outbound pipe writer threw: {}", e.what()));
			} catch (...) {
				SignalDead("outbound pipe writer threw an unknown exception");
			}
		}

		// stateMutex must be held.
		ViewRec* FindView(std::string_view a_id)
		{
			for (auto& view : views) {
				if (view.id == a_id) return &view;
			}
			return nullptr;
		}

		// stateMutex must be held.
		void RecomputeAllHidden()
		{
			allHidden = true;
			for (const auto& view : views) {
				if (!view.hidden) {
					allHidden = false;
					return;
				}
			}
		}

		// Requires stateMutex. Reject frames from earlier presentations.
		void BeginPresentation()
		{
			frames->SetPresentation(++presentationEpoch, !allHidden);
		}

		void SendViewport()
		{
			Send(ToJson(msg::Viewport{ .width = viewportWidth, .height = viewportHeight, .presentationEpoch = presentationEpoch }));
		}

		// Startup (worker thread)

		bool Start()
		{
			auto expected = Lifecycle::Stopped;
			if (!lifecycle.compare_exchange_strong(expected, Lifecycle::Starting,
					std::memory_order_acq_rel)) {
				return expected == Lifecycle::Starting || expected == Lifecycle::Running;
			}

			// Browser capture textures must use the game's adapter.
			if (!adapterLuidKnown) {
				const auto luid = QueryEngineAdapterLuid();
				if (!luid) {
					lifecycle.store(Lifecycle::Stopped, std::memory_order_release);
					return false;
				}
				{
					std::scoped_lock lock(stateMutex);
					adapterLuidLow = luid->low;
					adapterLuidHigh = luid->high;
					adapterLuidKnown = true;
				}
				REX::DEBUG("BrowserHostClient: game adapter LUID 0x{:08X}:0x{:08X}",
					adapterLuidHigh, adapterLuidLow);
			}

			pipe.PrepareForOpen();
			env.PrepareViewFiles();  // Also covers view demand before the data-load notification.
			worker = std::thread([this] { WorkerMain(); });
			REX::DEBUG("BrowserHostClient: starting browser-host transport threads");
			return true;
		}

		void WorkerMain()
		{
			try {
			if (!env.WaitForViewFiles()) {
				SignalDead("views cache preparation failed");
				return;
			}
			if (lifecycle.load(std::memory_order_acquire) != Lifecycle::Starting) return;
			if (!env.PrepareHelpers()) {
				SignalDead("browser-host executable preparation failed");
				return;
			}

			static std::atomic<std::uint32_t> nextPipeNonce{ static_cast<std::uint32_t>(::GetTickCount64()) };
			const auto nonce = nextPipeNonce.fetch_add(1, std::memory_order_relaxed);
			const auto pipeName = std::format(L"{}{}-{:08x}",
				osfui::browser::kPipePrefix, ::GetCurrentProcessId(), nonce);
			auto args = std::format(L"--pipe={} --game-pid={} --log=\"{}\"",
				pipeName, ::GetCurrentProcessId(), env.BrowserHostLog().native());

			// Claim the first pipe instance before launch to prevent name squatting.
			if (!pipe.CreateServer(pipeName)) {
				SignalDead("could not create the private browser-host pipe: " + pipe.LastErrorText());
				return;
			}
			if (!IsStarting()) return;

			const bool usvfs = UsesVirtualFilesystem();
			const bool elevated = osfui::win32::IsProcessElevated();
			if (elevated && usvfs) {
				REX::WARN("BrowserHostClient: the game is running elevated under "
						  "MO2; using the elevated broker fallback");
			}
			const auto launchTime = std::filesystem::file_time_type::clock::now();
			const auto launch = osfui::browser::LaunchDetached(
				env.BrowserHostExe().native(), args, env.BrowserBrokerExe().native(), /*a_preferBroker=*/usvfs, [this] { return !IsStarting(); });
			if (!launch.ok) {
				REX::ERROR("BrowserHostClient: browser-host launch failed [{}]", launch.detail);
				SignalDead("browser-host launch failed");
				return;
			}
			REX::INFO("BrowserHostClient: browser host launched via {} (usvfs={}, elevated={}){}",
				osfui::browser::LaunchMethodName(launch.method), usvfs, elevated,
				launch.detail.empty() ? "" : " detail=[" + launch.detail + "]");

			if (!pipe.WaitForClient(20000)) {
				REX::ERROR("BrowserHostClient: browser host never connected: {} "
						   "(browser-host log: {})", pipe.LastErrorText(), Utf8Path(env.BrowserHostLog()));
				env.LogStartFailureDiagnostics(launchTime);
				SignalDead("browser host did not connect");
				return;
			}
			const auto peerPid = pipe.ClientProcessId();
			if (!peerPid) {
				SignalDead("could not identify the connected browser host: " + pipe.LastErrorText());
				return;
			}

			// Apply one deadline to startup diagnostics and hello.
			const auto helloDeadline = ::GetTickCount64() +
				osfui::browser::kHelloTimeoutMs;
			std::string payload;
			json hello;
			for (int preHello = 0; ; ++preHello) {
				const auto now = ::GetTickCount64();
				if (now >= helloDeadline ||
					!pipe.ReadMessage(payload, static_cast<std::uint32_t>(
						helloDeadline - now))) {
					REX::ERROR("BrowserHostClient: browser host connected but did not complete hello in {}ms: {}",
						osfui::browser::kHelloTimeoutMs, pipe.LastErrorText());
					env.LogStartFailureDiagnostics(launchTime);
					SignalDead("browser-host hello timed out");
					return;
				}
				hello = Json::Parse(payload).value_or(json{});
				if (preHello < 32 && Json::Get(hello, "type", "") == msg::Log::kType) {
					const auto entry = msg::FromJson<msg::Log>(hello);
					LogBrowserHostLine(entry.level, entry.text);
					continue;
				}
				break;
			}

			const auto greeting = msg::FromJson<msg::Hello>(hello);
			if (Json::Get(hello, "type", "") != msg::Hello::kType ||
				greeting.protocolVersion != osfui::browser::kBrowserHostProtocolVersion) {
				REX::ERROR("BrowserHostClient: rejected browser-host hello (protocol={}, pid={}, browser-host log: {})",
					greeting.protocolVersion, *peerPid, Utf8Path(env.BrowserHostLog()));
				SignalDead("browser-host protocol mismatch; reinstall one complete OSF UI edition", "host-handshake");
				return;
			}

			const HANDLE browserHostProcess = ::OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, *peerPid);
			if (!browserHostProcess) {
				SignalDead(std::format("OpenProcess(browser-host pid {}) failed ({})", *peerPid, ::GetLastError()));
				return;
			}
			hostProcess = browserHostProcess;

			const auto runtimeVersion = greeting.runtimeVersion.empty() ? std::string("?") : greeting.runtimeVersion;
			if (!msg::IsCompatibleHello(greeting, kCompiledBrowserBackend)) {
				SignalDead("browser-host backend does not match the selected edition; reinstall one complete OSF UI edition", "host-handshake");
				return;
			}
			REX::INFO("{}: verified {} browser-host pid {} up (runtime {})",
				kPluginName, osfui::browser::BackendName(kCompiledBrowserBackend), *peerPid, runtimeVersion);
			env.StartRuntimeCopiesPruneOnce();

			using OutItem = osfui::browser::BoundedQueue<std::string>::Item;
			std::vector<OutItem> bootstrap;
			const auto addBootstrap = [&](json a_message) {
				bootstrap.push_back(OutItem{ Json::Dump(a_message) });
			};
			bool connected = false;
			{
				std::scoped_lock lock(stateMutex);
				hostSession = GameSession::Applied();
				addBootstrap(ToJson(msg::Init{
					.topLevelHwnd = reinterpret_cast<std::uint64_t>(OverlayInputHook::GameWindow()),
					.viewsPath = ToUtf8(env.MappedViewsRoot().native()),
					.legacyViewsPath = ToUtf8(env.MappedLegacyViewsRoot().native()),
					.width = width,
					.height = height,
					.userDataDir = ToUtf8(env.UserData().native()),
					.devMode = config.devMode,
					.language = language,
					.adapterLuidLow = adapterLuidLow,
					.adapterLuidHigh = adapterLuidHigh,
					.preferSharedMemory = retryWithSharedMemory || PrefersSharedMemoryTransport(),
					.session = hostSession,
				}));
				addBootstrap(ToJson(msg::Viewport{
					.width = viewportWidth,
					.height = viewportHeight,
					.presentationEpoch = presentationEpoch,
				}));
				addBootstrap(ToJson(msg::PointerInput{ .enabled = pointerInputEnabled }));
				addBootstrap(ToJson(msg::WindowActive{ .active = windowActive }));
				for (const auto& view : views) {
					addBootstrap(ToJson(msg::Navigate{ .id = view.id, .entry = view.entry,
						.logicalHeight = view.logicalHeight, .legacy = view.legacy, .prisma = view.prisma }));
					addBootstrap(ToJson(msg::SetHidden{ .view = view.id,
						.hidden = view.hidden, .presentationEpoch = presentationEpoch, .settleColdOpen = view.settleColdOpen }));
					addBootstrap(ToJson(msg::SetOrder{ .view = view.id, .order = view.order }));
				}
				if (!inputTargetId.empty()) {
					addBootstrap(ToJson(msg::SetInputTarget{ .view = inputTargetId }));
				}
				addBootstrap(ToJson(msg::Focus{ .focused = focusRequested }));
				// Hold stateMutex so the snapshot is queued before later changes.
				connected = PublishConnected(std::move(bootstrap));
			}
			if (!connected) {
				SignalDead("browser-host startup cancelled before connection snapshot could publish");
				return;
			}

			// Retirement joins the worker before the writer, so this assignment is visible to it.
			writer = std::thread([this] { WriterMain(); });
			ReadLoop();
			SignalDead("browser-host connection ended unexpectedly: " + pipe.LastErrorText());
			} catch (const std::exception& e) {
				SignalDead(std::format("browser-host transport worker threw: {}", e.what()));
			} catch (...) {
				SignalDead("browser-host transport worker threw an unknown exception");
			}
		}
		// Inbound (worker thread)

		void ReadLoop()
		{
			std::string payload;
			auto heartbeatDeadline = ::GetTickCount64() +
				osfui::browser::kHeartbeatTimeoutMs;
			while (IsRunning()) {
				const auto now = ::GetTickCount64();
				if (now >= heartbeatDeadline) {
					REX::ERROR("BrowserHostClient: browser-host heartbeat expired after {}ms",
						osfui::browser::kHeartbeatTimeoutMs);
					return;
				}
				if (!pipe.ReadMessage(payload, static_cast<std::uint32_t>(
						heartbeatDeadline - now))) {
					return;
				}
				const auto parsed = Json::Parse(payload);
				if (!parsed) continue;
				const json& message = *parsed;
				// Malformed page data must not throw on the worker thread.
				const auto type = Json::Get(message, "type", "");
				if (type == msg::Heartbeat::kType) {
					heartbeatDeadline = ::GetTickCount64() +
						osfui::browser::kHeartbeatTimeoutMs;
					continue;
				}
				if (type == msg::Frame::kType) {
					OnFrameMessage(msg::FromJson<msg::Frame>(message));
				} else if (type == msg::Textures::kType) {
					OnTexturesMessage(msg::FromJson<msg::Textures>(message));
				} else if (type == msg::WebMessage::kType) {
					Push(Notify::FromWeb(msg::FromJson<msg::WebMessage>(message)));
				} else if (type == msg::BackUnhandled::kType) {
					const auto back = msg::FromJson<msg::BackUnhandled>(message);
					Push(Notify{ .kind = Notify::Kind::Back, .view = back.view, .presentationEpoch = back.presentationEpoch, .session = back.session });
				} else if (type == msg::LoadEvent::kType) {
					const auto load = msg::FromJson<msg::LoadEvent>(message);
					Push(Notify{ .kind = Notify::Kind::Load,
						.view = load.view,
						.text = load.url,
						.detail = load.description,
						.failed = load.failed,
						.code = load.code });
				} else if (type == msg::Fatal::kType) {
					const auto fatal = msg::FromJson<msg::Fatal>(message);
					Push(Notify{ .kind = Notify::Kind::Fatal,
						.view = fatal.view,
						.text = fatal.stage,
						.detail = fatal.description,
						.unsignedCode = fatal.code });
					// Ignore loads and frames after the host has failed.
					SignalDead("browser host reported a fatal error");
					return;
				} else if (type == msg::Console::kType) {
					auto console = msg::FromJson<msg::Console>(message);
					Push(Notify{ .kind = Notify::Kind::Console,
						.view = std::move(console.view), .text = std::move(console.json) });
				} else if (type == msg::Cursor::kType) {
					// Cursor callbacks run on the transport thread by contract.
					if (IsRunning() && onCursorChange) {
						onCursorChange(msg::FromJson<msg::Cursor>(message).id);
					}
				} else if (type == msg::Log::kType) {
					auto entry = msg::FromJson<msg::Log>(message);
					Push(Notify{ .kind = Notify::Kind::Log,
						.text = std::move(entry.text), .code = entry.level });
				} else if (type == msg::Bye::kType) {
					REX::INFO("BrowserHostClient: browser-host bye ({})",
						msg::FromJson<msg::Bye>(message).reason);
				}
			}
		}

		void OnTexturesMessage(const msg::Textures& a_msg)
		{
			// Accept announced ring depths only within the plugin's fixed capacity.
			static_assert(osfui::browser::kRingSlots <= SharedRingDesc::kMaxSlots);
			SharedRingDesc desc{};
			const auto& slots = a_msg.slots;
			const auto closeHandleValue = [](std::uint64_t a_value) {
				if (a_value != 0) {
					::CloseHandle(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(a_value)));
				}
			};
			bool malformed = a_msg.width == 0 || a_msg.height == 0 ||
				a_msg.width > SharedRingDesc::kMaxDimension || a_msg.height > SharedRingDesc::kMaxDimension;
			if (!malformed && a_msg.sharedMemory != 0) {
				malformed = !slots.empty() || a_msg.produceFence != 0 ||
					!SharedRingDesc::HasValidSharedMemoryLayout(
						a_msg.width, a_msg.height, a_msg.slotCount, a_msg.rowPitch, a_msg.slotBytes);
			} else if (!malformed) {
				malformed = slots.empty() || slots.size() > SharedRingDesc::kMaxSlots ||
					a_msg.produceFence == 0;
				for (std::size_t i = 0; !malformed && i < slots.size(); ++i) {
					malformed = slots[i] == 0;
				}
			}
			if (malformed) {
				for (const auto handle : slots) closeHandleValue(handle);
				closeHandleValue(a_msg.produceFence);
				closeHandleValue(a_msg.sharedMemory);
				SignalDead("browser host announced an invalid shared texture ring");
				return;
			}
			if (a_msg.sharedMemory != 0) {
				desc.sharedMemory = reinterpret_cast<void*>(
					static_cast<std::uintptr_t>(a_msg.sharedMemory));
				desc.slotCount = a_msg.slotCount;
				desc.rowPitch = a_msg.rowPitch;
				desc.slotBytes = a_msg.slotBytes;
			} else {
				for (std::size_t i = 0; i < slots.size(); ++i) {
					desc.slotHandles[i] = reinterpret_cast<void*>(
						static_cast<std::uintptr_t>(slots[i]));
					++desc.slotCount;
				}
				desc.produceFence = reinterpret_cast<void*>(
					static_cast<std::uintptr_t>(a_msg.produceFence));
			}
			desc.width = a_msg.width;
			desc.height = a_msg.height;
			desc.adapterLuidLow = a_msg.adapterLuidLow;
			desc.adapterLuidHigh = a_msg.adapterLuidHigh;
			frames->AnnounceRing(desc);
		}

		void OnFrameMessage(const msg::Frame& a_msg)
		{
			if (frames->Publish(a_msg.slot, a_msg.serial, a_msg.width, a_msg.height, a_msg.presentationEpoch, a_msg.complete) == SharedFrameState::PublishResult::Invalid) {
				SignalDead("browser host published an invalid or still-owned ring slot");
			}
		}


		void DrainNotifications()
		{
			auto local = notifications.TakeBatch();
			// Old callbacks can arrive while the background worker closes its pipe.
			// They must not restore a page/input grant belonging to that document.
			if (lifecycle.load(std::memory_order_acquire) == Lifecycle::Stopping) return;
			for (; !local.empty(); local.pop_front()) {
				auto& value = local.front();
				if (value.kind != Notify::Kind::Fatal && value.kind != Notify::Kind::Dead &&
					value.kind != Notify::Kind::Log && !IsRunning()) continue;
				switch (value.kind) {
				case Notify::Kind::Back:
					if (onBack && value.session == GameSession::Current()) onBack(value.view, value.presentationEpoch);
					break;
				case Notify::Kind::Web:
					{
						bool knownView = false;
						{
							std::scoped_lock lock(stateMutex);
							knownView = FindView(value.view) != nullptr;
						}
						if (onWebMessage && knownView) {
							const bool handled = value.DispatchWeb(onWebMessage, [this](std::string_view view, std::string_view reply) {
								EnqueueWire(msg::EncodePostWeb(view, reply), {}, false);
							});
							if (!handled) {
								notifications.DeferBatch(std::move(local));
								return;
							}
						}
					}
					break;
				case Notify::Kind::Load:
					if (onLoad) {
						const LoadEvent event{
							.viewId = value.view,
							.failed = value.failed,
							.url = value.text,
							.description = value.detail,
							.errorCode = value.code
						};
						onLoad(event);
					}
					break;
				case Notify::Kind::Fatal:
					if (onFailure) {
						onFailure(FailureEvent{
							.stage = value.text,
							.viewId = value.view,
							.description = value.detail,
							.errorCode = value.unsignedCode
						});
					}
					break;
				case Notify::Kind::Console:
					DeliverConsole(value.view, value.text);
					break;
				case Notify::Kind::Log:
					LogBrowserHostLine(value.code, value.text);
					break;
				case Notify::Kind::Dead:
					REX::ERROR("BrowserHostClient: browser-host connection lost — the "
							   "overlay is closing before bounded browser-host recovery begins "
							   "(browser-host log: {})", Utf8Path(env.BrowserHostLog()));
					if (onFailure) {
						onFailure(FailureEvent{
							.stage = "host-connection",
							.viewId = inputTargetId,
							.description = "Browser-host connection lost",
							.errorCode = 0
						});
					}
					break;
				}
			}
		}

		void DeliverConsole(const std::string& a_view, const std::string& a_payload)
		{
			const auto found = consoleHandlers.find(a_view);
			if (found == consoleHandlers.end() || !found->second) return;
			int         level = 0;
			std::string text = a_payload;
			// Lenient parse: payloads are page-authored.
			if (const auto parsed = Json::Parse(a_payload)) {
				const auto type = Json::Get(*parsed, "type", "log");
				level = type == "warning" ? 1 : type == "error" ? 2 :
					type == "debug" ? 3 : type == "info" ? 4 : 0;
				if (const auto* args = Json::GetArray(*parsed, "args"); args && !args->empty()) {
					const auto& first = args->front();
					text = Json::Get(first, "value",
						Json::Get(first, "description", a_payload));
				}
			}
			found->second(level, std::move(text));
		}


		// EOF requests shutdown in both helpers. Give CEF time to close browsers and flush its profile.
		void StopTransport()
		{
			// Pipe cancellation, thread joins, and helper exit waits run off the
			// runtime tick during recovery. The destructor also uses this path.
			outbound.Close();
			pipe.Close();
			if (worker.joinable()) worker.join();
			if (writer.joinable()) writer.join();
			frames->Disconnect();

			if (const HANDLE browserHostProcess = std::exchange(hostProcess, nullptr)) {
				// CEF has its own five-second close deadline. Terminate only a helper that outlives it.
				if (::WaitForSingleObject(browserHostProcess, 6000u) == WAIT_TIMEOUT) {
					REX::WARN("BrowserHostClient: helper did not exit after pipe closure; terminating after six seconds");
					::TerminateProcess(browserHostProcess, 9);
					::WaitForSingleObject(browserHostProcess, 1000u);
				}
				::CloseHandle(browserHostProcess);
			}
		}
		void Stop()
		{
			// Owner teardown may block, but must never race a recovery worker or
			// abandon its process/thread/frame resources.
			retirement.Wait();
			lifecycle.store(Lifecycle::Stopping, std::memory_order_release);
			StopTransport();
			lifecycle.store(Lifecycle::Stopped, std::memory_order_release);
		}
		void BeginRestart()
		{
			if (retirement.Pending()) return;
			std::scoped_lock stateLock(stateMutex);
			lifecycle.store(Lifecycle::Stopping, std::memory_order_release);
			outbound.Close();
			focusRequested = false;
			// Preserve desired visibility for replay; no old frame has this epoch.
			BeginPresentation();
			try {
				retirement.Start([this] { StopTransport(); });
			} catch (const std::exception& error) {
				lifecycle.store(Lifecycle::Failed, std::memory_order_release);
				REX::ERROR("BrowserHostClient: could not schedule browser retirement ({})", error.what());
				Push(Notify{ .kind = Notify::Kind::Dead });
			}
		}
		void FinishRestartIfReady()
		{
			if (!retirement.Pending()) return;
			// Serialize replay routing with SendMessageToWeb. Ready polling never
			// joins the still-running transport or waits for a helper process.
			std::scoped_lock stateLock(stateMutex);
			auto completed = retirement.TakeReady();
			if (!completed) return;
			// Successful preparation survives browser recovery; failed preparation can be retried.
			env.ResetFailedViewFilesPreparation();

			const auto discardedOut = outbound.Size();
			outbound.Reset();

			notifications.Clear();
			if (discardedOut) {
				REX::WARN("BrowserHostClient: discarded {} transient message(s) from "
						  "the dead document; runtime state will be replayed to its replacement",
					discardedOut);
			}
			if (completed->error || completed->overflow || !outbound.Prepend(std::move(completed->replay))) {
				lifecycle.store(Lifecycle::Failed, std::memory_order_release);
				outbound.Close();
				REX::ERROR("BrowserHostClient: retirement failed or its bounded replay queue overflowed");
				Push(Notify{ .kind = Notify::Kind::Dead });
				return;
			}
			lifecycle.store(Lifecycle::Stopped, std::memory_order_release);
		}
	};

	BrowserHostClient::BrowserHostClient() :
		m_impl(std::make_unique<Impl>())
	{}

	BrowserHostClient::~BrowserHostClient()
	{
		Shutdown();
	}

	void BrowserHostClient::Shutdown()
	{
		if (m_impl) {
			m_impl->Stop();
			m_impl->env.Shutdown();
		}
	}

	bool BrowserHostClient::Initialize(const BrowserHostConfig& a_config)
	{
		m_impl->config = a_config;
		m_impl->width = (std::max)(1u, a_config.width);
		m_impl->height = (std::max)(1u, a_config.height);
		m_impl->viewportWidth = m_impl->width;
		m_impl->viewportHeight = m_impl->height;
		return m_impl->env.Initialize(a_config.dataDir, a_config.instanceName, a_config.devMode);
	}

	void BrowserHostClient::PrepareViewFiles()
	{
		m_impl->env.PrepareViewFiles();
	}

	void BrowserHostClient::RestartAfterFailure()
	{
		m_impl->BeginRestart();
	}
	bool BrowserHostClient::RestartPending() const { return m_impl->retirement.Pending(); }

	void BrowserHostClient::CreateOrNavigateView(const ViewManifest& a_manifest)
	{
		const auto logicalHeight = a_manifest.prisma ? 0u : (std::max)(1u, a_manifest.height);
		std::scoped_lock lock(m_impl->stateMutex);
		auto* view = m_impl->FindView(a_manifest.id);
		if (!view) {
			view = &m_impl->views.emplace_back();
			view->id = a_manifest.id;
			m_impl->hasViews.store(true, std::memory_order_release);
		}
		m_impl->notifications.DiscardView(a_manifest.id);
		view->entry = a_manifest.entry;
		view->legacy = a_manifest.legacy;
		view->prisma = a_manifest.prisma;
		view->logicalHeight = logicalHeight;
		// Use the first view for input until Runtime selects a target.
		if (m_impl->inputTargetId.empty()) {
			m_impl->inputTargetId = a_manifest.id;
		}
		// Re-registering an instantiated view navigates it for dev or crash recovery.
		m_impl->Send(ToJson(msg::Navigate{ .id = a_manifest.id, .entry = a_manifest.entry,
			.logicalHeight = logicalHeight, .legacy = a_manifest.legacy, .prisma = a_manifest.prisma }));
	}

	DevViewFiles::RefreshResult BrowserHostClient::RefreshModFiles(std::string_view a_mod, bool a_initial)
	{
		return m_impl ? m_impl->env.RefreshModFiles(a_mod, a_initial) : DevViewFiles::RefreshResult::Failed;
	}

	void BrowserHostClient::SetInputTargetView(std::string_view a_id)
	{
		std::scoped_lock lock(m_impl->stateMutex);
		if (!m_impl->FindView(a_id)) {
			REX::WARN("BrowserHostClient: SetInputTargetView('{}') ignored — view not instantiated",
				a_id);
			return;
		}
		if (m_impl->inputTargetId == a_id) return;
		m_impl->inputTargetId = a_id;
		m_impl->Send(ToJson(msg::SetInputTarget{ .view = std::string(a_id) }));
	}

	void BrowserHostClient::Resize(std::uint32_t a_width, std::uint32_t a_height)
	{
		if (!a_width || !a_height) return;
		std::scoped_lock lock(m_impl->stateMutex);
		if (m_impl->width == a_width && m_impl->height == a_height) return;
		m_impl->width = a_width;
		m_impl->height = a_height;
		m_impl->Send(ToJson(msg::Resize{ .width = a_width, .height = a_height }));
	}

	void BrowserHostClient::SetViewport(
		const std::uint32_t a_width, const std::uint32_t a_height)
	{
		if (!a_width || !a_height) return;
		std::scoped_lock lock(m_impl->stateMutex);
		if (m_impl->viewportWidth == a_width && m_impl->viewportHeight == a_height) return;
		m_impl->viewportWidth = a_width;
		m_impl->viewportHeight = a_height;
		m_impl->BeginPresentation();
		m_impl->SendViewport();
	}

	void BrowserHostClient::SetPointerInputEnabled(const bool a_enabled)
	{
		std::scoped_lock lock(m_impl->stateMutex);
		if (m_impl->pointerInputEnabled == a_enabled) return;
		m_impl->pointerInputEnabled = a_enabled;
		m_impl->Send(ToJson(msg::PointerInput{ .enabled = a_enabled }));
	}

	void BrowserHostClient::ResetPresentation()
	{
		std::scoped_lock lock(m_impl->stateMutex);
		m_impl->BeginPresentation();
		m_impl->SendViewport();
	}

	void BrowserHostClient::SyncSession()
	{
		// The bootstrap takes the same lock and reads the applied generation.
		std::scoped_lock lock(m_impl->stateMutex);
		const auto current = GameSession::Applied();
		if (!m_impl->IsRunning() || m_impl->hostSession == current) return;
		m_impl->Send(ToJson(msg::SetSession{ .session = current }));
		m_impl->hostSession = current;
	}

	void BrowserHostClient::DrainNotifications()
	{
		m_impl->DrainNotifications();
	}

	void BrowserHostClient::Update()
	{
		m_impl->FinishRestartIfReady();
		if (m_impl->lifecycle.load(std::memory_order_acquire) ==
			Impl::Lifecycle::Stopped && m_impl->hasViews.load(std::memory_order_acquire)) {
			bool wantsView = false;
			{
				std::scoped_lock lock(m_impl->stateMutex);
				wantsView = !m_impl->views.empty();
			}
			if (wantsView) {
				const auto language = m_impl->config.resolveLanguage ?
					m_impl->config.resolveLanguage() : std::optional<std::string>{ std::string{} };
				if (language) {
					m_impl->language = *language;
					m_impl->Start();
				}
			}
		}
		// Tick thread, even while hidden. Release unused frames now; wait for GPU reads on recorded frames.
		if (m_impl->IsRunning()) {
			if (m_impl->frames->TakeRingFailure()) {
				// Release capture and pause via bounded recovery. Avoid repeating
				// a failed GPU import on the replacement host.
				m_impl->retryWithSharedMemory = true;
				m_impl->SignalDead("failed to adopt the browser frame ring");
				return;
			}
			if (m_impl->frames->TakeSharedMemoryRequest()) {
				m_impl->Send(ToJson(msg::UseSharedMemory{}));
			}
			const auto released = m_impl->frames->TakeReleases();
			for (std::uint32_t slot = 0; slot < released.size(); ++slot) {
				if (released[slot])
					m_impl->EnqueueWire(msg::Encode(msg::FrameAck{ .slot = slot, .serial = released[slot] }), {}, false);
			}
		}

	}

	std::shared_ptr<SharedFrameConsumer> BrowserHostClient::Frames() const
	{
		return m_impl->frames;
	}

	void BrowserHostClient::SendMessageToWeb(
		std::string_view a_viewId, std::string_view a_json)
	{
		auto wire = msg::EncodePostWeb(a_viewId, a_json);
		std::scoped_lock lock(m_impl->stateMutex);
		if (!m_impl->FindView(a_viewId)) return;
		m_impl->EnqueueWire(std::move(wire), {}, true);
	}

	void BrowserHostClient::SetWebMessageHandler(WebMessageHandler a_handler)
	{
		m_impl->onWebMessage = std::move(a_handler);
	}
	void BrowserHostClient::SetLoadHandler(LoadHandler a_handler)
	{
		m_impl->onLoad = std::move(a_handler);
	}
	void BrowserHostClient::SetFailureHandler(FailureHandler a_handler)
	{
		m_impl->onFailure = std::move(a_handler);
	}
	void BrowserHostClient::SetCursorChangeHandler(CursorChangeHandler a_handler)
	{
		m_impl->onCursorChange = std::move(a_handler);
	}
	void BrowserHostClient::SetInputFocus(bool a_focused)
	{
		std::scoped_lock lock(m_impl->stateMutex);
		m_impl->focusRequested = a_focused;
		m_impl->Send(ToJson(msg::Focus{ .focused = a_focused }));
	}

	void BrowserHostClient::SetBackHandler(BackHandler a_handler)
	{
		m_impl->onBack = std::move(a_handler);
	}

	void BrowserHostClient::RequestBack(std::string_view a_viewId)
	{
		std::scoped_lock lock(m_impl->stateMutex);
		m_impl->Send(ToJson(msg::Back{ .view = std::string(a_viewId),
			.presentationEpoch = m_impl->presentationEpoch, .session = m_impl->hostSession }));
	}

	bool BrowserHostClient::IsCurrentInputPresentation(std::string_view a_viewId, std::uint64_t a_epoch) const
	{
		std::scoped_lock lock(m_impl->stateMutex);
		return m_impl->presentationEpoch == a_epoch && m_impl->inputTargetId == a_viewId &&
			!m_impl->allHidden && m_impl->focusRequested && m_impl->windowActive;
	}

	void BrowserHostClient::InjectKeyEvent(std::uint32_t a_vkCode, bool a_down)
	{
		m_impl->Send(ToJson(BrowserNavigationKeyEvent(a_vkCode, a_down)));
	}

	void BrowserHostClient::InjectKeyboard(const msg::Keyboard& a_key)
	{
		m_impl->Send(ToJson(a_key));
	}
	void BrowserHostClient::InjectText(const msg::TextInput& a_text)
	{
		m_impl->Send(ToJson(a_text));
	}
	void BrowserHostClient::SetWindowActive(bool a_active)
	{
		if (m_impl->windowActiveAtomic.load(std::memory_order_acquire) == a_active) return;
		std::scoped_lock lock(m_impl->stateMutex);
		if (m_impl->windowActive == a_active) return;
		m_impl->windowActive = a_active;
		m_impl->windowActiveAtomic.store(a_active, std::memory_order_release);
		m_impl->Send(ToJson(msg::WindowActive{ .active = a_active }));
		REX::INFO("BrowserHostClient: game window active -> {}", a_active);
	}
	void BrowserHostClient::GameWindowChanged()
	{
		// The connection snapshot reads this handle under stateMutex too.
		std::scoped_lock lock(m_impl->stateMutex);
		m_impl->Send(ToJson(msg::GameWindow{
			.hwnd = reinterpret_cast<std::uint64_t>(OverlayInputHook::GameWindow()) }));
	}

	namespace
	{
		// Shift/Ctrl held while a mouse event is sampled, as Win32 MK_* flags.
		std::uint32_t HeldMouseModifiers()
		{
			return (::GetAsyncKeyState(VK_SHIFT) & 0x8000 ? MK_SHIFT : 0u) |
				(::GetAsyncKeyState(VK_CONTROL) & 0x8000 ? MK_CONTROL : 0u);
		}
	}

	void BrowserHostClient::InjectMouseMove(int a_x, int a_y)
	{
		m_impl->SendMouse(msg::Mouse{ .kind = "move", .x = a_x, .y = a_y, .modifiers = HeldMouseModifiers() });
	}
	void BrowserHostClient::InjectMouseButton(
		int a_x, int a_y, int a_button, bool a_down)
	{
		m_impl->SendMouse(msg::Mouse{ .kind = "button", .x = a_x, .y = a_y,
			.button = a_button, .down = a_down, .modifiers = HeldMouseModifiers() });
	}
	void BrowserHostClient::InjectMouseWheel(int a_x, int a_y, int a_wheelDelta)
	{
		m_impl->SendMouse(msg::Mouse{ .kind = "wheel", .x = a_x, .y = a_y,
			.wheel = a_wheelDelta });
	}

	void BrowserHostClient::InjectPhysicalMouseWheel(
		int a_x, int a_y, int a_wheelDelta)
	{
		m_impl->SendMouse(msg::Mouse{ .kind = "wheel", .x = a_x, .y = a_y,
			.wheel = a_wheelDelta, .modifiers = HeldMouseModifiers() });
	}

	void BrowserHostClient::OpenDevTools(std::string_view a_viewId)
	{
		m_impl->Send(ToJson(msg::OpenDevTools{ .view = std::string(a_viewId) }));
	}

	void BrowserHostClient::SetConsoleHandler(
		std::string_view a_viewId, ConsoleHandler a_handler)
	{
		if (a_handler) {
			m_impl->consoleHandlers[std::string(a_viewId)] = std::move(a_handler);
		} else {
			m_impl->consoleHandlers.erase(std::string(a_viewId));
		}
	}

	void BrowserHostClient::SetViewHidden(std::string_view a_viewId, bool a_hidden, bool a_settleColdOpen)
	{
		std::scoped_lock lock(m_impl->stateMutex);
		auto* view = m_impl->FindView(a_viewId);
		if (!view) return;
		const bool beginOpening = !a_hidden && a_settleColdOpen && !view->settleColdOpen;
		view->settleColdOpen = !a_hidden && a_settleColdOpen;
		if (view->hidden == a_hidden && !beginOpening) return;
		view->hidden = a_hidden;
		m_impl->RecomputeAllHidden();
		if (!a_hidden) {
			// Every show is a new presentation, even when another view kept the overlay visible.
			m_impl->BeginPresentation();
		} else if (m_impl->allHidden) {
			m_impl->frames->SetPresentation(m_impl->presentationEpoch, false);
		}
		m_impl->Send(ToJson(msg::SetHidden{ .view = std::string(a_viewId),
			.hidden = a_hidden, .presentationEpoch = m_impl->presentationEpoch, .settleColdOpen = view->settleColdOpen }));
	}

	void BrowserHostClient::SetViewOrder(std::string_view a_viewId, int a_order)
	{
		std::scoped_lock lock(m_impl->stateMutex);
		auto* view = m_impl->FindView(a_viewId);
		if (!view || view->order == a_order) return;
		view->order = a_order;
		m_impl->Send(ToJson(msg::SetOrder{ .view = std::string(a_viewId), .order = a_order }));
	}

	void BrowserHostClient::DestroyView(std::string_view a_viewId)
	{
		{
			std::scoped_lock lock(m_impl->stateMutex);
			const auto* view = m_impl->FindView(a_viewId);
			if (!view) return;
			m_impl->notifications.DiscardView(a_viewId);
			std::erase_if(m_impl->views,
				[&](const Impl::ViewRec& a_rec) { return a_rec.id == a_viewId; });
			m_impl->hasViews.store(!m_impl->views.empty(), std::memory_order_release);
			if (m_impl->inputTargetId == a_viewId) {
				m_impl->inputTargetId = m_impl->views.empty() ? std::string{} : m_impl->views.front().id;
			}
			m_impl->RecomputeAllHidden();
			if (m_impl->allHidden) {
				m_impl->frames->SetPresentation(m_impl->presentationEpoch, false);
			}
			m_impl->Send(ToJson(msg::DestroyView{ .view = std::string(a_viewId) }));
		}
		// Game-thread map; no lock.
		m_impl->consoleHandlers.erase(std::string(a_viewId));
	}
}
