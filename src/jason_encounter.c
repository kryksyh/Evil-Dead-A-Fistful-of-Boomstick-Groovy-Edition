#define _CRT_RAND_S
#include "title_revision.h"
#include "host/strings.h"
#include "jason_arcade.h"
#include "lake_result.h"
#include "game_audio_options.h"
#include "recomp/gen/recomp_funcs.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "host/encounter.h"

/* Encounter state survives the actor reset between lives, never a retry. */
static enum { FIRST_LIFE, AFTER_LIGHTNING, LAKE_WON } lake_ending;

int recomp_jason_silent_event(uint32_t event)
{
    if (!event || !MEM32(event + 0x80)) return 0;
    const char *bank = (const char *)XBOX_PTR(MEM32(event + 0x80));
    uint32_t cue = MEM32(event + 0x84);
    /* Leave room for the scripted sign-off on the killing blow. */
    if (lake_ending == LAKE_WON && !host_strcasecmp(bank, "ashA.") &&
        (cue == 0x152d952bu || cue == 0x01999c6bu || cue == 0x1131de2bu))
        return 1;  /* ASH_KILL, ASH_COMBO, ASH_TAUNT */
    // Character banks contain hit, death and taunt recordings. Some also
    // carry movement/weapon foley. Jason is the sole NPC in this mission.
    static const char *const voices[] = {"Dgen.", "Dman.", "Dcop.", "Dbuis.",
        "Djog.", "Dleg.", "Dprof.", "Dpros.", "Dslob.", "Dstu.", "Dcher."};
    if (cue == 0x0b84ae0bu || cue == 0x1f7007cbu || cue == 0x1d988c1bu)
        return 0;  // AI_WALK, AI_RUN, ATTACK_SWIPE
    int silent = cue == 0x192f074au;  // DEADITE_HURT_FLINCH, including bank fallback
    for (size_t i = 0; !silent && i < sizeof(voices)/sizeof(voices[0]); ++i)
        silent = !host_strcasecmp(bank, voices[i]);
    if (silent) {
        static int trace = -1;
        if (trace < 0) trace = getenv("RECOMP_TRACE_ASH_VOICE") != NULL;
        if (trace) fprintf(stderr, "[JASON] Suppressed voice %.12s %08x\n", bank, cue);
    }
    return silent;
}

/* Private clips in Jason.XBD. All durations are in 30 Hz simulation frames. */
enum { STALK = 305, SLASH = 306, BACKHAND = 307, THRUST = 308, FLINCH = 309, SIT_UP = 310,
       CHOKE = 282, FLING = 283, CHOP = 284, CROSSCUT = 285, RUSH = 300 };
/* The retail impale carries its lift and drop in the animated root, not
   the actor's height. The shotgun damage marker is on key 4 of clip 286. */
enum { IMPALED = 78, SHOT_OFF_SAW = 286, IMPALE_SHOT_KEY = 4,
       IMPALE_SETTLED = 22, UNSHOT_SETTLED = 86 };
enum { FLINCH_FRAMES = 9, SIT_UP_FRAMES = 70, LANDED_FRAME = 15, CHARGED_SAW = 23,
       CHARGED_SAW_DAMAGE = 240, REVIVAL_HP = 800 };
enum AirState { ON_ICE, LAUNCHED, SHOT_IN_AIR, FALL_FROM_SAW };
/* Contact times and armour are in authored clip frames. Cooldowns are in
   simulation ticks, independent of clip playback rate and display FPS. */
/* Crosscut uses the original slash, then the backhand at a 19-key offset. */
enum { MAX_FRAMES = 94, RETURN_START = 19 + 17, RETURN_END = 19 + 30 };
static const struct {
    unsigned clip, duration;
    float active_start, active_end;
    float playback, brace_start, brace_end;
    unsigned damage;
    float recovery, turn_until;
    float reach, min_range;
    unsigned weight;
} swings[] = {
    { SLASH,    41, 10, 19, 1.90f,  6, 26, 109,  6, 12, 10.75f, 0,   20 },
    { BACKHAND, 61, 17, 30, 1.90f,  5, 43, 111,  6, 12, 10.75f, 0,   19 },
    { THRUST,   94, 22, 37, 1.65f,  8, 54, 120, 15, 12, 10.75f, 4,   16 },
    { CHOKE,    63, 13, 20, 1.28f, 10, 46, 147, 15,  9,  8.1f, 3.6f,24 },
    { FLING,    51, 10, 16, 1.21f,  8, 32, 105, 13,  7,  8.0f, 3.6f,22 },
    { CHOP,     49, 22, 31, 1.36f, 15, 32, 162, 15, 12, 12.6f, 4.5f,20 },
    { CROSSCUT, 80, 10, 19, 1.90f,  6, 26,  69, 13, 12, 10.75f,4.5f,21 },
    { RUSH,     43, 14, 31, 1.12f, 13, 31, 116, 18, 10, 25.0f, 13,  14 }
};
enum { MOVE_COUNT = sizeof(swings)/sizeof(swings[0]) };

static int is_grab(unsigned clip)
{
    return clip == CHOKE || clip == FLING;
}

typedef struct { float x, y, z; } Point;
typedef struct { Point heel, tip; } Blade;
static Blade tracks[MOVE_COUNT][MAX_FRAMES];

int recomp_jason_blade_ready(void)
{
    static int ready;
    if (ready) return 1;
    FILE *file = fopen("game/ANM/Male/Jason.blade", "rb");
    if (!file) return 0;
    char tag[4];
    int valid = fread(tag, 1, 4, file) == 4 && !memcmp(tag, "JBL2", 4);
    for (unsigned m = 0; valid && m < MOVE_COUNT; ++m) {
        uint16_t header[2];
        valid = fread(header, sizeof(header), 1, file) == 1 &&
                header[0] == swings[m].clip && header[1] == swings[m].duration && header[1] <= MAX_FRAMES &&
                fread(tracks[m], sizeof(Blade), header[1], file) == header[1];
    }
    ready = valid && fgetc(file) == EOF;
    fclose(file);
    return ready;
}

static Point mix_point(Point a, Point b, float t)
{
    return (Point){a.x+(b.x-a.x)*t, a.y+(b.y-a.y)*t, a.z+(b.z-a.z)*t};
}

static float separation(Point a, Point b)
{
    return hypotf(hypotf(b.x-a.x, b.z-a.z), b.y-a.y);
}

