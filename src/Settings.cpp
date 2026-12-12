#include "Settings.h"

void ResetTechnique(Settings& s)
{
    const Settings d;
    s.method = d.method; s.blend = d.blend; s.priority = d.priority; s.rotate = d.rotate;
    s.cellDensity = d.cellDensity; s.sharpness = d.sharpness; s.priorityStrength = d.priorityStrength;
    s.landmarks = false; s.landmarkKeep = d.landmarkKeep; s.landmarkInfluence = d.landmarkInfluence;
    s.bombing = false; s.macro = MacroOff; s.macroStrength = d.macroStrength;
    s.lighting = false; s.parallax = false; s.puddles = 0.0f; s.snow = 0.0f; s.taa = false;
    s.layout = TextureLayout::Original;
}

const std::vector<Preset>& Presets()
{
    static const std::vector<Preset> presets = {
        {"1 Naive", "Plain repeat every 4 m.", [](Settings& s) { s.method = MethodNaive; }},
        {"2 Random cells", "Random offset+rotation per square cell: repetition gone, seams everywhere.",
         [](Settings& s) { s.method = MethodRandomCells; }},
        {"3 Hex linear", "Hex tiling with a plain colour cross-fade: no seams, washed-out ghosting.",
         [](Settings& s) { s.blend = BlendLinear; s.priority = false; }},
        {"4 Hex histogram", "Blend in Gaussian space with variance correction: contrast preserved.",
         [](Settings& s) { s.priority = false; }},
        {"5 + Priority", "Alpha channel used as blend priority: stones win over dirt.", [](Settings&) {}},
        {"6 + Macro (noise)", "Low-frequency procedural variation applied in Gaussian space.",
         [](Settings& s) { s.macro = MacroProcedural; }},
        {"7 + Macro (self)", "Macro variation taken from the texture itself at a coarse scale - no noise.",
         [](Settings& s) { s.macro = MacroSelf; }},
        {"8 Wang tiles", "Texture re-baked as 16 edge-matching tiles; one sample per pixel, no blending.",
         [](Settings& s) { s.method = MethodWang; s.layout = TextureLayout::WangAtlas; }},
        {"9 Stochastic + TAA", "Hex tiling with ONE sample per pixel, chosen at random and accumulated by TAA.",
         [](Settings& s) { s.blend = BlendStochastic; s.priority = false; s.macro = MacroSelf; s.taa = true; }},
        {"10 Everything", "Hex + priority + landmark control + bombing + self macro + lighting + parallax + TAA.",
         [](Settings& s) {
             s.macro = MacroSelf; s.landmarks = true; s.bombing = true; s.lighting = true; s.parallax = true;
             s.taa = true;
         }},
    };
    return presets;
}
