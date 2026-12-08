#pragma once

#include "BrowserMessages.h"
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace osfui::webview2
{
	using namespace osfui::browser;
	// Serialize CDP calls to preserve order. Browser STA only; ignore callbacks after Close.
	class CdpInputQueue : public std::enable_shared_from_this<CdpInputQueue>
	{
	public:
		using Completion = std::function<void(bool)>;
		using Task = std::function<void(Completion)>;
		using Dispatch = std::function<void(const std::string&, const nlohmann::json&, Completion)>;
		using Clock = std::chrono::steady_clock;
		CdpInputQueue(Dispatch a_dispatch, std::function<void()> a_failure,
			std::function<void(Clock::time_point)> a_schedule = {}) :
			m_dispatch(std::move(a_dispatch)), m_failure(std::move(a_failure)), m_schedule(std::move(a_schedule)) {}
		Clock::time_point CheckTimeout(Clock::time_point a_now)
		{
			const auto self = weak_from_this().lock();
			if (!m_closed && m_busy && a_now >= m_deadline) Fail();
			return !m_closed && m_busy ? m_deadline : Clock::time_point::max();
		}

		void Push(std::string a_method, nlohmann::json a_params)
		{
			PushTask([dispatch = m_dispatch, method = std::move(a_method), params = std::move(a_params)](Completion done) {
				dispatch(method, params, std::move(done));
			});
		}

		// Queue browser checks with their CDP commands so ordering and cancellation match.
		void PushTask(Task a_task)
		{
			if (m_closed) return;
			if (m_pending.size() >= 256) { Fail(); return; }
			m_pending.push_back(std::move(a_task));
			Pump();
		}

		void Close()
		{
			m_closed = true;
			m_pending.clear();
			m_dispatch = {};
			m_failure = {};
		}

	private:
		void Fail()
		{
			const auto self = weak_from_this().lock();
			auto failure = m_failure;
			Close();
			if (failure) failure();
		}
		void Pump()
		{
			if (m_closed || m_busy || m_pending.empty()) return;
			m_busy = true;
			m_deadline = Clock::now() + std::chrono::seconds(5);
			if (m_schedule) m_schedule(m_deadline);
			// Keep arguments alive even if a synchronous failure closes the queue.
			const auto command = m_pending.front();
			command([self = shared_from_this()](bool ok) {
				if (self->m_closed) return;
				if (!ok) { self->Fail(); return; }
				self->m_pending.pop_front();
				self->m_busy = false;
				self->Pump();
			});
		}
		Dispatch m_dispatch;
		std::function<void()> m_failure;
		std::function<void(Clock::time_point)> m_schedule;
		std::deque<Task> m_pending;
		bool m_busy{ false }, m_closed{ false };
		Clock::time_point m_deadline{};
	};

	inline nlohmann::json CdpKeyParams(const msg::Keyboard& a_key)
	{
		nlohmann::json out{
			{ "type", a_key.down ? "rawKeyDown" : "keyUp" },
			{ "windowsVirtualKeyCode", a_key.vk },
			{ "modifiers", a_key.modifiers },
			{ "autoRepeat", a_key.repeat },
			{ "isSystemKey", a_key.system },
			{ "isKeypad", a_key.keypad },
			{ "location", a_key.location },
		};
		if (!a_key.key.empty()) out["key"] = a_key.key;
		if (!a_key.code.empty()) out["code"] = a_key.code;
		return out;
	}

	class CdpPressedKeys
	{
	public:
		void Observe(const msg::Keyboard& a_key)
		{
			const auto id = std::pair{ a_key.vk, a_key.location };
			if (a_key.down) m_keys[id] = a_key;
			else m_keys.erase(id);
		}
		std::vector<msg::Keyboard> ReleaseAll()
		{
			std::vector<msg::Keyboard> releases;
			for (auto& [id, key] : m_keys) {
				key.down = false;
				key.repeat = false;
				key.modifiers = 0;
				releases.push_back(std::move(key));
			}
			m_keys.clear();
			return releases;
		}
	private:
		std::map<std::pair<std::uint32_t, std::uint32_t>, msg::Keyboard> m_keys;
	};

	struct CdpInputState
	{
		std::shared_ptr<CdpInputQueue> queue;
		CdpPressedKeys keys;
		std::optional<bool> focused;
		bool composing{};

		void Suspend()
		{
			if (queue) queue->Close();
			*this = {};
		}

		void SetFocus(bool a_focused)
		{
			// A synchronous dispatch or overflow failure can suspend this view inside Push.
			const auto input = queue;
			if (!input || focused == a_focused) return;
			focused = a_focused;
			if (!a_focused) {
				const bool cancelComposition = std::exchange(composing, false);
				for (const auto& key : keys.ReleaseAll())
					input->Push("Input.dispatchKeyEvent", CdpKeyParams(key));
				if (cancelComposition) {
					input->Push("Input.imeSetComposition", nlohmann::json{
						{ "text", "" }, { "selectionStart", 0 }, { "selectionEnd", 0 } });
				}
			}
			input->Push("Emulation.setFocusEmulationEnabled", nlohmann::json{ { "enabled", a_focused } });
		}
	};
}
