#pragma once

#include <string>

namespace HatVR {

struct VRConfig {
    bool Enabled = true;
    bool StereoEnabled = true;
    float WorldScale = 75.0f;         // UE3 units per meter (Hat in Time ~ 75 uu/m)
    float NearClip = 10.0f;           // UE3 near clipping plane
    float RenderScale = 1.0f;         // Multiplier on OpenXR recommended resolution
    float PitchFollowScale = 0.0f;    // 0.0 = level horizon, 1.0 = follow camera pitch
    float CameraOffsetForward = 0.0f; // UE3 units
    float CameraOffsetUp = 0.0f;      // UE3 units
    std::wstring ReferenceSpace = L"LOCAL"; // LOCAL or STAGE

    bool DisableMotionBlur = true;
    bool DisableDepthOfField = true;
    bool DisableTemporalAA = true;
    bool MatchOpenXRResolution = true;
    int  DesktopMirrorMaxHeight = 900;
    float SnapTurnAngle = 0.0f;       // 0 = smooth turn, e.g. 30 or 45 = snap turn degrees
    bool GripDpad = true;             // Hold Left Grip + Right Stick = D-Pad

    bool HudEnabled = true;
    float HudDistance = 1.8f;         // Meters in front of viewer
    float HudWidth = 2.0f;            // Meters wide
    float HudAspect = 1.7777778f;     // Target HUD aspect ratio (16:9 default; 0 = match backbuffer)
    bool HudHeadLocked = false;       // False = gaze-anchored, True = view-locked
    bool HudAlignPitchOnRecenter = true; // Align HUD pitch to gaze when recentering (clamped +-35 deg)
    float HudDiffThreshold = 0.015f;  // RGB diff threshold for clean-vs-HUD isolation
    std::wstring LaserMode = L"auto"; // auto, always, off

    bool ForceImmediatePresent = true;
    bool ForceWindowed = false;
    bool DisableOnNoHMD = true;

    // [FirstPerson]
    bool FirstPersonMode = true;
    float FirstPersonWorldScale = 42.0f;      // 0.0 = inherit WorldScale; ~42 uu/m gives true child height
    float FirstPersonNearClip = 3.0f;         // UE3 near clip plane in 1st-person (avoids clipping arms/chest)
    float FirstPersonEyeForwardOffset = 1.5f; // UE3 units forward from head center
    float FirstPersonEyeUpOffset = 7.5f;      // UE3 units vertical adjustment
    bool HideLocalHeadInFirstPerson = true;
    bool DisableNearDitherInFirstPerson = true;
    bool EnableBodyIK = true;
    bool BodyIKInThirdPerson = false;
    float HandReachScale = 1.0f;              // 1.0 = exact 1:1 controller position relative to VR eyes
    float ArmLengthScale = 1.0f;              // Base 2-bone IK arm length multiplier
    float MaxArmStretch = 2.5f;               // Max adaptive arm extension so hands never lag behind controllers
    float MaxTorsoYawOffsetDeg = 45.0f;       // Max angle torso can diverge from VR head gaze
    bool HeadOrientedMovement = true;         // Rotate left stick movement by physical VR head yaw in 1st-person
    bool UseAimOrientationForHands = true;    // Use OpenXR AimPose orientation (avoids trigger/handle pitch tilt)
    float HandPitchOffsetDeg = 0.0f;          // Fine-tune hand pitch (+ = tilt fingers up)
    float HandYawOffsetDeg = 0.0f;            // Fine-tune hand yaw (+ = turn fingers outward)
    float HandRollOffsetDeg = 0.0f;           // Fine-tune hand roll (+ = roll thumb inward)

    // [Gestures]
    bool MotionGesturesEnabled = true;
    bool SwingAttackEnabled = true;
    bool SwingBothHands = true;
    float SwingAttackVelocity = 1.6f;         // m/s
    bool GripToAttack = true;                 // Hold Right Grip in 1st-person to draw weapon & physically strike
    float GripStrikeVelocity = 0.65f;         // m/s while holding Right Grip
    bool VRPhysicalMelee = true;              // Suppress canned spin/lunge attack anims in 1st-person
    bool GripGrabEnabled = false;
    float ThrowVelocity = 1.5f;               // m/s
    bool PhysicalCrouchEnabled = true;
    float PhysicalCrouchDropMeters = 0.40f;   // m below recentered head height
    bool GestureHaptics = true;

    // [Multiplayer]
    bool MultiplayerVRSync = true;
    int VRSyncRateHz = 25;                    // 5 .. 45 Hz
    bool SpectatorSyncWithoutHMD = true;

    std::wstring IniPath;
};

VRConfig& GetConfig();
void LoadConfig(const std::wstring& exeDir);
void SaveConfig();
int ReadGameRenderTranslationLayer(const std::wstring& exeDir);

} // namespace HatVR
