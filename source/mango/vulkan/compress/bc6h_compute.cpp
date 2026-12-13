/*
    BC6H, unsigned, mode 11. The HDR block you can afford.

    BC6H is Direct3D 11's format for half-float color, and it has more modes
    than anyone wants to search at runtime. Krzysztof Narkowicz stood up at
    GDC 2016 ("Real-Time BC6H Compression on GPU") and threw most of them
    out. The fast preset keeps mode 11: two 10-bit endpoints, sixteen 4-bit
    indices, no partitions. A color bounding box in the style of van Waveren
    (2006), rebuilt from the second-smallest and second-largest samples so
    one firefly texel does not eat the gradient, then a least-squares line
    in the style of Ignacio Castaño (2007). The fit is done in log2 space,
    because nobody looks at HDR without a tonemap.

    Adapted from his HLSL, not from the later GLSL port in Betsy:

        https://github.com/knarkowicz/GPURealTimeBC6H
        Copyright (c) 2015 Krzysztof Narkowicz
        SPDX-License-Identifier: MIT OR Unlicense

    Dual-licensed public domain or MIT. Either grant covers this port.
    Mode 11 only, unsigned only. Rewritten as a Vulkan compute shader for
    the mango compressor. His quality preset, modes 2 and 6, is still
    future work.
*/

#include "bc6h_compute.hpp"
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

    static const char* kBc6hSource =
R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly restrict buffer Blocks { uvec4 blocks[]; };
layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint blocksX;
    uint uniformMetric;
} pc;

// Adapted from Knarkowicz GPURealTimeBC6H (dual PD/MIT) — unsigned mode 11.
const float HALF_MAX = 65504.0;

uint f32tof16(float v) {
    return packHalf2x16(vec2(v, 0.0)) & 0xFFFFu;
}
float f16tof32(uint h) {
    return unpackHalf2x16(h & 0xFFFFu).x;
}
vec3 f32tof16(vec3 v) {
    return vec3(float(f32tof16(v.x)), float(f32tof16(v.y)), float(f32tof16(v.z)));
}
vec3 f16tof32(uvec3 v) {
    return vec3(f16tof32(v.x), f16tof32(v.y), f16tof32(v.z));
}
vec3 f16tof32(vec3 v) {
    return vec3(f16tof32(uint(v.x)), f16tof32(uint(v.y)), f16tof32(uint(v.z)));
}


float CalcMSLE(vec3 a, vec3 b)
{
 vec3 delta = log2((b + 1.0f) / (a + 1.0f));
 vec3 deltaSq = delta * delta;


 vec3 luminanceWeights = pc.uniformMetric != 0u ? vec3(1.0 / 3.0) : vec3(0.299f, 0.587f, 0.114f);
 deltaSq *= luminanceWeights;


 return deltaSq.x + deltaSq.y + deltaSq.z;
}





vec3 Quantize7(vec3 x)
{
 return (f32tof16(x) * 128.0f) / (0x7bff + 1.0f);
}

vec3 Quantize9(vec3 x)
{
 return (f32tof16(x) * 512.0f) / (0x7bff + 1.0f);
}

vec3 Quantize10(vec3 x)
{
 return (f32tof16(x) * 1024.0f) / (0x7bff + 1.0f);
}

vec3 Unquantize7(vec3 x)
{
 return (x * 65536.0f + 0x8000) / 128.0f;
}

vec3 Unquantize9(vec3 x)
{
 return (x * 65536.0f + 0x8000) / 512.0f;
}

vec3 Unquantize10(vec3 x)
{
 return (x * 65536.0f + 0x8000) / 1024.0f;
}

vec3 FinishUnquantize(vec3 endpoint0Unq, vec3 endpoint1Unq, float weight)
{
 vec3 comp = (endpoint0Unq * (64.0f - weight) + endpoint1Unq * weight + 32.0f) * (31.0f / 4096.0f);
 return f16tof32(uvec3(uint(comp.x), uint(comp.y), uint(comp.z)));
}

void Swap(inout vec3 a, inout vec3 b)
{
 vec3 tmp = a;
 a = b;
 b = tmp;
}

void Swap(inout float a, inout float b)
{
 float tmp = a;
 a = b;
 b = tmp;
}

uint ComputeIndex3(float texelPos, float endPoint0Pos, float endPoint1Pos)
{
 float r = (texelPos - endPoint0Pos) / (endPoint1Pos - endPoint0Pos);
 return uint(clamp(r * 6.98182f + 0.00909f + 0.5f, 0.0f, 7.0f));
}

uint ComputeIndex4(float texelPos, float endPoint0Pos, float endPoint1Pos)
{
 float r = (texelPos - endPoint0Pos) / (endPoint1Pos - endPoint0Pos);
 return uint(clamp(r * 14.93333f + 0.03333f + 0.5f, 0.0f, 15.0f));
}



