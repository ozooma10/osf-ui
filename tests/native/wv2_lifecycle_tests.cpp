// Headless churn & shutdown lifecycle test for the real osfui_webview2_host.exe binary.
// Exercises cold-start pipe disconnects and rapid Navigate -> DestroyView while async WebView2
// environment/controller setup is in flight (verifying CloseWebResources quit/view-extraction
// and HandleDestroyView pre-teardown unlinking with zero Starfield dependency).
#include "BrowserMessages.h"
#include "BrowserPipe.h"
#include "Core/Json.h"
#include "check.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using osfui::browser::Pipe;
namespace msg = osfui::browser::msg;
using namespace std::chrono_literals;

namespace
{
	std::atomic_uint64_t g_serial{ 0 };

	std::filesystem::path ExecutableDir()
	{
		wchar_t path[MAX_PATH]{};
		const auto len = ::GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
		CHECK(len > 0 && len < std::size(path));
		return std::filesystem::path(path).parent_path();
	}

	std::string ToUtf8(const std::wstring& a_wide)
	{
		if (a_wide.empty()) return {};
		const int needed = ::WideCharToMultiByte(CP_UTF8, 0, a_wide.data(), static_cast<int>(a_wide.size()),
			nullptr, 0, nullptr, nullptr);
		CHECK(needed > 0);
		std::string out(static_cast<std::size_t>(needed), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, a_wide.data(), static_cast<int>(a_wide.size()),
			out.data(), needed, nullptr, nullptr);
		return out;
	}

	struct HostSession
	{
		Pipe        pipe;
		HANDLE      process{ nullptr };
		std::string pipeNameUtf8;

		~HostSession()
		{
			pipe.Close();
			if (process) {
				if (::WaitForSingleObject(process, 2000) == WAIT_TIMEOUT) {
					::TerminateProcess(process, 1);
					::WaitForSingleObject(process, 2000);
				}
				::CloseHandle(process);
			}
		}

		bool Send(const nlohmann::json& a_msg)
		{
			return pipe.WriteMessage(OSFUI::Json::Dump(a_msg)) == Pipe::WriteResult::Written;
		}

		DWORD CloseAndWaitExit(DWORD a_timeoutMs)
		{
			pipe.Close();
			const DWORD wait = ::WaitForSingleObject(process, a_timeoutMs);
			CHECK(wait == WAIT_OBJECT_0);
			DWORD code = 0xFFFFFFFFu;
			CHECK(::GetExitCodeProcess(process, &code) != FALSE);
			::CloseHandle(process);
			process = nullptr;
			return code;
		}
	};

	void LaunchHost(
		HostSession&                 a_session,
		const std::filesystem::path& a_hostExe,
		const std::filesystem::path& a_logPath)
	{
		const std::wstring pipeName = L"osfui-wv2-lifecycle-test-" +
			std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(++g_serial);
		a_session.pipeNameUtf8 = ToUtf8(pipeName);
		a_session.pipe.PrepareForOpen();
		CHECK(a_session.pipe.CreateServer(pipeName));

		std::wstring cmd = L"\"" + a_hostExe.wstring() + L"\" --pipe=" + pipeName +
			L" --game-pid=" + std::to_wstring(::GetCurrentProcessId()) +
			L" --log=\"" + a_logPath.wstring() + L"\"";

		STARTUPINFOW si{};
		si.cb = sizeof(si);
		PROCESS_INFORMATION pi{};
		const BOOL created = ::CreateProcessW(
			a_hostExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
			CREATE_NO_WINDOW, nullptr, a_hostExe.parent_path().c_str(), &si, &pi);
		CHECK(created != FALSE);
		::CloseHandle(pi.hThread);
		a_session.process = pi.hProcess;

		CHECK(a_session.pipe.WaitForClient(10000));
		std::string helloRaw;
		CHECK(a_session.pipe.ReadMessage(helloRaw, 10000));
		const auto hello = nlohmann::json::parse(helloRaw);
		CHECK(OSFUI::Json::Get(hello, "type", "") == msg::Hello::kType);
		CHECK(msg::FromJson<msg::Hello>(hello).protocolVersion == osfui::browser::kBrowserHostProtocolVersion);
	}

