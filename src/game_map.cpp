#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#endif
#include "game_map.h"
#include "crystal_lake.h"
#include "platform/host_time.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include "title_revision.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <array>
#include <fstream>
#include <iterator>

extern "C" ptrdiff_t xbox_GetMemoryOffset(void);
namespace {
template<class T> const T *guest(uint32_t address) {
    return reinterpret_cast<const T *>(uintptr_t(address)+xbox_GetMemoryOffset());
}
bool readable(uint32_t address,size_t size) {
    if (!address || !size || size>0xffffffffu-address) return false;
#ifndef _WIN32
    // The runtime maps the Xbox's contiguous 64 MiB RAM at this guest alias.
    return address>=0x80000000u && address<0x84000000u && size<=0x84000000u-address;
#else
    auto p=reinterpret_cast<uintptr_t>(guest<char>(address));
    MEMORY_BASIC_INFORMATION info{};
    return VirtualQuery(reinterpret_cast<void *>(p),&info,sizeof info) &&
        info.State==MEM_COMMIT && !(info.Protect&(PAGE_GUARD|PAGE_NOACCESS)) &&
        size<=uintptr_t(info.BaseAddress)+info.RegionSize-p;
#endif
}
struct Node {float x,y,z;uint32_t links;uint16_t count,flags;};
static_assert(sizeof(Node)==20);
const Node *navigationNodes(unsigned &count) {
    count=*guest<uint32_t>(TITLE_DATA(0x16d5f0));
    const auto base=*guest<uint32_t>(TITLE_DATA(0x1620bec));
    return count && count<=32000 && readable(base,count*sizeof(Node)) ? guest<Node>(base) : nullptr;
}
std::wstring levelName(const char *path,const wchar_t *&marginNote) {
    std::string stem(path,strnlen(path,80));
    stem=stem.substr(stem.find_last_of("\\/")+1);
    stem.resize(stem.find('.')==std::string::npos ? stem.size() : stem.find('.'));
    static constexpr struct { const wchar_t *name, *note; } campaign[]={
        {L"Outskirts of Dearborn",L"Last shortcut I take."},
        {L"Downtown Dearborn",L"Where'd I park the Delta?"},
        {L"Museum",L"No reading out loud."},
        {L"Colonial Dearborn",L"No cars. Terrific."},
        {L"Civil War Dearborn",L"Should've packed earplugs."},
        {L"Evil Dearborn",L"There goes the neighborhood."}
    };
    if (stem.size()==6 && !_strnicmp(stem.c_str(),"EDMAP",5) && stem[5]>='1' && stem[5]<='6') {
        const auto &chapter=campaign[stem[5]-'1'];
        marginNote=chapter.note;
        return chapter.name;
    }
    if (stem.size()==5 && !_strnicmp(stem.c_str(),"BOSS",4) && stem[4]>='1' && stem[4]<='3') {
        marginNote=L"I'm charging extra for this.";
        return L"Boss "+std::to_wstring(stem[4]-'0');
    }
    if (!_stricmp(stem.c_str(),"CRYSTALLAKE")) {
        marginNote=L"Summer camp, my ass.";
        return L"Camp Crystal Lake";
    }
    if (stem.size()==7 && !_strnicmp(stem.c_str(),"ARCMAP",6) && stem[6]>='1' && stem[6]<='6') {
        marginNote=L"Overtime better pay double.";
        return L"Arcade "+std::to_wstring(stem[6]-'0');
    }
    marginNote=L"How far to the parking lot?";
    return std::wstring(stem.begin(),stem.end());
}
}
void GameMap::reset(){*this=GameMap{};}
void GameMap::update(const char *path,float x,float z,float lookX,float lookZ) {
    player={x,z};
    float length=std::hypot(lookX,lookZ);
    if (length>.01f && std::isfinite(length)) heading={lookX/length,lookZ/length};
    if (!located) {
        located=true; low=high=player; name=levelName(path,marginNote);
        if (name==L"Camp Crystal Lake") {
            std::ifstream in(crystalLakeFile,std::ios::binary);
            CrystalLakeHeader header{};
            if (in.read(reinterpret_cast<char*>(&header),sizeof header) && header.valid()) {
                Road edge{};
                for (unsigned i=0;i<header.planLines && in.read(reinterpret_cast<char*>(&edge),sizeof edge);++i) {
                    walls.push_back(edge);
                    for (Point end : {edge.a,edge.b}) {
                        low.x=std::min(low.x,end.x-5); low.z=std::min(low.z,end.z-5);
                        high.x=std::max(high.x,end.x+5); high.z=std::max(high.z,end.z+5);
                    }
                }
            }
            landmarks={{{673,1550},L"Swimming docks",false},{{757,1632},L"Frozen lake",true}};
        } else loadWalls(path);
    }
    auto include=[&](Point p){
        low.x=std::min(low.x,p.x); low.z=std::min(low.z,p.z);
        high.x=std::max(high.x,p.x); high.z=std::max(high.z,p.z);
    };
    include(player);
    auto now=xbox_HostNowNs();
    if (now>=nextSample) {
        sampleMarkers(path);
        nextSample=now+125000000ull;
    }
    if (!roads.empty() || name==L"Camp Crystal Lake") return;
    if (now<retryAt) return;
    retryAt=now+1000000000ull;
    unsigned count=0;
    const auto *nodes=navigationNodes(count);
    if (!nodes) return;
    auto valid=[](const Node &n){return std::isfinite(n.x) && std::isfinite(n.z)
                                      && std::abs(n.x)<1000000 && std::abs(n.z)<1000000;};
    std::vector<std::vector<unsigned>> adjacent(count);
    for (unsigned i=0;i<count;++i) {
        const auto &n=nodes[i];
        if (!valid(n) || n.count>128 || !readable(n.links,4*n.count)) continue;
        auto links=guest<uint16_t>(n.links);
        for (unsigned j=0;j<n.count;++j) {
            unsigned k=links[2*j+1];
            if (k==i || k>=count || !valid(nodes[k])) continue;
            adjacent[i].push_back(k); adjacent[k].push_back(i);
        }
    }
    for (auto &links:adjacent) {
        std::sort(links.begin(),links.end());
        links.erase(std::unique(links.begin(),links.end()),links.end());
    }
    for (unsigned i=0;i<count;++i) for (unsigned j:adjacent[i]) {
        if (j<=i) continue;
        Point a{nodes[i].x,nodes[i].z},b{nodes[j].x,nodes[j].z};
        include(a);include(b);
        // Dense plazas have many mutually reachable waypoints. Sketch the
        // perimeter of a connected fan instead of every diagonal across it.
        bool left=false,right=false;
        for (unsigned k:adjacent[i]) {
            if (!std::binary_search(adjacent[j].begin(),adjacent[j].end(),k)) continue;
            float side=(b.x-a.x)*(nodes[k].z-a.z)-(b.z-a.z)*(nodes[k].x-a.x);
            left|=side>1.f;right|=side < -1.f;
            if (left && right) break;
        }
        if (!(left && right)) roads.push_back({a,b});
    }
    if (!roads.empty()) plan.load(path,low.x,low.z,high.x,high.z);
    loadLandmarks(path);
    if (!roads.empty()) std::fprintf(stderr,"[MAP] %ls: %u waypoints, %zu route segments\n",name.c_str(),count,roads.size());
}
void GameMap::loadLandmarks(const char *path) {
    // Entrance locators used by the retail interaction scripts. These positions
    // follow the loaded map and still exist when their conversations finish.
    struct Place {uint32_t locator;const wchar_t *text;bool right;};
    constexpr Place outskirts[]={{0x0007125d,L"Kitten Club",false},{0x0215bed2,L"Lumberyard",false},
                                 {0x1edc3b2e,L"TV station",true}};
    constexpr Place downtown[]={{0x021fef55,L"Church",false},{0x12ec55d7,L"Museum",true},
                                {0x015171ef,L"University",true}};
    const Place *places=nullptr;
    if (!_stricmp(path,"MAPS\\BINXMF\\EDMAP1.BIN")) places=outskirts;
    if (!_stricmp(path,"MAPS\\BINXMF\\EDMAP2.BIN")) places=downtown;
    if (!places) return;
    auto world=*guest<uint32_t>(TITLE_DATA(0x16d5e4));
    if (!readable(world,0x48)) return;
    unsigned count=*guest<uint32_t>(world+0x18),base=*guest<uint32_t>(world+0x44);
    if (count>65535 || !readable(base,count*32)) return;
    landmarks.clear();
    for (unsigned i=0;i<count;++i) {
        auto loc=base+32*i;
        if (*guest<uint16_t>(loc+28)!=0xfffe) continue;
        for (unsigned k=0;k<3;++k) if (*guest<uint32_t>(loc+8)==places[k].locator)
            landmarks.push_back({{*guest<float>(loc),*guest<float>(loc+4)},places[k].text,places[k].right});
    }
}
float GameMap::paperScale(int w,int h) const {
    return std::min(w*.95f/std::max(80.f,high.x-low.x),h*.95f/std::max(80.f,high.z-low.z));
}
std::vector<GameMap::Annotation> GameMap::annotations(int w,int h) const {
    std::vector<Annotation> result;
    float scale=paperScale(w,h);
    for (const auto &place:landmarks) {
        float x=(w-1)*.5f+(place.world.x-(low.x+high.x)*.5f)*scale;
        float y=(h-1)*.5f-(place.world.z-(low.z+high.z)*.5f)*scale;
        if (x>=0 && x<w && y>=0 && y<h) result.push_back({x,y,place.label,place.right});
    }
    return result;
}

