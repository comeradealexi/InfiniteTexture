#pragma once
// The application: window, D3D12 renderer, GUI and the automated capture / measurement modes.
//
// The member functions are spread over a few files by topic:
//   Demo.cpp     window, device, resources, pipelines, texture upload, frame rendering, input, main loop
//   Gui.cpp      the ImGui settings panel
//   Capture.cpp  screenshots, the repetition measurement and the --capture / --suite batch modes

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "Math.h"
#include "Settings.h"
#include "ShaderShared.h"
#include "TextureBake.h"
#include "TextureLibrary.h"

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

constexpr UINT kFrameCount = 2;
constexpr DXGI_FORMAT kSceneFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr float kFogColor[3] = {0.50f, 0.60f, 0.75f}; // fog / sky colour (linear)
constexpr float kGroundHalfExtent = 4096.0f;          // the ground quad is 8 km across

// Shader-resource view channel swizzles for the "textures in use" overlay, which ImGui draws with alpha blending.
constexpr UINT kRgbOpaque = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0, D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1,
    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_2, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
constexpr UINT kAlphaAsGrey = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3, D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3,
    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
constexpr UINT kRedAsGrey = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0, D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);

using shader::FeatureConstants;
using shader::GroundConstants;
using shader::ResolveConstants;
static_assert(BakedTexture::kMaxLandmarks == MAX_LANDMARKS && BakedTexture::kMaxSprites == MAX_SPRITES &&
                  BakedTexture::kWangTilesPerSide == WANG_TILES_PER_SIDE,
              "bake limits must match ShaderShared.h");

// One upload buffer slice per frame in flight holds both per-frame constant buffers (CBVs need 256-byte alignment).
constexpr UINT64 kCbAlign = 256;
constexpr UINT64 AlignCb(UINT64 v) { return (v + kCbAlign - 1) & ~(kCbAlign - 1); }
constexpr UINT64 kFrameCbOffset = 0;
constexpr UINT64 kResolveCbOffset = AlignCb(sizeof(GroundConstants));
constexpr UINT64 kCbStride = kResolveCbOffset + AlignCb(sizeof(ResolveConstants));

// Shader-visible descriptor slots.
enum SrvSlot : UINT
{
    SrvGroundTexture = 0,
    SrvResolveTable0 = 1, // scene, depth, history0
    SrvResolveTable1 = 4, // scene, depth, history1
    SrvImGuiFirst = 7,   // ImGui's font atlas
    SrvDebugBakedRgb = 16, // views for the "textures in use" overlay, drawn by ImGui
    SrvDebugBakedAlpha = 17,
    SrvDebugScene = 18,
    SrvDebugDepth = 19,
    SrvDebugHistory0 = 20, // + history index
    SrvCount = 32,
};
// RTV slots.
enum RtvSlot : UINT
{
    RtvBackSrgb = 0, // + frame index
    RtvBackUnorm = 2,
    RtvScene = 4,
    RtvHistory = 5, // + history index
    RtvCount = 8,
};

// One line of the keyboard shortcut list shown in the panel (Gui.cpp).
struct ShortcutHelp
{
    const char* keys;
    const char* action;
};
extern const ShortcutHelp kShortcuts[21];

// One line of the measurement table (see Metrics.h).
struct MeasureRow
{
    std::string name;
    float score = 0;      // repetition: highest autocorrelation at a lag of a quarter repeat or more
    float lag = 0;        // where that was found, metres
    float border = 1;     // seams: gradient across cell borders / along them. ~1 = invisible, > 1 = seams
    float detail = 1;     // fine detail relative to a naive render of the same texture (< 1 = washed out)
    float groundMs = 0;   // GPU time of the ground pass, median
};

class Demo
{
public:
    bool Init(SourceImage source, std::string sourceName, uint32_t width, uint32_t height);
    void Run();
    void RunCapture(const fs::path& dir);
    void RunSuite(const fs::path& dir);
    void RunMeasure(); // prints the scores of every preset
    void Shutdown();
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

private:
    void CreateDevice();
    void CreateSizeDependentResources();
    void ReleaseSizeDependentResources();
    bool CreatePipelines();
    void InitImGui();
    void EnsureBake();
    void UploadBaked(const BakedTexture& baked);
    void Render(bool capture, bool drawUi);
    void WaitIdle();
    void WaitForValue(UINT64 value);
    void Resize(uint32_t w, uint32_t h);
    void UpdateCamera(float dt);
    void OnKey(WPARAM key);
    void ApplyPreset(int i);
    void TextureRotationDefaults(float& maxRotation, bool& flip180) const;
    void ApplyCamera(int i);
    void DrawGui();
    void DrawTextureOverlay(); // every GPU texture the frame uses, as thumbnails
    bool ReadCapture(std::vector<uint8_t>& rgba, uint32_t& pitch);
    bool SaveCapture(const fs::path& file);
    MeasureRow Measure(const char* name);
    void MeasureAllPresets();
    void RenderFrames(int count);
    bool SelectLibraryTexture(int index);
    void StepLibrary(int direction); // previous / next texture, procedural ground included

    HWND m_hwnd = nullptr;
    uint32_t m_width = 0, m_height = 0;
    bool m_vsync = true;
    std::string m_gpuName;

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
    UINT m_rtvStride = 0, m_srvStride = 0;
    UINT m_nextImGuiSrv = SrvImGuiFirst;

    ComPtr<ID3D12Resource> m_depth, m_scene, m_history[2];
    int m_historyWrite = 0;
    bool m_historyValid = false;

    ComPtr<ID3D12RootSignature> m_groundRootSig, m_resolveRootSig;
    ComPtr<ID3D12PipelineState> m_groundPso, m_resolvePso, m_wirePso;

    ComPtr<ID3D12Resource> m_texture, m_lutBuffer, m_constants, m_features;
    uint8_t* m_constantsPtr = nullptr;
    uint8_t* m_featuresPtr = nullptr;

    static constexpr UINT kQueries = 4;
    ComPtr<ID3D12QueryHeap> m_queryHeap;
    ComPtr<ID3D12Resource> m_queryReadback;
    UINT64 m_timestampFreq = 1;
    bool m_queryValid[kFrameCount] = {};
    double m_lastMs[3] = {}, m_smoothMs[3] = {};

    ComPtr<ID3D12Resource> m_captureReadback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_captureFootprint = {};

    SourceImage m_source;
    std::string m_sourceName;
    BakedTexture m_bakes[2];
    bool m_bakeValid[2] = {};
    bool m_bakedWangMatch = true; // the wangMatchPattern setting the Wang atlas was baked with
    int m_uploadedLayout = -1;
    double m_lastBakeMs = 0.0;
    char m_pathInput[512] = {};
    std::string m_loadError;

    Settings m_settings;
    int m_activePreset = 8; // "9 Everything" (no TAA)
    Camera m_camera;
    float m_moveSpeed = 8.0f;
    bool m_keys[256] = {};
    bool m_looking = false, m_draggingSplit = false;
    POINT m_lastMouse = {};
    uint32_t m_frameIndex = 0;
    Mat4 m_prevViewProj;
    float m_fps = 0.0f;

    bool m_pendingMeasureCurrent = false, m_pendingMeasureAll = false, m_pendingReload = false;
    std::vector<MeasureRow> m_measurements;

    fs::path m_textureDir;
    std::vector<LibraryTexture> m_library;
    int m_libraryIndex = -1; // -1 = procedural / command line
    bool m_showGui = true;   // H hides the panel, for an unobstructed view
};
