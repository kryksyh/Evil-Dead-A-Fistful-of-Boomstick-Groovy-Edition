#pragma once
#ifdef __cplusplus
#include <string>
#include <vector>

struct GameAudioDevice {
    std::wstring id, name, directSoundGuid;
};
std::vector<GameAudioDevice> game_audio_devices();
bool game_audio_select(const GameAudioDevice &device);
extern "C" {
#endif
struct IGraphBuilder;
void game_audio_prepare_movie(struct IGraphBuilder *graph);
#ifdef __cplusplus
}
#endif
