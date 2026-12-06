/*
    BC4, BC5 and BC3. One idea, three widths.

    BC3 is DXT5: an S3 color block sitting next to an 8-byte alpha block.
    BC4 and BC5 arrived with Direct3D 10. BC5 is what ATI had already been
    selling as 3Dc for normal maps, two channels that do not know about
    each other. Each channel is the BC4 trick. Two endpoints, six 3-bit
    indices, and a flip in the endpoint order that means either six
    interpolated steps or four steps plus the explicit values 0 and 1.
    That second mode is how a channel with a real 0 and a real 1 survives.

    These shaders are original, same family as the BC1 kernel. Not stb_dxt,
    not Betsy. BC4 is a min/max fit with a small bias refine. BC5 runs it
    on R and then on G. BC3 is the BC1 color fit plus a BC4 alpha.

    Rewritten as Vulkan compute for the mango compressor.
*/

#include "bc4_compute.hpp"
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

    // Shared BC4 helpers embedded in each shader (original; not stb/Betsy).
    static const char* kBc4Helpers = R"(
uvec2 packBc4(uint a0, uint a1, uvec2 idx48)
{
    // idx48.x = bits 0..31, idx48.y = bits 32..47 of the 3-bit index stream
    uint word0 = a0 | (a1 << 8u) | ((idx48.x & 0xFFFFu) << 16u);
    uint word1 = (idx48.x >> 16u) | (idx48.y << 16u);
    return uvec2(word0, word1);
}

void setIndex3(inout uvec2 bits, uint pixel, uint idx)
{
    uint v = idx & 7u;
    uint pos = pixel * 3u;
    if (pos < 32u)
    {
        bits.x |= v << pos;
        if (pos > 29u)
            bits.y |= v >> (32u - pos);
    }
    else
    {
        bits.y |= v << (pos - 32u);
    }
}

void buildPalette(uint a0, uint a1, out float pal[8])
{
    pal[0] = float(a0) / 255.0;
    pal[1] = float(a1) / 255.0;
    if (a0 > a1)
    {
        for (uint i = 1u; i <= 6u; ++i)
            pal[i + 1u] = ((7.0 - float(i)) * float(a0) + float(i) * float(a1)) / (7.0 * 255.0);
    }
    else
    {
        for (uint i = 1u; i <= 4u; ++i)
            pal[i + 1u] = ((5.0 - float(i)) * float(a0) + float(i) * float(a1)) / (5.0 * 255.0);
        pal[6] = 0.0;
        pal[7] = 1.0;
    }
}

float channelError(float v[16], uint a0, uint a1, uvec2 idx48)
{
    float pal[8];
    buildPalette(a0, a1, pal);
    float err = 0.0;
    for (uint i = 0u; i < 16u; ++i)
    {
        uint bit = i * 3u;
        uint idx;
        if (bit < 32u)
        {
            idx = (idx48.x >> bit) & 7u;
            if (bit > 29u)
                idx |= (idx48.y << (32u - bit)) & 7u;
        }
        else
            idx = (idx48.y >> (bit - 32u)) & 7u;
        float d = v[i] - pal[idx];
        err += d * d;
    }
    return err;
}

uvec2 assignAlphaIndices(float v[16], uint a0, uint a1)
{
    float pal[8];
    buildPalette(a0, a1, pal);
    uvec2 bits = uvec2(0u);
    for (uint i = 0u; i < 16u; ++i)
    {
        uint best = 0u;
        float bestD = 1e30;
        for (uint k = 0u; k < 8u; ++k)
        {
            float e = v[i] - pal[k];
            e = e * e;
            if (e < bestD)
            {
                bestD = e;
                best = k;
            }
        }
        setIndex3(bits, i, best);
    }
    return bits;
}

