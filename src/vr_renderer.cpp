#include "vr_renderer.h"
#include "config.h"
#include "d3d12_shaders.h"
#include "logger.h"
#include "openxr_manager.h"
#include "vr_input.h"
#include "vr_math.h"

#include <cstring>
#include <string>

namespace HatVR {

namespace {

VRRenderer g_renderer;

struct LaserCBData {
    FMatrix ViewProj;
    float StartAndWidth[4];
    float EndAndTipWidth[4];
    float EyePosAndFlags[4];
    float Color[4];
};
static_assert(sizeof(LaserCBData) <= 256, "LaserCBData must fit within 256-byte slot");

void Transition(
    ID3D12GraphicsCommandList* cl,
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after) {
    if (before == after) {
        return;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cl->ResourceBarrier(1, &b);
}

D3D12_STATIC_SAMPLER_DESC MakeLinearClampSampler() {
    D3D12_STATIC_SAMPLER_DESC s{};
    s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    s.ShaderRegister = 0;
    s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    return s;
}

} // namespace

VRRenderer& GetRenderer() {
    return g_renderer;
}

DXGI_FORMAT VRRenderer::MakeSrvFormat(DXGI_FORMAT fmt, bool& outIsSrgb) {
    outIsSrgb = false;
    switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        outIsSrgb = true;
        return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        outIsSrgb = true;
        return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return fmt;
    }
}

bool VRRenderer::Init() {
    if (m_initialized) {
        return true;
    }
    auto* dev = GetOpenXR().GetD3D12Device();
    if (!dev) {
        LOG_ERR("VRRenderer::Init called before OpenXR D3D12 device exists");
        return false;
    }

    for (uint32_t i = 0; i < kFrameRingSize; ++i) {
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_cmdAllocators[i])))) {
            LOG_ERR("Failed to create D3D12 command allocator %u", i);
            return false;
        }
    }

    if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_cmdAllocators[0].Get(), nullptr, IID_PPV_ARGS(&m_cmdList)))) {
        LOG_ERR("Failed to create D3D12 command list");
        return false;
    }
    m_cmdList->Close();

    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)))) {
        LOG_ERR("Failed to create D3D12 fence");
        return false;
    }
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent) {
        LOG_ERR("Failed to create fence event");
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.NumDescriptors = 8;
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_srvHeap)))) {
        LOG_ERR("Failed to create SRV descriptor heap");
        return false;
    }
    m_srvDescSize = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.NumDescriptors = 1;
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    if (FAILED(dev->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_cleanRtvHeap)))) {
        LOG_ERR("Failed to create clean right eye RTV heap");
        return false;
    }
    m_cleanRightEyeRtv = m_cleanRtvHeap->GetCPUDescriptorHandleForHeapStart();

    if (!CreateLaserConstantBuffer() || !CreatePipelines()) {
        Shutdown();
        return false;
    }

    m_initialized = true;
    LOG_INFO("VRRenderer initialized successfully (with 3D laser beam + HUD cursor pipelines)");
    return true;
}

bool VRRenderer::CreateLaserConstantBuffer() {
    auto* dev = GetOpenXR().GetD3D12Device();

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kLaserCbStride * kLaserCbSlots;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    if (FAILED(dev->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_laserCbUpload)))) {
        LOG_ERR("Failed to create laser upload constant buffer");
        return false;
    }

    D3D12_RANGE readRange{0, 0};
    if (FAILED(m_laserCbUpload->Map(0, &readRange, reinterpret_cast<void**>(&m_laserCbMapped)))) {
        LOG_ERR("Failed to map laser upload constant buffer");
        return false;
    }
    return true;
}

