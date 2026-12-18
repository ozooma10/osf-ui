			bool InitializeGraphics(const LUID& a_requestedLuid,
				osfui::browser::TextureRing::Transport a_transport = osfui::browser::TextureRing::Transport::SharedGpu)
			{
				ComPtr<IDXGIAdapter1> selectedAdapter;
				ComPtr<IDXGIFactory1> factory;
				const auto factoryHr = ::CreateDXGIFactory1(IID_PPV_ARGS(&factory));
				if (SUCCEEDED(factoryHr)) {
					for (UINT index = 0; ; ++index) {
						ComPtr<IDXGIAdapter1> candidate;
						if (factory->EnumAdapters1(index, &candidate) == DXGI_ERROR_NOT_FOUND) break;
						DXGI_ADAPTER_DESC1 desc{};
						if (SUCCEEDED(candidate->GetDesc1(&desc)) &&
							desc.AdapterLuid.LowPart == a_requestedLuid.LowPart &&
							desc.AdapterLuid.HighPart == a_requestedLuid.HighPart) {
							selectedAdapter = std::move(candidate);
							break;
						}
					}
				} else {
					log.Warn(std::format(
						"CreateDXGIFactory1 failed while matching the game adapter (0x{:08X}); "
						"falling back to the browser-host default GPU", static_cast<unsigned>(factoryHr)));
				}
				if (!selectedAdapter) {
					log.Warn(std::format(
						"game adapter LUID 0x{:08X}:0x{:08X} was not found in the browser host; "
						"falling back to the browser-host default GPU",
						static_cast<std::uint32_t>(a_requestedLuid.HighPart),
						a_requestedLuid.LowPart));
				}

				const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
				D3D_FEATURE_LEVEL actual{};
				auto hr = ::D3D11CreateDevice(selectedAdapter.Get(),
					selectedAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
					nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
					static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
					&device, &actual, &context);
				if (FAILED(hr)) {
					FailHost("graphics-init", hr, "D3D11CreateDevice failed");
					return false;
				}
				if (const auto query = device.As(&device5); FAILED(query)) {
					FailHost("graphics-init", query, "ID3D11Device5 unavailable for shared-fence transport");
					return false;
				}
				if (const auto query = context.As(&context4); FAILED(query)) {
					FailHost("graphics-init", query, "ID3D11DeviceContext4 unavailable for shared-fence transport");
					return false;
				}
				ComPtr<IDXGIDevice> dxgi;
				if (const auto query = device.As(&dxgi); FAILED(query)) {
					FailHost("graphics-init", query, "IDXGIDevice unavailable for capture");
					return false;
				}
				ComPtr<IDXGIAdapter> actualAdapter;
				DXGI_ADAPTER_DESC actualDesc{};
				if (const auto query = dxgi->GetAdapter(&actualAdapter); FAILED(query)) {
					FailHost("graphics-init", query, "could not get the D3D11 capture adapter");
					return false;
				}
				if (const auto query = actualAdapter->GetDesc(&actualDesc); FAILED(query)) {
					FailHost("graphics-init", query, "could not identify the D3D11 capture adapter");
					return false;
				}
				graphicsAdapterLuid = actualDesc.AdapterLuid;
				log.InfoFwd(std::format("D3D11 capture adapter '{}' LUID 0x{:08X}:0x{:08X}",
					ToUtf8(actualDesc.Description),
					static_cast<std::uint32_t>(graphicsAdapterLuid.HighPart),
					graphicsAdapterLuid.LowPart));

				winrt::com_ptr<::IInspectable> inspectable;
				hr = ::CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put());
				if (FAILED(hr)) {
					FailHost("graphics-init", hr, "CreateDirect3D11DeviceFromDXGIDevice failed");
					return false;
				}
				captureDevice = inspectable.as<
					winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
				ring.Attach(device5, context4, gameProcess, graphicsAdapterLuid,
					[this](std::string a_wire, std::unique_ptr<PipeWriter::HandleBatch> a_handles) {
						return SendWire(std::move(a_wire), std::move(a_handles));
					}, a_transport);
				if (a_transport == osfui::browser::TextureRing::Transport::SharedMemory) {
					log.InfoFwd("frame transport: shared-memory ring (requested by game)");
				}
				return true;
			}

			bool InitializeComposition()
			{
				DispatcherQueueOptions dq{ sizeof(DispatcherQueueOptions),
					DQTYPE_THREAD_CURRENT, DQTAT_COM_STA };
				const auto hr = ::CreateDispatcherQueueController(dq,
					reinterpret_cast<ABI::Windows::System::IDispatcherQueueController**>(
						winrt::put_abi(dispatcher)));
				if (FAILED(hr)) {
					log.Error(std::format("CreateDispatcherQueueController failed (0x{:08X})",
						static_cast<unsigned>(hr)));
					return false;
				}
				compositor = winrt::Windows::UI::Composition::Compositor();
				rootVisual = compositor.CreateContainerVisual();
				rootVisual.Size({ static_cast<float>(width), static_cast<float>(height) });
				rootVisual.IsVisible(true);
				return true;
			}

			bool CreateWindows()
			{
				bootstrapWindow = ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
					L"OSFUI WebView2 Browser Host Bootstrap", WS_POPUP,
					-32000, -32000, 1, 1, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
				if (!bootstrapWindow) {
					log.Error(std::format("bootstrap HWND creation failed ({})", ::GetLastError()));
					return false;
				}
				::ShowWindow(bootstrapWindow, SW_SHOWNOACTIVATE);
				hostWindow = ::CreateWindowExW(0, L"STATIC", L"OSFUI WebView2 Browser Host",
					WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, bootstrapWindow, nullptr,
					::GetModuleHandleW(nullptr), nullptr);
				if (!hostWindow) {
					log.Error(std::format("browser-host child HWND creation failed ({})", ::GetLastError()));
					return false;
				}
				return true;
			}

			void TrimGraphicsMemory()
			{
				ComPtr<IDXGIDevice3> dxgi3;
				if (device && SUCCEEDED(device.As(&dxgi3)) && dxgi3) {
					dxgi3->Trim();
				}
			}

			// Host STA. Returns false when the ring could not be built.
			bool EnsureRing(std::uint32_t a_width, std::uint32_t a_height)
			{
				const bool rebuild = ring.Width() != a_width || ring.Height() != a_height;
				if (const auto error = ring.Ensure(a_width, a_height)) {
					if (!error->sendFailed) FailHost("capture-ring", error->code, error->operation);
					return false;
				}
				if (rebuild) log.InfoFwd(std::format("shared texture ring ready {}x{} ({} slots)", a_width, a_height, kRingSlots));
				return true;
			}

			// Host STA: publish one captured surface through the ring.
