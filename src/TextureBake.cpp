#include "TextureBake.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace
{
// ------------------------------------------------------------------------------------------------ small helpers
struct F3
{
    float r, g, b;
};
F3 operator+(F3 a, F3 b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
F3 operator-(F3 a, F3 b) { return {a.r - b.r, a.g - b.g, a.b - b.b}; }
F3 operator*(F3 a, float s) { return {a.r * s, a.g * s, a.b * s}; }
F3 Lerp(F3 a, F3 b, float t) { return a + (b - a) * t; }

float Saturate(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
float Lerpf(float a, float b, float t) { return a + (b - a) * t; }
float Smoothstep(float e0, float e1, float x)
{
    float t = Saturate((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
float Dome(float e) { return std::sqrt(std::max(0.0f, 1.0f - e * e)); }

uint32_t Hash(uint32_t x)
{
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
uint32_t Hash3(int a, int b, uint32_t seed)
{
    return Hash(uint32_t(a) * 0x8da6b343U ^ Hash(uint32_t(b) * 0xd8163841U ^ Hash(seed + 0x9e3779b9U)));
}
float Rand01(uint32_t h) { return float(h >> 8) * (1.0f / 16777216.0f); }
int Wrap(int i, int p)
{
    int r = i % p;
    return r < 0 ? r + p : r;
}

// Periodic value noise on the unit square (period = lattice cells across the texture), so the result tiles.
float ValueNoise(float u, float v, int period, uint32_t seed)
{
    float x = u * period, y = v * period;
    int ix = int(std::floor(x)), iy = int(std::floor(y));
    float fx = x - ix, fy = y - iy;
    float sx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
    float sy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
    auto at = [&](int a, int b) { return Rand01(Hash3(Wrap(a, period), Wrap(b, period), seed)); };
    return Lerpf(Lerpf(at(ix, iy), at(ix + 1, iy), sx), Lerpf(at(ix, iy + 1), at(ix + 1, iy + 1), sx), sy);
}

float Fbm(float u, float v, int period, int octaves, uint32_t seed)
{
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    for (int o = 0; o < octaves; ++o)
    {
        sum += amp * ValueNoise(u, v, period << o, seed + o * 101);
        norm += amp;
        amp *= 0.5f;
    }
    return sum / norm;
}

struct VoronoiResult
{
    float f1, f2;
    int cx, cy;
};

// Periodic Voronoi: grid x grid jittered feature points that wrap around the texture.
VoronoiResult Voronoi(float u, float v, int grid, uint32_t seed, float jitter)
{
    float x = u * grid, y = v * grid;
    int ix = int(std::floor(x)), iy = int(std::floor(y));
    VoronoiResult r{1e9f, 1e9f, 0, 0};
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            int cx = ix + dx, cy = iy + dy;
            int wx = Wrap(cx, grid), wy = Wrap(cy, grid);
            uint32_t h = Hash3(wx, wy, seed);
            float px = cx + 0.5f + jitter * (Rand01(h) - 0.5f);
            float py = cy + 0.5f + jitter * (Rand01(Hash(h ^ 0x68bc21ebU)) - 0.5f);
            float d = std::hypot(x - px, y - py);
            if (d < r.f1)
            {
                r.f2 = r.f1;
                r.f1 = d;
                r.cx = wx;
                r.cy = wy;
            }
            else if (d < r.f2)
            {
                r.f2 = d;
            }
        }
    return r;
}

// All jittered feature points in the 5x5 cells around (u,v), so round "blobs" (stones) larger than a Voronoi cell
// are never clipped by cell borders. Returns the number written to out (always 25).
struct BlobHit
{
    float dist; // in cell units
    uint32_t h;
};
int GatherBlobs(float u, float v, int grid, uint32_t seed, float jitter, BlobHit* out)
{
    float x = u * grid, y = v * grid;
    int ix = int(std::floor(x)), iy = int(std::floor(y));
    int n = 0;
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
        {
            int cx = ix + dx, cy = iy + dy;
            uint32_t h = Hash3(Wrap(cx, grid), Wrap(cy, grid), seed);
            float px = cx + 0.5f + jitter * (Rand01(h) - 0.5f);
            float py = cy + 0.5f + jitter * (Rand01(Hash(h ^ 0x68bc21ebU)) - 0.5f);
            out[n++] = {std::hypot(x - px, y - py), h};
        }
    return n;
}

float WrapDist(float u, float v, float cu, float cv)
{
    float dx = u - cu, dy = v - cv;
    dx -= std::round(dx);
    dy -= std::round(dy);
    return std::hypot(dx, dy);
}

template <typename Fn> void ParallelRows(uint32_t rows, Fn&& fn)
{
    uint32_t workers = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < workers; ++t)
        threads.emplace_back([&, t] {
            for (uint32_t y = t; y < rows; y += workers)
                fn(y);
        });
    for (auto& th : threads)
        th.join();
}

// Acklam's rational approximation of the inverse standard normal CDF.
double InvNormalCdf(double p)
{
    static const double a[] = {-3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02,
                               1.383577518672690e+02,  -3.066479806614716e+01, 2.506628277459239e+00};
    static const double b[] = {-5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
                               6.680131188771972e+01,  -1.328068155288572e+01};
    static const double c[] = {-7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
                               -2.549732539343734e+00, 4.374664141464968e+00,  2.938163982698783e+00};
    static const double d[] = {7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00,
                               3.754408661907416e+00};
    const double plow = 0.02425, phigh = 1.0 - plow;
    if (p < plow)
    {
        double q = std::sqrt(-2.0 * std::log(p));
        return (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
               ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    if (p <= phigh)
    {
        double q = p - 0.5, r = q * q;
        return (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
               (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
    }
    double q = std::sqrt(-2.0 * std::log(1.0 - p));
    return -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
           ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
}

// Jacobi eigen-decomposition of a symmetric 3x3 matrix. Columns of v are eigenvectors.
void Jacobi3(double a[3][3], double v[3][3], double eig[3])
{
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            v[i][j] = i == j ? 1.0 : 0.0;

    for (int sweep = 0; sweep < 64; ++sweep)
    {
        double off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
        if (off < 1e-24)
            break;
        for (int p = 0; p < 2; ++p)
            for (int q = p + 1; q < 3; ++q)
            {
                if (std::fabs(a[p][q]) < 1e-30)
                    continue;
                double theta = (a[q][q] - a[p][p]) / (2.0 * a[p][q]);
                double t = (theta >= 0.0 ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0));
                double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
                for (int k = 0; k < 3; ++k)
                {
                    double akp = a[k][p], akq = a[k][q];
                    a[k][p] = c * akp - s * akq;
                    a[k][q] = s * akp + c * akq;
                }
                for (int k = 0; k < 3; ++k)
                {
                    double apk = a[p][k], aqk = a[q][k];
                    a[p][k] = c * apk - s * aqk;
                    a[q][k] = s * apk + c * aqk;
                }
                for (int k = 0; k < 3; ++k)
                {
                    double vkp = v[k][p], vkq = v[k][q];
                    v[k][p] = c * vkp - s * vkq;
                    v[k][q] = s * vkp + c * vkq;
                }
            }
    }
    for (int i = 0; i < 3; ++i)
        eig[i] = a[i][i];
}

// Separable box blur with wrap-around addressing (the texture tiles, so its neighbourhoods do too).
void BoxBlurWrap(std::vector<float>& img, int w, int h, int r)
{
    std::vector<float> tmp(img.size());
    const float inv = 1.0f / float(2 * r + 1);
    for (int y = 0; y < h; ++y)
    {
        const float* row = &img[size_t(y) * w];
        float sum = 0.0f;
        for (int k = -r; k <= r; ++k)
            sum += row[Wrap(k, w)];
        for (int x = 0; x < w; ++x)
        {
            tmp[size_t(y) * w + x] = sum * inv;
            sum += row[Wrap(x + r + 1, w)] - row[Wrap(x - r, w)];
        }
    }
    for (int x = 0; x < w; ++x)
    {
        float sum = 0.0f;
        for (int k = -r; k <= r; ++k)
            sum += tmp[size_t(Wrap(k, h)) * w + x];
        for (int y = 0; y < h; ++y)
        {
            img[size_t(y) * w + x] = sum * inv;
            sum += tmp[size_t(Wrap(y + r + 1, h)) * w + x] - tmp[size_t(Wrap(y - r, h)) * w + x];
        }
    }
}

// Ranks values and returns, for each element, its quantile in (0,1). Ties are broken by a spatial hash so that
// flat regions become noise rather than scan-order gradients.
std::vector<double> Quantiles(const std::vector<float>& values)
{
    const size_t n = values.size();
    std::vector<uint32_t> idx(n);
    std::iota(idx.begin(), idx.end(), 0u);
    std::sort(idx.begin(), idx.end(), [&](uint32_t a, uint32_t b) {
        if (values[a] != values[b])
            return values[a] < values[b];
        return Hash(a) < Hash(b);
    });
    std::vector<double> q(n);
    for (size_t r = 0; r < n; ++r)
        q[idx[r]] = (double(r) + 0.5) / double(n);
    return q;
}

uint8_t Quantize(float v) { return uint8_t(std::lround(Saturate(v) * 255.0f)); }

// For one mip level and one channel: the monotone mapping from stored (Gaussian, 8-bit) values back to the
// decorrelated colour values that the box-filtered original has at this level. Built by matching ranks, so the
// decoded histogram at each mip equals the histogram of the properly filtered source at that mip.
void BuildLutChannel(const std::vector<uint8_t>& stored, const std::vector<float>& orig, size_t n, int channel,
                     float* lutLevel)
{
    std::vector<float> o(n);
    for (size_t i = 0; i < n; ++i)
        o[i] = orig[i * 3 + channel];
    std::sort(o.begin(), o.end());

    uint32_t count[256] = {};
    for (size_t i = 0; i < n; ++i)
        count[stored[i * 4 + channel]]++;

    float vals[256];
    bool has[256];
    size_t start = 0;
    for (int l = 0; l < 256; ++l)
    {
        has[l] = count[l] > 0;
        if (has[l])
        {
            double sum = 0.0;
            for (size_t i = start; i < start + count[l]; ++i)
                sum += o[i];
            vals[l] = float(sum / count[l]);
            start += count[l];
        }
    }
    // Fill unused levels by interpolation so the shader's linear LUT filtering is well behaved.
    for (int l = 0; l < 256; ++l)
    {
        if (has[l])
            continue;
        int p = l - 1, nx = l + 1;
        while (p >= 0 && !has[p])
            --p;
        while (nx < 256 && !has[nx])
            ++nx;
        if (p >= 0 && nx < 256)
            vals[l] = Lerpf(vals[p], vals[nx], float(l - p) / float(nx - p));
        else if (p >= 0)
            vals[l] = vals[p];
        else if (nx < 256)
            vals[l] = vals[nx];
        else
            vals[l] = 0.0f;
    }
    for (int l = 0; l < 256; ++l)
        lutLevel[l * 4 + channel] = vals[l];
}

template <int C> std::vector<float> Downsample(const std::vector<float>& src, uint32_t w, uint32_t h, uint32_t dw,
                                               uint32_t dh)
{
    std::vector<float> dst(size_t(dw) * dh * C);
    for (uint32_t y = 0; y < dh; ++y)
        for (uint32_t x = 0; x < dw; ++x)
        {
            uint32_t x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
            uint32_t y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
            for (int c = 0; c < C; ++c)
                dst[(size_t(y) * dw + x) * C + c] =
                    0.25f * (src[(size_t(y0) * w + x0) * C + c] + src[(size_t(y0) * w + x1) * C + c] +
                             src[(size_t(y1) * w + x0) * C + c] + src[(size_t(y1) * w + x1) * C + c]);
        }
    return dst;
}
} // namespace

// ==================================================================================================== generator
SourceImage GenerateProceduralGround(uint32_t size)
{
    SourceImage img;
    img.width = img.height = size;
    img.rgba.resize(size_t(size) * size * 4);

    const F3 dirtDark{0.20f, 0.15f, 0.11f}, dirtLight{0.45f, 0.35f, 0.24f};
    const F3 stoneA{0.56f, 0.54f, 0.50f}, stoneB{0.62f, 0.52f, 0.41f}, stoneC{0.33f, 0.32f, 0.31f};
    const F3 pebble{0.52f, 0.46f, 0.38f};
    const F3 moss{0.28f, 0.36f, 0.12f};
    const F3 boulderCol{0.82f, 0.78f, 0.70f};

    ParallelRows(size, [&](uint32_t y) {
        for (uint32_t x = 0; x < size; ++x)
        {
            const float u = (x + 0.5f) / size, v = (y + 0.5f) / size;

            // Dirt base.
            float broad = Fbm(u, v, 4, 5, 11);
            float grain = Fbm(u, v, 64, 3, 12);
            F3 col = Lerp(dirtDark, dirtLight, Smoothstep(0.3f, 0.7f, broad)) * (0.8f + 0.4f * grain);

            // Cracks.
            VoronoiResult cr = Voronoi(u + (Fbm(u, v, 8, 3, 13) - 0.5f) * 0.04f,
                                       v + (Fbm(u, v, 8, 3, 14) - 0.5f) * 0.04f, 6, 15, 0.9f);
            float crack = 1.0f - Smoothstep(0.0f, 0.06f, cr.f2 - cr.f1);
            col = col * (1.0f - 0.55f * crack);

            BlobHit hits[25];

            // Small pebbles.
            int nh = GatherBlobs(u, v, 40, 21, 0.7f, hits);
            for (int i = 0; i < nh; ++i)
            {
                uint32_t hs = Hash(hits[i].h ^ 22u);
                if (Rand01(hs) >= 0.45f)
                    continue;
                float r = 0.12f + 0.14f * Rand01(Hash(hs + 1));
                float e = hits[i].dist / r;
                if (e > 1.5f)
                    continue;
                float m = 1.0f - Smoothstep(0.8f, 1.0f, e);
                float ao = Smoothstep(1.0f, 1.5f, e);
                F3 pc = pebble * (0.75f + 0.5f * Rand01(Hash(hs + 2))) * (0.8f + 0.2f * Dome(e));
                col = Lerp(col * (0.7f + 0.3f * ao), pc, m);
            }

            // Stones, domain-warped so they are not perfect discs, painted back-to-front so overlaps look like
            // one stone resting on another. AO is non-directional so rotating the texture at runtime does not
            // reveal a baked light direction.
            float wu = u + (Fbm(u, v, 8, 3, 31) - 0.5f) * 0.05f;
            float wv = v + (Fbm(u, v, 8, 3, 32) - 0.5f) * 0.05f;
            nh = GatherBlobs(wu, wv, 9, 33, 0.6f, hits);
            std::sort(hits, hits + nh, [](const BlobHit& a, const BlobHit& b) {
                return Rand01(Hash(a.h + 3)) < Rand01(Hash(b.h + 3));
            });
            float stoneMask = 0.0f;
            for (int i = 0; i < nh; ++i)
            {
                uint32_t h = hits[i].h;
                if (Rand01(h ^ 0x51ed27u) >= 0.62f)
                    continue;
                float r = 0.24f + 0.18f * Rand01(Hash(h + 1));
                float e = hits[i].dist / r;
                if (e > 1.4f)
                    continue;
                float m = 1.0f - Smoothstep(0.88f, 1.0f, e);
                float ao = Smoothstep(1.0f, 1.4f, e);
                float t = Rand01(Hash(h + 2));
                F3 sc = t < 0.5f ? Lerp(stoneA, stoneB, t * 2.0f) : Lerp(stoneB, stoneC, (t - 0.5f) * 2.0f);
                float speck = ValueNoise(u, v, 256, 35);
                float vein = Fbm(wu, wv, 32, 3, 36);
                sc = sc * (0.65f + 0.35f * Dome(e)) * (0.88f + 0.24f * speck) * (0.9f + 0.2f * vein);
                col = Lerp(col * (0.55f + 0.45f * ao), sc, m);
                stoneMask = std::max(stoneMask, m);
            }

            // Moss.
            float mossN = Fbm(u, v, 4, 5, 41);
            float mossMask = Smoothstep(0.56f, 0.64f, mossN + 0.08f * (grain - 0.5f)) * (1.0f - 0.6f * stoneMask);
            col = Lerp(col, moss * (0.7f + 0.6f * grain), mossMask * 0.9f);

            // Landmarks: exactly the kind of unique feature that makes tiling jump out.
            float ds = WrapDist(u, v, 0.71f, 0.29f) + (Fbm(u, v, 16, 3, 51) - 0.5f) * 0.04f;
            float stain = 1.0f - Smoothstep(0.05f, 0.085f, ds);
            col = col * (1.0f - 0.6f * stain);

            float db = WrapDist(u, v, 0.26f, 0.69f) / 0.06f;
            float bm = 1.0f - Smoothstep(0.9f, 1.0f, db);
            float bao = Smoothstep(1.0f, 1.5f, db);
            F3 boulder = boulderCol * (0.7f + 0.3f * Dome(db)) * (0.92f + 0.16f * ValueNoise(u, v, 256, 52));
            col = Lerp(col * (0.5f + 0.5f * bao), boulder, bm);

            uint8_t* px = &img.rgba[(size_t(y) * size + x) * 4];
            px[0] = Quantize(col.r);
            px[1] = Quantize(col.g);
            px[2] = Quantize(col.b);
            px[3] = 255;
        }
    });
    return img;
}

// Generated stress tests. Each targets one weakness of the techniques; all of them tile.
SourceImage GenerateTestTexture(const std::string& id, uint32_t size)
{
    SourceImage img;
    // colour(u, v) for a texel centre, in sRGB.
    auto fill = [&](auto colour) {
        img.width = img.height = size;
        img.rgba.resize(size_t(size) * size * 4);
        ParallelRows(size, [&](uint32_t y) {
            for (uint32_t x = 0; x < size; ++x)
            {
                const F3 col = colour(x, y, (x + 0.5f) / size, (y + 0.5f) / size);
                uint8_t* px = &img.rgba[(size_t(y) * size + x) * 4];
                px[0] = Quantize(col.r);
                px[1] = Quantize(col.g);
                px[2] = Quantize(col.b);
                px[3] = 255;
            }
        });
    };

    if (id == "synthetic_red_dot")
    {
        // Grey noise with a single red dot: one perfect landmark, and nothing else to remember.
        fill([&](uint32_t, uint32_t, float u, float v) {
            const float g = 0.42f + 0.22f * (Fbm(u, v, 8, 6, 11) - 0.5f) + 0.06f * (ValueNoise(u, v, 512, 12) - 0.5f);
            const float dot = 1.0f - Smoothstep(0.026f, 0.030f, WrapDist(u, v, 0.31f, 0.62f));
            return Lerp(F3{g, g, g}, F3{0.80f, 0.08f, 0.06f}, dot);
        });
    }
    else if (id == "synthetic_arrows")
    {
        // Six yellow arrows, all pointing east (+u), on pale concrete-like noise.
        auto inArrow = [](float du, float dv, float length) {
            const float x = du / length, y = std::fabs(dv) / length; // arrow from x = -0.5 (tail) to 0.5 (tip)
            const bool shaft = x >= -0.5f && x <= 0.15f && y <= 0.07f;
            const bool head = x >= 0.15f && x <= 0.5f && y <= 0.22f * (0.5f - x) / 0.35f;
            return shaft || head;
        };
        fill([&](uint32_t, uint32_t, float u, float v) {
            const float g = 0.62f + 0.12f * (Fbm(u, v, 8, 6, 21) - 0.5f);
            F3 col{g, g * 0.98f, g * 0.94f};
            float cover = 0.0f; // 4x4 supersampling for clean edges
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx)
                {
                    const float su = u + (sx - 1.5f) / (4.0f * size), sv = v + (sy - 1.5f) / (4.0f * size);
                    bool hit = false;
                    for (int i = 0; i < 6 && !hit; ++i)
                    {
                        const float cu = (float(i % 3) + 0.5f) / 3.0f + 0.04f * (Rand01(Hash(uint32_t(i) * 2u + 1u)) - 0.5f);
                        const float cv = (float(i / 3) + 0.5f) / 2.0f + 0.08f * (Rand01(Hash(uint32_t(i) * 2u + 2u)) - 0.5f);
                        float du = su - cu, dv = sv - cv;
                        du -= std::round(du);
                        dv -= std::round(dv);
                        hit = inArrow(du, dv, 0.2f);
                    }
                    cover += hit ? 1.0f / 16.0f : 0.0f;
                }
            return Lerp(col, F3{0.88f, 0.70f, 0.10f}, cover);
        });
    }
    else if (id == "synthetic_two_materials")
    {
        // Grass on one half, sand on the other, split by a wavy boundary (two boundaries, so that it tiles).
        fill([&](uint32_t, uint32_t, float u, float v) {
            const float w = u + 0.06f * (Fbm(u, v, 4, 4, 31) - 0.5f);
            const float f = w - std::floor(w);
            const float sand = Smoothstep(0.24f, 0.26f, f) * (1.0f - Smoothstep(0.74f, 0.76f, f));
            const float blades = ValueNoise(u, v, 512, 32);
            const F3 grass = Lerp(F3{0.16f, 0.26f, 0.07f}, F3{0.36f, 0.50f, 0.16f},
                                  0.5f * Fbm(u, v, 16, 4, 33) + 0.5f * blades);
            const F3 sandCol = F3{0.70f, 0.60f, 0.44f} * (0.88f + 0.2f * Fbm(u, v, 32, 4, 34) + 0.06f * blades);
            return Lerp(grass, sandCol, sand);
        });
    }
    else if (id == "synthetic_white_noise")
    {
        // Every texel independent: no structure at all, so only an exact repeat correlates.
        fill([&](uint32_t x, uint32_t y, float, float) {
            const float g = Rand01(Hash3(int(x), int(y), 41));
            return F3{g, g, g};
        });
    }
    return img;
}

// ==================================================================================================== bake
namespace
{
float LutLookup(const float* lutLevel, int channel, float g)
{
    float f = Saturate(g) * 255.0f;
    int i0 = std::min(int(f), 255);
    int i1 = std::min(i0 + 1, 255);
    return Lerpf(lutLevel[i0 * 4 + channel], lutLevel[i1 * 4 + channel], f - float(i0));
}

// A 4x4 binary torus in which every 2x2 window is different. A window holds the four corner colours of one tile, so
// the 16 windows are exactly the 16 corner-colour combinations, and neighbouring tiles in the atlas share their
// corners: the atlas itself tiles (the corner-tile version of Wei 2004). Found by brute force over 2^16 grids.
bool FindCornerTorus(uint32_t& bits)
{
    auto at = [](uint32_t b, int x, int y) { return (b >> ((y & 3) * 4 + (x & 3))) & 1u; };
    for (bits = 0; bits < 65536u; ++bits)
    {
        uint32_t seen = 0;
        bool ok = true;
        for (int y = 0; y < 4 && ok; ++y)
            for (int x = 0; x < 4 && ok; ++x)
            {
                const uint32_t code = at(bits, x, y) | at(bits, x + 1, y) << 1 | at(bits, x, y + 1) << 2 |
                                      at(bits, x + 1, y + 1) << 3;
                ok = (seen & (1u << code)) == 0;
                seen |= 1u << code;
            }
        if (ok)
            return true;
    }
    return false;
}

// Re-synthesises the texture as 16 Wang *corner* tiles (Lagae & Dutre 2006): every tile corner has one of two
// colours, and a tile is chosen by its four corner colours. Compared with edge-coloured Wang tiles this avoids
// mismatches where four tiles meet, and an edge's content depends on BOTH its corner colours, so two edges only
// share content one time in four instead of one time in two. Less shared content means a weaker lattice.
//
// Each pixel blends nine source regions of the original texture:
//   - 4 corner regions, one per corner colour, shared by the four tiles around a lattice vertex;
//   - 4 edge regions, chosen by the colours of the edge's two corners, shared by the two tiles along that edge;
//   - 1 interior region, unique to the tile.
// Shared regions are addressed so that neighbouring tiles read source pixels that continue across the border.
// On every border, the weight of each source that is NOT shared across it is forced to zero, so the tiles match
// exactly. The regions are merged with a priority-weighted, variance-preserving blend (as in the shader), plus a
// little noise, so the transitions follow stone outlines instead of straight lines.
// Works in Gaussian space; decorrelated colour for the result comes from the original mip-0 LUT.
void BuildWangAtlas(std::vector<float>& stored, std::vector<float>& dec, uint32_t size, uint32_t level,
                    const float* lut, uint32_t seed, uint32_t tileForCorners[16])
{
    const int S = int(size);
    const int N = int(BakedTexture::kWangTilesPerSide);
    const int T = S / N;

    uint32_t torus = 0;
    FindCornerTorus(torus); // always exists for 4x4
    auto corner = [&](int x, int y) { return int((torus >> (Wrap(y, N) * N + Wrap(x, N))) & 1u); };
    for (int r = 0; r < N; ++r)
        for (int c = 0; c < N; ++c)
        {
            const int code = corner(c, r) | corner(c + 1, r) << 1 | corner(c, r + 1) << 2 | corner(c + 1, r + 1) << 3;
            tileForCorners[code] = uint32_t(r * N + c);
        }

    // Source origins: 2 corner colours, 4 horizontal-edge colour pairs, 4 vertical-edge pairs, one per interior.
    enum { kCorner = 0, kHorizontal = 2, kVertical = 6, kInterior = 10 };
    const int kSources = kInterior + N * N;
    std::vector<int> ox(kSources), oy(kSources);
    for (int i = 0; i < kSources; ++i)
    {
        // Chosen at full resolution so that every mip level uses the same source regions.
        ox[size_t(i)] = int(Rand01(Hash(seed * 977u + uint32_t(i) * 2u)) * float(S << level)) >> level;
        oy[size_t(i)] = int(Rand01(Hash(seed * 977u + uint32_t(i) * 2u + 1u)) * float(S << level)) >> level;
    }

    // Shared regions are kept small, so most of each tile is its own. They are at least 4 texels wide at every mip
    // level: any narrower and the content no longer continues across the border at that resolution, and distant
    // tiles show seams (measured with the seam score).
    const double minPx = 4.0;
    const double band = std::max(0.12 * T, minPx);    // how far the shared edge regions reach into a tile
    const double cornerR = std::max(0.10 * T, minPx); // radius of the shared corner regions
    const double priority = 4.0;                      // how strongly high-alpha features win the blend
    const double noiseAmt = 10.0;                     // how irregular the region outlines are
    auto fade = [](double d, double width) { return double(Smoothstep(0.0f, float(width), float(d))); };
    auto falloff = [&](double d, double width) { return 1.0 - fade(d, width); };

    // Pixels are grouped by their distance to the nearest border and to the nearest corner: the blend weights
    // depend on nothing else. The last edge-distance row is the middle of the tile, where only the interior
    // source contributes.
    const double binStep = std::max(1.0, band / 8.0);
    const int edgeBins = int(std::ceil(band / binStep)) + 1;
    const int cornerBins = int(std::ceil((cornerR + band) / binStep)) + 1;
    std::vector<int> group(size_t(S) * S);

    std::vector<float> outS(size_t(S) * S * 4), outD(size_t(S) * S * 3);
    ParallelRows(uint32_t(S), [&](uint32_t y) {
        for (int x = 0; x < S; ++x)
        {
            const int tr = int(y) / T, tc = x / T, ly = int(y) % T, lx = x % T;
            const int nw = corner(tc, tr), ne = corner(tc + 1, tr), sw = corner(tc, tr + 1), se = corner(tc + 1, tr + 1);
            const int src[9] = {kCorner + nw,         kCorner + ne,         kCorner + sw,
                                kCorner + se,         kHorizontal + nw * 2 + ne, kHorizontal + sw * 2 + se,
                                kVertical + nw * 2 + sw, kVertical + ne * 2 + se, kInterior + tr * N + tc};
            // Offset of the pixel from the point each source is anchored to (corner, edge or tile origin).
            const int offX[9] = {lx, lx - T, lx, lx - T, lx, lx, lx, lx - T, lx};
            const int offY[9] = {ly, ly, ly - T, ly - T, ly, ly - T, ly, ly, ly};

            // Distances to the tile's four borders and corners, in pixels.
            const double dn = ly + 0.5, ds = T - ly - 0.5, dw = lx + 0.5, de = T - lx - 0.5;
            const double cornerDist[4] = {std::hypot(dw, dn), std::hypot(de, dn), std::hypot(dw, ds), std::hypot(de, ds)};
            const double edgeDist[4] = {dn, ds, dw, de};

            double w[9];
            // Corners: fall off with distance from their corner; zero on the two borders they are not shared across.
            for (int k = 0; k < 4; ++k)
                w[k] = falloff(cornerDist[k], cornerR);
            w[0] *= fade(ds, band) * fade(de, band);
            w[1] *= fade(ds, band) * fade(dw, band);
            w[2] *= fade(dn, band) * fade(de, band);
            w[3] *= fade(dn, band) * fade(dw, band);
            // Edges: fall off with distance from their border, and towards the corners (zero on the side borders).
            for (int k = 0; k < 4; ++k)
                w[4 + k] = falloff(edgeDist[k], band);
            w[4] *= fade(std::min(dw, de), cornerR) * fade(ds, band);
            w[5] *= fade(std::min(dw, de), cornerR) * fade(dn, band);
            w[6] *= fade(std::min(dn, ds), cornerR) * fade(de, band);
            w[7] *= fade(std::min(dn, ds), cornerR) * fade(dw, band);
            // Interior: zero on every border.
            w[8] = fade(dn, band) * fade(ds, band) * fade(dw, band) * fade(de, band);

            double sum = 0.0;
            size_t idx[9];
            for (int k = 0; k < 9; ++k)
            {
                const int sx = Wrap(ox[size_t(src[k])] + offX[k], S), sy = Wrap(oy[size_t(src[k])] + offY[k], S);
                idx[k] = size_t(sy) * S + size_t(sx);
                // Priority (features win) plus noise, both read at the source texel. Tiles that share a source read
                // the same texel, so they agree on its weight; the noise makes the region outlines irregular.
                const double noise = Fbm((sx + 0.5f) / S, (sy + 0.5f) / S, 32, 2, seed + 7u) - 0.5;
                w[k] = w[k] * w[k] * std::exp2(priority * stored[idx[k] * 4 + 3] + noiseAmt * noise);
                sum += w[k];
            }
            double sum2 = 0.0;
            for (double& wk : w)
            {
                wk /= sum;
                sum2 += wk * wk;
            }
            const double norm = 1.0 / std::sqrt(sum2);
            const size_t o = size_t(y) * S + x;
            for (int c = 0; c < 3; ++c)
            {
                double g = 0.0;
                for (int k = 0; k < 9; ++k)
                    g += w[k] * (stored[idx[k] * 4 + c] - 0.5);
                outS[o * 4 + c] = float(0.5 + g * norm);
            }
            double a = 0.0;
            for (int k = 0; k < 9; ++k)
                a += w[k] * stored[idx[k] * 4 + 3];
            outS[o * 4 + 3] = float(a);

            const double edgeDistMin = std::min(std::min(dn, ds), std::min(dw, de));
            const double cornerDistMin = std::min(std::min(cornerDist[0], cornerDist[1]), std::min(cornerDist[2], cornerDist[3]));
            group[o] = std::min(int(edgeDistMin / binStep), edgeBins - 1) * cornerBins +
                       std::min(int(cornerDistMin / binStep), cornerBins - 1);
        }
    });

    // Where several sources overlap, the priority blend keeps whichever is brightest, so those zones come out
    // brighter and higher than the texture. In Wang tiles they always sit near the borders and would show up as
    // light strips along them. So every group is given the source's own mean and standard deviation, channel by
    // channel (the channels are Gaussian, so this restores their distribution). The group statistics are averaged
    // with the neighbouring groups first, so the correction changes smoothly across the tile. Both sides of a
    // border fall in the same group and are corrected the same way, so the tiles still match.
    const size_t groups = size_t(edgeBins) * cornerBins;
    std::vector<double> count(groups), sum(groups * 4), sum2(groups * 4);
    for (size_t i = 0; i < group.size(); ++i)
    {
        const size_t g = size_t(group[i]);
        count[g] += 1.0;
        for (int c = 0; c < 4; ++c)
        {
            sum[g * 4 + c] += outS[i * 4 + c];
            sum2[g * 4 + c] += double(outS[i * 4 + c]) * outS[i * 4 + c];
        }
    }
    double srcMean[4] = {}, srcStd[4] = {};
    for (int c = 0; c < 4; ++c)
    {
        double s1 = 0.0, s2 = 0.0;
        for (size_t i = 0; i < size_t(S) * S; ++i)
        {
            s1 += stored[i * 4 + c];
            s2 += double(stored[i * 4 + c]) * stored[i * 4 + c];
        }
        srcMean[c] = s1 / double(size_t(S) * S);
        srcStd[c] = std::sqrt(std::max(1e-12, s2 / double(size_t(S) * S) - srcMean[c] * srcMean[c]));
    }
    std::vector<float> scale(groups * 4, 1.0f), shift(groups * 4, 0.0f);
    for (int e = 0; e < edgeBins; ++e)
        for (int k = 0; k < cornerBins; ++k)
        {
            double n = 0.0, s1[4] = {}, s2[4] = {};
            for (int de = -1; de <= 1; ++de)
                for (int dk = -1; dk <= 1; ++dk)
                {
                    const int ee = e + de, kk = k + dk;
                    if (ee < 0 || ee >= edgeBins || kk < 0 || kk >= cornerBins)
                        continue;
                    const size_t g = size_t(ee) * cornerBins + kk;
                    n += count[g];
                    for (int c = 0; c < 4; ++c)
                    {
                        s1[c] += sum[g * 4 + c];
                        s2[c] += sum2[g * 4 + c];
                    }
                }
            if (n < 16.0)
                continue;
            const size_t g = size_t(e) * cornerBins + k;
            for (int c = 0; c < 4; ++c)
            {
                const double m = s1[c] / n, sd = std::sqrt(std::max(1e-12, s2[c] / n - m * m));
                scale[g * 4 + c] = float(srcStd[c] / sd);
                shift[g * 4 + c] = float(srcMean[c] - m * srcStd[c] / sd);
            }
        }
    for (size_t i = 0; i < group.size(); ++i)
        for (int c = 0; c < 4; ++c)
        {
            const size_t g = size_t(group[i]);
            outS[i * 4 + c] = outS[i * 4 + c] * scale[g * 4 + c] + shift[g * 4 + c];
        }
    for (size_t o = 0; o < size_t(S) * S; ++o)
    {
        for (int c = 0; c < 4; ++c)
            outS[o * 4 + c] = Quantize(outS[o * 4 + c]) / 255.0f;
        for (int c = 0; c < 3; ++c)
            outD[o * 3 + c] = LutLookup(lut, c, outS[o * 4 + c]);
    }
    stored.swap(outS);
    dec.swap(outD);
}

// Landmarks: regions whose blurred colour is far from the texture's average, measured as a z-score in the
// decorrelated colour space. Picked greedily (strongest first) with non-maximum suppression.
std::vector<TextureFeature> DetectLandmarks(const std::vector<float>& dec, uint32_t w, uint32_t h)
{
    const size_t n = size_t(w) * h;
    const int radius = std::max(4, int(std::min(w, h) / 48));
    std::vector<float> score(n, 0.0f);
    for (int c = 0; c < 3; ++c)
    {
        std::vector<float> b(n);
        for (size_t i = 0; i < n; ++i)
            b[i] = dec[i * 3 + c];
        BoxBlurWrap(b, int(w), int(h), radius);
        BoxBlurWrap(b, int(w), int(h), radius);
        double mean = 0.0, var = 0.0;
        for (float v : b)
            mean += v;
        mean /= double(n);
        for (float v : b)
            var += (v - mean) * (v - mean);
        var = std::max(var / double(n), 1e-12);
        for (size_t i = 0; i < n; ++i)
            score[i] += float((b[i] - mean) * (b[i] - mean) / var);
    }
    for (float& s : score)
        s = std::sqrt(s);

    std::vector<TextureFeature> out;
    float first = 0.0f;
    const int maxR = int(std::min(w, h) / 6);
    while (out.size() < BakedTexture::kMaxLandmarks)
    {
        size_t best = 0;
        for (size_t i = 1; i < n; ++i)
            if (score[i] > score[best])
                best = i;
        const float peak = score[best];
        if (peak < 2.5f || (first > 0.0f && peak < 0.55f * first))
            break;
        if (first == 0.0f)
            first = peak;
        const int px = int(best % w), py = int(best / w);

        int rad = 4;
        for (int r = 4; r < maxR; r += 2)
        {
            float ring = 0.0f;
            for (int k = 0; k < 32; ++k)
            {
                float a = k * (6.2831853f / 32.0f);
                int sx = Wrap(px + int(std::lround(r * std::cos(a))), int(w));
                int sy = Wrap(py + int(std::lround(r * std::sin(a))), int(h));
                ring += score[size_t(sy) * w + sx];
            }
            if (ring / 32.0f < 0.5f * peak)
                break;
            rad = r;
        }
        out.push_back({(px + 0.5f) / w, (py + 0.5f) / h, rad * 1.3f / w, peak});

        const int sup = rad * 2 + radius;
        for (int dy = -sup; dy <= sup; ++dy)
            for (int dx = -sup; dx <= sup; ++dx)
                if (dx * dx + dy * dy <= sup * sup)
                    score[size_t(Wrap(py + dy, int(h))) * w + Wrap(px + dx, int(w))] = 0.0f;
    }
    return out;
}

// Sprites: compact connected blobs of high priority (stones), found by flood fill on the torus.
std::vector<TextureFeature> DetectSprites(const std::vector<float>& stored, uint32_t w, uint32_t h,
                                          const std::vector<TextureFeature>& landmarks)
{
    const size_t n = size_t(w) * h;
    std::vector<uint8_t> state(n, 0); // 0 = unvisited, 1 = visited / not in mask
    for (size_t i = 0; i < n; ++i)
        if (stored[i * 4 + 3] <= 0.75f)
            state[i] = 1;

    const double minArea = 0.0003 * double(n), maxArea = 0.02 * double(n);
    std::vector<TextureFeature> out;
    std::vector<std::pair<int, int>> stack, pixels;
    for (size_t seed = 0; seed < n; ++seed)
    {
        if (state[seed])
            continue;
        state[seed] = 1;
        stack.assign(1, {int(seed % w), int(seed / w)});
        pixels.clear();
        while (!stack.empty())
        {
            auto [x, y] = stack.back();
            stack.pop_back();
            pixels.push_back({x, y});
            const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (auto& d : nb)
            {
                int nx = x + d[0], ny = y + d[1];
                size_t ni = size_t(Wrap(ny, int(h))) * w + Wrap(nx, int(w));
                if (!state[ni])
                {
                    state[ni] = 1;
                    stack.push_back({nx, ny}); // unwrapped coordinates keep the blob contiguous
                }
            }
        }
        const double area = double(pixels.size());
        if (area < minArea || area > maxArea)
            continue;
        double cx = 0.0, cy = 0.0;
        for (auto& p : pixels)
        {
            cx += p.first;
            cy += p.second;
        }
        cx /= area;
        cy /= area;
        double r2 = 0.0;
        for (auto& p : pixels)
            r2 = std::max(r2, (p.first - cx) * (p.first - cx) + (p.second - cy) * (p.second - cy));
        const double rmax = std::sqrt(r2) + 0.5;
        if (area / (3.14159265 * rmax * rmax) < 0.45)
            continue;
        float u = float(cx + 0.5) / w, v = float(cy + 0.5) / h;
        u -= std::floor(u);
        v -= std::floor(v);
        const float radius = float(rmax * 1.15) / w;
        bool nearLandmark = false;
        for (const auto& l : landmarks)
            nearLandmark |= WrapDist(u, v, l.u, l.v) < l.radius + radius;
        if (!nearLandmark)
            out.push_back({u, v, radius, float(area)});
    }
    std::sort(out.begin(), out.end(), [](const TextureFeature& a, const TextureFeature& b) { return a.score > b.score; });
    if (out.size() > BakedTexture::kMaxSprites)
        out.resize(BakedTexture::kMaxSprites);
    return out;
}
} // namespace

BakedTexture BakeTexture(const SourceImage& input, const BakeOptions& options)
{
    // The Wang atlas needs a square texture divisible into 4x4 tiles; crop if necessary.
    SourceImage cropped;
    const SourceImage* srcPtr = &input;
    if (options.layout == TextureLayout::WangAtlas &&
        (input.width != input.height || input.width % BakedTexture::kWangTilesPerSide != 0))
    {
        uint32_t s = std::min(input.width, input.height) & ~(BakedTexture::kWangTilesPerSide - 1);
        cropped.width = cropped.height = s;
        cropped.rgba.resize(size_t(s) * s * 4);
        for (uint32_t y = 0; y < s; ++y)
            memcpy(&cropped.rgba[size_t(y) * s * 4], &input.rgba[size_t(y) * input.width * 4], size_t(s) * 4);
        srcPtr = &cropped;
    }
    const SourceImage& src = *srcPtr;

    BakedTexture out;
    out.layout = options.layout;
    const uint32_t w = src.width, h = src.height;
    const size_t n = size_t(w) * h;

    std::vector<float> rgb(n * 3);
    for (size_t i = 0; i < n; ++i)
        for (int c = 0; c < 3; ++c)
            rgb[i * 3 + c] = src.rgba[i * 4 + c] / 255.0f;

    // 1. PCA: decorrelate the colour channels so that per-channel Gaussianisation does not invent new colours
    //    when channels are later blended independently.
    double mean[3] = {};
    for (size_t i = 0; i < n; ++i)
        for (int c = 0; c < 3; ++c)
            mean[c] += rgb[i * 3 + c];
    for (double& m : mean)
        m /= double(n);

    double cov[3][3] = {};
    for (size_t i = 0; i < n; ++i)
    {
        double d[3] = {rgb[i * 3 + 0] - mean[0], rgb[i * 3 + 1] - mean[1], rgb[i * 3 + 2] - mean[2]};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                cov[r][c] += d[r] * d[c];
    }
    for (auto& row : cov)
        for (double& v : row)
            v /= double(n);

    double evec[3][3], eval[3];
    Jacobi3(cov, evec, eval);
    int order[3] = {0, 1, 2};
    std::sort(order, order + 3, [&](int a, int b) { return eval[a] > eval[b]; });
    for (int k = 0; k < 3; ++k)
    {
        double sign = (evec[0][order[k]] + evec[1][order[k]] + evec[2][order[k]]) < 0.0 ? -1.0 : 1.0;
        for (int r = 0; r < 3; ++r)
            out.basis[r][k] = float(sign * evec[r][order[k]]);
    }
    for (int c = 0; c < 3; ++c)
        out.mean[c] = float(mean[c]);

    // 2. Project into the decorrelated space.
    std::vector<float> dec(n * 3);
    std::vector<float> channel[3];
    for (auto& ch : channel)
        ch.resize(n);
    for (size_t i = 0; i < n; ++i)
        for (int k = 0; k < 3; ++k)
        {
            float p = 0.0f;
            for (int r = 0; r < 3; ++r)
                p += out.basis[r][k] * (rgb[i * 3 + r] - out.mean[r]);
            dec[i * 3 + k] = p;
            channel[k][i] = p;
        }

    // 3. Gaussianise each decorrelated channel (histogram transformation by rank).
    std::vector<float> stored(n * 4); // float copy of what goes into mip 0, 8-bit quantised
    for (int k = 0; k < 3; ++k)
    {
        std::vector<double> q = Quantiles(channel[k]);
        for (size_t i = 0; i < n; ++i)
            stored[i * 4 + k] = Quantize(float(0.5 + InvNormalCdf(q[i]) / 6.0)) / 255.0f;
    }

    // 4. Priority channel: luminance minus its local average, rank-normalised to a uniform [0,1].
    {
        std::vector<float> lum(n), blur;
        for (size_t i = 0; i < n; ++i)
            lum[i] = 0.2126f * rgb[i * 3 + 0] + 0.7152f * rgb[i * 3 + 1] + 0.0722f * rgb[i * 3 + 2];
        blur = lum;
        int radius = std::max(2, int(std::min(w, h) / 24));
        BoxBlurWrap(blur, int(w), int(h), radius);
        BoxBlurWrap(blur, int(w), int(h), radius);
        for (size_t i = 0; i < n; ++i)
            lum[i] -= blur[i];
        std::vector<double> q = Quantiles(lum);
        for (size_t i = 0; i < n; ++i)
            stored[i * 4 + 3] = Quantize(float(q[i])) / 255.0f;
    }

    // 5. Optional re-layout into a Wang tile atlas (still one texture of the same size). Every mip level of the
    //    atlas is synthesised from the same mip level of the source rather than downsampled from the atlas: a
    //    downsampled border texel would average in the tile's unique interior, which the tile next to it on screen
    //    does not have, and distant Wang tiles would show seams.
    const bool wang = options.layout == TextureLayout::WangAtlas;
    std::vector<float> srcStored, srcDec;
    auto buildWangLevel = [&](uint32_t size, uint32_t level) {
        const size_t count = size_t(size) * size;
        std::vector<uint8_t> q(count * 4);
        for (size_t i = 0; i < count * 4; ++i)
            q[i] = Quantize(srcStored[i]);
        std::vector<float> lut(BakedTexture::kLutSize * 4, 0.0f);
        for (int k = 0; k < 3; ++k)
            BuildLutChannel(q, srcDec, count, k, lut.data());
        stored = srcStored;
        dec = srcDec;
        BuildWangAtlas(stored, dec, size, level, lut.data(), options.seed, out.wangTileForCorners);
    };
    if (wang)
    {
        srcStored = stored;
        srcDec = dec;
        buildWangLevel(w, 0);
    }

    // 6. Content analysis on the final layout.
    out.landmarks = DetectLandmarks(dec, w, h);
    out.sprites = DetectSprites(stored, w, h, out.landmarks);

    // 7. Mip chain + per-mip inverse LUT + per-mip statistics.
    out.width = w;
    out.height = h;
    out.mipCount = 1;
    for (uint32_t s = std::max(w, h); s > 1; s >>= 1)
        out.mipCount++;
    out.lut.assign(size_t(out.mipCount) * BakedTexture::kLutSize * 4, 0.0f);
    out.mipStd.assign(size_t(out.mipCount) * 4, 0.0f);

    uint32_t mw = w, mh = h;
    for (uint32_t level = 0; level < out.mipCount; ++level)
    {
        const size_t mn = size_t(mw) * mh;
        std::vector<uint8_t> q(mn * 4);
        for (size_t i = 0; i < mn * 4; ++i)
            q[i] = Quantize(stored[i]);
        for (int k = 0; k < 3; ++k)
            BuildLutChannel(q, dec, mn, k, &out.lut[size_t(level) * BakedTexture::kLutSize * 4]);
        for (int c = 0; c < 4; ++c)
        {
            double s = 0.0, s2 = 0.0;
            for (size_t i = 0; i < mn; ++i)
            {
                double v = q[i * 4 + c] / 255.0;
                s += v;
                s2 += v * v;
            }
            s /= double(mn);
            out.mipStd[level * 4 + c] = float(std::sqrt(std::max(0.0, s2 / double(mn) - s * s)));
        }

        out.mips.push_back(std::move(q));
        out.mipWidths.push_back(mw);
        out.mipHeights.push_back(mh);

        if (level + 1 < out.mipCount)
        {
            uint32_t nw = std::max(1u, mw / 2), nh = std::max(1u, mh / 2);
            if (wang && nw / BakedTexture::kWangTilesPerSide >= 4) // tiles of at least 4x4 texels
            {
                srcStored = Downsample<4>(srcStored, mw, mh, nw, nh);
                srcDec = Downsample<3>(srcDec, mw, mh, nw, nh);
                buildWangLevel(nw, level + 1);
            }
            else
            {
                stored = Downsample<4>(stored, mw, mh, nw, nh);
                dec = Downsample<3>(dec, mw, mh, nw, nh);
            }
            mw = nw;
            mh = nh;
        }
    }
    return out;
}

// ==================================================================================================== WIC I/O
bool LoadImageWIC(const std::wstring& path, SourceImage& out, std::string& error)
{
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
    {
        error = "could not create WIC factory";
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                  &decoder)))
    {
        error = "could not open/decode image";
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
    {
        error = "could not convert image to RGBA8";
        return false;
    }
    UINT w = 0, h = 0;
    converter->GetSize(&w, &h);
    out.width = w;
    out.height = h;
    out.rgba.resize(size_t(w) * h * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, UINT(out.rgba.size()), out.rgba.data())))
    {
        error = "could not read pixels";
        return false;
    }
    return true;
}

bool SavePngWIC(const std::wstring& path, uint32_t width, uint32_t height, const uint8_t* rgba, uint32_t rowPitch)
{
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return false;

    std::vector<uint8_t> bgra(size_t(width) * height * 4);
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
        {
            const uint8_t* s = rgba + size_t(y) * rowPitch + x * 4;
            uint8_t* d = &bgra[(size_t(y) * width + x) * 4];
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
            d[3] = 255;
        }

    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(width, height)))
        return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA)
        return false;
    if (FAILED(frame->WritePixels(height, width * 4, UINT(bgra.size()), bgra.data())) || FAILED(frame->Commit()) ||
        FAILED(encoder->Commit()))
        return false;
    return true;
}