bool VRRenderer::CreatePipelines() {
    auto* dev = GetOpenXR().GetD3D12Device();

    CompiledBlitShaders shaders;
    std::string err;
    if (!CompileBlitShaders(shaders, err)) {
        LOG_ERR("Shader compilation failed: %s", err.c_str());
        return false;
    }

    const D3D12_STATIC_SAMPLER_DESC sampler = MakeLinearClampSampler();

    // --- Blit Root Signature: param0 = 4x 32-bit constants (b0), param1 = SRV table (t0) ---
    {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        range.BaseShaderRegister = 0;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.Num32BitValues = 4;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 2;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &sampler;

        Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob))) {
            LOG_ERR("D3D12SerializeRootSignature (blit) failed");
            return false;
        }
        if (FAILED(dev->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_blitRootSig)))) {
            LOG_ERR("CreateRootSignature (blit) failed");
            return false;
        }
    }

    // --- HUD Diff Root Signature: param0 = 10x 32-bit constants (b0), param1 = SRV table (t0, t1) ---
    {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 2;
        range.BaseShaderRegister = 0;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.Num32BitValues = 10;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 2;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &sampler;

        Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob))) {
            LOG_ERR("D3D12SerializeRootSignature (hud) failed");
            return false;
        }
        if (FAILED(dev->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_hudRootSig)))) {
            LOG_ERR("CreateRootSignature (hud) failed");
            return false;
        }
    }

    // --- Laser Root Signature: param0 = Root CBV (b0, VS) ---
    {
        D3D12_ROOT_PARAMETER param{};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        param.Descriptor.ShaderRegister = 0;
        param.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 1;
        rsd.pParameters = &param;

        Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob))) {
            LOG_ERR("D3D12SerializeRootSignature (laser) failed");
            return false;
        }
        if (FAILED(dev->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_laserRootSig)))) {
            LOG_ERR("CreateRootSignature (laser) failed");
            return false;
        }
    }

    auto makePso = [&](ID3D12RootSignature* rs, ID3DBlob* vs, ID3DBlob* ps, DXGI_FORMAT rtvFmt, bool alphaBlend,
                       Microsoft::WRL::ComPtr<ID3D12PipelineState>& outPso) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rs;
        pd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        pd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        auto& rt = pd.BlendState.RenderTarget[0];
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        if (alphaBlend) {
            rt.BlendEnable = TRUE;
            rt.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            rt.BlendOp = D3D12_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D12_BLEND_ONE;
            rt.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.StencilEnable = FALSE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = rtvFmt;
        pd.SampleDesc.Count = 1;
        return SUCCEEDED(dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&outPso)));
    };

    if (!makePso(m_blitRootSig.Get(),  shaders.FullscreenVS.Get(), shaders.EyeBlitPS.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, false, m_blitPsoRgba) ||
        !makePso(m_blitRootSig.Get(),  shaders.FullscreenVS.Get(), shaders.EyeBlitPS.Get(), DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, false, m_blitPsoBgra) ||
        !makePso(m_blitRootSig.Get(),  shaders.FullscreenVS.Get(), shaders.EyeBlitPS.Get(), DXGI_FORMAT_R8G8B8A8_UNORM,      false, m_blitPsoUnormRgba) ||
        !makePso(m_hudRootSig.Get(),   shaders.FullscreenVS.Get(), shaders.HudDiffPS.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, false, m_hudPsoRgba) ||
        !makePso(m_hudRootSig.Get(),   shaders.FullscreenVS.Get(), shaders.HudDiffPS.Get(), DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, false, m_hudPsoBgra) ||
        !makePso(m_laserRootSig.Get(), shaders.LaserVS.Get(),      shaders.LaserPS.Get(),   DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, true,  m_laserPsoRgba) ||
        !makePso(m_laserRootSig.Get(), shaders.LaserVS.Get(),      shaders.LaserPS.Get(),   DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, true,  m_laserPsoBgra) ||
        !makePso(m_laserRootSig.Get(), shaders.LaserVS.Get(),      shaders.LaserPS.Get(),   DXGI_FORMAT_R8G8B8A8_UNORM,      true,  m_laserPsoUnormRgba)) {
        LOG_ERR("Failed to create D3D12 blit/HUD/laser pipeline states");
        return false;
    }

    return true;
}

void VRRenderer::WaitForGpuIdle() {
    auto* queue = GetOpenXR().GetD3D12Queue();
    if (!queue || !m_fence || !m_fenceEvent) {
        return;
    }
    const UINT64 val = m_nextFenceValue++;
    if (SUCCEEDED(queue->Signal(m_fence.Get(), val))) {
        if (m_fence->GetCompletedValue() < val) {
            m_fence->SetEventOnCompletion(val, m_fenceEvent);
            WaitForSingleObject(m_fenceEvent, 5000);
        }
    }
}

