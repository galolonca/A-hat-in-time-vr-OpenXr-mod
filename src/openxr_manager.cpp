#include "openxr_manager.h"
#include "config.h"
#include "logger.h"
#include "vr_camera.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace HatVR {

namespace {

OpenXRManager g_openxr;

constexpr const char* kExtBdController = "XR_BD_controller_interaction";
constexpr uint32_t kMaxTotalRtvs = 64;

const char* XrResultToStr(XrResult res) {
    switch (res) {
    case XR_SUCCESS: return "XR_SUCCESS";
    case XR_ERROR_RUNTIME_UNAVAILABLE: return "XR_ERROR_RUNTIME_UNAVAILABLE";
    case XR_ERROR_FORM_FACTOR_UNAVAILABLE: return "XR_ERROR_FORM_FACTOR_UNAVAILABLE";
    case XR_ERROR_EXTENSION_NOT_PRESENT: return "XR_ERROR_EXTENSION_NOT_PRESENT";
    case XR_ERROR_INSTANCE_LOST: return "XR_ERROR_INSTANCE_LOST";
    case XR_ERROR_SESSION_LOST: return "XR_ERROR_SESSION_LOST";
    case XR_ERROR_CALL_ORDER_INVALID: return "XR_ERROR_CALL_ORDER_INVALID";
    case XR_ERROR_PATH_UNSUPPORTED: return "XR_ERROR_PATH_UNSUPPORTED";
    default: return "XR_ERROR";
    }
}

bool CheckXr(XrResult res, const char* what) {
    if (XR_FAILED(res)) {
        LOG_ERR("OpenXR failed in %s: %s (%d)", what, XrResultToStr(res), static_cast<int>(res));
        return false;
    }
    return true;
}

XrPath MakePath(XrInstance instance, const char* s) {
    XrPath p = XR_NULL_PATH;
    xrStringToPath(instance, s, &p);
    return p;
}

} // namespace

OpenXRManager& GetOpenXR() {
    return g_openxr;
}

bool OpenXRManager::Init() {
    if (m_initialized) {
        return true;
    }

    uint32_t extCount = 0;
    if (!CheckXr(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr), "xrEnumerateInstanceExtensionProperties(count)")) {
        return false;
    }
    std::vector<XrExtensionProperties> exts(extCount, {XR_TYPE_EXTENSION_PROPERTIES});
    if (!CheckXr(xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, exts.data()), "xrEnumerateInstanceExtensionProperties")) {
        return false;
    }

    bool hasD3D12 = false;
    m_hasPicoExt = false;
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, XR_KHR_D3D12_ENABLE_EXTENSION_NAME) == 0) {
            hasD3D12 = true;
        } else if (std::strcmp(e.extensionName, kExtBdController) == 0) {
            m_hasPicoExt = true;
        }
    }
    if (!hasD3D12) {
        LOG_ERR("OpenXR runtime does not support %s", XR_KHR_D3D12_ENABLE_EXTENSION_NAME);
        return false;
    }

    std::vector<const char*> enabledExts;
    enabledExts.push_back(XR_KHR_D3D12_ENABLE_EXTENSION_NAME);
    if (m_hasPicoExt) {
        enabledExts.push_back(kExtBdController);
        LOG_INFO("Enabling optional extension: %s", kExtBdController);
    }

    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    strncpy_s(ici.applicationInfo.applicationName, "A Hat in Time VR", _TRUNCATE);
    ici.applicationInfo.applicationVersion = 1;
    strncpy_s(ici.applicationInfo.engineName, "UE3-HatInTimeVR", _TRUNCATE);
    ici.applicationInfo.engineVersion = 1;
    ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ici.enabledExtensionCount = static_cast<uint32_t>(enabledExts.size());
    ici.enabledExtensionNames = enabledExts.data();

    if (!CheckXr(xrCreateInstance(&ici, &m_instance), "xrCreateInstance")) {
        return false;
    }

    XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    if (XR_SUCCEEDED(xrGetInstanceProperties(m_instance, &ip))) {
        LOG_INFO("OpenXR runtime: %s (ver %u.%u.%u)",
            ip.runtimeName,
            XR_VERSION_MAJOR(ip.runtimeVersion),
            XR_VERSION_MINOR(ip.runtimeVersion),
            XR_VERSION_PATCH(ip.runtimeVersion));
    }

    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!CheckXr(xrGetSystem(m_instance, &sgi, &m_systemId), "xrGetSystem")) {
        Shutdown();
        return false;
    }

    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    if (XR_SUCCEEDED(xrGetSystemProperties(m_instance, m_systemId, &sp))) {
        LOG_INFO("OpenXR HMD system: %s (vendor 0x%x)", sp.systemName, sp.vendorId);
    }

    uint32_t viewCount = 0;
    m_viewConfigs[0] = {XR_TYPE_VIEW_CONFIGURATION_VIEW};
    m_viewConfigs[1] = {XR_TYPE_VIEW_CONFIGURATION_VIEW};
    if (!CheckXr(xrEnumerateViewConfigurationViews(
            m_instance, m_systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
            2, &viewCount, m_viewConfigs), "xrEnumerateViewConfigurationViews")) {
        Shutdown();
        return false;
    }
    if (viewCount != 2) {
        LOG_ERR("Expected 2 stereo views, got %u", viewCount);
        Shutdown();
        return false;
    }
    LOG_INFO("OpenXR recommended per-eye resolution: %ux%u (max %ux%u)",
        m_viewConfigs[0].recommendedImageRectWidth,
        m_viewConfigs[0].recommendedImageRectHeight,
        m_viewConfigs[0].maxImageRectWidth,
        m_viewConfigs[0].maxImageRectHeight);

    PFN_xrGetD3D12GraphicsRequirementsKHR pfnGetReqs = nullptr;
    if (!CheckXr(xrGetInstanceProcAddr(
            m_instance, "xrGetD3D12GraphicsRequirementsKHR",
            reinterpret_cast<PFN_xrVoidFunction*>(&pfnGetReqs)), "xrGetInstanceProcAddr(xrGetD3D12GraphicsRequirementsKHR)") || !pfnGetReqs) {
        Shutdown();
        return false;
    }

    XrGraphicsRequirementsD3D12KHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR};
    if (!CheckXr(pfnGetReqs(m_instance, m_systemId, &reqs), "xrGetD3D12GraphicsRequirementsKHR")) {
        Shutdown();
        return false;
    }

    if (!CreateD3D12DeviceForAdapter(reqs.adapterLuid, reqs.minFeatureLevel)) {
        Shutdown();
        return false;
    }

    XrGraphicsBindingD3D12KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
    binding.device = m_d3d12Device.Get();
    binding.queue = m_d3d12Queue.Get();

    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &binding;
    sci.systemId = m_systemId;
    if (!CheckXr(xrCreateSession(m_instance, &sci, &m_session), "xrCreateSession")) {
        Shutdown();
        return false;
    }

    const bool wantStage = (_wcsicmp(GetConfig().ReferenceSpace.c_str(), L"STAGE") == 0);
    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsci.poseInReferenceSpace = {{0, 0, 0, 1}, {0, 0, 0}};
    rsci.referenceSpaceType = wantStage ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (XR_FAILED(xrCreateReferenceSpace(m_session, &rsci, &m_appSpace))) {
        LOG_WARN("Requested reference space unavailable, falling back to LOCAL");
        rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        if (!CheckXr(xrCreateReferenceSpace(m_session, &rsci, &m_appSpace), "xrCreateReferenceSpace(LOCAL)")) {
            Shutdown();
            return false;
        }
    }

    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!CheckXr(xrCreateReferenceSpace(m_session, &rsci, &m_viewSpace), "xrCreateReferenceSpace(VIEW)")) {
        Shutdown();
        return false;
    }

    if (!CreateActionsAndBindings()) {
        LOG_WARN("OpenXR controller actions setup failed; continuing with head tracking only");
    }

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
    rtvHeapDesc.NumDescriptors = kMaxTotalRtvs;
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(m_d3d12Device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&m_rtvHeap)))) {
        LOG_ERR("Failed to create OpenXR RTV descriptor heap");
        Shutdown();
        return false;
    }
    m_rtvDescSize = m_d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    if (!CreateSwapchains()) {
        Shutdown();
        return false;
    }

    m_frame.Views[0] = {XR_TYPE_VIEW};
    m_frame.Views[1] = {XR_TYPE_VIEW};
    m_initialized = true;
    LOG_INFO("OpenXR initialized successfully (format=%d, isSrgb=%d, actionsReady=%d)",
        static_cast<int>(m_chosenFormat), m_chosenIsSrgb, m_actionsReady);
    return true;
}

