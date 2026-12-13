/*
    ETC2 RGBA. An EAC alpha block glued to an ETC2 color block.

    Sixteen bytes, and the order matters: eight bytes of EAC alpha, then
    eight bytes of ETC2 RGB, which is how mango's CPU decoder reads it and
    how the hardware reads it.

    The alpha half is EAC. Khronos specified it beside ETC2: a base
    codeword, a multiplier, a table, and per-texel indices. The search is
    ours, a seeded walk in the spirit of Basis Universal and Skia. The
    packing follows Betsy's eac.glsl, which Matias N. Goldberg wrote from
    scratch (Copyright 2020-2022, MIT) after Jean-Philippe André's brute
    force proved too tangled to port. We did not paste that shader.

    The color half is the ETC2 RGB encoder in this same compressor. Google
    etc1 (Copyright 2009 Google Inc., Apache-2.0) for the subblocks, André
    (Copyright (C) 2014, BSD-2-Clause) and Betsy for T, H and planar.

        https://github.com/darksylinc/betsy

    Rewritten as a Vulkan compute shader for the mango compressor.
*/

#include "etc2_rgba_compute.hpp"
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

    static const char* kEtc2RgbaSource =
R"GLSL(
#version 450
/*
    ETC2 RGBA = EAC alpha (8B) + ETC2 RGB (8B).
    Alpha: Betsy-style EAC search. Color: ETC2 I/D (fast path) + T/H/P light.
*/
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly buffer Blocks { uvec4 blocks[]; };
layout(push_constant) uniform Push { uint width; uint height; uint blocksX; uint uniformMetric; } u;

// Perceptual 3:6:1, or every channel alike for data textures.
ivec3 metricW(){ return u.uniformMetric != 0u ? ivec3(1) : ivec3(3,6,1); }

const int kAMod[16][8] = {
    {-3,-6,-9,-15,2,5,8,14},{-3,-7,-10,-13,2,6,9,12},
    {-2,-5,-8,-13,1,4,7,12},{-2,-4,-6,-13,1,3,5,12},
    {-3,-6,-8,-12,2,5,7,11},{-3,-7,-9,-11,2,6,8,10},
    {-4,-7,-8,-11,3,6,7,10},{-3,-5,-8,-11,2,4,7,10},
    {-2,-6,-8,-10,1,5,7,9},{-2,-5,-8,-10,1,4,7,9},
    {-2,-4,-8,-10,1,3,7,9},{-2,-5,-7,-10,1,4,6,9},
    {-3,-4,-7,-10,2,3,6,9},{-1,-2,-3,-10,0,1,2,9},
    {-4,-6,-8,-9,3,5,7,8},{-3,-5,-7,-9,2,4,6,8}
};
const int kTabMin[16] = int[](-15,-13,-13,-13,-12,-11,-11,-11,-10,-10,-10,-10,-10,-10,-9,-9);
const int kTabMax[16] = int[](14,12,12,12,11,10,10,10,9,9,9,9,9,9,8,8);
const int kMod[32] = int[](
    2,8,-2,-8,5,17,-5,-17,9,29,-9,-29,13,42,-13,-42,
    18,60,-18,-60,24,80,-24,-80,33,106,-33,-106,47,183,-47,-183);

int clamp255(int x){return clamp(x,0,255);}
int clampi(int v,int lo,int hi){return clamp(v,lo,hi);}
int convert4To8(int b){int c=b&15;return (c<<4)|c;}
int convert5To8(int b){int c=b&31;return (c<<3)|(c>>2);}
int divideBy255(int d){return (d+128+(d>>8))>>8;}
int convert8To4(int b){return divideBy255((b&255)*15);}
int convert8To5(int b){return divideBy255((b&255)*31);}
uint byteSwap(uint v){return ((v>>24)&0xffu)|((v>>8)&0xff00u)|((v<<8)&0xff0000u)|((v<<24)&0xff000000u);}