void VRRenderer::OnBeforeD3D9Reset() {
    WaitForGpuIdle();
    m_interopSurf.Reset();
    m_interopTex.Reset();
    m_interopWidth = 0;
    m_interopHeight = 0;
    m_interopFormat = D3DFMT_UNKNOWN;
    m_cleanRightValid.store(false);
    m_eyeCaptured[0].store(false);
    m_eyeCaptured[1].store(false);
}

void VRRenderer::Shutdown() {
    WaitForGpuIdle();
    m_interopSurf.Reset();
    m_interopTex.Reset();
    m_cleanRightEye.Reset();
    m_cleanRtvHeap.Reset();
    m_srvHeap.Reset();
    if (m_laserCbUpload && m_laserCbMapped) {
        m_laserCbUpload->Unmap(0, nullptr);
        m_laserCbMapped = nullptr;
    }
    m_laserCbUpload.Reset();
    m_laserPsoUnormRgba.Reset();
    m_laserPsoBgra.Reset();
    m_laserPsoRgba.Reset();
    m_laserRootSig.Reset();
    m_hudPsoBgra.Reset();
    m_hudPsoRgba.Reset();
    m_hudRootSig.Reset();
    m_blitPsoUnormRgba.Reset();
    m_blitPsoBgra.Reset();
    m_blitPsoRgba.Reset();
    m_blitRootSig.Reset();
    m_cmdList.Reset();
    for (auto& a : m_cmdAllocators) {
        a.Reset();
    }
    m_fence.Reset();
    if (m_fenceEvent) {
        CloseHandle(m_fenceEvent);
        m_fenceEvent = nullptr;
    }
    m_initialized = false;
}

void VRRenderer::ResetFrameCaptureFlags() {
    m_eyeCaptured[0].store(false);
    m_eyeCaptured[1].store(false);
    m_cleanRightValid.store(false);
}

bool VRRenderer::EnsureInteropTexture(IDirect3DDevice9* dev, UINT width, UINT height, D3DFORMAT format) {
    if (m_interopTex && m_interopSurf && m_interopWidth == width && m_interopHeight == height && m_interopFormat == format) {
        return true;
    }
    WaitForGpuIdle();
    m_interopSurf.Reset();
    m_interopTex.Reset();

    HRESULT hr = dev->CreateTexture(
        width, height, 1,
        D3DUSAGE_RENDERTARGET,
        format,
        D3DPOOL_DEFAULT,
        &m_interopTex,
        nullptr);
    if (FAILED(hr) || !m_interopTex) {
        LOG_ERR("CreateTexture(interop %ux%u fmt=%d) failed: 0x%08lX", width, height, static_cast<int>(format), hr);
        return false;
    }
    hr = m_interopTex->GetSurfaceLevel(0, &m_interopSurf);
    if (FAILED(hr) || !m_interopSurf) {
        LOG_ERR("GetSurfaceLevel(interop) failed: 0x%08lX", hr);
        m_interopTex.Reset();
        return false;
    }
    m_interopWidth = width;
    m_interopHeight = height;
    m_interopFormat = format;
    LOG_INFO("Created D3D9 interop RT texture: %ux%u fmt=%d", width, height, static_cast<int>(format));
    return true;
}

bool VRRenderer::EnsureCleanRightEyeTexture(UINT width, UINT height) {
    if (m_cleanRightEye && m_cleanWidth == width && m_cleanHeight == height) {
        return true;
    }
    auto* dev = GetOpenXR().GetD3D12Device();
    WaitForGpuIdle();
    m_cleanRightEye.Reset();

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = width;
    rd.Height = height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    D3D12_CLEAR_VALUE cv{};
    cv.Format = rd.Format;

    HRESULT hr = dev->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        &cv, IID_PPV_ARGS(&m_cleanRightEye));
    if (FAILED(hr)) {
        LOG_ERR("Failed to create cleanRightEye texture: 0x%08lX", hr);
        return false;
    }
    dev->CreateRenderTargetView(m_cleanRightEye.Get(), nullptr, m_cleanRightEyeRtv);
    m_cleanWidth = width;
    m_cleanHeight = height;
    return true;
}

