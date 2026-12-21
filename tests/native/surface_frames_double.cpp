#include "Surfaces/SurfaceFrames.h"
#include <atomic>
#include <functional>

namespace RuntimeTest
{
    std::atomic_bool surfaceGpuIdle{true}, surfaceGpuReady{true};
    std::function<void()> beforeSurfaceCopy, afterSurfaceIdleCheck;
}
namespace OSFUI
{
    struct SurfaceFrames::Impl {};
    SurfaceFrames::SurfaceFrames(std::shared_ptr<SharedFrameConsumer>) : m_impl(std::make_unique<Impl>()) {}
    SurfaceFrames::~SurfaceFrames() = default;
    API::Surfaces::FrameStatus SurfaceFrames::Copy(ID3D12Resource*, std::uint64_t, ID3D12CommandQueue*)
    {
        if (RuntimeTest::beforeSurfaceCopy) RuntimeTest::beforeSurfaceCopy();
        return {};
    }
    SurfaceFrames::DrawResult SurfaceFrames::RecordDraw(ID3D12GraphicsCommandList*, ID3D12Device*)
    {
        return std::unexpected(DrawError::NotReady);
    }
    const std::shared_ptr<SharedFrameConsumer>& SurfaceFrames::Consumer() const { static const std::shared_ptr<SharedFrameConsumer> none; return none; }
    bool SurfaceFrames::Idle()
    {
        const bool idle=RuntimeTest::surfaceGpuIdle;
        if (RuntimeTest::afterSurfaceIdleCheck) RuntimeTest::afterSurfaceIdleCheck();
        return idle;
    }
    bool SurfaceFrames::Ready() { return RuntimeTest::surfaceGpuReady; }
}
