#include "Skyrim/Prisma/PrismaControlMap.h"

#include "RE/B/BSWin32GamepadDevice.h"
#include "RE/C/ControlMap.h"
#include "RE/I/InputDevices.h"
#include "RE/P/PCGamepadType.h"
#include "RE/U/UserEvents.h"
#include "REL/Relocation.h"
#include "SKSE/Version.h"

#include <array>
#include <string_view>

namespace OSFUI::Skyrim
{
	namespace
	{
		constexpr std::array<std::string_view, 16> kBaseContextNames{
			"Gameplay",
			"MenuMode",
			"Console",
			"ItemMenu",
			"Inventory",
			"DebugText",
			"Favorites",
			"Map",
			"Stats",
			"Cursor",
			"Book",
			"DebugOverlay",
			"Journal",
			"TFCMode",
			"MapDebug",
			"Lockpicking",
		};

		std::string_view ContextNameForIndex(std::size_t a_idx, std::size_t a_totalContexts) noexcept
		{
			if (a_idx < kBaseContextNames.size()) {
				return kBaseContextNames[a_idx];
			}
			if (a_totalContexts >= 18) {
				if (a_idx == 16) return "Marketplace";
				if (a_idx == 17) return "Favor/Marketplace";
			} else if (a_idx == 16) {
				return "Favor/Marketplace";
			}
			return "Unknown";
		}

		nlohmann::json SerializeMappings(const RE::BSTArray<RE::ControlMap::UserEventMapping>& a_list)
		{
			nlohmann::json arr = nlohmann::json::array();
			for (const auto& m : a_list) {
				arr.push_back(nlohmann::json{
					{ "eventID", m.eventID.c_str() ? m.eventID.c_str() : "" },
					{ "inputKey", m.inputKey },
					{ "modifier", m.modifier },
					{ "remappable", m.remappable },
					{ "linked", m.linked },
				});
			}
			return arr;
		}
	}

	nlohmann::json BuildSkyrimControlMapJson()
	{
		nlohmann::json result{
			{ "gamePadType", 0 },
			{ "contexts", nlohmann::json::array() },
		};

		auto* controlMap = RE::ControlMap::GetSingleton();
		if (!controlMap) {
			return result;
		}

		result["gamePadType"] = static_cast<int>(controlMap->GetGamePadType());

		const bool isVr = REL::Module::IsVR();
		const std::size_t ctxCount = (!isVr && REL::Module::get().version() >= SKSE::RUNTIME_SSE_1_6_1130) ? 18u : 17u;
		const std::size_t numDevices = RE::ControlMap::InputContext::GetNumDeviceMappings();

		auto& contextsOut = result["contexts"];
		for (std::size_t i = 0; i < ctxCount; ++i) {
			// In the cross-runtime build the declared array stops at 17.
			// AE 1.6.1130 added one pointer immediately before runtime data.
			const auto* ctx = i < std::size(controlMap->controlMap) ? controlMap->controlMap[i] :
				REL::RelocateMember<RE::ControlMap::InputContext*>(controlMap, 0xE8);
			if (!ctx) continue;

			nlohmann::json devices{
				{ "others", nlohmann::json::object() },
			};
			if (numDevices > RE::INPUT_DEVICE::kKeyboard && !ctx->deviceMappings[RE::INPUT_DEVICE::kKeyboard].empty()) {
				devices["keyboard"] = SerializeMappings(ctx->deviceMappings[RE::INPUT_DEVICE::kKeyboard]);
			}
			if (numDevices > RE::INPUT_DEVICE::kMouse && !ctx->deviceMappings[RE::INPUT_DEVICE::kMouse].empty()) {
				devices["mouse"] = SerializeMappings(ctx->deviceMappings[RE::INPUT_DEVICE::kMouse]);
			}
			if (numDevices > RE::INPUT_DEVICE::kGamepad && !ctx->deviceMappings[RE::INPUT_DEVICE::kGamepad].empty()) {
				devices["gamepad"] = SerializeMappings(ctx->deviceMappings[RE::INPUT_DEVICE::kGamepad]);
			}
			for (std::size_t d = 3; d < numDevices; ++d) {
				if (!ctx->deviceMappings[d].empty()) {
					devices["others"][std::to_string(d)] = SerializeMappings(ctx->deviceMappings[d]);
				}
			}

			contextsOut.push_back(nlohmann::json{
				{ "index", i },
				{ "name", ContextNameForIndex(i, ctxCount) },
				{ "devices", std::move(devices) },
			});
		}
		return result;
	}

	std::optional<PrismaGamepadEvent> MapXInputToPrismaGamepad(std::uint32_t a_xinputCode, bool a_down)
	{
		struct MapEntry
		{
			std::uint32_t skyrimKey;
			int w3cIndex;
			const char* defaultAction;
		};
		using K = RE::BSWin32GamepadDevice::Keys;
		static constexpr std::array<MapEntry, 16> kTable{ {
			{ K::kA, 0, "accept" },
			{ K::kB, 1, "cancel" },
			{ K::kX, 2, "" },
			{ K::kY, 3, "" },
			{ K::kLeftShoulder, 4, "" },
			{ K::kRightShoulder, 5, "" },
			{ K::kLeftTrigger, 6, "" },
			{ K::kRightTrigger, 7, "" },
			{ K::kBack, 8, "" },
			{ K::kStart, 9, "" },
			{ K::kLeftThumb, 10, "" },
			{ K::kRightThumb, 11, "" },
			{ K::kUp, 12, "" },
			{ K::kDown, 13, "" },
			{ K::kLeft, 14, "" },
			{ K::kRight, 15, "" },
		} };

		for (const auto& entry : kTable) {
			if (entry.skyrimKey == a_xinputCode) {
				return PrismaGamepadEvent{
					.w3cButtonIndex = entry.w3cIndex,
					.skyrimIdCode = a_xinputCode,
					.action = entry.defaultAction,
					.down = a_down,
				};
			}
		}
		return std::nullopt;
	}
}
