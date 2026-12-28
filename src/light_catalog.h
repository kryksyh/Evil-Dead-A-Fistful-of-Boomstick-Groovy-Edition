#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <vector>

namespace lighting {
using Float4=std::array<float,4>;
constexpr unsigned gridSide=96, capacity=255;
struct Light {float x,y,z,radius,red,green,blue,downward;};
struct Material {uint32_t offset,role;};
struct Stage {
    struct {uint32_t district, resident,reserved,signatureOffset,signature,materials,lights;} header{};
    std::vector<Material> materials;
    std::vector<Light> lights;
};
struct Style {Float4 ambient,key,direction,mist,effects;};
struct Rig {std::array<Light,capacity> sources; Style style; Float4 grid;};
struct Camera {float right[4],up[4],forward[4],raster[4],depth[4];};
static_assert(sizeof(Light)==32 && sizeof(Style)==80 && sizeof(Rig)==capacity*32+96);

inline const std::vector<Stage> &stages() {
    static const auto records=[] {
        std::vector<Stage> result;
        std::ifstream f("media/lighting/stage-lights.bin",std::ios::binary);
        char magic[4]{}; uint32_t count{};
        if (!f.read(magic,4) || std::memcmp(magic,"SLT1",4) || !f.read(reinterpret_cast<char*>(&count),4) || count!=15) {
            std::fprintf(stderr,"[LIGHTS] Stage fixture catalog unavailable\n");
            return result;
        }
        result.resize(count);
        for (auto &stage:result) {
            auto &h=stage.header;
            if (!f.read(reinterpret_cast<char*>(&h),sizeof h) || h.district<1 || h.district>9 ||
                h.materials>1024 || h.lights>=capacity || h.resident<4 || h.signatureOffset>h.resident-4) return std::vector<Stage>{};
            stage.materials.resize(h.materials); stage.lights.resize(h.lights);
            if (!f.read(reinterpret_cast<char*>(stage.materials.data()),h.materials*sizeof(Material)) ||
                (h.lights && !f.read(reinterpret_cast<char*>(stage.lights.data()),h.lights*sizeof(Light)))) return std::vector<Stage>{};
        }
        return result;
    }();
    return records;
}

// Ambient/hemisphere, directional key, direction toward it, distance haze,
// and bloom threshold, bloom gain, contact shadow opacity and shadow reach.
inline Style styleFor(unsigned district) {
    const Style street={{.63f,.72f,.84f,.14f},{.035f,.065f,.12f,0},{-.46f,.76f,-.46f,0},
                        {.135f,.168f,.22f,.15f},{.56f,.56f,.52f,26}};
    switch (district) {
    case 1: case 2: return street;
    case 3: return {{.78f,.77f,.75f,.095f},{.14f,.115f,.082f,0},{-.46f,.82f,.34f,0},
                    {.17f,.145f,.12f,.048f},{.57f,.44f,.47f,19}};
    case 4: return {{.66f,.73f,.84f,.13f},{.115f,.14f,.19f,0},{.49f,.65f,-.58f,0},
                    {.15f,.185f,.23f,.13f},{.56f,.54f,.53f,27}};
    case 5: return {{.76f,.71f,.68f,.13f},{.26f,.17f,.105f,0},{-.76f,.48f,-.44f,0},
                    {.255f,.205f,.18f,.12f},{.57f,.51f,.56f,31}};
    case 6: return {{.68f,.73f,.68f,.11f},{.13f,.21f,.12f,0},{.52f,.73f,.44f,0},
                    {.13f,.18f,.145f,.13f},{.55f,.55f,.52f,25}};
    case 7: return {{.73f,.77f,.74f,.10f},{.12f,.22f,.16f,0},{-.49f,.79f,.36f,0},
                    {.115f,.16f,.135f,.08f},{.56f,.55f,.50f,20}};
    case 8: return {{.79f,.72f,.66f,.13f},{.28f,.18f,.11f,0},{.76f,.47f,-.45f,0},
                    {.26f,.18f,.14f,.115f},{.61f,.47f,.57f,32}};
    case 9: return {{.72f,.67f,.78f,.12f},{.18f,.12f,.24f,0},{.44f,.79f,-.42f,0},
                    {.16f,.12f,.19f,.10f},{.55f,.54f,.51f,24}};
    default: return {{.85f,.90f,.96f,.075f},{.10f,.14f,.18f,0},{-.57f,.39f,-.72f,0},
                     {.24f,.32f,.41f,.10f},{.81f,.33f,.46f,25}};
    }
}

using Grid = std::array<std::array<uint8_t,16>,gridSide*gridSide>;
inline void buildRig(const std::vector<Light> &list, unsigned district, Rig &rig, Grid &grid) {
    const unsigned count=district==10 ? 0 : unsigned(list.size());
    rig.style=styleFor(district);
    std::copy_n(list.begin(),count,rig.sources.begin());
    float xmin=0,zmin=0,xmax=0,zmax=0;
    if (count) {
        xmin=xmax=list[0].x; zmin=zmax=list[0].z;
        for (unsigned i=0;i<count;++i) {
            const auto &l=list[i];
            xmin=std::min(xmin,l.x-l.radius); zmin=std::min(zmin,l.z-l.radius);
            xmax=std::max(xmax,l.x+l.radius); zmax=std::max(zmax,l.z+l.radius);
        }
    }
    const float cellSize=std::max(20.f,std::max(xmax-xmin,zmax-zmin)/gridSide+.01f);
    rig.grid={xmin,zmin,1.f/cellSize,0};
    std::vector<std::pair<float,unsigned>> candidates;
    candidates.reserve(count);
    for (unsigned z=0;z<gridSide;++z) for (unsigned x=0;x<gridSide;++x) {
        candidates.clear();
        for (unsigned i=0;i<count;++i) {
            const auto &l=list[i];
            float dx=std::max(0.f,std::abs(l.x-xmin-(x+.5f)*cellSize)-.5f*cellSize);
            float dz=std::max(0.f,std::abs(l.z-zmin-(z+.5f)*cellSize)-.5f*cellSize);
            float falloff=1-(dx*dx+dz*dz)/(l.radius*l.radius);
            if (falloff>0) candidates.emplace_back(-falloff*std::max({l.red,l.green,l.blue}),i);
        }
        const auto used=std::min<size_t>(16,candidates.size());
        if (candidates.size()>used) std::partial_sort(candidates.begin(),candidates.begin()+used,candidates.end());
        for (size_t i=0;i<used;++i) grid[z*gridSide+x][i]=uint8_t(candidates[i].second+1);
    }
}
}