static int touches_player(Blade blade, Point feet, unsigned clip)
{
    // Closest approach to Ash's upright body, including the two rounded
    // ends. Test the tip, heel and the interior of the sharpened edge.
    Point a = blade.heel, b = blade.tip;
    float x = feet.x-a.x, z = feet.z-a.z;
    float dx = b.x-a.x, dy = b.y-a.y, dz = b.z-a.z;
    float flat = dx*dx+dz*dz, length = flat+dy*dy;
    float low = feet.y + (is_grab(clip) ? 7.4f : 1.6f), high = feet.y+9.6f;
    float radius = is_grab(clip) ? 1.68f : (clip == RUSH ? 2.38f : 2.05f);
    float dot = x*dx+z*dz;
    float candidates[] = {dot/fmaxf(flat,.0001f),
        (dot+(low-a.y)*dy)/fmaxf(length,.0001f),
        (dot+(high-a.y)*dy)/fmaxf(length,.0001f)};
    for (unsigned i = 0; i < 3; ++i) {
        Point p = mix_point(a,b,fmaxf(0,fminf(1,candidates[i])));
        float vertical = p.y-fmaxf(low,fminf(high,p.y));
        float ox = p.x-feet.x, oz = p.z-feet.z;
        if (ox*ox + oz*oz + vertical*vertical <= radius*radius)
            return 1;
    }
    return 0;
}

/* Sweep the authored edge (or wrist to palm / chest to shoulder) and
   sweep Ash in the same local space, including movement by both fighters. */
static int attack_contact(unsigned move, float before, float after, Point previous,
                          Point feet, int followup)
{
    unsigned clip = swings[move].clip;
    float start = before, span = after-before;
    before = fmaxf(before,followup ? RETURN_START : swings[move].active_start);
    after = fminf(after,followup ? RETURN_END : swings[move].active_end);
    while (before < after) {
        unsigned k = (unsigned)before;
        float end = fminf(after,(float)(k+1));
        Blade a = tracks[move][k], b = tracks[move][k+1];
        float travel = fmaxf(separation(a.tip,b.tip),separation(a.heel,b.heel));
        travel += separation(previous,feet)/span;
        int pieces = (int)fmaxf(1,ceilf((end-before)*travel/.5f));
        for (int i = 0; i <= pieces; ++i) {
            float t = before-k + (end-before)*i/pieces;
            Blade edge = {mix_point(a.heel,b.heel,t),mix_point(a.tip,b.tip,t)};
            float u = (k+t-start)/span;
            Point relative = mix_point(previous,feet,u);
            /* The old blade track begins past the fist. Count the handle
               and fist on a sweeping strike at close range, keeping the
               same blade tip, active frames and direction of the strike. */
            if (clip == SLASH || clip == BACKHAND || clip == CROSSCUT)
                edge.heel = mix_point(edge.heel,edge.tip,-.36f);
            if (touches_player(edge,relative,clip)) return 1;
        }
        before = end;
    }
    return 0;
}

static struct {
    uint32_t owner, victim;
    Point contact, previous_target;
    float caught_at, entry_heading, lift, slam_shift;
    int slamming;
    unsigned move, hit, seen;
    int attacking;
    float grab_delay, rush_delay;
    float age, recovery, stride, walk_speed, revival_guard;
    unsigned reaction, shells, saw_hits, combo_step;
    unsigned last_ash_clip, last_ash_frame;
    int saw_contact;
    unsigned charged_damage;
    enum AirState air;
    float floor_y, air_height, air_speed, air_pose;
    float reaction_age, shell_group, saw_gap, combo_gap, knockdown_grace;
} boss;

/* Resolve both characters' proposed steps before the map checks them.
   Keep the first point of contact, then slide along its tangent. The
   chainsaw lunge and shoulder charge can cross a body in a single step. */
void recomp_jason_constrain_step(uint32_t actor)
{
    uint32_t player = MEM32(TITLE_DATA(0x1619BDC));
    if (!boss.owner || !player || boss.victim || (actor != player && actor != boss.owner) ||
        (int16_t)MEM16(boss.owner+0x110) <= 0 || (int16_t)MEM16(player+0x110) <= 0 ||
        MEM32(TITLE_DATA(0x165A040))) return;
    uint32_t other = actor == player ? boss.owner : player;
    /* Keep Jason's footprint through flinches, knockdowns and the sit-up.
       A paired grab has its own root track and bypasses this constraint. */
    const float gap = 5.20f;
    float ox = MEMF(other+0x98), oz = MEMF(other+0xA0);
    float x = MEMF(actor+0x98)-ox, z = MEMF(actor+0xA0)-oz;
    float dx = MEMF(actor+0xBC)-MEMF(actor+0x98);
    float dz = MEMF(actor+0xC4)-MEMF(actor+0xA0);
    float r2 = x*x+z*z, step2 = dx*dx+dz*dz, dot = x*dx+z*dz;
    if (r2 >= gap*gap) {
        if (dot >= 0.f || step2 < 1.e-9f) return;
        float det = dot*dot - step2*(r2-gap*gap);
        if (det <= 0.f) return;
        float t = (r2-gap*gap)/(-dot+sqrtf(det));
        if (t >= 1.f) return;
        x += dx*t;
        z += dz*t;
    } else if (r2 < .0001f) {
        /* Coincident roots have no normal. Restore Ash on the facing side. */
        float side = actor == player ? 1.f : -1.f;
        x = side*MEMF(boss.owner+0xC8);
        z = side*MEMF(boss.owner+0xD0);
        if (x*x+z*z < .0001f) z = side;
    }
    float inv = 1.f/sqrtf(x*x+z*z);
    float nx = x*inv, nz = z*inv;
    float push = gap - (MEMF(actor+0xBC)-ox)*nx - (MEMF(actor+0xC4)-oz)*nz;
    if (push > 0.f) {
        MEMF(actor+0xBC) += nx*push;
        MEMF(actor+0xC4) += nz*push;
    }
}

/* The stock arcade navigation graph belongs to another map. Steer around
 * the open water when Ash crosses to the opposite bank. */
static int route_around_water(float x, float z, float dx, float dz, float *aim_x, float *aim_z)
{
    const float cx = 718.f, cz = 1624.f;
    float length = hypotf(dx,dz);
    if (length < 1.f) return 0;
    float ux = dx/length, uz = dz/length;
    float along = (cx-x)*ux + (cz-z)*uz;
    float across = (cx-x)*(-uz) + (cz-z)*ux;
    if (along <= 0.f || along >= length || fabsf(across) >= 8.f) return 0;
    float side = across >= 0.f ? -1.f : 1.f;
    *aim_x = cx - x - side*uz*10.25f;
    *aim_z = cz - z + side*ux*10.25f;
    return 1;
}

uint32_t recomp_jason_actor(void) { return boss.owner; }

static int opening_pending;
static double fight_frames;
static unsigned landed_hits;
static unsigned lake_visit;
static HostCounter visible_visit;
extern void recomp_play_lake_opening(void);

unsigned recomp_jason_live_visit(void)
{
    return recomp_jason_arcade ? (unsigned)host_counter_read(&visible_visit) : 0;
}

void recomp_jason_prepare_opening(void)
{
    host_counter_set(&visible_visit, 0);
    opening_pending = recomp_jason_arcade;
    if (recomp_jason_arcade) {
        ++lake_visit;
        lake_ending = FIRST_LIFE;
        fight_frames = 0;
        landed_hits = 0;
        /* A replay from the results UI uses the same retail arcade slot. */
        MEM32(TITLE_DATA(0x16379AC)) = 0;
    }
}

