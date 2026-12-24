#include "vr_math.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace HatVR {

namespace {

constexpr float kMaxHudPitchRad = 0.610865238f; // 35 degrees

inline float Dot(const FVector& a, const FVector& b) {
    return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
}

inline FVector Add(const FVector& a, const FVector& b) {
    return {a.X + b.X, a.Y + b.Y, a.Z + b.Z};
}

inline FVector Normalize(const FVector& v) {
    float len = std::sqrt(Dot(v, v));
    if (len > 1e-6f) {
        return {v.X / len, v.Y / len, v.Z / len};
    }
    return {1.0f, 0.0f, 0.0f};
}

inline FVector LocalToAnchorWorld(const FVector& localFwdRightUp, float yawRad, float pitchRad) {
    const float cy = std::cos(yawRad);
    const float sy = std::sin(yawRad);
    const float cp = std::cos(pitchRad);
    const float sp = std::sin(pitchRad);

    const FVector anchorFwd{cy * cp, sy * cp, sp};
    const FVector anchorRight{-sy, cy, 0.0f};
    const FVector anchorUp{-cy * sp, -sy * sp, cp};

    return {
        localFwdRightUp.X * anchorFwd.X + localFwdRightUp.Y * anchorRight.X + localFwdRightUp.Z * anchorUp.X,
        localFwdRightUp.X * anchorFwd.Y + localFwdRightUp.Y * anchorRight.Y + localFwdRightUp.Z * anchorUp.Y,
        localFwdRightUp.X * anchorFwd.Z + localFwdRightUp.Y * anchorRight.Z + localFwdRightUp.Z * anchorUp.Z
    };
}

inline XrVector3f RotateXrAroundY(const XrVector3f& v, float angleRad) {
    const float c = std::cos(angleRad);
    const float s = std::sin(angleRad);
    return {
        c * v.x + s * v.z,
        v.y,
        -s * v.x + c * v.z
    };
}

inline FMatrix MulMat(const FMatrix& a, const FMatrix& b) {
    FMatrix r{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.M[i][j] =
                a.M[i][0] * b.M[0][j] +
                a.M[i][1] * b.M[1][j] +
                a.M[i][2] * b.M[2][j] +
                a.M[i][3] * b.M[3][j];
        }
    }
    return r;
}

} // namespace

XrVector3f RotateXrVecByQuat(const XrQuaternionf& q, const XrVector3f& v) {
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);

    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx)
    };
}

FVector RotateVectorByQuat(const XrQuaternionf& q, const FVector& v) {
    XrVector3f r = RotateXrVecByQuat(q, {v.X, v.Y, v.Z});
    return {r.x, r.y, r.z};
}

FVector TransformOpenXRToUE3Local(float x, float y, float z, float scale) {
    return {
        -z * scale, // fwd
         x * scale, // right
         y * scale  // up
    };
}

float ExtractXrYawRad(const XrQuaternionf& q) {
    XrVector3f fwd = RotateXrVecByQuat(q, {0.0f, 0.0f, -1.0f});
    return std::atan2(-fwd.x, -fwd.z);
}

float ExtractXrPitchRad(const XrQuaternionf& q) {
    XrVector3f fwd = RotateXrVecByQuat(q, {0.0f, 0.0f, -1.0f});
    return std::asin(std::clamp(fwd.y, -1.0f, 1.0f));
}

XrQuaternionf QuatFromYawPitchXr(float yawRad, float pitchRad) {
    const float hy = yawRad * 0.5f;
    const float hp = pitchRad * 0.5f;
    const float cy = std::cos(hy);
    const float sy = std::sin(hy);
    const float cp = std::cos(hp);
    const float sp = std::sin(hp);
    // q = qYaw(+Y) * qPitch(+X), zero roll
    return {
        cy * sp,
        sy * cp,
        -sy * sp,
        cy * cp
    };
}

