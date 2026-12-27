#include "check.h"

#include "BrowserMessages.h"
#include "BrowserTextureRing.h"
#include "Skyrim/Composite/D3D11Submission.h"
#include "Core/Json.h"
#include "Render/SharedFrameConsumer.h"
#include "Skyrim/Composite/D3D11OverlayRenderer.h"

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOGDI
#	define NOGDI
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3d11on12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using OSFUI::SharedFrameConsumer;
using OSFUI::SharedRingDesc;
using OSFUI::Skyrim::ActiveTransport;
using OSFUI::Skyrim::D3D11OverlayRenderer;
using osfui::browser::TextureRing;
namespace msg = osfui::browser::msg;

namespace
{
	struct WarpDevice
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11Device5> device5;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11DeviceContext4> context4;
		LUID luid{};

		bool Create()
		{
			const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
			if (FAILED(::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
					D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
					&device, nullptr, &context))) {
				return false;
			}
			if (FAILED(device.As(&device5)) || FAILED(context.As(&context4))) return false;
			ComPtr<IDXGIDevice> dxgi;
			ComPtr<IDXGIAdapter> adapter;
			DXGI_ADAPTER_DESC desc{};
			if (SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc))) {
				luid = desc.AdapterLuid;
			}
			return true;
		}
	};

	void FillSolidBgra(ID3D11Device* a_dev, ID3D11DeviceContext* a_ctx, ID3D11Texture2D* a_dst,
		std::uint32_t a_w, std::uint32_t a_h, std::uint8_t a_b, std::uint8_t a_g, std::uint8_t a_r, std::uint8_t a_a)
	{
		std::vector<std::uint8_t> pixels(static_cast<std::size_t>(a_w) * a_h * 4u);
		for (std::size_t i = 0; i < pixels.size(); i += 4) {
			pixels[i + 0] = a_b;
			pixels[i + 1] = a_g;
			pixels[i + 2] = a_r;
			pixels[i + 3] = a_a;
		}
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = a_w;
		desc.Height = a_h;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_IMMUTABLE;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA init{ pixels.data(), a_w * 4u, 0 };
		ComPtr<ID3D11Texture2D> src;
		CHECK(SUCCEEDED(a_dev->CreateTexture2D(&desc, &init, &src)));
		a_ctx->CopyResource(a_dst, src.Get());
	}

	std::array<std::uint8_t, 4> ReadPixelBytes(ID3D11Device* a_dev, ID3D11DeviceContext* a_ctx, ID3D11Texture2D* a_rt)
	{
		D3D11_TEXTURE2D_DESC desc{};
		a_rt->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.MiscFlags = 0;
		ComPtr<ID3D11Texture2D> staging;
		CHECK(SUCCEEDED(a_dev->CreateTexture2D(&desc, nullptr, &staging)));
		a_ctx->CopyResource(staging.Get(), a_rt);
		a_ctx->Flush();

		D3D11_MAPPED_SUBRESOURCE mapped{};
		CHECK(SUCCEEDED(a_ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
		const auto* px = static_cast<const std::uint8_t*>(mapped.pData);
		const std::array<std::uint8_t, 4> out{ px[0], px[1], px[2], px[3] };
		a_ctx->Unmap(staging.Get(), 0);
		return out;
	}

	void WireRingToConsumer(TextureRing& a_ring, WarpDevice& a_producer, SharedFrameConsumer& a_consumer,
		TextureRing::Transport a_transport, std::uint32_t& a_lastSlot, std::uint64_t& a_lastSerial)
	{
		a_ring.Attach(a_producer.device5, a_producer.context4, ::GetCurrentProcess(), a_producer.luid,
			[&](std::string a_wire, std::unique_ptr<osfui::browser::PipeWriter::HandleBatch> a_handles) {
				const auto parsed = OSFUI::Json::Parse(a_wire);
				CHECK(parsed.has_value());
				const auto type = OSFUI::Json::Get(*parsed, "type", "");
				if (type == msg::Textures::kType) {
					const auto t = msg::FromJson<msg::Textures>(*parsed);
					SharedRingDesc ring{};
					ring.width = t.width;
					ring.height = t.height;
					ring.adapterLuidLow = t.adapterLuidLow;
					ring.adapterLuidHigh = t.adapterLuidHigh;
					if (t.sharedMemory != 0) {
						ring.sharedMemory = reinterpret_cast<void*>(static_cast<std::uintptr_t>(t.sharedMemory));
						ring.slotCount = t.slotCount;
						ring.rowPitch = t.rowPitch;
						ring.slotBytes = t.slotBytes;
					} else {
						ring.slotCount = static_cast<std::uint32_t>(t.slots.size());
						for (std::size_t i = 0; i < t.slots.size(); ++i) {
							ring.slotHandles[i] = reinterpret_cast<void*>(static_cast<std::uintptr_t>(t.slots[i]));
						}
						ring.produceFence = reinterpret_cast<void*>(static_cast<std::uintptr_t>(t.produceFence));
					}
					if (a_handles) a_handles->Release();
					a_consumer.AnnounceRing(ring);
				} else if (type == msg::Frame::kType) {
					const auto f = msg::FromJson<msg::Frame>(*parsed);
					a_lastSlot = f.slot;
					a_lastSerial = f.serial;
					(void)a_consumer.Publish(f.slot, f.serial, f.width, f.height, f.presentationEpoch, f.complete);
				}
				return true;
			}, a_transport);
	}

	void TestCompositeTransport(TextureRing::Transport a_transport, ActiveTransport a_rendererMode, bool a_failImport = false)
	{
		WarpDevice producer;
		WarpDevice consumerDev;
		CHECK(producer.Create());
		CHECK(consumerDev.Create());

		auto consumer = std::make_shared<SharedFrameConsumer>();
		consumer->SetPresentation(1, true);
		D3D11OverlayRenderer renderer(consumer);
		CHECK(renderer.Initialize(consumerDev.device.Get(), consumerDev.context.Get(), a_rendererMode));
		renderer.SetVisible(true);

		TextureRing ring;
		std::uint32_t lastSlot = 0;
		std::uint64_t lastSerial = 0;
		WireRingToConsumer(ring, producer, *consumer, a_transport, lastSlot, lastSerial);

		constexpr std::uint32_t kW = 16;
		constexpr std::uint32_t kH = 16;
		CHECK(!ring.Ensure(kW, kH).has_value());
		const auto slot = ring.Acquire();
		CHECK(slot.has_value());

		// Premultiplied BGRA source: R=120, G=60, B=30, A=128 (~0.502).
		FillSolidBgra(producer.device.Get(), producer.context.Get(), ring.Texture(*slot), kW, kH, 30, 60, 120, 128);
		CHECK(!ring.Publish(*slot, 1, true).has_value());
		if (a_failImport) {
			// All slots may already be waiting for acknowledgments by the time
			// the host receives the fallback command. A static page won't repaint.
			for (std::uint32_t i = 1; i < osfui::browser::kRingSlots; ++i) {
				const auto next = ring.Acquire();
				CHECK(next);
				producer.context->CopyResource(ring.Texture(*next), ring.Latest());
				CHECK(!ring.Publish(*next, 1, true));
			}
			CHECK(!ring.Acquire());
			auto gpu = consumer->TakeRingIfIdle();
			CHECK(gpu && !gpu->IsSharedMemory());
			::CloseHandle(gpu->produceFence);
			gpu->produceFence = nullptr;
			consumer->AnnounceRing(*gpu);
			renderer.Update();
			CHECK(consumer->TakeSharedMemoryRequest());
			CHECK(!consumer->TakeSharedMemoryRequest());
			const auto serial = ring.Serial();
			CHECK(!ring.SwitchToSharedMemory());
			CHECK(!ring.SwitchToSharedMemory());
			CHECK(ring.Serial() == serial + 1);
			CHECK(ring.TransportMode() == TextureRing::Transport::SharedMemory);
		}

		// Target RGBA8 cleared to (R=100, G=200, B=50, A=255).
		D3D11_TEXTURE2D_DESC rtDesc{};
		rtDesc.Width = kW;
		rtDesc.Height = kH;
		rtDesc.MipLevels = 1;
		rtDesc.ArraySize = 1;
		rtDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		rtDesc.SampleDesc.Count = 1;
		rtDesc.Usage = D3D11_USAGE_DEFAULT;
		rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
		ComPtr<ID3D11Texture2D> rtTex;
		ComPtr<ID3D11RenderTargetView> rtv;
		CHECK(SUCCEEDED(consumerDev.device->CreateTexture2D(&rtDesc, nullptr, &rtTex)));
		CHECK(SUCCEEDED(consumerDev.device->CreateRenderTargetView(rtTex.Get(), nullptr, &rtv)));

		const float clearColor[4]{ 100.0f / 255.0f, 200.0f / 255.0f, 50.0f / 255.0f, 1.0f };
		consumerDev.context->ClearRenderTargetView(rtv.Get(), clearColor);

		// A game predicate with no samples would discard the overlay draw. Preserve
		// the predicate and an output UAV alongside the other game bindings.
		ComPtr<ID3D11Predicate> predicate;
		const D3D11_QUERY_DESC query{ D3D11_QUERY_OCCLUSION_PREDICATE, 0 };
		CHECK(SUCCEEDED(consumerDev.device->CreatePredicate(&query, &predicate)));
		consumerDev.context->Begin(predicate.Get());
		consumerDev.context->End(predicate.Get());
		consumerDev.context->SetPredication(predicate.Get(), FALSE);

		auto uavDesc = rtDesc;
		uavDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		ComPtr<ID3D11Texture2D> output;
		ComPtr<ID3D11UnorderedAccessView> uav;
		CHECK(SUCCEEDED(consumerDev.device->CreateTexture2D(&uavDesc, nullptr, &output)));
		CHECK(SUCCEEDED(consumerDev.device->CreateUnorderedAccessView(output.Get(), nullptr, &uav)));
		const UINT uavSlot = consumerDev.device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? 12 : 1;
		consumerDev.context->OMSetRenderTargetsAndUnorderedAccessViews(
			1, rtv.GetAddressOf(), nullptr, uavSlot, 1, uav.GetAddressOf(), nullptr);
		const D3D11_VIEWPORT sentinelVp{ 1.0f, 2.0f, 7.0f, 9.0f, 0.0f, 1.0f };
		consumerDev.context->RSSetViewports(1, &sentinelVp);
		consumerDev.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);

		renderer.Update();
		CHECK(renderer.Composite(rtv.Get(), kW, kH));
		CHECK(renderer.ActiveMode() == (a_failImport ? ActiveTransport::SharedMemory : a_rendererMode));

		// Verify state guard restoration before lifting predication for readback.
		ComPtr<ID3D11Predicate> restoredPredicate;
		BOOL predicateValue = TRUE;
		consumerDev.context->GetPredication(&restoredPredicate, &predicateValue);
		CHECK(restoredPredicate.Get() == predicate.Get() && predicateValue == FALSE);
		consumerDev.context->SetPredication(nullptr, FALSE);
		ComPtr<ID3D11UnorderedAccessView> restoredUav;
		ComPtr<ID3D11RenderTargetView> restoredRtv;
		consumerDev.context->OMGetRenderTargetsAndUnorderedAccessViews(
			1, &restoredRtv, nullptr, uavSlot, 1, &restoredUav);
		CHECK(restoredRtv.Get() == rtv.Get() && restoredUav.Get() == uav.Get());
		consumerDev.context->OMSetRenderTargets(0, nullptr, nullptr);
		D3D11_VIEWPORT restoredVp{};
		UINT vpCount = 1;
		consumerDev.context->RSGetViewports(&vpCount, &restoredVp);
		CHECK(vpCount == 1 && restoredVp.TopLeftX == 1.0f && restoredVp.Width == 7.0f);
		D3D11_PRIMITIVE_TOPOLOGY restoredTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
		consumerDev.context->IAGetPrimitiveTopology(&restoredTopo);
		CHECK(restoredTopo == D3D11_PRIMITIVE_TOPOLOGY_LINELIST);

		// Verify exact premultiplied-over blend: out = src + dst * (1 - 128/255).
		const auto px = ReadPixelBytes(consumerDev.device.Get(), consumerDev.context.Get(), rtTex.Get());
		const double invA = 1.0 - (128.0 / 255.0);
		const int expectR = static_cast<int>(std::lround(120.0 + 100.0 * invA));
		const int expectG = static_cast<int>(std::lround(60.0 + 200.0 * invA));
		const int expectB = static_cast<int>(std::lround(30.0 + 50.0 * invA));
		CHECK(std::abs(static_cast<int>(px[0]) - expectR) <= 2);
		CHECK(std::abs(static_cast<int>(px[1]) - expectG) <= 2);
		CHECK(std::abs(static_cast<int>(px[2]) - expectB) <= 2);
		CHECK(px[3] >= 253);

		// Flush and verify retirement releases ring reads cleanly.
		consumerDev.context->Flush();
		for (int i = 0; i < 100 && consumer->HasReads(); ++i) {
			renderer.Update();
			::Sleep(1);
		}
		CHECK(!consumer->HasReads());
		ring.Acknowledge(lastSlot, lastSerial);
		renderer.Shutdown();
	}

	// Exercise the CS presentation contract without loading Skyrim. The DX12
	// translation layer exposes a stable wrapped target. HDR/FG can redirect
	// only the framebuffer RTV to a separate premultiplied RGBA8 layer.
	void TestCommunityShadersOn12(TextureRing::Transport transport)
	{
		ComPtr<IDXGIFactory4> factory;
		ComPtr<IDXGIAdapter> adapter;
		ComPtr<ID3D12Device> dx12;
		ComPtr<ID3D12CommandQueue> queue;
		const D3D12_COMMAND_QUEUE_DESC queueDesc{};
		CHECK(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
		CHECK(factory && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))));
		CHECK(adapter && SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dx12))));
		CHECK(dx12 && SUCCEEDED(dx12->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue))));
		if (!queue) return;
		IUnknown* queues[]{ queue.Get() };
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11On12Device> on12;
		CHECK(SUCCEEDED(D3D11On12CreateDevice(dx12.Get(), D3D11_CREATE_DEVICE_BGRA_SUPPORT,
			nullptr, 0, queues, 1, 0, &device, &context, nullptr)));
		CHECK(device && SUCCEEDED(device.As(&on12)));
		if (!on12) return;

		constexpr UINT kSize = 16;
		D3D12_HEAP_PROPERTIES heap{};
		heap.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = desc.Height = kSize;
		desc.DepthOrArraySize = desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		ComPtr<ID3D12Resource> scene12;
		CHECK(SUCCEEDED(dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
			D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&scene12))));
		const D3D11_RESOURCE_FLAGS flags{ D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE };
		ComPtr<ID3D11Texture2D> scene;
		ComPtr<ID3D11RenderTargetView> sceneView;
		CHECK(scene12 && SUCCEEDED(on12->CreateWrappedResource(scene12.Get(), &flags,
			D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE, IID_PPV_ARGS(&scene))));
		CHECK(scene && SUCCEEDED(device->CreateRenderTargetView(scene.Get(), nullptr, &sceneView)));
		if (!sceneView) return;
		WarpDevice producer;
		const bool created = producer.Create();
		CHECK(created);
		if (!created) return;
		auto frames = std::make_shared<SharedFrameConsumer>();
		frames->SetPresentation(1, true);
		D3D11OverlayRenderer renderer(frames);
		const auto mode = transport == TextureRing::Transport::SharedGpu ?
			ActiveTransport::NativeD3D11 : ActiveTransport::SharedMemory;
		CHECK(renderer.Initialize(device.Get(), context.Get(), mode));
		renderer.SetVisible(true);
		TextureRing ring;
		std::uint32_t slotIndex{};
		std::uint64_t serial{};
		WireRingToConsumer(ring, producer, *frames, transport, slotIndex, serial);
		CHECK(!ring.Ensure(kSize, kSize));
		const auto slot = ring.Acquire();
		CHECK(slot);
		if (!slot) return;
		FillSolidBgra(producer.device.Get(), producer.context.Get(), ring.Texture(*slot), kSize, kSize, 30, 60, 120, 128);
		CHECK(!ring.Publish(*slot, 1, true));
		renderer.Update();
		// Drivers without cross-API fence sharing must still display a static page.
		if (frames->TakeSharedMemoryRequest()) {
			CHECK(transport == TextureRing::Transport::SharedGpu);
			CHECK(!ring.SwitchToSharedMemory());
			renderer.Update();
			CHECK(renderer.ActiveMode() == ActiveTransport::SharedMemory);
		} else {
			CHECK(renderer.ActiveMode() == mode);
		}
		for (int i = 0; i < 100 && !renderer.RevealFrameReady(kSize, kSize); ++i) ::Sleep(1);
		CHECK(renderer.RevealFrameReady(kSize, kSize));

		auto makeView = [](ID3D11Device& owner, UINT size, DXGI_FORMAT format) {
			D3D11_TEXTURE2D_DESC spec{};
			spec.Width = spec.Height = size;
			spec.MipLevels = spec.ArraySize = spec.SampleDesc.Count = 1;
			spec.Format = format;
			spec.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			ComPtr<ID3D11Texture2D> texture;
			ComPtr<ID3D11RenderTargetView> view;
			CHECK(SUCCEEDED(owner.CreateTexture2D(&spec, nullptr, &texture)));
			CHECK(texture && SUCCEEDED(owner.CreateRenderTargetView(texture.Get(), nullptr, &view)));
			return std::pair{ texture, view };
		};
		const auto [ui, uiView] = makeView(*device.Get(), kSize, DXGI_FORMAT_R8G8B8A8_UNORM);
		const auto [nextUI, nextView] = makeView(*device.Get(), kSize, DXGI_FORMAT_R8G8B8A8_UNORM);
		if (!uiView || !nextView) return;
		constexpr float kClear[4]{};
		constexpr std::array<std::uint8_t, 4> kBlank{};
		constexpr std::array<std::uint8_t, 4> kOverlay{ 120, 60, 30, 128 };
		const auto read = [&](ID3D11Texture2D* texture) {
			return ReadPixelBytes(device.Get(), context.Get(), texture);
		};
		const auto draw = [&](ID3D11RenderTargetView* view) {
			context->ClearRenderTargetView(sceneView.Get(), kClear);
			CHECK(renderer.Composite(sceneView.Get(), kSize, kSize, view));
		};

		// Generation on: the scene stays HUD-free and UI alpha is preserved exactly.
		ID3D11Resource* wrapped[]{ scene.Get() };
		on12->AcquireWrappedResources(wrapped, 1);
		context->ClearRenderTargetView(uiView.Get(), kClear);
		draw(uiView.Get());
		CHECK(read(ui.Get()) == kOverlay);
		CHECK(read(scene.Get()) == kBlank);

		// Pause, resize, an unrelated device and an HDR scene must never reuse
		// the previous UI target. The normal back buffer is still drawable.
		const auto oldSize = makeView(*device.Get(), kSize / 2, DXGI_FORMAT_R8G8B8A8_UNORM);
		const auto other = makeView(*producer.device.Get(), kSize, DXGI_FORMAT_R8G8B8A8_UNORM);
		const auto hdr = makeView(*device.Get(), kSize, DXGI_FORMAT_R16G16B16A16_FLOAT);
		const std::array<ID3D11RenderTargetView*, 5> fallbackViews{
			nullptr, sceneView.Get(), oldSize.second.Get(), other.second.Get(), hdr.second.Get()
		};
		for (auto* view : fallbackViews) {
			draw(view);
			CHECK(read(scene.Get()) != kBlank);
		}

		// Resume on a replacement layer, with existing translucent vanilla UI.
		constexpr float kVanilla[4]{ 0, 64.f / 255.f, 0, 128.f / 255.f };
		context->ClearRenderTargetView(nextView.Get(), kVanilla);
		draw(nextView.Get());
		const auto blended = read(nextUI.Get());
		CHECK(blended[0] == 120 && blended[1] == 92 && blended[2] == 30 && blended[3] == 192);
		CHECK(read(ui.Get()) == kOverlay);
		CHECK(read(scene.Get()) == kBlank);
		on12->ReleaseWrappedResources(wrapped, 1);
		context->Flush();
		renderer.Update();
		CHECK(!frames->HasReads());
		ring.Acknowledge(slotIndex, serial);
		CHECK(SUCCEEDED(dx12->GetDeviceRemovedReason()));
	}

	void TestFailedSignalRetiresViaQueries()
	{
		WarpDevice dev;
		CHECK(dev.Create());
		OSFUI::Skyrim::ReadRetirement markers;
		markers.Initialize(dev.device5.Get(), dev.context4.Get());
		CHECK(markers.UsesFence());
		int signals = 0;
		const auto signal = [&](ID3D11Fence* fence, std::uint64_t value) {
			++signals;
			return value == 1 ? dev.context4->Signal(fence, value) : E_FAIL;
		};
		for (std::uint64_t value = 1; value <= 8; ++value) {
			markers.Submit(dev.device.Get(), dev.context.Get(), value, signal);
		}
		CHECK(!markers.UsesFence() && signals == 2);
		dev.context->Flush();
		std::uint64_t completed{};
		for (int i = 0; i < 100 && completed < 8; ++i) {
			completed = markers.Poll(dev.device.Get(), dev.context.Get());
			if (completed < 8) ::Sleep(1);
		}
		CHECK(completed == 8);
		OSFUI::Skyrim::ReadRetirement legacy;
		legacy.Initialize(dev.device5.Get(), nullptr);
		CHECK(!legacy.UsesFence());
	}

	void TestFallbackSignalOnInvalidSharedHandle()
	{
		WarpDevice dev;
		CHECK(dev.Create());

		auto consumer = std::make_shared<SharedFrameConsumer>();
		std::string fallbackReason;
		D3D11OverlayRenderer renderer(consumer, [&](std::string_view a_reason) {
			fallbackReason = std::string(a_reason);
			(void)renderer.ActiveMode();  // Callback can safely reacquire the draw lock.
		});
		CHECK(renderer.Initialize(dev.device.Get(), dev.context.Get(), ActiveTransport::NativeD3D11));

		// Announce a ring with invalid handles to trigger automatic SharedMemory fallback notification.
		SharedRingDesc bogus{};
		bogus.width = 16;
		bogus.height = 16;
		bogus.slotCount = 1;
		bogus.slotHandles[0] = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x1234));
		bogus.produceFence = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x5678));
		consumer->AnnounceRing(bogus);

		renderer.Update();
		CHECK(!fallbackReason.empty());
		CHECK(consumer->TakeSharedMemoryRequest());
		CHECK(!consumer->TakeRingFailure());

		// A valid descriptor can still fail MapViewOfFile. The host already
		// downgraded, so requesting the same transport again cannot recover.
		consumer->SetPresentation(1, true);
		renderer.SetVisible(true);
		consumer->BeginPreparation();
		SharedRingDesc replacement{};
		replacement.width = replacement.height = 16;
		replacement.slotCount = 3;
		replacement.slotBytes = 1024;
		replacement.rowPitch = 64;
		HANDLE mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 3072, nullptr);
		CHECK(mapping);
		CHECK(::DuplicateHandle(::GetCurrentProcess(), mapping, ::GetCurrentProcess(),
			&replacement.sharedMemory, SECTION_QUERY, FALSE, 0));
		CHECK(replacement.HasValidSharedMemoryLayout());
		consumer->AnnounceRing(replacement);
		using Result = OSFUI::SharedFrameState::PublishResult;
		CHECK(consumer->Publish(0, 42, 16, 16, 1) == Result::Accepted);
		const auto failed = consumer->Latest();
		CHECK(failed.has_value());
		const auto failedGeneration = failed.value_or(OSFUI::FrameBufferView{}).ringGeneration;
		renderer.Update();
		CHECK(!consumer->Latest() && !renderer.PreparedFrameReady(16, 16));
		CHECK(!renderer.RevealFrameReady(16, 16));
		CHECK(!consumer->TakeSharedMemoryRequest());
		CHECK(consumer->TakeRingFailure());
		CHECK(consumer->Publish(1, 43, 16, 16, 1) == Result::Discarded);
		renderer.Update();
		CHECK(!consumer->TakeRingFailure());

		// A fresh host can present again. A late failure for the old ring must
		// never invalidate a replacement or restart the new host.
		consumer->Disconnect();
		replacement.sharedMemory = mapping;
		consumer->AnnounceRing(replacement);
		CHECK(consumer->Publish(0, 1, 16, 16, 1) == Result::Accepted);
		consumer->ReportRingFailure(failedGeneration);
		renderer.Update();
		CHECK(consumer->Latest() && renderer.PreparedFrameReady(16, 16));
		CHECK(renderer.RevealFrameReady(16, 16));
		CHECK(!consumer->TakeRingFailure());
		consumer->EndPreparation(true);
		renderer.Shutdown();
	}
}

