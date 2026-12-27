#include "title_revision.h"
#include "survival_arena.h"
#include "survival.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

extern "C" ptrdiff_t xbox_GetMemoryOffset(void);
namespace survival {
namespace {
// End points in map coordinates. Reuse the actual choke points in the walls,
// fences and terrain. Only the open portions of each perimeter need a seal.
constexpr Gate outskirts[]={
    {284,410,1511,455,1511,47,25},
    {285,697,1777,697,1823,51,25}
};
constexpr Gate university[]={
    // Keep the street, bus and forecourt connected. Seal only the exits
    // beyond the brick returns, the service alley and the college arch.
    {392,2158,1260,2306,1260,31,30},
    {393,1870,928,1923,928,31,30},
    {394,1950,1293,1950,1347,28,28},
    {395,1919,904,2018,904,31,30},
    {396,2134,888,2186,888,31,30}
};
constexpr Gate museum[]={{416,1150,763,1202,763,19,26}};
constexpr Gate colonial[]={{435,2205,2232,2259,2232,63,29}};
constexpr Gate civil[]={
    {596,655,2100,655,1819,36,32},
    {597,654,1820,806,1808,36,32},
    {598,837,1808,995,1808,36,32},
    {600,648,2099,804,2099,36,32}
};
constexpr Gate evil[]={
    {409,1901,1029,1901,1105,-3,29},
    {410,2204,1033,2204,1118,-3,34},
    {411,2204,1118,2204,1238,-3,34}
};
constexpr Gate lumber[]={
    // The fences and the back wall already enclose both workshop bays.
    {115,838,719,856,719,38,23}
};
constexpr Gate station[]={{399,1579,2194,1685,2194,26,32}};

// Space the initial group around the arena. Rotate the remaining locations
// into play on later waves, with alternatives if Ash is camping a spawn.
constexpr Point streets[]={
    {590,55,1567},{527,55,1703},{764,55,1637},{609,55,1754},
    {571,55,1584},{560,55,1718},{642,55,1768},{557,55,1553},
    {449,55,1553},{675,55,1600},{475,55,1745},{751,55,1543},
    {502,55,1641},{690,55,1671},{434,55,1623},{644,55,1540},
    {555,55,1640},{603,55,1698},{720,55,1614},{484,55,1573},
    {652,55,1640},{461,55,1682},{596,55,1619},{546,55,1750},
    {725,55,1664},{447,55,1594},{665,55,1735},{634,55,1587},
    {479,55,1673},{494,55,1536}
};
constexpr Point campus[]={
    {2070,37,1320},{2021,39,1207},{2229,39,1168},{1885,39,1080},
    {2077,37,1299},{2118,39,1166},{2091,37,1264},{2059,39,1049},
    {1995,39,1160},{2162,39,995},{2021,39,969},{2191,39,1222},
    {1899,39,1156},{2090,39,1212},{2250,39,1115},{2098,39,933},
    {1795,41,981},{2032,39,1074},{1908,39,1184},{2104,39,1121},
    {2016,37,1316},{2061,39,1167},{2239,39,1029},{1902,39,982},
    {1982,39,948},{2226,39,1122},{2042,39,984},{2146,39,1164},
    {2034,37,1317},{1896,39,1040}
};
// Keep every wave on the connected side of the closed west door.
constexpr Point basement[]={
    {1204,25,715},{1036,25,576},{1279,25,606},{1089,25,562},
    {1158,25,617},{1264,25,718},{1194,25,562},{1305,25,547},
    {1057,25,627},{1122,25,711},{1279,25,677},{1050,25,541},
    {1222,25,610},{1168,25,743},{1092,25,645},{1316,25,592},
    {1027,25,666},{1254,25,567},{1084,25,703},{1223,25,718},
    {1232,25,562},{1090,25,605}
};
constexpr Point square[]={
    {2291,74,2284},{2340,74,2453},{2194,74,2447},{2243,74,2251},
    {2293,74,2302},{2340,74,2426},{2194,74,2426},{2219,74,2249},
    {2262,74,2340},{2181,74,2330},{2263,74,2467},{2304,74,2393},
    {2202,74,2297},{2230,74,2393},{2258,74,2298},{2291,74,2466},
    {2324,74,2342},{2242,74,2427},{2177,74,2389},{2263,74,2252},
    {2323,74,2471},{2200,74,2473}
};
constexpr Point camp[]={
    {746,44,1953},{913,44,1867},{712,44,2036},{941,44,1932},
    {701,44,1864},{831,44,1979},{685,44,1986},{786,44,1883},
    {699,44,1916},{850,44,1849},{759,44,2081},{888,44,1966},
    {769,44,1945},{879,44,1822},{670,44,1842},{813,44,2012},
    {689,44,2084},{750,44,1904},{879,44,1877},{665,44,1942},
    {946,44,1880},{819,44,1931},{731,44,1835},{685,44,2022},
    {709,44,1969},{868,44,1980},{926,44,1930},{758,44,1980},
    {680,44,2062},{834,44,1871}
};
constexpr Point ruins[]={
    {2062,9,1112},{2062,9,1158},{2125,9,1182},{2062,9,1181},
    {2062,9,1127},{2143,9,1201},{2145,9,1159},{2181,9,1183},
    {1989,9,1196},{2120,9,1082},{2035,9,1055},{2159,9,1116},
    {2011,9,1135},{2081,9,1201},{2180,9,1075},{1940,9,1165},
    {2084,9,1091},{2150,9,1071},{2012,9,1081},{2125,9,1121},
    {2094,9,1164},{2028,9,1184}
};
constexpr Point temple[]={
    {284,32,470},{383,32,521},{468,32,363},{321,32,305},
    {315,32,500},{442,32,468},{394,32,304},{269,32,399},
    {493,32,411},{350,32,481},{302,32,353},{435,32,511},
    {409,32,353},{352,32,326}
};
constexpr Point showdown[]={
    {328,34.3f,379},{385,34.3f,504},{462,34.3f,431},{397,34.3f,311},
    {340,34.3f,475},{434,34.3f,482},{452,34.3f,363},{359,34.3f,327},
    {293,34.3f,470},{492,34.3f,391},{388,34.3f,463},{424,34.3f,334},
    {316,34.3f,347},{447,34.3f,453},{385,34.3f,358},{426,34.3f,421},
    {365,34.3f,482},{419,34.3f,509},{478,34.3f,351},{372,34.3f,404}
};
constexpr Point lair[]={
    {331,33,491},{277,33,407},{377,33,320},{449,33,443},
    {406,33,490},{289,33,453},{314,33,350},{450,33,376},
    {303,33,479},{355,33,480},{397,33,359},{424,33,409},
    {337,33,339},{311,33,390}
};
constexpr Point yard[]={
    {723,44,632},{912,44,616},{768,44,676},{810,44,536},
    {708,44,556},{913,44,545},{867,44,680},{754,44,585},
    {760,44,549},{896,44,571},{740,44,650},{799,44,684},
    {850,44,527},{748,44,613},{923,44,653},{710,44,510},
    {780,44,523},{702,44,609},{902,44,673},{714,44,656},
    {869,44,566},{789,44,705},{749,44,570},{935,44,584},
    {738,44,540},{916,44,591},{890,44,529},{825,44,519},
    {885,44,632},{717,44,585}
};
constexpr Point precinct[]={
    {1637,34,2208},{1591,34,2354},{1442,34,2371},{1656,34,2358},
    {1332,34,2310},{1634,34,2324},{1406,34,2261},{1552,34,2375},
    {1503,34,2372},{1640,34,2297},{1330,34,2367},{1440,34,2310},
    {1665,34,2265},{1477,34,2375},{1365,34,2332},{1620,34,2242},
    {1405,34,2369},{1542,34,2359},{1663,34,2320},{1344,34,2267},
    {1416,34,2326},{1605,34,2378},{1378,34,2277},{1445,34,2330},
    {1659,34,2295},{1392,34,2305},{1611,34,2337},{1355,34,2350},
    {1432,34,2257},{1637,34,2378}
};

template<size_t N>
constexpr Arena layout(unsigned slots,const Gate *gates,unsigned count,
                       const Point (&positions)[N],unsigned limit,Point start={}) {
    return {slots,gates,count,start,positions,unsigned(N),limit};
}
template<size_t N,size_t M>
constexpr Arena layout(unsigned slots,const Gate (&gates)[N],
                       const Point (&positions)[M],unsigned limit,Point start={}) {
    return layout(slots,gates,unsigned(N),positions,limit,start);
}
constexpr Arena layouts[]={
    layout(298,outskirts,streets,24),
    layout(401,university,campus,24,{1993,36,1320}),
    layout(426,museum,basement,20),
    layout(454,colonial,square,20,{2205,74,2359}),
    layout(603,civil,camp,24,{878,45,2001}),
    layout(413,evil,ruins,20,{1955,6,1081}),
    layout(0,nullptr,0,temple,14),
    layout(0,nullptr,0,showdown,18),
    layout(207,nullptr,0,lair,14),
    layout(313,lumber,yard,24,{828,45,688}),
    layout(401,station,precinct,24,{1639,34,2262})
};
constexpr bool validLayouts() {
    for (const auto &a:layouts)
        if (a.waveLimit>a.spawnCount || a.spawnCount>maxMarkers || a.waveLimit>maxEnemies) return false;
    return true;
}
static_assert(validLayouts());

// The BIN grid shares a static list between rendering and collision. The top
// nibble distinguishes a solid (5) from a trigger (B), even on the same hull.
using Word=uint16_t;
struct XZ { float x,z; };
struct Hull {
    float right,left,top,bottom,farZ,nearZ;
    unsigned shape, points, flags;
};
struct Cell {
    unsigned index; // low byte = sector, high 24 bits = list offset in words
    Word actor, flags, count, reserved;
};
static_assert(sizeof(Hull)==36 && sizeof(Cell)==12);
template<class T> T *at(unsigned address) {
    return reinterpret_cast<T *>(xbox_GetMemoryOffset()+address);
}

// Keep both sides of the bus turn connected to the street and the
// college. The original route to the forecourt continued past the seal.
constexpr XZ campusRoutes[]={
    {1973,1320},{2088,1320},{2088,1247},{2067,1167},
    {1955,1167},{1896,1164},{1896,1072},{1896,966},
    {2229,1168},{2229,1035},{2064,1035},{2160,952},{1982,952},
    {2056,1085},{2160,1035},{2229,1226},
    // The west end of the street wraps around a parked vehicle. Give
    // both sides an exit and a return path from the far sidewalk.
    {1867,980},{1795,980},{1795,1072},{1795,1164},{1867,1072},
    {2090,1170},{2102,1120},{2180,1120},{2180,1167},
    {1989,1020},{2045,972},{2110,1010},{2200,984}
};
struct NavPoint { float x,y,z; unsigned links; Word count,flags; };
static_assert(sizeof(NavPoint)==20);
// The story's last waypoint near the lumber stacks is outside the workshop.
// Link the front bays, the wide doorway and the back of the building.
constexpr XZ lumberRoutes[]={
    {913,644},{913,537},{809,537},{714,556},{714,645},
    {763,637},{768,683},{861,683},{845,708},{893,590},
    {756,546},{712,507},{713,455},{755,505},
    {752,439},{811,439},{840,439},{849,490},{852,526}
};
template<size_t N>
void setRoutes(unsigned *map,unsigned expected,const XZ (&route)[N]) {
    // Only reuse the matching transient BIN point block. Both native passes
    // run afterwards, computing floor heights, visibility and link storage.
    if (!map[25] || map[9]!=expected || N>map[9]) return;
    auto *points=at<NavPoint>(map[25]);
    for (const auto &p:route) *points++={p.x,0,p.z,0,0,0};
    map[9]=unsigned(N);
}
void ringRoutes(unsigned *map) {
    // Boss rooms have just one node, so units outside melee range can
    // circle it indefinitely. Keep the links clear of the Queen's mound.
    constexpr XZ ring[]={
        {300,408},{319,361},{366,342},{413,361},
        {432,408},{413,455},{366,474},{319,455},
        {278,506},{453,506},{453,307},{278,307}
    };
    // The BIN block holds only one point. Use the unused tail of the
    // Survival mission allocation, which lives as long as the level.
    const unsigned script=*at<unsigned>(TITLE_DATA(0x161ae08));
    if (map[9]!=1 || !script || (script&3) ||
        *at<Word>(TITLE_DATA(0x161ade8))<routeOffsetWords+sizeof(NavPoint)*std::size(ring)/sizeof(Word)) return;
    map[25]=script+routeOffsetWords*sizeof(Word);
    map[9]=unsigned(std::size(ring));
    setRoutes(map,map[9],ring);
}
void seal(const Gate &gate,Hull &hull,XZ *p) {
    const float dx=gate.x2-gate.x,dz=gate.z2-gate.z;
    const float scale=1.25f/std::hypot(dx,dz);
    const float a=dz*scale,b=-dx*scale;
    p[0]={gate.x+a,gate.z+b}; p[1]={gate.x2+a,gate.z2+b};
    p[2]={gate.x2-a,gate.z2-b}; p[3]={gate.x-a,gate.z-b};
    hull={std::max(gate.x,gate.x2)+std::abs(a),std::min(gate.x,gate.x2)-std::abs(a),
          gate.ground+gate.height+40,gate.ground-30,
          std::max(gate.z,gate.z2)+std::abs(b),std::min(gate.z,gate.z2)-std::abs(b),
          0x104,hull.points,0};
}
bool overlaps(const Hull &h,unsigned cell,unsigned width) {
    float x=float(cell%width*32),z=float(cell/width*32);
    return h.right>=x && h.left<=x+32 && h.farZ>=z && h.nearZ<=z+32;
}
}
const Arena &arena(unsigned stage) {
    static constexpr Arena none{};
    return stage<std::size(layouts) ? layouts[stage] : none;
}
float approachLength(unsigned stage,Point from,Point to) {
    auto distance=[](Point a,Point b) { return std::hypot(a.x-b.x,a.z-b.z); };
    if (stage!=1) return distance(from,to);
    // On University a short straight line can cross a whole city block.
    // Estimate the walk via the openings onto the main street. Enemies
    // already on the same side keep their direct approach.
    auto wing=[](Point p) {
        if (p.z<1103) return p.x<1920 ? 1 : 2;
        if (p.z>1248 && p.x<2112) return 3;
        return 0;
    };
    const int a=wing(from), b=wing(to);
    if (a==b) return distance(from,to);
    auto enter=[&](Point &p,int side) {
        float extra=0;
        auto via=[&](float x,float z) {
            const Point turn{x,0,z};
            extra+=distance(p,turn);
            p=turn;
        };
        if (side==1) via(1896,1125);
        if (side==2) via(2058,1103);
        if (side==3) {
            if (p.x<2064) via(2088,1320);
            via(2088,1210);
        }
        return extra;
    };
    const float left=enter(from,a), right=enter(to,b);
    return left+right+distance(from,to);
}
bool prepareArena(unsigned stage,unsigned world) {
    auto &a=arena(stage);
    if (!a.colliderCount) {
        if (world && (stage==6 || stage==7)) ringRoutes(at<unsigned>(world));
        return true;
    }
    if (!world) return false;
    auto *map=at<unsigned>(world);
    const unsigned width=map[22]&65535,height=map[22]>>16,n=map[23];
    if (map[4]!=a.colliderCount || !map[15] || !map[20] || !map[21] ||
        !n || n>32768 || width*height!=n || map[12]<=map[21]) return false;
    // Validate and build in scratch storage so a failed revision or grid
    // check cannot leave half of the changes live.
    auto *original=at<Hull>(map[15]);
    std::vector<Hull> walls(original,original+map[4]);
    std::vector<std::array<XZ,4>> corners(a.count);
    auto *cells=at<Cell>(map[20]);
    auto *list=at<Word>(map[21]);
    const unsigned limit=(map[12]-map[21])/sizeof(Word);
    if (!limit || limit>0xffffff) return false;
    std::vector<Word> replace;
    for (unsigned i=0;i<a.count;++i) {
        auto &gate=a.gates[i];
        if (gate.collider>=map[4]) return false;
        auto &w=walls[gate.collider];
        if ((w.shape&255)!=4 || !w.points) return false;
        seal(gate,w,corners[i].data());
        replace.push_back(Word(0x5000+gate.collider));
    }
    if (stage==3) {
        // Three extra sides close around the Arcade start in the square.
        for (Word id:{436,437,438}) {
            walls[id].flags|=2;
            replace.push_back(Word(0x5000+id));
        }
    }
    if (stage==8) {
        // The Queen's mound has a six-sided trigger, with no solid surface.
        auto &mound=walls[0];
        if (mound.shape!=0x106 || !mound.points) return false;
        mound.flags=0; mound.top=70; mound.bottom=12;
        replace.push_back(0xb000);
        replace.push_back(0x5000);
    }
    if (stage==10) {
        // The story checkpoint shuts the service lane between the two lots.
        walls[400].flags|=2;
        replace.push_back(0x5190);
    }
    // With no campaign mission attached, cutting a story object would invoke
    // a missing event. Keep non-arena doors closed as ordinary scenery.
    for (unsigned j=0;j<map[4];++j) walls[j].flags&=~0x44u;

    // Re-index the moved shapes for native movement, projectiles and AI.
    // Share a terminator between empty cells so the list never needs a larger
    // allocation. Leave dynamic actor links and all other map records intact.
    std::vector<Cell> updated(cells,cells+n);
    std::vector<Word> entries{0};
    entries.reserve(limit);
    for (unsigned j=0;j<n;++j) {
        const auto &cell=cells[j];
        const unsigned off=cell.index>>8;
        if (off>=limit || cell.count>=limit-off || list[off+cell.count]) return false;
        const unsigned first=unsigned(entries.size());
        for (unsigned k=0;k<cell.count;++k) {
            Word value=list[off+k];
            if (std::find(replace.begin(),replace.end(),value)==replace.end()) entries.push_back(value);
        }
        auto insert=[&](unsigned id) {
            if (overlaps(walls[id],j,width)) entries.push_back(Word(0x5000+id));
        };
        for (unsigned k=0;k<a.count;++k) insert(a.gates[k].collider);
        if (stage==8) insert(0);
        const size_t size=entries.size()-first;
        if (size>0xffff) return false;
        updated[j].index=((size ? first : 0)<<8)|(cell.index&255u);
        updated[j].count=Word(size);
        if (size) entries.push_back(0);
        if (entries.size()>limit) return false;
    }
    for (unsigned i=0;i<a.count;++i)
        std::copy_n(corners[i].data(),4,at<XZ>(walls[a.gates[i].collider].points));
    std::copy(walls.begin(),walls.end(),original);
    std::copy(entries.begin(),entries.end(),list);
    std::copy(updated.begin(),updated.end(),cells);
    if (stage==1) setRoutes(map,42,campusRoutes);
    if (stage==8) ringRoutes(map);
    if (stage==9) setRoutes(map,127,lumberRoutes);
    return true;
}
}

