#include "game_audio_options.h"
#include <atomic>
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <cstring>
#include <fstream>
#include <cstdio>
#include "apu/apu.h"
extern "C" {
#include "apu/apu_xaudio2.h"
}

namespace {
std::atomic<long> movieVolume{0};
std::mutex gainLock;
float masterGain = 1.f;
unsigned sceneGain=256;
bool backgroundMute = false;

void applyGain() {
    float gain = backgroundMute ? 0.f : masterGain;
    xa2_set_gain(gain * (float(sceneGain)/256.f));
    movieVolume.store(gain > 0.f ? std::lround(2000.f * std::log10(gain)) : -10000L);
}
int achievementVoice = -1;
int wardrobeVoice = -1;
int vortexVoice = -1;
}

std::vector<int16_t> game_audio_load_effect(const char *path) {
    std::ifstream file(path, std::ios::binary);
    char header[12];
    if (!file.read(header, 12) || std::memcmp(header, "RIFF", 4) ||
            std::memcmp(header + 8, "WAVE", 4))
        return {};
    bool formatOK = false;
    char tag[4];
    uint32_t size;
    while (file.read(tag, 4) && file.read(reinterpret_cast<char *>(&size), 4) &&
                  size <= 4 * 1024 * 1024) {
        if (!std::memcmp(tag, "fmt ", 4) && size >= 16) {
            uint16_t fmt[8];
            if (!file.read(reinterpret_cast<char *>(fmt), 16))
                return {};
            formatOK = fmt[0] == 1 && fmt[1] == 1 && fmt[2] == 24000 && fmt[3] == 0 &&
                                  fmt[7] == 16;
            file.seekg((size + 1u) / 2 * 2u - 16, std::ios::cur);
        } else if (!std::memcmp(tag, "data", 4) && formatOK && size > 0 &&
                              !(size & 1)) {
            std::vector<int16_t> pcm(size / 2);
            if (file.read(reinterpret_cast<char *>(pcm.data()), size))
                return pcm;
            return {};
        } else
            file.seekg((size + 1u) / 2 * 2u, std::ios::cur);
    }
    return {};
}

void game_audio_init_achievement() {
    // Reserve this one-shot on the startup thread, before the title can
    // allocate DirectSound voices. The PCM stays valid across scene loads.
    static const auto cue = game_audio_load_effect("media/achievement-groovy.wav");
    if (achievementVoice >= 0 || cue.empty()) return;
    achievementVoice = apu_mixer_alloc_voice();
    if (achievementVoice < 0) return;
    auto *voice = apu_mixer_get_voice(achievementVoice);
    voice->pcm_data = cue.data();
    voice->pcm_bytes = static_cast<uint32_t>(cue.size() * sizeof(int16_t));
    voice->num_channels = 1;
    voice->sample_rate = 24000;
}

void game_audio_play_achievement(float effectsVolume) {
    if (achievementVoice < 0 || effectsVolume <= 0.f) return;
    apu_mixer_stop(achievementVoice);
    apu_mixer_get_voice(achievementVoice)->volume = .08f * effectsVolume;
    apu_mixer_set_position(achievementVoice,0);
    apu_mixer_play(achievementVoice,0);
}

void game_audio_init_wardrobe() {
    if (wardrobeVoice >= 0) return;
    static const int16_t silence = 0;
    // A stopped slot stays reserved only while it has a PCM buffer.
    for (int *channel : {&wardrobeVoice, &vortexVoice}) {
        *channel = apu_mixer_alloc_voice();
        if (*channel < 0) return;
        auto *v = apu_mixer_get_voice(*channel);
        v->pcm_data = &silence;
        v->pcm_bytes = sizeof(silence);
        v->sample_rate = 24000;
        v->num_channels = 1;
    }
}

