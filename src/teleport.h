#pragma once
#include "gameplay.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

// Shared by the native menus. All reads/writes are on the simulation
// thread or under the frontend lock. A request lasts only until resume.
namespace gameplay {
class Teleport {
public:
    using Point = std::array<float, 3>;
    static constexpr const char *labels[] = {
        "Set bookmark here", "Return to bookmark", "Return to load position", "TV station gates"
    };
    int count() const { return outskirts ? 4 : 3; }
    bool queued() const { return resumeActor != 0; }
    bool waiting() const { return queued() && *guest<uint32_t>(TITLE_DATA(0x163d21c)); }
    void cancel() { resumeActor = 0; }

    const char *choose(unsigned index) {
        if (index >= unsigned(count())) return "Invalid destination";
        if (!hasStart || !*guest<uint32_t>(TITLE_DATA(0x163d21c)) ||
            *guest<uint32_t>(TITLE_DATA(0x1634b44)) != 0x20) return "Load a level to teleport";
        uint32_t actor = playerActor();
        if (!actor) return "Load a level to teleport";
        if (index == 0) {
            std::memcpy(mark.data(), guest<float>(actor + 0x98), sizeof mark);
            hasMark = true;
            return "Bookmark set";
        }
        if (index == 1 && !hasMark) return "Set a bookmark first";
        // This position is on the street side of the locked gates.
        destination = index == 1 ? mark : index == 2 ? start : Point{1506.f, 65.27f, 1635.f};
        resumeActor = actor;
        return "Resume to teleport";
    }

    bool position(uint32_t actor, Point &out) {
        if (playerHasControl(actor) && (!queued() || actor == resumeActor)) {
            std::memcpy(out.data(), guest<float>(actor + 0x98), sizeof out);
            if ((out[0] != 0 || out[2] != 0) &&
                std::all_of(out.begin(), out.end(), [](float x) { return std::isfinite(x); }))
                return true;
        }
        cancel();
        return false;
    }

    // Call only after position() confirms control and the actor's identity.
    bool update(uint32_t actor, const Point &pos) {
        if (!hasStart) {
            start = pos;
            hasStart = true;
            constexpr char path[] = "MAPS\\BINXMF\\EDMAP1.BIN";
            const char *map = guest<char>(TITLE_DATA(0x163e5a0));
            outskirts = std::equal(path, path + sizeof path, map, [](char a, char b) {
                return a == (b >= 'a' && b <= 'z' ? b - 'a' + 'A' : b);
            });
            return true;
        }
        if (!queued() || actor != resumeActor) return false;
        for (auto offset : {0x88, 0x98})
            std::memcpy(guest<float>(actor + offset), destination.data(), sizeof destination);
        cancel();
        return true;
    }

private:
    Point start{}, mark{}, destination{};
    uint32_t resumeActor = 0;
    bool hasStart = false, hasMark = false, outskirts = false;
};
}
