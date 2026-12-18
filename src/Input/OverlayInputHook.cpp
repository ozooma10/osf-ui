#include "Input/OverlayInputHook.h"

#include "Core/Log.h"
#include "Input/HardwareCursor.h"
#include "Input/Utf16Input.h"
#include "Input/BrowserKeyboard.h"
#include "Input/KeyOwnership.h"
#include "Win32Util.h"
#include "Runtime/Runtime.h"
#include "BrowserMessages.h"

// Keep <Windows.h> here with NOGDI to avoid wingdi's ERROR macro.
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOMINMAX
#include <Windows.h>
#include <imm.h>
#include "Input/RawInputPacket.h"
#include "BrowserProtocol.h"
#if defined(OSFUI_GAME_SKYRIM)
#	include "Skyrim/Composite/EngineD3D11.h"
#	include "Skyrim/Input/SkyrimMouseSink.h"
#	include <windowsx.h>
#endif

namespace OSFUI::OverlayInputHook
{
	namespace
	{
		std::atomic<WNDPROC> g_originalProc{ nullptr };
		std::atomic<WNDPROC> g_gameProc{ nullptr };
		std::atomic<HWND> g_hwnd{ nullptr };

		bool g_chainCycleLogged{ false };
		// Absolute raw devices (touchpads, virtual mice) report positions; derive relative motion from the last one.
		POINT g_lastAbsoluteClient{};
		bool  g_hasLastAbsoluteClient{ false };
		bool g_keyboardCaptured{ false };
		KeyOwnership g_keyOwnership;
		KeyOwnership g_rawKeyOwnership;
		bool g_imeComposing{ false };
		Utf16Input g_textInput;
#if defined(OSFUI_GAME_SKYRIM)
		POINT g_lastLegacyClient{};
		bool g_hasLastLegacyClient{ false };
		std::atomic_bool g_escapeCapturedDown{ false };
		std::atomic<std::uint64_t> g_escapeHoldUntilMs{ 0 };
#endif

