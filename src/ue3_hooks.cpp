#include "ue3_hooks.h"
#include "config.h"
#include "logger.h"
#include "openxr_manager.h"
#include "vr_camera.h"
#include "vr_ik.h"
#include "vr_input.h"
#include "vr_math.h"
#include "vr_net.h"
#include "vr_renderer.h"

#include <MinHook.h>
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace HatVR {

namespace {

// Verified RVAs for A Hat in Time (HatinTimeGame.exe build 12097, 64-bit)
constexpr uintptr_t kRva_GameViewportClient_Draw = 0x5d85c0;
constexpr uintptr_t kRva_LocalPlayer_CalcSceneView = 0x5d4b60;
constexpr uintptr_t kRva_FSceneView_Ctor = 0x7f1900;
constexpr uintptr_t kRva_FSceneView_Dtor = 0x1bd160;
constexpr uintptr_t kRva_UE3_Delete = 0xb36c88;
constexpr uintptr_t kRva_BeginRenderingViewFamily = 0x81e700;
constexpr uintptr_t kRva_RenderViewFamily_RenderThread = 0x827a20;
constexpr uintptr_t kRva_AllocateViewState = 0x7fad70;
constexpr uintptr_t kRva_FlushRenderingCommands = 0x2d2560;
constexpr uintptr_t kRva_GNearClippingPlane = 0x10fe020;
constexpr size_t    kFSceneViewSize = 0x610;

// Phase 1.5 verified RVAs (resolution, window, cursor, mouse)
constexpr uintptr_t kRva_WinVp_UpdateRenderDevice = 0xa5bfe0;
constexpr uintptr_t kRva_WinVp_UpdateWindow       = 0xa5c2e0;
constexpr uintptr_t kRva_WinVp_ShowCursor         = 0xa55060;
constexpr uintptr_t kRva_WinVp_GetMousePos        = 0xa4f010;
constexpr uintptr_t kRva_WinVp_GetMouseX          = 0xa4f060;
constexpr uintptr_t kRva_WinVp_GetMouseY          = 0xa4f090;
constexpr uintptr_t kRva_UCanvas_Update           = 0x7688a0;
constexpr uintptr_t kRva_GVC_GetViewportSize      = 0x5e0a00;

// Phase 2 verified RVAs (skeletal pose IK + Online Party mod command channel)
constexpr uintptr_t kRva_UpdateSkelPose           = 0x6a5b20;
constexpr size_t    kOff_LocalPlayer_Actor        = 0x068; // APlayerController*
constexpr size_t    kOff_PlayerController_Pawn    = 0x2fc; // APawn*
constexpr size_t    kOff_Pawn_Mesh                = 0x530; // USkeletalMeshComponent*

// Phase 2.1 verified RVAs (Gfb_NearDitherCulling shader parameter setters)
constexpr uintptr_t kRva_MaterialSetMeshA         = 0x7529d0;
constexpr uintptr_t kRva_MaterialSetMeshB         = 0x753650;
constexpr size_t    kOff_Proxy_NearDitherFlags    = 0x58;
constexpr uint8_t   kMask_DisableNearDither       = 0x20;

// Phase 2.2 verified RVA (GameStateSetAndAcceptDecals for Hat_MaterialExpressionIsCinematic bypass of PlayerOcclusion)
constexpr uintptr_t kRva_GetGameState             = 0x8085a0;

// Phase 2.3/2.4 verified RVAs (BlendInPhysics arm IK fix + UpdateRefToLocalMatrices guard + ProcessInternal physical VR melee)
constexpr uintptr_t kRva_BlendInPhysics           = 0x729c10;
constexpr uintptr_t kRva_UpdateRefToLocal         = 0x6ce340;
constexpr uintptr_t kRva_ProcessInternal          = 0xe2070;
constexpr uintptr_t kRva_ProcessEvent             = 0xe1b30;
constexpr uintptr_t kRva_FindFunction             = 0x11cf40;
constexpr uintptr_t kRva_FNameCtor                = 0x119ec0;
constexpr uintptr_t kRva_GObjObjects              = 0x125fd90;

// GSystemSettings in-memory global RVAs (never modifies HatinTimeSystemSettings.ini)
constexpr uintptr_t kRva_SS_MotionBlur             = 0x11069cc;
constexpr uintptr_t kRva_SS_MotionBlurPause        = 0x11069d0;
constexpr uintptr_t kRva_SS_DepthOfField           = 0x11069d4;
constexpr uintptr_t kRva_SS_AdvancedDepthOfField   = 0x11069d8;
constexpr uintptr_t kRva_SS_bAllowMotionBlurScreen = 0x1106a24;
constexpr uintptr_t kRva_SS_OneFrameThreadLag      = 0x1106ab8;
constexpr uintptr_t kRva_SS_bAllowTemporalAA       = 0x1106ea0;

constexpr uint64_t kShowMotionBlur = 0x400000000000ULL;

// Verified prologue bytes
constexpr uint8_t kSig_Draw[8]         = {0x48, 0x8B, 0xC4, 0x55, 0x56, 0x57, 0x41, 0x54};
constexpr uint8_t kSig_Calc[8]         = {0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41};
constexpr uint8_t kSig_Ctor[8]         = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x57, 0x48, 0x83};
constexpr uint8_t kSig_Dtor[8]         = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7};
constexpr uint8_t kSig_Delete[5]       = {0xE9, 0x63, 0xFF, 0x53, 0xFF};
constexpr uint8_t kSig_BeginRVF[8]     = {0x48, 0x8B, 0xC4, 0x55, 0x56, 0x57, 0x41, 0x54};
constexpr uint8_t kSig_RenderRT[8]     = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x60, 0x48, 0xC7};
constexpr uint8_t kSig_AllocVS[8]      = {0x48, 0x83, 0xEC, 0x38, 0x48, 0xC7, 0x44, 0x24};
constexpr uint8_t kSig_FlushRC[8]      = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x33, 0xC9};

constexpr uint8_t kSig_UpdateRD[8]     = {0x40, 0x53, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41};
constexpr uint8_t kSig_UpdateWin[8]    = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C};
constexpr uint8_t kSig_ShowCursor[8]   = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83};
constexpr uint8_t kSig_GetMousePos[8]  = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83};
constexpr uint8_t kSig_GetMouseX[8]        = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B};
constexpr uint8_t kSig_GetMouseY[8]        = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B};
constexpr uint8_t kSig_UCanvasUpdate[8]    = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B};
constexpr uint8_t kSig_GetViewportSize[8]  = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83};
constexpr uint8_t kSig_UpdateSkelPose[8]   = {0x48, 0x8B, 0xC4, 0x55, 0x56, 0x57, 0x41, 0x54};
constexpr uint8_t kSig_HandlePartyCmd[8]   = {0x48, 0x8B, 0xC4, 0x55, 0x57, 0x41, 0x54, 0x41};
constexpr uint8_t kSig_BitWriterCtor[8]    = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x56, 0x57};
constexpr uint8_t kSig_SerializeFString[8] = {0x40, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83};
constexpr uint8_t kSig_AppFree[8]          = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B};
constexpr uint8_t kSig_MaterialSetMesh[8]  = {0x4C, 0x8B, 0xDC, 0x55, 0x53, 0x56, 0x57, 0x41};
constexpr uint8_t kSig_GetGameState[8]     = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C};
constexpr uint8_t kSig_BlendInPhysics[8]   = {0x48, 0x89, 0x54, 0x24, 0x10, 0x57, 0x48, 0x81};
constexpr uint8_t kSig_UpdateRefToLocal[8]   = {0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41};
constexpr uint8_t kSig_ProcessInternal[8]  = {0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x56, 0x48};
constexpr uint8_t kSig_ProcessEvent[8]     = {0x40, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
constexpr uint8_t kSig_FindFunction[8]     = {0x44, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54};
constexpr uint8_t kSig_FNameCtor[8]        = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x45, 0x8B};

struct FNameRaw {
    int32_t Index;
    int32_t Number;
};
static_assert(sizeof(FNameRaw) == 8, "FNameRaw must be 8 bytes");

struct FVector4 {
    float X, Y, Z, W;
};

struct TArrayPtr {
    void** Data;
    int32_t Num;
    int32_t Max;
};

struct FIntPoint {
    int32_t X;
    int32_t Y;
};

struct FVector2D {
    float X;
    float Y;
};

using GameViewportDrawFn = void(__fastcall*)(void* thisPtr, void* viewport, void* sceneCanvas);
using CalcSceneViewFn = void*(__fastcall*)(void* thisPtr, void* viewFamily, FVector* outLoc, FRotator* outRot, void* viewport, void* viewDrawer);
using FSceneViewCtorFn = void*(__fastcall*)(
    void* self, void* inFamily, void* inState, int32_t inParentViewIndex,
    int32_t inPlayerIndex, void* a6, void* a7, void* inViewActor,
    void* inPPChain, void* inPPSettings, void* inDrawer,
    float inX, float inY, float inClipX, float inClipY, float inSizeX, float inSizeY,
    const FMatrix* inViewMatrix, const FMatrix* inProjectionMatrix,
    const void* inBgColor, const void* inOverlayColor, const void* inColorScale,
    const void* inHiddenPrimitives, void* a24, float inLodDistFactor,
    int32_t bUseFovForLod, const FVector* inActorOrigin,
    uint64_t a28, void* a29, uint64_t a30, void* a31);
using FSceneViewDtorFn = void(__fastcall*)(void* thisPtr);
using UE3DeleteFn = void(__fastcall*)(void* ptr, size_t size);
using BeginRenderingViewFamilyFn = void(__fastcall*)(void* canvas, void* viewFamily);
using RenderViewFamilyRTFn = void(__fastcall*)(void* sceneRenderer);
using AllocateViewStateFn = void*(__fastcall*)();
using FlushRenderingCommandsFn = void(__fastcall*)();

using UpdateRenderDeviceFn = void(__fastcall*)(void* thisPtr, uint32_t sizeX, uint32_t sizeY, int32_t bFullscreen, int32_t bBorderless, int32_t bSave);
using UpdateWindowFn       = void(__fastcall*)(void* thisPtr, int32_t bFullscreen, int32_t bTopMost, uint32_t dwStyle, int32_t winX, int32_t winY, int32_t winW, int32_t winH);
using ShowCursorFn         = void(__fastcall*)(void* thisPtr, int32_t bShow);
using GetMousePosFn        = void(__fastcall*)(void* thisPtr, FIntPoint* outPos);
using GetMouseAxisFn       = int32_t(__fastcall*)(void* thisPtr);
using UCanvasUpdateFn      = void(__fastcall*)(void* canvas);
using GetViewportSizeFn    = void(__fastcall*)(void* thisPtr, FVector2D* outSize);
using UpdateSkelPoseFn     = void(__fastcall*)(void* thisPtr, float deltaTime, int32_t bForceUpdate);
using BlendInPhysicsFn     = void(__fastcall*)(void* thisPtr, void* requiredBones);
using UpdateRefToLocalFn     = void(__fastcall*)(void* refToLocal, void* meshComp, int32_t lodIndex, void* extraBones);
using ProcessInternalFn    = void(__fastcall*)(void* self, void* stack, void* result);
using ProcessEventFn       = void(__fastcall*)(void* self, void* func, void* parms, void* unusedResult);
using FindFunctionFn       = void*(__fastcall*)(void* self, uint64_t fnamePacked, int32_t bGlobal);
using FNameCtorFn          = FNameRaw*(__fastcall*)(FNameRaw* out, const wchar_t* name, int32_t findType);
using HandlePartyCmdFn     = void(__fastcall*)(void* mgr, void** bitReaderPtr, void* senderPlayerState);
using MaterialSetMeshFn    = void(__fastcall*)(void* thisPtr, void* shader, void* proxy, void* matRenderProxy, int32_t arg5, void* view);
using GetGameStateFn       = FVector4*(__fastcall*)(FVector4* out, void* view, void* proxy, int32_t bAllowDecals);

// Trampolines / non-hooked function pointers
GameViewportDrawFn          g_origDraw = nullptr;
CalcSceneViewFn             g_origCalcSceneView = nullptr;
FSceneViewCtorFn            g_origFSceneViewCtor = nullptr;
FSceneViewDtorFn            g_fnFSceneViewDtor = nullptr;
UE3DeleteFn                 g_fnUE3Delete = nullptr;
BeginRenderingViewFamilyFn  g_origBeginRVF = nullptr;
RenderViewFamilyRTFn        g_origRenderRT = nullptr;
AllocateViewStateFn         g_fnAllocateViewState = nullptr;
FlushRenderingCommandsFn    g_fnFlushRC = nullptr;
float*                      g_pNearClippingPlane = nullptr;

UpdateRenderDeviceFn        g_origUpdateRD = nullptr;
UpdateWindowFn              g_origUpdateWin = nullptr;
ShowCursorFn                g_origShowCursor = nullptr;
GetMousePosFn               g_origGetMousePos = nullptr;
GetMouseAxisFn              g_origGetMouseX = nullptr;
GetMouseAxisFn              g_origGetMouseY = nullptr;
UCanvasUpdateFn             g_origUCanvasUpdate = nullptr;
GetViewportSizeFn           g_origGetViewportSize = nullptr;
UpdateSkelPoseFn            g_origUpdateSkelPose = nullptr;
BlendInPhysicsFn            g_origBlendInPhysics = nullptr;
UpdateRefToLocalFn          g_origUpdateRefToLocal = nullptr;
ProcessInternalFn           g_origProcessInternal = nullptr;
ProcessEventFn              g_fnProcessEvent = nullptr;
FindFunctionFn              g_fnFindFunction = nullptr;
FNameCtorFn                 g_fnFNameCtor = nullptr;
HandlePartyCmdFn            g_origHandlePartyCmd = nullptr;
MaterialSetMeshFn           g_origMaterialSetMeshA = nullptr;
MaterialSetMeshFn           g_origMaterialSetMeshB = nullptr;
GetGameStateFn              g_origGetGameState = nullptr;

int32_t* g_pSS_MotionBlur = nullptr;
int32_t* g_pSS_MotionBlurPause = nullptr;
int32_t* g_pSS_DepthOfField = nullptr;
int32_t* g_pSS_AdvancedDepthOfField = nullptr;
int32_t* g_pSS_bAllowMotionBlurScreen = nullptr;
int32_t* g_pSS_OneFrameThreadLag = nullptr;
int32_t* g_pSS_bAllowTemporalAA = nullptr;

// Hook state
bool g_hooksInstalled = false;
bool g_phase2HooksInstalled = false;
uintptr_t g_exeBase = 0;
constexpr int kMaxHooks = 32;
void* g_hookTargets[kMaxHooks]{};
int g_hookCount = 0;
std::atomic<void*> g_localPlayerController{nullptr};
std::atomic<void*> g_localPlayerPawn{nullptr};
std::atomic<void*> g_localPlayerMesh{nullptr};
std::atomic<bool> g_vrPhysicalMeleeActive{false};

// Active D3D9 device & viewport geometry
std::mutex g_devMutex;
IDirect3DDevice9* g_d3d9Dev = nullptr;
IDirect3DDevice9On12* g_d3d9On12 = nullptr;

std::atomic<HWND> g_gameHwnd{nullptr};
std::atomic<uint32_t> g_vpWidth{0};
std::atomic<uint32_t> g_vpHeight{0};
std::atomic<uint32_t> g_hudWidth{0};
std::atomic<uint32_t> g_hudHeight{0};
std::atomic<bool> g_loggedAntiBlur{false};
std::atomic<bool> g_loggedHudCanvas{false};

