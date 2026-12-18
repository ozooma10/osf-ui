#include "Render/BrowserHostEnvironment.h"

#include <algorithm>
#include <fstream>
#include <vector>

#include "Core/Log.h"
#include "Core/Utf8Path.h"
#include "Core/Version.h"
#if defined(OSFUI_GAME_SKYRIM)
#	include "Core/Paths.h"
#endif
#include "Render/BrowserBuild.h"
#include "Render/BrowserHostRuntime.h"
#include "Views/Dev/DevViewFiles.h"
#include "Views/ViewCache.h"

#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>
#include <TlHelp32.h>

#include "Win32Util.h"

namespace OSFUI
{
	namespace
	{
		using osfui::win32::ToUtf8;

		std::filesystem::path LocalOsfuiDir()
		{
			// The broker leaves the game's filesystem context. Resolve once so
			// cache, profile and executable paths identify the same files there.
			static const auto root = [] {
				PWSTR value = nullptr;
				if (FAILED(::SHGetKnownFolderPath(
						FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &value))) {
					std::error_code ec;
					const auto temp = std::filesystem::temp_directory_path(ec);
					return ResolveBrowserStorageRoot((ec ? std::filesystem::path(L".") : temp) / kStorageDirName);
				}
				std::filesystem::path out(value);
				::CoTaskMemFree(value);
				return ResolveBrowserStorageRoot(out / kStorageDirName);
			}();
			return root;
		}

		bool BrowserHostProcessRunning(const std::wstring& a_name)
		{
			const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
			if (snapshot == INVALID_HANDLE_VALUE) {
				return false;
			}
			PROCESSENTRY32W entry{ .dwSize = sizeof(PROCESSENTRY32W) };
			bool found = false;
			if (::Process32FirstW(snapshot, &entry)) {
				do {
					if (::_wcsicmp(entry.szExeFile, a_name.c_str()) == 0) {
						found = true;
						break;
					}
				} while (::Process32NextW(snapshot, &entry));
			}
			::CloseHandle(snapshot);
			return found;
		}

		void RemoveLegacyMirrors(const std::filesystem::path& a_localRoot)
		{
			std::vector<std::filesystem::path> legacy;
			std::error_code ec;
			for (std::filesystem::directory_iterator it(a_localRoot, ec), end; !ec && it != end; it.increment(ec)) {
				const auto name = Utf8Path(it->path().filename());
				if (name == "views-mirror" || name.starts_with("views-mirror-") || name.starts_with("views-dev-")) {
					legacy.push_back(it->path());
				}
			}
			std::size_t removed = 0;
			for (const auto& path : legacy) {
				std::error_code removeEc;
				std::filesystem::remove_all(path, removeEc);
				if (removeEc) {
					REX::DEBUG("BrowserHostClient: legacy mirror '{}' not removed ({})", Utf8Path(path), removeEc.message());
				} else {
					++removed;
				}
			}
			if (removed) {
				REX::INFO("BrowserHostClient: removed {} legacy mirror folder(s)", removed);
			}
		}

