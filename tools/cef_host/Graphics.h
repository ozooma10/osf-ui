#pragma once
#include <Windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include "BrowserTextureRing.h"
#include "PaintDamage.h"

namespace osfui::cefhost
{
    using Microsoft::WRL::ComPtr;
    struct GraphicsError : std::runtime_error
    {
        HRESULT code;
        bool borrowedCopyPending;
        GraphicsError(HRESULT hr, const char* operation, bool pending = false) :
            std::runtime_error(operation), code(hr), borrowedCopyPending(pending) {}
    };
    struct Surface
    {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> resource;
        UINT width{}, height{};
        PaintDamage damage;
        void Clear() { texture.Reset(); resource.Reset(); width = height = 0; damage = {}; }
    };
    struct Layer
    {
        const Surface* surface{};
        float x{}, y{}, width{}, height{};
    };
    // All methods run on CEF's UI thread. No borrowed CEF texture escapes CopyPaint.
    class Graphics
    {
    public:
        using Send = browser::TextureRing::Send;
        Graphics() = default;
        ~Graphics();
        void Initialize(LUID adapter, HANDLE game, Send send,
            browser::TextureRing::Transport transport = browser::TextureRing::Transport::SharedGpu);
        void SwitchToSharedMemory();
        bool UsesSharedMemory() const noexcept { return ring_.TransportMode() == browser::TextureRing::Transport::SharedMemory; }
        LUID AdapterLuid() const noexcept { return adapterLuid_; }
        void CopyPaint(HANDLE borrowed, PaintRect visible, PaintRect copy, Surface& destination);
        bool Publish(std::span<const Layer> layers, UINT width, UINT height, std::uint64_t epoch, bool complete);
        void Acknowledge(UINT slot, std::uint64_t serial);
        void Trim();

    private:
        void EnsureSurface(Surface& surface, UINT width, UINT height);
        browser::TextureRing ring_;
        std::array<ComPtr<ID3D11RenderTargetView>, browser::kRingSlots> targets_; // views of the current ring
        ComPtr<ID3D11Device> device_;
        ComPtr<ID3D11Device1> device1_;
        ComPtr<ID3D11Device5> device5_;
        ComPtr<ID3D11DeviceContext> context_;
        ComPtr<ID3D11DeviceContext4> context4_;
        ComPtr<ID3D11Fence> copyFence_;
        ComPtr<ID3D11VertexShader> vertex_;
        ComPtr<ID3D11PixelShader> pixel_;
        ComPtr<ID3D11SamplerState> sampler_;
        ComPtr<ID3D11BlendState> blend_;
        ComPtr<ID3D11RasterizerState> raster_;
        HANDLE copyEvent_{};
        std::uint64_t copySerial_{};
        LUID adapterLuid_{};
    };
}
