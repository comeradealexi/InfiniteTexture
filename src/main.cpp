// InfiniteTexture - a D3D12 testbed for making ONE texture tile across a huge plane without looking tiled.
//
// Usage:
//   InfiniteTexture.exe [image.png|jpg]       use your own (ideally tileable) texture instead of the procedural one
//   InfiniteTexture.exe --capture <dir>       render every preset to PNGs + GPU timings + repetition scores, exit
//   InfiniteTexture.exe --suite <dir>         repetition score of every preset on every texture in textures/
//   InfiniteTexture.exe --measure [image]     print the scores of every preset for one texture, exit
//
// Everything is controlled from the GUI panel; see README.md for the techniques.

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

#include "Demo.h"
#include "Helpers.h"
#include "TextureBake.h"

int wmain(int argc, wchar_t** argv)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    fs::path captureDir, suiteDir;
    bool measure = false;
    std::wstring imagePath;
    for (int i = 1; i < argc; ++i)
    {
        std::wstring a = argv[i];
        if (a == L"--capture" && i + 1 < argc)
            captureDir = argv[++i];
        else if (a == L"--suite" && i + 1 < argc)
            suiteDir = argv[++i];
        else if (a == L"--measure")
            measure = true;
        else
            imagePath = a;
    }

    SourceImage source;
    std::string sourceName = "procedural ground";
    if (!imagePath.empty())
    {
        std::string err;
        if (!LoadImageWIC(imagePath, source, err))
        {
            fprintf(stderr, "Failed to load %ls: %s\n", imagePath.c_str(), err.c_str());
            return 1;
        }
        sourceName = Narrow(fs::path(imagePath).filename().wstring());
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
    if (!demo.Init(std::move(source), sourceName, 1600, 900))
        return 1;
    if (!captureDir.empty())
        demo.RunCapture(captureDir);
    else if (!suiteDir.empty())
        demo.RunSuite(suiteDir);
    else if (measure)
        demo.RunMeasure();
    else
        demo.Run();
    demo.Shutdown();
    return 0;
}