#ifdef OSFUI_PROFILE_TRACE
			void PublishFrame(ID3D11Texture2D* a_source, std::uint32_t a_width,
				std::uint32_t a_height, std::uint64_t a_presentationEpoch, CaptureTrace::Row* trace)
#else
			void PublishFrame(ID3D11Texture2D* a_source, std::uint32_t a_width,
				std::uint32_t a_height, std::uint64_t a_presentationEpoch)
#endif
			{
				pendingCaptureEpoch.reset(); // a newer capture supersedes any queued pixels
#ifdef OSFUI_PROFILE_TRACE
				if (TryPublishFrame(a_source, a_width, a_height, a_presentationEpoch, trace)) return;
#else
				if (TryPublishFrame(a_source, a_width, a_height, a_presentationEpoch)) return;
#endif
				if (captureClosing) return;
				// WGC reuses a_source; copy it so the final frame can be retried when a slot is free.
				D3D11_TEXTURE2D_DESC desc{};
				if (pendingCapture) pendingCapture->GetDesc(&desc);
				if (desc.Width != a_width || desc.Height != a_height) pendingCapture.Reset();
				if (!pendingCapture) {
					a_source->GetDesc(&desc);
					desc.MiscFlags = 0;
					if (const auto hr = device->CreateTexture2D(&desc, nullptr, &pendingCapture); FAILED(hr)) {
						FailHost("capture-frame", hr, "pending capture texture creation failed");
						return;
					}
				}
				context->CopyResource(pendingCapture.Get(), a_source);
				pendingCaptureEpoch = a_presentationEpoch;
#ifdef OSFUI_PROFILE_TRACE
				if (trace) pendingTraceSourceTime = trace->sourceTime;
#endif
			}

			void RetryPendingCapture()
			{
				if (!pendingCapture || !pendingCaptureEpoch) return;
				if (pendingCaptureEpoch != presentationEpoch || captureVisibility.presentedViews == 0) {
					pendingCaptureEpoch.reset();
					return;
				}
				D3D11_TEXTURE2D_DESC desc{};
				pendingCapture->GetDesc(&desc);
				if (desc.Width != width || desc.Height != height) {
					pendingCaptureEpoch.reset(); // a resize superseded these pixels
					return;
				}
#ifdef OSFUI_PROFILE_TRACE
				auto* trace = captureTrace.Begin("retry", *pendingCaptureEpoch);
				CaptureTrace::Finish finish{ trace };
				if (trace) trace->sourceTime = pendingTraceSourceTime;
				if (TryPublishFrame(pendingCapture.Get(), desc.Width, desc.Height, *pendingCaptureEpoch, trace)) {
#else
				if (TryPublishFrame(pendingCapture.Get(), desc.Width, desc.Height, *pendingCaptureEpoch)) {
#endif
					pendingCaptureEpoch.reset();
				}
			}

			// An ack releases a slot after all GPU reads finish. Keep the current slot reserved.
#ifdef OSFUI_PROFILE_TRACE
			bool TryPublishFrame(ID3D11Texture2D* a_source, std::uint32_t a_width, std::uint32_t a_height, std::uint64_t a_presentationEpoch, CaptureTrace::Row* trace)
#else
			bool TryPublishFrame(ID3D11Texture2D* a_source, std::uint32_t a_width, std::uint32_t a_height, std::uint64_t a_presentationEpoch)
#endif
			{
				if (captureClosing) return false;
				if (!captureOpening.view.empty() &&
					(a_presentationEpoch != captureOpening.epoch || AnyRevealPending() ||
						::GetTickCount64() < captureOpening.settleUntil)) {
#ifdef OSFUI_PROFILE_TRACE
					if (trace) trace->outcome = "settle";
#endif
					return false;
				}
				if (publicationCadence.Defer(PublicationCadence::Clock::now())) {
#ifdef OSFUI_PROFILE_TRACE
					if (trace) trace->outcome = "paced";
#endif
					return false;
				}
				if (!EnsureRing(a_width, a_height)) return false;

				const auto writableSlot = ring.Acquire();
				if (!writableSlot) {
#ifdef OSFUI_PROFILE_TRACE
					if (trace) trace->outcome = "backpressure";
#endif
					++consumeLagDrops;
					if (consumeLagDrops == 1 || consumeLagDrops % 300 == 0) {
						log.Info(std::format("capture backpressure (all {} slots reserved, {} deferrals); retaining latest capture", kRingSlots, consumeLagDrops));
					}
					return false;
				}
				// A republish of the latest slot can land back in that same slot.
#ifdef OSFUI_PROFILE_TRACE
				if (trace) {
					trace->slot = static_cast<std::int32_t>(*writableSlot);
					trace->copy = CaptureTrace::Now();
				}
#endif
				if (auto* slot = ring.Texture(*writableSlot); slot != a_source) {
					context->CopyResource(slot, a_source);
				}

#ifdef OSFUI_PROFILE_TRACE
				if (trace) trace->publish = CaptureTrace::Now();
#endif
				if (const auto error = ring.Publish(*writableSlot, a_presentationEpoch, captureVisibility.complete)) {
#ifdef OSFUI_PROFILE_TRACE
					if (trace) trace->outcome = "error";
#endif
					if (!error->sendFailed) FailHost("capture-signal", error->code, error->operation);
					return false;
				}
#ifdef OSFUI_PROFILE_TRACE
				if (trace) {
					trace->enqueued = CaptureTrace::Now();
					trace->serial = ring.Serial();
					trace->outcome = "published";
				}
#endif
				lastFrameComplete = captureVisibility.complete;
				publicationCadence.Published(PublicationCadence::Clock::now());
				if (ring.Serial() == 1) {
					log.InfoFwd(std::format("first frame published ({}x{})", a_width, a_height));
				}
				if (!captureOpening.view.empty()) {
					if (auto* view = FindView(captureOpening.view); view && view->visual && view->visual.IsVisible()) {
						view->captureWarm = true;
						captureOpening = {};
					}
				}
				return true;
			}

			// Epochs increase in the game, but show and resize operations can finish out of order here.
			bool AdvancePresentation(std::uint64_t a_epoch)
			{
				if (a_epoch <= presentationEpoch) return false;
				publicationCadence.Reset();
				presentationEpoch = a_epoch;
				if (!captureOpening.view.empty() && a_epoch > captureOpening.epoch) {
					captureOpening.epoch = a_epoch;
					pendingCaptureEpoch.reset();
					if (captureOpening.settleUntil) captureOpening.settleUntil = ::GetTickCount64() + kColdOpenSettleMs;
				}
				return true;
			}

			bool AdvanceChangedPresentation(std::uint64_t a_epoch)
			{
				if (a_epoch <= presentationEpoch) return false;
				// Discard the old layout's pixels even if the new layout has the same dimensions.
				if (framePool) {
					try {
						framePool.Recreate(captureDevice, winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, kCapturePoolBuffers, winrt::Windows::Graphics::SizeInt32{ static_cast<std::int32_t>(width), static_cast<std::int32_t>(height) });
					} catch (const winrt::hresult_error& a_error) {
						FailHost("capture-recreate", a_error.code(),
							std::format("could not drain stale capture frames before presentation epoch {}: {}", a_epoch, ToUtf8(a_error.message())));
						return false;
					}
				}
				return AdvancePresentation(a_epoch);
			}

			bool PromoteChangedPresentation(View& a_view)
			{
				const bool advanced = AdvanceChangedPresentation(a_view.pendingPresentationEpoch);
				// Clear completed or stale reveals. Recreation failure shuts down the host.
				if (a_view.pendingPresentationEpoch <= presentationEpoch) {
					a_view.pendingPresentationEpoch = 0;
					if (captureOpening.view == a_view.id && !a_view.captureWarm && !captureOpening.settleUntil) {
						captureOpening.settleUntil = ::GetTickCount64() + kColdOpenSettleMs;
						log.Info(std::format("view '{}': cold launcher open settling for {} ms", a_view.id, kColdOpenSettleMs));
					}
				}
				return advanced;
			}

			void RepublishUnchangedPresentation(View& a_view)
			{
				const auto previousEpoch = presentationEpoch;
				if (!AdvancePresentation(std::exchange(a_view.pendingPresentationEpoch, 0ull))) return;
				if (captureVisibility.presentedViews == 0 || !captureOpening.view.empty()) return;
				if (pendingCaptureEpoch == previousEpoch) {
					// A newer paint can be waiting for its deadline or a free ring slot.
					// An already-visible show keeps this layout, including its final static paint.
					pendingCaptureEpoch = presentationEpoch;
					RetryPendingCapture();
					return;
				}
				if (!lastFrameComplete) return; // a reveal needs fresh pixels
				auto* latest = ring.Latest();
				if (!latest) return;
				// Reading a held slot is safe; wait for an ack if no output slot is free.
#ifdef OSFUI_PROFILE_TRACE
				auto* trace = captureTrace.Begin("republish", presentationEpoch);
				CaptureTrace::Finish finish{ trace };
				PublishFrame(latest, ring.Width(), ring.Height(), presentationEpoch, trace);
#else
				PublishFrame(latest, ring.Width(), ring.Height(), presentationEpoch);
#endif
			}

			View* FindView(std::string_view a_id)
			{
				for (auto& view : views) {
					if (view->id == a_id) return view.get();
				}
				return nullptr;
			}

			View* ResolveView(const json& a_msg)
			{
				if (const auto it = a_msg.find("view"); it != a_msg.end() && it->is_string()) {
					return FindView(it->get<std::string>());
				}
				return nullptr;
			}

			View& CreateView(const std::string& a_id, bool a_legacy, bool a_prisma = false)
			{
				auto owned = std::make_unique<View>();
				owned->id = a_id;
				owned->legacy = a_legacy;
				owned->prisma = a_prisma;
				owned->generation = nextViewGeneration++;
				const auto slash = a_id.find('/');
				owned->modId = ToWide(a_id.substr(0, slash));
				owned->viewName = ToWide(a_id.substr(slash + 1));
				owned->window = ::CreateWindowExW(0, L"STATIC", L"OSFUI WebView2 View", WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, hostWindow, nullptr, ::GetModuleHandleW(nullptr), nullptr);
				if (!owned->window) {
					FailHost("view-window", HRESULT_FROM_WIN32(::GetLastError()), "child HWND creation failed", a_id);
				}
				views.push_back(std::move(owned));
				auto& view = *views.back();
				RefreshCaptureVisibility();
				if (!inputTarget) inputTarget = &view;
				RequestController(view);
				return view;
			}