// Per-frame Game Thread state
bool g_inMainDraw = false;
bool g_after3DViews = false;
bool g_recursiveCalc = false;
int  g_eyeIndex = -1;
void* g_curLocalPlayer = nullptr;
void* g_curViewFamily = nullptr;
void* g_curViewport = nullptr;
void* g_curViewDrawer = nullptr;
FVector  g_curOutLoc{};
FRotator g_curOutRot{};
void* g_pendingFreeLeftView = nullptr;
void* g_rightEyeViewState = nullptr;

// Aligned matrices passed to FSceneView::FSceneView (movaps required!)
alignas(16) FMatrix g_vrViewMatrix{};
alignas(16) FMatrix g_vrProjMatrix{};

// Eye tag queue bridging Game Thread -> Render Thread
enum class EyeTag : int {
    None = -1,
    Left = 0,
    Right = 1,
    MonoBoth = 2,
};
struct RenderPassTag {
    EyeTag Tag = EyeTag::None;
    bool DisableNearDither = false;
};
std::mutex g_eyeQueueMutex;
std::deque<RenderPassTag> g_renderEyeQueue;
thread_local int g_rtDepth = 0;
thread_local bool g_rtDisableNearDither = false;

void PushEyeTag(EyeTag tag, bool disableNearDither) {
    std::lock_guard<std::mutex> lock(g_eyeQueueMutex);
    g_renderEyeQueue.push_back({tag, disableNearDither});
}

RenderPassTag PopEyeTag() {
    std::lock_guard<std::mutex> lock(g_eyeQueueMutex);
    if (g_renderEyeQueue.empty()) {
        return {};
    }
    RenderPassTag t = g_renderEyeQueue.front();
    g_renderEyeQueue.pop_front();
    return t;
}

void ClearEyeQueue() {
    std::lock_guard<std::mutex> lock(g_eyeQueueMutex);
    g_renderEyeQueue.clear();
}

bool VerifyPrologue(const char* name, uintptr_t base, uintptr_t rva, const uint8_t* sig, size_t sigLen) {
    const uint8_t* ptr = reinterpret_cast<const uint8_t*>(base + rva);
    if (std::memcmp(ptr, sig, sigLen) != 0) {
        LOG_ERR("Prologue mismatch for %s at RVA 0x%llX! Expected %02X %02X %02X %02X, got %02X %02X %02X %02X",
            name, static_cast<unsigned long long>(rva),
            sig[0], sig[1], sig[2], sig[3],
            ptr[0], ptr[1], ptr[2], ptr[3]);
        return false;
    }
    return true;
}

bool IsMainWindowMinimized() {
    HWND fg = GetActiveWindow();
    return (fg && IsIconic(fg));
}

void ApplyAntiBlurSettings() {
    const auto& cfg = GetConfig();
    if (cfg.DisableMotionBlur) {
        if (g_pSS_MotionBlur) *g_pSS_MotionBlur = 0;
        if (g_pSS_MotionBlurPause) *g_pSS_MotionBlurPause = 0;
        if (g_pSS_bAllowMotionBlurScreen) *g_pSS_bAllowMotionBlurScreen = 0;
    }
    if (cfg.DisableDepthOfField) {
        if (g_pSS_DepthOfField) *g_pSS_DepthOfField = 0;
        if (g_pSS_AdvancedDepthOfField) *g_pSS_AdvancedDepthOfField = 0;
    }
    if (cfg.DisableTemporalAA) {
        if (g_pSS_bAllowTemporalAA) *g_pSS_bAllowTemporalAA = 0;
    }
    if (g_pSS_OneFrameThreadLag) *g_pSS_OneFrameThreadLag = 0;

    if (!g_loggedAntiBlur.exchange(true)) {
        LOG_INFO("Applied in-memory UE3 VR overrides: NoMB=%d NoDoF=%d NoTAA=%d OneFrameThreadLag=0",
            cfg.DisableMotionBlur, cfg.DisableDepthOfField, cfg.DisableTemporalAA);
    }
}

void ScaleDesktopMouseToViewport(HWND hwnd, int32_t& x, int32_t& y) {
    const uint32_t hudW = g_hudWidth.load();
    const uint32_t hudH = g_hudHeight.load();
    const uint32_t targetW = (hudW > 0) ? hudW : g_vpWidth.load();
    const uint32_t targetH = (hudH > 0) ? hudH : g_vpHeight.load();
    if (!hwnd || !IsWindow(hwnd) || targetW == 0 || targetH == 0) return;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return;
    const int32_t cw = rc.right - rc.left;
    const int32_t ch = rc.bottom - rc.top;
    if (cw > 0 && ch > 0 && (static_cast<uint32_t>(cw) != targetW || static_cast<uint32_t>(ch) != targetH)) {
        x = static_cast<int32_t>(std::lround(static_cast<double>(x) * targetW / cw));
        y = static_cast<int32_t>(std::lround(static_cast<double>(y) * targetH / ch));
    }
}

// --- Phase 1.5 Viewport, HUD Canvas & Mouse Hooks ---

void __fastcall Hook_WinVp_UpdateRenderDevice(
    void* thisPtr, uint32_t sizeX, uint32_t sizeY,
    int32_t bFullscreen, int32_t bBorderless, int32_t bSave) {
    if (thisPtr) {
        HWND hwnd = *reinterpret_cast<HWND*>(reinterpret_cast<uint8_t*>(thisPtr) + 0xd8);
        if (hwnd && IsWindow(hwnd)) g_gameHwnd.store(hwnd);
    }

    const auto& cfg = GetConfig();
    auto& oxr = GetOpenXR();
    if (cfg.Enabled && cfg.MatchOpenXRResolution && oxr.IsInitialized()) {
        const auto& sc = oxr.GetEyeSwapchain(0);
        if (sc.Width > 0 && sc.Height > 0) {
            sizeX = sc.Width;
            sizeY = sc.Height;
            bFullscreen = 0;
            bBorderless = 0;
            bSave = 0;
            LOG_INFO("Overriding UE3 render target to OpenXR eye size: %ux%u (windowed, bSave=0)", sizeX, sizeY);
        }
    }

    uint32_t hudW = sizeX;
    uint32_t hudH = sizeY;
    ComputeHudCanvasSize(sizeX, sizeY, cfg.HudAspect, hudW, hudH);
    g_vpWidth.store(sizeX);
    g_vpHeight.store(sizeY);
    g_hudWidth.store(hudW);
    g_hudHeight.store(hudH);
    g_origUpdateRD(thisPtr, sizeX, sizeY, bFullscreen, bBorderless, bSave);
}

void __fastcall Hook_WinVp_UpdateWindow(
    void* thisPtr, int32_t bFullscreen, int32_t bTopMost, uint32_t dwStyle,
    int32_t winX, int32_t winY, int32_t winW, int32_t winH) {
    if (thisPtr) {
        HWND hwnd = *reinterpret_cast<HWND*>(reinterpret_cast<uint8_t*>(thisPtr) + 0xd8);
        if (hwnd && IsWindow(hwnd)) g_gameHwnd.store(hwnd);
    }

    const auto& cfg = GetConfig();
    auto& oxr = GetOpenXR();
    if (cfg.Enabled && cfg.MatchOpenXRResolution && oxr.IsInitialized()) {
        const auto& sc = oxr.GetEyeSwapchain(0);
        bFullscreen = 0;
        bTopMost = 0;
        if (sc.Width > 0 && sc.Height > 0) {
            const int32_t maxH = cfg.DesktopMirrorMaxHeight;
            const double aspect = static_cast<double>(sc.Width) / static_cast<double>(sc.Height);
            int32_t targetH = std::min(static_cast<int32_t>(sc.Height), maxH);
            int32_t targetW = static_cast<int32_t>(std::lround(targetH * aspect));
            winW = targetW;
            winH = targetH;
        }
    }

    g_origUpdateWin(thisPtr, bFullscreen, bTopMost, dwStyle, winX, winY, winW, winH);
}

void __fastcall Hook_WinVp_ShowCursor(void* thisPtr, int32_t bShow) {
    GetVRInput().SetGameCursorVisible(bShow != 0);
    g_origShowCursor(thisPtr, bShow);
}

void __fastcall Hook_WinVp_GetMousePos(void* thisPtr, FIntPoint* outPos) {
    int32_t lx = 0, ly = 0;
    if (outPos && GetVRInput().GetLaserMousePos(lx, ly)) {
        outPos->X = lx;
        outPos->Y = ly;
        return;
    }
    g_origGetMousePos(thisPtr, outPos);
    if (outPos && thisPtr) {
        HWND hwnd = *reinterpret_cast<HWND*>(reinterpret_cast<uint8_t*>(thisPtr) + 0xd0);
        ScaleDesktopMouseToViewport(hwnd, outPos->X, outPos->Y);
    }
}

int32_t __fastcall Hook_WinVp_GetMouseX(void* thisPtr) {
    int32_t lx = 0, ly = 0;
    if (GetVRInput().GetLaserMousePos(lx, ly)) {
        return lx;
    }
    int32_t x = g_origGetMouseX(thisPtr);
    if (thisPtr) {
        HWND hwnd = *reinterpret_cast<HWND*>(reinterpret_cast<uint8_t*>(thisPtr) + 0xd0);
        int32_t dummyY = 0;
        ScaleDesktopMouseToViewport(hwnd, x, dummyY);
    }
    return x;
}

int32_t __fastcall Hook_WinVp_GetMouseY(void* thisPtr) {
    int32_t lx = 0, ly = 0;
    if (GetVRInput().GetLaserMousePos(lx, ly)) {
        return ly;
    }
    int32_t y = g_origGetMouseY(thisPtr);
    if (thisPtr) {
        HWND hwnd = *reinterpret_cast<HWND*>(reinterpret_cast<uint8_t*>(thisPtr) + 0xd0);
        int32_t dummyX = 0;
        ScaleDesktopMouseToViewport(hwnd, dummyX, y);
    }
    return y;
}

void __fastcall Hook_UCanvas_Update(void* canvas) {
    if (canvas && g_inMainDraw && g_after3DViews) {
        const uint32_t vpW = g_vpWidth.load();
        const uint32_t vpH = g_vpHeight.load();
        const uint32_t hudW = g_hudWidth.load();
        const uint32_t hudH = g_hudHeight.load();
        if (vpW > 0 && vpH > 0 && hudW > 0 && hudH > 0 && (hudW != vpW || hudH != vpH)) {
            int32_t* pSizeX = reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(canvas) + 0x90);
            int32_t* pSizeY = reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(canvas) + 0x94);
            if (*pSizeX == static_cast<int32_t>(vpW) && *pSizeY == static_cast<int32_t>(vpH)) {
                *pSizeX = static_cast<int32_t>(hudW);
                *pSizeY = static_cast<int32_t>(hudH);
                if (!g_loggedHudCanvas.exchange(true)) {
                    LOG_INFO("Constrained 2D HUD UCanvas to %ux%u (aspect %.3f) inside %ux%u backbuffer",
                        hudW, hudH, static_cast<float>(hudW) / static_cast<float>(hudH), vpW, vpH);
                }
            }
        }
    }
    g_origUCanvasUpdate(canvas);
}

void __fastcall Hook_GVC_GetViewportSize(void* thisPtr, FVector2D* outSize) {
    g_origGetViewportSize(thisPtr, outSize);
    if (outSize && GetConfig().Enabled && GetOpenXR().IsInitialized()) {
        const uint32_t vpW = g_vpWidth.load();
        const uint32_t vpH = g_vpHeight.load();
        const uint32_t hudW = g_hudWidth.load();
        const uint32_t hudH = g_hudHeight.load();
        if (vpW > 0 && vpH > 0 && hudW > 0 && hudH > 0 && (hudW != vpW || hudH != vpH)) {
            if (std::fabs(outSize->X - static_cast<float>(vpW)) < 1.5f &&
                std::fabs(outSize->Y - static_cast<float>(vpH)) < 1.5f) {
                outSize->X = static_cast<float>(hudW);
                outSize->Y = static_cast<float>(hudH);
            }
        }
    }
}

// --- Core Stereo & Camera Detours ---

void EnsureVRMeleeFNamesResolved();
void InvokePawnTakeOutOrPutAway(void* pawn, bool takeOut);
extern uint32_t g_frameCounter;
extern bool g_prevGripWeaponHeld;

void __fastcall Hook_UGameViewportClient_Draw(void* thisPtr, void* viewport, void* sceneCanvas) {
    auto& oxr = GetOpenXR();
    auto& cfg = GetConfig();

    if (!cfg.Enabled || !oxr.IsInitialized() || IsMainWindowMinimized()) {
        g_origDraw(thisPtr, viewport, sceneCanvas);
        return;
    }

    if (g_fnFlushRC) {
        g_fnFlushRC();
    }
    ClearEyeQueue();

    if (g_pendingFreeLeftView) {
        if (g_fnFSceneViewDtor && g_fnUE3Delete) {
            g_fnFSceneViewDtor(g_pendingFreeLeftView);
            g_fnUE3Delete(g_pendingFreeLeftView, kFSceneViewSize);
        }
        g_pendingFreeLeftView = nullptr;
    }

    ApplyAntiBlurSettings();

    if (g_pNearClippingPlane) {
        *g_pNearClippingPlane = GetCamera().IsFirstPersonActiveThisFrame() ? cfg.FirstPersonNearClip : cfg.NearClip;
    }

    GetCamera().PollHotkeys();
    ++g_frameCounter;
    EnsureVRMeleeFNamesResolved();
    g_vrPhysicalMeleeActive.store(
        cfg.Enabled && cfg.VRPhysicalMelee && GetCamera().IsFirstPersonActiveThisFrame(),
        std::memory_order_relaxed);

    GetRenderer().ResetFrameCaptureFlags();
    const bool xrFrameStarted = oxr.BeginFrame();

    // Sync VR controller input, laser raycasting, recenter chords & XInput bridge
    const uint32_t hudW = g_hudWidth.load();
    const uint32_t hudH = g_hudHeight.load();
    GetVRInput().UpdateFrame(
        g_gameHwnd.load(),
        (hudW > 0) ? hudW : g_vpWidth.load(),
        (hudH > 0) ? hudH : g_vpHeight.load());

    const bool wantWeaponOut = g_vrPhysicalMeleeActive.load(std::memory_order_relaxed) &&
                               cfg.GripToAttack &&
                               GetVRInput().IsGripMeleeHeld();
    if (wantWeaponOut != g_prevGripWeaponHeld) {
        void* pawn = g_localPlayerPawn.load(std::memory_order_relaxed);
        if (pawn) {
            g_prevGripWeaponHeld = wantWeaponOut;
            InvokePawnTakeOutOrPutAway(pawn, wantWeaponOut);
        } else if (!wantWeaponOut) {
            g_prevGripWeaponHeld = false;
        }
    }

    g_inMainDraw = xrFrameStarted && oxr.GetFrameState().ShouldRender && oxr.GetFrameState().ViewsValid;
    g_after3DViews = false;
    g_recursiveCalc = false;
    g_eyeIndex = -1;
    g_curLocalPlayer = nullptr;
    g_curViewFamily = nullptr;
    g_curViewport = nullptr;
    g_curViewDrawer = nullptr;

    g_origDraw(thisPtr, viewport, sceneCanvas);

    g_vrPhysicalMeleeActive.store(
        cfg.Enabled && cfg.VRPhysicalMelee && GetCamera().IsFirstPersonActiveThisFrame(),
        std::memory_order_relaxed);

    g_after3DViews = false;
    g_inMainDraw = false;
    g_eyeIndex = -1;
}

