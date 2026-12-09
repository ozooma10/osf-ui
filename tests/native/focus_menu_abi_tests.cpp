// Real CommonLibSF ABI contract test for FocusMenu::Creator() and FocusMenu::Register().
// Simulates Starfield 1.16.244 UI::ProcessMessages (+2540D28..+2540D45) adopting the raw IMenu*
// without AddRef and immediately releasing the temporary Ptr<IMenu>, plus UI::RegisterMenu's
// 5th stack argument slot ([rsp+0x28]).
#include "SFSE/Impl/PCH.h"
#include "Input/FocusMenu.cpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
	std::map<std::string, RE::BSStringPool::Entry*> g_strings;
	std::uint32_t                                   g_ctorCalls = 0;
	std::uint32_t                                   g_dtorCalls = 0;
	std::uint32_t                                   g_heapAllocs = 0;
	std::uint32_t                                   g_heapFrees = 0;
	std::uint32_t                                   g_registerCalls = 0;

	void* HeapAllocStub(void*, std::uint64_t a_size, void*)
	{
		++g_heapAllocs;
		return ::operator new(static_cast<std::size_t>(a_size));
	}

	void HeapFreeStub(void*, void* a_ptr)
	{
		if (a_ptr) {
			++g_heapFrees;
			::operator delete(a_ptr);
		}
	}

	struct FakeMemoryHeap
	{
		void* const* vtable;
	};

	void* const g_heapVtable[16]{
		nullptr, nullptr, nullptr, nullptr, nullptr,
		nullptr, nullptr, nullptr, nullptr, nullptr,
		reinterpret_cast<void*>(&HeapAllocStub),  // slot 10: Allocate
		nullptr,
		reinterpret_cast<void*>(&HeapFreeStub),   // slot 12: Free
		nullptr, nullptr, nullptr
	};
	FakeMemoryHeap             g_fakeHeap{ g_heapVtable };
	RE::Scaleform::MemoryHeapPT* g_heapPtr = reinterpret_cast<RE::Scaleform::MemoryHeapPT*>(&g_fakeHeap);
	std::string                                     g_registeredName;
	bool                                            g_registeredFlag = false;
	RE::UI::UIMenuEntry::Create_t*                  g_registeredCreator = nullptr;
	std::uint64_t                                   g_registeredArg5 = 0xDEADBEEF;

	alignas(RE::UI) std::byte g_uiStorage[sizeof(RE::UI)]{};
	RE::UI*                   g_uiPtr = reinterpret_cast<RE::UI*>(g_uiStorage);

	using MenuMapEntry = RE::BSTScatterTableEntry<RE::BSFixedString, RE::UI::UIMenuEntry>;
	alignas(MenuMapEntry) std::array<std::byte, sizeof(MenuMapEntry) * 8> g_menuMapStorage{};

	void ResetMenuMap()
	{
		auto* entries = reinterpret_cast<MenuMapEntry*>(g_menuMapStorage.data());
		for (std::size_t i = 0; i < 8; ++i) {
			std::memset(&entries[i], 0, sizeof(MenuMapEntry));
			entries[i].nextIndex = -1;
		}
		auto& map = g_uiPtr->menuMap;
		// Populate BSTScatterTableBase fields directly without invoking RE::MemoryManager.
		struct RawScatterTable
		{
			MenuMapEntry* table;
			std::uint64_t size;
			std::uint64_t free;
			std::uint64_t lastFree;
		};
		auto* raw = reinterpret_cast<RawScatterTable*>(
			reinterpret_cast<std::byte*>(&map) + sizeof(map) - sizeof(RawScatterTable));
		raw->table = entries;
		raw->size = 8;
		raw->free = 8;
		raw->lastFree = 0;
	}

	void GetStringStub(RE::BSStringPool::Entry*& a_result, const char* a_text, bool)
	{
		if (!a_text) {
			a_result = nullptr;
			return;
		}
		auto& entry = g_strings[a_text];
		if (!entry) {
			const auto len = std::strlen(a_text);
			auto* mem = new std::byte[sizeof(RE::BSStringPool::Entry) + len + 1]{};
			entry = new (mem) RE::BSStringPool::Entry{};
			entry->_length = static_cast<std::uint32_t>(len);
			std::memcpy(entry + 1, a_text, len + 1);
		}
		++entry->_refCount;
		a_result = entry;
	}

	void ReleaseStringStub(RE::BSStringPool::Entry*& a_entry)
	{
		if (a_entry && --a_entry->_refCount == 0) {
			g_strings.erase(a_entry->data<char>());
			delete[] reinterpret_cast<std::byte*>(a_entry);
		}
		a_entry = nullptr;
	}

	RE::IMenu* IMenuCtorStub(RE::IMenu* a_self)
	{
		++g_ctorCalls;
		// Native IMenu::ctor initializes RefCountImplCore::refCount = 1 (already set by C++ base).
		return a_self;
	}

	void IMenuDtorStub(RE::IMenu* a_self)
	{
		++g_dtorCalls;
		// Native IMenu::dtor (0x1425518a0) releases and zeroes menuName before C++ member dtors run.
		a_self->menuName = RE::BSFixedString{};
	}

	void RegisterMenuStub(
		RE::UI*                         a_ui,
		const char*                     a_name,
		bool                            a_flag,
		RE::UI::UIMenuEntry::Create_t*  a_create,
		std::uint64_t                   a_slot5)
	{
		++g_registerCalls;
		g_registeredName = a_name ? a_name : "";
		g_registeredFlag = a_flag;
		g_registeredCreator = a_create;
		g_registeredArg5 = a_slot5;
		// Starfield 1.16.244 UI::RegisterMenu spills a register into its 5th stack arg slot
		// ([entry_rsp + 0x28]); writing to the parameter slot exercises the caller's frame reservation.
		volatile std::uint64_t* slot5Ptr = &a_slot5;
		*slot5Ptr = 0xCAFEBABE12345678ULL;

		if (a_ui && a_name) {
			RE::BSFixedString key(a_name);
			const auto idx = RE::UI::UIMenuNameHash{}(key) & 7u;
			auto* entries = reinterpret_cast<MenuMapEntry*>(g_menuMapStorage.data());
			new (&entries[idx].value) decltype(entries[idx].value)(
				key, RE::UI::UIMenuEntry{ {}, a_create, nullptr, 1, 0 });
			entries[idx].nextIndex = 8;  // end of chain == _size
		}
	}

	std::int32_t ReadRefCount(const RE::IMenu* a_menu) noexcept
	{
		// RE::Scaleform::RefCountImplCore::refCount sits at offset +0x08.
		return *reinterpret_cast<const volatile std::int32_t*>(
			reinterpret_cast<const std::byte*>(a_menu) + 0x08);
	}
}

