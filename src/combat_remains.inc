#include "title_revision.h"

/* Cosmetic state for the level's dismemberment effect. The game simulates
 * one flying limb. At impact it frees that slot and emits two small gibs.
 * Keep only render data here, never an enemy or a pointer into an actor. */
enum { landed_capacity = 12, landed_ticks = 10 * 30 };
typedef struct {
    float matrix[16], end[3], remaining;
    uint32_t model;
    uint16_t textures[4], frame, bone, material;
    uint8_t part;
} LandedLimb;
static LandedLimb landed_limbs[landed_capacity];
static unsigned landed_cursor;

void clear_landed_limbs(void)
{
    memset(landed_limbs, 0, sizeof(landed_limbs));
    landed_cursor = 0;
}

static void tick_landed_limbs(float ticks)
{
    if (!(ticks > 0)) return;
    for (unsigned i = 0; i < landed_capacity; ++i)
        if (landed_limbs[i].remaining > 0)
            landed_limbs[i].remaining -= ticks;
}

/* The stock pool starts fading after it has spread. Stretch just the tail
 * to double its total life, preserving the normal bloody footprint window. */
static float blood_pool_age(float age, float life, float step, unsigned kind)
{
    if (kind < 1 || kind > 3 || !(step > 0) || !(life > 0)) return age;
    const float start = kind == 1 ? .6f : .5f;
    const float tail = age - start * life;
    if (tail <= 0) return age;
    return age - fminf(tail, step) / (2.f - start);
}

/* Rotate around the midpoint of the two collision probes so both ends
 * rest on the floor, even when the first end landed almost vertically. */
static void settle_limb(float m[16], const float a[3], const float b[3], float floor_y)
{
    const float dx=b[0]-a[0], dy=b[1]-a[1], dz=b[2]-a[2];
    const float h=sqrtf(dx*dx+dz*dz), length=sqrtf(h*h+dy*dy);
    const float x=h>.001f ? dx/h : 1.f, z=h>.001f ? dz/h : 0.f;
    const float c=length>.001f ? h/length : 1.f, s=length>.001f ? dy/length : 0.f;
    const float mid_x=(a[0]+b[0])*.5f, mid_z=(a[2]+b[2])*.5f;
    m[12]-=mid_x;
    m[13]-=(a[1]+b[1])*.5f;
    m[14]-=mid_z;
    for (int i=0; i<16; i+=4) {
        const float horizontal=x*m[i]+z*m[i+2];
        const float shift=(c-1.f)*horizontal+s*m[i+1];
        m[i]+=x*shift;
        m[i+1]=c*m[i+1]-s*horizontal;
        m[i+2]+=z*shift;
    }
    m[12]+=mid_x;
    m[13]+=floor_y+1.f;
    m[14]+=mid_z;
}

static void land_limb(uint32_t probes, float floor_y)
{
    const uint32_t model=MEM32(TITLE_DATA(0x16048B8)), skin=MEM32(TITLE_DATA(0x16048BC));
    const uint32_t materials=MEM32(TITLE_DATA(0x1645654));
    if (!model || !skin || !materials || !isfinite(floor_y)) return;
    LandedLimb *limb=&landed_limbs[landed_cursor];
    landed_cursor=(landed_cursor+1)%landed_capacity;
    limb->remaining=landed_ticks;
    limb->model=model;
    limb->part=MEM8(TITLE_DATA(0x16048B0));
    limb->frame=MEM16(TITLE_DATA(0x16048AE));
    limb->bone=MEM16(TITLE_DATA(0x16048AC));
    limb->material=MEM8(materials+4*MEM16(skin+0x20)+1);
    for (unsigned i=0; i<4; ++i) limb->textures[i]=MEM16(skin+0x24+4*i);
    memcpy(limb->matrix, (const void *)XBOX_PTR(TITLE_DATA(0x1604820)), sizeof(limb->matrix));
    memcpy(limb->end, (const void *)XBOX_PTR(TITLE_DATA(0x16048C0)), sizeof(limb->end));
    float points[6];
    memcpy(points, (const void *)XBOX_PTR(probes), sizeof(points));
    settle_limb(limb->matrix, points, points+3, floor_y);
}

static void landed_transform(const LandedLimb *limb, uint32_t matrix, uint32_t end)
{
    memcpy((void *)XBOX_PTR(matrix), limb->matrix, sizeof(limb->matrix));
    memcpy((void *)XBOX_PTR(end), limb->end, sizeof(limb->end));
    if (limb->remaining < 30.f)
        MEMF(matrix+0x34) -= 4.f * (1.f-limb->remaining/30.f);
}

static void landed_draw_args(const LandedLimb *limb, uint32_t args, uint32_t matrix)
{
    MEM32(args)=matrix;
    MEM32(args+4)=TITLE_DATA(0x163E6C4);
    memcpy((void *)XBOX_PTR(args+8), limb->textures, sizeof(limb->textures));
    MEM16(args+0x1C)=MEM16(args+0x1E)=limb->frame;
    MEM16(args+0x20)=limb->bone;
    MEM16(args+0x22)=limb->material;
    MEM8(args+0x2C)=limb->part;
}