void recomp_jason_advance_clock(float step)
{
    /* Run alongside the arcade clock, including grabs and knockdowns. The
       normal countdown is disabled here because the boss has no time limit. */
    if (lake_ending == FIRST_LIFE && recomp_jason_live_visit() &&
        !MEM32(TITLE_DATA(0x163D21C)) && !MEM32(TITLE_DATA(0x165A040)) && step > 0.f)
        fight_frames += step;
}

void recomp_jason_start_opening(uint32_t player)
{
    if (!opening_pending || !recomp_jason_arcade || player != MEM32(TITLE_DATA(0x1619BDC)) ||
        player < 0x80000000u || player >= 0x84000000u) return;
    opening_pending = 0;
    recomp_play_lake_opening();
    /* Skip, normal playback and a missing movie all return through here. */
    host_counter_set(&visible_visit, lake_visit);
}

void recomp_jason_reset(void)
{
    memset(&boss, 0, sizeof(boss));
}

void recomp_jason_place_on_ice(uint32_t actor, uint32_t record)
{
    /* The map has already loaded the mesh and positioned this actor using
       its authored locator. Enter the standing, targetable NPC state here,
       before the retail possession timer, light, sound or material fade. */
    uint32_t player = MEM32(TITLE_DATA(0x1619BDC));
    recomp_jason_reset();
    boss.owner = actor;
    boss.rush_delay = 65.f;  /* let the player take control at the ice hole */
    boss.floor_y = MEMF(actor+0x9C);
    MEM8(record+0x1E4) |= 0x18;
    MEM16(record+0x1D4) = 0;
    MEM32(actor+0xF4) &= ~0x400u;
    MEM8(actor+0x123) = 0x7f;
    PUSH32(g_esp, 3u);
    PUSH32(g_esp, player);
    PUSH32(g_esp, 3u);
    PUSH32(g_esp, record);
    PUSH32(g_esp, TITLE_TEXT(0x000659EEu));
    RECOMP_ABI_CALL(TITLE_TEXT(0x0006F200u), TITLE_FUNCTION(sub_0006F200, sub_0006F1F0));
    g_esp += 16;
    MEM32(actor+8) = MEM32(actor+0xC) = STALK;
    MEM16(actor+0x18) = MEM16(actor+0x1A) = 0;
    MEMF(actor+0x44) = 0;
    MEM32(actor+0x34) |= 0x40000u;
    MEM16(actor+0x116) = MEM8(record+0x1DE);
}

/* Use distance and a bag of unplayed attacks to vary the fight. Pick
   only when committed, never in the approach loop at render frequency. */
static int choose_move(float distance, float alignment, float delta_y)
{
    /* After a blade exchange, sometimes walk inside sword range. Otherwise
       the first blade in range always wins before a grab can be selected. */
    if (distance < 13.f) {
        int close = boss.seen && !boss.grab_delay && delta_y <= 2.3f;
        if (distance > (close ? 7.85f : 10.75f)) return -1;
    }
    unsigned weights[MOVE_COUNT] = {0}, available = 0, total = 0;
    for (unsigned i = 0; i < MOVE_COUNT; ++i) {
        unsigned clip = swings[i].clip;
        if (distance > swings[i].reach || distance < swings[i].min_range) continue;
        if (clip == RUSH && (boss.rush_delay || alignment < .97f)) continue;
        if ((is_grab(clip) || clip == THRUST) &&
            (boss.grab_delay || alignment < .92f || delta_y > 2.3f)) continue;
        if (boss.seen && i == boss.move) continue;
        available |= 1u<<i;
    }
    if (!available) return -1;
    unsigned fresh = available & ~boss.seen;
    if (!fresh) {
        /* Keep a ranged attack from resetting close quarters variety. */
        boss.seen &= ~available;
        fresh = available;
    }
    for (unsigned i = 0; i < MOVE_COUNT; ++i)
        if (fresh & (1u<<i)) {
            weights[i] = swings[i].weight;
            total += weights[i];
        }
    unsigned roll;
    if (host_random(&roll)) roll = 0;
    roll %= total;
    for (unsigned i = 0; i < MOVE_COUNT; ++i) {
        if (roll < weights[i]) return (int)i;
        roll -= weights[i];
    }
    return -1;
}

static int swing_braced(void)
{
    if (!boss.attacking) return 0;
    if (boss.victim) return 1;
    if (is_grab(swings[boss.move].clip) && boss.age >= swings[boss.move].active_end)
        return 0;
    if (swings[boss.move].clip == CROSSCUT && boss.age >= RETURN_START-1 && boss.age < RETURN_END+3) return 1;
    return boss.age >= swings[boss.move].brace_start && boss.age <= swings[boss.move].brace_end;
}

int recomp_jason_resists_hit(uint32_t actor)
{
    return recomp_jason_arcade && actor && actor == boss.owner &&
        (int16_t)MEM16(actor+0x110) > 0 && !MEM32(TITLE_DATA(0x165A040));
}

static void play_reaction(unsigned clip)
{
    boss.attacking = 0;
    boss.reaction = clip;
    boss.reaction_age = 0;
    boss.walk_speed = boss.stride = 0;
    boss.recovery = 5;
    if (clip == SIT_UP) {
        boss.knockdown_grace = SIT_UP_FRAMES + 165;
        boss.shells = 0;
        boss.saw_hits = 2;
    }
}

/* Track each swing, including two consecutive plays of the same attack.
   One contact with a live saw can submit damage multiple times. */
static void sample_ash_action(uint32_t player)
{
    unsigned clip = MEM32(player+8), frame = MEM16(player+0x18);
    if (clip != boss.last_ash_clip || frame < boss.last_ash_frame) {
        boss.saw_contact = 0;
        boss.charged_damage = 0;
    }
    boss.last_ash_clip = clip;
    boss.last_ash_frame = frame;
}

static void release_victim(void);
static void publish_pose(uint32_t, unsigned, unsigned, float, float, int);

/* Keep the original actor and arena alive. Letting the retail death path run
   even once would already award a clear and begin tearing down the fight. */
