#include "config.h"
#include "logger.h"

#include <Windows.h>
#include <algorithm>
#include <cstdio>
#include <cwchar>

namespace HatVR {

namespace {
VRConfig g_config;

bool ReadBool(const wchar_t* section, const wchar_t* key, bool defVal, const wchar_t* path) {
    return GetPrivateProfileIntW(section, key, defVal ? 1 : 0, path) != 0;
}

int ReadInt(const wchar_t* section, const wchar_t* key, int defVal, const wchar_t* path) {
    return static_cast<int>(GetPrivateProfileIntW(section, key, defVal, path));
}

float ReadFloat(const wchar_t* section, const wchar_t* key, float defVal, const wchar_t* path) {
    wchar_t defBuf[64];
    std::swprintf(defBuf, 64, L"%.4f", defVal);
    wchar_t buf[128]{};
    GetPrivateProfileStringW(section, key, defBuf, buf, 128, path);
    wchar_t* end = nullptr;
    float v = static_cast<float>(std::wcstod(buf, &end));
    return (end != buf) ? v : defVal;
}

std::wstring ReadStr(const wchar_t* section, const wchar_t* key, const wchar_t* defVal, const wchar_t* path) {
    wchar_t buf[128]{};
    GetPrivateProfileStringW(section, key, defVal, buf, 128, path);
    return buf;
}

void WriteDefaultIniIfMissing(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) {
        return;
    }