		std::optional<std::filesystem::path> PrepareModCaches(const std::filesystem::path& a_source,
			const std::filesystem::path& a_cacheRoot, std::string_view a_label)
		{
			const auto started = std::chrono::steady_clock::now();
			std::string error;
			const auto prepared = ViewCache::PrepareMods(a_source, a_cacheRoot, kOsfuiReleaseVersion,
				std::format("{}-{}", ::GetCurrentProcessId(), ::GetTickCount64()), error);
			if (!prepared) {
				REX::ERROR("BrowserHostClient: {} preparation failed ({})", a_label, error);
				return std::nullopt;
			}
			std::size_t reused = 0;
			std::uint64_t copiedBytes = 0;
			for (const auto& entry : prepared->entries) {
				const auto& cache = entry.cache;
				if (cache.reused) ++reused;
				else copiedBytes += cache.fingerprint.bytes;
				REX::INFO("BrowserHostClient: USVFS {} '{}' {} ({} files, {:.2f} MiB; scan={} ms, copy={} ms, verify={} ms)",
					a_label, entry.name, cache.reused ? "reused" : "published", cache.fingerprint.files,
					static_cast<double>(cache.fingerprint.bytes) / (1024.0 * 1024.0), cache.scanMs, cache.copyMs, cache.verifyMs);
			}
			const auto cleanupStarted = std::chrono::steady_clock::now();
			const auto scavenged = ViewCache::Scavenge(a_cacheRoot, prepared->root);
			const auto cleanupMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - cleanupStarted).count();
			const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
			REX::INFO("BrowserHostClient: USVFS {} ready {} ({} reused, {} rebuilt, {:.2f} MiB copied, {} ms; cleanup={} ms, {} obsolete entries, {} old cache(s) removed)",
				a_label, ToUtf8(prepared->root.native()), reused, prepared->entries.size() - reused,
				static_cast<double>(copiedBytes) / (1024.0 * 1024.0), elapsed, cleanupMs, prepared->removed, scavenged.removed);
			if (scavenged.failed + prepared->failed) {
				REX::WARN("BrowserHostClient: {} {} item(s) could not be scavenged; they will be retried next launch",
					scavenged.failed + prepared->failed, a_label);
			}
			return prepared->root;
		}

		// Removes a copy this session no longer uses (MO2 left, dev mode off, legacy views gone).
		void RemoveUnusedCopy(const std::filesystem::path& a_path)
		{
			std::error_code ec;
			if (!std::filesystem::exists(a_path, ec)) return;
			ViewCache::RemoveTree(a_path, ec);
			if (ec) REX::WARN("BrowserHostClient: unused copy '{}' not removed ({}); retrying next launch", Utf8Path(a_path), ec.message());
			else REX::INFO("BrowserHostClient: removed unused copy '{}'", Utf8Path(a_path));
		}

