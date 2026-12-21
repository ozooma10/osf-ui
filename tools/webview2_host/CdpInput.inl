			void InitializeCdpInput(View& a_view)
			{
				if (!a_view.webView) return;
				a_view.cdp.Suspend();
				a_view.cdp.queue = std::make_shared<CdpInputQueue>(
					[web = a_view.webView](const std::string& method, const json& params, CdpInputQueue::Completion done) {
						const auto hr = web->CallDevToolsProtocolMethod(ToWide(method).c_str(),
							ToWide(Json::Dump(params)).c_str(),
							Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
								[done](HRESULT result, LPCWSTR) -> HRESULT {
									try { done(SUCCEEDED(result)); } catch (...) {}
									return S_OK;
								}).Get());
						if (FAILED(hr)) done(false);
					},
					[this, id = a_view.id, generation = a_view.generation] {
						log.Error("CDP input failed, timed out, or exceeded its queue limit for view '" + id + "'");
						if (auto* view = FindViewGeneration(id, generation)) {
							const auto url = ToUtf8(view->currentUrl);
							view->domSeen = false;
							view->cdp.Suspend();
							Send(msg::ToJson(msg::LoadEvent{ .view = id, .failed = true,
								.url = url, .description = "CDP input failed or timed out" }));
						}
					}, [this](CdpInputQueue::Clock::time_point deadline) {
						nextCdpCheck = (std::min)(nextCdpCheck, deadline);
					});
				a_view.cdp.SetFocus(focusGranted && windowActive && inputTarget == &a_view && a_view.suspension.AcceptsInput(a_view.hidden));
			}

			void ReconcileCdpFocus()
			{
				for (auto& view : views) {
					view->cdp.SetFocus(focusGranted && windowActive && inputTarget == view.get() && view->suspension.AcceptsInput(view->hidden));
				}
			}

			View* CdpInputTarget()
			{
				if (!focusGranted || !windowActive ||
					!inputTarget || !inputTarget->suspension.AcceptsInput(inputTarget->hidden) || !inputTarget->cdp.queue) return nullptr;
				return inputTarget;
			}

			void HandleKeyboard(const json& a_msg)
			{
				auto* view = CdpInputTarget();
				if (!view) return;
				const auto key = msg::FromJson<msg::Keyboard>(a_msg);
				if (key.vk == 0 || key.vk > 255) return;
				if (++cdpKeyEvents == 1) log.InfoFwd("CDP keyboard input: receiving physical events from Starfield");
				view->cdp.keys.Observe(key);
				view->cdp.queue->Push("Input.dispatchKeyEvent", CdpKeyParams(key));
			}

			static void DispatchBackKey(ICoreWebView2* a_web, bool a_down, CdpInputQueue::Completion a_done)
			{
				const msg::Keyboard escape{ .vk = VK_ESCAPE, .down = a_down, .key = "Escape", .code = "Escape" };
				const auto hr = a_web->CallDevToolsProtocolMethod(L"Input.dispatchKeyEvent",
					ToWide(Json::Dump(CdpKeyParams(escape))).c_str(),
					Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
						[web = ComPtr<ICoreWebView2>(a_web), a_down, a_done](HRESULT result, LPCWSTR) -> HRESULT {
							try {
								if (SUCCEEDED(result) && a_down) {
									DispatchBackKey(web.Get(), false, a_done);
								} else {
									a_done(SUCCEEDED(result));
								}
							} catch (...) {}
							return S_OK;
						}).Get());
				if (FAILED(hr)) a_done(false);
			}

			void HandleBack(const json& a_msg)
			{
				const auto request = msg::FromJson<msg::Back>(a_msg);
				auto* view = CdpInputTarget();
				if (!view || !view->domSeen || view->id != request.view || request.session != gameSession) return;
				const auto input = view->cdp.queue;
				const auto epoch = presentationEpoch;
				input->PushTask([this, request, input, epoch, web = view->webView](CdpInputQueue::Completion done) {
					const auto hr = web->ExecuteScript(kHasOpenSelectScript,
						Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
							[this, request, input, epoch, done](HRESULT result, LPCWSTR value) -> HRESULT {
								return GuardComCallback("cdp-back", request.view, [&]() -> HRESULT {
									auto* current = CdpInputTarget();
									// Navigation, hide, target change and focus loss invalidate a pending browser decision.
									if (quit.load() || request.session != gameSession || !current || !current->domSeen || current->id != request.view || current->cdp.queue != input || presentationEpoch != epoch) {
										done(true);
										return S_OK;
									}
									if (FAILED(result) || !value || (std::wstring_view(value) != L"true" && std::wstring_view(value) != L"false")) {
										done(false);
									} else if (std::wstring_view(value) == L"true") {
										// Queue the check and Escape together so later keys cannot run between them.
										DispatchBackKey(current->webView.Get(), true, done);
									} else {
										Send(msg::ToJson(msg::BackUnhandled{ .view = request.view, .presentationEpoch = request.presentationEpoch, .session = request.session }));
										done(true);
									}
									return S_OK;
								});
							}).Get());
					if (FAILED(hr)) done(false);
				});
			}

			void HandleTextInput(const json& a_msg)
			{
				auto* view = CdpInputTarget();
				if (!view) return;
				const auto text = msg::FromJson<msg::TextInput>(a_msg);
				if (++cdpTextEvents == 1) log.InfoFwd("CDP text input: receiving translated text from Starfield");
				if (text.kind == "composition" || text.kind == "cancel") {
					view->cdp.composing = text.kind == "composition";
					view->cdp.queue->Push("Input.imeSetComposition", json{
						{ "text", text.text }, { "selectionStart", text.cursor }, { "selectionEnd", text.cursor } });
				} else if (text.kind == "commit") {
					view->cdp.composing = false;
					view->cdp.queue->Push("Input.insertText", json{ { "text", text.text } });
				} else if (text.kind == "char" && !text.text.empty()) {
					view->cdp.queue->Push("Input.dispatchKeyEvent", json{
						{ "type", "char" }, { "text", text.text }, { "unmodifiedText", text.text } });
				}
			}

			void HandleWindowActive(const json& a_msg)
			{
				windowActive = msg::FromJson<msg::WindowActive>(a_msg).active;
				if (!windowActive) RecoverAllPressedMouseButtons("Starfield focus loss");
				ReconcileCdpFocus();
			}
