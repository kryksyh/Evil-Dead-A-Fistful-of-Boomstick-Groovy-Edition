#include "title_revision.h"
#include "scene_visibility.h"
#include "story_progress.h"
#include "recomp/gen/recomp_funcs.h"
#include <math.h>

enum { cell_size = 32, preview_cells = 3, scenery_distance = 896, actor_distance = 1408 };
static const uint32_t museum_atrium = 15u << 5;
static const uint32_t museum_public_sectors = (15u << 5) | (7u << 25) | (1u << 28) | (1u << 31);

uint32_t recomp_museum_visible_sectors(uint32_t native_sectors) {
    // The back aisles cross campaign cells outside the museum route. From either
    // wing the real entrance hall (sector 7) is still visible through the doorway.
    uint32_t visible = native_sectors & museum_public_sectors;
    if (!(visible & museum_atrium)) visible |= 1u << 7;
    return visible;
}

static float distance_to_interval(float value, float low, float high) {
    if (value < low) return low - value;
    if (value > high) return value - high;
    return 0.f;
}

SceneVisibility recomp_scene_visibility(void) {
    SceneVisibility view = {0};
    const uint32_t map = MEM32(TITLE_DATA(0x16d5e4));
    const uint32_t native_sectors = MEM32(TITLE_DATA(0x1651e80));
    if (!map || !native_sectors || native_sectors == UINT32_MAX) return view;

    const uint32_t cells = MEM32(map + 0x50), table = MEM32(map + 0x48);
    const uint32_t count = MEM32(map + 0x1c);
    const int columns = MEM16(map + 0x58), rows = MEM16(map + 0x5a);
    if (!cells || !table || !count || !columns || !rows) return view;

    view.eye[0] = MEMF(TITLE_DATA(0x1651da0));
    view.eye[1] = MEMF(TITLE_DATA(0x1651da4));
    view.eye[2] = MEMF(TITLE_DATA(0x1651da8));
    const float x = view.eye[0] / cell_size, z = view.eye[2] / cell_size;
    if (!(x >= 0 && x < columns && z >= 0 && z < rows && isfinite(view.eye[1]))) return view;

    const int cx = (int)x, cz = (int)z;
    const int left = cx > preview_cells ? cx - preview_cells : 0;
    const int top = cz > preview_cells ? cz - preview_cells : 0;
    const int right = cx + preview_cells < columns ? cx + preview_cells : columns - 1;
    const int bottom = cz + preview_cells < rows ? cz + preview_cells : rows - 1;
    uint32_t nearby = 0;
    for (int row = top; row <= bottom; ++row) {
        const float dz = distance_to_interval(z, (float)row, (float)(row + 1));
        for (int col = left; col <= right; ++col) {
            const float dx = distance_to_interval(x, (float)col, (float)(col + 1));
            if (dx * dx + dz * dz > preview_cells * preview_cells) continue;
            // A map cell packs its sector in five bits and its visibility-table index above them.
            const uint32_t code = MEM16(cells + ((uint32_t)row * columns + col) * 12 + 6);
            const uint32_t bit = 1u << (code & 31), index = code >> 5;
            if (((native_sectors | nearby) & bit) || index >= count) continue;
            if (MEM32(table + index * 4) & native_sectors) nearby |= bit;
        }
    }
    if (story_museum_active()) nearby &= museum_public_sectors;
    view.additional_sectors = nearby;
    return view;
}

int recomp_nearby_scenery(const SceneVisibility *view, uint32_t record) {
    if (!(view->additional_sectors & MEM32(record + 4))) return 0;
    const uint32_t flags = MEM32(record);
    if (!(flags & 1) || (flags & 0x100) || (int16_t)MEM16(record + 0x0c) < 0) return 0;
    const uint32_t meshes = MEM32(TITLE_DATA(0x163e6b4));
    if (!meshes) return 0;
    const uint32_t instance = meshes + MEM32(record + 8) * 84u;
    // Only the identity instances have mesh bounds already expressed in world space.
    if (!MEM8(instance + 0x40)) return 0;
    const uint32_t mesh = MEM32(instance + 0x44);
    if (!mesh) return 0;
    float distance_sq = 0;
    for (int i = 0; i < 3; ++i) {
        const float low = MEMF(mesh + 0x24 + i * 4), high = MEMF(mesh + 0x30 + i * 4);
        if (!(low <= high)) return 0;
        const float d = distance_to_interval(view->eye[i], low, high);
        distance_sq += d * d;
    }
    return distance_sq <= scenery_distance * scenery_distance;
}

int recomp_nearby_actor(const SceneVisibility *view, uint32_t sector_visibility, uint32_t record) {
    if (!(view->additional_sectors & sector_visibility)) return 0;
    const float dx = MEMF(record + 0xf0) - view->eye[0];
    const float dy = MEMF(record + 0xf4) - view->eye[1];
    const float dz = MEMF(record + 0xf8) - view->eye[2];
    return dx * dx + dy * dy + dz * dz <= actor_distance * actor_distance;
}
