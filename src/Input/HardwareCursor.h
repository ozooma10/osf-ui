#pragma once

#include <cstdint>

namespace OSFUI::HardwareCursor
{
	// Window thread only, except SetSystemCursorId.

	// Center once when capture begins. Foreground changes only toggle visibility and clipping.
	void UpdateCapture(void* a_hwnd, bool a_requested, bool a_foreground);

	// Restores the previous cursor and undoes only our ShowCursor raises and clip.
	void Deactivate();

	[[nodiscard]] bool IsActive();

	// Restore cursor visibility and clipping when the engine changes them.
	void Reassert(void* a_hwnd);

	// On WM_SETCURSOR; caller returns TRUE so the engine doesn't reset it.
	void ApplyShape();

	// Any thread.
	void SetSystemCursorId(std::uint32_t a_id);
}
