// InfiniteTexture - a small D3D12 testbed for making ONE texture tile across a huge plane without looking tiled.
//
// Usage:
//   InfiniteTexture.exe [image.png|jpg]       use your own (ideally tileable) texture instead of the procedural one
//   InfiniteTexture.exe --capture <dir>       render every mode to PNGs + a GPU timing table, then exit
//
// See README.md for the techniques and the controls (also printed to the console at startup).

#include <windows.h>
#include <windowsx.h>

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "TextureBake.h"

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace
{
[[noreturn]] void Fatal(const char* expr, HRESULT hr, const char* file, int line)
{
    char buf[1024];
    sprintf_s(buf, "%s failed (hr=0x%08X)\n%s:%d", expr, unsigned(hr), file, line);
    fprintf(stderr, "%s\n", buf);
    MessageBoxA(nullptr, buf, "InfiniteTexture", MB_ICONERROR);
    ExitProcess(1);
}
#define CHECK_HR(x)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        HRESULT hr_ = (x);                                                                                             \
        if (FAILED(hr_))                                                                                               \
            Fatal(#x, hr_, __FILE__, __LINE__);                                                                        \
    } while (0)

constexpr UINT kFrameCount = 2;
constexpr float kPi = 3.14159265f;

// ================================================================================================ math
struct Vec3
{
    float x = 0, y = 0, z = 0;
};
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 Cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

struct Mat4
{
    float m[4][4] = {};
};
Mat4 Mul(const Mat4& a, const Mat4& b)
{
    Mat4 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k)
                r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}

// Left-handed, y up. yaw around y (0 looks down +z), pitch positive looks up.
struct Camera
{
    Vec3 pos{0, 12, 0};
    float yaw = 0.6f;
    float pitch = -0.45f;
    Vec3 Forward() const
    {
        return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
    }
    Vec3 Right() const { return {std::cos(yaw), 0.0f, -std::sin(yaw)}; }
};

// Column-vector convention (clip = M * v), stored row-major; HLSL reads it as row_major.
// Reversed-Z, infinite far plane.
Mat4 BuildViewProj(const Camera& cam, float aspect)
{
    Vec3 f = cam.Forward(), r = cam.Right(), u = Cross(f, r);
    Mat4 v;
    v.m[0][0] = r.x; v.m[0][1] = r.y; v.m[0][2] = r.z; v.m[0][3] = -Dot(r, cam.pos);
    v.m[1][0] = u.x; v.m[1][1] = u.y; v.m[1][2] = u.z; v.m[1][3] = -Dot(u, cam.pos);
    v.m[2][0] = f.x; v.m[2][1] = f.y; v.m[2][2] = f.z; v.m[2][3] = -Dot(f, cam.pos);
    v.m[3][3] = 1.0f;

    const float fovY = 60.0f * kPi / 180.0f, nearZ = 0.05f;
    const float fy = 1.0f / std::tan(fovY * 0.5f);
    Mat4 p;
    p.m[0][0] = fy / aspect;
    p.m[1][1] = fy;
    p.m[2][3] = nearZ;
    p.m[3][2] = 1.0f;
    return Mul(p, v);
}

// ================================================================================================ settings
const char* kModeNames[] = {
    "1 Naive repeat",
    "2 Random offset+rotation per square cell",
    "3 Hex tiling, linear colour blend",
    "4 Hex tiling, histogram-preserving blend",
    "5 Hex + histogram-preserving + priority blend",
    "6 Full: 5 + macro variation",
};
constexpr int kModeCount = int(std::size(kModeNames));
const char* kViewNames[] = {"final", "raw stored data", "priority (alpha)"};

struct Settings
{
    int mode = 5;
    bool split = false;
    float splitFrac = 0.5f;
    bool overlay = false;
    bool rotate = true;
    int view = 0;
    float tileSize = 4.0f;    // metres covered by one repeat of the texture
    float cellDensity = 0.6f; // multiplier on the hex/cell grid density
    float sharpness = 6.0f;   // exponent on barycentric weights in priority blending
    float priorityStrength = 0.75f;
    float macroStrength = 1.0f;
};

