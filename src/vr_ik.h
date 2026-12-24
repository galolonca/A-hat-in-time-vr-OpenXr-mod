#pragma once

#include "vr_math.h"

#include <cstdint>
#include <string>
#include <vector>

namespace HatVR {

// Verified UE3 FBoneAtom layout for HatinTimeGame.exe build 12097 (GetBoneMatrix 0x69bdf0..0x69be9d).
// Order is strictly (Scale3D, Rotation, Translation) — 48 bytes, 16-byte aligned.
struct alignas(16) FBoneAtom {
    float Scale3D[4];     // +0x00
    FQuat Rotation;       // +0x10 (X, Y, Z, W)
    float Translation[4]; // +0x20 (X, Y, Z, W)
};
static_assert(sizeof(FBoneAtom) == 0x30 && alignof(FBoneAtom) == 16, "FBoneAtom must be 48 bytes and 16-byte aligned");

// Verified UE3 USkeletalMeshComponent / USkeletalMesh / GNames offsets (build 12097, 64-bit)
namespace UE3SkelOffsets {
    constexpr uintptr_t kRva_GNames = 0x125fce8;

    constexpr size_t kSkelMeshComp_LocalToWorld        = 0x0c0; // FMatrix (64 bytes)
    constexpr size_t kSkelMeshComp_SkeletalMesh        = 0x278; // USkeletalMesh*
    constexpr size_t kSkelMeshComp_SpaceBasesData       = 0x318; // FBoneAtom*
    constexpr size_t kSkelMeshComp_SpaceBasesNum        = 0x320; // int32_t
    constexpr size_t kSkelMeshComp_CachedSpaceBasesData = 0x348; // FBoneAtom*
    constexpr size_t kSkelMeshComp_CachedSpaceBasesNum  = 0x350; // int32_t
    constexpr size_t kSkelMeshComp_ParentAnimComponent  = 0x37c; // USkeletalMeshComponent*

    constexpr size_t kSkelMesh_RefSkeletonData = 0x0d4; // FMeshBone*
    constexpr size_t kSkelMesh_RefSkeletonNum  = 0x0dc; // int32_t
    constexpr size_t kMeshBone_Stride          = 0x060;
    constexpr size_t kMeshBone_NameIndex       = 0x000; // int32_t
    constexpr size_t kMeshBone_Scale3D         = 0x010; // float[4]
    constexpr size_t kMeshBone_Orientation     = 0x020; // FQuat (X, Y, Z, W)
    constexpr size_t kMeshBone_Position        = 0x030; // FVector (X, Y, Z) [+ pad]
    constexpr size_t kMeshBone_ParentIndex     = 0x050; // int32_t

    constexpr size_t kFNameEntry_Flags  = 0x008; // bit 0 = isWide
    constexpr size_t kFNameEntry_String = 0x014;
} // namespace UE3SkelOffsets

struct SkeletonRefPose {
    std::vector<int32_t> ParentIndices;
    std::vector<FVector> LocalPos;
    std::vector<FQuat> LocalRot;
    std::vector<uint8_t> Valid;

    bool HasBone(int32_t idx) const {
        return idx >= 0 &&
               static_cast<size_t>(idx) < Valid.size() &&
               Valid[static_cast<size_t>(idx)] != 0;
    }
};

struct SkeletonBoneMap {
    int32_t Pelvis = -1;
    int32_t Head = -1;
    int32_t Neck = -1;
    int32_t Spine = -1;
    int32_t Spine1 = -1;

    int32_t LeftShoulder = -1;
    int32_t LeftUpperArm = -1;
    int32_t LeftForeArm = -1;
    int32_t LeftHand = -1;

    int32_t RightShoulder = -1;
    int32_t RightUpperArm = -1;
    int32_t RightForeArm = -1;
    int32_t RightHand = -1;

    std::vector<int32_t> SpineDescendants;
    std::vector<int32_t> Spine1Descendants;
    std::vector<int32_t> HeadDescendants;
    std::vector<int32_t> LeftUpperArmExtras;
    std::vector<int32_t> LeftForeArmExtras;
    std::vector<int32_t> LeftHandDescendants;
    std::vector<int32_t> RightUpperArmExtras;
    std::vector<int32_t> RightForeArmExtras;
    std::vector<int32_t> RightHandDescendants;

    int32_t LeftMiddleBase = -1;
    int32_t LeftThumbBase = -1;
    int32_t LeftPinkyBase = -1;

    int32_t RightMiddleBase = -1;
    int32_t RightThumbBase = -1;
    int32_t RightPinkyBase = -1;

    SkeletonRefPose RefPose;

