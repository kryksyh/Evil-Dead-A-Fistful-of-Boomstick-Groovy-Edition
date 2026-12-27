#pragma once
#ifdef __cplusplus
#include "debug_menu.h"
#include <cstdint>
#include <string>
#include <vector>

std::vector<int16_t> game_audio_load_effect(const char *path);
void game_audio_init_achievement();
void game_audio_play_achievement(float effectsVolume);
void game_audio_init_wardrobe();
void game_audio_page_turn(float effectsVolume);
void game_audio_take_page(AshCostume costume, bool legendary, float effectsVolume);
void game_audio_museum_recollection(unsigned id, float effectsVolume);
void game_audio_museum_door(float effectsVolume);
void game_audio_museum_reveal(float effectsVolume, float musicVolume);
void game_audio_stop_museum_reveal();
void game_audio_play_costume(AshCostume costume, float effectsVolume);
void game_audio_portal_greeting(AshCostume costume, float effectsVolume);
void game_audio_portal_yell(AshCostume costume, float effectsVolume);
void game_audio_portal_swell(float effectsVolume);
void game_audio_volume(float level, bool muted);
void game_audio_focus_mute(bool mute);
void game_audio_scene_gain(unsigned level);
extern "C" {
#endif
void game_audio_lake_victory(int afterLightning, float effectsVolume);
long game_audio_movie_volume(void);
#ifdef __cplusplus
}
#endif