static int try_revival(uint32_t actor, uint32_t player)
{
    if (lake_ending == LAKE_WON || !player || (int16_t)MEM16(player+0x110) <= 0 ||
        !recomp_jason_live_visit() || MEM32(TITLE_DATA(0x165A09C))) return 0;

    /* Playback blocks simulation just like the opening. A skip finishes the
       comeback. If playback fails, the hit still gives a normal victory. */
    unsigned roll;
    const LakeResult result = { (unsigned)(fight_frames / 30.), landed_hits,
                                (const uint8_t *)XBOX_PTR(TITLE_DATA(0x162952C)) };
    if (lake_ending == AFTER_LIGHTNING || host_random(&roll) || (roll & 3u) ||
        !recomp_play_lake_revival(&result)) {
        int returned = lake_ending == AFTER_LIGHTNING;
        lake_ending = LAKE_WON;
        unsigned volume = MEM8(TITLE_DATA(0x163C6F8));
        game_audio_lake_victory(returned, volume >= 254 ? 1.f : volume / 254.f);
        return 0;
    }
    lake_ending = AFTER_LIGHTNING;
    if (boss.victim) release_victim();
    float floor_y = boss.floor_y;
    recomp_jason_reset();
    boss.owner = actor;
    boss.floor_y = floor_y;
    boss.revival_guard = 18.f;  /* absorb the rest of this shell or sweep */
    boss.recovery = 27.f;
    boss.knockdown_grace = 60.f;
    MEM16(actor+0x110) = REVIVAL_HP;
    MEMF(actor+0x8C) = MEMF(actor+0x9C) = floor_y;
    MEMF(actor+0xA4) = MEMF(actor+0xA8) = MEMF(actor+0xAC) = 0;
    MEMF(actor+0xD4) = MEMF(actor+0xD8) = MEMF(actor+0xDC) = 0;
    publish_pose(actor,3,STALK,0,0,1);
    fprintf(stderr, "[LAKE] Lightning revival, %d HP\n", REVIVAL_HP);
    return 1;
}

int recomp_jason_damage(uint32_t actor, uint32_t source, int damage, unsigned attack)
{
    if (damage <= 0 || !recomp_jason_resists_hit(actor)) return damage;
    if (boss.revival_guard > 0.f) return 0;
    uint32_t player = MEM32(TITLE_DATA(0x1619BDC));
    if (source && source == player) {
        sample_ash_action(source);
        unsigned clip = boss.last_ash_clip;
        /* Count before the lethal check. Only surviving targets reach the
           weapon reaction hook which latches each shell and blade contact. */
        int fresh = 1;
        if (clip == CHARGED_SAW) {
            fresh = !boss.charged_damage;
            int remaining = CHARGED_SAW_DAMAGE - (int)boss.charged_damage;
            if (damage > remaining) damage = remaining;
            boss.charged_damage += damage;
        } else if (attack == 0) {
            fresh = boss.shell_group <= 0.f;
        } else if (attack == 4 || attack == 5 || (clip >= 13 && clip <= 15)) {
            fresh = !boss.saw_contact;
        }
        if (fresh && damage > 0 && lake_ending == FIRST_LIFE) ++landed_hits;
    }
    if (damage >= (int16_t)MEM16(actor+0x110) && try_revival(actor, player))
        return 0;
    return damage;
}

static void start_launch(float height, float speed)
{
    play_reaction(SIT_UP);
    boss.air = LAUNCHED;
    boss.air_height = height;
    boss.air_speed = speed;
    boss.air_pose = 0.f;
}

static void begin_sit_up(void)
{
    boss.air = ON_ICE;
    boss.reaction_age = LANDED_FRAME;
    boss.knockdown_grace = SIT_UP_FRAMES - LANDED_FRAME + 165;
}

void recomp_jason_impale_step(uint32_t actor)
{
    if (!recomp_jason_resists_hit(actor)) return;
    unsigned clip = MEM32(actor+8);
    if (clip != IMPALED && clip != SHOT_OFF_SAW) return;
    if (!(MEM32(actor+0x34) & 0xB58u)) return; /* already under boss control */
    unsigned frame = MEM16(actor+0x18);
    if (boss.reaction != SIT_UP) {
        /* Let the paired scene and the first shot's damage event run.
           Take ownership before another shot can rewind the victim track
           or the interrupted swing can resume mid-attack. */
        if (clip == SHOT_OFF_SAW) {
            if (frame <= IMPALE_SHOT_KEY) return;
            play_reaction(SIT_UP);
            boss.air = FALL_FROM_SAW;
            boss.air_pose = (float)frame;
        } else {
            if (frame < UNSHOT_SETTLED) return;
            play_reaction(SIT_UP);
            begin_sit_up();
        }
        boss.combo_step = 0;
        boss.combo_gap = 0.f;
    }
    /* Drop only this target. Restore the ordinary NPC animation flags so
       neither the paired-action handler nor its queued get-up runs again. */
    uint32_t ash = MEM32(TITLE_DATA(0x1619BD8));
    if (ash && MEM32(ash+0x3C) == actor) MEM32(ash+0x3C) = 0;
    MEM32(actor+0x34) &= ~0xB58u;
    MEM32(actor+0xC) = SIT_UP;
}

int recomp_jason_weapon_hit(uint32_t actor, uint32_t source, unsigned attack)
{
    if (!recomp_jason_resists_hit(actor)) return 0;
    uint32_t player = MEM32(TITLE_DATA(0x1619BDC));
    if (!player || source != player || boss.revival_guard > 0.f) return 1;
    sample_ash_action(player);
    unsigned clip = boss.last_ash_clip;
    int open = !boss.reaction && !swing_braced() && !boss.victim;
    const char *event;
    if (attack == 0) {
        /* The shotgun submits a separate damage event for each pellet, all
           within one discharge. A fresh shell can only produce a short flinch. */
        if (boss.shell_group > 0.f) return 1;
        boss.shell_group = 5;
        boss.combo_step = 0;
        event = "shell";
        if (boss.air == ON_ICE && !boss.reaction && !boss.knockdown_grace && MEMF(actor+0x9C) > boss.floor_y + .6f)
            start_launch(MEMF(actor+0x9C)-boss.floor_y,0.f);
        if (boss.air == LAUNCHED) {
            boss.air = SHOT_IN_AIR;
            boss.air_speed = .48f;
        } else if (!boss.reaction && ++boss.shells == 3) {
            boss.shells = 0;
            if (open) play_reaction(FLINCH);
        }
    } else if (attack == 4 || attack == 5 || (clip >= 13 && clip <= 15)) {
        if (!boss.saw_gap) boss.saw_hits = 0;
        boss.saw_gap = 78;
        if (boss.saw_contact) return 1;
        boss.saw_contact = 1;
        event = "saw";
        /* Ash's native three-link chain is 13 -> 14 -> 15. A miss, another
           attack or a late follow-up cannot cash in a previous finisher. */
        int finisher = clip == 15 && boss.combo_step == 2 && boss.combo_gap > 0.f;
        if (clip == 13) boss.combo_step = 1;
        else if (clip == 14 && boss.combo_step == 1 && boss.combo_gap > 0.f) boss.combo_step = 2;
        else boss.combo_step = 0;
        boss.combo_gap = boss.combo_step ? 32.f : 0.f;
        if (finisher && open && !boss.knockdown_grace) start_launch(0.f,1.65f);
        else if (boss.saw_hits < 2) {
            ++boss.saw_hits;
            if (open) play_reaction(FLINCH);
        }
    } else {
        boss.combo_step = 0;
        return 1;
    }
    static int trace = -1;
    if (trace < 0) trace = getenv("RECOMP_TRACE_JASON_POISE") != NULL;
    if (trace) fprintf(stderr,"[JASON-POISE] %s clip=%u shells=%u saw=%u chain=%u reaction=%u open=%d hp=%d\n",
        event,clip,boss.shells,boss.saw_hits,boss.combo_step,boss.reaction,open,(int16_t)MEM16(actor+0x110));
    return 1;
}

