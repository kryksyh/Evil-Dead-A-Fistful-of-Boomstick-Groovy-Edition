#include "title_revision.h"
#include "host/strings.h"
#include "ash_voice.h"
#include "sound_event.h"
#include "dialogue_audio.h"
#include "ashley_voice.h"
#include "platform/host_time.h"
#include "apu/apu.h"
#include "debug_menu.h"
#include "game_audio_options.h"
extern "C" {
#include "jason_arcade.h"
}
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

extern "C" ptrdiff_t xbox_GetMemoryOffset(void);

namespace {
template<class T> const T *guest(uint32_t address) {
    return reinterpret_cast<const T *>(uintptr_t(address) + xbox_GetMemoryOffset());
}
uint32_t word(uint32_t address) { return *guest<uint32_t>(address); }

using game_audio::eventHash;
const std::unordered_set<uint32_t> playerVocals = {
    eventHash("ASH_ATTACK_HEAVY"), eventHash("ASH_ATTACK_LIGHT"), eventHash("ASH_ATTACK_MEDIUM"),
    eventHash("ASH_BREATHING"), eventHash("ASH_CANT"), eventHash("ASH_CANT_HE"),
    eventHash("ASH_CANT_SHE"), eventHash("ASH_CANT_THEY"), eventHash("ASH_COMBO"),
    eventHash("ASH_COMEBACK"), eventHash("ASH_DEATHPANG"), eventHash("ASH_DEATHSIGH"),
    eventHash("ASH_ENGINEERING"), eventHash("ASH_EXSANG"), eventHash("ASH_FAIL"),
    eventHash("ASH_FAIL_FATAL"), eventHash("ASH_FAIL_SIGH"), eventHash("ASH_GET_ITEM"),
    eventHash("ASH_GET_WEAPON"), eventHash("ASH_GRAB_FALL"), eventHash("ASH_GRAB_FREE"),
    eventHash("ASH_GRAB_STRUGGLE"), eventHash("ASH_HURT_FLINCH"), eventHash("ASH_IDLE"),
    eventHash("ASH_KILL"), eventHash("ASH_OUTOFBREATH"), eventHash("ASH_SAVE_FAIL"),
    eventHash("ASH_SPELL_LIGHTNING"), eventHash("ASH_TAUNT"), eventHash("ASH_THROW_LIGHT"),
    eventHash("ASH_THRUSTATTK"), eventHash("ASH_VORTEX_CAUGHT"), eventHash("ASH_VORTEX_FALL")
};
std::unordered_set<uint32_t> dialogue;
bool trace;

// The title binds its channel, DirectSound configures the routing, then the XDK
// assigns the hardware slot. Buffers and streams both reuse slots between actors.
thread_local bool bindingAsh;
thread_local unsigned bindingStep;
thread_local uint32_t bindingDialogue;
std::mutex routeMutex;
std::unordered_map<uint32_t, uint32_t> routeSettings;
std::unordered_map<uint32_t,uint32_t> dialogueSettings;
uint32_t nextBinding;
constexpr uint32_t serialMask = 0x0fffffffu;
std::array<std::atomic<uint32_t>, 256> slotBinding{};
std::atomic<bool> ashleyReady{false};
std::array<std::vector<int16_t>,6> lakeSteps;

unsigned lakeFootstep(const char *bank, uint32_t hash) {
    if (!recomp_jason_arcade || host_strncasecmp(bank,"La.",3)) return 0;
    bool player = hash == eventHash("ASH_WALK_CONC") || hash == eventHash("ASH_RUN_CONC");
    if (!player && hash != eventHash("AI_WALK_CONC") && hash != eventHash("AI_RUN_CONC"))
        return 0;
    uint32_t actor = player ? word(TITLE_DATA(0x1619bdc)) : recomp_jason_actor();
    if (!actor) return 0;
    float x = *guest<float>(actor+0x98)-700.f;
    float y = *guest<float>(actor+0x9c)-52.f;
    float z = *guest<float>(actor+0xa0)-1570.f;
    bool dock = y > 1.25f && ((z >= -75 && z <= 9 &&
        ((x >= -49.5f && x <= -38.5f) || (z >= -72 && x >= -1.5f && x <= 9.5f))) ||
        (z >= 9 && z <= 20 && ((x >= -49.5f && x <= -14) || (x >= -8 && x <= 14.5f))));
    // The snowbank above the lake keeps its ordinary outdoor footfalls.
    if (!dock && y > 1.25f) return 0;
    static thread_local unsigned variant[2]{};
    unsigned cue = (dock ? 3u : 0u) + variant[player]++ % 3;
    return lakeSteps[cue].empty() ? 0 : 1+cue;
}

void ashleyBlock(unsigned slot, uint32_t address, uint8_t *block) {
    if (slot >= slotBinding.size()) return;
    const uint32_t binding = slotBinding[slot].load(std::memory_order_relaxed);
    if (!binding || binding > serialMask || !recomp_use_ashley_voice(recomp_debug_ash_costume()) ||
        !ashleyReady.load(std::memory_order_acquire)) return;
    if (replaceAshleyBlock(slot, binding, address, block) && trace) {
        static std::array<uint32_t, 256> reported{};
        if (reported[slot] != binding) {
            reported[slot] = binding;
            std::fprintf(stderr, "[ASH-VOICE] Ashley playback binding %u slot %u\n", binding, slot);
        }
    }
}

bool voicedEvent(uint32_t channel) {
    uint32_t voice = word(channel + 0x28);
    if (!voice) return false;
    uint32_t instance = word(voice + 0xa4);
    constexpr uint32_t pool = TITLE_DATA(0x13cec20), stride = 0x198;
    if (instance - pool >= 256 * stride || (instance - pool) % stride || !word(instance))
        return false;
    uint32_t event = word(instance + 8);
    if (!event || !word(event + 0x80)) return false;
    const char *bank = guest<char>(word(event + 0x80));
    uint32_t hash = word(event + 0x84);
    if (!host_strncasecmp(bank,"vo.",3)) bindingDialogue=hash;
    bindingStep = lakeFootstep(bank, hash);
    bool ash = (!host_strncasecmp(bank, "vo.", 3) && dialogue.count(hash)) ||
               (!host_strncasecmp(bank, "ashA.", 5) && playerVocals.count(hash)) ||
               (!host_strncasecmp(bank, "La.", 3) && hash == eventHash("QUIT_QUERY"));
    if (trace) std::fprintf(stderr,"[ASH-VOICE] bank %.12s event %08x speaker %s\n",
                            bank,hash,ash ? "Ash" : "other");
    if (trace && ash && hash == eventHash("ASH_KILL") && word(instance+0x24))
        std::fprintf(stderr, "[ASH-VOICE] kill take %u\n",word(word(instance+0x24)+4));
    return ash;
}

struct VoiceHistory {
    // Two overlapping reads from the same delay line lower the double's pitch
    // while the dry voice and the Xbox playback clock keep the original timing.
    std::array<float, 2048> delay{};
    float envelope = 0.f;
    unsigned cursor = 0;
    float phase = 0.f;
    uint32_t binding = 0;
    float tap(float position) const {
        float age = 24.f + 1728.f * position;
        unsigned whole = static_cast<unsigned>(age);
        float a = delay[(cursor - whole) & 2047];
        float b = delay[(cursor - whole - 1) & 2047];
        return a + (age - whole) * (b - a);
    }
    float doubleVoice(float input) {
        delay[cursor] = input;
        float other = phase < .5f ? phase + .5f : phase - .5f;
        float weight = 1.f - std::abs(2.f * phase - 1.f);
        float low = weight * tap(phase) + (1.f - weight) * tap(other);
        cursor = (cursor + 1) & 2047;
        phase += (1.f - .74f) / 1728.f;
        if (phase >= 1.f) phase -= 1.f;
        return (1.6f * low) / (1.f + .8f * std::abs(low));
    }
};
std::array<VoiceHistory, 256> histories;
// Millisecond sample time and 12-bit dry voice amplitude travel together.
std::array<std::atomic<uint64_t>, 256> mouthSamples{};

void filter(unsigned slot, float (*frames)[2], unsigned count) {
    if (slot >= histories.size()) return;
    if (dialogue_audio_owns(slot)) {
        std::memset(frames,0,count*sizeof(*frames));
        return;
    }
    auto &history = histories[slot];
    uint32_t binding = slotBinding[slot].load(std::memory_order_relaxed);
    if (!binding || !count) {
        history.binding = 0;
        return;
    }
    if (unsigned step = binding >> 28) {
        // Use the original foot-contact voice. Its 3D position, effects
        // volume, interruption and scene lifetime still belong to the game.
        if (history.binding != binding) {
            history.binding = binding;
            history.cursor = 0;
            if (trace) std::fprintf(stderr,"[LAKE-FOOTSTEP] mixed %s take %u\n",
                                    step > 3 ? "wood" : "ice", (step-1)%3+1);
        }
        const auto &pcm = lakeSteps[step-1];
        for (unsigned i=0; i<count; ++i, ++history.cursor) {
            size_t k = history.cursor / 2;  // 24 kHz mono bank, 48 kHz mixer
            float dry = 0;
            if (k+1 < pcm.size())
                dry = ((history.cursor & 1) ? .5f*(pcm[k]+pcm[k+1]) : pcm[k]) / 65536.f;
            frames[i][0] = frames[i][1] = dry;
        }
        return;
    }
    if (history.binding != binding) {
        history.envelope = 0.f;
        history.delay.fill(0.f);
        history.cursor = 0;
        history.phase = 0.f;
        history.binding = binding;
    }
    float energy = 0.f;
    for (unsigned i = 0; i < count; ++i)
        energy += frames[i][0]*frames[i][0] + frames[i][1]*frames[i][1];
    const float target = std::min(1.f,std::max(0.f,(std::sqrt(energy/(2.f*count))-.007f)*7.f));
    const float samples = target > history.envelope ? 480.f : 1920.f;
    history.envelope += (target-history.envelope)*(1.f-std::exp(-float(count)/samples));
    const auto ms = xbox_HostNowNs()/1000000ull;
    mouthSamples[slot].store((ms << 12) | uint64_t(history.envelope*4095.f),std::memory_order_relaxed);
    if (recomp_debug_ash_costume() != ASH_DEADITE) return;
    for (unsigned i = 0; i < count; ++i) {
        float wet = history.doubleVoice(.5f * (frames[i][0] + frames[i][1]));
        for (unsigned ch = 0; ch < 2; ++ch)
            frames[i][ch] = .55f * frames[i][ch] + .49f * wet;
    }
}
}

