#include "World/EngineTextureIdentity.h"
#include "Core/Log.h"
#include "REL/ASM.h"
#include "REL/Relocation.h"
#include "REL/Trampoline.h"
#include <atomic>
#include <cstring>

namespace OSFUI::EngineTextureIdentity
{
	namespace
	{
		thread_local std::optional<WorldAssets::Key> current;
		using CreateFn = int (*)(const std::byte*);
		std::atomic<CreateFn> original{ nullptr };
		int                   Create(const std::byte* queued)
		{
			const std::byte* entry = nullptr;
			std::memcpy(&entry, queued + 0xe0, sizeof(entry));
			const auto saved = current;
			current.reset();
			if (entry) {
				WorldAssets::Key key;
				std::memcpy(&key, entry + 8, sizeof(key));
				current = key;
			}
			struct Restore
			{
				std::optional<WorldAssets::Key> value;
				~Restore() { current = value; }
			} restore{ saved };
			return original.load(std::memory_order_acquire)(queued);
		}
	}

	std::optional<WorldAssets::Key> CurrentAsset() { return current; }

	bool Install()
	{
		// Idempotent: WorldTexture::Install retries if LocateEngineD3D12() is not ready yet.
		if (original.load(std::memory_order_acquire)) {
			return true;
		}
		// TextureDB queued creation -> CreateTexture. The scoped call is
		// synchronous through AAL::Texture creation and all its initial SRVs.
		// Streaming/unknown creation routes are deliberately not intercepted.
		const auto site = REL::Relocation<std::uintptr_t>{ REL::ID(139982) }.address() + 0x76;
		const auto target = REL::Relocation<std::uintptr_t>{ REL::ID(140026) }.address();
		if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8 || REL::ASM::CALL5::TARGET(site) != target) {
			REX::ERROR("WorldTexture: unexpected TextureDB call site; world binding disabled");
			return false;
		}
		// Publish original before patching: TextureDB worker threads are already live.
		original.store(reinterpret_cast<CreateFn>(target), std::memory_order_release);
		REL::GetTrampoline().write_call<5>(site, &Create);
		REX::INFO("WorldTexture: TextureDB asset identity integration installed");
		return true;
	}
}