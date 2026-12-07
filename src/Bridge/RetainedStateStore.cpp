#include "Bridge/RetainedStateStore.h"

#include "Core/StringUtil.h"

namespace OSFUI
{
	const nlohmann::json* RetainedStateStore::Set(std::string_view a_mod, std::string_view a_key, nlohmann::json&& a_value,
		bool a_sessionScoped)
	{
		if (a_mod.empty() || a_key.empty()) {
			return nullptr;
		}
		auto it = m_mods.find(a_mod);
		if (it == m_mods.end()) {
			if (m_mods.size() >= kMaxMods) {
				REX::WARN("RetainedStateStore: holding state for the maximum {} mods — "
						  "'{}.{}' is delivered but not retained",
					kMaxMods, a_mod, a_key);
				return nullptr;
			}
			it = m_mods.try_emplace(std::string(a_mod)).first;
		}
		auto& entries = it->second;
		for (auto& entry : entries) {
			if (StringUtil::EqualsCaseInsensitiveAscii(entry.key, a_key)) {
				entry.key = a_key;
				entry.value = std::move(a_value);
				entry.sessionScoped = a_sessionScoped;
				return &entry.value;
			}
		}
		if (entries.size() >= kMaxKeysPerMod) {
			REX::WARN("RetainedStateStore: '{}' holds the maximum {} retained keys — '{}' is delivered but not retained",
				a_mod, kMaxKeysPerMod, a_key);
			return nullptr;
		}
		entries.push_back(Entry{ .key = std::string(a_key), .value = std::move(a_value),
			.sessionScoped = a_sessionScoped });
		return &entries.back().value;
	}

	const std::vector<RetainedStateStore::Entry>* RetainedStateStore::Find(std::string_view a_mod) const
	{
		const auto it = m_mods.find(a_mod);
		return it == m_mods.end() ? nullptr : &it->second;
	}

	void RetainedStateStore::ClearSessionScoped()
	{
		for (auto it = m_mods.begin(); it != m_mods.end();) {
			auto& entries = it->second;
			std::erase_if(entries, [](const Entry& a_entry) { return a_entry.sessionScoped; });
			it = entries.empty() ? m_mods.erase(it) : std::next(it);
		}
	}
}
