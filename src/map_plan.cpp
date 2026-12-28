#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#endif
#include "map_plan.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

namespace {
enum : uint16_t { plaza=0xfffc,park=0xfffd,paving=0xfffe,street=0xffff };
struct Scene {
    std::vector<uint8_t> data;
    bool fits(size_t offset,size_t size) const {return offset<=data.size() && size<=data.size()-offset;}
    template<class T>T read(size_t at) const {
        T v{};if (fits(at,sizeof v)) std::memcpy(&v,data.data()+at,sizeof v);return v;
    }
    size_t offset(size_t at) const {return read<uint32_t>(at);}
};
uint16_t material(const Scene &s,size_t table,size_t entry,size_t payload) {
    size_t desc=table+s.offset(entry+4);
    uint32_t fmt=s.read<uint32_t>(desc+12);
    unsigned format=(fmt>>8)&255;
    if (format!=11 && format!=12 && format!=14 && format!=15) return 0;
    size_t bytes=(size_t(1)<<((fmt>>20)&15))*(size_t(1)<<((fmt>>24)&15));
    if (format==12) bytes/=2;
    size_t at=payload+s.offset(desc+4);
    if (!bytes || !s.fits(at,bytes)) return 0;
    uint32_t hash=2166136261u;
    for (size_t i=0;i<128;++i) hash=(hash^s.data[at+i*(bytes-1)/127])*16777619u;
    if (format==11) {
        size_t palette=payload+s.offset(table+s.offset(entry+8)+4);
        if (!s.fits(palette,1024)) return 0;
        for (size_t i=0;i<1024;i+=13) hash=(hash^s.data[palette+i])*16777619u;
    }
    // Surface swatches shared between the campaign and arcade levels. The XMF
    // texture slots are reordered between levels and most carry the tag "xxxx".
    constexpr uint32_t roads[]={0x00eb0077u, 0x010bb05du, 0x017c15e7u, 0x0d52480cu, 0x19e538e1u, 0x20f0b753u, 0x2a3bdc38u, 0x362fb7ddu, 0x3de856d7u, 0x47621445u, 0x4a3ec07fu, 0x73309b7cu, 0x90d7d34au, 0x90db4b2fu, 0xcadff58cu, 0xdd8f17dcu, 0xe8772109u, 0xf782e9fdu};
    constexpr uint32_t walks[]={0x0331fcd2u, 0x1d8c53fdu, 0x333d6ca6u, 0xb4e05c19u, 0xcac80275u, 0xd94e0a97u, 0xe3754e87u, 0xffd289a4u};
    constexpr uint32_t lawns[]={0x0c6238a8u, 0x6a835651u, 0x7de3ae3eu, 0x9336b456u, 0x96ee9bf6u, 0xa1da7f72u, 0xa70a19fbu, 0xc673ce58u};
    constexpr uint32_t court[]={0x7263fda8u, 0xae1e0326u, 0xc22ca957u, 0xfe9cfb60u};
    for (auto v:court) if (hash==v) return plaza;
    for (auto v:roads) if (hash==v) return street;
    for (auto v:walks) if (hash==v) return paving;
    for (auto v:lawns) if (hash==v) return park;
    return 0;
}
uint32_t wash(uint32_t paper,uint32_t ink,unsigned amount) {
    unsigned inv=256-amount;
    return 0xff000000u | ((((paper&0xff00ff)*inv+(ink&0xff00ff)*amount)>>8)&0xff00ff) |
           ((((paper&0xff00)*inv+(ink&0xff00)*amount)>>8)&0xff00);
}
}

