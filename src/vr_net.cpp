#include "vr_net.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace HatVR {

namespace {

constexpr const wchar_t* kModName = L"HatInTimeVR";
constexpr const wchar_t* kChannelV1 = L"V1";
constexpr size_t kRawPacketBytes = 38;
constexpr size_t kBase64Chars = 52; // ceil(38 / 3) * 4

constexpr float kPosScale = 100.0f;
constexpr float kPosMaxCoord = 327.67f;
constexpr float kQuatScale = 32767.0f;

constexpr uint64_t kStaleFadeStartMs = 500;
constexpr uint64_t kStaleDropMs = 750;
constexpr uint64_t kPruneEntryMs = 3000;

struct UE3FString {
    wchar_t* Data = nullptr;
    int32_t  Num = 0;
    int32_t  Max = 0;
};

struct RemotePoseEntry {
    uint8_t  LastSeq = 0;
    bool     HasSeq = false;
    uint64_t LastRecvMs = 0;
    uint64_t LastEvalMs = 0;
    VRPoseTargetsComp Target{};
    VRPoseTargetsComp Smoothed{};
    bool     HasSmoothed = false;
};

VRNet g_vrNet;
NetLogCallback g_netLogCb = nullptr;
std::mutex g_remoteMutex;
std::unordered_map<void*, RemotePoseEntry> g_remotePoses;

void LogNet(const char* msg) {
    if (g_netLogCb) {
        g_netLogCb(msg);
    }
}

inline int16_t PackCoord(float v) {
    if (!std::isfinite(v)) {
        return 0;
    }
    const float clamped = std::clamp(v, -kPosMaxCoord, kPosMaxCoord);
    return static_cast<int16_t>(std::lround(clamped * kPosScale));
}

inline float UnpackCoord(int16_t q) {
    return static_cast<float>(q) / kPosScale;
}

inline void WriteI16LE(uint8_t* dst, int16_t val) {
    const uint16_t u = static_cast<uint16_t>(val);
    dst[0] = static_cast<uint8_t>(u & 0xFFu);
    dst[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
}

inline int16_t ReadI16LE(const uint8_t* src) {
    const uint16_t u = static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8);
    return static_cast<int16_t>(u);
}

inline void PackVecAndQuat(uint8_t* dst, const FVector& p, const FQuat& qIn) {
    WriteI16LE(dst + 0, PackCoord(p.X));
    WriteI16LE(dst + 2, PackCoord(p.Y));
    WriteI16LE(dst + 4, PackCoord(p.Z));

    FQuat q = QuatNormalize(qIn);
    if (q.W < 0.0f) {
        q = {-q.X, -q.Y, -q.Z, -q.W};
    }
    WriteI16LE(dst + 6,  static_cast<int16_t>(std::lround(std::clamp(q.X, -1.0f, 1.0f) * kQuatScale)));
    WriteI16LE(dst + 8,  static_cast<int16_t>(std::lround(std::clamp(q.Y, -1.0f, 1.0f) * kQuatScale)));
    WriteI16LE(dst + 10, static_cast<int16_t>(std::lround(std::clamp(q.Z, -1.0f, 1.0f) * kQuatScale)));
}

inline void UnpackVecAndQuat(const uint8_t* src, FVector& outP, FQuat& outQ) {
    outP.X = UnpackCoord(ReadI16LE(src + 0));
    outP.Y = UnpackCoord(ReadI16LE(src + 2));
    outP.Z = UnpackCoord(ReadI16LE(src + 4));

    const float x = static_cast<float>(ReadI16LE(src + 6)) / kQuatScale;
    const float y = static_cast<float>(ReadI16LE(src + 8)) / kQuatScale;
    const float z = static_cast<float>(ReadI16LE(src + 10)) / kQuatScale;
    const float wSq = std::max(0.0f, 1.0f - (x * x + y * y + z * z));
    outQ = QuatNormalize({x, y, z, std::sqrt(wSq)});
}

constexpr char kB64Table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int DecodeB64Char(wchar_t c) {
    if (c >= L'A' && c <= L'Z') return static_cast<int>(c - L'A');
    if (c >= L'a' && c <= L'z') return static_cast<int>(c - L'a') + 26;
    if (c >= L'0' && c <= L'9') return static_cast<int>(c - L'0') + 52;
    if (c == L'+') return 62;
    if (c == L'/') return 63;
    return -1;
}

inline FVector LerpVec(const FVector& a, const FVector& b, float t) {
    return {
        a.X + (b.X - a.X) * t,
        a.Y + (b.Y - a.Y) * t,
        a.Z + (b.Z - a.Z) * t
    };
}

} // namespace

