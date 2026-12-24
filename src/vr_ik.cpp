#include "vr_ik.h"

#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace HatVR {

namespace {

IKLogCallback g_logCb = nullptr;
std::mutex g_cacheMutex;
std::unordered_map<void*, SkeletonBoneMap> g_skelCache;

constexpr float kPi = 3.14159265359f;
constexpr float kDegToRad = kPi / 180.0f;

inline FVector AtomPos(const FBoneAtom& b) {
    return {b.Translation[0], b.Translation[1], b.Translation[2]};
}

inline void SetAtomPos(FBoneAtom& b, const FVector& p) {
    b.Translation[0] = p.X;
    b.Translation[1] = p.Y;
    b.Translation[2] = p.Z;
}

inline FVector Sub(const FVector& a, const FVector& b) {
    return {a.X - b.X, a.Y - b.Y, a.Z - b.Z};
}

inline FVector Add(const FVector& a, const FVector& b) {
    return {a.X + b.X, a.Y + b.Y, a.Z + b.Z};
}

inline FVector Scale(const FVector& v, float s) {
    return {v.X * s, v.Y * s, v.Z * s};
}

inline float Dot(const FVector& a, const FVector& b) {
    return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
}

inline FVector Cross(const FVector& a, const FVector& b) {
    return {
        a.Y * b.Z - a.Z * b.Y,
        a.Z * b.X - a.X * b.Z,
        a.X * b.Y - a.Y * b.X
    };
}

inline float Length(const FVector& v) {
    return std::sqrt(Dot(v, v));
}

inline FVector NormalizeSafe(const FVector& v, const FVector& fallback) {
    const float len = Length(v);
    if (len > 1e-6f) {
        return Scale(v, 1.0f / len);
    }
    return fallback;
}

std::string ToLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool Contains(const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
}

bool IsExcludedHandToken(const std::string& lower) {
    return Contains(lower, "thumb") || Contains(lower, "index") ||
           Contains(lower, "middle") || Contains(lower, "ring") ||
           Contains(lower, "pinky") || Contains(lower, "finger") ||
           Contains(lower, "end") || Contains(lower, "twist") ||
           Contains(lower, "socket") || Contains(lower, "prop") ||
           Contains(lower, "weapon") || Contains(lower, "ik") ||
           Contains(lower, "nub") || Contains(lower, "roll");
}

bool IsExcludedArmToken(const std::string& lower) {
    return Contains(lower, "twist") || Contains(lower, "roll") ||
           Contains(lower, "ik") || Contains(lower, "nub") ||
           Contains(lower, "end") || Contains(lower, "helper") ||
           Contains(lower, "socket") || Contains(lower, "cape") ||
           Contains(lower, "sleeve") || Contains(lower, "cloth");
}

bool IsExcludedHeadToken(const std::string& lower) {
    const bool standaloneHat =
        lower == "hat" || Contains(lower, "_hat") || Contains(lower, "hat_") ||
        Contains(lower, "hat0") || Contains(lower, "hat1");
    const bool isHatToken = standaloneHat && !Contains(lower, "hatkid");

    return isHatToken || Contains(lower, "end") || Contains(lower, "nub") ||
           Contains(lower, "hair") || Contains(lower, "eye") ||
           Contains(lower, "jaw") || Contains(lower, "mouth") ||
           Contains(lower, "lip") || Contains(lower, "brow") ||
           Contains(lower, "cheek") || Contains(lower, "ear") ||
           Contains(lower, "nose") || Contains(lower, "ponytail") ||
           Contains(lower, "bangs") || Contains(lower, "socket") ||
           Contains(lower, "face") || Contains(lower, "glasses") ||
           Contains(lower, "tongue") || Contains(lower, "teeth");
}

bool HasSideMarker(const std::string& orig, const std::string& lower, char upperChar, const char* fullWord) {
    const char lowerChar = static_cast<char>(std::tolower(static_cast<unsigned char>(upperChar)));
    if (Contains(lower, fullWord)) {
        return true;
    }

    const std::string midU = std::string("_") + lowerChar + "_";
    const std::string preU = std::string(1, lowerChar) + "_";
    const std::string sufU = std::string("_") + lowerChar;
    const std::string midS = std::string(" ") + lowerChar + " ";
    const std::string sufD = std::string(".") + lowerChar;
    const std::string sufH = std::string("-") + lowerChar;

    if (Contains(lower, midU.c_str()) ||
        (lower.size() >= 2 && lower.compare(0, 2, preU) == 0) ||
        (lower.size() >= 2 && lower.compare(lower.size() - 2, 2, sufU) == 0) ||
        Contains(lower, midS.c_str()) ||
        (lower.size() >= 2 && lower.compare(lower.size() - 2, 2, sufD) == 0) ||
        (lower.size() >= 2 && lower.compare(lower.size() - 2, 2, sufH) == 0)) {
        return true;
    }

    // CamelCase side markers such as bip_handL_base, bip_armR01, upperArmL
    for (size_t i = 1; i < orig.size(); ++i) {
        if (orig[i] == upperChar && orig[i - 1] >= 'a' && orig[i - 1] <= 'z') {
            if (i + 1 == orig.size()) {
                return true;
            }
            const char next = orig[i + 1];
            if (next == '_' || next == '.' || next == '-' || next == ' ' || (next >= '0' && next <= '9')) {
                return true;
            }
        }
    }
    return false;
}

bool IsHelperOrTwistBone(const std::string& lower) {
    return Contains(lower, "twist") || Contains(lower, "roll") ||
           Contains(lower, "wrist") || Contains(lower, "helper");
}

bool IsTorsoStopBone(const std::string& lower) {
    return Contains(lower, "spine") || Contains(lower, "chest") ||
           Contains(lower, "neck") || Contains(lower, "hips") ||
           Contains(lower, "pelvis") || Contains(lower, "root");
}

int32_t WalkUpNonHelper(
    int32_t startIdx,
    const std::vector<std::string>& boneNames,
    const std::vector<int32_t>& parents) {
    const int32_t n = static_cast<int32_t>(std::min(boneNames.size(), parents.size()));
    if (startIdx < 0 || startIdx >= n) {
        return -1;
    }
    int32_t cur = parents[startIdx];
    for (int skipped = 0; skipped <= 2 && cur >= 0 && cur < n && cur != startIdx; ++skipped) {
        const std::string low = ToLowerAscii(boneNames[static_cast<size_t>(cur)]);
        if (IsTorsoStopBone(low)) {
            return -1;
        }
        if (!IsHelperOrTwistBone(low)) {
            return cur;
        }
        const int32_t next = parents[static_cast<size_t>(cur)];
        if (next == cur) {
            break;
        }
        cur = next;
    }
    return -1;
}

bool IsDescendantOf(int32_t idx, int32_t ancestor, const std::vector<int32_t>& parents) {
    int32_t cur = idx;
    const int32_t n = static_cast<int32_t>(parents.size());
    for (int steps = 0; steps < n && cur >= 0 && cur < n; ++steps) {
        const int32_t p = parents[cur];
        if (p == ancestor) {
            return true;
        }
        if (p == cur) {
            break;
        }
        cur = p;
    }
    return false;
}

void CollectDescendants(int32_t ancestor, const std::vector<int32_t>& parents, std::vector<int32_t>& outList) {
    outList.clear();
    if (ancestor < 0) {
        return;
    }
    const int32_t n = static_cast<int32_t>(parents.size());
    for (int32_t i = 0; i < n; ++i) {
        if (i != ancestor && IsDescendantOf(i, ancestor, parents)) {
            outList.push_back(i);
        }
    }
}

void CollectDescendantsExcluding(
    int32_t ancestor,
    int32_t excludedSubtreeRoot,
    const std::vector<int32_t>& parents,
    std::vector<int32_t>& outList) {
    outList.clear();
    if (ancestor < 0) {
        return;
    }
    const int32_t n = static_cast<int32_t>(parents.size());
    for (int32_t i = 0; i < n; ++i) {
        if (i == ancestor || !IsDescendantOf(i, ancestor, parents)) {
            continue;
        }
        if (excludedSubtreeRoot >= 0 &&
            (i == excludedSubtreeRoot || IsDescendantOf(i, excludedSubtreeRoot, parents))) {
            continue;
        }
        outList.push_back(i);
    }
}

void PickBest(int32_t& slot, int32_t& bestScore, int32_t candidate, int32_t score) {
    if (score > bestScore) {
        bestScore = score;
        slot = candidate;
    }
}

void ResolveHandReferenceFingers(
    int32_t handIdx,
    const std::vector<int32_t>& handDesc,
    const std::vector<std::string>& boneNames,
    const std::vector<int32_t>& parents,
    int32_t& outMiddle,
    int32_t& outThumb,
    int32_t& outPinky) {
    outMiddle = -1;
    outThumb = -1;
    outPinky = -1;
    if (handIdx < 0) {
        return;
    }

    int32_t sMid = 0, sThumb = 0, sPinky = 0;
    const int32_t n = static_cast<int32_t>(std::min(boneNames.size(), parents.size()));
    for (int32_t d : handDesc) {
        if (d < 0 || d >= n) {
            continue;
        }
        const std::string low = ToLowerAscii(boneNames[static_cast<size_t>(d)]);
        if (low.empty() || Contains(low, "end") || Contains(low, "nub")) {
            continue;
        }
        const int32_t directBonus = (parents[static_cast<size_t>(d)] == handIdx) ? 200 : 0;
        const int32_t firstBonus = (Contains(low, "01") || Contains(low, "_1")) ? 40 : 0;
        const int32_t lenBonus = std::max(0, 40 - static_cast<int32_t>(low.size()));
        const int32_t baseScore = directBonus + firstBonus + lenBonus;

        if (Contains(low, "middle")) {
            PickBest(outMiddle, sMid, d, 100 + baseScore);
        } else if (Contains(low, "index")) {
            PickBest(outMiddle, sMid, d, 60 + baseScore);
        } else if (Contains(low, "ring")) {
            PickBest(outMiddle, sMid, d, 40 + baseScore);
        }

        if (Contains(low, "thumb")) {
            PickBest(outThumb, sThumb, d, 100 + baseScore);
        }

        if (Contains(low, "pinky") || Contains(low, "little")) {
            PickBest(outPinky, sPinky, d, 100 + baseScore);
        }
    }
}

std::string ReadUE3FName(uintptr_t exeBase, int32_t nameIndex) {
    if (nameIndex < 0 || nameIndex >= 0x400000) {
        return {};
    }
    uint8_t** gNames = *reinterpret_cast<uint8_t***>(exeBase + UE3SkelOffsets::kRva_GNames);
    if (!gNames) {
        return {};
    }
    uint8_t* entry = gNames[nameIndex];
    if (!entry) {
        return {};
    }
    const bool isWide = ((*reinterpret_cast<const uint8_t*>(entry + UE3SkelOffsets::kFNameEntry_Flags)) & 1u) != 0;
    const uint8_t* strPtr = entry + UE3SkelOffsets::kFNameEntry_String;
    std::string out;
    out.reserve(32);
    if (isWide) {
        const wchar_t* ws = reinterpret_cast<const wchar_t*>(strPtr);
        for (int i = 0; i < 63 && ws[i] != 0; ++i) {
            out.push_back((ws[i] < 128) ? static_cast<char>(ws[i]) : '?');
        }
    } else {
        const char* cs = reinterpret_cast<const char*>(strPtr);
        for (int i = 0; i < 63 && cs[i] != 0; ++i) {
            out.push_back(cs[i]);
        }
    }
    return out;
}

bool ValidateBoneArray(const FBoneAtom* bones, int32_t numBones, int32_t idx) {
    return bones != nullptr && idx >= 0 && idx < numBones;
}

bool IsFiniteVec(const FVector& v) {
    return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z);
}

