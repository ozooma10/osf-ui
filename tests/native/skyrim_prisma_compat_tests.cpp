#include <cassert>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>

#include "Skyrim/Prisma/PrismaAPI.h"
#include "Skyrim/Prisma/PrismaCompatService.h"
#include "Skyrim/Prisma/PrismaControlMap.h"
#include "Views/ViewRecoveryTracker.h"
#include "Skyrim/Prisma/PrismaPathUtil.h"
#include "Skyrim/Settings/OSKConfig.h"
#include "Views/ViewPresentationController.h"

namespace OSFUI::Skyrim
{
	// Only the two engine bindings are stubbed. Exercise the real service and retry budget.
	nlohmann::json BuildSkyrimControlMapJson() { return nlohmann::json::object(); }
	std::optional<PrismaGamepadEvent> MapXInputToPrismaGamepad(std::uint32_t, bool) { return {}; }
}

namespace
{
	struct Host final : OSFUI::Skyrim::PrismaCompatService::RuntimeHost
	{
		std::string id;
		std::string invokeId;
		int shown{}, focused{};
		void InstantiatePrismaView(const OSFUI::ViewManifest& manifest) override { id = manifest.id; }
		void SetViewHidden(std::string_view, bool hidden) override { if (!hidden) ++shown; }
		void FocusPrismaView(std::string_view, bool pause, bool disable) override
		{
			assert(pause && disable);
			++focused;
		}
		void UnfocusPrismaView(std::string_view) override {}
		void SetViewOrder(std::string_view, int) override {}
		void DestroyPrismaView(std::string_view) override {}
		void PostToWeb(std::string_view, std::string_view payload) override
		{
			const auto msg = nlohmann::json::parse(payload);
			if (msg["kind"] == "prisma.invoke") invokeId = msg.at("id").get<std::string>();
		}
		void OpenDevTools(std::string_view) override {}
		void RegisterConsoleForwarder(std::string_view) override {}
		void DeliverVrKey(std::string_view, std::uint32_t, bool) override {}
		void DeliverVrChar(std::string_view, std::uint32_t) override {}
	};

	void TestColdOpenAndRecovery()
	{
		using namespace OSFUI::Skyrim;
		auto& service = PrismaCompatService::Get();
		Host host;
		assert(!service.Interface(PRISMA_UI_API::InterfaceVersion::V2));
		assert(!service.CreateView("mod/main.html", nullptr));
		service.SetEnabled(true);
		static int ready = 0;
		const auto view = service.CreateView("mod/main.html", [](std::uint64_t) { ++ready; });
		assert(view && service.Focus(view, true, true));
		service.Pump(host);
		service.SyncActiveFocus(std::nullopt);
		assert(!host.id.empty() && !host.shown && !host.focused);
		const auto id = host.id;
		service.HandleWebMessage(id, R"({"kind":"prisma.ready"})");
		service.Pump(host);
		assert(ready == 1 && !host.shown);
		service.OnViewLoad(id, false);
		service.Pump(host);
		assert(ready == 1 && host.shown == 1 && host.focused == 1);

		static bool staleCallback = false;
		service.Invoke(view, "1 + 1", [](const char*) { staleCallback = true; });
		service.Pump(host);
		assert(!host.invokeId.empty());
		service.SetOrder(view, 34);
		service.OnViewLoad(id, true);
		const nlohmann::json late{ { "kind", "prisma.invokeResult" }, { "id", host.invokeId }, { "result", "2" } };
		assert(service.HandleWebMessage(id, late.dump()) && !staleCallback);
		assert(!service.HasFocus(view));
		const auto retry = service.RetryManifest(id);
		assert(retry && retry->prisma && retry->id == id && retry->order == 34 && retry->entry == "mod/main.html");
		service.Pump(host);
		assert(host.shown == 1);
		service.OnViewLoad(id, false);
		service.Pump(host);
		assert(host.shown == 2 && ready == 2 && host.focused == 1);
		service.Hide(view);
		service.Pump(host);
		assert(service.RehydrateAll().size() == 1);
		service.OnViewLoad(id, false);
		service.Pump(host);
		assert(host.shown == 2 && ready == 3);
		service.Show(view);
		service.Pump(host);
		assert(host.shown == 3);

		const auto broken = service.CreateView("mod/missing.html", nullptr);
		service.Pump(host);
		OSFUI::ViewRecoveryTracker recovery;
		double now = 0;
		for (;;) {
			service.OnViewLoad(host.id, true);
			const auto result = recovery.ScheduleFailure(host.id, now);
			if (result.exhausted) break;
			now += result.retryDelay;
			assert(recovery.TakeDue(now).size() == 1 && service.RetryManifest(host.id));
			recovery.BeginAttempt(host.id);
		}
		service.ForgetFailedView(host.id);
		assert(!service.IsValid(broken) && !service.RetryManifest(host.id));
		assert(service.IsValid(view) && service.RehydrateAll().size() == 1);
		service.Pump(host);
		assert(host.shown == 3);
		service.Destroy(view);
		service.Pump(host);
	}

