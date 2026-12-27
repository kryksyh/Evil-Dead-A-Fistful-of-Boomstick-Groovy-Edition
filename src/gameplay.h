#pragma once
#include "title_revision.h"
#include "achievements.h"
#include "boss_rush.h"
#include "story_progress.h"
#include "survival.h"
#include <cstddef>
#include <cstdint>

extern "C" ptrdiff_t xbox_GetMemoryOffset(void);
extern "C" int recomp_jason_arcade;

// Shared guest state queries. Call on the simulation thread or under the frontend lock.
namespace gameplay {
template<class T> T *guest(uint32_t va) {
    return reinterpret_cast<T *>(static_cast<uintptr_t>(va) + xbox_GetMemoryOffset());
}
inline uint32_t playerActor() {
    const uint32_t actor = *guest<uint32_t>(TITLE_DATA(0x1619bdc));
    return actor >= 0x80000000u && actor <= 0x83ffff00u &&
           actor == *guest<uint32_t>(TITLE_DATA(0x1651e78)) ? actor : 0;
}
inline bool nativeNotebookOpen() {
    // The notebook runs its own input loop with Ash and his camera still attached.
    return *guest<uint32_t>(TITLE_DATA(0x163d388)) != 0; // retail getter 0x3B9F0
}
inline bool playerHasControl(uint32_t actor) {
    return actor && !*guest<uint32_t>(TITLE_DATA(0x163d21c)) && !*guest<uint32_t>(TITLE_DATA(0x165a040)) &&
           !*guest<uint32_t>(TITLE_DATA(0x16379ac)) && !*guest<uint32_t>(TITLE_DATA(0x1628158)) && !nativeNotebookOpen();
}
inline bool cinematicCameraActive() {
    return *guest<uint32_t>(TITLE_DATA(0x1609e20)) != 0;
}

inline void tickChallenges(uint32_t actor, float step, bool teleporting) {
    const bool rush=boss_rush_active();
    const bool assisted=achievements_assisted() || teleporting;
    // Survival keeps cheat medals on a separate board. Debug teleports
    // still invalidate both boards.
    if (survival_active()) survival_tick(step,teleporting);
    else {
        const bool arcade=!rush && !recomp_jason_arcade && (*guest<unsigned>(TITLE_DATA(0x165a08c))&1u)
            && !story_museum_active() && *guest<unsigned>(TITLE_DATA(0x16d5d0))==1;
        const bool live=arcade && playerHasControl(actor) && !cinematicCameraActive()
            && !(*guest<uint8_t>(TITLE_DATA(0x162c9a8))&8);
        survival_arcade_tick(live ? step : 0,arcade);
    }
    if (rush) boss_rush_tick(step,playerHasControl(actor),assisted,
                             actor ? *guest<int16_t>(actor+0x110) : -1);
}

inline void sampleAchievements(uint32_t actor) {
    const uint32_t playerState=*guest<uint32_t>(TITLE_DATA(0x1619bd8));
    if (!survival_active() && !boss_rush_active() && !story_museum_active() && playerState && !*guest<uint32_t>(TITLE_DATA(0x165a040)))
        achievements_sample(guest<char>(TITLE_DATA(0x163e5a0)),*guest<int16_t>(actor+0x110),
            *guest<uint16_t>(playerState+0xfc),*guest<float>(TITLE_DATA(0x16041c4)),
            guest<uint32_t>(TITLE_DATA(0x1603dc0)),guest<uint32_t>(TITLE_DATA(0x16041e4)));
}
}