bool IsFiniteQuat(const FQuat& q) {
    return std::isfinite(q.X) && std::isfinite(q.Y) && std::isfinite(q.Z) && std::isfinite(q.W);
}

void RotateBoneAndDescendants(
    FBoneAtom* bones,
    int32_t numBones,
    int32_t rootIdx,
    const std::vector<int32_t>& descendants,
    const FQuat& qCompDelta) {
    if (!ValidateBoneArray(bones, numBones, rootIdx)) {
        return;
    }
    const FVector pivot = AtomPos(bones[rootIdx]);
    bones[rootIdx].Rotation = QuatNormalize(QuatMultiply(qCompDelta, bones[rootIdx].Rotation));
    for (int32_t dIdx : descendants) {
        if (!ValidateBoneArray(bones, numBones, dIdx)) {
            continue;
        }
        const FVector rel = Sub(AtomPos(bones[dIdx]), pivot);
        SetAtomPos(bones[dIdx], Add(pivot, QuatRotateVector(qCompDelta, rel)));
        bones[dIdx].Rotation = QuatNormalize(QuatMultiply(qCompDelta, bones[dIdx].Rotation));
    }
}

void LogLine(const char* msg) {
    if (g_logCb) {
        g_logCb(msg);
    }
}

bool IsReadableRange(const void* ptr, size_t size) {
    if (!ptr || size == 0) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    constexpr DWORD kReadableMask =
        PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & kReadableMask) == 0 || (mbi.Protect & PAGE_GUARD) != 0) {
        return false;
    }
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (start + size) <= regionEnd;
}

} // namespace

void SetIKLogCallback(IKLogCallback cb) {
    g_logCb = cb;
}