struct CameraPreset
{
    const char* name;
    Vec3 pos;
    float yaw, pitch;
};
const CameraPreset kPresets[] = {
    {"ground", {0.0f, 1.7f, 0.0f}, 0.6f, -0.12f},
    {"mid", {0.0f, 12.0f, 0.0f}, 0.6f, -0.45f},
    {"aerial", {0.0f, 90.0f, 0.0f}, 0.6f, -0.62f},
    {"top-down", {0.0f, 45.0f, 0.0f}, 0.0f, -1.5707f},
};

// Must match cbuffer Frame in Ground.hlsl.
struct FrameConstants
{
    float viewProj[16];
    float cameraPos[4];
    float basisRow[3][4];
    float fogColor[4];
    float params0[4];
    float params1[4];
    uint32_t flags0[4];
    uint32_t flags1[4];
    float pad[12]; // CBVs must be 256-byte aligned
};
static_assert(sizeof(FrameConstants) == 256, "constant buffer layout");

D3D12_HEAP_PROPERTIES HeapProps(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES p = {};
    p.Type = type;
    return p;
}

D3D12_RESOURCE_DESC BufferDesc(UINT64 size)
{
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

UINT64 AlignUp(UINT64 v, UINT64 a) { return (v + a - 1) & ~(a - 1); }

fs::path ExeDir()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
}

// ================================================================================================ demo
class Demo
{
public:
    bool Init(const SourceImage& source, uint32_t width, uint32_t height);
    void Run();
    void RunCapture(const fs::path& dir, const SourceImage& source);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

private:
    void CreateDevice();
    void CreateSwapChainResources();
    void ReleaseSwapChainResources();
    bool CreatePipeline();
    void UploadTexture();
    void Render(bool capture);
    void WaitIdle();
    void WaitForValue(UINT64 value);
    void Resize(uint32_t w, uint32_t h);
    void UpdateCamera(float dt);
    void OnKey(WPARAM key);
    void ApplyPreset(int i);
    void UpdateTitle(float fps);
    void PrintSettings();
    bool SaveCapture(const fs::path& file);

    HWND m_hwnd = nullptr;
    uint32_t m_width = 0, m_height = 0;
    bool m_vsync = true;

    ComPtr<IDXGIFactory6> m_factory;
    ComPtr<ID3D12Device> m_device;
    ComPtr<ID3D12CommandQueue> m_queue;
    ComPtr<IDXGISwapChain3> m_swapChain;
    ComPtr<ID3D12Resource> m_backBuffers[kFrameCount];
    ComPtr<ID3D12CommandAllocator> m_allocators[kFrameCount];
    ComPtr<ID3D12GraphicsCommandList> m_cmdList;
    ComPtr<ID3D12Fence> m_fence;
    HANDLE m_fenceEvent = nullptr;
    UINT64 m_fenceCounter = 0;
    UINT64 m_frameFence[kFrameCount] = {};

    ComPtr<ID3D12DescriptorHeap> m_rtvHeap, m_dsvHeap, m_srvHeap;
    UINT m_rtvStride = 0;
    ComPtr<ID3D12Resource> m_depth;

    ComPtr<ID3D12RootSignature> m_rootSig;
    ComPtr<ID3D12PipelineState> m_pso;

    ComPtr<ID3D12Resource> m_texture, m_lutBuffer, m_constants;
    uint8_t* m_constantsPtr = nullptr;

    ComPtr<ID3D12QueryHeap> m_queryHeap;
    ComPtr<ID3D12Resource> m_queryReadback;
    UINT64 m_timestampFreq = 1;
    bool m_queryValid[kFrameCount] = {};
    double m_lastGpuMs = 0.0, m_smoothGpuMs = 0.0;

