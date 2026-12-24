#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "config.h"
#include "d3d12_shaders.h"
#include "vr_camera.h"
#include "vr_ik.h"
#include "vr_input.h"
#include "vr_math.h"
#include "vr_net.h"

using namespace HatVR;

namespace {

int g_failures = 0;

void ExpectNear(float actual, float expected, float eps, const char* msg) {
    if (std::fabs(actual - expected) > eps) {
        std::printf("FAIL: %s (actual=%.6f, expected=%.6f, diff=%.6f)\n",
            msg, actual, expected, std::fabs(actual - expected));
        ++g_failures;
    }
}

void ExpectTrue(bool cond, const char* msg) {
    if (!cond) {
        std::printf("FAIL: %s\n", msg);
        ++g_failures;
    }
}

struct Vec4 { float x, y, z, w; };

Vec4 MulRowVecMat(const Vec4& v, const FMatrix& m) {
    Vec4 r{};
    r.x = v.x * m.M[0][0] + v.y * m.M[1][0] + v.z * m.M[2][0] + v.w * m.M[3][0];
    r.y = v.x * m.M[0][1] + v.y * m.M[1][1] + v.z * m.M[2][1] + v.w * m.M[3][1];
    r.z = v.x * m.M[0][2] + v.y * m.M[1][2] + v.z * m.M[2][2] + v.w * m.M[3][2];
    r.w = v.x * m.M[0][3] + v.y * m.M[1][3] + v.z * m.M[2][3] + v.w * m.M[3][3];
    return r;
}

XrQuaternionf QuatAxisAngle(float ax, float ay, float az, float angleRad) {
    float half = angleRad * 0.5f;
    float s = std::sin(half);
    return {ax * s, ay * s, az * s, std::cos(half)};
}

void TestAlignment() {
    static_assert(sizeof(FMatrix) == 64, "FMatrix size");
    static_assert(alignof(FMatrix) == 16, "FMatrix align");
    FMatrix m{};
    ExpectTrue((reinterpret_cast<uintptr_t>(&m) % 16) == 0, "FMatrix stack alignment == 16");
}

void TestIdentityRoundTrip() {
    VRConfig cfg{};
    cfg.WorldScale = 75.0f;
    cfg.PitchFollowScale = 0.0f;

    AnchorPose anchor{{100.0f, -200.0f, 300.0f}, 0.0f, 0.0f};
    XrPosef xrPose{{0, 0, 0, 1}, {0, 0, 0}};
    RecenterState rec{};

    FMatrix vm = BuildUE3EyeViewMatrix(anchor, xrPose, rec, cfg);
    Vec4 pAhead = MulRowVecMat({200.0f, -200.0f, 300.0f, 1.0f}, vm);
    ExpectNear(pAhead.x, 0.0f, 1e-4f, "Identity ahead X");
    ExpectNear(pAhead.y, 0.0f, 1e-4f, "Identity ahead Y");
    ExpectNear(pAhead.z, 100.0f, 1e-4f, "Identity ahead Z");

    Vec4 pRight = MulRowVecMat({100.0f, -150.0f, 300.0f, 1.0f}, vm);
    ExpectNear(pRight.x, 50.0f, 1e-4f, "Identity right X");
    ExpectNear(pRight.y, 0.0f, 1e-4f, "Identity right Y");
    ExpectNear(pRight.z, 0.0f, 1e-4f, "Identity right Z");

    Vec4 pUp = MulRowVecMat({100.0f, -200.0f, 325.0f, 1.0f}, vm);
    ExpectNear(pUp.x, 0.0f, 1e-4f, "Identity up X");
    ExpectNear(pUp.y, 25.0f, 1e-4f, "Identity up Y");
    ExpectNear(pUp.z, 0.0f, 1e-4f, "Identity up Z");

    FVector outPos{};
    float outYaw = 0.0f, outPitch = 0.0f;
    ExtractAnchorFromUE3ViewMatrix(vm, outPos, outYaw, outPitch);
    ExpectNear(outPos.X, 100.0f, 1e-4f, "RoundTrip pos X");
    ExpectNear(outPos.Y, -200.0f, 1e-4f, "RoundTrip pos Y");
    ExpectNear(outPos.Z, 300.0f, 1e-4f, "RoundTrip pos Z");
    ExpectNear(outYaw, 0.0f, 1e-4f, "RoundTrip yaw");
    ExpectNear(outPitch, 0.0f, 1e-4f, "RoundTrip pitch");
}

void TestYawPitchDecoupleAndExtract() {
    VRConfig cfg{};
    cfg.WorldScale = 75.0f;
    cfg.PitchFollowScale = 0.0f;

    const float anchorYaw = 1.0f;
    const float anchorPitch = -0.5f;
    AnchorPose anchor{{10.0f, 20.0f, 30.0f}, anchorYaw, anchorPitch};
    XrPosef xrPose{{0, 0, 0, 1}, {0, 0, 0}};
    RecenterState rec{};

    FMatrix vmLevel = BuildUE3EyeViewMatrix(anchor, xrPose, rec, cfg);
    FVector outPos{};
    float outYaw = 0.0f, outPitch = 0.0f;
    ExtractAnchorFromUE3ViewMatrix(vmLevel, outPos, outYaw, outPitch);
    ExpectNear(outPos.X, 10.0f, 1e-4f, "LevelHorizon pos X");
    ExpectNear(outPos.Y, 20.0f, 1e-4f, "LevelHorizon pos Y");
    ExpectNear(outPos.Z, 30.0f, 1e-4f, "LevelHorizon pos Z");
    ExpectNear(outYaw, anchorYaw, 1e-4f, "LevelHorizon yaw");
    ExpectNear(outPitch, 0.0f, 1e-4f, "LevelHorizon pitch == 0");

    cfg.PitchFollowScale = 1.0f;
    FMatrix vmFollow = BuildUE3EyeViewMatrix(anchor, xrPose, rec, cfg);
    ExtractAnchorFromUE3ViewMatrix(vmFollow, outPos, outYaw, outPitch);
    ExpectNear(outYaw, anchorYaw, 1e-4f, "PitchFollow yaw");
    ExpectNear(outPitch, anchorPitch, 1e-4f, "PitchFollow pitch");
}

void TestStereoTranslationAndHeadRotation() {
    VRConfig cfg{};
    cfg.WorldScale = 100.0f;
    cfg.PitchFollowScale = 0.0f;
    AnchorPose anchor{{0.0f, 0.0f, 0.0f}, 0.0f, 0.0f};
    RecenterState rec{};

    XrPosef xrPose{{0, 0, 0, 1}, {0.5f, 0.2f, -0.3f}};
    FMatrix vm = BuildUE3EyeViewMatrix(anchor, xrPose, rec, cfg);
    FVector outPos{};
    float outYaw = 0.0f, outPitch = 0.0f;
    ExtractAnchorFromUE3ViewMatrix(vm, outPos, outYaw, outPitch);
    ExpectNear(outPos.X, 30.0f, 1e-4f, "Translation UE3 fwd (+X)");
    ExpectNear(outPos.Y, 50.0f, 1e-4f, "Translation UE3 right (+Y)");
    ExpectNear(outPos.Z, 20.0f, 1e-4f, "Translation UE3 up (+Z)");

    XrPosef xrLeft{QuatAxisAngle(0.0f, 1.0f, 0.0f, 1.57079632679f), {0, 0, 0}};
    FMatrix vmLeft = BuildUE3EyeViewMatrix(anchor, xrLeft, rec, cfg);
    ExtractAnchorFromUE3ViewMatrix(vmLeft, outPos, outYaw, outPitch);
    ExpectNear(outYaw, -1.57079632679f, 1e-4f, "Turn head left -> UE3 yaw -pi/2");

    RecenterState rec2{};
    rec2.Position = xrPose.position;
    rec2.YawRad = ExtractXrYawRad(xrLeft.orientation);
    rec2.HasRecentered = true;
    XrPosef combined{xrLeft.orientation, xrPose.position};
    FMatrix vmRec = BuildUE3EyeViewMatrix(anchor, combined, rec2, cfg);
    ExtractAnchorFromUE3ViewMatrix(vmRec, outPos, outYaw, outPitch);
    ExpectNear(outPos.X, 0.0f, 1e-4f, "Recenter pos X");
    ExpectNear(outPos.Y, 0.0f, 1e-4f, "Recenter pos Y");
    ExpectNear(outPos.Z, 0.0f, 1e-4f, "Recenter pos Z");
    ExpectNear(outYaw, 0.0f, 1e-4f, "Recenter yaw");
    ExpectNear(outPitch, 0.0f, 1e-4f, "Recenter pitch");

    XrPosef xrUp{QuatAxisAngle(1.0f, 0.0f, 0.0f, 0.5235987756f), {0, 0, 0}};
    FMatrix vmUp = BuildUE3EyeViewMatrix(anchor, xrUp, rec, cfg);
    ExtractAnchorFromUE3ViewMatrix(vmUp, outPos, outYaw, outPitch);
    ExpectNear(outPitch, 0.5235987756f, 1e-4f, "Look up -> UE3 pitch +30 deg");
}

void TestProjectionMatrix() {
    XrFovf fov{-0.85f, 0.72f, 0.80f, -0.78f};
    const float nearZ = 10.0f;
    FMatrix proj = BuildUE3ProjectionMatrix(fov, nearZ);

    const float zTest = 100.0f;
    const float xL = zTest * std::tan(fov.angleLeft);
    const float xR = zTest * std::tan(fov.angleRight);
    const float yU = zTest * std::tan(fov.angleUp);
    const float yD = zTest * std::tan(fov.angleDown);

    auto ndc = [&](float x, float y, float z) -> Vec4 {
        Vec4 c = MulRowVecMat({x, y, z, 1.0f}, proj);
        return {c.x / c.w, c.y / c.w, c.z / c.w, c.w};
    };

    ExpectNear(ndc(xL, yU, zTest).x, -1.0f, 1e-4f, "Proj TL x == -1");
    ExpectNear(ndc(xL, yU, zTest).y,  1.0f, 1e-4f, "Proj TL y == +1");
    ExpectNear(ndc(xR, yD, zTest).x,  1.0f, 1e-4f, "Proj BR x == +1");
    ExpectNear(ndc(xR, yD, zTest).y, -1.0f, 1e-4f, "Proj BR y == -1");
    ExpectNear(ndc(0.0f, 0.0f, nearZ).z, 0.0f, 1e-4f, "Proj near plane z == 0");
    ExpectNear(ndc(0.0f, 0.0f, 1.0e7f).z, 0.999f, 1e-4f, "Proj inf plane z == 0.999");
}

void TestXrPitchAndYawPitchQuat() {
    constexpr float kDeg = 3.14159265359f / 180.0f;
    const float yaws[] = {0.0f, 90.0f * kDeg, -90.0f * kDeg};
    const float pitches[] = {0.0f, 30.0f * kDeg, -30.0f * kDeg};

    for (float y : yaws) {
        for (float p : pitches) {
            XrQuaternionf q = QuatFromYawPitchXr(y, p);
            ExpectNear(ExtractXrYawRad(q), y, 1e-4f, "QuatFromYawPitchXr yaw roundtrip");
            ExpectNear(ExtractXrPitchRad(q), p, 1e-4f, "QuatFromYawPitchXr pitch roundtrip");
            // Zero roll check: right vector has y == 0
            XrVector3f right = RotateXrVecByQuat(q, {1.0f, 0.0f, 0.0f});
            ExpectNear(right.y, 0.0f, 1e-4f, "QuatFromYawPitchXr zero roll (right.y == 0)");
        }
    }
}

void TestHudQuadAndRayIntersection() {
    constexpr float kDeg = 3.14159265359f / 180.0f;
    XrPosef head{{0, 0, 0, 1}, {0, 1.5f, 0}};
    RecenterState anchor{{0, 1.5f, 0}, 0.0f, 0.0f, true};

    // Level HUD at z = -2.0, width = 2.0, height = 1.0
    HudQuadTransform q = ComputeHudQuadTransform(head, anchor, 2.0f, 2.0f, 0.5f, false, true);
    ExpectNear(q.Pose.position.x, 0.0f, 1e-4f, "HUD level X");
    ExpectNear(q.Pose.position.y, 1.5f, 1e-4f, "HUD level Y");
    ExpectNear(q.Pose.position.z, -2.0f, 1e-4f, "HUD level Z");

    // Center hit from origin
    float u = 0, v = 0, dist = 0;
    XrVector3f hit{};
    XrPosef aimCenter{{0, 0, 0, 1}, {0, 1.5f, 0}};
    ExpectTrue(IntersectRayWithHudQuad(aimCenter, q, u, v, dist, hit), "Center ray hits HUD");
    ExpectNear(u, 0.5f, 1e-4f, "Center hit u == 0.5");
    ExpectNear(v, 0.5f, 1e-4f, "Center hit v == 0.5");
    ExpectNear(dist, 2.0f, 1e-4f, "Center hit dist == 2.0");

    // Corner hits (top-left: x=-0.99, y=1.5+0.49; bottom-right: x=+0.99, y=1.5-0.49)
    XrPosef aimTL{{0, 0, 0, 1}, {-0.99f, 1.99f, 0}};
    ExpectTrue(IntersectRayWithHudQuad(aimTL, q, u, v, dist, hit), "TL ray hits HUD");
    ExpectNear(u, 0.005f, 1e-3f, "TL hit u");
    ExpectNear(v, 0.01f, 1e-3f, "TL hit v");

    XrPosef aimBR{{0, 0, 0, 1}, {0.99f, 1.01f, 0}};
    ExpectTrue(IntersectRayWithHudQuad(aimBR, q, u, v, dist, hit), "BR ray hits HUD");
    ExpectNear(u, 0.995f, 1e-3f, "BR hit u");
    ExpectNear(v, 0.99f, 1e-3f, "BR hit v");

    // Miss outside quad
    XrPosef aimOut{{0, 0, 0, 1}, {2.0f, 1.5f, 0}};
    ExpectTrue(!IntersectRayWithHudQuad(aimOut, q, u, v, dist, hit), "Outside ray misses HUD");

    // Miss behind ray (pointing +Z away from quad)
    XrPosef aimBack{QuatAxisAngle(0, 1, 0, 180.0f * kDeg), {0, 1.5f, 0}};
    ExpectTrue(!IntersectRayWithHudQuad(aimBack, q, u, v, dist, hit), "Backward ray misses HUD");

    // Gaze-aligned rotated HUD (yaw +45 deg, pitch +20 deg)
    RecenterState rotAnchor{{1.0f, 1.2f, -0.5f}, 45.0f * kDeg, 20.0f * kDeg, true};
    HudQuadTransform qr = ComputeHudQuadTransform(head, rotAnchor, 1.8f, 2.0f, 1.0f, false, true);
    XrPosef aimRot{QuatFromYawPitchXr(45.0f * kDeg, 20.0f * kDeg), {1.0f, 1.2f, -0.5f}};
    ExpectTrue(IntersectRayWithHudQuad(aimRot, qr, u, v, dist, hit), "Rotated gaze ray hits rotated HUD");
    ExpectNear(u, 0.5f, 1e-4f, "Rotated center u");
    ExpectNear(v, 0.5f, 1e-4f, "Rotated center v");
    ExpectNear(dist, 1.8f, 1e-4f, "Rotated dist");

    // Pitch clamping (+60 deg -> clamped to +35 deg)
    RecenterState steepAnchor{{0, 0, 0}, 0.0f, 60.0f * kDeg, true};
    HudQuadTransform qClamped = ComputeHudQuadTransform(head, steepAnchor, 2.0f, 2.0f, 1.0f, false, true);
    ExpectNear(ExtractXrPitchRad(qClamped.Pose.orientation), 35.0f * kDeg, 1e-3f, "HUD pitch clamped to +35 deg");

    // Pitch disabled
    HudQuadTransform qFlat = ComputeHudQuadTransform(head, steepAnchor, 2.0f, 2.0f, 1.0f, false, false);
    ExpectNear(ExtractXrPitchRad(qFlat.Pose.orientation), 0.0f, 1e-4f, "HUD alignPitch=false keeps pitch 0");
}

void TestHudCanvasSizingAndHitboxMapping() {
    uint32_t w = 0, h = 0;

    ComputeHudCanvasSize(2112, 2112, 16.0f / 9.0f, w, h);
    ExpectTrue(w == 2112 && h == 1188, "2112x2112 @ 16:9 -> 2112x1188");

    ComputeHudCanvasSize(2064, 2208, 16.0f / 9.0f, w, h);
    ExpectTrue(w == 2064 && h == 1162 && (h % 2) == 0, "2064x2208 @ 16:9 -> 2064x1162 (even)");

    ComputeHudCanvasSize(1920, 1080, 16.0f / 9.0f, w, h);
    ExpectTrue(w == 1920 && h == 1080, "1920x1080 @ 16:9 -> unchanged");

    ComputeHudCanvasSize(2112, 2112, 0.0f, w, h);
    ExpectTrue(w == 2112 && h == 2112, "HudAspect=0 keeps raw backbuffer size");

    int32_t px = -1, py = -1;
    MapHudUvToPixel(0.0f, 0.0f, 2112, 1188, px, py);
    ExpectTrue(px == 0 && py == 0, "UV (0,0) -> (0,0)");
    MapHudUvToPixel(1.0f, 1.0f, 2112, 1188, px, py);
    ExpectTrue(px == 2111 && py == 1187, "UV (1,1) -> (2111,1187)");
    MapHudUvToPixel(0.5f, 0.5f, 2112, 1188, px, py);
    ExpectTrue(px == 1056 && py == 594, "UV (0.5,0.5) -> (1056,594)");

    // Round-trip raycast onto 16:9 HUD quad (2112x1188)
    XrPosef head{{0, 0, 0, 1}, {0, 1.5f, 0}};
    RecenterState anchor{{0, 1.5f, 0}, 0.0f, 0.0f, true};
    HudQuadTransform quad = ComputeHudQuadTransform(head, anchor, 2.0f, 2.0f, 1188.0f / 2112.0f, false, true);
    ExpectNear(quad.Height, 1.125f, 1e-4f, "16:9 HUD quad height == 1.125m for 2.0m width");

    float u = 0.0f, v = 0.0f, dist = 0.0f;
    XrVector3f hit{};
    XrPosef aimCenter{{0, 0, 0, 1}, {0.0f, 1.5f, 0.0f}};
    ExpectTrue(IntersectRayWithHudQuad(aimCenter, quad, u, v, dist, hit), "16:9 center ray hit");
    MapHudUvToPixel(u, v, 2112, 1188, px, py);
    ExpectTrue(px == 1056 && py == 594, "16:9 center ray -> (1056,594)");

    // Target UV (0.75, 0.25) -> local x = +0.5m, local y = +0.28125m -> world (0.5, 1.78125, 0)
    XrPosef aimCorner{{0, 0, 0, 1}, {0.5f, 1.5f + 0.28125f, 0.0f}};
    ExpectTrue(IntersectRayWithHudQuad(aimCorner, quad, u, v, dist, hit), "16:9 off-center ray hit");
    MapHudUvToPixel(u, v, 2112, 1188, px, py);
    ExpectTrue(std::abs(px - 1584) <= 1 && std::abs(py - 297) <= 1, "16:9 off-center ray -> (1584,297)");
}

void TestOpenXREyeViewProjMatrix() {
    XrPosef eye{{0, 0, 0, 1}, {0, 0, 0}};
    XrFovf fov{-0.8f, 0.8f, 0.7f, -0.7f};
    const float nearZ = 0.02f;
    const float farZ = 50.0f;
    FMatrix vp = BuildOpenXREyeViewProjMatrix(eye, fov, nearZ, farZ);

    auto ndc = [&](float x, float y, float z) -> Vec4 {
        Vec4 c = MulRowVecMat({x, y, z, 1.0f}, vp);
        return {c.x / c.w, c.y / c.w, c.z / c.w, c.w};
    };

    // Straight ahead (-Z in OpenXR)
    Vec4 center = ndc(0.0f, 0.0f, -2.0f);
    ExpectNear(center.x, 0.0f, 1e-4f, "OXR VP center x");
    ExpectNear(center.y, 0.0f, 1e-4f, "OXR VP center y");
    ExpectNear(ndc(0.0f, 0.0f, -nearZ).z, 0.0f, 1e-4f, "OXR VP near z == 0");
    ExpectNear(ndc(0.0f, 0.0f, -farZ).z, 1.0f, 1e-4f, "OXR VP far z == 1");

    // Right and Top edges at z = -1
    ExpectNear(ndc(std::tan(fov.angleRight), 0.0f, -1.0f).x, 1.0f, 1e-4f, "OXR VP right edge == +1");
    ExpectNear(ndc(0.0f, std::tan(fov.angleUp), -1.0f).y, 1.0f, 1e-4f, "OXR VP top edge == +1");
}

void TestPhase2QuatAndWorldPose() {
    constexpr float kDeg = 3.14159265359f / 180.0f;

    // Verify +90 deg Z active rotation matches USkeletalMeshComponent::GetBoneMatrix (0x69bdf0)
    const FQuat q90z = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, 90.0f * kDeg);
    const FVector r0 = QuatRotateVector(q90z, {1.0f, 0.0f, 0.0f});
    const FVector r1 = QuatRotateVector(q90z, {0.0f, 1.0f, 0.0f});
    const FVector r2 = QuatRotateVector(q90z, {0.0f, 0.0f, 1.0f});
    ExpectNear(r0.X,  0.0f, 1e-4f, "GetBoneMatrix row0.x");
    ExpectNear(r0.Y,  1.0f, 1e-4f, "GetBoneMatrix row0.y");
    ExpectNear(r1.X, -1.0f, 1e-4f, "GetBoneMatrix row1.x");
    ExpectNear(r1.Y,  0.0f, 1e-4f, "GetBoneMatrix row1.y");
    ExpectNear(r2.Z,  1.0f, 1e-4f, "GetBoneMatrix row2.z");

