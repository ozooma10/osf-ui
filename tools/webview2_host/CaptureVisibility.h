#pragma once

namespace osfui::webview2
{
	struct CaptureVisibility
	{
		bool requested{}, presented{}, complete{ true };

		void AddVisibleView(bool visualRevealed)
		{
			requested = true;
			presented |= visualRevealed;
			complete &= visualRevealed;
		}
	};
}
