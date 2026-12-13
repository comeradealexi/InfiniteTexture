#pragma once
// Everything the GUI controls, the numbered technique presets and the camera presets.

#include <functional>
#include <vector>

#include "Math.h"
#include "ShaderShared.h"
#include "TextureBake.h"

// The values are shared with the shader (ShaderShared.h).
enum Method { MethodNaive = METHOD_NAIVE, MethodRandomCells = METHOD_RANDOM_CELLS, MethodHex = METHOD_HEX,
              MethodWang = METHOD_WANG };
enum Blend { BlendLinear = BLEND_LINEAR, BlendHistogram = BLEND_HISTOGRAM, BlendStochastic = BLEND_STOCHASTIC };
enum MacroMode { MacroOff = MACRO_OFF, MacroProcedural = MACRO_NOISE, MacroSelf = MACRO_SELF };
enum View { ViewFinal = VIEW_FINAL, ViewRaw = VIEW_RAW, ViewHeight = VIEW_HEIGHT, ViewNormals = VIEW_NORMALS,
            ViewLandmarks = VIEW_LANDMARKS, ViewCellBorders = VIEW_CELL_BORDERS, ViewUV = VIEW_UV,
            ViewWireframe = VIEW_WIREFRAME };
enum ParallaxMode { ParallaxExact = PARALLAX_EXACT, ParallaxCached = PARALLAX_CACHED,
                    ParallaxDominant = PARALLAX_DOMINANT };

// GUI names, in enum order.
inline const char* const kMethodNames[] = {"Naive repeat", "Random cells (offset+rotation)", "Hex tiling (3 samples)",
                                           "Wang tiles (needs Wang atlas)"};
inline const char* const kBlendNames[] = {"Linear colour blend", "Histogram-preserving (Gaussian)",
                                          "Stochastic single tap (TAA)"};
inline const char* const kMacroNames[] = {"Off", "Procedural noise", "Self (texture at coarse scale)"};
inline const char* const kViewNames[] = {"Final", "Raw stored Gaussian data", "Height / priority (alpha)", "Normals",
                                         "Landmark highlight", "Cell borders", "UV (texture coordinate read)",
                                         "Wireframe"};
inline const char* const kLayoutNames[] = {"Original", "Wang corner tile atlas (16 tiles)"};
inline const char* const kParallaxNames[] = {"Exact (full blend per step)", "Cached cells (3 taps per step)",
                                             "Dominant sample (1 tap per step)"};

struct Settings
{
    // ---- Technique (what the presets change)
    int method = MethodHex;          // Method
    int blend = BlendHistogram;      // Blend: how the 3 hex samples are combined
    bool priority = true;            // let the alpha channel (features such as stones) win the hex blend
    float maxRotation = 180.0f;      // random rotation per cell within +-this many degrees (180 = any angle)
    bool flip180 = false;            // also turn cells by 180 degrees at random (keeps lines parallel)
    float cellDensity = 0.6f;        // cells per texture repeat: smaller cells hide more, but cut features more
    float sharpness = 6.0f;          // exponent on the blend weights: higher = narrower transitions
    float priorityStrength = 0.75f;  // how strongly priority overrides the geometric weights
    bool landmarks = false;          // landmark control: hide the texture's big unique features in most cells
    float landmarkKeep = 0.1f;       // fraction of cells that keep their landmarks
    float landmarkInfluence = 1.0f;  // scales the radius of the detected landmark regions
    bool bombing = false;            // scatter extra copies of the texture's own stones
    float bombProbability = 0.35f;   // chance of a stone per bombing cell
    float bombCell = 0.9f;           // bombing cell size in metres
    float bombScaleMin = 0.8f, bombScaleMax = 1.4f;
    int macro = MacroOff;            // MacroMode: large-scale variation layered on top
    float macroStrength = 1.0f;
    float selfMacroScale = 160.0f;   // metres per repeat when the texture is used as its own macro variation
    bool lighting = false;           // light the height (alpha) channel as a bump map
    bool parallax = false;           // parallax occlusion mapping on the height channel
    int parallaxMode = ParallaxCached; // ParallaxMode: what height the ray march evaluates per step
    float puddles = 0.0f;            // water level, 0..1 (fills the low parts of the height)
    float snow = 0.0f;               // snow cover, 0..1 (settles on high, flat parts)
    bool taa = false;                // temporal anti-aliasing: off unless turned on explicitly
    TextureLayout layout = TextureLayout::Original; // the Wang method needs the texture re-baked as an atlas
    bool wangMatchPattern = true;    // fit Wang tiles to a regular pattern's period, if the texture has one

    // ---- Scene and look (presets leave these alone)
    float tileSize = 4.0f;           // metres per texture repeat
    float sunAzimuth = 35.0f, sunElevation = 30.0f, sunIntensity = 1.6f; // degrees, degrees, multiplier
    float bumpHeight = 0.04f;        // metres of relief for lighting
    float parallaxDepth = 0.05f;     // metres of relief for parallax
    int parallaxSteps = 16;
    float parallaxDistance = 25.0f;  // parallax fades out by this distance (metres)
    float taaBlend = 0.1f;           // weight of the new frame in the TAA history
    float fogDensity = 0.0011f;
    int view = ViewFinal;            // View: final image or one of the debug views
    bool overlay = false;            // tint each cell and draw cell borders
    bool showTextures = false;       // show every GPU texture in use, on screen
    bool split = false;              // naive reference on the left of the split line
    float splitFrac = 0.5f;          // split line position, 0..1 of the window width
};

struct Preset
{
    const char* key;  // stable identifier, used for file names
    const char* name; // shown in the GUI
    const char* help;
    bool taa;         // a TAA mode: listed separately, and the only presets that turn TAA on
    std::function<void(Settings&)> apply;
};

// Turns every technique option off again (scene settings such as the sun or tile size are left alone).
// Rotation goes back to the default for the current texture.
void ResetTechnique(Settings& s, float textureMaxRotation, bool textureFlip180);

// The presets: first the ones without TAA (keys 1-9), then the TAA modes. Each starts from a reset state.
const std::vector<Preset>& Presets();
int FindPreset(const char* key); // index into Presets(), -1 if unknown

// Effects that only work with TAA (the stochastic blend) are never left on without it: TAA has to be enabled
// explicitly first, and turning TAA off falls back to the histogram-preserving blend.
void EnforceTaaRequirements(Settings& s);

struct CameraPreset
{
    const char* name;
    Vec3 pos;
    float yaw, pitch;
};
inline const CameraPreset kCameraPresets[] = {
    {"Ground", {0.0f, 1.7f, 0.0f}, 0.6f, -0.12f},
    {"Mid", {0.0f, 12.0f, 0.0f}, 0.6f, -0.45f},
    {"Aerial", {0.0f, 90.0f, 0.0f}, 0.6f, -0.62f},
    {"Top-down", {0.0f, 45.0f, 0.0f}, 0.0f, -1.5707f},
};
constexpr int kTopDown = 3;
