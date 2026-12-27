#include "title_revision.h"
#include "ash_sword.h"
#include "sword_lightning.h"
#include "game_audio_options.h"
#include "apu/apu.h"
#include "debug_menu.h"
#include "story_progress.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

extern "C" ptrdiff_t xbox_GetMemoryOffset(void);

namespace {
template <class T> const T *guest(uint32_t address) {
  return reinterpret_cast<const T *>(uintptr_t(address) +
                                     xbox_GetMemoryOffset());
}
uint32_t word(uint32_t address) { return *guest<uint32_t>(address); }
struct Attachment {
  uint32_t record;
  std::array<float, 3> position;
};
std::vector<Attachment> wrists, saws, leftHands, shotguns;
std::vector<uint32_t> swordMatrices;
lightning::Effects electricity;
std::vector<uint32_t> blades, replaced, goldGuns;
uint32_t wardrobeShadow = 0;
const bool trace = std::getenv("RECOMP_TRACE_SWORD") != nullptr;

std::array<float, 3> wrist_position(const float *world, const float *pose, bool gun=false) {
  // Joint 30 is the retail prosthetic socket. The queues also contain
  // pickups and other characters' equipment, so match the placed prop.
  const float *m = pose + (gun ? 11 : 30) * 12;
  float joint[3];
  for (int i = 0; i < 3; ++i, m += 4)
    joint[i] = gun ? 5.4218f*m[0] + 8.9894f*m[1] + .0385f*m[2] + m[3] :
                      -4.1625f * m[0] + 9.0425f * m[1] - .1975f * m[2] + m[3];
  std::array<float, 3> pos;
  for (int i = 0; i < 3; ++i)
    pos[i] = world[i] * joint[0] + world[4 + i] * joint[1] +
             world[8 + i] * joint[2] + world[12 + i];
  return pos;
}
bool near(const std::array<float, 3> &a, const std::array<float, 3> &b) {
  float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
  return x * x + y * y + z * z < .01f;
}
} // namespace

bool lightning::equipped() { return word(TITLE_DATA(0x16040a4))==10; }
const lightning::Effects &lightning::current() { return electricity; }

extern "C" void recomp_sword_impact(uint32_t target,uint32_t attack) {
  if (!target || !lightning::swordHit(word(TITLE_DATA(0x16040a4)),attack) || story_museum_active()) return;
  // Keep only the contact position. A lethal hit can free the actor this frame.
  const float *p=guest<float>(target+0x98);
  auto &spark=electricity.sparks[electricity.next++ % electricity.sparks.size()];
  spark={{p[0],p[1]+6.4f,p[2]},lightning::millis()};
}

extern "C" void recomp_collect_sword_hands(uint32_t scene) {
  wrists.clear();
  leftHands.clear();
  shotguns.clear();
  goldGuns.clear();
  saws.clear();
  blades.clear();
  replaced.clear();
  const auto outfit = recomp_debug_ash_costume();
  const bool electric=scene && lightning::equipped() && !story_museum_active();
  const bool custom=outfit==ASH_MEDIEVAL || outfit==ASH_DOOM || outfit==ASH_ROYAL || comic_prosthetic(outfit);
  electricity.attached=false;
  if (!electric) electricity={};
  if (!scene || (!electric && !custom)) {
    wardrobeShadow = 0;
    return;
  }
  swordMatrices.clear();
  for (unsigned pass = 0; pass < 3; ++pass) {
    uint32_t base = word(TITLE_DATA(0x13cb468) + 4 * pass);
    uint32_t first = word(scene + 0xac + 4 * pass),
             count = word(scene + 0xc0 + 4 * pass);
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t row = base + 28 * (first + i);
      if (!*guest<uint16_t>(row + 8))
        continue;
      uint32_t object = word(row + 4), matrix = word(row);
      if (!object || !matrix)
        continue;
      uint32_t name = word(object + 32);
      unsigned groupCount = *guest<uint16_t>(object + 4);
      auto addSockets=[&] {
        const auto *world=guest<float>(matrix), *pose=guest<float>(word(row+12));
        wrists.push_back({row,wrist_position(world,pose)});
        if (electric || outfit==ASH_ROYAL) leftHands.push_back({row,wrist_position(world,pose,true)});
      };
      // Both the original boomstick (sgun) and its upgrade (sgrd)
      // keep the same grip. Exclude the holster and all other left-hand props.
      if (electric && name==0x64727773) { // swrd
        swordMatrices.push_back(matrix);
      } else if ((name==0x6e756773 || name==0x64726773) && outfit==ASH_ROYAL) {
        const float *w=guest<float>(matrix);
        shotguns.push_back({row,{w[12],w[13],w[14]}});
      } else if (name == 0x77736863 || name == 0x64647363 || name == 0x776e7363) {
        const float *w = guest<float>(matrix);
        saws.push_back({row, {w[12], w[13], w[14]}});
      } else if (object == wardrobeShadow && word(row + 12)) {
        // The shadow pass has its own skinned Ash and submits his held props
        // again. Match its own palette so a fast swing cannot leave the saw.
        addSockets();
      } else if (((groupCount >= 25 && groupCount <= 28) || groupCount == 32 || (outfit == ASH_MEDIEVAL && ((groupCount >= 8 && groupCount <= 10) ||
                  groupCount == 14 || (groupCount >= 17 && groupCount <= 23)))) && word(row + 12)) {
        uint32_t material = word(word(object) + 7 * 76 + 24);
        uint32_t texture = material ? word(material + 8) : 0;
        if (texture && word(texture + 12) == 0x44575341) {
          wardrobeShadow = object + 76;
          addSockets();
        }
      }
    }
  }
  for (auto address:swordMatrices) {
    const auto *sword=guest<float>(address);
    const lightning::Point grip{sword[12],sword[13],sword[14]};
    if (std::none_of(leftHands.begin(),leftHands.end(),[&](const Attachment &hand) {
        return near(hand.position,grip);
    })) continue;
    electricity.blade=lightning::transform(sword);
    electricity.attached=true;
    break;
  }
  if (!custom) return;
  if (trace && !leftHands.empty()) {
    static unsigned samples=0;
    if (samples++%60==0) {
      const auto &p=leftHands.front().position;
      std::fprintf(stderr,"[SWORD] Royal socket %.3f %.3f %.3f, %zu shotgun props\n",
                   p[0],p[1],p[2],shotguns.size());
      for (const auto &prop:shotguns)
        std::fprintf(stderr,"[SWORD] Shotgun %.3f %.3f %.3f, attached %d\n",
                     prop.position[0],prop.position[1],prop.position[2],near(p,prop.position));
    }
  }
  for (const auto &hand : leftHands)
    for (const auto &gun : shotguns)
      if (near(hand.position,gun.position)) {
        goldGuns.push_back(hand.record);
        replaced.push_back(gun.record);
      }
  for (auto &w : wrists)
    for (auto &s : saws)
      if (near(w.position, s.position)) {
        blades.push_back(w.record);
        if (outfit != ASH_DOOM)
          replaced.push_back(s.record);
      }
}
extern "C" int recomp_sword_draw(uint32_t row, int blade) {
  const auto &ids = blade == 2 ? goldGuns : blade ? blades : replaced;
  bool match = std::find(ids.begin(), ids.end(), row) != ids.end();
  return blade ? match : !match;
}
namespace {
int slashVoice = -1;
bool readyVoice() {
  if (slashVoice >= 0)
    return true;
  static const auto pcm = game_audio_load_effect("media/costumes/sword-slash.wav");
  if (pcm.empty())
    return false;
  slashVoice = apu_mixer_alloc_voice();
  if (slashVoice < 0)
    return false;
  auto *v = apu_mixer_get_voice(slashVoice);
  v->pcm_data = pcm.data();
  v->pcm_bytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
  v->num_channels = 1;
  v->sample_rate = 24000;
  return true;
}
} // namespace

