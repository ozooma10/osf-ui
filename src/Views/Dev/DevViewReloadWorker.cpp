#include "Views/Dev/DevViewReloadWorker.h"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>

#include "Views/Dev/DevViewFiles.h"

namespace OSFUI
{
	namespace
	{
		using namespace std::chrono_literals;
		using Clock = std::chrono::steady_clock;
		constexpr auto kPollInterval = 250ms;
		constexpr auto kSettleTime = 250ms;
		constexpr auto kRetryDelay = 1s;
		constexpr auto kRescanInterval = 5s;

		struct WatchedMod
		{
			explicit WatchedMod(std::filesystem::path directory) : path(std::move(directory)) {}
			~WatchedMod() { CloseWatch(); }
			WatchedMod(const WatchedMod&) = delete;
			WatchedMod& operator=(const WatchedMod&) = delete;

			void CloseWatch()
			{
				if (notification != INVALID_HANDLE_VALUE) {
					::FindCloseChangeNotification(notification);
					notification = INVALID_HANDLE_VALUE;
				}
			}

			bool NeedsScan(Clock::time_point now)
			{
				if (now >= rescanAt) {
					// Reattach by path in case a tool replaced the directory. USVFS may expose
					// changes from a backing directory without delivering a native notification.
					CloseWatch();
					notification = ::FindFirstChangeNotificationW(path.c_str(), TRUE,
						FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
						FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
					rescanAt = now + (notification == INVALID_HANDLE_VALUE ? kRetryDelay : kRescanInterval);
					return true;
				}
				if (notification != INVALID_HANDLE_VALUE) {
					const auto wait = ::WaitForSingleObject(notification, 0);
					if (wait != WAIT_TIMEOUT) {
						// Rearm before walking so changes during the fingerprint remain observable.
						if (wait != WAIT_OBJECT_0 || !::FindNextChangeNotification(notification)) {
							CloseWatch();
							rescanAt = now + kRetryDelay;
						}
						return true;
					}
				}
				return pending && now - changedAt >= kSettleTime && now >= retryAt;
			}

			std::filesystem::path path;
			HANDLE notification{ INVALID_HANDLE_VALUE };
			std::optional<std::uint64_t> fingerprint;
			Clock::time_point rescanAt{}, changedAt{}, retryAt{};
			bool pending{};
			bool initialRefresh{};
		};
	}  // namespace

	DevViewReloadWorker::DevViewReloadWorker(std::filesystem::path a_viewsRoot, Refresh a_refresh) :
		m_viewsRoot(std::move(a_viewsRoot)), m_refresh(std::move(a_refresh)),
		m_thread([this](std::stop_token stop) { Run(stop); })
	{
	}

	DevViewReloadWorker::~DevViewReloadWorker()
	{
		m_thread.request_stop();
		m_wake.notify_all();
	}

	void DevViewReloadWorker::SetMods(std::vector<std::string> a_mods)
	{
		std::ranges::sort(a_mods);
		a_mods.erase(std::unique(a_mods.begin(), a_mods.end()), a_mods.end());
		{
			std::scoped_lock lock(m_mutex);
			if (m_mods == a_mods)
				return;
			m_mods = std::move(a_mods);
			m_modsChanged = true;
		}
		m_wake.notify_all();
	}

	std::vector<std::string> DevViewReloadWorker::DrainCompleted()
	{
		std::scoped_lock lock(m_mutex);
		auto             completed = std::move(m_completed);
		m_completed.clear();
		return completed;
	}

	void DevViewReloadWorker::Run(std::stop_token a_stop)
	{
		std::map<std::string, WatchedMod> watches;
		while (!a_stop.stop_requested()) {
			std::vector<std::string> mods;
			bool modsChanged;
			{
				std::unique_lock lock(m_mutex);
				const auto changed = [this] { return m_modsChanged; };
				if (watches.empty()) m_wake.wait(lock, a_stop, changed);
				else m_wake.wait_for(lock, a_stop, kPollInterval, changed);
				if (a_stop.stop_requested())
					return;
				modsChanged = std::exchange(m_modsChanged, false);
				if (modsChanged) mods = m_mods;
			}
			if (modsChanged) {
				std::erase_if(watches, [&](const auto& item) { return !std::ranges::binary_search(mods, item.first); });
				for (const auto& mod : mods) {
					if (!watches.contains(mod)) watches.try_emplace(mod, m_viewsRoot / mod);
				}
			}

			const auto now = Clock::now();
			for (auto& [mod, state] : watches) {
				if (!state.NeedsScan(now)) continue;
				// Reload the whole mod because views can share assets.
				const auto fingerprint = DevViewFiles::Fingerprint(state.path);
				if (!fingerprint) {
					state.retryAt = now + kRetryDelay;
					state.rescanAt = (std::min)(state.rescanAt, state.retryAt);
					continue;
				}
				if (!state.fingerprint) {
					state.fingerprint = *fingerprint;
					// The source may have changed while unwatched; check the mirror once.
					state.changedAt = now - kSettleTime;
					state.pending = true;
					state.initialRefresh = true;
					continue;
				}
				if (*state.fingerprint != *fingerprint) {
					state.fingerprint = *fingerprint;
					state.changedAt = now;
					state.pending = true;
					state.initialRefresh = false;
					continue;
				}
				if (!state.pending || now - state.changedAt < kSettleTime || now < state.retryAt) {
					continue;
				}
				const auto result = m_refresh(mod, state.initialRefresh);
				if (result == DevViewFiles::RefreshResult::Failed) {
					state.retryAt = now + kRetryDelay;
					continue;
				}
				state.pending = false;
				state.initialRefresh = false;
				if (result == DevViewFiles::RefreshResult::Refreshed) {
					std::scoped_lock lock(m_mutex);
					m_completed.push_back(mod);
				}
			}
		}
	}
}  // namespace OSFUI