	struct MockPrisma final : public PRISMA_UI_API::IVPrismaUI2
	{
		int consoleCalls{ 0 };

		PRISMA_UI_API::PrismaView CreateView(const char*, void (*)(PRISMA_UI_API::PrismaView)) noexcept override { return 100; }
		void Invoke(PRISMA_UI_API::PrismaView, const char*, void (*)(const char*)) noexcept override {}
		void InteropCall(PRISMA_UI_API::PrismaView, const char*, const char*) noexcept override {}
		void RegisterJSListener(PRISMA_UI_API::PrismaView, const char*, void (*)(const char*)) noexcept override {}
		bool HasFocus(PRISMA_UI_API::PrismaView) noexcept override { return false; }
		bool Focus(PRISMA_UI_API::PrismaView, bool, bool) noexcept override { return true; }
		void Unfocus(PRISMA_UI_API::PrismaView) noexcept override {}
		void Show(PRISMA_UI_API::PrismaView) noexcept override {}
		void Hide(PRISMA_UI_API::PrismaView) noexcept override {}
		bool IsHidden(PRISMA_UI_API::PrismaView) noexcept override { return false; }
		int GetScrollingPixelSize(PRISMA_UI_API::PrismaView) noexcept override { return 101; }
		void SetScrollingPixelSize(PRISMA_UI_API::PrismaView, int) noexcept override {}
		bool IsValid(PRISMA_UI_API::PrismaView) noexcept override { return true; }
		void Destroy(PRISMA_UI_API::PrismaView) noexcept override {}
		void SetOrder(PRISMA_UI_API::PrismaView, int) noexcept override {}
		int GetOrder(PRISMA_UI_API::PrismaView) noexcept override { return 215; }
		void CreateInspectorView(PRISMA_UI_API::PrismaView) noexcept override {}
		void SetInspectorVisibility(PRISMA_UI_API::PrismaView, bool) noexcept override {}
		bool IsInspectorVisible(PRISMA_UI_API::PrismaView) noexcept override { return false; }
		void SetInspectorBounds(PRISMA_UI_API::PrismaView, float, float, unsigned int, unsigned int) noexcept override {}
		bool HasAnyActiveFocus() noexcept override { return false; }
		void RegisterConsoleCallback(PRISMA_UI_API::PrismaView, void (*)(PRISMA_UI_API::PrismaView, PRISMA_UI_API::ConsoleMessageLevel, const char*)) noexcept override
		{
			++consoleCalls;
		}
		virtual ~MockPrisma() = default;
	};

	void TestVtableSlotsMatchPrismaUi151Abi()
	{
		// StarkMP's PrismaUI.dll 1.5.1 has IVPrismaUI1 methods at slots 0..20 (NO dtor),
		// IVPrismaUI2::RegisterConsoleCallback at slot 21, and concrete dtor at slot 22.
		assert(static_cast<std::uint8_t>(PRISMA_UI_API::InterfaceVersion::V1) == 0u);
		assert(static_cast<std::uint8_t>(PRISMA_UI_API::InterfaceVersion::V2) == 1u);

		MockPrisma mock;
		auto** vft = *reinterpret_cast<void***>(&mock);

		using CreateViewFn = PRISMA_UI_API::PrismaView (*)(void*, const char*, void (*)(PRISMA_UI_API::PrismaView));
		using ScrollFn = int (*)(void*, PRISMA_UI_API::PrismaView);
		using GetOrderFn = int (*)(void*, PRISMA_UI_API::PrismaView);
		using RegisterConsoleFn = void (*)(void*, PRISMA_UI_API::PrismaView, void (*)(PRISMA_UI_API::PrismaView, PRISMA_UI_API::ConsoleMessageLevel, const char*));

		assert(reinterpret_cast<CreateViewFn>(vft[0])(&mock, "x", nullptr) == 100u);
		assert(reinterpret_cast<ScrollFn>(vft[10])(&mock, 1) == 101);
		assert(reinterpret_cast<GetOrderFn>(vft[15])(&mock, 1) == 215);

		reinterpret_cast<RegisterConsoleFn>(vft[21])(&mock, 1, nullptr);
		assert(mock.consoleCalls == 1);
		assert(vft[21] != vft[22]);
	}

