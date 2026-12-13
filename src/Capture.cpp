// Offline modes of the demo: screenshots, the objective repetition measurement, and the --capture / --suite
// batch runs that produce the images and numbers in README.md.

#include "Demo.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "Helpers.h"
#include "Metrics.h"
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

bool Demo::ReadCapture(std::vector<uint8_t>& rgba, uint32_t& pitch)
{
    WaitIdle();
    uint8_t* data = nullptr;
    pitch = m_captureFootprint.Footprint.RowPitch;
    D3D12_RANGE range = {0, SIZE_T(pitch) * m_height};
    if (FAILED(m_captureReadback->Map(0, &range, reinterpret_cast<void**>(&data))))
        return false;
    rgba.assign(data + m_captureFootprint.Offset, data + m_captureFootprint.Offset + size_t(pitch) * m_height);
    D3D12_RANGE none = {0, 0};
    m_captureReadback->Unmap(0, &none);
    return true;
}

bool Demo::SaveCapture(const fs::path& file)
{
    std::vector<uint8_t> rgba;
    uint32_t pitch = 0;
    return ReadCapture(rgba, pitch) && SavePngWIC(file.wstring(), m_width, m_height, rgba.data(), pitch);
}

void Demo::RenderFrames(int count)
{
    for (int i = 0; i < count; ++i)
        Render(false, false);
}

MeasureRow Demo::Measure(const char* name)
{
    MeasureRow row;
    row.name = name;
    const Settings saved = m_settings;
    const Camera savedCam = m_camera;
    const bool savedVsync = m_vsync;
    m_vsync = false;
    m_settings.split = false;
    m_settings.overlay = false;
    m_settings.view = ViewFinal;
    m_settings.fogDensity = 0.0f; // fog is not part of the texture
    ApplyCamera(kTopDown);
    // Keep the number of repeats in view constant (the default 45 m height sees ~23 repeats of a 4 m texture),
    // so scores are comparable between textures of different real-world size.
    m_camera.pos.y *= m_settings.tileSize / 4.0f;
    const Settings measured = m_settings;

    // Renders the current settings and reads the image back. The first frames warm up (and fill the TAA history).
    auto renderAndRead = [&](int frames, std::vector<uint8_t>& rgba, uint32_t& pitch) {
        m_historyValid = false;
        EnsureBake();
        for (int i = 0; i < frames; ++i)
            Render(false, false);
        Render(true, false);
        return ReadCapture(rgba, pitch);
    };

    // 1. The image itself: repetition, detail and GPU time.
    std::vector<double> ground;
    EnsureBake();
    for (int i = 0; i < 40; ++i)
    {
        Render(false, false);
        if (i >= 8)
            ground.push_back(m_lastMs[0]);
    }
    Render(true, false);
    std::vector<uint8_t> image, mask, reference;
    uint32_t pitch = 0;
    const int detailRadius = 4; // pixels: contrast at the scale of small features
    float detail = 0.0f;
    if (ReadCapture(image, pitch))
    {
        // The top-down camera looks straight down, so pixels map uniformly to metres on the ground.
        const float visibleHeight = 2.0f * m_camera.pos.y * std::tan(kFovY * 0.5f);
        const float metersPerPixel = visibleHeight / float(m_height);
        RepetitionResult r =
            MeasureRepetition(image.data(), m_width, m_height, pitch, metersPerPixel, 0.25f * m_settings.tileSize);
        row.score = r.score;
        row.lag = r.lagMeters;
        detail = MeasureDetail(image.data(), m_width, m_height, pitch, detailRadius);
    }
    std::sort(ground.begin(), ground.end());
    row.groundMs = ground.empty() ? 0.0f : float(ground[ground.size() / 2]);

    // 2. Where the cells meet: same view, cell-border mask instead of colour.
    m_settings.view = ViewCellBorders;
    m_settings.taa = false;
    uint32_t maskPitch = 0;
    if (!image.empty() && renderAndRead(2, mask, maskPitch) && maskPitch == pitch)
        row.border = MeasureSeams(image.data(), mask.data(), m_width, m_height, pitch);

    // 3. A naive render of the same texture with the same lighting and materials, as the detail reference.
    m_settings = measured;
    m_settings.method = MethodNaive;
    m_settings.layout = TextureLayout::Original;
    m_settings.landmarks = m_settings.bombing = false; // TAA stays as measured: it softens both images alike
    m_settings.macro = MacroOff;
    uint32_t refPitch = 0;
    if (detail > 0.0f && renderAndRead(2, reference, refPitch))
    {
        const float refDetail = MeasureDetail(reference.data(), m_width, m_height, refPitch, detailRadius);
        row.detail = refDetail > 0.0f ? detail / refDetail : 1.0f;
    }

    m_settings = saved;
    m_camera = savedCam;
    m_vsync = savedVsync;
    m_historyValid = false;
    EnsureBake();
    return row;
}