		std::vector<std::string> ReadLogTail(const std::filesystem::path& a_file,
			std::size_t a_maxLines)
		{
			std::ifstream stream(a_file, std::ios::binary);
			if (!stream) {
				return {};
			}
			constexpr std::streamoff kMaxBytes = 8192;
			stream.seekg(0, std::ios::end);
			const std::streamoff size = stream.tellg();
			if (size <= 0) {
				return {};
			}
			stream.seekg(size > kMaxBytes ? size - kMaxBytes : 0, std::ios::beg);
			std::string chunk(static_cast<std::size_t>((std::min)(size, kMaxBytes)), '\0');
			stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
			chunk.resize(static_cast<std::size_t>(stream.gcount()));

			std::vector<std::string> lines;
			std::size_t start = 0;
			for (std::size_t i = 0; i <= chunk.size(); ++i) {
				if (i == chunk.size() || chunk[i] == '\n') {
					auto line = chunk.substr(start, i - start);
					while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
						line.pop_back();
					}
					if (!line.empty()) {
						lines.push_back(std::move(line));
					}
					start = i + 1;
				}
			}
			if (lines.size() > a_maxLines) {
				lines.erase(lines.begin(),
					lines.begin() + static_cast<std::ptrdiff_t>(lines.size() - a_maxLines));
			}
			return lines;
		}
	}

	void LogBrowserHostLine(int a_level, const std::string& a_text)
	{
		if (a_level >= 2) {
			REX::ERROR("{} browser host: {}", kPluginName, a_text);
		} else if (a_level == 1) {
			REX::WARN("{} browser host: {}", kPluginName, a_text);
		} else {
			REX::INFO("{} browser host: {}", kPluginName, a_text);
		}
	}

	bool BrowserHostEnvironment::Initialize(const std::filesystem::path& a_dataDir,
		std::string_view a_instanceName, bool a_devMode)
	{
		m_dataDir = a_dataDir;
		m_instanceName = std::string(a_instanceName);
		m_devMode = a_devMode;

		const auto layout = HostLayout(kCompiledBrowserBackend, a_dataDir);
		REX::INFO("Browser backend: {}; {} retains native focus", osfui::browser::BackendName(kCompiledBrowserBackend), kGameName);
		m_viewsRoot = a_dataDir / "views";
#if defined(OSFUI_GAME_SKYRIM)
		m_legacyViewsRoot = Paths::PrismaViewsDir();
		m_userData = LocalOsfuiDir() / layout.profile;
		m_browserHostLog = SKSE::log::log_directory().value_or(LocalOsfuiDir()) / layout.log;
#else
		m_legacyViewsRoot = a_dataDir.parent_path().parent_path() / "OSFUI" / "views";
		m_userData = LocalOsfuiDir() / layout.profile;
		m_browserHostLog = SFSE::log::log_directory().value_or(LocalOsfuiDir()) / layout.log;
#endif
		if (!m_instanceName.empty()) {
			if (m_instanceName.size() > 256 ||
				m_instanceName.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-~!") != std::string::npos) {
				return false;
			}
			m_userData /= m_instanceName;
			m_browserHostLog = m_browserHostLog.parent_path() / (m_instanceName + ".log");
		}
		m_browserHostExeSource = layout.executable;
		std::string error;
		if (!ValidateHostPayload(kCompiledBrowserBackend, layout.executable, error)) {
			REX::ERROR("{}", error);
			return false;
		}
		return true;
	}

	void BrowserHostEnvironment::PrepareViewFiles()
	{
		if (m_viewFilesPreparation.valid()) return;
		REX::INFO("BrowserHostClient: preparing view files in the background");
		const auto requested = std::chrono::steady_clock::now();
		m_viewFilesPreparation = std::async(std::launch::async, [this, requested] {
			try {
				const bool ready = ResolveMappedViewsRoot(requested);
				if (ready) REX::INFO("BrowserHostClient: view files ready for this session");
				return ready;
			} catch (const std::exception& error) {
				REX::ERROR("BrowserHostClient: view file preparation failed ({})", error.what());
				return false;
			}
		}).share();
	}

	bool BrowserHostEnvironment::WaitForViewFiles()
	{
		return m_viewFilesPreparation.valid() && m_viewFilesPreparation.get();
	}

	void BrowserHostEnvironment::ResetFailedViewFilesPreparation()
	{
		if (m_viewFilesPreparation.valid() &&
			m_viewFilesPreparation.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
			!m_viewFilesPreparation.get()) {
			m_viewFilesPreparation = {};
		}
	}

	bool BrowserHostEnvironment::ResolveMappedViewsRoot(std::chrono::steady_clock::time_point a_requested)
	{
		std::scoped_lock mirrorLock(s_viewsMirrorMutex);
		struct PreparedRoots
		{
			std::filesystem::path dataDir, modern, legacy;
			std::chrono::steady_clock::time_point completed;
		};
		static std::optional<PreparedRoots> lastPreparation;
		m_mappedViewsRoot = m_viewsRoot;
		m_mappedLegacyViewsRoot = m_legacyViewsRoot;
		m_usesDevViewsMirror = false;
		m_mirroredModFingerprints.clear();

		const auto localRoot = LocalOsfuiDir();
		const auto legacyCache = localRoot / "legacy-views-cache";
		const auto modernCache = localRoot / ViewCache::kCacheDirectory;
		// Legacy cleanup owns top-level views-dev-*; active instances live outside that namespace.
		const auto devMirror = m_instanceName.empty() ? localRoot / "views-dev" :
			localRoot / "view-instances" / m_instanceName / "views-dev";
		const bool usvfs = UsesVirtualFilesystem();
		if (usvfs && !m_devMode) {
			RemoveUnusedCopy(devMirror);
			// Only overlapping requests can share the scan. Later launches recheck the source.
			if (lastPreparation && lastPreparation->dataDir == m_dataDir && a_requested < lastPreparation->completed) {
				m_mappedViewsRoot = lastPreparation->modern;
				m_mappedLegacyViewsRoot = lastPreparation->legacy;
				return true;
			}
		}
		lastPreparation.reset();
		RemoveLegacyMirrors(localRoot);
		if (!usvfs) {
			// Real installs serve views in place; copies from earlier MO2 sessions are unused.
			for (const auto& copy : { legacyCache, modernCache, devMirror }) RemoveUnusedCopy(copy);
			return true;
		}

		std::error_code legacyError;
		if (std::filesystem::is_directory(m_legacyViewsRoot, legacyError)) {
			const auto legacy = PrepareModCaches(m_legacyViewsRoot, legacyCache, "legacy views cache");
			if (!legacy) return false;
			m_mappedLegacyViewsRoot = *legacy;
		} else {
			RemoveUnusedCopy(legacyCache);
		}
		if (m_devMode) {
			std::unordered_map<std::string, std::uint64_t, StringUtil::FoldedHash, StringUtil::FoldedEqual> mirroredFingerprints;
			std::error_code dirEc;
			for (std::filesystem::directory_iterator it(
				     m_viewsRoot, std::filesystem::directory_options::skip_permission_denied, dirEc), end;
				 !dirEc && it != end; it.increment(dirEc)) {
				std::error_code entryEc;
				if (!it->is_directory(entryEc) || entryEc) continue;
				if (const auto fp = DevViewFiles::Fingerprint(it->path())) {
					mirroredFingerprints.emplace(Utf8Path(it->path().filename()), *fp);
				}
			}
			std::string error;
			if (!DevViewFiles::ReplaceTree(m_viewsRoot, devMirror, error)) {
				REX::ERROR("BrowserHostClient: developer views mirror failed ({})", error);
				return false;
			}
			m_mappedViewsRoot = devMirror;
			m_usesDevViewsMirror = true;
			m_mirroredModFingerprints = std::move(mirroredFingerprints);
			REX::INFO("BrowserHostClient: USVFS developer views mirrored to {}", ToUtf8(devMirror.native()));
			return true;  // The normal views cache stays for reuse when dev mode is turned off.
		}

		const auto modern = PrepareModCaches(m_viewsRoot, modernCache, "views cache");
		if (!modern) return false;
		m_mappedViewsRoot = *modern;
		lastPreparation = PreparedRoots{ m_dataDir, m_mappedViewsRoot, m_mappedLegacyViewsRoot, std::chrono::steady_clock::now() };
		return true;
	}

	DevViewFiles::RefreshResult BrowserHostEnvironment::RefreshModFiles(std::string_view a_mod, bool a_initial)
	{
		std::scoped_lock mirrorLock(s_viewsMirrorMutex);
		if (!m_usesDevViewsMirror) {
			return a_initial ? DevViewFiles::RefreshResult::Unchanged : DevViewFiles::RefreshResult::Refreshed;
		}

		// Copy the whole mod folder because views can share assets.
		const auto modFolder = std::filesystem::path(a_mod);
		const auto source = m_viewsRoot / modFolder;
		const auto sourceFingerprint = DevViewFiles::Fingerprint(source);
		if (a_initial && sourceFingerprint) {
			if (const auto it = m_mirroredModFingerprints.find(a_mod);
				it != m_mirroredModFingerprints.end() && it->second == *sourceFingerprint) {
				return DevViewFiles::RefreshResult::Unchanged;
			}
		}
		const auto destination = m_mappedViewsRoot / modFolder;
		std::string error;
		if (!DevViewFiles::ReplaceTree(source, destination, error)) {
			REX::WARN("BrowserHostClient: dev reload could not mirror '{}' ({})", a_mod, error);
			return DevViewFiles::RefreshResult::Failed;
		}
		if (sourceFingerprint) {
			m_mirroredModFingerprints[std::string(a_mod)] = *sourceFingerprint;
		} else {
			m_mirroredModFingerprints.erase(std::string(a_mod));
		}
		return DevViewFiles::RefreshResult::Refreshed;
	}

	bool BrowserHostEnvironment::PrepareHelpers()
	{
		std::scoped_lock lock(s_helpersMutex);
		if (!s_stagedHelpers) {
			// A failure is not cached; the next start attempt stages again.
			const auto host = PrepareHostExecutable(kCompiledBrowserBackend, m_browserHostExeSource, LocalOsfuiDir());
			if (!host) return false;
			const auto broker = PrepareBrowserBroker(m_dataDir, LocalOsfuiDir());
			if (!broker) return false;
			s_stagedHelpers.emplace(*host, *broker);
		}
		m_browserHostExe = s_stagedHelpers->first;
		m_browserBrokerExe = s_stagedHelpers->second;
		return true;
	}

	void BrowserHostEnvironment::StartRuntimeCopiesPruneOnce()
	{
		if (!s_runtimeCopiesPruneStarted.exchange(true)) {
			// Deleting an old ~400 MiB runtime must not delay the first frame.
			m_runtimeCopiesPrune = std::jthread([root = LocalOsfuiDir(), host = m_browserHostExe,
				broker = m_browserBrokerExe](std::stop_token stop) {
				PruneBrowserRuntimeCopies(root, host, broker, stop);
			});
		}
	}

	void BrowserHostEnvironment::LogStartFailureDiagnostics(std::filesystem::file_time_type a_launchTime) const
	{
		std::error_code ec;
		const auto exeSize = std::filesystem::file_size(m_browserHostExe, ec);
		if (ec) {
			REX::ERROR("BrowserHostDiag: browser-host executable is GONE from {} ({}) — an "
					   "antivirus likely quarantined it; restore/exclude it and retry",
				Utf8Path(m_browserHostExe), ec.message());
		} else if (HasMarkOfTheWeb(m_browserHostExe)) {
			REX::ERROR("BrowserHostDiag: browser-host executable carries Mark-of-the-Web — "
					   "SmartScreen has likely blocked the launch silently; unblock {} "
					   "(file Properties -> Unblock)", Utf8Path(m_browserHostExe));
		} else {
			REX::INFO("BrowserHostDiag: browser-host executable present ({} bytes, no Mark-of-the-Web)",
				exeSize);
		}

		if (osfui::win32::IsProcessElevated()) {
			REX::ERROR("BrowserHostDiag: the game runs elevated (as administrator) — a "
					   "brokered browser host launches unelevated and cannot open the game "
					   "process; run the game/MO2 without administrator rights");
		}

		REX::INFO("BrowserHostDiag: a browser-host process named {} {} running",
			Utf8Path(m_browserHostExeSource.filename()),
			BrowserHostProcessRunning(m_browserHostExeSource.filename().native()) ? "IS still" : "is NOT");

		ec.clear();
		const auto logTime = std::filesystem::last_write_time(m_browserHostLog, ec);
		if (ec) {
			REX::ERROR("BrowserHostDiag: browser-host log {} does not exist — the browser-host process never "
					   "started (SmartScreen/antivirus block, or the exe failed to run)",
				Utf8Path(m_browserHostLog));
			return;
		}
		if (logTime < a_launchTime) {
			REX::ERROR("BrowserHostDiag: browser-host log {} is STALE (predates this launch) — the "
					   "browser-host process never started this session (SmartScreen/antivirus "
					   "block, or the exe failed to run)", Utf8Path(m_browserHostLog));
			return;
		}
		const auto tail = ReadLogTail(m_browserHostLog, 20);
		REX::INFO("BrowserHostDiag: browser-host log tail ({} line(s) from {}):",
			tail.size(), Utf8Path(m_browserHostLog));
		for (const auto& line : tail) {
			REX::INFO("BrowserHostDiag: | {}", line);
		}
	}

	void BrowserHostEnvironment::Shutdown()
	{
		// Preparation may be the only active job if no view was ever opened.
		if (m_viewFilesPreparation.valid()) m_viewFilesPreparation.wait();
		// Transport worker has already joined; at most one copy removal remains.
		if (m_runtimeCopiesPrune.joinable()) {
			m_runtimeCopiesPrune.request_stop();
			m_runtimeCopiesPrune.join();
		}
	}
}