namespace {
void playWardrobeCue(int channel, const std::vector<int16_t> &cue, float gain, unsigned rate = 24000) {
    if (channel < 0 || cue.empty()) return;
    apu_mixer_stop(channel);
    if (gain <= 0.f) return;
    auto *voice = apu_mixer_get_voice(channel);
    voice->pcm_data = cue.data();
    voice->pcm_bytes = static_cast<uint32_t>(cue.size()*sizeof(int16_t));
    voice->num_channels = 1;
    voice->sample_rate = rate;
    voice->volume = gain;
    apu_mixer_set_position(channel,0);
    apu_mixer_play(channel,0);
}

// The two tracks share a timeline, including the pauses between cues.
// Start both on the first shot so a slow frame can't trigger a late line.
struct RevealTrack {
    std::vector<int16_t> pcm;
    std::vector<int16_t> tail;

    void stop(int channel) {
        auto *voice = apu_mixer_get_voice(channel);
        if (!voice || pcm.empty() || voice->pcm_data != pcm.data()) return;
        apu_mixer_stop(channel);
        uint32_t bytes = 0;
        apu_mixer_get_state(channel, &bytes, nullptr, nullptr);
        const size_t first = bytes / sizeof(int16_t);
        if (!first || first >= pcm.size()) return; // Naturally finished or never started.

        // Ease out 32 ms from the exact sample where the skip interrupted us.
        // Keep the fade alive for the mixer, without touching the room music.
        tail.resize(std::min<size_t>(768, pcm.size() - first));
        for (size_t i = 0; i < tail.size(); ++i)
            tail[i] = int16_t(pcm[first+i] * (1.f - float(i+1)/float(tail.size())));
        playWardrobeCue(channel, tail, voice->volume);
    }
};
// A short latch double-click, then the irregular stick/slip of the hinges.
// Generate once at the mixer's cue rate so the tour needs no extra files.
static std::vector<int16_t> doorSound() {
    constexpr int rate=24000;
    constexpr float tau=6.2831853f;
    std::vector<int16_t> samples(rate*23/10);
    unsigned seed=1703;
    float wood=0.f, phase=0.f;
    for (int i=0;i<int(samples.size());++i) {
        const float t=float(i)/rate;
        seed=1664525u*seed+1013904223u;
        const float noise=float(seed>>8)/8388608.f-1.f;
        wood+=.14f*(noise-wood);
        float sample=0.f;
        for (float start : {0.f,.098f}) {
            const float s=t-start;
            if (s<0.f || s>.38f) continue;
            const float hz=start==0.f ? 214.f : 91.f;
            sample+=std::exp(-24.f*s)*(.35f*std::sin(tau*hz*s)+.8f*wood)
                  + std::exp(-110.f*s)*(.45f*noise+.25f*std::sin(tau*1475.f*s));
        }
        const float sweep=std::max(0.f,std::min(1.f,(t-.13f)/1.78f));
        const float pressure=std::sin(sweep*3.1415927f);
        phase+=(48.f+56.f*pressure+14.f*std::sin(13.f*t)+85.f*wood)/rate;
        phase-=std::floor(phase);
        const float scrape=std::exp(-6.f*phase)*std::sin(tau*4.f*phase);
        sample+=pressure*(.5f+.26f*std::sin(24.f*t)+.2f*std::sin(37.f*t))*(wood+.48f*scrape);
        // Two early reflections in the stone hall.
        if (i>=1152) sample+=.21f*samples[i-1152]/14000.f;
        if (i>=1968) sample+=.13f*samples[i-1968]/14000.f;
        samples[i]=int16_t(14000.f*std::max(-2.f,std::min(2.f,sample)));
    }
    return samples;
}
struct CrownAudio {
    RevealTrack effects{game_audio_load_effect("media/museum/crown-ash.wav"), {}};
    RevealTrack music{game_audio_load_effect("media/museum/crown-score.wav"), {}};
};
CrownAudio &crownAudio() {
    static CrownAudio audio;
    return audio;
}
}

void game_audio_museum_door(float effectsVolume) {
    if (wardrobeVoice<0) return;
    static RevealTrack door{doorSound(), {}};
    if (effectsVolume<=0.f) door.stop(wardrobeVoice);
    else playWardrobeCue(wardrobeVoice,door.pcm,.55f*effectsVolume);
}