    FMatrix m{};
    m.M[0][0] = r0.X * 2.0f; m.M[0][1] = r0.Y * 2.0f; m.M[0][2] = r0.Z * 2.0f;
    m.M[1][0] = r1.X * 2.0f; m.M[1][1] = r1.Y * 2.0f; m.M[1][2] = r1.Z * 2.0f;
    m.M[2][0] = r2.X * 2.0f; m.M[2][1] = r2.Y * 2.0f; m.M[2][2] = r2.Z * 2.0f;
    m.M[3][0] = 100.0f; m.M[3][1] = -50.0f; m.M[3][2] = 25.0f; m.M[3][3] = 1.0f;

    const FQuat qBack = MatrixToQuat(m);
    const FVector r0b = QuatRotateVector(qBack, {1.0f, 0.0f, 0.0f});
    ExpectNear(r0b.X, r0.X, 1e-4f, "MatrixToQuat roundtrip r0.x");
    ExpectNear(r0b.Y, r0.Y, 1e-4f, "MatrixToQuat roundtrip r0.y");

    // Verify scaled rigid matrix inverse round-trip
    const FVector pLocal{12.5f, -7.25f, 31.0f};
    const FVector pWorld = TransformPointByMatrix(m, pLocal);
    const FVector pInv = InverseTransformPointByRigidMatrix(m, pWorld);
    ExpectNear(pInv.X, pLocal.X, 1e-3f, "InverseTransformPoint X");
    ExpectNear(pInv.Y, pLocal.Y, 1e-3f, "InverseTransformPoint Y");
    ExpectNear(pInv.Z, pLocal.Z, 1e-3f, "InverseTransformPoint Z");

    // QuatFromTo including anti-parallel case
    const FQuat qFlip = QuatFromTo({1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f});
    const FVector flipped = QuatRotateVector(qFlip, {1.0f, 0.0f, 0.0f});
    ExpectNear(flipped.X, -1.0f, 1e-4f, "QuatFromTo anti-parallel X");

    // QuatSlerp midpoint
    const FQuat qMid = QuatSlerp({0, 0, 0, 1}, q90z, 0.5f);
    const FVector vMid = QuatRotateVector(qMid, {1.0f, 0.0f, 0.0f});
    ExpectNear(vMid.X, 0.70710678f, 1e-4f, "QuatSlerp midpoint X");
    ExpectNear(vMid.Y, 0.70710678f, 1e-4f, "QuatSlerp midpoint Y");

    // ComputeWorldPoseFromOpenXR consistency with BuildUE3EyeViewMatrix
    VRConfig cfg{};
    cfg.WorldScale = 75.0f;
    cfg.PitchFollowScale = 0.0f;
    AnchorPose anchor{{50.0f, -80.0f, 120.0f}, 35.0f * kDeg, -15.0f * kDeg};
    RecenterState rec{{0.1f, 0.05f, -0.2f}, 20.0f * kDeg, 0.0f, true};
    XrPosef xrPose{QuatAxisAngle(0.0f, 1.0f, 0.0f, -10.0f * kDeg), {0.3f, 0.25f, -0.45f}};

    FMatrix vm = BuildUE3EyeViewMatrix(anchor, xrPose, rec, cfg);
    FVector vmPos{};
    float vmYaw = 0.0f, vmPitch = 0.0f;
    ExtractAnchorFromUE3ViewMatrix(vm, vmPos, vmYaw, vmPitch);

    FVector wp{};
    FQuat wq{};
    ComputeWorldPoseFromOpenXR(anchor, xrPose, rec, cfg.WorldScale, cfg.PitchFollowScale, wp, wq);
    ExpectNear(wp.X, vmPos.X, 1e-3f, "WorldPose pos X matches ViewMatrix");
    ExpectNear(wp.Y, vmPos.Y, 1e-3f, "WorldPose pos Y matches ViewMatrix");
    ExpectNear(wp.Z, vmPos.Z, 1e-3f, "WorldPose pos Z matches ViewMatrix");

    const FVector wFwd = QuatRotateVector(wq, {1.0f, 0.0f, 0.0f});
    ExpectNear(std::atan2(wFwd.Y, wFwd.X), vmYaw, 1e-3f, "WorldPose yaw matches ViewMatrix");
}

