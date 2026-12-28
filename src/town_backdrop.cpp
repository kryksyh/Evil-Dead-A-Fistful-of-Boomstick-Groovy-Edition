#include <cstddef>
#include "town_backdrop.h"
void register_stage_lights(const void *graphics, uint32_t bytes, uint32_t base);
extern "C"
{
#include "kernel/nv2a_vsh_interp.h"
    ptrdiff_t xbox_GetMemoryOffset(void);
}
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
// FXMF stores static architecture as indexed strips with baked light, UVs
// and texture state. These spans select buildings from the same map.
// The translations place them beyond the northern edge of the playable block.
struct Placement
{
    unsigned commandBegin, commandEnd, vertexOffset, quarterTurns;
    std::array<float, 3> source, destination;
};
constexpr Placement buildingPlacements[] = {
    {0x840ec, 0x85218, 0x33f1f8, 0, {1295.8f, 59.56f, 1656}, {1350, 5, 114}},
    {0xe341c, 0xe50b8, 0x4cf678, 0, {576.08f, 43.57f, 1436.53f}, {1216, 4, 105}},
    {0x11618, 0x128c4, 0x1966b0, 3, {876, 56.06f, 2004}, {1262, 2, 64}},
    {0x14d90, 0x15e40, 0x1a1eb8, 2, {996, 32.37f, 717.84f}, {1310, 2, 12}},
    {0x11618, 0x128c4, 0x1966b0, 0, {876, 56.06f, 2004}, {1391, 4, -69}},
    {0x11618, 0x128c4, 0x1966b0, 0, {876, 56.06f, 2004}, {1318, 4, -74}},
    // Continue the same block west of the billboard. The pan at 32:9
    // reveals the side walls as well as the roofs behind the club.
    {0x11618, 0x128c4, 0x1966b0, 1, {876, 56.06f, 2004}, {1204, 4, 19}},
    {0x14d90, 0x15e40, 0x1a1eb8, 0, {996, 32.37f, 717.84f}, {1132, 3, 10}},
    {0x11618, 0x128c4, 0x1966b0, 2, {876, 56.06f, 2004}, {1058, 2, 20}},
};
constexpr unsigned skyTexture = 0xab2980;
constexpr unsigned sectionBytes = 0xd920c0;
struct SourceVertex
{
    float x, y, z;
    uint32_t color;
    float u, v;
};
static_assert(sizeof(SourceVertex) == 24);
struct Part
{
    Nv2aTexture texture{};
    std::vector<unsigned> indices;
};
struct Building
{
    std::vector<SourceVertex> world;
    std::vector<Nv2aVertex> screen;
    std::vector<Part> parts;
    std::array<float, 3> minimum{}, maximum{};
};
std::atomic<uint32_t> registeredBase{};
uint32_t decodedBase{};
std::array<Building, std::size(buildingPlacements) + 1> buildings;
std::vector<Nv2aVertex> triangles;
unsigned lastFrame = ~0u;

uint32_t word(const uint8_t *data, size_t offset)
{
    uint32_t value;
    memcpy(&value, data + offset, sizeof value);
    return value;
}

