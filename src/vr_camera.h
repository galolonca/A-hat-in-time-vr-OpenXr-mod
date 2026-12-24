#pragma once

#include "vr_math.h"

namespace HatVR {

enum class CameraMode {
    ThirdPerson = 0,
    FirstPerson = 1,
};

class VRCamera {
public:
    void SetMode(CameraMode mode) { m_mode = mode; }
    CameraMode GetMode() const { return m_mode; }
    void ToggleFirstPersonMode();

    void RequestRecenter() { m_worldRecenterRequested = true; m_hudRecenterRequested = true; }
    void RequestHudRecenter() { m_hudRecenterRequested = true; }
    bool ConsumeLaserToggleHotkey() {
        bool v = m_laserToggleRequested;
        m_laserToggleRequested = false;
        return v;
    }

    // Only auto-recenter once session is focused (or visible for >= 5 valid frames)
    void UpdateRecenterIfRequested(const XrPosef& headPose, bool sessionSettled);

    const RecenterState& GetRecenterState() const { return m_worldRecenter; }
    const RecenterState& GetHudAnchor() const { return m_hudAnchor; }

    void SetAnchorFromViewMatrix(const FMatrix& ue3ViewMat);
    void SetActiveAnchor(const AnchorPose& anchor, float worldScale, bool isFirstPerson);
    const AnchorPose& GetAnchor() const { return m_anchor; }
    float GetActiveWorldScale() const { return m_activeWorldScale; }
    bool IsFirstPersonActiveThisFrame() const { return m_firstPersonActiveThisFrame; }

    // 1st-person head anchor tracker (auto-falls back to 3rd-person on cutscenes/title screen)
    void UpdateLocalHeadSample(const FVector& actorOrigin, const FVector& headWorldPos, uint64_t nowMs);
    bool TryBuildFirstPersonAnchor(const AnchorPose& thirdPersonAnchor, uint64_t nowMs, AnchorPose& outFirstPersonAnchor);
    FVector GetSmoothedHeadOffset() const { return m_smoothedHeadOffset; }

    void PollHotkeys();

private:
    CameraMode m_mode = CameraMode::ThirdPerson;
    RecenterState m_worldRecenter{};
    RecenterState m_hudAnchor{};
    AnchorPose m_anchor{};
    float m_activeWorldScale = 75.0f;
    bool m_firstPersonActiveThisFrame = false;

    bool m_hasLocalHeadSample = false;
    uint64_t m_lastHeadSampleMs = 0;
    FVector m_lastActorOrigin{};
    FVector m_lastHeadWorldPos{};
    bool m_hasSmoothedHeadOffset = false;
    FVector m_smoothedHeadOffset{0.0f, 0.0f, 44.0f};

    bool m_initialAutoRecenterPending = true;
    bool m_worldRecenterRequested = false;
    bool m_hudRecenterRequested = false;
    bool m_laserToggleRequested = false;
    bool m_prevKeyState[13]{};
};

VRCamera& GetCamera();

} // namespace HatVR
