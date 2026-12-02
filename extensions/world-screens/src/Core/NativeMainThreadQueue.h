#pragma once

#include <functional>
#include <string_view>

namespace OSFUI::NativeMainThreadQueue
{
	// True while this thread is draining the engine's main-thread task queue.
	bool OnMainThread();

	// Runs a_task on the engine main thread: inline when already there, otherwise queued.
	// False means the queue is unavailable and a_task will never run. If the engine drains
	// the task off the main thread, a_onDrop runs instead of a_task.
	bool Post(std::function<void()> a_task, std::string_view a_label, std::function<void()> a_onDrop = {});
}
