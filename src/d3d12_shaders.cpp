#include "d3d12_shaders.h"

#include <d3dcompiler.h>
#include <cstring>

namespace HatVR {

namespace {

const char* kFullscreenVS = R"HLSL(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f, 1.0f);
    return o;
}
)HLSL";

const char* kEyeBlitPS = R"HLSL(
cbuffer BlitParams : register(b0) {
    uint  ConvertSrgbToLinear;
    float Reserved0;
    float Reserved1;
    float Reserved2;
};

Texture2D<float4> SrcTex : register(t0);
SamplerState LinearClamp : register(s0);

float3 SrgbToLinear(float3 c) {
    float3 lo = c / 12.92f;
    float3 hi = pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f);
    return (c <= 0.04045f) ? lo : hi;
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 rgb = SrcTex.Sample(LinearClamp, uv).rgb;
    if (ConvertSrgbToLinear != 0) {
        rgb = SrgbToLinear(saturate(rgb));
    }
    return float4(rgb, 1.0f);
}
)HLSL";

const char* kHudDiffPS = R"HLSL(
cbuffer HudParams : register(b0) {
    float Threshold;
    uint  ConvertSrgbToLinear;
    float CursorU;
    float CursorV;
    uint  CursorActive;
    uint  CursorPressed;
    float Aspect;
    float UvScaleX;
    float UvScaleY;
    float Reserved0;
};

Texture2D<float4> BackbufWithHud : register(t0);
Texture2D<float4> CleanRightEye  : register(t1);
SamplerState LinearClamp       : register(s0);

float3 SrgbToLinear(float3 c) {
    float3 lo = c / 12.92f;
    float3 hi = pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f);
    return (c <= 0.04045f) ? lo : hi;
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 srcUv = float2(uv.x * UvScaleX, uv.y * UvScaleY);
    float3 a = BackbufWithHud.Sample(LinearClamp, srcUv).rgb;
    float3 b = CleanRightEye.Sample(LinearClamp, srcUv).rgb;
    float3 d = abs(a - b);
    float diff = max(d.r, max(d.g, d.b));

    float4 res = float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (diff >= Threshold) {
        float alpha = saturate((diff - Threshold) / max(Threshold * 2.0f, 0.001f) + 0.5f);
        if (diff >= Threshold * 2.0f) {
            alpha = 1.0f;
        }
        float3 outRgb = (ConvertSrgbToLinear != 0) ? SrgbToLinear(saturate(a)) : a;
        res = float4(outRgb, alpha);
    }

    if (CursorActive != 0) {
        float2 delta = float2((uv.x - CursorU) * Aspect, uv.y - CursorV);
        float dist = length(delta);
        if (dist < 0.0155f) {
            float3 coreCol = (CursorPressed != 0) ? float3(1.0f, 0.85f, 0.15f) : float3(0.25f, 0.95f, 1.0f);
            float3 cursorCol = float3(0.02f, 0.02f, 0.02f);
            float cursorA = 0.0f;

            if (dist < 0.006f) {
                cursorCol = float3(1.0f, 1.0f, 1.0f);
                cursorA = 1.0f;
            } else if (dist < 0.012f) {
                float t = smoothstep(0.006f, 0.0075f, dist);
                cursorCol = lerp(float3(1.0f, 1.0f, 1.0f), coreCol, t);
                cursorA = 1.0f;
            } else {
                cursorCol = float3(0.0f, 0.0f, 0.0f);
                cursorA = 1.0f - smoothstep(0.0135f, 0.0155f, dist);
            }

            if (ConvertSrgbToLinear != 0) {
                cursorCol = SrgbToLinear(cursorCol);
            }
            float outA = cursorA + res.a * (1.0f - cursorA);
            float3 outRgb = (cursorCol * cursorA + res.rgb * res.a * (1.0f - cursorA)) / max(outA, 1e-4f);
            res = float4(outRgb, outA);
        }
    }

    return res;
}
)HLSL";

const char* kLaserVS = R"HLSL(
cbuffer LaserCB : register(b0) {
    row_major float4x4 ViewProj;
    float4 StartAndWidth;
    float4 EndAndTipWidth;
    float4 EyePosAndFlags;
    float4 Color;
};

