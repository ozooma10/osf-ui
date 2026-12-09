// Loads installed consumer mods through OSF UI's real discovery code and browser host.
// Skips unless OSFUI_CONSUMER_DATA names a merged Data folder; tests/consumers/Test-Consumers.ps1
// stages one from downloaded mods. Consumer pages run in the shipped host with networking denied,
// exactly as in game; their SFSE plugins and Papyrus are never loaded.
//   OSFUI_CONSUMER_DATA    Data root (SFSE/Plugins/OSF/UI/views, SFSE/Plugins/OSFUI/{views,settings})
//   OSFUI_CONSUMER_HOST    osfui_webview2_host.exe or osfui_cef_host.exe; omit to check discovery only
//   OSFUI_CONSUMER_REPORT  JSON report path
//   OSFUI_CONSUMER_SECONDS seconds to observe each view (default 5)
#include "BrowserMessages.h"
#include "BrowserPipe.h"
#include "Compat/V1/LegacyViews.h"
#include "Compat/V1/SettingsCodec.h"
#include "Core/Json.h"
#include "Core/Paths.h"
#include "Views/ViewManager.h"
#include "check.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

namespace fs = std::filesystem;
namespace msg = osfui::browser::msg;
namespace Json = OSFUI::Json;
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace
{
	std::string Env(const char* a_name)
	{
		char* value = nullptr;
		std::size_t size = 0;
		if (_dupenv_s(&value, &size, a_name) || !value) return {};
		std::string out(value);
		std::free(value);
		return out;
	}

	fs::path g_data;

	std::string Utf8(const fs::path& a_path) { return a_path.u8string() | std::ranges::to<std::string>(); }

	std::vector<std::string> TakeLogs()
	{
		std::vector<std::string> out;
		for (auto& entry : REX::test::Entries())
			if (entry.starts_with("WARN") || entry.starts_with("ERROR")) out.push_back(std::move(entry));
		REX::test::Entries().clear();
		return out;
	}

	std::string ViewId(const fs::path& a_manifest)
	{
		return Utf8(a_manifest.parent_path().parent_path().filename()) + "/" + Utf8(a_manifest.parent_path().filename());
	}

	// Mirrors the plugin's MessageBridge::SendReady; the consumer's own plugin is not present.
	std::string Ready(const std::string& a_view)
	{
		const auto slash = a_view.find('/');
		return Json::Dump(json{ { "kind", "ready" }, { "payload", {
			{ "game", "Starfield" }, { "plugin", "OSF UI" }, { "version", "consumer-harness" }, { "protocolVersion", 1 },
			{ "view", a_view }, { "mod", a_view.substr(0, slash) } } } });
	}

	class Host
	{
	public:
		bool Start(const fs::path& a_exe, const fs::path& a_work)
		{
			const auto name = L"osfui-consumer-" + std::to_wstring(::GetCurrentProcessId());
			m_pipe.PrepareForOpen();
			if (!m_pipe.CreateServer(name)) return false;
			auto cmd = L"\"" + a_exe.wstring() + L"\" --pipe=" + name + L" --game-pid=" +
				std::to_wstring(::GetCurrentProcessId()) + L" --log=\"" + (a_work / "host.log").wstring() + L"\"";
			STARTUPINFOW si{ sizeof(si) };
			PROCESS_INFORMATION pi{};
			if (!::CreateProcessW(a_exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
					a_exe.parent_path().c_str(), &si, &pi)) return false;
			::CloseHandle(pi.hThread);
			m_process = pi.hProcess;
			if (!m_pipe.WaitForClient(20000)) return false;
			m_reader = std::thread([this] {
				std::string payload;
				while (m_pipe.ReadMessage(payload)) {
					auto value = json::parse(payload, nullptr, false);
					if (value.is_discarded()) continue;
					std::lock_guard lock(m_mutex);
					m_queue.push_back(std::move(value));
					m_ready.notify_one();
				}
				std::lock_guard lock(m_mutex);
				m_closed = true;
				m_ready.notify_one();
			});
			return true;
		}

		bool Send(const json& a_message) { return m_pipe.WriteMessage(Json::Dump(a_message)) == osfui::browser::Pipe::WriteResult::Written; }
		template <class T> bool Send(const T& a_message) { return Send(msg::ToJson(a_message)); }

		// Returns false once the host has disconnected.
		bool Next(json& a_out, Clock::time_point a_until)
		{
			std::unique_lock lock(m_mutex);
			m_ready.wait_until(lock, a_until, [&] { return !m_queue.empty() || m_closed; });
			if (m_queue.empty()) { a_out = nullptr; return !m_closed; }
			a_out = std::move(m_queue.front());
			m_queue.pop_front();
			return true;
		}

		~Host()
		{
			m_pipe.Close();
			if (m_reader.joinable()) m_reader.join();
			if (m_process) {
				if (::WaitForSingleObject(m_process, 7000) != WAIT_OBJECT_0) ::TerminateProcess(m_process, 1);
				::CloseHandle(m_process);
			}
		}

	private:
		osfui::browser::Pipe m_pipe;
		HANDLE m_process{};
		std::thread m_reader;
		std::mutex m_mutex;
		std::condition_variable m_ready;
		std::deque<json> m_queue;
		bool m_closed{};
	};

	std::string ConsoleText(const json& a_params)
	{
		std::string text;
		if (const auto* args = Json::GetArray(a_params, "args")) {
			for (const auto& arg : *args) {
				if (!text.empty()) text += ' ';
				if (arg.contains("value")) text += arg["value"].is_string() ? arg["value"].get<std::string>() : arg["value"].dump();
				else text += Json::Get(arg, "description", Json::Get(arg, "type", std::string("?")));
			}
		}
		return text.size() > 600 ? text.substr(0, 600) + "..." : text;
	}

	json Observe(Host& a_host, const OSFUI::ViewManifest& a_view, double a_seconds, std::uint64_t a_epoch)
	{
		json result{ { "id", a_view.id }, { "legacy", a_view.legacy }, { "kind", a_view.kind == OSFUI::ViewKind::Hud ? "hud" : "menu" },
			{ "loaded", false }, { "greeted", false }, { "sends", json::array() }, { "requests", json::array() },
			{ "exceptions", json::array() }, { "errors", json::array() }, { "warnings", json::array() }, { "fatal", nullptr } };
		std::set<std::string> sends, requests;
		a_host.Send(msg::Navigate{ .id = a_view.id, .entry = a_view.entry, .logicalHeight = a_view.height, .legacy = a_view.legacy });
		a_host.Send(msg::SetHidden{ .view = a_view.id, .hidden = false, .presentationEpoch = a_epoch });
		const auto until = Clock::now() + std::chrono::milliseconds(static_cast<int>(a_seconds * 1000));
		json m;
		while (Clock::now() < until) {
			if (!a_host.Next(m, until)) { result["fatal"] = "browser host disconnected"; break; }
			if (m.is_null()) continue;
			const auto type = Json::Get(m, "type", std::string());
			if (type == msg::Frame::kType) {
				a_host.Send(msg::FrameAck{ .slot = Json::Get(m, "slot", 0u), .serial = Json::Get(m, "serial", std::uint64_t{}) });
				continue;
			}
			if (type == msg::Fatal::kType) { result["fatal"] = m; break; }
			if (Json::Get(m, "view", std::string()) != a_view.id) continue;
			if (type == msg::LoadEvent::kType) {
				if (Json::Get(m, "failed", false)) result["load_failure"] = m;
				else result["loaded"] = true;
			} else if (type == msg::Console::kType) {
				const auto params = json::parse(Json::Get(m, "json", std::string("{}")), nullptr, false);
				if (params.is_discarded()) continue;
				const auto level = Json::Get(params, "type", std::string("log"));
				auto text = ConsoleText(params);
				if (text.starts_with("uncaught: ")) result["exceptions"].push_back(text.substr(10));
				else if (level == "error" || level == "assert") result["errors"].push_back(text);
				else if (level == "warning") result["warnings"].push_back(text);
			} else if (type == msg::WebMessage::kType) {
				const auto page = json::parse(Json::Get(m, "json", std::string("{}")), nullptr, false);
				if (page.is_discarded() || !page.is_object()) continue;
				const auto kind = Json::Get(page, "kind", std::string());
				const auto name = Json::Get(page, "name", Json::Get(page, "type", std::string()));
				if (kind == "send" && name == "osfui.hello") {
					result["greeted"] = true;
					a_host.Send(msg::PostWeb{ .view = a_view.id, .json = Ready(a_view.id) });
				} else if (kind == "request") requests.insert(name);
				else if (!name.empty()) sends.insert(name);
			}
		}
		result["sends"] = sends;
		result["requests"] = requests;
		a_host.Send(msg::DestroyView{ .view = a_view.id });
		return result;
	}
}

