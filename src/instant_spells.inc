#include "title_revision.h"

/* Included by the spell interpreter. Only the pickup call passes a nonzero
 * second argument to the cast routine. The book and scripted casts retain
 * their original targeting, costs, animations and damage. */
static int pickup_lightning, pickup_quake;
enum { pickup_targets=32, pickup_radius=100 };

/* Use the game's live hostile query and Lightning's original reach. Its
 * facing test is a strict dot > threshold, so -1 would miss an enemy
 * directly behind the vector. Normalize a scratch vector, never Ash's. */
static unsigned pickup_enemies(uint32_t list, int sorted)
{
    const uint32_t player=MEM32(TITLE_DATA(0x1619BDC));
    if (!player) return 0;
    esp-=12;
    const uint32_t forward=esp;
    MEMF(forward)=1.f;
    MEMF(forward+4)=MEMF(forward+8)=0.f;
    PUSH32(esp, sorted);
    PUSH32(esp, pickup_targets);
    PUSH32(esp, list);
    esp-=8;
    MEMF(esp+4)=-2.f;
    MEMF(esp)=pickup_radius;
    PUSH32(esp, forward);
    PUSH32(esp, player+0x98);
    PUSH32(esp, TITLE_TEXT(0x0009DF00u)); RECOMP_ABI_CALL(TITLE_TEXT(0x00058220u),TITLE_FUNCTION(sub_00058220, sub_00058210));
    esp+=40;
    return eax;
}

/* Roll damage once per victim on collection. Native wave particles sample
 * scattered points each frame, which leaves gaps in a full circle and
 * can hit a close enemy repeatedly. Keep the wave's wall check and attack
 * type so perks, deaths and the kill counter follow the usual path. */
static void pickup_seismic_hit(void)
{
    const uint32_t player=MEM32(TITLE_DATA(0x1619BDC));
    esp-=4*pickup_targets;
    const uint32_t list=esp;
    const unsigned count=pickup_enemies(list,0);
    for (unsigned i=0;i<count;++i) {
        const uint32_t target=MEM32(list+4*i);
        if (target==player || (int16_t)MEM16(target+0x110)<=0) continue;
        esp-=12;
        const uint32_t point=esp;
        MEMF(point)=MEMF(target+0x98);
        MEMF(point+4)=MEMF(target+0x9C)+3.f;
        MEMF(point+8)=MEMF(target+0xA0);
        PUSH32(esp,0); PUSH32(esp,0);
        PUSH32(esp,point); PUSH32(esp,player+0x98);
        PUSH32(esp,TITLE_TEXT(0x000A1E1Au)); RECOMP_ABI_CALL(0x00034440u,sub_00034440);
        esp+=28;
        if (eax) continue;
        PUSH32(esp,0x13); PUSH32(esp,player); PUSH32(esp,target);
        PUSH32(esp,TITLE_TEXT(0x000A1FB6u)); RECOMP_ABI_CALL(TITLE_TEXT(0x0005C930u),TITLE_FUNCTION(sub_0005C930, sub_0005C920));
        esp+=12;
    }
    esp+=4*pickup_targets;
}
