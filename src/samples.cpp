#include "samples.h"

#include <cmath>
#include <cstdint>

namespace dad {

// Significant bits for the integer formats; 0 when not an integer format.
static int integerBits(ASIOSampleType t) {
    switch (t) {
        case ASIOSTInt16LSB: case ASIOSTInt32LSB16: return 16;
        case ASIOSTInt32LSB18: return 18;
        case ASIOSTInt32LSB20: return 20;
        case ASIOSTInt24LSB: case ASIOSTInt32LSB24: return 24;
        case ASIOSTInt32LSB: return 32;
        default: return 0;
    }
}

int bytesPerSample(ASIOSampleType t) {
    switch (t) {
        case ASIOSTInt16LSB: return 2;
        case ASIOSTInt24LSB: return 3;
        case ASIOSTFloat64LSB: return 8;
        default: return 4;
    }
}

bool isSupportedType(ASIOSampleType t) {
    return integerBits(t) != 0 || t == ASIOSTFloat32LSB || t == ASIOSTFloat64LSB;
}

void toFloat(const void* src, ASIOSampleType type, float* dst, int frames) {
    const auto* bytes = static_cast<const uint8_t*>(src);
    if (type == ASIOSTFloat32LSB) { memcpy(dst, src, frames * sizeof(float)); return; }
    if (type == ASIOSTFloat64LSB) {
        for (int i = 0; i < frames; ++i) dst[i] = static_cast<float>(static_cast<const double*>(src)[i]);
        return;
    }
    const double scale = 1.0 / std::ldexp(1.0, integerBits(type) - 1);
    if (type == ASIOSTInt16LSB) {
        for (int i = 0; i < frames; ++i) dst[i] = static_cast<float>(static_cast<const int16_t*>(src)[i] * scale);
    } else if (type == ASIOSTInt24LSB) {
        for (int i = 0; i < frames; ++i, bytes += 3) {
            const int32_t v = static_cast<int32_t>(bytes[0] << 8 | bytes[1] << 16 | static_cast<uint32_t>(bytes[2]) << 24) >> 8;
            dst[i] = static_cast<float>(v * scale);
        }
    } else {
        for (int i = 0; i < frames; ++i) dst[i] = static_cast<float>(static_cast<const int32_t*>(src)[i] * scale);
    }
}

void fromFloat(const float* src, void* dst, ASIOSampleType type, int frames) {
    if (type == ASIOSTFloat32LSB) { memcpy(dst, src, frames * sizeof(float)); return; }
    if (type == ASIOSTFloat64LSB) {
        for (int i = 0; i < frames; ++i) static_cast<double*>(dst)[i] = src[i];
        return;
    }
    const double scale = std::ldexp(1.0, integerBits(type) - 1);
    const double hi = scale - 1, lo = -scale;
    auto* bytes = static_cast<uint8_t*>(dst);
    for (int i = 0; i < frames; ++i) {
        double v = src[i] * scale;
        v = v >= lo ? (v <= hi ? v : hi) : (v < lo ? lo : 0);  // the last case is NaN
        const auto s = static_cast<int32_t>(std::lrint(v));
        if (type == ASIOSTInt16LSB) {
            static_cast<int16_t*>(dst)[i] = static_cast<int16_t>(s);
        } else if (type == ASIOSTInt24LSB) {
            bytes[i * 3] = static_cast<uint8_t>(s);
            bytes[i * 3 + 1] = static_cast<uint8_t>(s >> 8);
            bytes[i * 3 + 2] = static_cast<uint8_t>(s >> 16);
        } else {
            static_cast<int32_t*>(dst)[i] = s;
        }
    }
}

}  // namespace dad
