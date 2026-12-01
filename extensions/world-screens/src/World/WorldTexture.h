#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "OSFUI_Surfaces.h"
#include "World/SurfaceCatalog.h"

namespace OSFUI::WorldTexture
{
	inline constexpr std::uint64_t kDefaultBudgetBytes = 256ull * 1024 * 1024;

	// Configure before Install with the accepted list from SelectSupportedSurfaces, which
	// already rejects invalid and duplicate entries. Indices stay identical to the span.
	bool Configure(std::span<const SurfaceDesc> a_surfaces, std::uint64_t budgetBytes = kDefaultBudgetBytes);
	// Call once the renderer exists, before the placeholder material is loaded.
	// Hooks last for the process; outputs have engine and GPU ownership leases.
	bool               Install();
	[[nodiscard]] bool IsInstalled();

    void SetService(API::Surfaces::IService*);
    // Runtime tick reports all logical binding counts in Configure order. Copies run only while the engine
    // also holds the material; the lease (and its browser) is returned after a short grace without it.
    // Rendering stops before returning a released lease.
    void SetDemand(std::span<const std::uint32_t> bindingCounts);
    API::Surfaces::Handle Feed(std::size_t index);
}
