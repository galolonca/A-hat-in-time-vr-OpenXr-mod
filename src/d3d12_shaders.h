#pragma once

#include <d3dcommon.h>
#include <wrl/client.h>
#include <string>

namespace HatVR {

struct CompiledBlitShaders {
    Microsoft::WRL::ComPtr<ID3DBlob> FullscreenVS;
    Microsoft::WRL::ComPtr<ID3DBlob> EyeBlitPS;
    Microsoft::WRL::ComPtr<ID3DBlob> HudDiffPS;
    Microsoft::WRL::ComPtr<ID3DBlob> LaserVS;
    Microsoft::WRL::ComPtr<ID3DBlob> LaserPS;
};

// Compiles all embedded HLSL shaders (FullscreenVS, EyeBlitPS, HudDiffPS, LaserVS, LaserPS).
bool CompileBlitShaders(CompiledBlitShaders& outShaders, std::string& outError);

} // namespace HatVR
