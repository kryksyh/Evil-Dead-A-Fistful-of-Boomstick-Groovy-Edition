#pragma once
#include <cstdint>
#include <cstring>
extern "C" {
#include "kernel/nv2a_backend.h"
}
struct ID3D11Device;
struct ID3D11DeviceContext;
struct CrystalLakeHeader {
    char magic[4];
    uint32_t vertices, indices, planLines, signWidth, signHeight, materialSide;
    bool valid() const;
};
constexpr char crystalLakeFile[]="game/Maps/ARCBIN/CrystalLake.scene";
bool crystal_lake_world_visible();
void draw_crystal_lake(ID3D11Device *device, ID3D11DeviceContext *context, const Nv2aSurface &surface, unsigned frame);

inline bool CrystalLakeHeader::valid() const {
    return !std::memcmp(magic,"CLK4",4) && vertices>0 && vertices<=500000 && indices>0 &&
           indices<=1500000 && indices%3==0 && planLines<=2048 && signWidth==256 &&
           signHeight==288 && materialSide==1024;
}
