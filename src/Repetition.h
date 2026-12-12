#pragma once
// Repetition metric used to score the techniques objectively (see Repetition.cpp for the method).

#include <cstdint>

struct RepetitionResult
{
    float score = 0;     // highest normalised autocorrelation found: 1.0 = a perfect repeat, ~0 = no repetition
    float lagMeters = 0; // the offset at which it was found
};

// rgba: a top-down RGBA8 image of the ground, metersPerPixel across it. Lags shorter than minLagMeters are
// ignored (every image is correlated with itself at tiny offsets).
RepetitionResult MeasureRepetition(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t rowPitch,
                                   float metersPerPixel, float minLagMeters);