extern "C" int recomp_sword_equipped(void) {
  uint32_t weapon = word(TITLE_DATA(0x16040a8));
  return recomp_debug_medieval_ash() && weapon >= 4 && weapon <= 7;
}
extern "C" int recomp_sword_quiet_motor(void) {
  // The Extras tour keeps a hidden player for movement. Use the native
  // motor-stop path there, even when a regular chainsaw is equipped.
  const bool tour = story_museum_active();
  const bool active = !tour && recomp_sword_equipped();
  if (!active && slashVoice >= 0) {
    apu_mixer_free_voice(slashVoice);
    slashVoice = -1;
  }
  return tour || active;
}

extern "C" int recomp_sword_sound(uint32_t bank, uint32_t event,
                                  uint32_t position) {
  uint32_t actor = word(TITLE_DATA(0x1619bdc));
  const bool tour = story_museum_active();
  if (!actor || (!tour && !recomp_debug_medieval_ash()) || event >= word(bank + 28))
    return 0;
  uint32_t hash = word(word(bank + 32) + event * 156 + 132);
  constexpr uint32_t rev = 0x182ed2ed, thrust = 0x1fd29a25, idle = 0x1bd8d61d,
                     release = 0x1e329445, timed = 0x1bd9a2bd,
                     wall = 0x1d98c13d, body = 0x1c77906d;
  // One-shot motor cues can be dispatched independently of the idle loop.
  // Leave the rest of the bank (including footsteps and dialogue) intact.
  const bool motor = hash == rev || hash == thrust || hash == idle ||
                     hash == release || hash == timed;
  if (tour)
    return motor;
  // The impact bank places its sound on the victim or wall. Animation
  // and exertion events share the player bank and use Ash's position.
  if (hash == body || hash == wall)
    return recomp_sword_equipped();
  const uint32_t animation = word(actor + 8);
  const bool combo = hash == 0x1b198f35 || hash == 0x1b198d35 ||
                     hash == 0x1b198335 || hash == 0x1b198135;
  const bool charged =
      position == actor + 0x98 && animation == 23 && hash == 0x1ab5bb6b;
  if (!combo && !charged && !motor)
    return 0;
  if (!recomp_sword_equipped())
    return 0;
  // The charged combo revs first and has a distinct swipe later.
  if (((combo && animation != 23) || charged || hash == thrust) &&
      readyVoice()) {
    apu_mixer_stop(slashVoice);
    auto *voice = apu_mixer_get_voice(slashVoice);
    // Matched to the loudest 400 ms of the retail light and charged saw
    // attacks in the stereo game mix at full effects volume.
    constexpr float slashGain = .156f;
    voice->volume = slashGain * std::min(1.f, *guest<uint8_t>(TITLE_DATA(0x163c6f8)) / 254.f);
    apu_mixer_set_position(slashVoice, 0);
    apu_mixer_play(slashVoice, 0);
    if (trace)
      std::fprintf(stderr, "[SWORD] slash at animation %u frame %u\n",
                   word(actor + 8), *guest<uint16_t>(actor + 24));
  }
  if (trace)
    std::fprintf(stderr, "[SWORD] muted retail cue %08x\n", hash);
  return 1;
}