void SetNetLogCallback(NetLogCallback cb) {
    g_netLogCb = cb;
}

VRNet& GetVRNet() {
    return g_vrNet;
}

bool IsSeqNewer(uint8_t candidate, uint8_t current) {
    const uint8_t diff = static_cast<uint8_t>(candidate - current);
    return diff != 0 && diff < 128;
}

bool EncodeVRPosePacket(const VRPosePacket& pkt, std::wstring& outBase64) {
    uint8_t raw[kRawPacketBytes]{};
    raw[0] = static_cast<uint8_t>((pkt.VersionFlags & 0xF0u) | VRPoseFlags::kVersion1);
    raw[1] = pkt.Seq;
    PackVecAndQuat(raw + 2,  pkt.HeadPos,  pkt.HeadRelRot);
    PackVecAndQuat(raw + 14, pkt.LeftPos,  pkt.LeftRot);
    PackVecAndQuat(raw + 26, pkt.RightPos, pkt.RightRot);

    outBase64.clear();
    outBase64.reserve(kBase64Chars);
    for (size_t i = 0; i < kRawPacketBytes; i += 3) {
        const uint32_t b0 = raw[i];
        const bool has1 = (i + 1) < kRawPacketBytes;
        const bool has2 = (i + 2) < kRawPacketBytes;
        const uint32_t b1 = has1 ? raw[i + 1] : 0u;
        const uint32_t b2 = has2 ? raw[i + 2] : 0u;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

        outBase64.push_back(static_cast<wchar_t>(kB64Table[(triple >> 18) & 0x3Fu]));
        outBase64.push_back(static_cast<wchar_t>(kB64Table[(triple >> 12) & 0x3Fu]));
        outBase64.push_back(has1 ? static_cast<wchar_t>(kB64Table[(triple >> 6) & 0x3Fu]) : L'=');
        outBase64.push_back(has2 ? static_cast<wchar_t>(kB64Table[triple & 0x3Fu]) : L'=');
    }
    return outBase64.size() == kBase64Chars;
}

bool DecodeVRPosePacket(const wchar_t* base64Str, size_t lenChars, VRPosePacket& outPkt) {
    if (!base64Str || lenChars != kBase64Chars) {
        return false;
    }

    uint8_t raw[kRawPacketBytes]{};
    size_t outIdx = 0;
    for (size_t i = 0; i < kBase64Chars; i += 4) {
        const int v0 = DecodeB64Char(base64Str[i + 0]);
        const int v1 = DecodeB64Char(base64Str[i + 1]);
        const bool pad2 = (base64Str[i + 2] == L'=');
        const bool pad3 = (base64Str[i + 3] == L'=');
        const int v2 = pad2 ? 0 : DecodeB64Char(base64Str[i + 2]);
        const int v3 = pad3 ? 0 : DecodeB64Char(base64Str[i + 3]);

        if (v0 < 0 || v1 < 0 || (!pad2 && v2 < 0) || (!pad3 && v3 < 0)) {
            return false;
        }
        if (pad2 && !pad3) {
            return false;
        }

        const uint32_t triple =
            (static_cast<uint32_t>(v0) << 18) |
            (static_cast<uint32_t>(v1) << 12) |
            (static_cast<uint32_t>(v2) << 6) |
             static_cast<uint32_t>(v3);

        if (outIdx < kRawPacketBytes) raw[outIdx++] = static_cast<uint8_t>((triple >> 16) & 0xFFu);
        if (!pad2 && outIdx < kRawPacketBytes) raw[outIdx++] = static_cast<uint8_t>((triple >> 8) & 0xFFu);
        if (!pad3 && outIdx < kRawPacketBytes) raw[outIdx++] = static_cast<uint8_t>(triple & 0xFFu);
    }

    if (outIdx != kRawPacketBytes) {
        return false;
    }
    if ((raw[0] & VRPoseFlags::kVersionMask) != VRPoseFlags::kVersion1) {
        return false;
    }

    outPkt.VersionFlags = raw[0];
    outPkt.Seq = raw[1];
    UnpackVecAndQuat(raw + 2,  outPkt.HeadPos,  outPkt.HeadRelRot);
    UnpackVecAndQuat(raw + 14, outPkt.LeftPos,  outPkt.LeftRot);
    UnpackVecAndQuat(raw + 26, outPkt.RightPos, outPkt.RightRot);
    return true;
}

