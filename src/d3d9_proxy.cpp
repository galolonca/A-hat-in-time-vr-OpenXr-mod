#include <Windows.h>
#include <d3d9.h>
#include <d3d9on12.h>
#include <MinHook.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <string>

#include "config.h"
#include "logger.h"
#include "openxr_manager.h"
#include "ue3_hooks.h"
#include "vr_input.h"
#include "vr_renderer.h"

// Exported raw pointers consumed by d3d9_forwards.asm
extern "C" {
void* g_Real_ord_16 = nullptr;
void* g_Real_ord_17 = nullptr;
void* g_Real_ord_18 = nullptr;
void* g_Real_ord_19 = nullptr;
void* g_Real_ord_22 = nullptr;
void* g_Real_ord_23 = nullptr;
void* g_Real_Direct3DShaderValidatorCreate9 = nullptr;
void* g_Real_PSGPError = nullptr;
void* g_Real_PSGPSampleTexture = nullptr;
void* g_Real_D3DPERF_BeginEvent = nullptr;
void* g_Real_D3DPERF_EndEvent = nullptr;
void* g_Real_D3DPERF_GetStatus = nullptr;
void* g_Real_D3DPERF_QueryRepeatFrame = nullptr;
void* g_Real_D3DPERF_SetMarker = nullptr;
void* g_Real_D3DPERF_SetOptions = nullptr;
void* g_Real_D3DPERF_SetRegion = nullptr;
void* g_Real_DebugSetLevel = nullptr;
void* g_Real_DebugSetMute = nullptr;
void* g_Real_Direct3D9EnableMaximizedWindowedModeShim = nullptr;
}

namespace {

using PFN_Direct3DCreate9 = IDirect3D9*(WINAPI*)(UINT);
using PFN_Direct3DCreate9Ex = HRESULT(WINAPI*)(UINT, IDirect3D9Ex**);
using PFN_Direct3DCreate9On12 = IDirect3D9*(WINAPI*)(UINT, D3D9ON12_ARGS*, UINT);
using PFN_Direct3DCreate9On12Ex = HRESULT(WINAPI*)(UINT, D3D9ON12_ARGS*, UINT, IDirect3D9Ex**);

using PFN_CreateDevice = HRESULT(STDMETHODCALLTYPE*)(
    IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
using PFN_Reset = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(
    IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);

HMODULE g_realD3D9 = nullptr;
std::mutex g_loadMutex;
std::once_flag g_vrInitOnce;

PFN_Direct3DCreate9 g_realDirect3DCreate9 = nullptr;
PFN_Direct3DCreate9Ex g_realDirect3DCreate9Ex = nullptr;
PFN_Direct3DCreate9On12 g_realDirect3DCreate9On12 = nullptr;
PFN_Direct3DCreate9On12Ex g_realDirect3DCreate9On12Ex = nullptr;

PFN_CreateDevice g_origCreateDevice = nullptr;
PFN_Reset g_origReset = nullptr;
PFN_Present g_origPresent = nullptr;
std::atomic<bool> g_createDeviceHooked{false};
std::atomic<bool> g_deviceHooksInstalled{false};
std::atomic<bool> g_vrActive{false};
std::atomic<bool> g_minhookReady{false};

Microsoft::WRL::ComPtr<IDirect3DDevice9On12> g_activeDev9On12;

std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return L".";
    }
    std::wstring s(path, len);
    size_t pos = s.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? s.substr(0, pos) : L".";
}

void* GetProcByNameOrOrd(HMODULE mod, const char* name, WORD ord) {
    if (!mod) return nullptr;
    if (name) {
        void* p = reinterpret_cast<void*>(GetProcAddress(mod, name));
        if (p) return p;
    }
    return reinterpret_cast<void*>(GetProcAddress(mod, MAKEINTRESOURCEA(ord)));
}

void TryStartSpectatorSync() {
    const auto& cfg = HatVR::GetConfig();
    if (!cfg.MultiplayerVRSync || !cfg.SpectatorSyncWithoutHMD) {
        return;
    }
    if (!g_minhookReady.load()) {
        MH_STATUS mh = MH_Initialize();
        if (mh == MH_OK || mh == MH_ERROR_ALREADY_INITIALIZED) {
            g_minhookReady.store(true);
        } else {
            LOG_ERR("MH_Initialize failed for spectator sync: %d", static_cast<int>(mh));
            return;
        }
    }
    if (HatVR::InstallSpectatorHooks()) {
        LOG_INFO("HatInTimeVR flatscreen spectator sync active (Online Party VR bones visible)");
    }
}