    ComPtr<ID3D12Resource> m_captureReadback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_captureFootprint = {};

    BakedTexture m_baked;
    Settings m_settings;
    Camera m_camera;
    float m_moveSpeed = 8.0f;
    bool m_keys[256] = {};
    bool m_looking = false, m_draggingSplit = false;
    POINT m_lastMouse = {};
    bool m_titleDirty = true;
};

Demo* g_demo = nullptr;

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_demo)
        return g_demo->HandleMessage(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool Demo::Init(const SourceImage& source, uint32_t width, uint32_t height)
{
    auto t0 = std::chrono::steady_clock::now();
    m_baked = BakeTexture(source);
    auto t1 = std::chrono::steady_clock::now();
    printf("Baked %ux%u texture (%u mips, %zu KB LUT side data) in %.0f ms\n", m_baked.width, m_baked.height,
           m_baked.mipCount, m_baked.lut.size() * sizeof(float) / 1024,
           std::chrono::duration<double, std::milli>(t1 - t0).count());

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
                             nullptr);
    if (!m_hwnd)
        return false;
    GetClientRect(m_hwnd, &rc);
    m_width = std::max<uint32_t>(1, rc.right - rc.left);
    m_height = std::max<uint32_t>(1, rc.bottom - rc.top);

    CreateDevice();
    CreateSwapChainResources();
    if (!CreatePipeline())
        return false;
    UploadTexture();
    ApplyPreset(1);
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
            printf("GPU: %ls\n", desc.Description);
            break;
        }
    }
    if (!m_device)
        Fatal("D3D12CreateDevice (no suitable adapter)", E_FAIL, __FILE__, __LINE__);

#ifdef _DEBUG
    // Turn API misuse into a hard stop in debug builds.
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
    hd.NumDescriptors = kFrameCount;
    CHECK_HR(m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_rtvHeap)));
    m_rtvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    hd.NumDescriptors = 1;
    CHECK_HR(m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_dsvHeap)));
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 1;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    CHECK_HR(m_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_srvHeap)));

    // Per-frame constants, persistently mapped.
    auto upload = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    auto cbDesc = BufferDesc(sizeof(FrameConstants) * kFrameCount);
    CHECK_HR(m_device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &cbDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&m_constants)));
    D3D12_RANGE noRead = {0, 0};
    CHECK_HR(m_constants->Map(0, &noRead, reinterpret_cast<void**>(&m_constantsPtr)));

    // GPU timestamps around the ground draw.
    D3D12_QUERY_HEAP_DESC qhd = {};
    qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qhd.Count = kFrameCount * 2;
    CHECK_HR(m_device->CreateQueryHeap(&qhd, IID_PPV_ARGS(&m_queryHeap)));
    auto readback = HeapProps(D3D12_HEAP_TYPE_READBACK);
    auto qDesc = BufferDesc(sizeof(UINT64) * kFrameCount * 2);
    CHECK_HR(m_device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &qDesc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&m_queryReadback)));
}

void Demo::CreateSwapChainResources()
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_RENDER_TARGET_VIEW_DESC rvd = {};
    rvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; // shader outputs linear, hardware encodes sRGB
    rvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        CHECK_HR(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])));
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), &rvd, rtv);
        rtv.ptr += m_rtvStride;
    }

    D3D12_RESOURCE_DESC dd = {};
    dd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    dd.Width = m_width;
    dd.Height = m_height;
    dd.DepthOrArraySize = 1;
    dd.MipLevels = 1;
    dd.Format = DXGI_FORMAT_D32_FLOAT;
    dd.SampleDesc.Count = 1;
    dd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear = {};
    clear.Format = DXGI_FORMAT_D32_FLOAT;
    clear.DepthStencil.Depth = 0.0f;
    auto def = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    CHECK_HR(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                               &clear, IID_PPV_ARGS(&m_depth)));
    m_device->CreateDepthStencilView(m_depth.Get(), nullptr, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());

    // Readback buffer for --capture.
    D3D12_RESOURCE_DESC bbDesc = m_backBuffers[0]->GetDesc();
    UINT64 total = 0;
    m_device->GetCopyableFootprints(&bbDesc, 0, 1, 0, &m_captureFootprint, nullptr, nullptr, &total);
    auto readback = HeapProps(D3D12_HEAP_TYPE_READBACK);
    auto rbDesc = BufferDesc(total);
    CHECK_HR(m_device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &rbDesc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&m_captureReadback)));
}