void* __fastcall Hook_LocalPlayer_CalcSceneView(
    void* thisPtr,
    void* viewFamily,
    FVector* outLoc,
    FRotator* outRot,
    void* viewport,
    void* viewDrawer) {
    void* pcPtr = nullptr;
    void* pawnPtr = nullptr;
    if (g_inMainDraw && !g_recursiveCalc && g_curViewFamily == nullptr) {
        g_curLocalPlayer = thisPtr;
        g_curViewFamily = viewFamily;
        g_curViewport = viewport;
        g_curViewDrawer = viewDrawer;
        g_eyeIndex = 0;

        void* localMesh = nullptr;
        if (thisPtr) {
            uint8_t* pc = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(thisPtr) + kOff_LocalPlayer_Actor);
            pcPtr = pc;
            if (pc) {
                uint8_t* pawn = *reinterpret_cast<uint8_t**>(pc + kOff_PlayerController_Pawn);
                pawnPtr = pawn;
                if (pawn) {
                    localMesh = *reinterpret_cast<void**>(pawn + kOff_Pawn_Mesh);
                }
            }
        }
        g_localPlayerController.store(pcPtr, std::memory_order_relaxed);
        g_localPlayerPawn.store(pawnPtr, std::memory_order_relaxed);
        g_localPlayerMesh.store(localMesh, std::memory_order_relaxed);
    }

    void* result = g_origCalcSceneView(thisPtr, viewFamily, outLoc, outRot, viewport, viewDrawer);

    if (g_inMainDraw && !g_recursiveCalc && viewFamily == g_curViewFamily && outLoc && outRot) {
        g_curOutLoc = *outLoc;
        g_curOutRot = *outRot;
    }

    return result;
}

void* __fastcall Hook_FSceneView_Ctor(
    void* self, void* inFamily, void* inState, int32_t inParentViewIndex,
    int32_t inPlayerIndex, void* a6, void* a7, void* inViewActor,
    void* inPPChain, void* inPPSettings, void* inDrawer,
    float inX, float inY, float inClipX, float inClipY, float inSizeX, float inSizeY,
    const FMatrix* inViewMatrix, const FMatrix* inProjectionMatrix,
    const void* inBgColor, const void* inOverlayColor, const void* inColorScale,
    const void* inHiddenPrimitives, void* a24, float inLodDistFactor,
    int32_t bUseFovForLod, const FVector* inActorOrigin,
    uint64_t a28, void* a29, uint64_t a30, void* a31) {
    if (g_inMainDraw && inFamily == g_curViewFamily && (g_eyeIndex == 0 || g_eyeIndex == 1) &&
        inViewMatrix != nullptr && inProjectionMatrix != nullptr) {
        auto& oxr = GetOpenXR();
        const auto& fs = oxr.GetFrameState();
        const auto& cfg = GetConfig();

        if (fs.ViewsValid) {
            if (g_eyeIndex == 0) {
                AnchorPose thirdAnchor{};
                ExtractAnchorFromUE3ViewMatrix(*inViewMatrix, thirdAnchor.Position, thirdAnchor.YawRad, thirdAnchor.PitchRad);
                AnchorPose fpAnchor{};
                const bool useFp = GetCamera().TryBuildFirstPersonAnchor(thirdAnchor, GetTickCount64(), fpAnchor);
                const float activeScale = (useFp && cfg.FirstPersonWorldScale > 0.0f)
                    ? cfg.FirstPersonWorldScale
                    : cfg.WorldScale;
                GetCamera().SetActiveAnchor(useFp ? fpAnchor : thirdAnchor, activeScale, useFp);
            }

            VRConfig viewCfg = cfg;
            viewCfg.WorldScale = GetCamera().GetActiveWorldScale();
            if (GetCamera().IsFirstPersonActiveThisFrame()) {
                viewCfg.PitchFollowScale = 0.0f;
                viewCfg.CameraOffsetForward = 0.0f;
                viewCfg.CameraOffsetUp = 0.0f;
            }

            const XrView& xrView = fs.Views[g_eyeIndex];
            g_vrViewMatrix = BuildUE3EyeViewMatrix(
                GetCamera().GetAnchor(),
                xrView.pose,
                GetCamera().GetRecenterState(),
                viewCfg);
            const float activeNearClip = GetCamera().IsFirstPersonActiveThisFrame() ? cfg.FirstPersonNearClip : cfg.NearClip;
            if (g_pNearClippingPlane) {
                *g_pNearClippingPlane = activeNearClip;
            }
            g_vrProjMatrix = BuildUE3ProjectionMatrix(xrView.fov, activeNearClip);

            void* viewState = inState;
            if (g_eyeIndex == 1) {
                if (!g_rightEyeViewState && g_fnAllocateViewState) {
                    g_rightEyeViewState = g_fnAllocateViewState();
                    LOG_INFO("Allocated dedicated Right Eye FSceneViewState: %p", g_rightEyeViewState);
                }
                if (g_rightEyeViewState) {
                    viewState = g_rightEyeViewState;
                }
            }

            return g_origFSceneViewCtor(
                self, inFamily, viewState, inParentViewIndex,
                inPlayerIndex, a6, a7, inViewActor,
                inPPChain, inPPSettings, inDrawer,
                inX, inY, inClipX, inClipY, inSizeX, inSizeY,
                &g_vrViewMatrix, &g_vrProjMatrix,
                inBgColor, inOverlayColor, inColorScale,
                inHiddenPrimitives, a24, inLodDistFactor,
                bUseFovForLod, inActorOrigin,
                a28, a29, a30, a31);
        }
    }

    return g_origFSceneViewCtor(
        self, inFamily, inState, inParentViewIndex,
        inPlayerIndex, a6, a7, inViewActor,
        inPPChain, inPPSettings, inDrawer,
        inX, inY, inClipX, inClipY, inSizeX, inSizeY,
        inViewMatrix, inProjectionMatrix,
        inBgColor, inOverlayColor, inColorScale,
        inHiddenPrimitives, a24, inLodDistFactor,
        bUseFovForLod, inActorOrigin,
        a28, a29, a30, a31);
}

void __fastcall Hook_BeginRenderingViewFamily(void* canvas, void* viewFamily) {
    if (!g_inMainDraw || viewFamily != g_curViewFamily || viewFamily == nullptr) {
        g_origBeginRVF(canvas, viewFamily);
        if (g_inMainDraw) {
            g_after3DViews = true;
        }
        return;
    }

    // Clear SHOW_MotionBlur bit on FSceneViewFamily::ShowFlags (+0x28)
    if (GetConfig().DisableMotionBlur) {
        uint64_t* showFlags = reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(viewFamily) + 0x28);
        *showFlags &= ~kShowMotionBlur;
    }

    auto* views = reinterpret_cast<TArrayPtr*>(viewFamily);
    if (!views->Data || views->Num != 1 || !g_curLocalPlayer) {
        g_origBeginRVF(canvas, viewFamily);
        g_after3DViews = true;
        return;
    }

    const bool disableNearDither = GetCamera().IsFirstPersonActiveThisFrame() && GetConfig().DisableNearDitherInFirstPerson;

    if (!GetConfig().StereoEnabled) {
        PushEyeTag(EyeTag::MonoBoth, disableNearDither);
        g_origBeginRVF(canvas, viewFamily);
        g_after3DViews = true;
        g_eyeIndex = -1;
        return;
    }

    void* leftView = views->Data[0];
    PushEyeTag(EyeTag::Left, disableNearDither);
    g_origBeginRVF(canvas, viewFamily);

    g_pendingFreeLeftView = leftView;

    views->Num = 0;
    g_eyeIndex = 1;
    g_recursiveCalc = true;
    FVector rightLoc = g_curOutLoc;
    FRotator rightRot = g_curOutRot;
    void* rightView = g_origCalcSceneView(
        g_curLocalPlayer, g_curViewFamily, &rightLoc, &rightRot, g_curViewport, g_curViewDrawer);
    g_recursiveCalc = false;

    if (rightView && views->Num == 1) {
        PushEyeTag(EyeTag::Right, disableNearDither);
        g_origBeginRVF(canvas, viewFamily);
    } else {
        LOG_WARN("Right-eye CalcSceneView returned %p (Num=%d), falling back to single pass", rightView, views->Num);
        views->Data[0] = leftView;
        views->Num = 1;
        g_pendingFreeLeftView = nullptr;
    }

    g_after3DViews = true;
    g_eyeIndex = -1;
}

void __fastcall Hook_RenderViewFamily_RenderThread(void* sceneRenderer) {
    if (g_rtDepth > 0) {
        ++g_rtDepth;
        g_origRenderRT(sceneRenderer);
        --g_rtDepth;
        return;
    }

    RenderPassTag pass = PopEyeTag();
    const bool prevNoDither = g_rtDisableNearDither;
    g_rtDisableNearDither = pass.DisableNearDither;
    ++g_rtDepth;
    g_origRenderRT(sceneRenderer);
    --g_rtDepth;
    g_rtDisableNearDither = prevNoDither;

    if (pass.Tag == EyeTag::None) {
        return;
    }

    IDirect3DDevice9* dev = nullptr;
    IDirect3DDevice9On12* dev9On12 = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_devMutex);
        dev = g_d3d9Dev;
        dev9On12 = g_d3d9On12;
    }
    if (!dev || !dev9On12) {
        return;
    }

    if (pass.Tag == EyeTag::Left) {
        GetRenderer().CaptureEye(0, dev, dev9On12);
    } else if (pass.Tag == EyeTag::Right) {
        GetRenderer().CaptureEye(1, dev, dev9On12);
    } else if (pass.Tag == EyeTag::MonoBoth) {
        GetRenderer().CaptureEye(0, dev, dev9On12);
        GetRenderer().CaptureEye(1, dev, dev9On12);
    }
}

void __fastcall Hook_MaterialSetMeshA(
    void* thisPtr, void* shader, void* proxy, void* matRenderProxy, int32_t arg5, void* view) {
    if (g_rtDisableNearDither && proxy) {
        uint8_t* pFlag = static_cast<uint8_t*>(proxy) + kOff_Proxy_NearDitherFlags;
        const uint8_t saved = *pFlag;
        *pFlag = static_cast<uint8_t>(saved | kMask_DisableNearDither);
        g_origMaterialSetMeshA(thisPtr, shader, proxy, matRenderProxy, arg5, view);
        *pFlag = saved;
        return;
    }
    g_origMaterialSetMeshA(thisPtr, shader, proxy, matRenderProxy, arg5, view);
}

struct SkelIKCacheEntry {
    std::vector<FBoneAtom> PreIKBones;
    std::vector<FBoneAtom> CleanBones;
    VRPoseTargetsComp Targets{};
    float ArmLengthScale = 1.0f;
    float MaxTorsoYawDeg = 45.0f;
    float MaxArmStretch = 2.5f;
    bool HideHead = false;
    bool HasVRPose = false;
    int32_t CheckBoneIdx = -1;
    FVector ExpectedCheckBonePos{};
    int32_t CheckExtraBoneIdx = -1;
    FVector ExpectedCheckExtraPos{};
    FQuat ExpectedCheckExtraRot{0.0f, 0.0f, 0.0f, 1.0f};
};

std::mutex g_preIkMutex;
std::unordered_map<void*, SkelIKCacheEntry> g_skelIKCache;
std::atomic<bool> g_loggedChildBlendInPhysics{false};
std::atomic<bool> g_loggedRefToLocalFix{false};
std::atomic<bool> g_loggedRefToLocalArmBones{false};
std::atomic<bool> g_loggedHandOrientInfo{false};

struct VRMeleeHandState {
    bool Valid[2]{false, false};
    FVector WorldPos[2]{};
    FVector PrevWorldPos[2]{};
    FVector ForwardDir[2]{};
    FVector PrevForwardDir[2]{};
    FVector UpDir[2]{};
    FVector PrevUpDir[2]{};
};

std::mutex g_meleeHandMutex;
VRMeleeHandState g_meleeHands{};

// --- Phase 2.3 UE3 Reflection & Physical VR Melee Helpers ---

bool IsReadableRangeLocal(const void* ptr, size_t size) {
    if (!ptr || size == 0) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    constexpr DWORD kReadableMask =
        PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & kReadableMask) == 0 || (mbi.Protect & PAGE_GUARD) != 0) {
        return false;
    }
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (start + size) <= regionEnd;
}

std::string ReadFNameFromGNames(uintptr_t exeBase, int32_t nameIndex) {
    if (!exeBase || nameIndex < 0 || nameIndex >= 0x400000) {
        return {};
    }
    if (!IsReadableRangeLocal(reinterpret_cast<const void*>(exeBase + UE3SkelOffsets::kRva_GNames), sizeof(void*))) {
        return {};
    }
    uint8_t** gNames = *reinterpret_cast<uint8_t***>(exeBase + UE3SkelOffsets::kRva_GNames);
    if (!gNames || !IsReadableRangeLocal(&gNames[nameIndex], sizeof(void*))) {
        return {};
    }
    uint8_t* entry = gNames[nameIndex];
    if (!entry || !IsReadableRangeLocal(entry + UE3SkelOffsets::kFNameEntry_Flags, 16)) {
        return {};
    }
    const bool isWide = ((*reinterpret_cast<const uint8_t*>(entry + UE3SkelOffsets::kFNameEntry_Flags)) & 1u) != 0;
    const uint8_t* strPtr = entry + UE3SkelOffsets::kFNameEntry_String;
    if (!IsReadableRangeLocal(strPtr, isWide ? 4 : 2)) {
        return {};
    }
    std::string out;
    out.reserve(32);
    if (isWide) {
        const wchar_t* ws = reinterpret_cast<const wchar_t*>(strPtr);
        for (int i = 0; i < 63 && IsReadableRangeLocal(&ws[i], sizeof(wchar_t)) && ws[i] != 0; ++i) {
            out.push_back((ws[i] < 128) ? static_cast<char>(ws[i]) : '?');
        }
    } else {
        const char* cs = reinterpret_cast<const char*>(strPtr);
        for (int i = 0; i < 63 && IsReadableRangeLocal(&cs[i], 1) && cs[i] != 0; ++i) {
            out.push_back(cs[i]);
        }
    }
    return out;
}

using GetSuperStructFn = void*(__fastcall*)(void* ustruct);

int32_t FindUE3PropertyOffset(uintptr_t exeBase, void* ustruct, const char* propName) {
    if (!exeBase || !ustruct || !propName) {
        return -1;
    }
    void* curStruct = ustruct;
    for (int depth = 0; depth < 32 && curStruct; ++depth) {
        if (!IsReadableRangeLocal(static_cast<const uint8_t*>(curStruct) + 0x80, sizeof(void*))) {
            break;
        }
        void* field = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(curStruct) + 0x80);
        for (int steps = 0; steps < 512 && field; ++steps) {
            const uint8_t* fb = static_cast<const uint8_t*>(field);
            if (!IsReadableRangeLocal(fb + 0x48, 0x48)) {
                break;
            }
            void* fieldClass = *reinterpret_cast<void* const*>(fb + 0x50);
            if (fieldClass && IsReadableRangeLocal(static_cast<const uint8_t*>(fieldClass) + 0x128, sizeof(uint32_t))) {
                const uint32_t classFlags = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(fieldClass) + 0x128);
                if ((classFlags & 0x8000u) != 0) {
                    const int32_t nameIdx = *reinterpret_cast<const int32_t*>(fb + 0x48);
                    const std::string fname = ReadFNameFromGNames(exeBase, nameIdx);
                    if (fname == propName) {
                        return *reinterpret_cast<const int32_t*>(fb + 0x8c);
                    }
                }
            }
            field = *reinterpret_cast<void* const*>(fb + 0x60);
        }
        void** vtbl = *reinterpret_cast<void***>(curStruct);
        if (!vtbl || !IsReadableRangeLocal(vtbl + (0x270 / 8), sizeof(void*))) {
            break;
        }
        auto getSuper = reinterpret_cast<GetSuperStructFn>(vtbl[0x270 / 8]);
        if (!getSuper) {
            break;
        }
        void* nextStruct = getSuper(curStruct);
        if (nextStruct == curStruct) {
            break;
        }
        curStruct = nextStruct;
    }
    return -1;
}