HudQuadTransform ComputeHudQuadTransform(
    const XrPosef& headPose,
    const RecenterState& hudAnchor,
    float distance,
    float width,
    float aspectHeightOverWidth,
    bool headLocked,
    bool alignPitch) {
    HudQuadTransform out{};
    out.Width = width;
    out.Height = width * aspectHeightOverWidth;

    if (headLocked) {
        const XrVector3f fwd = RotateXrVecByQuat(headPose.orientation, {0.0f, 0.0f, -distance});
        out.Pose.orientation = headPose.orientation;
        out.Pose.position = {
            headPose.position.x + fwd.x,
            headPose.position.y + fwd.y,
            headPose.position.z + fwd.z
        };
    } else {
        const float pitch = alignPitch ? std::clamp(hudAnchor.PitchRad, -kMaxHudPitchRad, kMaxHudPitchRad) : 0.0f;
        const XrQuaternionf orient = QuatFromYawPitchXr(hudAnchor.YawRad, pitch);
        const XrVector3f fwd = RotateXrVecByQuat(orient, {0.0f, 0.0f, -distance});
        out.Pose.orientation = orient;
        out.Pose.position = {
            hudAnchor.Position.x + fwd.x,
            hudAnchor.Position.y + fwd.y,
            hudAnchor.Position.z + fwd.z
        };
    }
    return out;
}

void ComputeHudCanvasSize(
    uint32_t vpW,
    uint32_t vpH,
    float targetAspect,
    uint32_t& outHudW,
    uint32_t& outHudH) {
    if (vpW == 0 || vpH == 0 || targetAspect <= 0.1f) {
        outHudW = vpW;
        outHudH = vpH;
        return;
    }

    const double curAspect = static_cast<double>(vpW) / static_cast<double>(vpH);
    if (curAspect < static_cast<double>(targetAspect) - 0.01) {
        outHudW = vpW;
        uint32_t h = static_cast<uint32_t>(std::lround(static_cast<double>(vpW) / static_cast<double>(targetAspect)));
        h = (h + 1u) & ~1u;
        const uint32_t minH = std::min(vpH, 256u);
        outHudH = std::clamp(h, minH, vpH);
    } else {
        outHudW = vpW;
        outHudH = vpH;
    }
}

void MapHudUvToPixel(
    float u,
    float v,
    uint32_t width,
    uint32_t height,
    int32_t& outX,
    int32_t& outY) {
    if (width == 0 || height == 0) {
        outX = 0;
        outY = 0;
        return;
    }
    outX = std::clamp(
        static_cast<int32_t>(std::lround(static_cast<double>(u) * static_cast<double>(width))),
        0, static_cast<int32_t>(width) - 1);
    outY = std::clamp(
        static_cast<int32_t>(std::lround(static_cast<double>(v) * static_cast<double>(height))),
        0, static_cast<int32_t>(height) - 1);
}

bool IntersectRayWithHudQuad(
    const XrPosef& aimPose,
    const HudQuadTransform& quad,
    float& outU,
    float& outV,
    float& outHitDist,
    XrVector3f& outHitPoint) {
    if (quad.Width <= 1e-4f || quad.Height <= 1e-4f) {
        return false;
    }

    const XrVector3f origin = aimPose.position;
    const XrVector3f dir = RotateXrVecByQuat(aimPose.orientation, {0.0f, 0.0f, -1.0f});

    const XrQuaternionf qInv{
        -quad.Pose.orientation.x,
        -quad.Pose.orientation.y,
        -quad.Pose.orientation.z,
         quad.Pose.orientation.w
    };
    const XrVector3f relOrig{
        origin.x - quad.Pose.position.x,
        origin.y - quad.Pose.position.y,
        origin.z - quad.Pose.position.z
    };
    const XrVector3f oLoc = RotateXrVecByQuat(qInv, relOrig);
    const XrVector3f dLoc = RotateXrVecByQuat(qInv, dir);

    // Must hit the front (+Z facing) side of the quad
    if (dLoc.z >= -1e-4f) {
        return false;
    }
    const float t = -oLoc.z / dLoc.z;
    if (t <= 0.05f || t >= 15.0f) {
        return false;
    }

    const float hitX = oLoc.x + dLoc.x * t;
    const float hitY = oLoc.y + dLoc.y * t;
    const float u = hitX / quad.Width + 0.5f;
    const float v = 0.5f - hitY / quad.Height;

    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return false;
    }

    outU = u;
    outV = v;
    outHitDist = t;
    outHitPoint = {
        origin.x + dir.x * t,
        origin.y + dir.y * t,
        origin.z + dir.z * t
    };
    return true;
}