SkeletonBoneMap BuildBoneMapFromHierarchy(
    const std::vector<std::string>& boneNames,
    const std::vector<int32_t>& parentIndices) {
    SkeletonBoneMap map{};
    const int32_t n = static_cast<int32_t>(std::min(boneNames.size(), parentIndices.size()));

    int32_t sPelvis = 0, sHead = 0, sNeck = 0, sSpine = 0, sSpine1 = 0;
    int32_t sLS = 0, sLUA = 0, sLFA = 0, sLH = 0;
    int32_t sRS = 0, sRUA = 0, sRFA = 0, sRH = 0;

    for (int32_t i = 0; i < n; ++i) {
        const std::string low = ToLowerAscii(boneNames[i]);
        if (low.empty()) {
            continue;
        }
        const int32_t lenBonus = std::max(0, 40 - static_cast<int32_t>(low.size()));

        // Pelvis / Root
        if (Contains(low, "pelvis") || Contains(low, "hips")) {
            PickBest(map.Pelvis, sPelvis, i, 150 + lenBonus);
        } else if (low == "root" || low == "bip_root") {
            PickBest(map.Pelvis, sPelvis, i, 100 + lenBonus);
        }

        // Head / Neck / Spine
        if (!IsExcludedHeadToken(low) && Contains(low, "head")) {
            int32_t sc = 100 + lenBonus;
            if (Contains(low, "character1_head")) sc += 100;
            else if (low == "head" || (low.size() > 5 && low.compare(low.size() - 5, 5, "_head") == 0)) sc += 60;
            PickBest(map.Head, sHead, i, sc);
        }
        if (!Contains(low, "end") && !Contains(low, "nub") && Contains(low, "neck")) {
            int32_t sc = 100 + lenBonus;
            if (Contains(low, "character1_neck")) sc += 100;
            PickBest(map.Neck, sNeck, i, sc);
        }
        if (Contains(low, "spine")) {
            if (Contains(low, "spine1") || Contains(low, "spine_1") ||
                Contains(low, "spine_02") || Contains(low, "spine02")) {
                PickBest(map.Spine1, sSpine1, i, 120 + lenBonus);
            } else if (!Contains(low, "spine2") && !Contains(low, "spine3") &&
                       !Contains(low, "spine03") && !Contains(low, "spine_03")) {
                PickBest(map.Spine, sSpine, i, 100 + lenBonus);
            }
        }

        const bool isL = HasSideMarker(boneNames[i], low, 'L', "left");
        const bool isR = HasSideMarker(boneNames[i], low, 'R', "right");
        if (isL == isR) {
            continue;
        }

        // Shoulder / Clavicle (keep separate from upper arm)
        if (!IsExcludedArmToken(low) && (Contains(low, "shoulder") || Contains(low, "clavicle"))) {
            int32_t sc = 100 + lenBonus;
            if (Contains(low, "clavicle")) sc += 20;
            if (isL) PickBest(map.LeftShoulder, sLS, i, sc);
            else PickBest(map.RightShoulder, sRS, i, sc);
            continue;
        }

        // Forearm / Lower arm
        if (!IsExcludedArmToken(low) && (Contains(low, "forearm") || Contains(low, "lowerarm") || Contains(low, "elbow"))) {
            int32_t sc = 100 + lenBonus;
            if (Contains(low, "character1_leftforearm") || Contains(low, "character1_rightforearm")) sc += 100;
            if (isL) PickBest(map.LeftForeArm, sLFA, i, sc);
            else PickBest(map.RightForeArm, sRFA, i, sc);
            continue;
        }

        // Hand (exclude fingers, sockets, props, twist bones)
        if (!IsExcludedHandToken(low) && Contains(low, "hand")) {
            int32_t sc = 100 + lenBonus;
            if (Contains(low, "character1_lefthand") || Contains(low, "character1_righthand")) sc += 100;
            else if (Contains(low, "bip_hand")) sc += 90;
            else if (Contains(low, "_hand") || Contains(low, "hand_")) sc += 40;
            if (isL) PickBest(map.LeftHand, sLH, i, sc);
            else PickBest(map.RightHand, sRH, i, sc);
            continue;
        }

        // Upper arm (exclude forearm/hand/shoulder/clavicle)
        if (!IsExcludedArmToken(low) && (Contains(low, "upperarm") || Contains(low, "arm"))) {
            int32_t sc = 100 + lenBonus;
            if (Contains(low, "character1_leftarm") || Contains(low, "character1_rightarm")) sc += 100;
            else if (Contains(low, "upperarm")) sc += 50;
            if (isL) PickBest(map.LeftUpperArm, sLUA, i, sc);
            else PickBest(map.RightUpperArm, sRUA, i, sc);
        }
    }

    if (map.Pelvis < 0 && n > 0 && (parentIndices[0] < 0 || parentIndices[0] == 0)) {
        map.Pelvis = 0;
    }
    if (map.Spine < 0 && map.Spine1 >= 0) {
        map.Spine = map.Spine1;
    }

    // Hand-parent hierarchy fallback (handles rigs like bip_armL01/02 -> bip_handL_base)
    auto resolveArmChain = [&](int32_t& upper, int32_t& fore, int32_t& hand) {
        if (hand >= 0) {
            if (fore < 0) {
                fore = WalkUpNonHelper(hand, boneNames, parentIndices);
            }
            if (fore >= 0 && (upper < 0 || upper == fore)) {
                upper = WalkUpNonHelper(fore, boneNames, parentIndices);
            }
        } else if (upper >= 0 && fore >= 0 && upper != fore) {
            // Reverse fallback: pick first non-twist/non-finger direct child of foreArm as hand
            for (int32_t i = 0; i < n; ++i) {
                if (parentIndices[i] != fore) continue;
                const std::string low = ToLowerAscii(boneNames[i]);
                if (!IsHelperOrTwistBone(low) && !IsExcludedHandToken(low)) {
                    hand = i;
                    break;
                }
            }
        }
    };
    resolveArmChain(map.LeftUpperArm, map.LeftForeArm, map.LeftHand);
    resolveArmChain(map.RightUpperArm, map.RightForeArm, map.RightHand);

    // Head-from-Neck fallback (e.g. body meshes topped by bip_neck without a Head child)
    if (map.Head < 0 && map.Neck >= 0) {
        for (int32_t i = 0; i < n; ++i) {
            if (parentIndices[i] != map.Neck) continue;
            const std::string low = ToLowerAscii(boneNames[i]);
            if (IsExcludedHeadToken(low) || Contains(low, "shoulder") || Contains(low, "clavicle") ||
                Contains(low, "arm") || Contains(low, "cape") || Contains(low, "collar") ||
                HasSideMarker(boneNames[i], low, 'L', "left") ||
                HasSideMarker(boneNames[i], low, 'R', "right")) {
                continue;
            }
            if (Contains(low, "head") || Contains(low, "skull") || Contains(low, "face")) {
                map.Head = i;
                break;
            }
        }
        if (map.Head < 0) {
            map.Head = map.Neck;
        }
    }

    CollectDescendants(map.Spine, parentIndices, map.SpineDescendants);
    CollectDescendants(map.Spine1, parentIndices, map.Spine1Descendants);
    CollectDescendants(map.Head, parentIndices, map.HeadDescendants);
    CollectDescendantsExcluding(map.LeftUpperArm, map.LeftForeArm, parentIndices, map.LeftUpperArmExtras);
    CollectDescendantsExcluding(map.LeftForeArm, map.LeftHand, parentIndices, map.LeftForeArmExtras);
    CollectDescendants(map.LeftHand, parentIndices, map.LeftHandDescendants);
    CollectDescendantsExcluding(map.RightUpperArm, map.RightForeArm, parentIndices, map.RightUpperArmExtras);
    CollectDescendantsExcluding(map.RightForeArm, map.RightHand, parentIndices, map.RightForeArmExtras);
    CollectDescendants(map.RightHand, parentIndices, map.RightHandDescendants);

    ResolveHandReferenceFingers(
        map.LeftHand, map.LeftHandDescendants, boneNames, parentIndices,
        map.LeftMiddleBase, map.LeftThumbBase, map.LeftPinkyBase);
    ResolveHandReferenceFingers(
        map.RightHand, map.RightHandDescendants, boneNames, parentIndices,
        map.RightMiddleBase, map.RightThumbBase, map.RightPinkyBase);
    return map;
}

