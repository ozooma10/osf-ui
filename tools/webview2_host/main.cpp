#include "HostApp.h"

#include <shellapi.h>
#include <string>
#include <vector>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	int argc = 0;
	LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	if (!argv) {
		return 1;
	}

	osfui::webview2::HostOptions options;
	for (int i = 1; i < argc; ++i) {
		const std::wstring_view arg(argv[i]);
		if (arg.starts_with(L"--pipe=")) {
			options.pipeName = std::wstring(arg.substr(7));
		} else if (arg.starts_with(L"--game-pid=")) {
			options.gamePid = static_cast<std::uint32_t>(std::wcstoul(arg.substr(11).data(), nullptr, 10));
#ifdef OSFUI_PROFILE_TRACE
		} else if (arg == L"--trace-bridge") {
			options.traceBridge = true;
#endif
		} else if (arg.starts_with(L"--log=")) {
			options.logFile = std::filesystem::path(std::wstring(arg.substr(6)));
		}
	}
	::LocalFree(argv);

	if (options.pipeName.empty() || options.gamePid == 0) {
		return 1;
	}
	return osfui::webview2::RunHost(options);
}
