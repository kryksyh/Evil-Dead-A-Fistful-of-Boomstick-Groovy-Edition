#include "player_controls.h"
#include <math.h>

static void shape_stick(const int16_t raw[2], float deadzone, float curvature, float axes[2])
{
    float x = raw[0] / 32768.0f, y = raw[1] / 32768.0f;
    float length = sqrtf(x*x + y*y);
    if (length <= deadzone) {
        axes[0] = axes[1] = 0.0f;
        return;
    }
    float travel = fminf(1.0f, (length - deadzone) / (0.98f - deadzone));
    float response = travel * (1.0f - curvature + curvature * travel);
    axes[0] = x * (response / length);
    axes[1] = y * (response / length);
}

void recomp_shape_player_sticks(const int16_t raw[4], float axes[4])
{
    shape_stick(raw, 0.15f, 0.0f, axes);
    shape_stick(raw + 2, 0.12f, 0.45f, axes + 2);
}

unsigned recomp_aim_flick(float x,float y,int locked)
{
    // Poll on the simulation thread after stick remapping and dead zones,
    // before camera inversion. A tilt already in progress can't switch locks.
    static int latched;
    float length2=x*x+y*y;
    if (length2 < .15f*.15f) latched=0;
    if (latched || length2 < .50f*.50f) return 0;
    latched=1;
    if (!locked) return 0;
    if (fabsf(x)>=fabsf(y)) return x<0 ? AIM_LEFT : AIM_RIGHT;
    return y>0 ? AIM_FAR : AIM_NEAR;
}

uint32_t recomp_aim_neighbor(unsigned direction,float eye_x,float eye_z,float fx,float fz,
                            AimTarget current,const AimTarget *available,unsigned count)
{
    // Work in camera space. Lateral flicks step across the screen, vertical
    // flicks reach past (or in front of) the current enemy in a packed group.
    const float length=sqrtf(fx*fx+fz*fz);
    if (!(length>.001f) || !current.actor) return 0;
    fx/=length;
    fz/=length;
    const float x=current.x-eye_x, z=current.z-eye_z;
    const float depth=x*fx+z*fz;
    const float angle=atan2f(x*fz-z*fx,depth);
    float best=1.e30f;
    uint32_t selected=0;
    for (unsigned i=0;i<count;++i) {
        const AimTarget other=available[i];
        if (!other.actor || other.actor==current.actor) continue;
        const float dx=other.x-eye_x,dz=other.z-eye_z;
        const float distance=dx*fx+dz*fz;
        if (distance<=0.f) continue;
        const float across=atan2f(dx*fz-dz*fx,distance)-angle;
        const float along=distance-depth;
        float score;
        if (direction==AIM_LEFT || direction==AIM_RIGHT) {
            if ((direction==AIM_LEFT ? -across : across)<.012f) continue;
            score=fabsf(across)+.006f*fabsf(along);
        } else {
            if ((direction==AIM_NEAR ? -along : along)<1.f) continue;
            score=fabsf(across)+.018f*fabsf(along);
        }
        if (score<best) { best=score; selected=other.actor; }
    }
    return selected;
}

int recomp_ground_gait(uint32_t animation)
{
    // The three equipped-weapon families have their own walk, start, stop,
    // run and idle clips. Attacks, hit reactions and aiming use other clips.
    return animation <= 5 || animation == 0x0a || animation == 0x0b ||
           (animation >= 0x28 && animation <= 0x2c) || animation == 0xe2 ||
           (animation >= 0x78 && animation <= 0x7c) || animation == 0xeb;
}

uint32_t recomp_ground_stop(uint32_t gait, uint32_t requested)
{
    // Each weapon family has a planted stop as well as a long running skid.
    if (gait == 2 && requested == 0x0a) return 4;
    if (gait == 0x2b && requested == 0x2c) return 0x2a;
    if (gait == 0x7b && requested == 0x7c) return 0x7a;
    return requested;
}

void recomp_ground_steer(volatile float *facing_x, volatile float *facing_z, float target_x, float target_z,
                         float pressure_squared, float speed, float step, volatile float *move_x, volatile float *move_z)
{
    // Turn around the shortest arc. Blending two opposed vectors otherwise
    // leaves Ash running in his old direction through most of a reversal.
    float dot = *facing_x * target_x + *facing_z * target_z;
    float cross = *facing_x * target_z - *facing_z * target_x;
    float angle = atan2f(cross, dot);
    float max_turn = 0.49f * step; // 842 degrees/sec in 30 Hz simulation units.
    float turn = fmaxf(-max_turn, fminf(max_turn, angle));
    float heading = atan2f(*facing_z, *facing_x) + turn;
    *facing_x = cosf(heading);
    *facing_z = sinf(heading);

    // Honor the game's gait and movement locks, shorten the stride during
    // a pivot and let light stick pressure produce a measured walk.
    float alignment = fmaxf(0.0f, cosf(angle - turn));
    float stride = fminf(1.0f, 0.18f + 1.22f * sqrtf(pressure_squared));
    float travel = speed * stride * (0.18f + 0.82f * alignment);
    *move_x = target_x * travel;
    *move_z = target_z * travel;
}

static float camera_axis(float axis, float other, float threshold)
{
    // A small off-axis error accumulates into a large tilt during a long
    // turn. Taper the smaller component and preserve the full diagonal.
    // The radial dead zone has already been applied to the stick.
    if (fabsf(axis) >= fabsf(other)) return axis;
    float travel = (fabsf(axis) - threshold * fabsf(other)) / (1.0f - threshold);
    return copysignf(fmaxf(0.0f, travel), axis);
}

void recomp_camera_response(float *x, float *y, float horizontal, float vertical)
{
    // Filter in stick space before applying independent signed speeds.
    // Only change the local camera inputs, preserving aim flicks and movement.
    const float raw_x = *x, raw_y = *y;
    // Keep pitch-only adjustments straight within about 11 degrees of
    // vertical. A deliberate diagonal gradually brings yaw back in.
    *x = camera_axis(raw_x, raw_y, 0.20f) * horizontal;
    *y = camera_axis(raw_y, raw_x, 0.06f) * vertical;
}

float recomp_camera_follow(float step)
{
    // Roughly 33 ms half-life at every supported frame rate.
    return -expm1f(-0.70f * step);
}

static float tilt;
float recomp_camera_tilt(float input, float step)
{
    // The retail collision solver accepts a vertical orbit offset in [-1, 1].
    tilt = fminf(1.0f, fmaxf(-1.0f, tilt + input * (0.08f * step)));
    return tilt;
}

void recomp_reset_camera_tilt(void)
{
    tilt = 0.0f;
}
