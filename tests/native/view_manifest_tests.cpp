#include "Views/ViewManifest.h"
#include "Views/ViewManager.h"

#include "Core/Ids.h"
#include "Core/Json.h"
#include "Core/Log.h"
#include "Core/Utf8Path.h"
#include "stubs/check.h"
#include <fstream>
#include <iostream>

namespace
{
	std::filesystem::path MakeRoot()
	{
		const auto root = std::filesystem::temp_directory_path() /
			("osfui-view-manifest-" + std::to_string(
				std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(root / "demo.mod" / "terminal");
		return root;
	}

	void Write(const std::filesystem::path& a_path, std::string_view a_json)
	{
		std::ofstream out(a_path, std::ios::binary | std::ios::trunc);
		out << a_json;
		CHECK(out.good());
	}
}

namespace OSFUI::Log
{
	void WarnOnce(std::once_flag& a_flag, std::string_view a_message)
	{
		std::call_once(a_flag, [&] { REX::test::Log("WARN", std::string(a_message)); });
	}
	bool DebugEnabled() { return true; }
	void SetDebugLogging(bool) {}
}

int main()
{
	const auto root = MakeRoot();
	const auto path = root / "demo.mod" / "terminal" / "manifest.json";

	auto world = OSFUI::ViewManifest::Parse(path, {{"manifestVersion",1},{"kind","world"},{"texture","textures/osfui/feeds/test.dds"}});
    CHECK(world && world->kind == OSFUI::ViewKind::Surface && !world->capturesInput && !world->pausesGame && !world->fullscreen);
    auto fullscreen = OSFUI::ViewManifest::Parse(path, {{"manifestVersion",1},{"kind","world"},{"texture","x"},{"fullscreen",true}});
    CHECK(fullscreen && fullscreen->fullscreen);
    CHECK(!OSFUI::ViewManifest::Parse(path, {{"manifestVersion",1},{"fullscreen",true}}));
    CHECK(!OSFUI::ViewManifest::Parse(path, {{"manifestVersion",1},{"kind","world"}}));
    CHECK(!OSFUI::ViewManifest::Parse(path, {{"manifestVersion",1},{"kind","world"},{"texture","x"},{"width",4097}}));
    CHECK(!OSFUI::ViewManifest::Parse(path, {{"manifestVersion",1},{"kind","world"},{"texture","x"},{"launcher",true}}));

    // No "id" field: identity comes from the folder path alone.
	Write(path, R"({
		"manifestVersion": 1,
		"title": "Cargo terminal"
	})");
	auto manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest);
	CHECK(manifest && manifest->id == "demo.mod/terminal");
	CHECK(manifest && manifest->title == "Cargo terminal");
	CHECK(manifest && manifest->launcherMod.empty());
	Write(path, R"({"manifestVersion":1,"title":"Demo","launcher":true})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest && manifest->launcherMod == "demo.mod" && manifest->launcherModTitle == "Demo");
	for (const auto kind : { "menu", "hud" }) {
		manifest = OSFUI::ViewManifest::Parse(path, {{"manifestVersion", 1}, {"kind", kind}, {"launcher", false}});
		CHECK(manifest && manifest->launcherMod.empty() && manifest->launcherModTitle.empty());
	}
	Write(path, R"({"manifestVersion":1,"launcher":{}})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest && manifest->launcherMod == "demo.mod" && manifest->launcherModTitle == "demo.mod/terminal");
	Write(path, R"({"manifestVersion":1,"title":"Demo","launcher":{}})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest && manifest->launcherMod == "demo.mod" && manifest->launcherModTitle == "Demo");
	Write(path, R"({"manifestVersion":1,"launcher":{"modTitle":"Demo"}})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest && manifest->launcherMod == "demo.mod" && manifest->launcherModTitle == "Demo");
	Write(path, R"({"manifestVersion":1,"launcher":{"modId":"other.mod"}})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest && manifest->launcherMod == "other.mod" && manifest->launcherModTitle == "demo.mod/terminal");
	CHECK(manifest && manifest->id == "demo.mod/terminal" && manifest->mod == "demo.mod");
	Write(path, R"({"manifestVersion":1,"launcher":{"modId":"demo.mod","modTitle":"Demo"}})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest && manifest->launcherMod == "demo.mod" && manifest->launcherModTitle == "Demo");
	for (const auto invalid : {
		R"({"manifestVersion":1,"launcher":null})",
		R"({"manifestVersion":1,"launcher":0})",
		R"({"manifestVersion":1,"launcher":1})",
		R"({"manifestVersion":1,"launcher":"true"})",
		R"({"manifestVersion":1,"launcher":[]})",
		R"({"manifestVersion":1,"kind":"hud","launcher":true})",
		R"({"manifestVersion":1,"launcher":{"modId":null}})",
		R"({"manifestVersion":1,"launcher":{"modId":1}})",
		R"({"manifestVersion":1,"launcher":{"modId":""}})",
		R"({"manifestVersion":1,"launcher":{"modId":"Invalid ID"}})",
		R"({"manifestVersion":1,"kind":"hud","launcher":{}})",
		R"({"manifestVersion":1,"kind":"hud","launcher":{"modId":"demo"}})",
		R"({"manifestVersion":1,"launcher":{"modId":"demo","modTitle":1}})"
	}) {
		Write(path, invalid);
		CHECK(!OSFUI::ViewManifest::Load(path));
	}

	Write(path, R"({
		"manifestVersion": 1,
		"id": "some-old-name"
	})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest);
	CHECK(manifest && manifest->id == "demo.mod/terminal");

	Write(path, R"({
		"manifestVersion": 1,
		"entry": "index.html?mode=compact#inventory"
	})");
	manifest = OSFUI::ViewManifest::Load(path);
	CHECK(manifest);
	CHECK(manifest && manifest->entry == "index.html?mode=compact#inventory");
	for (const auto* entry : { "./index.html", ".\\index.html" }) {
		manifest = OSFUI::ViewManifest::Parse(path, {{"manifestVersion", 1}, {"entry", entry}});
		CHECK(manifest && manifest->entry == "index.html");
	}
	manifest = OSFUI::ViewManifest::Parse(path, {{"manifestVersion", 1}, {"entry", "ui\\./page.html?next=a/../b#./section"}});
	CHECK(manifest && manifest->entry == "ui/page.html?next=a/../b#./section");
	for (const auto* entry : { "ui/../index.html", "..\\index.html?q=1", "/ui/index.html" }) {
		CHECK(!OSFUI::ViewManifest::Parse(path, {{"manifestVersion", 1}, {"entry", entry}}));
	}

	Write(path, R"({ "kind": "hud" })");
	CHECK(!OSFUI::ViewManifest::Load(path));
	Write(path, R"({ "manifestVersion": 2, "kind": "hud" })");
	CHECK(!OSFUI::ViewManifest::Load(path));
	Write(path, R"({ "manifestVersion": 1, "kind": "future" })");
	CHECK(!OSFUI::ViewManifest::Load(path));

	// Unicode install paths are valid and survive URL parsing; one bad folder cannot abort discovery.
	const auto viewsRoot = root / u8"\u6a21\u7ec4" / "views";
	const auto addView = [&](const std::filesystem::path& a_mod, const std::filesystem::path& a_view) {
		const auto manifestPath = viewsRoot / a_mod / a_view / "manifest.json";
		std::filesystem::create_directories(manifestPath.parent_path());
		Write(manifestPath, R"({"manifestVersion":1})");
		return manifestPath;
	};
	const auto validPath = addView("Acme.widgets_2~demo", "main-menu");
	CHECK(OSFUI::ViewManifest::Load(validPath));
	// View folders accept characters that Settings launcher IDs do not.
	CHECK(!OSFUI::ViewManifest::Parse(validPath, {{"manifestVersion", 1}, {"launcher", nlohmann::json::object()}}));
	manifest = OSFUI::ViewManifest::Parse(validPath, {{"manifestVersion", 1}, {"launcher", {{"modId", "acme.widgets"}}}});
	CHECK(manifest && manifest->launcherMod == "acme.widgets" && manifest->id == "Acme.widgets_2~demo/main-menu");
	for (const auto& invalidMod : {
		std::filesystem::path(u8"\u6a21\u7ec4"), std::filesystem::path("bad name"),
		std::filesystem::path("bad+name"), std::filesystem::path("bad;name"),
		std::filesystem::path("bad%20name") }) {
		const auto invalidPath = addView(invalidMod, "main");
		CHECK(!OSFUI::ViewManifest::Load(invalidPath));
	}
	for (const auto& invalidView : {
		std::filesystem::path(u8"\u89c6\u56fe"), std::filesystem::path("bad view"),
		std::filesystem::path("bad_view") }) {
		CHECK(!OSFUI::ViewManifest::Load(addView("valid-mod", invalidView)));
	}
	for (const auto invalidMod : { ".", "..", "trailing.", "CON", "nul.json", "COM1", "osfui" }) {
		CHECK(!OSFUI::Ids::IsValidModId(invalidMod));
	}
	CHECK(OSFUI::Ids::IsAcceptedModId("osfui"));
	CHECK(OSFUI::Ids::ModOf("acme.widgets/panel") == "acme.widgets");
	CHECK(OSFUI::Ids::ModOf("osfui/settings/nested") == "osfui");
	CHECK(OSFUI::Ids::ModOf("acme.widgets") == "acme.widgets");
	CHECK(!OSFUI::Ids::IsValidQualifiedViewId("osfui/settings"));
	CHECK(!OSFUI::Ids::IsValidQualifiedViewId("osfui/keybinds"));

	const auto brokenPath = addView("broken", "main");
	// Remote mode can be requested only by the built-in world surface.
	const auto browserPath = root / "osfui.browser" / "tv" / "manifest.json";
	nlohmann::json browser = {{"manifestVersion",1},{"kind","world"},{"texture","x"},
		{"width",1920},{"height",1080},{"browser",{{"chrome","chrome.html"},{"chromeHeight",56}}}};
	auto builtIn = OSFUI::ViewManifest::Parse(browserPath,browser);
	CHECK(builtIn && builtIn->fullscreen && builtIn->browserChrome == "chrome.html" &&
		builtIn->entry == "chrome.html" && builtIn->browserChromeHeight == 56);
	CHECK(!OSFUI::ViewManifest::Parse(path,browser));
	for (const auto* kind : {"menu","hud"}) {
		auto invalid=browser; invalid["kind"]=kind;
		CHECK(!OSFUI::ViewManifest::Parse(browserPath,invalid));
	}
	for (const auto* entry : {"","../chrome.html","/chrome.html","https://example.com","a\\b","%2e%2e/page.html","a?b","a#b"}) {
		auto invalid=browser; invalid["browser"]["chrome"]=entry;
		CHECK(!OSFUI::ViewManifest::Parse(browserPath,invalid));
	}
	for (const auto height : {0,31,257,1080}) {
		auto invalid=browser; invalid["browser"]["chromeHeight"]=height;
		CHECK(!OSFUI::ViewManifest::Parse(browserPath,invalid));
	}
	for (const auto value : {nlohmann::json(false),nlohmann::json("chrome.html"),nlohmann::json::object()}) {
		auto invalid=browser; invalid["browser"]=value;
		CHECK(!OSFUI::ViewManifest::Parse(browserPath,invalid));
	}
	Write(brokenPath, "{ broken JSON");
	// Both diagnostics paths, including the parse-error catch, format Unicode filenames without throwing.
	CHECK(!OSFUI::Json::ParseFile(brokenPath));
	CHECK(!OSFUI::Json::ParseFile(viewsRoot / u8"\u4e0d\u5b58\u5728.json"));
	CHECK(REX::test::Entries().back().find(OSFUI::Utf8Path(viewsRoot)) != std::string::npos);

	OSFUI::ViewManager views;
	views.DiscoverAll(viewsRoot);
	CHECK(views.All().size() == 1);
	CHECK(views.Find("Acme.widgets_2~demo/main-menu"));
	views.DiscoverAll(root / u8"\u4e0d\u5b58\u5728");
	CHECK(views.All().empty());

	std::filesystem::remove_all(root);
	std::cout << "view_manifest_tests: " << g_checks << " checks, " << g_failures << " failures\n";
	return g_failures;
}