FMatrix BuildOpenXREyeViewProjMatrix(
    const XrPosef& eyePose,
    const XrFovf& fov,
    float nearZ,
    float farZ) {
    const XrVector3f right = RotateXrVecByQuat(eyePose.orientation, {1.0f, 0.0f, 0.0f});
    const XrVector3f up    = RotateXrVecByQuat(eyePose.orientation, {0.0f, 1.0f, 0.0f});
    const XrVector3f fwd   = RotateXrVecByQuat(eyePose.orientation, {0.0f, 0.0f, -1.0f});
    const XrVector3f p = eyePose.position;

    FMatrix view{};
    view.M[0][0] = right.x; view.M[0][1] = up.x; view.M[0][2] = fwd.x; view.M[0][3] = 0.0f;
    view.M[1][0] = right.y; view.M[1][1] = up.y; view.M[1][2] = fwd.y; view.M[1][3] = 0.0f;
    view.M[2][0] = right.z; view.M[2][1] = up.z; view.M[2][2] = fwd.z; view.M[2][3] = 0.0f;
    view.M[3][0] = -(p.x * right.x + p.y * right.y + p.z * right.z);
    view.M[3][1] = -(p.x * up.x    + p.y * up.y    + p.z * up.z);
    view.M[3][2] = -(p.x * fwd.x   + p.y * fwd.y   + p.z * fwd.z);
    view.M[3][3] = 1.0f;

    const float tanL = std::tan(fov.angleLeft);
    const float tanR = std::tan(fov.angleRight);
    const float tanU = std::tan(fov.angleUp);
    const float tanD = std::tan(fov.angleDown);
    const float w = tanR - tanL;
    const float h = tanU - tanD;
    const float zScale = farZ / (farZ - nearZ);

    FMatrix proj{};
    proj.M[0][0] = 2.0f / w;
    proj.M[1][1] = 2.0f / h;
    proj.M[2][0] = -(tanR + tanL) / w;
    proj.M[2][1] = -(tanU + tanD) / h;
    proj.M[2][2] = zScale;
    proj.M[2][3] = 1.0f;
    proj.M[3][2] = -nearZ * zScale;

    return MulMat(view, proj);
}

void ExtractAnchorFromUE3ViewMatrix(
    const FMatrix& viewMat,
    FVector& outPos,
    float& outYawRad,
    float& outPitchRad) {
    const FVector right{viewMat.M[0][0], viewMat.M[1][0], viewMat.M[2][0]};
    const FVector up   {viewMat.M[0][1], viewMat.M[1][1], viewMat.M[2][1]};
    const FVector fwd  {viewMat.M[0][2], viewMat.M[1][2], viewMat.M[2][2]};

    const float tx = viewMat.M[3][0];
    const float ty = viewMat.M[3][1];
    const float tz = viewMat.M[3][2];

    outPos = {
        -(tx * right.X + ty * up.X + tz * fwd.X),
        -(tx * right.Y + ty * up.Y + tz * fwd.Y),
        -(tx * right.Z + ty * up.Z + tz * fwd.Z)
    };

    const FVector fwdN = Normalize(fwd);
    outYawRad = std::atan2(fwdN.Y, fwdN.X);
    outPitchRad = std::asin(std::clamp(fwdN.Z, -1.0f, 1.0f));
}

