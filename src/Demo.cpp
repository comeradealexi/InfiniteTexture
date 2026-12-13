#include "Demo.h"

#include <d3dcompiler.h>
#include <windowsx.h> // GET_X_LPARAM, GET_Y_LPARAM

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "Helpers.h"
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace
{
fs::path FindShader(const char* name)
{
#ifdef SHADER_DIR
    fs::path dev = fs::path(SHADER_DIR) / name; // edit-and-F5 workflow against the source tree
    if (fs::exists(dev))
        return dev;
#endif
    return ExeDir() / "shaders" / name;
}

ComPtr<ID3DBlob> CompileShader(const fs::path& path, const char* entry, const char* target)
{
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef _DEBUG
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif
    ComPtr<ID3DBlob> blob, errors;
    HRESULT hr = D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target, flags, 0,
                                    &blob, &errors);
    if (errors && errors->GetBufferSize() > 1)
        fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
    if (FAILED(hr))
    {
        fprintf(stderr, "Shader compile failed: %ls (%s)\n", path.c_str(), entry);
        return nullptr;
    }
    return blob;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;
    if (msg == WM_NCCREATE) // remember the Demo passed to CreateWindowExW
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    if (Demo* demo = reinterpret_cast<Demo*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)))
        return demo->HandleMessage(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

bool Demo::Init(SourceImage source, std::string sourceName, uint32_t width, uint32_t height)
{
    m_source = std::move(source);
    m_sourceName = std::move(sourceName);

    WNDCLASSEXW wc = {sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"InfiniteTextureWnd";
    RegisterClassExW(&wc);

    RECT rc = {0, 0, LONG(width), LONG(height)};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    m_hwnd = CreateWindowExW(0, wc.lpszClassName, L"InfiniteTexture", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                             CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, wc.hInstance,
                             this);
    if (!m_hwnd)
        return false;
    GetClientRect(m_hwnd, &rc);
    m_width = std::max<uint32_t>(1, rc.right - rc.left);
    m_height = std::max<uint32_t>(1, rc.bottom - rc.top);

    CreateDevice();
    CreateSizeDependentResources();
    if (!CreatePipelines())
        return false;
    InitImGui();
    m_textureDir = FindTextureDir();
    m_library = LoadLibrary(m_textureDir);
    ApplyPreset(m_activePreset);
    EnsureBake();
    ApplyCamera(1);
    ShowWindow(m_hwnd, SW_SHOW);
    return true;
}

void Demo::CreateDevice()
{
    UINT factoryFlags = 0;
#ifdef _DEBUG
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
    {
        debug->EnableDebugLayer();
        factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    CHECK_HR(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)));

    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                           IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
         ++i)
    {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            continue;
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
        {
            m_gpuName = Narrow(desc.Description);
            printf("GPU: %s\n", m_gpuName.c_str());
            break;
        }
    }
    if (!m_device)
        Fatal("D3D12CreateDevice (no suitable adapter)", E_FAIL, __FILE__, __LINE__);

#ifdef _DEBUG
    ComPtr<ID3D12InfoQueue> infoQueue;
    if (SUCCEEDED(m_device.As(&infoQueue)))
    {
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
    }
#endif

    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    CHECK_HR(m_device->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_queue)));
    CHECK_HR(m_queue->GetTimestampFrequency(&m_timestampFreq));

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = m_width;
    sd.Height = m_height;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kFrameCount;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> sc1;
    CHECK_HR(m_factory->CreateSwapChainForHwnd(m_queue.Get(), m_hwnd, &sd, nullptr, nullptr, &sc1));
    CHECK_HR(sc1.As(&m_swapChain));
    m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER);

    for (UINT i = 0; i < kFrameCount; ++i)
        CHECK_HR(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocators[i])));
    CHECK_HR(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0].Get(), nullptr,
                                         IID_PPV_ARGS(&m_cmdList)));
    CHECK_HR(m_cmdList->Close());
    CHECK_HR(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)));
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = RtvCount;
    CHECK_HR(m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_rtvHeap)));
    m_rtvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    hd.NumDescriptors = 1;
    CHECK_HR(m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_dsvHeap)));
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = SrvCount;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    CHECK_HR(m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_srvHeap)));
    m_srvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    auto upload = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RANGE noRead = {0, 0};
    auto cbDesc = BufferDesc(kCbStride * kFrameCount);
    CHECK_HR(m_device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &cbDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&m_constants)));
    CHECK_HR(m_constants->Map(0, &noRead, reinterpret_cast<void**>(&m_constantsPtr)));
    auto featDesc = BufferDesc(AlignUp(sizeof(FeatureConstants), 256));
    CHECK_HR(m_device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &featDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&m_features)));
    CHECK_HR(m_features->Map(0, &noRead, reinterpret_cast<void**>(&m_featuresPtr)));

    D3D12_QUERY_HEAP_DESC qhd = {};
    qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qhd.Count = kFrameCount * kQueries;
    CHECK_HR(m_device->CreateQueryHeap(&qhd, IID_PPV_ARGS(&m_queryHeap)));
    auto readback = HeapProps(D3D12_HEAP_TYPE_READBACK);
    auto qDesc = BufferDesc(sizeof(UINT64) * kFrameCount * kQueries);
    CHECK_HR(m_device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &qDesc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&m_queryReadback)));
}

