#include "title_revision.h"
#include "dialogue_audio.h"
#include "apu/apu.h"
#include "ash_voice.h"
#include "ashley_voice.h"
#include "debug_menu.h"
#include "platform/host_time.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>
extern "C" ptrdiff_t xbox_GetMemoryOffset(void);
namespace {
template <class T> T ram(uint32_t a) {
    T v;
    std::memcpy(&v, (const void *)(xbox_GetMemoryOffset() + uintptr_t(a)), sizeof(v));
    return v;
}
using Bytes = std::vector<uint8_t>;
struct Take {
    uint32_t key, offset, size, rate;
    bool ash;
};
std::unordered_map<uint32_t, Take> takes;
std::array<std::atomic<uint32_t>, 256> slotKey{};
std::atomic<uint32_t> wanted{}, owner{};
std::atomic<bool> heard{};
uint32_t serial = 1;
unsigned bank;
uint64_t start, pauseAt;
int channel = -1;
bool played, trace;
std::vector<int16_t> pcm;
std::string bankPath(unsigned n) { return "game/Audio/Level" + std::to_string(n) + "/vo"; }
Bytes read(const std::string &path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f)
        return {};
    auto n = f.tellg();
    if (n <= 0 || n > 8 * 1024 * 1024)
        return {};
    Bytes b(static_cast<size_t>(n));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char *>(b.data()), n))
        return {};
    return b;
}
uint32_t le(const Bytes &d, size_t p) {
    uint32_t v = 0;
    if (p + 4 <= d.size())
        std::memcpy(&v, d.data() + p, 4);
    return v;
}
uint32_t hash(const std::string &s) {
    uint32_t v = 0;
    unsigned shift = 0;
    for (char c : s) {
        if (c >= 'a' && c <= 'z')
            c -= 32;
        unsigned n = (c >= 'A' && c <= 'Z') ? c - 'A' + 11 : (c >= '0' && c <= '9') ? c - '0' + 1 : 0;
        v ^= n << shift;
        if ((shift += 6) > 25)
            shift -= 25;
    }
    return v;
}
void setBank(unsigned b) {
    bank = b;
    takes.clear();
    const auto prefix = bankPath(b);
    const auto e = read(prefix + ".ebf"), h = read(prefix + "_XB.sbh");
    const uint32_t n = le(e, 28);
    size_t variants = 44 + size_t(n) * 156;
    if (n > 4096 || variants > e.size())
        return;
    for (unsigned i = 0; i < n; ++i) {
        size_t row = 44 + i * 156;
        unsigned cnt = e[row + 151];
        if (variants + size_t(cnt) * 36 > e.size())
            break;
        if (cnt == 1) {
            unsigned idx = le(e, variants + 4);
            size_t p = 16 + size_t(idx) * 92;
            if (p + 92 <= h.size() && le(h, p + 20) == 0x10069 && le(h, p + 44) > 0 &&
                !(le(h, p + 44) % 36)) {
                auto k = le(e, row + 132);
                takes.emplace(k, Take{k, le(h, p + 40), le(h, p + 44), le(h, p + 24), false});
            }
        }
        variants += 36 * cnt;
    }
}
void meter(unsigned slot, const float (*samples)[2], unsigned n, float gain) {
    if (slot >= 256 || gain <= .00001f || heard.load(std::memory_order_relaxed))
        return;
    auto k = wanted.load(std::memory_order_acquire);
    if (!k || slotKey[slot].load(std::memory_order_relaxed) != k)
        return;
    for (unsigned i = 0; i < n; ++i)
        if (gain * std::max(std::fabs(samples[i][0]), std::fabs(samples[i][1])) > .00048f) {
            heard.store(true, std::memory_order_release);
            break;
        }
}
bool decode(Take t) {
    if (!t.size || t.size > 4 * 1024 * 1024 || t.rate < 8000 || t.rate > 96000)
        return false;
    std::ifstream f(bankPath(bank) + "_XB.sbk", std::ios::binary);
    Bytes raw(t.size);
    if (!f.seekg(t.offset) || !f.read((char *)raw.data(), t.size))
        return false;
    static constexpr int step[] = {
        7,    8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,   28,
        31,   34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,  118,
        130,  143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,  494,
        544,  598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878, 2066,
        2272, 2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845, 8630,
        9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
    static constexpr int change[] = {-1, -1, -1, -1, 2, 4, 6, 8};
    auto costume = recomp_debug_ash_costume();
    const bool ashley = t.ash && recomp_use_ashley_voice(costume);
    if (ashley)
        recomp_prepare_ashley_voice();
    ++serial;
    pcm.resize(t.size / 36 * 64);
    size_t o = 0;
    for (unsigned off = 0; off < t.size; off += 36) {
        auto *p = raw.data() + off;
        if (ashley)
            replaceAshleyBlock(256, serial, off, p);
        int v = int16_t(p[0] | (p[1] << 8)), idx = std::min(88, int(p[2]));
        pcm[o++] = int16_t(v);
        for (int j = 0; j < 63; ++j) {
            int c = (p[4 + j / 2] >> ((j & 1) * 4)) & 15, s = step[idx];
            int delta = (s >> 3) + ((c & 1) ? (s >> 2) : 0) + ((c & 2) ? (s >> 1) : 0) + ((c & 4) ? s : 0);
            v = std::max(-32768, std::min(32767, v + ((c & 8) ? -delta : delta)));
            idx = std::max(0, std::min(88, idx + change[c & 7]));
            pcm[o++] = int16_t(v);
        }
    }
    // Keep the clock and intelligibility of the original take for the Deadite double.
    if (t.ash && costume == ASH_DEADITE) {
        for (size_t i = pcm.size(); i-- > 0;) {
            const int dry = pcm[i], echo = i >= 430 ? pcm[i - 430] : 0;
            pcm[i] = int16_t(std::max(-32768, std::min(32767, (dry * 4 + echo) / 5)));
        }
    }
    return true;
}
void clearLine() {
    wanted.store(0, std::memory_order_release);
    if (channel >= 0 && played)
        apu_mixer_stop(channel);
    owner.store(0, std::memory_order_release);
    heard.store(false, std::memory_order_relaxed);
    start = 0;
    played = false;
    pauseAt = 0;
}
} // namespace
void dialogue_audio_init() {
    trace = std::getenv("RECOMP_TRACE_ASH_VOICE") != nullptr;
    apu_set_voice_meter(meter);
}
extern "C" void dialogue_audio_end_cue() { clearLine(); }
extern "C" void dialogue_audio_begin_cue(uint32_t ptr) {
    // Follow the script's sound request. Subtitle text can be disabled, repeated
    // by two speakers, or left on screen after a cut to a silent camera.
    if (ptr < 0x10000 || ptr > 0x83ffefff || (ptr >= 0x08000000 && ptr < 0x80000000))
        return;
    const char *p = (const char *)(xbox_GetMemoryOffset() + uintptr_t(ptr));
    const auto n = strnlen(p, 21);
    if (!n || n > 20)
        return;
    std::string name(p, n);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return c >= 'a' && c <= 'z' ? c - 32 : c; });
    const auto map = ram<uint32_t>(TITLE_DATA(0x163c6dc));
    if (map >= 13)
        return;
    if (map + 1 != bank)
        setBank(map + 1);
    const auto k = hash(name);
    auto it = takes.find(k);
    if (it == takes.end())
        return;
    it->second.ash = name.find("_ASH_") != std::string::npos;
    start = xbox_HostNowNs();
    heard.store(false, std::memory_order_relaxed);
    wanted.store(k, std::memory_order_release);
    if (trace)
        std::fprintf(stderr, "[Dialogue] monitoring bank %u cue %08x %s\n", bank, k, name.c_str());
}
void dialogue_audio_route(unsigned slot, uint32_t event) {
    if (slot < 256)
        slotKey[slot].store(event, std::memory_order_relaxed);
}
bool dialogue_audio_owns(unsigned slot) {
    uint32_t k = owner.load(std::memory_order_relaxed);
    return k && slot < 256 && slotKey[slot].load(std::memory_order_relaxed) == k;
}
void dialogue_audio_tick(bool active, bool paused) {
    if (!start)
        return;
    if (!active) {
        clearLine();
        return;
    }
    const uint64_t now = xbox_HostNowNs();
    const auto state = ram<uint32_t>(TITLE_DATA(0x1609e20));
    if (paused) {
        if (!pauseAt) {
            pauseAt = now;
            if (played && channel >= 0)
                apu_mixer_stop(channel);
        }
        return;
    }
    if (pauseAt) {
        start += now - pauseAt;
        pauseAt = 0;
        if (played && channel >= 0)
            apu_mixer_play(channel, 0);
    }
    uint32_t k = wanted.load(std::memory_order_relaxed);
    if (!k || state == 4 || played || heard.load(std::memory_order_acquire) || now - start < 280000000ull)
        return;
    const float fx = std::min(1.f, ram<uint8_t>(TITLE_DATA(0x163c6f8)) / 254.f);
    if (fx <= 0)
        return;
    Take t = takes.at(k);
    if (!decode(t)) {
        wanted.store(0, std::memory_order_release);
        return;
    }
    if (heard.load(std::memory_order_acquire))
        return;
    if (channel < 0)
        channel = apu_mixer_alloc_voice();
    if (channel < 0)
        return;
    auto *v = apu_mixer_get_voice(channel);
    if (!v)
        return;
    owner.store(k, std::memory_order_release);
    played = true;
    v->pcm_data = pcm.data();
    v->pcm_bytes = uint32_t(pcm.size() * 2);
    v->sample_rate = t.rate;
    v->num_channels = 1;
    v->volume = .61f * fx;
    apu_mixer_set_position(channel, 0);
    apu_mixer_play(channel, 0);
    if (trace)
        std::fprintf(stderr, "[Dialogue] recovered bank %u cue %08x\n", bank, k);
}
