#include "Render/BrowserHostRetirement.h"
#include "Render/BrowserNotifications.h"
#include "BrowserProtocol.h"
#include "check.h"

#include <atomic>
#include <iostream>
#include <stdexcept>

namespace
{
	using Notify = OSFUI::BrowserNotification;

	void CheckSessionBoundary()
	{
		using OSFUI::GameSession;
		OSFUI::BrowserNotifications queue;
		for (int i = 0; i < 32; ++i) CHECK(queue.Push({ .text = "earlier" }));
		CHECK(queue.Push({ .view = "mod/hud", .text = R"({"kind":"request","id":"old","name":"change","payload":{}})", .session = GameSession::Current() }));
		CHECK(queue.Push({ .view = "mod/hud", .text = R"({"kind":"send","name":"change","payload":{}})", .session = GameSession::Current() }));
		CHECK(queue.Push({ .view = "mod/hud", .text = R"({"kind":"send","name":"osfui.hello","payload":{}})", .session = GameSession::Current() }));
		CHECK(queue.TakeBatch().size() == 32); // the old command misses this tick's budget

		const auto vm = GameSession::Advance();
		const auto loaded = GameSession::Advance();
		CHECK(queue.Push({ .view = "mod/hud", .text = R"({"kind":"request","id":"new","name":"change","payload":{}})", .session = GameSession::Current() }));
		GameSession::Acknowledge(vm);
		CHECK(queue.TakeBatch().empty()); // a second reset raced the first tick
		GameSession::Acknowledge(loaded);
		auto batch = queue.TakeBatch();
		CHECK(batch.size() == 4);
		int calls = 0, cancellations = 0, greetings = 0;
		auto deliver = [&](const auto&, const auto& text) {
			const auto message = OSFUI::Json::Parse(text);
			CHECK(message.has_value());
			if (message->at("name") == "osfui.hello") ++greetings;
			else {
				CHECK(message->value("id", "") == "new");
				++calls;
			}
		};
		auto cancel = [&](const auto& view, const auto& text) {
			const auto message = OSFUI::Json::Parse(text);
			CHECK(view == "mod/hud" && message && message->at("id") == "old");
			CHECK(message->at("kind") == "error" && message->at("payload").at("code") == "game-load");
			++cancellations;
		};
		for (auto& item : batch) item.DispatchWeb(deliver, cancel);
		CHECK(calls == 1 && cancellations == 1 && greetings == 1);

		// Reset after TakeBatch but before dispatch must also retire the request.
		CHECK(queue.Push({ .view = "mod/hud", .text = R"({"kind":"request","id":"old","name":"change","payload":{}})", .session = GameSession::Current() }));
		auto local = queue.TakeBatch();
		const auto next = GameSession::Advance();
		CHECK(!local.front().DispatchWeb(deliver, cancel));
		CHECK(cancellations == 1);
		queue.DeferBatch(std::move(local));
		CHECK(queue.Push({ .kind = Notify::Kind::Load, .view = "mod/hud" }));
		CHECK(queue.TakeBatch().empty());
		GameSession::Acknowledge(next);
		for (auto& item : queue.TakeBatch()) CHECK(item.DispatchWeb(deliver, cancel));
		const auto remaining = queue.TakeBatch();
		CHECK(remaining.size() == 1 && remaining.front().kind == Notify::Kind::Load);
		CHECK(calls == 1 && cancellations == 2);
	}

