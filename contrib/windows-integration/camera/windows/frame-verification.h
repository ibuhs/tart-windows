#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace TartCamera {
constexpr std::size_t Width = 640;
constexpr std::size_t Height = 480;
constexpr unsigned FramesPerSecond = 15;
constexpr std::size_t LumaBytes = Width * Height;
constexpr std::size_t FrameBytes = LumaBytes * 3 / 2;

struct FrameVerification {
    unsigned frames = 0;
    unsigned patternFrames = 0;
    unsigned movingFrames = 0;
    unsigned minimumLuma = 255;
    unsigned maximumLuma = 0;
    std::array<std::uint64_t, 3> swatchSums{};
    double accumulatedLowerDelta = 0;
    double maximumLowerDelta = 0;

    bool Add(const std::uint8_t* nv12, std::size_t bytes)
    {
        if (!nv12 || bytes != FrameBytes) return false;
        constexpr std::array<unsigned, 3> centers{80, 320, 560};
        constexpr std::array<double, 3> expected{44, 128, 210};
        std::array<double, 3> swatches{};
        bool matches = true;
        for (std::size_t i = 0; i < centers.size(); ++i) {
            unsigned region = 0;
            for (std::size_t y = 72; y < 88; ++y) {
                for (std::size_t x = centers[i] - 8; x < centers[i] + 8; ++x) {
                    region += nv12[y * Width + x];
                }
            }
            swatchSums[i] += region;
            swatches[i] = static_cast<double>(region) / 256;
            matches = matches && std::abs(swatches[i] - expected[i]) <= 24;
        }
        matches = matches && swatches[1] - swatches[0] >= 40 && swatches[2] - swatches[1] >= 40;
        unsigned chromaDeviation = 0;
        for (std::size_t i = LumaBytes; i < FrameBytes; i += 127) {
            chromaDeviation += static_cast<unsigned>(std::abs(static_cast<int>(nv12[i]) - 128));
        }
        constexpr std::size_t chromaCount = (FrameBytes - LumaBytes + 126) / 127;
        matches = matches && chromaDeviation <= chromaCount * 14;

        // Keep only a sparse luma grid from the previous frame in memory.
        std::size_t gridIndex = 0;
        unsigned lowerDelta = 0;
        unsigned upperDelta = 0;
        unsigned stripeColumns = 0;
        bool stripeAtRightEdge = false;
        for (std::size_t y = 0; y < Height; y += 4) {
            for (std::size_t x = 0; x < Width; x += 4) {
                const unsigned luma = nv12[y * Width + x];
                minimumLuma = std::min(minimumLuma, luma);
                maximumLuma = std::max(maximumLuma, luma);
                if (y == 360 && luma > swatches[2] + 9) {
                    ++stripeColumns;
                    if (x == Width - 4) stripeAtRightEdge = true;
                }
                if (frames) {
                    const auto delta = static_cast<unsigned>(std::abs(
                        static_cast<int>(luma) - static_cast<int>(previous_[gridIndex])));
                    if (y >= Height / 2) lowerDelta += delta;
                    else upperDelta += delta;
                }
                previous_[gridIndex++] = static_cast<std::uint8_t>(luma);
            }
        }
        // A 48 px stripe produces 12 columns on the sparse grid.
        matches = matches && stripeColumns <= 18 &&
                  (stripeColumns >= 6 || (stripeColumns > 0 && stripeAtRightEdge));
        if (matches) ++patternFrames;
        if (frames) {
            constexpr std::size_t halfGrid = (Width / 4) * (Height / 8);
            const double bottom = static_cast<double>(lowerDelta) / halfGrid;
            const double top = static_cast<double>(upperDelta) / halfGrid;
            accumulatedLowerDelta += bottom;
            maximumLowerDelta = std::max(maximumLowerDelta, bottom);
            if (matches && previousMatched_ && bottom >= 0.25 && top < 0.5) ++movingFrames;
        }
        previousMatched_ = matches;
        ++frames;
        return true;
    }

    bool LastMatched() const { return previousMatched_; }

    bool Verified() const
    {
        return frames >= 8 && patternFrames >= frames - 1 && movingFrames >= 3;
    }

    double Swatch(std::size_t index) const
    {
        return frames ? static_cast<double>(swatchSums[index]) / frames / 256 : 0;
    }

    double MeanLowerDelta() const
    {
        return frames > 1 ? accumulatedLowerDelta / (frames - 1) : 0;
    }

private:
    std::array<std::uint8_t, (Width / 4) * (Height / 4)> previous_{};
    bool previousMatched_ = false;
};
}
