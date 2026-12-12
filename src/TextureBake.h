#pragma once
// Offline side of the demo: produce a source texture (procedural or loaded from disk) and "bake" it into the
// single GPU texture + small side data used by the ground shader.
//
// The rule we are working under: one texture in, one texture out. We are allowed to change what the texels mean
// and to carry a little extra non-texture data (a few KB of constants / LUTs), but not to add more textures.

#include <cstdint>
#include <string>
#include <vector>

struct SourceImage
{
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba; // RGBA8, sRGB encoded
};

// A tileable "rocky dirt" ground texture with a couple of deliberately recognisable landmarks
// (a dark stain and a pale boulder) so that repetition is easy to spot.
SourceImage GenerateProceduralGround(uint32_t size);

bool LoadImageWIC(const std::wstring& path, SourceImage& out, std::string& error);
bool SavePngWIC(const std::wstring& path, uint32_t width, uint32_t height, const uint8_t* rgba, uint32_t rowPitch);

struct BakedTexture
{
    static constexpr uint32_t kLutSize = 256;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipCount = 0;

    // The ONE texture we ship, RGBA8 with a full mip chain:
    //   rgb = the source colour, decorrelated with PCA and then each channel remapped by rank to a Gaussian
    //         distribution (mean 0.5, std-dev 1/6). Blending Gaussians keeps them Gaussian, which is what makes
    //         histogram-preserving blending possible.
    //   a   = "priority": a high-passed, rank-normalised luminance. Used to let prominent features (stones)
    //         win over background (dirt) where tiles overlap, instead of cross-fading.
    std::vector<std::vector<uint8_t>> mips;
    std::vector<uint32_t> mipWidths;
    std::vector<uint32_t> mipHeights;

    // Small side data (not a texture), uploaded as a structured buffer:
    //   inverse transform Gaussian -> decorrelated colour, one 256-entry LUT per mip level.
    //   Layout: lut[(mip * kLutSize + i) * 4 + channel], channel 3 unused.
    std::vector<float> lut;

    // Decorrelated -> sRGB: srgb = mean + basis * p  (basis[row][col], columns are principal axes).
    float basis[3][3] = {};
    float mean[3] = {};
};

BakedTexture BakeTexture(const SourceImage& src);
