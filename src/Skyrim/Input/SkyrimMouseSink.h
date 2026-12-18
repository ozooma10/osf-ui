#pragma once

namespace OSFUI
{
	// Bridges Skyrim BSInputDeviceManager mouse events (DirectInput exclusive mode) into Runtime.
	namespace SkyrimMouseSink
	{
		bool Install();
		[[nodiscard]] bool SawDirectInputMouse() noexcept;
	}
}