void EnsureVRInitialized() {
    std::call_once(g_vrInitOnce, []() {
        const std::wstring exeDir = GetExeDirectory();
        HatVR::InitLogger(exeDir);
        HatVR::LoadConfig(exeDir);

        int rtl = HatVR::ReadGameRenderTranslationLayer(exeDir);
        LOG_INFO("Game HatinTimeSystemSettings.ini RenderTranslationLayer = %d", rtl);
        if (rtl == 3) {
            LOG_WARN("=========================================================================");
            LOG_WARN("Graphics API is set to Vulkan (RenderTranslationLayer=3)!");
            LOG_WARN("Please change Graphics API in game settings to Default, DX9, or DX12.");
            LOG_WARN("VR mod uses D3D9On12 + OpenXR and will not hook Vulkan/DXVK.");
            LOG_WARN("=========================================================================");
            TryStartSpectatorSync();
            return;
        }

        if (!HatVR::GetConfig().Enabled) {
            LOG_INFO("VR mod disabled via HatInTimeVR.ini (Enabled=0)");
            TryStartSpectatorSync();
            return;
        }

        MH_STATUS mh = MH_Initialize();
        if (mh == MH_OK || mh == MH_ERROR_ALREADY_INITIALIZED) {
            g_minhookReady.store(true);
        } else {
            LOG_ERR("MH_Initialize failed: %d", static_cast<int>(mh));
            return;
        }

        if (!HatVR::GetOpenXR().Init()) {
            if (HatVR::GetConfig().DisableOnNoHMD) {
                LOG_WARN("OpenXR initialization failed; falling back to flatscreen mode (DisableOnNoHMD=1)");
            } else {
                LOG_ERR("OpenXR initialization failed and DisableOnNoHMD=0");
            }
            TryStartSpectatorSync();
            return;
        }

        if (!HatVR::GetRenderer().Init()) {
            LOG_ERR("VRRenderer initialization failed; shutting down OpenXR and falling back to flatscreen");
            HatVR::GetOpenXR().Shutdown();
            TryStartSpectatorSync();
            return;
        }

        if (!HatVR::InstallUE3Hooks()) {
            LOG_ERR("UE3 hook installation failed; shutting down OpenXR and falling back to flatscreen");
            HatVR::GetRenderer().Shutdown();
            HatVR::GetOpenXR().Shutdown();
            return;
        }

        HatVR::GetVRInput().InstallInputHooks();

        g_vrActive.store(true);
        LOG_INFO("HatInTimeVR Phase 2 active (1st/3rd-person + IK + gestures + Online Party VR sync)");
    });
}

void EnforceVRPresentParams(D3DPRESENT_PARAMETERS* pParams) {
    if (!pParams || !g_vrActive.load()) {
        return;
    }
    const auto& cfg = HatVR::GetConfig();
    if (cfg.ForceImmediatePresent) {
        pParams->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    }
    if (cfg.MatchOpenXRResolution && HatVR::GetOpenXR().IsInitialized()) {
        const auto& sc = HatVR::GetOpenXR().GetEyeSwapchain(0);
        if (sc.Width > 0 && sc.Height > 0) {
            pParams->Windowed = TRUE;
            pParams->FullScreen_RefreshRateInHz = 0;
            pParams->BackBufferWidth = sc.Width;
            pParams->BackBufferHeight = sc.Height;
        }
    } else if (cfg.ForceWindowed) {
        pParams->Windowed = TRUE;
        pParams->FullScreen_RefreshRateInHz = 0;
    }
}