		std::wstring ImeString(HIMC a_context, DWORD a_kind)
		{
			const LONG bytes = ::ImmGetCompositionStringW(a_context, a_kind, nullptr, 0);
			if (bytes <= 0 || bytes > 65536 || bytes % sizeof(wchar_t) != 0) return {};
			std::wstring text(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
			if (::ImmGetCompositionStringW(a_context, a_kind, text.data(), bytes) != bytes) return {};
			return text;
		}

		void ForwardCharacter(Runtime& a_runtime, char16_t a_character)
		{
			// Editing/navigation control characters are handled by rawKeyDown.
			if (a_character < 0x20 && a_character != u'\r') return;
			const auto text = g_textInput.Push(a_character);
			if (!text.empty()) {
				a_runtime.OnGameWindowText({ .text = osfui::win32::ToUtf8(std::wstring(text.begin(), text.end())) });
			}
		}

		[[nodiscard]] bool IsLegacyMouseMessage(const UINT a_msg)
		{
			switch (a_msg) {
			case WM_MOUSEMOVE:
			case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
			case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
			case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
			case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
			case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
				return true;
			default:
				return false;
			}
		}

		// Route WM_INPUT using the visible OS pointer; legacy mouse messages are suppressed by the game.
		void RouteRawMouse(HWND a_hwnd, const RAWMOUSE& mouse)
		{
			auto& runtime = Runtime::Get();
			const bool absoluteMove = (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0;
			if (!absoluteMove) {
				runtime.OnGameWindowMouseRelative(mouse.lLastX, mouse.lLastY);
				g_hasLastAbsoluteClient = false;
			}

			// Restore the cursor on the next visible input packet.
			HardwareCursor::Reassert(a_hwnd);
			// Sync every packet so clicks without prior movement land correctly.
			POINT pt{};
			RECT  client{};
			if (::GetCursorPos(&pt) && ::ScreenToClient(a_hwnd, &pt) &&
				::GetClientRect(a_hwnd, &client) && client.right > 0 && client.bottom > 0) {
				if (absoluteMove) {
					if (g_hasLastAbsoluteClient) {
						runtime.OnGameWindowMouseRelative(
							pt.x - g_lastAbsoluteClient.x, pt.y - g_lastAbsoluteClient.y);
					}
					g_lastAbsoluteClient = pt;
					g_hasLastAbsoluteClient = true;
				}
				runtime.OnGameWindowMouseAbsolute(pt.x, pt.y, client.right, client.bottom);
			}

			const auto buttons = mouse.usButtonFlags;
			ForEachRawMouseButton(buttons, [&runtime](int button, bool down) {
				runtime.OnGameWindowMouseButton(button, down);
			});

			// Reinterpret unsigned usButtonData as signed WHEEL_DELTA units.
			if (buttons & RI_MOUSE_WHEEL) {
				const auto wheelDelta = static_cast<short>(mouse.usButtonData);
				if (wheelDelta != 0) {
					runtime.OnGameWindowMouseWheel(static_cast<int>(wheelDelta));
				}
			}
		}

		LRESULT CALLBACK WndProc(HWND a_hwnd, UINT a_msg, WPARAM a_wparam, LPARAM a_lparam);
		bool Subclass(HWND a_hwnd);

#if defined(OSFUI_GAME_SKYRIM)
		bool RouteLegacyMouse(HWND a_hwnd, UINT a_msg, WPARAM a_wparam, LPARAM a_lparam)
		{
			auto& runtime = Runtime::Get();
			HardwareCursor::Reassert(a_hwnd);

			POINT pt{};
			RECT client{};
			if (a_msg == WM_MOUSEWHEEL || a_msg == WM_MOUSEHWHEEL) {
				pt.x = GET_X_LPARAM(a_lparam);
				pt.y = GET_Y_LPARAM(a_lparam);
				::ScreenToClient(a_hwnd, &pt);
			} else {
				pt.x = GET_X_LPARAM(a_lparam);
				pt.y = GET_Y_LPARAM(a_lparam);
			}
			if (::GetClientRect(a_hwnd, &client) && client.right > 0 && client.bottom > 0) {
				if (g_hasLastLegacyClient) {
					const int dx = pt.x - g_lastLegacyClient.x;
					const int dy = pt.y - g_lastLegacyClient.y;
					if (dx != 0 || dy != 0) {
						runtime.OnGameWindowMouseRelative(dx, dy);
					}
				}
				g_lastLegacyClient = pt;
				g_hasLastLegacyClient = true;
				runtime.OnGameWindowMouseAbsolute(pt.x, pt.y, client.right, client.bottom);
			}

			switch (a_msg) {
				case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: runtime.OnGameWindowMouseButton(0, true); break;
				case WM_LBUTTONUP:   runtime.OnGameWindowMouseButton(0, false); break;
				case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: runtime.OnGameWindowMouseButton(1, true); break;
				case WM_RBUTTONUP:   runtime.OnGameWindowMouseButton(1, false); break;
				case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: runtime.OnGameWindowMouseButton(2, true); break;
				case WM_MBUTTONUP:   runtime.OnGameWindowMouseButton(2, false); break;
				case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: {
					const int btn = GET_XBUTTON_WPARAM(a_wparam) == XBUTTON1 ? 3 : 4;
					runtime.OnGameWindowMouseButton(btn, true);
					break;
				}
				case WM_XBUTTONUP: {
					const int btn = GET_XBUTTON_WPARAM(a_wparam) == XBUTTON1 ? 3 : 4;
					runtime.OnGameWindowMouseButton(btn, false);
					break;
				}
				case WM_MOUSEWHEEL: {
					const auto delta = GET_WHEEL_DELTA_WPARAM(a_wparam);
					if (delta != 0) runtime.OnGameWindowMouseWheel(static_cast<int>(delta));
					break;
				}
				default:
					break;
			}
			return true;
		}
#endif

		void OnActivation(Runtime& a_runtime, bool a_active)
		{
			a_runtime.OnGameWindowActivation(a_active);
			if (!a_active) {
				g_keyOwnership.Reset();
				g_rawKeyOwnership.Reset();
				g_textInput.Reset();
				g_imeComposing = false;
				g_hasLastAbsoluteClient = false;
#if defined(OSFUI_GAME_SKYRIM)
				g_hasLastLegacyClient = false;
				g_escapeCapturedDown.store(false);
				g_escapeHoldUntilMs.store(0);
				SkyrimMouseSink::route.Reset();
#endif
				HardwareCursor::Deactivate();
			}
		}

		LRESULT ForwardToGame(HWND a_hwnd, UINT a_msg, WPARAM a_wparam, LPARAM a_lparam)
		{
			const auto gameProc = g_gameProc.load(std::memory_order_acquire);
			if (gameProc && gameProc != &WndProc) {
				return ::CallWindowProcW(gameProc, a_hwnd, a_msg, a_wparam, a_lparam);
			}
			return ::DefWindowProcW(a_hwnd, a_msg, a_wparam, a_lparam);
		}

		LRESULT ForwardDown(HWND a_hwnd, UINT a_msg, WPARAM a_wparam, LPARAM a_lparam)
		{
			const auto current = reinterpret_cast<WNDPROC>(::GetWindowLongPtrW(a_hwnd, GWLP_WNDPROC));
			if (detail::OriginalMovedAboveUs( reinterpret_cast<std::uintptr_t>(current), reinterpret_cast<std::uintptr_t>(&WndProc), reinterpret_cast<std::uintptr_t>(g_originalProc.load(std::memory_order_acquire)))) {
				if (!g_chainCycleLogged) {
					g_chainCycleLogged = true;
					REX::WARN("OverlayInputHook: the previously chained WndProc moved back above OSF UI; bypassing the circular link and forwarding to Starfield's class WndProc (compatibility path for BetterConsole and similar re-hooking overlays)");
				}
				return ForwardToGame(a_hwnd, a_msg, a_wparam, a_lparam);
			}

			// Messages sent synchronously while forwarding (WM_ACTIVATE -> WM_SETFOCUS) must still pass through WndProc.
			const auto original = g_originalProc.load(std::memory_order_acquire);
			return original ? ::CallWindowProcW(original, a_hwnd, a_msg, a_wparam, a_lparam) : ForwardToGame(a_hwnd, a_msg, a_wparam, a_lparam);
		}

		LRESULT CALLBACK WndProc(HWND a_hwnd, UINT a_msg, WPARAM a_wparam, LPARAM a_lparam)
		{
			try {
			auto& runtime = Runtime::Get();

			// Apply capture changes on the window thread.
			const bool keyboardCaptured = runtime.IsInputCaptured();
			const bool foreground = keyboardCaptured && ::GetForegroundWindow() == a_hwnd;
			const bool wantHwCursor = foreground &&
				(!runtime.Surfaces().InputRenderer() || runtime.Surfaces().FullscreenActive());
			if (keyboardCaptured != g_keyboardCaptured) {
				g_keyboardCaptured = keyboardCaptured;
				g_textInput.Reset();
				const bool cancelComposition = !keyboardCaptured && g_imeComposing;
				g_imeComposing = false;
				if (cancelComposition) {
					if (const auto context = ::ImmGetContext(a_hwnd)) {
						::ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
						::ImmReleaseContext(a_hwnd, context);
					}
				}
			}
			if (wantHwCursor != HardwareCursor::IsActive()) {
				g_hasLastAbsoluteClient = false;
				if (wantHwCursor) {
					HardwareCursor::Activate(a_hwnd);
				} else {
					HardwareCursor::Deactivate();
				}
			}

			if (const auto refresh = osfui::browser::RefreshInputStateMessage();
				refresh && a_msg == refresh) {
				return 0;
			}
			if (const auto restore = osfui::browser::RestoreGameFocusMessage();
				restore && a_msg == restore) {
				// Never activate Starfield over another foreground application.
				if (::GetForegroundWindow() == a_hwnd) ::SetFocus(a_hwnd);
				return 0;
			}
			switch (a_msg) {
			case WM_ACTIVATEAPP:
				OnActivation(runtime, a_wparam != FALSE);
				break;
			case WM_ACTIVATE:
				OnActivation(runtime, LOWORD(a_wparam) != WA_INACTIVE && HIWORD(a_wparam) == 0);
				break;
			case WM_SETFOCUS:
				OnActivation(runtime, true);
				break;
			case WM_KILLFOCUS:
				OnActivation(runtime, false);
				break;
			case WM_KEYDOWN:
			case WM_SYSKEYDOWN:
			case WM_KEYUP:
			case WM_SYSKEYUP:
			{
				const auto vk = static_cast<std::uint32_t>(a_wparam);
				const bool down = a_msg == WM_KEYDOWN || a_msg == WM_SYSKEYDOWN;
				const bool system = a_msg == WM_SYSKEYDOWN || a_msg == WM_SYSKEYUP;
#if defined(OSFUI_GAME_SKYRIM)
				if (vk == VK_ESCAPE) {
					if (down && keyboardCaptured) {
						g_escapeCapturedDown.store(true, std::memory_order_release);
						g_escapeHoldUntilMs.store(::GetTickCount64() + 250, std::memory_order_release);
					} else if (!down && g_escapeCapturedDown.exchange(false, std::memory_order_acq_rel)) {
						g_escapeHoldUntilMs.store(::GetTickCount64() + 80, std::memory_order_release);
					}
				}
#endif
				// Build the browser event only while captured; ownership still sees every key.
				const bool consume = keyboardCaptured &&
					runtime.OnGameWindowKeyboard(BrowserKeyboardEvent(vk, down, system, a_lparam));
				if (g_keyOwnership.Consume(vk, down, consume)) {
					return 0;
				}
				break;
			}
			case WM_CHAR:
				if (runtime.IsInputCaptured()) {
					if (!g_imeComposing) ForwardCharacter(runtime, static_cast<char16_t>(a_wparam));
					return 0;
				}
				break;
			case WM_SYSCHAR:
				if (runtime.IsInputCaptured()) return 0;
				break;
			case WM_IME_SETCONTEXT:
				if (runtime.IsInputCaptured()) {
					return ::DefWindowProcW(a_hwnd, a_msg, a_wparam, a_lparam & ~ISC_SHOWUICOMPOSITIONWINDOW);
				}
				break;
			case WM_IME_STARTCOMPOSITION:
				if (runtime.IsInputCaptured()) {
					g_imeComposing = true;
					g_textInput.Reset();
					return 0;
				}
				break;
			case WM_IME_COMPOSITION:
				if (runtime.IsInputCaptured()) {
					if (const auto context = ::ImmGetContext(a_hwnd)) {
						if (a_lparam & GCS_RESULTSTR) {
							runtime.OnGameWindowText({ .text = osfui::win32::ToUtf8(ImeString(context, GCS_RESULTSTR)), .kind = "commit" });
						}
						if (a_lparam & GCS_COMPSTR) {
							const auto text = ImeString(context, GCS_COMPSTR);
							const auto cursor = ::ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0);
							runtime.OnGameWindowText({ .text = osfui::win32::ToUtf8(text), .kind = "composition",
								.cursor = static_cast<std::uint32_t>(std::clamp<LONG>(cursor, 0, static_cast<LONG>(text.size()))) });
						}
						::ImmReleaseContext(a_hwnd, context);
					}
					return 0; // suppress DefWindowProc's duplicate WM_IME_CHAR commit
				}
				break;
			case WM_IME_ENDCOMPOSITION:
				if (runtime.IsInputCaptured()) {
					g_imeComposing = false;
					runtime.OnGameWindowText({ .text = "", .kind = "cancel" });
					return 0;
				}
				break;
			case WM_IME_CHAR:
				if (runtime.IsInputCaptured()) return 0;
				break;
			case WM_DEADCHAR:
				// Block dead-key prefixes from the game while Chromium awaits the composed WM_CHAR.
				if (runtime.IsInputCaptured()) {
					return 0;
				}
				break;
			case WM_MOVE:
			case WM_SIZE: {
				const LRESULT result = ForwardDown(a_hwnd, a_msg, a_wparam, a_lparam);
				if (HardwareCursor::IsActive()) HardwareCursor::Reassert(a_hwnd, true);
				return result;
			}
			case WM_SETCURSOR:
				if (HardwareCursor::IsActive()) {
					HardwareCursor::ApplyShape();
					return TRUE;
				}
				break;
			case WM_INPUT: {
				RAWINPUT raw{};
				UINT size = sizeof(raw);
				const auto bytes = ::GetRawInputData(reinterpret_cast<HRAWINPUT>(a_lparam), RID_INPUT, &raw, &size,
					sizeof(RAWINPUTHEADER));
				if (IsCompleteRawKeyboard(raw, bytes)) {
					if (g_rawKeyOwnership.Consume(raw.data.keyboard.VKey,
						(raw.data.keyboard.Flags & RI_KEY_BREAK) == 0, keyboardCaptured)) {
						return ::DefWindowProcW(a_hwnd, a_msg, a_wparam, a_lparam);
					}
					break; // forward releases whose down reached the game before capture
				}
				if (keyboardCaptured) {
					// DefWindowProc only releases the raw-input buffer.
					if (IsCompleteRawMouse(raw, bytes) && foreground) {
#if defined(OSFUI_GAME_SKYRIM)
						if (!SkyrimMouseSink::route.Accept(Skyrim::MouseSource::Raw)) {
							return ::DefWindowProcW(a_hwnd, a_msg, a_wparam, a_lparam);
						}
#endif
						RouteRawMouse(a_hwnd, raw.data.mouse);
					}
					return ::DefWindowProcW(a_hwnd, a_msg, a_wparam, a_lparam);
				}
				break;
			}
			case WM_NCDESTROY: {
				// Forward first so this window's own chain sees its final message.
				const LRESULT result = ForwardDown(a_hwnd, a_msg, a_wparam, a_lparam);
				// Window-mode change: the engine publishes a new Main::window, then destroys this one. Follow it.
				if (const HWND next = GameWindow(); next && next != a_hwnd && Subclass(next)) {
					runtime.OnGameWindowRecreated();
				}
				return result;
			}
			default:
				if (IsLegacyMouseMessage(a_msg) && runtime.IsInputCaptured()) {
#if defined(OSFUI_GAME_SKYRIM)
					if (foreground && SkyrimMouseSink::route.Accept(Skyrim::MouseSource::Legacy)) {
						RouteLegacyMouse(a_hwnd, a_msg, a_wparam, a_lparam);
					}
#endif
					return 0;
				}
				break;
			}

			return ForwardDown(a_hwnd, a_msg, a_wparam, a_lparam);
			} catch (const std::exception& e) {
				REX::ERROR("OverlayInputHook: WndProc exception on msg 0x{:X}: {}", a_msg, e.what());
				return ForwardDown(a_hwnd, a_msg, a_wparam, a_lparam);
			} catch (...) {
				REX::ERROR("OverlayInputHook: WndProc unknown exception on msg 0x{:X}", a_msg);
				return ForwardDown(a_hwnd, a_msg, a_wparam, a_lparam);
			}
		}

		bool Subclass(HWND a_hwnd)
		{
			// Keys held at install belong to the game. WM_KILLFOCUS already reset state for a recreated window.
			for (std::uint32_t vk = 1; vk < 256; ++vk) {
				if (::GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) {
					g_keyOwnership.Consume(vk, true, false);
					g_rawKeyOwnership.Consume(vk, true, false);
				}
			}
			// Call the stable class procedure so later subclass chains cannot recurse through ours.
			const auto gameProc = reinterpret_cast<WNDPROC>(::GetClassLongPtrW(a_hwnd, GCLP_WNDPROC));
			g_gameProc.store(gameProc, std::memory_order_release);
			if (!gameProc) {
				REX::WARN("OverlayInputHook: could not read the game window's class WndProc; recursive third-party hook recovery will fall back to DefWindowProc");
			}
			// Seed the forwarding target before publishing WndProc; SetWindowLongPtr returns the real predecessor.
			g_originalProc.store(reinterpret_cast<WNDPROC>(::GetWindowLongPtrW(a_hwnd, GWLP_WNDPROC)), std::memory_order_release);
			const auto original = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(a_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProc)));
			if (!original) {
				g_originalProc.store(nullptr, std::memory_order_release);
				REX::ERROR("OverlayInputHook: SetWindowLongPtr failed (Win32 error {})", ::GetLastError());
				return false;
			}
			g_originalProc.store(original, std::memory_order_release);
			g_hwnd.store(a_hwnd, std::memory_order_release);