void* FindLoadedClassByName(uintptr_t exeBase, const char* className) {
    if (!exeBase || !className) {
        return nullptr;
    }
    const uintptr_t arrAddr = exeBase + kRva_GObjObjects;
    if (!IsReadableRangeLocal(reinterpret_cast<const void*>(arrAddr), sizeof(TArrayPtr))) {
        return nullptr;
    }
    const TArrayPtr* gObjs = reinterpret_cast<const TArrayPtr*>(arrAddr);
    if (!gObjs->Data || gObjs->Num <= 0 || gObjs->Num > 2000000) {
        return nullptr;
    }
    for (int32_t i = 0; i < gObjs->Num; ++i) {
        if (!IsReadableRangeLocal(&gObjs->Data[i], sizeof(void*))) {
            break;
        }
        void* obj = gObjs->Data[i];
        if (!obj || !IsReadableRangeLocal(static_cast<const uint8_t*>(obj) + 0x48, 0x10)) {
            continue;
        }
        void* objClass = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(obj) + 0x50);
        if (!objClass || !IsReadableRangeLocal(static_cast<const uint8_t*>(objClass) + 0x48, 8)) {
            continue;
        }
        const int32_t clsNameIdx = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(objClass) + 0x48);
        if (ReadFNameFromGNames(exeBase, clsNameIdx) != "Class") {
            continue;
        }
        const int32_t objNameIdx = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(obj) + 0x48);
        if (ReadFNameFromGNames(exeBase, objNameIdx) == className) {
            return obj;
        }
    }
    return nullptr;
}

struct VRMeleeFNames {
    bool AllResolved = false;
    uint32_t LastTryFrame = 0;
    int32_t PlayComboAnimation = -1;
    int32_t SetAnimAction = -1;
    int32_t SetAnimAttackMode = -1;
    int32_t SetAnimAttackCombo = -1;
    int32_t TickAttackPush = -1;
    int32_t PlaySwingParticle = -1;
    int32_t PlayUmbrellaSwingParticle = -1;
    int32_t PlayUmbrellaCircleZoomParticles = -1;
    int32_t CanPlayerMove = -1;
    int32_t GroundAttack = -1;
    int32_t AirAttack = -1;
    int32_t CalcWeaponFire = -1;
    int32_t PutAwayWeapon = -1;
    int32_t PutAway = -1;
    FNameRaw AttackNotify{0, 0};
    FNameRaw Umbrella{0, 0};
    FNameRaw WeaponPoint{0, 0};
    FNameRaw TakeOutWeaponName{0, 0};
    FNameRaw PutAwayWeaponName{0, 0};
};

VRMeleeFNames g_meleeNames{};
uint32_t g_frameCounter = 0;
bool g_prevGripWeaponHeld = false;

struct WeaponClassInfo {
    bool IsWeapon = false;
    bool IsUnarmed = false;
    bool IsBaseballBat = false;
    int32_t Off_AttachmentSocket = -1;
    int32_t Off_DmgTypeOverride = -1;
    int32_t Off_CurrentAttackRemainingTime = -1;
    std::string ClassName;
};

std::mutex g_meleeMetaMutex;
std::unordered_map<void*, WeaponClassInfo> g_weaponClassCache;
std::unordered_map<void*, int32_t> g_ownerOffsetCache;

struct AttackNotifyOffsets {
    void* Func = nullptr;
    int32_t Socket = -1;
    int32_t Length = -1;
    int32_t Dmg = -1;
    int32_t Extent = -1;
    int32_t PlayerRotation = -1;
};

struct CalcFireOffsets {
    void* Func = nullptr;
    int32_t StartTrace = -1;
    int32_t EndTrace = -1;
    int32_t Extent = -1;
};

AttackNotifyOffsets g_attackNotifyOff{};
CalcFireOffsets g_calcFireOff{};
void* g_dmgUmbrellaSlash = nullptr;
void* g_dmgBaseballBat = nullptr;
void* g_dmgFists = nullptr;
void* g_dmgMelee = nullptr;
void* g_takeOutWeaponFnCached = nullptr;
int32_t g_takeOutInfinitelyOff = -1;
bool g_dmgClassesSearched = false;
bool g_meleeHooksInstalled = false;
std::atomic<bool> g_loggedFirstMeleeArm{false};
std::atomic<bool> g_loggedFirstMeleeTrace{false};
thread_local bool g_inSyntheticAttackNotify = false;
thread_local bool g_inSyntheticWeaponToggle = false;
thread_local int g_calcWeaponFireDepth = 0;

int32_t FindFNameIndexSafe(const wchar_t* name, FNameRaw* outRaw = nullptr) {
    if (!g_fnFNameCtor) {
        return -1;
    }
    FNameRaw fn{0, 0};
    g_fnFNameCtor(&fn, name, 0 /* FNAME_Find */);
    if (fn.Index <= 0) {
        return -1;
    }
    if (outRaw) {
        *outRaw = fn;
    }
    return fn.Index;
}

void EnsureVRMeleeFNamesResolved() {
    if (!g_meleeHooksInstalled || !g_fnFNameCtor || g_meleeNames.AllResolved) {
        return;
    }
    if (g_meleeNames.LastTryFrame != 0 && (g_frameCounter - g_meleeNames.LastTryFrame) < 60) {
        return;
    }
    g_meleeNames.LastTryFrame = g_frameCounter;

    auto resolve = [](int32_t& slot, const wchar_t* wname, FNameRaw* outRaw = nullptr) {
        if (slot <= 0) {
            slot = FindFNameIndexSafe(wname, outRaw);
        }
    };
    int32_t anIdx = g_meleeNames.AttackNotify.Index;
    int32_t umbIdx = g_meleeNames.Umbrella.Index;
    int32_t wpIdx = g_meleeNames.WeaponPoint.Index;
    int32_t towIdx = g_meleeNames.TakeOutWeaponName.Index;
    int32_t pawIdx = g_meleeNames.PutAwayWeaponName.Index;

    resolve(g_meleeNames.PlayComboAnimation, L"PlayComboAnimation");
    resolve(g_meleeNames.SetAnimAction, L"SetAnimAction");
    resolve(g_meleeNames.SetAnimAttackMode, L"SetAnimAttackMode");
    resolve(g_meleeNames.SetAnimAttackCombo, L"SetAnimAttackCombo");
    resolve(g_meleeNames.TickAttackPush, L"TickAttackPush");
    resolve(g_meleeNames.PlaySwingParticle, L"PlaySwingParticle");
    resolve(g_meleeNames.PlayUmbrellaSwingParticle, L"PlayUmbrellaSwingParticle");
    resolve(g_meleeNames.PlayUmbrellaCircleZoomParticles, L"PlayUmbrellaCircleZoomParticles");
    resolve(g_meleeNames.CanPlayerMove, L"CanPlayerMove");
    resolve(g_meleeNames.GroundAttack, L"GroundAttack");
    resolve(g_meleeNames.AirAttack, L"AirAttack");
    resolve(g_meleeNames.CalcWeaponFire, L"CalcWeaponFire");
    resolve(anIdx, L"AttackNotify", &g_meleeNames.AttackNotify);
    resolve(umbIdx, L"Umbrella", &g_meleeNames.Umbrella);
    resolve(wpIdx, L"WeaponPoint", &g_meleeNames.WeaponPoint);
    resolve(towIdx, L"TakeOutWeapon", &g_meleeNames.TakeOutWeaponName);
    resolve(pawIdx, L"PutAwayWeapon", &g_meleeNames.PutAwayWeaponName);
    g_meleeNames.PutAwayWeapon = pawIdx;
    resolve(g_meleeNames.PutAway, L"PutAway");

    const bool coreOk =
        g_meleeNames.PlayComboAnimation > 0 &&
        g_meleeNames.SetAnimAction > 0 &&
        g_meleeNames.SetAnimAttackMode > 0 &&
        g_meleeNames.SetAnimAttackCombo > 0 &&
        g_meleeNames.TickAttackPush > 0 &&
        g_meleeNames.PlaySwingParticle > 0 &&
        g_meleeNames.PlayUmbrellaSwingParticle > 0 &&
        g_meleeNames.PlayUmbrellaCircleZoomParticles > 0 &&
        g_meleeNames.CanPlayerMove > 0 &&
        g_meleeNames.GroundAttack > 0 &&
        g_meleeNames.AirAttack > 0 &&
        g_meleeNames.CalcWeaponFire > 0 &&
        g_meleeNames.AttackNotify.Index > 0 &&
        g_meleeNames.Umbrella.Index > 0 &&
        g_meleeNames.TakeOutWeaponName.Index > 0 &&
        g_meleeNames.PutAwayWeaponName.Index > 0;

    if (coreOk) {
        g_meleeNames.AllResolved = true;
        LOG_INFO("Resolved all VR physical melee FNames (GroundAttack=%d CalcWeaponFire=%d AttackNotify=%d Umbrella=%d TakeOutWeapon=%d PutAwayWeapon=%d PutAway=%d)",
            g_meleeNames.GroundAttack, g_meleeNames.CalcWeaponFire,
            g_meleeNames.AttackNotify.Index, g_meleeNames.Umbrella.Index,
            g_meleeNames.TakeOutWeaponName.Index, g_meleeNames.PutAwayWeaponName.Index,
            g_meleeNames.PutAway);
    }
}

bool IsLocalPlayerWeapon(void* obj, WeaponClassInfo* outInfo = nullptr) {
    void* pawn = g_localPlayerPawn.load(std::memory_order_relaxed);
    void* pc = g_localPlayerController.load(std::memory_order_relaxed);
    if (!obj || !pawn || obj == pawn || obj == pc || !g_exeBase) {
        return false;
    }
    if (!IsReadableRangeLocal(static_cast<const uint8_t*>(obj) + 0x48, 0x10) ||
        !IsReadableRangeLocal(static_cast<const uint8_t*>(pawn) + 0x48, 0x10)) {
        return false;
    }

    void* objClass = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(obj) + 0x50);
    void* pawnClass = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(pawn) + 0x50);
    if (!objClass || !pawnClass) {
        return false;
    }

    int32_t ownerOff = -1;
    WeaponClassInfo info{};
    {
        std::lock_guard<std::mutex> lock(g_meleeMetaMutex);
        auto oit = g_ownerOffsetCache.find(pawnClass);
        if (oit != g_ownerOffsetCache.end()) {
            ownerOff = oit->second;
        }
        auto wit = g_weaponClassCache.find(objClass);
        if (wit != g_weaponClassCache.end()) {
            info = wit->second;
        } else {
            // Flag as needing resolution outside lock
            info.Off_CurrentAttackRemainingTime = -2;
        }
    }

    if (ownerOff == -1) {
        ownerOff = FindUE3PropertyOffset(g_exeBase, pawnClass, "Owner");
        if (ownerOff >= 0) {
            std::lock_guard<std::mutex> lock(g_meleeMetaMutex);
            if (g_ownerOffsetCache.size() > 64) {
                g_ownerOffsetCache.clear();
            }
            g_ownerOffsetCache[pawnClass] = ownerOff;
            LOG_INFO("Resolved AActor::Owner offset=0x%X on pawn class %p", ownerOff, pawnClass);
        } else {
            return false;
        }
    }

    if (!IsReadableRangeLocal(static_cast<const uint8_t*>(obj) + ownerOff, sizeof(void*))) {
        return false;
    }
    void* owner = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(obj) + ownerOff);
    if (owner != pawn) {
        return false;
    }

    if (info.Off_CurrentAttackRemainingTime == -2) {
        WeaponClassInfo resolved{};
        const int32_t sockOff = FindUE3PropertyOffset(g_exeBase, objClass, "CurrentFireSocket");
        resolved.IsWeapon = (sockOff >= 0);
        if (resolved.IsWeapon) {
            resolved.Off_AttachmentSocket = FindUE3PropertyOffset(g_exeBase, objClass, "AttachmentSocket");
            resolved.Off_DmgTypeOverride = FindUE3PropertyOffset(g_exeBase, objClass, "DmgTypeOverride");
            resolved.Off_CurrentAttackRemainingTime = FindUE3PropertyOffset(g_exeBase, objClass, "CurrentAttackRemainingTime");
            if (IsReadableRangeLocal(static_cast<const uint8_t*>(objClass) + 0x48, 8)) {
                resolved.ClassName = ReadFNameFromGNames(g_exeBase,
                    *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(objClass) + 0x48));
            }
            resolved.IsUnarmed = (resolved.ClassName.find("Unarmed") != std::string::npos);
            resolved.IsBaseballBat = (resolved.ClassName.find("BaseballBat") != std::string::npos);
            LOG_INFO("Detected local player weapon class %s (sockOff=0x%X attachOff=0x%X dmgOff=0x%X remOff=0x%X)",
                resolved.ClassName.c_str(), sockOff,
                resolved.Off_AttachmentSocket, resolved.Off_DmgTypeOverride,
                resolved.Off_CurrentAttackRemainingTime);
        } else {
            resolved.Off_CurrentAttackRemainingTime = -1;
        }
        info = resolved;
        std::lock_guard<std::mutex> lock(g_meleeMetaMutex);
        if (g_weaponClassCache.size() > 128) {
            g_weaponClassCache.clear();
        }
        g_weaponClassCache[objClass] = resolved;
    }

    if (!info.IsWeapon) {
        return false;
    }
    if (outInfo) {
        *outInfo = info;
    }
    return true;
}

void* ResolveDamageClassForWeapon(const WeaponClassInfo& info) {
    if (!g_dmgClassesSearched && g_exeBase) {
        g_dmgClassesSearched = true;
        g_dmgUmbrellaSlash = FindLoadedClassByName(g_exeBase, "Hat_DamageType_UmbrellaSlash");
        g_dmgBaseballBat = FindLoadedClassByName(g_exeBase, "Hat_DamageType_BaseballBat");
        g_dmgFists = FindLoadedClassByName(g_exeBase, "Hat_DamageType_Fists");
        g_dmgMelee = FindLoadedClassByName(g_exeBase, "Hat_DamageType_Melee");
        LOG_INFO("Resolved VR melee damage classes: UmbrellaSlash=%p BaseballBat=%p Fists=%p Melee=%p",
            g_dmgUmbrellaSlash, g_dmgBaseballBat, g_dmgFists, g_dmgMelee);
    }
    if (info.IsBaseballBat && g_dmgBaseballBat) return g_dmgBaseballBat;
    if (info.IsUnarmed && g_dmgFists) return g_dmgFists;
    if (g_dmgUmbrellaSlash) return g_dmgUmbrellaSlash;
    return g_dmgMelee;
}