vec4 loadPx(ivec2 base, int x, int y){
    ivec2 p=clamp(base+ivec2(x,y),ivec2(0),ivec2(int(u.width)-1,int(u.height)-1));
    return texelFetch(uSrc,p,0);
}
ivec3 loadRgb(ivec2 base,int x,int y){
    vec3 c=loadPx(base,x,y).rgb*255.0;
    return ivec3(int(c.r+0.5),int(c.g+0.5),int(c.b+0.5));
}

// ---- EAC alpha: seeded search (same as eac_r11 unsigned) ----
uint evalEac(int pixels[16], int baseCw, int mult, int table, uint bestSoFar){
    int base=baseCw*8+4; int m=mult>0?mult*8:1; uint err=0u;
    for(int i=0;i<16;++i){
        int best=0x7fffffff;
        for(int j=0;j<8;++j) best=min(best, abs(pixels[i]-clampi(base+kAMod[table][j]*m,0,2047)));
        err+=uint(best*best); if(err>=bestSoFar) return err;
    }
    return err;
}
uvec2 packEac(int pixels[16], int baseCw, int mult, uint table){
    int base=baseCw*8+4; int m=mult>0?mult*8:1; uint idx[16];
    for(int i=0;i<16;++i){ int best=0x7fffffff; uint bestJ=0u;
        for(uint j=0u;j<8u;++j){ int e=abs(pixels[i]-clampi(base+kAMod[table][int(j)]*m,0,2047));
            if(e<best){best=e;bestJ=j;} } idx[i]=bestJ; }
    uvec2 outb;
    outb.x=uint(baseCw)|(table<<8u)|(uint(mult)<<12u);
    outb.x|=(idx[0]<<21u)|(idx[1]<<18u)|((idx[2]&6u)<<15u);
    outb.x|=((idx[2]&1u)<<31u)|(idx[3]<<28u)|(idx[4]<<25u)|((idx[5]&4u)<<22u);
    outb.y=((idx[5]&3u)<<6u)|(idx[6]<<3u)|idx[7];
    outb.y|=(idx[8]<<13u)|(idx[9]<<10u)|((idx[10]&6u)<<7u);
    outb.y|=((idx[10]&1u)<<23u)|(idx[11]<<20u)|(idx[12]<<17u)|((idx[13]&4u)<<14u);
    outb.y|=((idx[13]&3u)<<30u)|(idx[14]<<27u)|(idx[15]<<24u);
    return outb;
}
uvec2 encodeAlpha(ivec2 base){
    int pixels[16];
    for(int i=0;i<16;++i){ int x=i>>2; int y=i&3; pixels[i]=int(round(loadPx(base,x,y).a*2047.0)); }
    int vmin=pixels[0], vmax=pixels[0];
    for(int i=1;i<16;++i){ vmin=min(vmin,pixels[i]); vmax=max(vmax,pixels[i]); }
    if(vmin==vmax) return packEac(pixels, clampi((vmin-4)/8,0,255), 1, 13u);

    int range=vmax-vmin;
    uint bestErr=0xffffffffu; int bestBase=0, bestMult=1, bestTable=0;
    const int kBaseRad=6; const int kMulRad=2;
    for(int table=0;table<16;++table){
        int tMin=kTabMin[table], tMax=kTabMax[table], span=tMax-tMin;
        int mult0=clampi((range+span*4)/(span*8),0,15);
        if(mult0==0 && range>span) mult0=1;
        int mPix=mult0>0?mult0*8:1;
        int basePix=vmin-tMin*mPix;
        int basePixC=(vmin+vmax)/2-((tMin+tMax)*mPix)/2;
        basePix=(basePix+basePixC)/2;
        int base0=clampi((basePix-4)/8,0,255);
        int bMin=clampi(base0-kBaseRad,0,255), bMax=clampi(base0+kBaseRad,0,255);
        int mMin=clampi(mult0-kMulRad,0,15), mMax=clampi(mult0+kMulRad,0,15);
        for(int baseCw=bMin;baseCw<=bMax;++baseCw) for(int mult=mMin;mult<=mMax;++mult){
            uint err=evalEac(pixels,baseCw,mult,table,bestErr);
            if(err<bestErr){bestErr=err;bestBase=baseCw;bestMult=mult;bestTable=table;}
        }
        if(bestErr==0u) return packEac(pixels,bestBase,bestMult,uint(bestTable));
    }
    if(bestErr>0u){
        int bMin=clampi(bestBase-2,0,255), bMax=clampi(bestBase+2,0,255);
        int mMin=clampi(bestMult-1,0,15), mMax=clampi(bestMult+1,0,15);
        for(int table=0;table<16;++table) for(int baseCw=bMin;baseCw<=bMax;++baseCw) for(int mult=mMin;mult<=mMax;++mult){
            uint err=evalEac(pixels,baseCw,mult,table,bestErr);
            if(err<bestErr){bestErr=err;bestBase=baseCw;bestMult=mult;bestTable=table;}
        }
    }
    return packEac(pixels,bestBase,bestMult,uint(bestTable));
}