void Demo::MeasureAllPresets()
{
    const Settings saved = m_settings;
    const int savedPreset = m_activePreset;
    m_measurements.clear();
    for (int i = 0; i < int(Presets().size()); ++i)
    {
        ApplyPreset(i);
        m_measurements.push_back(Measure(Presets()[size_t(i)].name));
        const MeasureRow& r = m_measurements.back();
        printf("  %-22s repetition %.3f (lag %.1f m)  seams %.2f  detail %.2f  ground %.3f ms\n", r.name.c_str(),
               r.score, r.lag, r.border, r.detail, r.groundMs);
    }
    m_settings = saved;
    m_activePreset = savedPreset;
    EnsureBake();
}

void Demo::RunMeasure()
{
    m_vsync = false;
    printf("Scores at the top-down camera, %ux%u, %s:\n", m_width, m_height, m_gpuName.c_str());
    MeasureAllPresets();

    // Parallax is the most expensive feature and costs most close to the ground, so time its modes there.
    printf("\nGround pass at the ground camera, preset 9 Everything:\n");
    const Settings saved = m_settings;
    const Camera savedCam = m_camera;
    // Two passes, only the second printed: the first one brings the GPU clocks up.
    for (int pass = 0; pass < 2; ++pass)
    for (int mode = -1; mode <= ParallaxDominant; ++mode)
    {
        ApplyPreset(FindPreset("09_everything"));
        m_settings.parallax = mode >= 0;
        m_settings.parallaxMode = std::max(mode, 0);
        ApplyCamera(0);
        EnsureBake();
        std::vector<double> ms;
        for (int i = 0; i < 200; ++i)
        {
            Render(false, false);
            if (i >= 20)
                ms.push_back(m_lastMs[0]);
        }
        std::sort(ms.begin(), ms.end());
        if (pass == 1)
            printf("  %-34s %.3f ms\n", mode < 0 ? "parallax off" : kParallaxNames[mode], ms[ms.size() / 2]);
    }
    m_settings = saved;
    m_camera = savedCam;
    WaitIdle();
}

