#pragma once

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace bench::quality
{
    using nlohmann::json;
    constexpr unsigned width = 2560, height = 1440;
    inline bool MatchesGeometry(const json& p)
    {
        return p.at("width") == width && p.at("height") == height && p.at("dpr") == 1.5 &&
            p.at("canvas") == json::array({3840,2160}) && p.at("canvas_css") == json::array({width,height}) &&
            p.at("transform") == json::array({1.5,0,0,1.5,0,0}) &&
            p.at("marker") == json::array({32,32}) && p.at("marker_css") == json::array({32,32});
    }

    // Each row tests 16 adjacent final pixels. The rows sample a horizontal
    // frequency, a vertical frequency and both checkerboard parities.
    inline json Detail(const std::vector<std::uint8_t>& bgra)
    {
        if (bgra.size() != 24*24*4) throw std::runtime_error("Wrong detail tile size");
        json samples = json::array(), contrast = json::array();
        bool opaque = true;
        for (int group = 0; group < 4; ++group) {
            int sum = 0;
            for (int i = 0; i < 16; ++i) {
                const int x = group == 1 ? 4 : 4 + i;
                const int y = group == 0 ? 4 : group == 1 ? 8 + i % 8 : 18 + group % 2;
                const auto* p = &bgra[4*(y*24+x)];
                opaque &= p[3] == 255;
                const int value = (p[0] + p[1] + p[2]) / 3;
                samples.push_back(value);
                const bool white = (group == 0 ? x : group == 1 ? y : x + y) % 2 != 0;
                sum += white ? value : -value;
            }
            contrast.push_back(sum / 8.0);
        }
        return {{"samples",samples},{"contrast",contrast},{"opaque",opaque}};
    }

    inline bool Resolved(const json& tile)
    {
        return tile.at("opaque") == true && tile.at("contrast").size() == 4 &&
            std::all_of(tile.at("contrast").begin(),tile.at("contrast").end(),[](const auto& c){return c.template get<double>() >= 24;});
    }

    inline bool MatchesReference(const json& tiles, const json& reference)
    {
        if (tiles.size() != 3 || reference.size() != 3) return false;
        for (unsigned layer = 0; layer < 3; ++layer) {
            const auto& a = tiles.at(layer).at("samples");
            const auto& b = reference.at(layer).at("samples");
            if (!Resolved(reference.at(layer)) || a.size() != 64 || b.size() != a.size()) return false;
            for (unsigned i = 0; i < a.size(); ++i)
                if (std::abs(a.at(i).get<int>() - b.at(i).get<int>()) > 8) return false;
        }
        return true;
    }

    inline json StaticTile(const std::vector<std::uint8_t>& bgra)
    {
        if (bgra.size() != 32*32*4) throw std::runtime_error("Wrong graphics sample dimensions");
        std::vector<unsigned> rgb;
        int dark=0, bright=0, edges=0;
        for (size_t i=0; i<bgra.size(); i+=4) {
            if (bgra[i+3] != 255) throw std::runtime_error("Unexpected alpha in opaque graphics fixture");
            const int mean = (bgra[i]+bgra[i+1]+bgra[i+2])/3;
            if (mean < 60) ++dark;
            else if (mean > 150) ++bright;
            else ++edges;
            rgb.push_back((bgra[i+2]<<16)|(bgra[i+1]<<8)|bgra[i]);
        }
        if (dark<16 || bright<16 || edges<8) throw std::runtime_error("Graphics region lacks dark, bright or intermediate pixels");
        return rgb;
    }

    // Compare every color channel from the same native framebuffer coordinates.
    inline json TileDifference(const json& pixels, const json& baseline)
    {
        if (pixels.size()!=1024 || baseline.size()!=pixels.size()) throw std::runtime_error("Incomplete graphics samples");
        std::vector<int> deltas;
        int sum=0;
        for (size_t i=0;i<pixels.size();++i) {
            const auto a=pixels.at(i).get<unsigned>(), b=baseline.at(i).get<unsigned>();
            for (const auto shift:{0,8,16}) {
                const int delta=std::abs(int((a>>shift)&255)-int((b>>shift)&255));
                deltas.push_back(delta);
                sum+=delta;
            }
        }
        std::sort(deltas.begin(),deltas.end());
        const double mean=static_cast<double>(sum)/deltas.size();
        const auto p99=deltas[(deltas.size()*99+99)/100-1];
        return {{"mean_abs",mean},{"p99_abs",p99},{"max_abs",deltas.back()},{"passed",mean<=2 && p99<=20}};
    }

    inline bool MatchesCapabilities(const json& candidate, const json& baseline)
    {
        return candidate.at("secure")==baseline.at("secure") && candidate.at("webgl")==baseline.at("webgl") &&
            candidate.at("webgl2")==baseline.at("webgl2") && candidate.at("webgpu")==baseline.at("webgpu");
    }

    using Rgba = std::array<int,4>;
    using PixelPair = std::array<Rgba,2>;

    inline bool OpaqueGray(const Rgba& pixel, int gray, int tolerance)
    {
        return pixel[3]==255 && std::all_of(pixel.begin(),pixel.begin()+3,
            [&](int channel){return std::abs(channel-gray)<=tolerance;});
    }
    inline const char* VideoPhase(const PixelPair& pair)
    {
        // Limited-range H.264 Y=71 and Y=181 decode to approximately 64 and
        // 192 in full-range RGB. Allow BT.709 conversion and rounding.
        if(OpaqueGray(pair[0],64,12) && OpaqueGray(pair[1],192,12))return "left_dark";
        if(OpaqueGray(pair[0],192,12) && OpaqueGray(pair[1],64,12))return "left_light";
        return nullptr;
    }
    inline bool SameCapturedPixels(const PixelPair& actual, const PixelPair& reference)
    {
        for(size_t i=0;i<actual.size();++i)for(size_t channel=0;channel<4;++channel)
            if(std::abs(actual[i][channel]-reference[i][channel])>4)return false;
        return true;
    }
}
