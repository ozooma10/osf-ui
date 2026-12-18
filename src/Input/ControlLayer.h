#pragma once

namespace OSFUI
{
	// Runtime owns one input layer to block player controls on all devices.
	class ControlLayer
	{
	public:
		// Call every runtime tick; allocates the layer on first use.
		static void Apply(bool a_engage);
#if defined(OSFUI_GAME_SKYRIM)
		// Switch DirectInput keyboard cooperative level at startup before any hotkey is held.
		static void PrepareKeyboardCooperativeLevel();
#endif

	private:
		ControlLayer() = default;
	};
}
