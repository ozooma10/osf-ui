#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#include "Core/StringUtil.h"
#include "Views/Dev/DevViewFiles.h"

namespace OSFUI
{
	// Host log levels: 0 info, 1 warning, 2+ error.
	void LogBrowserHostLine(int a_level, const std::string& a_text);

	// Owns browser-host paths, USVFS view cache/dev-mirror preparation,
	// helper executable staging, runtime-copy pruning, and launch diagnostics.
	class BrowserHostEnvironment
	{
	public:
		bool Initialize(const std::filesystem::path& a_dataDir,
			std::string_view a_instanceName, bool a_devMode);

		// Runtime-thread call: prepare files asynchronously once per session.
		void PrepareViewFiles();
		// Worker-thread call: wait for view-file preparation before launching.
		bool WaitForViewFiles();
		// Recovery call: clear a failed preparation so the next start retries it.
		void ResetFailedViewFilesPreparation();
		// Refresh a single mod folder in the USVFS developer mirror before navigation.
		DevViewFiles::RefreshResult RefreshModFiles(std::string_view a_mod, bool a_initial = false);

		// Worker-thread call: stage browser host and broker executables once per process.
		bool PrepareHelpers();
		// Worker-thread call after verified hello: prune old runtime copies once per process.
		void StartRuntimeCopiesPruneOnce();
		// Worker-thread call after connect/hello failure: log exe, elevation, process, and log tail diagnostics.
		void LogStartFailureDiagnostics(std::filesystem::file_time_type a_launchTime) const;

		// Owner teardown after transport worker has joined.
		void Shutdown();

		const std::filesystem::path& MappedViewsRoot() const { return m_mappedViewsRoot; }
		const std::filesystem::path& MappedLegacyViewsRoot() const { return m_mappedLegacyViewsRoot; }
		const std::filesystem::path& UserData() const { return m_userData; }
		const std::filesystem::path& BrowserHostLog() const { return m_browserHostLog; }
		const std::filesystem::path& BrowserHostExe() const { return m_browserHostExe; }
		const std::filesystem::path& BrowserBrokerExe() const { return m_browserBrokerExe; }

	private:
		bool ResolveMappedViewsRoot(std::chrono::steady_clock::time_point a_requested);

		std::filesystem::path m_dataDir;
		std::string           m_instanceName;
		bool                  m_devMode{ false };

		std::filesystem::path m_viewsRoot;
		std::filesystem::path m_mappedViewsRoot;
		std::filesystem::path m_legacyViewsRoot;
		std::filesystem::path m_mappedLegacyViewsRoot;
		std::filesystem::path m_userData;
		std::filesystem::path m_browserHostExeSource;
		std::filesystem::path m_browserHostExe;
		std::filesystem::path m_browserBrokerExe;
		std::filesystem::path m_browserHostLog;

		bool                     m_usesDevViewsMirror{ false };
		std::unordered_map<std::string, std::uint64_t, StringUtil::FoldedHash, StringUtil::FoldedEqual> m_mirroredModFingerprints;
		std::shared_future<bool> m_viewFilesPreparation;
		std::jthread             m_runtimeCopiesPrune;

		// Shared across surface hosts in this process.
		inline static std::mutex s_viewsMirrorMutex;
		inline static std::mutex s_helpersMutex;
		inline static std::optional<std::pair<std::filesystem::path, std::filesystem::path>> s_stagedHelpers;
		inline static std::atomic_bool s_runtimeCopiesPruneStarted{ false };
	};
}
