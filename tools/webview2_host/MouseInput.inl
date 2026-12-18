			struct MouseButton {
				COREWEBVIEW2_MOUSE_EVENT_KIND down, up;
				COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS key;
				UINT32 data;
				std::string_view name;
			};
			static constexpr MouseButton kMouseButtons[]{
				{ COREWEBVIEW2_MOUSE_EVENT_KIND_LEFT_BUTTON_DOWN, COREWEBVIEW2_MOUSE_EVENT_KIND_LEFT_BUTTON_UP, COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_LEFT_BUTTON, 0, "left" },
				{ COREWEBVIEW2_MOUSE_EVENT_KIND_RIGHT_BUTTON_DOWN, COREWEBVIEW2_MOUSE_EVENT_KIND_RIGHT_BUTTON_UP, COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_RIGHT_BUTTON, 0, "right" },
				{ COREWEBVIEW2_MOUSE_EVENT_KIND_MIDDLE_BUTTON_DOWN, COREWEBVIEW2_MOUSE_EVENT_KIND_MIDDLE_BUTTON_UP, COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_MIDDLE_BUTTON, 0, "middle" },
				{ COREWEBVIEW2_MOUSE_EVENT_KIND_X_BUTTON_DOWN, COREWEBVIEW2_MOUSE_EVENT_KIND_X_BUTTON_UP, COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_X_BUTTON1, XBUTTON1, "Mouse 4" },
				{ COREWEBVIEW2_MOUSE_EVENT_KIND_X_BUTTON_DOWN, COREWEBVIEW2_MOUSE_EVENT_KIND_X_BUTTON_UP, COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_X_BUTTON2, XBUTTON2, "Mouse 5" },
			};

			[[nodiscard]] static COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS MouseVirtualKeys(std::uint8_t a_buttons) noexcept
			{
				UINT32 keys = COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_NONE;
				for (int i = 0; i < std::ssize(kMouseButtons); ++i) if (a_buttons & (1u << i)) keys |= kMouseButtons[i].key;
				return static_cast<COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS>(keys);
			}

			[[nodiscard]] static std::string DescribeMouseButtons(std::uint8_t a_buttons)
			{
				std::string result;
				for (int i = 0; i < std::ssize(kMouseButtons); ++i) if (a_buttons & (1u << i)) {
					if (!result.empty()) result += ',';
					result += kMouseButtons[i].name;
				}
				return result.empty() ? "none" : result;
			}

			// Release synthetic button-downs that would otherwise stay held across a view boundary.
			void RecoverPressedMouseButtons(View& a_view, std::string_view a_reason)
			{
				const auto pressed = a_view.mouseButtons;
				a_view.mouseButtons = 0;
				if (pressed == 0) return;

				auto remaining = pressed;
				std::uint8_t failed = 0;
				for (int i = 0; i < std::ssize(kMouseButtons); ++i) {
					const auto bit = static_cast<std::uint8_t>(1u << i);
					if ((pressed & bit) == 0) continue;
					remaining &= static_cast<std::uint8_t>(~bit);
					const auto hr = a_view.compositionController ?
						a_view.compositionController->SendMouseInput(
							kMouseButtons[i].up, MouseVirtualKeys(remaining), kMouseButtons[i].data,
							POINT{ a_view.mouseX, a_view.mouseY }) :
						E_POINTER;
					if (FAILED(hr)) failed |= bit;
				}

				const auto recovery = ++syntheticMouseRecoveryCount;
				log.Warn(std::format("MouseInputRecovery #{}: view '{}' crossed '{}' with unmatched {} synthetic button-down; forced button-up delivery {}{}",
					recovery, a_view.id, a_reason, DescribeMouseButtons(pressed), failed == 0 ? "succeeded" : "failed for ", failed == 0 ? "" : DescribeMouseButtons(failed)));
			}

			void RecoverAllPressedMouseButtons(std::string_view a_reason)
			{
				for (auto& view : views) RecoverPressedMouseButtons(*view, a_reason);
			}

			void SendMouse(const json& a_msg)
			{
				if (!focusGranted || !windowActive) return;
				if (!pointerInputEnabled) return;
				const auto mouse = msg::FromJson<msg::Mouse>(a_msg);
				View* mouseView = inputTarget;
				if (!mouseView || !mouseView->suspension.AcceptsInput(mouseView->hidden) || !mouseView->domSeen || !mouseView->compositionController) return;
				const std::string& kind = mouse.kind;
				int x = mouse.x;
				int y = mouse.y;
				mouseView->mouseX = x; mouseView->mouseY = y;
				if (kind == "move") {
					capturedMouseX = std::clamp(x, 0, static_cast<int>(viewportWidth) - 1);
					capturedMouseY = std::clamp(y, 0, static_cast<int>(viewportHeight) - 1);
				}
				COREWEBVIEW2_MOUSE_EVENT_KIND eventKind{};
				UINT32 data = 0;
				auto buttons = mouseView->mouseButtons;
				if (kind == "move") {
					eventKind = COREWEBVIEW2_MOUSE_EVENT_KIND_MOVE;
				} else if (kind == "wheel") {
					eventKind = COREWEBVIEW2_MOUSE_EVENT_KIND_WHEEL;
					data = static_cast<UINT32>(mouse.wheel);
				} else {
					const int button = mouse.button;
					if (kind != "button" || button < 0 || button >= std::ssize(kMouseButtons)) return;
					const auto bit = static_cast<std::uint8_t>(1u << button);
					if (button >= 3 && !mouse.down && !(buttons & bit)) return;
					eventKind = mouse.down ? kMouseButtons[button].down : kMouseButtons[button].up;
					data = kMouseButtons[button].data;
					buttons = static_cast<std::uint8_t>(mouse.down ? buttons | bit : buttons & ~bit);
				}
				const auto virtualKeys = static_cast<COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS>(
					static_cast<UINT32>(MouseVirtualKeys(buttons)) | (mouse.modifiers & (MK_SHIFT | MK_CONTROL)));
				const auto hr = mouseView->compositionController->SendMouseInput(eventKind,
					virtualKeys, data, POINT{ x, y });
				if (SUCCEEDED(hr)) mouseView->mouseButtons = buttons;
			}
