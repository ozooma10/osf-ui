#pragma once

#include "D3D12Prologue.h"

namespace OSFUI
{
	// Device operations shared by overlay and fullscreen submission.
	HRESULT CreateCompletionFence(ID3D12Device* a_device, ID3D12Fence** a_fence);
	HRESULT SignalCompletion(ID3D12CommandQueue* a_queue, ID3D12Fence* a_fence, UINT64 a_value);
	HRESULT CreateFullscreenTexture(ID3D12Device* a_device, const D3D12_HEAP_PROPERTIES& a_heap,
		const D3D12_RESOURCE_DESC& a_desc, ID3D12Resource** a_texture);
	HRESULT CreateFullscreenHeap(ID3D12Device* a_device, const D3D12_DESCRIPTOR_HEAP_DESC& a_desc, ID3D12DescriptorHeap** a_heap);
}