// Refine endpoints by insetting bounding box in log2 RGB space
void InsetColorBBoxP1(vec3 texels[16], inout vec3 blockMin, inout vec3 blockMax)
{
 vec3 refinedBlockMin = blockMax;
 vec3 refinedBlockMax = blockMin;

 for (uint i = 0; i < 16; ++i)
 {
 refinedBlockMin = min(refinedBlockMin, texels[i] == blockMin ? refinedBlockMin : texels[i]);
 refinedBlockMax = max(refinedBlockMax, texels[i] == blockMax ? refinedBlockMax : texels[i]);
 }

 vec3 logRefinedBlockMax = log2(refinedBlockMax + 1.0f);
 vec3 logRefinedBlockMin = log2(refinedBlockMin + 1.0f);

 vec3 logBlockMax = log2(blockMax + 1.0f);
 vec3 logBlockMin = log2(blockMin + 1.0f);
 vec3 logBlockMaxExt = (logBlockMax - logBlockMin) * (1.0f / 32.0f);

 logBlockMin += min(logRefinedBlockMin - logBlockMin, logBlockMaxExt);
 logBlockMax -= min(logBlockMax - logRefinedBlockMax, logBlockMaxExt);

 blockMin = exp2(logBlockMin) - 1.0f;
 blockMax = exp2(logBlockMax) - 1.0f;
}

// Refine endpoints by insetting bounding box in log2 RGB space


// Least squares optimization to find best endpoints for the selected block indices
void OptimizeEndpointsP1(vec3 texels[16], inout vec3 blockMin, inout vec3 blockMax, in vec3 blockMinNonInset, in vec3 blockMaxNonInset)
{
 vec3 blockDir = blockMax - blockMin;
 blockDir = blockDir / (blockDir.x + blockDir.y + blockDir.z);

 float endPoint0Pos = float(f32tof16(dot(blockMin, blockDir)));
 float endPoint1Pos = float(f32tof16(dot(blockMax, blockDir)));

 vec3 alphaTexelSum = vec3(0.0);
 vec3 betaTexelSum = vec3(0.0);
 float alphaBetaSum = 0.0f;
 float alphaSqSum = 0.0f;
 float betaSqSum = 0.0f;

 for (int i = 0; i < 16; i++)
 {
 float texelPos = float(f32tof16(dot(texels[i], blockDir)));
 uint texelIndex = ComputeIndex4(texelPos, endPoint0Pos, endPoint1Pos);

 float beta = clamp(float(texelIndex) / 15.0f, 0.0, 1.0);
 float alpha = 1.0f - beta;

 vec3 texelF16 = f32tof16(texels[i].xyz);
 alphaTexelSum += alpha * texelF16;
 betaTexelSum += beta * texelF16;

 alphaBetaSum += alpha * beta;

 alphaSqSum += alpha * alpha;
 betaSqSum += beta * beta;
 }

 float det = alphaSqSum * betaSqSum - alphaBetaSum * alphaBetaSum;

 if (abs(det) > 0.00001f)
 {
 float detRcp = (1.0/(det));
 blockMin = clamp(f16tof32(clamp(detRcp * (alphaTexelSum * betaSqSum - betaTexelSum * alphaBetaSum), 0.0f, HALF_MAX)), blockMinNonInset, blockMaxNonInset);
 blockMax = clamp(f16tof32(clamp(detRcp * (betaTexelSum * alphaSqSum - alphaTexelSum * alphaBetaSum), 0.0f, HALF_MAX)), blockMinNonInset, blockMaxNonInset);
 }
}

// Least squares optimization to find best endpoints for the selected block indices


