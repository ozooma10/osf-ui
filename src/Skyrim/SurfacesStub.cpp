// No-op stubs for unpublished Starfield World Screens SurfaceService on Skyrim (OSFUI_WORLD_VIEWS=0).

#include "Surfaces/SurfaceService.h"

namespace OSFUI
{
	void SurfaceService::Configure(const std::vector<ViewManifest>&) {}
	void SurfaceService::Initialize(MessageBridge&, bool, std::function<std::optional<std::string>()>,
		std::function<void(std::string_view)>) {}
	void SurfaceService::SyncSession() {}
	void SurfaceService::Update(bool) {}
	bool SurfaceService::WantsInteraction() const { return false; }
	void SurfaceService::UpdateInteraction(bool, bool, bool, const std::function<bool()>&) {}
	void SurfaceService::RequestBack() {}
	void SurfaceService::FinishInteraction(const char*) {}
	std::optional<std::string> SurfaceService::InputView() const { return std::nullopt; }
	std::optional<std::pair<std::uint32_t, std::uint32_t>> SurfaceService::FullscreenSize() const { return std::nullopt; }
	std::shared_ptr<SurfaceFrames> SurfaceService::FullscreenFrames() const { return nullptr; }
	bool SurfaceService::IsInstantiated(std::string_view) const { return false; }
	DevViewFiles::RefreshResult SurfaceService::RefreshModFiles(std::string_view, bool)
	{
		return DevViewFiles::RefreshResult::Unchanged;
	}
	bool SurfaceService::ReloadMod(std::string_view) { return false; }
	bool SurfaceService::HasAvailableViews() const { return false; }
	const char* SurfaceService::LoadState(std::string_view) const { return nullptr; }
	bool SurfaceService::Send(std::string_view, std::string_view) { return false; }

	void SurfaceService::VisitViews(API::Surfaces::Visitor, void*) noexcept {}
	bool SurfaceService::RegisterTick(API::Surfaces::Tick, void*) noexcept { return false; }
	API::Surfaces::Handle SurfaceService::Acquire(const char*) noexcept { return 0; }
	void SurfaceService::Release(API::Surfaces::Handle) noexcept {}
	API::Surfaces::FrameStatus SurfaceService::CopyFrame(API::Surfaces::Handle, ID3D12Resource*,
		std::uint64_t, ID3D12CommandQueue*) noexcept
	{
		return {};
	}
	bool SurfaceService::IsIdle(API::Surfaces::Handle) noexcept { return true; }
	API::Surfaces::Interaction SurfaceService::BeginInteraction(API::Surfaces::Handle,
		const API::Surfaces::InteractionOptions&, API::Surfaces::InteractionCallback, void*) noexcept
	{
		return 0;
	}
	bool SurfaceService::EndInteraction(API::Surfaces::Interaction) noexcept { return false; }
}
