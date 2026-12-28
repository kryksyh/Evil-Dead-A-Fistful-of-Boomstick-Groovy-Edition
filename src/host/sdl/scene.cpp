#include "scene.h"
#include "gameplay.h"
#include <mutex>

namespace {
std::mutex sceneLock;
host::View current;
uint32_t activeBase, activeBytes;
}

void register_stage_lights(const void *graphics, uint32_t bytes, uint32_t base) {
    const auto &catalog = lighting::stages();
    static std::vector<host::Scene> scenes(catalog.size());
    std::lock_guard<std::mutex> lock(sceneLock);
    if (base < uint64_t(activeBase) + activeBytes && activeBase < uint64_t(base) + bytes) {
        current = {};
        activeBytes = 0;
    }
    for (size_t i = 0; i < catalog.size(); ++i) {
        auto &stage = catalog[i];
        auto &h = stage.header;
        if (bytes != h.resident && bytes != h.reserved && bytes != ((h.resident + 127) & ~127u) &&
            bytes != ((h.reserved + 127) & ~127u)) continue;
        if (bytes < 4 || h.signatureOffset > bytes - 4) continue;
        uint32_t word;
        std::memcpy(&word, static_cast<const uint8_t *>(graphics) + h.signatureOffset, 4);
        if (word != h.signature) continue;
        auto &scene = scenes[i];
        // Once published, this stage's spatial grid is immutable.
        if (!scene.rig.grid[2]) lighting::buildRig(stage.lights, h.district, scene.rig, scene.grid);
        current = {&scene, {}};
        current.camera.stage = i + 1;
        activeBase = base;
        activeBytes = bytes;
        std::fprintf(stderr, "[Lights] district %u, %zu fixtures\n", h.district, stage.lights.size());
        return;
    }
}

extern "C" void recomp_capture_stage_camera() {
    std::lock_guard<std::mutex> lock(sceneLock);
    if (!current.scene) return;
    auto &cam = current.camera;
    std::memcpy(cam.view.data(), gameplay::guest<float>(TITLE_DATA(0x1651df4)), 64);
    std::memcpy(cam.projection.data(), gameplay::guest<float>(TITLE_DATA(0x1370340)), 64);
    cam.actor = gameplay::playerActor();
    if (cam.actor) std::memcpy(cam.player, gameplay::guest<float>(cam.actor + 0x98), 12);
}

host::View host::capture_view() {
    std::lock_guard<std::mutex> lock(sceneLock);
    return current;
}