void Demo::ReleaseSwapChainResources()
{
    for (auto& bb : m_backBuffers)
        bb.Reset();
    m_depth.Reset();
    m_captureReadback.Reset();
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

fs::path FindShader()
{
#ifdef SHADER_DIR
    fs::path dev = fs::path(SHADER_DIR) / "Ground.hlsl"; // edit-and-F5 workflow against the source tree
    if (fs::exists(dev))
        return dev;
#endif
    return ExeDir() / "shaders" / "Ground.hlsl";
}

bool Demo::CreatePipeline()
{
    if (!m_rootSig)
    {
        D3D12_DESCRIPTOR_RANGE range = {};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        range.BaseShaderRegister = 0;

        D3D12_ROOT_PARAMETER params[3] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[2].Descriptor.ShaderRegister = 1;
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = D3D12_FILTER_ANISOTROPIC;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        sampler.MaxAnisotropy = 16;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.NumParameters = 3;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &sampler;
        ComPtr<ID3DBlob> blob, err;
        CHECK_HR(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
        CHECK_HR(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&m_rootSig)));
    }

    fs::path shader = FindShader();
    ComPtr<ID3DBlob> vs = CompileShader(shader, "VSMain", "vs_5_1");
    ComPtr<ID3DBlob> ps = CompileShader(shader, "PSMain", "ps_5_1");
    if (!vs || !ps)
        return false;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = m_rootSig.Get();
    d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    auto& rt = d.BlendState.RenderTarget[0];
    rt.SrcBlend = rt.SrcBlendAlpha = D3D12_BLEND_ONE;
    rt.DestBlend = rt.DestBlendAlpha = D3D12_BLEND_ZERO;
    rt.BlendOp = rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    rt.LogicOp = D3D12_LOGIC_OP_NOOP;
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.DepthStencilState.DepthEnable = TRUE;
    d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER; // reversed Z
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    d.SampleDesc.Count = 1;

    ComPtr<ID3D12PipelineState> pso;
    if (FAILED(m_device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso))))
        return false;
    m_pso = pso;
    printf("Shaders compiled: %ls\n", shader.c_str());
    return true;
}

void Demo::UploadTexture()
{
    D3D12_RESOURCE_DESC td = {};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = m_baked.width;
    td.Height = m_baked.height;
    td.DepthOrArraySize = 1;
    td.MipLevels = UINT16(m_baked.mipCount);
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    auto def = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    CHECK_HR(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&m_texture)));

    const UINT mips = m_baked.mipCount;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fp(mips);
    std::vector<UINT> rows(mips);
    std::vector<UINT64> rowBytes(mips);
    UINT64 texBytes = 0;
    m_device->GetCopyableFootprints(&td, 0, mips, 0, fp.data(), rows.data(), rowBytes.data(), &texBytes);

    const UINT64 lutOffset = AlignUp(texBytes, 256);
    const UINT64 lutBytes = m_baked.lut.size() * sizeof(float);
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
                   m_baked.mips[m].data() + size_t(y) * m_baked.mipWidths[m] * 4, size_t(rowBytes[m]));
    memcpy(mapped + lutOffset, m_baked.lut.data(), size_t(lutBytes));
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
    m_device->CreateShaderResourceView(m_texture.Get(), &srv, m_srvHeap->GetCPUDescriptorHandleForHeapStart());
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
    ReleaseSwapChainResources();
    CHECK_HR(m_swapChain->ResizeBuffers(kFrameCount, w, h, DXGI_FORMAT_UNKNOWN, 0));
    m_width = w;
    m_height = h;
    CreateSwapChainResources();
}