FMatrix BuildUE3EyeViewMatrix(
    const AnchorPose& anchor,
    const XrPosef& xrEyePose,
    const RecenterState& recenter,
    const VRConfig& cfg) {
    const XrVector3f relPosXr{
        xrEyePose.position.x - recenter.Position.x,
        xrEyePose.position.y - recenter.Position.y,
        xrEyePose.position.z - recenter.Position.z
    };
    const XrVector3f recPosXr = RotateXrAroundY(relPosXr, -recenter.YawRad);
    const FVector eyeLocalPos = TransformOpenXRToUE3Local(recPosXr.x, recPosXr.y, recPosXr.z, cfg.WorldScale);

    const XrVector3f xrRight = RotateXrAroundY(RotateXrVecByQuat(xrEyePose.orientation, {1.0f, 0.0f, 0.0f}), -recenter.YawRad);
    const XrVector3f xrUp    = RotateXrAroundY(RotateXrVecByQuat(xrEyePose.orientation, {0.0f, 1.0f, 0.0f}), -recenter.YawRad);
    const XrVector3f xrFwd   = RotateXrAroundY(RotateXrVecByQuat(xrEyePose.orientation, {0.0f, 0.0f, -1.0f}), -recenter.YawRad);

    const FVector localRight{-xrRight.z, xrRight.x, xrRight.y};
    const FVector localUp   {-xrUp.z,    xrUp.x,    xrUp.y};
    const FVector localFwd  {-xrFwd.z,   xrFwd.x,   xrFwd.y};

    const float effectivePitch = anchor.PitchRad * cfg.PitchFollowScale;
    const FVector worldOffset = LocalToAnchorWorld(eyeLocalPos, anchor.YawRad, effectivePitch);
    const FVector camOffset   = LocalToAnchorWorld({cfg.CameraOffsetForward, 0.0f, cfg.CameraOffsetUp}, anchor.YawRad, effectivePitch);
    const FVector eyeWorldPos = Add(Add(anchor.Position, camOffset), worldOffset);

    const FVector wRight = Normalize(LocalToAnchorWorld(localRight, anchor.YawRad, effectivePitch));
    const FVector wUp    = Normalize(LocalToAnchorWorld(localUp,    anchor.YawRad, effectivePitch));
    const FVector wFwd   = Normalize(LocalToAnchorWorld(localFwd,   anchor.YawRad, effectivePitch));

    FMatrix m{};
    m.M[0][0] = wRight.X; m.M[0][1] = wUp.X; m.M[0][2] = wFwd.X; m.M[0][3] = 0.0f;
    m.M[1][0] = wRight.Y; m.M[1][1] = wUp.Y; m.M[1][2] = wFwd.Y; m.M[1][3] = 0.0f;
    m.M[2][0] = wRight.Z; m.M[2][1] = wUp.Z; m.M[2][2] = wFwd.Z; m.M[2][3] = 0.0f;
    m.M[3][0] = -Dot(eyeWorldPos, wRight);
    m.M[3][1] = -Dot(eyeWorldPos, wUp);
    m.M[3][2] = -Dot(eyeWorldPos, wFwd);
    m.M[3][3] = 1.0f;
    return m;
}

FMatrix BuildUE3ProjectionMatrix(const XrFovf& fov, float nearPlane) {
    const float tanL = std::tan(fov.angleLeft);
    const float tanR = std::tan(fov.angleRight);
    const float tanU = std::tan(fov.angleUp);
    const float tanD = std::tan(fov.angleDown);

    const float w = tanR - tanL;
    const float h = tanU - tanD;
    constexpr float zPrec = 0.999f;

    FMatrix m{};
    std::memset(&m, 0, sizeof(m));
    m.M[0][0] = 2.0f / w;
    m.M[1][1] = 2.0f / h;
    m.M[2][0] = -(tanR + tanL) / w;
    m.M[2][1] = -(tanU + tanD) / h;
    m.M[2][2] = zPrec;
    m.M[2][3] = 1.0f;
    m.M[3][2] = -nearPlane * zPrec;
    return m;
}

namespace {

inline FVector Cross(const FVector& a, const FVector& b) {
    return {
        a.Y * b.Z - a.Z * b.Y,
        a.Z * b.X - a.X * b.Z,
        a.X * b.Y - a.Y * b.X
    };
}

} // namespace

FQuat QuatNormalize(const FQuat& q) {
    const float lenSq = q.X * q.X + q.Y * q.Y + q.Z * q.Z + q.W * q.W;
    if (lenSq > 1e-12f) {
        const float invLen = 1.0f / std::sqrt(lenSq);
        return {q.X * invLen, q.Y * invLen, q.Z * invLen, q.W * invLen};
    }
    return {0.0f, 0.0f, 0.0f, 1.0f};
}

FQuat QuatConjugate(const FQuat& q) {
    return {-q.X, -q.Y, -q.Z, q.W};
}

FQuat QuatMultiply(const FQuat& a, const FQuat& b) {
    return {
        a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
        a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
        a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W,
        a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z
    };
}