// Only alter the transient graphics block read for Survival. The byte size
// and first vertex of each contiguous run identify the retail XMF revision.
// Runs cover the yellow beam meshes and both states of the lumberyard boards.
extern "C" void survival_graphics(void *data,uint32_t bytes) {
    if (!survival_active() || !data || bytes<4 || memcmp(data,"FXMF",4)) return;
    struct Span { unsigned stage,bytes,offset,vertices,first; };
    constexpr Span spans[]={
    {0,0xdaa540,0x6971b0,512,0x44b6f648},
    {1,0xd42f40,0x64898c,576,0x45100ae0},
    {2,0xb8e8c0,0x27028c,64,0x4495d0c3},
    {2,0xb8e8c0,0x320134,320,0x4495d0c3},
    {2,0xb8e8c0,0x35aa84,64,0x44d06677},
    {3,0xbd6dc0,0x60e40c,960,0x44edc36f},
    {4,0xda8f40,0x7e9840,640,0x44ae71b6},
    {4,0xda8f40,0x7f14f0,64,0x455c2066},
    {5,0xbaa1c0,0x598378,448,0x44db00ec},
    {9,0xda72c0,0x2367f0,882,0x44566f52},
    };
    const unsigned stage=survival_selected();
    auto *map=static_cast<uint8_t *>(data);
    for (auto &s:spans) {
        if (s.stage!=stage || s.bytes!=bytes || s.offset>=bytes || s.vertices>(bytes-s.offset)/24) continue;
        unsigned x;
        memcpy(&x,map+s.offset,4);
        if (x!=s.first) continue;
        for (unsigned i=0;i<s.vertices;++i) memset(map+s.offset+24*i,0,12);
    }
}