/* Start Ash's native back fall while he is still in the air. The first
   grounded key in Ash.XBD is 6. The rest is his ordinary weapon recovery. */
enum { HELD_REACTION = 157, WITHDRAW = 74, BLADE_CLEAR = 77,
       SLAM_FALL = 81, SLAM_BEGIN = 38, SLAM_IMPACT = 47, FALL_GROUND = 6 };
static float ease(float t)
{
    t = fminf(1.f,fmaxf(0.f,t));
    return t*t*(3.f-2.f*t);
}

static void knock_down(uint32_t player, unsigned direction)
{
    PUSH32(g_esp, 0u);
    PUSH32(g_esp, direction);
    PUSH32(g_esp, player);
    PUSH32(g_esp, TITLE_TEXT(0x0005ED06u));
    RECOMP_ABI_CALL(0x0002B110u, sub_0002B110);
    g_esp += 12;
}

static float release_key(unsigned clip)
{
    return clip == CHOKE ? SLAM_IMPACT : clip == FLING ? 32.f : BLADE_CLEAR;
}

static void release_victim(void)
{
    uint32_t player = boss.victim;
    int falling = boss.slamming;
    boss.victim = 0;
    boss.slamming = 0;
    boss.slam_shift = boss.lift = 0;
    if (!falling && player && player == MEM32(TITLE_DATA(0x1619BDC)) && (int16_t)MEM16(player+0x110)>0) {
        knock_down(player, 1);
        /* A completed cross-body throw continues along the release tangent.
           The native movement step damps this impulse and resolves walls. */
        if (swings[boss.move].clip == FLING && boss.age >= release_key(FLING)) {
            float fx = MEMF(boss.owner+0xC8), fz = MEMF(boss.owner+0xD0);
            MEMF(player+0xD4) = .92f*fz+.41f*fx;
            MEMF(player+0xDC) = -.92f*fx+.41f*fz;
        }
    }
}

int recomp_jason_player_held(uint32_t player)
{
    if (!recomp_jason_arcade || !boss.victim || boss.victim != player ||
        player != MEM32(TITLE_DATA(0x1619BDC)))
        return 0;
    /* An interrupted swing may leave the NPC update before its attack branch. */
    if (!boss.attacking || (int16_t)MEM16(boss.owner + 0x110) <= 0 ||
        MEM32(boss.owner + 8) != swings[boss.move].clip ||
        (int16_t)MEM16(player+0x110)<=0 || MEM32(TITLE_DATA(0x165A040))) {
        release_victim();
        return 0;
    }
    return 1;
}

/* Apply the reaction to Ash's complete rig about the point of contact. The
   collision capsule and camera stay grounded while his shoulders and legs jerk. */
void recomp_jason_victim_transform(uint32_t player)
{
    if (!boss.victim || player != boss.victim) return;
    if (boss.slamming) {
        /* The falling pose already supplies the rotation about Ash's hips. */
        MEMF(player+0x88) += boss.slam_shift*MEMF(player+0xC8);
        MEMF(player+0x8C) += boss.lift;
        MEMF(player+0x90) += boss.slam_shift*MEMF(player+0xD0);
        return;
    }
    float elapsed = boss.age - boss.caught_at;
    float jolt = sinf(elapsed*1.38f)*expf(-elapsed*.16f);
    float second = fmaxf(0, elapsed-21.0f);
    jolt += .72f*sinf(second*1.23f)*expf(-second*.20f);
    float settle = fminf(1, elapsed/6.0f);
    unsigned clip = swings[boss.move].clip;
    float release = fminf(1, fmaxf(0, (release_key(clip)-boss.age)/3.0f));
    float pitch = (.20f*settle + .20f*jolt)*release;
    float roll = (.08f*settle - .16f*jolt)*release;
    float pivot = 7.55f;
    if (is_grab(clip)) {
        pivot = 9.05f;
        float pull = fmaxf(0.f,fminf(1.f,(boss.age-19.f)/11.f));
        pitch = (-.20f*settle+.08f*jolt)*release;
        roll = (clip==FLING ? .53f*pull : .045f*jolt)*release;
        if (clip == CHOKE)
            pitch -= .29f*ease((boss.age-31.f)/(SLAM_BEGIN-31.f));
    }
    float cp = cosf(pitch), sp = sinf(pitch), cr = cosf(roll), sr = sinf(roll);
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t column = player+0x58+4*i;
        float right = MEMF(column), up = MEMF(column+16), front = MEMF(column+32);
        float tilted_up = -sr*cp*right + cr*cp*up + sp*front;
        MEMF(column) = cr*right + sr*up;
        MEMF(column+16) = tilted_up;
        MEMF(column+32) = sr*sp*right - cr*sp*up + cp*front;
        MEMF(column+48) += pivot*(up-tilted_up);
    }
    MEMF(player+0x8C) += boss.lift;
}

static void spray_at_wound(uint32_t attacker, uint32_t victim)
{
    /* Same directional spray used by Ash's retail chainsaw impale at
       0x2D270. Its normal target is an enemy, so exclude this burst from
       the arcade blood-spilled counter when the recipient is the player. */
    uint16_t spilled = MEM16(TITLE_DATA(0x165A0A8));
    float x = MEMF(victim+0x98) + .9f*MEMF(attacker+0xC8);
    float y = MEMF(victim+0x9C) + 7.55f + boss.lift;
    float z = MEMF(victim+0xA0) + .9f*MEMF(attacker+0xD0);
    PUSH32(g_esp, 0u);
    PUSH32(g_esp, attacker+0xC8);
    PUSH32(g_esp, 0x3F19999Au); /* native 0.6 spray strength */
    g_esp -= 12;
    MEMF(g_esp) = x;
    MEMF(g_esp+4) = y;
    MEMF(g_esp+8) = z;
    PUSH32(g_esp, 0x3Bu);
    PUSH32(g_esp, 0x0002D29Du);
    RECOMP_ABI_CALL(TITLE_TEXT(0x0008D5E0u), TITLE_FUNCTION(sub_0008D5E0, sub_0008D5D0));
    g_esp += 28;
    MEM16(TITLE_DATA(0x165A0A8)) = spilled;
}

static void move_on_map(uint32_t actor)
{
    PUSH32(g_esp, 1u);
    PUSH32(g_esp, actor);
    PUSH32(g_esp, TITLE_TEXT(0x00066207u));
    RECOMP_ABI_CALL(0x00031FE0u, sub_00031FE0);
    g_esp += 8;
}

