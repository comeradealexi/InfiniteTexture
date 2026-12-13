#pragma once
// Offline side of the demo: produce a source texture (procedural or loaded from disk) and "bake" it into the
// single GPU texture + small side data used by the ground shader.
//
// The rule we are working under: one texture in, one texture out. We are allowed to change what the texels mean
// (and even rearrange them, see the Wang atlas layout) and to carry a little extra non-texture data (a few KB of
// constants / LUTs / feature lists), but not to add more textures.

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

// Generated stress tests, each aimed at one weakness (see GeneratedTextures in TextureLibrary.cpp for the list):
// synthetic_red_dot, synthetic_arrows, synthetic_two_materials, synthetic_white_noise. Tileable. Returns an empty
// image for an unknown id.
SourceImage GenerateTestTexture(const std::string& id, uint32_t size);

bool LoadImageWIC(const std::wstring& path, SourceImage& out, std::string& error);
bool SavePngWIC(const std::wstring& path, uint32_t width, uint32_t height, const uint8_t* rgba, uint32_t rowPitch);

enum class TextureLayout
{
    Original,  // the source texture as-is (after the Gaussian transform)
    WangAtlas, // the source re-synthesised into 16 corner-matching Wang tiles packed 4x4 in the same texture
};

struct BakeOptions
{
    TextureLayout layout = TextureLayout::Original;
    uint32_t seed = 7;
    // Wang atlas only: if the texture is a regular pattern (tiles, grates, bricks), size the Wang tiles in whole
    // pattern periods and take their source regions only at whole periods, so the pattern continues across tiles.
    bool wangMatchPattern = true;
};

// A regular pattern found in the texture: its repeat period along each axis, in texels of the full-resolution
// texture (0 = no period along that axis), and how strongly the texture correlates with itself at that period
// (1 = an exact repeat).
struct PatternPeriod
{
    float period[2] = {0.0f, 0.0f};
    float strength[2] = {0.0f, 0.0f};
    bool Found() const { return period[0] > 0.0f || period[1] > 0.0f; }
};

// A circular region of the texture, in texture UV units.
struct TextureFeature
{
    float u = 0, v = 0, radius = 0, score = 0;
};

struct BakedTexture
{
    static constexpr uint32_t kLutSize = 256;
    static constexpr uint32_t kMaxLandmarks = 8;
    static constexpr uint32_t kMaxSprites = 64;
    static constexpr uint32_t kWangTilesPerSide = 4;

    TextureLayout layout = TextureLayout::Original;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipCount = 0;

    // The ONE texture we ship, RGBA8 with a full mip chain:
    //   rgb = the source colour, decorrelated with PCA and then each channel remapped by rank to a Gaussian
    //         distribution (mean 0.5, std-dev 1/6). Blending Gaussians keeps them Gaussian, which is what makes
    //         histogram-preserving blending possible.
    //   a   = "priority": a high-passed, rank-normalised luminance. Used as a blend priority (features win over
    //         background), as a height map for lighting / parallax / puddles / snow, and as a mask for bombing.
    std::vector<std::vector<uint8_t>> mips;
    std::vector<uint32_t> mipWidths;
    std::vector<uint32_t> mipHeights;

    // Small side data (not a texture), uploaded as a structured buffer:
    //   inverse transform Gaussian -> decorrelated colour, one 256-entry LUT per mip level.
    //   Layout: lut[(mip * kLutSize + i) * 4 + channel], channel 3 unused.
    std::vector<float> lut;

    // Standard deviation of the stored channels (rgb, a) at each mip, used to normalise coarse-mip samples.
    std::vector<float> mipStd; // [mip * 4 + channel]

    // Decorrelated -> sRGB: srgb = mean + basis * p  (basis[row][col], columns are principal axes).
    float basis[3][3] = {};
    float mean[3] = {};

    // Detected automatically from the texture content:
    //   landmarks = large, unusual regions the eye latches onto (the boulder, the stain, moss patches)
    //   sprites   = individual compact features (stones) that can be re-used for texture bombing
    std::vector<TextureFeature> landmarks;
    std::vector<TextureFeature> sprites;

    // Wang corner tiles: corner code (NW | NE<<1 | SW<<2 | SE<<3, one bit per corner colour) -> tile index in the
    // 4x4 atlas (row * 4 + column). Only meaningful for the Wang atlas layout.
    uint32_t wangTileForCorners[16] = {};
    // Size of one Wang tile in texture UV units, per axis: 1/4 normally; a whole number of pattern periods when the
    // tiles were matched to a regular pattern.
    float wangTileUv[2] = {0.25f, 0.25f};

    // Detected for every layout (shown in the GUI); used by the Wang atlas when BakeOptions::wangMatchPattern is on.
    PatternPeriod pattern;
};

// Finds the period of a regular pattern from the texture's autocorrelation along each axis. 'signal' is a
// high-passed luminance. Only periods that divide the texture an integer number of times are considered, since
// the texture tiles.
PatternPeriod DetectPatternPeriod(const std::vector<float>& signal, uint32_t w, uint32_t h);

BakedTexture BakeTexture(const SourceImage& src, const BakeOptions& options);