void Demo::CreateSizeDependentResources()
{
    auto rtvAt = [&](UINT slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(slot) * m_rtvStride;
        return h;
    };
    auto srvAt = [&](UINT slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(slot) * m_srvStride;
        return h;
    };

    D3D12_RENDER_TARGET_VIEW_DESC rvd = {};
    rvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        CHECK_HR(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])));
        rvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; // scene passes output linear
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), &rvd, rtvAt(RtvBackSrgb + i));
        rvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; // ImGui works in gamma space
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), &rvd, rtvAt(RtvBackUnorm + i));
    }

    auto def = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    D3D12_CLEAR_VALUE clear = {};
    clear.Format = DXGI_FORMAT_D32_FLOAT;
    clear.DepthStencil.Depth = 0.0f;
    auto dd = Tex2DDesc(m_width, m_height, DXGI_FORMAT_R32_TYPELESS, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    CHECK_HR(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                               &clear, IID_PPV_ARGS(&m_depth)));
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv = {};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_device->CreateDepthStencilView(m_depth.Get(), &dsv, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());

    D3D12_CLEAR_VALUE sceneClear = {};
    sceneClear.Format = kSceneFormat;
    memcpy(sceneClear.Color, kFogColor, sizeof(float) * 3);
    sceneClear.Color[3] = 1.0f;
    auto sd = Tex2DDesc(m_width, m_height, kSceneFormat, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    CHECK_HR(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &sd, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                               &sceneClear, IID_PPV_ARGS(&m_scene)));
    m_device->CreateRenderTargetView(m_scene.Get(), nullptr, rtvAt(RtvScene));
    for (int i = 0; i < 2; ++i)
    {
        CHECK_HR(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &sd,
                                                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &sceneClear,
                                                   IID_PPV_ARGS(&m_history[i])));
        m_device->CreateRenderTargetView(m_history[i].Get(), nullptr, rtvAt(RtvHistory + i));
    }

    // Resolve tables: [scene, depth, history i].
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    for (int i = 0; i < 2; ++i)
    {
        UINT base = i == 0 ? SrvResolveTable0 : SrvResolveTable1;
        srv.Format = kSceneFormat;
        m_device->CreateShaderResourceView(m_scene.Get(), &srv, srvAt(base));
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        m_device->CreateShaderResourceView(m_depth.Get(), &srv, srvAt(base + 1));
        srv.Format = kSceneFormat;
        m_device->CreateShaderResourceView(m_history[i].Get(), &srv, srvAt(base + 2));
    }
    m_historyValid = false;

    // Views for the "textures in use" overlay, which ImGui draws as opaque images.
    srv.Shader4ComponentMapping = kRgbOpaque;
    srv.Format = kSceneFormat;
    m_device->CreateShaderResourceView(m_scene.Get(), &srv, srvAt(SrvDebugScene));
    for (int i = 0; i < 2; ++i)
        m_device->CreateShaderResourceView(m_history[i].Get(), &srv, srvAt(SrvDebugHistory0 + i));
    srv.Shader4ComponentMapping = kRedAsGrey;
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    m_device->CreateShaderResourceView(m_depth.Get(), &srv, srvAt(SrvDebugDepth));

    D3D12_RESOURCE_DESC bbDesc = m_backBuffers[0]->GetDesc();
    UINT64 total = 0;
    m_device->GetCopyableFootprints(&bbDesc, 0, 1, 0, &m_captureFootprint, nullptr, nullptr, &total);
    auto readback = HeapProps(D3D12_HEAP_TYPE_READBACK);
    auto rbDesc = BufferDesc(total);
    CHECK_HR(m_device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &rbDesc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&m_captureReadback)));
}

void Demo::ReleaseSizeDependentResources()
{
    for (auto& bb : m_backBuffers)
        bb.Reset();
    m_depth.Reset();
    m_scene.Reset();
    m_history[0].Reset();
    m_history[1].Reset();
    m_captureReadback.Reset();
}

