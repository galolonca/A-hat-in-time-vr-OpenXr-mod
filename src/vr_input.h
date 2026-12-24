#pragma once

#include "vr_math.h"

#include <Windows.h>
#include <cstdint>

namespace HatVR {

struct LaserBeamRender {
    bool DrawBeam = false;
    XrVector3f Start{0.0f, 0.0f, 0.0f};
    XrVector3f End{0.0f, 0.0f, 0.0f};
    bool Pressed = false;
};

struct LaserRenderState {
    LaserBeamRender Beam[2]{};
    bool CursorVisible = false;
    float CursorU = 0.5f;
    float CursorV = 0.5f;
    bool CursorPressed = false;
};

struct VRGestureConfig {
    bool MotionGesturesEnabled = true;
    bool SwingAttackEnabled = true;
    bool SwingBothHands = true;
    float SwingAttackVelocity = 1.6f;
    bool GripToAttack = true;
    float GripStrikeVelocity = 0.65f;
    bool FirstPersonActive = true;
    bool GripGrabEnabled = false;
    float ThrowVelocity = 1.5f;
    bool PhysicalCrouchEnabled = true;
    float PhysicalCrouchDropMeters = 0.40f;
};

struct VRGestureOutput {
    bool PulseAttack = false;
    int  AttackHand = 1;
    bool AttackHapticEvent = false;
    bool HoldWeaponReady = false;
    bool PulseInteract = false;
    bool GrabHapticEvent = false;
    bool ThrowHapticEvent = false;
    bool HoldCrouch = false;
};

// Pure motion gesture state machine (shared with unit tests)
class VRGestureDetector {
public:
    VRGestureOutput Update(
        uint64_t nowMs,
        float leftSpeed,
        float rightSpeed,
        float rightGrip,
        bool bothGrips,
        float headRelY,
        bool laserActive,
        const VRGestureConfig& cfg) {
        VRGestureOutput out{};

        if (!cfg.MotionGesturesEnabled) {
            Reset();
            return out;
        }

        // Physical crouch works regardless of controller laser (unless recentering both grips)
        if (cfg.PhysicalCrouchEnabled && !bothGrips) {
            const float engageY = -cfg.PhysicalCrouchDropMeters;
            const float releaseY = -(cfg.PhysicalCrouchDropMeters - 0.10f);
            if (!m_crouching && headRelY <= engageY) {
                m_crouching = true;
            } else if (m_crouching && headRelY >= releaseY) {
                m_crouching = false;
            }
            out.HoldCrouch = m_crouching;
        } else {
            m_crouching = false;
        }

        // Suppress attack/grab/throw gestures while in 3rd-person, interacting with HUD laser, or holding both grips
        if (!cfg.FirstPersonActive) {
            m_prevLeftSwing = false;
            m_prevRightSwing = false;
            m_attackPulseFrames = 0;
            m_gripHeld = false;
            m_gripHoldStartMs = 0;
            m_interactPulseFrames = 0;
            out.HoldWeaponReady = false;
            return out;
        }
        if (laserActive || bothGrips) {
            m_prevLeftSwing = false;
            m_prevRightSwing = false;
            m_gripHeld = (rightGrip > 0.70f);
            if (m_gripHeld && m_gripHoldStartMs == 0) {
                m_gripHoldStartMs = nowMs;
            } else if (!m_gripHeld) {
                m_gripHoldStartMs = 0;
            }
            m_attackPulseFrames = 0;
            m_interactPulseFrames = 0;
            return out;
        }

        // 1. Melee attack: Right-Grip hold (continuous physical strikes) or legacy rising-edge swing
        if (cfg.SwingAttackEnabled && cfg.GripToAttack) {
            const bool rightGripHeld = (rightGrip > 0.65f);
            out.HoldWeaponReady = rightGripHeld;
            if (rightGripHeld) {
                const bool rightStrike = (rightSpeed >= cfg.GripStrikeVelocity);
                const bool leftStrike = cfg.SwingBothHands && (leftSpeed >= cfg.GripStrikeVelocity);
                const bool cooldownOk = (m_lastAttackMs == 0) || ((nowMs - m_lastAttackMs) >= 200);
                if (cooldownOk && (rightStrike || leftStrike)) {
                    m_attackPulseFrames = 4;
                    m_lastAttackMs = nowMs;
                    m_lastAttackHand = (leftStrike && (!rightStrike || leftSpeed > rightSpeed)) ? 0 : 1;
                    out.AttackHapticEvent = true;
                }
                m_prevRightSwing = rightStrike;
                m_prevLeftSwing = leftStrike;
            } else {
                m_prevRightSwing = false;
                m_prevLeftSwing = false;
            }
        } else if (cfg.SwingAttackEnabled) {
            const bool rightSwingNow = (rightSpeed >= cfg.SwingAttackVelocity);
            const bool leftSwingNow = cfg.SwingBothHands && (leftSpeed >= cfg.SwingAttackVelocity);
            const bool cooldownOk = (m_lastAttackMs == 0) || ((nowMs - m_lastAttackMs) >= 240);

            if (cooldownOk && ((rightSwingNow && !m_prevRightSwing) || (leftSwingNow && !m_prevLeftSwing))) {
                m_attackPulseFrames = 4;
                m_lastAttackMs = nowMs;
                m_lastAttackHand = (rightSwingNow && !m_prevRightSwing) ? 1 : 0;
                out.AttackHapticEvent = true;
            }
            m_prevRightSwing = rightSwingNow;
            m_prevLeftSwing = leftSwingNow;
        } else {
            m_prevRightSwing = false;
            m_prevLeftSwing = false;
            m_attackPulseFrames = 0;
        }

        if (m_attackPulseFrames > 0) {
            out.PulseAttack = true;
            out.AttackHand = m_lastAttackHand;
            --m_attackPulseFrames;
        }

        // 2. Grip-to-grab / fast-release throw (pulses Hat_Player_Interact / Xbox B)
        if (cfg.GripGrabEnabled) {
            const bool cooldownOk = (m_lastInteractMs == 0) || ((nowMs - m_lastInteractMs) >= 200);
            if (!m_gripHeld && rightGrip > 0.70f) {
                m_gripHeld = true;
                m_gripHoldStartMs = nowMs;
                if (cooldownOk) {
                    m_interactPulseFrames = 4;
                    m_lastInteractMs = nowMs;
                    out.GrabHapticEvent = true;
                }
            } else if (m_gripHeld && rightGrip < 0.40f) {
                const uint64_t heldMs = (nowMs >= m_gripHoldStartMs) ? (nowMs - m_gripHoldStartMs) : 0;
                m_gripHeld = false;
                m_gripHoldStartMs = 0;
                if (cooldownOk && heldMs >= 120 && rightSpeed >= cfg.ThrowVelocity) {
                    m_interactPulseFrames = 4;
                    m_lastInteractMs = nowMs;
                    out.ThrowHapticEvent = true;
                }
            }
        } else {
            m_gripHeld = false;
            m_gripHoldStartMs = 0;
            m_interactPulseFrames = 0;
        }

        if (m_interactPulseFrames > 0) {
            out.PulseInteract = true;
            --m_interactPulseFrames;
        }

        return out;
    }

