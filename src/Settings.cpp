#include "Settings.h"

#include <cstring>

void ResetTechnique(Settings& s, float textureMaxRotation, bool textureFlip180)
{
    const Settings d;
    s.method = d.method; s.blend = d.blend; s.priority = d.priority;
    s.maxRotation = textureMaxRotation; s.flip180 = textureFlip180;
    s.cellDensity = d.cellDensity; s.sharpness = d.sharpness; s.priorityStrength = d.priorityStrength;
    s.landmarks = false; s.landmarkKeep = d.landmarkKeep; s.landmarkInfluence = d.landmarkInfluence;
    s.bombing = false; s.macro = MacroOff; s.macroStrength = d.macroStrength;
    s.lighting = false; s.parallax = false; s.puddles = 0.0f; s.snow = 0.0f; s.taa = false;
    s.layout = TextureLayout::Original;
}

namespace
{
void Everything(Settings& s)
{
    s.macro = MacroSelf; s.landmarks = true; s.bombing = true; s.lighting = true; s.parallax = true;
}
} // namespace

const std::vector<Preset>& Presets()
{
    static const std::vector<Preset> presets = {
        {"01_naive", "1 Naive", "Plain repeat.", false, [](Settings& s) { s.method = MethodNaive; }},
        {"02_randomcells", "2 Random cells", "Random offset+rotation per square cell: repetition gone, seams everywhere.",
         false, [](Settings& s) { s.method = MethodRandomCells; }},
        {"03_hex_linear", "3 Hex linear", "Hex tiling with a plain colour cross-fade: no seams, washed-out ghosting.",
         false, [](Settings& s) { s.blend = BlendLinear; s.priority = false; }},
        {"04_hex_histogram", "4 Hex histogram", "Blend in Gaussian space with variance correction: contrast preserved.",
         false, [](Settings& s) { s.priority = false; }},
        {"05_priority", "5 + Priority", "Alpha channel used as blend priority: stones win over dirt.", false,
         [](Settings&) {}},
        {"06_macro_noise", "6 + Macro (noise)", "Low-frequency procedural variation applied in Gaussian space.", false,
         [](Settings& s) { s.macro = MacroProcedural; }},
        {"07_macro_self", "7 + Macro (self)", "Macro variation taken from the texture itself at a coarse scale - no noise.",
         false, [](Settings& s) { s.macro = MacroSelf; }},
        {"08_wang", "8 Wang tiles", "Texture re-baked as 16 corner-matching tiles; one sample per pixel, no blending.",
         false, [](Settings& s) { s.method = MethodWang; s.layout = TextureLayout::WangAtlas; }},
        {"09_everything", "9 Everything", "Hex + priority + landmark control + bombing + self macro + lighting + parallax. No TAA.",
         false, Everything},
        {"t1_stochastic", "T1 Stochastic", "TAA mode. Hex tiling with ONE sample per pixel, chosen at random each frame "
         "and accumulated by TAA.", true,
         [](Settings& s) { s.taa = true; s.blend = BlendStochastic; s.priority = false; s.macro = MacroSelf; }},
        {"t2_everything", "T2 Everything + TAA", "TAA mode. Preset 9 with temporal anti-aliasing on top.", true,
         [](Settings& s) { Everything(s); s.taa = true; }},
    };
    return presets;
}

int FindPreset(const char* key)
{
    for (size_t i = 0; i < Presets().size(); ++i)
        if (std::strcmp(Presets()[i].key, key) == 0)
            return int(i);
    return -1;
}

void EnforceTaaRequirements(Settings& s)
{
    if (!s.taa && s.blend == BlendStochastic)
        s.blend = BlendHistogram;
}