bool Demo::CreatePipelines()
{
    if (!m_groundRootSig)
    {
        D3D12_DESCRIPTOR_RANGE range = {};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;

        D3D12_ROOT_PARAMETER params[4] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor.ShaderRegister = 1;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1;
        params[2].DescriptorTable.pDescriptorRanges = &range;
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[3].Descriptor.ShaderRegister = 1;
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = D3D12_FILTER_ANISOTROPIC;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        sampler.MaxAnisotropy = 16;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.NumParameters = 4;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &sampler;
        ComPtr<ID3DBlob> blob, err;
        CHECK_HR(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
        CHECK_HR(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&m_groundRootSig)));

        D3D12_DESCRIPTOR_RANGE range3 = {};
        range3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range3.NumDescriptors = 3;
        D3D12_ROOT_PARAMETER rparams[2] = {};
        rparams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rparams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rparams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rparams[1].DescriptorTable.NumDescriptorRanges = 1;
        rparams[1].DescriptorTable.pDescriptorRanges = &range3;
        rparams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC linear = {};
        linear.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        linear.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        linear.MaxLOD = D3D12_FLOAT32_MAX;
        linear.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rsd.NumParameters = 2;
        rsd.pParameters = rparams;
        rsd.pStaticSamplers = &linear;
        CHECK_HR(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
        CHECK_HR(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&m_resolveRootSig)));
    }

    fs::path ground = FindShader("Ground.hlsl"), resolve = FindShader("Resolve.hlsl");
    ComPtr<ID3DBlob> gvs = CompileShader(ground, "VSMain", "vs_5_1");
    ComPtr<ID3DBlob> gps = CompileShader(ground, "PSMain", "ps_5_1");
    ComPtr<ID3DBlob> wps = CompileShader(ground, "PSWire", "ps_5_1");
    ComPtr<ID3DBlob> rvs = CompileShader(resolve, "VSMain", "vs_5_1");
    ComPtr<ID3DBlob> rps = CompileShader(resolve, "PSMain", "ps_5_1");
    if (!gvs || !gps || !wps || !rvs || !rps)
        return false;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = m_groundRootSig.Get();
    d.VS = {gvs->GetBufferPointer(), gvs->GetBufferSize()};
    d.PS = {gps->GetBufferPointer(), gps->GetBufferSize()};
    for (auto& rt : d.BlendState.RenderTarget)
    {
        rt.SrcBlend = rt.SrcBlendAlpha = D3D12_BLEND_ONE;
        rt.DestBlend = rt.DestBlendAlpha = D3D12_BLEND_ZERO;
        rt.BlendOp = rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt.LogicOp = D3D12_LOGIC_OP_NOOP;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.DepthStencilState.DepthEnable = TRUE;
    d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER; // reversed Z
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = kSceneFormat;
    d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    d.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> groundPso;
    if (FAILED(m_device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&groundPso))))
        return false;

    // Wireframe view: the same geometry as lines, drawn over the ground.
    d.PS = {wps->GetBufferPointer(), wps->GetBufferSize()};
    d.RasterizerState.FillMode = D3D12_FILL_MODE_WIREFRAME;
    d.DepthStencilState.DepthEnable = FALSE;
    d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    ComPtr<ID3D12PipelineState> wirePso;
    if (FAILED(m_device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&wirePso))))
        return false;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;

    d.pRootSignature = m_resolveRootSig.Get();
    d.VS = {rvs->GetBufferPointer(), rvs->GetBufferSize()};
    d.PS = {rps->GetBufferPointer(), rps->GetBufferSize()};
    d.DepthStencilState.DepthEnable = FALSE;
    d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    d.DSVFormat = DXGI_FORMAT_UNKNOWN;
    d.NumRenderTargets = 2;
    d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    d.RTVFormats[1] = kSceneFormat;
    ComPtr<ID3D12PipelineState> resolvePso;
    if (FAILED(m_device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&resolvePso))))
        return false;

    m_groundPso = groundPso;
    m_wirePso = wirePso;
    m_resolvePso = resolvePso;
    printf("Shaders compiled: %ls, %ls\n", ground.c_str(), resolve.c_str());
    return true;
}

void Demo::InitImGui()
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    const float scale = float(GetDpiForWindow(m_hwnd)) / 96.0f;
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImFontConfig cfg;
    cfg.SizePixels = std::round(13.0f * scale);
    io.Fonts->AddFontDefault(&cfg);

    ImGui_ImplWin32_Init(m_hwnd);
    ImGui_ImplDX12_InitInfo info;
    info.Device = m_device.Get();
    info.CommandQueue = m_queue.Get();
    info.NumFramesInFlight = kFrameCount;
    info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.UserData = this;
    info.SrvDescriptorHeap = m_srvHeap.Get();
    info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* ii, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                                   D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
        Demo* self = static_cast<Demo*>(ii->UserData);
        UINT slot = self->m_nextImGuiSrv++;
        *cpu = self->m_srvHeap->GetCPUDescriptorHandleForHeapStart();
        cpu->ptr += SIZE_T(slot) * self->m_srvStride;
        *gpu = self->m_srvHeap->GetGPUDescriptorHandleForHeapStart();
        gpu->ptr += UINT64(slot) * self->m_srvStride;
    };
    info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_GPU_DESCRIPTOR_HANDLE) {};
    ImGui_ImplDX12_Init(&info);
}

void Demo::EnsureBake()
{
    const int layout = int(m_settings.layout);
    if (m_settings.layout == TextureLayout::WangAtlas && m_bakedWangMatch != m_settings.wangMatchPattern)
        m_bakeValid[layout] = false;
    if (!m_bakeValid[layout])
    {
        auto t0 = std::chrono::steady_clock::now();
        BakeOptions opt;
        opt.layout = m_settings.layout;
        opt.wangMatchPattern = m_settings.wangMatchPattern;
        m_bakes[layout] = BakeTexture(m_source, opt);
        m_bakeValid[layout] = true;
        if (m_settings.layout == TextureLayout::WangAtlas)
            m_bakedWangMatch = m_settings.wangMatchPattern;
        m_lastBakeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const BakedTexture& b = m_bakes[layout];
        printf("Baked %s layout: %ux%u, %u mips, %zu KB LUT, %zu landmarks, %zu sprites in %.0f ms\n",
               kLayoutNames[layout], b.width, b.height, b.mipCount, b.lut.size() * sizeof(float) / 1024,
               b.landmarks.size(), b.sprites.size(), m_lastBakeMs);
        m_uploadedLayout = -1;
    }
    if (m_uploadedLayout != layout)
    {
        UploadBaked(m_bakes[layout]);
        m_uploadedLayout = layout;
        m_historyValid = false;
    }
}

