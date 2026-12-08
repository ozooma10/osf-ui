#pragma once

#include <cstddef>

namespace osfui::webview2
{
	struct CaptureVisibility
	{
		std::size_t presentedViews{};
		bool requested{}, complete{ true };

		void AddVisibleView(bool visualRevealed)
		{
			requested = true;
			presentedViews += visualRevealed;
			complete &= visualRevealed;
		}
	};
}
