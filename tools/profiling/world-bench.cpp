#include "Engine.h"
#include "World/ScreenBindings.h"
#include "World/ScreenMaterial.h"
#include "World/WorldAssets.h"

#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

// The production registry runs with the same engine boundary as the binding tests.
// No appearance refresh or native material setter belongs to these demand timings.
namespace OSFUI::WorldAssets {
    std::string ScreenMaterialPath(std::string_view view, bool) { return std::string(view); }
}
namespace OSFUI::ScreenMaterial {
    bool Supported() { return true; }
    bool FullUV(RE::NiAVObject* root) { return root->fullUV; }
    std::uint32_t Current(RE::NiAVObject* root) { return root->material; }
    bool ApplyID(RE::NiAVObject*, std::uint32_t) { throw std::logic_error("Unexpected material write"); }
    bool Apply(RE::NiAVObject*, std::string_view) { throw std::logic_error("Unexpected material write"); }
}
void BindingTest::Enqueue(RE::TESObjectREFR**) { throw std::logic_error("Unexpected appearance refresh"); }

namespace
{
    namespace Registry = OSFUI::ScreenBindings;
    constexpr std::size_t viewCount = 64, referenceCount = 4096;

    template <class Operation, class Verify>
    nlohmann::json Measure(int iterations, Operation operation, Verify verify)
    {
        using Clock = std::chrono::steady_clock;
        std::vector<double> samples;
        for (int batch = 0; batch <= 21; ++batch) {
            const auto start = Clock::now();
            for (int i = 0; i < iterations; ++i) operation();
            const auto elapsed = std::chrono::duration<double, std::micro>(Clock::now() - start);
            verify();
            if (batch) samples.push_back(elapsed.count() / iterations);
        }
        return {{"iterations_per_batch", iterations}, {"batch_mean_us", samples}};
    }

    nlohmann::json Profile()
    {
        std::vector<std::string> views;
        for (std::size_t i = 0; i < viewCount; ++i) views.push_back("mod/screen-" + std::to_string(i));
        RE::TESForm base;
        base.id = 1;
        Registry::Enable(views, {base.id});
        RE::NiNode source;
        std::vector<RE::NiNode> roots(referenceCount);
        std::vector<RE::TESObjectREFR> refs(referenceCount);
        for (std::size_t i = 0; i < refs.size(); ++i) {
            auto& ref = refs[i];
            ref.id = static_cast<std::uint32_t>(i + 2);
            ref.data.objectReference = &base;
            Registry::OnSetup(&ref, &roots[i], &source);
            if (!Registry::Bind(ref.id, views[i % viewCount])) throw std::runtime_error("Initial binding refused");
        }

        std::vector<std::uint32_t> demand;
        std::uint64_t revision = 0;
        const auto snapshot = [&] { Registry::CopyDemandIfChanged(revision, demand); };
        snapshot();
        const auto initialRevision = revision;
        const std::vector<std::uint32_t> initial(viewCount, referenceCount / viewCount);
        nlohmann::json results;
        results["world_demand_unchanged_4096"] = Measure(100000, snapshot, [&] {
            if (!initialRevision || demand != initial || revision != initialRevision)
                throw std::runtime_error("Stable demand or its revision changed");
        });

        // Rotate one reference at a time between its original and adjacent view.
        // A prime batch size exposes partial rotations to the count check.
        std::size_t mutations = 0;
        const auto rebind = [&] {
            const auto index = mutations % referenceCount;
            const auto shift = 1 - (mutations / referenceCount) % 2;
            if (!Registry::Bind(refs[index].id, views[(index + shift) % viewCount]))
                throw std::runtime_error("Retargeting binding refused");
            ++mutations;
            snapshot();
        };
        results["world_demand_rebind_4096"] = Measure(997, rebind, [&] {
            std::vector<std::uint32_t> expected(viewCount);
            for (std::size_t i = 0; i < referenceCount; ++i) {
                const auto rebinds = mutations / referenceCount + (i < mutations % referenceCount);
                ++expected[(i + rebinds % 2) % viewCount];
            }
            if (demand != expected || revision == initialRevision) throw std::runtime_error("Bad demand after rebind");
        });
        return results;
    }
}

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc != 2) throw std::runtime_error("Pass an output JSON path");
        const auto results = Profile();
        std::ofstream out{std::filesystem::path(argv[1])};
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << results.dump(2) << '\n';
        out.close();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