FVector QuatRotateVector(const FQuat& q, const FVector& v) {
    // Active rotation matching UE3 USkeletalMeshComponent::GetBoneMatrix (0x69bdf0)
    const float tx = 2.0f * (q.Y * v.Z - q.Z * v.Y);
    const float ty = 2.0f * (q.Z * v.X - q.X * v.Z);
    const float tz = 2.0f * (q.X * v.Y - q.Y * v.X);
    return {
        v.X + q.W * tx + (q.Y * tz - q.Z * ty),
        v.Y + q.W * ty + (q.Z * tx - q.X * tz),
        v.Z + q.W * tz + (q.X * ty - q.Y * tx)
    };
}

FQuat QuatFromAxisAngle(const FVector& axis, float angleRad) {
    const FVector n = Normalize(axis);
    const float half = angleRad * 0.5f;
    const float s = std::sin(half);
    return QuatNormalize({n.X * s, n.Y * s, n.Z * s, std::cos(half)});
}

FQuat QuatFromTo(const FVector& fromUnit, const FVector& toUnit) {
    const FVector u = Normalize(fromUnit);
    const FVector v = Normalize(toUnit);
    const float d = std::clamp(Dot(u, v), -1.0f, 1.0f);

    if (d > 0.9999f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    if (d < -0.9999f) {
        FVector ref = (std::fabs(u.X) < 0.9f) ? FVector{1.0f, 0.0f, 0.0f} : FVector{0.0f, 1.0f, 0.0f};
        FVector ortho = Normalize(Cross(u, ref));
        return {ortho.X, ortho.Y, ortho.Z, 0.0f};
    }

    const FVector c = Cross(u, v);
    return QuatNormalize({c.X, c.Y, c.Z, 1.0f + d});
}

FQuat QuatSlerp(const FQuat& aIn, const FQuat& bIn, float t) {
    const float ct = std::clamp(t, 0.0f, 1.0f);
    FQuat a = QuatNormalize(aIn);
    FQuat b = QuatNormalize(bIn);
    float d = a.X * b.X + a.Y * b.Y + a.Z * b.Z + a.W * b.W;
    if (d < 0.0f) {
        d = -d;
        b = {-b.X, -b.Y, -b.Z, -b.W};
    }
    if (d > 0.9995f) {
        return QuatNormalize({
            a.X + (b.X - a.X) * ct,
            a.Y + (b.Y - a.Y) * ct,
            a.Z + (b.Z - a.Z) * ct,
            a.W + (b.W - a.W) * ct
        });
    }
    const float theta0 = std::acos(std::clamp(d, -1.0f, 1.0f));
    const float theta = theta0 * ct;
    const float sinTheta = std::sin(theta);
    const float sinTheta0 = std::sin(theta0);
    const float s0 = std::cos(theta) - d * sinTheta / sinTheta0;
    const float s1 = sinTheta / sinTheta0;
    return QuatNormalize({
        a.X * s0 + b.X * s1,
        a.Y * s0 + b.Y * s1,
        a.Z * s0 + b.Z * s1,
        a.W * s0 + b.W * s1
    });
}

FVector TransformPointByMatrix(const FMatrix& m, const FVector& p) {
    return {
        p.X * m.M[0][0] + p.Y * m.M[1][0] + p.Z * m.M[2][0] + m.M[3][0],
        p.X * m.M[0][1] + p.Y * m.M[1][1] + p.Z * m.M[2][1] + m.M[3][1],
        p.X * m.M[0][2] + p.Y * m.M[1][2] + p.Z * m.M[2][2] + m.M[3][2]
    };
}

FVector InverseTransformPointByRigidMatrix(const FMatrix& m, const FVector& p) {
    const FVector d{p.X - m.M[3][0], p.Y - m.M[3][1], p.Z - m.M[3][2]};
    const FVector r0{m.M[0][0], m.M[0][1], m.M[0][2]};
    const FVector r1{m.M[1][0], m.M[1][1], m.M[1][2]};
    const FVector r2{m.M[2][0], m.M[2][1], m.M[2][2]};
    const float s0 = Dot(r0, r0);
    const float s1 = Dot(r1, r1);
    const float s2 = Dot(r2, r2);
    return {
        (s0 > 1e-8f) ? Dot(d, r0) / s0 : 0.0f,
        (s1 > 1e-8f) ? Dot(d, r1) / s1 : 0.0f,
        (s2 > 1e-8f) ? Dot(d, r2) / s2 : 0.0f
    };
}

FVector InverseTransformDirByMatrix(const FMatrix& m, const FVector& d) {
    const FVector r0{m.M[0][0], m.M[0][1], m.M[0][2]};
    const FVector r1{m.M[1][0], m.M[1][1], m.M[1][2]};
    const FVector r2{m.M[2][0], m.M[2][1], m.M[2][2]};
    const float l0 = std::sqrt(Dot(r0, r0));
    const float l1 = std::sqrt(Dot(r1, r1));
    const float l2 = std::sqrt(Dot(r2, r2));
    return Normalize({
        (l0 > 1e-6f) ? Dot(d, r0) / l0 : 0.0f,
        (l1 > 1e-6f) ? Dot(d, r1) / l1 : 0.0f,
        (l2 > 1e-6f) ? Dot(d, r2) / l2 : 0.0f
    });
}

FQuat QuatFromBasisRows(const FVector& rowXIn, const FVector& rowYIn, const FVector& rowZIn) {
    const FVector r0 = Normalize(rowXIn);
    const FVector r1 = Normalize(rowYIn);
    const FVector r2 = Normalize(rowZIn);

    // For row-vector active matrix R where row i = QuatRotateVector(q, e_i),
    // R^T has columns e_i rotated by q. Shepperd's method on R_col = R^T:
    const float m00 = r0.X, m01 = r1.X, m02 = r2.X;
    const float m10 = r0.Y, m11 = r1.Y, m12 = r2.Y;
    const float m20 = r0.Z, m21 = r1.Z, m22 = r2.Z;

    FQuat q{};
    const float trace = m00 + m11 + m22;
    if (trace > 0.0f) {
        const float s = 2.0f * std::sqrt(trace + 1.0f);
        q.W = 0.25f * s;
        q.X = (m21 - m12) / s;
        q.Y = (m02 - m20) / s;
        q.Z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = 2.0f * std::sqrt(1.0f + m00 - m11 - m22);
        q.W = (m21 - m12) / s;
        q.X = 0.25f * s;
        q.Y = (m01 + m10) / s;
        q.Z = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = 2.0f * std::sqrt(1.0f + m11 - m00 - m22);
        q.W = (m02 - m20) / s;
        q.X = (m01 + m10) / s;
        q.Y = 0.25f * s;
        q.Z = (m12 + m21) / s;
    } else {
        const float s = 2.0f * std::sqrt(1.0f + m22 - m00 - m11);
        q.W = (m10 - m01) / s;
        q.X = (m02 + m20) / s;
        q.Y = (m12 + m21) / s;
        q.Z = 0.25f * s;
    }
    return QuatNormalize(q);
}

FQuat MatrixToQuat(const FMatrix& m) {
    return QuatFromBasisRows(
        {m.M[0][0], m.M[0][1], m.M[0][2]},
        {m.M[1][0], m.M[1][1], m.M[1][2]},
        {m.M[2][0], m.M[2][1], m.M[2][2]});
}

void ComputeWorldPoseFromOpenXR(
    const AnchorPose& anchor,
    const XrPosef& xrPose,
    const RecenterState& recenter,
    float worldScale,
    float pitchFollowScale,
    FVector& outWorldPos,
    FQuat& outWorldQuat) {
    const XrVector3f relPosXr{
        xrPose.position.x - recenter.Position.x,
        xrPose.position.y - recenter.Position.y,
        xrPose.position.z - recenter.Position.z
    };
    const XrVector3f recPosXr = RotateXrAroundY(relPosXr, -recenter.YawRad);
    const FVector localPos = TransformOpenXRToUE3Local(recPosXr.x, recPosXr.y, recPosXr.z, worldScale);

    const XrVector3f xrRight = RotateXrAroundY(RotateXrVecByQuat(xrPose.orientation, {1.0f, 0.0f, 0.0f}), -recenter.YawRad);
    const XrVector3f xrUp    = RotateXrAroundY(RotateXrVecByQuat(xrPose.orientation, {0.0f, 1.0f, 0.0f}), -recenter.YawRad);
    const XrVector3f xrFwd   = RotateXrAroundY(RotateXrVecByQuat(xrPose.orientation, {0.0f, 0.0f, -1.0f}), -recenter.YawRad);

    const FVector localRight{-xrRight.z, xrRight.x, xrRight.y};
    const FVector localUp   {-xrUp.z,    xrUp.x,    xrUp.y};
    const FVector localFwd  {-xrFwd.z,   xrFwd.x,   xrFwd.y};

    const float effectivePitch = anchor.PitchRad * pitchFollowScale;
    outWorldPos = Add(anchor.Position, LocalToAnchorWorld(localPos, anchor.YawRad, effectivePitch));

    const FVector wFwd   = Normalize(LocalToAnchorWorld(localFwd,   anchor.YawRad, effectivePitch));
    const FVector wRight = Normalize(LocalToAnchorWorld(localRight, anchor.YawRad, effectivePitch));
    const FVector wUp    = Normalize(LocalToAnchorWorld(localUp,    anchor.YawRad, effectivePitch));
    outWorldQuat = QuatFromBasisRows(wFwd, wRight, wUp);
}

void RotateStickByHeadYaw(
    float stickX,
    float stickY,
    float hmdYawRadXr,
    float recenterYawRadXr,
    float& outStickX,
    float& outStickY) {
    const float theta = recenterYawRadXr - hmdYawRadXr;
    const float c = std::cos(theta);
    const float s = std::sin(theta);
    outStickX = std::clamp(stickX * c + stickY * s, -1.0f, 1.0f);
    outStickY = std::clamp(-stickX * s + stickY * c, -1.0f, 1.0f);
}

FQuat ApplyHandLocalRotationOffset(
    const FQuat& handWorldQuat,
    int handIdx,
    float pitchDeg,
    float yawDeg,
    float rollDeg) {
    if (std::fabs(pitchDeg) < 1e-4f && std::fabs(yawDeg) < 1e-4f && std::fabs(rollDeg) < 1e-4f) {
        return QuatNormalize(handWorldQuat);
    }
    constexpr float kDegToRad = 3.14159265359f / 180.0f;
    const float sideSign = (handIdx == 0) ? -1.0f : 1.0f;
    const FQuat qYaw   = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, yawDeg * sideSign * kDegToRad);
    const FQuat qPitch = QuatFromAxisAngle({0.0f, 1.0f, 0.0f}, -pitchDeg * kDegToRad);
    const FQuat qRoll  = QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, rollDeg * sideSign * kDegToRad);
    const FQuat qLocalOff = QuatNormalize(QuatMultiply(QuatMultiply(qYaw, qPitch), qRoll));
    return QuatNormalize(QuatMultiply(QuatNormalize(handWorldQuat), qLocalOff));
}

