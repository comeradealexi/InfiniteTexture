#pragma once
// Image metrics used to score the techniques objectively (see Metrics.cpp for the methods). All of them take a
// top-down RGBA8 render of the ground.

#include <cstdint>

struct RepetitionResult
{
    float score = 0;     // highest normalised autocorrelation found: 1.0 = a perfect repeat, ~0 = no repetition
    float lagMeters = 0; // the offset at which it was found
};

// Lags shorter than minLagMeters are ignored (every image is correlated with itself at tiny offsets).
RepetitionResult MeasureRepetition(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t rowPitch,
                                   float metersPerPixel, float minLagMeters);

// Standard deviation of the luminance after removing everything coarser than about 2 * radiusPx.
float MeasureDetail(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t rowPitch, int radiusPx);

// On the pixels where borderMask (same layout as rgba) is white: mean luminance gradient across the border line
// divided by the mean gradient along it. ~1 = no seams, > 1 = seams.
float MeasureSeams(const uint8_t* rgba, const uint8_t* borderMask, uint32_t width, uint32_t height, uint32_t rowPitch);