void Demo::RunCapture(const fs::path& dir)
{
    fs::create_directories(dir);
    m_vsync = false;

    SavePngWIC((dir / "source.png").wstring(), m_source.width, m_source.height, m_source.rgba.data(),
               m_source.width * 4);
    for (int layout = 0; layout < 2; ++layout)
    {
        m_settings.layout = TextureLayout(layout);
        EnsureBake();
        const BakedTexture& b = m_bakes[layout];
        const std::string tag = layout == 0 ? "original" : "wang";
        std::vector<uint8_t> alpha(b.mips[0].size());
        for (size_t i = 0; i < alpha.size(); i += 4)
        {
            alpha[i] = alpha[i + 1] = alpha[i + 2] = b.mips[0][i + 3];
            alpha[i + 3] = 255;
        }
        std::vector<uint8_t> rgbOnly = b.mips[0];
        for (size_t i = 3; i < rgbOnly.size(); i += 4)
            rgbOnly[i] = 255;
        SavePngWIC((dir / ("baked_" + tag + "_gaussian_rgb.png")).wstring(), b.width, b.height, rgbOnly.data(),
                   b.width * 4);
        SavePngWIC((dir / ("baked_" + tag + "_priority_alpha.png")).wstring(), b.width, b.height, alpha.data(),
                   b.width * 4);
        // The baked texture decoded back to colour, to check the Wang atlas.
        std::vector<uint8_t> rgb(b.mips[0].size());
        for (size_t i = 0; i < rgb.size(); i += 4)
        {
            float p[3];
            for (int c = 0; c < 3; ++c)
                p[c] = b.lut[size_t(b.mips[0][i + c]) * 4 + c];
            for (int r = 0; r < 3; ++r)
            {
                float v = b.mean[r] + b.basis[r][0] * p[0] + b.basis[r][1] * p[1] + b.basis[r][2] * p[2];
                rgb[i + r] = uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
            rgb[i + 3] = 255;
        }
        SavePngWIC((dir / ("baked_" + tag + "_decoded.png")).wstring(), b.width, b.height, rgb.data(), b.width * 4);
    }

    struct Shot
    {
        std::string name;
        const char* preset; // Preset::key
        int camera;
        std::function<void(Settings&)> tweak;
    };
    std::vector<Shot> shots;
    for (const Preset& p : Presets())
    {
        shots.push_back({std::string(p.key) + "_mid", p.key, 1, nullptr});
        shots.push_back({std::string(p.key) + "_ground", p.key, 0, nullptr});
        shots.push_back({std::string(p.key) + "_aerial", p.key, 2, nullptr});
    }
    for (const char* key : {"01_naive", "02_randomcells", "05_priority", "08_wang", "09_everything"})
        shots.push_back({std::string("topdown_") + key, key, kTopDown, nullptr});
    auto view = [](int v) { return [v](Settings& s) { s.view = v; }; };
    shots.push_back({"borders_02_randomcells_topdown", "02_randomcells", kTopDown, view(ViewCellBorders)});
    shots.push_back({"borders_05_priority_topdown", "05_priority", kTopDown, view(ViewCellBorders)});
    shots.push_back({"overlay_05_priority_mid", "05_priority", 1, [](Settings& s) { s.overlay = true; }});
    shots.push_back({"overlay_08_wang_mid", "08_wang", 1, [](Settings& s) { s.overlay = true; }});
    shots.push_back({"overlay_09_bombs_ground", "09_everything", 0, [](Settings& s) { s.overlay = true; }});
    shots.push_back({"landmarks_off_topdown", "05_priority", kTopDown, view(ViewLandmarks)});
    shots.push_back({"landmarks_on_topdown", "05_priority", kTopDown,
                     [](Settings& s) { s.view = ViewLandmarks; s.landmarks = true; s.landmarkKeep = 0.0f; }});
    shots.push_back({"bombing_ground", "05_priority", 0, [](Settings& s) { s.bombing = true; }});
    shots.push_back({"view_height_09_ground", "09_everything", 0, view(ViewHeight)});
    shots.push_back({"view_normals_09_ground", "09_everything", 0, view(ViewNormals)});
    shots.push_back({"lighting_noparallax_ground", "09_everything", 0, [](Settings& s) { s.parallax = false; }});
    for (int mode : {ParallaxExact, ParallaxCached, ParallaxDominant})
    {
        static const char* names[] = {"exact", "cached", "dominant"};
        shots.push_back({std::string("parallax_") + names[mode] + "_ground", "09_everything", 0,
                         [mode](Settings& s) { s.parallaxMode = mode; }});
    }
    shots.push_back({"puddles_ground", "09_everything", 0, [](Settings& s) { s.puddles = 0.6f; }});
    shots.push_back({"puddles_mid", "09_everything", 1, [](Settings& s) { s.puddles = 0.6f; }});
    shots.push_back({"snow_ground", "09_everything", 0, [](Settings& s) { s.snow = 0.55f; }});
    shots.push_back({"snow_mid", "09_everything", 1, [](Settings& s) { s.snow = 0.55f; }});
    // TAA kept on, but with no accumulation: shows the raw single-sample dither the TAA mode resolves.
    shots.push_back({"stochastic_noaccum_ground", "t1_stochastic", 0, [](Settings& s) { s.taaBlend = 1.0f; }});
    shots.push_back({"split_09_aerial", "09_everything", 2, [](Settings& s) { s.split = true; }});
    for (const char* key : {"01_naive", "02_randomcells", "05_priority", "08_wang"}) // where each method reads
        shots.push_back({std::string("uv_") + key + "_mid", key, 1, view(ViewUV)});
    shots.push_back({"wireframe_09_ground", "09_everything", 0, view(ViewWireframe)});

    for (const Shot& shot : shots)
    {
        m_settings = Settings{}; // presets only reset technique settings; shots must not leak view/overlay
        ApplyPreset(FindPreset(shot.preset));
        if (shot.tweak)
            shot.tweak(m_settings);
        EnsureBake();
        ApplyCamera(shot.camera);
        RenderFrames(m_settings.taa ? 32 : 3);
        Render(true, false);
        fs::path file = dir / (shot.name + ".png");
        printf("  %s %s\n", SaveCapture(file) ? "wrote" : "FAILED", file.string().c_str());
    }

    printf("\nRepetition (top-down, %ux%u) and GPU time of the ground pass:\n", m_width, m_height);
    MeasureAllPresets();
    FILE* f = nullptr;
    fs::path report = dir / "measurements.txt";
    _wfopen_s(&f, report.c_str(), L"w");
    if (f)
    {
        fprintf(f, "Top-down camera, %ux%u, %s\n", m_width, m_height, m_gpuName.c_str());
        fprintf(f, "%-22s %10s %8s %7s %7s %10s\n", "preset", "repetition", "lag", "seams", "detail", "ground ms");
        for (const MeasureRow& r : m_measurements)
            fprintf(f, "%-22s %10.3f %6.1f m %7.2f %7.2f %10.3f\n", r.name.c_str(), r.score, r.lag, r.border, r.detail,
                    r.groundMs);
        fclose(f);
    }

    // The GUI itself, with the measurement table filled in.
    m_settings = Settings{};
    ApplyPreset(FindPreset("09_everything"));
    ApplyCamera(0);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 40; ++i)
    {
        if (i == 20)
            m_fps = 20.0f / std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawGui();
        ImGui::Render();
        Render(i == 39, true);
    }
    SaveCapture(dir / "gui.png");

    // The "textures in use" overlay on its own, over the ground view.
    m_settings.showTextures = true;
    for (int i = 0; i < 4; ++i)
    {
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawTextureOverlay();
        ImGui::Render();
        Render(i == 3, true);
    }
    SaveCapture(dir / "textures_in_use.png");
    m_settings.showTextures = false;
    WaitIdle();
}

