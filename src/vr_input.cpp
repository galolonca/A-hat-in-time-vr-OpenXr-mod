#include "vr_input.h"
#include "config.h"
#include "logger.h"
#include "openxr_manager.h"
#include "vr_camera.h"

#include <MinHook.h>
#include <Xinput.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace HatVR {

namespace {

VRInput g_vrInput;

using PFN_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using PFN_XInputSetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

PFN_XInputGetState g_origXInputGetState = nullptr;
PFN_XInputSetState g_origXInputSetState = nullptr;

std::mutex g_stateMutex;
XINPUT_GAMEPAD g_virtualGamepad{};
bool g_virtualActive = false;
DWORD g_packetNumber = 1;
LaserRenderState g_laserRender{};

std::atomic<bool> g_gameCursorVisibleAtomic{false};
std::atomic<bool> g_laserMouseActiveAtomic{false};
std::atomic<int32_t> g_laserMouseXAtomic{0};
std::atomic<int32_t> g_laserMouseYAtomic{0};

std::atomic<bool> g_prevRumbleNonZero{false};
std::atomic<uint64_t> g_lastRumbleMs{0};
std::atomic<int> g_lastAttackHand{1};
std::atomic<bool> g_gripMeleeHeld{false};

float ApplyDeadzone(float v, float dz) {
    float a = std::fabs(v);
    if (a <= dz) {
        return 0.0f;
    }
    float scaled = (a - dz) / (1.0f - dz);
    return std::copysign(std::clamp(scaled, 0.0f, 1.0f), v);
}

SHORT FloatToThumb(float v) {
    float c = std::clamp(v, -1.0f, 1.0f);
    return static_cast<SHORT>(std::lround(c * 32767.0f));
}

BYTE FloatToTrigger(float v) {
    return static_cast<BYTE>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

DWORD WINAPI Hook_XInputGetState(DWORD dwUserIndex, XINPUT_STATE* pState) {
    DWORD res = g_origXInputGetState ? g_origXInputGetState(dwUserIndex, pState) : ERROR_DEVICE_NOT_CONNECTED;
    if (dwUserIndex != 0 || !pState) {
        return res;
    }

    XINPUT_GAMEPAD vg{};
    bool active = false;
    DWORD pkt = 0;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        vg = g_virtualGamepad;
        active = g_virtualActive;
        pkt = g_packetNumber;
    }

    if (!active) {
        return res;
    }

    if (res != ERROR_SUCCESS) {
        pState->dwPacketNumber = pkt;
        pState->Gamepad = vg;
        return ERROR_SUCCESS;
    }

    // Merge real Xbox gamepad with VR controller state
    pState->dwPacketNumber += pkt;
    pState->Gamepad.wButtons |= vg.wButtons;
    pState->Gamepad.bLeftTrigger = std::max(pState->Gamepad.bLeftTrigger, vg.bLeftTrigger);
    pState->Gamepad.bRightTrigger = std::max(pState->Gamepad.bRightTrigger, vg.bRightTrigger);
    if (std::abs(vg.sThumbLX) > std::abs(pState->Gamepad.sThumbLX)) pState->Gamepad.sThumbLX = vg.sThumbLX;
    if (std::abs(vg.sThumbLY) > std::abs(pState->Gamepad.sThumbLY)) pState->Gamepad.sThumbLY = vg.sThumbLY;
    if (std::abs(vg.sThumbRX) > std::abs(pState->Gamepad.sThumbRX)) pState->Gamepad.sThumbRX = vg.sThumbRX;
    if (std::abs(vg.sThumbRY) > std::abs(pState->Gamepad.sThumbRY)) pState->Gamepad.sThumbRY = vg.sThumbRY;
    return ERROR_SUCCESS;
}

DWORD WINAPI Hook_XInputSetState(DWORD dwUserIndex, XINPUT_VIBRATION* pVibration) {
    if (dwUserIndex == 0 && pVibration && GetOpenXR().IsInitialized()) {
        const bool nonZero = (pVibration->wLeftMotorSpeed > 0 || pVibration->wRightMotorSpeed > 0);
        const uint64_t now = GetTickCount64();
        const bool wasNonZero = g_prevRumbleNonZero.load();
        if (nonZero || wasNonZero) {
            if (!nonZero || !wasNonZero || (now - g_lastRumbleMs.load()) >= 30) {
                g_lastRumbleMs.store(now);
                g_prevRumbleNonZero.store(nonZero);
                GetOpenXR().ApplyHaptics(0, static_cast<float>(pVibration->wLeftMotorSpeed) / 65535.0f, 50000000LL);
                GetOpenXR().ApplyHaptics(1, static_cast<float>(pVibration->wRightMotorSpeed) / 65535.0f, 50000000LL);
            }
        }
    }
    return g_origXInputSetState ? g_origXInputSetState(dwUserIndex, pVibration) : ERROR_DEVICE_NOT_CONNECTED;
}

} // namespace

