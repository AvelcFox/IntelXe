#pragma once

#include <cstddef>
#include <cstdint>
#include <cmath>
#include <limits>

namespace IntelXe::TextureSampling {

enum class AddressMode : uint8_t {
    ClampToEdge,
    ClampToZero,
    Repeat,
    MirrorRepeat,
    MirrorClampToEdge,
    ClampToBorderColor,
};

enum class Filter : uint8_t { Nearest, Linear };

inline bool resolveTexelIndex(int64_t input, size_t extent,
                              AddressMode mode, size_t &output) {
    if (extent == 0U ||
        extent > static_cast<size_t>(std::numeric_limits<int64_t>::max())) return false;
    const int64_t size = static_cast<int64_t>(extent);
    switch (mode) {
        case AddressMode::ClampToEdge:
            output = static_cast<size_t>(input < 0 ? 0 : (input >= size ? size - 1 : input));
            return true;
        case AddressMode::MirrorClampToEdge: {
            if (size > (INT64_MAX / 2)) return false;
            int64_t mirrored = input;
            if (input < 0) mirrored = input < -size ? size - 1 : -input - 1;
            else if (input >= size) mirrored = input >= (2 * size) ? 0 : (2 * size) - input - 1;
            output = static_cast<size_t>(mirrored < 0 ? 0 : (mirrored >= size ? size - 1 : mirrored));
            return true;
        }
        case AddressMode::ClampToZero:
        case AddressMode::ClampToBorderColor:
            if (input < 0 || input >= size) return false;
            output = static_cast<size_t>(input);
            return true;
        case AddressMode::Repeat: {
            int64_t wrapped = input % size;
            if (wrapped < 0) wrapped += size;
            output = static_cast<size_t>(wrapped);
            return true;
        }
        case AddressMode::MirrorRepeat: {
            if (size > (INT64_MAX / 2)) return false;
            const int64_t period = size * 2;
            int64_t wrapped = input % period;
            if (wrapped < 0) wrapped += period;
            if (wrapped >= size) wrapped = period - 1 - wrapped;
            output = static_cast<size_t>(wrapped);
            return true;
        }
    }
    return false;
}

inline uint32_t fetchTexel(const uint8_t *base, size_t pitch,
                           size_t width, size_t height, int64_t x, int64_t y,
                           AddressMode sMode, AddressMode tMode) {
    size_t sx = 0U, sy = 0U;
    if (!base || !resolveTexelIndex(x, width, sMode, sx) ||
        !resolveTexelIndex(y, height, tMode, sy)) return 0U;
    const uint8_t *pixel = base + sy * pitch + sx * sizeof(uint32_t);
    return static_cast<uint32_t>(pixel[0]) |
           (static_cast<uint32_t>(pixel[1]) << 8U) |
           (static_cast<uint32_t>(pixel[2]) << 16U) |
           (static_cast<uint32_t>(pixel[3]) << 24U);
}

inline uint32_t sourceOverStraightAlpha(uint32_t source, uint32_t destination) {
    const uint32_t sourceAlpha = (source >> 24U) & 0xFFU;
    const uint32_t destinationAlpha = (destination >> 24U) & 0xFFU;
    const uint32_t inverseSourceAlpha = 255U - sourceAlpha;
    const uint32_t outputAlpha = sourceAlpha +
        ((destinationAlpha * inverseSourceAlpha + 127U) / 255U);
    uint32_t output = outputAlpha << 24U;
    for (uint32_t shift = 0U; shift < 24U; shift += 8U) {
        const uint32_t sourceChannel = (source >> shift) & 0xFFU;
        const uint32_t destinationChannel = (destination >> shift) & 0xFFU;
        const uint32_t premultiplied = sourceChannel * sourceAlpha +
            ((destinationChannel * destinationAlpha * inverseSourceAlpha + 127U) / 255U);
        const uint32_t channel = outputAlpha > 0U
            ? (premultiplied + (outputAlpha / 2U)) / outputAlpha : 0U;
        output |= (channel & 0xFFU) << shift;
    }
    return output;
}

inline uint32_t sample(const uint8_t *base, size_t pitch,
                       size_t width, size_t height, double u, double v,
                       Filter filter, AddressMode sMode, AddressMode tMode) {
    if (!base || width == 0U || height == 0U ||
        width > (std::numeric_limits<size_t>::max() / sizeof(uint32_t)) ||
        pitch < width * sizeof(uint32_t) ||
        height > (std::numeric_limits<size_t>::max() / pitch) ||
        !std::isfinite(u) || !std::isfinite(v) ||
        u < static_cast<double>(INT64_MIN) / static_cast<double>(width) ||
        u > static_cast<double>(INT64_MAX) / static_cast<double>(width) ||
        v < static_cast<double>(INT64_MIN) / static_cast<double>(height) ||
        v > static_cast<double>(INT64_MAX) / static_cast<double>(height)) return 0U;
    if (filter == Filter::Nearest) {
        const int64_t x = static_cast<int64_t>(std::floor(u * static_cast<double>(width)));
        const int64_t y = static_cast<int64_t>(std::floor(v * static_cast<double>(height)));
        return fetchTexel(base, pitch, width, height, x, y, sMode, tMode);
    }
    const double px = u * static_cast<double>(width) - 0.5;
    const double py = v * static_cast<double>(height) - 0.5;
    const double floorX = std::floor(px), floorY = std::floor(py);
    const int64_t x0 = static_cast<int64_t>(floorX);
    const int64_t y0 = static_cast<int64_t>(floorY);
    const double fx = px - floorX, fy = py - floorY;
    const uint32_t p00 = fetchTexel(base, pitch, width, height, x0, y0, sMode, tMode);
    const uint32_t p10 = fetchTexel(base, pitch, width, height, x0 + 1, y0, sMode, tMode);
    const uint32_t p01 = fetchTexel(base, pitch, width, height, x0, y0 + 1, sMode, tMode);
    const uint32_t p11 = fetchTexel(base, pitch, width, height, x0 + 1, y0 + 1, sMode, tMode);
    uint32_t result = 0U;
    for (uint32_t shift = 0U; shift < 32U; shift += 8U) {
        const double a = static_cast<double>((p00 >> shift) & 0xFFU) * (1.0 - fx) +
                         static_cast<double>((p10 >> shift) & 0xFFU) * fx;
        const double b = static_cast<double>((p01 >> shift) & 0xFFU) * (1.0 - fx) +
                         static_cast<double>((p11 >> shift) & 0xFFU) * fx;
        const uint32_t channel = static_cast<uint32_t>(
            std::fmin(255.0, std::fmax(0.0, a * (1.0 - fy) + b * fy)) + 0.5);
        result |= channel << shift;
    }
    return result;
}

} // namespace IntelXe::TextureSampling