	void SendInit(
		HostSession&                 a_session,
		const std::filesystem::path& a_viewsDir,
		const std::filesystem::path& a_userDataDir,
		bool a_sharedMemory = false)
	{
		msg::Init init{};
		init.topLevelHwnd = 0;
		init.viewsPath = ToUtf8(a_viewsDir.wstring());
		init.legacyViewsPath = ToUtf8(a_viewsDir.wstring());
		init.width = 640;
		init.height = 480;
		init.userDataDir = ToUtf8(a_userDataDir.wstring());
		init.devMode = false;
		init.language = "en";
		init.session = 17;
		init.preferSharedMemory = a_sharedMemory;
		CHECK(a_session.Send(msg::ToJson(init)));
	}

	void SendNavigate(HostSession& a_session, std::string a_id, bool a_legacy = false)
	{
		msg::Navigate nav{};
		nav.id = std::move(a_id);
		nav.entry = "index.html";
		nav.logicalHeight = 480;
		nav.legacy = a_legacy;
		CHECK(a_session.Send(msg::ToJson(nav)));
	}

	// The page does not supply a session. The host must stamp both the initial
	// greeting and subsequent commands across the ordered game-load notification.
	msg::WebMessage ReadWeb(HostSession& session)
	{
		const auto deadline = std::chrono::steady_clock::now() + 12s;
		std::string wire;
		while (std::chrono::steady_clock::now() < deadline && session.pipe.ReadMessage(wire, 12000)) {
			const auto message = nlohmann::json::parse(wire);
			const auto type = OSFUI::Json::Get(message, "type", "");
			if (type == msg::WebMessage::kType) return msg::FromJson<msg::WebMessage>(message);
			if (type == msg::Fatal::kType) {
				std::fprintf(stderr, "%s\n", wire.c_str());
				break;
			}
			if (type == msg::Textures::kType) {
				const auto ring = msg::FromJson<msg::Textures>(message);
				for (auto slot : ring.slots) ::CloseHandle(reinterpret_cast<HANDLE>(slot));
				if (ring.produceFence) ::CloseHandle(reinterpret_cast<HANDLE>(ring.produceFence));
				if (ring.sharedMemory) ::CloseHandle(reinterpret_cast<HANDLE>(ring.sharedMemory));
			}
		}
		return {};
	}

	void CheckHostSession(const std::filesystem::path& host, const std::filesystem::path& root, bool legacy)
	{
		const auto views = root / "views";
		const auto page = views / "test" / "churn";
		std::filesystem::create_directories(page);
		{
			std::ofstream html(page / "index.html");
			CHECK(std::filesystem::copy_file(legacy ? "src/Compat/V1/web/osfui.js" : "web/osfui.js",
				page / "sdk.js", std::filesystem::copy_options::overwrite_existing));
			html << R"JS(<script src="sdk.js"></script><script>
				const state = osfui.state ?? osfui.data;
				state.on("form", value => {
					if (value === null) { osfui.send("resetSeen"); return; }
					if (value === 42) {
						osfui.send("started");
						// Let the host process SetSession while this old task is running.
						const end = performance.now() + 350;
						while (performance.now() < end) {}
						osfui.send("oldCommand", {formId: state.get("form")});
					} else {
						osfui.request("read").catch(error => osfui.send("canceled", {
							code: error.code, formId: state.get("form") ?? null
						}));
					}
				});
			</script>)JS";
		}
		HostSession session;
		LaunchHost(session, host, root / "session.log");
		// The headless fixture has no game adapter LUID to export.
		SendInit(session, views, root / "session-data", true);
		SendNavigate(session, "test/churn", legacy);
		CHECK(session.Send(msg::ToJson(msg::SetHidden{ .view = "test/churn", .hidden = false, .presentationEpoch = 1 })));
		const auto hello = ReadWeb(session);
		CHECK(hello.session == 17 && hello.view == "test/churn" && msg::IsPageGreeting(hello.json));
		if (!hello.view.empty()) {
			auto post = [&](std::string json) {
				CHECK(session.Send(msg::ToJson(msg::PostWeb{ .view = hello.view, .json = std::move(json) })));
			};
			auto read = [&](std::uint64_t expectedSession, const char* name) {
				const auto item = ReadWeb(session);
				const auto body = nlohmann::json::parse(item.json, nullptr, false);
				CHECK(item.session == expectedSession && item.view == hello.view);
				CHECK(body.is_object() && body.value("name", "") == name);
				return body;
			};
			post(R"({"kind":"ready","payload":{"mod":"test"}})");
			post(R"({"kind":"state","mod":"test","key":"form","sessionScoped":true,"value":42})");
			read(17, "started");
			CHECK(session.Send(msg::ToJson(msg::SetSession{ .session = 18 })));
			const auto old = read(0, "oldCommand");
			CHECK(old.at("payload").at("formId") == 42);
			read(18, "resetSeen");

			post(R"({"kind":"state","mod":"test","key":"form","sessionScoped":true,"value":84})");
			const auto request = read(18, "read");
			CHECK(session.Send(msg::ToJson(msg::SetSession{ .session = 19 })));
			post(OSFUI::Json::Dump({ { "kind", "error" }, { "id", request.at("id") },
				{ "payload", { { "code", "game-load" }, { "message", "game load" } } } }));
			read(19, "resetSeen");
			const auto canceled = read(19, "canceled");
			CHECK(canceled.at("payload").at("code") == "game-load");
			CHECK(canceled.at("payload").at("formId").is_null());
		}
		CHECK(session.CloseAndWaitExit(10000) == 0);
	}

	void SendDestroy(HostSession& a_session, std::string a_id)
	{
		msg::DestroyView destroy{};
		destroy.view = std::move(a_id);
		CHECK(a_session.Send(msg::ToJson(destroy)));
	}
}