void TriggerSyntheticAttackNotify(void* weapon, const WeaponClassInfo& info) {
    if (!weapon || !g_fnFindFunction || !g_fnProcessEvent || g_meleeNames.AttackNotify.Index <= 0) {
        return;
    }
    if (g_inSyntheticAttackNotify) {
        return;
    }

    uint64_t packed = static_cast<uint64_t>(static_cast<uint32_t>(g_meleeNames.AttackNotify.Index)) |
                      (static_cast<uint64_t>(static_cast<uint32_t>(g_meleeNames.AttackNotify.Number)) << 32);
    void* fnAttackNotify = g_fnFindFunction(weapon, packed, 0);
    if (!fnAttackNotify || !IsReadableRangeLocal(static_cast<const uint8_t*>(fnAttackNotify) + 0xe2, sizeof(uint16_t))) {
        return;
    }
    const uint16_t parmsSize = *reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(fnAttackNotify) + 0xe2);
    uint8_t parmsBuf[128]{};
    if (parmsSize > sizeof(parmsBuf)) {
        return;
    }

    if (g_attackNotifyOff.Func != fnAttackNotify) {
        g_attackNotifyOff.Func = fnAttackNotify;
        g_attackNotifyOff.Socket = FindUE3PropertyOffset(g_exeBase, fnAttackNotify, "Socket");
        g_attackNotifyOff.Length = FindUE3PropertyOffset(g_exeBase, fnAttackNotify, "Length");
        g_attackNotifyOff.Dmg = FindUE3PropertyOffset(g_exeBase, fnAttackNotify, "dmg");
        g_attackNotifyOff.Extent = FindUE3PropertyOffset(g_exeBase, fnAttackNotify, "Extent");
        g_attackNotifyOff.PlayerRotation = FindUE3PropertyOffset(g_exeBase, fnAttackNotify, "PlayerRotation");
    }

    FNameRaw socketName = g_meleeNames.Umbrella;
    if (info.Off_AttachmentSocket >= 0 &&
        IsReadableRangeLocal(static_cast<const uint8_t*>(weapon) + info.Off_AttachmentSocket, sizeof(FNameRaw))) {
        const FNameRaw cand = *reinterpret_cast<const FNameRaw*>(static_cast<const uint8_t*>(weapon) + info.Off_AttachmentSocket);
        if (cand.Index > 0) {
            socketName = cand;
        }
    }

    void* dmgClass = nullptr;
    if (info.Off_DmgTypeOverride >= 0 &&
        IsReadableRangeLocal(static_cast<const uint8_t*>(weapon) + info.Off_DmgTypeOverride, sizeof(void*))) {
        dmgClass = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(weapon) + info.Off_DmgTypeOverride);
    }
    if (!dmgClass) {
        dmgClass = ResolveDamageClassForWeapon(info);
    }

    if (g_attackNotifyOff.Socket >= 0 && static_cast<size_t>(g_attackNotifyOff.Socket) + sizeof(FNameRaw) <= sizeof(parmsBuf)) {
        *reinterpret_cast<FNameRaw*>(parmsBuf + g_attackNotifyOff.Socket) = socketName;
    }
    if (g_attackNotifyOff.Length >= 0 && static_cast<size_t>(g_attackNotifyOff.Length) + sizeof(float) <= sizeof(parmsBuf)) {
        *reinterpret_cast<float*>(parmsBuf + g_attackNotifyOff.Length) = 65.0f;
    }
    if (g_attackNotifyOff.Extent >= 0 && static_cast<size_t>(g_attackNotifyOff.Extent) + sizeof(float) <= sizeof(parmsBuf)) {
        *reinterpret_cast<float*>(parmsBuf + g_attackNotifyOff.Extent) = 18.0f;
    }
    if (g_attackNotifyOff.Dmg >= 0 && static_cast<size_t>(g_attackNotifyOff.Dmg) + sizeof(void*) <= sizeof(parmsBuf)) {
        *reinterpret_cast<void**>(parmsBuf + g_attackNotifyOff.Dmg) = dmgClass;
    }
    if (g_attackNotifyOff.PlayerRotation >= 0 && static_cast<size_t>(g_attackNotifyOff.PlayerRotation) + sizeof(uint32_t) <= sizeof(parmsBuf)) {
        *reinterpret_cast<uint32_t*>(parmsBuf + g_attackNotifyOff.PlayerRotation) = 0;
    }

    g_inSyntheticAttackNotify = true;
    g_fnProcessEvent(weapon, fnAttackNotify, parmsBuf, nullptr);
    g_inSyntheticAttackNotify = false;

    if (!g_loggedFirstMeleeArm.exchange(true)) {
        LOG_INFO("VR physical melee armed: weapon=%s socket=%s dmg=%p",
            info.ClassName.c_str(),
            ReadFNameFromGNames(g_exeBase, socketName.Index).c_str(),
            dmgClass);
    }
}

void InvokePawnTakeOutOrPutAway(void* pawn, bool takeOut) {
    if (!pawn || !g_fnFindFunction || !g_fnProcessEvent || g_inSyntheticWeaponToggle) {
        return;
    }
    const FNameRaw fnName = takeOut ? g_meleeNames.TakeOutWeaponName : g_meleeNames.PutAwayWeaponName;
    if (fnName.Index <= 0) {
        return;
    }
    const uint64_t packed = static_cast<uint64_t>(static_cast<uint32_t>(fnName.Index)) |
                            (static_cast<uint64_t>(static_cast<uint32_t>(fnName.Number)) << 32);
    void* fn = g_fnFindFunction(pawn, packed, 0);
    if (!fn || !IsReadableRangeLocal(static_cast<const uint8_t*>(fn) + 0xe2, sizeof(uint16_t))) {
        LOG_WARN("VR weapon toggle: FindFunction(%s) failed on pawn %p",
            takeOut ? "TakeOutWeapon" : "PutAwayWeapon", pawn);
        return;
    }
    const uint16_t parmsSize = *reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(fn) + 0xe2);
    uint8_t parmsBuf[64]{};
    if (parmsSize > sizeof(parmsBuf)) {
        LOG_WARN("VR weapon toggle: parmsSize=%u exceeds %zu on %s",
            static_cast<unsigned>(parmsSize), sizeof(parmsBuf),
            takeOut ? "TakeOutWeapon" : "PutAwayWeapon");
        return;
    }
    if (takeOut) {
        if (g_takeOutWeaponFnCached != fn) {
            g_takeOutWeaponFnCached = fn;
            g_takeOutInfinitelyOff = FindUE3PropertyOffset(g_exeBase, fn, "infinitely");
            LOG_INFO("Resolved TakeOutWeapon::infinitely offset=%d (parmsSize=%u)",
                g_takeOutInfinitelyOff, static_cast<unsigned>(parmsSize));
        }
        if (g_takeOutInfinitelyOff >= 0 &&
            static_cast<size_t>(g_takeOutInfinitelyOff) + sizeof(uint32_t) <= sizeof(parmsBuf)) {
            *reinterpret_cast<uint32_t*>(parmsBuf + g_takeOutInfinitelyOff) = 1;
        }
    }
    g_inSyntheticWeaponToggle = true;
    g_fnProcessEvent(pawn, fn, parmsBuf, nullptr);
    g_inSyntheticWeaponToggle = false;
}

void ClearMeleeReflectionCaches() {
    std::lock_guard<std::mutex> lock(g_meleeMetaMutex);
    g_weaponClassCache.clear();
    g_ownerOffsetCache.clear();
    g_attackNotifyOff = {};
    g_calcFireOff = {};
    g_dmgUmbrellaSlash = nullptr;
    g_dmgBaseballBat = nullptr;
    g_dmgFists = nullptr;
    g_dmgMelee = nullptr;
    g_takeOutWeaponFnCached = nullptr;
    g_takeOutInfinitelyOff = -1;
    g_prevGripWeaponHeld = false;
    g_dmgClassesSearched = false;
    g_meleeNames = {};
    g_loggedFirstMeleeArm.store(false);
    g_loggedFirstMeleeTrace.store(false);
    {
        std::lock_guard<std::mutex> hlock(g_meleeHandMutex);
        g_meleeHands = {};
    }
}

void __fastcall Hook_ProcessInternal(void* self, void* stack, void* result) {
    if (!g_vrPhysicalMeleeActive.load(std::memory_order_relaxed) || !self || !stack ||
        g_inSyntheticAttackNotify || g_inSyntheticWeaponToggle) {
        g_origProcessInternal(self, stack, result);
        return;
    }
    void* func = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(stack) + 0x14);
    if (!func) {
        g_origProcessInternal(self, stack, result);
        return;
    }
    const int32_t fnNameIdx = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(func) + 0x48);
    if (fnNameIdx <= 0) {
        g_origProcessInternal(self, stack, result);
        return;
    }

    const bool isMeleeName =
        (fnNameIdx == g_meleeNames.PlayComboAnimation) ||
        (fnNameIdx == g_meleeNames.SetAnimAction) ||
        (fnNameIdx == g_meleeNames.SetAnimAttackMode) ||
        (fnNameIdx == g_meleeNames.SetAnimAttackCombo) ||
        (fnNameIdx == g_meleeNames.TickAttackPush) ||
        (fnNameIdx == g_meleeNames.PlaySwingParticle) ||
        (fnNameIdx == g_meleeNames.PlayUmbrellaSwingParticle) ||
        (fnNameIdx == g_meleeNames.PlayUmbrellaCircleZoomParticles) ||
        (fnNameIdx == g_meleeNames.CanPlayerMove) ||
        (fnNameIdx == g_meleeNames.GroundAttack) ||
        (fnNameIdx == g_meleeNames.AirAttack) ||
        (fnNameIdx == g_meleeNames.CalcWeaponFire) ||
        (fnNameIdx == g_meleeNames.PutAwayWeapon) ||
        (fnNameIdx == g_meleeNames.PutAway);

    if (!isMeleeName) {
        g_origProcessInternal(self, stack, result);
        return;
    }

    void* pawn = g_localPlayerPawn.load(std::memory_order_relaxed);
    void* pc = g_localPlayerController.load(std::memory_order_relaxed);

    if (fnNameIdx == g_meleeNames.PutAwayWeapon) {
        if (self == pawn && GetConfig().GripToAttack && GetVRInput().IsGripMeleeHeld()) {
            return;
        }
        g_origProcessInternal(self, stack, result);
        return;
    }
    if (fnNameIdx == g_meleeNames.TickAttackPush) {
        if (self == pawn || self == pc) {
            return;
        }
        g_origProcessInternal(self, stack, result);
        return;
    }
    if (fnNameIdx == g_meleeNames.PlayUmbrellaSwingParticle ||
        fnNameIdx == g_meleeNames.PlayUmbrellaCircleZoomParticles) {
        if (self == pawn) {
            return;
        }
        g_origProcessInternal(self, stack, result);
        return;
    }

    WeaponClassInfo wInfo{};
    if (!IsLocalPlayerWeapon(self, &wInfo)) {
        g_origProcessInternal(self, stack, result);
        return;
    }

    if (fnNameIdx == g_meleeNames.PutAway) {
        if (GetConfig().GripToAttack && GetVRInput().IsGripMeleeHeld()) {
            return;
        }
        g_origProcessInternal(self, stack, result);
        return;
    }

    if (fnNameIdx == g_meleeNames.PlaySwingParticle ||
        fnNameIdx == g_meleeNames.PlayComboAnimation ||
        fnNameIdx == g_meleeNames.SetAnimAction ||
        fnNameIdx == g_meleeNames.SetAnimAttackMode ||
        fnNameIdx == g_meleeNames.SetAnimAttackCombo) {
        return;
    }

    if (fnNameIdx == g_meleeNames.CanPlayerMove) {
        if (result) {
            *reinterpret_cast<uint32_t*>(result) = 1;
        }
        return;
    }

    if (fnNameIdx == g_meleeNames.GroundAttack || fnNameIdx == g_meleeNames.AirAttack) {
        g_origProcessInternal(self, stack, result);
        if (result && *reinterpret_cast<uint32_t*>(result) != 0) {
            if (wInfo.Off_CurrentAttackRemainingTime >= 0 &&
                IsReadableRangeLocal(static_cast<const uint8_t*>(self) + wInfo.Off_CurrentAttackRemainingTime, sizeof(float))) {
                float* pRem = reinterpret_cast<float*>(static_cast<uint8_t*>(self) + wInfo.Off_CurrentAttackRemainingTime);
                if (*pRem > 0.26f) {
                    *pRem = 0.26f;
                }
            }
            TriggerSyntheticAttackNotify(self, wInfo);
        }
        return;
    }

    if (fnNameIdx == g_meleeNames.CalcWeaponFire && g_calcWeaponFireDepth == 0) {
        if (g_calcFireOff.Func != func) {
            g_calcFireOff.Func = func;
            g_calcFireOff.StartTrace = FindUE3PropertyOffset(g_exeBase, func, "StartTrace");
            g_calcFireOff.EndTrace = FindUE3PropertyOffset(g_exeBase, func, "EndTrace");
            g_calcFireOff.Extent = FindUE3PropertyOffset(g_exeBase, func, "Extent");
        }
        uint8_t* locals = *reinterpret_cast<uint8_t* const*>(static_cast<const uint8_t*>(stack) + 0x2c);
        if (locals && g_calcFireOff.StartTrace >= 0 && g_calcFireOff.EndTrace >= 0 && g_calcFireOff.Extent >= 0) {
            VRMeleeHandState hs{};
            {
                std::lock_guard<std::mutex> hlock(g_meleeHandMutex);
                hs = g_meleeHands;
            }
            int handIdx = GetVRInput().GetLastAttackHand();
            if (handIdx < 0 || handIdx > 1) handIdx = 1;
            if (!hs.Valid[handIdx] && hs.Valid[1 - handIdx]) {
                handIdx = 1 - handIdx;
            }
            if (hs.Valid[handIdx]) {
                VRMeleeTraceInput tin{};
                tin.HandWorldPos = hs.WorldPos[handIdx];
                tin.PrevHandWorldPos = hs.PrevWorldPos[handIdx];
                tin.HandForwardWorld = hs.ForwardDir[handIdx];
                tin.PrevHandForwardWorld = hs.PrevForwardDir[handIdx];
                tin.HandUpWorld = hs.UpDir[handIdx];
                tin.PrevHandUpWorld = hs.PrevUpDir[handIdx];
                tin.IsWeaponHand = (!wInfo.IsUnarmed && handIdx == 1);

                FVector sTrace{}, eTrace{}, ext{};
                ComputeVRMeleeTraceSegment(tin, sTrace, eTrace, ext);
                *reinterpret_cast<FVector*>(locals + g_calcFireOff.StartTrace) = sTrace;
                *reinterpret_cast<FVector*>(locals + g_calcFireOff.EndTrace) = eTrace;
                *reinterpret_cast<FVector*>(locals + g_calcFireOff.Extent) = ext;

                if (!g_loggedFirstMeleeTrace.exchange(true)) {
                    LOG_INFO("VR physical melee CalcWeaponFire override active (hand=%d isWeapon=%d up=(%.2f,%.2f,%.2f) start=(%.1f,%.1f,%.1f) end=(%.1f,%.1f,%.1f))",
                        handIdx, tin.IsWeaponHand ? 1 : 0,
                        tin.HandUpWorld.X, tin.HandUpWorld.Y, tin.HandUpWorld.Z,
                        sTrace.X, sTrace.Y, sTrace.Z,
                        eTrace.X, eTrace.Y, eTrace.Z);
                }
            }
        }
        ++g_calcWeaponFireDepth;
        g_origProcessInternal(self, stack, result);
        --g_calcWeaponFireDepth;
        return;
    }

    g_origProcessInternal(self, stack, result);
}

