			bool BeginEnvironment()
			{
				if (environmentRequested) return true;
				environmentRequested = true;
				std::error_code ec;
				std::filesystem::create_directories(userData, ec);
				if (ec) {
					FailHost("environment", HRESULT_FROM_WIN32(ec.value()), "could not create WebView2 user data directory");
					return false;
				}
				const auto callback =
					Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
						[this](HRESULT a_hr, ICoreWebView2Environment* a_environment) -> HRESULT {
							return GuardComCallback("environment", {}, [&]() -> HRESULT {
								if (quit.load()) return S_OK;
								if (FAILED(a_hr) || !a_environment) {
									FailHost("environment", FAILED(a_hr) ? a_hr : E_POINTER, "WebView2 environment callback failed");
									return S_OK;
								}
								environment = a_environment;
								for (auto& view : views) {
									RequestController(*view);
								}
								return S_OK;
							});
						});
				auto environmentOptions = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
				if (!environmentOptions) {
					FailHost("environment-options", E_OUTOFMEMORY, "could not allocate WebView2 environment options");
					environmentRequested = false;
					return false;
				}
				const auto browserArguments = WebViewBrowserArguments();
				const auto optionsHr = environmentOptions->put_AdditionalBrowserArguments(
					browserArguments.c_str());
				if (FAILED(optionsHr)) {
					FailHost("environment-options", optionsHr, "WebView2 browser arguments rejected");
					environmentRequested = false;
					return false;
				}
				(void)environmentOptions->put_EnableTrackingPrevention(FALSE);
				(void)environmentOptions->put_IsCustomCrashReportingEnabled(TRUE);
				(void)environmentOptions->put_AreBrowserExtensionsEnabled(FALSE);
				log.InfoFwd(
					"WebView2 renderer and native-occlusion throttling disabled for the offscreen capture browser host");
				if (const auto tag = LanguageTag::FromGameLanguage(language); !tag.empty()) {
					// Drives navigator.language, Accept-Language and Chromium's own UI strings for every view.
					const auto languageHr = environmentOptions->put_Language(ToWide(tag).c_str());
					if (FAILED(languageHr)) {
						log.Warn(std::format("WebView2 rejected language '{}' (hr=0x{:08X}); keeping its default", tag, static_cast<std::uint32_t>(languageHr)));
					} else {
						log.Info(std::format("WebView2 language '{}' (game language '{}')", tag, language));
					}
				} else if (!language.empty()) {
					log.Warn(std::format("game language '{}' has no BCP-47 mapping; keeping the WebView2 default", language));
				}
				const auto hr = ::CreateCoreWebView2EnvironmentWithOptions(
					nullptr, userData.c_str(), environmentOptions.Get(), callback.Get());
				if (FAILED(hr)) {
					FailHost("environment", hr, "CreateCoreWebView2EnvironmentWithOptions failed");
					environmentRequested = false;
					return false;
				}
				return true;
			}

			void RequestController(View& a_view)
			{
				if (a_view.controllerRequested || !environment || !a_view.window) return;
				ComPtr<ICoreWebView2Environment3> environment3;
				if (FAILED(environment.As(&environment3))) {
					FailHost("composition-controller", E_NOINTERFACE, "composition controller API unavailable", a_view.id);
					return;
				}
				a_view.controllerRequested = true;
				const auto hr = environment3->CreateCoreWebView2CompositionController(
					a_view.window,
					Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
						[this, id = a_view.id, generation = a_view.generation](HRESULT a_controllerHr,
							ICoreWebView2CompositionController* a_controller) -> HRESULT {
							return GuardComCallback("composition-controller", id, [&]() -> HRESULT {
								if (auto* view = FindViewGeneration(id, generation)) {
									return OnController(*view, a_controllerHr, a_controller);
								}
								if (a_controller) {
									ComPtr<ICoreWebView2Controller> orphan;
									if (SUCCEEDED(ComPtr<ICoreWebView2CompositionController>(
											a_controller).As(&orphan))) {
										orphan->Close();
									}
								}
								return S_OK;
							});
						}).Get());
				if (FAILED(hr)) {
					FailHost("composition-controller", hr, "CreateCompositionController failed", a_view.id);
					a_view.controllerRequested = false;
				}
			}

			void ReportControllerFailure(View& a_view, HRESULT a_hr,
				std::string_view a_description)
			{
				FailHost("composition-controller", a_hr, a_description, a_view.id);
			}

			void ReportSecurityFailure(View& a_view, HRESULT a_hr,
				std::string_view a_description)
			{
				if (!rendererFatal && a_view.webView) a_view.webView->Stop();
				FailHost("browser-security", a_hr, a_description, a_view.id);
			}

			HRESULT HandleNavigationStarting(View& a_view, ICoreWebView2NavigationStartingEventArgs* a_args, bool a_frame)
			{
				LPWSTR raw = nullptr;
				const auto uriHr = a_args ? a_args->get_Uri(&raw) : E_POINTER;
				if (FAILED(uriHr) || !raw) {
					if (a_args) a_args->put_Cancel(TRUE);
					ReportSecurityFailure(a_view, FAILED(uriHr) ? uriHr : E_POINTER, a_frame ? "frame navigation source was unavailable" : "top-level navigation source was unavailable");
					return S_OK;
				}
				std::wstring uri(raw);
				::CoTaskMemFree(raw);
				const bool allowed = a_view.prisma
					? (IsHttpsUriForHost(uri, kViewHost) || (a_frame && IsAllowedBlankFrameUri(uri)))
					: IsAllowedContentDocument(uri, a_view.modId, a_view.viewName, a_frame);
				if (allowed) {
					if (!a_frame) {
						UINT64 navigationId{};
						a_args->get_NavigationId(&navigationId);
						a_view.documentNavigation.Start(navigationId);
						RecoverPressedMouseButtons(a_view, "main-frame navigation");
						a_view.domSeen = false;
						CancelReveal(a_view);
						a_view.captureWarm = false;
						a_view.cdp.Suspend();
					}
					return S_OK;
				}

				const auto cancelHr = a_args->put_Cancel(TRUE);
				if (FAILED(cancelHr)) {
					ReportSecurityFailure(a_view, cancelHr, a_frame ? "could not cancel an untrusted frame navigation" : "could not cancel an untrusted top-level navigation");
					return S_OK;
				}
				auto& warned = a_frame ? a_view.frameNavigationBlockedWarned : a_view.navigationBlockedWarned;
				if (!warned) {
					warned = true;
					log.Warn(std::format("view '{}': blocked {} navigation to {} (further attempts are silent)", a_view.id, a_frame ? "frame" : "top-level", ToUtf8(uri)));
				}
				return S_OK;
			}

			void CompleteNavigation(View& view, bool succeeded, int error, std::string source)
			{
				view.documentNavigation.Complete(succeeded);
				if (!succeeded) view.queuedPostWeb.Discard();
				Send(msg::ToJson(msg::LoadEvent{
					.view = view.id, .failed = !succeeded, .url = std::move(source),
					.description = succeeded ? "" : "The page could not finish loading. Try reloading.",
					.code = succeeded ? 0 : error }));
			}

			void CancelNavigation(View& view, std::uint64_t navigationId)
			{
				LPWSTR raw{};
				std::wstring source;
				if (view.webView && SUCCEEDED(view.webView->get_Source(&raw)) && raw) source = raw;
				::CoTaskMemFree(raw);
				const bool allowed = view.prisma
					? IsHttpsUriForHost(source, kViewHost)
					: IsAllowedContentDocument(source, view.modId, view.viewName);
				if (!view.documentNavigation.Cancel(navigationId, allowed)) return;
				if (!view.documentNavigation.committed || !view.documentNavigation.usable) view.queuedPostWeb.Discard();
				if (view.documentNavigation.domReady && !view.domSeen) {
					view.domSeen = true;
					RevealDocumentWhenReady(view);
					InitializeCdpInput(view);
					DrainQueuedViewWork(view);
				}
				// Cancellation is not a failed host. Only acknowledge a document when
				// a commit or the previous completed navigation proves one is usable.
				if (view.documentNavigation.usable)
					Send(msg::ToJson(msg::LoadEvent{ .view = view.id, .url = ToUtf8(source) }));
			}

			HRESULT InstallOriginGuards(View& a_view)
			{
				const auto id = a_view.id;
				const auto generation = a_view.generation;
				EventRegistrationToken token{};
				auto hr = a_view.webView->add_NavigationStarting(
					Callback<ICoreWebView2NavigationStartingEventHandler>(
						[this, id, generation](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a_args) -> HRESULT {
							return GuardComCallback("navigation-starting", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view) return S_OK;
								return HandleNavigationStarting(*view, a_args, false);
							});
						}).Get(), &token);
				if (FAILED(hr)) return hr;
				a_view.tokens.navigationStarting = token;
				token = {};
				hr = a_view.webView->add_FrameNavigationStarting(
					Callback<ICoreWebView2NavigationStartingEventHandler>(
						[this, id, generation](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a_args) -> HRESULT {
							return GuardComCallback("frame-navigation-starting", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view) return S_OK;
								return HandleNavigationStarting(*view, a_args, true);
							});
						}).Get(), &token);
				if (SUCCEEDED(hr)) a_view.tokens.frameNavigationStarting = token;
				return hr;
			}

			HRESULT OnController(View& a_view, HRESULT a_hr,
				ICoreWebView2CompositionController* a_composition)
			{
				if (quit.load()) return S_OK;
				if (FAILED(a_hr) || !a_composition) {
					const auto failureHr = FAILED(a_hr) ? a_hr : E_POINTER;
					ReportControllerFailure(a_view, failureHr,
						failureHr == static_cast<HRESULT>(0x800736B1u) ?
						"composition controller failed: Windows side-by-side activation is broken" :
						"composition controller callback failed");
					return S_OK;
				}
				a_view.compositionController = a_composition;

				if (FAILED(a_view.compositionController.As(&a_view.controller)) ||
					FAILED(a_view.controller->get_CoreWebView2(&a_view.webView)) || !a_view.webView) {
					ReportControllerFailure(a_view, E_NOINTERFACE,
						"composition controller created but CoreWebView2 was unavailable");
					return S_OK;
				}
				ComPtr<ICoreWebView2Settings> settings;
				if (SUCCEEDED(a_view.webView->get_Settings(&settings)) && settings) {
					settings->put_AreDefaultContextMenusEnabled(FALSE);
					settings->put_AreDevToolsEnabled(devMode ? TRUE : FALSE);
					settings->put_IsZoomControlEnabled(FALSE);
					settings->put_IsStatusBarEnabled(FALSE);
					settings->put_AreHostObjectsAllowed(FALSE);
					ComPtr<ICoreWebView2Settings4> settings4;
					if (SUCCEEDED(settings.As(&settings4)) && settings4) {
						settings4->put_IsPasswordAutosaveEnabled(FALSE);
						settings4->put_IsGeneralAutofillEnabled(FALSE);
					}
					ComPtr<ICoreWebView2Settings5> settings5;
					if (SUCCEEDED(settings.As(&settings5)) && settings5) {
						settings5->put_IsPinchZoomEnabled(FALSE);
					}
					ComPtr<ICoreWebView2Settings6> settings6;
					if (SUCCEEDED(settings.As(&settings6)) && settings6) {
						settings6->put_IsSwipeNavigationEnabled(FALSE);
					}
					ComPtr<ICoreWebView2Settings8> settings8;
					if (SUCCEEDED(settings.As(&settings8)) && settings8) {
						settings8->put_IsReputationCheckingRequired(FALSE);
					}
				} else {
					log.Warn(std::format("view '{}': settings unavailable - the browser "
						"context menu stays enabled", a_view.id));
				}
				ApplyScale(a_view);
				a_view.controller->put_Bounds(
					RECT{ 0, 0, static_cast<LONG>(viewportWidth), static_cast<LONG>(viewportHeight) });
				a_view.controller->put_IsVisible(a_view.hidden ? FALSE : TRUE);
				SetViewMemoryLevel(a_view,
					a_view.hidden ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
				ComPtr<ICoreWebView2Controller2> controller2;
				if (SUCCEEDED(a_view.controller.As(&controller2))) {
					controller2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{ 0, 0, 0, 0 });
				}
				a_view.visual = compositor.CreateContainerVisual();
				a_view.visual.Size({ static_cast<float>(viewportWidth), static_cast<float>(viewportHeight) });
				a_view.visual.Offset({
					(static_cast<float>(width) - static_cast<float>(viewportWidth)) * 0.5f,
					(static_cast<float>(height) - static_cast<float>(viewportHeight)) * 0.5f,
					0.0f });
				a_view.visual.IsVisible(false);
				RefreshCaptureVisibility();
				ReorderVisuals();
				const auto target = a_view.visual.as<::IUnknown>();
				auto result = a_view.compositionController->put_RootVisualTarget(target.get());
				if (FAILED(result)) {
					FailHost("composition-target", result, "put_RootVisualTarget failed", a_view.id);
					return S_OK;
				}
				ComPtr<ICoreWebView2_3> webView3;
				if (FAILED(a_view.webView.As(&webView3))) {
					ReportSecurityFailure(a_view, E_NOINTERFACE, "virtual-host mapping API unavailable");
					return S_OK;
				}
				const auto& assetRoot = (a_view.legacy || a_view.prisma) ? legacyViewsRoot : viewsRoot;
				result = webView3->SetVirtualHostNameToFolderMapping(kViewHost.data(), assetRoot.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
				if (FAILED(result)) {
					ReportSecurityFailure(a_view, result, "OSF UI virtual-host mapping failed");
					return S_OK;
				}
				ApplyViewLayout();
				result = InstallOriginGuards(a_view);
				if (FAILED(result)) {
					ReportSecurityFailure(a_view, result, "navigation origin-policy installation failed");
					return S_OK;
				}
				result = InstallNetworkGuard(a_view);
				if (FAILED(result)) {
					ReportSecurityFailure(a_view, result, "network egress policy installation failed");
					return S_OK;
				}
				result = InstallDocumentScript(a_view);
				if (FAILED(result)) {
					log.Error(std::format("view '{}': document script registration failed (0x{:08X})",
						a_view.id, static_cast<unsigned>(result)));
					ReportSecurityFailure(a_view, result, "document script registration failed");
				}
				return S_OK;
			}

			// One install keeps the network guard ahead of the bridge and overlay; its completion
			// is the only path to FinishControllerSetup, and any failure is a security failure.
			HRESULT InstallDocumentScript(View& a_view)
			{
				const auto& source = GetDocumentScript(a_view.legacy, devMode, a_view.prisma);
				if (!a_view.webView) return E_POINTER;
				if (source.empty()) return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);
				return a_view.webView->AddScriptToExecuteOnDocumentCreated(source.c_str(),
					Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
						[this, id = a_view.id, generation = a_view.generation](const HRESULT a_hr, LPCWSTR) -> HRESULT {
							return GuardComCallback("document-script", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view) return S_OK;
								if (FAILED(a_hr)) {
									log.Error(std::format("view '{}': document script install failed (0x{:08X})",
										id, static_cast<unsigned>(a_hr)));
									ReportSecurityFailure(*view, a_hr, "document script installation failed");
								} else {
									FinishControllerSetup(*view);
								}
								return S_OK;
							});
						}).Get());
			}

			void FinishControllerSetup(View& a_view)
			{
				if (quit.load() || a_view.securityReady || !a_view.webView) return;
				a_view.securityReady = true;
				InstallEvents(a_view);
				if (!captureStarted && captureVisibility.requested) {
					if (!StartCapture()) return;
					captureStarted = true;
				} else if (!captureVisibility.requested && !captureStarted) {
					// Startup timing was enabled before the dispatcher existed.
					if (const auto error = captureTiming.Disable()) {
						log.Warn(std::format("WGC timing policy restore failed ({})", error));
					}
				}
				log.InfoFwd(std::format("view '{}': controller ready ({} view(s) hosted)",
					a_view.id, views.size()));
				DrainQueuedViewWork(a_view);
				ReconcileCdpFocus();
			}

			// Host of a URI, for the deny log / warn-once key only (not a parser).
			[[nodiscard]] static std::wstring UriHost(const std::wstring& a_uri)
			{
				const auto scheme = a_uri.find(L"://");
				if (scheme == std::wstring::npos) return a_uri;
				const auto start = scheme + 3;
				const auto end = a_uri.find_first_of(L"/?#", start);
				return a_uri.substr(start,
					end == std::wstring::npos ? std::wstring::npos : end - start);
			}

			HRESULT InstallNetworkGuard(View& a_view)
			{
				const auto id = a_view.id;
				const auto generation = a_view.generation;
				ComPtr<ICoreWebView2_22> webView22;
				auto filterHr = a_view.webView.As(&webView22);
				if (FAILED(filterHr) || !webView22) {
					log.Error(std::format(
						"view '{}': source-kind egress filter is unavailable (0x{:08X})",
						a_view.id, static_cast<unsigned>(filterHr)));
					return FAILED(filterHr) ? filterHr : E_NOINTERFACE;
				}
				for (const auto* pattern : { L"http://*", L"https://*" }) {
					filterHr = webView22->AddWebResourceRequestedFilterWithRequestSourceKinds(
						pattern, COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
						COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
					if (FAILED(filterHr)) {
						log.Error(std::format(
							"view '{}': source-kind egress filter registration failed (0x{:08X})",
							a_view.id, static_cast<unsigned>(filterHr)));
						return filterHr;
					}
				}
				EventRegistrationToken token{};
				const auto eventHr = a_view.webView->add_WebResourceRequested(
					Callback<ICoreWebView2WebResourceRequestedEventHandler>(
						[this, id, generation](ICoreWebView2*,
							ICoreWebView2WebResourceRequestedEventArgs* a_args) -> HRESULT {
							return GuardComCallback("web-resource-requested", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view) return S_OK;
								if (!a_args) {
									ReportSecurityFailure(*view, E_POINTER, "intercepted web-request arguments were unavailable");
									return S_OK;
								}
								ComPtr<ICoreWebView2WebResourceRequest> request;
								const auto requestHr = a_args->get_Request(&request);
								if (FAILED(requestHr) || !request) {
									ReportSecurityFailure(*view, FAILED(requestHr) ? requestHr : E_POINTER, "could not inspect an intercepted web request");
									return S_OK;
								}
								LPWSTR raw = nullptr;
								const auto uriHr = request->get_Uri(&raw);
								if (FAILED(uriHr) || !raw) {
									ReportSecurityFailure(*view, FAILED(uriHr) ? uriHr : E_POINTER, "could not inspect an intercepted request URI");
									return S_OK;
								}
								std::wstring uri(raw);
								::CoTaskMemFree(raw);
								if (IsAllowedViewResourceUri(uri, kViewHost)) return S_OK;
								ComPtr<ICoreWebView2WebResourceResponse> response;
								const auto responseHr = environment ? environment->CreateWebResourceResponse(nullptr, 403, L"Forbidden", L"", &response) : E_POINTER;
								const auto putHr = SUCCEEDED(responseHr) && response ? a_args->put_Response(response.Get()) : E_POINTER;
								if (FAILED(responseHr) || !response || FAILED(putHr)) {
									ReportSecurityFailure(*view, FAILED(responseHr) ? responseHr : FAILED(putHr) ? putHr : E_POINTER, "could not synthesize the blocked-request response");
									return S_OK;
								}
								auto& warned = egressWarned[view->id];
								if (warned.size() < kMaxEgressWarnsPerView &&
									warned.insert(ToUtf8(UriHost(uri))).second) {
									log.Warn(std::format("view '{}': blocked network egress to {} (further denials for this origin are silent)", view->id, ToUtf8(uri)));
									if (warned.size() == kMaxEgressWarnsPerView) {
										log.Warn(std::format("view '{}': {} distinct blocked origins - further " "egress denials for this view are silent", view->id, kMaxEgressWarnsPerView));
									}
								}
								return S_OK;
							});
						}).Get(), &token);
				if (FAILED(eventHr)) {
					log.Error(std::format(
						"view '{}': WebResourceRequested handler registration failed (0x{:08X})",
						a_view.id, static_cast<unsigned>(eventHr)));
					return eventHr;
				}
				a_view.tokens.webResourceRequested = token;
				return S_OK;
			}

			void QueueGameFocusRestore()
			{
				if (gameTopLevel) {
					if (const auto message = RestoreGameFocusMessage()) {
						::PostMessageW(gameTopLevel, message, 0, 0);
					}
				}
			}

			void InstallEvents(View& a_view)
			{
				const auto id = a_view.id;
				const auto generation = a_view.generation;
				EventRegistrationToken token{};
				if (SUCCEEDED(a_view.compositionController->add_CursorChanged(
					Callback<ICoreWebView2CursorChangedEventHandler>(
						[this, id, generation](ICoreWebView2CompositionController* a_sender, ::IUnknown*) -> HRESULT {
							return GuardComCallback("cursor-changed", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								// Only the input-target view drives the real OS pointer.
								if (!view || view != inputTarget) return S_OK;
								UINT32 cursorId = 0;
								if (a_sender && SUCCEEDED(a_sender->get_SystemCursorId(&cursorId))) {
									Send(msg::ToJson(msg::Cursor{ .id = cursorId }));
								}
								return S_OK;
							});
						}).Get(), &token))) {
					a_view.tokens.cursorChanged = token;
				}
				token = {};
				if (SUCCEEDED(a_view.controller->add_GotFocus(
					Callback<ICoreWebView2FocusChangedEventHandler>(
						[this, id, generation](ICoreWebView2Controller*, ::IUnknown*) -> HRESULT {
							return GuardComCallback("got-focus", id, [&]() -> HRESULT {
								if (!FindViewGeneration(id, generation)) return S_OK;
								// Visibility changes can request browser HWND focus unexpectedly.
								if (windowActive) QueueGameFocusRestore();
								return S_OK;
							});
						}).Get(), &token))) {
					a_view.tokens.gotFocus = token;
				}
				token = {};
				const auto webMsgHr = a_view.webView->add_WebMessageReceived(
					Callback<ICoreWebView2WebMessageReceivedEventHandler>(
						[this, id, generation](ICoreWebView2*,
							ICoreWebView2WebMessageReceivedEventArgs* a_args) -> HRESULT {
#ifdef OSFUI_PROFILE_TRACE
							const auto callbackTick = bridgeTrace ? BridgeTrace::Tick() : 0;
#endif
							return GuardComCallback("web-message", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view) return S_OK;
								constexpr std::size_t kMaxPageMessageChars = kMaxPageMessageBytes;
								const auto admitted = [this, view](PageMessageGate::Admission a_admission) {
									if (!a_admission.warning.empty())
										log.Warn(std::format("view '{}': {}", view->id, a_admission.warning));
									return a_admission.accepted;
								};
								if (!a_args) {
									ReportSecurityFailure(*view, E_POINTER, "web-message arguments were unavailable");
									return S_OK;
								}
								LPWSTR sourceRaw = nullptr;
								const auto sourceHr = a_args->get_Source(&sourceRaw);
								if (FAILED(sourceHr) || !sourceRaw) {
									ReportSecurityFailure(*view, FAILED(sourceHr) ? sourceHr : E_POINTER, "web-message source was unavailable");
									return S_OK;
								}
								std::wstring source(sourceRaw);
								::CoTaskMemFree(sourceRaw);
								const bool trusted = view->prisma
									? IsHttpsUriForHost(source, kViewHost)
									: IsTrustedViewDocumentUri(source, kViewHost, view->modId, view->viewName);
								if (!trusted) {
									log.Error(std::format("view '{}': rejected native-bound message from {}", view->id, ToUtf8(source)));
									ReportSecurityFailure(*view, E_ACCESSDENIED, "web-message source violated the view origin policy");
									return S_OK;
								}
								LPWSTR value = nullptr;
								if (FAILED(a_args->TryGetWebMessageAsString(&value)) || !value)
									return S_OK;
								// Bound the UTF-16 scan before converting; a UTF-16 unit is at least one UTF-8 byte.
								std::size_t chars = 0;
								while (chars <= kMaxPageMessageChars && value[chars] != L'\0') ++chars;
								if (!admitted(view->pageGate.AdmitSize(chars))) {
									::CoTaskMemFree(value);
									return S_OK;
								}
								auto text = ToUtf8(value);
								::CoTaskMemFree(value);
								if (!admitted(view->pageGate.AdmitSize(text.size()))) return S_OK;
								// A saturated page must not lose its session acknowledgment.
								if (view->queuedPostWeb.ConsumeSessionAck(text)) return S_OK;
								// Reveal sentinels count too; WebView2 reveals also have a deadline.
								if (!admitted(view->pageGate.AdmitRate(::GetTickCount64()))) return S_OK;
								if (text.starts_with(kRevealSentinelPrefix)) {
									// Browser-host-internal paint handshake; not forwarded.
									if (view->revealPending && text == view->revealToken) {
										CompleteReveal(*view, /*a_timedOut=*/false);
									}
									return S_OK;
								}
								// A trusted page can greet before DOMContentLoaded. Its bridge already receives replies.
								auto& navigation = view->documentNavigation;
								if (!view->domSeen && navigation.loading && navigation.committed && !navigation.errorPage &&
									!navigation.greeted && msg::IsPageGreeting(text)) {
									navigation.greeted = true;
									DrainQueuedViewWork(*view);
								}
#ifdef OSFUI_PROFILE_TRACE
								if (bridgeTrace && view->id == "bench/main") {
									bridgeTrace->Page(BridgeTrace::Callback, text, callbackTick);
									bridgeTrace->Page(BridgeTrace::Enqueue, text, BridgeTrace::Tick());
								}
#endif
								SendWire(msg::EncodeWebMessage(view->id, text, view->queuedPostWeb.Session(gameSession)), {});
								return S_OK;
							});
						}).Get(), &token);
				if (SUCCEEDED(webMsgHr)) {
					a_view.tokens.webMessageReceived = token;
				}
				token = {};
				if (SUCCEEDED(a_view.webView->add_NewWindowRequested(
					Callback<ICoreWebView2NewWindowRequestedEventHandler>(
						[this, id, generation](ICoreWebView2*,
							ICoreWebView2NewWindowRequestedEventArgs* a_args) -> HRESULT {
							return GuardComCallback("new-window", id, [&]() -> HRESULT {
								if (a_args) a_args->put_Handled(TRUE);
								auto* view = FindViewGeneration(id, generation);
								if (!view) return S_OK;
								if (!view->newWindowBlockedWarned) {
									view->newWindowBlockedWarned = true;
									log.Warn(std::format("view '{}': blocked external new-window request", view->id));
								}
								return S_OK;
							});
						}).Get(), &token))) {
					a_view.tokens.newWindowRequested = token;
				}
				token = {};
				if (SUCCEEDED(a_view.webView->add_NavigationCompleted(
					Callback<ICoreWebView2NavigationCompletedEventHandler>(
						[this, id, generation](ICoreWebView2* a_sender,
							ICoreWebView2NavigationCompletedEventArgs* a_args) -> HRESULT {
							return GuardComCallback("navigation-completed", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view || !a_args) return S_OK;
								BOOL success = FALSE;
								COREWEBVIEW2_WEB_ERROR_STATUS status{};
								a_args->get_IsSuccess(&success);
								a_args->get_WebErrorStatus(&status);
								UINT64 navigationId{};
								a_args->get_NavigationId(&navigationId);
								int httpStatus = -1;
								ComPtr<ICoreWebView2NavigationCompletedEventArgs2> args2;
								if (SUCCEEDED(a_args->QueryInterface(IID_PPV_ARGS(&args2))))
									args2->get_HttpStatusCode(&httpStatus);
								// HTTP success alone does not imply completed navigation: a response
								// may be followed by a connection abort. Keep both results in evidence.
								log.Info(std::format(
									"view '{}': navigation {} completed (success={}, webErrorStatus={}, httpStatus={})",
									view->id, navigationId, success == TRUE, static_cast<int>(status), httpStatus));
								if (!view->documentNavigation.Current(navigationId) || !view->documentNavigation.loading) return S_OK;
								// Settle the current cancellation without a recovery failure; a
								// superseded navigation must not change the replacement's state.
								if (status == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) {
									CancelNavigation(*view, navigationId);
									return S_OK;
								}
								LPWSTR raw = nullptr;
								std::string source;
								if (a_sender && SUCCEEDED(a_sender->get_Source(&raw)) && raw) source = ToUtf8(raw);
								::CoTaskMemFree(raw);
								const bool loaded = view->documentNavigation.Loaded(success == TRUE, httpStatus);
								CompleteNavigation(*view, loaded, httpStatus >= 400 ? httpStatus : static_cast<int>(status), std::move(source));
								return S_OK;
							});
						}).Get(), &token))) {
					a_view.tokens.navigationCompleted = token;
				}
				token = {};
				if (SUCCEEDED(a_view.webView->add_ContentLoading(
					Callback<ICoreWebView2ContentLoadingEventHandler>(
						[this, id, generation](ICoreWebView2*, ICoreWebView2ContentLoadingEventArgs* args) -> HRESULT {
							return GuardComCallback("content-loading", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view || !args) return S_OK;
								UINT64 navigationId{};
								BOOL errorPage{};
								args->get_NavigationId(&navigationId);
								args->get_IsErrorPage(&errorPage);
								if (view->documentNavigation.Commit(navigationId, errorPage == TRUE)) {
									view->queuedPostWeb.CommitNavigation();
								}
								return S_OK;
							});
						}).Get(), &token))) {
					a_view.tokens.contentLoading = token;
				}
				ComPtr<ICoreWebView2_2> webView2;
				if (SUCCEEDED(a_view.webView.As(&webView2))) {
					token = {};
					if (SUCCEEDED(webView2->add_DOMContentLoaded(
						Callback<ICoreWebView2DOMContentLoadedEventHandler>(
							[this, id, generation](ICoreWebView2*, ICoreWebView2DOMContentLoadedEventArgs* args) -> HRESULT {
								return GuardComCallback("dom-content-loaded", id, [&]() -> HRESULT {
									auto* view = FindViewGeneration(id, generation);
									if (!view || !args) return S_OK;
									UINT64 navigationId{};
									args->get_NavigationId(&navigationId);
									if (!view->documentNavigation.DomReady(navigationId)) return S_OK;
									view->domSeen = true;
									RevealDocumentWhenReady(*view);
									InitializeCdpInput(*view);
									DrainQueuedViewWork(*view);
									if (view->hidden) ScheduleViewSuspend(*view);
									return S_OK;
								});
							}).Get(), &token))) {
						a_view.tokens.domContentLoaded = token;
					}
				}
				token = {};
				if (SUCCEEDED(a_view.webView->add_ProcessFailed(
					Callback<ICoreWebView2ProcessFailedEventHandler>(
						[this, id, generation](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* a_args) -> HRESULT {
							return GuardComCallback("process-failed", id, [&]() -> HRESULT {
								auto* view = FindViewGeneration(id, generation);
								if (!view || !a_args) return S_OK;
								COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
								a_args->get_ProcessFailedKind(&kind);
								log.Error(std::format("view '{}': browser process failed (kind {})",
									view->id, static_cast<int>(kind)));
								switch (kind) {
								case COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED:
									RequestQuit("browser-process-exited");
									break;
								case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED:
								case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE:
									view->domSeen = false;
									view->documentNavigation = {};
									view->queuedPostWeb.Discard();
									view->cdp.Suspend();
									// A successful in-flight TrySuspend must still be paired
									// with Resume before the recovery navigation can run.
									view->suspendAt = 0;
									if (view->suspension.Pending()) view->suspension.RequestWake();
									Send(msg::ToJson(msg::LoadEvent{
										.view = view->id,
										.failed = true,
										.url = ToUtf8(view->currentUrl),
										.description =
											kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED
												? "WebView2 render process exited"
												: "WebView2 render process unresponsive",
										.code = static_cast<std::int32_t>(kind) }));
									break;
								default:
									// Frame/GPU/utility children restart on their own.
									break;
								}
								return S_OK;
							});
						}).Get(), &token))) {
					a_view.tokens.processFailed = token;
				}
				if ((devMode || a_view.prisma) &&
					SUCCEEDED(a_view.webView->GetDevToolsProtocolEventReceiver(
						L"Runtime.consoleAPICalled", &a_view.consoleReceiver)) &&
					a_view.consoleReceiver) {
					token = {};
					if (SUCCEEDED(a_view.consoleReceiver->add_DevToolsProtocolEventReceived(
						Callback<ICoreWebView2DevToolsProtocolEventReceivedEventHandler>(
							[this, id, generation](ICoreWebView2*,
								ICoreWebView2DevToolsProtocolEventReceivedEventArgs* a_args) -> HRESULT {
								return GuardComCallback("console-event", id, [&]() -> HRESULT {
									auto* view = FindViewGeneration(id, generation);
									if (!view || !a_args) return S_OK;
									LPWSTR value = nullptr;
									if (SUCCEEDED(a_args->get_ParameterObjectAsJson(&value)) && value) {
										Send(msg::ToJson(msg::Console{ .view = view->id,
											.json = ToUtf8(value) }));
										::CoTaskMemFree(value);
									}
									return S_OK;
								});
							}).Get(), &token))) {
						a_view.tokens.consoleEvent = token;
					}
					if (SUCCEEDED(a_view.webView->GetDevToolsProtocolEventReceiver(
							L"Runtime.exceptionThrown", &a_view.exceptionReceiver)) &&
						a_view.exceptionReceiver) {
						token = {};
						if (SUCCEEDED(a_view.exceptionReceiver->add_DevToolsProtocolEventReceived(
							Callback<ICoreWebView2DevToolsProtocolEventReceivedEventHandler>(
								[this, id, generation](ICoreWebView2*,
									ICoreWebView2DevToolsProtocolEventReceivedEventArgs* a_args) -> HRESULT {
									return GuardComCallback("exception-event", id, [&]() -> HRESULT {
										auto* view = FindViewGeneration(id, generation);
										if (!view || !a_args) return S_OK;
										LPWSTR value = nullptr;
										if (FAILED(a_args->get_ParameterObjectAsJson(&value)) || !value) {
											return S_OK;
										}
										const auto raw = ToUtf8(value);
										::CoTaskMemFree(value);
										std::string text = raw;
										if (const auto parsed = Json::Parse(raw)) {
											const json  empty = json::object();
											const auto* found = Json::GetObject(*parsed, "exceptionDetails");
											const json& details = found ? *found : empty;
											const auto* thrown = Json::GetObject(details, "exception");
											text = Json::Get(thrown ? *thrown : empty, "description",
												Json::Get(details, "text", "uncaught exception"));
											const auto url = Json::Get(details, "url", "");
											if (!url.empty()) {
												text += std::format(" ({}:{}:{})", url,
													Json::Get(details, "lineNumber", 0) + 1,
													Json::Get(details, "columnNumber", 0) + 1);
											}
										}
										Send(msg::ToJson(msg::Console{ .view = view->id,
											.json = Json::Dump(json{ { "type", "error" },
												{ "args", json::array({ json{ { "value",
													"uncaught: " + text } } }) } }) }));
										return S_OK;
									});
								}).Get(), &token))) {
							a_view.tokens.exceptionEvent = token;
						}
					}
					a_view.webView->CallDevToolsProtocolMethod(L"Runtime.enable", L"{}",
						Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
							[](HRESULT, LPCWSTR) -> HRESULT { return S_OK; }).Get());
				}
			}
