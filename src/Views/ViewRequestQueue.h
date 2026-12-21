#pragma once

#include "Core/GameSession.h"

#include <atomic>
#include <vector>
#include <string>
#include <mutex>
#include <variant>
#include <cstdint>

namespace OSFUI
{
    enum class ViewPresentationRequest
    {
        Back
    };

    class ViewRequestQueue
    {
    public:
        struct ViewRequest
        {
            std::string view;
            bool        open;
            std::uint64_t requestId{}; // Nonzero activates only this launcher's retained frame.
            std::uint64_t session{ GameSession::Current() };
        };

        struct LauncherRequest
        {
            std::string view;
            std::uint64_t requestId;
            std::uint64_t session{ GameSession::Current() };
        };

        struct RelativePointerRequest
        {
            std::string view;
            bool        active{ false };
            std::uint64_t session{ GameSession::Current() };
        };

        struct BackUnhandled
        {
            std::string view;
            std::uint64_t presentationEpoch{};
            std::uint64_t session{ GameSession::Current() };
        };

        using Operation = std::variant<ViewPresentationRequest, ViewRequest, LauncherRequest, RelativePointerRequest, BackUnhandled>;

        void Enqueue(ViewPresentationRequest a_request);
        void EnqueueView(std::string a_viewId, bool a_open, std::uint64_t a_requestId = 0);
        void EnqueueLauncherOpen(std::string a_viewId, std::uint64_t a_requestId);
        void EnqueueRelativePointer(std::string a_viewId, bool a_active);
        void EnqueueBackUnhandled(std::string a_viewId, std::uint64_t a_epoch);
        // Take one batch in order; work added by callbacks waits for the next batch.
        std::vector<Operation> Take();

    private:
        std::mutex m_mutex;
        std::vector<Operation> m_presentation;
        std::atomic_bool m_hasPending{ false };
    };
}
