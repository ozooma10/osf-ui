#include "Skyrim/Input/SkyrimMouseSink.h"

#include "Core/Log.h"
#include "Input/FocusMenu.h"
#include "Input/OverlayInputHook.h"
#include "RE/B/BSInputDeviceManager.h"
#include "RE/B/BSTEvent.h"
#include "RE/B/BSWin32MouseDevice.h"
#include "RE/B/ButtonEvent.h"
#include "RE/I/InputDevices.h"
#include "RE/I/InputEvent.h"
#include "RE/M/MenuCursor.h"
#include "RE/M/MouseMoveEvent.h"
#include "Runtime/Runtime.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace OSFUI::SkyrimMouseSink
{
	namespace
	{
		std::atomic_bool g_installed{ false };
		std::atomic_bool g_sawDirectInputMouse{ false };

		[[nodiscard]] int MapSkyrimMouseButton(std::uint32_t a_idCode) noexcept
		{
			switch (a_idCode) {
			case RE::BSWin32MouseDevice::Key::kLeftButton: return 0;
			case RE::BSWin32MouseDevice::Key::kRightButton: return 1;
			case RE::BSWin32MouseDevice::Key::kMiddleButton: return 2;
			case RE::BSWin32MouseDevice::Key::kButton3: return 3;
			case RE::BSWin32MouseDevice::Key::kButton4: return 4;
			default: return -1;
			}
		}

		class Sink final : public RE::BSTEventSink<RE::InputEvent*>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(
				RE::InputEvent* const* a_event,
				RE::BSTEventSource<RE::InputEvent*>*) override
			{
				if (!a_event) {
					return RE::BSEventNotifyControl::kContinue;
				}

				auto& runtime = Runtime::Get();
				if (!runtime.IsInputCaptured()) {
					m_heldMask = 0;
					m_hasFallbackPos = false;
					return RE::BSEventNotifyControl::kContinue;
				}

				const auto clientOpt = OverlayInputHook::GameWindowClientSize();
				const int clientW = clientOpt ? static_cast<int>(clientOpt->width) : 0;
				const int clientH = clientOpt ? static_cast<int>(clientOpt->height) : 0;

				auto syncCursor = [&](int a_dx, int a_dy) {
					if (clientW <= 0 || clientH <= 0) {
						return;
					}
					int px = clientW / 2;
					int py = clientH / 2;
					auto* mc = RE::MenuCursor::GetSingleton();
					if (FocusMenu::IsOpenInEngine() && mc && mc->screenWidthX > 0.0f && mc->screenWidthY > 0.0f) {
						const float nx = std::clamp(mc->cursorPosX / mc->screenWidthX, 0.0f, 1.0f);
						const float ny = std::clamp(mc->cursorPosY / mc->screenWidthY, 0.0f, 1.0f);
						px = std::clamp(static_cast<int>(std::lround(nx * static_cast<float>(clientW - 1))), 0, clientW - 1);
						py = std::clamp(static_cast<int>(std::lround(ny * static_cast<float>(clientH - 1))), 0, clientH - 1);
						m_fallbackX = static_cast<float>(px);
						m_fallbackY = static_cast<float>(py);
						m_hasFallbackPos = true;
					} else {
						if (!m_hasFallbackPos) {
							m_fallbackX = static_cast<float>(clientW) * 0.5f;
							m_fallbackY = static_cast<float>(clientH) * 0.5f;
							m_hasFallbackPos = true;
						}
						m_fallbackX = std::clamp(m_fallbackX + static_cast<float>(a_dx), 0.0f, static_cast<float>(clientW - 1));
						m_fallbackY = std::clamp(m_fallbackY + static_cast<float>(a_dy), 0.0f, static_cast<float>(clientH - 1));
						px = std::clamp(static_cast<int>(std::lround(m_fallbackX)), 0, clientW - 1);
						py = std::clamp(static_cast<int>(std::lround(m_fallbackY)), 0, clientH - 1);
					}
					runtime.OnGameWindowMouseAbsolute(px, py, clientW, clientH);
				};

				for (const RE::InputEvent* ev = *a_event; ev; ev = ev->next) {
					switch (ev->GetEventType()) {
					case RE::INPUT_EVENT_TYPE::kMouseMove: {
						if (const auto* mm = ev->AsMouseMoveEvent()) {
							g_sawDirectInputMouse.store(true, std::memory_order_release);
							runtime.OnGameWindowMouseRelative(mm->mouseInputX, mm->mouseInputY);
							syncCursor(mm->mouseInputX, mm->mouseInputY);
						}
						break;
					}
					case RE::INPUT_EVENT_TYPE::kButton: {
						const auto* btn = ev->AsButtonEvent();
						if (!btn || btn->GetDevice() != RE::INPUT_DEVICE::kMouse) {
							break;
						}
						g_sawDirectInputMouse.store(true, std::memory_order_release);
						syncCursor(0, 0);

						const auto idCode = btn->GetIDCode();
						if (idCode == RE::BSWin32MouseDevice::Key::kWheelUp) {
							if (btn->IsDown()) {
								runtime.OnGameWindowMouseWheel(120);
							}
							break;
						}
						if (idCode == RE::BSWin32MouseDevice::Key::kWheelDown) {
							if (btn->IsDown()) {
								runtime.OnGameWindowMouseWheel(-120);
							}
							break;
						}

						const int mapped = MapSkyrimMouseButton(idCode);
						if (mapped < 0) {
							break;
						}
						const auto bit = static_cast<std::uint8_t>(1u << mapped);
						if (btn->IsDown() && !(m_heldMask & bit)) {
							m_heldMask |= bit;
							runtime.OnGameWindowMouseButton(mapped, true);
						} else if (!btn->IsPressed() && (m_heldMask & bit)) {
							m_heldMask &= static_cast<std::uint8_t>(~bit);
							runtime.OnGameWindowMouseButton(mapped, false);
						}
						break;
					}
					default:
						break;
					}
				}

				return RE::BSEventNotifyControl::kContinue;
			}

		private:
			std::uint8_t m_heldMask{ 0 };
			float        m_fallbackX{ 0.0f };
			float        m_fallbackY{ 0.0f };
			bool         m_hasFallbackPos{ false };
		};
	}

	bool Install()
	{
		if (g_installed.load(std::memory_order_acquire)) {
			return true;
		}
		auto* dm = RE::BSInputDeviceManager::GetSingleton();
		if (!dm) {
			REX::WARN("SkyrimMouseSink: BSInputDeviceManager singleton is null; DirectInput mouse sink not installed");
			return false;
		}
		static auto* const instance = new Sink;
		dm->AddEventSink(instance);
		g_installed.store(true, std::memory_order_release);
		REX::INFO("SkyrimMouseSink: registered with BSInputDeviceManager");
		return true;
	}

	bool SawDirectInputMouse() noexcept
	{
		return g_sawDirectInputMouse.load(std::memory_order_acquire);
	}
}