void OpenXRManager::TrySuggestBindings(const char* profilePath, const std::vector<XrActionSuggestedBinding>& bindings) {
    if (bindings.empty()) {
        return;
    }
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = MakePath(m_instance, profilePath);
    sb.suggestedBindings = bindings.data();
    sb.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
    XrResult res = xrSuggestInteractionProfileBindings(m_instance, &sb);
    if (XR_SUCCEEDED(res)) {
        LOG_INFO("Suggested OpenXR bindings for %s (%zu bindings)", profilePath, bindings.size());
    } else {
        LOG_INFO("Skipping OpenXR bindings for %s: %s (%d)", profilePath, XrResultToStr(res), static_cast<int>(res));
    }
}

bool OpenXRManager::CreateActionsAndBindings() {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    strncpy_s(asci.actionSetName, "hatintime_vr", _TRUNCATE);
    strncpy_s(asci.localizedActionSetName, "A Hat in Time VR", _TRUNCATE);
    asci.priority = 0;
    if (!CheckXr(xrCreateActionSet(m_instance, &asci, &m_actionSet), "xrCreateActionSet")) {
        return false;
    }

    m_handPaths[0] = MakePath(m_instance, "/user/hand/left");
    m_handPaths[1] = MakePath(m_instance, "/user/hand/right");

    auto createAction = [&](const char* name, const char* locName, XrActionType type,
                            uint32_t numSub, const XrPath* subPaths, XrAction& outAct) -> bool {
        XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
        strncpy_s(aci.actionName, name, _TRUNCATE);
        strncpy_s(aci.localizedActionName, locName, _TRUNCATE);
        aci.actionType = type;
        aci.countSubactionPaths = numSub;
        aci.subactionPaths = subPaths;
        return CheckXr(xrCreateAction(m_actionSet, &aci, &outAct), name);
    };

    bool ok = true;
    ok &= createAction("aim_pose", "Aim Pose", XR_ACTION_TYPE_POSE_INPUT, 2, m_handPaths, m_actAimPose);
    ok &= createAction("grip_pose", "Grip Pose", XR_ACTION_TYPE_POSE_INPUT, 2, m_handPaths, m_actGripPose);
    ok &= createAction("thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, 2, m_handPaths, m_actThumbstick);
    ok &= createAction("thumbstick_click", "Thumbstick Click", XR_ACTION_TYPE_BOOLEAN_INPUT, 2, m_handPaths, m_actThumbstickClick);
    ok &= createAction("trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT, 2, m_handPaths, m_actTrigger);
    ok &= createAction("squeeze", "Squeeze", XR_ACTION_TYPE_FLOAT_INPUT, 2, m_handPaths, m_actSqueeze);
    ok &= createAction("btn_a", "Button A", XR_ACTION_TYPE_BOOLEAN_INPUT, 1, &m_handPaths[1], m_actA);
    ok &= createAction("btn_b", "Button B", XR_ACTION_TYPE_BOOLEAN_INPUT, 1, &m_handPaths[1], m_actB);
    ok &= createAction("btn_x", "Button X", XR_ACTION_TYPE_BOOLEAN_INPUT, 1, &m_handPaths[0], m_actX);
    ok &= createAction("btn_y", "Button Y", XR_ACTION_TYPE_BOOLEAN_INPUT, 1, &m_handPaths[0], m_actY);
    ok &= createAction("btn_menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT, 1, &m_handPaths[0], m_actMenu);
    ok &= createAction("haptic", "Haptics", XR_ACTION_TYPE_VIBRATION_OUTPUT, 2, m_handPaths, m_actHaptic);
    if (!ok) {
        return false;
    }

    auto b = [&](XrAction act, const char* path) -> XrActionSuggestedBinding {
        return {act, MakePath(m_instance, path)};
    };

    // 1. Oculus Touch (VDXR Pico 4, Quest 1/2/3/Pro, Rift S)
    std::vector<XrActionSuggestedBinding> touchBindings = {
        b(m_actAimPose, "/user/hand/left/input/aim/pose"),
        b(m_actAimPose, "/user/hand/right/input/aim/pose"),
        b(m_actGripPose, "/user/hand/left/input/grip/pose"),
        b(m_actGripPose, "/user/hand/right/input/grip/pose"),
        b(m_actThumbstick, "/user/hand/left/input/thumbstick"),
        b(m_actThumbstick, "/user/hand/right/input/thumbstick"),
        b(m_actThumbstickClick, "/user/hand/left/input/thumbstick/click"),
        b(m_actThumbstickClick, "/user/hand/right/input/thumbstick/click"),
        b(m_actTrigger, "/user/hand/left/input/trigger/value"),
        b(m_actTrigger, "/user/hand/right/input/trigger/value"),
        b(m_actSqueeze, "/user/hand/left/input/squeeze/value"),
        b(m_actSqueeze, "/user/hand/right/input/squeeze/value"),
        b(m_actA, "/user/hand/right/input/a/click"),
        b(m_actB, "/user/hand/right/input/b/click"),
        b(m_actX, "/user/hand/left/input/x/click"),
        b(m_actY, "/user/hand/left/input/y/click"),
        b(m_actMenu, "/user/hand/left/input/menu/click"),
        b(m_actHaptic, "/user/hand/left/output/haptic"),
        b(m_actHaptic, "/user/hand/right/output/haptic"),
    };
    TrySuggestBindings("/interaction_profiles/oculus/touch_controller", touchBindings);

    // 2. Native Pico 4 (when XR_BD_controller_interaction is enabled)
    if (m_hasPicoExt) {
        TrySuggestBindings("/interaction_profiles/bytedance/pico4_controller", touchBindings);
    }

    // 3. Valve Index Knuckles
    TrySuggestBindings("/interaction_profiles/valve/index_controller", {
        b(m_actAimPose, "/user/hand/left/input/aim/pose"),
        b(m_actAimPose, "/user/hand/right/input/aim/pose"),
        b(m_actGripPose, "/user/hand/left/input/grip/pose"),
        b(m_actGripPose, "/user/hand/right/input/grip/pose"),
        b(m_actThumbstick, "/user/hand/left/input/thumbstick"),
        b(m_actThumbstick, "/user/hand/right/input/thumbstick"),
        b(m_actThumbstickClick, "/user/hand/left/input/thumbstick/click"),
        b(m_actThumbstickClick, "/user/hand/right/input/thumbstick/click"),
        b(m_actTrigger, "/user/hand/left/input/trigger/value"),
        b(m_actTrigger, "/user/hand/right/input/trigger/value"),
        b(m_actSqueeze, "/user/hand/left/input/squeeze/value"),
        b(m_actSqueeze, "/user/hand/right/input/squeeze/value"),
        b(m_actA, "/user/hand/right/input/a/click"),
        b(m_actB, "/user/hand/right/input/b/click"),
        b(m_actX, "/user/hand/left/input/a/click"),
        b(m_actY, "/user/hand/left/input/b/click"),
        b(m_actHaptic, "/user/hand/left/output/haptic"),
        b(m_actHaptic, "/user/hand/right/output/haptic"),
    });

    // 4. Windows Mixed Reality (Reverb G2, etc.)
    TrySuggestBindings("/interaction_profiles/microsoft/motion_controller", {
        b(m_actAimPose, "/user/hand/left/input/aim/pose"),
        b(m_actAimPose, "/user/hand/right/input/aim/pose"),
        b(m_actGripPose, "/user/hand/left/input/grip/pose"),
        b(m_actGripPose, "/user/hand/right/input/grip/pose"),
        b(m_actThumbstick, "/user/hand/left/input/thumbstick"),
        b(m_actThumbstick, "/user/hand/right/input/thumbstick"),
        b(m_actThumbstickClick, "/user/hand/left/input/thumbstick/click"),
        b(m_actThumbstickClick, "/user/hand/right/input/thumbstick/click"),
        b(m_actTrigger, "/user/hand/left/input/trigger/value"),
        b(m_actTrigger, "/user/hand/right/input/trigger/value"),
        b(m_actSqueeze, "/user/hand/left/input/squeeze/click"),
        b(m_actSqueeze, "/user/hand/right/input/squeeze/click"),
        b(m_actMenu, "/user/hand/left/input/menu/click"),
        b(m_actHaptic, "/user/hand/left/output/haptic"),
        b(m_actHaptic, "/user/hand/right/output/haptic"),
    });

    // 5. HTC Vive Wand
    TrySuggestBindings("/interaction_profiles/htc/vive_controller", {
        b(m_actAimPose, "/user/hand/left/input/aim/pose"),
        b(m_actAimPose, "/user/hand/right/input/aim/pose"),
        b(m_actGripPose, "/user/hand/left/input/grip/pose"),
        b(m_actGripPose, "/user/hand/right/input/grip/pose"),
        b(m_actThumbstick, "/user/hand/left/input/trackpad"),
        b(m_actThumbstick, "/user/hand/right/input/trackpad"),
        b(m_actThumbstickClick, "/user/hand/left/input/trackpad/click"),
        b(m_actThumbstickClick, "/user/hand/right/input/trackpad/click"),
        b(m_actTrigger, "/user/hand/left/input/trigger/value"),
        b(m_actTrigger, "/user/hand/right/input/trigger/value"),
        b(m_actSqueeze, "/user/hand/left/input/squeeze/click"),
        b(m_actSqueeze, "/user/hand/right/input/squeeze/click"),
        b(m_actMenu, "/user/hand/left/input/menu/click"),
        b(m_actHaptic, "/user/hand/left/output/haptic"),
        b(m_actHaptic, "/user/hand/right/output/haptic"),
    });

    // 6. KHR Simple Controller (universal fallback)
    TrySuggestBindings("/interaction_profiles/khr/simple_controller", {
        b(m_actAimPose, "/user/hand/left/input/aim/pose"),
        b(m_actAimPose, "/user/hand/right/input/aim/pose"),
        b(m_actGripPose, "/user/hand/left/input/grip/pose"),
        b(m_actGripPose, "/user/hand/right/input/grip/pose"),
        b(m_actTrigger, "/user/hand/left/input/select/click"),
        b(m_actTrigger, "/user/hand/right/input/select/click"),
        b(m_actMenu, "/user/hand/left/input/menu/click"),
        b(m_actHaptic, "/user/hand/left/output/haptic"),
        b(m_actHaptic, "/user/hand/right/output/haptic"),
    });

    for (int h = 0; h < 2; ++h) {
        XrActionSpaceCreateInfo spci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        spci.poseInActionSpace = {{0, 0, 0, 1}, {0, 0, 0}};
        spci.subactionPath = m_handPaths[h];
        spci.action = m_actAimPose;
        if (!CheckXr(xrCreateActionSpace(m_session, &spci, &m_aimSpaces[h]), "xrCreateActionSpace(aim)")) {
            return false;
        }
        spci.action = m_actGripPose;
        if (!CheckXr(xrCreateActionSpace(m_session, &spci, &m_gripSpaces[h]), "xrCreateActionSpace(grip)")) {
            return false;
        }
    }

    XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attachInfo.countActionSets = 1;
    attachInfo.actionSets = &m_actionSet;
    if (!CheckXr(xrAttachSessionActionSets(m_session, &attachInfo), "xrAttachSessionActionSets")) {
        return false;
    }

    m_actionsReady = true;
    return true;
}

void OpenXRManager::SyncActions() {
    m_controllers.Active = false;
    if (!m_actionsReady || !m_sessionRunning || m_frame.DisplayTime == 0) {
        return;
    }

    XrActiveActionSet aas{};
    aas.actionSet = m_actionSet;
    aas.subactionPath = XR_NULL_PATH;

    XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &aas;
    XrResult syncRes = xrSyncActions(m_session, &syncInfo);
    if (XR_FAILED(syncRes) || syncRes == XR_SESSION_NOT_FOCUSED) {
        return;
    }

    auto getBool = [&](XrAction act, XrPath subPath) -> bool {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        gi.subactionPath = subPath;
        XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_SUCCEEDED(xrGetActionStateBoolean(m_session, &gi, &st)) && st.isActive) {
            return st.currentState == XR_TRUE;
        }
        return false;
    };

    auto getFloat = [&](XrAction act, XrPath subPath) -> float {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        gi.subactionPath = subPath;
        XrActionStateFloat st{XR_TYPE_ACTION_STATE_FLOAT};
        if (XR_SUCCEEDED(xrGetActionStateFloat(m_session, &gi, &st)) && st.isActive) {
            return st.currentState;
        }
        return 0.0f;
    };

    auto getVec2 = [&](XrAction act, XrPath subPath, float& outX, float& outY) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        gi.subactionPath = subPath;
        XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (XR_SUCCEEDED(xrGetActionStateVector2f(m_session, &gi, &st)) && st.isActive) {
            outX = st.currentState.x;
            outY = st.currentState.y;
        } else {
            outX = 0.0f;
            outY = 0.0f;
        }
    };

    bool anyPoseValid = false;
    for (int h = 0; h < 2; ++h) {
        auto& hs = m_controllers.Hand[h];
        getVec2(m_actThumbstick, m_handPaths[h], hs.StickX, hs.StickY);
        hs.StickClick = getBool(m_actThumbstickClick, m_handPaths[h]);
        hs.Trigger = getFloat(m_actTrigger, m_handPaths[h]);
        hs.Squeeze = getFloat(m_actSqueeze, m_handPaths[h]);

        hs.AimValid = false;
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        if (m_aimSpaces[h] != XR_NULL_HANDLE &&
            XR_SUCCEEDED(xrLocateSpace(m_aimSpaces[h], m_appSpace, m_frame.DisplayTime, &loc)) &&
            (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
            (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            hs.AimValid = true;
            hs.AimPose = loc.pose;
            anyPoseValid = true;
        }

        hs.GripValid = false;
        XrSpaceVelocity gvel{XR_TYPE_SPACE_VELOCITY};
        XrSpaceLocation gloc{XR_TYPE_SPACE_LOCATION};
        gloc.next = &gvel;
        if (m_gripSpaces[h] != XR_NULL_HANDLE &&
            XR_SUCCEEDED(xrLocateSpace(m_gripSpaces[h], m_appSpace, m_frame.DisplayTime, &gloc)) &&
            (gloc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
            (gloc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            hs.GripValid = true;
            hs.GripPose = gloc.pose;

            if (gvel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) {
                hs.LinearVelocity = gvel.linearVelocity;
                hs.LinearVelValid = true;
            } else if (m_hasPrevGrip[h]) {
                const double dtSec = static_cast<double>(m_frame.DisplayTime - m_prevGripTime[h]) * 1e-9;
                if (dtSec >= 0.001 && dtSec <= 0.15) {
                    const float invDt = static_cast<float>(1.0 / dtSec);
                    const XrVector3f rawVel{
                        (gloc.pose.position.x - m_prevGripPos[h].x) * invDt,
                        (gloc.pose.position.y - m_prevGripPos[h].y) * invDt,
                        (gloc.pose.position.z - m_prevGripPos[h].z) * invDt
                    };
                    if (hs.LinearVelValid) {
                        hs.LinearVelocity.x = 0.5f * hs.LinearVelocity.x + 0.5f * rawVel.x;
                        hs.LinearVelocity.y = 0.5f * hs.LinearVelocity.y + 0.5f * rawVel.y;
                        hs.LinearVelocity.z = 0.5f * hs.LinearVelocity.z + 0.5f * rawVel.z;
                    } else {
                        hs.LinearVelocity = rawVel;
                    }
                    hs.LinearVelValid = true;
                } else {
                    hs.LinearVelocity = {0.0f, 0.0f, 0.0f};
                    hs.LinearVelValid = false;
                }
            } else {
                hs.LinearVelocity = {0.0f, 0.0f, 0.0f};
                hs.LinearVelValid = false;
            }

            m_prevGripPos[h] = gloc.pose.position;
            m_prevGripTime[h] = m_frame.DisplayTime;
            m_hasPrevGrip[h] = true;
        } else {
            hs.LinearVelocity = {0.0f, 0.0f, 0.0f};
            hs.LinearVelValid = false;
            m_hasPrevGrip[h] = false;
        }
    }

    m_controllers.A = getBool(m_actA, m_handPaths[1]);
    m_controllers.B = getBool(m_actB, m_handPaths[1]);
    m_controllers.X = getBool(m_actX, m_handPaths[0]);
    m_controllers.Y = getBool(m_actY, m_handPaths[0]);
    m_controllers.Menu = getBool(m_actMenu, m_handPaths[0]);
    m_controllers.Active = anyPoseValid || (m_sessionState == XR_SESSION_STATE_FOCUSED);
}

void OpenXRManager::ApplyHaptics(int hand, float amplitude, int64_t durationNs) {
    if (!m_actionsReady || !m_sessionRunning || hand < 0 || hand > 1 || m_actHaptic == XR_NULL_HANDLE) {
        return;
    }
    XrHapticVibration vib{XR_TYPE_HAPTIC_VIBRATION};
    vib.amplitude = std::clamp(amplitude, 0.0f, 1.0f);
    vib.duration = durationNs;
    vib.frequency = XR_FREQUENCY_UNSPECIFIED;

    XrHapticActionInfo hai{XR_TYPE_HAPTIC_ACTION_INFO};
    hai.action = m_actHaptic;
    hai.subactionPath = m_handPaths[hand];
    xrApplyHapticFeedback(m_session, &hai, reinterpret_cast<const XrHapticBaseHeader*>(&vib));
}

bool OpenXRManager::CreateD3D12DeviceForAdapter(const LUID& adapterLuid, D3D_FEATURE_LEVEL minLevel) {
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        LOG_ERR("CreateDXGIFactory1 failed");
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapterByLuid(adapterLuid, IID_PPV_ARGS(&adapter)))) {
        LOG_ERR("EnumAdapterByLuid failed");
        return false;
    }

    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter->GetDesc1(&desc))) {
        LOG_INFO("OpenXR requested GPU adapter: %ls (VRAM %llu MB)",
            desc.Description,
            static_cast<unsigned long long>(desc.DedicatedVideoMemory / (1024 * 1024)));
    }

    D3D_FEATURE_LEVEL fl = (minLevel > D3D_FEATURE_LEVEL_11_0) ? minLevel : D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D12CreateDevice(adapter.Get(), fl, IID_PPV_ARGS(&m_d3d12Device));
    if (FAILED(hr)) {
        LOG_ERR("D3D12CreateDevice failed: 0x%08lX", hr);
        return false;
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    hr = m_d3d12Device->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_d3d12Queue));
    if (FAILED(hr)) {
        LOG_ERR("CreateCommandQueue failed: 0x%08lX", hr);
        return false;
    }
    return true;
}