bool VRNet::InitUE3Bindings(uintptr_t exeBase) {
    if (!exeBase) {
        return false;
    }
    m_pOnlinePartyManager = reinterpret_cast<void**>(exeBase + UE3NetOffsets::kRva_GOnlinePartyManager);
    m_fnBitWriterCtor = reinterpret_cast<decltype(m_fnBitWriterCtor)>(exeBase + UE3NetOffsets::kRva_FBitWriter_Ctor);
    m_fnSerializeFString = reinterpret_cast<decltype(m_fnSerializeFString)>(exeBase + UE3NetOffsets::kRva_SerializeFString);
    m_fnAppFree = reinterpret_cast<decltype(m_fnAppFree)>(exeBase + UE3NetOffsets::kRva_AppFree);
    m_ready = true;
    return true;
}

bool VRNet::TryConsumeOnlinePartyCommand(void* mgr, void** bitReaderPtr, void* senderPlayerState, uint64_t nowMs) {
    if (!m_ready || !mgr || !bitReaderPtr || !*bitReaderPtr) {
        return false;
    }

    uint8_t* br = static_cast<uint8_t*>(*bitReaderPtr);
    const int32_t totalBits = *reinterpret_cast<const int32_t*>(br + UE3NetOffsets::kBitReader_TotalBits);
    const int32_t savedPos  = *reinterpret_cast<const int32_t*>(br + UE3NetOffsets::kBitReader_Pos);
    if (savedPos < 0 || savedPos >= totalBits || totalBits > 0x40000) {
        return false;
    }

    uint8_t savedFlags[UE3NetOffsets::kBitReader_FlagsLen]{};
    std::memcpy(savedFlags, br + UE3NetOffsets::kBitReader_FlagsStart, UE3NetOffsets::kBitReader_FlagsLen);

    UE3FString modName{};
    m_fnSerializeFString(br, &modName);

    const bool isOurs = (modName.Data != nullptr && modName.Num >= 12 && std::wcscmp(modName.Data, kModName) == 0);
    if (!isOurs) {
        if (modName.Data) {
            m_fnAppFree(modName.Data);
        }
        // Rewind FBitReader cleanly so vanilla / other Workshop mods see the exact untouched stream
        *reinterpret_cast<int32_t*>(br + UE3NetOffsets::kBitReader_Pos) = savedPos;
        std::memcpy(br + UE3NetOffsets::kBitReader_FlagsStart, savedFlags, UE3NetOffsets::kBitReader_FlagsLen);
        return false;
    }

    UE3FString command{};
    UE3FString channel{};
    m_fnSerializeFString(br, &command);
    m_fnSerializeFString(br, &channel);

    if (senderPlayerState && command.Data && command.Num > 1 && channel.Data && std::wcscmp(channel.Data, kChannelV1) == 0) {
        VRPosePacket pkt{};
        const size_t cmdLen = static_cast<size_t>(command.Num - 1);
        if (DecodeVRPosePacket(command.Data, cmdLen, pkt)) {
            std::lock_guard<std::mutex> lock(g_remoteMutex);
            auto& entry = g_remotePoses[senderPlayerState];
            if (!entry.HasSeq || IsSeqNewer(pkt.Seq, entry.LastSeq) || (nowMs - entry.LastRecvMs) > 500) {
                entry.LastSeq = pkt.Seq;
                entry.HasSeq = true;
                entry.LastRecvMs = nowMs;

                entry.Target.HeadValid = (pkt.VersionFlags & VRPoseFlags::kHeadValid) != 0;
                entry.Target.HeadPos = pkt.HeadPos;
                entry.Target.HeadRelRot = pkt.HeadRelRot;

                entry.Target.LeftHandValid = (pkt.VersionFlags & VRPoseFlags::kLeftValid) != 0;
                entry.Target.LeftHandPos = pkt.LeftPos;
                entry.Target.LeftHandRelRot = pkt.LeftRot;

                entry.Target.RightHandValid = (pkt.VersionFlags & VRPoseFlags::kRightValid) != 0;
                entry.Target.RightHandPos = pkt.RightPos;
                entry.Target.RightHandRelRot = pkt.RightRot;

                entry.Target.FirstPerson = (pkt.VersionFlags & VRPoseFlags::kFirstPerson) != 0;

                if (!m_loggedFirstRx) {
                    m_loggedFirstRx = true;
                    LogNet("Received first Online Party VR pose packet (HatInTimeVR V1)");
                }
            }
        }
    }

    if (channel.Data) m_fnAppFree(channel.Data);
    if (command.Data) m_fnAppFree(command.Data);
    if (modName.Data) m_fnAppFree(modName.Data);
    return true;
}

