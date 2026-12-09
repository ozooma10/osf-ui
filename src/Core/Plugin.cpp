#include "Core/Plugin.h"

#include "API/PapyrusBindHook.h"
#include "Core/Version.h"
#include "REL/FHookStore.h"
#include "REL/THook.h"
#include "Runtime/Runtime.h"
#include "Composite/UiPass.h"

#include <array>
#include <optional>

namespace OSFUI::Plugin
{
	namespace
	{
		constexpr std::array<std::ptrdiff_t, 2> kAdvanceCallSites{ 0x228, 0x2A1 };

		using AdvanceHook = REL::THook<void*(void*, void*, void*, void*)>;

		std::array<std::optional<AdvanceHook>, 2>& AdvanceHooks()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::array<std::optional<AdvanceHook>, 2> hooks;
			return hooks;
		}

		template <std::size_t Index>
		void* AdvanceThunk(void* a_ui, void* a_functor1, void* a_functor2, void* a_arg4) noexcept
		{
			void* result = (*AdvanceHooks()[Index])(a_ui, a_functor1, a_functor2, a_arg4);
			try {
				Runtime::Get().Update();
			} catch (const std::exception& e) {
				REX::ERROR("Plugin: uncaught exception in Runtime::Update: {}", e.what());
			} catch (...) {
				REX::ERROR("Plugin: unknown uncaught exception in Runtime::Update");
			}
			return result;
		}

		void RollbackUiFrameHooks() noexcept
		{
			for (auto& hook : AdvanceHooks()) {
				if (!hook) continue;
				if (hook->GetEnabled()) hook->Disable();
				hook.reset();
			}
		}

		bool InstallUiFrameHook()
		{
			auto& hooks = AdvanceHooks();
			hooks[0].emplace("FrameTick::Advance0", RE::ID::UI::UpdateMenus, kAdvanceCallSites[0], &AdvanceThunk<0>);
			hooks[1].emplace("FrameTick::Advance1", RE::ID::UI::UpdateMenus, kAdvanceCallSites[1], &AdvanceThunk<1>);
			for (auto& hook : hooks) {
				if (!hook->Init()) {
					REX::ERROR("FrameTick: UI_AdvanceActiveMenus hook could not be initialized");
					RollbackUiFrameHooks();
					return false;
				}
			}
			for (auto& hook : hooks) {
				hook->Enable();
			}
			REX::INFO("FrameTick: installed on both UI_AdvanceActiveMenus call sites in UI::UpdateMenus");
			return true;
		}

		void OnSFSEMessage(SFSE::MessagingInterface::Message* a_msg) noexcept
		{
			if (!a_msg) {
				return;
			}
			try {
				switch (a_msg->type) {
					case SFSE::MessagingInterface::kPostLoad:
						REX::INFO("Plugin: SFSE message kPostLoad");
						Runtime::Get().OnPostLoad();
						break;
					case SFSE::MessagingInterface::kPostPostDataLoad:
						REX::INFO("Plugin: SFSE message kPostPostDataLoad");
						Runtime::Get().OnPostPostDataLoad();
						break;
				}
			} catch (const std::exception& e) {
				REX::ERROR("Plugin: uncaught exception in SFSE message {}: {}", a_msg->type, e.what());
			} catch (...) {
				REX::ERROR("Plugin: unknown uncaught exception in SFSE message {}", a_msg->type);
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
			if (!InstallUiFrameHook()) {
				REX::ERROR("{}: frame tick hook unavailable; plugin load aborted", kPluginName);
				return false;
			}
			if (!UiPass::Install()) {
				RollbackUiFrameHooks();
				REX::ERROR("{}: UI pass hook unavailable; plugin load aborted", kPluginName);
				return false;
			}
		} catch (const std::exception& e) {
			RollbackUiFrameHooks();
			REX::ERROR("{}: uncaught exception during OnLoad: {}", kPluginName, e.what());
			return false;
		} catch (...) {
			RollbackUiFrameHooks();
			REX::ERROR("{}: unknown uncaught exception during OnLoad", kPluginName);
			return false;
		}

		// Optional setup runs after all fatal hooks succeed so non-fatal exceptions cannot
		// abort OnLoad with UiPass left installed.
		try {
			if (!API::Papyrus::InstallBindHook()) {
				REX::WARN("{}: Papyrus bind hook unavailable; natives bind on the first UI tick after data load instead", kPluginName);
			}
		} catch (const std::exception& e) {
			REX::WARN("{}: Papyrus bind hook threw ({}); natives bind on the first UI tick after data load instead", kPluginName, e.what());
		} catch (...) {
			REX::WARN("{}: Papyrus bind hook threw unknown exception; natives bind on the first UI tick after data load instead", kPluginName);
		}
		try {
			if (const auto* messaging = SFSE::GetMessagingInterface()) {
				if (!messaging->RegisterListener(OnSFSEMessage)) {
					REX::WARN("Plugin: failed to register SFSE message listener (non-fatal)");
				}
			}
		} catch (const std::exception& e) {
			REX::WARN("Plugin: uncaught exception registering SFSE message listener (non-fatal): {}", e.what());
		} catch (...) {
			REX::WARN("Plugin: unknown exception registering SFSE message listener (non-fatal)");
		}
		return true;
	}
}