bool loadBuilding(Building &building, const Placement &p, const uint8_t *data, uint32_t base)
{
    Nv2aTexture tex{};
    std::vector<unsigned> strip;
    unsigned largest = 0;
    for (unsigned pc = p.commandBegin; pc < p.commandEnd;)
    {
        uint32_t header = word(data, pc);
        unsigned count = (header >> 18) & 2047, method = header & 0x1ffc;
        bool repeat = (header >> 29) == 2;
        pc += 4;
        if (count > (p.commandEnd - pc) / 4 || (header & 0xe0030003u) != (repeat ? 0x40000000u : 0u))
            return false;
        for (unsigned n = 0; n < count; ++n, pc += 4)
        {
            uint32_t value = word(data, pc);
            switch (repeat ? method : method + 4 * n)
            {
            case 0x1b00:
                tex.offset = 0x80000000u | value;
                break;
            case 0x1b04:
                tex.color = (value >> 8) & 255;
                tex.levels = (value >> 16) & 15;
                tex.width = 1u << ((value >> 20) & 15);
                tex.height = 1u << ((value >> 24) & 15);
                break;
            case 0x1b08:
                tex.addr_u = value & 15;
                tex.addr_v = (value >> 8) & 15;
                break;
            case 0x1b0c:
                tex.control = value;
                break;
            case 0x1b14:
                tex.filter = value;
                break;
            case 0x1720:
                if ((0x80000000u | value) != base + p.vertexOffset)
                    return false;
                break;
            case 0x1800:
                strip.push_back(value & 65535);
                strip.push_back(value >> 16);
                break;
            case 0x1808:
                strip.push_back(value);
                break;
            case 0x17fc:
                if (value)
                {
                    if (value != 6)
                        return false;
                    break;
                }
                if (strip.empty() || tex.color != 0x0c || tex.offset < base ||
                    tex.offset - base >= sectionBytes || tex.width > 1024 || tex.height > 1024)
                    return false;
                building.parts.push_back({tex, {}});
                for (size_t i = 2; i < strip.size(); ++i)
                {
                    unsigned a = strip[i - 2], b = strip[i - 1], c = strip[i];
                    if (a == b || a == c || b == c)
                        continue;
                    if (i & 1)
                        std::swap(a, b);
                    largest = std::max({largest, a, b, c});
                    building.parts.back().indices.insert(building.parts.back().indices.end(), {a, b, c});
                }
                strip.clear();
                break;
            }
        }
    }
    if (building.parts.empty() || largest > 65535 ||
        (largest + 1) * sizeof(SourceVertex) > sectionBytes - p.vertexOffset)
        return false;
    building.world.resize(largest + 1);
    memcpy(building.world.data(), data + p.vertexOffset, building.world.size() * sizeof(SourceVertex));
    for (auto &v : building.world)
    {
        float x = v.x - p.source[0], z = v.z - p.source[2];
        for (unsigned turn = 0; turn < p.quarterTurns; ++turn)
        {
            float previousX = x;
            x = -z;
            z = previousX;
        }
        v.x = x + p.destination[0];
        v.z = z + p.destination[2];
        v.y += p.destination[1] - p.source[1];
    }
    return true;
}

Building townLot(uint32_t base)
{
    Building lot;
    constexpr uint32_t light = 0xff262731u;
    // The yard texture repeats about every 44 world units on the original streets.
    lot.world = {{1014, 2, 188, light, -1.5f, 0},
                 {1550, 2, 188, light, 10.68f, 0},
                 {1550, 2, -400, light, 10.68f, 13.36f},
                 {1014, 2, -400, light, -1.5f, 13.36f}};
    Nv2aTexture texture{};
    texture.offset = base + 0x6d5b80;
    texture.width = texture.height = 128;
    texture.color = 0x0c;
    texture.addr_u = texture.addr_v = 1;
    texture.levels = 5;
    texture.filter = 0x02062000;
    texture.control = 0x4003ffc0;
    lot.parts.push_back({texture, {0, 1, 2, 0, 2, 3}});
    return lot;
}

void prepareVertices(Building &building)
{
    building.screen.resize(building.world.size());
    for (size_t i = 0; i < building.world.size(); ++i)
    {
        const auto &v = building.world[i];
        auto &screen = building.screen[i];
        screen.diffuse = v.color;
        screen.texcoord[0][0] = v.u;
        screen.texcoord[0][1] = v.v;
        screen.texcoord[0][3] = 1;
        std::array<float, 3> pos{v.x, v.y, v.z};
        for (unsigned axis = 0; axis < 3; ++axis)
        {
            if (!i || pos[axis] < building.minimum[axis])
                building.minimum[axis] = pos[axis];
            if (!i || pos[axis] > building.maximum[axis])
                building.maximum[axis] = pos[axis];
        }
    }
}

// The Xbox sky program already contains the current camera, aspect and viewport.
// Evaluating four affine basis points gives the homogeneous world-to-screen
// transform. This uses the same view during the sweep and player camera turns.
struct Camera
{
    double origin[4], axis[3][4];
    bool read()
    {
        for (int k = -1; k < 3; ++k)
        {
            float in[NV2A_VSH_INPUTS][4]{};
            in[0][0] = 1280;
            in[0][1] = 32;
            in[0][2] = 96;
            in[0][3] = 1;
            if (k >= 0)
                in[0][k] += 128;
            Nv2aVshOutput out{};
            if (!nv2a_vsh_run(in, &out) || !std::isfinite(out.pos[3]) || std::abs(out.pos[3]) < .001f)
                return false;
            for (int j = 0; j < 4; ++j)
            {
                double h = (j == 3 ? 1.0 : out.pos[j]) * out.pos[3];
                if (k < 0)
                    origin[j] = h;
                else
                    axis[k][j] = (h - origin[j]) / 128.0;
            }
        }
        return true;
    }
    void transform(float x, float y, float z, double (&p)[4]) const
    {
        for (int j = 0; j < 4; ++j)
            p[j] = origin[j] + (x - 1280) * axis[0][j] + (y - 32) * axis[1][j] + (z - 96) * axis[2][j];
    }
    bool visible(const Building &b, const Nv2aSurface &s) const
    {
        unsigned common = 31;
        for (unsigned i = 0; i < 8 && common; ++i)
        {
            double p[4];
            transform((i & 1 ? b.maximum : b.minimum)[0], (i & 2 ? b.maximum : b.minimum)[1],
                      (i & 4 ? b.maximum : b.minimum)[2], p);
            common &= (p[3] <= 0) | ((p[0] < 0) << 1) | ((p[0] * s.aa_sx > s.width * p[3]) << 2) |
                      ((p[1] < 0) << 3) | ((p[1] * s.aa_sy > s.height * p[3]) << 4);
        }
        return common == 0;
    }
};
} // namespace

