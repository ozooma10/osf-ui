#pragma once

#if defined(OSFUI_GAME_SKYRIM)
#	include "Skyrim/Composite/D3D11Compositor.h"
namespace OSFUI
{
	using OverlayCompositor = D3D11Compositor;
}
#else
#	include "Composite/D3D12Compositor.h"
namespace OSFUI
{
	using OverlayCompositor = D3D12Compositor;
}
#endif
