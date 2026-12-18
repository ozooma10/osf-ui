#pragma once

#include "Skyrim/Input/InputPolicy.h"

namespace OSFUI
{
	// Bridges Skyrim BSInputDeviceManager mouse events (DirectInput exclusive mode) into Runtime.
	namespace SkyrimMouseSink
	{
		bool Install();
		inline Skyrim::MouseRoute route;
	}
}