static void position_victim(uint32_t actor, float fx, float fz, float dt, float before)
{
    uint32_t player = boss.victim;
    if (player != MEM32(TITLE_DATA(0x1619BDC))) {
        boss.victim = 0;
        return;
    }
    unsigned clip = swings[boss.move].clip;
    int grip = is_grab(clip);
    if ((clip != CHOKE && boss.age >= release_key(clip)) || (int16_t)MEM16(player+0x110)<=0) {
        release_victim();
        return;
    }
    if (dt <= 0) return;

    /* On the thrust, leave the victim at the last embedded pose so
       the machete actually pulls out instead of dragging Ash back by the tip. */
    float age = fminf(boss.age,grip ? release_key(clip) : WITHDRAW);
    unsigned k = (unsigned)age;
    Blade a = tracks[boss.move][k], b = tracks[boss.move][k+1];
    Point shaft = mix_point(mix_point(a.heel,b.heel,age-k),
                            mix_point(a.tip,b.tip,age-k), grip ? .92f : .5f);
    float elapsed = age - boss.caught_at;
    float blend = ease(elapsed / 6.0f);
    float pose = fminf(elapsed, 7.0f);
    if (elapsed > 7) pose += 3.5f*(1.0f-cosf((elapsed-7)*.14f));
    /* Anchor the throat to the palm, or the sternum to the machete.
       Keep collision on the floor and let the native fall take over. */
    float forward = shaft.z + .45f;
    Point target = {
        MEMF(actor+0x98) - fz*shaft.x + fx*forward,
        MEMF(player+0x9C),
        MEMF(actor+0xA0) + fx*shaft.x + fz*forward
    };
    target = mix_point(boss.contact, target, blend);
    float turn = atan2f(-fz, -fx) - boss.entry_heading;
    if (clip == FLING)
        turn -= .53f*fmaxf(0.f,fminf(1.f,(age-22.f)/10.f));
    float heading = boss.entry_heading + atan2f(sinf(turn),cosf(turn))*blend;
    /* Swing the legs to the outside of Jason's planted foot. */
    if (clip == CHOKE)
        heading -= 1.22f*ease((age-26.f)/15.f);
    MEMF(player+0xC8) = cosf(heading);
    MEMF(player+0xD0) = sinf(heading);
    MEMF(player+0xA4) = (target.x - MEMF(player+0x98))/dt;
    MEMF(player+0xA8) = 0;
    MEMF(player+0xAC) = (target.z - MEMF(player+0xA0))/dt;
    MEMF(player+0xD4) = MEMF(player+0xD8) = MEMF(player+0xDC) = 0;
    /* Ash may already have integrated his own step this tick. Recompute the
       proposal from his current feet, keeping the native wall/floor check. */
    MEM32(player+0xF4) &= ~0x08000000u;
    move_on_map(player);
    /* Never drag Ash through a blocked path to satisfy the hand pose. */
    if (grip && hypotf(target.x-MEMF(player+0x98),target.z-MEMF(player+0xA0))>3.25f) {
        release_victim();
        return;
    }
    float drop_time = fmaxf(0, boss.age - WITHDRAW);
    float height = MEMF(actor+0x9C) + shaft.y - MEMF(player+0x9C) - (grip ? 9.05f : 7.55f);
    float max_lift = clip == CHOKE ? 6.7f : 3.f;
    boss.lift = fmaxf(0, fminf(max_lift, height)*blend - .32f*drop_time*drop_time);
    if (clip == CHOKE && age >= SLAM_BEGIN) {
        if (!boss.slamming) {
            /* Enter the retail reaction exactly once, without its launch
               impulse. Let the hand drive the fall until the back hits. */
            knock_down(player, 1);
            boss.slamming = 1;
            if (MEM32(player+8) != SLAM_FALL) {
                release_victim();
                return;
            }
            MEMF(player+0xD4) = MEMF(player+0xD8) = MEMF(player+0xDC) = 0;
        }
        /* Neck pivot relative to the root, sampled from Ash.XBD clip 81.
           Fade the grip out over the last two keys as his shoulders land. */
        static const Point neck[FALL_GROUND+1] = {
            {0,8.22f,-3.90f},{0,8.33f,-3.55f},{0,7.40f,-3.23f},
            {0,5.93f,-2.48f},{0,4.40f,-1.50f},{0,2.85f,-.21f},{0,.72f,-1.02f}
        };
        /* Enter halfway through the first key to match the raised knee. */
        pose = .5f+(FALL_GROUND-.5f)*(age-SLAM_BEGIN)/(SLAM_IMPACT-SLAM_BEGIN);
        unsigned i = (unsigned)fminf(pose,FALL_GROUND-1);
        Point anchor = mix_point(neck[i],neck[i+1],pose-i);
        float closing = ease((FALL_GROUND-pose)*.5f);
        boss.slam_shift = (-anchor.z-.12f)*closing;
        boss.lift = fmaxf(0, MEMF(actor+0x9C)+shaft.y-MEMF(player+0x9C)-anchor.y-.25f)*closing;
    }
    MEMF(player+0xA4) = MEMF(player+0xA8) = MEMF(player+0xAC) = 0;
    MEM32(player+8) = MEM32(player+0xC) = boss.slamming ? SLAM_FALL : HELD_REACTION;
    MEM16(player+0x1A) = MEM16(player+0x18);
    MEM16(player+0x18) = (uint16_t)pose;
    MEMF(player+0x44) = pose-floorf(pose);
    if (boss.slamming && age >= SLAM_IMPACT) {
        release_victim();
        return;
    }
    float struggle = boss.caught_at+21.0f;
    if (!grip && ((before < struggle && boss.age >= struggle) ||
        (before < WITHDRAW && boss.age >= WITHDRAW)))
        spray_at_wound(actor, player);
}

static void publish_pose(uint32_t actor, unsigned state, unsigned clip, float frame,
                         float speed, int restart)
{
    if (MEM32(actor+8) != clip || restart) {
        MEM32(actor+0x10) = MEM32(actor+8);
        MEM32(actor+0x34) |= 0x40000;
    }
    MEM32(actor+8) = MEM32(actor+0xC) = clip;
    MEM16(actor+0x1A) = MEM16(actor+0x18);
    MEM16(actor+0x18) = (uint16_t)frame;
    MEMF(actor+0x44) = frame-floorf(frame);
    MEMF(actor+0x100) = speed;
    MEM16(actor+0x116) = (uint16_t)state;
}