int main()
{
	TestCompositeTransport(TextureRing::Transport::SharedMemory, ActiveTransport::SharedMemory);
	TestCompositeTransport(TextureRing::Transport::SharedGpu, ActiveTransport::NativeD3D11);
	TestCompositeTransport(TextureRing::Transport::SharedGpu, ActiveTransport::NativeD3D11, true);
	TestCommunityShadersOn12(TextureRing::Transport::SharedGpu);
	TestCommunityShadersOn12(TextureRing::Transport::SharedMemory);
	TestFailedSignalRetiresViaQueries();
	TestFallbackSignalOnInvalidSharedHandle();
	using namespace OSFUI::Skyrim;
	CHECK(RetirementStatus(S_OK, FALSE) == QueryStatus::Pending);
	CHECK(RetirementStatus(S_FALSE, TRUE) == QueryStatus::Pending);
	CHECK(RetirementStatus(DXGI_ERROR_DEVICE_REMOVED, TRUE) == QueryStatus::Failed);
	CHECK(RetirementStatus(S_OK, TRUE) == QueryStatus::Completed);
	auto* game = reinterpret_cast<IDXGISwapChain*>(1ull);
	auto* other = reinterpret_cast<IDXGISwapChain*>(2ull);
	CHECK(IsGamePresent(game, game, 0));
	CHECK(!IsGamePresent(game, game, DXGI_PRESENT_TEST));
	CHECK(!IsGamePresent(game, other, 0));
	std::printf("skyrim_d3d11_overlay_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
