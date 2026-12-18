#include "Input/FreeCursor.h"

#include "Core/Log.h"
#include "RE/M/MenuCursor.h"

namespace OSFUI
{
	namespace
	{
		bool g_engaged{ false };
	}

	void FreeCursor::Apply(bool a_desired)
	{
		if (a_desired == g_engaged) return;
		// HardwareCursor shows/shapes the OS cursor; keep Skyrim's Scaleform arrow hidden to avoid double cursors.
		if (auto* cursor = RE::MenuCursor::GetSingleton()) {
			if (a_desired) {
				cursor->SetCursorVisibility(false);
			}
		}
		g_engaged = a_desired;
		REX::DEBUG("FreeCursor: {}", a_desired ? "engaged (OS cursor)" : "released");
	}
}