void ExtractClampedHeadEuler(
    const FQuat& relQuat,
    float maxYawRad,
    float maxPitchRad,
    float maxRollRad,
    FQuat& outClampedQuat) {
    const FQuat q = QuatNormalize(relQuat);
    // In UE3 character frame: +X fwd, +Y right, +Z up
    const FVector fwd = QuatRotateVector(q, {1.0f, 0.0f, 0.0f});
    const FVector right = QuatRotateVector(q, {0.0f, 1.0f, 0.0f});

    const float yaw = std::clamp(std::atan2(fwd.Y, fwd.X), -maxYawRad, maxYawRad);
    const float pitch = std::clamp(std::asin(std::clamp(fwd.Z, -1.0f, 1.0f)), -maxPitchRad, maxPitchRad);

    // Zero-roll reference right vector at (yaw, pitch)
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    const FVector refRight{-sy, cy, 0.0f};
    const FVector refUp{-cy * sp, -sy * sp, cp};
    const float roll = std::clamp(std::atan2(Dot(right, refUp), Dot(right, refRight)), -maxRollRad, maxRollRad);

    // Compose R = Rz(yaw) * Ry(-pitch) * Rx(roll) matching UE3 +X fwd, +Y right, +Z up
    const FQuat qYaw = QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, yaw);
    const FQuat qPitch = QuatFromAxisAngle({0.0f, 1.0f, 0.0f}, -pitch);
    const FQuat qRoll = QuatFromAxisAngle({1.0f, 0.0f, 0.0f}, roll);
    outClampedQuat = QuatNormalize(QuatMultiply(QuatMultiply(qYaw, qPitch), qRoll));
}

} // namespace HatVR