// Both XMF readers call this after the graphics section has arrived. Match
// the disc's sky vertices before modifying the level's private memory copy.
extern "C" void recomp_extend_town_horizon(void *graphics, uint32_t bytes)
{
    constexpr unsigned ringOffset = 0x430fe0;
    constexpr unsigned ringVertices = 98;
    constexpr unsigned ringBytes = ringVertices * sizeof(SourceVertex);
    if (!graphics || bytes < 4 || memcmp(graphics, "FXMF", 4))
        return;
    const uint32_t base = 0x80000000u | (uint32_t)((uintptr_t)graphics - xbox_GetMemoryOffset());
    register_stage_lights(graphics,bytes,base);
    const uint32_t active = registeredBase.load();
    const bool replacesTown =
        active && base < uint64_t(active) + sectionBytes && active < uint64_t(base) + bytes;
    if (bytes >= sectionBytes)
    {
        auto *vertices = static_cast<uint8_t *>(graphics) + ringOffset;
        uint32_t hash = 2166136261u;
        for (unsigned i = 0; i < ringBytes; ++i)
            hash = (hash ^ vertices[i]) * 16777619u;
        if (hash == 0x0dd6a4b5u || hash == 0x68cb33a8u)
        {
            if (hash == 0x0dd6a4b5u)
            {
                const float lowerEdge = -1024.0f;
                for (unsigned i = 0; i < ringVertices; ++i)
                {
                    size_t offset = i * sizeof(SourceVertex) + offsetof(SourceVertex, y);
                    if (word(vertices, offset) == 0xc22378a0u)
                        memcpy(vertices + offset, &lowerEdge, sizeof lowerEdge);
                }
            }
            registeredBase.store(base);
            return;
        }
    }
    if (replacesTown)
        registeredBase.store(0);
}

bool is_town_sedan_atlas(const Nv2aTexture &texture)
{
    const uint32_t base = registeredBase.load();
    return base && texture.offset == base + 0xbf4b80 && texture.color == 0x0c &&
           texture.width == 512 && texture.height == 256;
}

float town_studio_fill()
{
    if (!registeredBase.load())
        return 0.f;
    // Use the active view: the first shot of the station conversation is
    // outside the building while Ash is already inside. Fade at the doors.
    std::array<float, 3> eye;
    std::memcpy(eye.data(), reinterpret_cast<const void *>(xbox_GetMemoryOffset() + 0x1651da0), sizeof(eye));
    const float inside = std::min({eye[0] - 1874.f, 2141.f - eye[0], eye[2] - 1589.f,
                                   1794.f - eye[2], eye[1] - 62.f, 137.f - eye[1]});
    return std::min(1.f, std::max(0.f, inside / 10.f));
}