    const char* defaultIni =
        "[General]\r\n"
        "; Enable or disable VR mode (1 = on, 0 = off)\r\n"
        "Enabled=1\r\n"
        "; Dual-eye stereo rendering (1 = stereo, 0 = mono)\r\n"
        "StereoEnabled=1\r\n"
        "; UE3 units per real-world meter (larger = smaller world feel)\r\n"
        "WorldScale=75.0\r\n"
        "; UE3 near clip plane (default 10.0)\r\n"
        "NearClip=10.0\r\n"
        "; OpenXR swapchain resolution multiplier (0.5 .. 2.0)\r\n"
        "RenderScale=1.0\r\n"
        "; How much the VR horizon tilts with the game camera pitch (0.0 = level horizon)\r\n"
        "PitchFollowScale=0.0\r\n"
        "; 3rd-person camera offset in UE3 units\r\n"
        "CameraOffsetForward=0.0\r\n"
        "CameraOffsetUp=0.0\r\n"
        "; OpenXR reference space: LOCAL or STAGE\r\n"
        "ReferenceSpace=LOCAL\r\n"
        "; Disable blur-inducing UE3 post-processing in memory (does not modify game ini)\r\n"
        "DisableMotionBlur=1\r\n"
        "DisableDepthOfField=1\r\n"
        "DisableTemporalAA=1\r\n"
        "; Render game natively at OpenXR / Virtual Desktop recommended per-eye resolution\r\n"
        "MatchOpenXRResolution=1\r\n"
        "; Max height of desktop mirror window (pixels)\r\n"
        "DesktopMirrorMaxHeight=900\r\n"
        "; Right-stick turn mode: 0.0 = smooth turn, e.g. 30.0 or 45.0 = snap turn degrees\r\n"
        "SnapTurnAngle=0.0\r\n"
        "; Hold Left Grip + Right Stick = D-Pad\r\n"
        "GripDpad=1\r\n"
        "; Fall back cleanly to flatscreen if no OpenXR HMD/runtime is detected\r\n"
        "DisableOnNoHMD=1\r\n"
        "\r\n"
        "[HUD]\r\n"
        "; Show extracted 2D HUD as a floating OpenXR quad layer\r\n"
        "HudEnabled=1\r\n"
        "; Distance in meters from viewer\r\n"
        "HudDistance=1.8\r\n"
        "; Quad width in meters (height uses HUD aspect ratio)\r\n"
        "HudWidth=2.0\r\n"
        "; Target HUD aspect ratio (1.7778 = 16:9 widescreen, 0.0 = raw backbuffer aspect)\r\n"
        "HudAspect=1.7778\r\n"
        "; 0 = gaze-anchored at recenter, 1 = locked to HMD view\r\n"
        "HudHeadLocked=0\r\n"
        "; Align HUD quad pitch to user gaze when recentering (clamped +-35 deg)\r\n"
        "HudAlignPitchOnRecenter=1\r\n"
        "; Pixel RGB difference threshold to detect HUD pixels\r\n"
        "HudDiffThreshold=0.015\r\n"
        "; UI laser pointer visibility: auto, always, off\r\n"
        "LaserMode=auto\r\n"
        "\r\n"
        "[Display]\r\n"
        "; Force D3DPRESENT_INTERVAL_IMMEDIATE so OpenXR controls frame pacing\r\n"
        "ForceImmediatePresent=1\r\n"
        "; Optionally force windowed mode on desktop mirror\r\n"
        "ForceWindowed=0\r\n"
        "\r\n"
        "[FirstPerson]\r\n"
        "; Start in 1st-person VR mode (toggle live with F12 or VR L-Grip + X)\r\n"
        "FirstPersonMode=1\r\n"
        "; Optional world scale override in 1st-person (0.0 = use [General] WorldScale; ~42.0 = true child height)\r\n"
        "FirstPersonWorldScale=42.0\r\n"
        "; UE3 near clip plane in 1st-person (0.5 .. 50.0; lower prevents close arm/umbrella clipping)\r\n"
        "FirstPersonNearClip=3.0\r\n"
        "; Eye anchor offsets in UE3 units relative to character head center\r\n"
        "FirstPersonEyeForwardOffset=1.5\r\n"
        "FirstPersonEyeUpOffset=7.5\r\n"
        "; Shrink local head/hair/hat in 1st-person so it does not obstruct the camera\r\n"
        "HideLocalHeadInFirstPerson=1\r\n"
        "; Disable Hat in Time's near-camera dotted dither transparency in 1st-person\r\n"
        "DisableNearDitherInFirstPerson=1\r\n"
        "; Drive local character head and arms from HMD and OpenXR controllers\r\n"
        "EnableBodyIK=1\r\n"
        "; Also apply head/hand tracking IK when switched to 3rd-person view (0 = vanilla animations)\r\n"
        "BodyIKInThirdPerson=0\r\n"
        "; Scale factor from real controller offset to VR hand target (1.00 = exact 1:1 tracking)\r\n"
        "HandReachScale=1.00\r\n"
        "; Multiplier on base 2-bone IK arm length (0.6 .. 2.5)\r\n"
        "ArmLengthScale=1.0\r\n"
        "; Max adaptive arm extension multiplier so hands reach exact controller poses (1.0 .. 3.0)\r\n"
        "MaxArmStretch=2.5\r\n"
        "; Max angle in degrees torso can diverge from VR head gaze before rotating toward gaze (0 .. 90)\r\n"
        "MaxTorsoYawOffsetDeg=45.0\r\n"
        "; Rotate left-stick movement to follow physical VR head gaze in 1st-person\r\n"
        "HeadOrientedMovement=1\r\n"
        "; Use OpenXR AimPose orientation for hands (1 = straight pointing, 0 = raw GripPose handle angle)\r\n"
        "UseAimOrientationForHands=1\r\n"
        "; Fine-tune hand orientation in degrees (+pitch = fingers up, +yaw = outward, +roll = thumb inward)\r\n"
        "HandPitchOffsetDeg=0.0\r\n"
        "HandYawOffsetDeg=0.0\r\n"
        "HandRollOffsetDeg=0.0\r\n"
        "\r\n"
        "[Gestures]\r\n"
        "; Master switch for VR motion gestures (suppressed automatically during UI laser)\r\n"
        "MotionGesturesEnabled=1\r\n"
        "; Fast controller swing triggers attack (umbrella / bat)\r\n"
        "SwingAttackEnabled=1\r\n"
        "; 0 = right hand swings to attack, 1 = either hand\r\n"
        "SwingBothHands=1\r\n"
        "; Swing velocity threshold in m/s (used when GripToAttack=0)\r\n"
        "SwingAttackVelocity=1.6\r\n"
        "; Hold Right Grip in 1st-person to draw weapon and physically strike enemies/objects\r\n"
        "GripToAttack=1\r\n"
        "; Hand velocity threshold in m/s while holding Right Grip (0.25 .. 4.0)\r\n"
        "GripStrikeVelocity=0.65\r\n"
        "; Replace canned 3rd-person spin/lunge attack animations with physical VR hand/umbrella swings\r\n"
        "VRPhysicalMelee=1\r\n"
        "; Right Grip grabs/interacts; fast release throws (disabled by default when GripToAttack=1; use B)\r\n"
        "GripGrabEnabled=0\r\n"
        "; Throw release velocity threshold in m/s\r\n"
        "ThrowVelocity=1.5\r\n"
        "; Physically ducking below recentered head height crouches\r\n"
        "PhysicalCrouchEnabled=1\r\n"
        "; Head drop threshold in meters for physical crouch\r\n"
        "PhysicalCrouchDropMeters=0.40\r\n"
        "; Haptic pulse feedback for gestures and mode toggle\r\n"
        "GestureHaptics=1\r\n"
        "\r\n"
        "[Multiplayer]\r\n"
        "; Sync VR head and hands over Online Party (ignored safely by vanilla players)\r\n"
        "MultiplayerVRSync=1\r\n"
        "; Pose broadcast rate in Hz (5 .. 45)\r\n"
        "VRSyncRateHz=25\r\n"
        "; Allow flatscreen players with the mod (no HMD / Enabled=0) to see VR players' poses\r\n"
        "SpectatorSyncWithoutHMD=1\r\n"
        "\r\n"
        "; Hotkeys:\r\n"
        ";   F1 (or VR L3+R3 / hold L-Grip + R-Grip 0.5s) - Recenter World & HUD to gaze\r\n"
        ";   F11 - Recenter HUD only to gaze\r\n"
        ";   F10 (or VR L-Grip + Y) - Toggle UI Laser Pointer\r\n"
        ";   F12 (or VR L-Grip + X) - Toggle 1st-Person / 3rd-Person VR\r\n"
        ";   F2 - Toggle HUD quad layer\r\n"
        ";   F3 - Toggle Stereo / Mono\r\n"
        ";   F4 - Toggle HUD head-locked / gaze-anchored\r\n"
        ";   F5 / F6 - Decrease / Increase WorldScale\r\n"
        ";   F7 / F8 - Decrease / Increase CameraOffsetForward\r\n"
        ";   F9 - Save current settings to HatInTimeVR.ini\r\n";

    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") == 0 && f) {
        std::fputs(defaultIni, f);
        std::fclose(f);
    }
}

