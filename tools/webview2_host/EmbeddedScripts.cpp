#include "EmbeddedScripts.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <array>
#include <initializer_list>
#include <limits>

namespace osfui::webview2
{
	namespace
	{
		const unsigned char kBridgeCore[] = {
#include "bridge-core.js.h"
		};
		const unsigned char kBridgeShim[] = {
#include "bridge-shim.js.h"
		};
		const unsigned char kLegacyTransport[] = {
#include "web-transport.js.h"
		};
		const unsigned char kPrismaCompat[] = {
#include "prisma-compat.js.h"
		};
		const unsigned char kNetworkGuard[] = {
#include "network-guard.js.h"
		};
		const unsigned char kMouseInput[] = {
#include "mouse-input.js.h"
		};
		const unsigned char kFormControls[] = {
#include "form-controls.js.h"
		};
		const unsigned char kPerformanceOverlay[] = {
#include "performance-overlay.js.h"
		};

		template <std::size_t N>
		[[nodiscard]] std::wstring LoadScript(const unsigned char (&a_data)[N])
		{
			static_assert(N > 0 && N - 1 <= static_cast<std::size_t>((std::numeric_limits<int>::max)()));
			const auto size = static_cast<int>(N - 1);  // bin2c appends a NUL terminator
			const auto* data = reinterpret_cast<const char*>(a_data);
			const auto chars = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, size, nullptr, 0);
			if (chars <= 0) return {};
			std::wstring result(static_cast<std::size_t>(chars), L'\0');
			if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, size, result.data(), chars) != chars) {
				return {};
			}
			return result;
		}

		[[nodiscard]] std::wstring Concat(std::initializer_list<std::wstring> a_parts)
		{
			std::wstring result;
			for (const auto& part : a_parts) {
				if (part.empty()) return {};
				result += part;
			}
			return result;
		}
	}

	const std::wstring& GetFormControlsScript()
	{
		static const auto controls = LoadScript(kFormControls);
		return controls;
	}

	const std::wstring& GetDocumentScript(const bool a_legacy, const bool a_devMode, const bool a_prisma)
	{
		static const auto frameScripts = Concat({ LoadScript(kNetworkGuard), LoadScript(kMouseInput) });
		// The shared bridge core is a function expression; bridge-shim.js supplies its call arguments.
		static const auto bridge = Concat({ GetFormControlsScript(), LoadScript(kBridgeCore), LoadScript(kBridgeShim) });
		static const auto legacy = LoadScript(kLegacyTransport);
		static const auto prisma = LoadScript(kPrismaCompat);
		static const auto performance = LoadScript(kPerformanceOverlay);
		if (a_prisma) {
			static const std::array<std::wstring, 2> prismaScripts{
				Concat({ frameScripts, bridge, prisma }),
				Concat({ frameScripts, bridge, prisma, performance }),
			};
			return prismaScripts[a_devMode ? 1 : 0];
		}
		static const std::array<std::wstring, 4> scripts{
			Concat({ frameScripts, bridge }),
			Concat({ frameScripts, bridge, legacy }),
			Concat({ frameScripts, bridge, performance }),
			Concat({ frameScripts, bridge, legacy, performance }),
		};
		return scripts[(a_legacy ? 1 : 0) + (a_devMode ? 2 : 0)];
	}
}
