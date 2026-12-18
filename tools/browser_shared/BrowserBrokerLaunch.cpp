#include "BrowserBrokerLaunch.h"
#include "Win32Util.h"

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>
#ifdef ShellExecute
#	undef ShellExecute
#endif

#include <comdef.h>
#include <exdisp.h>
#include <shldisp.h>
#include <shlobj.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <format>

#ifdef ShellExecute
#	undef ShellExecute
#endif

#pragma comment(lib, "taskschd.lib")

using Microsoft::WRL::ComPtr;

namespace osfui::browser
{
	namespace
	{
		struct ComApartment
		{
			HRESULT hr;
			ComApartment() : hr(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
			~ComApartment()
			{
				if (SUCCEEDED(hr)) {
					::CoUninitialize();
				}
			}
			[[nodiscard]] bool Usable() const { return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE; }
		};

		std::string Hr(HRESULT a_hr)
		{
			return std::format("0x{:08X}", static_cast<unsigned>(a_hr));
		}

		HRESULT ExplorerShellExecute(const std::wstring& a_exe, const std::wstring& a_args,
			std::string& a_detail)
		{
			ComPtr<IShellWindows> shellWindows;
			auto hr = ::CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
				IID_PPV_ARGS(&shellWindows));
			if (FAILED(hr)) {
				a_detail += "CoCreateInstance(ShellWindows)=" + Hr(hr) + "; ";
				return hr;
			}

			VARIANT loc;
			loc.vt = VT_I4;
			loc.lVal = CSIDL_DESKTOP;
			VARIANT empty{};
			long hwnd = 0;
			ComPtr<IDispatch> dispatch;
			hr = shellWindows->FindWindowSW(&loc, &empty, SWC_DESKTOP, &hwnd,
				SWFO_NEEDDISPATCH, &dispatch);
			if (hr != S_OK || !dispatch) {
				a_detail += "FindWindowSW(desktop)=" + Hr(hr) + "; ";
				return FAILED(hr) ? hr : E_FAIL;
			}

