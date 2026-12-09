// Regression test for REL::THook / REL::FHookStore process-exit destruction order.
// Deliberately leaves the production hook emplaced across main() exit (no Fixture::reset())
// so atexit runs ~optional<THook> -> FHookStore::Remove() just like DLL_PROCESS_DETACH.
// Under ASan (or Page Heap), a namespace-scope std::optional<REL::THook> triggers a
// deterministic heap-use-after-free here because FHookStore is destroyed first.
#include "SFSE/Impl/PCH.h"
#include "RE/I/IVirtualMachine.h"
#include "RE/IDs.h"
#include "REL/Trampoline.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#undef ERROR

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace OSFUI::API::Papyrus
{
	namespace
	{
		unsigned g_bindNativesCalls = 0;
	}

	void BindNatives(RE::BSScript::IVirtualMachine&)
	{
		++g_bindNativesCalls;
	}
}

#include "API/PapyrusBindHook.cpp"

namespace
{
	std::byte* g_ctorCode = nullptr;
	unsigned   g_originalBindCalls = 0;

	void OriginalBind(RE::BSScript::IVirtualMachine**)
	{
		++g_originalBindCalls;
	}
}

namespace REL
{
	IDDB::IDDB() = default;

	std::uint64_t IDDB::offset(std::uint64_t a_id) const
	{
		if (a_id == RE::ID::GameVM::Ctor.id()) {
			return reinterpret_cast<std::uintptr_t>(g_ctorCode) -
				REX::FModule::GetExecutingModule().GetBaseAddress();
		}
		throw std::runtime_error("Unexpected REL::ID in hook_teardown_tests: " + std::to_string(a_id));
	}
}

int main()
{
	unsigned checks = 0;
	const auto check = [&](bool a_passed, const char* a_message) {
		if (!a_passed) {
			throw std::runtime_error(a_message);
		}
		++checks;
	};

	try {
		auto& trampoline = REL::GetTrampoline();
		trampoline.create(4096);

		g_ctorCode = static_cast<std::byte*>(trampoline.allocate(0x900));
		std::memset(g_ctorCode, 0x90, 0x900);
		// Prologue + CALL5 at +0x802 + epilogue: matches Windows x64 calling convention for void(VM**).
		std::memcpy(g_ctorCode, "\x48\x83\xEC\x28", 4);
		std::memcpy(g_ctorCode + 0x807, "\x48\x83\xC4\x28\xC3", 5);
		::FlushInstructionCache(::GetCurrentProcess(), g_ctorCode, 0x900);

		// 1. Invalid opcode at +0x802 must fail Init() and reset the hook slot cleanly.
		check(!OSFUI::API::Papyrus::InstallBindHook(), "reject non-CALL5 opcode");
		check(!OSFUI::API::Papyrus::BindHookSlot().has_value(), "failed Init() resets BindHookSlot()");

		// 2. Patch a valid CALL5 at +0x802 and install the real production hook.
		REL::WriteData(g_ctorCode + 0x802, REL::ASM::CALL5{
			reinterpret_cast<std::uintptr_t>(g_ctorCode + 0x802),
			reinterpret_cast<std::uintptr_t>(&OriginalBind) });
		::FlushInstructionCache(::GetCurrentProcess(), g_ctorCode, 0x900);

		check(OSFUI::API::Papyrus::InstallBindHook(), "InstallBindHook() succeeds on valid CALL5");
		check(OSFUI::API::Papyrus::BindHookSlot().has_value(), "BindHookSlot() holds installed hook");

		// 3. Invoke the patched code buffer and confirm both original and BindNatives ran.
		alignas(16) std::byte fakeVmStorage[64]{};
		auto* fakeVm = reinterpret_cast<RE::BSScript::IVirtualMachine*>(fakeVmStorage);
		using CtorFn = void (*)(RE::BSScript::IVirtualMachine**);
		reinterpret_cast<CtorFn>(g_ctorCode)(&fakeVm);
		check(g_originalBindCalls == 1 && OSFUI::API::Papyrus::g_bindNativesCalls == 1,
			"hook forwards to original and invokes BindNatives");

		std::cout << checks << '/' << checks << " OSF UI hook teardown checks passed (exiting with hook live)\n";
		// Intentionally do NOT reset BindHookSlot(): process exit verifies atexit destruction order.
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "FAILED: " << e.what() << '\n';
		return 1;
	}
}
