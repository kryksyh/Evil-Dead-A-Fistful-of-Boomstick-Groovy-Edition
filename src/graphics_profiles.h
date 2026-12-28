#pragma once
#include <array>
#include <iterator>

namespace graphics {
struct ResolutionPreset { unsigned height; const char *label; };
constexpr ResolutionPreset resolutions[] = {
    {480,"Original (4:3)"}, {720,"720p"}, {1080,"1080p"}, {1440,"1440p"}, {2160,"4K"}
};
constexpr int minFovOffset = -10, maxFovOffset = 6;
constexpr std::array<int,5> textureFilterLevels{1,2,4,8,16};
constexpr wchar_t lightingKey[] = L"EnhancedWorldLighting";
// The launcher reads the same Groovy keys. A preset changes image quality,
// leaving frame limits, display mode, camera and accessibility independent.
enum { qualityHeight, qualityLighting, qualityAA, qualityFilter, qualityReflections, qualityArt, qualityCount };
using GraphicsValues=std::array<int,qualityCount>;
constexpr const wchar_t *qualityKeys[]={L"RenderHeight",lightingKey,L"AntiAliasing",
                                      L"TextureFiltering",L"Reflections",L"EnhancedArt"};
constexpr GraphicsValues graphicsProfiles[]={
    {{ 480,0,0, 1,0,0}}, // Original
    {{ 720,0,0, 2,0,0}}, // Low
    {{1080,1,1, 8,1,1}}, // Balanced
    {{2160,1,1,16,1,1}}  // Ultra
};
constexpr int customProfile=int(std::size(graphicsProfiles));
constexpr const char *profileNames[]={"Original","Low","Balanced","Ultra","Custom"};
static_assert(std::size(qualityKeys)==qualityCount && std::size(profileNames)==customProfile+1);
}
