#pragma once
#include <cstdint>

// Shared title materials. Only specialize exact register-combiner programs.
// The general shader handles every other combination of stages and outputs.
namespace boomstick {
enum class Material { general, solid, vertex, constant, resolve };

inline Material material(uint32_t control, uint32_t program, uint32_t final0, uint32_t final1,
                         uint32_t rgb, uint32_t alpha, uint32_t rgbOut, uint32_t alphaOut) {
    if (final1 != 0x1c80) return Material::general;
    if (control == 0x11101 && final0 == 14 && rgbOut == 0xc0 && alphaOut == 0xc0) {
        if (!program && rgb == 0xc1200000 && alpha == 0xd1301010) return Material::solid;
        if (program == 1 && rgb == 0xc8c40000 && alpha == 0xd8d41010) return Material::vertex;
        if (program == 1 && rgb == 0xc8c10000 && alpha == 0xd8d11010) return Material::constant;
    }
    if (control == 1 && program == 1 && final0 == 12 && rgb == 0x08200000 && alpha == 0x14200000 &&
        rgbOut == 0xc00 && alphaOut == 0xc00)
        return Material::resolve;
    return Material::general;
}
}