    bool HasValidLeftArm() const {
        return LeftUpperArm >= 0 && LeftForeArm >= 0 && LeftHand >= 0;
    }
    bool HasValidRightArm() const {
        return RightUpperArm >= 0 && RightForeArm >= 0 && RightHand >= 0;
    }
    bool HasAnyIKBone() const {
        return Head >= 0 || Neck >= 0 || HasValidLeftArm() || HasValidRightArm();
    }
};

struct ArmAuxBones {
    const std::vector<int32_t>* UpperExtras = nullptr;
    const std::vector<int32_t>* ForeExtras = nullptr;
    int32_t MiddleBase = -1;
    int32_t ThumbBase = -1;
    int32_t PinkyBase = -1;
    const SkeletonRefPose* RefPose = nullptr;
};

struct VRPoseTargetsComp {
    bool HeadValid = false;
    FVector HeadPos{0.0f, 0.0f, 0.0f};
    FQuat HeadRelRot{0.0f, 0.0f, 0.0f, 1.0f}; // Relative to character forward frame

    bool LeftHandValid = false;
    FVector LeftHandPos{0.0f, 0.0f, 0.0f};
    FQuat LeftHandRelRot{0.0f, 0.0f, 0.0f, 1.0f}; // Relative to character forward frame

    bool RightHandValid = false;
    FVector RightHandPos{0.0f, 0.0f, 0.0f};
    FQuat RightHandRelRot{0.0f, 0.0f, 0.0f, 1.0f}; // Relative to character forward frame

    FVector HeadOffsetComp{0.0f, 0.0f, 0.0f}; // Room-scale VR eye offset from anchor in component space (local only)
    bool FirstPerson = false;
};

using IKLogCallback = void(*)(const char* msg);
void SetIKLogCallback(IKLogCallback cb);

// Pure math & bone-name mapping (used directly by unit tests)
SkeletonBoneMap BuildBoneMapFromHierarchy(
    const std::vector<std::string>& boneNames,
    const std::vector<int32_t>& parentIndices);

bool SolveTwoBoneArmIK(
    FBoneAtom* bones,
    int32_t numBones,
    int32_t upperIdx,
    int32_t lowerIdx,
    int32_t handIdx,
    const std::vector<int32_t>& handDescendants,
    const FVector& targetPosComp,
    const FQuat* optionalTargetHandBasisComp,
    const FVector& poleDirComp,
    float armLengthScale,
    const ArmAuxBones* auxBones = nullptr,
    float maxArmStretch = 1.0f);

struct VRMeleeTraceInput {
    FVector HandWorldPos{0.0f, 0.0f, 0.0f};
    FVector PrevHandWorldPos{0.0f, 0.0f, 0.0f};
    FVector HandForwardWorld{1.0f, 0.0f, 0.0f};
    FVector PrevHandForwardWorld{1.0f, 0.0f, 0.0f};
    FVector HandUpWorld{0.0f, 0.0f, 1.0f};
    FVector PrevHandUpWorld{0.0f, 0.0f, 1.0f};
    bool IsWeaponHand = true; // true = right hand (umbrella/bat reach along +Z shaft), false = left hand (fist/punch along +X)
};

void ComputeVRMeleeTraceSegment(
    const VRMeleeTraceInput& in,
    FVector& outStartTrace,
    FVector& outEndTrace,
    FVector& outExtent);

void ApplyHeadAndBodyIK(
    FBoneAtom* bones,
    int32_t numBones,
    const SkeletonBoneMap& map,
    const VRPoseTargetsComp& targets,
    float armLengthScale,
    bool hideHead,
    float maxTorsoYawDeg = 45.0f,
    float maxArmStretch = 2.5f);

// UE3 runtime skeletal helpers
const SkeletonBoneMap* ResolveSkeletonBones(uintptr_t exeBase, void* skelMesh);
void ClearSkeletonBoneCache();

// Reads un-shrunk actor origin and head world/component positions from a USkeletalMeshComponent*.
bool SampleCharacterHeadWorldPose(
    void* skelMeshComp,
    uintptr_t exeBase,
    FVector& outActorOrigin,
    FVector& outHeadWorldPos,
    FVector& outHeadCompPos);

// Computes character component-space frame quaternion (charFwd, charRight, charUp) from current SpaceBases.
FQuat ComputeCharacterFrameQuat(const FBoneAtom* bones, int32_t numBones, const SkeletonBoneMap& map);

// Applies local/remote VR pose targets onto a USkeletalMeshComponent*'s SpaceBases.
// Returns true if IK modified at least one bone.
bool ApplyVRPoseToSkeletalMeshComponent(
    void* skelMeshComp,
    uintptr_t exeBase,
    const VRPoseTargetsComp& targets,
    float armLengthScale,
    bool hideHead,
    float maxTorsoYawDeg = 45.0f,
    float maxArmStretch = 2.5f);

} // namespace HatVR
