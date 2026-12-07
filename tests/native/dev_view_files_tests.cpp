#include "Views/Dev/DevViewFiles.h"
#include "Views/Dev/DevViewReloadWorker.h"

#undef NDEBUG
#include <atomic>
#include <cassert>
#include <fstream>
#include <iostream>

namespace
{
	void Write(const std::filesystem::path& a_path, std::string_view a_text)
	{
		std::filesystem::create_directories(a_path.parent_path());
		std::ofstream out(a_path, std::ios::binary | std::ios::trunc);
		out << a_text;
		assert(out.good());
	}

	std::string Read(const std::filesystem::path& a_path)
	{
		std::ifstream in(a_path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), {} };
	}

	void CheckWorker(const std::filesystem::path& root)
	{
		using namespace std::chrono_literals;
		using RefreshResult = OSFUI::DevViewFiles::RefreshResult;
		const auto mod = root / "widgets";
		Write(mod / "panel" / "first.js", "one");
		std::atomic_uint attempts{};
		std::atomic_bool failNext{};
		std::atomic_bool sawInitial{};
		std::atomic_bool sawNonInitial{};
		OSFUI::DevViewReloadWorker worker(root, [&](std::string_view name, bool initial) {
			assert(name == "widgets");
			++attempts;
			if (initial) {
				sawInitial = true;
				return RefreshResult::Unchanged;
			}
			sawNonInitial = true;
			return failNext.exchange(false) ? RefreshResult::Failed : RefreshResult::Refreshed;
		});
		const auto waitForReload = [&] {
			const auto deadline = std::chrono::steady_clock::now() + 15s;
			while (std::chrono::steady_clock::now() < deadline) {
				const auto completed = worker.DrainCompleted();
				if (!completed.empty()) {
					assert((completed == std::vector<std::string>{"widgets"}));
					return;
				}
				std::this_thread::sleep_for(10ms);
			}
			assert(false && "watcher did not reload a changed mod");
		};
		// An unchanged initial baseline sync must not emit a spurious reload.
		worker.SetMods({"widgets"});
		{
			const auto deadline = std::chrono::steady_clock::now() + 15s;
			while (attempts == 0 && std::chrono::steady_clock::now() < deadline) {
				std::this_thread::sleep_for(10ms);
			}
		}
		assert(attempts == 1 && sawInitial && !sawNonInitial);
		std::this_thread::sleep_for(400ms);
		assert(worker.DrainCompleted().empty());
		assert(attempts == 1);

		Write(mod / "panel" / "manifest.json", "{}");
		std::this_thread::sleep_for(750ms);
		assert(attempts == 1);
		assert(worker.DrainCompleted().empty());

		// An atomic asset rename and a failed refresh must lead to one completion,
		// even if the writer makes no further edits after the failure.
		failNext = true;
		std::filesystem::rename(mod / "panel" / "first.js", mod / "panel" / "second.js");
		waitForReload();
		assert(attempts == 3 && sawNonInitial);

		// Watches can stay attached to the old directory when a tool replaces it.
		const auto replacement = root / "replacement";
		Write(replacement / "fresh.js", "rebuilt");
		std::filesystem::rename(mod, root / "previous");
		std::filesystem::rename(replacement, mod);
		waitForReload();
		std::filesystem::rename(mod / "fresh.js", mod / "updated.js");
		waitForReload();
		assert(attempts == 5);

		// When the mirror actually changed while unwatched, the initial sync emits one reload.
		const auto staleRoot = root / "stale";
		Write(staleRoot / "widgets" / "panel" / "index.js", "updated-while-unwatched");
		std::atomic_uint staleAttempts{};
		OSFUI::DevViewReloadWorker staleWorker(staleRoot, [&](std::string_view name, bool initial) {
			assert(name == "widgets" && initial);
			++staleAttempts;
			return RefreshResult::Refreshed;
		});
		staleWorker.SetMods({"widgets"});
		{
			const auto deadline = std::chrono::steady_clock::now() + 15s;
			bool reloaded = false;
			while (std::chrono::steady_clock::now() < deadline) {
				const auto completed = staleWorker.DrainCompleted();
				if (!completed.empty()) {
					assert((completed == std::vector<std::string>{"widgets"}));
					reloaded = true;
					break;
				}
				std::this_thread::sleep_for(10ms);
			}
			assert(reloaded && staleAttempts == 1);
		}
	}
}  // namespace

