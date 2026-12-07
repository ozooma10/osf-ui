#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "Input/RawInputPacket.h"
#include "Input/KeyOwnership.h"
#include "check.h"
#include <iostream>
#include <utility>
#include <vector>

int main()
{
	RAWINPUT keyboard{};
	keyboard.header.dwType = RIM_TYPEKEYBOARD;
	keyboard.header.dwSize = offsetof(RAWINPUT, data) + sizeof(RAWKEYBOARD);
	keyboard.data.keyboard.VKey = VK_F7;
	const auto bytes = keyboard.header.dwSize;
	CHECK(bytes < sizeof(RAWINPUT)); // The old capacity comparison rejected this packet.
	CHECK(OSFUI::IsCompleteRawKeyboard(keyboard, bytes));
	CHECK(!OSFUI::IsCompleteRawKeyboard(keyboard, bytes - 1));
	CHECK(!OSFUI::IsCompleteRawKeyboard(keyboard, UINT(-1)));
	CHECK(!OSFUI::IsCompleteRawKeyboard(keyboard, sizeof(RAWINPUT) + 1));
	keyboard.header.dwType = RIM_TYPEMOUSE;
	CHECK(!OSFUI::IsCompleteRawKeyboard(keyboard, bytes));
	keyboard.header.dwType = RIM_TYPEKEYBOARD;
	keyboard.header.dwSize = bytes + 1;
	CHECK(!OSFUI::IsCompleteRawKeyboard(keyboard, bytes));
	keyboard.header.dwSize = bytes;

	RAWINPUT mouse{};
	mouse.header.dwType = RIM_TYPEMOUSE;
	mouse.header.dwSize = offsetof(RAWINPUT, data) + sizeof(RAWMOUSE);
	CHECK(OSFUI::IsCompleteRawMouse(mouse, mouse.header.dwSize));
	CHECK(!OSFUI::IsCompleteRawMouse(mouse, mouse.header.dwSize - 1));
	CHECK(!OSFUI::IsCompleteRawMouse(mouse, UINT(-1)));
	CHECK(!OSFUI::IsCompleteRawMouse(keyboard, sizeof(keyboard)));

	std::vector<std::pair<int, bool>> edges;
	const auto collect = [&](int button, bool down) { edges.emplace_back(button, down); };
	OSFUI::ForEachRawMouseButton(RI_MOUSE_WHEEL, collect);
	CHECK(edges.empty());
	OSFUI::ForEachRawMouseButton(RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_UP | RI_MOUSE_LEFT_BUTTON_UP, collect);
	OSFUI::ForEachRawMouseButton(RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_BUTTON_4_UP, collect);
	const decltype(edges) expected{ {0,false}, {3,true}, {4,false}, {3,false}, {4,true} };
	CHECK(edges == expected);

	OSFUI::KeyOwnership keys;
	CHECK(!keys.HasOverlayOwned());
	// Keys held when capture begins belong to the game; their releases stay forwarded.
	keys.SeedGameHeld('W');
	CHECK(!keys.HasOverlayOwned());
	CHECK(!keys.Consume('W', false, true));
	// Keys pressed during capture stay overlay-owned until released after capture ends.
	CHECK(keys.Consume('A', true, true));
	CHECK(keys.HasOverlayOwned());
	// Clearing stale game-owned keys on re-capture preserves still-held overlay-owned keys.
	keys.SeedGameHeld('D');
	keys.ClearGameOwned();
	CHECK(keys.HasOverlayOwned());
	CHECK(keys.Consume('D', true, true));
	CHECK(keys.Consume('A', false, false));
	CHECK(keys.HasOverlayOwned());
	CHECK(keys.Consume('D', false, false));
	CHECK(!keys.HasOverlayOwned());
	// Reset clears all ownership cleanly.
	CHECK(keys.Consume('E', true, true));
	keys.Reset();
	CHECK(!keys.HasOverlayOwned());

	std::cout << "Raw input packet tests: " << g_checks
		<< " checks, " << g_failures << " failures (packet=" << bytes
		<< ", capacity=" << sizeof(RAWINPUT) << ")\n";
	return g_failures ? 1 : 0;
}