DXGI_FORMAT OpenXRManager::PickSwapchainFormat(const std::vector<int64_t>& runtimeFormats, bool& outIsSrgb) {
    struct Candidate { DXGI_FORMAT Fmt; bool Srgb; };
    const Candidate prefs[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, true},
        {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, true},
        {DXGI_FORMAT_R8G8B8A8_UNORM,      false},
        {DXGI_FORMAT_B8G8R8A8_UNORM,      false},
    };
    for (const auto& c : prefs) {
        for (int64_t rf : runtimeFormats) {
            if (static_cast<DXGI_FORMAT>(rf) == c.Fmt) {
                outIsSrgb = c.Srgb;
                return c.Fmt;
            }
        }
    }
    outIsSrgb = false;
    return runtimeFormats.empty() ? DXGI_FORMAT_R8G8B8A8_UNORM : static_cast<DXGI_FORMAT>(runtimeFormats[0]);
}

bool OpenXRManager::CreateSingleSwapchain(
    uint32_t width,
    uint32_t height,
    DXGI_FORMAT format,
    SwapchainState& sc,
    int rtvBaseIndex) {
    DestroySwapchain(sc);

    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    sci.format = static_cast<int64_t>(format);
    sci.sampleCount = 1;
    sci.width = width;
    sci.height = height;
    sci.faceCount = 1;
    sci.arraySize = 1;
    sci.mipCount = 1;

    if (!CheckXr(xrCreateSwapchain(m_session, &sci, &sc.Handle), "xrCreateSwapchain")) {
        return false;
    }

    uint32_t imgCount = 0;
    if (!CheckXr(xrEnumerateSwapchainImages(sc.Handle, 0, &imgCount, nullptr), "xrEnumerateSwapchainImages(count)")) {
        DestroySwapchain(sc);
        return false;
    }
    if (rtvBaseIndex + imgCount > kMaxTotalRtvs) {
        LOG_ERR("Exceeded max RTV descriptor count (%u)", kMaxTotalRtvs);
        DestroySwapchain(sc);
        return false;
    }

    sc.Images.assign(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR});
    if (!CheckXr(xrEnumerateSwapchainImages(
            sc.Handle, imgCount, &imgCount,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.Images.data())), "xrEnumerateSwapchainImages")) {
        DestroySwapchain(sc);
        return false;
    }

    sc.Format = format;
    sc.Width = width;
    sc.Height = height;
    sc.IsSrgb = (format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    sc.RtvHandles.resize(imgCount);

    D3D12_CPU_DESCRIPTOR_HANDLE base = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t i = 0; i < imgCount; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h{base.ptr + static_cast<SIZE_T>(rtvBaseIndex + i) * m_rtvDescSize};
        D3D12_RENDER_TARGET_VIEW_DESC rtv{};
        rtv.Format = format;
        rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        m_d3d12Device->CreateRenderTargetView(sc.Images[i].texture, &rtv, h);
        sc.RtvHandles[i] = h;
    }

    return true;
}

