#pragma once

#include <d3d9.h>
#include <d3d9on12.h>

namespace HatVR {

// Installs MinHook detours on verified UE3 engine functions (build 12097, 64-bit).
// Verifies exact prologue bytes at each RVA before hooking.
bool InstallUE3Hooks();
// Installs only skeletal IK + Online Party receiver hooks for flatscreen spectators (no HMD).
bool InstallSpectatorHooks();
void RemoveUE3Hooks();

// Called by d3d9_proxy once IDirect3DDevice9 + IDirect3DDevice9On12 are created or reset.
void SetActiveD3D9Device(IDirect3DDevice9* dev, IDirect3DDevice9On12* dev9On12);
void ClearActiveD3D9Device();

} // namespace HatVR
