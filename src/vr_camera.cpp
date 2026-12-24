#include "vr_camera.h"
#include "config.h"
#include "logger.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>

namespace HatVR {

namespace {
VRCamera g_camera;

bool EdgePressed(int vk, bool& prevState) {
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool fired = down && !prevState;
    prevState = down;
    return fired;
}
} // namespace

VRCamera& GetCamera() {
    return g_camera;
}

void VRCamera::UpdateRecenterIfRequested(const XrPosef& headPose, bool sessionSettled) {
    if (m_initialAutoRecenterPending && sessionSettled) {
        m_initialAutoRecenterPending = false;
        m_worldRecenterRequested = true;
        m_hudRecenterRequested = true;
        LOG_INFO("Session settled: performing initial gaze-aligned recenter");
    }

    const float yaw = ExtractXrYawRad(headPose.orientation);
    const float pitch = ExtractXrPitchRad(headPose.orientation);

    if (m_worldRecenterRequested) {
        m_worldRecenter.Position = headPose.position;
        m_worldRecenter.YawRad = yaw;
        m_worldRecenter.PitchRad = 0.0f;
        m_worldRecenter.HasRecentered = true;
        m_worldRecenterRequested = false;
        LOG_INFO("World recentered: pos=(%.3f, %.3f, %.3f) yaw=%.1f deg",
            m_worldRecenter.Position.x, m_worldRecenter.Position.y, m_worldRecenter.Position.z,
            m_worldRecenter.YawRad * 57.2957795f);
    }

    if (m_hudRecenterRequested) {
        m_hudAnchor.Position = headPose.position;
        m_hudAnchor.YawRad = yaw;
        m_hudAnchor.PitchRad = pitch;
        m_hudAnchor.HasRecentered = true;
        m_hudRecenterRequested = false;
        LOG_INFO("HUD recentered to gaze: pos=(%.3f, %.3f, %.3f) yaw=%.1f deg pitch=%.1f deg",
            m_hudAnchor.Position.x, m_hudAnchor.Position.y, m_hudAnchor.Position.z,
            m_hudAnchor.YawRad * 57.2957795f, m_hudAnchor.PitchRad * 57.2957795f);
    }
}

void VRCamera::ToggleFirstPersonMode() {
    auto& cfg = GetConfig();
    cfg.FirstPersonMode = !cfg.FirstPersonMode;
    m_mode = cfg.FirstPersonMode ? CameraMode::FirstPerson : CameraMode::ThirdPerson;
    if (!cfg.FirstPersonMode) {
        m_firstPersonActiveThisFrame = false;
    }
    LOG_INFO("Camera mode toggled -> %s", cfg.FirstPersonMode ? "FirstPerson" : "ThirdPerson");
}

void VRCamera::SetAnchorFromViewMatrix(const FMatrix& ue3ViewMat) {
    ExtractAnchorFromUE3ViewMatrix(ue3ViewMat, m_anchor.Position, m_anchor.YawRad, m_anchor.PitchRad);
    m_activeWorldScale = GetConfig().WorldScale;
    m_firstPersonActiveThisFrame = false;
}

void VRCamera::SetActiveAnchor(const AnchorPose& anchor, float worldScale, bool isFirstPerson) {
    m_anchor = anchor;
    m_activeWorldScale = worldScale;
    m_firstPersonActiveThisFrame = isFirstPerson;
    m_mode = isFirstPerson ? CameraMode::FirstPerson : CameraMode::ThirdPerson;
}

void VRCamera::UpdateLocalHeadSample(const FVector& actorOrigin, const FVector& headWorldPos, uint64_t nowMs) {
    const bool staleSample = !m_hasLocalHeadSample || (nowMs - m_lastHeadSampleMs) > 300;
    m_lastActorOrigin = actorOrigin;
    m_lastHeadWorldPos = headWorldPos;
    m_lastHeadSampleMs = nowMs;
    m_hasLocalHeadSample = true;

    FVector rawOffset{
        headWorldPos.X - actorOrigin.X,
        headWorldPos.Y - actorOrigin.Y,
        headWorldPos.Z - actorOrigin.Z
    };
    const float xyLen = std::hypot(rawOffset.X, rawOffset.Y);
    if (xyLen > 45.0f) {
        const float s = 45.0f / xyLen;
        rawOffset.X *= s;
        rawOffset.Y *= s;
    }
    rawOffset.Z = std::clamp(rawOffset.Z, 8.0f, 80.0f);

    const float dx = rawOffset.X - m_smoothedHeadOffset.X;
    const float dy = rawOffset.Y - m_smoothedHeadOffset.Y;
    const float dz = rawOffset.Z - m_smoothedHeadOffset.Z;
    const float deltaSq = dx * dx + dy * dy + dz * dz;

    if (!m_hasSmoothedHeadOffset || staleSample || deltaSq > (60.0f * 60.0f)) {
        m_smoothedHeadOffset = rawOffset;
        m_hasSmoothedHeadOffset = true;
    } else {
        m_smoothedHeadOffset = {
            m_smoothedHeadOffset.X * 0.65f + rawOffset.X * 0.35f,
            m_smoothedHeadOffset.Y * 0.65f + rawOffset.Y * 0.35f,
            m_smoothedHeadOffset.Z * 0.65f + rawOffset.Z * 0.35f
        };
    }
}

bool VRCamera::TryBuildFirstPersonAnchor(
    const AnchorPose& thirdPersonAnchor,
    uint64_t nowMs,
    AnchorPose& outFirstPersonAnchor) {
    const auto& cfg = GetConfig();
    if (!cfg.FirstPersonMode || !m_hasLocalHeadSample) {
        return false;
    }
    if ((nowMs - m_lastHeadSampleMs) > 150) {
        return false;
    }

    const float dx = thirdPersonAnchor.Position.X - m_lastHeadWorldPos.X;
    const float dy = thirdPersonAnchor.Position.Y - m_lastHeadWorldPos.Y;
    const float dz = thirdPersonAnchor.Position.Z - m_lastHeadWorldPos.Z;
    const float distSq = dx * dx + dy * dy + dz * dz;
    if (distSq > (950.0f * 950.0f)) {
        // Likely cutscene, intro flyover, or title screen camera
        return false;
    }

    const float yaw = thirdPersonAnchor.YawRad;
    const float cy = std::cos(yaw);
    const float sy = std::sin(yaw);

    outFirstPersonAnchor.Position = {
        m_lastActorOrigin.X + m_smoothedHeadOffset.X + cy * cfg.FirstPersonEyeForwardOffset,
        m_lastActorOrigin.Y + m_smoothedHeadOffset.Y + sy * cfg.FirstPersonEyeForwardOffset,
        m_lastActorOrigin.Z + m_smoothedHeadOffset.Z + cfg.FirstPersonEyeUpOffset
    };
    outFirstPersonAnchor.YawRad = yaw;
    outFirstPersonAnchor.PitchRad = 0.0f;
    return true;
}

void VRCamera::PollHotkeys() {
    auto& cfg = GetConfig();

    if (EdgePressed(VK_F1, m_prevKeyState[1])) {
        RequestRecenter();
    }
    if (EdgePressed(VK_F2, m_prevKeyState[2])) {
        cfg.HudEnabled = !cfg.HudEnabled;
        LOG_INFO("Hotkey F2: HudEnabled=%d", cfg.HudEnabled);
    }
    if (EdgePressed(VK_F3, m_prevKeyState[3])) {
        cfg.StereoEnabled = !cfg.StereoEnabled;
        LOG_INFO("Hotkey F3: StereoEnabled=%d", cfg.StereoEnabled);
    }
    if (EdgePressed(VK_F4, m_prevKeyState[4])) {
        cfg.HudHeadLocked = !cfg.HudHeadLocked;
        LOG_INFO("Hotkey F4: HudHeadLocked=%d", cfg.HudHeadLocked);
    }
    if (EdgePressed(VK_F5, m_prevKeyState[5])) {
        if (m_firstPersonActiveThisFrame && cfg.FirstPersonWorldScale > 0.0f) {
            cfg.FirstPersonWorldScale = std::max(5.0f, cfg.FirstPersonWorldScale - 2.5f);
            LOG_INFO("Hotkey F5: FirstPersonWorldScale=%.1f", cfg.FirstPersonWorldScale);
        } else {
            cfg.WorldScale = std::max(5.0f, cfg.WorldScale - 5.0f);
            LOG_INFO("Hotkey F5: WorldScale=%.1f", cfg.WorldScale);
        }
    }
    if (EdgePressed(VK_F6, m_prevKeyState[6])) {
        if (m_firstPersonActiveThisFrame && cfg.FirstPersonWorldScale > 0.0f) {
            cfg.FirstPersonWorldScale = std::min(500.0f, cfg.FirstPersonWorldScale + 2.5f);
            LOG_INFO("Hotkey F6: FirstPersonWorldScale=%.1f", cfg.FirstPersonWorldScale);
        } else {
            cfg.WorldScale = std::min(500.0f, cfg.WorldScale + 5.0f);
            LOG_INFO("Hotkey F6: WorldScale=%.1f", cfg.WorldScale);
        }
    }
    if (EdgePressed(VK_F7, m_prevKeyState[7])) {
        cfg.CameraOffsetForward -= 15.0f;
        LOG_INFO("Hotkey F7: CameraOffsetForward=%.1f", cfg.CameraOffsetForward);
    }
    if (EdgePressed(VK_F8, m_prevKeyState[8])) {
        cfg.CameraOffsetForward += 15.0f;
        LOG_INFO("Hotkey F8: CameraOffsetForward=%.1f", cfg.CameraOffsetForward);
    }
    if (EdgePressed(VK_F9, m_prevKeyState[9])) {
        SaveConfig();
    }
    if (EdgePressed(VK_F10, m_prevKeyState[10])) {
        m_laserToggleRequested = true;
        LOG_INFO("Hotkey F10: Laser toggle requested");
    }
    if (EdgePressed(VK_F11, m_prevKeyState[11])) {
        RequestHudRecenter();
        LOG_INFO("Hotkey F11: HUD recenter requested");
    }
    if (EdgePressed(VK_F12, m_prevKeyState[12])) {
        ToggleFirstPersonMode();
    }
}

} // namespace HatVR