FQuat ComputeCharacterFrameQuat(const FBoneAtom* bones, int32_t numBones, const SkeletonBoneMap& map) {
    FVector charRight{0.0f, 1.0f, 0.0f};
    FVector charUp{0.0f, 0.0f, 1.0f};

    if (ValidateBoneArray(bones, numBones, map.LeftUpperArm) &&
        ValidateBoneArray(bones, numBones, map.RightUpperArm)) {
        const FVector lr = Sub(AtomPos(bones[map.RightUpperArm]), AtomPos(bones[map.LeftUpperArm]));
        if (Length(lr) > 1.0f) {
            charRight = NormalizeSafe(lr, charRight);
        }
    }

    const int32_t topIdx = (map.Neck >= 0) ? map.Neck : map.Head;
    const int32_t botIdx = (map.Spine >= 0) ? map.Spine : map.Spine1;
    if (ValidateBoneArray(bones, numBones, topIdx) &&
        ValidateBoneArray(bones, numBones, botIdx)) {
        const FVector upVec = Sub(AtomPos(bones[topIdx]), AtomPos(bones[botIdx]));
        if (Length(upVec) > 1.0f) {
            charUp = NormalizeSafe(upVec, charUp);
        }
    }

    // UE3 right-handed-ish basis in component space: +X = fwd, +Y = right, +Z = up
    // Cross(right, up) = +X forward ( (0,1,0) x (0,0,1) = (1,0,0) )
    FVector charFwd = NormalizeSafe(Cross(charRight, charUp), {1.0f, 0.0f, 0.0f});
    charRight = NormalizeSafe(Cross(charUp, charFwd), {0.0f, 1.0f, 0.0f});
    charUp = NormalizeSafe(Cross(charFwd, charRight), {0.0f, 0.0f, 1.0f});
    return QuatFromBasisRows(charFwd, charRight, charUp);
}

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
    const ArmAuxBones* auxBones,
    float maxArmStretch) {
    if (!ValidateBoneArray(bones, numBones, upperIdx) ||
        !ValidateBoneArray(bones, numBones, lowerIdx) ||
        !ValidateBoneArray(bones, numBones, handIdx) ||
        !IsFiniteVec(targetPosComp) || !IsFiniteVec(poleDirComp)) {
        return false;
    }

    const FVector pS = AtomPos(bones[upperIdx]);
    const FVector pE = AtomPos(bones[lowerIdx]);
    const FVector pH = AtomPos(bones[handIdx]);

    const FVector vSE = Sub(pE, pS);
    const FVector vEH = Sub(pH, pE);
    const float L1 = Length(vSE);
    const float L2 = Length(vEH);
    if (L1 < 0.01f || L2 < 0.01f) {
        return false;
    }

    const bool hasTargetBasis = (optionalTargetHandBasisComp != nullptr) && IsFiniteQuat(*optionalTargetHandBasisComp);
    const FQuat targetBasis = hasTargetBasis ? QuatNormalize(*optionalTargetHandBasisComp) : FQuat{0.0f, 0.0f, 0.0f, 1.0f};

    // Shift wrist IK target backward along controller forward axis so the palm lands on the controller grip
    FVector wristTarget = targetPosComp;
    if (hasTargetBasis && auxBones && ValidateBoneArray(bones, numBones, auxBones->MiddleBase)) {
        const float palmOffset = std::clamp(0.75f * Length(Sub(AtomPos(bones[auxBones->MiddleBase]), pH)), 0.0f, 4.5f);
        const FVector targetFwd = QuatRotateVector(targetBasis, {1.0f, 0.0f, 0.0f});
        wristTarget = Sub(targetPosComp, Scale(targetFwd, palmOffset));
    }

    const float baseScale = std::clamp(armLengthScale, 0.6f, 2.5f);
    const float stretchCap = std::clamp(maxArmStretch, 1.0f, 3.0f);
    const float baseL1 = L1 * baseScale;
    const float baseL2 = L2 * baseScale;
    const FVector vST = Sub(wristTarget, pS);
    const float rawDist = Length(vST);
    const float minDist = std::fabs(baseL1 - baseL2) + 0.1f;
    const float naturalMax = (baseL1 + baseL2) * 0.995f;
    const float maxDist = naturalMax * stretchCap;
    const float d = std::clamp(rawDist, minDist, std::max(minDist, maxDist));
    const float stretch = (d > naturalMax && naturalMax > 1e-4f) ? (d / naturalMax) : 1.0f;
    const float effScale = baseScale * stretch;
    const FVector dir = NormalizeSafe(vST, NormalizeSafe(vSE, {1.0f, 0.0f, 0.0f}));
    const FVector pTargetClamped = Add(pS, Scale(dir, d));

    // Law of cosines for shoulder->elbow angle
    const float l1Eff = L1 * effScale;
    const float l2Eff = L2 * effScale;
    const float cosA = std::clamp((l1Eff * l1Eff + d * d - l2Eff * l2Eff) / (2.0f * l1Eff * d), -1.0f, 1.0f);
    const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));

    // Orthogonalize pole direction perpendicular to dir
    FVector bendDir = Sub(poleDirComp, Scale(dir, Dot(poleDirComp, dir)));
    if (Length(bendDir) < 1e-4f) {
        const FVector alt = (std::fabs(dir.Z) < 0.9f) ? FVector{0.0f, 0.0f, -1.0f} : FVector{0.0f, 1.0f, 0.0f};
        bendDir = Sub(alt, Scale(dir, Dot(alt, dir)));
    }
    bendDir = NormalizeSafe(bendDir, {0.0f, 0.0f, -1.0f});

    const FVector pE_new = Add(pS, Add(Scale(dir, l1Eff * cosA), Scale(bendDir, l1Eff * sinA)));

    const FQuat oldUpperRot = bones[upperIdx].Rotation;
    const FQuat oldLowerRot = bones[lowerIdx].Rotation;
    const FQuat oldHandRot  = bones[handIdx].Rotation;

    auto safeScale = [](float s) -> float {
        return (std::isfinite(s) && std::fabs(s) > 1e-4f) ? s : 1.0f;
    };
    const SkeletonRefPose* refPose = auxBones ? auxBones->RefPose : nullptr;
    auto reconstructExtras = [&](
        const std::vector<int32_t>* extras,
        int32_t anchorIdx,
        const FVector& oldAnchorPos,
        const FVector& newAnchorPos,
        const FQuat& qDeltaAnchor,
        int32_t childChainIdx,
        float chainSegLen,
        const FQuat* optWristSwing = nullptr,
        const FVector* optWristPos = nullptr) {
        if (!extras || extras->empty()) {
            return;
        }
        float animStretchRatio = 1.0f;
        if (refPose && refPose->HasBone(childChainIdx) &&
            static_cast<size_t>(childChainIdx) < refPose->ParentIndices.size() &&
            refPose->ParentIndices[static_cast<size_t>(childChainIdx)] == anchorIdx) {
            const FVector& cRef = refPose->LocalPos[static_cast<size_t>(childChainIdx)];
            const FVector cScaled{
                cRef.X * safeScale(bones[anchorIdx].Scale3D[0]),
                cRef.Y * safeScale(bones[anchorIdx].Scale3D[1]),
                cRef.Z * safeScale(bones[anchorIdx].Scale3D[2])
            };
            const float cRefLen = Length(cScaled);
            if (cRefLen > 0.01f) {
                animStretchRatio = std::clamp(chainSegLen / cRefLen, 0.5f, 2.0f);
            }
        }
        for (int32_t eIdx : *extras) {
            if (!ValidateBoneArray(bones, numBones, eIdx)) {
                continue;
            }
            if (refPose && refPose->HasBone(eIdx) &&
                static_cast<size_t>(eIdx) < refPose->ParentIndices.size()) {
                const int32_t pIdx = refPose->ParentIndices[static_cast<size_t>(eIdx)];
                if (ValidateBoneArray(bones, numBones, pIdx)) {
                    const float posScale = (pIdx == anchorIdx) ? (effScale * animStretchRatio) : 1.0f;
                    const FVector& rPos = refPose->LocalPos[static_cast<size_t>(eIdx)];
                    const FQuat& rRot = refPose->LocalRot[static_cast<size_t>(eIdx)];
                    const FVector localOff{
                        rPos.X * safeScale(bones[pIdx].Scale3D[0]) * posScale,
                        rPos.Y * safeScale(bones[pIdx].Scale3D[1]) * posScale,
                        rPos.Z * safeScale(bones[pIdx].Scale3D[2]) * posScale
                    };
                    const FVector ePos = Add(AtomPos(bones[pIdx]), QuatRotateVector(bones[pIdx].Rotation, localOff));
                    SetAtomPos(bones[eIdx], ePos);
                    FQuat eRot = QuatNormalize(QuatMultiply(bones[pIdx].Rotation, rRot));
                    if (optWristSwing != nullptr && optWristPos != nullptr && pIdx == anchorIdx &&
                        Length(Sub(ePos, *optWristPos)) <= 0.35f * (chainSegLen * effScale)) {
                        eRot = QuatNormalize(QuatMultiply(*optWristSwing, eRot));
                    }
                    bones[eIdx].Rotation = eRot;
                    continue;
                }
            }
            const FVector rel = Sub(AtomPos(bones[eIdx]), oldAnchorPos);
            SetAtomPos(bones[eIdx], Add(newAnchorPos, Scale(QuatRotateVector(qDeltaAnchor, rel), effScale)));
            bones[eIdx].Rotation = QuatNormalize(QuatMultiply(qDeltaAnchor, bones[eIdx].Rotation));
        }
    };

    const FQuat qDeltaUpper = QuatFromTo(NormalizeSafe(vSE, dir), NormalizeSafe(Sub(pE_new, pS), dir));
    bones[upperIdx].Rotation = QuatNormalize(QuatMultiply(qDeltaUpper, oldUpperRot));

    reconstructExtras(auxBones ? auxBones->UpperExtras : nullptr, upperIdx, pS, pS, qDeltaUpper, lowerIdx, L1);

    const FVector rotatedFore = QuatRotateVector(qDeltaUpper, vEH);
    const FQuat qDeltaLower = QuatFromTo(NormalizeSafe(rotatedFore, dir), NormalizeSafe(Sub(pTargetClamped, pE_new), dir));
    const FQuat qForeTotal = QuatNormalize(QuatMultiply(qDeltaLower, qDeltaUpper));

    SetAtomPos(bones[lowerIdx], pE_new);
    bones[lowerIdx].Rotation = QuatNormalize(QuatMultiply(qForeTotal, oldLowerRot));

    SetAtomPos(bones[handIdx], pTargetClamped);
    const FQuat baseHandRot = QuatNormalize(QuatMultiply(qForeTotal, oldHandRot));
    FQuat newHandRot = baseHandRot;

    if (hasTargetBasis && auxBones &&
        ValidateBoneArray(bones, numBones, auxBones->MiddleBase) &&
        ValidateBoneArray(bones, numBones, auxBones->ThumbBase) &&
        ValidateBoneArray(bones, numBones, auxBones->PinkyBase)) {
        const FVector vMid = QuatRotateVector(qForeTotal, Sub(AtomPos(bones[auxBones->MiddleBase]), pH));
        const FVector vThumb = QuatRotateVector(qForeTotal, Sub(AtomPos(bones[auxBones->ThumbBase]), pH));
        const FVector vPinky = QuatRotateVector(qForeTotal, Sub(AtomPos(bones[auxBones->PinkyBase]), pH));

        const FVector curFwd = NormalizeSafe(vMid, NormalizeSafe(Sub(pTargetClamped, pE_new), {1.0f, 0.0f, 0.0f}));
        const FVector rawThumbUp = Sub(vThumb, vPinky);
        FVector curThumbUp = Sub(rawThumbUp, Scale(curFwd, Dot(rawThumbUp, curFwd)));
        if (Length(curThumbUp) > 1e-3f) {
            curThumbUp = NormalizeSafe(curThumbUp, {0.0f, 0.0f, 1.0f});
            const FVector curRight = NormalizeSafe(Cross(curThumbUp, curFwd), {0.0f, 1.0f, 0.0f});
            curThumbUp = NormalizeSafe(Cross(curFwd, curRight), curThumbUp);

            const FQuat qCurHandBasis = QuatFromBasisRows(curFwd, curRight, curThumbUp);
            FQuat qWristAlign = QuatNormalize(QuatMultiply(targetBasis, QuatConjugate(qCurHandBasis)));
            if (qWristAlign.W < 0.0f) {
                qWristAlign = {-qWristAlign.X, -qWristAlign.Y, -qWristAlign.Z, -qWristAlign.W};
            }
            constexpr float kMaxWristRad = 160.0f * kDegToRad;
            const float halfAngle = std::acos(std::clamp(qWristAlign.W, -1.0f, 1.0f));
            if (2.0f * halfAngle > kMaxWristRad) {
                const float frac = kMaxWristRad / (2.0f * halfAngle);
                qWristAlign = QuatSlerp({0.0f, 0.0f, 0.0f, 1.0f}, qWristAlign, frac);
            }
            newHandRot = QuatNormalize(QuatMultiply(qWristAlign, baseHandRot));
        }
    }
    bones[handIdx].Rotation = newHandRot;

    // Rigidly propagate hand displacement & rotation to fingers / sockets / held-item bones
    const FQuat qDeltaHand = QuatNormalize(QuatMultiply(newHandRot, QuatConjugate(oldHandRot)));
    for (int32_t dIdx : handDescendants) {
        if (!ValidateBoneArray(bones, numBones, dIdx)) {
            continue;
        }
        const FVector rel = Sub(AtomPos(bones[dIdx]), pH);
        SetAtomPos(bones[dIdx], Add(pTargetClamped, QuatRotateVector(qDeltaHand, rel)));
        bones[dIdx].Rotation = QuatNormalize(QuatMultiply(qDeltaHand, bones[dIdx].Rotation));
    }

    // Reconstruct forearm extras (e.g. L_SleeveJNT / R_SleeveJNT) after hand solve so wrist-mounted
    // cuffs swing smoothly toward the palm direction without forearm twist.
    FQuat qSleeveSwing{0.0f, 0.0f, 0.0f, 1.0f};
    const FVector foreDir = NormalizeSafe(Sub(pTargetClamped, pE_new), dir);
    FVector palmDir = foreDir;
    bool hasPalmDir = false;
    if (auxBones && ValidateBoneArray(bones, numBones, auxBones->MiddleBase)) {
        const FVector vPalm = Sub(AtomPos(bones[auxBones->MiddleBase]), pTargetClamped);
        if (Length(vPalm) > 1e-3f) {
            palmDir = NormalizeSafe(vPalm, foreDir);
            hasPalmDir = true;
        }
    } else if (hasTargetBasis) {
        palmDir = NormalizeSafe(QuatRotateVector(targetBasis, {1.0f, 0.0f, 0.0f}), foreDir);
        hasPalmDir = true;
    }
    if (hasPalmDir) {
        FQuat rawSwing = QuatFromTo(foreDir, palmDir);
        if (rawSwing.W < 0.0f) {
            rawSwing = {-rawSwing.X, -rawSwing.Y, -rawSwing.Z, -rawSwing.W};
        }
        constexpr float kSleeveHandFollow = 0.90f;
        constexpr float kMaxSleeveBendRad = 80.0f * kDegToRad;
        const float swingAngle = 2.0f * std::acos(std::clamp(rawSwing.W, -1.0f, 1.0f));
        if (swingAngle > 1e-4f) {
            const float targetAngle = std::min(swingAngle * kSleeveHandFollow, kMaxSleeveBendRad);
            qSleeveSwing = QuatSlerp({0.0f, 0.0f, 0.0f, 1.0f}, rawSwing, targetAngle / swingAngle);
        }
    }
    reconstructExtras(auxBones ? auxBones->ForeExtras : nullptr, lowerIdx, pE, pE_new, qForeTotal, handIdx, L2, &qSleeveSwing, &pTargetClamped);
    return true;
}