	void TestPathNormalization()
	{
		using namespace OSFUI::Skyrim;

		assert(NormalizePrismaHtmlPath("MyMod\\index.html") == std::optional<std::string>("MyMod/index.html"));
		assert(NormalizePrismaHtmlPath("/MyMod/ui/app.html?tab=1#top") == std::optional<std::string>("MyMod/ui/app.html?tab=1#top"));
		assert(NormalizePrismaHtmlPath("file:///views/Wheeler/index.html") == std::optional<std::string>("Wheeler/index.html"));

		assert(!NormalizePrismaHtmlPath("").has_value());
		assert(!NormalizePrismaHtmlPath("/").has_value());
		assert(!NormalizePrismaHtmlPath("https://evil.example/a.html").has_value());
		assert(!NormalizePrismaHtmlPath("C:/Windows/win.ini").has_value());
		assert(!NormalizePrismaHtmlPath("../escape.html").has_value());
		assert(!NormalizePrismaHtmlPath("mod/%2e%2e/escape.html").has_value());

		assert(PrismaViewIdForHandle(42) == "prisma/v42");
		assert(ParsePrismaHandleFromViewId("prisma/v42") == std::optional<std::uint64_t>(42u));
		assert(!ParsePrismaHandleFromViewId("prisma/v0").has_value());
		assert(!ParsePrismaHandleFromViewId("mymod/hud").has_value());
	}

	void TestPresentationVisibilityFocusAndOrder()
	{
		OSFUI::ViewPresentationController ctrl;
		ctrl.AddInstantiated({ .id = "prisma/v1", .kind = OSFUI::ViewKind::Hud, .capturesInput = false, .pausesGame = false, .order = 5, .prisma = true });
		ctrl.AddInstantiated({ .id = "prisma/v2", .kind = OSFUI::ViewKind::Hud, .capturesInput = false, .pausesGame = false, .order = 2, .prisma = true });

		assert(ctrl.Open("prisma/v1"));
		assert(ctrl.Open("prisma/v2"));
		assert(ctrl.SetOrder("prisma/v2", 12));

		// Cannot focus a hidden Prisma view
		ctrl.Close("prisma/v2");
		assert(!ctrl.FocusPrismaView("prisma/v2", true, false));
		assert(ctrl.Open("prisma/v2"));

		// Focus with disableFocusMenu=true still captures input without OSKUI_FocusMenu
		assert(ctrl.FocusPrismaView("prisma/v1", true, true));
		assert(ctrl.ActiveView() != nullptr);
		assert(ctrl.ActiveView()->id == "prisma/v1");
		assert(ctrl.DesiredCapture());
		assert(ctrl.DesiredPause());
		assert(!ctrl.ActiveView()->useFocusMenu);

		// Unfocus releases capture/pause but keeps prisma/v1 visible as a HUD layer
		assert(ctrl.UnfocusPrismaView("prisma/v1"));
		assert(ctrl.ActiveView() == nullptr);
		assert(!ctrl.DesiredCapture());
		assert(!ctrl.DesiredPause());
		assert(ctrl.IsOpen("prisma/v1"));
		assert(ctrl.IsOpen("prisma/v2"));

		const auto layers = ctrl.DesiredLayers();
		assert(layers.size() == 2u);
		for (const auto& layer : layers) {
			assert(!layer.hidden);
			if (layer.id == "prisma/v2") assert(layer.z == 12);
		}
	}

	void TestConfigIniParsesPrismaCompatFlag()
	{
		const auto def = OSFUI::Skyrim::ParseOSKConfigIni("[General]\nDeveloperMode=false\n");
		assert(def.prismaCompat);

		const auto off = OSFUI::Skyrim::ParseOSKConfigIni("[Compat]\nPrismaCompat=false\n");
		assert(!off.prismaCompat);

		const auto on = OSFUI::Skyrim::ParseOSKConfigIni("[Compat]\nbPrismaCompat=1\n");
		assert(on.prismaCompat);
	}
}

int main()
{
	TestColdOpenAndRecovery();
	TestVtableSlotsMatchPrismaUi151Abi();
	TestPathNormalization();
	TestPresentationVisibilityFocusAndOrder();
	TestConfigIniParsesPrismaCompatFlag();
	std::cout << "skyrim_prisma_compat_tests: ok\n";
	return 0;
}
