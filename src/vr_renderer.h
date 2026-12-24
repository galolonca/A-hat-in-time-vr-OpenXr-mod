#pragma once

#include <d3d9.h>
#include <d3d9on12.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>

namespace HatVR {

class VRRenderer {
public:
    bool Init();
    void Shutdown();

    bool IsInitialized() const { return m_initialized; }

    void OnBeforeD3D9Reset();
    void WaitForGpuIdle();

    bool CaptureEye(int eyeIndex, IDirect3DDevice9* dev, IDirect3DDevice9On12* dev9On12);
    void CaptureHudAndSubmitFrame(IDirect3DDevice9* dev, IDirect3DDevice9On12* dev9On12);
    void ResetFrameCaptureFlags();

private:
    bool CreatePipelines();
    bool CreateLaserConstantBuffer();
    bool EnsureInteropTexture(IDirect3DDevice9* dev, UINT width, UINT height, D3DFORMAT format);
    bool EnsureCleanRightEyeTexture(UINT width, UINT height);
    bool ExecuteEyeBlit(
        int eyeIndex,
        ID3D12Resource* srcRes,
        DXGI_FORMAT srcSrvFormat,
        ID3D12Resource* dstRes,
        D3D12_CPU_DESCRIPTOR_HANDLE dstRtv,
        UINT dstWidth,
        UINT dstHeight,
        bool convertSrgbToLinear,
        bool alsoCopyCleanRightEye,
        UINT srcWidth,
        UINT srcHeight);
    bool ExecuteHudDiff(
        ID3D12Resource* srcWithHudRes,
        DXGI_FORMAT srcSrvFormat,
        ID3D12Resource* dstHudRes,
        D3D12_CPU_DESCRIPTOR_HANDLE dstHudRtv,
        UINT dstWidth,
        UINT dstHeight,
        float threshold,
        bool convertSrgbToLinear,
        float uvScaleX,
        float uvScaleY);
    void SignalAndReturn(IDirect3DDevice9On12* dev9On12, IDirect3DResource9* res9, UINT64 fenceVal);

    static DXGI_FORMAT MakeSrvFormat(DXGI_FORMAT fmt, bool& outIsSrgb);

    static constexpr uint32_t kFrameRingSize = 4;
    static constexpr uint32_t kLaserCbStride = 256;
    static constexpr uint32_t kLaserCbSlots  = 4; // 2 eyes * 2 hands

    bool m_initialized = false;

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> m_cmdAllocators[kFrameRingSize];
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> m_cmdList;
    Microsoft::WRL::ComPtr<ID3D12Fence> m_fence;
    HANDLE m_fenceEvent = nullptr;
    UINT64 m_nextFenceValue = 1;
    uint32_t m_frameSlot = 0;

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_blitRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_blitPsoRgba;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_blitPsoBgra;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_blitPsoUnormRgba;

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_hudRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_hudPsoRgba;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_hudPsoBgra;

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_laserRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_laserPsoRgba;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_laserPsoBgra;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_laserPsoUnormRgba;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_laserCbUpload;
    uint8_t* m_laserCbMapped = nullptr;

    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_cleanRtvHeap;
    UINT m_srvDescSize = 0;

    Microsoft::WRL::ComPtr<ID3D12Resource> m_cleanRightEye;
    D3D12_CPU_DESCRIPTOR_HANDLE m_cleanRightEyeRtv{};
    UINT m_cleanWidth = 0;
    UINT m_cleanHeight = 0;

    Microsoft::WRL::ComPtr<IDirect3DTexture9> m_interopTex;
    Microsoft::WRL::ComPtr<IDirect3DSurface9> m_interopSurf;
    UINT m_interopWidth = 0;
    UINT m_interopHeight = 0;
    D3DFORMAT m_interopFormat = D3DFMT_UNKNOWN;

    std::atomic<bool> m_eyeCaptured[2]{false, false};
    std::atomic<bool> m_cleanRightValid{false};
};

VRRenderer& GetRenderer();

} // namespace HatVR