struct VSOut {
    float4 pos    : SV_Position;
    float  across : TEXCOORD0;
    float  along  : TEXCOORD1;
    float4 color  : COLOR0;
    float  conv   : TEXCOORD2;
};

VSOut main(uint vid : SV_VertexID) {
    static const float kAlong[6]  = { 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f };
    static const float kAcross[6] = { -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f };

    float t = kAlong[vid];
    float s = kAcross[vid];

    float3 startPos = StartAndWidth.xyz;
    float3 endPos   = EndAndTipWidth.xyz;
    float3 dir      = endPos - startPos;
    float3 mid      = 0.5f * (startPos + endPos);
    float3 toEye    = EyePosAndFlags.xyz - mid;
    float3 rawSide  = cross(dir, toEye);
    float  sideLen  = length(rawSide);
    float3 side     = (sideLen > 1e-5f) ? (rawSide / sideLen) : float3(1.0f, 0.0f, 0.0f);

    float halfW = lerp(StartAndWidth.w, EndAndTipWidth.w, t);
    float3 worldPos = lerp(startPos, endPos, t) + side * (halfW * s);

    VSOut o;
    o.pos    = mul(float4(worldPos, 1.0f), ViewProj);
    o.across = s;
    o.along  = t;
    o.color  = Color;
    o.conv   = EyePosAndFlags.w;
    return o;
}
)HLSL";

const char* kLaserPS = R"HLSL(
struct PSIn {
    float4 pos    : SV_Position;
    float  across : TEXCOORD0;
    float  along  : TEXCOORD1;
    float4 color  : COLOR0;
    float  conv   : TEXCOORD2;
};

float3 SrgbToLinear(float3 c) {
    float3 lo = c / 12.92f;
    float3 hi = pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f);
    return (c <= 0.04045f) ? lo : hi;
}

float4 main(PSIn i) : SV_Target {
    float d = abs(i.across);
    float core = 1.0f - smoothstep(0.0f, 0.35f, d);
    float glow = 1.0f - smoothstep(0.0f, 1.0f, d);
    float tipFade = smoothstep(0.0f, 0.04f, i.along);
    float alpha = saturate((core * 0.9f + glow * 0.45f) * i.color.a * tipFade);
    float3 rgb = lerp(i.color.rgb, float3(1.0f, 1.0f, 1.0f), core * 0.65f);
    if (i.conv > 0.5f) {
        rgb = SrgbToLinear(saturate(rgb));
    }
    return float4(rgb, alpha);
}
)HLSL";

bool CompileOne(
    const char* src,
    const char* entry,
    const char* profile,
    const char* debugName,
    Microsoft::WRL::ComPtr<ID3DBlob>& outBlob,
    std::string& outError) {
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS;
    Microsoft::WRL::ComPtr<ID3DBlob> errBlob;
    HRESULT hr = D3DCompile(
        src,
        std::strlen(src),
        debugName,
        nullptr,
        nullptr,
        entry,
        profile,
        flags,
        0,
        &outBlob,
        &errBlob);
    if (FAILED(hr)) {
        outError = debugName;
        outError += ": ";
        if (errBlob && errBlob->GetBufferPointer()) {
            outError.append(
                static_cast<const char*>(errBlob->GetBufferPointer()),
                errBlob->GetBufferSize());
        } else {
            outError += "D3DCompile failed";
        }
        return false;
    }
    return true;
}

} // namespace

bool CompileBlitShaders(CompiledBlitShaders& outShaders, std::string& outError) {
    if (!CompileOne(kFullscreenVS, "main", "vs_5_0", "FullscreenVS", outShaders.FullscreenVS, outError)) {
        return false;
    }
    if (!CompileOne(kEyeBlitPS, "main", "ps_5_0", "EyeBlitPS", outShaders.EyeBlitPS, outError)) {
        return false;
    }
    if (!CompileOne(kHudDiffPS, "main", "ps_5_0", "HudDiffPS", outShaders.HudDiffPS, outError)) {
        return false;
    }
    if (!CompileOne(kLaserVS, "main", "vs_5_0", "LaserVS", outShaders.LaserVS, outError)) {
        return false;
    }
    if (!CompileOne(kLaserPS, "main", "ps_5_0", "LaserPS", outShaders.LaserPS, outError)) {
        return false;
    }
    return true;
}

} // namespace HatVR