static void advance_launch(uint32_t actor, unsigned state, float dt)
{
    MEMF(actor+0xA4) = MEMF(actor+0xAC) = 0;
    if (boss.air == FALL_FROM_SAW) {
        /* Play the original thrown-off-the-saw arc once. Its root already
           supplies the height, so adding the combo launch would lift twice. */
        boss.air_pose = fminf(IMPALE_SETTLED,boss.air_pose+dt);
        publish_pose(actor,state,SHOT_OFF_SAW,boss.air_pose,0,0);
        if (boss.air_pose >= IMPALE_SETTLED) begin_sit_up();
        return;
    }
    /* Keep the body and targeting at the same height. Pellets still deal
       damage while this arc owns the movement. */
    const float gravity = .095f;
    boss.air_height += dt * (boss.air_speed - .5f * gravity * dt);
    boss.air_speed -= gravity * dt;
    boss.air_pose = fminf(LANDED_FRAME, boss.air_pose + dt);
    float y = boss.floor_y + fmaxf(0.f, boss.air_height);
    MEMF(actor+0x8C) = MEMF(actor+0x9C) = MEMF(actor+0xC0) = y;
    publish_pose(actor,state,SIT_UP,boss.air_pose,0,0);
    if (boss.air_height <= 0.f && boss.air_speed < 0.f) begin_sit_up();
}

int recomp_jason_tick(uint32_t actor, uint32_t record, unsigned *damage)
{
    uint32_t player = MEM32(TITLE_DATA(0x1619BDC));
    if (!player || actor == player) return 0;
    if ((int16_t)MEM16(actor + 0x110) <= 0) {
        if (actor == boss.owner && boss.victim) release_victim();
        return 0;
    }
    if (actor == boss.owner && boss.victim && !boss.attacking) release_victim();
    unsigned state = MEM8(record + 0x1DE);
    if (actor == boss.owner && state != 0xff && !boss.reaction && !boss.victim &&
        !MEM32(TITLE_DATA(0x165A040))) {
        float height = MEMF(actor+0x9C) - boss.floor_y;
        float impulse = fmaxf(MEMF(actor+0xA8), MEMF(actor+0xD8));
        if (!boss.knockdown_grace && (height > .6f || impulse > .65f))
            start_launch(fmaxf(0.f,height), fminf(1.9f,impulse));
    }
    if (state != 3 && state != 5 && state != 0xff &&
        !MEM32(TITLE_DATA(0x165A040)) && actor==boss.owner && (boss.reaction || boss.revival_guard > 0.f || swing_braced())) {
        /* Some weapon scripts request a reaction before posting their damage.
           The committed swing keeps its target, playback phase and contact. */
        MEM8(record+0x1DE) = 3;
        MEM32(record+0x1B4) = player;
        state = 3;
    }
    if (state != 3 && state != 5) {
        if (actor == boss.owner) {
            if (boss.victim) release_victim();
            boss.attacking = 0;
            boss.recovery = 10;
            boss.walk_speed = 0;
        }
        return 0;
    }
    if (boss.owner != actor) {
        recomp_jason_reset();
        boss.owner = actor;
        boss.floor_y = MEMF(actor+0x9C);
    }
    float dt = fminf(3.0f, fmaxf(0.0f, MEMF(TITLE_DATA(0x1628150))));
    sample_ash_action(player);
    boss.grab_delay = fmaxf(0.f,boss.grab_delay-dt);
    boss.rush_delay = fmaxf(0.f,boss.rush_delay-dt);
    boss.revival_guard = fmaxf(0.f,boss.revival_guard-dt);
    boss.shell_group = fmaxf(0.f,boss.shell_group-dt);
    boss.saw_gap = fmaxf(0.f,boss.saw_gap-dt);
    boss.combo_gap = fmaxf(0.f,boss.combo_gap-dt);
    boss.knockdown_grace = fmaxf(0.f,boss.knockdown_grace-dt);
    /* Machete movement is authored below. Retail pellet and melee scripts
       can leave a separate launch impulse even after declining their clips. */
    MEMF(actor+0xD4) = MEMF(actor+0xD8) = MEMF(actor+0xDC) = 0;
    MEMF(actor+0xA8) = 0;
    if (boss.air != ON_ICE) {
        advance_launch(actor,state,dt);
        return 1;
    }
    if (boss.reaction) {
        unsigned duration = boss.reaction == SIT_UP ? SIT_UP_FRAMES : FLINCH_FRAMES;
        MEMF(actor+0xA4) = MEMF(actor+0xAC) = 0;
        publish_pose(actor,state,boss.reaction,fminf(duration-1,boss.reaction_age),
                     0,boss.reaction_age==0);
        move_on_map(actor);
        boss.reaction_age += dt;
        if (boss.reaction_age >= duration) boss.reaction = 0;
        return 1;
    }
    float dx = MEMF(player + 0x98) - MEMF(actor + 0x98);
    float dz = MEMF(player + 0xA0) - MEMF(actor + 0xA0);
    float dy = fabsf(MEMF(player + 0x9C) - MEMF(actor + 0x9C));
    float dist = hypotf(dx, dz);
    float fx = MEMF(actor + 0xC8), fz = MEMF(actor + 0xD0);
    float heading = atan2f(fz, fx);
    float aim_x = dx, aim_z = dz;
    int detour = !boss.attacking && route_around_water(MEMF(actor+0x98),MEMF(actor+0xA0),dx,dz,&aim_x,&aim_z);
    if (!boss.attacking && !detour && dist > 6.f)
        detour = crystal_lake_waypoint(MEMF(actor+0x98),MEMF(actor+0xA0),&aim_x,&aim_z);
    float angle = atan2f(fx*aim_z - fz*aim_x, fx*aim_x + fz*aim_z);
    if (dist > 0.01f) {
        float rate = boss.attacking ? (boss.age < swings[boss.move].turn_until ? .032f : 0.0f) : .105f;
        heading += fmaxf(-rate*dt, fminf(rate*dt, angle));
    }
    fx = cosf(heading);
    fz = sinf(heading);
    MEMF(actor + 0xC8) = fx;
    MEMF(actor + 0xD0) = fz;
    float aim_length = hypotf(aim_x,aim_z);
    float alignment = aim_length > .01f ? (fx*aim_x + fz*aim_z)/aim_length : 1;
    unsigned clip = STALK;
    int restart = 0;
    float speed = 0;
    unsigned move = boss.move;
    float before = 0;
    int missed_grab = 0;
    if (!boss.attacking) {
        boss.recovery = fmaxf(0, boss.recovery - dt);
        int choice = -1;
        if (!detour && dy < 6.f && alignment > .76f && !boss.recovery &&
            !MEM32(TITLE_DATA(0x165A040)) && (int16_t)MEM16(player+0x110)>0 &&
            MEM32(player+8) != 81)  /* let the native heavy fall finish */
            choice = choose_move(dist,alignment,dy);
        if (choice >= 0) {
            move = boss.move = (unsigned)choice;
            boss.seen |= 1u<<move;
            boss.attacking = 1;
            boss.age = 0;
            boss.hit = 0;
            boss.caught_at = -1.f;
            restart = 1;
            unsigned attack = swings[move].clip;
            if (attack==RUSH) boss.rush_delay = 165.f;
            if (attack==THRUST || is_grab(attack)) boss.grab_delay = 115.f;
            if (getenv("RECOMP_TRACE_JASON_POISE"))
                fprintf(stderr,"[JASON] Attack %u distance %.2f\n",attack,dist);
        } else if (detour || dist > 7.5f) {
            speed = .49f * fmaxf(0, alignment);
        }
    }
    if (boss.attacking) {
        clip = swings[move].clip;
        before = boss.age;
        boss.age += dt*swings[move].playback;
        if (clip == THRUST && boss.age >= 21 && boss.age <= 32 && dist > 7.0f)
            speed = .32f;
        if (clip==RUSH && !boss.hit && dt>0.f) {
            /* Integrate only the committed part of the step. Let a sidestep
               carry Jason past Ash, but don't cross the hole in the ice. */
            float ticks = fmaxf(0.f,fminf(31.f,boss.age)-fmaxf(before,14.f));
            speed = 1.33f*ticks/(swings[move].playback*dt);
            float x = MEMF(actor+0x98)-718.f, z = MEMF(actor+0xA0)-1624.f;
            float advance = speed*dt;
            if (hypotf(x+advance*fx,z+advance*fz)<8.f && x*fx+z*fz<0.f)
                speed = 0;
        }
        /* The contact callback runs after this tick. Only branch on the
           following tick so the last part of the reach can still connect. */
        missed_grab = is_grab(clip) && before >= swings[move].active_end && boss.caught_at < 0.f;
        if (boss.age >= swings[move].duration ||
            (missed_grab && boss.age >= 2.f*swings[move].active_end)) {
            boss.attacking = 0;
            boss.recovery = swings[move].recovery;
            boss.stride = 0;
        }
    }
    if (clip == STALK) {
        float change = .102f*dt;
        boss.walk_speed += fmaxf(-change,fminf(change,speed-boss.walk_speed));
        speed = boss.walk_speed;
    } else {
        boss.walk_speed = 0;
    }
    MEMF(actor + 0xA4) = fx*speed;
    MEMF(actor + 0xAC) = fz*speed;
    /* The stock crowd action interpreter chooses a new Deadite gait from
       its speed flags. Drive the private clips directly on the actor while
       keeping the world collision step and skeletal renderer in service. */
    float frame;
    if (clip == STALK) {
        if (speed > .01f)
            boss.stride = fmodf(boss.stride + dt*speed/.49f, 34.0f);
        frame = boss.stride;
    } else if (missed_grab) {
        /* Retract the empty hand; no lift, throw or second contact. */
        frame = fmaxf(0.f,2.f*swings[move].active_end-boss.age);
    } else {
        frame = fminf(swings[move].duration - 1, boss.age);
    }
    publish_pose(actor,state,clip,frame,speed,restart);
    /* Resolve the requested step against the same floor and walls used
       by other native NPCs before their world transform is published. */
    if (restart)
        boss.previous_target = (Point){fx*dz-fz*dx, MEMF(player+0x9C)-MEMF(actor+0x9C), fx*dx+fz*dz};
    move_on_map(actor);
    boss.floor_y = MEMF(actor+0x9C);
    if (boss.victim) position_victim(actor, fx, fz, dt, before);
    int followup = clip == CROSSCUT && boss.age >= RETURN_START;
    unsigned hit_bit = followup ? 2u : 1u;
    if (clip != STALK && !missed_grab && (int16_t)MEM16(player+0x110)>0 &&
        !MEM32(TITLE_DATA(0x165A040))) {
        dx = MEMF(player + 0x98)-MEMF(actor + 0x98);
        dz = MEMF(player + 0xA0)-MEMF(actor + 0xA0);
        Point feet = {fx*dz-fz*dx, MEMF(player+0x9C)-MEMF(actor+0x9C), fx*dx+fz*dz};
        Point last = boss.previous_target;
        boss.previous_target = feet;
        if (!(boss.hit & hit_bit) && attack_contact(move,before,boss.age,last,feet,followup)) {
            *damage = swings[move].damage;
            boss.hit |= hit_bit;
            if (getenv("RECOMP_TRACE_JASON_POISE"))
                fprintf(stderr,"[JASON] Contact %u/%u at %.2f\n",clip,hit_bit,boss.age);
        }
    }
    return 1;
}