bool OpenXRManager::CreateSwapchains() {
    uint32_t fmtCount = 0;
    if (!CheckXr(xrEnumerateSwapchainFormats(m_session, 0, &fmtCount, nullptr), "xrEnumerateSwapchainFormats(count)")) {
        return false;
    }
    std::vector<int64_t> formats(fmtCount);
    if (!CheckXr(xrEnumerateSwapchainFormats(m_session, fmtCount, &fmtCount, formats.data()), "xrEnumerateSwapchainFormats")) {
        return false;
    }

    m_chosenFormat = PickSwapchainFormat(formats, m_chosenIsSrgb);
    const float scale = GetConfig().RenderScale;

    for (int eye = 0; eye < 2; ++eye) {
        uint32_t w = static_cast<uint32_t>(std::round(m_viewConfigs[eye].recommendedImageRectWidth * scale));
        uint32_t h = static_cast<uint32_t>(std::round(m_viewConfigs[eye].recommendedImageRectHeight * scale));
        w = std::clamp(w, 256u, m_viewConfigs[eye].maxImageRectWidth);
        h = std::clamp(h, 256u, m_viewConfigs[eye].maxImageRectHeight);
        if (!CreateSingleSwapchain(w, h, m_chosenFormat, m_eyeSwapchains[eye], eye * 16)) {
            return false;
        }
        LOG_INFO("Created Eye %d swapchain: %ux%u (%zu images)", eye, w, h, m_eyeSwapchains[eye].Images.size());
    }

    uint32_t hudW = 0, hudH = 0;
    ComputeHudCanvasSize(m_eyeSwapchains[0].Width, m_eyeSwapchains[0].Height, GetConfig().HudAspect, hudW, hudH);
    if (!CreateSingleSwapchain(hudW, hudH, m_chosenFormat, m_hudSwapchain, 32)) {
        return false;
    }
    LOG_INFO("Created HUD swapchain: %ux%u (%zu images)", hudW, hudH, m_hudSwapchain.Images.size());
    return true;
}

