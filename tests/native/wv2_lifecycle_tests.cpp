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
	}

	void SendInit(
		HostSession&                 a_session,
		const std::filesystem::path& a_viewsDir,
		const std::filesystem::path& a_userDataDir)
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
		CHECK(a_session.Send(msg::ToJson(init)));
	}

	void SendNavigate(HostSession& a_session, std::string a_id)
	{
		msg::Navigate nav{};
		nav.id = std::move(a_id);
		nav.entry = "index.html";
		nav.logicalHeight = 480;
		nav.legacy = false;
		CHECK(a_session.Send(msg::ToJson(nav)));
	}

	void SendDestroy(HostSession& a_session, std::string a_id)
	{
		msg::DestroyView destroy{};
		destroy.view = std::move(a_id);
		CHECK(a_session.Send(msg::ToJson(destroy)));
	}
}

int main()
{
	const HANDLE watchdogDone = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	std::thread([watchdogDone] {
		if (::WaitForSingleObject(watchdogDone, 45000) == WAIT_TIMEOUT) {
			::TerminateProcess(::GetCurrentProcess(), 124);
		}
		::CloseHandle(watchdogDone);
	}).detach();

	const auto hostExe = ExecutableDir() / L"osfui_webview2_host.exe";
	CHECK(std::filesystem::exists(hostExe));

	const auto tempRoot = std::filesystem::temp_directory_path() /
		("osfui-wv2-lifecycle-" + std::to_string(::GetCurrentProcessId()));
	const auto viewsDir = tempRoot / "views";
	const auto viewPageDir = viewsDir / "test" / "churn";
	std::filesystem::create_directories(viewPageDir);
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

	std::error_code ec;
	for (int attempt = 0; attempt < 10; ++attempt) {
		std::filesystem::remove_all(tempRoot, ec);
		if (!ec) break;
		std::this_thread::sleep_for(50ms);
	}

	::SetEvent(watchdogDone);
	std::printf("osfui-wv2-lifecycle-tests: 3/3 headless churn scenarios exited cleanly (code 0)\n");
	return 0;
}