	void CheckSharedOverlayTraffic(bool burst, int ticksPerSecond)
	{
		OSFUI::BrowserNotifications incoming;
		const std::string payload(osfui::browser::kMaxPageMessageBytes, 'x');
		const std::string views[]{ "hud/inventory-overlay", "journal/objective-overlay" };
		constexpr int perView = osfui::browser::kMaxPageMessagesPerSecond;
		int sent = 0, received = 0;
		std::size_t largestBatch = 0;
		auto drain = [&] {
			auto batch = incoming.TakeBatch();
			largestBatch = (std::max)(largestBatch, batch.size());
			std::size_t bytes = 0;
			for (const auto& item : batch) {
				CHECK(item.code == received && item.view == views[received % 2]);
				bytes += item.Bytes();
				++received;
			}
			CHECK(bytes <= 2 * 1024 * 1024);
			return !batch.empty();
		};
		auto sendPairs = [&](int pairs) {
			for (int i = 0; i < pairs; ++i) {
				for (const auto& view : views) {
					CHECK(incoming.Push({ .view = view, .text = payload, .code = sent }));
					++sent;
				}
			}
		};
		if (burst) {
			sendPairs(perView);
		} else {
			for (int second = 0; second < 8; ++second) {
				for (int tick = 0; tick < ticksPerSecond; ++tick) {
					sendPairs((tick + 1) * perView / ticksPerSecond - tick * perView / ticksPerSecond);
					drain();
				}
				CHECK(sent - received < 64);
			}
		}
		while (drain()) {}
		CHECK(sent == received);
		CHECK(largestBatch > 3); // four full payloads plus their view IDs exceed the normal 256 KiB budget
	}

	void CheckDiagnosticFlood()
	{
		OSFUI::BrowserNotifications incoming;
		const std::string line(8192, 'x');
		for (int i = 0; i < 2048; ++i) {
			const auto kind = i % 2 ? Notify::Kind::Console : Notify::Kind::Log;
			CHECK(incoming.Push({ .kind = kind, .text = line }));
		}
		CHECK(incoming.Push({ .kind = Notify::Kind::Console, .text = std::string(1024 * 1024, 'x') }));
		for (int i = 0; i < 1024; ++i) CHECK(incoming.Push({ .code = i }));
		CHECK(!incoming.Push({})); // functional messages retain their entire independent allowance
		CHECK(incoming.Push({ .kind = Notify::Kind::Log, .text = "best effort" }));
		CHECK(incoming.Push({ .kind = Notify::Kind::Fatal }));
		CHECK(incoming.Push({ .kind = Notify::Kind::Dead }));
		CHECK(!incoming.Push({ .kind = Notify::Kind::Dead })); // two reserved terminal records
		auto notifications = incoming.TakeBatch();
		int diagnostics = 0, received = 0;
		for (const auto& item : notifications) {
			if (item.Diagnostic()) ++diagnostics;
			if (item.kind == Notify::Kind::Web) CHECK(item.code == received++);
		}
		CHECK(received == 1024 && diagnostics > 0 && diagnostics <= 32);
		CHECK(notifications.back().kind == Notify::Kind::Dead);
		CHECK(incoming.Push({ .kind = Notify::Kind::Log, .text = line }));
		CHECK(incoming.TakeBatch().size() == 1); // allowance resets after draining
	}
}

