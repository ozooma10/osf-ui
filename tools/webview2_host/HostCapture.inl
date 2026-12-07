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
				const std::uint32_t desiredHz = visible ? 60u : 4u;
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
							"WGC cadence -> {} mode, up to {} Hz ({:.3f} ms)",
							visible ? "visible" : "hidden",
							desiredHz,
							std::chrono::duration<double, std::milli>(applied).count()));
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
						captureDevice, DirectXPixelFormat::B8G8R8A8UIntNormalized, 3,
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

			void OnFrameArrived(const winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool& a_pool)
			{
				if (quit.load() || captureClosing) return;
				try {
					const auto framePresentationEpoch = presentationEpoch;
					const auto capturedFrame = a_pool.TryGetNextFrame();
					if (!capturedFrame) return;
					// Drain captures while hidden so the WGC pool stays current.
					if (!captureVisibility.presented) return;
					if (!captureOpening.view.empty() &&
						(framePresentationEpoch != captureOpening.epoch || AnyRevealPending())) return;
					auto access = capturedFrame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
					ComPtr<ID3D11Texture2D> source;
					winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&source)));
					D3D11_TEXTURE2D_DESC desc{};
					source->GetDesc(&desc);
					PublishFrame(source.Get(), desc.Width, desc.Height, framePresentationEpoch);
					captureCallbackFailures = 0;
				} catch (const winrt::hresult_error& a_error) {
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