void TestSkeletalIKAndBoneMapping() {
    static_assert(sizeof(FBoneAtom) == 0x30 && alignof(FBoneAtom) == 16, "FBoneAtom layout");

    // Verify Hat Kid MotionBuilder-style bone mapping & exclusion rules
    const std::vector<std::string> names = {
        "Character1_Reference",    // 0
        "Character1_Spine",        // 1
        "Character1_Spine1",       // 2
        "Character1_Neck",         // 3
        "Character1_Head",         // 4
        "Character1_Hair_01",      // 5 (descendant of Head)
        "Character1_LeftShoulder", // 6 (clavicle, NOT upper arm!)
        "Character1_LeftArm",      // 7
        "Character1_LeftForeArm",  // 8
        "Character1_LeftHand",     // 9
        "Character1_LeftHandThumb1", // 10 (finger, NOT hand!)
        "Character1_RightShoulder",  // 11
        "Character1_RightArm",       // 12
        "Character1_RightForeArm",   // 13
        "Character1_RightHand",      // 14
        "Character1_RightHandProp",  // 15 (descendant of RightHand)
    };
    const std::vector<int32_t> parents = {
        -1, 0, 1, 2, 3, 4,
         2, 6, 7, 8, 9,
         2, 11, 12, 13, 14
    };
    const SkeletonBoneMap map = BuildBoneMapFromHierarchy(names, parents);
    ExpectTrue(map.Head == 4, "BoneMap Head == 4");
    ExpectTrue(map.Neck == 3, "BoneMap Neck == 3");
    ExpectTrue(map.LeftShoulder == 6, "BoneMap LeftShoulder == 6");
    ExpectTrue(map.LeftUpperArm == 7, "BoneMap LeftUpperArm == 7");
    ExpectTrue(map.LeftForeArm == 8, "BoneMap LeftForeArm == 8");
    ExpectTrue(map.LeftHand == 9, "BoneMap LeftHand == 9");
    ExpectTrue(map.RightUpperArm == 12, "BoneMap RightUpperArm == 12");
    ExpectTrue(map.RightForeArm == 13, "BoneMap RightForeArm == 13");
    ExpectTrue(map.RightHand == 14, "BoneMap RightHand == 14");
    ExpectTrue(map.HeadDescendants.size() == 1 && map.HeadDescendants[0] == 5, "HeadDescendants has Hair");
    ExpectTrue(map.RightHandDescendants.size() == 1 && map.RightHandDescendants[0] == 15, "RightHandDescendants has Prop");

    // Initialize neutral T-pose skeleton (facing +X, right=+Y, up=+Z)
    auto makeAtom = [](float x, float y, float z) -> FBoneAtom {
        return {{1.0f, 1.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {x, y, z, 0.0f}};
    };
    FBoneAtom bones[16]{};
    bones[0]  = makeAtom(0, 0, 0);
    bones[1]  = makeAtom(0, 0, 15);
    bones[2]  = makeAtom(0, 0, 25);
    bones[3]  = makeAtom(0, 0, 35);
    bones[4]  = makeAtom(0, 0, 42);
    bones[5]  = makeAtom(-3, 0, 52);
    bones[6]  = makeAtom(0, -5, 32);
    bones[7]  = makeAtom(0, -10, 32);
    bones[8]  = makeAtom(0, -22, 32); // L1 = 12
    bones[9]  = makeAtom(0, -32, 32); // L2 = 10
    bones[10] = makeAtom(2, -35, 32);
    bones[11] = makeAtom(0, 5, 32);
    bones[12] = makeAtom(0, 10, 32);
    bones[13] = makeAtom(0, 22, 32);  // L1 = 12
    bones[14] = makeAtom(0, 32, 32);  // L2 = 10
    bones[15] = makeAtom(4, 34, 32);

    auto dist3 = [](const FBoneAtom& a, const FBoneAtom& b) -> float {
        const float dx = a.Translation[0] - b.Translation[0];
        const float dy = a.Translation[1] - b.Translation[1];
        const float dz = a.Translation[2] - b.Translation[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    // 2-bone IK reach convergence & bone-length preservation
    const FVector targetR{14.0f, 16.0f, 34.0f};
    const FVector poleR{0.0f, 0.7f, -0.7f};
    ExpectTrue(SolveTwoBoneArmIK(bones, 16, 12, 13, 14, map.RightHandDescendants, targetR, nullptr, poleR, 1.0f), "SolveTwoBoneArmIK returns true");
    ExpectNear(bones[14].Translation[0], targetR.X, 1e-3f, "IK RightHand X reached");
    ExpectNear(bones[14].Translation[1], targetR.Y, 1e-3f, "IK RightHand Y reached");
    ExpectNear(bones[14].Translation[2], targetR.Z, 1e-3f, "IK RightHand Z reached");
    ExpectNear(dist3(bones[12], bones[13]), 12.0f, 1e-3f, "IK upper arm length preserved");
    ExpectNear(dist3(bones[13], bones[14]), 10.0f, 1e-3f, "IK forearm length preserved");
    ExpectTrue(bones[13].Translation[2] < bones[12].Translation[2], "IK elbow bends downward toward pole");

    // Child prop distance preserved relative to hand
    const float propDistBefore = std::sqrt(4.0f * 4.0f + 2.0f * 2.0f);
    ExpectNear(dist3(bones[14], bones[15]), propDistBefore, 1e-3f, "IK child prop follows hand rigidly");

    // Over-extension clamping
    const FVector farTarget{100.0f, 10.0f, 32.0f};
    ExpectTrue(SolveTwoBoneArmIK(bones, 16, 12, 13, 14, map.RightHandDescendants, farTarget, nullptr, poleR, 1.0f), "IK over-extend succeeds");
    ExpectNear(dist3(bones[12], bones[14]), 22.0f * 0.995f, 1e-2f, "IK over-extension clamped to max reach");

    // Head clamping + hideHead shrinks head & hair without affecting arms
    VRPoseTargetsComp targets{};
    targets.HeadValid = true;
    targets.HeadRelRot = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, 2.5f); // > 75 deg yaw -> clamped
    targets.FirstPerson = true;
    ApplyHeadAndBodyIK(bones, 16, map, targets, 1.0f, true);
    ExpectNear(bones[4].Scale3D[0], 0.001f, 1e-5f, "hideHead shrinks Head");
    ExpectNear(bones[5].Scale3D[0], 0.001f, 1e-5f, "hideHead shrinks Hair descendant");
    ExpectNear(bones[14].Scale3D[0], 1.0f, 1e-5f, "hideHead leaves RightHand unscaled");
    ExpectNear(bones[12].Scale3D[0], 1.0f, 1e-5f, "hideHead leaves RightUpperArm unscaled");

    // Verify Hat Kid's actual bip_* camelCase L/R naming + hierarchy fallback + Head-from-Neck fallback
    const std::vector<std::string> bipNames = {
        "bip_root",        // 0
        "bip_spine01",     // 1
        "bip_spine02",     // 2
        "bip_neck",        // 3 (no dedicated Head bone!)
        "bip_hairL01",     // 4 (descendant of neck)
        "bip_clavicleL",   // 5
        "bip_armL01",      // 6 (custom upper arm)
        "bip_armL02",      // 7 (custom forearm)
        "bip_handL_base",  // 8 (camelCase L!)
        "bip_clavicleR",   // 9
        "bip_armR01",      // 10
        "bip_armR02",      // 11
        "bip_handR_base",  // 12 (camelCase R!)
    };
    const std::vector<int32_t> bipParents = {
        -1, 0, 1, 2, 3,
         2, 5, 6, 7,
         2, 9, 10, 11
    };
    const SkeletonBoneMap bipMap = BuildBoneMapFromHierarchy(bipNames, bipParents);
    ExpectTrue(bipMap.HasAnyIKBone(), "bip_* HasAnyIKBone is true");
    ExpectTrue(bipMap.Neck == 3, "bip_* Neck == 3");
    ExpectTrue(bipMap.Head == 3, "bip_* Head falls back to Neck == 3");
    ExpectTrue(bipMap.LeftShoulder == 5, "bip_* LeftShoulder == 5");
    ExpectTrue(bipMap.LeftUpperArm == 6, "bip_* LeftUpperArm == 6 (fallback)");
    ExpectTrue(bipMap.LeftForeArm == 7, "bip_* LeftForeArm == 7 (fallback)");
    ExpectTrue(bipMap.LeftHand == 8, "bip_* LeftHand == 8 (bip_handL_base)");
    ExpectTrue(bipMap.RightShoulder == 9, "bip_* RightShoulder == 9");
    ExpectTrue(bipMap.RightUpperArm == 10, "bip_* RightUpperArm == 10 (fallback)");
    ExpectTrue(bipMap.RightForeArm == 11, "bip_* RightForeArm == 11 (fallback)");
    ExpectTrue(bipMap.RightHand == 12, "bip_* RightHand == 12 (bip_handR_base)");
    ExpectTrue(bipMap.HasValidLeftArm() && bipMap.HasValidRightArm(), "bip_* both arms valid");

    FBoneAtom bipBones[13]{};
    bipBones[0]  = makeAtom(0, 0, 0);
    bipBones[1]  = makeAtom(0, 0, 15);
    bipBones[2]  = makeAtom(0, 0, 26);
    bipBones[3]  = makeAtom(0, 0, 36);
    bipBones[4]  = makeAtom(-2, -6, 44);
    bipBones[5]  = makeAtom(0, -5, 32);
    bipBones[6]  = makeAtom(0, -10, 32);
    bipBones[7]  = makeAtom(0, -22, 32);
    bipBones[8]  = makeAtom(0, -32, 32);
    bipBones[9]  = makeAtom(0, 5, 32);
    bipBones[10] = makeAtom(0, 10, 32);
    bipBones[11] = makeAtom(0, 22, 32);
    bipBones[12] = makeAtom(0, 32, 32);

    VRPoseTargetsComp bipTargets{};
    bipTargets.HeadValid = true;
    bipTargets.HeadRelRot = {0, 0, 0, 1};
    bipTargets.LeftHandValid = true;
    bipTargets.LeftHandPos = {12.0f, -15.0f, 34.0f};
    bipTargets.RightHandValid = true;
    bipTargets.RightHandPos = {12.0f, 15.0f, 34.0f};
    bipTargets.FirstPerson = true;

    ApplyHeadAndBodyIK(bipBones, 13, bipMap, bipTargets, 1.0f, true);
    ExpectNear(bipBones[8].Translation[0], 12.0f, 1e-2f, "bip_* LeftHand moved to target X");
    ExpectNear(bipBones[12].Translation[0], 12.0f, 1e-2f, "bip_* RightHand moved to target X");
    ExpectNear(bipBones[3].Scale3D[0], 0.001f, 1e-5f, "bip_* hideHead shrinks neck");
    ExpectNear(bipBones[4].Scale3D[0], 0.001f, 1e-5f, "bip_* hideHead shrinks hair descendant");
    ExpectNear(bipBones[8].Scale3D[0], 1.0f, 1e-5f, "bip_* LeftHand stays visible");
    ExpectNear(bipBones[12].Scale3D[0], 1.0f, 1e-5f, "bip_* RightHand stays visible");
}

void TestHatKidBodyRigAndSleeveIK() {
    // Mirrors exact HatKidBody 70-bone hierarchy from Startup.upk (faces +Y, left=+X, right=-X, up=+Z)
    const std::vector<std::string> names = {
        "Root",                 // 0
        "bip_spine01",          // 1
        "bip_spine02",          // 2
        "bip_neck",             // 3
        "bip_hat01",            // 4
        "bip_armL02",           // 5
        "bip_armL03",           // 6
        "bip_handL_base",       // 7
        "bip_handL_pinky01",    // 8
        "bip_handL_middle01",   // 9
        "bip_handL_thumb01",    // 10
        "L_SleeveJNT",          // 11 (sibling of bip_handL_base under bip_armL03!)
        "bip_armR02",           // 12
        "bip_armR03",           // 13
        "bip_handR_base",       // 14
        "bip_handR_pinky01",    // 15
        "bip_handR_middle01",   // 16
        "bip_handR_thumb01",    // 17
        "bip_ItemPalmR01",      // 18
        "R_SleeveJNT"           // 19 (sibling of bip_handR_base under bip_armR03!)
    };
    const std::vector<int32_t> parents = {
        0, 0, 1, 2, 3,
        2, 5, 6, 7, 7, 7, 6,
        2, 12, 13, 14, 14, 14, 14, 13
    };

    const SkeletonBoneMap map = BuildBoneMapFromHierarchy(names, parents);
    ExpectTrue(map.LeftUpperArm == 5 && map.LeftForeArm == 6 && map.LeftHand == 7, "HatKidBody LArm chain");
    ExpectTrue(map.RightUpperArm == 12 && map.RightForeArm == 13 && map.RightHand == 14, "HatKidBody RArm chain");
    ExpectTrue(map.LeftForeArmExtras.size() == 1 && map.LeftForeArmExtras[0] == 11, "LeftForeArmExtras contains L_SleeveJNT");
    ExpectTrue(map.RightForeArmExtras.size() == 1 && map.RightForeArmExtras[0] == 19, "RightForeArmExtras contains R_SleeveJNT");
    ExpectTrue(map.LeftMiddleBase == 9 && map.LeftThumbBase == 10 && map.LeftPinkyBase == 8, "Left finger refs resolved");
    ExpectTrue(map.RightMiddleBase == 16 && map.RightThumbBase == 17 && map.RightPinkyBase == 15, "Right finger refs resolved");

    auto makeAtom = [](float x, float y, float z) -> FBoneAtom {
        return {{1.0f, 1.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {x, y, z, 0.0f}};
    };
    FBoneAtom bones[20]{};
    bones[0]  = makeAtom(0.0f, 0.75f, 25.56f);
    bones[1]  = makeAtom(0.0f, 0.75f, 31.90f);
    bones[2]  = makeAtom(0.0f, -0.07f, 38.87f);
    bones[3]  = makeAtom(0.0f, 0.95f, 44.56f);
    bones[4]  = makeAtom(0.0f, 0.95f, 63.98f);
    bones[5]  = makeAtom(8.76f, -0.05f, 41.49f);
    bones[6]  = makeAtom(16.14f, 0.18f, 41.49f);
    bones[7]  = makeAtom(23.09f, 0.82f, 41.49f);
    bones[8]  = makeAtom(27.27f, -1.16f, 42.65f);
    bones[9]  = makeAtom(27.11f, 1.26f, 42.61f);
    bones[10] = makeAtom(26.16f, 3.08f, 41.51f);
    bones[11] = makeAtom(23.09f, 0.82f, 41.49f);
    bones[12] = makeAtom(-8.76f, -0.05f, 41.49f);
    bones[13] = makeAtom(-16.14f, 0.21f, 41.49f);
    bones[14] = makeAtom(-23.09f, 0.82f, 41.49f);
    bones[15] = makeAtom(-27.29f, -1.09f, 42.69f);
    bones[16] = makeAtom(-27.10f, 1.32f, 42.61f);
    bones[17] = makeAtom(-26.14f, 3.11f, 41.48f);
    bones[18] = makeAtom(-27.79f, 0.79f, 41.80f);
    bones[19] = makeAtom(-23.09f, 0.82f, 41.49f);

    auto dist3 = [](const FBoneAtom& a, const FBoneAtom& b) -> float {
        const float dx = a.Translation[0] - b.Translation[0];
        const float dy = a.Translation[1] - b.Translation[1];
        const float dz = a.Translation[2] - b.Translation[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    auto vecSub = [](const FBoneAtom& a, const FBoneAtom& b) -> FVector {
        return {a.Translation[0] - b.Translation[0], a.Translation[1] - b.Translation[1], a.Translation[2] - b.Translation[2]};
    };
    auto dot3 = [](const FVector& a, const FVector& b) -> float {
        return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    };
    auto norm3 = [](const FVector& v) -> FVector {
        const float l = std::sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
        return (l > 1e-6f) ? FVector{v.X / l, v.Y / l, v.Z / l} : FVector{0.0f, 0.0f, 0.0f};
    };

    const float lPinkyDist0 = dist3(bones[7], bones[8]);
    const float lMidDist0   = dist3(bones[7], bones[9]);
    const float lThumbDist0 = dist3(bones[7], bones[10]);
    const float rPinkyDist0 = dist3(bones[14], bones[15]);
    const float rMidDist0   = dist3(bones[14], bones[16]);
    const float rThumbDist0 = dist3(bones[14], bones[17]);
    const float rItemDist0  = dist3(bones[14], bones[18]);

    const FQuat qCharToComp = ComputeCharacterFrameQuat(bones, 20, map);
    const FVector charFwd = QuatRotateVector(qCharToComp, {1.0f, 0.0f, 0.0f});
    const FVector charUp  = QuatRotateVector(qCharToComp, {0.0f, 0.0f, 1.0f});

    VRPoseTargetsComp targets{};
    targets.HeadValid = true;
    targets.HeadRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
    targets.LeftHandValid = true;
    targets.LeftHandPos = {7.0f, 10.0f, 40.0f};
    targets.LeftHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
    targets.RightHandValid = true;
    targets.RightHandPos = {-7.0f, 10.0f, 40.0f};
    targets.RightHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
    targets.FirstPerson = true;

    ApplyHeadAndBodyIK(bones, 20, map, targets, 1.0f, true);

    // Sleeve cuffs must stay welded to wrists (zero spikes!)
    ExpectNear(dist3(bones[7], bones[11]), 0.0f, 1e-2f, "L_SleeveJNT stays welded to bip_handL_base");
    ExpectNear(dist3(bones[14], bones[19]), 0.0f, 1e-2f, "R_SleeveJNT stays welded to bip_handR_base");

    // All fingers & held item prop preserve exact rest distance from wrist
    ExpectNear(dist3(bones[7], bones[8]), lPinkyDist0, 1e-3f, "L pinky length preserved");
    ExpectNear(dist3(bones[7], bones[9]), lMidDist0, 1e-3f, "L middle length preserved");
    ExpectNear(dist3(bones[7], bones[10]), lThumbDist0, 1e-3f, "L thumb length preserved");
    ExpectNear(dist3(bones[14], bones[15]), rPinkyDist0, 1e-3f, "R pinky length preserved");
    ExpectNear(dist3(bones[14], bones[16]), rMidDist0, 1e-3f, "R middle length preserved");
    ExpectNear(dist3(bones[14], bones[17]), rThumbDist0, 1e-3f, "R thumb length preserved");
    ExpectNear(dist3(bones[14], bones[18]), rItemDist0, 1e-3f, "bip_ItemPalmR01 stays rigidly attached");

    // Both hands' finger-forward and thumb-up axes align with controller target basis
    auto checkHandAxes = [&](int handIdx, int midIdx, int thumbIdx, int pinkyIdx, const char* side) {
        const FVector fDir = norm3(vecSub(bones[midIdx], bones[handIdx]));
        const FVector rawTU = vecSub(bones[thumbIdx], bones[pinkyIdx]);
        const float proj = dot3(rawTU, fDir);
        const FVector tUp = norm3({rawTU.X - fDir.X * proj, rawTU.Y - fDir.Y * proj, rawTU.Z - fDir.Z * proj});
    ExpectTrue(dot3(fDir, charFwd) > 0.90f, (std::string(side) + " fingers align forward with controller").c_str());
    ExpectTrue(dot3(tUp, charUp) > 0.90f, (std::string(side) + " thumb edge aligns upward with controller").c_str());
    };
    checkHandAxes(7, 9, 10, 8, "Left");
    checkHandAxes(14, 16, 17, 15, "Right");

    // Adaptive arm stretch test (maxArmStretch = 2.5f): target 24uu away from shoulder (> 14.36uu natural max)
    {
        FBoneAtom sBones[20]{};
        sBones[0]  = makeAtom(0.0f, 0.75f, 25.56f);
        sBones[1]  = makeAtom(0.0f, 0.75f, 31.90f);
        sBones[2]  = makeAtom(0.0f, -0.07f, 38.87f);
        sBones[3]  = makeAtom(0.0f, 0.95f, 44.56f);
        sBones[4]  = makeAtom(0.0f, 0.95f, 63.98f);
        sBones[5]  = makeAtom(8.76f, -0.05f, 41.49f);
        sBones[6]  = makeAtom(16.14f, 0.18f, 41.49f);
        sBones[7]  = makeAtom(23.09f, 0.82f, 41.49f);
        sBones[8]  = makeAtom(27.27f, -1.16f, 42.65f);
        sBones[9]  = makeAtom(27.11f, 1.26f, 42.61f);
        sBones[10] = makeAtom(26.16f, 3.08f, 41.51f);
        sBones[11] = makeAtom(23.09f, 0.82f, 41.49f);
        sBones[12] = makeAtom(-8.76f, -0.05f, 41.49f);
        sBones[13] = makeAtom(-16.14f, 0.21f, 41.49f);
        sBones[14] = makeAtom(-23.09f, 0.82f, 41.49f);
        sBones[15] = makeAtom(-27.29f, -1.09f, 42.69f);
        sBones[16] = makeAtom(-27.10f, 1.32f, 42.61f);
        sBones[17] = makeAtom(-26.14f, 3.11f, 41.48f);
        sBones[18] = makeAtom(-27.79f, 0.79f, 41.80f);
        sBones[19] = makeAtom(-23.09f, 0.82f, 41.49f);

        const FVector farLeftTarget{8.76f, 23.95f, 41.49f};  // 24.0 uu from left shoulder
        const FVector farRightTarget{-8.76f, 23.95f, 41.49f}; // 24.0 uu from right shoulder
        VRPoseTargetsComp st{};
        st.HeadValid = true;
        st.HeadRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        st.LeftHandValid = true;
        st.LeftHandPos = farLeftTarget;
        st.LeftHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        st.RightHandValid = true;
        st.RightHandPos = farRightTarget;
        st.RightHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        st.FirstPerson = true;

        // Direct SolveTwoBoneArmIK check verifies exact wrist landing at 24.0 uu
        FBoneAtom dBones[20]{};
        for (int i = 0; i < 20; ++i) dBones[i] = sBones[i];
        const ArmAuxBones auxL{&map.LeftUpperArmExtras, &map.LeftForeArmExtras, map.LeftMiddleBase, map.LeftThumbBase, map.LeftPinkyBase};
        ExpectTrue(SolveTwoBoneArmIK(dBones, 20, 5, 6, 7, map.LeftHandDescendants, farLeftTarget, nullptr, {0.0f, -0.5f, -0.5f}, 1.0f, &auxL, 2.5f),
            "Adaptive stretch SolveTwoBoneArmIK succeeds");
        ExpectNear(dBones[7].Translation[0], farLeftTarget.X, 1e-2f, "Stretch wrist X hits 24uu target");
        ExpectNear(dBones[7].Translation[1], farLeftTarget.Y, 1e-2f, "Stretch wrist Y hits 24uu target");
        ExpectNear(dBones[7].Translation[2], farLeftTarget.Z, 1e-2f, "Stretch wrist Z hits 24uu target");
        ExpectNear(dist3(dBones[7], dBones[11]), 0.0f, 2e-2f, "Stretch L_SleeveJNT stays welded");

        ApplyHeadAndBodyIK(sBones, 20, map, st, 1.0f, false, 45.0f, 2.5f);
        ExpectTrue(dist3(sBones[5], sBones[7]) > 20.0f, "Stretch left arm extends beyond natural 14.36uu reach");
        ExpectTrue(dist3(sBones[12], sBones[14]) > 20.0f, "Stretch right arm extends beyond natural 14.36uu reach");
        ExpectNear(dist3(sBones[7], sBones[11]), 0.0f, 2e-2f, "BodyIK stretch L_SleeveJNT welded");
        ExpectNear(dist3(sBones[14], sBones[19]), 0.0f, 2e-2f, "BodyIK stretch R_SleeveJNT welded");
        ExpectNear(dist3(sBones[7], sBones[8]), lPinkyDist0, 1e-3f, "Stretch L pinky length preserved");
        ExpectNear(dist3(sBones[7], sBones[9]), lMidDist0, 1e-3f, "Stretch L middle length preserved");
        ExpectNear(dist3(sBones[7], sBones[10]), lThumbDist0, 1e-3f, "Stretch L thumb length preserved");
        ExpectNear(dist3(sBones[14], sBones[15]), rPinkyDist0, 1e-3f, "Stretch R pinky length preserved");
        ExpectNear(dist3(sBones[14], sBones[16]), rMidDist0, 1e-3f, "Stretch R middle length preserved");
        ExpectNear(dist3(sBones[14], sBones[17]), rThumbDist0, 1e-3f, "Stretch R thumb length preserved");
        ExpectNear(dist3(sBones[14], sBones[18]), rItemDist0, 1e-3f, "Stretch bip_ItemPalmR01 length preserved");
    }

    // Room-scale HeadOffsetComp body coupling & clamp tests
    {
        FBoneAtom cBones[20]{};
        cBones[0]  = makeAtom(0.0f, 0.75f, 25.56f);
        cBones[1]  = makeAtom(0.0f, 0.75f, 31.90f);
        cBones[2]  = makeAtom(0.0f, -0.07f, 38.87f);
        cBones[3]  = makeAtom(0.0f, 0.95f, 44.56f);
        cBones[4]  = makeAtom(0.0f, 0.95f, 63.98f);
        cBones[5]  = makeAtom(8.76f, -0.05f, 41.49f);
        cBones[6]  = makeAtom(16.14f, 0.18f, 41.49f);
        cBones[7]  = makeAtom(23.09f, 0.82f, 41.49f);
        cBones[8]  = makeAtom(27.27f, -1.16f, 42.65f);
        cBones[9]  = makeAtom(27.11f, 1.26f, 42.61f);
        cBones[10] = makeAtom(26.16f, 3.08f, 41.51f);
        cBones[11] = makeAtom(23.09f, 0.82f, 41.49f);
        cBones[12] = makeAtom(-8.76f, -0.05f, 41.49f);
        cBones[13] = makeAtom(-16.14f, 0.21f, 41.49f);
        cBones[14] = makeAtom(-23.09f, 0.82f, 41.49f);
        cBones[15] = makeAtom(-27.29f, -1.09f, 42.69f);
        cBones[16] = makeAtom(-27.10f, 1.32f, 42.61f);
        cBones[17] = makeAtom(-26.14f, 3.11f, 41.48f);
        cBones[18] = makeAtom(-27.79f, 0.79f, 41.80f);
        cBones[19] = makeAtom(-23.09f, 0.82f, 41.49f);

        VRPoseTargetsComp ct{};
        ct.HeadValid = true;
        ct.HeadRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        ct.HeadOffsetComp = {6.0f, 4.0f, -2.0f};
        ct.LeftHandValid = true;
        ct.LeftHandPos = {7.0f, 10.0f, 40.0f};
        ct.LeftHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        ct.RightHandValid = true;
        ct.RightHandPos = {-7.0f, 10.0f, 40.0f};
        ct.RightHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        ct.FirstPerson = true;

        ApplyHeadAndBodyIK(cBones, 20, map, ct, 1.0f, false, 45.0f, 2.5f);
        ExpectNear(cBones[5].Translation[0], 8.76f + 6.0f, 1e-3f, "Body coupling shifts left shoulder X by +6");
        ExpectNear(cBones[5].Translation[1], -0.05f + 4.0f, 1e-3f, "Body coupling shifts left shoulder Y by +4");
        ExpectNear(cBones[12].Translation[0], -8.76f + 6.0f, 1e-3f, "Body coupling shifts right shoulder X by +6");
        ExpectNear(cBones[1].Translation[2], 31.90f - 2.0f, 1e-3f, "Body coupling lowers spine Z by -2");
        ExpectNear(cBones[0].Translation[2], 25.56f, 1e-3f, "Body coupling keeps Root Z grounded");
        auto vecDist = [](const FVector& a, const FVector& b) {
            return std::sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
        };
        ExpectTrue(vecDist({cBones[7].Translation[0], cBones[7].Translation[1], cBones[7].Translation[2]}, ct.LeftHandPos) < 5.0f,
            "Body coupling keeps left hand on unmodified controller target");
        ExpectTrue(vecDist({cBones[14].Translation[0], cBones[14].Translation[1], cBones[14].Translation[2]}, ct.RightHandPos) < 5.0f,
            "Body coupling keeps right hand on unmodified controller target");

        // Extreme XY offset clamps to 14.0 uu
        FBoneAtom eBones[20]{};
        for (int i = 0; i < 20; ++i) eBones[i] = makeAtom(0.0f, 0.75f, 25.56f);
        eBones[1]  = makeAtom(0.0f, 0.75f, 31.90f);
        eBones[2]  = makeAtom(0.0f, -0.07f, 38.87f);
        eBones[3]  = makeAtom(0.0f, 0.95f, 44.56f);
        eBones[5]  = makeAtom(8.76f, -0.05f, 41.49f);
        eBones[12] = makeAtom(-8.76f, -0.05f, 41.49f);
        VRPoseTargetsComp et{};
        et.FirstPerson = true;
        et.HeadOffsetComp = {40.0f, 0.0f, 0.0f};
        ApplyHeadAndBodyIK(eBones, 20, map, et, 1.0f, false, 45.0f, 2.5f);
        ExpectNear(eBones[0].Translation[0], 14.0f, 1e-3f, "Body coupling clamps extreme XY follow to 14uu");
    }

    // 145-degree wrist twist test (verifies clamp raised above legacy 105 deg)
    {
        FBoneAtom wBones[20]{};
        wBones[0]  = makeAtom(0.0f, 0.75f, 25.56f);
        wBones[1]  = makeAtom(0.0f, 0.75f, 31.90f);
        wBones[2]  = makeAtom(0.0f, -0.07f, 38.87f);
        wBones[3]  = makeAtom(0.0f, 0.95f, 44.56f);
        wBones[4]  = makeAtom(0.0f, 0.95f, 63.98f);
        wBones[5]  = makeAtom(8.76f, -0.05f, 41.49f);
        wBones[6]  = makeAtom(16.14f, 0.18f, 41.49f);
        wBones[7]  = makeAtom(23.09f, 0.82f, 41.49f);
        wBones[8]  = makeAtom(27.27f, -1.16f, 42.65f);
        wBones[9]  = makeAtom(27.11f, 1.26f, 42.61f);
        wBones[10] = makeAtom(26.16f, 3.08f, 41.51f);
        wBones[11] = makeAtom(23.09f, 0.82f, 41.49f);
        wBones[12] = makeAtom(-8.76f, -0.05f, 41.49f);
        wBones[13] = makeAtom(-16.14f, 0.21f, 41.49f);
        wBones[14] = makeAtom(-23.09f, 0.82f, 41.49f);
        wBones[15] = makeAtom(-27.29f, -1.09f, 42.69f);
        wBones[16] = makeAtom(-27.10f, 1.32f, 42.61f);
        wBones[17] = makeAtom(-26.14f, 3.11f, 41.48f);
        wBones[18] = makeAtom(-27.79f, 0.79f, 41.80f);
        wBones[19] = makeAtom(-23.09f, 0.82f, 41.49f);

        constexpr float kDeg = 3.14159265359f / 180.0f;
        const FQuat qTwist = QuatNormalize(QuatMultiply(qCharToComp, QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, 145.0f * kDeg)));
        const FVector expectedFwd = QuatRotateVector(qTwist, {1.0f, 0.0f, 0.0f});
        const FVector expectedUp  = QuatRotateVector(qTwist, {0.0f, 0.0f, 1.0f});
        const ArmAuxBones auxR{&map.RightUpperArmExtras, &map.RightForeArmExtras, map.RightMiddleBase, map.RightThumbBase, map.RightPinkyBase};
        ExpectTrue(SolveTwoBoneArmIK(wBones, 20, 12, 13, 14, map.RightHandDescendants, {-8.0f, 10.0f, 40.0f}, &qTwist, {0.0f, -0.5f, -0.5f}, 1.0f, &auxR, 2.5f),
            "145deg wrist twist SolveTwoBoneArmIK succeeds");
        const FVector fDir = norm3(vecSub(wBones[16], wBones[14]));
        const FVector rawTU = vecSub(wBones[17], wBones[15]);
        const float proj = dot3(rawTU, fDir);
        const FVector tUp = norm3({rawTU.X - fDir.X * proj, rawTU.Y - fDir.Y * proj, rawTU.Z - fDir.Z * proj});
        ExpectTrue(dot3(fDir, expectedFwd) > 0.98f, "145deg wrist twist fingers align");
        ExpectTrue(dot3(tUp, expectedUp) > 0.98f, "145deg wrist twist thumb aligns without 105deg clamp");
    }
}

void TestFirstPersonCrawlCamera() {
    auto& cfg = GetConfig();
    const bool prevFp = cfg.FirstPersonMode;
    const float prevFwd = cfg.FirstPersonEyeForwardOffset;
    const float prevUp = cfg.FirstPersonEyeUpOffset;
    cfg.FirstPersonMode = true;
    cfg.FirstPersonEyeForwardOffset = 6.0f;
    cfg.FirstPersonEyeUpOffset = 4.0f;

    VRCamera cam;
    AnchorPose third{};
    third.Position = {-150.0f, 200.0f, 60.0f};
    third.YawRad = 0.0f;
    third.PitchRad = 0.0f;

    const FVector actor{100.0f, 200.0f, 0.0f};
    cam.UpdateLocalHeadSample(actor, {100.0f, 200.0f, 45.0f}, 1000);
    AnchorPose fpStand{};
    ExpectTrue(cam.TryBuildFirstPersonAnchor(third, 1016, fpStand), "FP standing anchor builds");
    ExpectNear(fpStand.Position.X, 106.0f, 1e-3f, "FP standing X");
    ExpectNear(fpStand.Position.Z, 49.0f, 1e-3f, "FP standing Z");

    // Simulate crawling: head moves 28 uu forward in X and drops to Z=16
    for (int i = 1; i <= 25; ++i) {
        cam.UpdateLocalHeadSample(actor, {128.0f, 200.0f, 16.0f}, 1000 + static_cast<uint64_t>(i) * 16);
    }
    AnchorPose fpCrawl{};
    ExpectTrue(cam.TryBuildFirstPersonAnchor(third, 1416, fpCrawl), "FP crawl anchor builds");
    ExpectTrue(fpCrawl.Position.X > 120.0f, "FP crawl follows head forward in X");
    ExpectTrue(fpCrawl.Position.Z < 25.0f, "FP crawl follows head downward in Z");

    cfg.FirstPersonMode = prevFp;
    cfg.FirstPersonEyeForwardOffset = prevFwd;
    cfg.FirstPersonEyeUpOffset = prevUp;
}

void TestVRNetPacketCodec() {
    VRPosePacket tx{};
    tx.VersionFlags = VRPoseFlags::kVersion1 | VRPoseFlags::kHeadValid | VRPoseFlags::kLeftValid | VRPoseFlags::kRightValid | VRPoseFlags::kFirstPerson;
    tx.Seq = 42;
    tx.HeadPos = {1.25f, -3.50f, 45.75f};
    tx.HeadRelRot = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, 0.6f);
    tx.LeftPos = {18.10f, -22.34f, 31.88f};
    tx.LeftRot = QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, -0.9f);
    tx.RightPos = {24.00f, 17.65f, 29.12f};
    tx.RightRot = QuatFromAxisAngle({0.0f, 1.0f, 0.0f}, 1.1f);
    // Test negative-W hemisphere canonicalization
    tx.RightRot = {-tx.RightRot.X, -tx.RightRot.Y, -tx.RightRot.Z, -tx.RightRot.W};

    std::wstring b64;
    ExpectTrue(EncodeVRPosePacket(tx, b64), "EncodeVRPosePacket succeeds");
    ExpectTrue(b64.size() == 52, "Base64 packet length == 52 chars");

    VRPosePacket rx{};
    ExpectTrue(DecodeVRPosePacket(b64.c_str(), b64.size(), rx), "DecodeVRPosePacket succeeds");
    ExpectTrue(rx.VersionFlags == tx.VersionFlags, "Packet flags preserved");
    ExpectTrue(rx.Seq == 42, "Packet seq preserved");
    ExpectNear(rx.HeadPos.X, tx.HeadPos.X, 0.02f, "HeadPos X roundtrip");
    ExpectNear(rx.HeadPos.Z, tx.HeadPos.Z, 0.02f, "HeadPos Z roundtrip");
    ExpectNear(rx.LeftPos.Y, tx.LeftPos.Y, 0.02f, "LeftPos Y roundtrip");
    ExpectNear(rx.RightPos.X, tx.RightPos.X, 0.02f, "RightPos X roundtrip");

    const float dotR = std::fabs(
        rx.RightRot.X * tx.RightRot.X + rx.RightRot.Y * tx.RightRot.Y +
        rx.RightRot.Z * tx.RightRot.Z + rx.RightRot.W * tx.RightRot.W);
    ExpectNear(dotR, 1.0f, 1e-4f, "RightRot hemisphere-invariant roundtrip");

    // Malformed / wrong version / bad length rejections
    ExpectTrue(!DecodeVRPosePacket(L"abc", 3, rx), "Rejects short packet");
    std::wstring bad = b64;
    bad[0] = L'?';
    ExpectTrue(!DecodeVRPosePacket(bad.c_str(), bad.size(), rx), "Rejects invalid Base64 char");
    VRPosePacket badVer = tx;
    std::wstring badVerB64;
    EncodeVRPosePacket(badVer, badVerB64);
    badVerB64[0] = L'A'; // raw[0] low bits = 0 (not version 1)
    badVerB64[1] = L'A';
    ExpectTrue(!DecodeVRPosePacket(badVerB64.c_str(), badVerB64.size(), rx), "Rejects wrong version nibble");

    ExpectTrue(IsSeqNewer(1, 0), "Seq 1 > 0");
    ExpectTrue(IsSeqNewer(2, 254), "Seq 2 > 254 (wrap)");
    ExpectTrue(!IsSeqNewer(254, 2), "Seq 254 not newer than 2 (wrap)");
    ExpectTrue(!IsSeqNewer(5, 5), "Seq equal not newer");
}

void TestVRGestureDetector() {
    // 1. Legacy rising-edge swing + grip-grab/throw mode (GripToAttack = false)
    {
        VRGestureDetector gd;
        VRGestureConfig cfg{};
        cfg.MotionGesturesEnabled = true;
        cfg.FirstPersonActive = true;
        cfg.SwingAttackEnabled = true;
        cfg.SwingAttackVelocity = 1.9f;
        cfg.GripToAttack = false;
        cfg.GripGrabEnabled = true;
        cfg.ThrowVelocity = 1.5f;
        cfg.PhysicalCrouchEnabled = true;
        cfg.PhysicalCrouchDropMeters = 0.40f;

        // Right swing triggers attack pulse + haptic event
        auto o = gd.Update(1000, 0.2f, 2.2f, 0.0f, false, 0.0f, false, cfg);
        ExpectTrue(o.PulseAttack && o.AttackHapticEvent && o.AttackHand == 1, "Legacy swing triggers attack");

        // Cooldown suppresses immediate re-swing within 240ms
        o = gd.Update(1050, 0.0f, 0.1f, 0.0f, false, 0.0f, false, cfg);
        o = gd.Update(1100, 0.0f, 2.5f, 0.0f, false, 0.0f, false, cfg);
        ExpectTrue(!o.AttackHapticEvent, "Legacy swing cooldown blocks rapid retrigger");

        // Grip squeeze triggers grab pulse
        o = gd.Update(1500, 0.0f, 0.1f, 0.85f, false, 0.0f, false, cfg);
        ExpectTrue(o.PulseInteract && o.GrabHapticEvent, "Grip squeeze triggers grab");

        // Gentle release does NOT throw
        o = gd.Update(1800, 0.0f, 0.2f, 0.1f, false, 0.0f, false, cfg);
        ExpectTrue(!o.ThrowHapticEvent, "Gentle release does not throw");

        // Grip squeeze + fast release triggers throw
        o = gd.Update(2200, 0.0f, 0.1f, 0.90f, false, 0.0f, false, cfg);
        ExpectTrue(o.GrabHapticEvent, "Second grip triggers grab");
        o = gd.Update(2400, 0.0f, 2.0f, 0.10f, false, 0.0f, false, cfg);
        ExpectTrue(o.PulseInteract && o.ThrowHapticEvent, "Fast grip release triggers throw");

        // Physical crouch hysteresis
        o = gd.Update(2500, 0.0f, 0.0f, 0.0f, false, -0.45f, false, cfg);
        ExpectTrue(o.HoldCrouch, "Crouch engages below -0.40m");
        o = gd.Update(2550, 0.0f, 0.0f, 0.0f, false, -0.35f, false, cfg);
        ExpectTrue(o.HoldCrouch, "Crouch hysteresis holds at -0.35m");
        o = gd.Update(2600, 0.0f, 0.0f, 0.0f, false, -0.25f, false, cfg);
        ExpectTrue(!o.HoldCrouch, "Crouch releases above -0.30m");

        // Laser active suppresses attack & grab gestures
        o = gd.Update(3000, 0.0f, 3.0f, 0.95f, false, 0.0f, true, cfg);
        ExpectTrue(!o.PulseAttack && !o.PulseInteract && !o.AttackHapticEvent && !o.GrabHapticEvent, "Laser suppresses gestures");

        // Left-hand swing triggers AttackHand == 0 when SwingBothHands == true (after 240ms cooldown)
        cfg.SwingBothHands = true;
        o = gd.Update(3300, 2.2f, 0.0f, 0.0f, false, 0.0f, false, cfg);
        ExpectTrue(o.PulseAttack && o.AttackHapticEvent && o.AttackHand == 0, "Left swing triggers AttackHand == 0");

        // Cooldown of 240ms allows a crisp follow-up swing at +250ms
        o = gd.Update(3400, 0.0f, 0.0f, 0.0f, false, 0.0f, false, cfg);
        o = gd.Update(3550, 0.0f, 2.2f, 0.0f, false, 0.0f, false, cfg);
        ExpectTrue(o.PulseAttack && o.AttackHapticEvent && o.AttackHand == 1, "Follow-up swing fires after 240ms cooldown");
    }

    // 2. Phase 2.4 Right-Grip physical melee mode (default) & 3rd-person suppression
    {
        VRGestureDetector gd;
        VRGestureConfig cfg{};
        cfg.MotionGesturesEnabled = true;
        cfg.FirstPersonActive = true;
        cfg.SwingAttackEnabled = true;
        cfg.SwingBothHands = true;
        cfg.GripToAttack = true;
        cfg.GripStrikeVelocity = 0.65f;
        cfg.GripGrabEnabled = false;

        // No swing triggers without holding Right Grip
        auto o = gd.Update(1000, 0.0f, 2.5f, 0.0f, false, 0.0f, false, cfg);
        ExpectTrue(!o.HoldWeaponReady && !o.PulseAttack && !o.AttackHapticEvent, "GripToAttack blocks free hand swings");

        // Holding Right Grip draws weapon and triggers strike at 0.8 m/s
        o = gd.Update(1100, 0.0f, 0.8f, 0.9f, false, 0.0f, false, cfg);
        ExpectTrue(o.HoldWeaponReady && o.PulseAttack && o.AttackHapticEvent && o.AttackHand == 1,
            "GripToAttack triggers right-hand strike at 0.8 m/s");

        // Cooldown suppresses re-trigger within 200ms
        o = gd.Update(1200, 0.0f, 1.2f, 0.9f, false, 0.0f, false, cfg);
        ExpectTrue(o.HoldWeaponReady && !o.AttackHapticEvent, "GripToAttack respects 200ms cooldown");

        // Continuous strike fires at +210ms without needing velocity to drop to zero
        o = gd.Update(1310, 0.0f, 0.9f, 0.9f, false, 0.0f, false, cfg);
        ExpectTrue(o.HoldWeaponReady && o.PulseAttack && o.AttackHapticEvent && o.AttackHand == 1,
            "GripToAttack triggers continuous strike without zero-drop");

        // Faster left hand wins AttackHand == 0
        o = gd.Update(1550, 1.1f, 0.8f, 0.9f, false, 0.0f, false, cfg);
        ExpectTrue(o.PulseAttack && o.AttackHapticEvent && o.AttackHand == 0,
            "GripToAttack picks faster left hand");

        // 3rd-person disables VR weapon hold & melee/grip gestures
        cfg.FirstPersonActive = false;
        cfg.GripGrabEnabled = true;
        o = gd.Update(2000, 2.5f, 2.5f, 0.95f, false, 0.0f, false, cfg);
        ExpectTrue(!o.HoldWeaponReady && !o.PulseAttack && !o.AttackHapticEvent && !o.PulseInteract && !o.GrabHapticEvent,
            "Third-person suppresses VR melee and grip gestures");
    }
}

void TestTorsoYawConstraintAndSpineTwist() {
    const std::vector<std::string> names = {
        "Root",                 // 0
        "bip_spine01",          // 1
        "bip_spine02",          // 2
        "bip_neck",             // 3
        "bip_hat01",            // 4
        "bip_armL02",           // 5
        "bip_armL03",           // 6
        "bip_handL_base",       // 7
        "bip_handL_pinky01",    // 8
        "bip_handL_middle01",   // 9
        "bip_handL_thumb01",    // 10
        "L_SleeveJNT",          // 11
        "bip_armR02",           // 12
        "bip_armR03",           // 13
        "bip_handR_base",       // 14
        "bip_handR_pinky01",    // 15
        "bip_handR_middle01",   // 16
        "bip_handR_thumb01",    // 17
        "bip_ItemPalmR01",      // 18
        "R_SleeveJNT"           // 19
    };
    const std::vector<int32_t> parents = {
        0, 0, 1, 2, 3,
        2, 5, 6, 7, 7, 7, 6,
        2, 12, 13, 14, 14, 14, 14, 13
    };

    const SkeletonBoneMap map = BuildBoneMapFromHierarchy(names, parents);
    ExpectTrue(map.Pelvis == 0, "HatKidBody Pelvis == 0 (Root)");
    ExpectTrue(map.Spine == 1, "HatKidBody Spine == 1 (bip_spine01)");
    ExpectTrue(map.Spine1 == 2, "HatKidBody Spine1 == 2 (bip_spine02)");

    auto makeAtom = [](float x, float y, float z) -> FBoneAtom {
        return {{1.0f, 1.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {x, y, z, 0.0f}};
    };
    auto initHatKid = [&](FBoneAtom out[20]) {
        out[0]  = makeAtom(0.0f, 0.75f, 25.56f);
        out[1]  = makeAtom(0.0f, 0.75f, 31.90f);
        out[2]  = makeAtom(0.0f, -0.07f, 38.87f);
        out[3]  = makeAtom(0.0f, 0.95f, 44.56f);
        out[4]  = makeAtom(0.0f, 0.95f, 63.98f);
        out[5]  = makeAtom(8.76f, -0.05f, 41.49f);
        out[6]  = makeAtom(16.14f, 0.18f, 41.49f);
        out[7]  = makeAtom(23.09f, 0.82f, 41.49f);
        out[8]  = makeAtom(27.27f, -1.16f, 42.65f);
        out[9]  = makeAtom(27.11f, 1.26f, 42.61f);
        out[10] = makeAtom(26.16f, 3.08f, 41.51f);
        out[11] = makeAtom(23.09f, 0.82f, 41.49f);
        out[12] = makeAtom(-8.76f, -0.05f, 41.49f);
        out[13] = makeAtom(-16.14f, 0.21f, 41.49f);
        out[14] = makeAtom(-23.09f, 0.82f, 41.49f);
        out[15] = makeAtom(-27.29f, -1.09f, 42.69f);
        out[16] = makeAtom(-27.10f, 1.32f, 42.61f);
        out[17] = makeAtom(-26.14f, 3.11f, 41.48f);
        out[18] = makeAtom(-27.79f, 0.79f, 41.80f);
        out[19] = makeAtom(-23.09f, 0.82f, 41.49f);
    };
    auto dist3 = [](const FBoneAtom& a, const FBoneAtom& b) -> float {
        const float dx = a.Translation[0] - b.Translation[0];
        const float dy = a.Translation[1] - b.Translation[1];
        const float dz = a.Translation[2] - b.Translation[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    auto dot3 = [](const FVector& a, const FVector& b) -> float {
        return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    };
    auto yawOfFwd = [](const FVector& v) -> float {
        return std::atan2(v.Y, v.X);
    };
    auto wrapDiff = [](float a, float b) -> float {
        constexpr float kTwoPi = 6.28318530718f;
        float d = std::fmod(a - b + 3.14159265359f, kTwoPi);
        if (d < 0.0f) d += kTwoPi;
        return d - 3.14159265359f;
    };
    constexpr float kPi = 3.14159265359f;
    constexpr float kDeg = kPi / 180.0f;

    // 1. 90-degree sideways look
    {
        FBoneAtom bones[20]{};
        initHatKid(bones);
        const FQuat qOrig = ComputeCharacterFrameQuat(bones, 20, map);
        const float rootZ0 = bones[0].Translation[2];

        VRPoseTargetsComp t{};
        t.HeadValid = true;
        t.HeadRelRot = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, 90.0f * kDeg);
        t.LeftHandValid = true;
        t.LeftHandPos = {7.0f, 10.0f, 40.0f};
        t.LeftHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        t.RightHandValid = true;
        t.RightHandPos = {-7.0f, 10.0f, 40.0f};
        t.RightHandRelRot = {0.0f, 0.0f, 0.0f, 1.0f};
        t.FirstPerson = true;

        ApplyHeadAndBodyIK(bones, 20, map, t, 1.0f, false, 45.0f);

        const FVector pelvisFwd = QuatRotateVector(QuatMultiply(bones[0].Rotation, qOrig), {1.0f, 0.0f, 0.0f});
        const FVector origFwd = QuatRotateVector(qOrig, {1.0f, 0.0f, 0.0f});
        const float pelvisTurnDeg = std::fabs(wrapDiff(yawOfFwd(pelvisFwd), yawOfFwd(origFwd))) / kDeg;
        ExpectNear(pelvisTurnDeg, 45.0f, 2.0f, "90deg look turns pelvis by ~45 deg");
        ExpectNear(bones[0].Translation[2], rootZ0, 1e-3f, "Pelvis rotation keeps Root Z height");

        const FVector spine2Fwd = QuatRotateVector(QuatMultiply(bones[2].Rotation, qOrig), {1.0f, 0.0f, 0.0f});
        const float spine2TurnDeg = std::fabs(wrapDiff(yawOfFwd(spine2Fwd), yawOfFwd(origFwd))) / kDeg;
        ExpectNear(spine2TurnDeg, 63.0f, 3.0f, "90deg look twists bip_spine02 to ~63 deg");

        const FVector headFwd = QuatRotateVector(QuatMultiply(bones[3].Rotation, qOrig), {1.0f, 0.0f, 0.0f});
        const FVector targetFwd = QuatRotateVector(QuatMultiply(qOrig, t.HeadRelRot), {1.0f, 0.0f, 0.0f});
        ExpectTrue(dot3(headFwd, targetFwd) > 0.98f, "90deg look head faces VR target");
        const float neckRelDeg = std::fabs(wrapDiff(yawOfFwd(headFwd), yawOfFwd(spine2Fwd))) / kDeg;
        ExpectTrue(neckRelDeg <= 48.5f, "90deg look neck twist <= 48 deg");

        // Sleeves welded and hands still track VR targets (within palm offset)
        ExpectNear(dist3(bones[7], bones[11]), 0.0f, 1e-2f, "90deg look L_SleeveJNT welded");
        ExpectNear(dist3(bones[14], bones[19]), 0.0f, 1e-2f, "90deg look R_SleeveJNT welded");
        const FVector lHandPos{bones[7].Translation[0], bones[7].Translation[1], bones[7].Translation[2]};
        const FVector rHandPos{bones[14].Translation[0], bones[14].Translation[1], bones[14].Translation[2]};
        auto vecDist = [](const FVector& a, const FVector& b) {
            return std::sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
        };
        ExpectTrue(vecDist(lHandPos, t.LeftHandPos) < 5.0f, "90deg look left hand stays at VR target");
        ExpectTrue(vecDist(rHandPos, t.RightHandPos) < 5.0f, "90deg look right hand stays at VR target");
    }

    // 2. 180-degree backwards look
    {
        FBoneAtom bones[20]{};
        initHatKid(bones);
        const FQuat qOrig = ComputeCharacterFrameQuat(bones, 20, map);
        const FVector origFwd = QuatRotateVector(qOrig, {1.0f, 0.0f, 0.0f});

        VRPoseTargetsComp t{};
        t.HeadValid = true;
        t.HeadRelRot = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, kPi);
        t.FirstPerson = true;

        ApplyHeadAndBodyIK(bones, 20, map, t, 1.0f, false, 45.0f);

        const FVector pelvisFwd = QuatRotateVector(QuatMultiply(bones[0].Rotation, qOrig), {1.0f, 0.0f, 0.0f});
        const float pelvisTurnDeg = std::fabs(wrapDiff(yawOfFwd(pelvisFwd), yawOfFwd(origFwd))) / kDeg;
        ExpectNear(pelvisTurnDeg, 135.0f, 2.0f, "180deg look turns pelvis by ~135 deg");

        const FVector headFwd = QuatRotateVector(QuatMultiply(bones[3].Rotation, qOrig), {1.0f, 0.0f, 0.0f});
        const FVector targetFwd = QuatRotateVector(QuatMultiply(qOrig, t.HeadRelRot), {1.0f, 0.0f, 0.0f});
        ExpectTrue(dot3(headFwd, targetFwd) > 0.95f, "180deg look head faces backwards naturally");
    }

    // 3. Horizontal crawl pose (upright == 0 must NOT spin Root)
    {
        FBoneAtom bones[20]{};
        initHatKid(bones);
        const FQuat qFlat = QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, -kPi * 0.5f);
        const FVector p0{bones[0].Translation[0], bones[0].Translation[1], bones[0].Translation[2]};
        for (int i = 0; i < 20; ++i) {
            const FVector rel{bones[i].Translation[0] - p0.X, bones[i].Translation[1] - p0.Y, bones[i].Translation[2] - p0.Z};
            const FVector rotRel = QuatRotateVector(qFlat, rel);
            bones[i].Translation[0] = p0.X + rotRel.X;
            bones[i].Translation[1] = p0.Y + rotRel.Y;
            bones[i].Translation[2] = p0.Z + rotRel.Z;
            bones[i].Rotation = QuatNormalize(QuatMultiply(qFlat, bones[i].Rotation));
        }
        const FQuat rootRotBefore = bones[0].Rotation;

        VRPoseTargetsComp t{};
        t.HeadValid = true;
        t.HeadRelRot = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, kPi * 0.75f);
        ApplyHeadAndBodyIK(bones, 20, map, t, 1.0f, false, 45.0f);

        const float rootDot = std::fabs(
            bones[0].Rotation.X * rootRotBefore.X +
            bones[0].Rotation.Y * rootRotBefore.Y +
            bones[0].Rotation.Z * rootRotBefore.Z +
            bones[0].Rotation.W * rootRotBefore.W);
        ExpectNear(rootDot, 1.0f, 1e-4f, "Horizontal crawl pose does NOT spin pelvis Root");
    }
}

void TestVRMeleeTraceSegment() {
    // 1. Right-hand umbrella vertical poke along shaft (+Z HandUpWorld)
    {
        VRMeleeTraceInput in{};
        in.HandWorldPos = {100.0f, 0.0f, 40.0f};
        in.PrevHandWorldPos = {100.0f, 0.0f, 20.0f};
        in.HandForwardWorld = {1.0f, 0.0f, 0.0f};
        in.PrevHandForwardWorld = {1.0f, 0.0f, 0.0f};
        in.HandUpWorld = {0.0f, 0.0f, 1.0f};
        in.PrevHandUpWorld = {0.0f, 0.0f, 1.0f};
        in.IsWeaponHand = true;
        FVector s{}, e{}, ext{};
        ComputeVRMeleeTraceSegment(in, s, e, ext);
        ExpectNear(s.X, 100.0f, 1e-3f, "Poke stays along shaft X");
        ExpectNear(s.Z, 34.0f, 1e-3f, "Poke start near hilt Z");
        ExpectNear(e.Z, 112.0f, 1e-3f, "Poke end ~72uu along +Z shaft");
        ExpectNear(ext.X, 20.0f, 1e-3f, "Umbrella extent == 20");
    }

    // 2. Right-hand umbrella sideways bat-swing arc perpendicular to shaft (+Z)
    {
        VRMeleeTraceInput in{};
        in.HandWorldPos = {100.0f, 20.0f, 40.0f};
        in.PrevHandWorldPos = {100.0f, -20.0f, 40.0f};
        in.HandForwardWorld = {1.0f, 0.0f, 0.0f};
        in.PrevHandForwardWorld = {1.0f, 0.0f, 0.0f};
        in.HandUpWorld = {0.0f, 0.0f, 1.0f};
        in.PrevHandUpWorld = {0.0f, 0.0f, 1.0f};
        in.IsWeaponHand = true;
        FVector s{}, e{}, ext{};
        ComputeVRMeleeTraceSegment(in, s, e, ext);
        ExpectNear(s.X, 100.0f, 1e-3f, "Slash sweeps tip X");
        ExpectNear(s.Z, 112.0f, 1e-3f, "Slash sweeps tip Z");
        ExpectNear(s.Y, -20.0f, 1e-3f, "Slash starts at prev tip Y");
        ExpectNear(e.Y, 20.0f, 1e-3f, "Slash ends at current tip Y");
        ExpectNear(ext.Z, 20.0f, 1e-3f, "Slash extent == 20");
    }

    // 3. Left-hand fist punch along +X HandForwardWorld
    {
        VRMeleeTraceInput in{};
        in.HandWorldPos = {100.0f, -15.0f, 40.0f};
        in.PrevHandWorldPos = {85.0f, -15.0f, 40.0f};
        in.HandForwardWorld = {1.0f, 0.0f, 0.0f};
        in.PrevHandForwardWorld = {1.0f, 0.0f, 0.0f};
        in.HandUpWorld = {0.0f, 0.0f, 1.0f};
        in.PrevHandUpWorld = {0.0f, 0.0f, 1.0f};
        in.IsWeaponHand = false;
        FVector s{}, e{}, ext{};
        ComputeVRMeleeTraceSegment(in, s, e, ext);
        ExpectNear(s.X, 85.0f, 1e-3f, "Punch sweeps from prev hand pos");
        ExpectNear(e.X, 130.0f, 1e-3f, "Punch extends ~30uu ahead");
        ExpectNear(ext.Z, 18.0f, 1e-3f, "Punch extent == 18");
    }
}

void TestRotateStickByHeadYaw() {
    constexpr float kPi = 3.14159265359f;
    constexpr float kHalfPi = kPi * 0.5f;
    float ox = 0.0f, oy = 0.0f;

    // 0 deg: forward stays forward
    RotateStickByHeadYaw(0.0f, 1.0f, 0.0f, 0.0f, ox, oy);
    ExpectNear(ox, 0.0f, 1e-4f, "Stick 0deg X");
    ExpectNear(oy, 1.0f, 1e-4f, "Stick 0deg Y");

    // Head turned +90 deg left (OpenXR yaw = +pi/2): forward maps to left (-1, 0)
    RotateStickByHeadYaw(0.0f, 1.0f, kHalfPi, 0.0f, ox, oy);
    ExpectNear(ox, -1.0f, 1e-4f, "Stick head left +90deg -> X=-1");
    ExpectNear(oy,  0.0f, 1e-4f, "Stick head left +90deg -> Y=0");

    // Head turned -90 deg right (OpenXR yaw = -pi/2): forward maps to right (+1, 0)
    RotateStickByHeadYaw(0.0f, 1.0f, -kHalfPi, 0.0f, ox, oy);
    ExpectNear(ox, 1.0f, 1e-4f, "Stick head right -90deg -> X=+1");
    ExpectNear(oy, 0.0f, 1e-4f, "Stick head right -90deg -> Y=0");

    // Head turned 180 deg: forward maps to backward (0, -1)
    RotateStickByHeadYaw(0.0f, 1.0f, kPi, 0.0f, ox, oy);
    ExpectNear(ox,  0.0f, 1e-4f, "Stick head 180deg -> X=0");
    ExpectNear(oy, -1.0f, 1e-4f, "Stick head 180deg -> Y=-1");

    // Recenter yaw cancellation (hmdYaw == recenterYaw -> unchanged)
    RotateStickByHeadYaw(0.4f, 0.7f, 0.85f, 0.85f, ox, oy);
    ExpectNear(ox, 0.4f, 1e-4f, "Stick recenter cancel X");
    ExpectNear(oy, 0.7f, 1e-4f, "Stick recenter cancel Y");
}

void TestFirstPersonEyeAndHandAlignment() {
    constexpr float kDeg = 3.14159265359f / 180.0f;
    VRConfig cfg{};
    cfg.WorldScale = 42.0f;
    cfg.PitchFollowScale = 0.0f;

    const AnchorPose anchor{{120.0f, -240.0f, 80.0f}, 37.0f * kDeg, 0.0f};
    const RecenterState rec{{0.15f, -0.08f, -0.12f}, -22.0f * kDeg, 0.0f, true};
    const XrPosef headPose{QuatAxisAngle(0.0f, 1.0f, 0.0f, 15.0f * kDeg), {0.32f, 0.04f, -0.35f}};
    const XrPosef gripPose{QuatAxisAngle(1.0f, 0.0f, 0.0f, -20.0f * kDeg), {0.58f, -0.18f, -0.82f}};

    // Eye world position from BuildUE3EyeViewMatrix
    const FMatrix vm = BuildUE3EyeViewMatrix(anchor, headPose, rec, cfg);
    FVector eyeWorld{};
    float eyeYaw = 0.0f, eyePitch = 0.0f;
    ExtractAnchorFromUE3ViewMatrix(vm, eyeWorld, eyeYaw, eyePitch);

    // Hand world position from ComputeWorldPoseFromOpenXR using exact same anchorNow / scale / recenter
    FVector handWorld{};
    FQuat handQuat{};
    ComputeWorldPoseFromOpenXR(anchor, gripPose, rec, cfg.WorldScale, 0.0f, handWorld, handQuat);

    // Expected hand - eye delta in UE3 world space
    const XrVector3f rawDelta{
        gripPose.position.x - headPose.position.x,
        gripPose.position.y - headPose.position.y,
        gripPose.position.z - headPose.position.z
    };
    const float cr = std::cos(-rec.YawRad), sr = std::sin(-rec.YawRad);
    const XrVector3f recDelta{
        cr * rawDelta.x + sr * rawDelta.z,
        rawDelta.y,
        -sr * rawDelta.x + cr * rawDelta.z
    };
    const FVector localDelta = TransformOpenXRToUE3Local(recDelta.x, recDelta.y, recDelta.z, 42.0f);
    const float ca = std::cos(anchor.YawRad), sa = std::sin(anchor.YawRad);
    const FVector expectedDelta{
        localDelta.X * ca - localDelta.Y * sa,
        localDelta.X * sa + localDelta.Y * ca,
        localDelta.Z
    };

    ExpectNear(handWorld.X - eyeWorld.X, expectedDelta.X, 1e-3f, "1:1 hand-eye alignment X");
    ExpectNear(handWorld.Y - eyeWorld.Y, expectedDelta.Y, 1e-3f, "1:1 hand-eye alignment Y");
    ExpectNear(handWorld.Z - eyeWorld.Z, expectedDelta.Z, 1e-3f, "1:1 hand-eye alignment Z");
}

void TestHandLocalRotationOffset() {
    const FQuat id{0.0f, 0.0f, 0.0f, 1.0f};

    // Zero offset leaves identity unchanged
    const FQuat qZero = ApplyHandLocalRotationOffset(id, 1, 0.0f, 0.0f, 0.0f);
    ExpectNear(qZero.W, 1.0f, 1e-5f, "HandOffset zero W");
    ExpectNear(QuatRotateVector(qZero, {1.0f, 0.0f, 0.0f}).X, 1.0f, 1e-5f, "HandOffset zero fwd X");

    // +45 deg pitch tilts forward (+X) upward (+Z)
    const FQuat qPitchUp = ApplyHandLocalRotationOffset(id, 1, 45.0f, 0.0f, 0.0f);
    const FVector fUp = QuatRotateVector(qPitchUp, {1.0f, 0.0f, 0.0f});
    ExpectNear(fUp.X, 0.70710678f, 1e-4f, "HandOffset +45 pitch fwd X");
    ExpectNear(fUp.Z, 0.70710678f, 1e-4f, "HandOffset +45 pitch fwd Z");

    // -45 deg pitch tilts forward (+X) downward (-Z)
    const FQuat qPitchDn = ApplyHandLocalRotationOffset(id, 0, -45.0f, 0.0f, 0.0f);
    const FVector fDn = QuatRotateVector(qPitchDn, {1.0f, 0.0f, 0.0f});
    ExpectNear(fDn.X, 0.70710678f, 1e-4f, "HandOffset -45 pitch fwd X");
    ExpectNear(fDn.Z, -0.70710678f, 1e-4f, "HandOffset -45 pitch fwd Z");

    // +30 deg yaw turns left hand outward left (-Y) and right hand outward right (+Y)
    const FVector fYawL = QuatRotateVector(ApplyHandLocalRotationOffset(id, 0, 0.0f, 30.0f, 0.0f), {1.0f, 0.0f, 0.0f});
    const FVector fYawR = QuatRotateVector(ApplyHandLocalRotationOffset(id, 1, 0.0f, 30.0f, 0.0f), {1.0f, 0.0f, 0.0f});
    ExpectNear(fYawL.Y, -0.5f, 1e-4f, "HandOffset +30 yaw left hand outward -Y");
    ExpectNear(fYawR.Y,  0.5f, 1e-4f, "HandOffset +30 yaw right hand outward +Y");

    // +90 deg roll rolls left hand thumb (+Z) inward right (+Y) and right hand thumb (+Z) inward left (-Y)
    const FVector uRollL = QuatRotateVector(ApplyHandLocalRotationOffset(id, 0, 0.0f, 0.0f, 90.0f), {0.0f, 0.0f, 1.0f});
    const FVector uRollR = QuatRotateVector(ApplyHandLocalRotationOffset(id, 1, 0.0f, 0.0f, 90.0f), {0.0f, 0.0f, 1.0f});
    ExpectNear(uRollL.Y,  1.0f, 1e-4f, "HandOffset +90 roll left thumb inward +Y");
    ExpectNear(uRollR.Y, -1.0f, 1e-4f, "HandOffset +90 roll right thumb inward -Y");
}

void TestSleeveRefPosePhysicsOverride() {
    // 21-bone HatKidBody-like rig with multi-bone sleeve subtree (R_SleeveTip under R_SleeveJNT)
    const std::vector<std::string> names = {
        "Root",                 // 0
        "bip_spine01",          // 1
        "bip_spine02",          // 2
        "bip_neck",             // 3
        "bip_hat01",            // 4
        "bip_armL02",           // 5
        "bip_armL03",           // 6
        "bip_handL_base",       // 7
        "bip_handL_pinky01",    // 8
        "bip_handL_middle01",   // 9
        "bip_handL_thumb01",    // 10
        "L_SleeveJNT",          // 11
        "bip_armR02",           // 12
        "bip_armR03",           // 13
        "bip_handR_base",       // 14
        "bip_handR_pinky01",    // 15
        "bip_handR_middle01",   // 16
        "bip_handR_thumb01",    // 17
        "bip_ItemPalmR01",      // 18
        "R_SleeveJNT",          // 19
        "R_SleeveTip"           // 20
    };
    const std::vector<int32_t> parents = {
        0, 0, 1, 2, 3,
        2, 5, 6, 7, 7, 7, 6,
        2, 12, 13, 14, 14, 14, 14, 13, 19
    };

    SkeletonBoneMap map = BuildBoneMapFromHierarchy(names, parents);
    ExpectTrue(map.LeftForeArmExtras.size() == 1 && map.LeftForeArmExtras[0] == 11, "RefPose test LeftForeArmExtras == {11}");
    ExpectTrue(map.RightForeArmExtras.size() == 2 && map.RightForeArmExtras[0] == 19 && map.RightForeArmExtras[1] == 20, "RefPose test RightForeArmExtras == {19,20}");

    const size_t n = names.size();
    map.RefPose.ParentIndices = parents;
    map.RefPose.LocalPos.assign(n, {0.0f, 0.0f, 0.0f});
    map.RefPose.LocalRot.assign(n, {0.0f, 0.0f, 0.0f, 1.0f});
    map.RefPose.Valid.assign(n, 0);

    auto setRef = [&](int idx, const FVector& p, const FQuat& q) {
        map.RefPose.LocalPos[static_cast<size_t>(idx)] = p;
        map.RefPose.LocalRot[static_cast<size_t>(idx)] = QuatNormalize(q);
        map.RefPose.Valid[static_cast<size_t>(idx)] = 1;
    };

    // Exact HatKidBody bind-pose local transforms from Startup.upk
    const FQuat qArmL03Ref{0.0f, 0.0f, -0.0146f, -0.9999f};
    const FQuat qHandLRef{0.9222f, -0.2743f, 0.0546f, 0.2672f};
    const FQuat qSleeveLRef = QuatNormalize({0.7036f, -0.0267f, 0.0266f, -0.7096f});
    const FQuat qArmR03Ref{0.0f, 0.0f, -0.0256f, -0.9997f};
    const FQuat qHandRRef{0.0079f, -0.0017f, 0.0413f, -0.9991f};
    const FQuat qSleeveRRef = QuatNormalize({-0.7064f, 0.0307f, 0.0307f, -0.7064f});
    const FQuat qIdentity{0.0f, 0.0f, 0.0f, 1.0f};

    setRef(6,  {7.38f, -0.11f, 0.0f},  qArmL03Ref);
    setRef(7,  {6.98f,  0.11f, 0.0f},  qHandLRef);
    setRef(11, {6.98f,  0.11f, 0.0f},  qSleeveLRef);
    setRef(13, {-7.38f, 0.0f,  0.0f},  qArmR03Ref);
    setRef(14, {-6.98f, 0.0f,  0.0f},  qHandRRef);
    setRef(19, {-6.98f, 0.0f,  0.0f},  qSleeveRRef);
    setRef(20, {0.0f,   0.0f, -2.0f},  qIdentity);

    auto makeAtom = [](float x, float y, float z, const FQuat& q = {0.0f, 0.0f, 0.0f, 1.0f}) -> FBoneAtom {
        return {{1.0f, 1.0f, 1.0f, 0.0f}, q, {x, y, z, 0.0f}};
    };
    auto composeChild = [&](const FBoneAtom& parent, int idx) -> FBoneAtom {
        const FVector pPos{parent.Translation[0], parent.Translation[1], parent.Translation[2]};
        const FVector off = QuatRotateVector(parent.Rotation, map.RefPose.LocalPos[static_cast<size_t>(idx)]);
        return makeAtom(pPos.X + off.X, pPos.Y + off.Y, pPos.Z + off.Z,
            QuatNormalize(QuatMultiply(parent.Rotation, map.RefPose.LocalRot[static_cast<size_t>(idx)])));
    };
    auto dist3 = [](const FBoneAtom& a, const FBoneAtom& b) -> float {
        const float dx = a.Translation[0] - b.Translation[0];
        const float dy = a.Translation[1] - b.Translation[1];
        const float dz = a.Translation[2] - b.Translation[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    auto qAbsDot = [](const FQuat& a, const FQuat& b) -> float {
        return std::fabs(a.X * b.X + a.Y * b.Y + a.Z * b.Z + a.W * b.W);
    };

    auto buildCleanPose = [&](FBoneAtom bones[21]) {
        bones[0]  = makeAtom(0.0f, 0.75f, 25.56f);
        bones[1]  = makeAtom(0.0f, 0.75f, 31.90f);
        bones[2]  = makeAtom(0.0f, -0.07f, 38.87f);
        bones[3]  = makeAtom(0.0f, 0.95f, 44.56f);
        bones[4]  = makeAtom(0.0f, 0.95f, 63.98f);
        bones[5]  = makeAtom(8.76f, -0.05f, 41.49f);
        bones[6]  = composeChild(bones[5], 6);
        bones[7]  = composeChild(bones[6], 7);
        bones[8]  = makeAtom(bones[7].Translation[0] + 4.18f, bones[7].Translation[1] - 1.98f, bones[7].Translation[2] + 1.16f);
        bones[9]  = makeAtom(bones[7].Translation[0] + 4.02f, bones[7].Translation[1] + 0.44f, bones[7].Translation[2] + 1.12f);
        bones[10] = makeAtom(bones[7].Translation[0] + 3.07f, bones[7].Translation[1] + 2.26f, bones[7].Translation[2] + 0.02f);
        bones[11] = composeChild(bones[6], 11);
        bones[12] = makeAtom(-8.76f, -0.05f, 41.49f);
        bones[13] = composeChild(bones[12], 13);
        bones[14] = composeChild(bones[13], 14);
        bones[15] = makeAtom(bones[14].Translation[0] - 4.20f, bones[14].Translation[1] - 1.91f, bones[14].Translation[2] + 1.20f);
        bones[16] = makeAtom(bones[14].Translation[0] - 4.01f, bones[14].Translation[1] + 0.50f, bones[14].Translation[2] + 1.12f);
        bones[17] = makeAtom(bones[14].Translation[0] - 3.05f, bones[14].Translation[1] + 2.29f, bones[14].Translation[2] - 0.01f);
        bones[18] = makeAtom(bones[14].Translation[0] - 4.70f, bones[14].Translation[1] - 0.03f, bones[14].Translation[2] + 0.31f);
        bones[19] = composeChild(bones[13], 19);
        bones[20] = composeChild(bones[19], 20);
    };

    auto injectPhysicsFlop = [](FBoneAtom bones[21]) {
        const FQuat qFlop = QuatFromAxisAngle({0.577f, 0.577f, 0.577f}, 95.0f * (3.14159265f / 180.0f));
        for (int idx : {11, 19, 20}) {
            bones[idx].Translation[0] += 3.5f;
            bones[idx].Translation[1] -= 4.0f;
            bones[idx].Translation[2] += 5.9f; // ~8 uu displacement
            bones[idx].Rotation = QuatNormalize(QuatMultiply(qFlop, bones[idx].Rotation));
        }
    };

    auto verifySleeves = [&](const FBoneAtom bones[21], const char* label) {
        ExpectNear(dist3(bones[7], bones[11]), 0.0f, 1e-2f, (std::string(label) + " L_SleeveJNT welded").c_str());
        ExpectNear(dist3(bones[14], bones[19]), 0.0f, 1e-2f, (std::string(label) + " R_SleeveJNT welded").c_str());

        auto dot3 = [](const FVector& a, const FVector& b) -> float {
            return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        };
        auto norm3 = [](const FVector& v) -> FVector {
            const float l = std::sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
            return (l > 1e-6f) ? FVector{v.X / l, v.Y / l, v.Z / l} : FVector{0.0f, 0.0f, 0.0f};
        };
        auto atomSub = [](const FBoneAtom& a, const FBoneAtom& b) -> FVector {
            return {a.Translation[0] - b.Translation[0], a.Translation[1] - b.Translation[1], a.Translation[2] - b.Translation[2]};
        };
        auto expectedSwing = [&](int lowerIdx, int handIdx, int midIdx) -> FQuat {
            const FVector foreDir = norm3(atomSub(bones[handIdx], bones[lowerIdx]));
            const FVector palmDir = norm3(atomSub(bones[midIdx], bones[handIdx]));
            FQuat rawSwing = QuatFromTo(foreDir, palmDir);
            if (rawSwing.W < 0.0f) {
                rawSwing = {-rawSwing.X, -rawSwing.Y, -rawSwing.Z, -rawSwing.W};
            }
            const float clampedW = std::max(-1.0f, std::min(1.0f, rawSwing.W));
            const float swingAngle = 2.0f * std::acos(clampedW);
            if (swingAngle > 1e-4f) {
                const float maxBend = 80.0f * (3.14159265f / 180.0f);
                const float targetAngle = std::min(swingAngle * 0.90f, maxBend);
                return QuatSlerp({0.0f, 0.0f, 0.0f, 1.0f}, rawSwing, targetAngle / swingAngle);
            }
            return {0.0f, 0.0f, 0.0f, 1.0f};
        };

        const FQuat expSwingL = expectedSwing(6, 7, 9);
        const FQuat expSwingR = expectedSwing(13, 14, 16);
        const FQuat expL = QuatNormalize(QuatMultiply(expSwingL, QuatMultiply(bones[6].Rotation, qSleeveLRef)));
        const FQuat expR = QuatNormalize(QuatMultiply(expSwingR, QuatMultiply(bones[13].Rotation, qSleeveRRef)));
        ExpectTrue(qAbsDot(bones[11].Rotation, expL) > 0.9995f, (std::string(label) + " L_SleeveJNT swung forearm rot").c_str());
        ExpectTrue(qAbsDot(bones[19].Rotation, expR) > 0.9995f, (std::string(label) + " R_SleeveJNT swung forearm rot").c_str());

        const FVector palmDirL = norm3(atomSub(bones[9], bones[7]));
        const FVector palmDirR = norm3(atomSub(bones[16], bones[14]));
        const FVector leftCuffDir = QuatRotateVector(bones[11].Rotation, {1.0f, 0.0f, 0.0f});
        const FVector rightCuffDir = QuatRotateVector(bones[19].Rotation, {-1.0f, 0.0f, 0.0f});
        ExpectTrue(dot3(leftCuffDir, palmDirL) > 0.97f, (std::string(label) + " L_SleeveJNT aims toward palm").c_str());
        ExpectTrue(dot3(rightCuffDir, palmDirR) > 0.97f, (std::string(label) + " R_SleeveJNT aims toward palm").c_str());

        ExpectNear(dist3(bones[19], bones[20]), 2.0f, 1e-3f, (std::string(label) + " R_SleeveTip unstretched len 2.0").c_str());
    };

    // Case A: normal reach + sharp 75 deg wrist pitch + 60 deg roll
    {
        FBoneAtom bones[21]{};
        buildCleanPose(bones);
        injectPhysicsFlop(bones);

        VRPoseTargetsComp targets{};
        targets.HeadValid = true;
        targets.HeadRelRot = qIdentity;
        targets.LeftHandValid = true;
        targets.LeftHandPos = {7.0f, 10.0f, 40.0f};
        targets.LeftHandRelRot = qIdentity;
        targets.RightHandValid = true;
        targets.RightHandPos = {-7.0f, 10.0f, 40.0f};
        targets.RightHandRelRot = QuatNormalize(QuatMultiply(
            QuatFromAxisAngle({0.0f, 1.0f, 0.0f}, -75.0f * (3.14159265f / 180.0f)),
            QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, 60.0f * (3.14159265f / 180.0f))));
        targets.FirstPerson = true;

        ApplyHeadAndBodyIK(bones, 21, map, targets, 1.0f, true, 45.0f, 2.5f);
        verifySleeves(bones, "CaseA_WristBend");
    }

    // Case B: stretched reach (maxArmStretch = 2.5f, target 24 uu from shoulder)
    {
        FBoneAtom bones[21]{};
        buildCleanPose(bones);
        injectPhysicsFlop(bones);

        VRPoseTargetsComp targets{};
        targets.HeadValid = true;
        targets.HeadRelRot = qIdentity;
        targets.LeftHandValid = true;
        targets.LeftHandPos = {8.76f, 23.95f, 41.49f};
        targets.LeftHandRelRot = qIdentity;
        targets.RightHandValid = true;
        targets.RightHandPos = {-8.76f, 23.95f, 41.49f};
        targets.RightHandRelRot = qIdentity;
        targets.FirstPerson = true;

        ApplyHeadAndBodyIK(bones, 21, map, targets, 1.0f, true, 45.0f, 2.5f);
        verifySleeves(bones, "CaseB_Stretched");
    }

    // Case C: repeated re-entry simulating Hook_BlendInPhysics re-runs
    {
        FBoneAtom clean[21]{};
        buildCleanPose(clean);

        VRPoseTargetsComp targets{};
        targets.HeadValid = true;
        targets.HeadRelRot = qIdentity;
        targets.LeftHandValid = true;
        targets.LeftHandPos = {6.0f, 13.0f, 43.0f};
        targets.LeftHandRelRot = qIdentity;
        targets.RightHandValid = true;
        targets.RightHandPos = {-6.0f, 13.0f, 43.0f};
        targets.RightHandRelRot = QuatFromAxisAngle({0.0f, 1.0f, 0.0f}, -50.0f * (3.14159265f / 180.0f));
        targets.FirstPerson = true;

        FBoneAtom bones[21]{};
        for (int iter = 0; iter < 3; ++iter) {
            std::memcpy(bones, clean, sizeof(clean));
            injectPhysicsFlop(bones);
            ApplyHeadAndBodyIK(bones, 21, map, targets, 1.0f, true, 45.0f, 2.5f);
            verifySleeves(bones, "CaseC_BlendInPhysicsRerun");
        }
    }

    // Case D: wrist-roll invariance (no candy-wrapper sleeve twist when rolling hand around palm axis)
    {
        FBoneAtom bonesRoll0[21]{};
        FBoneAtom bonesRoll120[21]{};
        buildCleanPose(bonesRoll0);
        buildCleanPose(bonesRoll120);

        const FQuat qPitch = QuatFromAxisAngle({0.0f, 1.0f, 0.0f}, -40.0f * (3.14159265f / 180.0f));
        const FQuat qRoll120 = QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, 120.0f * (3.14159265f / 180.0f));

        VRPoseTargetsComp t0{};
        t0.HeadValid = true;
        t0.HeadRelRot = qIdentity;
        t0.LeftHandValid = true;
        t0.LeftHandPos = {7.0f, 10.0f, 40.0f};
        t0.LeftHandRelRot = qIdentity;
        t0.RightHandValid = true;
        t0.RightHandPos = {-7.0f, 10.0f, 40.0f};
        t0.RightHandRelRot = qPitch;
        t0.FirstPerson = true;

        VRPoseTargetsComp t120 = t0;
        t120.RightHandRelRot = QuatNormalize(QuatMultiply(qPitch, qRoll120));

        ApplyHeadAndBodyIK(bonesRoll0, 21, map, t0, 1.0f, true, 45.0f, 2.5f);
        ApplyHeadAndBodyIK(bonesRoll120, 21, map, t120, 1.0f, true, 45.0f, 2.5f);

        ExpectTrue(qAbsDot(bonesRoll0[19].Rotation, bonesRoll120[19].Rotation) > 0.999f,
            "CaseD_WristRollInvariance R_SleeveJNT zero twist");
    }
}

void TestShaderCompilation() {
    CompiledBlitShaders shaders;
    std::string err;
    bool ok = CompileBlitShaders(shaders, err);
    if (!ok) {
        std::printf("FAIL: Shader compilation failed: %s\n", err.c_str());
        ++g_failures;
        return;
    }
    ExpectTrue(shaders.FullscreenVS && shaders.FullscreenVS->GetBufferSize() > 0, "FullscreenVS bytecode");
    ExpectTrue(shaders.EyeBlitPS && shaders.EyeBlitPS->GetBufferSize() > 0, "EyeBlitPS bytecode");
    ExpectTrue(shaders.HudDiffPS && shaders.HudDiffPS->GetBufferSize() > 0, "HudDiffPS bytecode");
    ExpectTrue(shaders.LaserVS && shaders.LaserVS->GetBufferSize() > 0, "LaserVS bytecode");
    ExpectTrue(shaders.LaserPS && shaders.LaserPS->GetBufferSize() > 0, "LaserPS bytecode");
}

} // namespace

int main() {
    TestAlignment();
    TestIdentityRoundTrip();
    TestYawPitchDecoupleAndExtract();
    TestStereoTranslationAndHeadRotation();
    TestProjectionMatrix();
    TestXrPitchAndYawPitchQuat();
    TestHudQuadAndRayIntersection();
    TestHudCanvasSizingAndHitboxMapping();
    TestOpenXREyeViewProjMatrix();
    TestPhase2QuatAndWorldPose();
    TestSkeletalIKAndBoneMapping();
    TestHatKidBodyRigAndSleeveIK();
    TestSleeveRefPosePhysicsOverride();
    TestTorsoYawConstraintAndSpineTwist();
    TestVRMeleeTraceSegment();
    TestFirstPersonCrawlCamera();
    TestRotateStickByHeadYaw();
    TestFirstPersonEyeAndHandAlignment();
    TestHandLocalRotationOffset();
    TestVRNetPacketCodec();
    TestVRGestureDetector();
    TestShaderCompilation();

    if (g_failures == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::printf("%d TEST(S) FAILED\n", g_failures);
    return 1;
}
