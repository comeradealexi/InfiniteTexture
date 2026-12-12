#pragma once
// The texture library: the optional suite downloaded by tools/fetch_textures.ps1 into textures/ (described by
// manifest.tsv), plus a few generated stress tests that are always available.

#include <filesystem>
#include <string>
#include <vector>

// One entry of textures/manifest.tsv (written by tools/fetch_textures.ps1).
struct LibraryTexture
{
    std::string id, file, author, note;
    float metres = 4.0f;       // real-world size of one repeat
    float maxRotation = 180.0f; // default random rotation per cell, degrees (180 = any angle)
    bool flip180 = false;       // default for random 180 degree turns
    bool generated = false;     // made by GenerateTestTexture(id) rather than loaded from 'file'
};

// textures/ next to the source tree (development) or next to the executable.
std::filesystem::path FindTextureDir();

// Reads manifest.tsv (tab separated: id, file, metres, author, note, rotation), skipping entries whose file is
// missing, then appends the generated stress tests.
std::vector<LibraryTexture> LoadLibrary(const std::filesystem::path& dir);

// The generated stress tests on their own (see GenerateTestTexture in TextureBake.h).
std::vector<LibraryTexture> GeneratedTextures();
