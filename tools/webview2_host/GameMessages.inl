			void HandleInit(const json& a_raw)
			{
				if (initialized) return;
				initialized = true;
				const auto a_msg = msg::FromJson<msg::Init>(a_raw);
				gameSession = a_msg.session;
				gameTopLevel = reinterpret_cast<HWND>(
					static_cast<std::uintptr_t>(a_msg.topLevelHwnd));
				viewsRoot = std::filesystem::path(ToWide(a_msg.viewsPath));
				legacyViewsRoot = std::filesystem::path(ToWide(a_msg.legacyViewsPath));
				width = (std::max)(1u, a_msg.width);
				height = (std::max)(1u, a_msg.height);
				viewportWidth = width;
				viewportHeight = height;
				userData = std::filesystem::path(ToWide(a_msg.userDataDir));
				devMode = a_msg.devMode;
				language = a_msg.language;
				log.InfoFwd("input mode: forwarded CDP; native focus remains in Starfield");
				if (!userData.is_absolute()) {
					FailHost("init", E_INVALIDARG, "init without userDataDir");
					return;
				}
				const LUID gameAdapter{ .LowPart = a_msg.adapterLuidLow, .HighPart = static_cast<LONG>(a_msg.adapterLuidHigh) };
				const auto frameTransport = a_msg.preferSharedMemory
					? osfui::browser::TextureRing::Transport::SharedMemory
					: osfui::browser::TextureRing::Transport::SharedGpu;
				if (!InitializeGraphics(gameAdapter, frameTransport)) {
					RequestQuit("graphics-init-failed");
					return;
				}
				rootVisual.Size({ static_cast<float>(width), static_cast<float>(height) });
				log.Info(std::format("init: views='{}' {}x{} language='{}' topLevel=0x{:X}", ToUtf8(viewsRoot.native()), width, height, language, reinterpret_cast<std::uintptr_t>(gameTopLevel)));
				BeginEnvironment();
			}

			void HandleSession(const json& a_raw)
			{
				gameSession = msg::FromJson<msg::SetSession>(a_raw).session;
				for (const auto& view : views) {
					auto marker = view->queuedPostWeb.BeginSession(gameSession);
					if (!view->queuedPostWeb.AwaitingCommit()) PostToPage(*view, std::move(marker));
				}
			}

			void HandleGameWindow(const json& a_raw)
			{
				gameTopLevel = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(msg::FromJson<msg::GameWindow>(a_raw).hwnd));
				log.Info(std::format("game window -> 0x{:X}", reinterpret_cast<std::uintptr_t>(gameTopLevel)));
			}

			void HandleNavigate(const json& a_raw)
			{
				const auto a_msg = msg::FromJson<msg::Navigate>(a_raw);
				if (!OSFUI::Ids::IsValidQualifiedViewId(a_msg.id)) {
					log.Warn(std::format("navigate with invalid qualified id '{}' ignored", a_msg.id));
					return;
				}
				auto* view = FindView(a_msg.id);
				if (view && (view->legacy != a_msg.legacy || view->prisma != a_msg.prisma)) {
					FailHost("navigation-policy", E_ACCESSDENIED, "changed view trust role", a_msg.id);
					return;
				}
				std::string entry = a_msg.entry;
				std::ranges::replace(entry, '\\', '/');
				while (!entry.empty() && entry.front() == '/') entry.erase(entry.begin());

				std::wstring uri;
				bool allowed = false;
				if (a_msg.prisma) {
					uri = L"https://" + std::wstring(kViewHost) + L"/" + ToWide(entry);
					allowed = IsHttpsUriForHost(uri, kViewHost);
				} else {
					const auto mod = ToWide(OSFUI::Ids::ModOf(a_msg.id));
					const auto name = ToWide(a_msg.id.substr(a_msg.id.find('/') + 1));
					uri = L"https://" + std::wstring(kViewHost) + L"/" + mod + L"/" + name + L"/" + ToWide(entry);
					allowed = IsAllowedContentDocument(uri, mod, name);
				}
				if (!allowed) {
					Send(msg::ToJson(msg::LoadEvent{ .view = a_msg.id, .failed = true,
						.description = "Navigation blocked by content policy", .code = E_ACCESSDENIED }));
					return;
				}
				if (!view) view = &CreateView(a_msg.id, a_msg.legacy, a_msg.prisma);
				view->logicalHeight = a_msg.prisma ? a_msg.logicalHeight : (std::max)(1u, a_msg.logicalHeight);
				view->queuedPostWeb.BeginNavigation();
				view->pendingNavigate = uri;
				WakeView(*view, "navigate");
				if (!view->webView) RequestController(*view);
			}

			void HandleResize(const json& a_raw)
			{
				const auto a_msg = msg::FromJson<msg::Resize>(a_raw);
				ApplyResize(a_msg.width, a_msg.height);
			}

			void HandleViewport(const json& a_raw)
			{
				const auto a_msg = msg::FromJson<msg::Viewport>(a_raw);
				ApplyViewport(a_msg.width, a_msg.height, a_msg.presentationEpoch);
			}

			void HandlePointerInput(const json& a_raw)
			{
				const bool enabled = msg::FromJson<msg::PointerInput>(a_raw).enabled;
				if (pointerInputEnabled == enabled) return;
				if (!enabled) {
					RecoverAllPressedMouseButtons("geometry transition");
				}
				pointerInputEnabled = enabled;
			}

			void HandleSetHidden(const json& a_raw)
			{
				auto* view = ResolveView(a_raw);
				if (!view) return;
				const auto a_msg = msg::FromJson<msg::SetHidden>(a_raw);
				if (a_msg.hidden) {
					HideView(*view);
				} else {
					view->pendingPresentationEpoch = a_msg.presentationEpoch;
					if (a_msg.settleColdOpen) {
						captureOpening = { .view = view->id, .epoch = a_msg.presentationEpoch };
						pendingCaptureEpoch.reset();
					}
					ShowView(*view);
				}
			}

			void HandleSetOrder(const json& a_msg)
			{
				if (auto* view = ResolveView(a_msg)) {
					view->order = msg::FromJson<msg::SetOrder>(a_msg).order;
					ReorderVisuals();
				}
			}

			void HandleSetInputTarget(const json& a_msg)
			{
				auto* view = ResolveView(a_msg);
				if (!view) return;
				if (inputTarget && inputTarget != view) {
					RecoverPressedMouseButtons(*inputTarget, "input target change");
				}
				inputTarget = view;
				ReconcileCdpFocus();
				log.Info(std::format("input-target view -> '{}'", view->id));
			}

			void HandleFocus(const json& a_msg)
			{
				const bool focused = msg::FromJson<msg::Focus>(a_msg).focused;
				if (!focused) RecoverAllPressedMouseButtons("focus revoke");
				focusGranted = focused;
				ReconcileCdpFocus();
				log.Info(std::format("focus -> {}", focused));
			}

			void HandleMouse(const json& a_msg) { SendMouse(a_msg); }

			void HandleUseSharedMemory(const json&)
			{
				if (const auto error = ring.SwitchToSharedMemory()) {
					if (!error->sendFailed) FailHost("capture-ring", error->code, error->operation);
					return;
				}
				RetryPendingCapture();
			}

			void HandleFrameAck(const json& a_msg)
			{
				const auto ack = msg::FromJson<msg::FrameAck>(a_msg);
				if (!ring.Acknowledge(ack.slot, ack.serial)) {
					log.Warn(std::format("ignoring frame acknowledgement for invalid slot {}", ack.slot));
					return;
				}
				RetryPendingCapture();
			}

			void HandlePostWeb(const json& a_msg)
			{
				if (auto* view = ResolveView(a_msg)) {
#ifdef OSFUI_PROFILE_TRACE
					if (bridgeTrace && view->id == "bench/main" && a_msg.contains("json") && a_msg["json"].is_string())
						bridgeTrace->Page(BridgeTrace::Dispatch, a_msg["json"].get_ref<const std::string&>(), BridgeTrace::Tick());
#endif
					PostToPage(*view, msg::FromJson<msg::PostWeb>(a_msg).json);
				}
			}

			void PostToPage(View& view, std::string text)
			{
				if (view.queuedPostWeb.Push(std::move(text)) == PendingMessages::PushResult::FirstDrop)
					log.Warn(std::format("view '{}': pending web messages exceeded the {}-message/{}-byte cap; dropping oldest",
						view.id, PendingMessages::maxCount, PendingMessages::maxBytes));
				WakeView(view, "post-web");
				if (view.hidden && view.suspension.Active()) ScheduleViewSuspend(view);
			}

			void HandleOpenDevTools(const json& a_msg)
			{
				auto* view = ResolveView(a_msg);
				if (!devMode && !(view && view->prisma)) {
					log.Warn("openDevTools ignored outside devMode");
					return;
				}
				if (view) {
					view->pendingDevTools = true;
					WakeView(*view, "devtools");
				}
			}

			void HandleDestroyView(const json& a_msg)
			{
				auto* view = ResolveView(a_msg);
				if (!view) return;
				log.Info(std::format("destroying view '{}'", view->id));
				egressWarned.erase(view->id);
				const bool wasInputTarget = view == inputTarget;
				if (wasInputTarget) inputTarget = nullptr;
				// Unlink before STA COM teardown so pending OnController callbacks miss
				// FindViewGeneration and close the orphaned controller instead of re-attaching it.
				std::unique_ptr<View> dying;
				for (auto it = views.begin(); it != views.end(); ++it) {
					if (it->get() == view) {
						dying = std::move(*it);
						views.erase(it);
						break;
					}
				}
				if (dying) {
					DestroyOneView(*dying);
				}
				RefreshCaptureVisibility();
				if (wasInputTarget) inputTarget = views.empty() ? nullptr : views.front().get();
				ReconcileCdpFocus();
			}

			void HandleGameMessage(const json& a_msg)
			{
				using Handler = void (App::*)(const json&);
				static constexpr std::pair<std::string_view, Handler> handlers[]{
					{ msg::Init::kType, &App::HandleInit },
					{ msg::SetSession::kType, &App::HandleSession },
					{ msg::Navigate::kType, &App::HandleNavigate },
					{ msg::Resize::kType, &App::HandleResize },
					{ msg::Viewport::kType, &App::HandleViewport },
					{ msg::PointerInput::kType, &App::HandlePointerInput },
					{ msg::SetHidden::kType, &App::HandleSetHidden },
					{ msg::SetOrder::kType, &App::HandleSetOrder },
					{ msg::SetInputTarget::kType, &App::HandleSetInputTarget },
					{ msg::Focus::kType, &App::HandleFocus },
					{ msg::Mouse::kType, &App::HandleMouse },
					{ msg::Keyboard::kType, &App::HandleKeyboard },
					{ msg::Back::kType, &App::HandleBack },
					{ msg::TextInput::kType, &App::HandleTextInput },
					{ msg::WindowActive::kType, &App::HandleWindowActive },
					{ msg::GameWindow::kType, &App::HandleGameWindow },
					{ msg::UseSharedMemory::kType, &App::HandleUseSharedMemory },
					{ msg::FrameAck::kType, &App::HandleFrameAck },
					{ msg::PostWeb::kType, &App::HandlePostWeb },
					{ msg::OpenDevTools::kType, &App::HandleOpenDevTools },
					{ msg::DestroyView::kType, &App::HandleDestroyView },
				};
				const auto type = Json::Get(a_msg, "type", "");
				for (const auto& [name, handler] : handlers) {
					if (type == name) {
						(this->*handler)(a_msg);
						return;
					}
				}
				log.Warn("unknown message type '" + type + "' ignored");
			}