void MapPlan::triangle(float ax,float az,float bx,float bz,float cx,float cz,uint16_t kind) {
    // Pixel-centre scan conversion keeps the edges of adjacent strips joined.
    int first=std::max(0,int(std::ceil(std::min({az,bz,cz})-.5f)));
    int last=std::min(height-1,int(std::floor(std::max({az,bz,cz})-.5f)));
    for (int y=first;y<=last;++y) {
        float intersections[3];int n=0;
        auto edge=[&](float x0,float y0,float x1,float y1){
            float row=y+.5f;
            if ((y0<=row && row<y1)||(y1<=row && row<y0))
                intersections[n++]=x0+(row-y0)*(x1-x0)/(y1-y0);
        };
        edge(ax,az,bx,bz);edge(bx,bz,cx,cz);edge(cx,cz,ax,az);
        if (n!=2) continue;
        if (intersections[1]<intersections[0]) std::swap(intersections[0],intersections[1]);
        int start=std::max(0,int(std::ceil(intersections[0]-.5f)));
        int end=std::min(width,int(std::ceil(intersections[1]-.5f)));
        for (int x=start;x<end;++x) {
            auto &dst=tiles[y*width+x];
            if (kind==park ? !dst : (kind<park ? dst<paving : dst<=kind)) dst=kind;
        }
    }
}
void MapPlan::load(const char *level,float &x0,float &z0,float &x1,float &z1) {
    *this=MapPlan{};
    std::string path(level,strnlen(level,80));
    if (path.size()<6 || _strnicmp(path.c_str(),"MAPS",4) || path.find("..")!=std::string::npos) return;
    std::replace(path.begin(),path.end(),'/','\\');
    path.replace(path.size()-3,3,"XMF");
    auto diskPath=path;
    std::replace(diskPath.begin(),diskPath.end(),'\\','/');
    std::ifstream file("game/"+diskPath,std::ios::binary|std::ios::ate);
    auto length=file.tellg();
    if (length<44 || length>96*1024*1024) return;
    Scene s;s.data.resize(static_cast<size_t>(length));file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(s.data.data()),length) || std::memcmp(s.data.data(),"XMF3",4)) return;
    size_t obj=44+s.offset(40)+s.offset(20),mat=obj+s.offset(24),tex=mat+s.offset(28),fx=tex+s.offset(32);
    size_t objects=s.offset(8),textures=s.offset(16);
    if (!objects || objects>=park || textures>4096 || !s.fits(obj,4+76*objects) ||
        !s.fits(tex,4+16*textures) || !s.fits(fx,4)) return;
    std::vector<uint16_t> swatches(textures);
    for (size_t t=0;t<textures;++t) swatches[t]=material(s,tex,tex+4+16*t,fx);
    // Waypoints end at entrances. Include the full extents of nearby facades
    // before allocating the drawing, including the museum's long front wings.
    float westEdge=x0,eastEdge=x1,southEdge=z0,northEdge=z1;
    auto isBuilding=[](float dx,float dy,float dz) {
        return dy>=16 && dy<290 && std::max(dx,dz)>15 && std::max(dx,dz)<950 && std::min(dx,dz)>5;
    };
    for (size_t i=0;i<objects;++i) {
        size_t box=obj+40+76*i;
        float x=s.read<float>(box),z=s.read<float>(box+8),ex=s.read<float>(box+12),ez=s.read<float>(box+20);
        if (!isBuilding(ex-x,s.read<float>(box+16)-s.read<float>(box+4),ez-z)) continue;
        if (x>x1+110 || ex<x0-110 || z>z1+110 || ez<z0-110) continue;
        westEdge=std::min(westEdge,x);eastEdge=std::max(eastEdge,ex);
        southEdge=std::min(southEdge,z);northEdge=std::max(northEdge,ez);
    }
    x0=westEdge;x1=eastEdge;z0=southEdge;z1=northEdge;
    west=x0-220;south=z0-220;
    unit=std::max(1.35f,std::max(x1-x0+440,z1-z0+440)/1400.f);
    width=int(std::ceil((x1+220-west)/unit));height=int(std::ceil((z1+220-south)/unit));
    if (width<2 || height<2 || width>1402 || height>1402) return;
    tiles.resize(size_t(width)*height);
    for (size_t i=0;i<objects;++i) {
        size_t model=obj+4+76*i;
        float dx=s.read<float>(model+48)-s.read<float>(model+36);
        float dy=s.read<float>(model+52)-s.read<float>(model+40);
        float dz=s.read<float>(model+56)-s.read<float>(model+44);
        bool structure=isBuilding(dx,dy,dz);
        size_t groups=s.read<uint16_t>(model+4),first=obj+s.offset(model);
        size_t indexDesc=obj+s.offset(44+s.offset(model+8)+4);
        size_t indices=obj+s.offset(indexDesc+4);
        if (!s.fits(first,groups*76)) continue;
        for (size_t j=0;j<groups;++j) {
            size_t g=first+76*j;
            size_t textureSlot=s.offset(mat+s.offset(g+24)+8);
            uint16_t kind=0;
            if (textureSlot>=4 && (textureSlot-4)%16==0 && (textureSlot-4)/16<textures)
                kind=swatches[(textureSlot-4)/16];
            float lo[3],hi[3];
            std::memcpy(lo,s.data.data()+g+28,12);std::memcpy(hi,s.data.data()+g+40,12);
            if (kind==plaza) kind=dy<=17 && std::max(dx,dz)>22 ? paving : 0;
            if (kind && hi[1]-lo[1]>std::max(16.f,.3f*std::max(hi[0]-lo[0],hi[2]-lo[2]))) kind=0;
            if (!kind && !structure) continue;
            if (!kind) kind=uint16_t(i+1);
            if (hi[0]<west || lo[0]>west+width*unit || hi[2]<south || lo[2]>south+height*unit) continue;
            size_t stream=obj+s.offset(g+64),vb=fx+s.offset(obj+s.offset(stream+4)+4);
            size_t count=s.offset(g+8),ib=indices+2*s.offset(g+16);
            if (count<3 || count>65535 || !s.fits(ib,2*count)) continue;
            float xs[3]{},zs[3]{};int valid=0;
            for (size_t k=0;k<count;++k) {
                size_t v=vb+24u*s.read<uint16_t>(ib+2*k);
                float x=s.read<float>(v),y=s.read<float>(v+4),z=s.read<float>(v+8);
                if (!s.fits(v,12) || !(x>=lo[0]-1 && x<=hi[0]+1 && z>=lo[2]-1 && z<=hi[2]+1 &&
                    y>=lo[1]-1 && y<=hi[1]+1 && std::abs(x)<1000000 && std::abs(z)<1000000)) {valid=0;continue;}
                xs[k%3]=(x-west)/unit;zs[k%3]=(z-south)/unit;
                if (++valid>=3) triangle(xs[0],zs[0],xs[1],zs[1],xs[2],zs[2],kind);
            }
        }
    }
    // Downtown's museum is a street-facing set. Its wings and recessed
    // entrance have full vertical geometry, but no continuous roof to project.
    // Close the plan at the measured corners of the forecourt, portico and rear
    // wall. The colonnade/stair landing stays open to the approach street.
    bool museumLevel=!_stricmp(path.c_str(),"MAPS\\BINXMF\\EDMAP2.XMF") ||
                     !_stricmp(path.c_str(),"MAPS\\ARCBIN\\ARCMAP2.XMF");
    if (museumLevel && objects<0xfff0) {
        auto roof=[&](float left,float bottom,float right,float top,uint16_t kind) {
            auto edge=[&](float v,float origin,int limit) {
                return std::max(0,std::min(limit,int(std::ceil((v-origin)/unit-.5f))));
            };
            const int xStart=edge(left,west,width),xEnd=edge(right,west,width);
            const int zEnd=edge(top,south,height);
            for (int z=edge(bottom,south,height);z<zEnd;++z) {
                auto row=tiles.begin()+z*width;
                std::fill(row+xStart,row+xEnd,kind);
            }
        };
        uint16_t wings=uint16_t(objects+1),portico=wings+1;
        roof(2424,1868,2520,2164,wings);
        roof(2384,1976,2476,2056,portico);
        roof(2516,2164,2520,2352,wings);
        for (int col=0;col<5;++col) {
            float z=1983.f+col*16.f;
            roof(2383,z,2391,z+5,portico+1);
        }
    }
    streets=std::count(tiles.begin(),tiles.end(),uint16_t(street))>200;
    char district=path[path.size()-5];
    if (streets && (district=='1'||district=='2'||district=='6')) traceLanes();
}