void VRNet::BroadcastLocalPoseIfDue(
    const VRPoseTargetsComp& localPose,
    uint64_t nowMs,
    int rateHz,
    bool enabled) {
    if (!m_ready || !enabled || !m_pOnlinePartyManager) {
        return;
    }

    const int clampedHz = std::clamp(rateHz, 5, 45);
    const uint64_t minIntervalMs = static_cast<uint64_t>(1000 / clampedHz);
    if (m_lastSendMs != 0 && (nowMs - m_lastSendMs) < minIntervalMs) {
        return;
    }

    uint8_t* mgr = static_cast<uint8_t*>(*m_pOnlinePartyManager);
    if (!mgr) {
        return;
    }
    if (*reinterpret_cast<const int32_t*>(mgr + UE3NetOffsets::kMgr_bDisconnected) != 0) {
        return;
    }
    if (*reinterpret_cast<const int32_t*>(mgr + UE3NetOffsets::kMgr_bInLobby) == 0) {
        return;
    }
    const int32_t peerCount = *reinterpret_cast<const int32_t*>(mgr + UE3NetOffsets::kMgr_Peers + 8);
    void* const* peersData = *reinterpret_cast<void* const* const*>(mgr + UE3NetOffsets::kMgr_Peers);
    if (!peersData || peerCount <= 0 || peerCount > 256) {
        return;
    }

    // Locate local UHat_GhostPartyPlayerStateBase* (remote peer ptr == nullptr and not destroyed)
    void* localPS = nullptr;
    void* const* psData = *reinterpret_cast<void* const* const*>(mgr + UE3NetOffsets::kMgr_PlayerStates);
    const int32_t psCount = *reinterpret_cast<const int32_t*>(mgr + UE3NetOffsets::kMgr_PlayerStates + 8);
    if (!psData || psCount <= 0 || psCount > 256) {
        return;
    }
    for (int32_t i = 0; i < psCount; ++i) {
        uint8_t* ps = static_cast<uint8_t*>(psData[i]);
        if (!ps) continue;
        const void* remotePeer = *reinterpret_cast<void* const*>(ps + UE3NetOffsets::kPS_RemotePeerPtr);
        const uint32_t flags = *reinterpret_cast<const uint32_t*>(ps + UE3NetOffsets::kPS_Flags);
        if (remotePeer == nullptr && (flags & 2u) == 0) {
            localPS = ps;
            break;
        }
    }
    if (!localPS) {
        return;
    }

    VRPosePacket pkt{};
    pkt.VersionFlags = VRPoseFlags::kVersion1;
    if (localPose.HeadValid)      pkt.VersionFlags |= VRPoseFlags::kHeadValid;
    if (localPose.LeftHandValid)  pkt.VersionFlags |= VRPoseFlags::kLeftValid;
    if (localPose.RightHandValid) pkt.VersionFlags |= VRPoseFlags::kRightValid;
    if (localPose.FirstPerson)    pkt.VersionFlags |= VRPoseFlags::kFirstPerson;
    pkt.Seq = ++m_txSeq;
    pkt.HeadPos = localPose.HeadPos;
    pkt.HeadRelRot = localPose.HeadRelRot;
    pkt.LeftPos = localPose.LeftHandPos;
    pkt.LeftRot = localPose.LeftHandRelRot;
    pkt.RightPos = localPose.RightHandPos;
    pkt.RightRot = localPose.RightHandRelRot;

    std::wstring cmdStr;
    if (!EncodeVRPosePacket(pkt, cmdStr)) {
        return;
    }

    // Build UE3 FBitWriter packet type 0x14 (OnlinePartyCommand), sent UNRELIABLE (bReliable = 0)
    alignas(16) uint8_t writerBuf[0xB0]{};
    m_fnBitWriterCtor(writerBuf, 0x40000);
    void* pWriter = writerBuf;

    using SerializeIntFn = void(__fastcall*)(void* archive, uint32_t* val, uint32_t maxVal);
    using WriteSenderFn  = void(__fastcall*)(void* mgrPtr, void** writerPtr, void* senderPS);
    using SendPacketFn   = int32_t(__fastcall*)(void* mgrPtr, void* peer, void** writerPtr, int32_t bReliable, int32_t channel, int32_t bFlush);

    void** writerVtbl = *reinterpret_cast<void***>(writerBuf);
    uint32_t pktId = 0x14u;
    reinterpret_cast<SerializeIntFn>(writerVtbl[0x18 / 8])(writerBuf, &pktId, 0x15u);

    void** mgrVtbl = *reinterpret_cast<void***>(mgr);
    reinterpret_cast<WriteSenderFn>(mgrVtbl[0xb0 / 8])(mgr, &pWriter, localPS);

    UE3FString fMod{const_cast<wchar_t*>(kModName), static_cast<int32_t>(std::wcslen(kModName) + 1), static_cast<int32_t>(std::wcslen(kModName) + 1)};
    UE3FString fCmd{const_cast<wchar_t*>(cmdStr.c_str()), static_cast<int32_t>(cmdStr.size() + 1), static_cast<int32_t>(cmdStr.size() + 1)};
    UE3FString fChan{const_cast<wchar_t*>(kChannelV1), static_cast<int32_t>(std::wcslen(kChannelV1) + 1), static_cast<int32_t>(std::wcslen(kChannelV1) + 1)};

    m_fnSerializeFString(writerBuf, &fMod);
    m_fnSerializeFString(writerBuf, &fCmd);
    m_fnSerializeFString(writerBuf, &fChan);

    auto* cs = reinterpret_cast<CRITICAL_SECTION*>(mgr + UE3NetOffsets::kMgr_CritSec);
    if (!TryEnterCriticalSection(cs)) {
        EnterCriticalSection(cs);
    }
    const int32_t safePeers = *reinterpret_cast<const int32_t*>(mgr + UE3NetOffsets::kMgr_Peers + 8);
    void* const* safePeersData = *reinterpret_cast<void* const* const*>(mgr + UE3NetOffsets::kMgr_Peers);
    auto sendFn = reinterpret_cast<SendPacketFn>(mgrVtbl[0x38 / 8]);
    if (safePeersData && safePeers > 0 && safePeers <= 256) {
        for (int32_t i = 0; i < safePeers; ++i) {
            if (safePeersData[i]) {
                sendFn(mgr, safePeersData[i], &pWriter, 0, 0, 0);
            }
        }
    }
    LeaveCriticalSection(cs);

    void* writerAlloc = *reinterpret_cast<void**>(writerBuf + UE3NetOffsets::kBitWriter_BufferPtr);
    if (writerAlloc) {
        m_fnAppFree(writerAlloc);
    }

    m_lastSendMs = nowMs;
    if (!m_loggedFirstTx) {
        m_loggedFirstTx = true;
        LogNet("Sent first Online Party VR pose packet (unreliable packet 0x14)");
    }
}

