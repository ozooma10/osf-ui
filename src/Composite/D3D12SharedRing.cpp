#include "Composite/D3D12SharedRing.h"
#include "Render/SharedFrameConsumer.h"
#include "Win32Util.h"

namespace OSFUI
{
	using osfui::win32::SafeRelease;

	void D3D12SharedRing::Release()
	{
		for (std::size_t i = 0; i < SharedRingDesc::kMaxSlots; ++i) {
			if (uploads[i] && uploadMapped[i]) {
				uploads[i]->Unmap(0, nullptr);
				uploadMapped[i] = nullptr;
			}
			SafeRelease(uploads[i]);
			SafeRelease(slots[i]);
			uploadedSerial[i] = 0;
		}
		if (sharedMemoryView) {
			::UnmapViewOfFile(sharedMemoryView);
			sharedMemoryView = nullptr;
		}
		uploadFootprint = {};
		width = height = rowPitch = 0;
		slotBytes = 0;
		SafeRelease(produceFence);
		slotCount = 0;
		activeGeneration = 0;
	}

	// Tick thread. Lock drawing while replacing SRVs; keep old textures until all GPU reads finish.
	void D3D12SharedRing::AdoptPending(SharedFrameConsumer& a_frames, ID3D12Device* a_device,
		ID3D12DescriptorHeap* a_heap, std::uint32_t a_stride)
	{
		std::scoped_lock ring(drawMutex);
		auto announced = a_frames.TakeRingIfIdle();
		if (!announced) return;
		auto pending = *announced;
		Release();

		auto* dev = a_device;
		bool ok = pending.slotCount > 0 && pending.slotCount <= SharedRingDesc::kMaxSlots;
		HRESULT openHr = ok ? S_OK : E_INVALIDARG;
		const char* openObject = "ring metadata";
		int openSlot = -1;
		const bool isSharedMemory = pending.IsSharedMemory();
		if (ok && isSharedMemory) {
			ok = pending.HasValidSharedMemoryLayout();
			if (!ok) openHr = E_INVALIDARG;
			if (ok) {
				openObject = "shared-memory view";
				const auto totalBytes = static_cast<SIZE_T>(pending.slotBytes * pending.slotCount);
				void* view = ::MapViewOfFile(pending.sharedMemory, FILE_MAP_READ, 0, 0, totalBytes);
				if (!view) {
					openHr = HRESULT_FROM_WIN32(::GetLastError());
					ok = false;
				} else {
					sharedMemoryView = static_cast<const std::byte*>(view);
					width = pending.width;
					height = pending.height;
					rowPitch = pending.rowPitch;
					slotBytes = pending.slotBytes;
				}
			}
			SharedFrameConsumer::CloseHandles(pending);
			if (ok) {
				D3D12_HEAP_PROPERTIES defaultHeap{};
				defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
				defaultHeap.CreationNodeMask = defaultHeap.VisibleNodeMask = 1;
				D3D12_RESOURCE_DESC texDesc{};
				texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
				texDesc.Width = pending.width;
				texDesc.Height = pending.height;
				texDesc.DepthOrArraySize = 1;
				texDesc.MipLevels = 1;
				texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				texDesc.SampleDesc.Count = 1;

				UINT64 uploadBytes = 0;
				dev->GetCopyableFootprints(&texDesc, 0, 1, 0, &uploadFootprint, nullptr, nullptr, &uploadBytes);
				const std::uint64_t minRowBytes = static_cast<std::uint64_t>(pending.width) * 4u;
				const std::uint64_t requiredRowSpan =
					static_cast<std::uint64_t>(pending.height - 1u) * uploadFootprint.Footprint.RowPitch + minRowBytes;
				if (uploadBytes == 0 || uploadBytes == UINT64_MAX ||
					uploadFootprint.Footprint.RowPitch < minRowBytes ||
					uploadFootprint.Offset > uploadBytes ||
					uploadBytes - uploadFootprint.Offset < requiredRowSpan) {
					openObject = "upload footprint";
					openHr = E_FAIL;
					ok = false;
				}
				D3D12_HEAP_PROPERTIES uploadHeap{};
				uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
				uploadHeap.CreationNodeMask = uploadHeap.VisibleNodeMask = 1;
				D3D12_RESOURCE_DESC bufDesc{};
				bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
				bufDesc.Width = uploadBytes;
				bufDesc.Height = 1;
				bufDesc.DepthOrArraySize = 1;
				bufDesc.MipLevels = 1;
				bufDesc.SampleDesc.Count = 1;
				bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
				const D3D12_RANGE noReads{ 0, 0 };

				for (std::size_t i = 0; ok && i < pending.slotCount; ++i) {
					openSlot = static_cast<int>(i);
					openObject = "local texture";
					openHr = dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
						D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
						__uuidof(ID3D12Resource), reinterpret_cast<void**>(&slots[i]));
					ok = SUCCEEDED(openHr);
					if (!ok) break;
					openObject = "upload buffer";
					openHr = dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
						D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
						__uuidof(ID3D12Resource), reinterpret_cast<void**>(&uploads[i]));
					ok = SUCCEEDED(openHr);
					if (!ok) break;
					openObject = "upload buffer map";
					openHr = uploads[i]->Map(0, &noReads, &uploadMapped[i]);
					ok = SUCCEEDED(openHr) && uploadMapped[i] != nullptr;
				}
			}
			if (!ok) {
				REX::ERROR("D3D12Compositor: shared-memory ring setup failed for {} (slot {}, hr=0x{:08X})",
					openObject, openSlot, static_cast<std::uint32_t>(openHr));
				Release();
				a_frames.ReportRingFailure(pending.generation);
				return;
			}
		} else {
			for (std::size_t i = 0; ok && i < pending.slotCount; ++i) {
				openObject = "texture";
				openSlot = static_cast<int>(i);
				if (!pending.slotHandles[i]) {
					openHr = E_HANDLE;
					ok = false;
				} else {
					openHr = dev->OpenSharedHandle(pending.slotHandles[i], __uuidof(ID3D12Resource), reinterpret_cast<void**>(&slots[i]));
					ok = SUCCEEDED(openHr);
				}
			}
			if (ok) {
				openObject = "produce fence";
				openSlot = -1;
				openHr = pending.produceFence ? dev->OpenSharedHandle(pending.produceFence, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&produceFence)) : E_HANDLE;
				ok = SUCCEEDED(openHr);
			}
			SharedFrameConsumer::CloseHandles(pending);
			if (!ok) {
				const auto gameLuid = dev->GetAdapterLuid();
				REX::ERROR("D3D12Compositor: OpenSharedHandle failed for {} (slot {}, hr=0x{:08X}); game adapter LUID 0x{:08X}:0x{:08X}, browser-host adapter LUID 0x{:08X}:0x{:08X}", openObject, openSlot, static_cast<std::uint32_t>(openHr), static_cast<std::uint32_t>(gameLuid.HighPart), gameLuid.LowPart, pending.adapterLuidHigh, pending.adapterLuidLow);
				Release();
				a_frames.ReportRingFailure(pending.generation);
				return;
			}
		}
		slotCount = pending.slotCount;
		for (std::uint32_t i = 0; i < slotCount; ++i) {
			D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			srv.Texture2D.MipLevels = 1;
			const D3D12_CPU_DESCRIPTOR_HANDLE handle{
				a_heap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(i) * a_stride
			};
			dev->CreateShaderResourceView(slots[i], &srv, handle);
		}
		activeGeneration = pending.generation;
		REX::INFO("D3D12Compositor: {} ring adopted ({}x{}, {} slots, generation {})",
			isSharedMemory ? "shared-memory" : "shared", pending.width, pending.height, slotCount, pending.generation);
	}

	bool D3D12SharedRing::RevealFrameReady(const SharedFrameConsumer& a_frames, std::uint32_t a_width, std::uint32_t a_height)
	{
		std::scoped_lock lock(drawMutex);
		if (!IsReady()) return false;
		const auto produced = produceFence ? produceFence->GetCompletedValue() : SharedRingDesc::kSharedMemoryProduced;
		return a_frames.RevealReady(activeGeneration, produced, a_width, a_height);
	}
}