void game_audio_museum_reveal(float effectsVolume, float musicVolume) {
    const auto &cue = crownAudio();
    playWardrobeCue(wardrobeVoice, cue.effects.pcm, .60f*effectsVolume);
    playWardrobeCue(vortexVoice, cue.music.pcm, .38f*musicVolume);
}

void game_audio_stop_museum_reveal() {
    auto &cue = crownAudio();
    cue.effects.stop(wardrobeVoice);
    cue.music.stop(vortexVoice);
}

// Museum inspections and the wardrobe portal are mutually exclusive. Reuse
// the reserved Ash channel so a visit never consumes a campaign dialogue slot.
void game_audio_museum_recollection(unsigned id, float effectsVolume) {
    if (wardrobeVoice < 0) return;
    if (!id) {
        apu_mixer_stop(wardrobeVoice);
        return;
    }
    static const std::vector<int16_t> lines[] = {
        game_audio_load_effect("media/museum/payne.wav"),     // M3_ASH_24
        game_audio_load_effect("media/museum/eldridge.wav"),  // M4_ASH_44
        game_audio_load_effect("media/museum/trisha.wav"),    // M6_ASH_03B
    };
    if (id > std::size(lines)) return;
    const auto &line = lines[id-1];
    if (line.empty()) {
        std::fprintf(stderr, "[MUSEUM] Missing Ash recording %u\n", id);
        return;
    }
    playWardrobeCue(wardrobeVoice, line, .60f*effectsVolume);
    std::fprintf(stderr, "[MUSEUM] Ash recollection %u (%zu samples, gain %.2f)\n",
                 id, line.size(), .60f*effectsVolume);
}

// Real victories stay in the game mixer. The false finish and its answer
// are timed to the movie, so pausing or skipping it also stops the dialogue.
extern "C" void game_audio_lake_victory(int afterLightning, float effectsVolume) {
    if (wardrobeVoice < 0 || effectsVolume <= 0.f) return;
    const auto costume = recomp_debug_ash_costume();
    static constexpr const char *voices[] = {"ash", "ashley", "deadite"};
    const unsigned index = recomp_use_ashley_voice(costume) ? 1 : costume == ASH_DEADITE ? 2 : 0;
    const char *voice = voices[index];
    const char *cue = afterLightning ? "final" : "victory";
    static std::vector<int16_t> lines[2][std::size(voices)];
    auto &line = lines[afterLightning != 0][index];
    if (line.empty()) {
        const auto path = std::string("media/crystal-lake/") + cue + "-" + voice + ".wav";
        line = game_audio_load_effect(path.c_str());
        if (line.empty()) {
            std::fprintf(stderr, "[LAKE] Missing victory recording %s\n", path.c_str());
            return;
        }
    }
    playWardrobeCue(wardrobeVoice, line, .60f * effectsVolume);
    std::fprintf(stderr, "[LAKE] Ash %s (%s, %zu samples)\n", cue, voice, line.size());
}

void game_audio_portal_greeting(AshCostume costume, float effectsVolume) {
    static const auto ash = game_audio_load_effect("media/costumes/equip/vortex-ash.wav");
    static const auto ashley = game_audio_load_effect("media/costumes/equip/vortex-ashley.wav");
    playWardrobeCue(wardrobeVoice, recomp_use_ashley_voice(costume) ? ashley : ash,
                    .60f*effectsVolume, costume == ASH_DEADITE ? 21120 : 24000);
}

void game_audio_portal_yell(AshCostume costume, float effectsVolume) {
    static const auto ash = game_audio_load_effect("media/costumes/equip/vortex-caught-ash.wav");
    static const auto ashley = game_audio_load_effect("media/costumes/equip/vortex-caught-ashley.wav");
    playWardrobeCue(wardrobeVoice, recomp_use_ashley_voice(costume) ? ashley : ash,
                    .68f*effectsVolume, costume == ASH_DEADITE ? 21120 : 24000);
}

