			void EnableCaptureTiming()
			{
				const auto timing = captureTiming.Enable();
				if (timing.timer != TIMERR_NOERROR || timing.policyError) {
					log.Warn(std::format("WGC timing guard partially unavailable (timer={}, policy={})",
						timing.timer, timing.policyError));
				} else {
					log.Info("WGC timing guard active: 1 ms resolution, occlusion throttling disabled");
				}
			}

			void ApplyCaptureCadence()
			{
				if (!captureSession) return;
				const bool visible = captureVisibility.requested;
				// WGC rounds the minimum interval up to compositor ticks. A 60 Hz
				// request on a 144 Hz desktop delivers only every third tick (~48 Hz).
				// Keep acquisition independent of the 60 Hz single-view / 75 Hz multi-view publication target.
				const std::uint32_t desiredHz = visible ? 120u : 4u;
				if (captureCadenceHz == desiredHz) return;
				if (visible) {
					EnableCaptureTiming();
				} else if (const auto error = captureTiming.Disable()) {
					log.Warn(std::format("WGC timing policy restore failed ({})", error));
				}
				try {
					if (const auto cadence = captureSession.try_as<
						winrt::Windows::Graphics::Capture::IGraphicsCaptureSession5>()) {
						const auto interval = std::chrono::duration_cast<
							winrt::Windows::Foundation::TimeSpan>(
								std::chrono::duration<double>(
									1.0 / static_cast<double>(desiredHz)));
						cadence.MinUpdateInterval(interval);
						const auto applied = cadence.MinUpdateInterval();
						captureCadenceHz = desiredHz;
						log.Info(std::format(
							"WGC acquisition -> {} mode, up to {} Hz ({:.3f} ms){}",
							visible ? "visible" : "hidden",
							desiredHz,
							std::chrono::duration<double, std::milli>(applied).count(),
							visible ? "; texture publication 60 Hz for one visible view, 75 Hz for multiple" : ""));
					} else {
						captureCadenceHz = desiredHz;
						log.Info("WGC explicit cadence control unavailable; using the system default");
					}
				} catch (const winrt::hresult_error& a_error) {
					log.Warn(std::format("WGC cadence update failed: {}", ToUtf8(a_error.message())));
				}
			}

			bool StartCapture()
			{
				captureClosing = false;
				try {
					using namespace winrt::Windows::Graphics;
					using namespace winrt::Windows::Graphics::Capture;
					using namespace winrt::Windows::Graphics::DirectX;
					captureItem = GraphicsCaptureItem::CreateFromVisual(rootVisual);
					// InitializeComposition creates this STA's dispatcher; Run pumps its messages.
					framePool = Direct3D11CaptureFramePool::Create(
						captureDevice, DirectXPixelFormat::B8G8R8A8UIntNormalized, kCapturePoolBuffers,
						SizeInt32{ static_cast<std::int32_t>(width),
							static_cast<std::int32_t>(height) });
					frameToken = framePool.FrameArrived(
						[this](winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& a_pool,
							winrt::Windows::Foundation::IInspectable const&) {
							OnFrameArrived(a_pool);
						});
					captureSession = framePool.CreateCaptureSession(captureItem);
					try { captureSession.IsCursorCaptureEnabled(false); }
					catch (const winrt::hresult_error& a_error) {
						log.Warn(std::format("cursor capture control unavailable: {}", ToUtf8(a_error.message())));
					}
					ApplyCaptureCadence();
					captureSession.StartCapture();
					return true;
				} catch (const winrt::hresult_error& a_error) {
					FailHost("capture-setup", a_error.code(), ToUtf8(a_error.message()));
					return false;
				}
			}

			void StopCapture(bool a_trimGraphics)
			{
				captureClosing = true;
				idleCaptureStopAt = 0;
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
				captureStarted = false;
				pendingCapture.Reset();
				pendingCaptureEpoch.reset();
				if (a_trimGraphics) TrimGraphicsMemory();
			}

			void OnFrameArrived(const winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool& a_pool)
			{
				if (quit.load() || captureClosing || !framePool || a_pool != framePool) return;
#ifdef OSFUI_PROFILE_TRACE
				auto* trace = captureTrace.Begin("capture", presentationEpoch);
				CaptureTrace::Finish finish{ trace };
#endif
				try {
					const auto framePresentationEpoch = presentationEpoch;
					const auto capturedFrame = a_pool.TryGetNextFrame();
#ifdef OSFUI_PROFILE_TRACE
					if (trace) {
						trace->acquired = CaptureTrace::Now();
						if (capturedFrame) trace->sourceTime = capturedFrame.SystemRelativeTime().count();
					}
#endif
					if (!capturedFrame) return;
					// Drain captures while hidden so the WGC pool stays current.
					if (captureVisibility.presentedViews == 0) {
#ifdef OSFUI_PROFILE_TRACE
						if (trace) trace->outcome = "hidden";
#endif
						return;
					}
					if (!captureOpening.view.empty() &&
						(framePresentationEpoch != captureOpening.epoch || AnyRevealPending())) {
#ifdef OSFUI_PROFILE_TRACE
						if (trace) trace->outcome = "reveal";
#endif
						return;
					}
					auto access = capturedFrame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
					ComPtr<ID3D11Texture2D> source;
					winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&source)));
					D3D11_TEXTURE2D_DESC desc{};
					source->GetDesc(&desc);
#ifdef OSFUI_PROFILE_TRACE
					PublishFrame(source.Get(), desc.Width, desc.Height, framePresentationEpoch, trace);
#else
					PublishFrame(source.Get(), desc.Width, desc.Height, framePresentationEpoch);
#endif
					captureCallbackFailures = 0;
				} catch (const winrt::hresult_error& a_error) {
#ifdef OSFUI_PROFILE_TRACE
					if (trace) trace->outcome = "error";
#endif
					// Preserve 2.0's tolerance of an isolated callback error. Device loss
					// needs immediate recovery; persistent unknown failures still surface.
					if (!osfui::browser::IsRetryableFailure("capture-frame", static_cast<std::uint32_t>(a_error.code().value)) &&
						++captureCallbackFailures < 3) {
						log.Warn(std::format("dropping capture frame after callback error ({}/3): {}", captureCallbackFailures, ToUtf8(a_error.message())));
						return;
					}
					FailHost("capture-frame", a_error.code(),
						std::format("capture callback failed: {}", ToUtf8(a_error.message())));
				}
			}