void ComputeVRMeleeTraceSegment(
    const VRMeleeTraceInput& in,
    FVector& outStartTrace,
    FVector& outEndTrace,
    FVector& outExtent) {
    outExtent = {18.0f, 18.0f, 18.0f};
    const FVector handPos = IsFiniteVec(in.HandWorldPos) ? in.HandWorldPos : FVector{0.0f, 0.0f, 0.0f};
    const FVector prevPos = IsFiniteVec(in.PrevHandWorldPos) ? in.PrevHandWorldPos : handPos;
    const FVector handFwd = IsFiniteVec(in.HandForwardWorld)
        ? NormalizeSafe(in.HandForwardWorld, {1.0f, 0.0f, 0.0f})
        : FVector{1.0f, 0.0f, 0.0f};
    const FVector prevFwd = IsFiniteVec(in.PrevHandForwardWorld)
        ? NormalizeSafe(in.PrevHandForwardWorld, handFwd)
        : handFwd;

    if (in.IsWeaponHand) {
        const FVector shaftDir = IsFiniteVec(in.HandUpWorld)
            ? NormalizeSafe(in.HandUpWorld, {0.0f, 0.0f, 1.0f})
            : FVector{0.0f, 0.0f, 1.0f};
        const FVector prevShaftDir = IsFiniteVec(in.PrevHandUpWorld)
            ? NormalizeSafe(in.PrevHandUpWorld, shaftDir)
            : shaftDir;
        constexpr float kWeaponLen = 72.0f;
        const FVector tipNow = Add(handPos, Scale(shaftDir, kWeaponLen));
        const FVector tipPrev = Add(prevPos, Scale(prevShaftDir, kWeaponLen));
        const FVector tipDelta = Sub(tipNow, tipPrev);
        const float tipMoveDist = Length(tipDelta);
        outExtent = {20.0f, 20.0f, 20.0f};
        if (tipMoveDist > 10.0f && tipMoveDist < 140.0f) {
            const float align = std::fabs(Dot(Scale(tipDelta, 1.0f / tipMoveDist), shaftDir));
            if (align < 0.75f) {
                // Sideways slash arc: sweep from previous umbrella tip to current umbrella tip
                outStartTrace = tipPrev;
                outEndTrace = tipNow;
                return;
            }
        }
        // Vertical poke/thrust or stationary fallback along umbrella shaft (+Z)
        outStartTrace = Sub(handPos, Scale(shaftDir, 6.0f));
        outEndTrace = tipNow;
        return;
    }

    // Left hand fist / punch
    const FVector fistTipNow = Add(handPos, Scale(handFwd, 30.0f));
    const FVector moveDelta = Sub(fistTipNow, prevPos);
    const float moveDist = Length(moveDelta);
    if (moveDist > 8.0f && moveDist < 80.0f) {
        outStartTrace = prevPos;
    } else {
        outStartTrace = Sub(handPos, Scale(handFwd, 10.0f));
    }
    outEndTrace = fistTipNow;
}