void game_audio_portal_swell(float effectsVolume) {
    static const auto swell = game_audio_load_effect("media/costumes/equip/vortex-open.wav");
    playWardrobeCue(vortexVoice, swell, .32f*effectsVolume);
}

void game_audio_play_costume(AshCostume costume, float effectsVolume) {
    static constexpr const char *files[] = {
        "original", "medieval", "deadite", "ashley", "crystal-lake", "elm-street", "s-mart",
        "the-king", "original", "medieval", "medieval"
    };
    static_assert(std::size(files) == ASH_COSTUME_COUNT);
    if (wardrobeVoice < 0 || unsigned(costume) >= std::size(files)) return;
    static std::array<std::vector<int16_t>, ASH_COSTUME_COUNT> cues;
    if (ashley_costume(costume) && !recomp_use_ashley_voice(costume)) costume = ASH_ORIGINAL;
    auto &cue = cues[costume];
    auto *voice = apu_mixer_get_voice(wardrobeVoice);
    int active = 0;
    apu_mixer_get_state(wardrobeVoice, nullptr, &active, nullptr);
    if (effectsVolume > 0 && active && voice->pcm_data == cue.data()) return;
    if (effectsVolume <= 0) { apu_mixer_stop(wardrobeVoice); return; }
    if (cue.empty()) {
        const auto path = std::string("media/costumes/equip/") + files[costume] + ".wav";
        cue = game_audio_load_effect(path.c_str());
        if (cue.empty()) return;
    }
    playWardrobeCue(wardrobeVoice,cue,.60f*effectsVolume);
}

// Neither the wardrobe nor the gallery is active in Survival. Use their two
// reserved channels so turning a leaf never steals a live enemy voice.
void game_audio_page_turn(float effectsVolume) {
    static const auto paper=game_audio_load_effect("media/page-flip-03.wav");
    playWardrobeCue(vortexVoice,paper,.76f*effectsVolume);
}

void game_audio_take_page(AshCostume costume, bool legendary, float effectsVolume) {
    // These short takes are already prepared from the player's voice banks.
    // Preserve the outfit voice setting and keep dialogue off the paper track.
    static unsigned next=0;
    const unsigned turn=next++;
    // Match Ash's page reactions to the quietest take ("Let's dance").
    // The portal recording runs about 6 dB hotter. Trim only its book use.
    const bool ashley=recomp_use_ashley_voice(costume);
    const float greeting=effectsVolume*(ashley ? 1.f : .51f);
    if (ashley || costume==ASH_DEADITE) {
        if (turn%2) game_audio_play_costume(costume,effectsVolume);
        else game_audio_portal_greeting(costume,greeting);
        return;
    }
    static bool hailed=false;
    if (legendary && !hailed) {
        game_audio_play_costume(ASH_MEDIEVAL,.75f*effectsVolume); // All hail the king.
        hailed=true;
        return;
    }
    hailed=false;
    switch (turn%3) {
        case 0: game_audio_portal_greeting(ASH_ORIGINAL,greeting); break;
        case 1: game_audio_play_costume(ASH_THE_KING,effectsVolume); break;
        case 2: game_audio_play_costume(ASH_ORIGINAL,.85f*effectsVolume); break;
    }
}

void game_audio_volume(float level, bool muted) {
    std::lock_guard<std::mutex> lock(gainLock);
    masterGain = muted ? 0.f : level * level;
    applyGain();
}

void game_audio_scene_gain(unsigned level) {
    std::lock_guard<std::mutex> lock(gainLock);
    if (level==sceneGain) return;
    sceneGain=level;
    applyGain();
}

void game_audio_focus_mute(bool mute) {
    std::lock_guard<std::mutex> lock(gainLock);
    if (mute == backgroundMute) return;
    backgroundMute = mute;
    applyGain();
}

extern "C" long game_audio_movie_volume() { return movieVolume.load(); }
