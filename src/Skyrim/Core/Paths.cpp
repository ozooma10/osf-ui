#include "Core/Paths.h"

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOGDI
#	define NOGDI
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>

#include <string>
#include <vector>

namespace OSFUI::Skyrim
{
	namespace
	{
		std::filesystem::path g_configIniPath;
	}

	const std::filesystem::path& ConfigIniPath()
	{
		return g_configIniPath;
	}
}

namespace OSFUI::Paths
{
	namespace
	{
		std::filesystem::path g_dataDir;
		std::filesystem::path g_prismaViewsDir;

		std::filesystem::path ResolveGameDirectory()
		{
			std::wstring buf(MAX_PATH, L'\0');
			for (;;) {
				const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
				if (len == 0) return std::filesystem::current_path();
				if (len < buf.size()) {
					buf.resize(len);
					return std::filesystem::path(buf).parent_path();
				}
				buf.resize(buf.size() * 2);
			}
		}
	}

	void Initialize()
	{
		const auto gameDir = ResolveGameDirectory();
		const auto pluginsDir = gameDir / "Data" / "SKSE" / "Plugins";
		g_dataDir = pluginsDir / "OSK" / "UI";
		g_prismaViewsDir = gameDir / "Data" / "PrismaUI" / "views";
		Skyrim::g_configIniPath = pluginsDir / "OSKUI.ini";
	}

	const std::filesystem::path& DataDir()
	{
		return g_dataDir;
	}

	std::filesystem::path ViewsDir()
	{
		return g_dataDir / "views";
	}

	std::filesystem::path PrismaViewsDir()
	{
		return g_prismaViewsDir;
	}
}
