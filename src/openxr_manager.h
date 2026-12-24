#pragma once

#include "vr_math.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>

namespace HatVR {

struct SwapchainState {
    XrSwapchain Handle = XR_NULL_HANDLE;
    DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
    uint32_t Width = 0;
    uint32_t Height = 0;
    std::vector<XrSwapchainImageD3D12KHR> Images;
    std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> RtvHandles;
    bool IsSrgb = false;
};

struct FrameState {
    bool InFrame = false;
    bool ShouldRender = false;
    bool ViewsValid = false;
    XrTime DisplayTime = 0;
    XrView Views[2]{};
    XrPosef HeadPose{{0, 0, 0, 1}, {0, 0, 0}};
};

struct ControllerHandState {
    bool AimValid = false;
    XrPosef AimPose{{0, 0, 0, 1}, {0, 0, 0}};
    bool GripValid = false;
    XrPosef GripPose{{0, 0, 0, 1}, {0, 0, 0}};
    bool LinearVelValid = false;
    XrVector3f LinearVelocity{0.0f, 0.0f, 0.0f};
    float StickX = 0.0f;
    float StickY = 0.0f;
    bool StickClick = false;
    float Trigger = 0.0f;
    float Squeeze = 0.0f;
};

struct ControllerState {
    bool Active = false;
    ControllerHandState Hand[2]{}; // 0 = left, 1 = right
    bool A = false;
    bool B = false;
    bool X = false;
    bool Y = false;
    bool Menu = false;
};

class OpenXRManager {
public:
    bool Init();
    void Shutdown();

    bool IsInitialized() const { return m_initialized; }
    bool IsSessionRunning() const { return m_sessionRunning; }
    bool IsSessionFocused() const { return m_sessionState == XR_SESSION_STATE_FOCUSED; }
    bool ShouldExit() const { return m_exitRequested; }

    ID3D12Device* GetD3D12Device() const { return m_d3d12Device.Get(); }
    ID3D12CommandQueue* GetD3D12Queue() const { return m_d3d12Queue.Get(); }

    void PollEvents();
    bool BeginFrame();
    bool EndFrame(bool submittedEyes, bool submittedHud);

    const FrameState& GetFrameState() const { return m_frame; }
    const ControllerState& GetControllerState() const { return m_controllers; }
    const HudQuadTransform& GetCurrentHudQuad() const { return m_currentHudQuad; }

    void ApplyHaptics(int hand, float amplitude, int64_t durationNs = 50000000LL);

    bool AcquireEyeImage(int eye, uint32_t& outImageIndex, ID3D12Resource** outTex, D3D12_CPU_DESCRIPTOR_HANDLE& outRtv);
    void ReleaseEyeImage(int eye);

    bool AcquireHudImage(uint32_t& outImageIndex, ID3D12Resource** outTex, D3D12_CPU_DESCRIPTOR_HANDLE& outRtv);
    void ReleaseHudImage();

    const SwapchainState& GetEyeSwapchain(int eye) const { return m_eyeSwapchains[eye]; }
    const SwapchainState& GetHudSwapchain() const { return m_hudSwapchain; }

    bool EnsureHudSwapchainSize(uint32_t width, uint32_t height);

    XrSpace GetAppSpace() const { return m_appSpace; }
    XrSpace GetViewSpace() const { return m_viewSpace; }
    XrActionSet GetActionSet() const { return m_actionSet; }

private:
    bool CreateD3D12DeviceForAdapter(const LUID& adapterLuid, D3D_FEATURE_LEVEL minLevel);
    bool CreateSwapchains();
    bool CreateSingleSwapchain(uint32_t width, uint32_t height, DXGI_FORMAT format, SwapchainState& sc, int rtvBaseIndex);
    void DestroySwapchain(SwapchainState& sc);
    DXGI_FORMAT PickSwapchainFormat(const std::vector<int64_t>& runtimeFormats, bool& outIsSrgb);

    bool CreateActionsAndBindings();
    void TrySuggestBindings(const char* profilePath, const std::vector<XrActionSuggestedBinding>& bindings);
    void SyncActions();

    bool m_initialized = false;
    bool m_sessionRunning = false;
    bool m_exitRequested = false;
    bool m_hasPicoExt = false;
    bool m_actionsReady = false;
    int  m_visibleValidFrames = 0;

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_systemId = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSessionState m_sessionState = XR_SESSION_STATE_UNKNOWN;
    XrSpace m_appSpace = XR_NULL_HANDLE;
    XrSpace m_viewSpace = XR_NULL_HANDLE;
    XrViewConfigurationView m_viewConfigs[2]{};

    // OpenXR controller actions & spaces
    XrActionSet m_actionSet = XR_NULL_HANDLE;
    XrPath m_handPaths[2]{XR_NULL_PATH, XR_NULL_PATH};
    XrAction m_actAimPose = XR_NULL_HANDLE;
    XrAction m_actGripPose = XR_NULL_HANDLE;
    XrAction m_actThumbstick = XR_NULL_HANDLE;
    XrAction m_actThumbstickClick = XR_NULL_HANDLE;
    XrAction m_actTrigger = XR_NULL_HANDLE;
    XrAction m_actSqueeze = XR_NULL_HANDLE;
    XrAction m_actA = XR_NULL_HANDLE;
    XrAction m_actB = XR_NULL_HANDLE;
    XrAction m_actX = XR_NULL_HANDLE;
    XrAction m_actY = XR_NULL_HANDLE;
    XrAction m_actMenu = XR_NULL_HANDLE;
    XrAction m_actHaptic = XR_NULL_HANDLE;
    XrSpace m_aimSpaces[2]{XR_NULL_HANDLE, XR_NULL_HANDLE};
    XrSpace m_gripSpaces[2]{XR_NULL_HANDLE, XR_NULL_HANDLE};

    Microsoft::WRL::ComPtr<ID3D12Device> m_d3d12Device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_d3d12Queue;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    UINT m_rtvDescSize = 0;

    SwapchainState m_eyeSwapchains[2]{};
    SwapchainState m_hudSwapchain{};
    DXGI_FORMAT m_chosenFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    bool m_chosenIsSrgb = true;

    FrameState m_frame{};
    ControllerState m_controllers{};
    HudQuadTransform m_currentHudQuad{};
    XrVector3f m_prevGripPos[2]{};
    XrTime m_prevGripTime[2]{};
    bool m_hasPrevGrip[2]{};
};

OpenXRManager& GetOpenXR();

} // namespace HatVR