// Every library texture x every preset: repetition score + GPU time, plus a few comparison shots per texture.
void Demo::RunSuite(const fs::path& dir)
{
    fs::create_directories(dir);
    m_vsync = false;
    if (std::none_of(m_library.begin(), m_library.end(), [](const LibraryTexture& t) { return !t.generated; }))
        fprintf(stderr, "No downloaded textures in %ls (run tools/fetch_textures.ps1): only the generated tests\n",
                m_textureDir.c_str());

    // What was measured: one line per texture, for the README tables.
    FILE* info = nullptr;
    _wfopen_s(&info, (dir / "textures.tsv").c_str(), L"w");
    if (info)
    {
        fprintf(info, "texture\tmetres\tauthor\tgenerated\tmax_rotation\tflip180\tnote\n");
        for (const LibraryTexture& t : m_library)
            fprintf(info, "%s\t%.2f\t%s\t%d\t%.0f\t%d\t%s\n", t.id.c_str(), t.metres, t.author.c_str(), int(t.generated),
                    t.maxRotation, int(t.flip180), t.note.c_str());
        fclose(info);
    }
    FILE* f = nullptr;
    _wfopen_s(&f, (dir / "suite.tsv").c_str(), L"w");
    if (f)
        fprintf(f, "texture\tmetres\tpreset\trepetition\tlag_m\tseams\tdetail\tground_ms\n");
    for (int t = 0; t < int(m_library.size()); ++t)
    {
        if (!SelectLibraryTexture(t))
            continue;
        const LibraryTexture& tex = m_library[size_t(t)];
        printf("\n%s (%.2f m per repeat)\n", tex.id.c_str(), tex.metres);
        const float tileSize = m_settings.tileSize;
        const bool limitedRotation = tex.maxRotation < 180.0f || tex.flip180;
        struct Shot
        {
            const char* name;
            const char* preset;
            int camera;
            std::function<void(Settings&)> tweak;
        };
        std::vector<Shot> shots = {
            {"naive_mid", "01_naive", 1, nullptr},
            {"priority_mid", "05_priority", 1, nullptr},
            {"naive_ground", "01_naive", 0, nullptr}, // close-ups: one per family of technique
            {"hex_ground", "04_hex_histogram", 0, nullptr},
            {"wang_ground", "08_wang", 0, nullptr},
            {"everything_ground", "09_everything", 0, nullptr},
            {"everything_mid", "09_everything", 1, nullptr},
            {"split_mid", "09_everything", 1, [](Settings& s) { s.split = true; }}, // naive left, everything right
        };
        m_settings.layout = TextureLayout::Original;
        EnsureBake();
        if (m_bakes[0].pattern.Found()) // a regular pattern: Wang tiles without matching it, for comparison
            shots.push_back({"wang_unmatched_ground", "08_wang", 0, [](Settings& s) { s.wangMatchPattern = false; }});
        if (limitedRotation) // what the texture's rotation limit is protecting against
            shots.push_back({"anyrotation_mid", "09_everything", 1, [](Settings& s) {
                                 s.maxRotation = 180.0f;
                                 s.flip180 = false;
                             }});
        for (const Shot& sh : shots)
        {
            m_settings = Settings{};
            m_settings.tileSize = tileSize;
            ApplyPreset(FindPreset(sh.preset));
            if (sh.tweak)
                sh.tweak(m_settings);
            EnsureBake();
            ApplyCamera(sh.camera);
            if (sh.camera != 0)
            {
                const float k = std::max(tileSize / 4.0f, 0.5f); // a similar number of repeats in view
                m_camera.pos.y *= k;
                m_settings.fogDensity /= k;
            }
            RenderFrames(m_settings.taa ? 32 : 3);
            Render(true, false);
            SaveCapture(dir / (tex.id + "_" + sh.name + ".png"));
        }
        m_settings = Settings{};
        m_settings.tileSize = tileSize;
        MeasureAllPresets();
        if (limitedRotation)
        {
            // Preset 9 again with no rotation at all and with free rotation, to compare with the texture's default.
            const struct
            {
                const char* name;
                float maxRotation;
                bool flip;
            } variants[] = {{"9 Everything, no rotation", 0.0f, false}, {"9 Everything, any rotation", 180.0f, false}};
            for (const auto& v : variants)
            {
                ApplyPreset(FindPreset("09_everything"));
                m_settings.maxRotation = v.maxRotation;
                m_settings.flip180 = v.flip;
                m_measurements.push_back(Measure(v.name));
                printf("  %-28s repetition %.3f\n", v.name, m_measurements.back().score);
            }
        }
        if (f)
            for (const MeasureRow& r : m_measurements)
                fprintf(f, "%s\t%.2f\t%s\t%.3f\t%.1f\t%.3f\t%.3f\t%.3f\n", tex.id.c_str(), tex.metres, r.name.c_str(),
                        r.score, r.lag, r.border, r.detail, r.groundMs);
    }
    if (f)
        fclose(f);
    WaitIdle();
}