bool VRNet::LookupRemotePoseForMesh(void* skelMeshComp, uint64_t nowMs, VRPoseTargetsComp& outPose) {
    if (!m_ready || !skelMeshComp || !m_pOnlinePartyManager) {
        return false;
    }

    uint8_t* mgr = static_cast<uint8_t*>(*m_pOnlinePartyManager);
    if (!mgr) {
        return false;
    }
    if (*reinterpret_cast<const int32_t*>(mgr + UE3NetOffsets::kMgr_bDisconnected) != 0) {
        return false;
    }

    void* const* psData = *reinterpret_cast<void* const* const*>(mgr + UE3NetOffsets::kMgr_PlayerStates);
    const int32_t psCount = *reinterpret_cast<const int32_t*>(mgr + UE3NetOffsets::kMgr_PlayerStates + 8);
    if (!psData || psCount <= 0 || psCount > 256) {
        return false;
    }

    void* matchedPS = nullptr;
    for (int32_t i = 0; i < psCount; ++i) {
        uint8_t* ps = static_cast<uint8_t*>(psData[i]);
        if (!ps) continue;
        const void* remotePeer = *reinterpret_cast<void* const*>(ps + UE3NetOffsets::kPS_RemotePeerPtr);
        if (remotePeer == nullptr) continue;
        const uint32_t flags = *reinterpret_cast<const uint32_t*>(ps + UE3NetOffsets::kPS_Flags);
        if ((flags & 2u) != 0) continue;

        uint8_t* ghost = static_cast<uint8_t*>(*reinterpret_cast<void* const*>(ps + UE3NetOffsets::kPS_GhostActor));
        if (!ghost) continue;
        void* ghostMesh = *reinterpret_cast<void* const*>(ghost + UE3NetOffsets::kGhost_SkeletalMeshComp);
        if (ghostMesh == skelMeshComp) {
            matchedPS = ps;
            break;
        }
    }

    if (!matchedPS) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_remoteMutex);
    if ((nowMs - m_lastPruneMs) >= 1000) {
        m_lastPruneMs = nowMs;
        for (auto it = g_remotePoses.begin(); it != g_remotePoses.end(); ) {
            if ((nowMs - it->second.LastRecvMs) > kPruneEntryMs) {
                it = g_remotePoses.erase(it);
            } else {
                ++it;
            }
        }
    }

    auto it = g_remotePoses.find(matchedPS);
    if (it == g_remotePoses.end()) {
        return false;
    }

    auto& e = it->second;
    const uint64_t ageMs = (nowMs >= e.LastRecvMs) ? (nowMs - e.LastRecvMs) : 0;
    if (ageMs >= kStaleDropMs) {
        return false;
    }

    if (!e.HasSmoothed) {
        e.Smoothed = e.Target;
        e.HasSmoothed = true;
        e.LastEvalMs = nowMs;
    } else {
        const float dt = std::clamp(static_cast<float>(nowMs - e.LastEvalMs) * 0.001f, 0.001f, 0.1f);
        e.LastEvalMs = nowMs;
        const float alpha = 1.0f - std::exp(-dt * 18.0f);

        e.Smoothed.HeadValid = e.Target.HeadValid;
        e.Smoothed.HeadPos = LerpVec(e.Smoothed.HeadPos, e.Target.HeadPos, alpha);
        e.Smoothed.HeadRelRot = QuatSlerp(e.Smoothed.HeadRelRot, e.Target.HeadRelRot, alpha);

        e.Smoothed.LeftHandValid = e.Target.LeftHandValid;
        e.Smoothed.LeftHandPos = LerpVec(e.Smoothed.LeftHandPos, e.Target.LeftHandPos, alpha);
        e.Smoothed.LeftHandRelRot = QuatSlerp(e.Smoothed.LeftHandRelRot, e.Target.LeftHandRelRot, alpha);

        e.Smoothed.RightHandValid = e.Target.RightHandValid;
        e.Smoothed.RightHandPos = LerpVec(e.Smoothed.RightHandPos, e.Target.RightHandPos, alpha);
        e.Smoothed.RightHandRelRot = QuatSlerp(e.Smoothed.RightHandRelRot, e.Target.RightHandRelRot, alpha);

        e.Smoothed.FirstPerson = e.Target.FirstPerson;
    }

    outPose = e.Smoothed;
    if (ageMs > kStaleFadeStartMs) {
        const float fade = 1.0f - static_cast<float>(ageMs - kStaleFadeStartMs) / static_cast<float>(kStaleDropMs - kStaleFadeStartMs);
        outPose.HeadRelRot = QuatSlerp({0, 0, 0, 1}, outPose.HeadRelRot, fade);
        outPose.LeftHandRelRot = QuatSlerp({0, 0, 0, 1}, outPose.LeftHandRelRot, fade);
        outPose.RightHandRelRot = QuatSlerp({0, 0, 0, 1}, outPose.RightHandRelRot, fade);
    }
    return true;
}

void VRNet::Reset() {
    std::lock_guard<std::mutex> lock(g_remoteMutex);
    g_remotePoses.clear();
    m_txSeq = 0;
    m_lastSendMs = 0;
    m_lastPruneMs = 0;
    m_loggedFirstRx = false;
    m_loggedFirstTx = false;
}

} // namespace HatVR