int wmain(int argc, wchar_t** argv)
{
	const HANDLE watchdogDone = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	std::thread([watchdogDone] {
		if (::WaitForSingleObject(watchdogDone, 45000) == WAIT_TIMEOUT) {
			::TerminateProcess(::GetCurrentProcess(), 124);
		}
		::CloseHandle(watchdogDone);
	}).detach();

	// Pass "session <path to osfui_cef_host.exe>" to run the same page against CEF.
	const bool sessionOnly = argc > 1 && std::wstring_view(argv[1]) == L"session";
	const auto hostExe = sessionOnly && argc > 2 ? std::filesystem::absolute(argv[2]) : ExecutableDir() / L"osfui_webview2_host.exe";
	CHECK(std::filesystem::exists(hostExe));

	const auto tempRoot = std::filesystem::temp_directory_path() /
		("osfui-wv2-lifecycle-" + std::to_string(::GetCurrentProcessId()));
	const auto viewsDir = tempRoot / "views";
	const auto viewPageDir = viewsDir / "test" / "churn";
	std::filesystem::create_directories(viewPageDir);
	if (sessionOnly) {
		CheckHostSession(hostExe, tempRoot, false);
		CheckHostSession(hostExe, tempRoot / "legacy", true);
	} else {
		{
			std::ofstream html(viewPageDir / "index.html");
			html << "<!doctype html><html><body>churn</body></html>";
		}

		// Scenario 1: Immediate cold-start disconnect (0 ms after Init + Navigate).
		{
			HostSession session;
			LaunchHost(session, hostExe, tempRoot / "s1.log");
			SendInit(session, viewsDir, tempRoot / "ud1");
			SendNavigate(session, "test/churn");
			const DWORD exitCode = session.CloseAndWaitExit(15000);
			CHECK(exitCode == 0);
		}

		// Scenario 2: Mid-startup disconnect while WebView2 environment/controller callbacks are in flight.
		{
			HostSession session;
			LaunchHost(session, hostExe, tempRoot / "s2.log");
			SendInit(session, viewsDir, tempRoot / "ud2");
			SendNavigate(session, "test/churn");
			std::this_thread::sleep_for(40ms);
			const DWORD exitCode = session.CloseAndWaitExit(15000);
			CHECK(exitCode == 0);
		}

		// Scenario 3: Rapid Navigate -> DestroyView churn before controller creation settles, then clean close.
		{
			HostSession session;
			LaunchHost(session, hostExe, tempRoot / "s3.log");
			SendInit(session, viewsDir, tempRoot / "ud3");
			SendNavigate(session, "test/churn");
			SendDestroy(session, "test/churn");
			SendNavigate(session, "test/churn");
			std::this_thread::sleep_for(30ms);
			SendDestroy(session, "test/churn");
			std::this_thread::sleep_for(20ms);
			const DWORD exitCode = session.CloseAndWaitExit(15000);
			CHECK(exitCode == 0);
		}
	}

	std::error_code ec;
	for (int attempt = 0; attempt < 10; ++attempt) {
		std::filesystem::remove_all(tempRoot, ec);
		if (!ec) break;
		std::this_thread::sleep_for(50ms);
	}

	::SetEvent(watchdogDone);
	std::printf("browser host %s: %d checks, %d failures\n", sessionOnly ? "session" : "churn", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
