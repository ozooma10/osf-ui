#include "Core/Plugin.h"
#include "Skyrim/API/PapyrusSession.h"
#include "Core/Version.h"
#include "Runtime/Runtime.h"
#include "Skyrim/Composite/D3D11Compositor.h"

#include <atomic>

namespace OSFUI::API::Papyrus
{
	bool RegisterSkyrimNatives(RE::BSScript::IVirtualMachine* a_vm);
}

namespace OSFUI::Skyrim
{
	namespace
	{
		std::atomic_bool g_uiTickArmed{ false };
		std::atomic_bool g_tickRunning{ false };

		void RunRuntimeTick() noexcept
		{
			g_uiTickArmed.store(false, std::memory_order_release);
			if (g_tickRunning.exchange(true, std::memory_order_acq_rel)) {
				return;
			}
			try {
				Runtime::Get().Update();
			} catch (const std::exception& e) {
				REX::ERROR("Plugin: uncaught exception in Runtime::Update: {}", e.what());
			} catch (...) {
				REX::ERROR("Plugin: unknown uncaught exception in Runtime::Update");
			}
			g_tickRunning.store(false, std::memory_order_release);
		}

		void ScheduleUiTick() noexcept
		{
			if (g_uiTickArmed.exchange(true, std::memory_order_acq_rel)) {
				return;
			}
			if (const auto* tasks = SKSE::GetTaskInterface()) {
				tasks->AddUITask([]() { RunRuntimeTick(); });
			} else {
				g_uiTickArmed.store(false, std::memory_order_release);
			}
		}
	}

	void NotifyFramePresent() noexcept
	{
		ScheduleUiTick();
	}
}

namespace OSFUI::Plugin
{
	namespace
	{
		void OnSKSEMessage(SKSE::MessagingInterface::Message* a_msg) noexcept
		{
			if (!a_msg) return;
			try {
				switch (a_msg->type) {
					case SKSE::MessagingInterface::kPostLoad:
						REX::INFO("Plugin: SKSE kPostLoad");
						Runtime::Get().OnPostLoad();
						break;
					case SKSE::MessagingInterface::kDataLoaded:
						REX::INFO("Plugin: SKSE kDataLoaded");
						(void)D3D11Compositor::EnsureSwapChainHookInstalled();
						Runtime::Get().OnPostPostDataLoad();
						Skyrim::ScheduleUiTick();
						break;
					case SKSE::MessagingInterface::kPreLoadGame:
					case SKSE::MessagingInterface::kNewGame:
						REX::DEBUG("Plugin: SKSE session transition ({})", a_msg->type);
						API::Papyrus::OnSessionEvent(a_msg->type == SKSE::MessagingInterface::kNewGame ?
							API::Papyrus::SessionEvent::NewGame : API::Papyrus::SessionEvent::PreLoad);
						break;
					case SKSE::MessagingInterface::kPostLoadGame:
						REX::DEBUG("Plugin: SKSE kPostLoadGame");
						API::Papyrus::OnSessionEvent(API::Papyrus::SessionEvent::PostLoad);
						break;
					default:
						break;
				}
			} catch (const std::exception& e) {
				REX::ERROR("Plugin: uncaught exception in SKSE message {}: {}", a_msg->type, e.what());
			} catch (...) {
				REX::ERROR("Plugin: unknown uncaught exception in SKSE message {}", a_msg->type);
			}
		}
	}

	bool OnLoad() noexcept
	{
		try {
			if (!Runtime::Get().Initialize()) {
				REX::ERROR("{}: Runtime initialization failed", kPluginName);
				return false;
			}
		} catch (const std::exception& e) {
			REX::ERROR("{}: uncaught exception during OnLoad: {}", kPluginName, e.what());
			return false;
		} catch (...) {
			REX::ERROR("{}: unknown uncaught exception during OnLoad", kPluginName);
			return false;
		}

		if (const auto* papyrus = SKSE::GetPapyrusInterface()) {
			if (!papyrus->Register(&API::Papyrus::RegisterSkyrimNatives)) {
				REX::ERROR("{}: SKSE Papyrus registration failed; OSKUI Papyrus natives unavailable", kPluginName);
			}
		} else {
			REX::WARN("{}: SKSE Papyrus interface unavailable", kPluginName);
		}

		if (const auto* messaging = SKSE::GetMessagingInterface()) {
			if (!messaging->RegisterListener(OnSKSEMessage)) {
				REX::ERROR("{}: failed to register SKSE message listener", kPluginName);
				return false;
			}
		} else {
			REX::ERROR("{}: SKSE messaging interface unavailable", kPluginName);
			return false;
		}

		REX::INFO("{} {} loaded (SKSE multi-runtime SE/AE/1.7+)", kPluginName, kOsfuiReleaseVersion);
		return true;
	}
}