void* ResolveAnimOwner(void* compPtr) {
    if (!compPtr) {
        return nullptr;
    }
    const uint8_t* comp = static_cast<const uint8_t*>(compPtr);
    if (IsReadableRangeLocal(comp + UE3SkelOffsets::kSkelMeshComp_ParentAnimComponent, sizeof(void*))) {
        void* parent = *reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_ParentAnimComponent);
        if (parent) {
            return parent;
        }
    }
    return compPtr;
}

void CaptureBonesToVec(void* compPtr, std::vector<FBoneAtom>& out) {
    out.clear();
    if (!compPtr) {
        return;
    }
    const uint8_t* comp = static_cast<const uint8_t*>(compPtr);
    const FBoneAtom* bones = *reinterpret_cast<const FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
    const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
    if (bones && numBones > 0 && numBones <= 1024) {
        out.assign(bones, bones + static_cast<size_t>(numBones));
    }
}

struct CheckBoneSample {
    int32_t HandIdx = -1;
    FVector HandPos{};
    int32_t ExtraIdx = -1;
    FVector ExtraPos{};
    FQuat ExtraRot{0.0f, 0.0f, 0.0f, 1.0f};
};

bool SampleCheckBonePos(void* compPtr, CheckBoneSample& out) {
    out = {};
    if (!compPtr || !g_exeBase) {
        return false;
    }
    const uint8_t* comp = static_cast<const uint8_t*>(compPtr);
    void* skelMesh = *reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SkeletalMesh);
    const FBoneAtom* bones = *reinterpret_cast<const FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
    const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
    if (!skelMesh || !bones || numBones <= 0 || numBones > 1024) {
        return false;
    }
    const SkeletonBoneMap* map = ResolveSkeletonBones(g_exeBase, skelMesh);
    if (!map) {
        return false;
    }
    const int32_t idx = (map->RightHand >= 0) ? map->RightHand
        : ((map->LeftHand >= 0) ? map->LeftHand : map->Head);
    if (idx < 0 || idx >= numBones) {
        return false;
    }
    out.HandIdx = idx;
    out.HandPos = {bones[idx].Translation[0], bones[idx].Translation[1], bones[idx].Translation[2]};

    int32_t extraIdx = -1;
    if (!map->RightForeArmExtras.empty()) {
        extraIdx = map->RightForeArmExtras[0];
    } else if (!map->LeftForeArmExtras.empty()) {
        extraIdx = map->LeftForeArmExtras[0];
    }
    if (extraIdx >= 0 && extraIdx < numBones) {
        out.ExtraIdx = extraIdx;
        out.ExtraPos = {bones[extraIdx].Translation[0], bones[extraIdx].Translation[1], bones[extraIdx].Translation[2]};
        out.ExtraRot = bones[extraIdx].Rotation;
    }
    return true;
}

void UpdateCacheCheckBone(void* compPtr, const CheckBoneSample& sample) {
    if (!compPtr || (sample.HandIdx < 0 && sample.ExtraIdx < 0)) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_preIkMutex);
    auto it = g_skelIKCache.find(compPtr);
    if (it != g_skelIKCache.end()) {
        it->second.CheckBoneIdx = sample.HandIdx;
        it->second.ExpectedCheckBonePos = sample.HandPos;
        it->second.CheckExtraBoneIdx = sample.ExtraIdx;
        it->second.ExpectedCheckExtraPos = sample.ExtraPos;
        it->second.ExpectedCheckExtraRot = sample.ExtraRot;
    }
}

void RestoreBonesFromVec(void* compPtr, const std::vector<FBoneAtom>& src) {
    if (!compPtr || src.empty()) {
        return;
    }
    const uint8_t* comp = static_cast<const uint8_t*>(compPtr);
    FBoneAtom* bones = *reinterpret_cast<FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
    const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
    if (bones && numBones > 0 && numBones <= 1024 && static_cast<size_t>(numBones) == src.size()) {
        std::memcpy(bones, src.data(), src.size() * sizeof(FBoneAtom));
    }
}

void TryRestorePreIKBones(void* compPtr) {
    if (!compPtr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_preIkMutex);
    auto it = g_skelIKCache.find(compPtr);
    if (it == g_skelIKCache.end()) {
        return;
    }
    RestoreBonesFromVec(compPtr, it->second.PreIKBones);
}

void SavePreIKAndVRPose(
    void* compPtr,
    const VRPoseTargetsComp& targets,
    float armLengthScale,
    float maxTorsoYawDeg,
    float maxArmStretch,
    bool hideHead) {
    if (!compPtr) {
        return;
    }
    const uint8_t* comp = static_cast<const uint8_t*>(compPtr);
    const FBoneAtom* bones = *reinterpret_cast<const FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
    const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
    if (!bones || numBones <= 0 || numBones > 1024) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_preIkMutex);
    auto it = g_skelIKCache.find(compPtr);
    if (it == g_skelIKCache.end()) {
        if (g_skelIKCache.size() >= 32) {
            g_skelIKCache.clear();
        }
        it = g_skelIKCache.emplace(compPtr, SkelIKCacheEntry{}).first;
    }
    it->second.PreIKBones.assign(bones, bones + static_cast<size_t>(numBones));
    it->second.CleanBones = it->second.PreIKBones;
    it->second.Targets = targets;
    it->second.ArmLengthScale = armLengthScale;
    it->second.MaxTorsoYawDeg = maxTorsoYawDeg;
    it->second.MaxArmStretch = maxArmStretch;
    it->second.HideHead = hideHead;
    it->second.HasVRPose = true;
    it->second.CheckBoneIdx = -1;
    it->second.ExpectedCheckBonePos = {};
    it->second.CheckExtraBoneIdx = -1;
    it->second.ExpectedCheckExtraPos = {};
    it->second.ExpectedCheckExtraRot = {0.0f, 0.0f, 0.0f, 1.0f};
}

void ErasePreIKBackup(void* compPtr) {
    if (!compPtr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_preIkMutex);
    g_skelIKCache.erase(compPtr);
}

void ClearPreIKBackups() {
    std::lock_guard<std::mutex> lock(g_preIkMutex);
    g_skelIKCache.clear();
    g_loggedChildBlendInPhysics.store(false);
    g_loggedRefToLocalFix.store(false);
    g_loggedRefToLocalArmBones.store(false);
    g_loggedHandOrientInfo.store(false);
}

void __fastcall Hook_MaterialSetMeshB(
    void* thisPtr, void* shader, void* proxy, void* matRenderProxy, int32_t arg5, void* view) {
    if (g_rtDisableNearDither && proxy) {
        uint8_t* pFlag = static_cast<uint8_t*>(proxy) + kOff_Proxy_NearDitherFlags;
        const uint8_t saved = *pFlag;
        *pFlag = static_cast<uint8_t>(saved | kMask_DisableNearDither);
        g_origMaterialSetMeshB(thisPtr, shader, proxy, matRenderProxy, arg5, view);
        *pFlag = saved;
        return;
    }
    g_origMaterialSetMeshB(thisPtr, shader, proxy, matRenderProxy, arg5, view);
}

FVector4* __fastcall Hook_GetGameStateSetAndAcceptDecals(
    FVector4* out, void* view, void* proxy, int32_t bAllowDecals) {
    FVector4* res = g_origGetGameState(out, view, proxy, bAllowDecals);
    if (g_rtDisableNearDither && res && res->Y < 10.0f) {
        // Select Cinematic branch of Hat_MaterialExpressionIsCinematic to bypass PlayerOcclusion dither
        res->Y = 10.0f;
    }
    return res;
}

// --- Phase 2 Skeletal IK & Online Party Sync Detours ---

void IKLogForward(const char* msg) {
    LOG_INFO("[VR_IK] %s", msg);
}

void NetLogForward(const char* msg) {
    LOG_INFO("[VR_NET] %s", msg);
}

void __fastcall Hook_HandleOnlinePartyCommand(void* mgr, void** bitReaderPtr, void* senderPlayerState) {
    if (GetConfig().MultiplayerVRSync &&
        GetVRNet().TryConsumeOnlinePartyCommand(mgr, bitReaderPtr, senderPlayerState, GetTickCount64())) {
        return;
    }
    if (g_origHandlePartyCmd) {
        g_origHandlePartyCmd(mgr, bitReaderPtr, senderPlayerState);
    }
}

void __fastcall Hook_BlendInPhysics(void* thisPtr, void* requiredBones) {
    void* animOwner = ResolveAnimOwner(thisPtr);
    VRPoseTargetsComp targets{};
    float armLengthScale = 1.0f;
    float maxTorsoYawDeg = 45.0f;
    float maxArmStretch = 2.5f;
    bool hideHead = false;
    bool hasVRPose = false;

    if (animOwner && g_exeBase) {
        std::lock_guard<std::mutex> lock(g_preIkMutex);
        auto it = g_skelIKCache.find(animOwner);
        if (it != g_skelIKCache.end() && it->second.HasVRPose) {
            RestoreBonesFromVec(animOwner, it->second.CleanBones);
            targets = it->second.Targets;
            armLengthScale = it->second.ArmLengthScale;
            maxTorsoYawDeg = it->second.MaxTorsoYawDeg;
            maxArmStretch = it->second.MaxArmStretch;
            hideHead = it->second.HideHead;
            hasVRPose = true;
        }
    }

    g_origBlendInPhysics(thisPtr, requiredBones);

    if (hasVRPose) {
        if (thisPtr != animOwner && !g_loggedChildBlendInPhysics.exchange(true)) {
            LOG_INFO("Hook_BlendInPhysics intercepted child mesh %p -> parent animOwner %p", thisPtr, animOwner);
        }
        std::vector<FBoneAtom> freshClean;
        CaptureBonesToVec(animOwner, freshClean);
        ApplyVRPoseToSkeletalMeshComponent(animOwner, g_exeBase, targets, armLengthScale, hideHead, maxTorsoYawDeg, maxArmStretch);
        CheckBoneSample sample{};
        SampleCheckBonePos(animOwner, sample);
        {
            std::lock_guard<std::mutex> lock(g_preIkMutex);
            auto it = g_skelIKCache.find(animOwner);
            if (it != g_skelIKCache.end()) {
                if (!freshClean.empty()) {
                    it->second.CleanBones = std::move(freshClean);
                }
                it->second.CheckBoneIdx = sample.HandIdx;
                it->second.ExpectedCheckBonePos = sample.HandPos;
                it->second.CheckExtraBoneIdx = sample.ExtraIdx;
                it->second.ExpectedCheckExtraPos = sample.ExtraPos;
                it->second.ExpectedCheckExtraRot = sample.ExtraRot;
            }
        }
    }
}

void __fastcall Hook_UpdateRefToLocalMatrices(
    void* refToLocal, void* meshComp, int32_t lodIndex, void* extraBones) {
    void* animOwner = ResolveAnimOwner(meshComp);
    if (animOwner && g_exeBase) {
        VRPoseTargetsComp targets{};
        float armLengthScale = 1.0f;
        float maxTorsoYawDeg = 45.0f;
        float maxArmStretch = 2.5f;
        bool hideHead = false;
        bool hasVRPose = false;
        bool needReapply = false;
        int32_t driftBoneIdx = -1;
        float driftSq = 0.0f;

        {
            std::lock_guard<std::mutex> lock(g_preIkMutex);
            auto it = g_skelIKCache.find(animOwner);
            if (it != g_skelIKCache.end() && it->second.HasVRPose) {
                hasVRPose = true;
                driftBoneIdx = it->second.CheckBoneIdx;
                if (!it->second.CleanBones.empty()) {
                    const uint8_t* comp = static_cast<const uint8_t*>(animOwner);
                    const FBoneAtom* bones = *reinterpret_cast<const FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
                    const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
                    if (bones && numBones > 0 && numBones <= 1024) {
                        bool drifted = false;
                        if (it->second.CheckBoneIdx >= 0 && it->second.CheckBoneIdx < numBones) {
                            const int32_t idx = it->second.CheckBoneIdx;
                            const float dx = bones[idx].Translation[0] - it->second.ExpectedCheckBonePos.X;
                            const float dy = bones[idx].Translation[1] - it->second.ExpectedCheckBonePos.Y;
                            const float dz = bones[idx].Translation[2] - it->second.ExpectedCheckBonePos.Z;
                            driftSq = dx * dx + dy * dy + dz * dz;
                            if (driftSq > 0.25f) {
                                driftBoneIdx = idx;
                                drifted = true;
                            }
                        }
                        if (!drifted && it->second.CheckExtraBoneIdx >= 0 && it->second.CheckExtraBoneIdx < numBones) {
                            const int32_t eIdx = it->second.CheckExtraBoneIdx;
                            const float edx = bones[eIdx].Translation[0] - it->second.ExpectedCheckExtraPos.X;
                            const float edy = bones[eIdx].Translation[1] - it->second.ExpectedCheckExtraPos.Y;
                            const float edz = bones[eIdx].Translation[2] - it->second.ExpectedCheckExtraPos.Z;
                            const float extraPosSq = edx * edx + edy * edy + edz * edz;
                            const FQuat& curQ = bones[eIdx].Rotation;
                            const FQuat& expQ = it->second.ExpectedCheckExtraRot;
                            const float qDot = std::fabs(curQ.X * expQ.X + curQ.Y * expQ.Y + curQ.Z * expQ.Z + curQ.W * expQ.W);
                            if (extraPosSq > 0.25f || qDot < 0.999f) {
                                driftBoneIdx = eIdx;
                                driftSq = extraPosSq;
                                drifted = true;
                            }
                        }
                        if (drifted) {
                            RestoreBonesFromVec(animOwner, it->second.CleanBones);
                            targets = it->second.Targets;
                            armLengthScale = it->second.ArmLengthScale;
                            maxTorsoYawDeg = it->second.MaxTorsoYawDeg;
                            maxArmStretch = it->second.MaxArmStretch;
                            hideHead = it->second.HideHead;
                            needReapply = true;
                        }
                    }
                }
            }
        }

        if (needReapply) {
            ApplyVRPoseToSkeletalMeshComponent(animOwner, g_exeBase, targets, armLengthScale, hideHead, maxTorsoYawDeg, maxArmStretch);
            CheckBoneSample sample{};
            SampleCheckBonePos(animOwner, sample);
            UpdateCacheCheckBone(animOwner, sample);
            if (!g_loggedRefToLocalFix.exchange(true)) {
                LOG_INFO("UpdateRefToLocalMatrices fixed SpaceBases drift (%.2f uu) on mesh=%p owner=%p bone=%d",
                    std::sqrt(driftSq), meshComp, animOwner, driftBoneIdx);
            }
        }

        if (hasVRPose && animOwner == g_localPlayerMesh.load(std::memory_order_relaxed) &&
            !g_loggedRefToLocalArmBones.exchange(true)) {
            const uint8_t* comp = static_cast<const uint8_t*>(animOwner);
            void* skelMesh = *reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SkeletalMesh);
            const FBoneAtom* bones = *reinterpret_cast<const FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
            const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
            if (bones && numBones > 35 && numBones <= 1024) {
                auto p = [&](int32_t i) -> const float* { return bones[i].Translation; };
                auto dist = [&](int32_t a, int32_t b) -> float {
                    if (a < 0 || a >= numBones || b < 0 || b >= numBones) return -1.0f;
                    const float dx = bones[a].Translation[0] - bones[b].Translation[0];
                    const float dy = bones[a].Translation[1] - bones[b].Translation[1];
                    const float dz = bones[a].Translation[2] - bones[b].Translation[2];
                    return std::sqrt(dx * dx + dy * dy + dz * dz);
                };
                LOG_INFO("Pre-skinning SpaceBases (mesh=%p owner=%p): LArm[18=(%.1f,%.1f,%.1f) 19=(%.1f,%.1f,%.1f) 20=(%.1f,%.1f,%.1f) 21=(%.1f,%.1f,%.1f)] RArm[32=(%.1f,%.1f,%.1f) 33=(%.1f,%.1f,%.1f) 34=(%.1f,%.1f,%.1f) 35=(%.1f,%.1f,%.1f)]",
                    meshComp, animOwner,
                    p(18)[0], p(18)[1], p(18)[2], p(19)[0], p(19)[1], p(19)[2],
                    p(20)[0], p(20)[1], p(20)[2], p(21)[0], p(21)[1], p(21)[2],
                    p(32)[0], p(32)[1], p(32)[2], p(33)[0], p(33)[1], p(33)[2],
                    p(34)[0], p(34)[1], p(34)[2], p(35)[0], p(35)[1], p(35)[2]);
                const SkeletonBoneMap* map = skelMesh ? ResolveSkeletonBones(g_exeBase, skelMesh) : nullptr;
                if (map) {
                    const int32_t lSlv = !map->LeftForeArmExtras.empty() ? map->LeftForeArmExtras[0] : -1;
                    const int32_t rSlv = !map->RightForeArmExtras.empty() ? map->RightForeArmExtras[0] : -1;
                    if (lSlv >= 0 && lSlv < numBones && rSlv >= 0 && rSlv < numBones) {
                        LOG_INFO("Pre-skinning Sleeves: L_Sleeve[%d]=(%.2f,%.2f,%.2f) dToHand=%.3f R_Sleeve[%d]=(%.2f,%.2f,%.2f) dToHand=%.3f",
                            lSlv, p(lSlv)[0], p(lSlv)[1], p(lSlv)[2], dist(lSlv, map->LeftHand),
                            rSlv, p(rSlv)[0], p(rSlv)[1], p(rSlv)[2], dist(rSlv, map->RightHand));
                    }
                }
            }
        }
    }

    g_origUpdateRefToLocal(refToLocal, meshComp, lodIndex, extraBones);
}

