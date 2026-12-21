
#include "LanguageTag.h"
#include "BrowserMessages.h"
#include "Core/Ids.h"
#include "Skyrim/Prisma/PrismaPathUtil.h"

#include <cassert>
#include <iostream>
#include <string>

namespace msg = osfui::browser::msg;
using nlohmann::json;

namespace
{
	int checks = 0;
	int failures = 0;

	void Check(bool a_ok, std::string_view a_what)
	{
		++checks;
		if (!a_ok) {
			++failures;
			std::cout << "  FAIL: " << a_what << "\n";
		}
	}

	template <class T>
	[[nodiscard]] T RoundTrip(const T& a_msg)
	{
		return msg::FromJson<T>(msg::ToJson(a_msg));
	}
}

int main()
{
	{
		const msg::Frame frame{ .slot = 3, .serial = UINT64_MAX, .width = 3840, .height = 2160, .presentationEpoch = UINT64_MAX, .complete = false };
		const msg::FrameAck ack{ .slot = 3, .serial = UINT64_MAX };
		Check(msg::Encode(frame) == msg::ToJson(frame).dump(), "direct frame encoding preserves the wire schema and full serial");
		Check(msg::Encode(ack) == msg::ToJson(ack).dump(), "direct acknowledgment matches generic encoding");
		Check(msg::Encode(msg::Frame{}) == msg::ToJson(msg::Frame{}).dump(), "default full frame matches generic encoding");
		const std::string tricky = std::string("{\"quote\":\"a\\\"b\\\\c\b\f\n\r\t") + std::string(1, '\x01') + std::string(1, '\x1f') + "\xC3\xA9\"}";
		Check(msg::EncodePostWeb("acme/panel", tricky) == msg::ToJson(msg::PostWeb{ .view = "acme/panel", .json = tricky }).dump(),
			"direct postWeb encoding matches generic JSON encoding for escapes and UTF-8");
		Check(msg::EncodeWebMessage("acme/panel", tricky, UINT64_MAX) == msg::ToJson(msg::WebMessage{ .view = "acme/panel", .json = tricky, .session = UINT64_MAX }).dump(),
			"direct webMessage encoding matches generic JSON encoding for escapes and UTF-8");
		Check(msg::EncodePostWeb("", "") == msg::ToJson(msg::PostWeb{}).dump(),
			"direct postWeb encoding matches empty payload");
		const msg::Mouse move{ .kind = "move", .x = -12, .y = 987, .modifiers = 12 };
		const msg::Mouse button{ .kind = "button", .x = 50, .y = 60, .button = 2, .down = true, .modifiers = 4 };
		const msg::Mouse wheel{ .kind = "wheel", .x = 50, .y = 60, .wheel = -120, .modifiers = 8 };
		Check(msg::Encode(move) == msg::ToJson(move).dump(), "direct mouse move encoding matches generic JSON encoding");
		Check(msg::Encode(button) == msg::ToJson(button).dump(), "direct mouse button encoding matches generic JSON encoding");
		Check(msg::Encode(wheel) == msg::ToJson(wheel).dump(), "direct mouse wheel encoding matches generic JSON encoding");
	}
	{
		Check(msg::IsPageGreeting(R"({"payload":{},"name":"osfui.hello","kind":"send"})"), "page greeting permits early replay");
		Check(!msg::IsPageGreeting(R"({"kind":"send","name":"slow-start","payload":{"name":"osfui.hello"}})"),
			"ordinary pre-load messages keep the bounded queue");
		Check(!msg::IsPageGreeting(R"({"kind":"send","name":"osfui.hello","id":"invalid","payload":{}})"),
			"a malformed greeting cannot enable early replay");
	}
	{
		const auto prisma = RoundTrip(msg::Navigate{ .id = OSFUI::Skyrim::PrismaViewIdForHandle(1), .logicalHeight = 0, .prisma = true });
		Check(OSFUI::Ids::IsValidQualifiedViewId(prisma.id), "shared browser hosts accept the internal Prisma ID");
		Check(prisma.prisma && prisma.logicalHeight == 0, "Prisma native dimensions survive navigation");
		Check(RoundTrip(msg::Init{ .session = 7 }).session == 7, "startup session survives init");
		Check(RoundTrip(msg::SetSession{ .session = 8 }).session == 8, "load advances the host session");
		Check(RoundTrip(msg::Init{ .preferSharedMemory = true }).preferSharedMemory, "startup fallback survives init");
		Check(msg::ToJson(msg::UseSharedMemory{})["type"] == "useSharedMemory", "live fallback has a distinct command");
		const auto view = RoundTrip(msg::Navigate{ .id = "test/local", .entry = "page.html", .logicalHeight = 720, .legacy = true });
		Check(view.id == "test/local" && view.entry == "page.html" && view.logicalHeight == 720 && view.legacy,
			"view navigation survives host recovery IPC");
	}
	{
		const auto launch = RoundTrip(msg::SetHidden{ .view = "starcade.arcade/launcher",
			.hidden = false, .presentationEpoch = 7, .settleColdOpen = true });
		Check(launch.settleColdOpen && !launch.hidden && launch.presentationEpoch == 7,
			"launcher cold-open settling request survives host IPC");
		Check(!RoundTrip(msg::SetHidden{ .view = "acme/hud", .hidden = false }).settleColdOpen,
			"normal HUD visibility does not request cold-open settling");
	}
	{
		const auto request = RoundTrip(msg::Back{ .view = "starcade.arcade/launcher", .presentationEpoch = 0xFFFFFFFFFFFFull, .session = 9 });
		const auto reply = RoundTrip(msg::BackUnhandled{ .view = request.view, .presentationEpoch = request.presentationEpoch, .session = request.session });
		Check(reply.session == 9 && reply.view == request.view && reply.presentationEpoch == 0xFFFFFFFFFFFFull,
			"Back request and reply retain view and presentation identity");
	}
	{
		Check(msg::ToJson(msg::Init{}).at("type") == "init", "init stamps type");
		Check(msg::ToJson(msg::Heartbeat{}).at("type") == "heartbeat", "fieldless message stamps type");
	}

	{
		const msg::Init sent{
			.topLevelHwnd = 0x7FFF'FFFF'FFFF'FFFFull,
			.viewsPath = "C:/mods/views",
			.legacyViewsPath = "C:/mods/legacy-views",
			.width = 2560,
			.height = 1440,
			.userDataDir = "C:/users/data",
			.devMode = true,
			.language = "ptbr",
			.adapterLuidLow = 4242,
			.adapterLuidHigh = 7,
		};
		const auto got = RoundTrip(sent);
		Check(got.topLevelHwnd == sent.topLevelHwnd, "u64 handle survives (above 2^53)");
		Check(got.language == "ptbr", "language survives");
		Check(msg::FromJson<msg::Init>(json{ { "type", "init" } }).language.empty(), "language defaults to empty");
		Check(got.viewsPath == sent.viewsPath, "string survives");
		Check(got.legacyViewsPath == sent.legacyViewsPath, "legacy assets retain their own root");
		Check(RoundTrip(msg::Navigate{ .id = "acme.mod/panel", .legacy = true }).legacy,
			"legacy root selection survives navigation and host recovery");
		Check(got.width == 2560 && got.height == 1440, "u32 survives");
		Check(got.devMode, "bool survives");
		Check(got.adapterLuidHigh == 7, "adapter luid survives");
	}
	{
		using osfui::browser::LanguageTag::FromGameLanguage;
		Check(FromGameLanguage("en") == "en" && FromGameLanguage("DE") == "de", "two-letter game codes pass through lower-cased");
		Check(FromGameLanguage("ptbr") == "pt-BR" && FromGameLanguage("esmx") == "es-MX", "packed region codes become BCP-47");
		Check(FromGameLanguage("zhhans") == "zh-Hans" && FromGameLanguage("zhhant") == "zh-Hant", "Chinese script codes map explicitly");
		Check(FromGameLanguage("pt-BR") == "pt-br", "tags with a hyphen pass through");
		Check(FromGameLanguage("").empty() && FromGameLanguage("en us").empty() && FromGameLanguage("../x").empty(), "invalid codes yield empty");
	}
	{
		const msg::SetOrder sent{ .view = "acme.mod/panel", .order = -12 };
		const auto          got = RoundTrip(sent);
		Check(got.view == "acme.mod/panel" && got.order == -12, "negative i32 survives");
	}
	{
		Check(RoundTrip(msg::Focus{ .focused = true }).focused,
			"focus request preserves desired state");
	}
	{
		Check(!RoundTrip(msg::PointerInput{ .enabled = false }).enabled,
			"pointer input suspension survives host IPC");
		Check(!msg::FromJson<msg::PointerInput>(json{ { "type", "pointerInput" } }).enabled,
			"pointer input requires an explicit enable message");
	}
	{
		const auto viewport = RoundTrip(msg::Viewport{
			.width = 2560, .height = 1440, .presentationEpoch = 17 });
		Check(viewport.width == 2560 && viewport.height == 1440 &&
			viewport.presentationEpoch == 17,
			"content viewport dimensions and presentation epoch survive host IPC");
	}
	{
		const msg::Frame sent{ .slot = 3, .serial = 0xDEAD'BEEF'0000'0001ull,
			.width = 1920, .height = 1080, .presentationEpoch = 9, .complete = false };
		const auto got = RoundTrip(sent);
		Check(got.slot == 3 && got.serial == sent.serial && got.presentationEpoch == 9 && !got.complete, "partial frame survives");
	}
	{
		const auto got = RoundTrip(msg::FrameAck{ .slot = 2, .serial = 77 });
		Check(got.slot == 2 && got.serial == 77, "frame acknowledgement preserves slot ownership");
	}
	{
		const msg::Textures sent{
			.width = 8,
			.height = 9,
			.slots = { 1ull, 2ull, 0xFFFF'FFFF'FFFFull },
			.produceFence = 111,
			.adapterLuidLow = 1,
			.adapterLuidHigh = 2,
		};
		const auto got = RoundTrip(sent);
		Check(got.slots == sent.slots, "slot handle array survives in order");
		Check(got.produceFence == sent.produceFence, "produce fence handle survives");
		Check(got.sharedMemory == 0 && got.slotCount == 0 && got.rowPitch == 0 && got.slotBytes == 0,
			"GPU-shared textures default shared-memory fields to zero");
	}
	{
		const msg::Textures sent{
			.width = 3440,
			.height = 1440,
			.adapterLuidLow = 3,
			.adapterLuidHigh = 4,
			.sharedMemory = 0x1234'5678'9ABCull,
			.slotCount = 4,
			.rowPitch = 13824,
			.slotBytes = 19906560ull,
		};
		const auto got = RoundTrip(sent);
		Check(got.slots.empty() && got.produceFence == 0, "shared-memory ring omits GPU handles");
		Check(got.sharedMemory == sent.sharedMemory && got.slotCount == sent.slotCount &&
			got.rowPitch == sent.rowPitch && got.slotBytes == sent.slotBytes,
			"shared-memory ring metadata survives host IPC");
	}
	{
		// Serialized payloads must pass through unchanged.
		const std::string inner = R"({"kind":"event","name":"x","payload":{"a":[1,2]}})";
		const auto        got = RoundTrip(msg::PostWeb{ .view = "acme.mod/v", .json = inner });
		Check(got.json == inner, "opaque bridge envelope survives byte-for-byte");
	}

	{
		const auto got = msg::FromJson<msg::Navigate>(json{ { "type", "navigate" } });
		Check(got.entry == "index.html", "navigate.entry defaults to index.html");
		Check(got.logicalHeight == osfui::browser::kDefaultLogicalHeight, "navigate.logicalHeight defaults to the shared constant");
		Check(got.id.empty(), "navigate.id defaults empty (the caller rejects it)");
	}
	{
		const auto got = msg::FromJson<msg::SetHidden>(json{ { "type", "setHidden" } });
		Check(got.hidden, "setHidden.hidden defaults true — a bare message hides");
	}
	{
		const auto got = msg::FromJson<msg::Init>(json{ { "type", "init" } });
		Check(got.width == 1 && got.height == 1, "init dimensions default to 1, never 0");
		Check(!msg::ToJson(got).contains("hidden"), "init has no inherited view visibility");
	}
	{
		const auto got = msg::FromJson<msg::Fatal>(json{ { "type", "fatal" } });
		Check(got.stage == "renderer", "fatal.stage default");
		Check(got.description == "terminal renderer failure", "fatal.description default");
	}
	{
		const auto got = msg::FromJson<msg::Mouse>(json{ { "type", "mouse" } });
		Check(got.kind == "move", "mouse.kind defaults to move");
		Check(got.x == 0 && got.y == 0 && got.wheel == 0 && got.button == 0 && !got.down, "mouse numerics default to 0");
	}

	{
		const auto got = msg::FromJson<msg::Navigate>(json{
			{ "type", "navigate" },
			{ "id", "acme.mod/v" },
			{ "entry", 42 },          // number where a string belongs
			{ "logicalHeight", "tall" },
		});
		Check(got.id == "acme.mod/v", "good field still read alongside bad ones");
		Check(got.entry == "index.html", "wrong-typed string falls back to default");
		Check(got.logicalHeight == osfui::browser::kDefaultLogicalHeight, "wrong-typed number falls back to default");
	}
	{
		Check(msg::FromJson<msg::Focus>(json::array({ 1, 2 })).focused == false, "array document reads as defaults");
		Check(msg::FromJson<msg::Bye>(json("nope")).reason.empty(), "string document reads as defaults");
		Check(msg::FromJson<msg::Cursor>(json()).id == 0, "null document reads as defaults");
	}
	{
		const auto got = msg::FromJson<msg::Cursor>(json{ { "type", "cursor" }, { "id", 5u }, { "shapeHint", "beam" }, { "future", { 1, 2 } } });
		Check(got.id == 5, "unknown fields ignored, known field still read");
	}
	{
		const auto got = msg::FromJson<msg::Resize>(json{ { "type", "resize" }, { "width", -1 }, { "height", 1080 } });
		Check(got.width == 1, "negative into unsigned keeps the default, no wrap");
		Check(got.height == 1080, "sibling field unaffected");
	}
	{
		// Slot array with a junk element: skipped, not defaulted to a null handle.
		const auto got = msg::FromJson<msg::Textures>(json{ { "type", "textures" }, { "slots", json::array({ 7u, "junk", 9u }) } });
		Check(got.slots.size() == 2 && got.slots[0] == 7 && got.slots[1] == 9, "non-integer slot entries are skipped");
		Check(msg::FromJson<msg::Textures>(json{ { "type", "textures" } }).slots.empty(), "absent slots array reads empty, not a throw");
		Check(msg::FromJson<msg::Textures>(json{ { "type", "textures" }, { "slots", "not-an-array" } }).slots.empty(), "wrong-typed slots reads empty");
	}

	{
		const auto got = RoundTrip(msg::Hello{
			.protocolVersion = osfui::browser::kBrowserHostProtocolVersion,
			.runtimeVersion = "120.0.0.0" });
		Check(got.protocolVersion == osfui::browser::kBrowserHostProtocolVersion, "hello carries the protocol version");
		Check(got.runtimeVersion == "120.0.0.0", "hello carries the runtime version");
		// Malformed hello versions become 0 and must be rejected.
		const auto junk = msg::FromJson<msg::Hello>(json{ { "type", "hello" }, { "protocolVersion", "six" } });
		Check(junk.protocolVersion == 0, "an unreadable protocol version reads as 0 so the gate fails closed");
	}
	std::cout << "wv2_messages_tests: " << checks << " checks, " << failures  << " failure(s)\n";
	return failures;
}
