// ShaderShared.h - constant buffer layouts shared by the HLSL shaders and the C++ application.
//
// Compiled as HLSL (included by Ground.hlsl / Resolve.hlsl) and as C++ (included by the app), so the two sides
// can never disagree. Fields are grouped in fours so that the HLSL 16-byte packing rules and the C++ layout are
// identical: never let a float2/float3 straddle a 16-byte boundary.

#ifndef SHADER_SHARED_H
#define SHADER_SHARED_H

#ifdef __cplusplus
#include <cstdint>
namespace shader
{
using uint = uint32_t;
struct float2 { float x, y; };
struct float3 { float x, y, z; };
struct float4 { float x, y, z, w; };
struct uint4 { uint x, y, z, w; };
struct float4x4 { float m[4][4]; };
#define row_major
#endif

// Tiling methods, hex blend modes, macro sources and debug views (values of the fields below).
#define METHOD_NAIVE        0
#define METHOD_RANDOM_CELLS 1
#define METHOD_HEX          2
#define METHOD_WANG         3

#define BLEND_LINEAR        0
#define BLEND_HISTOGRAM     1
#define BLEND_STOCHASTIC    2

#define MACRO_OFF           0
#define MACRO_NOISE         1
#define MACRO_SELF          2

#define VIEW_FINAL          0
#define VIEW_RAW            1
#define VIEW_HEIGHT         2
#define VIEW_NORMALS        3
#define VIEW_LANDMARKS      4
#define VIEW_CELL_BORDERS   5 // white where cells / tiles meet; used by the seam metric
#define VIEW_UV             6 // the texture coordinate each pixel reads (after the tiling transform)
#define VIEW_WIREFRAME      7 // the final image dimmed, with the ground's triangles drawn on top

#define PARALLAX_EXACT      0 // re-evaluate the full blend at every ray-march step
#define PARALLAX_CACHED     1 // reuse the pixel's cell transforms along the ray: 3 taps per step
#define PARALLAX_DOMINANT   2 // march only the strongest sample: 1 tap per step

#define MAX_LANDMARKS       8
#define MAX_SPRITES         64
#define MAX_MIPS            16
#define WANG_TILES_PER_SIDE 4

// Per-frame constants for the ground pass (register b0).
struct GroundConstants
{
    row_major float4x4 viewProj; // jittered when TAA is on

    float3 cameraPos;
    float  groundHalfExtent;     // the quad spans +-this many metres

    float4 basisRow[3];          // decorrelated -> sRGB: xyz = row of the PCA basis, w = mean

    float3 fogColor;             // linear
    float  fogDensity;

    // Tiling
    float  tileSize;             // metres per texture repeat
    float  cellDensity;          // random cells / hexes per texture repeat (scaled by the grid's own factor)
    float  sharpness;            // exponent on the hex blend weights
    float  priorityStrength;     // how strongly the alpha channel wins the blend

    uint   method;               // METHOD_*
    uint   blend;                // BLEND_* (hex tiling only)
    uint   priority;             // priority-weighted hex blend on/off
    float  maxRotation;          // random rotation per cell is in [-maxRotation, maxRotation] radians (pi = any)

    // Landmark control and texture bombing
    uint   landmarks;            // on/off
    float  landmarkKeep;         // probability that a cell keeps its landmarks
    float  landmarkRadiusScale;  // scales the detected landmark radii
    uint   bombing;              // on/off

    float  bombProbability;      // per bombing cell
    float  bombCellSize;         // metres
    float  bombScaleMin;
    float  bombScaleMax;

    // Macro variation
    uint   macroMode;            // MACRO_*
    float  macroStrength;
    float  selfMacroScale;       // metres per repeat of the texture when read as macro variation
    float  invTextureWidth;      // 1 / texture width in texels (finite differences)

    // Height: lighting, parallax and materials
    float3 sunDir;
    float  sunIntensity;

    uint   lighting;             // on/off
    float  bumpHeight;           // metres of relief for the full 0..1 height range
    uint   parallax;             // on/off
    uint   parallaxMode;         // PARALLAX_*

    float  parallaxDepth;        // metres
    float  parallaxSteps;
    float  parallaxFadeDistance; // metres; parallax fades out towards this distance
    uint   flip180;              // add a random 180 degree turn per cell (keeps line directions)

    float  puddles;              // 0..1
    float  snow;                 // 0..1
    float  pad0;
    float  pad1;

    // Frame, debug
    float  frameIndex;
    float  noiseOffset;          // per-frame offset for stochastic choices (TAA)
    uint   mipCount;
    uint   view;                 // VIEW_*

    uint   overlay;              // cell overlay on/off
    uint   split;                // split screen on/off
    float  splitX;               // split position in pixels
    float  pad2;
};

// Data detected offline in the texture (register b1). Rewritten only when the texture is re-baked.
struct FeatureConstants
{
    float4 landmarks[MAX_LANDMARKS]; // xy centre (texture uv), z radius, w score
    float4 sprites[MAX_SPRITES];     // xy centre (texture uv), z radius, w area
    float4 mipStd[MAX_MIPS];         // standard deviation of the stored rgba at each mip
    uint4  wangTile[4];              // Wang corner code (0..15) -> tile index in the atlas, 4 per element
    uint   landmarkCount;
    uint   spriteCount;
    float2 wangTiles;                // Wang tiles per texture repeat along u and v: 4, or fitted to a regular pattern
};

// TAA resolve (register b0 of Resolve.hlsl).
struct ResolveConstants
{
    row_major float4x4 invViewProj;  // current frame, jittered
    row_major float4x4 prevViewProj; // previous frame, unjittered
    uint   taa;                      // 0 = plain copy
    float  currentWeight;            // blend factor of the new frame
    uint   historyValid;
    float  pad5;
    float2 viewportSize;
    float2 invViewportSize;
};

#ifdef __cplusplus
#undef row_major
} // namespace shader
static_assert(sizeof(shader::GroundConstants) % 16 == 0, "cbuffer size must be a multiple of 16 bytes");
static_assert(sizeof(shader::FeatureConstants) % 16 == 0, "cbuffer size must be a multiple of 16 bytes");
static_assert(sizeof(shader::ResolveConstants) % 16 == 0, "cbuffer size must be a multiple of 16 bytes");
#endif

#endif // SHADER_SHARED_H