void Demo::Render(bool capture)
{
    const UINT fi = m_swapChain->GetCurrentBackBufferIndex();
    WaitForValue(m_frameFence[fi]);

    // GPU time from the last time this frame slot was used.
    if (m_queryValid[fi])
    {
        D3D12_RANGE range = {fi * 2 * sizeof(UINT64), (fi * 2 + 2) * sizeof(UINT64)};
        UINT64* ts = nullptr;
        if (SUCCEEDED(m_queryReadback->Map(0, &range, reinterpret_cast<void**>(&ts))))
        {
            m_lastGpuMs = double(ts[fi * 2 + 1] - ts[fi * 2]) * 1000.0 / double(m_timestampFreq);
            m_smoothGpuMs = m_smoothGpuMs == 0.0 ? m_lastGpuMs : m_smoothGpuMs * 0.95 + m_lastGpuMs * 0.05;
            D3D12_RANGE none = {0, 0};
            m_queryReadback->Unmap(0, &none);
        }
    }

    // Constants.
    FrameConstants fc = {};
    Mat4 vp = BuildViewProj(m_camera, float(m_width) / float(m_height));
    memcpy(fc.viewProj, vp.m, sizeof(fc.viewProj));
    fc.cameraPos[0] = m_camera.pos.x;
    fc.cameraPos[1] = m_camera.pos.y;
    fc.cameraPos[2] = m_camera.pos.z;
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
            fc.basisRow[r][c] = m_baked.basis[r][c];
        fc.basisRow[r][3] = m_baked.mean[r];
    }
    const float fog[4] = {0.50f, 0.60f, 0.75f, 0.0011f};
    memcpy(fc.fogColor, fog, sizeof(fog));
    fc.params0[0] = m_settings.tileSize;
    fc.params0[1] = m_settings.cellDensity;
    fc.params0[2] = m_settings.sharpness;
    fc.params0[3] = m_settings.priorityStrength;
    fc.params1[0] = m_settings.macroStrength;
    fc.params1[1] = 4096.0f;
    fc.params1[2] = m_settings.splitFrac * float(m_width);
    fc.params1[3] = 1.0f;
    fc.flags0[0] = uint32_t(m_settings.mode);
    fc.flags0[1] = m_settings.split ? 1u : 0u;
    fc.flags0[2] = m_settings.overlay ? 1u : 0u;
    fc.flags0[3] = m_settings.rotate ? 1u : 0u;
    fc.flags1[0] = uint32_t(m_settings.view);
    fc.flags1[1] = m_baked.mipCount;
    memcpy(m_constantsPtr + fi * sizeof(FrameConstants), &fc, sizeof(fc));

    ID3D12CommandAllocator* alloc = m_allocators[fi].Get();
    CHECK_HR(alloc->Reset());
    CHECK_HR(m_cmdList->Reset(alloc, m_pso.Get()));

    ID3D12Resource* bb = m_backBuffers[fi].Get();
    auto toRT = Transition(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_cmdList->ResourceBarrier(1, &toRT);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(fi) * m_rtvStride;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    m_cmdList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    m_cmdList->ClearRenderTargetView(rtv, fog, 0, nullptr);
    m_cmdList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);

    D3D12_VIEWPORT vpd = {0, 0, float(m_width), float(m_height), 0.0f, 1.0f};
    D3D12_RECT scissor = {0, 0, LONG(m_width), LONG(m_height)};
    m_cmdList->RSSetViewports(1, &vpd);
    m_cmdList->RSSetScissorRects(1, &scissor);

    ID3D12DescriptorHeap* heaps[] = {m_srvHeap.Get()};
    m_cmdList->SetDescriptorHeaps(1, heaps);
    m_cmdList->SetGraphicsRootSignature(m_rootSig.Get());
    m_cmdList->SetGraphicsRootConstantBufferView(0, m_constants->GetGPUVirtualAddress() +
                                                        fi * sizeof(FrameConstants));
    m_cmdList->SetGraphicsRootDescriptorTable(1, m_srvHeap->GetGPUDescriptorHandleForHeapStart());
    m_cmdList->SetGraphicsRootShaderResourceView(2, m_lutBuffer->GetGPUVirtualAddress());
    m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    m_cmdList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * 2);
    m_cmdList->DrawInstanced(6, 1, 0, 0);
    m_cmdList->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * 2 + 1);
    m_cmdList->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fi * 2, 2, m_queryReadback.Get(),
                                fi * 2 * sizeof(UINT64));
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
        src.SubresourceIndex = 0;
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
}

