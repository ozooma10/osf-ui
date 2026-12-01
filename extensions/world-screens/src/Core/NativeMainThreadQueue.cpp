#include "Core/NativeMainThreadQueue.h"

#include "RE/B/BSService.h"

namespace OSFUI::NativeMainThreadQueue
{
	namespace
	{
		class GuardedTask final : public RE::BSService::QueuedDelegate
		{
		public:
			GuardedTask(std::function<void()> a_task, std::string_view a_label, std::function<void()> a_onDrop) :
				_task(std::move(a_task)), _label(a_label), _onDrop(std::move(a_onDrop)) {}

			void Run() override
			{
				if (!OnMainThread()) {
					if (_onDrop) {
						try {
							_onDrop();
						} catch (...) {
							// Recovery must not escape the engine queue drain.
						}
					}
					REX::CRITICAL("NativeMainThreadQueue: dropped '{}' on thread {} (drain owner {})", _label,
						REX::W32::GetCurrentThreadId(), RE::BSService::TaskQueue::GetDrainOwnerThreadID());
					return;
				}

				try {
					_task();
				} catch (const std::exception& e) {
					REX::ERROR("NativeMainThreadQueue: '{}' threw '{}'; payload stopped", _label, e.what());
				} catch (...) {
					REX::ERROR("NativeMainThreadQueue: '{}' threw an unknown exception; payload stopped", _label);
				}
			}

		private:
			std::function<void()> _task;
			std::string _label;
			std::function<void()> _onDrop;
		};
	}

	bool OnMainThread()
	{
		const auto drainOwnerThreadId = RE::BSService::TaskQueue::GetDrainOwnerThreadID();
		return drainOwnerThreadId != 0 && REX::W32::GetCurrentThreadId() == drainOwnerThreadId;
	}

	bool Post(std::function<void()> a_task, std::string_view a_label, std::function<void()> a_onDrop)
	{
		if (OnMainThread()) {
			a_task();
			return true;
		}

		auto* queue = RE::BSService::TaskQueue::GetSingleton();
		if (!queue) {
			return false;
		}

		RE::BSService::QueuedDelegate* task = new GuardedTask(std::move(a_task), a_label, std::move(a_onDrop));
		queue->QueueTask(task);
		if (!task) {
			return true;
		}

		delete task;
		return false;
	}
}