VRInput& GetVRInput() {
    return g_vrInput;
}

bool VRInput::InstallInputHooks() {
    if (m_hooksInstalled) {
        return true;
    }

    HMODULE hXInput = GetModuleHandleW(L"xinput1_3.dll");
    if (!hXInput) {
        hXInput = LoadLibraryW(L"xinput1_3.dll");
    }
    if (!hXInput) {
        LOG_WARN("xinput1_3.dll not found; VR controller XInput bridge disabled");
        return false;
    }

    // Resolve by ordinal (2 = XInputGetState, 3 = XInputSetState), matching HatinTimeGame.exe imports
    m_xinputGetStateTarget = reinterpret_cast<void*>(GetProcAddress(hXInput, MAKEINTRESOURCEA(2)));
    m_xinputSetStateTarget = reinterpret_cast<void*>(GetProcAddress(hXInput, MAKEINTRESOURCEA(3)));
    if (!m_xinputGetStateTarget || !m_xinputSetStateTarget) {
        LOG_ERR("Failed to resolve XInput ordinals 2/3 from xinput1_3.dll");
        return false;
    }

    MH_STATUS s1 = MH_CreateHook(m_xinputGetStateTarget, reinterpret_cast<void*>(&Hook_XInputGetState), reinterpret_cast<void**>(&g_origXInputGetState));
    MH_STATUS s2 = MH_CreateHook(m_xinputSetStateTarget, reinterpret_cast<void*>(&Hook_XInputSetState), reinterpret_cast<void**>(&g_origXInputSetState));
    if (s1 == MH_OK) MH_EnableHook(m_xinputGetStateTarget);
    if (s2 == MH_OK) MH_EnableHook(m_xinputSetStateTarget);

    m_hooksInstalled = (s1 == MH_OK && s2 == MH_OK);
    LOG_INFO("XInput hooks installed: GetState=%p (%d), SetState=%p (%d)",
        m_xinputGetStateTarget, static_cast<int>(s1),
        m_xinputSetStateTarget, static_cast<int>(s2));
    return m_hooksInstalled;
}

void VRInput::RemoveInputHooks() {
    if (m_xinputGetStateTarget) {
        MH_DisableHook(m_xinputGetStateTarget);
        MH_RemoveHook(m_xinputGetStateTarget);
        m_xinputGetStateTarget = nullptr;
    }
    if (m_xinputSetStateTarget) {
        MH_DisableHook(m_xinputSetStateTarget);
        MH_RemoveHook(m_xinputSetStateTarget);
        m_xinputSetStateTarget = nullptr;
    }
    m_hooksInstalled = false;
}

void VRInput::SetGameCursorVisible(bool visible) {
    m_gameCursorVisible = visible;
    g_gameCursorVisibleAtomic.store(visible);
}

bool VRInput::IsGameCursorVisible() const {
    return g_gameCursorVisibleAtomic.load();
}

bool VRInput::GetLaserMousePos(int32_t& outX, int32_t& outY) const {
    if (!g_laserMouseActiveAtomic.load()) {
        return false;
    }
    outX = g_laserMouseXAtomic.load();
    outY = g_laserMouseYAtomic.load();
    return true;
}

LaserRenderState VRInput::GetLaserRenderState() const {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    return g_laserRender;
}

int VRInput::GetLastAttackHand() const {
    return g_lastAttackHand.load(std::memory_order_relaxed);
}

bool VRInput::IsGripMeleeHeld() const {
    return g_gripMeleeHeld.load(std::memory_order_relaxed);
}