HRESULT STDMETHODCALLTYPE Hook_Reset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pParams) {
    LOG_INFO("IDirect3DDevice9::Reset called");
    HatVR::GetRenderer().OnBeforeD3D9Reset();
    HatVR::ClearActiveD3D9Device();

    EnforceVRPresentParams(pParams);

    HRESULT hr = g_origReset(dev, pParams);
    if (SUCCEEDED(hr) && g_activeDev9On12) {
        HatVR::SetActiveD3D9Device(dev, g_activeDev9On12.Get());
    } else {
        LOG_ERR("IDirect3DDevice9::Reset failed: 0x%08lX", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_Present(
    IDirect3DDevice9* dev,
    const RECT* pSourceRect,
    const RECT* pDestRect,
    HWND hDestWindowOverride,
    const RGNDATA* pDirtyRegion) {
    if (g_vrActive.load() && g_activeDev9On12) {
        HatVR::GetRenderer().CaptureHudAndSubmitFrame(dev, g_activeDev9On12.Get());
    }
    return g_origPresent(dev, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
}

void HookDeviceVTable(IDirect3DDevice9* dev) {
    if (g_deviceHooksInstalled.exchange(true) || !dev || !g_minhookReady.load()) {
        return;
    }
    void** vtbl = *reinterpret_cast<void***>(dev);
    void* resetFn = vtbl[16];
    void* presentFn = vtbl[17];

    if (MH_CreateHook(resetFn, reinterpret_cast<void*>(&Hook_Reset), reinterpret_cast<void**>(&g_origReset)) == MH_OK) {
        MH_EnableHook(resetFn);
        LOG_INFO("Hooked IDirect3DDevice9::Reset at %p", resetFn);
    } else {
        LOG_ERR("Failed to hook IDirect3DDevice9::Reset at %p", resetFn);
    }
    if (MH_CreateHook(presentFn, reinterpret_cast<void*>(&Hook_Present), reinterpret_cast<void**>(&g_origPresent)) == MH_OK) {
        MH_EnableHook(presentFn);
        LOG_INFO("Hooked IDirect3DDevice9::Present at %p", presentFn);
    } else {
        LOG_ERR("Failed to hook IDirect3DDevice9::Present at %p", presentFn);
    }
}

HRESULT STDMETHODCALLTYPE Hook_CreateDevice(
    IDirect3D9* d3d9,
    UINT adapter,
    D3DDEVTYPE deviceType,
    HWND hFocusWindow,
    DWORD behaviorFlags,
    D3DPRESENT_PARAMETERS* pPresentationParameters,
    IDirect3DDevice9** ppReturnedDeviceInterface) {
    EnforceVRPresentParams(pPresentationParameters);

    HRESULT hr = g_origCreateDevice(d3d9, adapter, deviceType, hFocusWindow, behaviorFlags, pPresentationParameters, ppReturnedDeviceInterface);
    if (SUCCEEDED(hr) && ppReturnedDeviceInterface && *ppReturnedDeviceInterface) {
        IDirect3DDevice9* dev = *ppReturnedDeviceInterface;
        LOG_INFO("IDirect3D9::CreateDevice succeeded: dev=%p (%ux%u fmt=%d)",
            dev,
            pPresentationParameters ? pPresentationParameters->BackBufferWidth : 0,
            pPresentationParameters ? pPresentationParameters->BackBufferHeight : 0,
            pPresentationParameters ? static_cast<int>(pPresentationParameters->BackBufferFormat) : 0);

        if (g_vrActive.load()) {
            Microsoft::WRL::ComPtr<IDirect3DDevice9On12> d9on12;
            HRESULT qhr = dev->QueryInterface(IID_PPV_ARGS(&d9on12));
            if (SUCCEEDED(qhr) && d9on12) {
                g_activeDev9On12 = d9on12;
                HatVR::SetActiveD3D9Device(dev, g_activeDev9On12.Get());
                HookDeviceVTable(dev);
                LOG_INFO("IDirect3DDevice9On12 acquired successfully: %p", d9on12.Get());
            } else {
                LOG_ERR("QueryInterface(IDirect3DDevice9On12) failed: 0x%08lX (disabling VR bridge)", qhr);
                g_vrActive.store(false);
            }
        }
    }
    return hr;
}

void HookD3D9CreateDevice(IDirect3D9* d3d9) {
    if (g_createDeviceHooked.exchange(true) || !d3d9 || !g_minhookReady.load()) {
        return;
    }
    void** vtbl = *reinterpret_cast<void***>(d3d9);
    void* createDevFn = vtbl[16];
    if (MH_CreateHook(createDevFn, reinterpret_cast<void*>(&Hook_CreateDevice), reinterpret_cast<void**>(&g_origCreateDevice)) == MH_OK) {
        MH_EnableHook(createDevFn);
        LOG_INFO("Hooked IDirect3D9::CreateDevice at %p", createDevFn);
    } else {
        LOG_ERR("Failed to hook IDirect3D9::CreateDevice at %p", createDevFn);
    }
}

IDirect3D9* CreateVR9On12(UINT sdkVersion) {
    if (!g_realDirect3DCreate9On12) {
        LOG_ERR("Real Direct3DCreate9On12 missing in System32\\d3d9.dll");
        return nullptr;
    }
    auto& oxr = HatVR::GetOpenXR();
    D3D9ON12_ARGS args{};
    args.Enable9On12 = TRUE;
    args.pD3D12Device = oxr.GetD3D12Device();
    args.ppD3D12Queues[0] = oxr.GetD3D12Queue();
    args.NumQueues = 1;
    args.NodeMask = 0;

    IDirect3D9* d3d9 = g_realDirect3DCreate9On12(sdkVersion, &args, 1);
    if (!d3d9) {
        LOG_ERR("Real Direct3DCreate9On12 returned NULL");
        return nullptr;
    }
    HookD3D9CreateDevice(d3d9);
    return d3d9;
}

} // namespace

extern "C" void EnsureRealD3D9Loaded() {
    std::lock_guard<std::mutex> lock(g_loadMutex);
    if (g_realD3D9) {
        return;
    }
    wchar_t sysDir[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring dllPath(sysDir, n);
    if (!dllPath.empty() && dllPath.back() != L'\\') {
        dllPath.push_back(L'\\');
    }
    dllPath += L"d3d9.dll";

    g_realD3D9 = LoadLibraryW(dllPath.c_str());
    if (!g_realD3D9) {
        return;
    }

    g_realDirect3DCreate9 = reinterpret_cast<PFN_Direct3DCreate9>(GetProcByNameOrOrd(g_realD3D9, "Direct3DCreate9", 37));
    g_realDirect3DCreate9Ex = reinterpret_cast<PFN_Direct3DCreate9Ex>(GetProcByNameOrOrd(g_realD3D9, "Direct3DCreate9Ex", 38));
    g_realDirect3DCreate9On12 = reinterpret_cast<PFN_Direct3DCreate9On12>(GetProcByNameOrOrd(g_realD3D9, "Direct3DCreate9On12", 20));
    g_realDirect3DCreate9On12Ex = reinterpret_cast<PFN_Direct3DCreate9On12Ex>(GetProcByNameOrOrd(g_realD3D9, "Direct3DCreate9On12Ex", 21));

    g_Real_ord_16 = GetProcByNameOrOrd(g_realD3D9, nullptr, 16);
    g_Real_ord_17 = GetProcByNameOrOrd(g_realD3D9, nullptr, 17);
    g_Real_ord_18 = GetProcByNameOrOrd(g_realD3D9, nullptr, 18);
    g_Real_ord_19 = GetProcByNameOrOrd(g_realD3D9, nullptr, 19);
    g_Real_ord_22 = GetProcByNameOrOrd(g_realD3D9, nullptr, 22);
    g_Real_ord_23 = GetProcByNameOrOrd(g_realD3D9, nullptr, 23);
    g_Real_Direct3DShaderValidatorCreate9 = GetProcByNameOrOrd(g_realD3D9, "Direct3DShaderValidatorCreate9", 24);
    g_Real_PSGPError = GetProcByNameOrOrd(g_realD3D9, "PSGPError", 25);
    g_Real_PSGPSampleTexture = GetProcByNameOrOrd(g_realD3D9, "PSGPSampleTexture", 26);
    g_Real_D3DPERF_BeginEvent = GetProcByNameOrOrd(g_realD3D9, "D3DPERF_BeginEvent", 27);
    g_Real_D3DPERF_EndEvent = GetProcByNameOrOrd(g_realD3D9, "D3DPERF_EndEvent", 28);
    g_Real_D3DPERF_GetStatus = GetProcByNameOrOrd(g_realD3D9, "D3DPERF_GetStatus", 29);
    g_Real_D3DPERF_QueryRepeatFrame = GetProcByNameOrOrd(g_realD3D9, "D3DPERF_QueryRepeatFrame", 30);
    g_Real_D3DPERF_SetMarker = GetProcByNameOrOrd(g_realD3D9, "D3DPERF_SetMarker", 31);
    g_Real_D3DPERF_SetOptions = GetProcByNameOrOrd(g_realD3D9, "D3DPERF_SetOptions", 32);
    g_Real_D3DPERF_SetRegion = GetProcByNameOrOrd(g_realD3D9, "D3DPERF_SetRegion", 33);
    g_Real_DebugSetLevel = GetProcByNameOrOrd(g_realD3D9, "DebugSetLevel", 34);
    g_Real_DebugSetMute = GetProcByNameOrOrd(g_realD3D9, "DebugSetMute", 35);
    g_Real_Direct3D9EnableMaximizedWindowedModeShim = GetProcByNameOrOrd(g_realD3D9, "Direct3D9EnableMaximizedWindowedModeShim", 36);
}

extern "C" {

IDirect3D9* WINAPI Proxy_Direct3DCreate9(UINT SDKVersion) {
    EnsureRealD3D9Loaded();
    EnsureVRInitialized();

    LOG_INFO("Proxy_Direct3DCreate9(SDKVersion=%u) vrActive=%d", SDKVersion, g_vrActive.load());
    if (g_vrActive.load()) {
        IDirect3D9* d = CreateVR9On12(SDKVersion);
        if (d) return d;
        LOG_ERR("Falling back to stock Direct3DCreate9");
        g_vrActive.store(false);
    }
    return g_realDirect3DCreate9 ? g_realDirect3DCreate9(SDKVersion) : nullptr;
}

HRESULT WINAPI Proxy_Direct3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex** ppD3D) {
    EnsureRealD3D9Loaded();
    EnsureVRInitialized();

    LOG_INFO("Proxy_Direct3DCreate9Ex(SDKVersion=%u) vrActive=%d", SDKVersion, g_vrActive.load());
    if (g_vrActive.load()) {
        // Returning E_NOTIMPL makes UE3 cleanly fall through to Direct3DCreate9 -> D3D9On12
        if (ppD3D) *ppD3D = nullptr;
        return E_NOTIMPL;
    }
    return g_realDirect3DCreate9Ex ? g_realDirect3DCreate9Ex(SDKVersion, ppD3D) : E_FAIL;
}

IDirect3D9* WINAPI Proxy_Direct3DCreate9On12(UINT SDKVersion, D3D9ON12_ARGS* pOverrideList, UINT NumOverrideEntries) {
    EnsureRealD3D9Loaded();
    EnsureVRInitialized();

    LOG_INFO("Proxy_Direct3DCreate9On12(SDKVersion=%u, entries=%u) vrActive=%d", SDKVersion, NumOverrideEntries, g_vrActive.load());
    if (g_vrActive.load()) {
        IDirect3D9* d = CreateVR9On12(SDKVersion);
        if (d) return d;
        LOG_ERR("Falling back to requested Direct3DCreate9On12");
        g_vrActive.store(false);
    }
    return g_realDirect3DCreate9On12 ? g_realDirect3DCreate9On12(SDKVersion, pOverrideList, NumOverrideEntries) : nullptr;
}

HRESULT WINAPI Proxy_Direct3DCreate9On12Ex(UINT SDKVersion, D3D9ON12_ARGS* pOverrideList, UINT NumOverrideEntries, IDirect3D9Ex** ppOutputInterface) {
    EnsureRealD3D9Loaded();
    EnsureVRInitialized();

    LOG_INFO("Proxy_Direct3DCreate9On12Ex(SDKVersion=%u, entries=%u) vrActive=%d", SDKVersion, NumOverrideEntries, g_vrActive.load());
    if (g_vrActive.load()) {
        if (ppOutputInterface) *ppOutputInterface = nullptr;
        return E_NOTIMPL;
    }
    return g_realDirect3DCreate9On12Ex ? g_realDirect3DCreate9On12Ex(SDKVersion, pOverrideList, NumOverrideEntries, ppOutputInterface) : E_FAIL;
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH && lpReserved == nullptr) {
        HatVR::GetVRInput().RemoveInputHooks();
        HatVR::RemoveUE3Hooks();
        HatVR::ClearActiveD3D9Device();
        g_activeDev9On12.Reset();
        HatVR::GetRenderer().Shutdown();
        HatVR::GetOpenXR().Shutdown();
        if (g_minhookReady.load()) {
            MH_Uninitialize();
        }
        HatVR::ShutdownLogger();
    }
    return TRUE;
}