void encodeChannel(float v[16], uint refinements, out uint outA0, out uint outA1, out uvec2 outIdx)
{
    float vmin = v[0];
    float vmax = v[0];
    for (uint i = 1u; i < 16u; ++i)
    {
        vmin = min(vmin, v[i]);
        vmax = max(vmax, v[i]);
    }

    uint min8 = uint(clamp(vmin, 0.0, 1.0) * 255.0 + 0.5);
    uint max8 = uint(clamp(vmax, 0.0, 1.0) * 255.0 + 0.5);
    if (min8 > max8) { uint t = min8; min8 = max8; max8 = t; }

    // Candidate A: 8-alpha (a0 > a1)
    uint c0a = max8;
    uint c1a = min8;
    if (c0a == c1a)
    {
        if (c0a < 255u) c0a++; else if (c1a > 0u) c1a--;
    }
    if (c0a < c1a) { uint t = c0a; c0a = c1a; c1a = t; }
    uvec2 idxA = assignAlphaIndices(v, c0a, c1a);
    float errA = channelError(v, c0a, c1a, idxA);

    // Candidate B: 6-alpha (a0 <= a1) — better when 0/1 present
    uint c0b = min8;
    uint c1b = max8;
    if (c0b > c1b) { uint t = c0b; c0b = c1b; c1b = t; }
    uvec2 idxB = assignAlphaIndices(v, c0b, c1b);
    float errB = channelError(v, c0b, c1b, idxB);

    uint best0, best1;
    uvec2 bestIdx;
    float bestErr;
    if (errA <= errB)
    {
        best0 = c0a; best1 = c1a; bestIdx = idxA; bestErr = errA;
    }
    else
    {
        best0 = c0b; best1 = c1b; bestIdx = idxB; bestErr = errB;
    }

    // Bias refine: nudge endpoints ±1 and keep best (effort passes)
    for (uint r = 0u; r < refinements; ++r)
    {
        bool improved = false;
        for (int d0 = -1; d0 <= 1; ++d0)
        for (int d1 = -1; d1 <= 1; ++d1)
        {
            int na0 = int(best0) + d0;
            int na1 = int(best1) + d1;
            if (na0 < 0 || na0 > 255 || na1 < 0 || na1 > 255)
                continue;
            if (d0 == 0 && d1 == 0)
                continue;
            uint u0 = uint(na0);
            uint u1 = uint(na1);
            uvec2 nidx = assignAlphaIndices(v, u0, u1);
            float nerr = channelError(v, u0, u1, nidx);
            if (nerr + 1e-12 < bestErr)
            {
                bestErr = nerr;
                best0 = u0;
                best1 = u1;
                bestIdx = nidx;
                improved = true;
            }
        }
        if (!improved)
            break;
    }

    outA0 = best0;
    outA1 = best1;
    outIdx = bestIdx;
}
)";

    static std::string makeBc4Source()
    {
        return std::string(R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly restrict buffer Blocks { uvec2 blocks[]; };
layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint blocksX;
    uint channel;
    uint refinements;
} pc;
)") + kBc4Helpers + R"(
void main()
{
    uvec2 bc = gl_GlobalInvocationID.xy;
    if (bc.x >= pc.blocksX) return;
    uint blocksY = (pc.height + 3u) / 4u;
    if (bc.y >= blocksY) return;

    float v[16];
    ivec2 base = ivec2(bc) * 4;
    for (uint i = 0u; i < 16u; ++i)
    {
        ivec2 p = base + ivec2(int(i & 3u), int(i >> 2u));
        p = clamp(p, ivec2(0), ivec2(int(pc.width) - 1, int(pc.height) - 1));
        vec4 s = texelFetch(uSrc, p, 0);
        v[i] = (pc.channel == 0u) ? s.r : (pc.channel == 1u) ? s.g : (pc.channel == 2u) ? s.b : s.a;
    }

    uint a0, a1;
    uvec2 idx;
    encodeChannel(v, pc.refinements, a0, a1, idx);
    uint blockIndex = bc.y * pc.blocksX + bc.x;
    blocks[blockIndex] = packBc4(a0, a1, idx);
}
)";
    }

    static std::string makeBc5Source()
    {
        return std::string(R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly restrict buffer Blocks { uvec4 blocks[]; };
layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint blocksX;
    uint channel; // unused
    uint refinements;
} pc;
)") + kBc4Helpers + R"(
void main()
{
    uvec2 bc = gl_GlobalInvocationID.xy;
    if (bc.x >= pc.blocksX) return;
    uint blocksY = (pc.height + 3u) / 4u;
    if (bc.y >= blocksY) return;

    float vr[16];
    float vg[16];
    ivec2 base = ivec2(bc) * 4;
    for (uint i = 0u; i < 16u; ++i)
    {
        ivec2 p = base + ivec2(int(i & 3u), int(i >> 2u));
        p = clamp(p, ivec2(0), ivec2(int(pc.width) - 1, int(pc.height) - 1));
        vec4 s = texelFetch(uSrc, p, 0);
        vr[i] = s.r;
        vg[i] = s.g;
    }

    uint a0, a1, b0, b1;
    uvec2 idxR, idxG;
    encodeChannel(vr, pc.refinements, a0, a1, idxR);
    encodeChannel(vg, pc.refinements, b0, b1, idxG);
    uvec2 br = packBc4(a0, a1, idxR);
    uvec2 bg = packBc4(b0, b1, idxG);
    uint blockIndex = bc.y * pc.blocksX + bc.x;
    blocks[blockIndex] = uvec4(br, bg);
}
)";
    }

    // BC3: BC1-style RGB (from bc1_compute ideas) + BC4 alpha
    static std::string makeBc3Source()
    {
        return std::string(R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly restrict buffer Blocks { uvec4 blocks[]; };
layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint blocksX;
    uint channel;
    uint refinements;
} pc;
)") + kBc4Helpers + R"(
vec3 expand565(uint c)
{
    float r = float((c >> 11) & 31u);
    float g = float((c >> 5) & 63u);
    float b = float(c & 31u);
    return vec3((r * 527.0 + 23.0) / 64.0, (g * 259.0 + 33.0) / 64.0, (b * 527.0 + 23.0) / 64.0) / 255.0;
}
uint pack565(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    return (uint(c.r * 31.0 + 0.5) << 11) | (uint(c.g * 63.0 + 0.5) << 5) | uint(c.b * 31.0 + 0.5);
}
void palette4(uint c0, uint c1, out vec3 pal[4])
{
    pal[0] = expand565(c0); pal[1] = expand565(c1);
    pal[2] = (2.0 * pal[0] + pal[1]) / 3.0;
    pal[3] = (pal[0] + 2.0 * pal[1]) / 3.0;
}
uint assignColor(vec3 pix[16], uint c0, uint c1)
{
    vec3 pal[4]; palette4(c0, c1, pal);
    uint mask = 0u;
    for (uint i = 0u; i < 16u; ++i)
    {
        uint best = 0u; float bestD = 1e30;
        for (uint k = 0u; k < 4u; ++k)
        {
            vec3 d = pix[i] - pal[k];
            float e = dot(d, d);
            if (e < bestD) { bestD = e; best = k; }
        }
        mask |= best << (i * 2u);
    }
    return mask;
}
float colorErr(vec3 pix[16], uint c0, uint c1, uint mask)
{
    vec3 pal[4]; palette4(c0, c1, pal);
    float err = 0.0;
    for (uint i = 0u; i < 16u; ++i)
    {
        uint idx = (mask >> (i * 2u)) & 3u;
        vec3 d = pix[i] - pal[idx];
        err += dot(d, d);
    }
    return err;
}
void refineColor(vec3 pix[16], uint mask, out uint oc0, out uint oc1)
{
    vec3 sum0 = vec3(0.0), sum1 = vec3(0.0);
    float w00 = 0.0, w01 = 0.0, w11 = 0.0;
    for (uint i = 0u; i < 16u; ++i)
    {
        uint idx = (mask >> (i * 2u)) & 3u;
        float a = 0.0, b = 0.0;
        if (idx == 0u) { a = 1.0; }
        else if (idx == 1u) { b = 1.0; }
        else if (idx == 2u) { a = 2.0/3.0; b = 1.0/3.0; }
        else { a = 1.0/3.0; b = 2.0/3.0; }
        sum0 += a * pix[i]; sum1 += b * pix[i];
        w00 += a*a; w01 += a*b; w11 += b*b;
    }
    float det = w00 * w11 - w01 * w01;
    vec3 e0, e1;
    if (abs(det) < 1e-8) { e0 = (sum0+sum1) / max(w00+2.0*w01+w11, 1e-8); e1 = e0; }
    else { e0 = (w11*sum0 - w01*sum1)/det; e1 = (w00*sum1 - w01*sum0)/det; }
    oc0 = pack565(e0); oc1 = pack565(e1);
}

void main()
{
    uvec2 bc = gl_GlobalInvocationID.xy;
    if (bc.x >= pc.blocksX) return;
    uint blocksY = (pc.height + 3u) / 4u;
    if (bc.y >= blocksY) return;

    vec3 pix[16];
    float alpha[16];
    ivec2 base = ivec2(bc) * 4;
    for (uint i = 0u; i < 16u; ++i)
    {
        ivec2 p = base + ivec2(int(i & 3u), int(i >> 2u));
        p = clamp(p, ivec2(0), ivec2(int(pc.width) - 1, int(pc.height) - 1));
        vec4 s = texelFetch(uSrc, p, 0);
        pix[i] = s.rgb;
        alpha[i] = s.a;
    }

    // --- BC1-style color ---
    vec3 mean = vec3(0.0);
    for (uint i = 0u; i < 16u; ++i) mean += pix[i];
    mean /= 16.0;
    mat3 cov = mat3(0.0);
    for (uint i = 0u; i < 16u; ++i)
    {
        vec3 d = pix[i] - mean;
        cov[0] += d * d.x; cov[1] += d * d.y; cov[2] += d * d.z;
    }
    vec3 axis = vec3(cov[0][0], cov[1][1], cov[2][2]);
    if (dot(axis, axis) < 1e-12) axis = vec3(1,0,0); else axis = normalize(axis);
    for (uint it = 0u; it < 4u; ++it)
    {
        vec3 v = cov * axis;
        float len2 = dot(v, v);
        if (len2 < 1e-20) break;
        axis = v * inversesqrt(len2);
    }
    float minDot = 1e30, maxDot = -1e30;
    vec3 minC = mean, maxC = mean;
    for (uint i = 0u; i < 16u; ++i)
    {
        float t = dot(pix[i] - mean, axis);
        if (t < minDot) { minDot = t; minC = pix[i]; }
        if (t > maxDot) { maxDot = t; maxC = pix[i]; }
    }
    uint c0 = pack565(maxC);
    uint c1 = pack565(minC);
    if (c0 < c1) { uint t = c0; c0 = c1; c1 = t; }
    else if (c0 == c1) { if (c0 < 0xFFFFu) c0++; else if (c1 > 0u) c1--; }
    uint mask = assignColor(pix, c0, c1);
    float bestErr = colorErr(pix, c0, c1, mask);
    for (uint r = 0u; r < pc.refinements; ++r)
    {
        uint nc0, nc1;
        refineColor(pix, mask, nc0, nc1);
        if (nc0 < nc1) { uint t = nc0; nc0 = nc1; nc1 = t; }
        else if (nc0 == nc1) { if (nc0 < 0xFFFFu) nc0++; else if (nc1 > 0u) nc1--; }
        uint nmask = assignColor(pix, nc0, nc1);
        float nerr = colorErr(pix, nc0, nc1, nmask);
        if (nerr + 1e-8 < bestErr) { bestErr = nerr; c0 = nc0; c1 = nc1; mask = nmask; }
        else break;
    }
    uvec2 colorBlock = uvec2(c0 | (c1 << 16), mask);

    // --- BC4 alpha ---
    uint a0, a1;
    uvec2 aidx;
    encodeChannel(alpha, pc.refinements, a0, a1, aidx);
    uvec2 alphaBlock = packBc4(a0, a1, aidx);

    // BC3 layout: alpha (8) then color (8)
    uint blockIndex = bc.y * pc.blocksX + bc.x;
    blocks[blockIndex] = uvec4(alphaBlock, colorBlock);
}
)";
    }

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 blocksX;
        u32 channel;
        u32 refinements;
        u32 _pad0;
        u32 _pad1;
        u32 _pad2;
    };

} // namespace

    Bc4ComputeAvailability queryBc4Compute(VkPhysicalDevice)
    {
        return { true, "BC4/BC5/BC3 compute available" };
    }

    Bc4Compute::~Bc4Compute()
    {
        destroy();
    }

    void Bc4Compute::destroy()
    {
        if (m_device == VK_NULL_HANDLE)
            return;
        if (m_desc_pool) vkDestroyDescriptorPool(m_device, m_desc_pool, nullptr);
        if (m_sampler) vkDestroySampler(m_device, m_sampler, nullptr);
        if (m_pipeline_bc4) vkDestroyPipeline(m_device, m_pipeline_bc4, nullptr);
        if (m_pipeline_bc5) vkDestroyPipeline(m_device, m_pipeline_bc5, nullptr);
        if (m_pipeline_bc3) vkDestroyPipeline(m_device, m_pipeline_bc3, nullptr);
        if (m_pipeline_layout) vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
        if (m_set_layout) vkDestroyDescriptorSetLayout(m_device, m_set_layout, nullptr);
        if (m_shader_bc4) vkDestroyShaderModule(m_device, m_shader_bc4, nullptr);
        if (m_shader_bc5) vkDestroyShaderModule(m_device, m_shader_bc5, nullptr);
        if (m_shader_bc3) vkDestroyShaderModule(m_device, m_shader_bc3, nullptr);
        m_desc_pool = VK_NULL_HANDLE;
        m_sampler = VK_NULL_HANDLE;
        m_pipeline_bc4 = m_pipeline_bc5 = m_pipeline_bc3 = VK_NULL_HANDLE;
        m_pipeline_layout = VK_NULL_HANDLE;
        m_set_layout = VK_NULL_HANDLE;
        m_shader_bc4 = m_shader_bc5 = m_shader_bc3 = VK_NULL_HANDLE;
        m_device = VK_NULL_HANDLE;
        m_physical = VK_NULL_HANDLE;
        m_submitter = nullptr;
        m_pool = VK_NULL_HANDLE;
    }

    u32 Bc4Compute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void Bc4Compute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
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

    VkResult Bc4Compute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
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

    bool Bc4Compute::create(VkPhysicalDevice physical, VkDevice device,
                            QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        VkDescriptorSetLayoutBinding bindings[2] = {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo setInfo { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bindings };
        if (vkCreateDescriptorSetLayout(m_device, &setInfo, nullptr, &m_set_layout) != VK_SUCCESS)
        {
            error = "BC4 compute: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "BC4 compute: pipeline layout failed";
            destroy();
            return false;
        }

        Compiler compiler;
        auto makePipe = [&](const std::string& src, VkShaderModule& mod, VkPipeline& pipe, const char* name) -> bool
        {
            Shader shader = compiler.compile(src, ShaderStage::Compute);
            if (!shader)
            {
                error = std::string(name) + " compile failed:\n" + shader.log;
                return false;
            }
            mod = Compiler::createShaderModule(m_device, shader);
            VkComputePipelineCreateInfo info {
                .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main" },
                .layout = m_pipeline_layout,
            };
            if (vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &info, nullptr, &pipe) != VK_SUCCESS)
            {
                error = std::string(name) + " pipeline failed";
                return false;
            }
            return true;
        };

        if (!makePipe(makeBc4Source(), m_shader_bc4, m_pipeline_bc4, "BC4") ||
            !makePipe(makeBc5Source(), m_shader_bc5, m_pipeline_bc5, "BC5") ||
            !makePipe(makeBc3Source(), m_shader_bc3, m_pipeline_bc3, "BC3"))
        {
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
            error = "BC4 compute: descriptor pool failed";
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
            error = "BC4 compute: sampler failed";
            destroy();
            return false;
        }

        return true;
    }

    Bc4ComputeEncodeResult Bc4Compute::encodeFromImage(
        Bc4Mode mode,
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height,
        int channel, int effort,
        VkFormat bc_format,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        Bc4ComputeEncodeResult result;
        if (!ready())
        {
            result.error = "BC4 family compute not initialized";
            return result;
        }

        u32 compression = TextureCompression::BC4_UNORM;
        VkPipeline pipeline = m_pipeline_bc4;
        if (mode == Bc4Mode::BC5)
        {
            compression = TextureCompression::BC5_UNORM;
            pipeline = m_pipeline_bc5;
        }
        else if (mode == Bc4Mode::BC3)
        {
            compression = TextureCompression::BC3_UNORM;
            pipeline = m_pipeline_bc3;
        }

        TextureCompression tc(compression);
        const u64 need = tc.getBlockBytes(int(width), int(height));
        if (out_blocks && out_bytes < need)
        {
            result.error = "BC4 family: output buffer too small";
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

        PushConstants push {
            .width = width, .height = height, .blocksX = blocksX,
            .channel = u32(std::clamp(channel, 0, 3)),
            .refinements = u32(std::max(0, effort)),
        };

        const u64 t0 = Time::us();
        VkResult submitted = submitOneTime([&](VkCommandBuffer cmd)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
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