void GameMap::sampleMarkers(const char *path) {
    marks.clear();
    auto mark=[&](float x,float z,MapSymbol kind) {
        if (std::isfinite(x) && std::isfinite(z) && std::abs(x)<1000000 && std::abs(z)<1000000)
            marks.push_back({{x,z},kind});
    };
    // The pickup manager uses states 1/2 for available items and 3/4 after contact.
    // Its ammo handler subtracts 100. Save tokens increment inventory slot 67.
    for (unsigned i=0;i<100;++i) {
        uint32_t slot=TITLE_DATA(0x1620e24)+i*0x104, state=*guest<uint32_t>(slot);
        if (state!=1 && state!=2) continue;
        unsigned id=*guest<uint16_t>(slot+0xec);
        if (id!=367 && (id<100 || id>=200)) continue;
        mark(*guest<float>(slot+0x34),*guest<float>(slot+0x3c),id==367 ? MapSymbol::token : MapSymbol::ammo);
    }
    // The chainsaw collision handler at 0x24125 accepts material flags 0x44
    // and sets bit 1 when it cuts the barrier. Read the same live colliders,
    // including those restored by a save or switched by a mission script.
    auto world=*guest<uint32_t>(TITLE_DATA(0x16d5e4));
    if (!readable(world,0x40)) return;
    unsigned count=*guest<uint32_t>(world+0x10),base=*guest<uint32_t>(world+0x3c);
    if (count>65535 || !readable(base,count*36)) return;
    const uint8_t *colliders=guest<uint8_t>(base);
    for (unsigned i=0;i<count;++i) {
        const uint8_t *wall=colliders+i*36;
        unsigned flags=wall[0x20];
        if (!(flags&0x44) || (flags&2)) continue;
        const float *bounds=reinterpret_cast<const float *>(wall);
        // Downtown's watch conversation uses a flagged volume at the double
        // doors. There's nothing to saw here. Keep the actual barricade (#259).
        if (i==257 && count==401 && !_stricmp(path,"MAPS\\BINXMF\\EDMAP2.BIN")) continue;
        mark((bounds[0]+bounds[1])*.5f,(bounds[4]+bounds[5])*.5f,MapSymbol::door);
    }
}