void VRInput::UpdateFrame(HWND gameHwnd, uint32_t hudW, uint32_t hudH) {
    auto& oxr = GetOpenXR();
    auto& cfg = GetConfig();
    const auto& cs = oxr.GetControllerState();
    const auto& hudQuad = oxr.GetCurrentHudQuad();

    if (GetCamera().ConsumeLaserToggleHotkey()) {
        m_laserUserToggled = !m_laserUserToggled;
        LOG_INFO("UI laser user toggle -> %d", m_laserUserToggled);
    }

    if (!cs.Active) {
        LaserRenderState empty{};
        g_gripMeleeHeld.store(false, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_virtualActive = false;
        g_virtualGamepad = {};
        g_laserRender = empty;
        g_laserMouseActiveAtomic.store(false);
        if (m_laserClickDown && gameHwnd && IsWindow(gameHwnd) && m_lastSentMsgX >= 0 && m_lastSentMsgY >= 0) {
            PostMessageW(gameHwnd, WM_LBUTTONUP, 0, MAKELPARAM(m_lastSentMsgX, m_lastSentMsgY));
            m_laserClickDown = false;
        }
        return;
    }

    // 1. Recenter chords: L3+R3 OR hold Left Grip + Right Grip for 0.5s
    const bool l3r3 = cs.Hand[0].StickClick && cs.Hand[1].StickClick;
    if (l3r3 && !m_prevL3R3) {
        GetCamera().RequestRecenter();
        oxr.ApplyHaptics(0, 0.6f, 80000000LL);
        oxr.ApplyHaptics(1, 0.6f, 80000000LL);
        LOG_INFO("VR recenter triggered by L3+R3");
    }
    m_prevL3R3 = l3r3;

    const bool bothGrips = (cs.Hand[0].Squeeze > 0.7f && cs.Hand[1].Squeeze > 0.7f);
    if (bothGrips) {
        if (!m_bothGripsHeld) {
            m_bothGripsHeld = true;
            m_bothGripsRecentered = false;
            m_bothGripsStartMs = GetTickCount64();
        } else if (!m_bothGripsRecentered && (GetTickCount64() - m_bothGripsStartMs) >= 500) {
            m_bothGripsRecentered = true;
            GetCamera().RequestRecenter();
            oxr.ApplyHaptics(0, 0.9f, 120000000LL);
            oxr.ApplyHaptics(1, 0.9f, 120000000LL);
            LOG_INFO("VR recenter triggered by hold L-Grip + R-Grip");
        }
    } else {
        m_bothGripsHeld = false;
        m_bothGripsRecentered = false;
    }

    // 2. Laser toggle chord (L-Grip + Y), 1st-Person toggle chord (L-Grip + X), & Menu hint
    const bool toggleLaserChord = (cs.Hand[0].Squeeze > 0.7f && cs.Y);
    if (toggleLaserChord && !m_prevToggleLaserChord) {
        m_laserUserToggled = !m_laserUserToggled;
        oxr.ApplyHaptics(0, 0.35f, 35000000LL);
        LOG_INFO("UI laser toggled by L-Grip+Y -> %d", m_laserUserToggled);
    }
    m_prevToggleLaserChord = toggleLaserChord;

    const bool toggleFpChord = (cs.Hand[0].Squeeze > 0.7f && cs.X);
    if (toggleFpChord && !m_prevToggleFirstPersonChord) {
        GetCamera().ToggleFirstPersonMode();
        if (cfg.GestureHaptics) {
            oxr.ApplyHaptics(0, 0.50f, 40000000LL);
        }
    }
    m_prevToggleFirstPersonChord = toggleFpChord;

    if (cs.Menu && !m_prevMenuBtn) {
        m_menuLaserHintFrames = 600;
    }
    m_prevMenuBtn = cs.Menu;

    if (m_menuLaserHintFrames > 0) {
        --m_menuLaserHintFrames;
    }

    // Auto-clear title-screen laser once player moves left stick with no game cursor visible
    const bool cursorVis = IsGameCursorVisible();
    if (!cursorVis && (std::fabs(cs.Hand[0].StickX) > 0.35f || std::fabs(cs.Hand[0].StickY) > 0.35f)) {
        m_titleScreenLaser = false;
    }

    // 3. Laser visibility
    bool laserEnabled = false;
    if (_wcsicmp(cfg.LaserMode.c_str(), L"off") == 0) {
        laserEnabled = false;
    } else if (_wcsicmp(cfg.LaserMode.c_str(), L"always") == 0) {
        laserEnabled = cs.Hand[0].AimValid || cs.Hand[1].AimValid;
    } else {
        // auto
        laserEnabled = (cursorVis || m_laserUserToggled || m_titleScreenLaser || m_menuLaserHintFrames > 0) &&
                       (cs.Hand[0].AimValid || cs.Hand[1].AimValid);
    }

    // 4. Ray-HUD intersection for both hands
    LaserRenderState lrs{};
    bool hit[2]{false, false};
    float hitU[2]{}, hitV[2]{}, hitDist[2]{};
    XrVector3f hitPt[2]{};

    if (laserEnabled && cfg.HudEnabled && oxr.GetFrameState().ViewsValid) {
        for (int h = 0; h < 2; ++h) {
            if (!cs.Hand[h].AimValid) continue;
            hit[h] = IntersectRayWithHudQuad(cs.Hand[h].AimPose, hudQuad, hitU[h], hitV[h], hitDist[h], hitPt[h]);
        }

        // Prefer active hand; switch if other hand pulls trigger or is the only one hitting
        int other = 1 - m_activeLaserHand;
        if (!hit[m_activeLaserHand] && hit[other]) {
            m_activeLaserHand = other;
        } else if (hit[other] && cs.Hand[other].Trigger > 0.65f && cs.Hand[m_activeLaserHand].Trigger <= 0.45f) {
            m_activeLaserHand = other;
        }

        for (int h = 0; h < 2; ++h) {
            if (!cs.Hand[h].AimValid) continue;
            lrs.Beam[h].DrawBeam = true;
            lrs.Beam[h].Start = cs.Hand[h].AimPose.position;
            lrs.Beam[h].Pressed = (cs.Hand[h].Trigger > 0.65f);
            if (hit[h]) {
                lrs.Beam[h].End = hitPt[h];
            } else {
                const XrVector3f dir = RotateXrVecByQuat(cs.Hand[h].AimPose.orientation, {0.0f, 0.0f, -2.5f});
                lrs.Beam[h].End = {
                    lrs.Beam[h].Start.x + dir.x,
                    lrs.Beam[h].Start.y + dir.y,
                    lrs.Beam[h].Start.z + dir.z
                };
            }
        }

        if (hit[m_activeLaserHand]) {
            lrs.CursorVisible = true;
            lrs.CursorU = hitU[m_activeLaserHand];
            lrs.CursorV = hitV[m_activeLaserHand];
            lrs.CursorPressed = (cs.Hand[m_activeLaserHand].Trigger > 0.65f);
        }
    }

    // 5. Mouse hover / click injection into UE3 viewport
    bool suppressTrigger[2]{false, false};
    if (lrs.CursorVisible && gameHwnd && IsWindow(gameHwnd) && hudW > 0 && hudH > 0) {
        int32_t vx = 0, vy = 0;
        MapHudUvToPixel(lrs.CursorU, lrs.CursorV, hudW, hudH, vx, vy);

        int32_t msgX = vx;
        int32_t msgY = vy;
        RECT rc{};
        if (GetClientRect(gameHwnd, &rc)) {
            const uint32_t cw = (rc.right > rc.left) ? static_cast<uint32_t>(rc.right - rc.left) : 0;
            const uint32_t ch = (rc.bottom > rc.top) ? static_cast<uint32_t>(rc.bottom - rc.top) : 0;
            if (cw > 0 && ch > 0) {
                MapHudUvToPixel(lrs.CursorU, lrs.CursorV, cw, ch, msgX, msgY);
            }
        }

        m_laserMouseX = vx;
        m_laserMouseY = vy;
        m_laserMouseActive = true;
        g_laserMouseXAtomic.store(vx);
        g_laserMouseYAtomic.store(vy);
        g_laserMouseActiveAtomic.store(true);

        const float trig = cs.Hand[m_activeLaserHand].Trigger;
        suppressTrigger[m_activeLaserHand] = true;

        if (std::abs(vx - m_lastSentX) >= 1 || std::abs(vy - m_lastSentY) >= 1 ||
            std::abs(msgX - m_lastSentMsgX) >= 1 || std::abs(msgY - m_lastSentMsgY) >= 1) {
            m_lastSentX = vx;
            m_lastSentY = vy;
            m_lastSentMsgX = msgX;
            m_lastSentMsgY = msgY;
            PostMessageW(gameHwnd, WM_MOUSEMOVE, m_laserClickDown ? MK_LBUTTON : 0, MAKELPARAM(msgX, msgY));
        }

        if (!m_laserClickDown && trig > 0.65f) {
            const bool wasFg = (GetForegroundWindow() == gameHwnd);
            if (!wasFg) {
                SetForegroundWindow(gameHwnd);
            }
            m_laserClickDown = true;
            m_lastSentMsgX = msgX;
            m_lastSentMsgY = msgY;
            PostMessageW(gameHwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(msgX, msgY));
            oxr.ApplyHaptics(m_activeLaserHand, 0.4f, 30000000LL);
            if (!m_loggedFirstLaserClick) {
                m_loggedFirstLaserClick = true;
                LOG_INFO("First laser click: hud=(%d,%d)/%ux%u uv=(%.3f,%.3f) client=(%d,%d) fg=%d",
                    vx, vy, hudW, hudH, lrs.CursorU, lrs.CursorV, msgX, msgY, wasFg ? 1 : 0);
            }
        } else if (m_laserClickDown && trig < 0.45f) {
            m_laserClickDown = false;
            PostMessageW(gameHwnd, WM_LBUTTONUP, 0, MAKELPARAM(msgX, msgY));
        }
    } else {
        m_laserMouseActive = false;
        g_laserMouseActiveAtomic.store(false);
        if (m_laserClickDown && gameHwnd && IsWindow(gameHwnd) && m_lastSentMsgX >= 0 && m_lastSentMsgY >= 0) {
            PostMessageW(gameHwnd, WM_LBUTTONUP, 0, MAKELPARAM(m_lastSentMsgX, m_lastSentMsgY));
            m_laserClickDown = false;
        }
    }

    // 6. Build virtual XINPUT_GAMEPAD
    const bool isFP = GetCamera().IsFirstPersonActiveThisFrame();
    const auto& rec = GetCamera().GetRecenterState();

    XINPUT_GAMEPAD gp{};
    const float lx = ApplyDeadzone(cs.Hand[0].StickX, 0.10f);
    const float ly = ApplyDeadzone(cs.Hand[0].StickY, 0.10f);
    float moveLx = lx;
    float moveLy = ly;
    if (isFP && cfg.HeadOrientedMovement && !laserEnabled && !cursorVis &&
        oxr.GetFrameState().ViewsValid && rec.HasRecentered) {
        RotateStickByHeadYaw(
            lx, ly,
            ExtractXrYawRad(oxr.GetFrameState().HeadPose.orientation),
            rec.YawRad,
            moveLx, moveLy);
    }
    gp.sThumbLX = FloatToThumb(moveLx);
    gp.sThumbLY = FloatToThumb(moveLy);

    const float rx = ApplyDeadzone(cs.Hand[1].StickX, 0.10f);
    const float ry = ApplyDeadzone(cs.Hand[1].StickY, 0.10f);

    const bool gripDpadActive = cfg.GripDpad && (cs.Hand[0].Squeeze > 0.7f) && !bothGrips;
    if (gripDpadActive) {
        if (ry > 0.5f)  gp.wButtons |= XINPUT_GAMEPAD_DPAD_UP;
        if (ry < -0.5f) gp.wButtons |= XINPUT_GAMEPAD_DPAD_DOWN;
        if (rx < -0.5f) gp.wButtons |= XINPUT_GAMEPAD_DPAD_LEFT;
        if (rx > 0.5f)  gp.wButtons |= XINPUT_GAMEPAD_DPAD_RIGHT;
    } else if (cfg.SnapTurnAngle > 0.0f) {
        if (m_snapReady && std::fabs(cs.Hand[1].StickX) > 0.7f) {
            m_snapReady = false;
            m_snapPulseDir = (cs.Hand[1].StickX > 0.0f) ? 1 : -1;
            m_snapPulseFrames = std::clamp(static_cast<int>(std::lround(cfg.SnapTurnAngle / 10.0f)), 2, 8);
        } else if (std::fabs(cs.Hand[1].StickX) < 0.4f) {
            m_snapReady = true;
        }
        if (m_snapPulseFrames > 0) {
            gp.sThumbRX = static_cast<SHORT>(m_snapPulseDir * 32767);
            --m_snapPulseFrames;
        }
        gp.sThumbRY = FloatToThumb(ry);
    } else {
        gp.sThumbRX = FloatToThumb(rx);
        gp.sThumbRY = FloatToThumb(ry);
    }

    if (cs.A) gp.wButtons |= XINPUT_GAMEPAD_A;
    if (cs.B) gp.wButtons |= XINPUT_GAMEPAD_B;
    if (cs.X && cs.Hand[0].Squeeze <= 0.7f) gp.wButtons |= XINPUT_GAMEPAD_X;
    if (cs.Y && cs.Hand[0].Squeeze <= 0.7f) gp.wButtons |= XINPUT_GAMEPAD_Y;
    if (cs.Menu) gp.wButtons |= XINPUT_GAMEPAD_START;

    if (!l3r3) {
        if (cs.Hand[0].StickClick) gp.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;
        if (cs.Hand[1].StickClick) gp.wButtons |= XINPUT_GAMEPAD_RIGHT_THUMB;
    }
    if (!bothGrips) {
        if (cs.Hand[0].Squeeze > 0.5f) gp.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
        if (!(isFP && cfg.MotionGesturesEnabled && (cfg.GripToAttack || cfg.GripGrabEnabled)) && cs.Hand[1].Squeeze > 0.5f) {
            gp.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        }
    }

    if (!suppressTrigger[0]) gp.bLeftTrigger = FloatToTrigger(cs.Hand[0].Trigger);
    if (!suppressTrigger[1]) gp.bRightTrigger = FloatToTrigger(cs.Hand[1].Trigger);

    // 7. VR motion gestures (swing-to-attack, grip-to-grab/throw, physical crouch)
    auto vecSpeed = [](const XrVector3f& v) -> float {
        return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    };
    const float leftSpeed = cs.Hand[0].LinearVelValid ? vecSpeed(cs.Hand[0].LinearVelocity) : 0.0f;
    const float rightSpeed = cs.Hand[1].LinearVelValid ? vecSpeed(cs.Hand[1].LinearVelocity) : 0.0f;
    const float headRelY = rec.HasRecentered ? (oxr.GetFrameState().HeadPose.position.y - rec.Position.y) : 0.0f;

    VRGestureConfig gcfg{};
    gcfg.MotionGesturesEnabled = cfg.MotionGesturesEnabled;
    gcfg.SwingAttackEnabled = cfg.SwingAttackEnabled;
    gcfg.SwingBothHands = cfg.SwingBothHands;
    gcfg.SwingAttackVelocity = cfg.SwingAttackVelocity;
    gcfg.GripToAttack = cfg.GripToAttack;
    gcfg.GripStrikeVelocity = cfg.GripStrikeVelocity;
    gcfg.FirstPersonActive = isFP;
    gcfg.GripGrabEnabled = cfg.GripGrabEnabled && !(isFP && cfg.GripToAttack);
    gcfg.ThrowVelocity = cfg.ThrowVelocity;
    gcfg.PhysicalCrouchEnabled = cfg.PhysicalCrouchEnabled && rec.HasRecentered;
    gcfg.PhysicalCrouchDropMeters = cfg.PhysicalCrouchDropMeters;

    const VRGestureOutput gout = m_gestures.Update(
        GetTickCount64(),
        leftSpeed,
        rightSpeed,
        cs.Hand[1].Squeeze,
        bothGrips,
        headRelY,
        lrs.CursorVisible || laserEnabled,
        gcfg);

    g_gripMeleeHeld.store(
        isFP && cfg.MotionGesturesEnabled && cfg.GripToAttack && gout.HoldWeaponReady,
        std::memory_order_relaxed);

    const bool directXPressed = (cs.X && cs.Hand[0].Squeeze <= 0.7f);
    if (gout.AttackHapticEvent) {
        g_lastAttackHand.store(gout.AttackHand, std::memory_order_relaxed);
    } else if (directXPressed) {
        g_lastAttackHand.store((leftSpeed > rightSpeed + 0.3f) ? 0 : 1, std::memory_order_relaxed);
    }

    if (gout.PulseAttack) {
        gp.wButtons |= XINPUT_GAMEPAD_X;
    }
    if (gout.PulseInteract) {
        gp.wButtons |= XINPUT_GAMEPAD_B;
    }
    if (gout.HoldCrouch) {
        gp.bRightTrigger = 255;
    }
    if (cfg.GestureHaptics) {
        if (gout.AttackHapticEvent) {
            oxr.ApplyHaptics(gout.AttackHand, 0.70f, 55000000LL);
        }
        if (gout.GrabHapticEvent) {
            oxr.ApplyHaptics(1, 0.45f, 35000000LL);
        }
        if (gout.ThrowHapticEvent) {
            oxr.ApplyHaptics(1, 0.65f, 50000000LL);
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        if (!g_virtualActive || std::memcmp(&g_virtualGamepad, &gp, sizeof(gp)) != 0) {
            g_virtualGamepad = gp;
            g_virtualActive = true;
            ++g_packetNumber;
        }
        g_laserRender = lrs;
    }
}

} // namespace HatVR
