/*
    ETC2 punch-through alpha. One bit of coverage, and a rule about it.

    Same family as ETC2 RGB. Ström and Akenine-Möller's overflow trick for
    the T, H and planar modes; Google's etc1 encoder (Copyright 2009
    Google Inc., Apache-2.0) for the differential subblocks; Jean-Philippe
    André's etc2_encoder (Copyright (C) 2014, BSD-2-Clause) and Matias N.
    Goldberg's Betsy etc2.glsl (Copyright 2020-2022, MIT) for how those
    modes get packed.

    A1 has no individual mode. The bit ETC1 used to choose individual vs
    differential is the opaque bit here. Opaque blocks stay differential,
    or T, H, or planar. A clear texel is index 2 with the opaque bit off.
    That is the whole format.

        https://github.com/darksylinc/betsy

    Rewritten as a Vulkan compute shader for the mango compressor.
*/

#include "etc2_a1_compute.hpp"
#include "block_image.hpp"

#include <algorithm>
#include <cstring>
#include <functional>

#include <mango/core/core.hpp>
#include <mango/image/compression.hpp>
#include <mango/vulkan/compiler.hpp>

using namespace mango;
using namespace mango::image;
using namespace mango::vulkan;

namespace mango::vulkan
{
namespace
{

    static const char* kEtc2A1Source =
R"GLSL(
#version 450
/*
    ETC2 RGB+A1 punch-through — I/D/T/H/P with opaque bit.
    I/D: Google etc1 (Apache-2.0 via mango).
    T/H/P packing: etc2_encoder / Jean-Philippe ANDRE (BSD), Betsy lineage (MIT).
    See info/LICENSE-ETC.md.
*/
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly buffer Blocks { uvec2 blocks[]; };
layout(push_constant) uniform Push { uint width; uint height; uint blocksX; uint uniformMetric; } u;

// Perceptual 3:6:1, or every channel alike for data textures.
ivec3 metricW(){ return u.uniformMetric != 0u ? ivec3(1) : ivec3(3,6,1); }

const int kMod[32] = int[](
    2,8,-2,-8, 5,17,-5,-17, 9,29,-9,-29, 13,42,-13,-42,
    18,60,-18,-60, 24,80,-24,-80, 33,106,-33,-106, 47,183,-47,-183);
const int kDist[8] = int[](3,6,11,16,23,32,41,64);
const int kS3[8] = int[](0,1,2,3,-4,-3,-2,-1);
const int kWalk[16] = int[](0,4,8,12, 1,5,9,13, 2,6,10,14, 3,7,11,15);

int clamp255(int x){ return clamp(x,0,255); }
int convert4To8(int b){ int c=b&15; return (c<<4)|c; }
int convert5To8(int b){ int c=b&31; return (c<<3)|(c>>2); }
int divideBy255(int d){ return (d+128+(d>>8))>>8; }
int convert8To4(int b){ return divideBy255((b&255)*15); }
int convert8To5(int b){ return divideBy255((b&255)*31); }
uint byteSwap(uint v){ return ((v>>24)&0xffu)|((v>>8)&0xff00u)|((v<<8)&0xff0000u)|((v<<24)&0xff000000u); }
int extend4(int v){ return (v<<4)|v; }
int extend6(int v){ return (v<<2)|(v>>4); }
int extend7(int v){ return (v<<1)|(v>>6); }

ivec3 loadRgb(ivec2 base, int x, int y){
    ivec2 p=clamp(base+ivec2(x,y),ivec2(0),ivec2(int(u.width)-1,int(u.height)-1));
    vec3 c=texelFetch(uSrc,p,0).rgb*255.0;
    return ivec3(int(c.r+0.5),int(c.g+0.5),int(c.b+0.5));
}
float loadA(ivec2 base, int x, int y){
    ivec2 p=clamp(base+ivec2(x,y),ivec2(0),ivec2(int(u.width)-1,int(u.height)-1));
    return texelFetch(uSrc,p,0).a;
}

uint rgbErr(ivec3 a, ivec3 b){ ivec3 d=a-b; ivec3 w=metricW(); return uint(w.r*d.r*d.r+w.g*d.g*d.g+w.b*d.b*d.b); }

void averageSubblock(ivec2 base, bool flipped, int subBase, out ivec3 avg){
    int r=0,g=0,b=0;
    if(flipped){ for(int y=0;y<2;++y) for(int x=0;x<4;++x){ ivec3 p=loadRgb(base,x,subBase+y); r+=p.r;g+=p.g;b+=p.b; } }
    else { for(int y=0;y<4;++y) for(int x=0;x<2;++x){ ivec3 p=loadRgb(base,subBase+x,y); r+=p.r;g+=p.g;b+=p.b; } }
    avg=ivec3((r+4)>>3,(g+4)>>3,(b+4)>>3);
}

// A1 has no individual mode: bit33 is opaque. Always pack 5-bit differential.
void encodeBaseColorsDiff(ivec3 c0, ivec3 c1, bool opaque, out ivec3 b0, out ivec3 b1, inout uint high){
    int r51=convert8To5(c0.r), g51=convert8To5(c0.g), b51=convert8To5(c0.b);
    int r52=convert8To5(c1.r), g52=convert8To5(c1.g), b52=convert8To5(c1.b);
    int dr=clamp(r52-r51,-4,3), dg=clamp(g52-g51,-4,3), db=clamp(b52-b51,-4,3);
    b0=ivec3(convert5To8(r51),convert5To8(g51),convert5To8(b51));
    b1=ivec3(convert5To8(r51+dr),convert5To8(g51+dg),convert5To8(b51+db));
    high|=uint(r51)<<27; high|=uint(dr&7)<<24; high|=uint(g51)<<19; high|=uint(dg&7)<<16;
    high|=uint(b51)<<11; high|=uint(db&7)<<8;
    if(opaque) high|=2u;
}
uint chooseModifierA1(ivec3 baseColor, ivec3 pixel, bool transparent, bool opaqueBlock,
    inout uint low, int bitIndex, int table){
    if(transparent){
        // Index 2 → punch-through transparent black when opaque bit is clear.
        int idx=2;
        low|=(((uint(idx)>>1)<<16)|(uint(idx)&1u))<<uint(bitIndex);
        return 0u;
    }
    uint bestScore=0xffffffffu; int bestIndex=0;
    for(int i=0;i<4;++i){
        int modifier;
        if(!opaqueBlock && (i==0 || i==2)) modifier=0;
        else modifier=kMod[table*4+i];
        int dG=clamp255(baseColor.g+modifier)-pixel.g; uint score=uint(metricW().g*dG*dG); if(score>=bestScore) continue;
        int dR=clamp255(baseColor.r+modifier)-pixel.r; score+=uint(metricW().r*dR*dR); if(score>=bestScore) continue;
        int dB=clamp255(baseColor.b+modifier)-pixel.b; score+=uint(metricW().b*dB*dB);
        if(score<bestScore){ bestScore=score; bestIndex=i; }
    }
    low|=(((uint(bestIndex)>>1)<<16)|(uint(bestIndex)&1u))<<uint(bitIndex);
    return bestScore;
}
uint encodeSubblockA1(ivec2 base, bool flipped, int subBase, ivec3 baseColor, int table,
    bool opaqueBlock, bool clearPix[16], inout uint low){
    uint score=0u;
    if(flipped){
        for(int y=0;y<2;++y){ int yy=subBase+y; for(int x=0;x<4;++x){
            int i=x+yy*4;
            score+=chooseModifierA1(baseColor,loadRgb(base,x,yy),clearPix[i],opaqueBlock,low,yy+x*4,table);
        }}
    } else {
        for(int y=0;y<4;++y) for(int x=0;x<2;++x){ int xx=subBase+x; int i=xx+y*4;
            score+=chooseModifierA1(baseColor,loadRgb(base,xx,y),clearPix[i],opaqueBlock,low,y+xx*4,table);
        }
    }
    return score;
}
void encodeID(ivec2 base, ivec3 avg0, ivec3 avg1, bool flipped, bool opaqueBlock, bool clearPix[16],
    out uint bestHigh, out uint bestLow, out uint bestScore){
    bestScore=0xffffffffu; bestHigh=0u; bestLow=0u;
    uint high0=flipped?1u:0u; ivec3 b0,b1; encodeBaseColorsDiff(avg0,avg1,opaqueBlock,b0,b1,high0);
    uint originalHigh=high0; uint bestScore0=0xffffffffu; uint bestHigh0=0u; uint bestLow0=0u;
    for(int i=0;i<8;++i){ uint low=0u; uint high=originalHigh|(uint(i)<<5);
        uint score=encodeSubblockA1(base,flipped,0,b0,i,opaqueBlock,clearPix,low);
        if(score<bestScore0){ bestScore0=score; bestHigh0=high; bestLow0=low; } }
    for(int i=0;i<8;++i){ uint low=bestLow0; uint high=bestHigh0|(uint(i)<<2);
        uint score=bestScore0+encodeSubblockA1(base,flipped,2,b1,i,opaqueBlock,clearPix,low);
        if(score<bestScore){ bestScore=score; bestHigh=high; bestLow=low; } }
}
uvec2 bytesToBlock(uint b0,uint b1,uint b2,uint b3,uint b4,uint b5,uint b6,uint b7){
    uint h=(b0<<24u)|(b1<<16u)|(b2<<8u)|b3; uint l=(b4<<24u)|(b5<<16u)|(b6<<8u)|b7;
    return uvec2(byteSwap(h),byteSwap(l));
}
bool packTHeader(int r1,int g1,int b1,int r2,int g2,int b2,int distIdx, out uint o0,out uint o1,out uint o2,out uint o3){
    int R=r1>>2; int dR=r1&3; bool found=false;
    for(int Rx=0;Rx<8&&!found;++Rx) for(int dRx=0;dRx<2&&!found;++dRx){
        int Rtry=R|(Rx<<2); int dRtry=dR|(dRx<<2); int sum=Rtry+kS3[dRtry];
        if(sum<0||sum>31){ R=Rtry; dR=dRtry; found=true; } }
    if(!found) return false;
    o0=uint(((R&31)<<3)|(dR&7)); o1=uint((g1<<4)|b1); o2=uint((r2<<4)|g2);
    o3=uint((b2<<4)|((distIdx>>1)<<2)|2|(distIdx&1)); return true;
}
bool packHHeader(int r1,int g1,int b1,int r2,int g2,int b2,int distIdx, out uint o0,out uint o1,out uint o2,out uint o3){
    int da=(distIdx>>2)&1; int db=(distIdx>>1)&1;
    int R=r1; int dR=g1>>1; if((R+kS3[dR])<0||(R+kS3[dR])>31) R|=16; if((R+kS3[dR])<0||(R+kS3[dR])>31) return false;
    int G=((g1&1)<<1)|((b1>>3)&1); int dG=(b1>>1)&3; bool found=false;
    for(int Gx=0;Gx<8&&!found;++Gx) for(int dGx=0;dGx<2&&!found;++dGx){
        int Gtry=G|(Gx<<2); int dGtry=dG|(dGx<<2); int sum=Gtry+kS3[dGtry];
        if(sum<0||sum>31){ G=Gtry; dG=dGtry; found=true; } }
    if(!found) return false;
    o0=uint(((R&31)<<3)|(dR&7)); o1=uint(((G&31)<<3)|(dG&7));
    o2=uint(((b1&1)<<7)|(r2<<3)|(g2>>1)); o3=uint(((g2&1)<<7)|(b2<<3)|(da<<2)|2|db); return true;
}
void writePixelIdx(inout uint b4, inout uint b5, inout uint b6, inout uint b7, int k, int idx){
    uint bit=1u<<uint(k&7); int hi=5-(k>>3); int lo=7-(k>>3);
    if((idx&2)!=0){ if(hi==4) b4|=bit; else b5|=bit; }
    if((idx&1)!=0){ if(lo==6) b6|=bit; else b7|=bit; }
}
uint evalTH(ivec3 pix[16], ivec3 c1, ivec3 c2, int dist, bool hMode, out int idxs[16]){
    ivec3 paint[4];
    if(!hMode){ paint[0]=c1; paint[1]=ivec3(clamp255(c2.r+dist),clamp255(c2.g+dist),clamp255(c2.b+dist));
        paint[2]=c2; paint[3]=ivec3(clamp255(c2.r-dist),clamp255(c2.g-dist),clamp255(c2.b-dist)); }
    else { paint[0]=ivec3(clamp255(c1.r+dist),clamp255(c1.g+dist),clamp255(c1.b+dist));
        paint[1]=ivec3(clamp255(c1.r-dist),clamp255(c1.g-dist),clamp255(c1.b-dist));
        paint[2]=ivec3(clamp255(c2.r+dist),clamp255(c2.g+dist),clamp255(c2.b+dist));
        paint[3]=ivec3(clamp255(c2.r-dist),clamp255(c2.g-dist),clamp255(c2.b-dist)); }
    uint err=0u;
    for(int k=0;k<16;++k){ uint best=0xffffffffu; int bi=0;
        for(int i=0;i<4;++i){ uint e=rgbErr(pix[kWalk[k]],paint[i]); if(e<best){ best=e; bi=i; } }
        idxs[k]=bi; err+=best; }
    return err;
}
ivec3 reduce444(ivec3 c){ return ivec3(extend4(c.r>>4),extend4(c.g>>4),extend4(c.b>>4)); }

void encodeTH(ivec3 pix[16], out uvec2 blk, out uint bestErr){
    bestErr=0xffffffffu;
    uint bb0=0u,bb1=0u,bb2=0u,bb3=0u,bb4=0u,bb5=0u,bb6=0u,bb7=0u;
    int iMin=0,iMax=0,lMin=9999,lMax=-1;
    for(int i=0;i<16;++i){ ivec3 w=metricW(); int l=pix[i].r*w.r+pix[i].g*w.g+pix[i].b*w.b; if(l<lMin){lMin=l;iMin=i;} if(l>lMax){lMax=l;iMax=i;} }
    int pairs[8]=int[](iMin,iMax,0,15,3,12,5,10);
    for(int pa=0;pa<4;++pa){
        ivec3 c1=reduce444(pix[pairs[pa*2]]); ivec3 c2=reduce444(pix[pairs[pa*2+1]]);
        ivec3 s0=ivec3(0),s1=ivec3(0); int n0=0,n1=0;
        for(int i=0;i<16;++i){ if(rgbErr(pix[i],c1)<=rgbErr(pix[i],c2)){s0+=pix[i];n0++;} else {s1+=pix[i];n1++;} }
        if(n0>0) c1=reduce444(s0/n0); if(n1>0) c2=reduce444(s1/n1);
        for(int di=0;di<8;++di){ int dist=kDist[di];
            for(int mode=0;mode<2;++mode){
                bool hMode=mode==1; ivec3 a=c1,b=c2;
                if(hMode){ int v0=(a.r<<16)|(a.g<<8)|a.b; int v1=(b.r<<16)|(b.g<<8)|b.b; int want=di&1;
                    if((v0>=v1?1:0)!=want){ ivec3 t=a; a=b; b=t; } }
                int idxs[16]; uint err=evalTH(pix,a,b,dist,hMode,idxs); if(err>=bestErr) continue;
                uint o0,o1,o2,o3; bool ok;
                if(!hMode) ok=packTHeader(a.r>>4,a.g>>4,a.b>>4,b.r>>4,b.g>>4,b.b>>4,di,o0,o1,o2,o3);
                else ok=packHHeader(a.r>>4,a.g>>4,a.b>>4,b.r>>4,b.g>>4,b.b>>4,di,o0,o1,o2,o3);
                if(!ok) continue;
                uint p4=0u,p5=0u,p6=0u,p7=0u; for(int k=0;k<16;++k) writePixelIdx(p4,p5,p6,p7,k,idxs[k]);
                bestErr=err; bb0=o0;bb1=o1;bb2=o2;bb3=o3; bb4=p4;bb5=p5;bb6=p6;bb7=p7;
            }
        }
    }
    blk=bytesToBlock(bb0,bb1,bb2,bb3,bb4,bb5,bb6,bb7);
}

bool packPlanarHeader(int RO,int RH,int RV,int GO,int GH,int GV,int BO,int BH,int BV,
    out uint o0,out uint o1,out uint o2,out uint o3,out uint o4,out uint o5,out uint o6,out uint o7){
    int RO6=RO>>2, GO7=GO>>1, BO6=BO>>2;
    int RH6=RH>>2, GH7=GH>>1, BH6=BH>>2;
    int RV6=RV>>2, GV7=GV>>1, BV6=BV>>2;
    int R=(RO6>>2)&15; int dR=((RO6&3)<<1)|((GO7>>6)&1);
    if(!((R+kS3[dR]>=0)&&(R+kS3[dR]<=31))) R|=16;
    int G=(GO7>>2)&15; int dG=((GO7&3)<<1)|((BO6>>5)&1);
    if(!((G+kS3[dG]>=0)&&(G+kS3[dG]<=31))) G|=16;
    int B=(BO6>>3)&3; int dB=(BO6>>1)&3; bool found=false;
    for(int Bx=0;Bx<8&&!found;++Bx) for(int dBx=0;dBx<2&&!found;++dBx){
        int Btry=B|(Bx<<2); int dBtry=dB|(dBx<<2); int sum=Btry+kS3[dBtry];
        if(sum<0||sum>31){ B=Btry; dB=dBtry; found=true; } }
    if((R+kS3[dR]>=0)&&(R+kS3[dR]<=31)) return false;
    if((G+kS3[dG]>=0)&&(G+kS3[dG]<=31)) return false;
    if((B+kS3[dB]>=0)&&(B+kS3[dB]<=31)) return false;
    o0=uint(((R&31)<<3)|(dR&7)); o1=uint(((G&31)<<3)|(dG&7)); o2=uint(((B&31)<<3)|(dB&7));
    o3=uint(((BO6&1)<<7)|(((RH6>>1)&31)<<2)|2|(RH6&1));
    o4=uint(((GH7<<1)|((BH6>>5)&1))&255);
    o5=uint((((BH6&15)<<3)|((RV6>>3)&7))&255);
    o6=uint((((RV6&7)<<5)|((GV7>>2)&31))&255);
    o7=uint((((GV7&3)<<6)|(BV6&63))&255);
    return true;
}
void encodePlanar(ivec3 pix[16], out uvec2 blk, out uint bestErr){
    ivec3 O=pix[0], Hx=pix[3], Vx=pix[12];
    int RO=O.r,GO=O.g,BO=O.b;
    int RH=clamp255(RO+(4*(Hx.r-RO))/3), GH=clamp255(GO+(4*(Hx.g-GO))/3), BH=clamp255(BO+(4*(Hx.b-BO))/3);
    int RV=clamp255(RO+(4*(Vx.r-RO))/3), GV=clamp255(GO+(4*(Vx.g-GO))/3), BV=clamp255(BO+(4*(Vx.b-BO))/3);
    RO=extend6(RO>>2); RH=extend6(RH>>2); RV=extend6(RV>>2);
    GO=extend7(GO>>1); GH=extend7(GH>>1); GV=extend7(GV>>1);
    BO=extend6(BO>>2); BH=extend6(BH>>2); BV=extend6(BV>>2);
    uint err=0u;
    for(int y=0;y<4;++y) for(int x=0;x<4;++x){
        int R=clamp255(((x*(RH-RO))+y*(RV-RO)+4*RO+2)>>2);
        int G=clamp255(((x*(GH-GO))+y*(GV-GO)+4*GO+2)>>2);
        int B=clamp255(((x*(BH-BO))+y*(BV-BO)+4*BO+2)>>2);
        err+=rgbErr(pix[x+y*4],ivec3(R,G,B));
    }
    uint o0,o1,o2,o3,o4,o5,o6,o7;
    if(!packPlanarHeader(RO,RH,RV,GO,GH,GV,BO,BH,BV,o0,o1,o2,o3,o4,o5,o6,o7)){ bestErr=0xffffffffu; blk=uvec2(0u); return; }
    bestErr=err; blk=bytesToBlock(o0,o1,o2,o3,o4,o5,o6,o7);
}

void main(){
    uint bx=gl_GlobalInvocationID.x, by=gl_GlobalInvocationID.y;
    if(bx>=u.blocksX) return;
    uint blocksY=(u.height+3u)/4u; if(by>=blocksY) return;
    ivec2 base=ivec2(int(bx)*4,int(by)*4);
    ivec3 pix[16];
    bool clearPix[16];
    bool anyClear=false;
    for(int y=0;y<4;++y) for(int x=0;x<4;++x){
        int i=x+y*4;
        pix[i]=loadRgb(base,x,y);
        clearPix[i]=loadA(base,x,y)<0.5;
        anyClear=anyClear||clearPix[i];
    }
    bool opaqueBlock=!anyClear;

    ivec3 avgL,avgR,avgT,avgB;
    averageSubblock(base,false,0,avgL); averageSubblock(base,false,2,avgR);
    averageSubblock(base,true,0,avgT); averageSubblock(base,true,2,avgB);
    uint highA,lowA,scoreA,highB,lowB,scoreB;
    encodeID(base,avgL,avgR,false,opaqueBlock,clearPix,highA,lowA,scoreA);
    encodeID(base,avgT,avgB,true,opaqueBlock,clearPix,highB,lowB,scoreB);
    uint bestScore=scoreA; uvec2 best=uvec2(byteSwap(highA),byteSwap(lowA));
    if(scoreB<bestScore){ bestScore=scoreB; best=uvec2(byteSwap(highB),byteSwap(lowB)); }

    // T/H/P only for fully opaque blocks (their headers set opaque bit).
    if(opaqueBlock){
        uvec2 thBlk; uint thErr; encodeTH(pix,thBlk,thErr);
        if(thErr<bestScore){ bestScore=thErr; best=thBlk; }
        uvec2 pBlk; uint pErr; encodePlanar(pix,pBlk,pErr);
        if(pErr<bestScore) best=pBlk;
    }
    blocks[by*u.blocksX+bx]=best;
}
)GLSL"
    ;

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 blocksX;
        u32 uniformMetric;
    };

} // namespace

    Etc2A1ComputeAvailability queryEtc2A1Compute(VkPhysicalDevice)
    {
        return { true, "ETC2 A1 compute available" };
    }

    Etc2A1Compute::~Etc2A1Compute()
    {
        destroy();
    }

    void Etc2A1Compute::destroy()
    {
        if (m_device == VK_NULL_HANDLE)
            return;
        if (m_desc_pool) vkDestroyDescriptorPool(m_device, m_desc_pool, nullptr);
        if (m_sampler) vkDestroySampler(m_device, m_sampler, nullptr);
        if (m_pipeline) vkDestroyPipeline(m_device, m_pipeline, nullptr);
        if (m_pipeline_layout) vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
        if (m_set_layout) vkDestroyDescriptorSetLayout(m_device, m_set_layout, nullptr);
        if (m_shader) vkDestroyShaderModule(m_device, m_shader, nullptr);
        m_desc_pool = VK_NULL_HANDLE;
        m_sampler = VK_NULL_HANDLE;
        m_pipeline = VK_NULL_HANDLE;
        m_pipeline_layout = VK_NULL_HANDLE;
        m_set_layout = VK_NULL_HANDLE;
        m_shader = VK_NULL_HANDLE;
        m_device = VK_NULL_HANDLE;
        m_physical = VK_NULL_HANDLE;
        m_submitter = nullptr;
        m_pool = VK_NULL_HANDLE;
    }

    u32 Etc2A1Compute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void Etc2A1Compute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                   VkMemoryPropertyFlags props,
                                   VkBuffer& buffer, VkDeviceMemory& memory) const
    {
        VkBufferCreateInfo info { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
        vkCreateBuffer(m_device, &info, nullptr, &buffer);
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(m_device, buffer, &req);
        VkMemoryAllocateInfo alloc { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = findMemoryType(req.memoryTypeBits, props) };
        vkAllocateMemory(m_device, &alloc, nullptr, &memory);
        vkBindBufferMemory(m_device, buffer, memory, 0);
    }

    VkResult Etc2A1Compute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
    {
        VkCommandBufferAllocateInfo alloc { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = m_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(m_device, &alloc, &cmd);
        VkCommandBufferBeginInfo begin { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        vkBeginCommandBuffer(cmd, &begin);
        record(cmd);
        vkEndCommandBuffer(cmd);
        const VkResult submitted = m_submitter->submitAndWait(cmd);
        vkFreeCommandBuffers(m_device, m_pool, 1, &cmd);
        return submitted;
    }

    bool Etc2A1Compute::create(VkPhysicalDevice physical, VkDevice device,
                             QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        Compiler compiler;
        Shader shader = compiler.compile(kEtc2A1Source, ShaderStage::Compute);
        if (!shader)
        {
            error = "ETC2 compute shader compile failed:\n" + shader.log;
            destroy();
            return false;
        }
        m_shader = Compiler::createShaderModule(m_device, shader);

        VkDescriptorSetLayoutBinding bindings[2] = {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo setInfo { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bindings };
        if (vkCreateDescriptorSetLayout(m_device, &setInfo, nullptr, &m_set_layout) != VK_SUCCESS)
        {
            error = "ETC2: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "ETC2: pipeline layout failed";
            destroy();
            return false;
        }

        VkComputePipelineCreateInfo pipeInfo {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m_shader, .pName = "main" },
            .layout = m_pipeline_layout,
        };
        if (vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_pipeline) != VK_SUCCESS)
        {
            error = "ETC2: pipeline failed";
            destroy();
            return false;
        }

        VkDescriptorPoolSize poolSizes[2] = {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
        };
        VkDescriptorPoolCreateInfo poolInfo {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = poolSizes,
        };
        if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_desc_pool) != VK_SUCCESS)
        {
            error = "ETC2: descriptor pool failed";
            destroy();
            return false;
        }

        VkSamplerCreateInfo samplerInfo {
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .maxLod = 1.0f,
        };
        if (vkCreateSampler(m_device, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS)
        {
            error = "ETC2: sampler failed";
            destroy();
            return false;
        }
        return true;
    }

    Etc2A1ComputeEncodeResult Etc2A1Compute::encodeFromImage(
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height,
        VkFormat bc_format, bool uniform_metric,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        Etc2A1ComputeEncodeResult result;
        if (!ready())
        {
            result.error = "ETC2 compute not initialized";
            return result;
        }

        TextureCompression tc(TextureCompression::ETC2_RGB_ALPHA1);
        const u64 need = tc.getBlockBytes(int(width), int(height));
        if (out_blocks && out_bytes < need)
        {
            result.error = "ETC2: output buffer too small";
            return result;
        }

        const u32 blocksX = (width + 3u) / 4u;
        const u32 blocksY = (height + 3u) / 4u;
        const VkDeviceSize blockSize = need;

        VkBuffer blockBuf = VK_NULL_HANDLE;
        VkDeviceMemory blockMem = VK_NULL_HANDLE;
        createBuffer(blockSize,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, blockBuf, blockMem);

        VkImage bcImage = VK_NULL_HANDLE;
        ImageAllocation bcAlloc;
        VkDeviceMemory bcMem = VK_NULL_HANDLE;
        VkImageView bcView = VK_NULL_HANDLE;
        if (out_alloc && sampledBlockImageSupported(m_physical, bc_format))
        {
            VkImageCreateInfo imageInfo {
                .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                .imageType = VK_IMAGE_TYPE_2D,
                .format = bc_format,
                .extent = { width, height, 1 },
                .mipLevels = 1, .arrayLayers = 1,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
            bcAlloc = m_allocator->createImage(imageInfo, MemoryUsage::GpuOnly);
            if (!bcAlloc)
            {
                result.error = "block image allocation failed";
                return result;
            }
            bcImage = bcAlloc.image;
            VkImageViewCreateInfo viewInfo {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = bcImage, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = bc_format,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            vkCreateImageView(m_device, &viewInfo, nullptr, &bcView);
        }

        VkDescriptorSet descSet = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo dsAlloc { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = m_desc_pool, .descriptorSetCount = 1, .pSetLayouts = &m_set_layout };
        vkAllocateDescriptorSets(m_device, &dsAlloc, &descSet);

        VkDescriptorImageInfo imageInfo { .sampler = m_sampler, .imageView = src_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo bufferInfo { .buffer = blockBuf, .offset = 0, .range = blockSize };
        VkWriteDescriptorSet writes[2] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &imageInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bufferInfo },
        };
        vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);

        PushConstants push { .width = width, .height = height, .blocksX = blocksX, .uniformMetric = uniform_metric ? 1u : 0u };

        const u64 t0 = Time::us();
        VkResult submitted = submitOneTime([&](VkCommandBuffer cmd)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline_layout, 0, 1, &descSet, 0, nullptr);
            vkCmdPushConstants(cmd, m_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, (blocksX + 7u) / 8u, (blocksY + 7u) / 8u, 1);

            VkBufferMemoryBarrier blockBarrier {
                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = blockBuf, .offset = 0, .size = blockSize,
            };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 1, &blockBarrier, 0, nullptr);

            if (bcImage)
            {
            VkImageMemoryBarrier bcToDst {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = bcImage,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &bcToDst);

            VkBufferImageCopy region { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { width, height, 1 } };
            vkCmdCopyBufferToImage(cmd, blockBuf, bcImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            VkImageMemoryBarrier bcToSample = bcToDst;
            bcToSample.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            bcToSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            bcToSample.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            bcToSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &bcToSample);
            }
        });
        result.encode_ms = double(Time::us() - t0) / 1000.0;

        if (out_blocks && submitted == VK_SUCCESS)
        {
            VkBuffer blockRead = VK_NULL_HANDLE;
            VkDeviceMemory blockReadMem = VK_NULL_HANDLE;
            createBuffer(blockSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                blockRead, blockReadMem);
            submitted = submitOneTime([&](VkCommandBuffer cmd)
            {
                VkBufferCopy bc { .size = blockSize };
                vkCmdCopyBuffer(cmd, blockBuf, blockRead, 1, &bc);
                VkBufferMemoryBarrier hostBarrier {
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                    .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .buffer = blockRead, .offset = 0, .size = blockSize,
                };
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                    0, 0, nullptr, 1, &hostBarrier, 0, nullptr);
            });
            void* mapped = nullptr;
            vkMapMemory(m_device, blockReadMem, 0, blockSize, 0, &mapped);
            if (submitted == VK_SUCCESS)
                std::memcpy(out_blocks, mapped, size_t(blockSize));
            vkUnmapMemory(m_device, blockReadMem);
            vkDestroyBuffer(m_device, blockRead, nullptr);
            vkFreeMemory(m_device, blockReadMem, nullptr);
        }

        vkFreeDescriptorSets(m_device, m_desc_pool, 1, &descSet);
        vkDestroyBuffer(m_device, blockBuf, nullptr);
        vkFreeMemory(m_device, blockMem, nullptr);

        if (submitted != VK_SUCCESS)
        {
            if (bcView)
                vkDestroyImageView(m_device, bcView, nullptr);
            m_allocator->destroyImage(bcAlloc);
            result.error = "submit failed: VkResult " + std::to_string(int(submitted));
            return result;
        }

        if (out_view)
            *out_view = bcView;
        if (out_alloc)
            *out_alloc = bcAlloc;
        result.success = bcImage != VK_NULL_HANDLE || out_blocks != nullptr;
        if (!result.success && result.error.empty())
            result.error = "format cannot be sampled on this device";
        return result;
    }

} // namespace mango::vulkan
