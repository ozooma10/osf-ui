#pragma once

#include <string>

namespace osfui::webview2
{
	// One document-created script, in order: network guard, form controls + bridge (+ the 1.x
	// transport for legacy views), then the developer-mode performance overlay. Empty when any
	// embedded part failed to decode.
	[[nodiscard]] const std::wstring& GetDocumentScript(bool a_legacy, bool a_devMode, bool a_prisma = false);
	[[nodiscard]] const std::wstring& GetFormControlsScript();
}
