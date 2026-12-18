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
		// Keep Skyrim's MenuCursor active while DirectInput exclusive mouse drives the pointer
		// in fullscreen mode; FocusMenu::kUsesCursor lets Skyrim update MenuCursor coordinates.
		g_engaged = a_desired;
		REX::DEBUG("FreeCursor: {}", a_desired ? "engaged (Skyrim MenuCursor)" : "released");
	}
}