int main()
{
	CheckSessionBoundary();
	OSFUI::BrowserNotifications incoming;
	for (int i = 0; i < 80; ++i) CHECK(incoming.Push({ .text = std::to_string(i) }));
	auto messages = incoming.TakeBatch();
	CHECK(messages.size() == 32 && messages.front().text == "0" && messages.back().text == "31");
	CHECK(incoming.Push({ .kind = Notify::Kind::Load, .view = "other" }));
	CHECK(incoming.Push({ .text = "after" }));
	messages = incoming.TakeBatch();
	CHECK(messages.size() == 49 && messages.front().text == "32" && messages.back().kind == Notify::Kind::Load);
	CHECK(incoming.TakeBatch().back().text == "after");
	for (int i = 0; i < 3; ++i) CHECK(incoming.Push({ .view = "previous", .text = std::string(128 * 1024, 'x') }));
	CHECK(incoming.TakeBatch().size() == 1); // view ID and payload bytes both count
	CHECK(incoming.Push({ .view = "keep", .text = "next" }));
	incoming.DiscardView("previous");
	messages = incoming.TakeBatch();
	CHECK(messages.size() == 1 && messages.front().view == "keep");
	CHECK(!incoming.Push({ .text = std::string(32 * 1024 * 1024 + 1, 'x') }));
	CHECK(incoming.Push({ .text = std::string(1024 * 1024, 'x') }));
	CHECK(incoming.TakeBatch().size() == 1); // one oversize message can always make progress
	for (int i = 0; i < 1024; ++i) CHECK(incoming.Push({}));
	CHECK(!incoming.Push({}));
	CHECK(incoming.Push({ .kind = Notify::Kind::Dead }));
	messages = incoming.TakeBatch();
	CHECK(messages.size() == 1025 && messages.back().kind == Notify::Kind::Dead);
	CHECK(incoming.Push({ .kind = Notify::Kind::Back }));
	incoming.Clear();
	CHECK(incoming.TakeBatch().empty());
	CheckSharedOverlayTraffic(true, 0);
	CheckSharedOverlayTraffic(false, 60);
	CheckSharedOverlayTraffic(false, 30);
	CheckDiagnosticFlood();

	using OSFUI::BrowserHostRetirement;
	using namespace std::chrono_literals;
	BrowserHostRetirement retirement(3);
	std::promise<void> entered, release;
	const auto released = release.get_future().share();
	std::atomic_bool finished{};
	CHECK(retirement.Start([&] { entered.set_value(); released.wait(); finished = true; }));
	entered.get_future().wait();
	CHECK(retirement.Pending());
	CHECK(!retirement.TakeReady()); // Runtime polling never waits on the old host.
	CHECK(!retirement.Start([] { throw std::runtime_error("overlapping retirement"); }));
	CHECK(retirement.Push("first", {}));
	CHECK(retirement.Push("second", "key")); // Keys travel with the replay; nothing coalesces here.
	CHECK(retirement.Push("third", "key"));
	CHECK(!retirement.Push("excess", {})); // Past capacity: dropped, and the completion overflows.
	CHECK(!retirement.TakeReady()); // Replay must not reach the retiring writer.
	release.set_value();
	retirement.Wait();
	const auto completed = retirement.TakeReady();
	CHECK(completed && completed->overflow && !completed->error);
	CHECK(finished.load() && !retirement.Pending());
	CHECK(completed->replay.size() == 3);
	CHECK(completed->replay[0].value == "first");
	CHECK(completed->replay[1].value == "second" && completed->replay[1].coalesceKey == "key");
	CHECK(completed->replay[2].value == "third");
	CHECK(!retirement.TakeReady()); // Completion is consumed exactly once.

	CHECK(retirement.Push("stale", {})); // Start discards anything pushed between retirements.
	CHECK(retirement.Start([] {}));
	retirement.Wait();
	const auto next = retirement.TakeReady();
	CHECK(next && next->replay.empty() && !next->overflow && !next->error);
	CHECK(retirement.Start([] { throw std::runtime_error("cleanup failed"); }));
	retirement.Wait();
	const auto failure = retirement.TakeReady();
	CHECK(failure && failure->error && !retirement.Pending());

	// Destruction retains ownership until cleanup finishes; no worker escapes.
	std::promise<void> destructorEntered, destructorRelease;
	const auto allowDestruction = destructorRelease.get_future().share();
	auto owner = std::async(std::launch::async, [&] {
		BrowserHostRetirement local(1);
		local.Start([&] { destructorEntered.set_value(); allowDestruction.wait(); });
	});
	destructorEntered.get_future().wait();
	CHECK(owner.wait_for(0ms) != std::future_status::ready);
	destructorRelease.set_value();
	CHECK(owner.wait_for(1s) == std::future_status::ready);
	owner.get();
	std::cout << "browser_host_retirement_tests: " << g_checks << " checks, " << g_failures << " failures\n";
	return g_failures;
}