void recomp_jason_hit_reaction(uint32_t attacker, int lethal)
{
    uint32_t player = MEM32(TITLE_DATA(0x1619BDC));
    float x = MEMF(player + 0x98) - MEMF(attacker + 0x98);
    float z = MEMF(player + 0xA0) - MEMF(attacker + 0xA0);
    float distance = fmaxf(.001f,hypotf(x,z));

    // The retail melee handler classifies the incoming direction against Ash's
    // facing, then selects a reaction for his currently equipped weapon.
    g_esp -= 12;
    uint32_t incoming = g_esp;
    MEMF(incoming) = x/distance;
    MEMF(incoming+4) = 0;
    MEMF(incoming+8) = z/distance;
    PUSH32(g_esp, 0u);
    PUSH32(g_esp, player + 0xC8);
    PUSH32(g_esp, incoming);
    PUSH32(g_esp, TITLE_TEXT(0x0005CCCEu));
    RECOMP_ABI_CALL(TITLE_TEXT(0x000A3A40u), TITLE_FUNCTION(sub_000A3A40, sub_000A3A30));
    g_esp += 24;
    unsigned direction = g_eax;

    unsigned clip = MEM32(attacker+8);
    if (!lethal && (clip == THRUST || is_grab(clip))) {
        PUSH32(g_esp, 999u);
        PUSH32(g_esp, HELD_REACTION);
        PUSH32(g_esp, player);
        PUSH32(g_esp, 0x0002AF15u);
        RECOMP_ABI_CALL(0x00028E60u, sub_00028E60);
        g_esp += 12;
        if (MEM32(player+8) != HELD_REACTION) {
            knock_down(player, direction);
            return;
        }
        boss.contact = (Point){MEMF(player+0x98), MEMF(player+0x9C), MEMF(player+0xA0)};
        boss.entry_heading = atan2f(MEMF(player+0xD0), MEMF(player+0xC8));
        boss.caught_at = boss.age;
        boss.lift = boss.slam_shift = 0;
        boss.slamming = 0;
        boss.victim = player;
        if (clip == THRUST) spray_at_wound(attacker, player);
    } else if (lethal || clip == CHOP || clip == RUSH) {
        knock_down(player, direction);
        if (clip == RUSH && !lethal) {
            MEMF(player+0xD4) = .84f*MEMF(attacker+0xC8);
            MEMF(player+0xDC) = .84f*MEMF(attacker+0xD0);
        }
    } else {
        PUSH32(g_esp, direction);
        PUSH32(g_esp, player);
        PUSH32(g_esp, TITLE_TEXT(0x0005ECDDu));
        RECOMP_ABI_CALL(0x0002AD60u, sub_0002AD60);
        g_esp += 8;
    }
}
