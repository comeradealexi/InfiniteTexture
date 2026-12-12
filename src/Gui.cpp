// The settings panel. Everything here only edits m_settings (and a few requests such as "measure now");
// Demo::Render turns the settings into shader constants.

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
} // namespace

void Demo::DrawGui()
{
    Settings& s = m_settings;
    const bool taaBefore = s.taa;
    const float scale = float(GetDpiForWindow(m_hwnd)) / 96.0f;
    ImGui::SetNextWindowPos(ImVec2(10 * scale, 10 * scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(430 * scale, float(m_height) - 20 * scale), ImGuiCond_FirstUseEver);
    ImGui::Begin("InfiniteTexture");

    ImGui::TextUnformatted(m_gpuName.c_str());
    ImGui::Text("%.0f fps   ground %.2f ms   resolve %.2f ms   UI %.2f ms", m_fps, m_smoothMs[0], m_smoothMs[1],
                m_smoothMs[2]);
    ImGui::Checkbox("VSync", &m_vsync);
    ImGui::Separator();

    // ---- presets: the regular ones first, then the TAA modes in a group of their own
    for (int group = 0; group < 2; ++group)
    {
        ImGui::TextUnformatted(group == 0 ? "Presets, no TAA (keys 1-9)" : "TAA modes (turn TAA on)");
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
    ImGui::Separator();

    // ---- source
    if (ImGui::CollapsingHeader("Source texture & offline bake", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Text("Source: %s (%ux%u)", m_sourceName.c_str(), m_source.width, m_source.height);
        const char* current = m_libraryIndex >= 0 ? m_library[size_t(m_libraryIndex)].id.c_str() : "Procedural ground";
        if (ImGui::BeginCombo("Library", current))
        {
            if (ImGui::Selectable("Procedural ground", m_libraryIndex < 0))
                SelectLibraryTexture(-1);
            for (int i = 0; i < int(m_library.size()); ++i)
            {
                char label[160];
                sprintf_s(label, "%s  (%.1f m)", m_library[size_t(i)].id.c_str(), m_library[size_t(i)].metres);
                if (ImGui::Selectable(label, m_libraryIndex == i))
                    SelectLibraryTexture(i);
                ImGui::SetItemTooltip("%s", m_library[size_t(i)].note.c_str());
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Rescan"))
        {
            m_library = LoadLibrary(m_textureDir);
            m_libraryIndex = -1;
        }
        if (std::none_of(m_library.begin(), m_library.end(), [](const LibraryTexture& t) { return !t.generated; }))
            ImGui::TextWrapped("Only the generated tests so far. Run tools/fetch_textures.ps1 to download the CC0 "
                               "test suite from polyhaven.com, then press Rescan.");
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
        if (!m_loadError.empty())
            ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Load failed: %s", m_loadError.c_str());

        int layout = int(s.layout);
        if (ImGui::Combo("Layout", &layout, kLayoutNames, IM_ARRAYSIZE(kLayoutNames)))
            s.layout = TextureLayout(layout);
        HelpMarker("Original: the texture as authored, Gaussianised.\nWang tile atlas: the same texture re-synthesised "
                   "offline into 16 edge-matching tiles packed 4x4. Still ONE texture of the same size.");
        if (m_uploadedLayout >= 0)
        {
            const BakedTexture& b = m_bakes[m_uploadedLayout];
            ImGui::TextDisabled("%ux%u RGBA8, %u mips | LUT %zu KB | %zu landmarks | %zu sprites | bake %.0f ms",
                                b.width, b.height, b.mipCount, b.lut.size() * sizeof(float) / 1024,
                                b.landmarks.size(), b.sprites.size(), m_lastBakeMs);
        }
    }

    // ---- tiling
    if (ImGui::CollapsingHeader("Tiling", ImGuiTreeNodeFlags_DefaultOpen))
    {
        if (ImGui::Combo("Method", &s.method, kMethodNames, IM_ARRAYSIZE(kMethodNames)) && s.method == MethodWang)
            s.layout = TextureLayout::WangAtlas;
        if (s.method == MethodWang && s.layout != TextureLayout::WangAtlas)
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Wang tiles need the Wang atlas layout.");
        if (s.method != MethodWang && s.layout == TextureLayout::WangAtlas)
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Note: sampling the Wang atlas as one texture.");
        ImGui::SliderFloat("Metres per repeat", &s.tileSize, 0.5f, 100.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
        if (s.method == MethodRandomCells || s.method == MethodHex)
        {
            ImGui::SliderFloat("Cell density", &s.cellDensity, 0.15f, 3.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            HelpMarker("Bigger cells keep large features intact; smaller cells break repetition faster but blend more.");
            ImGui::SliderFloat("Max rotation", &s.maxRotation, 0.0f, 180.0f, "up to %.0f deg");
            HelpMarker("Random rotation per cell, up to this angle (180 = any angle). Hugely effective against "
                       "repetition, but it also rotates baked lighting and directional patterns. Directional library "
                       "textures default to a small range.");
            ImGui::Checkbox("Random 180 degree flips", &s.flip180);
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
                        ImGui::SetItemTooltip("Needs TAA: enable it under Anti-aliasing first.");
                }
                ImGui::EndCombo();
            }
            if (s.blend != BlendStochastic)
            {
                ImGui::Checkbox("Priority weighting (alpha)", &s.priority);
                HelpMarker("Where hexes overlap, the texel that stands out more (stones) wins, like a height blend.");
            }
            ImGui::SliderFloat("Sharpness", &s.sharpness, 1.0f, 16.0f, "%.0f");
            if (s.priority && s.blend != BlendStochastic)
                ImGui::SliderFloat("Priority strength", &s.priorityStrength, 0.0f, 1.5f);
        }
    }

    // ---- landmarks
    if (ImGui::CollapsingHeader("Landmark control"))
    {
        const BakedTexture* b = m_uploadedLayout >= 0 ? &m_bakes[m_uploadedLayout] : nullptr;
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
        if (b)
            for (size_t i = 0; i < b->landmarks.size(); ++i)
                ImGui::BulletText("uv (%.2f, %.2f)  r %.3f  score %.1f", b->landmarks[i].u, b->landmarks[i].v,
                                  b->landmarks[i].radius, b->landmarks[i].score);
    }

    // ---- bombing
    if (ImGui::CollapsingHeader("Texture bombing"))
    {
        ImGui::TextWrapped("Scatters extra copies of the texture's own stones (detected offline as sprites) with "
                           "random position, rotation and scale, composited by height.");
        ImGui::Checkbox("Enable bombing", &s.bombing);
        ImGui::SliderFloat("Probability per cell", &s.bombProbability, 0.0f, 1.0f);
        ImGui::SliderFloat("Cell size", &s.bombCell, 0.4f, 3.0f, "%.2f m");
        ImGui::DragFloatRange2("Scale range", &s.bombScaleMin, &s.bombScaleMax, 0.01f, 0.3f, 2.5f, "%.2f", "%.2f");
    }

    // ---- macro
    if (ImGui::CollapsingHeader("Macro variation", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Combo("Source##macro", &s.macro, kMacroNames, IM_ARRAYSIZE(kMacroNames));
        HelpMarker("Applied in Gaussian space before the LUT, so it only ever produces colours the texture "
                   "already contains. 'Self' reads the texture itself at a huge scale from a coarse mip.");
        ImGui::SliderFloat("Strength", &s.macroStrength, 0.0f, 3.0f);
        if (s.macro == MacroSelf)
            ImGui::SliderFloat("Self scale", &s.selfMacroScale, 20.0f, 600.0f, "%.0f m per repeat");
    }

    // ---- lighting
    if (ImGui::CollapsingHeader("Height: lighting, parallax, materials", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::TextDisabled("All driven by the alpha (priority) channel used as height.");
        ImGui::Checkbox("Height-based lighting", &s.lighting);
        ImGui::SliderFloat("Sun azimuth", &s.sunAzimuth, 0.0f, 360.0f, "%.0f deg");
        ImGui::SliderFloat("Sun elevation", &s.sunElevation, 5.0f, 90.0f, "%.0f deg");
        ImGui::SliderFloat("Sun intensity", &s.sunIntensity, 0.0f, 4.0f);
        ImGui::SliderFloat("Bump height", &s.bumpHeight, 0.0f, 0.2f, "%.3f m");
        ImGui::Checkbox("Parallax occlusion mapping", &s.parallax);
        ImGui::SliderFloat("Parallax depth", &s.parallaxDepth, 0.0f, 0.2f, "%.3f m");
        ImGui::SliderInt("Parallax steps", &s.parallaxSteps, 4, 48);
        ImGui::Combo("Parallax height", &s.parallaxMode, kParallaxNames, IM_ARRAYSIZE(kParallaxNames));
        HelpMarker("What the ray march evaluates at each step (hex tiling only). Exact re-runs the whole blend; "
                   "Cached reuses the pixel's three cell transforms, nearly identical and much cheaper; Dominant "
                   "marches only the strongest sample, which is wrong where samples blend.");
        ImGui::SliderFloat("Parallax distance", &s.parallaxDistance, 5.0f, 100.0f, "%.0f m");
        ImGui::SliderFloat("Puddles", &s.puddles, 0.0f, 1.0f);
        ImGui::SliderFloat("Snow", &s.snow, 0.0f, 1.0f);
    }

    // ---- AA
    if (ImGui::CollapsingHeader("Anti-aliasing", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Checkbox("TAA (key T)", &s.taa);
        HelpMarker("Temporal anti-aliasing: off by default, and only the TAA modes turn it on. Everything else works "
                   "without it. The stochastic blend needs it and can only be selected while it is on; turning TAA "
                   "off switches that blend back to histogram-preserving.");
        if (s.taa)
            ImGui::SliderFloat("Current frame weight", &s.taaBlend, 0.03f, 1.0f);
    }

    // ---- view
    if (ImGui::CollapsingHeader("View & camera", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Combo("View (V)", &s.view, kViewNames, IM_ARRAYSIZE(kViewNames));
        ImGui::SliderFloat("Fog density", &s.fogDensity, 0.0f, 0.01f, "%.4f", ImGuiSliderFlags_Logarithmic);
        ImGui::Checkbox("Cell overlay (G)", &s.overlay);
        ImGui::SameLine();
        ImGui::Checkbox("Split vs naive (Tab)", &s.split);
        if (s.split)
            ImGui::SliderFloat("Split", &s.splitFrac, 0.0f, 1.0f);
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
        ImGui::TextDisabled("WASD/QE move, Shift fast, hold RMB to look, F5 reload shaders");
    }

    // ---- measurement
    if (ImGui::CollapsingHeader("Measure", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::TextWrapped("Renders the top-down view (camera height scaled with metres per repeat) and scores it:");
        ImGui::BulletText("Repetition: highest autocorrelation at a shift of a quarter repeat or more. ~1 = obvious "
                          "repeat, ~0 = none.");
        ImGui::BulletText("Seams: on the lines where cells meet, contrast across the line vs along it. ~1 = "
                          "invisible, above 1 = visible seams.");
        ImGui::BulletText("Detail: fine contrast vs a naive render. Below 1 = washed out.");
        if (ImGui::Button("Measure current"))
            m_pendingMeasureCurrent = true;
        ImGui::SameLine();
        if (ImGui::Button("Measure all presets"))
            m_pendingMeasureAll = true;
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

    ImGui::End();

    if (taaBefore != s.taa)
        m_historyValid = false;
}