int main()
{
	namespace fs = std::filesystem;
	const auto root =
		fs::temp_directory_path() /
		("osfui-dev-view-files-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	const auto source = root / "source";
	const auto mirror = root / "mirror";

	// Enumeration/creation order cannot affect the fingerprint.
	const auto first = root / "first";
	const auto second = root / "second";
	Write(first / "a.js", "aa");
	Write(first / "nested" / "b.css", "bb");
	Write(second / "nested" / "b.css", "bb");
	Write(second / "a.js", "aa");
	const auto fixedTime = fs::file_time_type::clock::now() - std::chrono::seconds(10);
	for (const auto& relative : { fs::path("a.js"), fs::path("nested/b.css") }) {
		fs::last_write_time(first / relative, fixedTime);
		fs::last_write_time(second / relative, fixedTime);
	}
	assert(OSFUI::DevViewFiles::Fingerprint(first) == OSFUI::DevViewFiles::Fingerprint(second));

	// The root manifest is deliberately restart-only and cannot trigger reload.
	const auto beforeManifest = OSFUI::DevViewFiles::Fingerprint(first);
	Write(first / "manifest.json", R"({"id":"one"})");
	assert(OSFUI::DevViewFiles::Fingerprint(first) == beforeManifest);
	Write(first / "a.js", "cc");
	fs::last_write_time(first / "a.js", fixedTime + std::chrono::seconds(1));
	assert(OSFUI::DevViewFiles::Fingerprint(first) != beforeManifest);

	const auto mod = root / "acme.widgets";
	Write(mod / "panel" / "index.html", "<script src=\"../assets/index-aaa.js\">");
	Write(mod / "assets" / "index-aaa.js", "old");
	for (const auto& relative : { fs::path("panel/index.html"), fs::path("assets/index-aaa.js") }) {
		fs::last_write_time(mod / relative, fixedTime);
	}
	const auto beforeAssets = OSFUI::DevViewFiles::Fingerprint(mod);
	Write(mod / "panel" / "manifest.json", R"({"id":"panel"})");
	assert(OSFUI::DevViewFiles::Fingerprint(mod) == beforeAssets);
	Write(mod / "assets" / "index-bbb.js", "new");
	fs::remove(mod / "assets" / "index-aaa.js");
	assert(OSFUI::DevViewFiles::Fingerprint(mod) != beforeAssets);

	std::string error;
	Write(source / "index.html", "one");
	Write(source / "assets" / "old.js", "old");
	assert(OSFUI::DevViewFiles::ReplaceTree(source, mirror, error));
	assert(Read(mirror / "index.html") == "one");
	assert(Read(mirror / "assets" / "old.js") == "old");

	// Updates and additions copy; deletions disappear from the real-path mirror.
	Write(source / "index.html", "two");
	fs::remove(source / "assets" / "old.js");
	Write(source / "assets" / "new.js", "new");
	assert(OSFUI::DevViewFiles::ReplaceTree(source, mirror, error));
	assert(Read(mirror / "index.html") == "two");
	assert(!fs::exists(mirror / "assets" / "old.js"));
	assert(Read(mirror / "assets" / "new.js") == "new");

	const auto unicodeSource = root / "unicode-source";
	const auto unicodeMirror = root / "unicode-mirror";
	const auto unicodeName = fs::path(u8"\u9ebb\u96c0/\U0001f3ae.js");
	Write(unicodeSource / unicodeName, "unicode asset");
	assert(OSFUI::DevViewFiles::Fingerprint(unicodeSource));
	assert(OSFUI::DevViewFiles::ReplaceTree(unicodeSource, unicodeMirror, error));
	assert(Read(unicodeMirror / unicodeName) == "unicode asset");

	CheckWorker(root / "watched");
	fs::remove_all(root);
	std::cout << "dev_view_files_tests: ok\n";
	return 0;
}