void ApplyHeadAndBodyIK(
    FBoneAtom* bones,
    int32_t numBones,
    const SkeletonBoneMap& map,
    const VRPoseTargetsComp& targets,
    float armLengthScale,
    bool hideHead,
    float maxTorsoYawDeg,
    float maxArmStretch) {
    if (!bones || numBones <= 0 || !map.HasAnyIKBone()) {
        return;
    }

    // Compute upright factor (1.0 when standing/running/jumping, 0.0 when crawling/diving horizontally)
    const int32_t topIdx = (map.Neck >= 0) ? map.Neck : map.Head;
    const int32_t botIdx = ValidateBoneArray(bones, numBones, map.Pelvis)
        ? map.Pelvis
        : (ValidateBoneArray(bones, numBones, map.Spine) ? map.Spine : 0);
    float upright = 1.0f;
    if (ValidateBoneArray(bones, numBones, topIdx) && ValidateBoneArray(bones, numBones, botIdx)) {
        const FVector torsoDir = NormalizeSafe(Sub(AtomPos(bones[topIdx]), AtomPos(bones[botIdx])), {0.0f, 0.0f, 1.0f});
        upright = std::clamp((torsoDir.Z - 0.35f) / 0.45f, 0.0f, 1.0f);
    }

    // 0. Room-scale body coupling: move torso/shoulders underneath real VR eyes when upright
    if (targets.FirstPerson && upright > 0.01f && IsFiniteVec(targets.HeadOffsetComp)) {
        constexpr float kMaxBodyFollowXY = 14.0f;
        const float rawXY = std::hypot(targets.HeadOffsetComp.X, targets.HeadOffsetComp.Y);
        const float xyScale = (rawXY > kMaxBodyFollowXY && rawXY > 1e-4f) ? (kMaxBodyFollowXY / rawXY) : 1.0f;
        const float dx = targets.HeadOffsetComp.X * xyScale * upright;
        const float dy = targets.HeadOffsetComp.Y * xyScale * upright;
        if (std::fabs(dx) > 1e-4f || std::fabs(dy) > 1e-4f) {
            for (int32_t i = 0; i < numBones; ++i) {
                bones[i].Translation[0] += dx;
                bones[i].Translation[1] += dy;
            }
        }
        const float zShift = std::clamp(targets.HeadOffsetComp.Z, -4.0f, 3.0f) * upright;
        if (std::fabs(zShift) > 1e-4f && ValidateBoneArray(bones, numBones, map.Spine)) {
            bones[map.Spine].Translation[2] += zShift;
            for (int32_t dIdx : map.SpineDescendants) {
                if (ValidateBoneArray(bones, numBones, dIdx)) {
                    bones[dIdx].Translation[2] += zShift;
                }
            }
        }
    }

    const FQuat qCharToCompOrig = ComputeCharacterFrameQuat(bones, numBones, map);
    const FVector charUpOrig    = QuatRotateVector(qCharToCompOrig, {0.0f, 0.0f, 1.0f});

    // 1. Torso yaw constraint + upper-spine twist + ergonomic neck orientation
    if (targets.HeadValid && ValidateBoneArray(bones, numBones, map.Head) && IsFiniteQuat(targets.HeadRelRot)) {
        FQuat remainingHeadRel = QuatNormalize(targets.HeadRelRot);
        const FVector headFwdChar = QuatRotateVector(remainingHeadRel, {1.0f, 0.0f, 0.0f});
        const float rawHeadYaw = std::atan2(headFwdChar.Y, headFwdChar.X);
        float remainingYaw = rawHeadYaw;

        // Stage A: Constrain pelvis/whole-body yaw to stay within maxTorsoYawDeg of VR gaze when upright
        const float maxPelvisYawRad = std::clamp(maxTorsoYawDeg, 0.0f, 90.0f) * kDegToRad;
        if (upright > 0.01f && std::fabs(rawHeadYaw) > maxPelvisYawRad) {
            const float excessYaw = ((rawHeadYaw > 0.0f) ? (rawHeadYaw - maxPelvisYawRad) : (rawHeadYaw + maxPelvisYawRad)) * upright;
            const FQuat qPelvisComp = QuatFromAxisAngle({0.0f, 0.0f, (charUpOrig.Z >= 0.0f) ? 1.0f : -1.0f}, excessYaw);
            const int32_t pelvisIdx = ValidateBoneArray(bones, numBones, map.Pelvis) ? map.Pelvis : 0;
            const FVector pivot = AtomPos(bones[pelvisIdx]);
            for (int32_t i = 0; i < numBones; ++i) {
                const FVector rel = Sub(AtomPos(bones[i]), pivot);
                SetAtomPos(bones[i], Add(pivot, QuatRotateVector(qPelvisComp, rel)));
                bones[i].Rotation = QuatNormalize(QuatMultiply(qPelvisComp, bones[i].Rotation));
            }
            remainingHeadRel = QuatNormalize(QuatMultiply(QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, -excessYaw), remainingHeadRel));
            remainingYaw -= excessYaw;
        }

        // Stage B: Smooth upper-spine yaw share (max +-18 deg) across Spine and Spine1
        const float spineTotalYaw = std::clamp(remainingYaw * 0.40f, -18.0f * kDegToRad, 18.0f * kDegToRad) * upright;
        if (std::fabs(spineTotalYaw) > 1e-4f) {
            const FQuat qCharPostPelvis = ComputeCharacterFrameQuat(bones, numBones, map);
            const FQuat qCharPostPelvisInv = QuatConjugate(qCharPostPelvis);
            auto makeSpineDelta = [&](float dy) -> FQuat {
                return QuatNormalize(QuatMultiply(
                    QuatMultiply(qCharPostPelvis, QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, dy)),
                    qCharPostPelvisInv));
            };
            if (ValidateBoneArray(bones, numBones, map.Spine) &&
                ValidateBoneArray(bones, numBones, map.Spine1) &&
                map.Spine != map.Spine1) {
                RotateBoneAndDescendants(bones, numBones, map.Spine, map.SpineDescendants, makeSpineDelta(0.45f * spineTotalYaw));
                RotateBoneAndDescendants(bones, numBones, map.Spine1, map.Spine1Descendants, makeSpineDelta(0.55f * spineTotalYaw));
            } else if (ValidateBoneArray(bones, numBones, map.Spine)) {
                RotateBoneAndDescendants(bones, numBones, map.Spine, map.SpineDescendants, makeSpineDelta(spineTotalYaw));
            }
            remainingHeadRel = QuatNormalize(QuatMultiply(QuatFromAxisAngle({0.0f, 0.0f, 1.0f}, -spineTotalYaw), remainingHeadRel));
        }

        // Stage C: Tight ergonomic neck rotation relative to chest (+-48 yaw, +-55 pitch, +-35 roll)
        const FQuat qCharPostSpine = ComputeCharacterFrameQuat(bones, numBones, map);
        FQuat clampedRel{};
        ExtractClampedHeadEuler(
            remainingHeadRel,
            48.0f * kDegToRad,
            55.0f * kDegToRad,
            35.0f * kDegToRad,
            clampedRel);
        const FQuat qHeadCompDelta = QuatNormalize(QuatMultiply(QuatMultiply(qCharPostSpine, clampedRel), QuatConjugate(qCharPostSpine)));
        RotateBoneAndDescendants(bones, numBones, map.Head, map.HeadDescendants, qHeadCompDelta);
    }

    // Recompute post-torso frame for natural elbow pole vectors and head tucking;
    // keep targetHandBasisComp anchored to qCharToCompOrig so hands stay locked to VR controllers.
    const FQuat qCharPostTorso = ComputeCharacterFrameQuat(bones, numBones, map);
    const FVector charFwd      = QuatRotateVector(qCharPostTorso, {1.0f, 0.0f, 0.0f});
    const FVector charRight    = QuatRotateVector(qCharPostTorso, {0.0f, 1.0f, 0.0f});
    const FVector charUp       = QuatRotateVector(qCharPostTorso, {0.0f, 0.0f, 1.0f});

    // 2. Left Arm 2-bone IK
    const SkeletonRefPose* refPosePtr = map.RefPose.Valid.empty() ? nullptr : &map.RefPose;
    if (targets.LeftHandValid && map.HasValidLeftArm()) {
        const FVector poleL = NormalizeSafe(
            Add(Scale(charRight, -0.28f), Add(Scale(charUp, -0.82f), Scale(charFwd, -0.50f))),
            {0.0f, -0.3f, -0.95f});
        FQuat targetHandBasisComp{};
        const FQuat* pTargetHandBasis = nullptr;
        if (IsFiniteQuat(targets.LeftHandRelRot)) {
            targetHandBasisComp = QuatNormalize(QuatMultiply(qCharToCompOrig, QuatNormalize(targets.LeftHandRelRot)));
            pTargetHandBasis = &targetHandBasisComp;
        }
        const ArmAuxBones auxL{
            &map.LeftUpperArmExtras,
            &map.LeftForeArmExtras,
            map.LeftMiddleBase,
            map.LeftThumbBase,
            map.LeftPinkyBase,
            refPosePtr
        };
        SolveTwoBoneArmIK(
            bones, numBones,
            map.LeftUpperArm, map.LeftForeArm, map.LeftHand, map.LeftHandDescendants,
            targets.LeftHandPos, pTargetHandBasis, poleL, armLengthScale, &auxL, maxArmStretch);
    }

    // 3. Right Arm 2-bone IK
    if (targets.RightHandValid && map.HasValidRightArm()) {
        const FVector poleR = NormalizeSafe(
            Add(Scale(charRight, 0.28f), Add(Scale(charUp, -0.82f), Scale(charFwd, -0.50f))),
            {0.0f, 0.3f, -0.95f});
        FQuat targetHandBasisComp{};
        const FQuat* pTargetHandBasis = nullptr;
        if (IsFiniteQuat(targets.RightHandRelRot)) {
            targetHandBasisComp = QuatNormalize(QuatMultiply(qCharToCompOrig, QuatNormalize(targets.RightHandRelRot)));
            pTargetHandBasis = &targetHandBasisComp;
        }
        const ArmAuxBones auxR{
            &map.RightUpperArmExtras,
            &map.RightForeArmExtras,
            map.RightMiddleBase,
            map.RightThumbBase,
            map.RightPinkyBase,
            refPosePtr
        };
        SolveTwoBoneArmIK(
            bones, numBones,
            map.RightUpperArm, map.RightForeArm, map.RightHand, map.RightHandDescendants,
            targets.RightHandPos, pTargetHandBasis, poleR, armLengthScale, &auxR, maxArmStretch);
    }

    // 4. Local first-person head shrink (performed AFTER head/arm IK and AFTER eye anchor sampling)
    if (hideHead && ValidateBoneArray(bones, numBones, map.Head)) {
        const FVector tuckedPos = Add(AtomPos(bones[map.Head]), Scale(charFwd, -6.0f));
        SetAtomPos(bones[map.Head], tuckedPos);
        bones[map.Head].Scale3D[0] = 0.001f;
        bones[map.Head].Scale3D[1] = 0.001f;
        bones[map.Head].Scale3D[2] = 0.001f;
        bones[map.Head].Scale3D[3] = 0.0f;
        for (int32_t dIdx : map.HeadDescendants) {
            if (!ValidateBoneArray(bones, numBones, dIdx)) {
                continue;
            }
            SetAtomPos(bones[dIdx], tuckedPos);
            bones[dIdx].Scale3D[0] = 0.001f;
            bones[dIdx].Scale3D[1] = 0.001f;
            bones[dIdx].Scale3D[2] = 0.001f;
            bones[dIdx].Scale3D[3] = 0.0f;
        }
    }
}