void __fastcall Hook_UpdateSkelPose(void* thisPtr, float deltaTime, int32_t bForceUpdate) {
    TryRestorePreIKBones(thisPtr);
    g_origUpdateSkelPose(thisPtr, deltaTime, bForceUpdate);

    if (!thisPtr || !g_exeBase) {
        return;
    }
    uint8_t* comp = static_cast<uint8_t*>(thisPtr);
    if (*reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_ParentAnimComponent) != nullptr) {
        ErasePreIKBackup(thisPtr);
        return;
    }

    const uint64_t nowMs = GetTickCount64();
    const auto& cfg = GetConfig();
    auto& oxr = GetOpenXR();

    if (thisPtr == g_localPlayerMesh.load() && cfg.Enabled && oxr.IsInitialized()) {
        FVector actorOrigin{};
        FVector headWorldPos{};
        FVector headCompPos{};
        if (!SampleCharacterHeadWorldPose(thisPtr, g_exeBase, actorOrigin, headWorldPos, headCompPos)) {
            ErasePreIKBackup(thisPtr);
            return;
        }

        // Always feed un-shrunk head position to 1st-person camera anchor BEFORE any head hiding
        GetCamera().UpdateLocalHeadSample(actorOrigin, headWorldPos, nowMs);

        const auto& fs = oxr.GetFrameState();
        if (!fs.ViewsValid) {
            ErasePreIKBackup(thisPtr);
            return;
        }

        void* skelMesh = *reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SkeletalMesh);
        const FBoneAtom* bones = *reinterpret_cast<const FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
        const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
        const SkeletonBoneMap* map = ResolveSkeletonBones(g_exeBase, skelMesh);
        if (!map || !map->HasAnyIKBone() || !bones || numBones <= 0 || numBones > 1024) {
            ErasePreIKBackup(thisPtr);
            return;
        }

        const FMatrix& l2w = *reinterpret_cast<const FMatrix*>(comp + UE3SkelOffsets::kSkelMeshComp_LocalToWorld);
        const FQuat qActorWorld = MatrixToQuat(l2w);
        const FQuat qCharToComp = ComputeCharacterFrameQuat(bones, numBones, *map);
        const FQuat qCharWorldInv = QuatConjugate(QuatNormalize(QuatMultiply(qActorWorld, qCharToComp)));

        const AnchorPose& anchor = GetCamera().GetAnchor();
        const RecenterState& rec = GetCamera().GetRecenterState();
        const bool isFP = GetCamera().IsFirstPersonActiveThisFrame();
        const float activeWorldScale = (isFP && cfg.FirstPersonWorldScale > 0.0f)
            ? cfg.FirstPersonWorldScale
            : cfg.WorldScale;
        const float pitchScale = isFP ? 0.0f : cfg.PitchFollowScale;

        AnchorPose anchorNow = anchor;
        if (isFP) {
            const FVector headOff = GetCamera().GetSmoothedHeadOffset();
            const float cy = std::cos(anchor.YawRad);
            const float sy = std::sin(anchor.YawRad);
            anchorNow.Position = {
                actorOrigin.X + headOff.X + cy * cfg.FirstPersonEyeForwardOffset,
                actorOrigin.Y + headOff.Y + sy * cfg.FirstPersonEyeForwardOffset,
                actorOrigin.Z + headOff.Z + cfg.FirstPersonEyeUpOffset
            };
            anchorNow.PitchRad = 0.0f;
        }

        FVector vrHeadWorldPos{};
        FQuat headWorldQuat{};
        ComputeWorldPoseFromOpenXR(anchorNow, fs.HeadPose, rec, activeWorldScale, pitchScale, vrHeadWorldPos, headWorldQuat);

        VRPoseTargetsComp targets{};
        targets.HeadValid = true;
        targets.HeadPos = headCompPos;
        targets.HeadRelRot = QuatNormalize(QuatMultiply(qCharWorldInv, headWorldQuat));
        targets.FirstPerson = isFP;
        if (isFP) {
            const FVector anchorPosComp = InverseTransformPointByRigidMatrix(l2w, anchorNow.Position);
            const FVector vrHeadPosComp = InverseTransformPointByRigidMatrix(l2w, vrHeadWorldPos);
            targets.HeadOffsetComp = {
                vrHeadPosComp.X - anchorPosComp.X,
                vrHeadPosComp.Y - anchorPosComp.Y,
                vrHeadPosComp.Z - anchorPosComp.Z
            };
        }

        const auto& cs = oxr.GetControllerState();
        bool newHandValid[2]{false, false};
        FVector newHandWorldPos[2]{};
        FVector newHandWorldFwd[2]{};
        FVector newHandWorldUp[2]{};

        for (int h = 0; h < 2; ++h) {
            if (!cs.Hand[h].GripValid) {
                continue;
            }
            XrPosef handPose = cs.Hand[h].GripPose;
            if (cfg.UseAimOrientationForHands && cs.Hand[h].AimValid) {
                handPose.orientation = cs.Hand[h].AimPose.orientation;
            }
            FVector handWorldPosRaw{};
            FQuat handWorldQuat{};
            ComputeWorldPoseFromOpenXR(anchorNow, handPose, rec, activeWorldScale, pitchScale, handWorldPosRaw, handWorldQuat);
            handWorldQuat = ApplyHandLocalRotationOffset(
                handWorldQuat, h, cfg.HandPitchOffsetDeg, cfg.HandYawOffsetDeg, cfg.HandRollOffsetDeg);

            if (cs.Hand[h].AimValid && !g_loggedHandOrientInfo.exchange(true)) {
                const XrVector3f gFwd = RotateXrVecByQuat(cs.Hand[h].GripPose.orientation, {0.0f, 0.0f, -1.0f});
                const XrVector3f gUp  = RotateXrVecByQuat(cs.Hand[h].GripPose.orientation, {0.0f, 1.0f, 0.0f});
                const XrVector3f aFwd = RotateXrVecByQuat(cs.Hand[h].AimPose.orientation, {0.0f, 0.0f, -1.0f});
                const float dotFwd = gFwd.x * aFwd.x + gFwd.y * aFwd.y + gFwd.z * aFwd.z;
                const float dotUp  = gUp.x * aFwd.x + gUp.y * aFwd.y + gUp.z * aFwd.z;
                const float gripToAimPitchDeg = std::atan2(dotUp, dotFwd) * 57.2957795f;
                LOG_INFO("Hand orientation active (hand=%d useAim=%d gripToAimPitch=%.1f deg offsets=(P:%.1f Y:%.1f R:%.1f))",
                    h, cfg.UseAimOrientationForHands ? 1 : 0, gripToAimPitchDeg,
                    cfg.HandPitchOffsetDeg, cfg.HandYawOffsetDeg, cfg.HandRollOffsetDeg);
            }
            const FVector handWorldPos{
                vrHeadWorldPos.X + (handWorldPosRaw.X - vrHeadWorldPos.X) * cfg.HandReachScale,
                vrHeadWorldPos.Y + (handWorldPosRaw.Y - vrHeadWorldPos.Y) * cfg.HandReachScale,
                vrHeadWorldPos.Z + (handWorldPosRaw.Z - vrHeadWorldPos.Z) * cfg.HandReachScale
            };
            const FVector handCompPos = InverseTransformPointByRigidMatrix(l2w, handWorldPos);
            const FQuat handRelRot = QuatNormalize(QuatMultiply(qCharWorldInv, handWorldQuat));

            newHandValid[h] = true;
            newHandWorldPos[h] = handWorldPos;
            newHandWorldFwd[h] = QuatRotateVector(handWorldQuat, {1.0f, 0.0f, 0.0f});
            newHandWorldUp[h] = QuatRotateVector(handWorldQuat, {0.0f, 0.0f, 1.0f});

            if (h == 0) {
                targets.LeftHandValid = true;
                targets.LeftHandPos = handCompPos;
                targets.LeftHandRelRot = handRelRot;
            } else {
                targets.RightHandValid = true;
                targets.RightHandPos = handCompPos;
                targets.RightHandRelRot = handRelRot;
            }
        }

        {
            std::lock_guard<std::mutex> hlock(g_meleeHandMutex);
            for (int h = 0; h < 2; ++h) {
                if (newHandValid[h]) {
                    if (g_meleeHands.Valid[h]) {
                        g_meleeHands.PrevWorldPos[h] = g_meleeHands.WorldPos[h];
                        g_meleeHands.PrevForwardDir[h] = g_meleeHands.ForwardDir[h];
                        g_meleeHands.PrevUpDir[h] = g_meleeHands.UpDir[h];
                    } else {
                        g_meleeHands.PrevWorldPos[h] = newHandWorldPos[h];
                        g_meleeHands.PrevForwardDir[h] = newHandWorldFwd[h];
                        g_meleeHands.PrevUpDir[h] = newHandWorldUp[h];
                    }
                    g_meleeHands.WorldPos[h] = newHandWorldPos[h];
                    g_meleeHands.ForwardDir[h] = newHandWorldFwd[h];
                    g_meleeHands.UpDir[h] = newHandWorldUp[h];
                    g_meleeHands.Valid[h] = true;
                } else {
                    g_meleeHands.Valid[h] = false;
                }
            }
        }

        const bool applyIK = cfg.EnableBodyIK && (isFP || cfg.BodyIKInThirdPerson);
        if (applyIK) {
            const bool hideHead = isFP && cfg.HideLocalHeadInFirstPerson;
            SavePreIKAndVRPose(thisPtr, targets, cfg.ArmLengthScale, cfg.MaxTorsoYawOffsetDeg, cfg.MaxArmStretch, hideHead);
            ApplyVRPoseToSkeletalMeshComponent(thisPtr, g_exeBase, targets, cfg.ArmLengthScale, hideHead, cfg.MaxTorsoYawOffsetDeg, cfg.MaxArmStretch);
            CheckBoneSample sample{};
            SampleCheckBonePos(thisPtr, sample);
            UpdateCacheCheckBone(thisPtr, sample);

            if (cfg.MultiplayerVRSync) {
                GetVRNet().BroadcastLocalPoseIfDue(targets, nowMs, cfg.VRSyncRateHz, true);
            }
        } else {
            ErasePreIKBackup(thisPtr);
        }
        return;
    }

    if (cfg.MultiplayerVRSync && GetVRNet().IsReady()) {
        VRPoseTargetsComp remoteTargets{};
        if (GetVRNet().LookupRemotePoseForMesh(thisPtr, nowMs, remoteTargets)) {
            SavePreIKAndVRPose(thisPtr, remoteTargets, cfg.ArmLengthScale, cfg.MaxTorsoYawOffsetDeg, cfg.MaxArmStretch, false);
            ApplyVRPoseToSkeletalMeshComponent(thisPtr, g_exeBase, remoteTargets, cfg.ArmLengthScale, false, cfg.MaxTorsoYawOffsetDeg, cfg.MaxArmStretch);
            CheckBoneSample sample{};
            SampleCheckBonePos(thisPtr, sample);
            UpdateCacheCheckBone(thisPtr, sample);
            return;
        }
    }

    ErasePreIKBackup(thisPtr);
}

bool CreateAndEnableHook(const char* name, uintptr_t addr, void* detour, void** orig) {
    if (g_hookCount >= kMaxHooks) {
        return false;
    }
    void* target = reinterpret_cast<void*>(addr);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st != MH_OK) {
        LOG_ERR("MH_CreateHook failed for %s (%d)", name, static_cast<int>(st));
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG_ERR("MH_EnableHook failed for %s (%d)", name, static_cast<int>(st));
        return false;
    }
    g_hookTargets[g_hookCount++] = target;
    LOG_INFO("Hooked %s at %p", name, target);
    return true;
}

} // namespace

void SetActiveD3D9Device(IDirect3DDevice9* dev, IDirect3DDevice9On12* dev9On12) {
    std::lock_guard<std::mutex> lock(g_devMutex);
    g_d3d9Dev = dev;
    g_d3d9On12 = dev9On12;
}

void ClearActiveD3D9Device() {
    std::lock_guard<std::mutex> lock(g_devMutex);
    g_d3d9Dev = nullptr;
    g_d3d9On12 = nullptr;
}