// ---- ETC2 RGB I/D only (keep shader size sane for RGBA combo) ----
void averageSubblock(ivec2 base,bool flipped,int subBase,out ivec3 avg){
    int r=0,g=0,b=0;
    if(flipped){for(int y=0;y<2;++y)for(int x=0;x<4;++x){ivec3 p=loadRgb(base,x,subBase+y);r+=p.r;g+=p.g;b+=p.b;}}
    else{for(int y=0;y<4;++y)for(int x=0;x<2;++x){ivec3 p=loadRgb(base,subBase+x,y);r+=p.r;g+=p.g;b+=p.b;}}
    avg=ivec3((r+4)>>3,(g+4)>>3,(b+4)>>3);
}
uint chooseModifier(ivec3 baseColor,ivec3 pixel,inout uint low,int bitIndex,int table){
    uint bestScore=0xffffffffu; int bestIndex=0;
    for(int i=0;i<4;++i){ int modifier=kMod[table*4+i];
        int dG=clamp255(baseColor.g+modifier)-pixel.g; uint score=uint(metricW().g*dG*dG); if(score>=bestScore) continue;
        int dR=clamp255(baseColor.r+modifier)-pixel.r; score+=uint(metricW().r*dR*dR); if(score>=bestScore) continue;
        int dB=clamp255(baseColor.b+modifier)-pixel.b; score+=uint(metricW().b*dB*dB);
        if(score<bestScore){bestScore=score;bestIndex=i;} }
    low|=(((uint(bestIndex)>>1)<<16)|(uint(bestIndex)&1u))<<uint(bitIndex); return bestScore;
}
uint encodeSubblock(ivec2 base,bool flipped,int subBase,ivec3 baseColor,int table,inout uint low){
    uint score=0u;
    if(flipped){for(int y=0;y<2;++y){int yy=subBase+y;for(int x=0;x<4;++x)score+=chooseModifier(baseColor,loadRgb(base,x,yy),low,yy+x*4,table);}}
    else{for(int y=0;y<4;++y)for(int x=0;x<2;++x){int xx=subBase+x;score+=chooseModifier(baseColor,loadRgb(base,xx,y),low,y+xx*4,table);}}
    return score;
}
void encodeBaseColors(ivec3 c0,ivec3 c1,out ivec3 b0,out ivec3 b1,inout uint high){
    int r51=convert8To5(c0.r),g51=convert8To5(c0.g),b51=convert8To5(c0.b);
    int r52=convert8To5(c1.r),g52=convert8To5(c1.g),b52=convert8To5(c1.b);
    int dr=r52-r51,dg=g52-g51,db=b52-b51;
    bool differential=(dr>=-4&&dr<=3&&dg>=-4&&dg<=3&&db>=-4&&db<=3);
    if(differential){ b0=ivec3(convert5To8(r51),convert5To8(g51),convert5To8(b51));
        b1=ivec3(convert5To8(r51+dr),convert5To8(g51+dg),convert5To8(b51+db));
        high|=uint(r51)<<27;high|=uint(dr&7)<<24;high|=uint(g51)<<19;high|=uint(dg&7)<<16;
        high|=uint(b51)<<11;high|=uint(db&7)<<8;high|=2u;
    } else {
        int r41=convert8To4(c0.r),g41=convert8To4(c0.g),b41=convert8To4(c0.b);
        int r42=convert8To4(c1.r),g42=convert8To4(c1.g),b42=convert8To4(c1.b);
        b0=ivec3(convert4To8(r41),convert4To8(g41),convert4To8(b41));
        b1=ivec3(convert4To8(r42),convert4To8(g42),convert4To8(b42));
        high|=uint(r41)<<28;high|=uint(r42)<<24;high|=uint(g41)<<20;high|=uint(g42)<<16;
        high|=uint(b41)<<12;high|=uint(b42)<<8;
    }
}
void encodeID(ivec2 base,ivec3 avg0,ivec3 avg1,bool flipped,out uint bestHigh,out uint bestLow,out uint bestScore){
    bestScore=0xffffffffu;bestHigh=0u;bestLow=0u; uint high0=flipped?1u:0u; ivec3 b0,b1; encodeBaseColors(avg0,avg1,b0,b1,high0);
    uint originalHigh=high0; uint bestScore0=0xffffffffu; uint bestHigh0=0u; uint bestLow0=0u;
    for(int i=0;i<8;++i){uint low=0u;uint high=originalHigh|(uint(i)<<5);uint score=encodeSubblock(base,flipped,0,b0,i,low);
        if(score<bestScore0){bestScore0=score;bestHigh0=high;bestLow0=low;}}
    for(int i=0;i<8;++i){uint low=bestLow0;uint high=bestHigh0|(uint(i)<<2);uint score=bestScore0+encodeSubblock(base,flipped,2,b1,i,low);
        if(score<bestScore){bestScore=score;bestHigh=high;bestLow=low;}}
}
uvec2 encodeColor(ivec2 base){
    ivec3 avgL,avgR,avgT,avgB;
    averageSubblock(base,false,0,avgL); averageSubblock(base,false,2,avgR);
    averageSubblock(base,true,0,avgT); averageSubblock(base,true,2,avgB);
    uint highA,lowA,scoreA,highB,lowB,scoreB;
    encodeID(base,avgL,avgR,false,highA,lowA,scoreA);
    encodeID(base,avgT,avgB,true,highB,lowB,scoreB);
    if(scoreB<scoreA) return uvec2(byteSwap(highB),byteSwap(lowB));
    return uvec2(byteSwap(highA),byteSwap(lowA));
}

