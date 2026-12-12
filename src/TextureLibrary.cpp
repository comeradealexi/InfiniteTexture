#include "TextureLibrary.h"

#include "Helpers.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace fs = std::filesystem;

fs::path FindTextureDir()
{
#ifdef TEXTURE_DIR
    fs::path dev = fs::path(TEXTURE_DIR);
    if (fs::exists(dev))
        return dev;
#endif
    return ExeDir() / "textures";
}

std::vector<LibraryTexture> LoadLibrary(const fs::path& dir)
{
    std::vector<LibraryTexture> out;
    FILE* f = nullptr;
    if (_wfopen_s(&f, (dir / "manifest.tsv").c_str(), L"rb") != 0 || !f)
        return out;
    char line[2048];
    while (fgets(line, sizeof(line), f))
    {
        std::string l = line;
        if (l.size() >= 3 && uint8_t(l[0]) == 0xEF) // UTF-8 BOM
            l = l.substr(3);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
            l.pop_back();
        if (l.empty() || l[0] == '#')
            continue;
        std::vector<std::string> cols;
        size_t start = 0;
        for (size_t tab; (tab = l.find('\t', start)) != std::string::npos; start = tab + 1)
            cols.push_back(l.substr(start, tab - start));
        cols.push_back(l.substr(start));
        if (cols.size() < 5 || !fs::exists(dir / cols[1]))
            continue;
        LibraryTexture t;
        t.id = cols[0];
        t.file = cols[1];
        t.metres = float(atof(cols[2].c_str()));
        t.author = cols[3];
        t.note = cols[4];
        t.directional = cols.size() > 5 && cols[5] == "yes";
        out.push_back(t);
    }
    fclose(f);
    return out;
}
