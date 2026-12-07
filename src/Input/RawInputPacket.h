#pragma once

#include <Windows.h>
#include <cstddef>

namespace OSFUI
{
	// Index matches the browser pipe button ID. A raw packet can contain several edges.
	template <class F>
	void ForEachRawMouseButton(USHORT a_flags, F&& a_send)
	{
		struct Edges { USHORT down, up; };
		static constexpr Edges buttons[]{
			{ RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP },
			{ RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP },
			{ RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP },
			{ RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP },
			{ RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP },
		};
		int id = 0;
		for (const auto& button : buttons) {
			if (a_flags & button.down) a_send(id, true);
			if (a_flags & button.up) a_send(id, false);
			++id;
		}
	}

	inline bool IsCompleteRawMouse(const RAWINPUT& a_raw, UINT a_bytes)
	{
		constexpr auto required = offsetof(RAWINPUT, data) + sizeof(RAWMOUSE);
		return a_bytes >= required && a_bytes <= sizeof(RAWINPUT) &&
			a_raw.header.dwType == RIM_TYPEMOUSE &&
			a_raw.header.dwSize >= required && a_raw.header.dwSize <= a_bytes;
	}

	// GetRawInputData returns the packet length, not the capacity of RAWINPUT's
	// union. On x64 a keyboard packet is 40 bytes while RAWINPUT is 48 bytes.
	inline bool IsCompleteRawKeyboard(const RAWINPUT& a_raw, UINT a_bytes)
	{
		constexpr auto required = offsetof(RAWINPUT, data) + sizeof(RAWKEYBOARD);
		return a_bytes >= required && a_bytes <= sizeof(RAWINPUT) &&
			a_raw.header.dwType == RIM_TYPEKEYBOARD &&
			a_raw.header.dwSize >= required && a_raw.header.dwSize <= a_bytes;
	}
}