			ComPtr<IServiceProvider> services;
			hr = dispatch.As(&services);
			if (FAILED(hr)) {
				a_detail += "QI IServiceProvider=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<IShellBrowser> browser;
			hr = services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser));
			if (FAILED(hr)) {
				a_detail += "QueryService(STopLevelBrowser)=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<IShellView> view;
			hr = browser->QueryActiveShellView(&view);
			if (FAILED(hr)) {
				a_detail += "QueryActiveShellView=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<IDispatch> viewDispatch;
			hr = view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&viewDispatch));
			if (FAILED(hr)) {
				a_detail += "GetItemObject(background)=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<IShellFolderViewDual> folderView;
			hr = viewDispatch.As(&folderView);
			if (FAILED(hr)) {
				a_detail += "QI IShellFolderViewDual=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<IDispatch> application;
			hr = folderView->get_Application(&application);
			if (FAILED(hr) || !application) {
				a_detail += "get_Application=" + Hr(hr) + "; ";
				return FAILED(hr) ? hr : E_FAIL;
			}
			ComPtr<IShellDispatch2> shell;
			hr = application.As(&shell);
			if (FAILED(hr)) {
				a_detail += "QI IShellDispatch2=" + Hr(hr) + "; ";
				return hr;
			}

			const _bstr_t file(a_exe.c_str());
			_variant_t args(a_args.c_str());
			_variant_t dir;   // default
			_variant_t verb;  // default ("open")
			_variant_t show(static_cast<long>(SW_HIDE));
			hr = shell->ShellExecute(file, args, dir, verb, show);
			if (FAILED(hr)) {
				a_detail += "IShellDispatch2::ShellExecute=" + Hr(hr) + "; ";
			}
			return hr;
		}

		HRESULT TaskSchedulerExecute(const std::wstring& a_exe, const std::wstring& a_args,
			bool a_elevated, std::string& a_detail)
		{
			ComPtr<ITaskService> service;
			auto hr = ::CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
				IID_PPV_ARGS(&service));
			if (FAILED(hr)) {
				a_detail += "CoCreateInstance(TaskScheduler)=" + Hr(hr) + "; ";
				return hr;
			}
			hr = service->Connect(_variant_t{}, _variant_t{}, _variant_t{}, _variant_t{});
			if (FAILED(hr)) {
				a_detail += "ITaskService::Connect=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<ITaskFolder> root;
			hr = service->GetFolder(_bstr_t(L"\\"), &root);
			if (FAILED(hr)) {
				a_detail += "GetFolder=" + Hr(hr) + "; ";
				return hr;
			}

			ComPtr<ITaskDefinition> task;
			hr = service->NewTask(0, &task);
			if (FAILED(hr)) {
				a_detail += "NewTask=" + Hr(hr) + "; ";
				return hr;
			}
			{
				ComPtr<ITaskSettings> settings;
				if (SUCCEEDED(task->get_Settings(&settings))) {
					settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
					settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
					settings->put_StartWhenAvailable(VARIANT_TRUE);
					settings->put_ExecutionTimeLimit(_bstr_t(L"PT0S"));
				}
				ComPtr<IPrincipal> principal;
				if (SUCCEEDED(task->get_Principal(&principal))) {
					principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
					principal->put_RunLevel(
						a_elevated ? TASK_RUNLEVEL_HIGHEST : TASK_RUNLEVEL_LUA);
				}
			}
			ComPtr<IActionCollection> actions;
			hr = task->get_Actions(&actions);
			if (FAILED(hr)) {
				a_detail += "get_Actions=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<IAction> action;
			hr = actions->Create(TASK_ACTION_EXEC, &action);
			if (FAILED(hr)) {
				a_detail += "Actions::Create=" + Hr(hr) + "; ";
				return hr;
			}
			ComPtr<IExecAction> exec;
			hr = action.As(&exec);
			if (FAILED(hr)) {
				a_detail += "QI IExecAction=" + Hr(hr) + "; ";
				return hr;
			}
			exec->put_Path(_bstr_t(a_exe.c_str()));
			exec->put_Arguments(_bstr_t(a_args.c_str()));

			static std::atomic<std::uint32_t> nextTaskNonce{ static_cast<std::uint32_t>(::GetTickCount64()) };
			const auto taskNameStr = std::format(L"OSFUI-Browser-Host-{}-{:08x}",
				::GetCurrentProcessId(), nextTaskNonce.fetch_add(1, std::memory_order_relaxed));
			const _bstr_t taskName(taskNameStr.c_str());
			root->DeleteTask(taskName, 0);

			ComPtr<IRegisteredTask> registered;
			hr = root->RegisterTaskDefinition(taskName, task.Get(),
				TASK_CREATE_OR_UPDATE, _variant_t{}, _variant_t{},
				TASK_LOGON_INTERACTIVE_TOKEN, _variant_t(L""), &registered);
			if (FAILED(hr) || !registered) {
				a_detail += "RegisterTaskDefinition=" + Hr(hr) + "; ";
				return FAILED(hr) ? hr : E_FAIL;
			}

			ComPtr<IRunningTask> running;
			hr = registered->Run(_variant_t{}, &running);
			root->DeleteTask(taskName, 0);
			if (FAILED(hr)) {
				a_detail += "IRegisteredTask::Run=" + Hr(hr) + "; ";
				return hr;
			}
			return S_OK;
		}

		bool DirectCreateProcess(const std::wstring& a_exe, const std::wstring& a_args,
			std::string& a_detail)
		{
			std::wstring commandLine = L"\"" + a_exe + L"\" " + a_args;
			STARTUPINFOW si{ sizeof(si) };
			si.dwFlags = STARTF_USESHOWWINDOW;
			si.wShowWindow = SW_HIDE;
			PROCESS_INFORMATION pi{};
			if (!::CreateProcessW(a_exe.c_str(), commandLine.data(), nullptr, nullptr,
					FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
				a_detail += "CreateProcess=" + std::to_string(::GetLastError()) + "; ";
				return false;
			}
			::CloseHandle(pi.hThread);
			::CloseHandle(pi.hProcess);
			return true;
		}
	}

	const char* LaunchMethodName(LaunchMethod a_method)
	{
		switch (a_method) {
		case LaunchMethod::kExplorer: return "explorer";
		case LaunchMethod::kTaskScheduler: return "task-scheduler";
		case LaunchMethod::kDirect: return "direct";
		default: return "none";
		}
	}

	LaunchResult RunLaunchBroker(const std::wstring& a_exe, const std::wstring& a_args)
	{
		LaunchResult result;
		{
			const bool elevated = osfui::win32::IsProcessElevated();
			if (elevated) {
				result.detail += "caller elevated, task-scheduler(highest) first; ";
			}
			ComApartment com;
			if (com.Usable()) {
				if (elevated && SUCCEEDED(TaskSchedulerExecute(a_exe, a_args,
										true, result.detail))) {
					result.ok = true;
					result.method = LaunchMethod::kTaskScheduler;
					return result;
				}
				if (SUCCEEDED(ExplorerShellExecute(a_exe, a_args, result.detail))) {
					result.ok = true;
					result.method = LaunchMethod::kExplorer;
					return result;
				}
				if (!elevated && SUCCEEDED(TaskSchedulerExecute(a_exe, a_args,
										 false, result.detail))) {
					result.ok = true;
					result.method = LaunchMethod::kTaskScheduler;
					return result;
				}
			} else {
				result.detail += "CoInitializeEx=" + Hr(com.hr) + "; ";
			}
		}
		if (DirectCreateProcess(a_exe, a_args, result.detail)) {
			result.ok = true;
			result.method = LaunchMethod::kDirect;
		}
		return result;
	}
	LaunchResult LaunchDetached(const std::wstring& a_exe, const std::wstring& a_args,
		const std::wstring& a_broker, bool a_preferBroker, const std::function<bool()>& a_cancelled)
	{
		LaunchResult result;
		if (!a_preferBroker) {
			result.ok = DirectCreateProcess(a_exe, a_args, result.detail);
			if (result.ok) result.method = LaunchMethod::kDirect;
			return result;
		}
		std::wstring command = L"\"" + a_broker + L"\" --host=\"" + a_exe + L"\" " + a_args;
		STARTUPINFOW startup{ sizeof(startup) };
		startup.dwFlags = STARTF_USESHOWWINDOW;
		startup.wShowWindow = SW_HIDE;
		PROCESS_INFORMATION process{};
		if (!::CreateProcessW(a_broker.c_str(), command.data(), nullptr, nullptr, FALSE,
			CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &startup, &process)) {
			result.detail = "launcher CreateProcess=" + std::to_string(::GetLastError());
			return result;
		}
		::CloseHandle(process.hThread);
		const auto deadline = ::GetTickCount64() + 10000;
		for (;;) {
			const auto wait = ::WaitForSingleObject(process.hProcess, 50);
			if (wait == WAIT_OBJECT_0) {
				DWORD code = 0;
				::GetExitCodeProcess(process.hProcess, &code);
				result.ok = code >= static_cast<DWORD>(LaunchMethod::kExplorer) && code <= static_cast<DWORD>(LaunchMethod::kDirect);
				if (result.ok) result.method = static_cast<LaunchMethod>(code);
				else result.detail = "broker process failed (exit " + std::to_string(code) + ")";
				break;
			}
			if (wait == WAIT_FAILED || (a_cancelled && a_cancelled()) ||
				::GetTickCount64() >= deadline) {
				// Only this process handle is terminated; never Explorer or the game.
				::TerminateProcess(process.hProcess, 10);
				result.detail = "broker launch cancelled or exceeded its 10s deadline";
				break;
			}
		}
		::CloseHandle(process.hProcess);
		return result;
	}

}
