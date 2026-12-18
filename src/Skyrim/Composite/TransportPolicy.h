#pragma once

#include <string_view>

#include "Core/StringUtil.h"

namespace OSFUI::Skyrim
{
	enum class TransportPreference
	{
		Auto,
		NativeD3D11,
		DxvkVulkanInterop,
		SharedMemory,
	};

	enum class ActiveTransport
	{
		NativeD3D11,
		DxvkVulkanInterop,
		SharedMemory,
	};

	struct TransportProbe
	{
		bool dxvkDetected{ false };
		bool dxvkVulkanInteropReady{ false };
		bool runningUnderWine{ false };
		bool fallbackForced{ false };
		bool allowDxvkVulkanInterop{ true };
		TransportPreference preference{ TransportPreference::Auto };
	};

	[[nodiscard]] inline TransportPreference ParseTransportPreference(std::string_view a_value) noexcept
	{
		if (StringUtil::EqualsCaseInsensitiveAscii(a_value, "d3d11") ||
			StringUtil::EqualsCaseInsensitiveAscii(a_value, "native")) {
			return TransportPreference::NativeD3D11;
		}
		if (StringUtil::EqualsCaseInsensitiveAscii(a_value, "dxvk") ||
			StringUtil::EqualsCaseInsensitiveAscii(a_value, "vulkan") ||
			StringUtil::EqualsCaseInsensitiveAscii(a_value, "dxvk-vulkan")) {
			return TransportPreference::DxvkVulkanInterop;
		}
		if (StringUtil::EqualsCaseInsensitiveAscii(a_value, "shared-memory") ||
			StringUtil::EqualsCaseInsensitiveAscii(a_value, "sharedmemory") ||
			StringUtil::EqualsCaseInsensitiveAscii(a_value, "shm")) {
			return TransportPreference::SharedMemory;
		}
		return TransportPreference::Auto;
	}

	[[nodiscard]] inline const char* ActiveTransportName(ActiveTransport a_transport) noexcept
	{
		switch (a_transport) {
			case ActiveTransport::NativeD3D11: return "native-d3d11";
			case ActiveTransport::DxvkVulkanInterop: return "dxvk-vulkan-interop";
			case ActiveTransport::SharedMemory: return "shared-memory";
		}
		return "unknown";
	}

	[[nodiscard]] inline ActiveTransport SelectSkyrimTransport(const TransportProbe& a_probe) noexcept
	{
		if (a_probe.fallbackForced || a_probe.preference == TransportPreference::SharedMemory) {
			return ActiveTransport::SharedMemory;
		}
		if (a_probe.runningUnderWine) {
			// Native Win32 D3D11 NT handles cannot cross Wine's DXVK boundary reliably.
			return ActiveTransport::SharedMemory;
		}
		if (a_probe.preference == TransportPreference::NativeD3D11) {
			return a_probe.dxvkDetected ? ActiveTransport::SharedMemory : ActiveTransport::NativeD3D11;
		}
		if (a_probe.dxvkDetected) {
			if (a_probe.allowDxvkVulkanInterop && a_probe.dxvkVulkanInteropReady) {
				return ActiveTransport::DxvkVulkanInterop;
			}
			return ActiveTransport::SharedMemory;
		}
		return ActiveTransport::NativeD3D11;
	}
}
