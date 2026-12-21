#pragma once

namespace REL
{
	// Desktop WARP tests record commands without installing a hook on the real queue.
	inline void* observedSubmit = nullptr;
	inline bool WriteSafeData(void**, void* function) { observedSubmit = function; return true; }
}