void EncodeP1(inout uvec4 block, inout float blockMSLE, vec3 texels[16])
{
 // compute endpoints (min/max RGB bbox)
 vec3 blockMin = texels[0];
 vec3 blockMax = texels[0];
 for (uint i = 1; i < 16; ++i)
 {
 blockMin = min(blockMin, texels[i]);
 blockMax = max(blockMax, texels[i]);
 }

 vec3 blockMinNonInset = blockMin;
 vec3 blockMaxNonInset = blockMax;

 InsetColorBBoxP1(texels, blockMin, blockMax);



 OptimizeEndpointsP1(texels, blockMin, blockMax, blockMinNonInset, blockMaxNonInset);


 vec3 blockDir = blockMax - blockMin;
 blockDir = blockDir / (blockDir.x + blockDir.y + blockDir.z);

 vec3 endpoint0 = Quantize10(blockMin);
 vec3 endpoint1 = Quantize10(blockMax);
 float endPoint0Pos = float(f32tof16(dot(blockMin, blockDir)));
 float endPoint1Pos = float(f32tof16(dot(blockMax, blockDir)));

 // check if endpoint swap is required
 float fixupTexelPos = float(f32tof16(dot(texels[0], blockDir)));
 uint fixupIndex = ComputeIndex4(fixupTexelPos, endPoint0Pos, endPoint1Pos);
 if (fixupIndex > 7)
 {
 Swap(endPoint0Pos, endPoint1Pos);
 Swap(endpoint0, endpoint1);
 }

 // compute indices
 uint indices[16]; for (uint _zi = 0u; _zi < 16u; ++_zi) indices[_zi] = 0u;
 for (uint i = 0; i < 16; ++i)
 {
 float texelPos = float(f32tof16(dot(texels[i], blockDir)));
 indices[i] = ComputeIndex4(texelPos, endPoint0Pos, endPoint1Pos);
 }

 // compute compression error (MSLE)
 vec3 endpoint0Unq = Unquantize10(endpoint0);
 vec3 endpoint1Unq = Unquantize10(endpoint1);
 float msle = 0.0f;
 for (uint i = 0; i < 16; ++i)
 {
 float weight = floor((indices[i] * 64.0f) / 15.0f + 0.5f);
 vec3 texelUnc = FinishUnquantize(endpoint0Unq, endpoint1Unq, weight);

 msle += CalcMSLE(texels[i], texelUnc);
 }

 // encode block for mode 11
 blockMSLE = msle;
 block.x = 0x03;

 // endpoints
 block.x |= uint(endpoint0.x) << 5;
 block.x |= uint(endpoint0.y) << 15;
 block.x |= uint(endpoint0.z) << 25;
 block.y |= uint(endpoint0.z) >> 7;
 block.y |= uint(endpoint1.x) << 3;
 block.y |= uint(endpoint1.y) << 13;
 block.y |= uint(endpoint1.z) << 23;
 block.z |= uint(endpoint1.z) >> 9;

 // indices
 block.z |= indices[0] << 1;
 block.z |= indices[1] << 4;
 block.z |= indices[2] << 8;
 block.z |= indices[3] << 12;
 block.z |= indices[4] << 16;
 block.z |= indices[5] << 20;
 block.z |= indices[6] << 24;
 block.z |= indices[7] << 28;
 block.w |= indices[8] << 0;
 block.w |= indices[9] << 4;
 block.w |= indices[10] << 8;
 block.w |= indices[11] << 12;
 block.w |= indices[12] << 16;
 block.w |= indices[13] << 20;
 block.w |= indices[14] << 24;
 block.w |= indices[15] << 28;
}



void main()
{
    uvec2 blockCoord = gl_GlobalInvocationID.xy;
    if (blockCoord.x >= pc.blocksX) return;
    uint blocksY = (pc.height + 3u) / 4u;
    if (blockCoord.y >= blocksY) return;

    vec3 texels[16];
    ivec2 base = ivec2(blockCoord) * 4;
    for (uint i = 0u; i < 16u; ++i)
    {
        ivec2 p = base + ivec2(int(i & 3u), int(i >> 2u));
        p = clamp(p, ivec2(0), ivec2(int(pc.width) - 1, int(pc.height) - 1));
        vec3 s = texelFetch(uSrc, p, 0).rgb;
        texels[i] = max(s, vec3(0.0));
    }

    uvec4 block = uvec4(0u);
    float blockMSLE = 0.0;
    EncodeP1(block, blockMSLE, texels);

    uint blockIndex = blockCoord.y * pc.blocksX + blockCoord.x;
    blocks[blockIndex] = block;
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

    Bc6hComputeAvailability queryBc6hCompute(VkPhysicalDevice)
    {
        return { true, "BC6H UF compute available (mode 11)" };
    }

    Bc6hCompute::~Bc6hCompute()
    {
        destroy();
    }

    void Bc6hCompute::destroy()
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

    u32 Bc6hCompute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void Bc6hCompute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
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

    VkResult Bc6hCompute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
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

    bool Bc6hCompute::create(VkPhysicalDevice physical, VkDevice device,
                             QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        Compiler compiler;
        Shader shader = compiler.compile(kBc6hSource, ShaderStage::Compute);
        if (!shader)
        {
            error = "BC6H compute shader compile failed:\n" + shader.log;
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
            error = "BC6H: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "BC6H: pipeline layout failed";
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
            error = "BC6H: pipeline failed";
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
            error = "BC6H: descriptor pool failed";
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
            error = "BC6H: sampler failed";
            destroy();
            return false;
        }
        return true;
    }

    Bc6hComputeEncodeResult Bc6hCompute::encodeFromImage(
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height,
        VkFormat bc_format, bool uniform_metric,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        Bc6hComputeEncodeResult result;
        if (!ready())
        {
            result.error = "BC6H compute not initialized";
            return result;
        }

        TextureCompression tc(TextureCompression::BC6H_UF16);
        const u64 need = tc.getBlockBytes(int(width), int(height));
        if (out_blocks && out_bytes < need)
        {
            result.error = "BC6H: output buffer too small";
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