extern "C" float recomp_ash_speech_level() {
    float strongest = 0.f;
    const uint64_t now = xbox_HostNowNs()/1000000ull;
    for (auto &sample : mouthSamples) {
        const uint64_t packed = sample.load(std::memory_order_relaxed);
        const uint64_t then = packed >> 12;
        const uint64_t age = now > then ? now-then : 0;
        if (age < 105)
            strongest = std::max(strongest, float(packed & 4095)/4095.f *
                std::min(1.f,float(105-age)/65.f));
    }
    return strongest;
}
// Both retail sound-bank loaders call this with the first 92-byte descriptor.
// Match the Downtown bank header and the streamed take before shortening it.
extern "C" void recomp_ash_bank_loaded(uint32_t rows) {
    if (word(rows-16) != 192 || word(rows-12) != 43 ||
        word(rows-8) != 629388 || word(rows-4) != 2277180) return;
    const uint32_t take = rows + 126 * 92;
    if (word(take+4) == 1 && word(take+24) == 24000 &&
        word(take+40) == 2215936 && word(take+44) == 77292) {
        // Last quiet ADPCM block after "cure", before the second utterance.
        *reinterpret_cast<uint32_t *>(uintptr_t(take+44) + xbox_GetMemoryOffset()) = 1174 * 36;
    }
}