bool OpenXRManager::EnsureHudSwapchainSize(uint32_t width, uint32_t height) {
    if (!m_initialized || width == 0 || height == 0) {
        return false;
    }
    uint32_t cw = std::clamp(width, 256u, 4096u);
    uint32_t ch = std::clamp(height, 256u, 4096u);
    if (m_hudSwapchain.Handle != XR_NULL_HANDLE && m_hudSwapchain.Width == cw && m_hudSwapchain.Height == ch) {
        return true;
    }
    LOG_INFO("Recreating HUD swapchain: %ux%u", cw, ch);
    return CreateSingleSwapchain(cw, ch, m_chosenFormat, m_hudSwapchain, 32);
}

void OpenXRManager::DestroySwapchain(SwapchainState& sc) {
    if (sc.Handle != XR_NULL_HANDLE) {
        xrDestroySwapchain(sc.Handle);
        sc.Handle = XR_NULL_HANDLE;
    }
    sc.Images.clear();
    sc.RtvHandles.clear();
    sc.Width = 0;
    sc.Height = 0;
}

void OpenXRManager::Shutdown() {
    if (m_frame.InFrame) {
        EndFrame(false, false);
    }
    DestroySwapchain(m_hudSwapchain);
    DestroySwapchain(m_eyeSwapchains[1]);
    DestroySwapchain(m_eyeSwapchains[0]);

    if (m_aimSpaces[0] != XR_NULL_HANDLE) { xrDestroySpace(m_aimSpaces[0]); m_aimSpaces[0] = XR_NULL_HANDLE; }
    if (m_aimSpaces[1] != XR_NULL_HANDLE) { xrDestroySpace(m_aimSpaces[1]); m_aimSpaces[1] = XR_NULL_HANDLE; }
    if (m_gripSpaces[0] != XR_NULL_HANDLE) { xrDestroySpace(m_gripSpaces[0]); m_gripSpaces[0] = XR_NULL_HANDLE; }
    if (m_gripSpaces[1] != XR_NULL_HANDLE) { xrDestroySpace(m_gripSpaces[1]); m_gripSpaces[1] = XR_NULL_HANDLE; }
    if (m_actionSet != XR_NULL_HANDLE) { xrDestroyActionSet(m_actionSet); m_actionSet = XR_NULL_HANDLE; }
    if (m_viewSpace != XR_NULL_HANDLE) { xrDestroySpace(m_viewSpace); m_viewSpace = XR_NULL_HANDLE; }
    if (m_appSpace != XR_NULL_HANDLE) { xrDestroySpace(m_appSpace); m_appSpace = XR_NULL_HANDLE; }
    if (m_session != XR_NULL_HANDLE) { xrDestroySession(m_session); m_session = XR_NULL_HANDLE; }
    if (m_instance != XR_NULL_HANDLE) { xrDestroyInstance(m_instance); m_instance = XR_NULL_HANDLE; }

    m_rtvHeap.Reset();
    m_d3d12Queue.Reset();
    m_d3d12Device.Reset();

    m_initialized = false;
    m_sessionRunning = false;
    m_actionsReady = false;
    m_sessionState = XR_SESSION_STATE_UNKNOWN;
    m_visibleValidFrames = 0;
}