    void Reset() {
        m_prevLeftSwing = false;
        m_prevRightSwing = false;
        m_attackPulseFrames = 0;
        m_lastAttackHand = 1;
        m_lastAttackMs = 0;
        m_gripHeld = false;
        m_gripHoldStartMs = 0;
        m_interactPulseFrames = 0;
        m_lastInteractMs = 0;
        m_crouching = false;
    }

private:
    bool m_prevLeftSwing = false;
    bool m_prevRightSwing = false;
    int  m_attackPulseFrames = 0;
    int  m_lastAttackHand = 1;
    uint64_t m_lastAttackMs = 0;

    bool m_gripHeld = false;
    uint64_t m_gripHoldStartMs = 0;
    int  m_interactPulseFrames = 0;
    uint64_t m_lastInteractMs = 0;

    bool m_crouching = false;
};

class VRInput {
public:
    bool InstallInputHooks();
    void RemoveInputHooks();

    // Called once per frame on Game Thread inside UGameViewportClient::Draw after OpenXR::BeginFrame()
    void UpdateFrame(HWND gameHwnd, uint32_t hudW, uint32_t hudH);

    // Called from FWindowsViewport::ShowCursor hook
    void SetGameCursorVisible(bool visible);
    bool IsGameCursorVisible() const;

    // Called from FWindowsViewport::GetMousePos/X/Y hooks
    bool GetLaserMousePos(int32_t& outX, int32_t& outY) const;

    // Thread-safe snapshot read by VRRenderer on Render Thread
    LaserRenderState GetLaserRenderState() const;

    // Last VR hand that triggered an attack (0 = left hand, 1 = right hand)
    int GetLastAttackHand() const;

    // True while Right Grip melee stance is actively held in 1st-person VR
    bool IsGripMeleeHeld() const;

private:
    bool m_hooksInstalled = false;
    void* m_xinputGetStateTarget = nullptr;
    void* m_xinputSetStateTarget = nullptr;

    bool m_gameCursorVisible = false;
    bool m_titleScreenLaser = true;
    bool m_laserUserToggled = false;
    int  m_menuLaserHintFrames = 0;
    int  m_activeLaserHand = 1; // 0 = left, 1 = right

    bool m_prevL3R3 = false;
    bool m_prevToggleLaserChord = false;
    bool m_prevToggleFirstPersonChord = false;
    bool m_prevMenuBtn = false;
    bool m_bothGripsHeld = false;
    bool m_bothGripsRecentered = false;
    uint64_t m_bothGripsStartMs = 0;
    VRGestureDetector m_gestures{};

    bool m_laserClickDown = false;
    bool m_loggedFirstLaserClick = false;
    int32_t m_lastSentX = -1;
    int32_t m_lastSentY = -1;
    int32_t m_lastSentMsgX = -1;
    int32_t m_lastSentMsgY = -1;

    bool m_snapReady = true;
    int  m_snapPulseFrames = 0;
    int  m_snapPulseDir = 0;

    mutable bool m_laserMouseActive = false;
    int32_t m_laserMouseX = 0;
    int32_t m_laserMouseY = 0;
};

VRInput& GetVRInput();

} // namespace HatVR
