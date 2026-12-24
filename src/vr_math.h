#pragma once

#include "config.h"

#include <openxr/openxr.h>
#include <cstdint>

namespace HatVR {

struct alignas(16) FMatrix {
    float M[4][4];
};
static_assert(sizeof(FMatrix) == 64 && alignof(FMatrix) == 16, "FMatrix must be 64 bytes and 16-byte aligned");

struct FVector {
    float X;
    float Y;
    float Z;
};
static_assert(sizeof(FVector) == 12, "FVector must be 12 bytes");

struct alignas(16) FQuat {
    float X;
    float Y;
    float Z;
    float W;
};
static_assert(sizeof(FQuat) == 16 && alignof(FQuat) == 16, "FQuat must be 16 bytes and 16-byte aligned");

struct FRotator {
    int32_t Pitch;
    int32_t Yaw;
    int32_t Roll;
};
static_assert(sizeof(FRotator) == 12, "FRotator must be 12 bytes");

struct AnchorPose {
    FVector Position{0.0f, 0.0f, 0.0f};
    float YawRad = 0.0f;
    float PitchRad = 0.0f;
};

struct RecenterState {
    XrVector3f Position{0.0f, 0.0f, 0.0f};
    float YawRad = 0.0f;
    float PitchRad = 0.0f;
    bool HasRecentered = false;
};

struct HudQuadTransform {
    XrPosef Pose{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.8f}};
    float Width = 2.0f;
    float Height = 1.125f;
};

// Extracts camera world position, yaw, and pitch from a UE3 row-vector ViewMatrix
void ExtractAnchorFromUE3ViewMatrix(
    const FMatrix& viewMat,
    FVector& outPos,
    float& outYawRad,
    float& outPitchRad);

// OpenXR orientation helpers (+X right, +Y up, -Z forward)
float ExtractXrYawRad(const XrQuaternionf& q);
float ExtractXrPitchRad(const XrQuaternionf& q);
XrQuaternionf QuatFromYawPitchXr(float yawRad, float pitchRad);
XrVector3f RotateXrVecByQuat(const XrQuaternionf& q, const XrVector3f& v);

// Unified HUD quad transform in OpenXR app space (used by both xrEndFrame and laser raycasting)
HudQuadTransform ComputeHudQuadTransform(
    const XrPosef& headPose,
    const RecenterState& hudAnchor,
    float distance,
    float width,
    float aspectHeightOverWidth,
    bool headLocked,
    bool alignPitch);

// Computes the 2D HUD canvas size inside a backbuffer of (vpW x vpH).
// When targetAspect > 0.1 and vpW/vpH is narrower than targetAspect, shrinks height
// (rounded to even pixels) so Hat_HUD renders uncropped widescreen in [0..hudW) x [0..hudH).
void ComputeHudCanvasSize(
    uint32_t vpW,
    uint32_t vpH,
    float targetAspect,
    uint32_t& outHudW,
    uint32_t& outHudH);

// Maps normalized HUD UV in [0, 1] x [0, 1] to clamped pixel coordinates [0..w-1] x [0..h-1].
void MapHudUvToPixel(
    float u,
    float v,
    uint32_t width,
    uint32_t height,
    int32_t& outX,
    int32_t& outY);

// Ray-plane intersection of controller aim ray with front side of HUD quad
bool IntersectRayWithHudQuad(
    const XrPosef& aimPose,
    const HudQuadTransform& quad,
    float& outU,
    float& outV,
    float& outHitDist,
    XrVector3f& outHitPoint);

// Row-vector D3D12 View-Projection matrix (z_ndc in [0, 1]) in OpenXR app space
FMatrix BuildOpenXREyeViewProjMatrix(
    const XrPosef& eyePose,
    const XrFovf& fov,
    float nearZ,
    float farZ);

// Builds a 16-byte aligned UE3 row-vector ViewMatrix for one eye from the 3rd-person anchor and OpenXR eye pose.
FMatrix BuildUE3EyeViewMatrix(
    const AnchorPose& anchor,
    const XrPosef& xrEyePose,
    const RecenterState& recenter,
    const VRConfig& cfg);

// Builds a 16-byte aligned UE3 asymmetric perspective projection matrix (infinite far plane, Z_prec = 0.999f).
FMatrix BuildUE3ProjectionMatrix(
    const XrFovf& fov,
    float nearPlane);

// Rotates left-stick movement input so forward follows physical VR head yaw relative to recenter yaw.
void RotateStickByHeadYaw(
    float stickX,
    float stickY,
    float hmdYawRadXr,
    float recenterYawRadXr,
    float& outStickX,
    float& outStickY);

// Applies symmetric local-frame (pitch/yaw/roll in degrees) offset to a hand's UE3 world quaternion.
// handIdx: 0 = left hand, 1 = right hand.
// +pitchDeg tilts fingers up (+Z), +yawDeg turns fingers outward, +rollDeg rolls thumb inward (palm down).
FQuat ApplyHandLocalRotationOffset(
    const FQuat& handWorldQuat,
    int handIdx,
    float pitchDeg,
    float yawDeg,
    float rollDeg);

// Utility helpers
FVector RotateVectorByQuat(const XrQuaternionf& q, const FVector& v);
FVector TransformOpenXRToUE3Local(float x, float y, float z, float scale);

// Phase 2 quaternion, matrix, and world-pose helpers
FQuat QuatNormalize(const FQuat& q);
FQuat QuatConjugate(const FQuat& q);
FQuat QuatMultiply(const FQuat& a, const FQuat& b);
FVector QuatRotateVector(const FQuat& q, const FVector& v);
FQuat QuatFromAxisAngle(const FVector& axis, float angleRad);
FQuat QuatFromTo(const FVector& fromUnit, const FVector& toUnit);
FQuat QuatSlerp(const FQuat& a, const FQuat& b, float t);
FVector TransformPointByMatrix(const FMatrix& m, const FVector& p);
FVector InverseTransformPointByRigidMatrix(const FMatrix& m, const FVector& p);
FVector InverseTransformDirByMatrix(const FMatrix& m, const FVector& d);
FQuat MatrixToQuat(const FMatrix& m);
FQuat QuatFromBasisRows(const FVector& rowX, const FVector& rowY, const FVector& rowZ);
void ComputeWorldPoseFromOpenXR(
    const AnchorPose& anchor,
    const XrPosef& xrPose,
    const RecenterState& recenter,
    float worldScale,
    float pitchFollowScale,
    FVector& outWorldPos,
    FQuat& outWorldQuat);
void ExtractClampedHeadEuler(
    const FQuat& relQuat,
    float maxYawRad,
    float maxPitchRad,
    float maxRollRad,
    FQuat& outClampedQuat);

} // namespace HatVR
