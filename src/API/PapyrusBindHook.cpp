#include "API/PapyrusBindHook.h"

#include "API/PapyrusApi.h"
#include "REL/FHookStore.h"
#include "REL/THook.h"

#include <optional>

namespace OSFUI::API::Papyrus
{
	namespace
	{
		using VM = RE::BSScript::IVirtualMachine;

		constexpr std::ptrdiff_t kBindCallOffset = 0x802;

		using BindHook = REL::THook<void(VM**)>;

		std::optional<BindHook>& BindHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<BindHook> hook;
			return hook;
		}

		void BindEverythingToScript(VM** a_vm)
		{
			(*BindHookSlot())(a_vm);
			if (a_vm && *a_vm) {
				BindNatives(**a_vm);
			}
		}
	}

	bool InstallBindHook()
	{
		auto& hook = BindHookSlot();
		hook.emplace("PapyrusApi::Bind", RE::ID::GameVM::Ctor, kBindCallOffset, &BindEverythingToScript);
		if (!hook->Init()) {
			hook.reset();
			REX::ERROR("PapyrusApi: bind hook could not be initialized");
			return false;
		}
		hook->Enable();
		REX::INFO("PapyrusApi: natives will bind from GameVM's constructor");
		return true;
	}
}
