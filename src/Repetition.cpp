// Repetition metric: how strongly does a top-down image correlate with a shifted copy of itself?
//
// 1. Take a square crop of the luminance and high-pass it (subtract a blurred copy). Low frequencies - large
//    soft patches, fog, TAA softening - correlate over long distances without being repetition, and would
//    otherwise dominate the score.
// 2. Hann-window it, zero-pad to twice the size and compute the linear autocorrelation with an FFT.
// 3. Normalise each lag by the window's own autocorrelation at that lag (so long lags are not penalised for
//    overlapping less) and by the zero-lag value.
// Naive tiling produces peaks close to 1 at multiples of the tile size. A good anti-tiling technique leaves only
// the short-range correlation of the features themselves, which minLagMeters excludes.

#include "Repetition.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace
{
using cpx = std::complex<double>;

// Separable box blur with clamped edges, in place.
void BoxBlur(std::vector<double>& img, size_t n, int radius)
{
    std::vector<double> tmp(img.size());
    for (int pass = 0; pass < 2; ++pass)
    {
        // pass 0: rows (img -> tmp), pass 1: columns (tmp -> img)
        const std::vector<double>& src = pass == 0 ? img : tmp;
        std::vector<double>& dst = pass == 0 ? tmp : img;
        for (size_t line = 0; line < n; ++line)
            for (size_t i = 0; i < n; ++i)
            {
                double sum = 0.0;
                for (int k = -radius; k <= radius; ++k)
                {
                    const size_t j = size_t(std::clamp(int(i) + k, 0, int(n) - 1));
                    sum += pass == 0 ? src[line * n + j] : src[j * n + line];
                }
                (pass == 0 ? dst[line * n + i] : dst[i * n + line]) = sum / double(2 * radius + 1);
            }
    }
}

void Fft(std::vector<cpx>& a, bool inverse)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const double ang = 2.0 * 3.14159265358979323846 / double(len) * (inverse ? 1.0 : -1.0);
        const cpx wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len)
        {
            cpx w(1.0);
            for (size_t k = 0; k < len / 2; ++k)
            {
                cpx u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
    if (inverse)
        for (cpx& x : a)
            x /= double(n);
}

void Fft2D(std::vector<cpx>& img, size_t n, bool inverse)
{
    std::vector<cpx> line(n);
    for (size_t y = 0; y < n; ++y)
    {
        std::copy(img.begin() + y * n, img.begin() + (y + 1) * n, line.begin());
        Fft(line, inverse);
        std::copy(line.begin(), line.end(), img.begin() + y * n);
    }
    for (size_t x = 0; x < n; ++x)
    {
        for (size_t y = 0; y < n; ++y)
            line[y] = img[y * n + x];
        Fft(line, inverse);
        for (size_t y = 0; y < n; ++y)
            img[y * n + x] = line[y];
    }
}

// Circular autocorrelation of an n x n zero-padded signal, in place: |FFT|^2 then inverse FFT.
void AutoCorrelate(std::vector<cpx>& img, size_t n)
{
    Fft2D(img, n, false);
    for (cpx& v : img)
        v = cpx(std::norm(v), 0.0);
    Fft2D(img, n, true);
}
} // namespace

RepetitionResult MeasureRepetition(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t rowPitch,
                                   float metersPerPixel, float minLagMeters)
{
    size_t crop = 1;
    while (crop * 2 <= std::min(width, height))
        crop *= 2;
    const size_t n = crop * 2; // zero padding -> linear (not circular) correlation
    const size_t x0 = (width - crop) / 2, y0 = (height - crop) / 2;

    const double minLagPx = minLagMeters / metersPerPixel;

    std::vector<double> lum(crop * crop);
    for (size_t y = 0; y < crop; ++y)
        for (size_t x = 0; x < crop; ++x)
        {
            const uint8_t* p = rgba + (y0 + y) * rowPitch + (x0 + x) * 4;
            lum[y * crop + x] = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
        }

    // High-pass: keep detail smaller than about half the minimum lag (two box passes ~ a Gaussian).
    std::vector<double> low = lum;
    const int radius = std::max(2, int(minLagPx * 0.25));
    BoxBlur(low, crop, radius);
    BoxBlur(low, crop, radius);
    for (size_t i = 0; i < lum.size(); ++i)
        lum[i] -= low[i];
    double mean = 0.0;
    for (double v : lum)
        mean += v;
    mean /= double(lum.size());

    std::vector<cpx> sig(n * n, cpx(0.0)), win(n * n, cpx(0.0));
    for (size_t y = 0; y < crop; ++y)
        for (size_t x = 0; x < crop; ++x)
        {
            double wx = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * (x + 0.5) / crop);
            double wy = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * (y + 0.5) / crop);
            double w = wx * wy;
            sig[y * n + x] = (lum[y * crop + x] - mean) * w;
            win[y * n + x] = w;
        }
    AutoCorrelate(sig, n);
    AutoCorrelate(win, n);

    const double zero = sig[0].real() / win[0].real();
    if (zero <= 0.0)
        return {};
    const int maxLag = int(crop / 2);
    RepetitionResult best;
    for (int dy = -maxLag; dy <= maxLag; ++dy)
        for (int dx = 0; dx <= maxLag; ++dx) // symmetric: half plane is enough
        {
            const double lag = std::sqrt(double(dx * dx + dy * dy));
            if (lag < minLagPx || lag > maxLag)
                continue;
            const size_t ix = size_t(dx), iy = size_t((dy + int(n)) % int(n));
            const double wv = win[iy * n + ix].real();
            if (wv <= 1e-9)
                continue;
            const float c = float((sig[iy * n + ix].real() / wv) / zero);
            if (c > best.score)
            {
                best.score = c;
                best.lagMeters = float(lag * metersPerPixel);
            }
        }
    return best;
}
