#include "Graphics.h"
#include "OverlayPS.h"
#include "OverlayVS.h"
#include <dxgi1_4.h>
#include <algorithm>
#include <limits>

namespace osfui::cefhost
{
    namespace
    {
        void Check(HRESULT hr, const char* operation)
        {
            if (FAILED(hr)) throw GraphicsError(hr, operation);
        }
        void Check(const std::optional<browser::TextureRing::Error>& error)
        {
            if (error) throw GraphicsError(error->code, error->operation);
        }
    }
    Graphics::~Graphics()
    {
        if (copyEvent_) CloseHandle(copyEvent_);
    }
    void Graphics::Initialize(LUID adapter, HANDLE game, Send send, browser::TextureRing::Transport transport)
    {
        ComPtr<IDXGIFactory4> factory;
        Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
        ComPtr<IDXGIAdapter> dxgiAdapter;
        const HRESULT findHr = factory->EnumAdapterByLuid(adapter, IID_PPV_ARGS(&dxgiAdapter));
        // Shared-memory rings do not import GPU handles into Starfield's D3D12 device, so a
        // DXVK/vkd3d-proton LUID mismatch on multi-GPU Proton setups can safely fall back.
        if (FAILED(findHr) && transport != browser::TextureRing::Transport::SharedMemory) {
            Check(findHr, "Find Starfield graphics adapter");
        }
        constexpr D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        Check(D3D11CreateDevice(dxgiAdapter.Get(),
            dxgiAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
            &device_, nullptr, &context_), "Create CEF composition device");
        ComPtr<IDXGIDevice> dxgiDevice;
        Check(device_.As(&dxgiDevice), "Query IDXGIDevice");
        ComPtr<IDXGIAdapter> actualAdapter;
        Check(dxgiDevice->GetAdapter(&actualAdapter), "Get CEF composition adapter");
        DXGI_ADAPTER_DESC actualDesc{};
        Check(actualAdapter->GetDesc(&actualDesc), "Describe CEF composition adapter");
        adapterLuid_ = actualDesc.AdapterLuid;
        Check(device_.As(&device1_), "Query ID3D11Device1");
        Check(device_.As(&device5_), "Query ID3D11Device5");
        Check(context_.As(&context4_), "Query ID3D11DeviceContext4");
        ring_.Attach(device5_, context4_, game, adapterLuid_, std::move(send), transport);
        Check(device5_->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&copyFence_)), "Create copy fence");
        copyEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!copyEvent_) throw GraphicsError(HRESULT_FROM_WIN32(GetLastError()), "Create copy completion event");
        Check(device_->CreateVertexShader(OverlayVS, sizeof(OverlayVS), nullptr, &vertex_), "Create vertex shader");
        Check(device_->CreatePixelShader(OverlayPS, sizeof(OverlayPS), nullptr, &pixel_), "Create pixel shader");
        D3D11_SAMPLER_DESC sample{};
        sample.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sample.AddressU = sample.AddressV = sample.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sample.MaxLOD = D3D11_FLOAT32_MAX;
        Check(device_->CreateSamplerState(&sample, &sampler_), "Create sampler");
        D3D11_BLEND_DESC blend{};
        auto& rt = blend.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        Check(device_->CreateBlendState(&blend, &blend_), "Create premultiplied alpha blend");
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        raster.DepthClipEnable = TRUE;
        Check(device_->CreateRasterizerState(&raster, &raster_), "Create rasterizer");
    }
    void Graphics::EnsureSurface(Surface& surface, UINT width, UINT height)
    {
        if (surface.texture && surface.width == width && surface.height == height) return;
        if (!width || !height || width > 16384 || height > 16384)
            throw GraphicsError(E_INVALIDARG, "Invalid CEF texture dimensions");
        surface.Clear();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width; desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        Check(device_->CreateTexture2D(&desc, nullptr, &surface.texture), "Create owned CEF surface");
        Check(device_->CreateShaderResourceView(surface.texture.Get(), nullptr, &surface.resource), "Create surface SRV");
        surface.width = width; surface.height = height;
    }
    void Graphics::CopyPaint(HANDLE borrowed, PaintRect visible, PaintRect copy, Surface& destination)
    {
        ComPtr<ID3D11Texture2D> source;
        Check(device1_->OpenSharedResource1(borrowed, IID_PPV_ARGS(&source)), "Open CEF paint texture on game adapter");
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1)
            throw GraphicsError(E_INVALIDARG, "Unsupported CEF paint texture format");
        // CEF's allocation may include padding outside the visible frame.
        if (visible.x < 0 || visible.y < 0 || visible.width <= 0 || visible.height <= 0 ||
            visible.Right() > desc.Width || visible.Bottom() > desc.Height)
            throw GraphicsError(E_INVALIDARG, "Invalid CEF visible texture rectangle");
        if (copy.x < visible.x || copy.y < visible.y || copy.width <= 0 || copy.height <= 0 ||
            copy.Right() > visible.Right() || copy.Bottom() > visible.Bottom())
            throw GraphicsError(E_INVALIDARG, "Invalid CEF damage rectangle");
        // A newly allocated surface has no unchanged pixels to preserve.
        if (!destination.texture || destination.width != static_cast<UINT>(visible.width) || destination.height != static_cast<UINT>(visible.height)) copy = visible;
        EnsureSurface(destination, visible.width, visible.height);
        const D3D11_BOX box{ static_cast<UINT>(copy.x), static_cast<UINT>(copy.y), 0,
            static_cast<UINT>(copy.Right()), static_cast<UINT>(copy.Bottom()), 1 };
        context_->CopySubresourceRegion(destination.texture.Get(), 0, copy.x - visible.x, copy.y - visible.y, 0, source.Get(), 0, &box);
        // CEF may reuse the source after this callback. Submitting a copy is not completion.
        const auto serial = ++copySerial_;
        const auto signalled = context4_->Signal(copyFence_.Get(), serial);
        if (FAILED(signalled)) throw GraphicsError(signalled, "Signal borrowed texture copy", true);
        context_->Flush();
        if (copyFence_->GetCompletedValue() < serial) {
            const auto armed = copyFence_->SetEventOnCompletion(serial, copyEvent_);
            if (FAILED(armed)) throw GraphicsError(armed, "Arm borrowed texture completion", true);
            if (WaitForSingleObject(copyEvent_, 2000) != WAIT_OBJECT_0)
                throw GraphicsError(HRESULT_FROM_WIN32(ERROR_TIMEOUT), "CEF paint copy did not complete", true);
        }
        if (copyFence_->GetCompletedValue() == (std::numeric_limits<UINT64>::max)())
            throw GraphicsError(DXGI_ERROR_DEVICE_REMOVED, "CEF copy device removed", true);
    }
    bool Graphics::Publish(std::span<const Layer> layers, UINT width, UINT height, std::uint64_t epoch, bool complete)
    {
        if (ring_.Width() != width || ring_.Height() != height) targets_ = {};
        if (const auto error = ring_.Ensure(width, height)) {
            if (error->sendFailed) return false; // transport shutdown/overflow is handled by Host::CheckConnection
            Check(error);
        }
        const auto index = ring_.Acquire();
        if (!index) return false; // normal backpressure; retain owned view surfaces
        if (layers.size() == 1 && layers[0].surface && layers[0].surface->texture &&
            layers[0].x == 0.0f && layers[0].y == 0.0f &&
            layers[0].width == static_cast<float>(width) &&
            layers[0].height == static_cast<float>(height) &&
            layers[0].surface->width == width && layers[0].surface->height == height) {
            context_->CopyResource(ring_.Texture(*index), layers[0].surface->texture.Get());
            if (const auto error = ring_.Publish(*index, epoch, complete)) {
                if (error->sendFailed) return false;
                Check(error);
            }
            return true;
        }
        auto& target = targets_[*index];
        if (!target) Check(device_->CreateRenderTargetView(ring_.Texture(*index), nullptr, &target), "Create ring RTV");
        constexpr float transparent[4]{};
        context_->ClearRenderTargetView(target.Get(), transparent);
        context_->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
        context_->OMSetBlendState(blend_.Get(), nullptr, 0xffffffff);
        context_->RSSetState(raster_.Get());
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vertex_.Get(), nullptr, 0);
        context_->PSSetShader(pixel_.Get(), nullptr, 0);
        context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
        for (const auto& layer : layers) {
            if (!layer.surface || !layer.surface->resource || layer.width <= 0 || layer.height <= 0) continue;
            D3D11_VIEWPORT viewport{ layer.x, layer.y, layer.width, layer.height, 0, 1 };
            context_->RSSetViewports(1, &viewport);
            context_->PSSetShaderResources(0, 1, layer.surface->resource.GetAddressOf());
            context_->Draw(3, 0);
        }
        ID3D11ShaderResourceView* empty = nullptr;
        context_->PSSetShaderResources(0, 1, &empty);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        if (const auto error = ring_.Publish(*index, epoch, complete)) {
            if (error->sendFailed) return false;
            Check(error);
        }
        return true;
    }
    void Graphics::SwitchToSharedMemory()
    {
        targets_ = {};
        Check(ring_.SwitchToSharedMemory());
    }

    void Graphics::Acknowledge(UINT slot, std::uint64_t serial)
    {
        ring_.Acknowledge(slot, serial);
    }
    void Graphics::Trim()
    {
        ComPtr<IDXGIDevice3> dxgi3;
        if (device_ && SUCCEEDED(device_.As(&dxgi3)) && dxgi3) {
            dxgi3->Trim();
        }
    }
}