bool Demo::SaveCapture(const fs::path& file)
{
    WaitIdle();
    uint8_t* data = nullptr;
    D3D12_RANGE range = {0, SIZE_T(m_captureFootprint.Footprint.RowPitch) * m_height};
    if (FAILED(m_captureReadback->Map(0, &range, reinterpret_cast<void**>(&data))))
        return false;
    bool ok = SavePngWIC(file.wstring(), m_width, m_height, data + m_captureFootprint.Offset,
                         m_captureFootprint.Footprint.RowPitch);
    D3D12_RANGE none = {0, 0};
    m_captureReadback->Unmap(0, &none);
    return ok;
}

void Demo::ApplyPreset(int i)
{
    m_camera.pos = kPresets[i].pos;
    m_camera.yaw = kPresets[i].yaw;
    m_camera.pitch = kPresets[i].pitch;
}

void Demo::UpdateCamera(float dt)
{
    if (GetForegroundWindow() != m_hwnd)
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

void Demo::PrintSettings()
{
    printf("  mode: %s | rotation %s | cell density x%.2f | sharpness %.0f | macro %.2f | view: %s%s\n",
           kModeNames[m_settings.mode], m_settings.rotate ? "on" : "off", m_settings.cellDensity,
           m_settings.sharpness, m_settings.macroStrength, kViewNames[m_settings.view],
           m_settings.split ? " | split vs naive" : "");
}

void Demo::OnKey(WPARAM key)
{
    Settings& s = m_settings;
    bool changed = true;
    if (key >= '1' && key < '1' + kModeCount)
        s.mode = int(key - '1');
    else if (key == VK_TAB)
        s.split = !s.split;
    else if (key == 'G')
        s.overlay = !s.overlay;
    else if (key == 'R')
        s.rotate = !s.rotate;
    else if (key == 'V')
        s.view = (s.view + 1) % 3;
    else if (key == VK_OEM_4) // [
        s.cellDensity = std::max(0.125f, s.cellDensity / 1.25f);
    else if (key == VK_OEM_6) // ]
        s.cellDensity = std::min(8.0f, s.cellDensity * 1.25f);
    else if (key == VK_OEM_MINUS)
        s.sharpness = std::max(1.0f, s.sharpness - 1.0f);
    else if (key == VK_OEM_PLUS)
        s.sharpness = std::min(32.0f, s.sharpness + 1.0f);
    else if (key == VK_OEM_COMMA)
        s.macroStrength = std::max(0.0f, s.macroStrength - 0.25f);
    else if (key == VK_OEM_PERIOD)
        s.macroStrength = std::min(3.0f, s.macroStrength + 0.25f);
    else if (key >= VK_F1 && key <= VK_F4)
        ApplyPreset(int(key - VK_F1));
    else if (key == VK_F5)
    {
        WaitIdle();
        if (!CreatePipeline())
            printf("Shader reload failed - keeping previous pipeline\n");
    }
    else if (key == VK_ESCAPE)
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
    else
        changed = false;

    if (changed)
    {
        m_titleDirty = true;
        PrintSettings();
    }
}

void Demo::UpdateTitle(float fps)
{
    wchar_t buf[512];
    swprintf_s(buf, L"InfiniteTexture  |  %hs  |  rot %hs  cells x%.2f  sharp %.0f  macro %.2f  view: %hs%hs  |  "
                    L"%.0f fps  ground %.2f ms GPU",
               kModeNames[m_settings.mode], m_settings.rotate ? "on" : "off", m_settings.cellDensity,
               m_settings.sharpness, m_settings.macroStrength, kViewNames[m_settings.view],
               m_settings.split ? "  [split: left=naive]" : "", fps, m_smoothGpuMs);
    SetWindowTextW(m_hwnd, buf);
    m_titleDirty = false;
}

LRESULT Demo::HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED)
            Resize(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wp < 256)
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
        m_looking = true;
        m_lastMouse = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        SetCapture(hwnd);
        return 0;
    case WM_RBUTTONUP:
        m_looking = false;
        if (!m_draggingSplit)
            ReleaseCapture();
        return 0;
    case WM_LBUTTONDOWN:
        if (m_settings.split)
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
    printf("\nControls:\n"
           "  1-6        technique (see window title)\n"
           "  Tab        split screen: left = naive repeat, right = current technique (drag with LMB)\n"
           "  G          debug overlay (cells / hexes / tile borders)\n"
           "  V          view: final / raw stored Gaussian data / priority channel\n"
           "  R          toggle per-cell rotation\n"
           "  [ ]        cell density     - =  blend sharpness     , .  macro strength\n"
           "  WASD/QE    move (Shift = fast, wheel = speed)   RMB drag = look\n"
           "  F1-F4      camera presets (ground / mid / aerial / top-down)\n"
           "  F5         recompile shaders from disk\n"
           "  Esc        quit\n\n");
    PrintSettings();

    auto last = std::chrono::steady_clock::now();
    auto titleTime = last;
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
        auto now = std::chrono::steady_clock::now();
        float dt = std::min(0.1f, std::chrono::duration<float>(now - last).count());
        last = now;
        UpdateCamera(dt);
        Render(false);
        ++frames;
        float since = std::chrono::duration<float>(now - titleTime).count();
        if (since > 0.5f || m_titleDirty)
        {
            UpdateTitle(since > 0.0f ? frames / since : 0.0f);
            if (since > 0.5f)
            {
                frames = 0;
                titleTime = now;
            }
        }
    }
}

