			void ReorderVisuals()
			{
				if (!rootVisual) return;
				auto children = rootVisual.Children();
				children.RemoveAll();
				std::vector<View*> sorted;
				for (auto& view : views) {
					if (view->visual) sorted.push_back(view.get());
				}
				std::stable_sort(sorted.begin(), sorted.end(),
					[](const View* a_a, const View* a_b) { return a_a->order < a_b->order; });
				for (auto* view : sorted) {
					children.InsertAtTop(view->visual);
				}
			}

			std::string NewRevealToken()
			{
				GUID guid{};
				wchar_t guidText[40]{};
				if (SUCCEEDED(::CoCreateGuid(&guid)) &&
					::StringFromGUID2(guid, guidText, static_cast<int>(std::size(guidText))) > 0) {
					return std::string(kRevealSentinelPrefix) + ToUtf8(guidText);
				}
				static std::atomic<std::uint64_t> fallback{ 0 };
				return std::format("{}{}-{}",
					kRevealSentinelPrefix,
					::GetCurrentProcessId(),
					fallback.fetch_add(1, std::memory_order_relaxed) + 1);
			}

			bool AnyRevealPending() const
			{
				for (const auto& view : views) {
					if (view->revealPending) return true;
				}
				return false;
			}

			void CancelReveal(View& a_view)
			{
				if (!a_view.revealPending) return;
				a_view.revealPending = false;
				a_view.revealToken.clear();
			}

			void SetViewMemoryLevel(View& a_view, COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL a_level)
			{
				if (!a_view.webView || a_view.memoryLevel == a_level) return;
				ComPtr<ICoreWebView2_19> webView19;
				if (SUCCEEDED(a_view.webView.As(&webView19)) && webView19 &&
					SUCCEEDED(webView19->put_MemoryUsageTargetLevel(a_level))) {
					a_view.memoryLevel = a_level;
				}
			}

			void ScheduleViewSuspend(View& a_view)
			{
				if (!a_view.hidden || !a_view.webView || !a_view.securityReady || !a_view.domSeen ||
					a_view.pendingNavigate || !a_view.queuedPostWeb.Empty() ||
					a_view.suspendState != View::SuspendState::Active) {
					return;
				}
				a_view.suspendAt = ::GetTickCount64() + kHiddenSuspendDelayMs;
			}

			void WakeView(View& a_view, std::string_view a_reason)
			{
				a_view.suspendAt = 0;
				++a_view.suspendToken;
				if (a_view.suspendState == View::SuspendState::Suspending) {
					a_view.resumeAfterSuspend = true;
					return;
				}
				if (a_view.suspendState != View::SuspendState::Suspended) return;
				ComPtr<ICoreWebView2_3> webView3;
				if (a_view.webView && SUCCEEDED(a_view.webView.As(&webView3)) && webView3) {
					const auto hr = webView3->Resume();
					if (FAILED(hr)) {
						log.Warn(std::format("view '{}': Resume failed (0x{:08X})", a_view.id, static_cast<unsigned>(hr)));
					}
				}
				a_view.suspendState = View::SuspendState::Active;
				a_view.resumeAfterSuspend = false;
				log.Info(std::format("view '{}': resumed ({})", a_view.id, a_reason));
			}

			void TrySuspendView(View& a_view)
			{
				a_view.suspendAt = 0;
				if (!a_view.hidden || !a_view.webView || !a_view.securityReady || !a_view.domSeen ||
					a_view.pendingNavigate || !a_view.queuedPostWeb.Empty() ||
					a_view.suspendState != View::SuspendState::Active) {
					return;
				}
				ComPtr<ICoreWebView2_3> webView3;
				if (FAILED(a_view.webView.As(&webView3)) || !webView3) return;
				a_view.suspendState = View::SuspendState::Suspending;
				a_view.resumeAfterSuspend = false;
				const auto token = ++a_view.suspendToken;
				const auto id = a_view.id;
				const auto generation = a_view.generation;
				const auto hr = webView3->TrySuspend(
					Callback<ICoreWebView2TrySuspendCompletedHandler>(
						[this, id, generation, token](HRESULT a_hr, BOOL a_isSuccessful) -> HRESULT {
							return GuardComCallback("try-suspend", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view || view->suspendState != View::SuspendState::Suspending) return S_OK;
								if (view->resumeAfterSuspend || view->suspendToken != token || !view->hidden) {
									if (SUCCEEDED(a_hr) && a_isSuccessful && view->webView) {
										ComPtr<ICoreWebView2_3> wv3;
										if (SUCCEEDED(view->webView.As(&wv3)) && wv3) {
											(void)wv3->Resume();
										}
									}
									view->suspendState = View::SuspendState::Active;
									view->resumeAfterSuspend = false;
									DrainQueuedViewWork(*view);
									if (!view->hidden) {
										if (view->controller) view->controller->put_IsVisible(TRUE);
										ReconcileCdpFocus();
										RevealDocumentWhenReady(*view);
									} else {
										ScheduleViewSuspend(*view);
									}
									return S_OK;
								}
								if (SUCCEEDED(a_hr) && a_isSuccessful) {
									view->suspendState = View::SuspendState::Suspended;
									log.Info(std::format("view '{}': suspended while hidden", view->id));
									if (!captureVisibility.requested) TrimGraphicsMemory();
								} else {
									view->suspendState = View::SuspendState::Active;
									log.Info(std::format("view '{}': TrySuspend declined (hr=0x{:08X}, ok={})",
										view->id, static_cast<unsigned>(a_hr), a_isSuccessful == TRUE));
								}
								return S_OK;
							});
						}).Get());
				if (FAILED(hr)) {
					a_view.suspendState = View::SuspendState::Active;
					a_view.resumeAfterSuspend = false;
				}
			}

			void TickIdleMemoryPolicies()
			{
				const auto tick = ::GetTickCount64();
				if (idleCaptureStopAt && tick >= idleCaptureStopAt && !captureVisibility.requested && captureStarted) {
					StopCapture(true);
					log.Info("WGC capture paused while all views are hidden");
				}
				for (auto& view : views) {
					if (view->suspendAt && tick >= view->suspendAt) {
						TrySuspendView(*view);
					}
				}
			}

			void RefreshCaptureVisibility()
			{
				CaptureVisibility next;
				for (const auto& view : views) {
					if (!view->hidden) next.AddVisibleView(view->visual && view->visual.IsVisible());
				}
				const auto previous = std::exchange(captureVisibility, next);
				if (previous.presentedViews != next.presentedViews || previous.complete != next.complete) {
					pendingCaptureEpoch.reset();
					publicationCadence.ResetForVisibility(next.presentedViews > 1);
				}
				if (next.requested) {
					idleCaptureStopAt = 0;
					if (!captureStarted && environment) {
						if (StartCapture()) captureStarted = true;
					}
				} else if (previous.requested) {
					pendingCapture.Reset();
					pendingCaptureEpoch.reset();
					idleCaptureStopAt = captureStarted ? (::GetTickCount64() + kIdleCaptureStopMs) : 0;
				}
				if (previous.requested != next.requested) ApplyCaptureCadence();
			}

			void HideView(View& a_view)
			{
				if (captureOpening.view == a_view.id) {
					captureOpening = {};
					pendingCaptureEpoch.reset();
				}
				if (a_view.hidden && !a_view.revealPending) return;
				RecoverPressedMouseButtons(a_view, "view hide");
				a_view.cdp.SetFocus(false);
				a_view.hidden = true;
				RefreshCaptureVisibility();
				a_view.pendingPresentationEpoch = 0;
				CancelReveal(a_view);
				if (a_view.visual) a_view.visual.IsVisible(false);
				if (a_view.controller) a_view.controller->put_IsVisible(FALSE);
				SetViewMemoryLevel(a_view, COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW);
				ScheduleViewSuspend(a_view);
				log.Info(std::format("view '{}': hide", a_view.id));
			}

			void ShowView(View& a_view)
			{
				if (!a_view.hidden) {
					log.Info(std::format("view '{}': show - already visible (visual={})",
						a_view.id, a_view.visual && a_view.visual.IsVisible()));
					if (!a_view.visual || !a_view.visual.IsVisible()) return; // promoted on reveal
					if (captureOpening.view == a_view.id) {
						PromoteChangedPresentation(a_view); // require a fresh capture even when already shown
					} else {
						RepublishUnchangedPresentation(a_view);
					}
					if (focusGranted && inputTarget == &a_view && a_view.controller) {
						ReconcileCdpFocus();
					}
					return;
				}
				WakeView(a_view, "show");
				SetViewMemoryLevel(a_view, COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
				a_view.hidden = false;
				RefreshCaptureVisibility();
				if (quit.load()) return;
				if (a_view.suspendState == View::SuspendState::Active) {
					if (a_view.controller) a_view.controller->put_IsVisible(TRUE);
					ReconcileCdpFocus();
					DrainQueuedViewWork(a_view);
					RevealDocumentWhenReady(a_view);
				}
			}

			void RevealDocumentWhenReady(View& a_view)
			{
				if (a_view.hidden || a_view.suspendState != View::SuspendState::Active || !a_view.domSeen || !a_view.webView || !a_view.visual ||
					a_view.visual.IsVisible() || a_view.revealPending) return;
				a_view.revealPending = true;
				a_view.revealToken = NewRevealToken();
				a_view.revealDeadline = ::GetTickCount64() + kRevealTimeoutMs;
				log.Info(std::format("view '{}': show - reveal pending ({} ms timeout)",
					a_view.id, kRevealTimeoutMs));
				const auto revealScript = std::format(
					L"requestAnimationFrame(function(){{requestAnimationFrame(function(){{"
					L"chrome.webview.postMessage('{}');}});}});",
					ToWide(a_view.revealToken));
				a_view.webView->ExecuteScript(revealScript.c_str(),
					Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
						[](HRESULT, LPCWSTR) -> HRESULT { return S_OK; }).Get());
			}

			void CompleteReveal(View& a_view, bool a_timedOut)
			{
				if (!a_view.revealPending) return;
				CancelReveal(a_view);
				if (a_timedOut) {
					log.Info(std::format(
						"view '{}': reveal sentinel timed out - showing anyway", a_view.id));
				} else {
					log.Info(std::format("view '{}': reveal sentinel arrived - showing", a_view.id));
				}
				// A show before controller creation has no pixels until this first reveal.
				// Use the same compositor settling path as a cold launcher open.
				if (!ring.Serial() && captureOpening.view.empty()) {
					captureOpening = { .view = a_view.id, .epoch = (std::max)(presentationEpoch, a_view.pendingPresentationEpoch) };
				}
				if (a_view.visual && !a_view.hidden) a_view.visual.IsVisible(true);
				RefreshCaptureVisibility();
				PromoteChangedPresentation(a_view);
			}

			void TickReveals()
			{
				const auto tick = ::GetTickCount64();
				for (auto& view : views) {
					if (view->revealPending && tick >= view->revealDeadline) CompleteReveal(*view, true);
				}
				if (nextCdpCheck == CdpInputQueue::Clock::time_point::max()) return;
				const auto now = CdpInputQueue::Clock::now();
				if (now < nextCdpCheck) return;
				nextCdpCheck = CdpInputQueue::Clock::time_point::max();
				for (const auto& view : views) {
					if (const auto input = view->cdp.queue) {
						nextCdpCheck = (std::min)(nextCdpCheck, input->CheckTimeout(now));
					}
				}
			}

			void DestroyOneView(View& a_view)
			{
				CancelReveal(a_view);
				a_view.suspendAt = 0;
				a_view.resumeAfterSuspend = false;
				++a_view.suspendToken;
				a_view.suspendState = View::SuspendState::Active;
				a_view.documentNavigation = {};
				if (captureOpening.view == a_view.id) {
					captureOpening = {};
					pendingCaptureEpoch.reset();
				}
				a_view.cdp.Suspend();
				RecoverPressedMouseButtons(a_view, "view destruction");
				auto& tokens = a_view.tokens;
				if (a_view.consoleReceiver && tokens.consoleEvent) {
					a_view.consoleReceiver->remove_DevToolsProtocolEventReceived(*tokens.consoleEvent);
				}
				if (a_view.exceptionReceiver && tokens.exceptionEvent) {
					a_view.exceptionReceiver->remove_DevToolsProtocolEventReceived(*tokens.exceptionEvent);
				}
				if (a_view.webView) {
					if (tokens.navigationStarting) a_view.webView->remove_NavigationStarting(*tokens.navigationStarting);
					if (tokens.frameNavigationStarting) a_view.webView->remove_FrameNavigationStarting(*tokens.frameNavigationStarting);
					if (tokens.webResourceRequested) a_view.webView->remove_WebResourceRequested(*tokens.webResourceRequested);
					if (tokens.webMessageReceived) a_view.webView->remove_WebMessageReceived(*tokens.webMessageReceived);
					if (tokens.newWindowRequested) a_view.webView->remove_NewWindowRequested(*tokens.newWindowRequested);
					if (tokens.navigationCompleted) a_view.webView->remove_NavigationCompleted(*tokens.navigationCompleted);
					if (tokens.contentLoading) a_view.webView->remove_ContentLoading(*tokens.contentLoading);
					if (tokens.processFailed) a_view.webView->remove_ProcessFailed(*tokens.processFailed);
					if (tokens.domContentLoaded) {
						ComPtr<ICoreWebView2_2> webView2;
						if (SUCCEEDED(a_view.webView.As(&webView2)) && webView2) {
							webView2->remove_DOMContentLoaded(*tokens.domContentLoaded);
						}
					}
				}
				if (a_view.compositionController) {
					if (tokens.cursorChanged) a_view.compositionController->remove_CursorChanged(*tokens.cursorChanged);
					a_view.compositionController->put_RootVisualTarget(nullptr);
				}
				if (a_view.controller) {
					if (tokens.gotFocus) a_view.controller->remove_GotFocus(*tokens.gotFocus);
					a_view.controller->Close();
				}
				tokens = {};
				if (a_view.visual) {
					if (rootVisual) {
						try { rootVisual.Children().Remove(a_view.visual); }
						catch (const winrt::hresult_error&) {}
					}
					a_view.visual = nullptr;
				}
				a_view.consoleReceiver.Reset();
				a_view.exceptionReceiver.Reset();
				a_view.webView.Reset();
				a_view.compositionController.Reset();
				a_view.controller.Reset();
				if (a_view.window) {
					::DestroyWindow(a_view.window);
					a_view.window = nullptr;
				}
			}

			void DrainQueuedViewWork(View& a_view)
			{
				// The controller arrives before the async document script and FinishControllerSetup complete.
				if (!a_view.webView || !a_view.securityReady || a_view.suspendState != View::SuspendState::Active) return;
				if (a_view.pendingNavigate) {
					a_view.domSeen = false;
					a_view.documentNavigation.greeted = false;
					a_view.cdp.Suspend();
					a_view.currentUrl = *a_view.pendingNavigate;
					a_view.pendingNavigate.reset();
					const auto hr = a_view.webView->Navigate(a_view.currentUrl.c_str());
					if (FAILED(hr)) {
						Send(msg::ToJson(msg::LoadEvent{ .view = a_view.id,
							.failed = true,
							.url = ToUtf8(a_view.currentUrl),
							.description = "Navigate returned failure",
							.code = static_cast<std::int32_t>(hr) }));
					}
				}
				if (!a_view.domSeen && !(a_view.documentNavigation.loading && a_view.documentNavigation.greeted)) return;
				for (const auto& message : a_view.queuedPostWeb.Take()) {
					const auto wide = ToWide(message);
#ifdef OSFUI_PROFILE_TRACE
					const auto postTick = bridgeTrace ? BridgeTrace::Tick() : 0;
#endif
					a_view.webView->PostWebMessageAsString(wide.c_str());
#ifdef OSFUI_PROFILE_TRACE
					if (bridgeTrace && a_view.id == "bench/main") {
						const auto returned = BridgeTrace::Tick();
						bridgeTrace->Page(BridgeTrace::Post, message, postTick);
						bridgeTrace->Page(BridgeTrace::PostReturned, message, returned);
					}
#endif
				}
			}

			void ApplyScale(View& a_view)
			{
				if (!a_view.controller) return;
				ComPtr<ICoreWebView2Controller4> controller4;
				if (FAILED(a_view.controller.As(&controller4)) || !controller4) {
					log.Warn(std::format("view '{}': ICoreWebView2Controller4 unavailable - "
						"rasterization scale not applied (WebView2 Runtime too old)", a_view.id));
					return;
				}
				controller4->put_ShouldDetectMonitorScaleChanges(FALSE);
				controller4->put_BoundsMode(COREWEBVIEW2_BOUNDS_MODE_USE_RAW_PIXELS);
				if (a_view.logicalHeight == 0) {
					controller4->put_RasterizationScale(1.0);
					return;
				}
				const auto logical = (std::max)(1u, a_view.logicalHeight);
				controller4->put_RasterizationScale(
					static_cast<double>(viewportHeight) / static_cast<double>(logical));
			}

			void ApplyViewLayout()
			{
				const float offsetX =
					(static_cast<float>(width) - static_cast<float>(viewportWidth)) * 0.5f;
				const float offsetY =
					(static_cast<float>(height) - static_cast<float>(viewportHeight)) * 0.5f;
				for (auto& view : views) {
					if (view->visual) {
						view->visual.Size({ static_cast<float>(viewportWidth), static_cast<float>(viewportHeight) });
						view->visual.Offset({ offsetX, offsetY, 0.0f });
					}
					if (view->controller) {
						ApplyScale(*view);
						view->controller->put_Bounds(RECT{ 0, 0,
							static_cast<LONG>(viewportWidth), static_cast<LONG>(viewportHeight) });
					}
				}
			}

			void ApplyViewport(const std::uint32_t a_width,
				const std::uint32_t a_height,
				const std::uint64_t a_presentationEpoch)
			{
				RecoverAllPressedMouseButtons("viewport change");
				viewportWidth = std::clamp((std::max)(1u, a_width), 1u, width);
				viewportHeight = std::clamp((std::max)(1u, a_height), 1u, height);
				ApplyViewLayout();
				AdvanceChangedPresentation(a_presentationEpoch);
				log.Info(std::format(
					"content viewport -> {}x{} inside stable {}x{} capture",
					viewportWidth, viewportHeight, width, height));
			}

			void ApplyResize(std::uint32_t a_width, std::uint32_t a_height)
			{
				pendingCaptureEpoch.reset();
				publicationCadence.Reset();
				if (captureOpening.settleUntil) captureOpening.settleUntil = ::GetTickCount64() + kColdOpenSettleMs;
				RecoverAllPressedMouseButtons("viewport resize");
				width = (std::max)(1u, a_width);
				height = (std::max)(1u, a_height);
				if (rootVisual) {
					rootVisual.Size({ static_cast<float>(width), static_cast<float>(height) });
				}
				viewportWidth = (std::min)(viewportWidth, width);
				viewportHeight = (std::min)(viewportHeight, height);
				ApplyViewLayout();
				if (!framePool) return;
				try {
					framePool.Recreate(captureDevice,
						winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
						kCapturePoolBuffers, winrt::Windows::Graphics::SizeInt32{
							static_cast<std::int32_t>(width), static_cast<std::int32_t>(height) });
				} catch (const winrt::hresult_error& a_error) {
					FailHost("capture-resize", a_error.code(),
						std::format("frame pool resize failed: {}", ToUtf8(a_error.message())));
				}
			}