bool InstallPhase2HooksInternal(uintptr_t base) {
    if (g_phase2HooksInstalled) {
        return true;
    }
    g_exeBase = base;
    SetIKLogCallback(&IKLogForward);
    SetNetLogCallback(&NetLogForward);

    bool sigOk = true;
    sigOk &= VerifyPrologue("USkeletalMeshComponent::UpdateSkelPose", base, kRva_UpdateSkelPose, kSig_UpdateSkelPose, sizeof(kSig_UpdateSkelPose));
    sigOk &= VerifyPrologue("USkeletalMeshComponent::BlendInPhysics", base, kRva_BlendInPhysics, kSig_BlendInPhysics, sizeof(kSig_BlendInPhysics));
    sigOk &= VerifyPrologue("UpdateRefToLocalMatrices", base, kRva_UpdateRefToLocal, kSig_UpdateRefToLocal, sizeof(kSig_UpdateRefToLocal));
    sigOk &= VerifyPrologue("HandleOnlinePartyCommand", base, UE3NetOffsets::kRva_HandleOnlinePartyCommand, kSig_HandlePartyCmd, sizeof(kSig_HandlePartyCmd));
    sigOk &= VerifyPrologue("FBitWriter::FBitWriter", base, UE3NetOffsets::kRva_FBitWriter_Ctor, kSig_BitWriterCtor, sizeof(kSig_BitWriterCtor));
    sigOk &= VerifyPrologue("FArchive::operator<<FString", base, UE3NetOffsets::kRva_SerializeFString, kSig_SerializeFString, sizeof(kSig_SerializeFString));
    sigOk &= VerifyPrologue("UE3_appFree", base, UE3NetOffsets::kRva_AppFree, kSig_AppFree, sizeof(kSig_AppFree));

    if (!sigOk) {
        LOG_WARN("Phase 2 prologue verification failed; skeletal IK & Online Party sync disabled");
        return false;
    }

    GetVRNet().InitUE3Bindings(base);

    bool ok = true;
    ok &= CreateAndEnableHook("USkeletalMeshComponent::UpdateSkelPose", base + kRva_UpdateSkelPose,
        reinterpret_cast<void*>(&Hook_UpdateSkelPose), reinterpret_cast<void**>(&g_origUpdateSkelPose));
    ok &= CreateAndEnableHook("USkeletalMeshComponent::BlendInPhysics", base + kRva_BlendInPhysics,
        reinterpret_cast<void*>(&Hook_BlendInPhysics), reinterpret_cast<void**>(&g_origBlendInPhysics));
    ok &= CreateAndEnableHook("UpdateRefToLocalMatrices", base + kRva_UpdateRefToLocal,
        reinterpret_cast<void*>(&Hook_UpdateRefToLocalMatrices), reinterpret_cast<void**>(&g_origUpdateRefToLocal));
    ok &= CreateAndEnableHook("HandleOnlinePartyCommand", base + UE3NetOffsets::kRva_HandleOnlinePartyCommand,
        reinterpret_cast<void*>(&Hook_HandleOnlinePartyCommand), reinterpret_cast<void**>(&g_origHandlePartyCmd));

    g_phase2HooksInstalled = ok;
    if (ok) {
        LOG_INFO("Phase 2 skeletal IK & Online Party VR sync hooks installed");
    }
    return ok;
}

bool InstallSpectatorHooks() {
    if (g_phase2HooksInstalled) {
        return true;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base) {
        LOG_ERR("GetModuleHandleW(nullptr) failed");
        return false;
    }
    return InstallPhase2HooksInternal(base);
}

bool InstallUE3Hooks() {
    if (g_hooksInstalled) {
        return true;
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base) {
        LOG_ERR("GetModuleHandleW(nullptr) failed");
        return false;
    }
    g_exeBase = base;
    LOG_INFO("HatinTimeGame.exe image base: 0x%llX", static_cast<unsigned long long>(base));

    bool sigOk = true;
    sigOk &= VerifyPrologue("UGameViewportClient::Draw", base, kRva_GameViewportClient_Draw, kSig_Draw, sizeof(kSig_Draw));
    sigOk &= VerifyPrologue("ULocalPlayer::CalcSceneView", base, kRva_LocalPlayer_CalcSceneView, kSig_Calc, sizeof(kSig_Calc));
    sigOk &= VerifyPrologue("FSceneView::FSceneView", base, kRva_FSceneView_Ctor, kSig_Ctor, sizeof(kSig_Ctor));
    sigOk &= VerifyPrologue("FSceneView::~FSceneView", base, kRva_FSceneView_Dtor, kSig_Dtor, sizeof(kSig_Dtor));
    sigOk &= VerifyPrologue("UE3_Delete", base, kRva_UE3_Delete, kSig_Delete, sizeof(kSig_Delete));
    sigOk &= VerifyPrologue("BeginRenderingViewFamily", base, kRva_BeginRenderingViewFamily, kSig_BeginRVF, sizeof(kSig_BeginRVF));
    sigOk &= VerifyPrologue("RenderViewFamily_RenderThread", base, kRva_RenderViewFamily_RenderThread, kSig_RenderRT, sizeof(kSig_RenderRT));
    sigOk &= VerifyPrologue("AllocateViewState", base, kRva_AllocateViewState, kSig_AllocVS, sizeof(kSig_AllocVS));
    sigOk &= VerifyPrologue("FlushRenderingCommands", base, kRva_FlushRenderingCommands, kSig_FlushRC, sizeof(kSig_FlushRC));

    sigOk &= VerifyPrologue("FWindowsViewport::UpdateRenderDevice", base, kRva_WinVp_UpdateRenderDevice, kSig_UpdateRD, sizeof(kSig_UpdateRD));
    sigOk &= VerifyPrologue("FWindowsViewport::UpdateWindow", base, kRva_WinVp_UpdateWindow, kSig_UpdateWin, sizeof(kSig_UpdateWin));
    sigOk &= VerifyPrologue("FWindowsViewport::ShowCursor", base, kRva_WinVp_ShowCursor, kSig_ShowCursor, sizeof(kSig_ShowCursor));
    sigOk &= VerifyPrologue("FWindowsViewport::GetMousePos", base, kRva_WinVp_GetMousePos, kSig_GetMousePos, sizeof(kSig_GetMousePos));
    sigOk &= VerifyPrologue("FWindowsViewport::GetMouseX", base, kRva_WinVp_GetMouseX, kSig_GetMouseX, sizeof(kSig_GetMouseX));
    sigOk &= VerifyPrologue("FWindowsViewport::GetMouseY", base, kRva_WinVp_GetMouseY, kSig_GetMouseY, sizeof(kSig_GetMouseY));
    sigOk &= VerifyPrologue("UCanvas::Update", base, kRva_UCanvas_Update, kSig_UCanvasUpdate, sizeof(kSig_UCanvasUpdate));
    sigOk &= VerifyPrologue("UGameViewportClient::GetViewportSize", base, kRva_GVC_GetViewportSize, kSig_GetViewportSize, sizeof(kSig_GetViewportSize));

    if (!sigOk) {
        LOG_ERR("Aborting UE3 hook installation due to prologue verification failure (game version mismatch?)");
        return false;
    }

    g_fnFSceneViewDtor    = reinterpret_cast<FSceneViewDtorFn>(base + kRva_FSceneView_Dtor);
    g_fnUE3Delete         = reinterpret_cast<UE3DeleteFn>(base + kRva_UE3_Delete);
    g_fnAllocateViewState = reinterpret_cast<AllocateViewStateFn>(base + kRva_AllocateViewState);
    g_fnFlushRC           = reinterpret_cast<FlushRenderingCommandsFn>(base + kRva_FlushRenderingCommands);
    g_pNearClippingPlane  = reinterpret_cast<float*>(base + kRva_GNearClippingPlane);

    g_pSS_MotionBlur             = reinterpret_cast<int32_t*>(base + kRva_SS_MotionBlur);
    g_pSS_MotionBlurPause        = reinterpret_cast<int32_t*>(base + kRva_SS_MotionBlurPause);
    g_pSS_DepthOfField           = reinterpret_cast<int32_t*>(base + kRva_SS_DepthOfField);
    g_pSS_AdvancedDepthOfField   = reinterpret_cast<int32_t*>(base + kRva_SS_AdvancedDepthOfField);
    g_pSS_bAllowMotionBlurScreen = reinterpret_cast<int32_t*>(base + kRva_SS_bAllowMotionBlurScreen);
    g_pSS_OneFrameThreadLag      = reinterpret_cast<int32_t*>(base + kRva_SS_OneFrameThreadLag);
    g_pSS_bAllowTemporalAA       = reinterpret_cast<int32_t*>(base + kRva_SS_bAllowTemporalAA);

    bool ok = true;
    ok &= CreateAndEnableHook("UGameViewportClient::Draw", base + kRva_GameViewportClient_Draw,
        reinterpret_cast<void*>(&Hook_UGameViewportClient_Draw), reinterpret_cast<void**>(&g_origDraw));
    ok &= CreateAndEnableHook("ULocalPlayer::CalcSceneView", base + kRva_LocalPlayer_CalcSceneView,
        reinterpret_cast<void*>(&Hook_LocalPlayer_CalcSceneView), reinterpret_cast<void**>(&g_origCalcSceneView));
    ok &= CreateAndEnableHook("FSceneView::FSceneView", base + kRva_FSceneView_Ctor,
        reinterpret_cast<void*>(&Hook_FSceneView_Ctor), reinterpret_cast<void**>(&g_origFSceneViewCtor));
    ok &= CreateAndEnableHook("BeginRenderingViewFamily", base + kRva_BeginRenderingViewFamily,
        reinterpret_cast<void*>(&Hook_BeginRenderingViewFamily), reinterpret_cast<void**>(&g_origBeginRVF));
    ok &= CreateAndEnableHook("RenderViewFamily_RenderThread", base + kRva_RenderViewFamily_RenderThread,
        reinterpret_cast<void*>(&Hook_RenderViewFamily_RenderThread), reinterpret_cast<void**>(&g_origRenderRT));

    ok &= CreateAndEnableHook("FWindowsViewport::UpdateRenderDevice", base + kRva_WinVp_UpdateRenderDevice,
        reinterpret_cast<void*>(&Hook_WinVp_UpdateRenderDevice), reinterpret_cast<void**>(&g_origUpdateRD));
    ok &= CreateAndEnableHook("FWindowsViewport::UpdateWindow", base + kRva_WinVp_UpdateWindow,
        reinterpret_cast<void*>(&Hook_WinVp_UpdateWindow), reinterpret_cast<void**>(&g_origUpdateWin));
    ok &= CreateAndEnableHook("FWindowsViewport::ShowCursor", base + kRva_WinVp_ShowCursor,
        reinterpret_cast<void*>(&Hook_WinVp_ShowCursor), reinterpret_cast<void**>(&g_origShowCursor));
    ok &= CreateAndEnableHook("FWindowsViewport::GetMousePos", base + kRva_WinVp_GetMousePos,
        reinterpret_cast<void*>(&Hook_WinVp_GetMousePos), reinterpret_cast<void**>(&g_origGetMousePos));
    ok &= CreateAndEnableHook("FWindowsViewport::GetMouseX", base + kRva_WinVp_GetMouseX,
        reinterpret_cast<void*>(&Hook_WinVp_GetMouseX), reinterpret_cast<void**>(&g_origGetMouseX));
    ok &= CreateAndEnableHook("FWindowsViewport::GetMouseY", base + kRva_WinVp_GetMouseY,
        reinterpret_cast<void*>(&Hook_WinVp_GetMouseY), reinterpret_cast<void**>(&g_origGetMouseY));
    ok &= CreateAndEnableHook("UCanvas::Update", base + kRva_UCanvas_Update,
        reinterpret_cast<void*>(&Hook_UCanvas_Update), reinterpret_cast<void**>(&g_origUCanvasUpdate));
    ok &= CreateAndEnableHook("UGameViewportClient::GetViewportSize", base + kRva_GVC_GetViewportSize,
        reinterpret_cast<void*>(&Hook_GVC_GetViewportSize), reinterpret_cast<void**>(&g_origGetViewportSize));

    if (!ok) {
        RemoveUE3Hooks();
        return false;
    }

    InstallPhase2HooksInternal(base);

    if (VerifyPrologue("FMaterialPixelShaderParameters::SetMeshA", base, kRva_MaterialSetMeshA, kSig_MaterialSetMesh, sizeof(kSig_MaterialSetMesh)) &&
        VerifyPrologue("FMaterialPixelShaderParameters::SetMeshB", base, kRva_MaterialSetMeshB, kSig_MaterialSetMesh, sizeof(kSig_MaterialSetMesh))) {
        CreateAndEnableHook("FMaterialPixelShaderParameters::SetMeshA", base + kRva_MaterialSetMeshA,
            reinterpret_cast<void*>(&Hook_MaterialSetMeshA), reinterpret_cast<void**>(&g_origMaterialSetMeshA));
        CreateAndEnableHook("FMaterialPixelShaderParameters::SetMeshB", base + kRva_MaterialSetMeshB,
            reinterpret_cast<void*>(&Hook_MaterialSetMeshB), reinterpret_cast<void**>(&g_origMaterialSetMeshB));
    } else {
        LOG_WARN("SetMesh prologue verification failed; NearDitherCulling override disabled");
    }

    if (VerifyPrologue("GetGameStateSetAndAcceptDecals", base, kRva_GetGameState, kSig_GetGameState, sizeof(kSig_GetGameState))) {
        CreateAndEnableHook("GetGameStateSetAndAcceptDecals", base + kRva_GetGameState,
            reinterpret_cast<void*>(&Hook_GetGameStateSetAndAcceptDecals), reinterpret_cast<void**>(&g_origGetGameState));
    } else {
        LOG_WARN("GetGameStateSetAndAcceptDecals prologue verification failed; PlayerOcclusion override disabled");
    }

    if (VerifyPrologue("UObject::ProcessInternal", base, kRva_ProcessInternal, kSig_ProcessInternal, sizeof(kSig_ProcessInternal)) &&
        VerifyPrologue("UObject::ProcessEvent", base, kRva_ProcessEvent, kSig_ProcessEvent, sizeof(kSig_ProcessEvent)) &&
        VerifyPrologue("UObject::FindFunction", base, kRva_FindFunction, kSig_FindFunction, sizeof(kSig_FindFunction)) &&
        VerifyPrologue("FName::FName", base, kRva_FNameCtor, kSig_FNameCtor, sizeof(kSig_FNameCtor))) {
        g_fnProcessEvent = reinterpret_cast<ProcessEventFn>(base + kRva_ProcessEvent);
        g_fnFindFunction = reinterpret_cast<FindFunctionFn>(base + kRva_FindFunction);
        g_fnFNameCtor = reinterpret_cast<FNameCtorFn>(base + kRva_FNameCtor);
        g_meleeHooksInstalled = CreateAndEnableHook("UObject::ProcessInternal", base + kRva_ProcessInternal,
            reinterpret_cast<void*>(&Hook_ProcessInternal), reinterpret_cast<void**>(&g_origProcessInternal));
    } else {
        LOG_WARN("ProcessInternal/ProcessEvent/FindFunction/FName prologue verification failed; physical VR melee disabled");
    }

    g_hooksInstalled = true;
    LOG_INFO("All %d UE3 hooks installed successfully", g_hookCount);
    return true;
}

void RemoveUE3Hooks() {
    for (int i = 0; i < g_hookCount; ++i) {
        if (g_hookTargets[i]) {
            MH_DisableHook(g_hookTargets[i]);
            MH_RemoveHook(g_hookTargets[i]);
            g_hookTargets[i] = nullptr;
        }
    }
    g_hookCount = 0;
    g_hooksInstalled = false;
    g_phase2HooksInstalled = false;
    g_meleeHooksInstalled = false;
    g_localPlayerController.store(nullptr, std::memory_order_relaxed);
    g_localPlayerPawn.store(nullptr, std::memory_order_relaxed);
    g_localPlayerMesh.store(nullptr, std::memory_order_relaxed);
    g_vrPhysicalMeleeActive.store(false, std::memory_order_relaxed);
    g_fnProcessEvent = nullptr;
    g_fnFindFunction = nullptr;
    g_fnFNameCtor = nullptr;
    g_prevGripWeaponHeld = false;
    ClearPreIKBackups();
    ClearMeleeReflectionCaches();
    ClearSkeletonBoneCache();
    GetVRNet().Reset();
    g_inMainDraw = false;
    g_eyeIndex = -1;
}

} // namespace HatVR
