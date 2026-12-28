#pragma once
#include "debug_menu.h"
#include "achievements.h"
#include <iterator>
#include <string>

namespace wardrobe {
constexpr const wchar_t *outfits[] = {L"Original Ash", L"Medieval Ash", L"Deadite Ash", L"Ashley K. Williams", L"Crystal Lake Ash", L"Elm Street Ash", L"S-Mart Ash",
                                     L"The King", L"Presidential Ash", L"Latverian Ash", L"Hail to the King Ash"};
constexpr const wchar_t *outfitDescriptions[] = {
    L"Blue work shirt, leather harness, and enough bad luck to fill the Necronomicon. Just another shift for Ash.",
    L"A hero from another time, armed with medieval steel and an attitude that never goes out of style. Hail to the king, baby!",
    L"The shirt is Ash's. So is the chainsaw. That grin belongs to something else. Dead by dawn!",
    L"Ashley K. Williams has a boomstick, a chainsaw, and a whole other world of Deadites to deal with.",
    L"Half of Jason's hockey mask is still back at Crystal Lake. Ash wears the half his boomstick missed.",
    L"Freddy wants his fedora back. Ash hung the glove on his belt and told him he'd sleep on it.",
    L"Ash is back on the clock in Housewares. For assistance with a Deadite, please stand behind the yellow line.",
    L"Rhinestones, a red sash and two gold guitars on the cape. Housewares is putting on one hell of a show.",
    L"Stars on one shoulder, a red tie and polished black shoes. The candidate from Housewares would like your vote.",
    L"Ash swiped the armor, kept the cape and ditched the mask. Why cover up a chin like that?",
    L"Two trips through hell and all Ash got was this lousy crown. And a gold chainsaw. And a gold boomstick.",
};
static_assert(std::size(outfits) == ASH_COSTUME_COUNT && std::size(outfitDescriptions) == ASH_COSTUME_COUNT);
inline std::wstring costumeRequirement(AshCostume outfit, const achievements::CostumeProgress &progress) {
    switch (outfit) {
    case ASH_MEDIEVAL: return L"Defeat Nathaniel Payne to reach Colonial Dearborn.";
    case ASH_ROYAL: return L"Complete New Game+ to unlock this outfit and its museum display.";
    case ASH_DOOM: return L"Defeat Eldridge in the Civil War Showdown.";
    case ASH_DEADITE: return L"Clear all five Arcade challenges in one area at any rank.\nBest area  " +
                            std::to_wstring(progress.bestAreaClears) + L" / 5";
    case ASH_ASHLEY_K: return L"Complete Story Mode once.";
    case ASH_CRYSTAL_LAKE: return L"Take a trip to Crystal Lake";
    case ASH_ELM_STREET: return progress.storyCleared ? L"Defeat all three bosses in one Boss Rush."
                                                     : L"Finish Story Mode to open Boss Rush.\nThen beat all three bosses in one run.";
    case ASH_S_MART: return L"Earn One Tough S-Mart Clerk by maxing out Ash's health capacity in Story Mode.";
    case ASH_THE_KING: return L"Earn an A rank on Stunning Performance in Colonial Dearborn Arcade (stage 2).";
    case ASH_PRESIDENTIAL: return L"Clear one Arcade challenge in each of the six areas, at any rank.\nAreas won  " +
                                 std::to_wstring(progress.areasCleared) + L" / 6";
    default: return {};
    }
}
}