namespace {
uint32_t mapInk(MapSymbol kind,float x,float y) {
    constexpr uint32_t ink=0x192736, brass=0xd5a652;
    if (kind==MapSymbol::token) {
        float a=(x-16.f)/9.f,b=(y-12.f)/9.f,r=std::hypot(a+.08f*b,b);
        if (r>1.f) return 0;
        if (r>.78f || (std::abs(a)<.12f && std::abs(b)<.49f) || (std::abs(b)<.12f && std::abs(a)<.49f)) return ink;
        return 0xc3b99f;
    }
    if (kind==MapSymbol::ammo) {
        for (int shell=0;shell<2;++shell) {
            float v=y-(shell ? 3.f : 0.f),u=x-(shell ? 21.f : 11.f)+.21f*(v-11.f);
            float width=std::abs(u);
            if (v<2.f || v>21.f || width>4.45f || (v<3.5f && width>3.5f) || (v<16 && width>3.95f)) continue;
            if (width>3.15f || v<3.6f || v>19.8f || (v>15.2f && v<16.6f)) return ink;
            if (v>16.f) return v>18.5f ? 0x98753c : brass;
            if (v<4.9f) return 0xe8ad87;
            if (u < -1.25f) return 0xdc7b63;
            return u>1.5f ? 0x84392e : 0xaa4d40;
        }
        return 0;
    }
    // Ash's Guns.XMF "chsw" attachment has a blunt motor housing, a circular
    // wrist socket and a long bar. A little sleeve and wrist make the attachment
    // visible at HUD size.
    float v=y+(x-16.f)*.25f;
    auto capsule=[](float x,float y,float ax,float ay,float bx,float by,float r) {
        float dx=bx-ax,dy=by-ay;
        float t=std::max(0.f,std::min(1.f,((x-ax)*dx+(y-ay)*dy)/(dx*dx+dy*dy)));
        return std::hypot(x-ax-t*dx,y-ay-t*dy)<=r;
    };
    if (x>=0 && x<9 && std::abs(v-(9.4f+.37f*x))<2.25f) {
        if (x<2.6f) return 0x42566a;
        return std::abs(v-(9.4f+.37f*x))>1.45f ? 0x584436 : 0xc59378;
    }
    float rim=std::hypot((x-7.5f)/2.6f,(v-12.9f)/4.75f);
    if (rim<=1) return rim>.73f ? 0x524e4a : 0x26272a;
    bool caseBody=x>=7.f && x<18.f && v>7.1f && v<18.5f &&
        (x>8.f || v<16.6f) && (x<16.5f || (v>8.9f && v<17.f));
    if (caseBody) {
        if (x<8.3f || x>16.6f || v<8.3f || v>17.f) return ink;
        if (x>13.f && v<12.f && int(v*1.1f)%3==0) return 0x5f3029;
        return v<10.f ? 0xd57c61 : v>15.f ? 0x853f36 : 0xae5140;
    }
    if (capsule(x,v,17.f,13.2f,29.8f,13.2f,2.1f)) {
        if (capsule(x,v,17.f,13.2f,29.8f,13.2f,.94f)) return 0xc1c6be;
        return ink;
    }
    if (x>17 && x<30 && std::abs(v-13.2f)<2.9f && int(x)%3==1) return ink;
    if (capsule(x,v,9.8f,7.6f,11.1f,5.7f,1.f) ||
        capsule(x,v,11.1f,5.7f,14.8f,5.7f,1.f) || capsule(x,v,14.8f,5.7f,15.8f,7.5f,1.f)) return ink;
    return 0;
}

void miniMapFrame(uint32_t *pixels,int stride,int w,int h,int border) {
    int cut=std::max(3,border);
    for (int y=0;y<h;++y) for(int x=0;x<w;++x) {
        int dx=std::min(x,w-1-x),dy=std::min(y,h-1-y);
        if (dx+dy<cut-1) continue;
        int depth=std::min({dx,dy,(dx+dy-cut+1)*2/3});
        bool upper=(x<border || y<border) && x<w-border;
        uint32_t c;
        if (depth>=border) {
            unsigned grain=unsigned(x*5+y*3+(x/19)+(y/13))%4;
            c=0xff99978cu+grain*0x010101u;
        }
        else if (depth<=0 || depth==border-1) c=0xff191917u;
        else if (depth==1) c=upper ? 0xffa49b78u : 0xff564e40u;
        else if (depth==border-2) c=0xff846748u;
        else {
            unsigned patina=unsigned(x*11+y*29+(x/8)*17)%18;
            c=0xff343731u+patina*0x010101u;
            if (std::max(dx,dy)<border*3) {
                // Beaten brass corner guards, like the metalwork on the retail HUD.
                unsigned brass=unsigned((x*13)^(y*7))%28;
                c=(upper ? 0xff786644u : 0xff685b40u)+brass*0x010101u;
                if (depth==2 || std::max(dx,dy)==border*3-2) c=0xffaf986au;
            }
            if (depth==border/2 && std::max(dx,dy)>border*2) c=0xff754239u;
        }
        pixels[y*stride+x]=c;
    }
    int offset=std::max(3,border*4/5),radius=std::max(1,border/4);
    for (int y:{offset,h-1-offset}) for (int x:{offset,w-1-offset})
        for (int dy=-radius;dy<=radius;++dy) for (int dx=-radius;dx<=radius;++dx) {
            if (dx*dx+dy*dy>radius*radius) continue;
            pixels[(y+dy)*stride+x+dx]=std::abs(dx+dy)<1 ? 0xff413d32u :
                (dx+dy<0 ? 0xffb4a785u : 0xff7e745du);
        }
}
}

