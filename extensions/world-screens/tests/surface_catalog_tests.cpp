#include "World/SurfaceCatalog.h"
#include "World/WorldAssets.h"

#include <cstdio>
#include <cstdlib>

namespace
{
	unsigned checks{};
	void Check(bool condition, const char* name)
	{
		++checks;
		if (!condition) {
			std::fprintf(stderr, "FAILED: %s\n", name);
			std::exit(1);
		}
	}

	OSFUI::WorldTexture::SurfaceDesc Feed(const char* id)
	{
		return {id, {}, 1280, 720};
	}
}

int main()
{
	using namespace OSFUI::WorldTexture;
	const auto first = Feed("alpha/screen");
	const auto second = Feed("beta/screen");
	auto unnamed = Feed("");
	auto stale = Feed("stale/screen");
	stale.texture = OSFUI::WorldAssets::TexturePath("alpha/screen"); // a supplied value is ignored
	auto oversized = Feed("oversized/screen");
	oversized.width = 4097;
	auto empty = Feed("empty/screen");
	empty.height = 0;
	const std::vector mixed{unnamed, first, stale, oversized, empty, second};
	const auto selected = SelectSupportedSurfaces(mixed);
	Check(selected.accepted.size() == 3 && selected.rejected.size() == 3,
		"unnamed and badly sized feeds do not disable valid content");
	Check(selected.accepted[0].id == first.id && selected.accepted[1].id == stale.id && selected.accepted[2].id == second.id,
		"accepted feed indices preserve discovery order");
	for (const auto& accepted : selected.accepted) {
		Check(accepted.texture == OSFUI::WorldAssets::TexturePath(accepted.id) &&
			OSFUI::WorldAssets::IsGeneratedPath(accepted.texture), "feed identity is derived from its view ID");
	}
	Check(selected.rejected[0].id == unnamed.id && selected.rejected[1].id == oversized.id &&
		selected.rejected[2].id == empty.id, "rejections identify each offending view");

	const auto duplicate = Feed("ALPHA/screen");
	const std::vector repeated{first, duplicate, first, second};
	const auto unique = SelectSupportedSurfaces(repeated);
	Check(unique.accepted.size() == 2 && unique.rejected.size() == 2,
		"duplicate IDs and asset claims do not disable unrelated feeds");
	Check(unique.accepted[0].id == first.id && unique.accepted[1].id == second.id,
		"first valid claim wins without changing subsequent valid indices");

	const std::vector invalid{unnamed, oversized, empty};
	Check(SelectSupportedSurfaces(invalid).accepted.empty(), "all-invalid content admits no feeds");
	Check(SelectSupportedSurfaces({}).accepted.empty(), "empty content admits no feeds");
	std::printf("surface catalog: %u checks passed\n", checks);
}