void paint_town_sedan_roof(uint32_t *const *mips, unsigned levels)
{
    // The flat roof and angled rear pillar share the dark island above and
    // to the right of the number plate. Side glass uses a separate material.
    constexpr unsigned left = 215, right = 374, top = 95, bottom = 174;
    int delta[bottom - top][right - left][3]{};
    for (unsigned y = top; y < bottom; ++y) {
        const unsigned rowLeft = y < 129 ? left : 292 + (y - 129) / 2;
        const unsigned rowRight = y < 129 ? 348 : right;
        for (unsigned x = rowLeft; x < rowRight; ++x) {
            auto &pixel = mips[0][y * 512 + x];
            const unsigned old = pixel;
            if (((old >> 16) & 255) > 36 || ((old >> 8) & 255) > 36 || (old & 255) > 36)
                continue; // The chrome trim and panel boundary keep their original colour.
            const unsigned donor = mips[0][y * 512 + 382 + (x - left) / 2];
            for (unsigned c = 0; c < 3; ++c) {
                const unsigned shift = 8 * c;
                const int before = (old >> shift) & 255;
                const int after = std::min(255, int((donor >> shift) & 255) + before / 4);
                delta[y - top][x - left][c] = after - before;
                pixel = (pixel & ~(255u << shift)) | (uint32_t(after) << shift);
            }
        }
    }
    // Transfer just the change in mean colour to each authored mip. The
    // artist's distant detail and the neighbouring atlas islands stay intact.
    for (unsigned level = 1; level < levels; ++level) {
        const unsigned scale = 1u << level, w = std::max(1u, 512u / scale);
        for (unsigned y = top / scale; y <= (bottom - 1) / scale; ++y)
            for (unsigned x = left / scale; x <= (right - 1) / scale; ++x) {
                int sum[3]{};
                for (unsigned v = std::max(top, y * scale); v < std::min(bottom, (y + 1) * scale); ++v)
                    for (unsigned u = std::max(left, x * scale); u < std::min(right, (x + 1) * scale); ++u)
                        for (unsigned c = 0; c < 3; ++c) sum[c] += delta[v - top][u - left][c];
                auto &pixel = mips[level][y * w + x];
                for (unsigned c = 0; c < 3; ++c) {
                    const unsigned shift = c * 8;
                    const int change = int(std::lround(double(sum[c]) / (scale * scale)));
                    const int value = std::min(255, std::max(0, int((pixel >> shift) & 255) + change));
                    pixel = (pixel & ~(255u << shift)) | (uint32_t(value) << shift);
                }
            }
    }
}

void draw_town_backdrop(const Nv2aSurface &s, const Nv2aBatch &sky, unsigned frame,
                        void (*draw)(const Nv2aSurface *, const Nv2aBatch *))
{
    if (!sky.texture || lastFrame == frame || s.width < 512 || s.height < 360)
        return;
    const uint32_t base = registeredBase.load();
    if (!base || sky.texture->offset != base + skyTexture || sky.texture->width != 256 ||
        sky.texture->color != 0x0c)
        return;
    // Guest allocations can be reused between maps. Require this cloud band's
    // BC1 header as well as its address before adding any town geometry.
    uint32_t bytes = 0;
    const uint8_t *palette = nullptr;
    const uint8_t *cloud = nv2a_backend_texture_bytes(sky.texture, &bytes, &palette);
    if (!cloud || bytes < 8 || word(cloud, 0) != 0x00020003 || word(cloud, 4) != 0x0000aaaa)
        return;
    if (decodedBase != base)
    {
        auto *data = nv2a_backend_surface_memory(base, sectionBytes);
        if (!data || memcmp(data, "FXMF", 4))
            return;
        decltype(buildings) loaded;
        for (size_t i = 0; i < std::size(buildingPlacements); ++i)
            if (!loadBuilding(loaded[i], buildingPlacements[i], data, base))
                return;
        loaded.back() = townLot(base);
        for (auto &building : loaded)
            prepareVertices(building);
        buildings = std::move(loaded);
        decodedBase = base;
        fprintf(stderr, "[SCENE] Loaded original town buildings for the northern backdrop\n");
    }
    Camera camera;
    if (!camera.read())
        return;
    lastFrame = frame;
    Nv2aRenderState state = *sky.state;
    state.depth_test_enable = state.depth_write = 1;
    state.depth_func = 0x203;
    state.blend_enable = 0;
    state.alpha_test_enable = 0;
    // The dome and the static buildings use the same single-texture,
    // vertex-lit material on the Xbox.
    Nv2aBatch batch{};
    batch.state = &state;
    batch.combiner = sky.combiner;
    for (auto &b : buildings)
    {
        if (!camera.visible(b, s))
            continue;
        for (size_t i = 0; i < b.world.size(); ++i)
        {
            const auto &v = b.world[i];
            auto &out = b.screen[i];
            double p[4];
            camera.transform(v.x, v.y, v.z, p);
            double w = std::abs(p[3]) < .00001 ? std::copysign(.00001, p[3]) : p[3];
            out.rhw = (float)(1 / w);
            out.x = (float)(p[0] / w * s.aa_sx);
            out.y = (float)(p[1] / w * s.aa_sy);
            out.z = (float)(p[2] / w);
        }
        for (const auto &part : b.parts)
        {
            triangles.clear();
            for (unsigned i : part.indices)
                triangles.push_back(b.screen[i]);
            batch.stages[0] = batch.texture = &part.texture;
            batch.vertices = triangles.data();
            batch.count = (unsigned)triangles.size();
            if (batch.count)
                draw(&s, &batch);
        }
    }
}