void drawMapSymbol(uint32_t *pixels,int stride,int x,int y,int size,MapSymbol kind) {
    if (size<1) return;
    for (int dy=-size;dy<=size;++dy) for (int dx=-size;dx<=size;++dx) {
        auto &dst=pixels[(y+dy)*stride+x+dx];
        unsigned r=0,g=0,b=0;
        for(int sy=0;sy<2;++sy) for(int sx=0;sx<2;++sx) {
            float u=16.f+(dx+(sx-.5f)*.5f)*16.f/size;
            float v=12.f+(dy+(sy-.5f)*.5f)*16.f/size;
            uint32_t color=mapInk(kind,u,v);
            if (!color) color=dst;
            r+=(color>>16)&255;g+=(color>>8)&255;b+=color&255;
        }
        dst=0xff000000u|(r/4<<16)|(g/4<<8)|(b/4);
    }
}

void GameMap::loadWalls(const char *level) {
    std::string path(level,strnlen(level,80));
    if(path.size()<5 || path.find("..")!=std::string::npos || _strnicmp(path.c_str(),"MAPS",4)) return;
    path.replace(path.size()-3,3,"XMF");
    auto diskPath=path;
    std::replace(diskPath.begin(),diskPath.end(),'\\','/');
    std::ifstream file("game/"+diskPath,std::ios::binary);
    std::array<uint32_t,11> h{};
    if (!file.read(reinterpret_cast<char *>(h.data()),sizeof h) || h[0]!=0x33464d58 ||
        h[2]>20000 || h[6]>32*1024*1024 || h[6]<4+76*h[2]) return;
    // The static object's draw groups include world-space min/max bounds.
    // Long, vertical, narrow strips trace the walls of rooms and city blocks.
    file.seekg(sizeof h+size_t(h[10])+h[5]);
    std::vector<char> object(h[6]);
    if (!file.read(object.data(),h[6]) || std::memcmp(object.data(),"OXMF",4)) return;
    for (unsigned i=0;i<h[2];++i) {
        uint32_t first; uint16_t groups;
        std::memcpy(&first,object.data()+4+76*i,4);
        std::memcpy(&groups,object.data()+8+76*i,2);
        if(first>object.size() || groups>(object.size()-first)/76) continue;
        for(unsigned j=0;j<groups;++j) {
            float b[6]; std::memcpy(b,object.data()+first+76*j+28,sizeof b);
            float dx=b[3]-b[0],dy=b[4]-b[1],dz=b[5]-b[2];
            float longest=std::max(dx,dz), thickness=std::min(dx,dz);
            if (!(dy>=7 && dy<=240 && longest>=8 && longest<500 &&
                  thickness>=0 && thickness<std::max(1.4f,longest*.045f))) continue;
            if (dx>dz) {float z=(b[2]+b[5])*.5f; walls.push_back({{b[0],z},{b[3],z}});}
            else {float x=(b[0]+b[3])*.5f; walls.push_back({{x,b[2]},{x,b[5]}});}
        }
    }
}
void GameMap::draw(uint32_t *pixels,int stride,int left,int top,int w,int h,bool local,
                   const std::function<void()> &drawLandmarks) const {
    if (w<12 || h<12 || !located) return;
    pixels+=size_t(top)*stride+left;
    const int border=local ? std::max(5,w/19) : std::max(1,w/220);
    if (local) miniMapFrame(pixels,stride,w,h,border);
    auto dot=[&](int x,int y,int radius,uint32_t color){
        for(int dy=-radius;dy<=radius;++dy) {
            if(y+dy<border || y+dy>=h-border) continue;
            int dx=int(std::sqrt(float(radius*radius-dy*dy)));
            int a=std::max(border,x-dx),b=std::min(w-border-1,x+dx);
            if(a<=b) std::fill_n(pixels+(y+dy)*stride+a,b-a+1,color);
        }
    };
    const float scale=local ? std::min(w,h)/465.f : paperScale(w,h);
    Point center=local ? player : Point{(low.x+high.x)*.5f,(low.z+high.z)*.5f};
    auto project=[&](Point a){return Point{(w-1)*.5f+(a.x-center.x)*scale,(h-1)*.5f-(a.z-center.z)*scale};};
    auto line=[&](Point a,Point b,int radius,uint32_t color){
        // Clip to the visible rectangle before rasterizing a long world segment.
        float dx=b.x-a.x,dy=b.z-a.z,t0=0,t1=1;
        auto clip=[&](float p,float q){
            if (!p) return q>=0;
            float r=q/p;
            if(p<0) t0=std::max(t0,r); else t1=std::min(t1,r);
            return t0<=t1;
        };
        if (!clip(-dx,a.x)||!clip(dx,w-1-a.x)||!clip(-dy,a.z)||!clip(dy,h-1-a.z)) return;
        int steps=std::max(1,int(std::ceil(std::max(std::abs(dx),std::abs(dy))*(t1-t0))));
        for (int i=0;i<=steps;++i){
            float t=t0+(t1-t0)*i/steps;
            dot(int(std::lround(a.x+dx*t)),int(std::lround(a.z+dy*t)),radius,color);
        }
    };
    // Vary the midpoints by a fixed sub-stroke offset. The sketch stays still
    // when Ash pauses and shared endpoints stay joined as the mini-map pans.
    auto stroke=[&](const Road &s,int radius,uint32_t color){
        auto a=project(s.a),b=project(s.b);
        if (local || std::hypot(a.x-b.x,a.z-b.z)<12.f) {line(a,b,radius,color);return;}
        float shift=std::min(w,h)*.0016f;
        Point mid{(a.x+b.x)*.5f+shift*std::sin((s.a.x+s.b.x)*.13f),
                  (a.z+b.z)*.5f+shift*std::sin((s.a.z+s.b.z)*.17f)};
        line(a,mid,radius,color);line(mid,b,radius,color);
    };
    int route=std::max(1,std::min(w,h)/(local?96:210));
    plan.draw(pixels,stride,w,h,border,center.x,center.z,scale,!local);
    if (!plan.hasStreets()) {
        for (const auto &wall:walls) stroke(wall,0,0xff626167u);
        for (const auto &road:roads) stroke(road,std::max(0,route-1),0xff394661u);
    }
    if (drawLandmarks) drawLandmarks();
    int symbolSize=std::max(local ? 5 : 7,std::min(w,h)/(local ? 15 : 27));
    for (const auto &mark:marks) {
        auto at=project(mark.where);
        if (at.x<symbolSize+border || at.z<symbolSize+border || at.x>=w-symbolSize-border || at.z>=h-symbolSize-border) continue;
        drawMapSymbol(pixels,stride,int(at.x),int(at.z),symbolSize,mark.kind);
    }
    auto p=project(player);
    int r=std::max(4,std::min(w,h)/(local?17:33));
    {
        float vx=heading.x,vy=-heading.z;
        Point tip{p.x+vx*r*1.15f,p.z+vy*r*1.15f};
        Point a{p.x-vx*r*.65f-vy*r*.64f,p.z-vy*r*.65f+vx*r*.64f};
        Point b{p.x-vx*r*.65f+vy*r*.64f,p.z-vy*r*.65f-vx*r*.64f};
        for(int j=0;j<=2*r;++j) {
            float t=float(j)/(2*r);
            line(tip,{a.x+(b.x-a.x)*t,a.z+(b.z-a.z)*t},0,0xff7c2528u);
        }
        line(a,b,1,0xff4e282au);line(a,tip,1,0xff4e282au);line(b,tip,1,0xff4e282au);
    }
    // North tick on the fixed orientation HUD.
    if(local){
        float cx=w-.10f*w,cy=h*.12f, s=std::max(3.f,w*.034f);
        line({cx-s,cy+s},{cx-s,cy-s},1,0xff263348u);
        line({cx-s,cy-s},{cx+s,cy+s},1,0xff263348u);
        line({cx+s,cy+s},{cx+s,cy-s},1,0xff263348u);
    }
}