bool VRRenderer::ExecuteEyeBlit(
    int eyeIndex,
    ID3D12Resource* srcRes,
    DXGI_FORMAT srcSrvFormat,
    ID3D12Resource* dstRes,
    D3D12_CPU_DESCRIPTOR_HANDLE dstRtv,
    UINT dstWidth,
    UINT dstHeight,
    bool convertSrgbToLinear,
    bool alsoCopyCleanRightEye,
    UINT srcWidth,
    UINT srcHeight) {
    auto& oxr = GetOpenXR();
    auto* dev = oxr.GetD3D12Device();
    auto* queue = oxr.GetD3D12Queue();
    const auto& sc = oxr.GetEyeSwapchain(eyeIndex);

    auto* alloc = m_cmdAllocators[m_frameSlot].Get();
    m_frameSlot = (m_frameSlot + 1) % kFrameRingSize;
    WaitForGpuIdle();
    alloc->Reset();
    m_cmdList->Reset(alloc, nullptr);

    D3D12_CPU_DESCRIPTOR_HANDLE srvCpu = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpu = m_srvHeap->GetGPUDescriptorHandleForHeapStart();

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = srcSrvFormat;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(srcRes, &srvDesc, srvCpu);

    ID3D12DescriptorHeap* heaps[] = {m_srvHeap.Get()};
    m_cmdList->SetDescriptorHeaps(1, heaps);
    m_cmdList->SetGraphicsRootSignature(m_blitRootSig.Get());
    m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    Transition(m_cmdList.Get(), srcRes, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    // Pass A: Blit game image to OpenXR eye swapchain
    {
        ID3D12PipelineState* pso = (sc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
            ? m_blitPsoBgra.Get()
            : (sc.IsSrgb ? m_blitPsoRgba.Get() : m_blitPsoUnormRgba.Get());
        m_cmdList->SetPipelineState(pso);

        uint32_t constants[4] = {convertSrgbToLinear ? 1u : 0u, 0, 0, 0};
        m_cmdList->SetGraphicsRoot32BitConstants(0, 4, constants, 0);
        m_cmdList->SetGraphicsRootDescriptorTable(1, srvGpu);

        D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dstWidth), static_cast<float>(dstHeight), 0.0f, 1.0f};
        D3D12_RECT rect{0, 0, static_cast<LONG>(dstWidth), static_cast<LONG>(dstHeight)};
        m_cmdList->RSSetViewports(1, &vp);
        m_cmdList->RSSetScissorRects(1, &rect);
        m_cmdList->OMSetRenderTargets(1, &dstRtv, FALSE, nullptr);
        m_cmdList->DrawInstanced(3, 1, 0, 0);
    }

    // Pass A2: Draw 3D stereo laser beams on top of eye image
    const auto laser = GetVRInput().GetLaserRenderState();
    const auto& fs = oxr.GetFrameState();
    if (m_laserCbMapped && fs.ViewsValid && (laser.Beam[0].DrawBeam || laser.Beam[1].DrawBeam)) {
        const XrView& eyeView = fs.Views[eyeIndex];
        const FMatrix vpMat = BuildOpenXREyeViewProjMatrix(eyeView.pose, eyeView.fov, 0.02f, 50.0f);

        ID3D12PipelineState* laserPso = (sc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
            ? m_laserPsoBgra.Get()
            : (sc.IsSrgb ? m_laserPsoRgba.Get() : m_laserPsoUnormRgba.Get());
        m_cmdList->SetGraphicsRootSignature(m_laserRootSig.Get());
        m_cmdList->SetPipelineState(laserPso);

        const D3D12_GPU_VIRTUAL_ADDRESS cbBase = m_laserCbUpload->GetGPUVirtualAddress();
        for (int h = 0; h < 2; ++h) {
            if (!laser.Beam[h].DrawBeam) continue;
            const uint32_t slot = static_cast<uint32_t>(eyeIndex * 2 + h);
            LaserCBData cb{};
            cb.ViewProj = vpMat;
            cb.StartAndWidth[0] = laser.Beam[h].Start.x;
            cb.StartAndWidth[1] = laser.Beam[h].Start.y;
            cb.StartAndWidth[2] = laser.Beam[h].Start.z;
            cb.StartAndWidth[3] = 0.0045f;
            cb.EndAndTipWidth[0] = laser.Beam[h].End.x;
            cb.EndAndTipWidth[1] = laser.Beam[h].End.y;
            cb.EndAndTipWidth[2] = laser.Beam[h].End.z;
            cb.EndAndTipWidth[3] = laser.Beam[h].Pressed ? 0.008f : 0.006f;
            cb.EyePosAndFlags[0] = eyeView.pose.position.x;
            cb.EyePosAndFlags[1] = eyeView.pose.position.y;
            cb.EyePosAndFlags[2] = eyeView.pose.position.z;
            cb.EyePosAndFlags[3] = sc.IsSrgb ? 1.0f : 0.0f;
            if (laser.Beam[h].Pressed) {
                cb.Color[0] = 1.0f; cb.Color[1] = 0.85f; cb.Color[2] = 0.15f; cb.Color[3] = 0.95f;
            } else {
                cb.Color[0] = 0.25f; cb.Color[1] = 0.92f; cb.Color[2] = 1.0f; cb.Color[3] = 0.85f;
            }
            std::memcpy(m_laserCbMapped + slot * kLaserCbStride, &cb, sizeof(cb));
            m_cmdList->SetGraphicsRootConstantBufferView(0, cbBase + slot * kLaserCbStride);
            m_cmdList->DrawInstanced(6, 1, 0, 0);
        }
    }

    // Pass B (Right Eye only): Copy clean Right Eye for HUD diffing
    if (alsoCopyCleanRightEye && EnsureCleanRightEyeTexture(srcWidth, srcHeight)) {
        Transition(m_cmdList.Get(), m_cleanRightEye.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdList->SetGraphicsRootSignature(m_blitRootSig.Get());
        m_cmdList->SetDescriptorHeaps(1, heaps);
        m_cmdList->SetPipelineState(m_blitPsoUnormRgba.Get());

        uint32_t constants[4] = {0u, 0, 0, 0};
        m_cmdList->SetGraphicsRoot32BitConstants(0, 4, constants, 0);
        m_cmdList->SetGraphicsRootDescriptorTable(1, srvGpu);

        D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(srcWidth), static_cast<float>(srcHeight), 0.0f, 1.0f};
        D3D12_RECT rect{0, 0, static_cast<LONG>(srcWidth), static_cast<LONG>(srcHeight)};
        m_cmdList->RSSetViewports(1, &vp);
        m_cmdList->RSSetScissorRects(1, &rect);
        m_cmdList->OMSetRenderTargets(1, &m_cleanRightEyeRtv, FALSE, nullptr);
        m_cmdList->DrawInstanced(3, 1, 0, 0);

        Transition(m_cmdList.Get(), m_cleanRightEye.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cleanRightValid.store(true);
    }

    Transition(m_cmdList.Get(), srcRes, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);

    m_cmdList->Close();
    ID3D12CommandList* lists[] = {m_cmdList.Get()};
    queue->ExecuteCommandLists(1, lists);
    return true;
}

bool VRRenderer::ExecuteHudDiff(
    ID3D12Resource* srcWithHudRes,
    DXGI_FORMAT srcSrvFormat,
    ID3D12Resource* dstHudRes,
    D3D12_CPU_DESCRIPTOR_HANDLE dstHudRtv,
    UINT dstWidth,
    UINT dstHeight,
    float threshold,
    bool convertSrgbToLinear,
    float uvScaleX,
    float uvScaleY) {
    auto* dev = GetOpenXR().GetD3D12Device();
    auto* queue = GetOpenXR().GetD3D12Queue();
    const auto& sc = GetOpenXR().GetHudSwapchain();
    const auto laser = GetVRInput().GetLaserRenderState();

    auto* alloc = m_cmdAllocators[m_frameSlot].Get();
    m_frameSlot = (m_frameSlot + 1) % kFrameRingSize;
    WaitForGpuIdle();
    alloc->Reset();
    m_cmdList->Reset(alloc, nullptr);

    D3D12_CPU_DESCRIPTOR_HANDLE srvCpuBase = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_CPU_DESCRIPTOR_HANDLE srvCpu1{srvCpuBase.ptr + m_srvDescSize};
    D3D12_CPU_DESCRIPTOR_HANDLE srvCpu2{srvCpuBase.ptr + 2 * m_srvDescSize};
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpu1{m_srvHeap->GetGPUDescriptorHandleForHeapStart().ptr + m_srvDescSize};

    D3D12_SHADER_RESOURCE_VIEW_DESC srvWithHud{};
    srvWithHud.Format = srcSrvFormat;
    srvWithHud.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvWithHud.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvWithHud.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(srcWithHudRes, &srvWithHud, srvCpu1);

    D3D12_SHADER_RESOURCE_VIEW_DESC srvClean{};
    srvClean.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvClean.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvClean.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvClean.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(m_cleanRightEye.Get(), &srvClean, srvCpu2);

    Transition(m_cmdList.Get(), srcWithHudRes, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    ID3D12DescriptorHeap* heaps[] = {m_srvHeap.Get()};
    m_cmdList->SetDescriptorHeaps(1, heaps);
    m_cmdList->SetGraphicsRootSignature(m_hudRootSig.Get());
    m_cmdList->SetPipelineState((sc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ? m_hudPsoBgra.Get() : m_hudPsoRgba.Get());
    m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    struct HudCB {
        float threshold;
        uint32_t conv;
        float cursorU;
        float cursorV;
        uint32_t cursorActive;
        uint32_t cursorPressed;
        float aspect;
        float uvScaleX;
        float uvScaleY;
        float reserved0;
    } params{
        threshold,
        convertSrgbToLinear ? 1u : 0u,
        laser.CursorU,
        laser.CursorV,
        laser.CursorVisible ? 1u : 0u,
        laser.CursorPressed ? 1u : 0u,
        (dstHeight > 0) ? (static_cast<float>(dstWidth) / static_cast<float>(dstHeight)) : 1.0f,
        uvScaleX,
        uvScaleY,
        0.0f
    };
    m_cmdList->SetGraphicsRoot32BitConstants(0, 10, &params, 0);
    m_cmdList->SetGraphicsRootDescriptorTable(1, srvGpu1);

    D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dstWidth), static_cast<float>(dstHeight), 0.0f, 1.0f};
    D3D12_RECT rect{0, 0, static_cast<LONG>(dstWidth), static_cast<LONG>(dstHeight)};
    m_cmdList->RSSetViewports(1, &vp);
    m_cmdList->RSSetScissorRects(1, &rect);
    m_cmdList->OMSetRenderTargets(1, &dstHudRtv, FALSE, nullptr);
    m_cmdList->DrawInstanced(3, 1, 0, 0);

    Transition(m_cmdList.Get(), srcWithHudRes, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);

    m_cmdList->Close();
    ID3D12CommandList* lists[] = {m_cmdList.Get()};
    queue->ExecuteCommandLists(1, lists);
    return true;
}

void VRRenderer::SignalAndReturn(IDirect3DDevice9On12* dev9On12, IDirect3DResource9* res9, UINT64 fenceVal) {
    auto* queue = GetOpenXR().GetD3D12Queue();
    if (!queue || !m_fence || !dev9On12 || !res9) {
        return;
    }
    queue->Signal(m_fence.Get(), fenceVal);
    ID3D12Fence* fences[1] = {m_fence.Get()};
    UINT64 values[1] = {fenceVal};
    dev9On12->ReturnUnderlyingResource(res9, 1, values, fences);
}

bool VRRenderer::CaptureEye(int eyeIndex, IDirect3DDevice9* dev, IDirect3DDevice9On12* dev9On12) {
    if (!m_initialized || !dev || !dev9On12 || eyeIndex < 0 || eyeIndex > 1) {
        return false;
    }
    auto& oxr = GetOpenXR();
    if (!oxr.GetFrameState().InFrame || !oxr.GetFrameState().ShouldRender) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDirect3DSurface9> bb;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) {
        return false;
    }
    D3DSURFACE_DESC desc{};
    if (FAILED(bb->GetDesc(&desc)) || desc.Width == 0 || desc.Height == 0) {
        return false;
    }
    if (!EnsureInteropTexture(dev, desc.Width, desc.Height, desc.Format)) {
        return false;
    }
    if (FAILED(dev->StretchRect(bb.Get(), nullptr, m_interopSurf.Get(), nullptr, D3DTEXF_NONE))) {
        LOG_ERR("StretchRect failed for eye %d", eyeIndex);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12Resource> srcRes12;
    HRESULT hr = dev9On12->UnwrapUnderlyingResource(
        m_interopTex.Get(),
        oxr.GetD3D12Queue(),
        IID_PPV_ARGS(&srcRes12));
    if (FAILED(hr) || !srcRes12) {
        LOG_ERR("UnwrapUnderlyingResource failed for eye %d: 0x%08lX", eyeIndex, hr);
        return false;
    }

    bool srcIsSrgb = false;
    DXGI_FORMAT srvFmt = MakeSrvFormat(srcRes12->GetDesc().Format, srcIsSrgb);

    uint32_t imgIdx = 0;
    ID3D12Resource* dstTex = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE dstRtv{};
    if (!oxr.AcquireEyeImage(eyeIndex, imgIdx, &dstTex, dstRtv)) {
        SignalAndReturn(dev9On12, m_interopTex.Get(), m_nextFenceValue++);
        return false;
    }

    const auto& sc = oxr.GetEyeSwapchain(eyeIndex);
    const bool convertSrgb = sc.IsSrgb && !srcIsSrgb;
    const bool ok = ExecuteEyeBlit(
        eyeIndex, srcRes12.Get(), srvFmt, dstTex, dstRtv,
        sc.Width, sc.Height, convertSrgb,
        (eyeIndex == 1),
        desc.Width, desc.Height);

    oxr.ReleaseEyeImage(eyeIndex);
    SignalAndReturn(dev9On12, m_interopTex.Get(), m_nextFenceValue++);

    if (ok) {
        m_eyeCaptured[eyeIndex].store(true);
    }
    return ok;
}

void VRRenderer::CaptureHudAndSubmitFrame(IDirect3DDevice9* dev, IDirect3DDevice9On12* dev9On12) {
    auto& oxr = GetOpenXR();
    if (!oxr.GetFrameState().InFrame) {
        return;
    }

    const bool bothEyes = m_eyeCaptured[0].load() && m_eyeCaptured[1].load();
    bool hudCaptured = false;

    if (m_initialized && bothEyes && m_cleanRightValid.load() && GetConfig().HudEnabled && dev && dev9On12) {
        Microsoft::WRL::ComPtr<IDirect3DSurface9> bb;
        if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            D3DSURFACE_DESC desc{};
            if (SUCCEEDED(bb->GetDesc(&desc)) &&
                desc.Width == m_cleanWidth && desc.Height == m_cleanHeight) {
                uint32_t hudW = 0, hudH = 0;
                ComputeHudCanvasSize(desc.Width, desc.Height, GetConfig().HudAspect, hudW, hudH);
                const bool hudSizeOk =
                    (oxr.GetHudSwapchain().Width == hudW && oxr.GetHudSwapchain().Height == hudH) ||
                    (WaitForGpuIdle(), oxr.EnsureHudSwapchainSize(hudW, hudH));
                if (hudSizeOk &&
                    EnsureInteropTexture(dev, desc.Width, desc.Height, desc.Format) &&
                    SUCCEEDED(dev->StretchRect(bb.Get(), nullptr, m_interopSurf.Get(), nullptr, D3DTEXF_NONE))) {

                    Microsoft::WRL::ComPtr<ID3D12Resource> srcRes12;
                    if (SUCCEEDED(dev9On12->UnwrapUnderlyingResource(
                            m_interopTex.Get(), oxr.GetD3D12Queue(), IID_PPV_ARGS(&srcRes12))) && srcRes12) {
                        bool srcIsSrgb = false;
                        DXGI_FORMAT srvFmt = MakeSrvFormat(srcRes12->GetDesc().Format, srcIsSrgb);

                        uint32_t hudIdx = 0;
                        ID3D12Resource* hudTex = nullptr;
                        D3D12_CPU_DESCRIPTOR_HANDLE hudRtv{};
                        if (oxr.AcquireHudImage(hudIdx, &hudTex, hudRtv)) {
                            const auto& hsc = oxr.GetHudSwapchain();
                            const bool convertSrgb = hsc.IsSrgb && !srcIsSrgb;
                            const float uvScaleX = static_cast<float>(hudW) / static_cast<float>(desc.Width);
                            const float uvScaleY = static_cast<float>(hudH) / static_cast<float>(desc.Height);
                            hudCaptured = ExecuteHudDiff(
                                srcRes12.Get(), srvFmt, hudTex, hudRtv,
                                hsc.Width, hsc.Height,
                                GetConfig().HudDiffThreshold,
                                convertSrgb,
                                uvScaleX,
                                uvScaleY);
                            oxr.ReleaseHudImage();
                        }
                        SignalAndReturn(dev9On12, m_interopTex.Get(), m_nextFenceValue++);
                    }
                }
            }
        }
    }

    oxr.EndFrame(bothEyes, hudCaptured);
    ResetFrameCaptureFlags();
}

} // namespace HatVR
