#include "Extension.h"
#include "World/ScreenPapyrus.h"
#include "REL/FHookStore.h"
#include "REL/THook.h"

namespace
{
    using VM=RE::BSScript::IVirtualMachine;
    using BindHook=REL::THook<void(VM**)>;
    std::optional<BindHook>& BindHookSlot()
    {
        (void)REL::FHookStore::GetSingleton();
        static std::optional<BindHook> hook;
        return hook;
    }
    void Bind(VM** vm)
    {
        (*BindHookSlot())(vm);
        if(vm && *vm) OSFUI::ScreenPapyrus::BindNatives(**vm);
    }
    void Message(SFSE::MessagingInterface::Message* message) noexcept
    {
        if(message && message->type==SFSE::MessagingInterface::kPostPostLoad) OSFUI::Extension::Connect();
    }
}
SFSE_PLUGIN_PRELOAD(const SFSE::PreLoadInterface* sfse)
{
    SFSE::Init(sfse,{.logLevel=REX::ELogLevel::Info,.logPattern="[%m-%d %T.%e] [%=5t] [%L] %v",.logRotate=1});
    return true;
}
SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* sfse)
{
    SFSE::Init(sfse,{.trampoline=true,.trampolineSize=256});
    auto& hook=BindHookSlot();
    hook.emplace("WorldScreens::Papyrus",RE::ID::GameVM::Ctor,0x802,&Bind);
    if(!hook->Init()) { hook.reset(); REX::ERROR("World Screens Papyrus hook unavailable"); return false; }
    const auto* messaging=SFSE::GetMessagingInterface();
    if(!messaging || !messaging->RegisterListener(Message)) { hook.reset(); return false; }
    hook->Enable();
    return true;
}