			REX::INFO("OverlayInputHook: subclassed game WndProc (hwnd 0x{:X}, class proc 0x{:X}, callTid {}, wndTid {}, unicode {}); overlay can now capture input",
				reinterpret_cast<std::uintptr_t>(a_hwnd), reinterpret_cast<std::uintptr_t>(gameProc),
				::GetCurrentThreadId(), ::GetWindowThreadProcessId(a_hwnd, nullptr), ::IsWindowUnicode(a_hwnd) != FALSE);
			return true;
		}
	}

	HWND GameWindow()
	{
#if defined(OSFUI_GAME_SKYRIM)
		return Skyrim::LocateSkyrimWindow();
#else
		const auto* main = RE::Main::GetSingleton();
		return main && main->window ? reinterpret_cast<HWND>(main->window->hwnd) : nullptr;
#endif
	}

    bool KeysNeutral()
    {
        for (int key=1; key<256; ++key) if (::GetAsyncKeyState(key) & 0x8000) return false;
        return true;
    }

	bool IsGameWindowActive()
	{
		const HWND hwnd = GameWindow();
		return hwnd && ::GetForegroundWindow() == hwnd && !::IsIconic(hwnd);
	}

	bool Install()
	{
		if (g_hwnd.load(std::memory_order_acquire)) {
			return true;  // already installed; WM_NCDESTROY moves it to a recreated window
		}

		const HWND hwnd = GameWindow();
		if (!hwnd) {
			REX::ERROR("OverlayInputHook: could not find the game window; input capture unavailable");
			return false;
		}
		return Subclass(hwnd);
	}

	void RequestStateRefresh()
	{
		if (const HWND hwnd = g_hwnd.load(std::memory_order_acquire)) {
			if (const auto message = osfui::browser::RefreshInputStateMessage()) {
				::PostMessageW(hwnd, message, 0, 0);
			}
		}
	}

	std::optional<ClientSize> GameWindowClientSize()
	{
		// Passive HUDs need the client size before any input hook is installed.
		const HWND hwnd = GameWindow();
		RECT client{};
		if (!hwnd || !::GetClientRect(hwnd, &client) || client.right <= client.left || client.bottom <= client.top) {
			return std::nullopt;
		}
		return ClientSize{
			.width = static_cast<std::uint32_t>(client.right - client.left),
			.height = static_cast<std::uint32_t>(client.bottom - client.top),
		};
	}

#if defined(OSFUI_GAME_SKYRIM)
	bool ShouldHoldEscapeBlock() noexcept
	{
		if (!IsGameWindowActive()) return false;
		const auto now = ::GetTickCount64();
		if (g_escapeCapturedDown.load(std::memory_order_acquire) || now < g_escapeHoldUntilMs.load(std::memory_order_acquire)) {
			if ((::GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
				g_escapeHoldUntilMs.store(now + 80, std::memory_order_release);
				return true;
			}
			if (g_escapeCapturedDown.exchange(false, std::memory_order_acq_rel)) {
				g_escapeHoldUntilMs.store(now + 80, std::memory_order_release);
				return true;
			}
			return now < g_escapeHoldUntilMs.load(std::memory_order_acquire);
		}
		return false;
	}
#endif
}
