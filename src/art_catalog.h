#pragma once
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

enum class UiSprite { other, fog, hud, autumnLeaf, lettering, overlay, galleryFrame, galleryLogo };

namespace artwork_catalog {
inline uint64_t fingerprint(const uint8_t *p, size_t bytes, uint64_t seed = 14695981039346656037ull) {
    for (size_t i = 0; i < bytes; ++i) seed = (seed ^ p[i]) * 1099511628211ull;
    return seed;
}

// The short prefix avoids hashing whole world textures when guest VRAM slots are recycled.
using Signature = std::tuple<unsigned, unsigned, unsigned, unsigned, uint64_t>;
// Values are shared with the particle reconstruction shader.
enum class Effect : uint32_t { none, muzzle, smoke, dust, flame, gas, muzzleFace };
struct EffectArt {
    Effect kind = Effect::none;
    unsigned columns = 1, rows = 1;
};
struct Artwork {
    std::string tag;
    UiSprite sprite = UiSprite::other;
    EffectArt effect;
    int face = -1;
};
enum class Pack { ui, particles, meshes };

inline EffectArt particleArt(const std::string &tag) {
    if (tag == "smok" || tag == "exsm") return {Effect::smoke};
    if (tag == "dust" || tag == "crdu") return {Effect::dust};
    if (tag == "mofl") return {Effect::flame,2,2};
    if (tag == "frbu" || tag == "flth") return {Effect::flame,4,2};
    if (tag == "gfla") return {Effect::gas,2,1};
    return {};
}

inline Effect meshEffect(const std::string &tag) {
    if (tag == "muz1" || tag == "muz2" || tag == "muz4" || tag == "muz6" ||
        tag == "gaco" || tag == "gacr" || tag == "mkco") return Effect::muzzleFace;
    if (tag == "muz3" || tag == "muz5" || tag == "gac2" || tag == "mkcr") return Effect::muzzle;
    if (tag == "mlco" || tag == "mlfl" || tag == "exfl" || tag == "ftfl") return Effect::flame;
    if (tag == "ftco") return Effect::gas;
    return Effect::none;
}
using Catalog = std::map<Signature, std::map<uint64_t, Artwork>>;
inline void indexPack(Catalog &catalog, const char *pack, Pack type = Pack::ui) {
    std::ifstream stream(std::string("game/GFX/") + pack + ".xmf", std::ios::binary | std::ios::ate);
    auto size = stream.tellg();
    if (size < 40 || size > 2*1024*1024) return;
    std::vector<uint8_t> b(static_cast<size_t>(size));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char *>(b.data()), size) || memcmp(b.data(), "XMF1", 4)) return;
    auto word = [&](size_t at) { uint32_t v; memcpy(&v, b.data()+at, 4); return v; };
    const size_t objects = size_t(40) + word(20), materials = objects + word(24);
    const size_t tx = materials + word(28), fx = tx + word(32);
    const unsigned n = word(16);
    if (fx + 4 > b.size() || tx + 4 + size_t(n)*16 > fx ||
        memcmp(b.data()+tx, "TXMF", 4) || memcmp(b.data()+fx, "FXMF", 4)) return;
    // The mesh packs label every texture "xxxx". Follow the named mesh's
    // triangle groups to their materials, since the boss packs reorder both.
    std::vector<Artwork> meshArt;
    if (type == Pack::meshes) {
        if (objects + 4 + size_t(word(8))*76 > materials || materials + 4 > tx ||
            memcmp(b.data()+objects,"OXMF",4) || memcmp(b.data()+materials,"RXMF",4)) return;
        meshArt.resize(n);
        for (unsigned i=0; i<word(8); ++i) {
            size_t object=objects+4+size_t(i)*76;
            std::string name(reinterpret_cast<const char *>(b.data()+object+32),4);
            Effect kind=meshEffect(name);
            bool leaf=name=="leaf" || name=="mple";
            if (kind==Effect::none && !leaf) continue;
            size_t groups=objects+word(object);
            unsigned count=word(object+4)&0xffff;
            if (groups+size_t(count)*76>materials) continue;
            for (unsigned j=0; j<count; ++j) {
                size_t mat=materials+word(groups+size_t(j)*76+24);
                if (mat+12>tx) continue;
                unsigned ref=word(mat+8);
                if (ref<4 || (ref-4)%16 || (ref-4)/16>=n) continue;
                meshArt[(ref-4)/16]={name,leaf?UiSprite::autumnLeaf:UiSprite::other,{kind}};
            }
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        size_t entry = tx + 4 + 16*i, desc = tx + word(entry+4);
        if (desc+20 > fx) continue;
        std::string tag(reinterpret_cast<const char *>(b.data()+entry+12), 4);
        Artwork art{tag};
        if (type == Pack::meshes) art = meshArt[i];
        if (type == Pack::particles) art.effect = particleArt(tag);
        if (type != Pack::ui && art.effect.kind == Effect::none && art.sprite!=UiSprite::autumnLeaf) continue;
        unsigned fmt = word(desc+12), color = (fmt >> 8) & 127;
        unsigned w = 1u << ((fmt >> 20) & 15), h = 1u << ((fmt >> 24) & 15);
        const uint8_t *palette = nullptr;
        unsigned bytes;
        if (color == 0x1e) { // Linear XRGB splash. The descriptor stores pitch and actual dimensions.
            unsigned layout = word(desc+16);
            w = 1 + (layout & 4095); h = 1 + ((layout >> 12) & 4095);
            bytes = 64 * (1 + (layout >> 24)) * h;
        } else if (w <= 512 && h <= 512) {
            if (color == 0xb) {
                size_t pd = tx + word(entry+8);
                if (pd+8 > fx) continue;
                size_t pos = fx + word(pd+4);
                if (pos+1024 > b.size()) continue;
                palette = b.data()+pos;
                bytes = w*h;
            } else if (color == 6) bytes = w*h*4;
            else if (color == 12 || color == 14 || color == 15)
                bytes = ((w+3)/4)*((h+3)/4)*(color == 12 ? 8 : 16);
            else continue;
        } else continue;
        const size_t pos = fx+word(desc+4);
        if ((w <= 8 && h <= 8) || w > 1024 || h > 1024 || bytes < 16 || pos+bytes > b.size()) continue;
        const uint8_t *raw = b.data()+pos;
        uint64_t hash = fingerprint(raw, bytes);
        if (palette) hash = fingerprint(palette, 1024, hash);
        if (!strcmp(pack,"FONTS") && w==32 && h==32) {
            art.face=tag=="cros" ? 0 : tag=="circ" ? 1 : tag=="squr" ? 2 : tag=="tria" ? 3 : -1;
        }
        if (!strcmp(pack,"FONTS") && tag=="futr") art.sprite = UiSprite::lettering;
        else if (!strcmp(pack,"FE_GALRY") && (tag=="brd1" || tag=="brd2" || tag=="brd3" || tag=="brd4"))
            art.sprite = UiSprite::galleryFrame;
        else if (!strcmp(pack,"FE_GALRY") && tag=="logo") art.sprite = UiSprite::galleryLogo;
        else if (tag == "fogm") art.sprite = UiSprite::fog;
        // Inventory frames, interaction prompts and spell effects have their own centers.
        else if ((!strcmp(pack,"HUD_ALL") || !strcmp(pack,"HUD2D")) &&
                 tag.compare(0,2,"fr") && tag != "read" && tag != "talk" && tag != "usee")
            art.sprite = UiSprite::hud;
        else if (type==Pack::ui && (!strcmp(pack,"FONTS") || !strcmp(pack,"FNSGFX") ||
                 !strcmp(pack,"HUD_ALL") || !strcmp(pack,"HUD2D")))
            art.sprite = UiSprite::overlay;
        catalog[{w,h,color,bytes,fingerprint(raw,16)}].emplace(hash,std::move(art));
    }
}

inline const Catalog &artwork() {
    static const auto catalog = [] {
        Catalog result;
        for (auto pack : {"LGL","FESYMBOL","FESYMBOL2","FE_GALRY","FNSGFX","FONTS",
                          "HUD_ALL","HUD2D","SPELLGFX"}) indexPack(result,pack);
        for (auto pack : {"2DEFFECT","Boss2D"}) indexPack(result,pack,Pack::particles);
        for (auto pack : {"SFX","BossSFX"}) indexPack(result,pack,Pack::meshes);
        return result;
    }();
    return catalog;
}

}
