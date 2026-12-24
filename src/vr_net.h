#pragma once

#include "vr_ik.h"
#include "vr_math.h"

#include <cstdint>
#include <string>

namespace HatVR {

// Wire format flags in VRPosePacket::VersionFlags (low nibble = version 1)
namespace VRPoseFlags {
    constexpr uint8_t kVersionMask = 0x0F;
    constexpr uint8_t kVersion1    = 0x01;
    constexpr uint8_t kHeadValid   = 0x10;
    constexpr uint8_t kLeftValid   = 0x20;
    constexpr uint8_t kRightValid  = 0x40;
    constexpr uint8_t kFirstPerson = 0x80;
} // namespace VRPoseFlags

struct VRPosePacket {
    uint8_t VersionFlags = VRPoseFlags::kVersion1;
    uint8_t Seq = 0;
    FVector HeadPos{0.0f, 0.0f, 0.0f};
    FQuat   HeadRelRot{0.0f, 0.0f, 0.0f, 1.0f};
    FVector LeftPos{0.0f, 0.0f, 0.0f};
    FQuat   LeftRot{0.0f, 0.0f, 0.0f, 1.0f};
    FVector RightPos{0.0f, 0.0f, 0.0f};
    FQuat   RightRot{0.0f, 0.0f, 0.0f, 1.0f};
};

// Verified UE3 Online Party RVAs / offsets (HatinTimeGame.exe build 12097, 64-bit)
namespace UE3NetOffsets {
    constexpr uintptr_t kRva_GOnlinePartyManager      = 0x129d660;
    constexpr uintptr_t kRva_HandleOnlinePartyCommand = 0x0b06b80;
    constexpr uintptr_t kRva_FBitWriter_Ctor          = 0x00d0940;
    constexpr uintptr_t kRva_SerializeFString         = 0x0103d00;
    constexpr uintptr_t kRva_AppFree                  = 0x00b8bc0;

    constexpr size_t kMgr_bDisconnected = 0x08; // int32_t
    constexpr size_t kMgr_bInLobby      = 0x0c; // int32_t
    constexpr size_t kMgr_PlayerStates  = 0x24; // TArray<void*> (Data +0x24, Num +0x2c)
    constexpr size_t kMgr_Peers         = 0x48; // TArray<void*> (Data +0x48, Num +0x50)
    constexpr size_t kMgr_CritSec       = 0x60; // CRITICAL_SECTION

    constexpr size_t kPS_RemotePeerPtr  = 0x060; // NULL for local player
    constexpr size_t kPS_GhostActor     = 0x0cc; // AHat_GhostPartyPlayerBase*
    constexpr size_t kPS_Flags          = 0x104; // bit 1 (0x2) = destroyed

    constexpr size_t kGhost_SkeletalMeshComp = 0x2f4; // USkeletalMeshComponent*

    constexpr size_t kBitReader_FlagsStart = 0x1c;
    constexpr size_t kBitReader_FlagsLen   = 0x0c;
    constexpr size_t kBitReader_TotalBits  = 0x98; // int32_t
    constexpr size_t kBitReader_Pos        = 0x9c; // int32_t
    constexpr size_t kBitWriter_BufferPtr  = 0x88; // void*
} // namespace UE3NetOffsets

// Pure codec functions (unit-tested in vr_math_test.exe)
bool EncodeVRPosePacket(const VRPosePacket& pkt, std::wstring& outBase64);
bool DecodeVRPosePacket(const wchar_t* base64Str, size_t lenChars, VRPosePacket& outPkt);
bool IsSeqNewer(uint8_t candidate, uint8_t current);

using NetLogCallback = void(*)(const char* msg);
void SetNetLogCallback(NetLogCallback cb);

class VRNet {
public:
    // Binds verified UE3 function pointers/globals (call after prologue verification).
    bool InitUE3Bindings(uintptr_t exeBase);
    bool IsReady() const { return m_ready; }

    // Called from HandleOnlinePartyCommand hook; returns true if packet belonged to "HatInTimeVR"
    // and was fully consumed (original handler should NOT be called).
    bool TryConsumeOnlinePartyCommand(void* mgr, void** bitReaderPtr, void* senderPlayerState, uint64_t nowMs);

    // Transmits local pose over Online Party packet 0x14 (unreliable UDP, ignored by vanilla clients).
    void BroadcastLocalPoseIfDue(
        const VRPoseTargetsComp& localPose,
        uint64_t nowMs,
        int rateHz,
        bool enabled);

    // Looks up & smoothly interpolates the latest remote VR pose for a ghost USkeletalMeshComponent*.
    bool LookupRemotePoseForMesh(
        void* skelMeshComp,
        uint64_t nowMs,
        VRPoseTargetsComp& outPose);

    void Reset();

private:
    bool m_ready = false;
    void** m_pOnlinePartyManager = nullptr;
    void(__fastcall* m_fnBitWriterCtor)(void* writer, int32_t maxBits) = nullptr;
    void(__fastcall* m_fnSerializeFString)(void* archive, void* fstr) = nullptr;
    void(__fastcall* m_fnAppFree)(void* ptr) = nullptr;

    uint8_t  m_txSeq = 0;
    uint64_t m_lastSendMs = 0;
    uint64_t m_lastPruneMs = 0;
    bool     m_loggedFirstRx = false;
    bool     m_loggedFirstTx = false;
};

VRNet& GetVRNet();

} // namespace HatVR
