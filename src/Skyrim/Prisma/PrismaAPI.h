#pragma once

#include <cstdint>

namespace PRISMA_UI_API
{
	using PrismaView = std::uint64_t;

	enum class InterfaceVersion : std::uint8_t
	{
		V1 = 0,
		V2 = 1,
	};

	enum class ConsoleMessageLevel : std::uint8_t
	{
		Log = 0,
		Warning = 1,
		Error = 2,
		Debug = 3,
		Info = 4,
	};

	// Exact binary vtable matching StarkMP's Prisma UI 1.5.1 (slots 0..20, NO virtual destructor).
	class IVPrismaUI1
	{
	public:
		virtual PrismaView CreateView(const char* htmlPath, void (*onDomReadyCallback)(PrismaView)) noexcept = 0;
		virtual void Invoke(PrismaView view, const char* script, void (*callback)(const char*)) noexcept = 0;
		virtual void InteropCall(PrismaView view, const char* functionName, const char* argument) noexcept = 0;
		virtual void RegisterJSListener(PrismaView view, const char* functionName, void (*callback)(const char*)) noexcept = 0;
		virtual bool HasFocus(PrismaView view) noexcept = 0;
		virtual bool Focus(PrismaView view, bool pauseGame = false, bool disableFocusMenu = false) noexcept = 0;
		virtual void Unfocus(PrismaView view) noexcept = 0;
		virtual void Show(PrismaView view) noexcept = 0;
		virtual void Hide(PrismaView view) noexcept = 0;
		virtual bool IsHidden(PrismaView view) noexcept = 0;
		virtual int GetScrollingPixelSize(PrismaView view) noexcept = 0;
		virtual void SetScrollingPixelSize(PrismaView view, int pixelSize) noexcept = 0;
		virtual bool IsValid(PrismaView view) noexcept = 0;
		virtual void Destroy(PrismaView view) noexcept = 0;
		virtual void SetOrder(PrismaView view, int order) noexcept = 0;
		virtual int GetOrder(PrismaView view) noexcept = 0;
		virtual void CreateInspectorView(PrismaView view) noexcept = 0;
		virtual void SetInspectorVisibility(PrismaView view, bool visible) noexcept = 0;
		virtual bool IsInspectorVisible(PrismaView view) noexcept = 0;
		virtual void SetInspectorBounds(PrismaView view, float posX, float posY, unsigned int width, unsigned int height) noexcept = 0;
		virtual bool HasAnyActiveFocus() noexcept = 0;
	};

	// Exact binary vtable matching StarkMP's Prisma UI 1.5.1 (slot 21; NO virtual destructor here).
	class IVPrismaUI2 : public IVPrismaUI1
	{
	public:
		virtual void RegisterConsoleCallback(PrismaView view, void (*callback)(PrismaView, ConsoleMessageLevel, const char*)) noexcept = 0;
	};
}