void Demo::RunCapture(const fs::path& dir, const SourceImage& source)
{
    fs::create_directories(dir);
    m_vsync = false;

    // The offline data, for the README.
    SavePngWIC((dir / "source.png").wstring(), source.width, source.height, source.rgba.data(), source.width * 4);
    std::vector<uint8_t> alpha(m_baked.mips[0].size());
    for (size_t i = 0; i < alpha.size(); i += 4)
        alpha[i] = alpha[i + 1] = alpha[i + 2] = m_baked.mips[0][i + 3];
    SavePngWIC((dir / "baked_gaussian_rgb.png").wstring(), m_baked.width, m_baked.height, m_baked.mips[0].data(),
               m_baked.width * 4);
    SavePngWIC((dir / "baked_priority_alpha.png").wstring(), m_baked.width, m_baked.height, alpha.data(),
               m_baked.width * 4);

    struct Shot
    {
        const char* name;
        int preset, mode;
        bool split, overlay;
        int view;
    };
    std::vector<Shot> shots;
    static const char* modeTags[] = {"1_naive", "2_randomcells", "3_hex_linear", "4_hex_histo", "5_hex_priority",
                                     "6_full"};
    static std::vector<std::string> names; // keeps c_str() alive
    names.clear();
    names.reserve(64);
    for (int m = 0; m < kModeCount; ++m)
    {
        names.push_back(std::string(modeTags[m]) + "_mid");
        shots.push_back({names.back().c_str(), 1, m, false, false, 0});
        names.push_back(std::string(modeTags[m]) + "_aerial");
        shots.push_back({names.back().c_str(), 2, m, false, false, 0});
        names.push_back(std::string(modeTags[m]) + "_ground");
        shots.push_back({names.back().c_str(), 0, m, false, false, 0});
    }
    shots.push_back({"overlay_2_randomcells_mid", 1, 1, false, true, 0});
    shots.push_back({"overlay_6_full_mid", 1, 5, false, true, 0});
    shots.push_back({"view_raw_6_full_mid", 1, 5, false, false, 1});
    shots.push_back({"view_priority_6_full_mid", 1, 5, false, false, 2});
    shots.push_back({"split_6_full_aerial", 2, 5, true, false, 0});
    shots.push_back({"topdown_1_naive", 3, 0, false, false, 0});
    shots.push_back({"topdown_6_full", 3, 5, false, false, 0});

    const Settings defaults = m_settings;
    for (const Shot& s : shots)
    {
        m_settings = defaults;
        m_settings.mode = s.mode;
        m_settings.split = s.split;
        m_settings.overlay = s.overlay;
        m_settings.view = s.view;
        ApplyPreset(s.preset);
        for (int i = 0; i < 3; ++i)
            Render(false);
        Render(true);
        fs::path file = dir / (std::string(s.name) + ".png");
        printf("  %s %s\n", SaveCapture(file) ? "wrote" : "FAILED", file.string().c_str());
    }

    // GPU cost of each technique, ground filling the whole screen (top-down).
    FILE* f = nullptr;
    fs::path timings = dir / "timings.txt";
    _wfopen_s(&f, timings.c_str(), L"w");
    printf("\nGPU time of the ground pass, top-down full screen %ux%u:\n", m_width, m_height);
    if (f)
        fprintf(f, "GPU time of the ground pass, top-down full screen %ux%u\n", m_width, m_height);
    ApplyPreset(3);
    for (int m = 0; m < kModeCount; ++m)
    {
        m_settings = defaults;
        m_settings.mode = m;
        std::vector<double> samples;
        for (int i = 0; i < 400; ++i)
        {
            Render(false);
            if (i >= 100)
                samples.push_back(m_lastGpuMs);
        }
        std::sort(samples.begin(), samples.end());
        const double median = samples[samples.size() / 2];
        printf("  %-48s %.3f ms (median)\n", kModeNames[m], median);
        if (f)
            fprintf(f, "  %-48s %.3f ms (median)\n", kModeNames[m], median);
    }
    if (f)
        fclose(f);
    WaitIdle();
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    fs::path captureDir;
    std::wstring imagePath;
    for (int i = 1; i < argc; ++i)
    {
        std::wstring a = argv[i];
        if (a == L"--capture" && i + 1 < argc)
            captureDir = argv[++i];
        else
            imagePath = a;
    }

    SourceImage source;
    if (!imagePath.empty())
    {
        std::string err;
        if (!LoadImageWIC(imagePath, source, err))
        {
            fprintf(stderr, "Failed to load %ls: %s\n", imagePath.c_str(), err.c_str());
            return 1;
        }
        printf("Loaded %ls (%ux%u)\n", imagePath.c_str(), source.width, source.height);
    }
    else
    {
        auto t0 = std::chrono::steady_clock::now();
        source = GenerateProceduralGround(1024);
        printf("Generated procedural 1024x1024 ground texture in %.0f ms\n",
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }

    Demo demo;
    g_demo = &demo;
    if (!demo.Init(source, 1600, 900))
        return 1;
    if (!captureDir.empty())
        demo.RunCapture(captureDir, source);
    else
        demo.Run();
    g_demo = nullptr;
    return 0;
}
