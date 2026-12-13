// The settings panel. Everything here only edits m_settings (and a few requests such as "measure now");
// Demo::Render turns the settings into shader constants.
//
// Ordered by what a first-time user needs most: pick a texture, pick a preset, compare against the naive repeat,
// then the technique details, measurement, and finally the advanced and debugging options.

#include "Demo.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "Helpers.h"
#include "imgui.h"

namespace
{
void HelpMarker(const char* text)
{
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip())
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// A collapsing header whose label also says whether the feature is on, so collapsed sections still show the state.
bool StateHeader(const char* name, const char* state, const char* id, bool open = false)
{
    char label[160];
    sprintf_s(label, "%s  (%s)###%s", name, state, id);
    return ImGui::CollapsingHeader(label, open ? ImGuiTreeNodeFlags_DefaultOpen : 0);
}

void Warning(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.3f, 1.0f));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}
} // namespace

// Every keyboard shortcut, as listed in the panel (and in the README).
const ShortcutHelp kShortcuts[21] = {
    {"1 - 9", "presets 1-9 (no TAA)"},
    {"Shift+1, Shift+2", "TAA modes T1 and T2"},
    {"[  ]", "previous / next texture in the library"},
    {"Tab", "split screen: naive repeat on the left"},
    {"G", "cell overlay"},
    {"V", "cycle the view (final, raw, height, normals, landmarks, cell borders, UV, wireframe)"},
    {"I", "show every texture in use, on screen"},
    {"R", "cycle the rotation limit: any angle, 15 degrees, none"},
    {"F", "random 180 degree flips on / off"},
    {"L", "height-based lighting on / off"},
    {"P", "parallax occlusion mapping on / off"},
    {"K", "landmark control on / off"},
    {"B", "texture bombing on / off"},
    {"M", "cycle macro variation (off, noise, self)"},
    {"T", "TAA on / off"},
    {"Space", "measure the current settings"},
    {"F1 - F4", "cameras: ground, mid, aerial, top-down"},
    {"W A S D, Q E", "move (Shift faster, mouse wheel sets the speed); hold the right mouse button to look"},
    {"H", "hide / show this panel"},
    {"F5", "recompile the shaders"},
    {"Esc", "quit"},
};

