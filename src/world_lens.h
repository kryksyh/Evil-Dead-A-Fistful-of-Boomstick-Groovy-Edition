#pragma once
#include "gameplay.h"
#include "frontend_settings.h"
#include <algorithm>
#include <cmath>
#include <cstring>

inline uint32_t world_lens(uint32_t focalBits, float unit, unsigned height, int offset) {
    // This call site updates the stage camera. Read the current setting even
    // when a trigger temporarily owns Ash or game input is blocked by a popup.
    if (!offset || !height || !(unit > 0) || gameplay::cinematicCameraActive() ||
        *gameplay::guest<uint32_t>(TITLE_DATA(0x16d5d0))!=1) return focalBits;
    float focal;
    memcpy(&focal,&focalBits,sizeof focal);
    if (!(focal > 0) || !std::isfinite(focal)) return focalBits;
    // The retail renderer computes fovY = 2 * atan(height / (2 * unit * focal)).
    constexpr float radians = 0.01745329252f;
    float halfHeight = 0.5f * height / unit;
    const float authored = std::atan(halfHeight / focal);
    float halfAngle = authored + offset * radians * 0.5f;
    if (offset>0) {
        const auto size=recomp_display_size();
        const float aspect=float(size.width)/std::max(1u,size.height);
        const float horizontal=std::atan(aspect*std::tan(authored));
        halfAngle=std::min(halfAngle,std::atan(std::tan(std::min(80.f*radians,horizontal+4.f*radians))/aspect));
        halfAngle=std::max(authored,halfAngle);
    }
    focal = halfHeight / std::tan(std::max(5.f*radians, std::min(65.f*radians, halfAngle)));
    memcpy(&focalBits,&focal,sizeof focal);
    return focalBits;
}
