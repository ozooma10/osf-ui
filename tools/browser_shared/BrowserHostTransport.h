#pragma once

#include "BrowserBoundedQueue.h"
#include "BrowserPipe.h"
#include "BrowserPipeWriter.h"
#include "Core/Json.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace osfui::browser
{
	// Shared browser-host IPC session: owns the named pipe, bounded outbound writer,
	// coalescing inbound queue + reader thread, and ordered shutdown for both hosts.
	class HostTransport
	{
	public:
		struct Callbacks
		{
			std::function<void()> onWake;         // reader thread: message queued or peer disconnected
			std::function<void()> onWriteFailed;  // writer thread: outbound queue overflowed or pipe write failed
			std::function<void()> onOverflow;     // reader thread: inbound game-message queue reached capacity
			std::function<void()> onMalformed;    // reader thread: unparseable inbound JSON frame dropped
		};

		explicit HostTransport(std::size_t a_maxInbound, Callbacks a_callbacks = {}) :
			m_callbacks(std::move(a_callbacks)),
			m_inbound(a_maxInbound),
			m_outbound(m_pipe, [this] {
				m_disconnected.store(true, std::memory_order_release);
				if (m_callbacks.onWriteFailed) m_callbacks.onWriteFailed();
			})
		{}

		~HostTransport() { Stop(); }
		HostTransport(const HostTransport&) = delete;
		HostTransport& operator=(const HostTransport&) = delete;

		bool Connect(const std::wstring& a_pipeName, std::uint32_t a_timeoutMs,
			std::optional<std::uint32_t> a_expectedServerPid = std::nullopt)
		{
			m_pipe.PrepareForOpen();
			if (!m_pipe.Connect(a_pipeName, a_timeoutMs)) return false;
			if (a_expectedServerPid && m_pipe.ServerProcessId() != *a_expectedServerPid) {
				m_pipe.Close();
				return false;
			}
			return true;
		}

		// Synchronous single-message read before StartReader (used for initial handshake).
		bool ReadInitialMessage(std::string& a_payload, std::uint32_t a_timeoutMs)
		{
			return m_pipe.ReadMessage(a_payload, a_timeoutMs);
		}

		void StartWriter() { m_outbound.Start(); }

		// Install before starting either worker. Observers run on their respective pipe threads.
		void SetWireObservers(std::function<void(const std::string&)> a_read, std::function<void(const std::string&)> a_write)
		{
			m_readObserver = std::move(a_read);
			m_outbound.SetWriteObserver(std::move(a_write));
		}

		void StartReader()
		{
			if (!m_reader.joinable()) {
				m_reader = std::thread([this] { ReaderMain(); });
			}
		}

		PipeWriter::Result SendWire(std::string a_wire, std::unique_ptr<PipeWriter::HandleBatch> a_handles = {})
		{
			const auto result = m_outbound.Enqueue(std::move(a_wire), std::move(a_handles));
			if (result != PipeWriter::Result::Queued && result != PipeWriter::Result::InvalidPayload) {
				m_disconnected.store(true, std::memory_order_release);
			}
			return result;
		}

		PipeWriter::Result SendJson(const nlohmann::json& a_msg, std::unique_ptr<PipeWriter::HandleBatch> a_handles = {})
		{
			return SendWire(OSFUI::Json::Dump(a_msg), std::move(a_handles));
		}

		bool TryPop(BoundedQueue<nlohmann::json>::Item& a_out) { return m_inbound.TryPop(a_out); }
		[[nodiscard]] std::size_t PendingInbound() const { return m_inbound.Size(); }

		[[nodiscard]] bool Disconnected() const { return m_disconnected.load(std::memory_order_acquire); }
		bool TakeQueueOverflow() { return m_queueOverflow.exchange(false, std::memory_order_acq_rel); }
		[[nodiscard]] PipeWriter::Failure WriterFailure() const { return m_outbound.Failed(); }
		[[nodiscard]] std::string LastErrorText() const { return m_pipe.LastErrorText(); }

		// Closes inbound queue, drains/cancels outbound writer (which closes the pipe), then joins reader.
		void Stop(std::chrono::milliseconds a_drain = std::chrono::milliseconds::zero())
		{
			m_inbound.Close();
			m_outbound.Stop(a_drain);
			if (m_reader.joinable()) m_reader.join();
		}

		PipeWriter& Outbound() { return m_outbound; }

	private:
		void ReaderMain()
		{
			std::string payload;
			while (m_pipe.ReadMessage(payload)) {
				if (m_readObserver) m_readObserver(payload);
				auto message = OSFUI::Json::Parse(payload);
				if (!message) {
					if (m_callbacks.onMalformed) m_callbacks.onMalformed();
					continue;
				}
				const auto key = GameMessageCoalesceKey(
					OSFUI::Json::Get(*message, "type", ""),
					OSFUI::Json::Get(*message, "kind", ""),
					OSFUI::Json::Get(*message, "view", ""));
				const auto result = m_inbound.Push(std::move(*message), key);
				if (result == BoundedQueue<nlohmann::json>::PushResult::Full) {
					m_queueOverflow.store(true, std::memory_order_release);
					if (m_callbacks.onOverflow) m_callbacks.onOverflow();
					break;
				}
				if (result == BoundedQueue<nlohmann::json>::PushResult::Closed) break;
				if (m_callbacks.onWake) m_callbacks.onWake();
			}
			m_disconnected.store(true, std::memory_order_release);
			if (m_callbacks.onWake) m_callbacks.onWake();
		}

		Callbacks                    m_callbacks;
		std::function<void(const std::string&)> m_readObserver;
		Pipe                         m_pipe;
		BoundedQueue<nlohmann::json> m_inbound;
		PipeWriter                   m_outbound;
		std::thread                  m_reader;
		std::atomic_bool             m_disconnected{ false };
		std::atomic_bool             m_queueOverflow{ false };
	};
}
