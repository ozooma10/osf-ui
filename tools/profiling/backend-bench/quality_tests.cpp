#include "Quality.h"
#include <string_view>

int main()
{
    using namespace bench::quality;
    const json valid = {{"width",2560},{"height",1440},{"dpr",1.5},{"canvas",{3840,2160}},
        {"canvas_css",{2560,1440}},{"transform",{1.5,0,0,1.5,0,0}},{"marker",{32,32}},{"marker_css",{32,32}}};
    if (!MatchesGeometry(valid)) return 1;
    for (const auto& field : {"width","height","dpr","canvas","canvas_css","transform","marker","marker_css"}) {
        auto reduced = valid;
        reduced[field] = 1;
        if (MatchesGeometry(reduced)) return 2;
    }

    std::vector<std::uint8_t> pixels(24*24*4);
    for (int y=0; y<24; ++y) for (int x=0; x<24; ++x) {
        const auto off=4*(y*24+x);
        const auto color = ((y<8 ? x : y<16 ? y : x+y) & 1) ? 230 : 20;
        for (int c=0;c<3;++c) pixels[off+c] = static_cast<std::uint8_t>(color);
        pixels[off+3] = 255;
    }
    const auto detail=Detail(pixels);
    if (!Resolved(detail)) return 3;
    auto candidate=json::array({detail,detail,detail});
    const auto reference=candidate;
    if (!MatchesReference(candidate,reference)) return 4;
    candidate[2]["samples"][63] = reference[2]["samples"][63].get<int>() + 9;
    if (MatchesReference(candidate,reference)) return 5;
    pixels[4*(4*24+4)+3] = 128;
    if (Resolved(Detail(pixels))) return 6;
    std::fill(pixels.begin(),pixels.end(),255);
    if (Resolved(Detail(pixels))) return 7;

    std::vector<std::uint8_t> scene(32*32*4,255);
    for(size_t i=0;i<1024;i++)for(size_t c=0;c<3;c++)
        scene[4*i+c]=static_cast<std::uint8_t>(i%3==0?17:i%3==1?100:238);
    const auto photo=StaticTile(scene);
    if(TileDifference(photo,photo).at("passed")!=true)return 8;
    auto changed=photo;
    for(int i=0;i<64;++i)changed[i]=0;
    if(TileDifference(changed,photo).at("passed")!=false)return 9;
    const json caps={{"secure",true},{"webgl",{{"available",true},{"rgba",{64,128,191,255}}}},
        {"webgl2",{{"available",true}}},{"webgpu",{{"api",true},{"adapter",true},{"values",{10,17,31,59}}}}};
    auto fallback=caps;
    fallback["webgpu"]={{"api",true},{"adapter",false}};
    if(!MatchesCapabilities(caps,caps)||MatchesCapabilities(fallback,caps))return 10;

    const Rgba dark{60,62,62,255}, light{188,190,190,255};
    const PixelPair decoded{dark,light}, reversed{light,dark};
    const auto darkPhase=VideoPhase(decoded), lightPhase=VideoPhase(reversed);
    if(!darkPhase || std::string_view(darkPhase)!="left_dark")return 11;
    if(!lightPhase || std::string_view(lightPhase)!="left_light")return 12;
    if(VideoPhase({dark,dark}) || VideoPhase({light,light}))return 13;
    if(!OpaqueGray({60,64,68,255},64,4) || OpaqueGray({64,69,64,255},64,4))return 14;
    if(OpaqueGray({64,64,64,254},64,4))return 15;
    for(size_t sample=0;sample<decoded.size();++sample){
        auto missing=decoded;
        missing[sample][3]=0;
        if(VideoPhase(missing) || SameCapturedPixels(missing,decoded))return 16;
        for(size_t channel=0;channel<decoded[sample].size();++channel){
            auto drift=decoded;
            drift[sample][channel]-=4;
            if(!SameCapturedPixels(drift,decoded) || !SameCapturedPixels(decoded,drift))return 17;
            --drift[sample][channel];
            if(SameCapturedPixels(drift,decoded) || SameCapturedPixels(decoded,drift))return 18;
        }
    }
    if(!SameCapturedPixels(decoded,decoded) || SameCapturedPixels(reversed,decoded))return 19;
}