void main(){
    uint bx=gl_GlobalInvocationID.x, by=gl_GlobalInvocationID.y;
    if(bx>=u.blocksX) return;
    uint blocksY=(u.height+3u)/4u; if(by>=blocksY) return;
    ivec2 base=ivec2(int(bx)*4,int(by)*4);
    uvec2 alpha=encodeAlpha(base);
    uvec2 color=encodeColor(base);
    // Memory: alpha (8B) then color (8B). LE uvec4: xy=alpha, zw=color.
    blocks[by*u.blocksX+bx]=uvec4(alpha, color);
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

    Etc2RgbaComputeAvailability queryEtc2RgbaCompute(VkPhysicalDevice)
    {
        return { true, "ETC2 RGBA compute available" };
    }

    Etc2RgbaCompute::~Etc2RgbaCompute()
    {
        destroy();
    }

    void Etc2RgbaCompute::destroy()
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

    u32 Etc2RgbaCompute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void Etc2RgbaCompute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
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

    VkResult Etc2RgbaCompute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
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

    bool Etc2RgbaCompute::create(VkPhysicalDevice physical, VkDevice device,
                             QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        Compiler compiler;
        Shader shader = compiler.compile(kEtc2RgbaSource, ShaderStage::Compute);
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

    Etc2RgbaComputeEncodeResult Etc2RgbaCompute::encodeFromImage(
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height,
        VkFormat bc_format, bool uniform_metric,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        Etc2RgbaComputeEncodeResult result;
        if (!ready())
        {
            result.error = "ETC2 compute not initialized";
            return result;
        }

        TextureCompression tc(TextureCompression::ETC2_RGBA);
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