void WriteFloat(const wchar_t* section, const wchar_t* key, float val, const wchar_t* path) {
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%.4f", val);
    WritePrivateProfileStringW(section, key, buf, path);
}

void WriteInt(const wchar_t* section, const wchar_t* key, int val, const wchar_t* path) {
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%d", val);
    WritePrivateProfileStringW(section, key, buf, path);
}

void WriteBool(const wchar_t* section, const wchar_t* key, bool val, const wchar_t* path) {
    WritePrivateProfileStringW(section, key, val ? L"1" : L"0", path);
}
} // namespace

VRConfig& GetConfig() {
    return g_config;
}

void LoadConfig(const std::wstring& exeDir) {
    std::wstring path = exeDir;
    if (!path.empty() && path.back() != L'\\' && path.back() != L'/') {
        path.push_back(L'\\');
    }
    path += L"HatInTimeVR.ini";
    g_config.IniPath = path;

    WriteDefaultIniIfMissing(path);

    const wchar_t* p = path.c_str();
    g_config.Enabled                = ReadBool(L"General", L"Enabled", true, p);
    g_config.StereoEnabled          = ReadBool(L"General", L"StereoEnabled", true, p);
    g_config.WorldScale             = std::clamp(ReadFloat(L"General", L"WorldScale", 75.0f, p), 5.0f, 500.0f);
    g_config.NearClip               = std::clamp(ReadFloat(L"General", L"NearClip", 10.0f, p), 1.0f, 100.0f);
    g_config.RenderScale            = std::clamp(ReadFloat(L"General", L"RenderScale", 1.0f, p), 0.5f, 2.0f);
    g_config.PitchFollowScale       = std::clamp(ReadFloat(L"General", L"PitchFollowScale", 0.0f, p), 0.0f, 1.0f);
    g_config.CameraOffsetForward    = ReadFloat(L"General", L"CameraOffsetForward", 0.0f, p);
    g_config.CameraOffsetUp         = ReadFloat(L"General", L"CameraOffsetUp", 0.0f, p);
    g_config.ReferenceSpace         = ReadStr(L"General", L"ReferenceSpace", L"LOCAL", p);
    g_config.DisableMotionBlur      = ReadBool(L"General", L"DisableMotionBlur", true, p);
    g_config.DisableDepthOfField    = ReadBool(L"General", L"DisableDepthOfField", true, p);
    g_config.DisableTemporalAA      = ReadBool(L"General", L"DisableTemporalAA", true, p);
    g_config.MatchOpenXRResolution  = ReadBool(L"General", L"MatchOpenXRResolution", true, p);
    g_config.DesktopMirrorMaxHeight = std::clamp(ReadInt(L"General", L"DesktopMirrorMaxHeight", 900, p), 240, 4320);
    g_config.SnapTurnAngle          = std::clamp(ReadFloat(L"General", L"SnapTurnAngle", 0.0f, p), 0.0f, 90.0f);
    g_config.GripDpad               = ReadBool(L"General", L"GripDpad", true, p);
    g_config.DisableOnNoHMD         = ReadBool(L"General", L"DisableOnNoHMD", true, p);

    g_config.HudEnabled              = ReadBool(L"HUD", L"HudEnabled", true, p);
    g_config.HudDistance             = std::clamp(ReadFloat(L"HUD", L"HudDistance", 1.8f, p), 0.5f, 10.0f);
    g_config.HudWidth                = std::clamp(ReadFloat(L"HUD", L"HudWidth", 2.0f, p), 0.3f, 8.0f);
    const float rawHudAspect         = ReadFloat(L"HUD", L"HudAspect", 1.7777778f, p);
    g_config.HudAspect               = (rawHudAspect > 0.0f) ? std::clamp(rawHudAspect, 0.5f, 4.0f) : 0.0f;
    g_config.HudHeadLocked           = ReadBool(L"HUD", L"HudHeadLocked", false, p);
    g_config.HudAlignPitchOnRecenter = ReadBool(L"HUD", L"HudAlignPitchOnRecenter", true, p);
    g_config.HudDiffThreshold        = std::clamp(ReadFloat(L"HUD", L"HudDiffThreshold", 0.015f, p), 0.001f, 0.25f);
    g_config.LaserMode               = ReadStr(L"HUD", L"LaserMode", L"auto", p);

    g_config.ForceImmediatePresent = ReadBool(L"Display", L"ForceImmediatePresent", true, p);
    g_config.ForceWindowed         = ReadBool(L"Display", L"ForceWindowed", false, p);

    g_config.FirstPersonMode             = ReadBool(L"FirstPerson", L"FirstPersonMode", true, p);
    const float rawFpScale               = ReadFloat(L"FirstPerson", L"FirstPersonWorldScale", 42.0f, p);
    g_config.FirstPersonWorldScale       = (rawFpScale > 0.0f) ? std::clamp(rawFpScale, 5.0f, 500.0f) : 0.0f;
    g_config.FirstPersonNearClip         = std::clamp(ReadFloat(L"FirstPerson", L"FirstPersonNearClip", 3.0f, p), 0.5f, 50.0f);
    g_config.FirstPersonEyeForwardOffset = ReadFloat(L"FirstPerson", L"FirstPersonEyeForwardOffset", 1.5f, p);
    g_config.FirstPersonEyeUpOffset      = ReadFloat(L"FirstPerson", L"FirstPersonEyeUpOffset", 7.5f, p);
    g_config.HideLocalHeadInFirstPerson     = ReadBool(L"FirstPerson", L"HideLocalHeadInFirstPerson", true, p);
    g_config.DisableNearDitherInFirstPerson = ReadBool(L"FirstPerson", L"DisableNearDitherInFirstPerson", true, p);
    g_config.EnableBodyIK                   = ReadBool(L"FirstPerson", L"EnableBodyIK", true, p);
    g_config.BodyIKInThirdPerson         = ReadBool(L"FirstPerson", L"BodyIKInThirdPerson", false, p);
    g_config.HandReachScale              = std::clamp(ReadFloat(L"FirstPerson", L"HandReachScale", 1.0f, p), 0.3f, 2.0f);
    g_config.ArmLengthScale              = std::clamp(ReadFloat(L"FirstPerson", L"ArmLengthScale", 1.0f, p), 0.6f, 2.5f);
    g_config.MaxArmStretch               = std::clamp(ReadFloat(L"FirstPerson", L"MaxArmStretch", 2.5f, p), 1.0f, 3.0f);
    g_config.MaxTorsoYawOffsetDeg        = std::clamp(ReadFloat(L"FirstPerson", L"MaxTorsoYawOffsetDeg", 45.0f, p), 0.0f, 90.0f);
    g_config.HeadOrientedMovement        = ReadBool(L"FirstPerson", L"HeadOrientedMovement", true, p);
    g_config.UseAimOrientationForHands   = ReadBool(L"FirstPerson", L"UseAimOrientationForHands", true, p);
    g_config.HandPitchOffsetDeg          = std::clamp(ReadFloat(L"FirstPerson", L"HandPitchOffsetDeg", 0.0f, p), -90.0f, 90.0f);
    g_config.HandYawOffsetDeg            = std::clamp(ReadFloat(L"FirstPerson", L"HandYawOffsetDeg", 0.0f, p), -90.0f, 90.0f);
    g_config.HandRollOffsetDeg           = std::clamp(ReadFloat(L"FirstPerson", L"HandRollOffsetDeg", 0.0f, p), -180.0f, 180.0f);

    g_config.MotionGesturesEnabled    = ReadBool(L"Gestures", L"MotionGesturesEnabled", true, p);
    g_config.SwingAttackEnabled       = ReadBool(L"Gestures", L"SwingAttackEnabled", true, p);
    g_config.SwingBothHands           = ReadBool(L"Gestures", L"SwingBothHands", true, p);
    g_config.SwingAttackVelocity      = std::clamp(ReadFloat(L"Gestures", L"SwingAttackVelocity", 1.6f, p), 0.5f, 6.0f);
    g_config.GripToAttack             = ReadBool(L"Gestures", L"GripToAttack", true, p);
    g_config.GripStrikeVelocity       = std::clamp(ReadFloat(L"Gestures", L"GripStrikeVelocity", 0.65f, p), 0.25f, 4.0f);
    g_config.VRPhysicalMelee          = ReadBool(L"Gestures", L"VRPhysicalMelee", true, p);
    g_config.GripGrabEnabled          = ReadBool(L"Gestures", L"GripGrabEnabled", false, p);
    g_config.ThrowVelocity            = std::clamp(ReadFloat(L"Gestures", L"ThrowVelocity", 1.5f, p), 0.4f, 6.0f);
    g_config.PhysicalCrouchEnabled    = ReadBool(L"Gestures", L"PhysicalCrouchEnabled", true, p);
    g_config.PhysicalCrouchDropMeters = std::clamp(ReadFloat(L"Gestures", L"PhysicalCrouchDropMeters", 0.40f, p), 0.15f, 0.80f);
    g_config.GestureHaptics           = ReadBool(L"Gestures", L"GestureHaptics", true, p);

    g_config.MultiplayerVRSync       = ReadBool(L"Multiplayer", L"MultiplayerVRSync", true, p);
    g_config.VRSyncRateHz            = std::clamp(ReadInt(L"Multiplayer", L"VRSyncRateHz", 25, p), 5, 45);
    g_config.SpectatorSyncWithoutHMD = ReadBool(L"Multiplayer", L"SpectatorSyncWithoutHMD", true, p);

    LOG_INFO("Config loaded: Enabled=%d Stereo=%d FP=%d IK=%d Gestures=%d VRSync=%d(%dHz) Spectator=%d WorldScale=%.1f FPScale=%.1f HandScale=%.2f MaxStretch=%.2f HeadMove=%d RenderScale=%.2f Hud=%d HudAspect=%.3f Laser=%ls",
        g_config.Enabled, g_config.StereoEnabled, g_config.FirstPersonMode, g_config.EnableBodyIK,
        g_config.MotionGesturesEnabled, g_config.MultiplayerVRSync, g_config.VRSyncRateHz, g_config.SpectatorSyncWithoutHMD,
        g_config.WorldScale, g_config.FirstPersonWorldScale, g_config.HandReachScale, g_config.MaxArmStretch,
        g_config.HeadOrientedMovement, g_config.RenderScale, g_config.HudEnabled, g_config.HudAspect, g_config.LaserMode.c_str());
}

