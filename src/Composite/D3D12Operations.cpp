#include "Composite/D3D12Operations.h"

namespace OSFUI
{
	HRESULT CreateCompletionFence(ID3D12Device* a_device, ID3D12Fence** a_fence)
	{
		return a_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(a_fence));
	}

	HRESULT SignalCompletion(ID3D12CommandQueue* a_queue, ID3D12Fence* a_fence, UINT64 a_value)
	{
		return a_queue->Signal(a_fence, a_value);
	}

	HRESULT CreateFullscreenHeap(ID3D12Device* a_device, const D3D12_DESCRIPTOR_HEAP_DESC& a_desc, ID3D12DescriptorHeap** a_heap)
	{
		return a_device->CreateDescriptorHeap(&a_desc, IID_PPV_ARGS(a_heap));
	}

	HRESULT CreateFullscreenTexture(ID3D12Device* a_device, const D3D12_HEAP_PROPERTIES& a_heap,
		const D3D12_RESOURCE_DESC& a_desc, ID3D12Resource** a_texture)
	{
		return a_device->CreateCommittedResource(&a_heap, D3D12_HEAP_FLAG_NONE, &a_desc,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(a_texture));
	}
}