const SkeletonBoneMap* ResolveSkeletonBones(uintptr_t exeBase, void* skelMesh) {
    if (!exeBase || !skelMesh) {
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        auto it = g_skelCache.find(skelMesh);
        if (it != g_skelCache.end()) {
            return &it->second;
        }
        if (g_skelCache.size() > 256) {
            g_skelCache.clear();
        }
    }

    const uint8_t* meshBytes = static_cast<const uint8_t*>(skelMesh);
    if (!IsReadableRange(meshBytes + UE3SkelOffsets::kSkelMesh_RefSkeletonData, 16)) {
        return nullptr;
    }
    const uint8_t* refData = *reinterpret_cast<const uint8_t* const*>(meshBytes + UE3SkelOffsets::kSkelMesh_RefSkeletonData);
    const int32_t refNum = *reinterpret_cast<const int32_t*>(meshBytes + UE3SkelOffsets::kSkelMesh_RefSkeletonNum);
    if (!refData || refNum <= 0 || refNum > 1024) {
        return nullptr;
    }
    if (!IsReadableRange(refData, static_cast<size_t>(refNum) * UE3SkelOffsets::kMeshBone_Stride)) {
        return nullptr;
    }

    std::vector<std::string> names(static_cast<size_t>(refNum));
    std::vector<int32_t> parents(static_cast<size_t>(refNum), -1);
    SkeletonRefPose refPose{};
    refPose.LocalPos.resize(static_cast<size_t>(refNum), {0.0f, 0.0f, 0.0f});
    refPose.LocalRot.resize(static_cast<size_t>(refNum), {0.0f, 0.0f, 0.0f, 1.0f});
    refPose.Valid.resize(static_cast<size_t>(refNum), 0);

    for (int32_t i = 0; i < refNum; ++i) {
        const uint8_t* bone = refData + static_cast<size_t>(i) * UE3SkelOffsets::kMeshBone_Stride;
        const int32_t nameIdx = *reinterpret_cast<const int32_t*>(bone + UE3SkelOffsets::kMeshBone_NameIndex);
        const int32_t parentIdx = *reinterpret_cast<const int32_t*>(bone + UE3SkelOffsets::kMeshBone_ParentIndex);
        names[static_cast<size_t>(i)] = ReadUE3FName(exeBase, nameIdx);
        parents[static_cast<size_t>(i)] = parentIdx;

        const FQuat q = *reinterpret_cast<const FQuat*>(bone + UE3SkelOffsets::kMeshBone_Orientation);
        const FVector p = *reinterpret_cast<const FVector*>(bone + UE3SkelOffsets::kMeshBone_Position);
        const float qLenSq = q.X * q.X + q.Y * q.Y + q.Z * q.Z + q.W * q.W;
        if (IsFiniteVec(p) && IsFiniteQuat(q) && qLenSq > 1e-6f) {
            refPose.LocalPos[static_cast<size_t>(i)] = p;
            refPose.LocalRot[static_cast<size_t>(i)] = QuatNormalize(q);
            refPose.Valid[static_cast<size_t>(i)] = 1;
        }
    }
    refPose.ParentIndices = parents;

    SkeletonBoneMap resolved = BuildBoneMapFromHierarchy(names, parents);
    resolved.RefPose = std::move(refPose);
    if (g_logCb) {
        auto boneName = [&](int32_t idx) -> const char* {
            return (idx >= 0 && idx < refNum) ? names[static_cast<size_t>(idx)].c_str() : "none";
        };
        char msg[512]{};
        std::snprintf(msg, sizeof(msg),
            "Resolved skeleton bones (%d total): Pelvis=%s(%d) Spine=%s(%d) Spine1=%s(%d) Head=%s(%d) Neck=%s(%d) LArm=(%s:%d,%s:%d,%s:%d) RArm=(%s:%d,%s:%d,%s:%d) LArmExtras=(%zu,%zu) RArmExtras=(%zu,%zu) LFingers=(%d,%d,%d) RFingers=(%d,%d,%d)",
            refNum,
            boneName(resolved.Pelvis), resolved.Pelvis,
            boneName(resolved.Spine), resolved.Spine,
            boneName(resolved.Spine1), resolved.Spine1,
            boneName(resolved.Head), resolved.Head,
            boneName(resolved.Neck), resolved.Neck,
            boneName(resolved.LeftUpperArm), resolved.LeftUpperArm,
            boneName(resolved.LeftForeArm), resolved.LeftForeArm,
            boneName(resolved.LeftHand), resolved.LeftHand,
            boneName(resolved.RightUpperArm), resolved.RightUpperArm,
            boneName(resolved.RightForeArm), resolved.RightForeArm,
            boneName(resolved.RightHand), resolved.RightHand,
            resolved.LeftUpperArmExtras.size(), resolved.LeftForeArmExtras.size(),
            resolved.RightUpperArmExtras.size(), resolved.RightForeArmExtras.size(),
            resolved.LeftMiddleBase, resolved.LeftThumbBase, resolved.LeftPinkyBase,
            resolved.RightMiddleBase, resolved.RightThumbBase, resolved.RightPinkyBase);
        LogLine(msg);

        auto appendExtrasRef = [&](std::string& out, const std::vector<int32_t>& list) {
            for (int32_t idx : list) {
                if (!resolved.RefPose.HasBone(idx)) {
                    continue;
                }
                const FVector& lp = resolved.RefPose.LocalPos[static_cast<size_t>(idx)];
                const FQuat& lq = resolved.RefPose.LocalRot[static_cast<size_t>(idx)];
                char entry[160]{};
                std::snprintf(entry, sizeof(entry),
                    " %s(%d,p=%d pos=(%.2f,%.2f,%.2f) q=(%.3f,%.3f,%.3f,%.3f))",
                    boneName(idx), idx, parents[static_cast<size_t>(idx)],
                    lp.X, lp.Y, lp.Z, lq.X, lq.Y, lq.Z, lq.W);
                if (out.size() + std::strlen(entry) < 480) {
                    out += entry;
                }
            }
        };
        if (!resolved.LeftUpperArmExtras.empty() || !resolved.LeftForeArmExtras.empty() ||
            !resolved.RightUpperArmExtras.empty() || !resolved.RightForeArmExtras.empty()) {
            std::string extrasLog = "ArmExtras RefPose:";
            appendExtrasRef(extrasLog, resolved.LeftUpperArmExtras);
            appendExtrasRef(extrasLog, resolved.LeftForeArmExtras);
            appendExtrasRef(extrasLog, resolved.RightUpperArmExtras);
            appendExtrasRef(extrasLog, resolved.RightForeArmExtras);
            LogLine(extrasLog.c_str());
        }

        if (!resolved.HasValidLeftArm() || !resolved.HasValidRightArm() || resolved.Head < 0) {
            std::string dump = "Skeleton dump: ";
            const int32_t limit = std::min(refNum, 64);
            for (int32_t i = 0; i < limit; ++i) {
                char entry[96]{};
                std::snprintf(entry, sizeof(entry), "%d:%s(%d) ", i, names[static_cast<size_t>(i)].c_str(), parents[static_cast<size_t>(i)]);
                if (dump.size() + std::strlen(entry) > 480) {
                    LogLine(dump.c_str());
                    dump = "Skeleton dump (cont): ";
                }
                dump += entry;
            }
            if (!dump.empty()) {
                LogLine(dump.c_str());
            }
        }
    }

    std::lock_guard<std::mutex> lock(g_cacheMutex);
    auto [it, inserted] = g_skelCache.emplace(skelMesh, std::move(resolved));
    return &it->second;
}

