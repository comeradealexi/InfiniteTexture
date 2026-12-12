// Offline modes of the demo: screenshots, the objective repetition measurement, and the --capture / --suite
// batch runs that produce the images and numbers in README.md.

#include "Demo.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "Helpers.h"
#include "Repetition.h"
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
    const float repeatScale = m_settings.tileSize / 4.0f;
    m_camera.pos.y *= repeatScale;
    EnsureBake();

    std::vector<double> ground;
    for (int i = 0; i < 40; ++i)
    {
        Render(false, false);
        if (i >= 8)
            ground.push_back(m_lastMs[0]);
    }
    Render(true, false);
    std::vector<uint8_t> rgba;
    uint32_t pitch = 0;
    if (ReadCapture(rgba, pitch))
    {
        // The top-down camera looks straight down, so pixels map uniformly to metres on the ground.
        const float visibleHeight = 2.0f * m_camera.pos.y * std::tan(kFovY * 0.5f);
        const float metersPerPixel = visibleHeight / float(m_height);
        RepetitionResult r =
            MeasureRepetition(rgba.data(), m_width, m_height, pitch, metersPerPixel, 0.25f * m_settings.tileSize);
        row.score = r.score;
        row.lag = r.lagMeters;
    }
    std::sort(ground.begin(), ground.end());
    row.groundMs = ground.empty() ? 0.0f : float(ground[ground.size() / 2]);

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
        printf("  %-22s repetition %.3f (lag %.1f m)  ground %.3f ms\n", m_measurements.back().name.c_str(),
               m_measurements.back().score, m_measurements.back().lag, m_measurements.back().groundMs);
    }
    m_settings = saved;
    m_activePreset = savedPreset;
    EnsureBake();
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
        int preset;
        int camera;
        std::function<void(Settings&)> tweak;
    };
    static const char* tags[] = {"01_naive",      "02_randomcells", "03_hex_linear", "04_hex_histogram",
                                 "05_priority",   "06_macro_noise", "07_macro_self", "08_wang",
                                 "09_stochastic", "10_everything"};
    std::vector<Shot> shots;
    for (int p = 0; p < int(Presets().size()); ++p)
    {
        shots.push_back({std::string(tags[p]) + "_mid", p, 1, nullptr});
        shots.push_back({std::string(tags[p]) + "_ground", p, 0, nullptr});
        shots.push_back({std::string(tags[p]) + "_aerial", p, 2, nullptr});
    }
    shots.push_back({"topdown_01_naive", 0, kTopDown, nullptr});
    shots.push_back({"topdown_05_priority", 4, kTopDown, nullptr});
    shots.push_back({"topdown_08_wang", 7, kTopDown, nullptr});
    shots.push_back({"topdown_10_everything", 9, kTopDown, nullptr});
    shots.push_back({"overlay_05_hex_mid", 4, 1, [](Settings& s) { s.overlay = true; }});
    shots.push_back({"overlay_08_wang_mid", 7, 1, [](Settings& s) { s.overlay = true; }});
    shots.push_back({"overlay_10_bombs_ground", 9, 0, [](Settings& s) { s.overlay = true; }});
    shots.push_back({"landmarks_off_topdown", 4, kTopDown, [](Settings& s) { s.view = ViewLandmarks; }});
    shots.push_back({"landmarks_on_topdown", 4, kTopDown,
                     [](Settings& s) { s.view = ViewLandmarks; s.landmarks = true; s.landmarkKeep = 0.0f; }});
    shots.push_back({"landmarks_on_final_aerial", 4, 2, [](Settings& s) { s.landmarks = true; s.landmarkKeep = 0.0f; }});
    shots.push_back({"bombing_ground", 4, 0, [](Settings& s) { s.bombing = true; }});
    shots.push_back({"view_height_10_ground", 9, 0, [](Settings& s) { s.view = ViewHeight; }});
    shots.push_back({"view_normals_10_ground", 9, 0, [](Settings& s) { s.view = ViewNormals; }});
    shots.push_back({"lighting_noparallax_ground", 9, 0, [](Settings& s) { s.parallax = false; }});
    shots.push_back({"puddles_ground", 9, 0, [](Settings& s) { s.puddles = 0.6f; }});
    shots.push_back({"puddles_mid", 9, 1, [](Settings& s) { s.puddles = 0.6f; }});
    shots.push_back({"snow_ground", 9, 0, [](Settings& s) { s.snow = 0.55f; }});
    shots.push_back({"snow_mid", 9, 1, [](Settings& s) { s.snow = 0.55f; }});
    shots.push_back({"stochastic_noTAA_ground", 8, 0, [](Settings& s) { s.taa = false; }});
    shots.push_back({"split_10_aerial", 9, 2, [](Settings& s) { s.split = true; }});

    for (const Shot& shot : shots)
    {
        m_settings = Settings{}; // presets only reset technique settings; shots must not leak view/overlay
        ApplyPreset(shot.preset);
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
        fprintf(f, "%-22s %10s %8s %10s\n", "preset", "repetition", "lag", "ground ms");
        for (const MeasureRow& r : m_measurements)
            fprintf(f, "%-22s %10.3f %6.1f m %10.3f\n", r.name.c_str(), r.score, r.lag, r.groundMs);
        fclose(f);
    }

    // The GUI itself, with the measurement table filled in.
    m_settings = Settings{};
    ApplyPreset(9);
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
    WaitIdle();
}

// Every library texture x every preset: repetition score + GPU time, plus a few comparison shots per texture.
void Demo::RunSuite(const fs::path& dir)
{
    fs::create_directories(dir);
    m_vsync = false;
    if (m_library.empty())
    {
        fprintf(stderr, "No texture library in %ls - run tools/fetch_textures.ps1 first\n", m_textureDir.c_str());
        return;
    }
    FILE* f = nullptr;
    _wfopen_s(&f, (dir / "suite.tsv").c_str(), L"w");
    if (f)
        fprintf(f, "texture\tmetres\tpreset\trepetition\tlag_m\tground_ms\n");
    for (int t = 0; t < int(m_library.size()); ++t)
    {
        if (!SelectLibraryTexture(t))
            continue;
        const LibraryTexture& tex = m_library[size_t(t)];
        printf("\n%s (%.2f m per repeat)\n", tex.id.c_str(), tex.metres);
        const float tileSize = m_settings.tileSize;
        struct Shot
        {
            const char* name;
            int preset;
            int camera;
            bool split;
        };
        const Shot shots[] = {
            {"naive_mid", 0, 1, false},
            {"priority_mid", 4, 1, false},
            {"everything_ground", 9, 0, false},
            {"everything_mid", 9, 1, false},
            {"split_mid", 9, 1, true}, // naive on the left, everything on the right
        };
        for (const Shot& sh : shots)
        {
            m_settings = Settings{};
            m_settings.tileSize = tileSize;
            ApplyPreset(sh.preset);
            m_settings.split = sh.split;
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
        if (f)
            for (const MeasureRow& r : m_measurements)
                fprintf(f, "%s\t%.2f\t%s\t%.3f\t%.1f\t%.3f\n", tex.id.c_str(), tex.metres, r.name.c_str(), r.score,
                        r.lag, r.groundMs);
    }
    if (f)
        fclose(f);
    WaitIdle();
}
