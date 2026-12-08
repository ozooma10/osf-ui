#pragma once

inline void Bench::QualityCheck()
{
    phase="quality";
    mixed=false;
    for(const auto* id:{"bench/second","bench/third"}){
        if(!ready.contains(id))Send(msg::Navigate{.id=id,.entry="index.html",.logicalHeight=height});
        Send(msg::SetOrder{.view=id,.order=std::string(id)=="bench/second"?1:2});
        Send(msg::SetHidden{.view=id,.hidden=false,.presentationEpoch=1});
    }
    WaitUntil([&]{return ready.size()==3;},20,"three quality documents");
    modeReady.clear();
    for(const auto& view:ready)SetMode(view,"quality");
    WaitUntil([&]{return modeReady.size()==3;},10,"quality fixture acknowledgements");
    auto& evidence=result["quality"];
    evidence["ring"]={consumer.width,consumer.height};
    std::uint64_t inspected{};
    WaitUntil([&]{
        if(!lastComplete||consumer.serial==inspected)return false;
        inspected=consumer.serial;
        std::array<UINT,3> markers{};
        for(UINT layer=0;layer<3;++layer){
            const auto tile=consumer.Tile(layer*128,0,32);
            markers[layer]=bench::DecodeMarker(tile.data(),32*4);
        }
        evidence["markers"]=markers;
        return markers==std::array<UINT,3>{0x140001,0x150001,0x160001};
    },10,"matched complete frame with all three markers");

    // Inspect the same owned texture after the marker handshake. No Drain()
    // between these reads, so stale layers cannot be mixed across frames.
    const std::array<std::array<int,4>,5> expected{{
        {128,128,128,255},{96,96,96,255},{32,32,32,255},{128,128,128,128},{0,0,0,0}}};
    constexpr std::array<UINT,5> xs{128,384,640,912,1024};
    for(size_t i=0;i<xs.size();++i){
        const auto pixel=consumer.Pixel(xs[i],96);
        evidence["rgba"].push_back(pixel);
        for(int c=0;c<4;++c)if(std::abs(pixel[c]-expected[i][c])>2)
            throw std::runtime_error("Layer/alpha mismatch at x="+std::to_string(xs[i])+": "+json(pixel).dump());
    }
    for(UINT layer=0;layer<3;++layer){
        const auto detail=bench::quality::Detail(consumer.Tile(64+layer*320,256,24));
        evidence["detail"].push_back(detail);
        if(!bench::quality::Resolved(detail))
            throw std::runtime_error("Unresolved one-pixel canvas detail on layer "+std::to_string(layer)+": "+detail.at("contrast").dump());
    }
    consumer.Save(output/"quality.png");
    if(!qualityReference.empty()){
        std::ifstream stream(qualityReference);
        auto reference=json::parse(stream);
        if(reference.at("status")!="passed" || reference.at("quality").at("verified")!=true ||
           reference.at("quality").at("ring")!=evidence.at("ring") ||
           reference.at("quality").at("markers")!=evidence.at("markers") ||
           !bench::quality::MatchesReference(evidence.at("detail"),reference.at("quality").at("detail")))
            throw std::runtime_error("Quality reference mismatch: "+qualityReference.string());
        for(const auto& view:ready)
            if(!bench::quality::MatchesGeometry(reference.at("quality").at("pages").at("quality").at(view)))
                throw std::runtime_error("Reference used different canvas/viewport geometry on "+view);
        evidence["reference"]=qualityReference.string();
    }
    evidence["verified"]=true;
    if(graphicsQuality)GraphicsQualityCheck();
}

inline void Bench::GraphicsQualityCheck()
{
    phase="graphics-quality";
    for(const auto* sibling:{"bench/second","bench/third"})Send(msg::DestroyView{.view=sibling});
    Send(msg::Navigate{.id="bench/main",.entry="graphics.html",.logicalHeight=height});
    Send(msg::SetHidden{.view="bench/main",.hidden=false,.presentationEpoch=2});
    const std::string key="bench/main:graphics-quality";
    WaitUntil([&]{return runtimeReplies.contains(key);},25,"graphics draw/compute results");
    const auto& page=runtimeReplies.at(key);
    auto& graphics=result["quality"]["graphics"];
    graphics["page"]=page;
    if(!page.at("passed").get<bool>())throw std::runtime_error("Graphics fixture failed: "+page.dump());
    if(page.at("width")!=bench::quality::width || page.at("height")!=bench::quality::height || page.at("dpr")!=1.5)
        throw std::runtime_error("Graphics fixture lost the 1440p/150% geometry");
    if(!page.at("webgl").at("available").get<bool>()) throw std::runtime_error("WebGL draw/read unavailable");

    if(page.at("video")!=json{{"codec","H.264"},{"width",640},{"height",360},{"muted",true}})
        throw std::runtime_error("Graphics fixture did not play the expected inline video");
    WaitUntil([&]{return lastComplete&&lastMarker==0x1a0277;},10,"new graphics document in shared output");
    auto& captured=graphics["captured_surfaces"];
    UINT64 inspected{};
    WaitUntil([&]{
        if(!lastComplete||lastMarker!=0x1a0277||consumer.serial==inspected)return false;
        inspected=consumer.serial;
        const bench::quality::PixelPair gl{consumer.Pixel(320,128),consumer.Pixel(384,128)};
        const bench::quality::PixelPair video{consumer.Pixel(640,244),consumer.Pixel(960,244)};
        graphics["last_surface_sample"]={{"webgl",gl},{"video",video}};
        const char* state=bench::quality::VideoPhase(video);
        if(!state || !bench::quality::OpaqueGray(gl[0],64,4) || !bench::quality::OpaqueGray(gl[1],191,4)){
            if(!captured.empty())throw std::runtime_error("Visible WebGL/video layer lost during captured playback");
            return false;
        }
        // A complete shared texture must show the shader and the moving video
        // together. The DOM marker alone cannot satisfy either phase.
        captured[state]={{"webgl",gl},{"video",video}};
        return captured.size()==2;
    },10,"both video phases and visible WebGL shader in WGC output");
    consumer.Save(output/"graphics.png");
    const std::array<const char*,3> names{"canvas_curve","dom_text","scaled_png"};
    for(size_t i=0;i<names.size();++i)
        graphics["pixels"][names[i]]=bench::quality::StaticTile(consumer.Tile(static_cast<UINT>((i+1)*64),64,32));

    if(!qualityReference.empty()){
        std::ifstream stream(qualityReference);
        const auto comparison=json::parse(stream);
        const auto& previous=comparison.at("quality").at("graphics");
        if(previous.at("verified")!=true || !bench::quality::MatchesCapabilities(page,previous.at("page")))
            throw std::runtime_error("WebGL/WebGPU capability or readback differs from reference");
        for(const char* state:{"left_dark","left_light"})for(const char* surface:{"webgl","video"})
            if(!bench::quality::SameCapturedPixels(captured.at(state).at(surface).get<bench::quality::PixelPair>(),
                previous.at("captured_surfaces").at(state).at(surface).get<bench::quality::PixelPair>()))
                throw std::runtime_error(std::string("WGC ")+surface+" differs from reference during "+state);
        for(const auto* name:names){
            const auto delta=bench::quality::TileDifference(graphics.at("pixels").at(name),previous.at("pixels").at(name));
            graphics["difference"][name]=delta;
            if(!delta.at("passed").get<bool>())throw std::runtime_error(std::string("Rendered ")+name+" differs from reference: "+delta.dump());
        }
    }
    graphics["verified"]=true;
}