void Demo::UploadBaked(const BakedTexture& baked)
{
    WaitIdle();
    m_texture.Reset();
    m_lutBuffer.Reset();

    auto td = Tex2DDesc(baked.width, baked.height, DXGI_FORMAT_R8G8B8A8_UNORM, UINT16(baked.mipCount),
                        D3D12_RESOURCE_FLAG_NONE);
    auto def = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    CHECK_HR(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&m_texture)));

    const UINT mips = baked.mipCount;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fp(mips);
    std::vector<UINT> rows(mips);
    std::vector<UINT64> rowBytes(mips);
    UINT64 texBytes = 0;
    m_device->GetCopyableFootprints(&td, 0, mips, 0, fp.data(), rows.data(), rowBytes.data(), &texBytes);

    const UINT64 lutOffset = AlignUp(texBytes, 256);
    const UINT64 lutBytes = baked.lut.size() * sizeof(float);
    auto bufDesc = BufferDesc(lutBytes);
    CHECK_HR(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_COMMON,
                                               nullptr, IID_PPV_ARGS(&m_lutBuffer)));

    ComPtr<ID3D12Resource> upload;
    auto up = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    auto upDesc = BufferDesc(lutOffset + lutBytes);
    CHECK_HR(m_device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &upDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                               nullptr, IID_PPV_ARGS(&upload)));
    uint8_t* mapped = nullptr;
    CHECK_HR(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
    for (UINT m = 0; m < mips; ++m)
        for (UINT y = 0; y < rows[m]; ++y)
            memcpy(mapped + fp[m].Offset + UINT64(y) * fp[m].Footprint.RowPitch,
                   baked.mips[m].data() + size_t(y) * baked.mipWidths[m] * 4, size_t(rowBytes[m]));
    memcpy(mapped + lutOffset, baked.lut.data(), size_t(lutBytes));
    upload->Unmap(0, nullptr);

    CHECK_HR(m_allocators[0]->Reset());
    CHECK_HR(m_cmdList->Reset(m_allocators[0].Get(), nullptr));
    for (UINT m = 0; m < mips; ++m)
    {
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = m_texture.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = m;
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = upload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = fp[m];
        m_cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    m_cmdList->CopyBufferRegion(m_lutBuffer.Get(), 0, upload.Get(), lutOffset, lutBytes);
    D3D12_RESOURCE_BARRIER barriers[2] = {
        Transition(m_texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
        Transition(m_lutBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
    };
    m_cmdList->ResourceBarrier(2, barriers);
    CHECK_HR(m_cmdList->Close());
    ID3D12CommandList* lists[] = {m_cmdList.Get()};
    m_queue->ExecuteCommandLists(1, lists);
    WaitIdle();

    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM; // NOT sRGB: the texels are Gaussian values, not colours
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = mips;
    D3D12_CPU_DESCRIPTOR_HANDLE h = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(SrvGroundTexture) * m_srvStride;
    m_device->CreateShaderResourceView(m_texture.Get(), &srv, h);
    // The same texture for the "textures in use" overlay: its rgb and its alpha as two opaque images.
    srv.Shader4ComponentMapping = kRgbOpaque;
    h.ptr += SIZE_T(SrvDebugBakedRgb - SrvGroundTexture) * m_srvStride;
    m_device->CreateShaderResourceView(m_texture.Get(), &srv, h);
    srv.Shader4ComponentMapping = kAlphaAsGrey;
    h.ptr += SIZE_T(SrvDebugBakedAlpha - SrvDebugBakedRgb) * m_srvStride;
    m_device->CreateShaderResourceView(m_texture.Get(), &srv, h);

    FeatureConstants fc = {};
    fc.landmarkCount = uint32_t(std::min<size_t>(baked.landmarks.size(), MAX_LANDMARKS));
    fc.spriteCount = uint32_t(std::min<size_t>(baked.sprites.size(), MAX_SPRITES));
    for (uint32_t i = 0; i < fc.landmarkCount; ++i)
    {
        const TextureFeature& l = baked.landmarks[i];
        fc.landmarks[i] = {l.u, l.v, l.radius, l.score};
    }
    for (uint32_t i = 0; i < fc.spriteCount; ++i)
    {
        const TextureFeature& sp = baked.sprites[i];
        fc.sprites[i] = {sp.u, sp.v, sp.radius, sp.score};
    }
    for (UINT m = 0; m < mips && m < MAX_MIPS; ++m)
        fc.mipStd[m] = {baked.mipStd[m * 4 + 0], baked.mipStd[m * 4 + 1], baked.mipStd[m * 4 + 2],
                        baked.mipStd[m * 4 + 3]};
    for (uint32_t i = 0; i < 4; ++i)
        fc.wangTile[i] = {baked.wangTileForCorners[i * 4 + 0], baked.wangTileForCorners[i * 4 + 1],
                          baked.wangTileForCorners[i * 4 + 2], baked.wangTileForCorners[i * 4 + 3]};
    fc.wangTiles = {1.0f / baked.wangTileUv[0], 1.0f / baked.wangTileUv[1]};
    memcpy(m_featuresPtr, &fc, sizeof(fc));
}

void Demo::WaitForValue(UINT64 value)
{
    if (m_fence->GetCompletedValue() < value)
    {
        CHECK_HR(m_fence->SetEventOnCompletion(value, m_fenceEvent));
        WaitForSingleObject(m_fenceEvent, INFINITE);
    }
}

void Demo::WaitIdle()
{
    const UINT64 v = ++m_fenceCounter;
    CHECK_HR(m_queue->Signal(m_fence.Get(), v));
    WaitForValue(v);
}

void Demo::Resize(uint32_t w, uint32_t h)
{
    if (!m_swapChain || w == 0 || h == 0 || (w == m_width && h == m_height))
        return;
    WaitIdle();
    ReleaseSizeDependentResources();
    CHECK_HR(m_swapChain->ResizeBuffers(kFrameCount, w, h, DXGI_FORMAT_UNKNOWN, 0));
    m_width = w;
    m_height = h;
    CreateSizeDependentResources();
}

void Demo::Render(bool capture, bool drawUi)
{
    EnforceTaaRequirements(m_settings);
    const UINT fi = m_swapChain->GetCurrentBackBufferIndex();
    WaitForValue(m_frameFence[fi]);

    if (m_queryValid[fi])
    {
        D3D12_RANGE range = {fi * kQueries * sizeof(UINT64), (fi + 1) * kQueries * sizeof(UINT64)};
        UINT64* ts = nullptr;
        if (SUCCEEDED(m_queryReadback->Map(0, &range, reinterpret_cast<void**>(&ts))))
        {
            const UINT64* t = ts + fi * kQueries;
            for (int i = 0; i < 3; ++i)
            {
                m_lastMs[i] = double(t[i + 1] - t[i]) * 1000.0 / double(m_timestampFreq);
                m_smoothMs[i] = m_smoothMs[i] == 0.0 ? m_lastMs[i] : m_smoothMs[i] * 0.95 + m_lastMs[i] * 0.05;
            }
            D3D12_RANGE none = {0, 0};
            m_queryReadback->Unmap(0, &none);
        }
    }

    const Settings& s = m_settings;
    const float aspect = float(m_width) / float(m_height);
    float jx = 0.0f, jy = 0.0f;
    if (s.taa)
    {
        const int idx = int(m_frameIndex % 8) + 1;
        jx = (Halton(idx, 2) - 0.5f) * 2.0f / float(m_width);
        jy = -(Halton(idx, 3) - 0.5f) * 2.0f / float(m_height);
    }
    const Mat4 vp = BuildViewProj(m_camera, aspect, jx, jy);
    const Mat4 vpUnjittered = BuildViewProj(m_camera, aspect, 0.0f, 0.0f);
    const BakedTexture& baked = m_bakes[m_uploadedLayout];

    GroundConstants gc = {};
    memcpy(gc.viewProj.m, vp.m, sizeof(gc.viewProj));
    gc.cameraPos = {m_camera.pos.x, m_camera.pos.y, m_camera.pos.z};
    gc.groundHalfExtent = kGroundHalfExtent;
    for (int r = 0; r < 3; ++r)
        gc.basisRow[r] = {baked.basis[r][0], baked.basis[r][1], baked.basis[r][2], baked.mean[r]};
    gc.fogColor = {kFogColor[0], kFogColor[1], kFogColor[2]};
    gc.fogDensity = s.fogDensity;

    gc.tileSize = s.tileSize;
    gc.cellDensity = s.cellDensity;
    gc.sharpness = s.sharpness;
    gc.priorityStrength = s.priorityStrength;
    gc.method = uint32_t(s.method);
    gc.blend = uint32_t(s.blend);
    gc.priority = s.priority;
    gc.maxRotation = s.maxRotation * kPi / 180.0f;
    gc.flip180 = s.flip180;
    gc.parallaxMode = uint32_t(s.parallaxMode);

    gc.landmarks = s.landmarks;
    gc.landmarkKeep = s.landmarkKeep;
    gc.landmarkRadiusScale = s.landmarkInfluence;
    gc.bombing = s.bombing;
    gc.bombProbability = s.bombProbability;
    gc.bombCellSize = s.bombCell;
    gc.bombScaleMin = s.bombScaleMin;
    gc.bombScaleMax = s.bombScaleMax;

    gc.macroMode = uint32_t(s.macro);
    gc.macroStrength = s.macroStrength;
    gc.selfMacroScale = s.selfMacroScale;
    gc.invTextureWidth = 1.0f / float(baked.width);

    const float az = s.sunAzimuth * kPi / 180.0f, el = s.sunElevation * kPi / 180.0f;
    gc.sunDir = {std::cos(el) * std::sin(az), std::sin(el), std::cos(el) * std::cos(az)};
    gc.sunIntensity = s.sunIntensity;
    gc.lighting = s.lighting;
    gc.bumpHeight = s.bumpHeight;
    gc.parallax = s.parallax;
    gc.parallaxDepth = s.parallaxDepth;
    gc.parallaxSteps = float(s.parallaxSteps);
    gc.parallaxFadeDistance = s.parallaxDistance;
    gc.puddles = s.puddles;
    gc.snow = s.snow;

    gc.frameIndex = float(m_frameIndex);
    gc.noiseOffset = s.taa ? std::fmod(float(m_frameIndex) * 0.6180339887f, 1.0f) : 0.0f; // golden-ratio sequence
    gc.mipCount = baked.mipCount;
    gc.view = uint32_t(s.view);
    gc.overlay = s.overlay;
    gc.split = s.split;
    gc.splitX = s.splitFrac * float(m_width);

    ResolveConstants rc = {};
    const Mat4 invVp = Inverse(vp);
    memcpy(rc.invViewProj.m, invVp.m, sizeof(rc.invViewProj));
    memcpy(rc.prevViewProj.m, m_prevViewProj.m, sizeof(rc.prevViewProj));
    rc.taa = s.taa;
    rc.currentWeight = s.taaBlend;
    rc.historyValid = s.taa && m_historyValid;
    rc.viewportSize = {float(m_width), float(m_height)};
    rc.invViewportSize = {1.0f / float(m_width), 1.0f / float(m_height)};

    uint8_t* cb = m_constantsPtr + fi * kCbStride;
    memcpy(cb + kFrameCbOffset, &gc, sizeof(gc));
    memcpy(cb + kResolveCbOffset, &rc, sizeof(rc));
    const D3D12_GPU_VIRTUAL_ADDRESS cbGpu = m_constants->GetGPUVirtualAddress() + fi * kCbStride;

    ID3D12CommandAllocator* alloc = m_allocators[fi].Get();
    CHECK_HR(alloc->Reset());
    CHECK_HR(m_cmdList->Reset(alloc, m_groundPso.Get()));

    auto rtvAt = [&](UINT slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(slot) * m_rtvStride;
        return h;
    };
    auto srvGpuAt = [&](UINT slot) {
        D3D12_GPU_DESCRIPTOR_HANDLE h = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(slot) * m_srvStride;
        return h;
    };

    ID3D12Resource* bb = m_backBuffers[fi].Get();
    ID3D12Resource* histWrite = m_history[m_historyWrite].Get();
    {
        D3D12_RESOURCE_BARRIER b[2] = {
            Transition(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET),
            Transition(histWrite, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
        };
        m_cmdList->ResourceBarrier(2, b);
    }

    D3D12_VIEWPORT vpd = {0, 0, float(m_width), float(m_height), 0.0f, 1.0f};
    D3D12_RECT scissor = {0, 0, LONG(m_width), LONG(m_height)};
    m_cmdList->RSSetViewports(1, &vpd);
    m_cmdList->RSSetScissorRects(1, &scissor);
    ID3D12DescriptorHeap* heaps[] = {m_srvHeap.Get()};
    m_cmdList->SetDescriptorHeaps(1, heaps);
    m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    // ---- ground pass
    m_cmdList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * kQueries + 0);
    D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv = rtvAt(RtvScene);
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    m_cmdList->OMSetRenderTargets(1, &sceneRtv, FALSE, &dsv);
    const float clear[4] = {kFogColor[0], kFogColor[1], kFogColor[2], 1.0f};
    m_cmdList->ClearRenderTargetView(sceneRtv, clear, 0, nullptr);
    m_cmdList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
    m_cmdList->SetGraphicsRootSignature(m_groundRootSig.Get());
    m_cmdList->SetGraphicsRootConstantBufferView(0, cbGpu + kFrameCbOffset);
    m_cmdList->SetGraphicsRootConstantBufferView(1, m_features->GetGPUVirtualAddress());
    m_cmdList->SetGraphicsRootDescriptorTable(2, srvGpuAt(SrvGroundTexture));
    m_cmdList->SetGraphicsRootShaderResourceView(3, m_lutBuffer->GetGPUVirtualAddress());
    m_cmdList->DrawInstanced(6, 1, 0, 0);
    if (m_settings.view == ViewWireframe)
    {
        m_cmdList->SetPipelineState(m_wirePso.Get());
        m_cmdList->DrawInstanced(6, 1, 0, 0);
    }
    m_cmdList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * kQueries + 1);

    // ---- resolve (TAA or plain copy) to the back buffer + next history
    {
        D3D12_RESOURCE_BARRIER b[2] = {
            Transition(m_scene.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            Transition(m_depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
        };
        m_cmdList->ResourceBarrier(2, b);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE resolveRtvs[2] = {rtvAt(RtvBackSrgb + fi), rtvAt(RtvHistory + m_historyWrite)};
    m_cmdList->OMSetRenderTargets(2, resolveRtvs, FALSE, nullptr);
    m_cmdList->SetPipelineState(m_resolvePso.Get());
    m_cmdList->SetGraphicsRootSignature(m_resolveRootSig.Get());
    m_cmdList->SetGraphicsRootConstantBufferView(0, cbGpu + kResolveCbOffset);
    // Read the history we did NOT just bind for writing.
    m_cmdList->SetGraphicsRootDescriptorTable(1, srvGpuAt(m_historyWrite == 0 ? SrvResolveTable1 : SrvResolveTable0));
    m_cmdList->DrawInstanced(3, 1, 0, 0);
    m_cmdList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * kQueries + 2);
    // The scene and depth go back to being render targets; the "textures in use" overlay reads them in the UI
    // pass first.
    const D3D12_RESOURCE_BARRIER backToTargets[2] = {
        Transition(m_scene.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
        Transition(m_depth.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE),
    };
    const bool uiReadsTargets = drawUi && m_settings.showTextures;
    {
        auto hist = Transition(histWrite, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdList->ResourceBarrier(1, &hist);
        if (!uiReadsTargets)
            m_cmdList->ResourceBarrier(2, backToTargets);
    }

    // ---- UI
    if (drawUi)
    {
        D3D12_CPU_DESCRIPTOR_HANDLE uiRtv = rtvAt(RtvBackUnorm + fi);
        m_cmdList->OMSetRenderTargets(1, &uiRtv, FALSE, nullptr);
        ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), m_cmdList.Get());
    }
    if (uiReadsTargets)
        m_cmdList->ResourceBarrier(2, backToTargets);
    m_cmdList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * kQueries + 3);
    m_cmdList->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * kQueries, kQueries,
                                m_queryReadback.Get(), fi * kQueries * sizeof(UINT64));
    m_queryValid[fi] = true;

    if (capture)
    {
        auto toCopy = Transition(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        m_cmdList->ResourceBarrier(1, &toCopy);
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = m_captureReadback.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = m_captureFootprint;
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = bb;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        m_cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        auto toPresent = Transition(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        m_cmdList->ResourceBarrier(1, &toPresent);
    }
    else
    {
        auto toPresent = Transition(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        m_cmdList->ResourceBarrier(1, &toPresent);
    }

    CHECK_HR(m_cmdList->Close());
    ID3D12CommandList* lists[] = {m_cmdList.Get()};
    m_queue->ExecuteCommandLists(1, lists);
    m_swapChain->Present(m_vsync ? 1 : 0, 0);
    m_frameFence[fi] = ++m_fenceCounter;
    CHECK_HR(m_queue->Signal(m_fence.Get(), m_frameFence[fi]));

    m_historyWrite ^= 1;
    m_historyValid = s.taa;
    m_prevViewProj = vpUnjittered;
    ++m_frameIndex;
}

bool Demo::SelectLibraryTexture(int index)
{
    SourceImage img;
    std::string err;
    if (index < 0)
    {
        img = GenerateProceduralGround(1024);
        m_sourceName = "procedural ground";
        m_settings.tileSize = 4.0f;
    }
    else
    {
        const LibraryTexture& t = m_library[size_t(index)];
        if (t.generated)
            img = GenerateTestTexture(t.id, 1024);
        else if (!LoadImageWIC((m_textureDir / t.file).wstring(), img, err))
        {
            m_loadError = err;
            return false;
        }
        m_sourceName = t.id;
        m_settings.tileSize = t.metres; // real-world size (from Poly Haven for downloaded textures)
    }
    m_source = std::move(img);
    m_libraryIndex = index;
    TextureRotationDefaults(m_settings.maxRotation, m_settings.flip180);
    m_bakeValid[0] = m_bakeValid[1] = false;
    m_loadError.clear();
    m_historyValid = false;
    return true;
}

void Demo::ApplyCamera(int i)
{
    m_camera.pos = kCameraPresets[i].pos;
    m_camera.yaw = kCameraPresets[i].yaw;
    m_camera.pitch = kCameraPresets[i].pitch;
    m_historyValid = false;
}

// Directional textures (ripples, planks, tracks, baked shadows) look wrong when cells rotate freely, so the library
// manifest gives each texture its own default rotation range.
void Demo::TextureRotationDefaults(float& maxRotation, bool& flip180) const
{
    const Settings defaults;
    maxRotation = defaults.maxRotation;
    flip180 = defaults.flip180;
    if (m_libraryIndex >= 0)
    {
        maxRotation = m_library[size_t(m_libraryIndex)].maxRotation;
        flip180 = m_library[size_t(m_libraryIndex)].flip180;
    }
}

void Demo::ApplyPreset(int i)
{
    float maxRotation;
    bool flip180;
    TextureRotationDefaults(maxRotation, flip180);
    ResetTechnique(m_settings, maxRotation, flip180);
    Presets()[size_t(i)].apply(m_settings);
    m_activePreset = i;
    m_historyValid = false;
}

void Demo::UpdateCamera(float dt)
{
    if (GetForegroundWindow() != m_hwnd || ImGui::GetIO().WantCaptureKeyboard)
        return;
    Vec3 f = m_camera.Forward(), r = m_camera.Right();
    Vec3 move{};
    if (m_keys['W']) move = move + f;
    if (m_keys['S']) move = move - f;
    if (m_keys['D']) move = move + r;
    if (m_keys['A']) move = move - r;
    if (m_keys['E']) move.y += 1.0f;
    if (m_keys['Q']) move.y -= 1.0f;
    float speed = m_moveSpeed * (m_keys[VK_SHIFT] ? 6.0f : 1.0f);
    m_camera.pos = m_camera.pos + move * (speed * dt);
    m_camera.pos.y = std::max(m_camera.pos.y, 0.2f);
}

void Demo::StepLibrary(int direction)
{
    // -1 is the procedural ground, then every library entry.
    const int count = int(m_library.size()) + 1;
    const int next = ((m_libraryIndex + 1 + direction) % count + count) % count - 1;
    SelectLibraryTexture(next);
}

// The shortcut list shown in the panel is kShortcuts in Gui.cpp: keep the two in step.
void Demo::OnKey(WPARAM key)
{
    Settings& s = m_settings;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    if (shift && (key == '1' || key == '2')) // the TAA modes
    {
        const int preset = FindPreset(key == '1' ? "t1_stochastic" : "t2_everything");
        if (preset >= 0)
            ApplyPreset(preset);
    }
    else if (key >= '1' && key <= '9') // the presets without TAA
        ApplyPreset(int(key - '1'));
    else if (key == VK_OEM_4) // [
        StepLibrary(-1);
    else if (key == VK_OEM_6) // ]
        StepLibrary(+1);
    else if (key == 'R') // any angle -> 15 degrees -> none
        s.maxRotation = s.maxRotation > 15.0f ? 15.0f : (s.maxRotation > 0.0f ? 0.0f : 180.0f);
    else if (key == 'F')
        s.flip180 = !s.flip180;
    else if (key == 'L')
        s.lighting = !s.lighting;
    else if (key == 'P')
        s.parallax = !s.parallax;
    else if (key == 'K')
        s.landmarks = !s.landmarks;
    else if (key == 'B')
        s.bombing = !s.bombing;
    else if (key == 'M')
        s.macro = (s.macro + 1) % int(std::size(kMacroNames));
    else if (key == VK_SPACE)
        m_pendingMeasureCurrent = true;
    else if (key == 'H')
        m_showGui = !m_showGui;
    else if (key == 'I')
        s.showTextures = !s.showTextures;
    else if (key == VK_TAB)
        s.split = !s.split;
    else if (key == 'G')
        s.overlay = !s.overlay;
    else if (key == 'V')
        s.view = (s.view + 1) % int(std::size(kViewNames));
    else if (key == 'T')
    {
        s.taa = !s.taa;
        m_historyValid = false;
    }
    else if (key >= VK_F1 && key <= VK_F4)
        ApplyCamera(int(key - VK_F1));
    else if (key == VK_F5)
        m_pendingReload = true;
    else if (key == VK_ESCAPE)
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
}

LRESULT Demo::HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    const bool uiMouse = ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse;
    const bool uiKeys = ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard;
    switch (msg)
    {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED)
            Resize(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wp < 256 && !uiKeys)
        {
            if (!(lp & (1 << 30)))
                OnKey(wp);
            m_keys[wp] = true;
        }
        if (msg == WM_SYSKEYDOWN && wp != VK_F4)
            return 0;
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wp < 256)
            m_keys[wp] = false;
        return 0;
    case WM_KILLFOCUS:
        std::fill(std::begin(m_keys), std::end(m_keys), false);
        return 0;
    case WM_RBUTTONDOWN:
        if (!uiMouse)
        {
            m_looking = true;
            m_lastMouse = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            SetCapture(hwnd);
        }
        return 0;
    case WM_RBUTTONUP:
        m_looking = false;
        if (!m_draggingSplit)
            ReleaseCapture();
        return 0;
    case WM_LBUTTONDOWN:
        if (m_settings.split && !uiMouse)
        {
            m_draggingSplit = true;
            m_settings.splitFrac = std::clamp(float(GET_X_LPARAM(lp)) / float(m_width), 0.0f, 1.0f);
            SetCapture(hwnd);
        }
        return 0;
    case WM_LBUTTONUP:
        m_draggingSplit = false;
        if (!m_looking)
            ReleaseCapture();
        return 0;
    case WM_MOUSEMOVE:
    {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (m_looking)
        {
            m_camera.yaw += (p.x - m_lastMouse.x) * 0.0025f;
            m_camera.pitch = std::clamp(m_camera.pitch - (p.y - m_lastMouse.y) * 0.0025f, -1.5707f, 1.5707f);
        }
        if (m_draggingSplit)
            m_settings.splitFrac = std::clamp(float(p.x) / float(m_width), 0.0f, 1.0f);
        m_lastMouse = p;
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (!uiMouse)
            m_moveSpeed = std::clamp(m_moveSpeed * (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1.25f : 0.8f), 0.5f, 500.0f);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void Demo::Run()
{
    auto last = std::chrono::steady_clock::now();
    auto fpsTime = last;
    int frames = 0;
    for (;;)
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
            {
                WaitIdle();
                return;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (IsIconic(m_hwnd))
        {
            Sleep(16);
            continue;
        }

        // Work requested by the GUI last frame (done outside of an ImGui frame).
        if (m_pendingReload)
        {
            m_pendingReload = false;
            WaitIdle();
            if (!CreatePipelines())
                printf("Shader reload failed - keeping previous pipelines\n");
        }
        if (m_pendingMeasureCurrent)
        {
            m_pendingMeasureCurrent = false;
            char name[64];
            sprintf_s(name, "Current (%s)", m_activePreset >= 0 ? Presets()[size_t(m_activePreset)].name : "custom");
            m_measurements.push_back(Measure(name));
        }
        if (m_pendingMeasureAll)
        {
            m_pendingMeasureAll = false;
            MeasureAllPresets();
        }
        EnsureBake();

        auto now = std::chrono::steady_clock::now();
        float dt = std::min(0.1f, std::chrono::duration<float>(now - last).count());
        last = now;
        UpdateCamera(dt);

        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        if (m_showGui)
            DrawGui();
        DrawTextureOverlay();
        ImGui::Render();
        Render(false, true);

        ++frames;
        float since = std::chrono::duration<float>(now - fpsTime).count();
        if (since > 0.5f)
        {
            m_fps = frames / since;
            frames = 0;
            fpsTime = now;
        }
    }
}

void Demo::Shutdown()
{
    WaitIdle();
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
}