void MapPlan::traceLanes() {
    lanes.resize(tiles.size());
    // Bisect parallel curbs on straight streets. Crossing streets and broad
    // plazas stay open, and the dashes stop wherever the road surface ends.
    for (unsigned axis=0;axis<2;++axis) {
        int length=axis ? height : width,rows=axis ? width : height;
        auto at=[&](int col,int row){return axis ? col*width+row : row*width+col;};
        for (int row=1;row<rows-1;++row) {
            if (int(row*unit)%45>22) continue;
            for (int col=0;col<length;) {
                if (tiles[at(col,row)]!=street) {++col;continue;}
                int first=col;
                while (col<length && tiles[at(col,row)]==street) ++col;
                int span=col-first,mid=(first+col)/2;
                if (span*unit<15 || span*unit>68 || row<span || row+span>=rows) continue;
                if (tiles[at(mid,row-span)]!=street || tiles[at(mid,row+span)]!=street) continue;
                lanes[at(mid,row)]=1;
            }
        }
    }
}

void MapPlan::draw(uint32_t *pixels,int stride,int w,int h,int border,float x,float z,float scale,bool notebook) const {
    if (tiles.empty()) return;
    float step=1.f/(scale*unit);
    float xStart=(x-west)/unit-(w-1)*.5f*step,zStart=(z-south)/unit+(h-1)*.5f*step;
    int pen=std::max(1,int(std::lround(step*.90f)));
    int hatch=std::max(6,int(std::lround(step*7)));
    // Displace the ink by at most a few source cells. Adjacent blocks and
    // both sides of a road share the same pen motion, including at corners.
    auto drift=[](float v) { return 1.65f*std::sin(v*.056f)+.68f*std::sin(v*.147f+.7f); };
    std::vector<float> columnDrift;
    if (notebook) {
        columnDrift.resize(w);
        for (int sx=border;sx<w-border;++sx) columnDrift[sx]=drift(xStart+sx*step+54.f);
    }
    for (int sy=border;sy<h-border;++sy) {
        const float row=zStart-sy*step;
        const float westInk=notebook ? drift(row) : 0.f;
        int rowIndex=int(std::floor(row));
        if (rowIndex<pen-3 || rowIndex>=height-pen+3) continue;
        for (int sx=border;sx<w-border;++sx) {
            int ix=int(std::floor(xStart+sx*step+westInk));
            int iy=notebook ? int(std::floor(row+columnDrift[sx])) : rowIndex;
            if (ix<pen || ix>=width-pen || iy<pen || iy>=height-pen) continue;
            size_t at=size_t(iy)*width+ix;
            uint16_t cell=tiles[at];if (!cell) continue;
            bool rim=tiles[at-pen]!=cell || tiles[at-pen*width]!=cell ||
                     tiles[at+pen]!=cell || tiles[at+pen*width]!=cell;
            auto &pixel=pixels[sy*stride+sx];
            if (notebook && rim) {
                int pressure=int(westInk*5.f+columnDrift[sx]*3.f);
                pixel=wash(pixel,cell==park ? 0x42594b : 0x29394f,(cell==paving ? 151 : 191)+pressure);
                continue;
            }
            if (cell==street) {
                bool dash=!lanes.empty() && (lanes[at] || lanes[at+pen] || lanes[at+pen*width]);
                pixel=rim ? wash(pixel,0x35445b,164) : dash ? wash(pixel,0x435266,88) : wash(pixel,0xeee8cf,126);
            }
            else if (cell==paving) pixel=wash(pixel,rim ? 0x485364 : 0xc8c2a9,rim ? 140 : 110);
            else if (cell==park) pixel=wash(pixel,0x3e5949,rim ? 125 : ((ix+3*iy)%19<2 ? 90 : 41));
            else {
                if (notebook) {
                    // Short, uneven strokes let the notebook stock show
                    // through. Each building has its own slant and spacing.
                    const int gap=12+cell%6;
                    const int slant=(cell&1) ? iy+iy/5 : iy-iy/4;
                    const int along=ix+slant+int(westInk)+cell%13;
                    const bool hatched=along%gap<std::max(2,pen) && (iy+2*ix+cell)%59<49;
                    pixel=wash(pixel,0x2e3d50,hatched ? 117 : 33);
                } else {
                    bool shade=(ix+iy+cell%11)%hatch<std::max(1,pen);
                    pixel=wash(pixel,0x25354b,rim ? 186 : shade ? 110 : 51);
                }
            }
        }
    }
}
