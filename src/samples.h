// Conversion between ASIO sample formats and float.
#pragma once
#include <windows.h>
#include "asio.h"

namespace dad {
bool isSupportedType(ASIOSampleType type);
int bytesPerSample(ASIOSampleType type);
void toFloat(const void* src, ASIOSampleType type, float* dst, int frames);
void fromFloat(const float* src, void* dst, ASIOSampleType type, int frames);
}  // namespace dad
