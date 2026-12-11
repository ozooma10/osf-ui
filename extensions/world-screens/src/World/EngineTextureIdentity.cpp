#include "World/EngineTextureIdentity.h"
#include "Composite/D3D12Prologue.h"
#include "Core/Log.h"
#include "REL/Relocation.h"
#include "REL/Trampoline.h"
#include <cstring>

namespace OSFUI::EngineTextureIdentity
{
	namespace
	{
		thread_local std::optional<WorldAssets::Key> current;
		using CreateFn = int (*)(const std::byte*);
		CreateFn original = nullptr;
		int      Create(const std::byte* queued)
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
			return original(queued);
		}
	}

	std::optional<WorldAssets::Key> CurrentAsset() { return current; }

	bool Install()
	{
		// TextureDB queued creation -> CreateTexture. The scoped call is
		// synchronous through AAL::Texture creation and all its initial SRVs.
		// Streaming/unknown creation routes are deliberately not intercepted.
		const auto site = REL::Relocation<std::uintptr_t>{ REL::ID(139982) }.address() + 0x76;
		original = reinterpret_cast<CreateFn>(REL::GetTrampoline().write_call<5>(site, &Create));
		REX::INFO("WorldTexture: TextureDB asset identity integration installed");
		return true;
	}
}