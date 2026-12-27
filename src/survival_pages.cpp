#include "title_revision.h"
#include "survival_pages.h"
#include "sword_lightning.h"
#include <algorithm>
#include <cstddef>
#include <iterator>

extern "C" ptrdiff_t xbox_GetMemoryOffset(void);

namespace survival {
unsigned PageInput::present(uint64_t nowMs) {
    if (!started) { started=true; start=nowMs; }
    const unsigned elapsed=unsigned(std::min<uint64_t>(leadMs+fadeMs,nowMs-start));
    shown=elapsed==leadMs+fadeMs;
    if (shown && !armed && (held&(take|reroll))) waiting=true;
    return elapsed;
}

unsigned PageInput::poll(uint64_t nowMs,unsigned buttons) {
    const unsigned edge=buttons&~held;
    held=buttons;
    if (armed) return edge;

    // Drop combat taps instead of queuing them. Every new attack restarts
    // the quiet period, even if the player keeps tapping past the fade.
    if (buttons&(take|reroll)) {
        released=false;
        if (shown) waiting=true;
    } else {
        if (!released) { released=true; releasedAt=nowMs; }
        if (shown && nowMs-releasedAt>=releaseMs) {
            armed=true;
            waiting=false;
        }
    }
    return 0;
}

namespace {
using P=Power;
using G=Grade;
using S=Sign;
constexpr Page pages[]={
    {L"Boomstick, Baby!","Shotgun blasts deal 15% more damage.",G::common,S::gun,6},
    {L"Groovy","Your chainsaw deals 20% more damage.",G::common,S::saw,6},
    {L"Shop Smart","Add this weapon to your inventory for the rest of this run.",G::common,S::sword,0},
    {L"Buckshot Buffet","Get 12 shrapnel shells. Switch ammo on your shotgun to use them.",G::common,S::shells,0},
    {L"Deadite Insurance","Gain one extra health gem and fill it immediately.",G::rare,S::health,4},
    {L"Knowby's Apprentice","Learn this spell and refill your magic.",G::common,S::spell,0},
    {L"Soul Survivor","Recover 4 magic for each Deadite killed.",G::rare,S::mana,3},
    {L"Bloodbath","Each chainsaw kill has a 35% chance to restore half a health gem.",G::rare,S::saw,1},
    {L"Double Trouble","Replace your shotgun with the eight-shot drum model. Get 24 extra shells.",G::legendary,S::drum,1},
    {L"Hail to the King","Survive one fatal blow with two health gems and 3 seconds of protection.",G::legendary,S::crown,1},
    {L"Demonic Pact","Deal double spell damage. Lose a quarter of your maximum health.",G::cursed,S::spell,1},
    {L"Trigger Happy","Fire and reload your shotgun twice as fast. Each blast spends an extra shell if you have one.",G::cursed,S::shot,1},
    {L"Blood Money","Each kill heals 25 health. Health pickups stop working.",G::cursed,S::health,1},
    {L"Mind Over Matter","Raise your magic limit by 25 and refill your magic.",G::common,S::mana,4},
    {L"Diamond Edge","Fit the strongest blade to your power saw. Keep your Groovy bonuses.",G::legendary,S::saw,1},
    {L"Thick Skin","Take 8% less damage from enemy attacks.",G::rare,S::health,5},
    {L"Fire Sale","Get 12 explosive shells and 16 standard shells.",G::rare,S::fire,0},
    {L"Patch Job","Recover up to two health gems and get 12 shells.",G::common,S::health,0},
    {L"Stockroom Key","Restock every gun you own. Get explosive and shrapnel shells and refill magic.",G::legendary,S::drum,0},
    {L"Last Laugh","Deal 10% more damage with every weapon and damaging spell.",G::rare,S::shot,5},
    {L"Box of Shells","Add 36 standard shotgun shells to your supply.",G::common,S::shells,0},
    {L"Razor Teeth","Sharpen the chain for harder hits with every swing and thrust.",G::common,S::saw,1},
    {L"More Horsepower","Fit a new motor. Your sharpened chainsaw deals 20% more damage.",G::rare,S::saw,1},
    {L"Cold Steel","Trade the sickle for a sword with a longer combo.",G::common,S::sword,1},
    {L"Shock and Awe","Electrify your sword. Sword hits deal double damage.",G::rare,S::sword,1},
    {L"Grave Digger","Sharpen your shovel. Shovel hits deal 50% more damage.",G::common,S::sword,1},
    {L"Long Shot","Fit a longer barrel. All pistol rounds deal 50% more damage.",G::rare,S::gun,1},
    {L"Blood Drive","Upgrade the Leecher to spray blood. Get 100 units of blood.",G::rare,S::shot,1},
    {L"Light It Up","Turn your spray pump into a flamethrower and get 100 more fuel.",G::rare,S::fire,1},
    {L"Hot Lead","Get 24 armor-piercing and 24 incendiary rounds for the pistol.",G::common,S::gun,0},
    {L"Heavy Metal","Get 60 armor-piercing and 60 incendiary rounds for the Gatling gun.",G::rare,S::drum,0},
    {L"Sour Grapes","Get 12 rounds of grapeshot for the hand cannon.",G::common,S::shells,0},
    {L"Fireworks","Get 6 Molotovs, 6 sticks of dynamite and 6 flares for the grenade launcher.",G::rare,S::fire,0}
};
static_assert(std::size(pages)==unsigned(P::count));
// Each row names the actual inventory slot. Replacements are ordered from
// first to last so a later tier also retires its whole line from Shop Smart.
struct Gear {
    unsigned id;
    const wchar_t *name;
    unsigned previous=0;
    Power power=P::shop;
};
constexpr Gear gear[]={
    {2,L"Shovel"}, {8,L"Sickle"}, {11,L"Leecher"}, {13,L"Pistol"},
    {18,L"Hand cannon"}, {19,L"Molotov cocktails"}, {22,L"Grenade launcher"},
    {23,L"Spray pump"}, {25,L"Gatling gun"}, {26,L"Dynamite"},
    {3,L"Sharpened shovel",2,P::spade},
    {5,L"Sharpened chainsaw",4,P::sharpen}, {6,L"Power chainsaw",5,P::motor},
    {7,L"Diamond chainsaw",6,P::steel},
    {9,L"Sword",8,P::blade}, {10,L"Electric sword",9,P::electric},
    {12,L"Exsanguinator",11,P::siphon}, {14,L"Long-barrel pistol",13,P::barrel},
    {17,L"Drum shotgun",15,P::drum}, {24,L"Flamethrower",23,P::torch}
};
// One entry per ammo pool. The launcher can fire the two throwables from
// their existing stocks. Slot 21 has no usable hand weapon, flares use 15.
struct Supply { unsigned pool, gun, rounds; Power page=P::shop; };
constexpr Supply supplies[]={
    {4,13,48}, {5,13,24,P::pistolAmmo}, {6,13,24,P::pistolAmmo},
    {7,25,120}, {8,25,60,P::gatlingAmmo}, {9,25,60,P::gatlingAmmo},
    {10,12,100}, {11,18,18}, {12,18,12,P::grape},
    {13,19,6,P::launcherAmmo}, {14,26,6,P::launcherAmmo}, {15,22,6,P::launcherAmmo},
    {16,23,100}
};
// Story locks, summons and possession can require actors a Survival map never loads.
struct Spell { unsigned id; const wchar_t *name; };
constexpr Spell spells[]={
    {0,L"Stun"}, {1,L"Extra Strength"}, {3,L"Seismic Wave"},
    {4,L"Rain of Fire"}, {10,L"Lightning"}
};
template<class T> T &at(unsigned address) { return *reinterpret_cast<T *>(xbox_GetMemoryOffset()+address); }
unsigned actor() { return at<unsigned>(TITLE_DATA(0x1619bdc)); }
unsigned player() { return at<unsigned>(TITLE_DATA(0x1619bd8)); }
int16_t &hp() { return at<int16_t>(actor()+0x110); }
int16_t &maxHp() { return at<int16_t>(player()+0xfc); }
float &mana() { return at<float>(TITLE_DATA(0x16041c0)); }
float &maxMana() { return at<float>(TITLE_DATA(0x16041c4)); }
unsigned &owned(unsigned id) { return at<unsigned>(TITLE_DATA(0x1603dc0)+4*id); }
int16_t &variant(unsigned id) { return at<int16_t>(TITLE_DATA(0x1603e54)+16*id); }
unsigned &weapon(unsigned slot) { return at<unsigned>(TITLE_DATA(0x16040a4)+4*slot); }
unsigned &learned(unsigned id) { return at<unsigned>(TITLE_DATA(0x16041e4)+4*id); }
unsigned &enabled(unsigned pool) { return at<unsigned>(TITLE_DATA(0x163600)+16*pool); }
int16_t &reserve(unsigned pool) { return at<int16_t>(TITLE_DATA(0x163604)+16*pool); }
int16_t &clip(unsigned pool) { return at<int16_t>(TITLE_DATA(0x163606)+16*pool); }
void supply(unsigned pool,unsigned rounds,unsigned gun) {
    if (!pool) return;
    unsigned capacity=std::min(999u,at<unsigned>(TITLE_DATA(0x162aa4)+80*gun));
    int total=std::min(9999,std::max(0,int(reserve(pool))+clip(pool)+int(rounds)));
    enabled(pool)=1;
    clip(pool)=int16_t(std::min(int(capacity),total));
    reserve(pool)=int16_t(total-clip(pool));
}
void replace(unsigned base,unsigned upgrade) {
    owned(upgrade)=1;
    variant(upgrade)=variant(base);
    owned(base)=0;
    for (unsigned i=0;i<3;++i) if (weapon(i)==base) weapon(i)=upgrade;
}
unsigned current(unsigned base) {
    unsigned active=owned(base)==1 ? base : 0;
    for (const auto &g:gear) if (g.previous==base) {
        base=g.id;
        if (owned(base)==1) active=base;
    }
    return active;
}
const Gear *equipment(P power,unsigned item=0) {
    for (const auto &g:gear)
        if (g.power==power && (power!=P::shop || item==g.id)) return &g;
    return nullptr;
}
bool eligible(const Gear &g) {
    return (!g.previous || owned(g.previous)==1) && !current(g.id);
}
unsigned carrier(const Supply &box) {
    if (box.page==P::launcherAmmo && owned(22)==1) return 22;
    return current(box.gun);
}
bool canUse(P page) {
    if (page==P::launcherAmmo) return owned(22)==1;
    for (const auto &box:supplies) if (box.page==page) return carrier(box)!=0;
    return true;
}
void refill(P page) {
    for (const auto &box:supplies) if (page==P::hoard || box.page==page)
        if (const unsigned gun=carrier(box)) supply(box.pool,box.rounds,gun);
}
void equip(const Gear &g) {
    if (g.previous) replace(g.previous,g.id);
    else { owned(g.id)=1; variant(g.id)=0; }
    if (g.id==17) supply(1,24,17);
    else if (g.id==22) refill(P::launcherAmmo);
    else for (const auto &box:supplies) {
        if (box.gun==g.id && (box.page==P::shop || box.page==P::launcherAmmo))
            supply(box.pool,box.rounds,g.id);
        if (g.id==24 && box.gun==23) supply(box.pool,box.rounds,g.id);
    }
}
unsigned pick(Book &book,bool magic) {
    unsigned chosen=~0u,n=0;
    if (magic) {
        for (const auto &s:spells) if (learned(s.id)!=1 && book.random(++n)==0) chosen=s.id;
    } else {
        for (const auto &g:gear) if (!g.previous && eligible(g) && book.random(++n)==0) chosen=g.id;
    }
    return chosen;
}
}
const Page &page(Power id) { return pages[unsigned(id)]; }
const wchar_t *itemName(Choice c) {
    if (const auto *g=equipment(c.power,c.item)) return g->name;
    if (c.power==P::apprentice) for (auto &s:spells) if (s.id==c.item) return s.name;
    return L"";
}
unsigned Book::random(unsigned bound) {
    rng^=rng<<13; rng^=rng>>17; rng^=rng<<5;
    return unsigned((uint64_t(rng)*bound)>>32);
}
Loot Book::rollDrop(unsigned previous) {
    // Seven instant spells, three chances for ammunition and two for
    // health. Only offer refills Ash can use. Never repeat the last item.
    constexpr unsigned scrolls[]={200,201,203,204,210,205,206};
    Loot choices[std::size(scrolls)+2];
    unsigned count=0;
    for (unsigned id:scrolls) if (id!=previous) choices[count++]={id,1};
    if (previous!=370 && !rank(P::bloodMoney) && actor() && player() && hp()<maxHp()) {
        choices[count++]={370,1};
        choices[count++]={370,1};
    }
    // Standard refills follow the upgraded weapon. Special rounds enter
    // through the book before they can turn up in a drop.
    Loot ammo[1+std::size(supplies)];
    unsigned boxes=0;
    if (previous!=101) ammo[boxes++]={101,8};
    for (const auto &box:supplies)
        if (previous!=100+box.pool && carrier(box) && (box.page==P::shop || enabled(box.pool)))
            ammo[boxes++]={100+box.pool,std::max(1u,box.rounds/4)};
    const unsigned roll=random(count+(boxes ? 3 : 0));
    return roll<count ? choices[roll] : ammo[random(boxes)];
}
void Book::vitals(Spread &v) const {
    if (actor() && player()) {
        v.health=std::max(0,int(hp())); v.capacity=std::max(0,int(maxHp()));
        v.magic=unsigned(std::max(0.f,mana())); v.maxMagic=unsigned(std::max(0.f,maxMana()));
    }
}
void Book::deal(Spread &v,const Spread *old) {
    v.selected=0;
    v.rerolls=spent<rerollsPerRun ? rerollsPerRun-spent : 0;
    vitals(v);
    if (old) v.claimed=old->claimed;
    const unsigned slots=v.claimed<3 ? 2 : 3;
    const auto gun=pick(*this,false),spell=pick(*this,true);
    const bool caster=learned(3)==1 || learned(4)==1 || learned(10)==1;
    bool curse=false;
    // Deal the milestone first, then shuffle its position. Supplies keep all
    // three slots useful even in an endless run with every rank filled.
    for (unsigned slot=0;slot<slots;++slot) {
        const bool milestone=slots==3 && !slot && v.wave%5==0;
        const Grade required=v.wave%10==0 ? G::legendary : G::rare;
        unsigned weight=0;
        for (unsigned pass=0;pass<2 && !weight;++pass) {
            for (unsigned i=0;i<std::size(pages);++i) {
                auto id=P(i);
                const auto &card=page(id);
                const auto grade=card.grade;
                if (milestone && grade!=required) continue;
                if (card.limit && rank(id)>=card.limit) continue;
                if (grade==G::legendary && v.wave<5) continue;
                if (grade==G::cursed && (curse || v.wave<2)) continue;
                const auto *upgrade=equipment(id);
                if ((upgrade && !eligible(*upgrade)) || (id!=P::shop && !canUse(id)) ||
                    (id==P::shop && gun==~0u) || (id==P::apprentice && spell==~0u) ||
                    (id==P::pact && !caster) || (id==P::insurance && v.capacity>=1600) ||
                    (id==P::focus && v.maxMagic>=200) ||
                    (id==P::firstAid && v.health>=v.capacity)) continue;
                auto same=[id](const Choice &c){return c.power==id;};
                if (std::any_of(v.choices.begin(),v.choices.begin()+slot,same)) continue;
                if (old && slots==2 && same(old->choices[v.claimed])) continue;
                if (old && !pass && std::any_of(old->choices.begin(),old->choices.end(),same)) continue;
                unsigned w=grade==G::legendary ? 2 : grade==G::rare ? 7 : grade==G::cursed ? 5 : 12;
                if (id==P::shop) w+=18;
                if (id==P::apprentice || upgrade) w+=8;
                weight+=w;
                if (random(weight)<w)
                    v.choices[slot]={id,id==P::shop ? gun : id==P::apprentice ? spell : 0,rank(id)+1};
            }
        }
        curse|=page(v.choices[slot].power).grade==G::cursed;
    }
    for (unsigned n=slots;n>1;--n) std::swap(v.choices[n-1],v.choices[random(n)]);
    if (slots==2) {
        v.choices[2]=old->choices[v.claimed];
        std::swap(v.choices[2],v.choices[v.claimed]);
        if (v.selected==v.claimed) v.move(1);
    }
}

void Book::remember() {
    auto &s=initial;
    s.actor=actor(); s.player=player();
    s.hp=hp(); s.maxHp=maxHp(); s.mana=mana(); s.maxMana=maxMana();
    for (unsigned i=0;i<3;++i) s.active[i]=weapon(i);
    for (unsigned i=0;i<12;++i) s.spells[i]=learned(i);
    for (unsigned i=1;i<18;++i) s.ammo[i]={enabled(i),reserve(i),clip(i)};
    for (unsigned i=1;i<27;++i) s.gear[i]={owned(i),variant(i)};
}
void Book::restore() {
    const auto &s=initial;
    if (s.actor) {
        if (s.player && player()==s.player && actor()==s.actor && at<unsigned>(TITLE_DATA(0x16d5d0))==1) {
            maxHp()=s.maxHp;
            // Don't undo the death animation on the way to the results screen.
            if (hp()>0) hp()=s.hp;
        }
        mana()=s.mana; maxMana()=s.maxMana;
        for (unsigned i=0;i<3;++i) weapon(i)=s.active[i];
        for (unsigned i=0;i<12;++i) learned(i)=s.spells[i];
        for (unsigned i=1;i<18;++i) {
            enabled(i)=s.ammo[i].enabled; reserve(i)=s.ammo[i].spare; clip(i)=s.ammo[i].clip;
        }
        for (unsigned i=1;i<27;++i) { owned(i)=s.gear[i].enabled; variant(i)=s.gear[i].type; }
        at<unsigned>(TITLE_DATA(0x16388ac))=1;
    }
    *this=Book{};
}
void Book::heal(unsigned amount) {
    if (actor() && player() && hp()>0 && maxHp()>0)
        hp()=int16_t(std::min(int(maxHp()),int(hp())+int(amount)));
}
void Book::apply(Choice c) {
    if (!actor() || !player() || hp()<=0) return;
    const auto power=c.power;
    const auto *g=equipment(power,c.item);
    if (g ? !eligible(*g) : power==P::shop || !canUse(power)) return;
    if (!initial.actor) remember();
    if (page(power).limit) ++ranks[unsigned(power)];
    if (g) {
        equip(*g);
        at<unsigned>(TITLE_DATA(0x16388ac))=1;
        return;
    }
    const auto shotgun=owned(17)==1 ? 17u : 15u;
    switch (power) {
    case P::apprentice: learned(c.item)=1; mana()=maxMana(); break;
    case P::pistolAmmo: case P::gatlingAmmo: case P::grape: case P::launcherAmmo:
        refill(power); break;
    case P::buckshot: supply(2,12,shotgun); break;
    case P::insurance: maxHp()=int16_t(std::min(1600,maxHp()+200)); heal(200); break;
    case P::focus: maxMana()=std::min(200.f,maxMana()+25); mana()=maxMana(); break;
    case P::pact:
        maxHp()=int16_t(maxHp()*3/4);
        hp()=std::min(hp(),maxHp());
        break;
    case P::fire: supply(3,12,shotgun); supply(1,16,shotgun); break;
    case P::firstAid: heal(400); supply(1,12,shotgun); break;
    case P::hoard:
        supply(1,48,shotgun); supply(2,16,shotgun); supply(3,16,shotgun);
        refill(power);
        mana()=maxMana();
        break;
    case P::ammo: supply(1,36,shotgun); break;
    default: break; // Passive effects read their rank from this run.
    }
    at<unsigned>(TITLE_DATA(0x16388ac))=1;
}
void Book::harvest(unsigned total) {
    if (total<=harvested) return;
    const unsigned count=total-harvested;
    harvested=total;
    if (rank(P::survivor)) mana()=std::min(maxMana(),mana()+4.f*rank(P::survivor)*count);
    if (rank(P::bloodMoney)) heal(25*count);
}
int Book::defend(int damage) {
    if (grace>0) return 0;
    damage=std::max(1,(damage*(100-8*int(rank(P::buck)))+50)/100);
    if (rank(P::king) && !savedOnce && actor() && hp()>0 && damage>=hp()) {
        savedOnce=true;
        grace=90;
        hp()=int16_t(std::min(400,int(maxHp())));
        return 0;
    }
    return damage;
}
int Book::strike(unsigned attack,int damage,unsigned target,unsigned source) {
    if (damage<=0 || !target || target==actor()) return damage;
    // Damage types in the native 44-byte hit table. One shot can land
    // several pellets, and the last one can have a different damage type.
    const bool magic=attack==17 || attack==19 || attack==33;
    if (source!=actor() && !magic) return damage;
    const bool saw=(attack>=4 && attack<=6) || attack==10 || (attack>=45 && attack<=52);
    const bool shells=attack==0 || attack==2 || attack==3 || attack==38 || attack==39 || attack==56;
    // A slot swap changes the model but common attacks still arrive as
    // base hits. Preserve critical hits and Strength, and never scale an
    // already upgraded saw hit (45..52) a second time.
    if (saw && attack<45 && weapon(1)>=5 && weapon(1)<=7) {
        // Native hit table: swing, low swing, power swing, thrust.
        constexpr int base[]={25,25,100,3}, sharp[]={50,50,150,5}, diamond[]={65,65,200,7};
        unsigned type=attack==10 ? 3 : attack-4;
        int tier=weapon(1)==7 ? diamond[type] : sharp[type];
        if (weapon(1)==6) tier=tier*6/5;
        damage=(damage*tier+base[type]/2)/base[type];
    } else if (lightning::swordHit(weapon(0),attack)) {
        damage*=2;
    } else if ((weapon(0)==3 && (attack==1 || attack==11 || attack==31)) ||
               (weapon(0)==14 && (attack==8 || attack==9 || attack==40 || attack==41))) {
        damage=(damage*3+1)/2;
    }
    unsigned percent=100+10*rank(P::vengeance);
    if (saw) percent+=20*rank(P::groovy);
    if (shells) percent+=15*rank(P::boomstick);
    if (magic && rank(P::pact)) percent*=2;
    int hit=std::min(32767,(damage*int(percent)+50)/100);
    if (saw && rank(P::bloodbath)) {
        const int left=at<int16_t>(target+0x110);
        if (left>0 && hit>=left && random(100)<35) heal(100);
    }
    return hit;
}
}