namespace REL
{
	IDDB::IDDB() = default;

	std::uint64_t IDDB::offset(std::uint64_t a_id) const
	{
		std::uintptr_t address = 0;
		if (a_id == RE::ID::IMenu::ctor.id()) {
			address = reinterpret_cast<std::uintptr_t>(&IMenuCtorStub);
		} else if (a_id == RE::ID::IMenu::dtor.id()) {
			address = reinterpret_cast<std::uintptr_t>(&IMenuDtorStub);
		} else if (a_id == RE::ID::UI::Singleton.id()) {
			address = reinterpret_cast<std::uintptr_t>(&g_uiPtr);
		} else if (a_id == RE::ID::UI::RegisterMenu.id()) {
			address = reinterpret_cast<std::uintptr_t>(&RegisterMenuStub);
		} else if (a_id == RE::ID::Scaleform::MemoryHeapPT::Singleton.id()) {
			address = reinterpret_cast<std::uintptr_t>(&g_heapPtr);
		} else if (a_id == RE::ID::BSStringPool::GetEntry.id()) {
			address = reinterpret_cast<std::uintptr_t>(&GetStringStub);
		} else if (a_id == RE::ID::BSStringPool::Entry::Release.id()) {
			address = reinterpret_cast<std::uintptr_t>(&ReleaseStringStub);
		} else {
			throw std::runtime_error("Unexpected REL::ID in focus_menu_abi_tests: " + std::to_string(a_id));
		}
		return address - REX::FModule::GetExecutingModule().GetBaseAddress();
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
		ResetMenuMap();

		// 1. Register() uses the 5-arg UI::RegisterMenu ABI and publishes FocusMenu::Creator.
		check(OSFUI::FocusMenu::Register(), "FocusMenu::Register() succeeds");
		check(g_registerCalls == 1, "UI::RegisterMenu invoked once");
		check(g_registeredName == OSFUI::FocusMenu::MENU_NAME, "registered menu name matches FocusMenu::MENU_NAME");
		check(g_registeredCreator == &OSFUI::FocusMenu::Creator, "registered creator matches FocusMenu::Creator");
		check(g_registeredArg5 == 0, "5th stack argument slot passed as 0");
		check(OSFUI::FocusMenu::IsRegistered(), "FocusMenu reports registered");

		// 2. Invoke the registered Create_t* factory just like Starfield's UI::ProcessMessages.
		RE::Scaleform::Ptr<RE::IMenu> tmp = g_registeredCreator();
		check(tmp != nullptr, "FocusMenu::Creator() returns non-null Ptr<IMenu>");
		check(g_ctorCalls == 1 && g_dtorCalls == 0, "IMenu ctor ran once and dtor has not run");
		check(ReadRefCount(tmp.get()) == 2,
			"FocusMenu::Creator() returns refCount == 2 (ctor 1 + Ptr AddRef 1) per Starfield 1.16.244 UI ABI");

		// 3. Simulate Starfield.exe+2540D28..+2540D45: adopt raw IMenu* without AddRef, then release tmp.
		// If Creator() ever regresses to Scaleform::make_shared (refCount == 1), tmp.reset() frees the
		// menu immediately here and the assertions below fail / trip ASan UAF.
		RE::IMenu* adopted = tmp.get();
		tmp.reset();
		check(g_dtorCalls == 0 && g_heapAllocs == 1 && g_heapFrees == 0,
			"FocusMenu survives temporary Ptr release on UI adoption");
		check(ReadRefCount(adopted) == 1, "adopted FocusMenu holds exactly refCount == 1 in UI::menuMap");
		check(std::string_view(adopted->GetName()) == OSFUI::FocusMenu::MENU_NAME,
			"adopted FocusMenu remains valid after temporary Ptr release");

		// 4. Final engine Release() destroys FocusMenu cleanly with zero refcount leak.
		adopted->Release();
		check(g_dtorCalls == 1 && g_heapFrees == 1,
			"final Release() drops refCount 1 -> 0 and frees FocusMenu once");

		// Clean up menuMap entry before static teardown so BSFixedString releases while g_strings is alive.
		auto* entries = reinterpret_cast<MenuMapEntry*>(g_menuMapStorage.data());
		for (std::size_t i = 0; i < 8; ++i) {
			if (entries[i].nextIndex != -1) {
				std::destroy_at(&entries[i].value);
				entries[i].nextIndex = -1;
			}
		}

		std::cout << checks << '/' << checks << " FocusMenu ABI checks passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "FAILED: " << e.what() << '\n';
		return 1;
	}
}