void OpenXRManager::PollEvents() {
    if (!m_initialized) {
        return;
    }
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(m_instance, &ev) == XR_SUCCESS) {
        switch (ev.type) {
        case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
            const auto* sc = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
            m_sessionState = sc->state;
            LOG_INFO("OpenXR session state -> %d", static_cast<int>(m_sessionState));
            if (m_sessionState == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo sbi{XR_TYPE_SESSION_BEGIN_INFO};
                sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (CheckXr(xrBeginSession(m_session, &sbi), "xrBeginSession")) {
                    m_sessionRunning = true;
                }
            } else if (m_sessionState == XR_SESSION_STATE_STOPPING) {
                m_sessionRunning = false;
                m_visibleValidFrames = 0;
                xrEndSession(m_session);
            } else if (m_sessionState == XR_SESSION_STATE_EXITING || m_sessionState == XR_SESSION_STATE_LOSS_PENDING) {
                m_sessionRunning = false;
                m_visibleValidFrames = 0;
                m_exitRequested = true;
            }
            break;
        }
        case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
            m_sessionRunning = false;
            m_exitRequested = true;
            LOG_WARN("OpenXR instance loss pending");
            break;
        default:
            break;
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

bool OpenXRManager::BeginFrame() {
    if (!m_initialized) {
        return false;
    }
    PollEvents();
    if (!m_sessionRunning) {
        m_frame.InFrame = false;
        m_frame.ShouldRender = false;
        m_frame.ViewsValid = false;
        m_controllers.Active = false;
        return false;
    }
    if (m_frame.InFrame) {
        EndFrame(false, false);
    }

    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (!CheckXr(xrWaitFrame(m_session, &wi, &fs), "xrWaitFrame")) {
        return false;
    }

    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (!CheckXr(xrBeginFrame(m_session, &bi), "xrBeginFrame")) {
        return false;
    }

    m_frame.InFrame = true;
    m_frame.ShouldRender = (fs.shouldRender == XR_TRUE);
    m_frame.DisplayTime = fs.predictedDisplayTime;
    m_frame.ViewsValid = false;

    if (m_frame.ShouldRender) {
        XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
        vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        vli.displayTime = m_frame.DisplayTime;
        vli.space = m_appSpace;

        XrViewState vs{XR_TYPE_VIEW_STATE};
        uint32_t outCount = 0;
        m_frame.Views[0].type = XR_TYPE_VIEW;
        m_frame.Views[1].type = XR_TYPE_VIEW;
        if (XR_SUCCEEDED(xrLocateViews(m_session, &vli, &vs, 2, &outCount, m_frame.Views)) &&
            outCount == 2 &&
            (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) &&
            (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
            m_frame.ViewsValid = true;
            m_frame.HeadPose.orientation = m_frame.Views[0].pose.orientation;
            m_frame.HeadPose.position = {
                0.5f * (m_frame.Views[0].pose.position.x + m_frame.Views[1].pose.position.x),
                0.5f * (m_frame.Views[0].pose.position.y + m_frame.Views[1].pose.position.y),
                0.5f * (m_frame.Views[0].pose.position.z + m_frame.Views[1].pose.position.z)
            };

            if (m_sessionState == XR_SESSION_STATE_VISIBLE || m_sessionState == XR_SESSION_STATE_FOCUSED) {
                ++m_visibleValidFrames;
            }
            const bool settled = (m_sessionState == XR_SESSION_STATE_FOCUSED) || (m_visibleValidFrames >= 5);
            GetCamera().UpdateRecenterIfRequested(m_frame.HeadPose, settled);

            const auto& cfg = GetConfig();
            const float aspect = (m_hudSwapchain.Width > 0)
                ? static_cast<float>(m_hudSwapchain.Height) / static_cast<float>(m_hudSwapchain.Width)
                : (9.0f / 16.0f);
            m_currentHudQuad = ComputeHudQuadTransform(
                m_frame.HeadPose,
                GetCamera().GetHudAnchor(),
                cfg.HudDistance,
                cfg.HudWidth,
                aspect,
                cfg.HudHeadLocked,
                cfg.HudAlignPitchOnRecenter);
        }
    }

    SyncActions();
    return true;
}

bool OpenXRManager::AcquireEyeImage(int eye, uint32_t& outImageIndex, ID3D12Resource** outTex, D3D12_CPU_DESCRIPTOR_HANDLE& outRtv) {
    if (eye < 0 || eye > 1 || m_eyeSwapchains[eye].Handle == XR_NULL_HANDLE) {
        return false;
    }
    auto& sc = m_eyeSwapchains[eye];
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (!CheckXr(xrAcquireSwapchainImage(sc.Handle, &ai, &outImageIndex), "xrAcquireSwapchainImage(eye)")) {
        return false;
    }
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    if (!CheckXr(xrWaitSwapchainImage(sc.Handle, &wi), "xrWaitSwapchainImage(eye)")) {
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(sc.Handle, &ri);
        return false;
    }
    *outTex = sc.Images[outImageIndex].texture;
    outRtv = sc.RtvHandles[outImageIndex];
    return true;
}

void OpenXRManager::ReleaseEyeImage(int eye) {
    if (eye < 0 || eye > 1 || m_eyeSwapchains[eye].Handle == XR_NULL_HANDLE) {
        return;
    }
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    xrReleaseSwapchainImage(m_eyeSwapchains[eye].Handle, &ri);
}

bool OpenXRManager::AcquireHudImage(uint32_t& outImageIndex, ID3D12Resource** outTex, D3D12_CPU_DESCRIPTOR_HANDLE& outRtv) {
    if (m_hudSwapchain.Handle == XR_NULL_HANDLE) {
        return false;
    }
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (!CheckXr(xrAcquireSwapchainImage(m_hudSwapchain.Handle, &ai, &outImageIndex), "xrAcquireSwapchainImage(hud)")) {
        return false;
    }
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    if (!CheckXr(xrWaitSwapchainImage(m_hudSwapchain.Handle, &wi), "xrWaitSwapchainImage(hud)")) {
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(m_hudSwapchain.Handle, &ri);
        return false;
    }
    *outTex = m_hudSwapchain.Images[outImageIndex].texture;
    outRtv = m_hudSwapchain.RtvHandles[outImageIndex];
    return true;
}

void OpenXRManager::ReleaseHudImage() {
    if (m_hudSwapchain.Handle == XR_NULL_HANDLE) {
        return;
    }
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    xrReleaseSwapchainImage(m_hudSwapchain.Handle, &ri);
}

bool OpenXRManager::EndFrame(bool submittedEyes, bool submittedHud) {
    if (!m_initialized || !m_frame.InFrame) {
        return false;
    }

    const auto& cfg = GetConfig();
    const XrCompositionLayerBaseHeader* layers[2]{};
    uint32_t layerCount = 0;

    XrCompositionLayerProjectionView projViews[2]{};
    XrCompositionLayerProjection projLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    if (submittedEyes && m_frame.ShouldRender && m_frame.ViewsValid) {
        for (int eye = 0; eye < 2; ++eye) {
            projViews[eye] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            projViews[eye].pose = m_frame.Views[eye].pose;
            projViews[eye].fov = m_frame.Views[eye].fov;
            projViews[eye].subImage.swapchain = m_eyeSwapchains[eye].Handle;
            projViews[eye].subImage.imageRect.offset = {0, 0};
            projViews[eye].subImage.imageRect.extent = {
                static_cast<int32_t>(m_eyeSwapchains[eye].Width),
                static_cast<int32_t>(m_eyeSwapchains[eye].Height)
            };
        }
        projLayer.space = m_appSpace;
        projLayer.viewCount = 2;
        projLayer.views = projViews;
        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projLayer);
    }

    XrCompositionLayerQuad quadLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    if (submittedHud && m_frame.ShouldRender && cfg.HudEnabled && m_hudSwapchain.Handle != XR_NULL_HANDLE) {
        quadLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        quadLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quadLayer.subImage.swapchain = m_hudSwapchain.Handle;
        quadLayer.subImage.imageRect.offset = {0, 0};
        quadLayer.subImage.imageRect.extent = {
            static_cast<int32_t>(m_hudSwapchain.Width),
            static_cast<int32_t>(m_hudSwapchain.Height)
        };
        // Exact same transform in m_appSpace as VRInput uses for laser raycasting
        quadLayer.space = m_appSpace;
        quadLayer.pose = m_currentHudQuad.Pose;
        quadLayer.size = {m_currentHudQuad.Width, m_currentHudQuad.Height};
        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quadLayer);
    }

    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = m_frame.DisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = layerCount;
    fei.layers = (layerCount > 0) ? layers : nullptr;

    m_frame.InFrame = false;
    return CheckXr(xrEndFrame(m_session, &fei), "xrEndFrame");
}

} // namespace HatVR