namespace OSFUI::Paths
{
	const fs::path& DataDir()
	{
		static const auto root = g_data / "SFSE" / "Plugins" / "OSF" / "UI";
		return root;
	}
}
namespace OSFUI::Log { bool DebugEnabled() { return false; } }

int main()
{
	g_data = Env("OSFUI_CONSUMER_DATA");
	if (g_data.empty()) {
		std::puts("consumer_mods_tests: skipped (set OSFUI_CONSUMER_DATA; see tests/consumers/README.md)");
		return 0;
	}
	g_data = fs::absolute(g_data);
	json report{ { "data", Utf8(g_data) }, { "views", json::array() }, { "settings", json::array() }, { "rejected", json::array() } };

	// Discovery: modern first, then 1.x, as Runtime does; modern ids win.
	TakeLogs();
	OSFUI::ViewManager views;
	views.DiscoverAll(OSFUI::Paths::DataDir() / "views");
	OSFUI::Compat::V1::DiscoverViews(views);
	report["discovery_log"] = TakeLogs();
	std::set<std::string> discovered;
	for (const auto& view : views.All()) discovered.insert(view.id);
	for (const auto& [root, legacy] : { std::pair{ OSFUI::Paths::DataDir() / "views", false },
		std::pair{ OSFUI::Compat::V1::Root() / "views", true } }) {
		std::error_code ec;
		for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
			if (it.depth() != 2 || it->path().filename() != "manifest.json") continue;
			const auto id = ViewId(it->path());
			if (id.starts_with("shared/")) continue;
			const auto* found = views.Find(id);
			if (!found || found->legacy != legacy) {
				CHECK(!"consumer view manifest rejected or shadowed");
				std::fprintf(stderr, "FAIL view %s (%s) was not discovered from %s\n", id.c_str(),
					found ? "shadowed by the other root" : "rejected", Utf8(it->path()).c_str());
				report["rejected"].push_back({ { "id", id }, { "legacy", legacy }, { "path", Utf8(it->path()) },
					{ "reason", found ? "shadowed" : "rejected" } });
			}
		}
	}
	for (const auto& view : views.All()) {
		const auto root = view.legacy ? OSFUI::Compat::V1::Root() / "views" : OSFUI::Paths::DataDir() / "views";
		const bool entry = fs::exists(root / fs::path(view.id) / fs::path(view.entry));
		CHECK(entry);
		if (!entry) std::fprintf(stderr, "FAIL view %s: entry %s is missing\n", view.id.c_str(), view.entry.c_str());
	}

	// 1.x settings schemas, translated as the legacy bridge does at startup.
	std::error_code ec;
	for (fs::directory_iterator it(OSFUI::Compat::V1::Root() / "settings", ec), end; !ec && it != end; it.increment(ec)) {
		if (!it->is_regular_file() || it->path().extension() != ".json") continue;
		std::ifstream input(it->path());
		const auto schema = OSFUI::Compat::V1::Document::parse(input, nullptr, false);
		std::string error;
		const auto definition = schema.is_discarded() ? std::nullopt :
			OSFUI::Compat::V1::TranslateSettings(schema, OSFUI::Compat::V1::Document::object(), error);
		CHECK(definition.has_value());
		if (!definition) std::fprintf(stderr, "FAIL settings %s: %s\n", Utf8(it->path().filename()).c_str(),
			schema.is_discarded() ? "invalid JSON" : error.c_str());
		report["settings"].push_back({ { "file", Utf8(it->path().filename()) }, { "ok", definition.has_value() },
			{ "id", definition ? definition->id : "" }, { "keys", definition ? definition->keys.size() : 0 }, { "error", error } });
	}
	std::printf("consumer_mods_tests: %zu views discovered, %zu settings schemas\n", views.All().size(), report["settings"].size());

	if (const auto exe = Env("OSFUI_CONSUMER_HOST"); !exe.empty()) {
		const double seconds = Env("OSFUI_CONSUMER_SECONDS").empty() ? 5.0 : std::stod(Env("OSFUI_CONSUMER_SECONDS"));
		const auto work = fs::temp_directory_path() / ("osfui-consumers-" + std::to_string(::GetCurrentProcessId()));
		fs::create_directories(work / "profile");
		{
			Host host;
			const bool started = host.Start(fs::absolute(exe), work);
			CHECK(started);
			json hello;
			while (started && host.Next(hello, Clock::now() + std::chrono::seconds(20)) && !hello.is_null() &&
				Json::Get(hello, "type", std::string()) != msg::Hello::kType) {}
			report["host"] = { { "exe", exe }, { "runtime", Json::Get(hello, "runtimeVersion", std::string()) } };
			CHECK(started && !hello.is_null());
			if (started && !hello.is_null()) {
				host.Send(msg::Init{ .topLevelHwnd = 0, .viewsPath = Utf8(OSFUI::Paths::DataDir() / "views"),
					.legacyViewsPath = Utf8(OSFUI::Compat::V1::Root() / "views"), .width = 1920, .height = 1080,
					.userDataDir = Utf8(work / "profile"), .devMode = true, .language = "en" });
				host.Send(msg::WindowActive{ .active = true });
				host.Send(msg::Viewport{ .width = 1920, .height = 1080, .presentationEpoch = 1 });
				std::uint64_t epoch = 1;
				for (const auto& view : views.All()) {
					auto result = Observe(host, view, seconds, ++epoch);
					const bool ok = result["loaded"].get<bool>() && result["exceptions"].empty() && result["fatal"].is_null();
					CHECK(ok);
					std::printf("  %s %s%s: loaded=%d greeted=%d exceptions=%zu errors=%zu sends=%s requests=%s\n",
						ok ? "ok  " : "FAIL", view.id.c_str(), view.legacy ? " (1.x)" : "", result["loaded"].get<bool>(),
						result["greeted"].get<bool>(), result["exceptions"].size(), result["errors"].size(),
						result["sends"].dump().c_str(), result["requests"].dump().c_str());
					for (const auto& text : result["exceptions"]) std::printf("       uncaught: %s\n", text.get<std::string>().c_str());
					report["views"].push_back(std::move(result));
					if (!report["views"].back()["fatal"].is_null()) break;
				}
			}
		}
		report["host_log"] = Utf8(work / "host.log");
	}
	if (const auto path = Env("OSFUI_CONSUMER_REPORT"); !path.empty()) {
		std::ofstream(path) << report.dump(1);
	}
	std::printf("consumer_mods_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