extern "C" void recomp_ash_voice_init() {
    trace = std::getenv("RECOMP_TRACE_ASH_VOICE") != nullptr;
    for (unsigned i=0; i<lakeSteps.size(); ++i) {
        std::string path = std::string("media/crystal-lake/") + (i<3 ? "ice" : "wood") +
                           "-step-" + std::to_string(i%3+1) + ".wav";
        lakeSteps[i] = game_audio_load_effect(path.c_str());
    }
    // The VO banks include all speakers. EMF event names identify Ash even in
    // narration where the event has no actor or positional audio attached.
    for (int level : {1, 2, 3, 4, 5, 6, 11, 12, 13}) {
        std::ifstream file("game/Audio/Level" + std::to_string(level) + "/vo.emf");
        std::string previous, line;
        while (std::getline(file, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("Sound Count =", 0) == 0 && previous.find("_ASH_") != std::string::npos)
                dialogue.insert(eventHash(previous.c_str()));
            previous.swap(line);
        }
    }
    apu_set_mono_block_filter(ashleyBlock);
    apu_set_voice_filter(filter);
    dialogue_audio_init();
}

extern "C" void recomp_prepare_ashley_voice() {
    // The wardrobe loads/publishes the bank once. The mixer never performs I/O.
    static const bool ready = loadAshleyVoice();
    ashleyReady.store(ready, std::memory_order_release);
    if (!ready) std::fprintf(stderr, "[ASH-VOICE] Ashley voice pack unavailable\n");
}

extern "C" void recomp_ash_voice_source(uint32_t channel) {
    bindingStep = 0;
    bindingDialogue=0;
    bindingAsh = channel && voicedEvent(channel);
}

extern "C" void recomp_ash_voice_settings(uint32_t settings) {
    std::lock_guard<std::mutex> lock(routeMutex);
    if (bindingDialogue) dialogueSettings[settings]=bindingDialogue; else dialogueSettings.erase(settings);
    if (bindingAsh || bindingStep) {
        nextBinding = (nextBinding + 1) & serialMask;
        if (!nextBinding) ++nextBinding;
        routeSettings[settings] = nextBinding | (bindingStep << 28);
    } else routeSettings.erase(settings);
}

extern "C" void recomp_ash_voice_route(uint32_t hardware) {
    std::lock_guard<std::mutex> lock(routeMutex);
    auto found = routeSettings.find(word(hardware + 0x78));
    auto cue=dialogueSettings.find(word(hardware+0x78));
    uint32_t binding = found == routeSettings.end() ? 0 : found->second;
    unsigned count = *guest<uint8_t>(hardware + 0x64);
    const auto *slots = guest<uint16_t>(hardware + 0x0c);
    // The hardware voice client stores up to three handles in its six-byte array.
    for (unsigned i = 0; i < std::min(count, 3u); ++i) {
        if (slots[i] >= slotBinding.size()) continue;
        dialogue_audio_route(slots[i],cue==dialogueSettings.end() ? 0 : cue->second);
        mouthSamples[slots[i]].store(0, std::memory_order_relaxed);
        slotBinding[slots[i]].store(binding, std::memory_order_relaxed);
        if (trace && binding && binding <= serialMask) std::fprintf(stderr,"[ASH-VOICE] binding %u slot %u costume %d\n",
                                           binding, slots[i], int(recomp_debug_ash_costume()));
    }
}