void ClearSkeletonBoneCache() {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    g_skelCache.clear();
}

bool SampleCharacterHeadWorldPose(
    void* skelMeshComp,
    uintptr_t exeBase,
    FVector& outActorOrigin,
    FVector& outHeadWorldPos,
    FVector& outHeadCompPos) {
    if (!skelMeshComp || !exeBase) {
        return false;
    }
    const uint8_t* comp = static_cast<const uint8_t*>(skelMeshComp);
    void* skelMesh = *reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SkeletalMesh);
    const FBoneAtom* bones = *reinterpret_cast<const FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
    const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
    if (!skelMesh || !bones || numBones <= 0 || numBones > 1024) {
        return false;
    }

    const SkeletonBoneMap* map = ResolveSkeletonBones(exeBase, skelMesh);
    if (!map) {
        return false;
    }
    const int32_t headIdx = (map->Head >= 0) ? map->Head : map->Neck;
    if (!ValidateBoneArray(bones, numBones, headIdx)) {
        return false;
    }

    const FMatrix& l2w = *reinterpret_cast<const FMatrix*>(comp + UE3SkelOffsets::kSkelMeshComp_LocalToWorld);
    outActorOrigin = {l2w.M[3][0], l2w.M[3][1], l2w.M[3][2]};
    outHeadCompPos = AtomPos(bones[headIdx]);
    outHeadWorldPos = TransformPointByMatrix(l2w, outHeadCompPos);
    return IsFiniteVec(outActorOrigin) && IsFiniteVec(outHeadWorldPos);
}

bool ApplyVRPoseToSkeletalMeshComponent(
    void* skelMeshComp,
    uintptr_t exeBase,
    const VRPoseTargetsComp& targets,
    float armLengthScale,
    bool hideHead,
    float maxTorsoYawDeg,
    float maxArmStretch) {
    if (!skelMeshComp || !exeBase) {
        return false;
    }
    uint8_t* comp = static_cast<uint8_t*>(skelMeshComp);
    if (*reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_ParentAnimComponent) != nullptr) {
        return false;
    }
    void* skelMesh = *reinterpret_cast<void* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SkeletalMesh);
    FBoneAtom* bones = *reinterpret_cast<FBoneAtom* const*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesData);
    const int32_t numBones = *reinterpret_cast<const int32_t*>(comp + UE3SkelOffsets::kSkelMeshComp_SpaceBasesNum);
    if (!skelMesh || !bones || numBones <= 0 || numBones > 1024) {
        return false;
    }
    const SkeletonBoneMap* map = ResolveSkeletonBones(exeBase, skelMesh);
    if (!map || !map->HasAnyIKBone()) {
        return false;
    }
    ApplyHeadAndBodyIK(bones, numBones, *map, targets, armLengthScale, hideHead, maxTorsoYawDeg, maxArmStretch);
    return true;
}

} // namespace HatVR