void SaveConfig() {
    if (g_config.IniPath.empty()) {
        return;
    }
    const wchar_t* p = g_config.IniPath.c_str();
    WriteBool(L"General", L"Enabled", g_config.Enabled, p);
    WriteBool(L"General", L"StereoEnabled", g_config.StereoEnabled, p);
    WriteFloat(L"General", L"WorldScale", g_config.WorldScale, p);
    WriteFloat(L"General", L"NearClip", g_config.NearClip, p);
    WriteFloat(L"General", L"RenderScale", g_config.RenderScale, p);
    WriteFloat(L"General", L"PitchFollowScale", g_config.PitchFollowScale, p);
    WriteFloat(L"General", L"CameraOffsetForward", g_config.CameraOffsetForward, p);
    WriteFloat(L"General", L"CameraOffsetUp", g_config.CameraOffsetUp, p);
    WritePrivateProfileStringW(L"General", L"ReferenceSpace", g_config.ReferenceSpace.c_str(), p);
    WriteBool(L"General", L"DisableMotionBlur", g_config.DisableMotionBlur, p);
    WriteBool(L"General", L"DisableDepthOfField", g_config.DisableDepthOfField, p);
    WriteBool(L"General", L"DisableTemporalAA", g_config.DisableTemporalAA, p);
    WriteBool(L"General", L"MatchOpenXRResolution", g_config.MatchOpenXRResolution, p);
    WriteInt(L"General", L"DesktopMirrorMaxHeight", g_config.DesktopMirrorMaxHeight, p);
    WriteFloat(L"General", L"SnapTurnAngle", g_config.SnapTurnAngle, p);
    WriteBool(L"General", L"GripDpad", g_config.GripDpad, p);
    WriteBool(L"General", L"DisableOnNoHMD", g_config.DisableOnNoHMD, p);

    WriteBool(L"HUD", L"HudEnabled", g_config.HudEnabled, p);
    WriteFloat(L"HUD", L"HudDistance", g_config.HudDistance, p);
    WriteFloat(L"HUD", L"HudWidth", g_config.HudWidth, p);
    WriteFloat(L"HUD", L"HudAspect", g_config.HudAspect, p);
    WriteBool(L"HUD", L"HudHeadLocked", g_config.HudHeadLocked, p);
    WriteBool(L"HUD", L"HudAlignPitchOnRecenter", g_config.HudAlignPitchOnRecenter, p);
    WriteFloat(L"HUD", L"HudDiffThreshold", g_config.HudDiffThreshold, p);
    WritePrivateProfileStringW(L"HUD", L"LaserMode", g_config.LaserMode.c_str(), p);

    WriteBool(L"Display", L"ForceImmediatePresent", g_config.ForceImmediatePresent, p);
    WriteBool(L"Display", L"ForceWindowed", g_config.ForceWindowed, p);

    WriteBool(L"FirstPerson", L"FirstPersonMode", g_config.FirstPersonMode, p);
    WriteFloat(L"FirstPerson", L"FirstPersonWorldScale", g_config.FirstPersonWorldScale, p);
    WriteFloat(L"FirstPerson", L"FirstPersonNearClip", g_config.FirstPersonNearClip, p);
    WriteFloat(L"FirstPerson", L"FirstPersonEyeForwardOffset", g_config.FirstPersonEyeForwardOffset, p);
    WriteFloat(L"FirstPerson", L"FirstPersonEyeUpOffset", g_config.FirstPersonEyeUpOffset, p);
    WriteBool(L"FirstPerson", L"HideLocalHeadInFirstPerson", g_config.HideLocalHeadInFirstPerson, p);
    WriteBool(L"FirstPerson", L"DisableNearDitherInFirstPerson", g_config.DisableNearDitherInFirstPerson, p);
    WriteBool(L"FirstPerson", L"EnableBodyIK", g_config.EnableBodyIK, p);
    WriteBool(L"FirstPerson", L"BodyIKInThirdPerson", g_config.BodyIKInThirdPerson, p);
    WriteFloat(L"FirstPerson", L"HandReachScale", g_config.HandReachScale, p);
    WriteFloat(L"FirstPerson", L"ArmLengthScale", g_config.ArmLengthScale, p);
    WriteFloat(L"FirstPerson", L"MaxArmStretch", g_config.MaxArmStretch, p);
    WriteFloat(L"FirstPerson", L"MaxTorsoYawOffsetDeg", g_config.MaxTorsoYawOffsetDeg, p);
    WriteBool(L"FirstPerson", L"HeadOrientedMovement", g_config.HeadOrientedMovement, p);
    WriteBool(L"FirstPerson", L"UseAimOrientationForHands", g_config.UseAimOrientationForHands, p);
    WriteFloat(L"FirstPerson", L"HandPitchOffsetDeg", g_config.HandPitchOffsetDeg, p);
    WriteFloat(L"FirstPerson", L"HandYawOffsetDeg", g_config.HandYawOffsetDeg, p);
    WriteFloat(L"FirstPerson", L"HandRollOffsetDeg", g_config.HandRollOffsetDeg, p);

    WriteBool(L"Gestures", L"MotionGesturesEnabled", g_config.MotionGesturesEnabled, p);
    WriteBool(L"Gestures", L"SwingAttackEnabled", g_config.SwingAttackEnabled, p);
    WriteBool(L"Gestures", L"SwingBothHands", g_config.SwingBothHands, p);
    WriteFloat(L"Gestures", L"SwingAttackVelocity", g_config.SwingAttackVelocity, p);
    WriteBool(L"Gestures", L"GripToAttack", g_config.GripToAttack, p);
    WriteFloat(L"Gestures", L"GripStrikeVelocity", g_config.GripStrikeVelocity, p);
    WriteBool(L"Gestures", L"VRPhysicalMelee", g_config.VRPhysicalMelee, p);
    WriteBool(L"Gestures", L"GripGrabEnabled", g_config.GripGrabEnabled, p);
    WriteFloat(L"Gestures", L"ThrowVelocity", g_config.ThrowVelocity, p);
    WriteBool(L"Gestures", L"PhysicalCrouchEnabled", g_config.PhysicalCrouchEnabled, p);
    WriteFloat(L"Gestures", L"PhysicalCrouchDropMeters", g_config.PhysicalCrouchDropMeters, p);
    WriteBool(L"Gestures", L"GestureHaptics", g_config.GestureHaptics, p);

    WriteBool(L"Multiplayer", L"MultiplayerVRSync", g_config.MultiplayerVRSync, p);
    WriteInt(L"Multiplayer", L"VRSyncRateHz", g_config.VRSyncRateHz, p);
    WriteBool(L"Multiplayer", L"SpectatorSyncWithoutHMD", g_config.SpectatorSyncWithoutHMD, p);
    LOG_INFO("Config saved to %ls", p);
}

int ReadGameRenderTranslationLayer(const std::wstring& exeDir) {
    std::wstring iniPath = exeDir;
    if (!iniPath.empty() && (iniPath.back() == L'\\' || iniPath.back() == L'/')) {
        iniPath.pop_back();
    }
    iniPath += L"\\..\\..\\HatinTimeGame\\Config\\HatinTimeSystemSettings.ini";
    if (GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return -1;
    }
    return static_cast<int>(GetPrivateProfileIntW(L"SystemSettings", L"RenderTranslationLayer", 0, iniPath.c_str()));
}

} // namespace HatVR