void Demo::DrawGui()
{
    Settings& s = m_settings;
    const bool taaBefore = s.taa;
    const float scale = float(GetDpiForWindow(m_hwnd)) / 96.0f;
    ImGui::SetNextWindowPos(ImVec2(10 * scale, 10 * scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(470 * scale, float(m_height) - 20 * scale), ImGuiCond_FirstUseEver);
    ImGui::Begin("InfiniteTexture");
    ImGui::PushItemWidth(-185 * scale); // leaves room for the labels and their (?) markers

    ImGui::Text("%.0f fps   ground pass %.2f ms", m_fps, m_smoothMs[0]);
    ImGui::SameLine();
    ImGui::TextDisabled("  Keyboard shortcuts (?)");
    if (ImGui::BeginItemTooltip())
    {
        if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_SizingFixedFit))
        {
            for (const ShortcutHelp& k : kShortcuts)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(k.keys);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(k.action);
            }
            ImGui::EndTable();
        }
        ImGui::EndTooltip();
    }

    // ---- 1. which texture
    ImGui::SeparatorText("Texture");
    {
        const char* current = m_libraryIndex >= 0 ? m_library[size_t(m_libraryIndex)].id.c_str()
                                                   : (m_sourceName == "procedural ground" ? "Procedural ground"
                                                                                          : m_sourceName.c_str());
        ImGui::SetNextItemWidth(-60 * scale);
        if (ImGui::BeginCombo("##library", current, ImGuiComboFlags_HeightLarge))
        {
            if (ImGui::Selectable("Procedural ground", m_libraryIndex < 0))
                SelectLibraryTexture(-1);
            bool generatedHeader = false;
            for (int i = 0; i < int(m_library.size()); ++i)
            {
                const LibraryTexture& t = m_library[size_t(i)];
                if (t.generated && !generatedHeader)
                {
                    ImGui::SeparatorText("Generated stress tests");
                    generatedHeader = true;
                }
                char label[160];
                sprintf_s(label, "%s  (%.1f m)", t.id.c_str(), t.metres);
                if (ImGui::Selectable(label, m_libraryIndex == i))
                    SelectLibraryTexture(i);
                ImGui::SetItemTooltip("%s", t.note.c_str());
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::ArrowButton("##prev", ImGuiDir_Left))
            StepLibrary(-1);
        ImGui::SetItemTooltip("Previous texture ([)");
        ImGui::SameLine();
        if (ImGui::ArrowButton("##next", ImGuiDir_Right))
            StepLibrary(+1);
        ImGui::SetItemTooltip("Next texture (])");

        if (m_libraryIndex >= 0)
        {
            const LibraryTexture& t = m_library[size_t(m_libraryIndex)];
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.5f, 1.0f));
            ImGui::TextWrapped("%s", t.note.c_str());
            ImGui::PopStyleColor();
            if (t.generated)
                ImGui::TextDisabled("%s, %.2f m per repeat", t.author.c_str(), t.metres);
            else
                ImGui::TextDisabled("by %s, CC0 (polyhaven.com), %.2f m real-world size", t.author.c_str(), t.metres);
        }
        if (std::none_of(m_library.begin(), m_library.end(), [](const LibraryTexture& t) { return !t.generated; }))
            ImGui::TextDisabled("Run tools/fetch_textures.ps1 for 32 photographed textures, then Rescan (Advanced).");
        if (!m_loadError.empty())
            ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Load failed: %s", m_loadError.c_str());
    }

    // ---- 2. presets: the regular ones first, then the TAA modes in a group of their own
    ImGui::SeparatorText("Presets");
    for (int group = 0; group < 2; ++group)
    {
        ImGui::TextDisabled(group == 0 ? "No TAA (keys 1-9)" : "TAA modes: these turn TAA on (Shift+1, Shift+2)");
        const float avail = ImGui::GetContentRegionAvail().x;
        float x = 0.0f;
        bool first = true;
        for (int i = 0; i < int(Presets().size()); ++i)
        {
            const Preset& p = Presets()[size_t(i)];
            if (p.taa != (group == 1))
                continue;
            const float w = ImGui::CalcTextSize(p.name).x + ImGui::GetStyle().FramePadding.x * 2.0f;
            if (!first && x + w < avail)
                ImGui::SameLine();
            else
                x = 0.0f;
            first = false;
            x += w + ImGui::GetStyle().ItemSpacing.x;
            const bool active = m_activePreset == i;
            if (active)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
            if (ImGui::Button(p.name))
                ApplyPreset(i);
            if (active)
                ImGui::PopStyleColor();
            ImGui::SetItemTooltip("%s", p.help);
        }
    }
    if (m_activePreset >= 0)
        ImGui::TextWrapped("%s", Presets()[size_t(m_activePreset)].help);

    // ---- 3. how to look at it
    if (ImGui::CollapsingHeader("Compare and view", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Checkbox("Split vs naive (Tab)", &s.split);
        HelpMarker("Left of the line: the plain repeat. Right: the current settings. Drag with the left mouse button "
                   "to move the line.");
        ImGui::SameLine();
        ImGui::Checkbox("Cell overlay (G)", &s.overlay);
        HelpMarker("Tints each cell by its random transform and draws the cell borders; bombed stones show white.");
        ImGui::Combo("View (V)", &s.view, kViewNames, IM_ARRAYSIZE(kViewNames));
        HelpMarker("Final: the lit result. Raw: the stored Gaussian data after blending. Height: the alpha channel. "
                   "Normals: from the height. Landmarks: magenta where landmarks show, blue where suppressed. Cell "
                   "borders: where cells or tiles meet. UV: red = u and green = v of the texel each pixel reads "
                   "(the dominant sample where samples blend; the atlas position for Wang tiles). Wireframe: the "
                   "ground's triangles over the dimmed image: it is one quad, all detail comes from the pixel shader.");
        ImGui::Checkbox("Textures in use (I)", &s.showTextures);
        HelpMarker("Shows every texture the frame uses, on screen, alongside any view: the ONE baked texture (rgb and "
                   "alpha), its LUT, and the render targets.");
        for (int i = 0; i < int(std::size(kCameraPresets)); ++i)
        {
            if (i > 0)
                ImGui::SameLine();
            char label[64];
            sprintf_s(label, "%s (F%d)", kCameraPresets[i].name, i + 1);
            if (ImGui::Button(label))
                ApplyCamera(i);
        }
        ImGui::SliderFloat("Move speed", &m_moveSpeed, 0.5f, 500.0f, "%.1f m/s", ImGuiSliderFlags_Logarithmic);
        HelpMarker("WASD / QE to move, Shift is faster, the mouse wheel changes this speed. Hold the right mouse "
                   "button to look around.");
    }

    // ---- 4. the technique
    if (ImGui::CollapsingHeader("Tiling", ImGuiTreeNodeFlags_DefaultOpen))
    {
        if (ImGui::Combo("Method", &s.method, kMethodNames, IM_ARRAYSIZE(kMethodNames)))
            s.layout = s.method == MethodWang ? TextureLayout::WangAtlas : TextureLayout::Original;
        if (s.method == MethodWang && s.layout != TextureLayout::WangAtlas)
            Warning("Wang tiles need the Wang atlas layout (Advanced).");
        ImGui::SliderFloat("Metres per repeat", &s.tileSize, 0.5f, 100.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
        HelpMarker("Real-world size of one repeat of the texture. Library textures start at their real size.");
        if (s.method == MethodRandomCells || s.method == MethodHex)
        {
            ImGui::SliderFloat("Cell density", &s.cellDensity, 0.15f, 3.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            HelpMarker("Cells per repeat. Bigger cells keep large features intact; smaller cells break repetition "
                       "faster but blend more.");
            ImGui::SliderFloat("Max rotation (R)", &s.maxRotation, 0.0f, 180.0f, "up to %.0f deg");
            HelpMarker("Random rotation per cell, up to this angle (180 = any angle). Hugely effective against "
                       "repetition, but it also rotates baked lighting and directional patterns. Directional library "
                       "textures default to a small range.");
            ImGui::Checkbox("Random 180 degree flips (F)", &s.flip180);
            HelpMarker("Also turn cells by 180 degrees at random. Lines such as ripples or planks stay parallel; "
                       "baked shadows would point the other way.");
        }
        if (s.method == MethodHex)
        {
            // The stochastic blend only works with TAA, so it can only be chosen once TAA is on.
            if (ImGui::BeginCombo("Blend", kBlendNames[s.blend]))
            {
                for (int b = 0; b < int(std::size(kBlendNames)); ++b)
                {
                    const bool needsTaa = b == BlendStochastic && !s.taa;
                    ImGui::BeginDisabled(needsTaa);
                    if (ImGui::Selectable(kBlendNames[b], s.blend == b))
                        s.blend = b;
                    ImGui::EndDisabled();
                    if (needsTaa)
                        ImGui::SetItemTooltip("Needs TAA: turn it on first (T, or under Anti-aliasing).");
                }
                ImGui::EndCombo();
            }
            HelpMarker("How the three overlapping hex samples combine. Histogram-preserving keeps the texture's "
                       "contrast; a linear blend washes it out where cells overlap.");
            if (s.blend != BlendStochastic)
            {
                ImGui::Checkbox("Priority weighting", &s.priority);
                HelpMarker("Where hexes overlap, the texel that stands out more (stones) wins, like a height blend.");
                if (s.priority)
                    ImGui::SliderFloat("Priority strength", &s.priorityStrength, 0.0f, 1.5f);
            }
            ImGui::SliderFloat("Sharpness", &s.sharpness, 1.0f, 16.0f, "%.0f");
            HelpMarker("Higher = narrower transitions between cells.");
        }
        if (s.method == MethodWang)
        {
            ImGui::Checkbox("Match the pattern period", &s.wangMatchPattern);
            HelpMarker("For regular patterns (tiles, grates, mosaics): size the Wang tiles in whole pattern periods "
                       "and take their content only at whole periods, so the pattern carries on across tile "
                       "borders. Does nothing for textures without a regular pattern.");
            if (m_uploadedLayout == int(TextureLayout::WangAtlas))
            {
                const BakedTexture& b = m_bakes[m_uploadedLayout];
                if (!b.pattern.Found())
                    ImGui::TextDisabled("No regular pattern found: tiles are a quarter of the texture.");
                else
                {
                    auto axis = [&](int a) {
                        static char text[2][64];
                        if (b.pattern.period[a] > 0.0f)
                            sprintf_s(text[a], "%.0f texels (%.0f per repeat)", b.pattern.period[a],
                                      float(b.width) / b.pattern.period[a]);
                        else
                            sprintf_s(text[a], "none");
                        return text[a];
                    };
                    ImGui::TextDisabled("Pattern period: across %s, down %s", axis(0), axis(1));
                    ImGui::TextDisabled("Wang tile: %.3f x %.3f of the texture%s", b.wangTileUv[0], b.wangTileUv[1],
                                        s.wangMatchPattern ? "" : " (matching off)");
                }
            }
        }
    }

    // ---- 5. the optional techniques; their headers say whether they are on
    if (StateHeader("Landmark control (K)", s.landmarks ? "on" : "off", "landmarks"))
    {
        ImGui::TextWrapped("Landmarks are large, unusual regions found automatically offline. They are what the "
                           "eye latches onto, so their frequency is controlled explicitly.");
        ImGui::Checkbox("Enable landmark control", &s.landmarks);
        if (s.method != MethodHex)
            ImGui::TextDisabled("(applies to hex tiling)");
        ImGui::SliderFloat("Keep rate", &s.landmarkKeep, 0.0f, 1.0f, "%.2f");
        HelpMarker("Probability that a hex cell keeps the landmarks it shows. In the other cells the landmark "
                   "regions get ~zero blend weight, so the overlapping neighbour cells fill them in.");
        ImGui::SliderFloat("Mask radius", &s.landmarkInfluence, 0.5f, 2.0f, "%.2f x");
        if (ImGui::Button("Show landmarks"))
            s.view = ViewLandmarks;
        ImGui::SameLine();
        ImGui::TextDisabled("magenta = visible landmark, blue = suppressed");
    }

    const char* const macroState[] = {"off", "noise", "self"};
    if (StateHeader("Macro variation (M)", macroState[s.macro], "macro"))
    {
        ImGui::Combo("Source##macro", &s.macro, kMacroNames, IM_ARRAYSIZE(kMacroNames));
        HelpMarker("Large-scale variation, applied in Gaussian space before the LUT, so it only ever produces "
                   "colours the texture already contains. 'Self' reads the texture itself at a huge scale from a "
                   "coarse mip.");
        ImGui::SliderFloat("Strength", &s.macroStrength, 0.0f, 3.0f);
        if (s.macro == MacroSelf)
            ImGui::SliderFloat("Self scale", &s.selfMacroScale, 20.0f, 600.0f, "%.0f m per repeat");
    }

    if (StateHeader("Texture bombing (B)", s.bombing ? "on" : "off", "bombing"))
    {
        ImGui::TextWrapped("Scatters extra copies of the texture's own stones (detected offline as sprites) with "
                           "random position, rotation and scale, composited by height.");
        ImGui::Checkbox("Enable bombing", &s.bombing);
        ImGui::SliderFloat("Probability per cell", &s.bombProbability, 0.0f, 1.0f);
        ImGui::SliderFloat("Cell size", &s.bombCell, 0.4f, 3.0f, "%.2f m");
        ImGui::DragFloatRange2("Scale range", &s.bombScaleMin, &s.bombScaleMax, 0.01f, 0.3f, 2.5f, "%.2f", "%.2f");
    }

    char heightState[64];
    sprintf_s(heightState, "%s", s.lighting && s.parallax ? "lighting, parallax"
                                 : s.lighting           ? "lighting"
                                 : s.parallax           ? "parallax"
                                                        : "off");
    if (StateHeader("Height effects (L, P)", heightState, "height"))
    {
        ImGui::TextDisabled("All driven by the alpha (priority) channel used as height.");
        ImGui::Checkbox("Height-based lighting (L)", &s.lighting);
        if (s.lighting)
        {
            ImGui::SliderFloat("Sun azimuth", &s.sunAzimuth, 0.0f, 360.0f, "%.0f deg");
            ImGui::SliderFloat("Sun elevation", &s.sunElevation, 5.0f, 90.0f, "%.0f deg");
            ImGui::SliderFloat("Sun intensity", &s.sunIntensity, 0.0f, 4.0f);
            ImGui::SliderFloat("Bump height", &s.bumpHeight, 0.0f, 0.2f, "%.3f m");
        }
        ImGui::Checkbox("Parallax occlusion mapping (P)", &s.parallax);
        if (s.parallax)
        {
            ImGui::Combo("Parallax height", &s.parallaxMode, kParallaxNames, IM_ARRAYSIZE(kParallaxNames));
            HelpMarker("What the ray march evaluates at each step (hex tiling only). Exact re-runs the whole blend; "
                       "Cached reuses the pixel's three cell transforms, nearly identical and much cheaper; Dominant "
                       "marches only the strongest sample, which is wrong where samples blend.");
            ImGui::SliderFloat("Parallax depth", &s.parallaxDepth, 0.0f, 0.2f, "%.3f m");
            ImGui::SliderInt("Parallax steps", &s.parallaxSteps, 4, 48);
            ImGui::SliderFloat("Parallax distance", &s.parallaxDistance, 5.0f, 100.0f, "%.0f m");
        }
        ImGui::SliderFloat("Puddles", &s.puddles, 0.0f, 1.0f);
        ImGui::SliderFloat("Snow", &s.snow, 0.0f, 1.0f);
    }

    if (StateHeader("Anti-aliasing (T)", s.taa ? "TAA on" : "TAA off", "aa"))
    {
        ImGui::Checkbox("TAA", &s.taa);
        HelpMarker("Temporal anti-aliasing: off by default, and only the TAA modes turn it on. Everything else works "
                   "without it. The stochastic blend needs it and can only be selected while it is on; turning TAA "
                   "off switches that blend back to histogram-preserving.");
        if (s.taa)
            ImGui::SliderFloat("Current frame weight", &s.taaBlend, 0.03f, 1.0f);
    }

    // ---- 6. measurement; opens by itself when new results arrive
    static size_t shownMeasurements = 0;
    if (m_measurements.size() != shownMeasurements)
    {
        shownMeasurements = m_measurements.size();
        if (shownMeasurements > 0)
            ImGui::SetNextItemOpen(true);
    }
    if (ImGui::CollapsingHeader("Measure (Space)"))
    {
        ImGui::TextDisabled("Scores a top-down render of the current texture.");
        HelpMarker("Repetition: highest autocorrelation at a shift of a quarter repeat or more. ~1 = obvious repeat, "
                   "~0 = none.\n\nSeams: on the lines where cells meet, contrast across the line vs along it. ~1 = "
                   "invisible, above 1 = visible seams.\n\nDetail: fine contrast vs a naive render. Below 1 = "
                   "washed out.\n\nThe camera height scales with metres per repeat, so every texture is seen at "
                   "the same number of repeats.");
        if (ImGui::Button("Measure current"))
            m_pendingMeasureCurrent = true;
        ImGui::SameLine();
        if (ImGui::Button("Measure all presets"))
            m_pendingMeasureAll = true;
        ImGui::SameLine();
        if (ImGui::Button("Clear"))
            m_measurements.clear();
        if (!m_measurements.empty() &&
            ImGui::BeginTable("measure", 5,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Settings");
            ImGui::TableSetupColumn("Repetition");
            ImGui::TableSetupColumn("Seams");
            ImGui::TableSetupColumn("Detail");
            ImGui::TableSetupColumn("GPU ms");
            ImGui::TableHeadersRow();
            for (const MeasureRow& r : m_measurements)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(r.name.c_str());
                ImGui::TableNextColumn();
                // Green when good, red when bad.
                auto colour = [](float bad) {
                    const float t = std::clamp(bad, 0.0f, 1.0f);
                    return ImVec4(0.4f + 0.6f * t, 1.0f - 0.6f * t, 0.4f, 1.0f);
                };
                ImGui::TextColored(colour(r.score), "%.3f", r.score);
                ImGui::SetItemTooltip("at a lag of %.1f m", r.lag);
                ImGui::TableNextColumn();
                ImGui::TextColored(colour((r.border - 1.0f) * 2.0f), "%.2f", r.border);
                ImGui::TableNextColumn();
                ImGui::TextColored(colour(std::fabs(std::log2(std::max(r.detail, 1e-3f))) * 2.0f), "%.2f", r.detail);
                ImGui::TableNextColumn();
                ImGui::Text("%.3f", r.groundMs);
            }
            ImGui::EndTable();
        }
    }

    // ---- 7. everything else
    if (ImGui::CollapsingHeader("Advanced"))
    {
        ImGui::SeparatorText("Your own texture");
        ImGui::SetNextItemWidth(-80 * scale);
        ImGui::InputTextWithHint("##path", "path to a tileable .png/.jpg", m_pathInput, sizeof(m_pathInput));
        ImGui::SameLine();
        if (ImGui::Button("Load"))
        {
            SourceImage img;
            std::string err;
            const std::wstring path = Widen(m_pathInput);
            if (LoadImageWIC(path, img, err))
            {
                m_source = std::move(img);
                m_sourceName = Narrow(fs::path(path).filename().wstring());
                m_libraryIndex = -1;
                m_bakeValid[0] = m_bakeValid[1] = false;
                m_loadError.clear();
            }
            else
                m_loadError = err;
        }
        if (ImGui::Button("Rescan texture library"))
        {
            m_library = LoadLibrary(m_textureDir);
            m_libraryIndex = -1;
        }
        HelpMarker("Re-reads textures/manifest.tsv, for example after running tools/fetch_textures.ps1.");

        ImGui::SeparatorText("Baked texture");
        ImGui::Text("Source: %s (%ux%u)", m_sourceName.c_str(), m_source.width, m_source.height);
        int layout = int(s.layout);
        if (ImGui::Combo("Layout", &layout, kLayoutNames, IM_ARRAYSIZE(kLayoutNames)))
            s.layout = TextureLayout(layout);
        HelpMarker("Set by the tiling method. Original: the texture as authored, Gaussianised. Wang tile atlas: the "
                   "same texture re-synthesised offline into 16 corner-matching tiles packed 4x4, still ONE texture "
                   "of the same size. Choosing the atlas with another method shows the atlas itself.");
        if (m_uploadedLayout >= 0)
        {
            const BakedTexture& b = m_bakes[m_uploadedLayout];
            ImGui::TextDisabled("%ux%u RGBA8, %u mips | LUT %zu KB | %zu landmarks | %zu sprites | bake %.0f ms",
                                b.width, b.height, b.mipCount, b.lut.size() * sizeof(float) / 1024,
                                b.landmarks.size(), b.sprites.size(), m_lastBakeMs);
            if (b.pattern.Found())
                ImGui::TextDisabled("Regular pattern: period %.0f x %.0f texels (0 = none), strength %.2f / %.2f",
                                    b.pattern.period[0], b.pattern.period[1], b.pattern.strength[0],
                                    b.pattern.strength[1]);
            else
                ImGui::TextDisabled("No regular pattern detected.");
            if (ImGui::TreeNode("Landmarks found"))
            {
                for (size_t i = 0; i < b.landmarks.size(); ++i)
                    ImGui::BulletText("uv (%.2f, %.2f)  r %.3f  score %.1f", b.landmarks[i].u, b.landmarks[i].v,
                                      b.landmarks[i].radius, b.landmarks[i].score);
                ImGui::TreePop();
            }
        }

        ImGui::SeparatorText("Display");
        ImGui::SliderFloat("Fog density", &s.fogDensity, 0.0f, 0.01f, "%.4f", ImGuiSliderFlags_Logarithmic);
        if (s.split)
            ImGui::SliderFloat("Split position", &s.splitFrac, 0.0f, 1.0f);
        ImGui::Checkbox("VSync", &m_vsync);
        ImGui::SameLine();
        if (ImGui::Button("Reload shaders (F5)"))
            m_pendingReload = true;
        ImGui::TextDisabled("%s", m_gpuName.c_str());
        ImGui::TextDisabled("GPU: ground %.2f ms, TAA resolve %.2f ms, UI %.2f ms", m_smoothMs[0], m_smoothMs[1],
                            m_smoothMs[2]);
    }

    ImGui::PopItemWidth();
    ImGui::End();

    if (taaBefore != s.taa)
        m_historyValid = false;
}

// Every texture the frame touches, drawn on screen. The ground pass reads ONE texture (rgb and alpha shown
// separately) plus the LUT buffer; everything else is a render target of the frame itself.
void Demo::DrawTextureOverlay()
{
    Settings& s = m_settings;
    if (!s.showTextures || m_uploadedLayout < 0)
        return;
    const BakedTexture& b = m_bakes[m_uploadedLayout];
    const float scale = float(GetDpiForWindow(m_hwnd)) / 96.0f;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 10 * scale, vp->WorkPos.y + vp->WorkSize.y - 10 * scale),
                            ImGuiCond_Always, ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.85f);
    if (!ImGui::Begin("Textures in use (I)", &s.showTextures,
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::End();
        return;
    }

    auto handle = [&](UINT slot) {
        D3D12_GPU_DESCRIPTOR_HANDLE h = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(slot) * m_srvStride;
        return ImTextureID(h.ptr);
    };
    auto megabytes = [](double bytes) { return bytes / (1024.0 * 1024.0); };
    size_t bakedBytes = 0;
    for (const auto& m : b.mips)
        bakedBytes += m.size();
    const size_t lutBytes = b.lut.size() * sizeof(float);
    const double targetBytes = double(m_width) * m_height;

    const float side = 150.0f * scale;                                      // square thumbnails
    const ImVec2 wide(side * 16.0f / 10.0f, side * 16.0f / 10.0f * float(m_height) / float(m_width)); // screen-shaped
    auto caption = [](const char* title, const char* detail, float width) {
        ImGui::TextUnformatted(title);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextDisabled("%s", detail);
        ImGui::PopTextWrapPos();
    };
    char detail[256];

    ImGui::TextUnformatted("Read by the ground pass: one texture and one small buffer");
    if (ImGui::BeginTable("inputs", 3, ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableNextColumn();
        ImGui::Image(handle(SrvDebugBakedRgb), ImVec2(side, side));
        sprintf_s(detail, "%ux%u RGBA8, %u mips, %.1f MB in all. Decorrelated colour, Gaussianised%s.", b.width,
                  b.height, b.mipCount, megabytes(double(bakedBytes)),
                  b.layout == TextureLayout::WangAtlas ? "; laid out as the 16-tile Wang atlas" : "");
        caption("The texture: rgb", detail, side);

        ImGui::TableNextColumn();
        ImGui::Image(handle(SrvDebugBakedAlpha), ImVec2(side, side));
        caption("The texture: alpha", "The same texture's 4th channel: priority, also used as height.", side);

        // The LUT is a buffer, not a texture: draw its curves (mip 0) instead.
        ImGui::TableNextColumn();
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, ImVec2(p0.x + side, p0.y + side), IM_COL32(20, 20, 24, 255));
        float lo = 1e9f, hi = -1e9f;
        for (uint32_t i = 0; i < BakedTexture::kLutSize; ++i)
            for (int c = 0; c < 3; ++c)
            {
                lo = std::min(lo, b.lut[i * 4 + c]);
                hi = std::max(hi, b.lut[i * 4 + c]);
            }
        const ImU32 colours[3] = {IM_COL32(255, 90, 90, 255), IM_COL32(90, 230, 90, 255), IM_COL32(110, 150, 255, 255)};
        for (int c = 0; c < 3; ++c)
        {
            ImVec2 pts[BakedTexture::kLutSize];
            for (uint32_t i = 0; i < BakedTexture::kLutSize; ++i)
                pts[i] = ImVec2(p0.x + side * float(i) / float(BakedTexture::kLutSize - 1),
                                p0.y + side * (1.0f - (b.lut[i * 4 + c] - lo) / std::max(hi - lo, 1e-6f)));
            dl->AddPolyline(pts, int(BakedTexture::kLutSize), colours[c], 0, 1.5f * scale);
        }
        ImGui::Dummy(ImVec2(side, side));
        sprintf_s(detail, "Buffer, %u entries x %u mips x float4, %.0f KB. Maps each stored channel back to "
                  "colour (mip 0 shown).", BakedTexture::kLutSize, b.mipCount, double(lutBytes) / 1024.0);
        caption("Inverse LUT", detail, side);
        ImGui::EndTable();
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Render targets of the frame");
    if (ImGui::BeginTable("targets", 3, ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableNextColumn();
        ImGui::Image(handle(SrvDebugScene), wide);
        sprintf_s(detail, "%dx%d RGBA16F, %.1f MB. Linear HDR, before the resolve (shown without conversion).",
                  m_width, m_height, megabytes(targetBytes * 8.0));
        caption("Scene colour", detail, wide.x);

        ImGui::TableNextColumn();
        ImGui::Image(handle(SrvDebugDepth), wide);
        sprintf_s(detail, "%dx%d D32, %.1f MB. Reversed Z stores near plane / distance, so anything a few metres "
                  "away is close to 0 and looks black.", m_width, m_height, megabytes(targetBytes * 4.0));
        caption("Depth", detail, wide.x);

        ImGui::TableNextColumn();
        ImGui::BeginDisabled(!s.taa);
        ImGui::Image(handle(SrvDebugHistory0 + m_historyWrite), wide);
        ImGui::EndDisabled();
        sprintf_s(detail, "2 x %dx%d RGBA16F, %.1f MB. Written every frame, read only with TAA%s.", m_width,
                  m_height, megabytes(targetBytes * 16.0), s.taa ? "" : " (off now)");
        caption("TAA history", detail, wide.x);
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Plus two small constant buffers (per-frame settings, detected features) and the swap chain.");
    ImGui::End();
}
