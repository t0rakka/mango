/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/vulkan/texture_compressor.hpp>
#include <mango/vulkan/compiler.hpp>

#include <mango/image/compression.hpp>

#include <algorithm>
#include <mango/core/timer.hpp>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <utility>

#include "compress/astc_arm_compute.hpp"
#include "compress/astc_niepp_compute.hpp"
#include "compress/bc1_compute.hpp"
#include "compress/bc4_compute.hpp"
#include "compress/bc6h_compute.hpp"
#include "compress/bc7_compute.hpp"
#include "compress/eac_compute.hpp"
#include "compress/eac_rg_compute.hpp"
#include "compress/etc2_a1_compute.hpp"
#include "compress/block_image.hpp"
#include "compress/etc2_compute.hpp"
#include "compress/etc2_rgba_compute.hpp"
#include "queue_submitter.hpp"

namespace mango::vulkan
{

    namespace
    {

        bool mipChain(TextureMipmapMode mode)
        {
            return mode != TextureMipmapMode::None;
        }

        struct AstcFootprint
        {
            int w = 0;
            int h = 0;
            bool srgb = false;
        };

        bool astcFootprint(VkFormat format, AstcFootprint& out)
        {
            struct Entry { VkFormat format; int w, h; bool srgb; };
            static const Entry kTable[] =
            {
                { VK_FORMAT_ASTC_4x4_UNORM_BLOCK,    4,  4, false },
                { VK_FORMAT_ASTC_5x4_UNORM_BLOCK,    5,  4, false },
                { VK_FORMAT_ASTC_5x5_UNORM_BLOCK,    5,  5, false },
                { VK_FORMAT_ASTC_6x5_UNORM_BLOCK,    6,  5, false },
                { VK_FORMAT_ASTC_6x6_UNORM_BLOCK,    6,  6, false },
                { VK_FORMAT_ASTC_8x5_UNORM_BLOCK,    8,  5, false },
                { VK_FORMAT_ASTC_8x6_UNORM_BLOCK,    8,  6, false },
                { VK_FORMAT_ASTC_8x8_UNORM_BLOCK,    8,  8, false },
                { VK_FORMAT_ASTC_10x5_UNORM_BLOCK,  10,  5, false },
                { VK_FORMAT_ASTC_10x6_UNORM_BLOCK,  10,  6, false },
                { VK_FORMAT_ASTC_10x8_UNORM_BLOCK,  10,  8, false },
                { VK_FORMAT_ASTC_10x10_UNORM_BLOCK, 10, 10, false },
                { VK_FORMAT_ASTC_12x10_UNORM_BLOCK, 12, 10, false },
                { VK_FORMAT_ASTC_12x12_UNORM_BLOCK, 12, 12, false },
                { VK_FORMAT_ASTC_4x4_SRGB_BLOCK,     4,  4, true },
                { VK_FORMAT_ASTC_5x4_SRGB_BLOCK,     5,  4, true },
                { VK_FORMAT_ASTC_5x5_SRGB_BLOCK,     5,  5, true },
                { VK_FORMAT_ASTC_6x5_SRGB_BLOCK,     6,  5, true },
                { VK_FORMAT_ASTC_6x6_SRGB_BLOCK,     6,  6, true },
                { VK_FORMAT_ASTC_8x5_SRGB_BLOCK,     8,  5, true },
                { VK_FORMAT_ASTC_8x6_SRGB_BLOCK,     8,  6, true },
                { VK_FORMAT_ASTC_8x8_SRGB_BLOCK,     8,  8, true },
                { VK_FORMAT_ASTC_10x5_SRGB_BLOCK,   10,  5, true },
                { VK_FORMAT_ASTC_10x6_SRGB_BLOCK,   10,  6, true },
                { VK_FORMAT_ASTC_10x8_SRGB_BLOCK,   10,  8, true },
                { VK_FORMAT_ASTC_10x10_SRGB_BLOCK,  10, 10, true },
                { VK_FORMAT_ASTC_12x10_SRGB_BLOCK,  12, 10, true },
                { VK_FORMAT_ASTC_12x12_SRGB_BLOCK,  12, 12, true },
            };
            for (const Entry& e : kTable)
            {
                if (e.format == format)
                {
                    out = { e.w, e.h, e.srgb };
                    return true;
                }
            }
            return false;
        }

        VkFormat astc4x4(bool srgb)
        {
            return srgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        }

        bool isSrgbBlock(VkFormat format)
        {
            AstcFootprint foot;
            if (astcFootprint(format, foot))
                return foot.srgb;
            switch (format)
            {
                case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
                case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
                case VK_FORMAT_BC3_SRGB_BLOCK:
                case VK_FORMAT_BC7_SRGB_BLOCK:
                case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
                case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
                case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
                    return true;
                default:
                    return false;
            }
        }

        const std::vector<VkFormat>& supportedFormatList()
        {
            static const std::vector<VkFormat> formats =
            {
                VK_FORMAT_BC1_RGB_UNORM_BLOCK,
                VK_FORMAT_BC1_RGB_SRGB_BLOCK,
                VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
                VK_FORMAT_BC3_UNORM_BLOCK,
                VK_FORMAT_BC3_SRGB_BLOCK,
                VK_FORMAT_BC4_UNORM_BLOCK,
                VK_FORMAT_BC5_UNORM_BLOCK,
                VK_FORMAT_BC6H_UFLOAT_BLOCK,
                VK_FORMAT_BC7_UNORM_BLOCK,
                VK_FORMAT_BC7_SRGB_BLOCK,
                VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,
                VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,
                VK_FORMAT_EAC_R11_UNORM_BLOCK,
                VK_FORMAT_EAC_R11_SNORM_BLOCK,
                VK_FORMAT_EAC_R11G11_UNORM_BLOCK,
                VK_FORMAT_EAC_R11G11_SNORM_BLOCK,
                VK_FORMAT_ASTC_4x4_UNORM_BLOCK,
                VK_FORMAT_ASTC_4x4_SRGB_BLOCK,
                VK_FORMAT_ASTC_5x4_UNORM_BLOCK,
                VK_FORMAT_ASTC_5x4_SRGB_BLOCK,
                VK_FORMAT_ASTC_5x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_5x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_6x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_6x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_6x6_UNORM_BLOCK,
                VK_FORMAT_ASTC_6x6_SRGB_BLOCK,
                VK_FORMAT_ASTC_8x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_8x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_8x6_UNORM_BLOCK,
                VK_FORMAT_ASTC_8x6_SRGB_BLOCK,
                VK_FORMAT_ASTC_8x8_UNORM_BLOCK,
                VK_FORMAT_ASTC_8x8_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x6_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x6_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x8_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x8_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x10_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x10_SRGB_BLOCK,
                VK_FORMAT_ASTC_12x10_UNORM_BLOCK,
                VK_FORMAT_ASTC_12x10_SRGB_BLOCK,
                VK_FORMAT_ASTC_12x12_UNORM_BLOCK,
                VK_FORMAT_ASTC_12x12_SRGB_BLOCK,
            };
            return formats;
        }

        bool isSupported(VkFormat format)
        {
            const std::vector<VkFormat>& formats = supportedFormatList();
            return std::find(formats.begin(), formats.end(), format) != formats.end();
        }

        bool canRenderFormat(VkPhysicalDevice physical, VkFormat format)
        {
            return isSupported(format) && sampledBlockImageSupported(physical, format);
        }

        int refinePasses(CompressEffort effort)
        {
            return effort == CompressEffort::Fast ? 0 : 1;
        }

        // Bytes of one tightly packed uncompressed texel. 0 when this compressor
        // will not upload the format.
        u32 texelBytes(VkFormat format)
        {
            switch (format)
            {
                case VK_FORMAT_R8_UNORM:
                case VK_FORMAT_R8_SNORM:
                case VK_FORMAT_R8_SRGB:
                    return 1;
                case VK_FORMAT_R8G8_UNORM:
                case VK_FORMAT_R8G8_SNORM:
                case VK_FORMAT_R8G8_SRGB:
                case VK_FORMAT_R16_UNORM:
                case VK_FORMAT_R16_SNORM:
                case VK_FORMAT_R16_SFLOAT:
                    return 2;
                case VK_FORMAT_R8G8B8A8_UNORM:
                case VK_FORMAT_R8G8B8A8_SNORM:
                case VK_FORMAT_R8G8B8A8_SRGB:
                case VK_FORMAT_B8G8R8A8_UNORM:
                case VK_FORMAT_B8G8R8A8_SRGB:
                case VK_FORMAT_R16G16_UNORM:
                case VK_FORMAT_R16G16_SNORM:
                case VK_FORMAT_R16G16_SFLOAT:
                case VK_FORMAT_R32_SFLOAT:
                    return 4;
                case VK_FORMAT_R16G16B16A16_UNORM:
                case VK_FORMAT_R16G16B16A16_SNORM:
                case VK_FORMAT_R16G16B16A16_SFLOAT:
                case VK_FORMAT_R32G32_SFLOAT:
                    return 8;
                case VK_FORMAT_R32G32B32A32_SFLOAT:
                    return 16;
                default:
                    return 0;
            }
        }

        u64 blockByteCount(VkFormat format, u32 width, u32 height)
        {
            const TextureFormat vkFormat = TextureFormat(u32(format));
            image::TextureCompression tc(vkFormat);
            if (tc.bytes == 0 || tc.vulkan != u32(format))
                return 0;
            return tc.getBlockBytes(int(width), int(height));
        }

    } // namespace

    struct TextureCompressor::Impl
    {
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        u32 family = 0;
        Allocator& allocator;
        TextureCompressorConfig config;
        QueueSubmitter submitter;
        VkCommandPool pool = VK_NULL_HANDLE;
        TextureMipChainKeep keep;
        BufferAllocation scratch;
        VkDeviceSize capacity = 0;
        VkPhysicalDeviceLimits limits {};
        std::string initError; // set when construction failed; every compress then fails

        // Linear light -> sRGB codes, sampled by the block encoders.
        VkDescriptorSetLayout srgbSetLayout = VK_NULL_HANDLE;
        VkDescriptorPool srgbPool = VK_NULL_HANDLE;
        VkPipelineLayout srgbLayout = VK_NULL_HANDLE;
        VkPipeline srgbPipeline = VK_NULL_HANDLE;
        VkSampler srgbSampler = VK_NULL_HANDLE;

        Bc1Compute bc1;
        Bc4Compute bc4;
        Bc6hCompute bc6h;
        Bc7Compute bc7;
        Etc2Compute etc2;
        Etc2A1Compute etc2a1;
        Etc2RgbaCompute etc2rgba;
        EacCompute eac;
        EacRgCompute eacrg;
        AstcNieppCompute astcFast;
        AstcArmCompute astcHigh;

        bool bc1Ready = false;
        bool bc4Ready = false;
        bool bc6hReady = false;
        bool bc7Ready = false;
        bool etc2Ready = false;
        bool etc2a1Ready = false;
        bool etc2rgbaReady = false;
        bool eacReady = false;
        bool eacrgReady = false;
        bool astcFastReady = false;
        bool astcHighReady = false;
        bool graphics = false;

        struct Job
        {
            CompressRequest request;
            TextureCompressor::Callback callback;
            u64 handle = 0;
            bool cancelled = false;
        };

        mutable std::mutex mutex;
        std::deque<Job> queueJobs;
        u64 nextHandle = 1;
        bool processing = false;

        Impl(VkPhysicalDevice physical, VkDevice device, VkQueue queue, u32 family,
             Allocator& allocator, const TextureCompressorConfig& config)
            : physical(physical)
            , device(device)
            , queue(queue)
            , family(family)
            , allocator(allocator)
            , config(config)
            , submitter(device, queue, config.submit)
        {
            VkCommandPoolCreateInfo info
            {
                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                .queueFamilyIndex = family,
            };
            if (vkCreateCommandPool(device, &info, nullptr, &pool) != VK_SUCCESS)
            {
                pool = VK_NULL_HANDLE;
                initError = "compress: command pool creation failed";
            }
            else if (submitter.createFence() != VK_SUCCESS)
            {
                initError = "compress: fence creation failed";
            }

            VkPhysicalDeviceProperties props {};
            vkGetPhysicalDeviceProperties(physical, &props);
            limits = props.limits;
            u32 family_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, nullptr);
            std::vector<VkQueueFamilyProperties> families(family_count);
            vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families.data());
            graphics = family < family_count && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT);
        }

        ~Impl()
        {
            if (scratch)
                allocator.destroyBuffer(scratch);
            if (srgbSampler)
                vkDestroySampler(device, srgbSampler, nullptr);
            if (srgbPipeline)
                vkDestroyPipeline(device, srgbPipeline, nullptr);
            if (srgbLayout)
                vkDestroyPipelineLayout(device, srgbLayout, nullptr);
            if (srgbPool)
                vkDestroyDescriptorPool(device, srgbPool, nullptr);
            if (srgbSetLayout)
                vkDestroyDescriptorSetLayout(device, srgbSetLayout, nullptr);
            astcHigh.destroy();
            astcFast.destroy();
            eacrg.destroy();
            eac.destroy();
            etc2rgba.destroy();
            etc2a1.destroy();
            etc2.destroy();
            bc7.destroy();
            bc6h.destroy();
            bc4.destroy();
            bc1.destroy();
            if (pool)
                vkDestroyCommandPool(device, pool, nullptr);
        }

        template <typename Codec>
        bool ensure(Codec& codec, bool& ready, const char* name, std::string& error)
        {
            if (ready)
                return true;
            bool created;
            if constexpr (std::is_same_v<Codec, AstcArmCompute>)
                created = codec.create(physical, device, submitter, pool, allocator, error);
            else
                created = codec.create(physical, device, error);
            if (!created)
            {
                if (error.empty())
                    error = std::string(name) + " pipeline failed";
                return false;
            }
            ready = true;
            return true;
        }

        struct Uploaded
        {
            ImageAllocation image;
            VkImageView view = VK_NULL_HANDLE;
            BufferAllocation staging;
        };

        void releaseUploaded(Uploaded& up)
        {
            if (up.view)
                vkDestroyImageView(device, up.view, nullptr);
            if (up.image)
                allocator.destroyImage(up.image);
            if (up.staging)
                allocator.destroyBuffer(up.staging);
            up = {};
        }

        bool ensureSrgbEncode(std::string& error)
        {
            if (srgbPipeline)
                return true;

            VkFormatProperties props {};
            vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &props);
            const VkFormatFeatureFlags need =
                VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
            if ((props.optimalTilingFeatures & need) != need)
            {
                error = "compress: sRGB code image is not supported";
                return false;
            }

            static const char* source = R"(#version 450
                layout(local_size_x = 8, local_size_y = 8) in;
                layout(binding = 0) uniform sampler2D src;
                layout(binding = 1, rgba8) uniform writeonly image2D dst;

                vec3 linearToSrgb(vec3 c)
                {
                    c = clamp(c, vec3(0.0), vec3(1.0));
                    vec3 lo = c * 12.92;
                    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
                    return mix(lo, hi, step(vec3(0.0031308), c));
                }

                void main()
                {
                    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
                    ivec2 size = imageSize(dst);
                    if (p.x >= size.x || p.y >= size.y)
                        return;
                    vec4 c = texelFetch(src, p, 0);
                    imageStore(dst, p, vec4(linearToSrgb(c.rgb), clamp(c.a, 0.0, 1.0)));
                }
            )";

            Compiler compiler;
            Shader shader = compiler.compile(source, ShaderStage::Compute);
            if (!shader)
            {
                error = "compress: sRGB encode failed:\n" + shader.log;
                return false;
            }
            VkShaderModule module = Compiler::createShaderModule(device, shader);
            if (!module)
            {
                error = "compress: sRGB encode module failed";
                return false;
            }

            VkDescriptorSetLayoutBinding bindings[2] =
            {
                { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            };
            VkDescriptorSetLayoutCreateInfo setInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .bindingCount = 2,
                .pBindings = bindings,
            };
            if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &srgbSetLayout) != VK_SUCCESS)
            {
                vkDestroyShaderModule(device, module, nullptr);
                error = "compress: sRGB encode descriptors failed";
                return false;
            }

            VkPipelineLayoutCreateInfo layoutInfo =
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount = 1,
                .pSetLayouts = &srgbSetLayout,
            };
            if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &srgbLayout) != VK_SUCCESS ||
                srgbLayout == VK_NULL_HANDLE)
            {
                vkDestroyShaderModule(device, module, nullptr);
                error = "compress: sRGB encode layout failed";
                return false;
            }

            VkComputePipelineCreateInfo pipeInfo =
            {
                .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" },
                .layout = srgbLayout,
            };
            const VkResult created = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &srgbPipeline);
            vkDestroyShaderModule(device, module, nullptr);
            if (created != VK_SUCCESS || !srgbPipeline)
            {
                error = "compress: sRGB encode pipeline failed";
                return false;
            }

            VkDescriptorPoolSize sizes[2] =
            {
                { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32 },
                { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32 },
            };
            VkDescriptorPoolCreateInfo poolInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
                .maxSets = 32,
                .poolSizeCount = 2,
                .pPoolSizes = sizes,
            };
            if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &srgbPool) != VK_SUCCESS)
            {
                error = "compress: sRGB encode pool failed";
                return false;
            }

            VkSamplerCreateInfo samplerInfo =
            {
                .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter = VK_FILTER_NEAREST,
                .minFilter = VK_FILTER_NEAREST,
                .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            };
            if (vkCreateSampler(device, &samplerInfo, nullptr, &srgbSampler) != VK_SUCCESS)
            {
                error = "compress: sRGB encode sampler failed";
                return false;
            }
            return true;
        }

        // Writes sRGB codes into a UNORM image the block encoder can sample.
        bool encodeSrgbCodes(BlockBatch& batch, VkImageView sourceView, u32 width, u32 height, Uploaded& out, std::string& error)
        {
            if (!ensureSrgbEncode(error))
                return false;

            VkImageCreateInfo imageInfo =
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                .imageType = VK_IMAGE_TYPE_2D,
                .format = VK_FORMAT_R8G8B8A8_UNORM,
                .extent = { width, height, 1 },
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
            out.image = allocator.createImage(imageInfo, MemoryUsage::GpuOnly);
            if (!out.image)
            {
                error = "compress: sRGB code image allocation failed";
                return false;
            }

            VkImageViewCreateInfo viewInfo =
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = out.image.image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = VK_FORMAT_R8G8B8A8_UNORM,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            if (vkCreateImageView(device, &viewInfo, nullptr, &out.view) != VK_SUCCESS)
            {
                error = "compress: sRGB code view failed";
                return false;
            }

            VkDescriptorSet set = batch.allocate(srgbPool, srgbSetLayout);
            if (!set)
            {
                error = "compress: sRGB code descriptors failed";
                return false;
            }

            VkDescriptorImageInfo srcInfo =
            {
                .sampler = srgbSampler,
                .imageView = sourceView,
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            VkDescriptorImageInfo dstInfo =
            {
                .imageView = out.view,
                .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            };
            VkWriteDescriptorSet writes[2] =
            {
                {
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = set,
                    .dstBinding = 0,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    .pImageInfo = &srcInfo,
                },
                {
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = set,
                    .dstBinding = 1,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                    .pImageInfo = &dstInfo,
                },
            };
            vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);

            VkCommandBuffer cmd = batch.cmd;
            VkImageMemoryBarrier toStore =
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = out.image.image,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &toStore);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, srgbPipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, srgbLayout, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(cmd, (width + 7u) / 8u, (height + 7u) / 8u, 1);

            VkImageMemoryBarrier toSample = toStore;
            toSample.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            toSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toSample.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            toSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &toSample);
            return true;
        }

        // Host pixels become a sampleable image. The caller releases it.
        bool uploadPixels(BlockBatch& batch, const CompressRequest& req, Uploaded& up, std::string& error)
        {
            const u32 bpp = texelBytes(req.pixelFormat);
            if (bpp == 0)
            {
                error = "compress: pixel format cannot be uploaded";
                return false;
            }
            const u64 tight = u64(req.width) * bpp;
            const u64 stride = req.stride ? req.stride : tight;
            if (stride < tight)
            {
                error = "compress: pixel stride is shorter than a row";
                return false;
            }

            VkFormatProperties props {};
            vkGetPhysicalDeviceFormatProperties(physical, req.pixelFormat, &props);
            const VkFormatFeatureFlags need =
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            if ((props.optimalTilingFeatures & need) != need)
            {
                error = "compress: pixel format cannot be sampled";
                return false;
            }

            const u64 bytes = tight * req.height;
            up.staging = allocator.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                MemoryUsage::Upload, true);
            if (!up.staging || !up.staging.mapped)
            {
                error = "compress: pixel upload allocation failed";
                return false;
            }

            u8* dst = static_cast<u8*>(up.staging.mapped);
            if (stride == tight)
            {
                std::memcpy(dst, req.pixels, size_t(bytes));
            }
            else
            {
                for (u32 y = 0; y < req.height; ++y)
                    std::memcpy(dst + y * tight, req.pixels + y * stride, size_t(tight));
            }
            allocator.flush(up.staging.allocation, 0, bytes);

            VkImageCreateInfo imageInfo
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                .imageType = VK_IMAGE_TYPE_2D,
                .format = req.pixelFormat,
                .extent = { req.width, req.height, 1 },
                .mipLevels = mipChain(req.mipmaps) ? textureLevelCount(req.width, req.height) : 1u,
                .arrayLayers = 1,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                    | (req.mipmaps == TextureMipmapMode::Clamp ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VkImageUsageFlags(0))
                    | (req.mipmaps == TextureMipmapMode::Tile ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VkImageUsageFlags(0)),
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
            up.image = allocator.createImage(imageInfo, MemoryUsage::GpuOnly);
            if (!up.image)
            {
                error = "compress: source image allocation failed";
                return false;
            }

            VkImageViewCreateInfo viewInfo
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = up.image.image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = req.pixelFormat,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            if (vkCreateImageView(device, &viewInfo, nullptr, &up.view) != VK_SUCCESS)
            {
                error = "compress: source view failed";
                return false;
            }

            bool mip_ok = true;
            VkCommandBuffer cmd = batch.cmd;
            VkImageMemoryBarrier toDst
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = up.image.image,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &toDst);

            VkBufferImageCopy region
            {
                .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .imageExtent = { req.width, req.height, 1 },
            };
            vkCmdCopyBufferToImage(cmd, up.staging.buffer, up.image.image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            VkPipelineStageFlags next = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            VkAccessFlags next_access = VK_ACCESS_SHADER_READ_BIT;
            if (req.mipmaps == TextureMipmapMode::Clamp)
            {
                next |= VK_PIPELINE_STAGE_TRANSFER_BIT;
                next_access |= VK_ACCESS_TRANSFER_READ_BIT;
            }
            if (req.mipmaps == TextureMipmapMode::Tile)
                next |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

            VkImageMemoryBarrier toSample = toDst;
            toSample.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toSample.dstAccessMask = next_access;
            toSample.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_TRANSFER_BIT, next,
                0, 0, nullptr, 0, nullptr, 1, &toSample);
            if (req.mipmaps == TextureMipmapMode::Tile && (req.width > 1 || req.height > 1))
            {
                mip_ok = drawTextureMipChain(device, cmd, up.image.image, req.pixelFormat,
                    req.width, req.height, textureLevelCount(req.width, req.height), keep, VK_NULL_HANDLE, req.mipmaps);
            }
            else if (req.mipmaps == TextureMipmapMode::Clamp)
            {
                mip_ok = generateTextureMipChain(device, cmd, up.image.image, req.pixelFormat,
                    req.width, req.height, textureLevelCount(req.width, req.height), req.mipmaps, keep);
            }
            if (!mip_ok)
                error = "compress: mipmap generation failed";
            return mip_ok;
        }

        CompressResult run(const Job& job)
        {
            const CompressRequest& req = job.request;
            CompressResult failed;
            failed.handle = job.handle;
            failed.requested = req.format;
            failed.width = req.width;
            failed.height = req.height;
            failed.status = TextureStatus::Failed;

            if (!initError.empty())
            {
                failed.error = initError;
                return failed;
            }

            const bool deviceSource = req.source && req.sourceView;
            const bool hostSource = req.pixels != nullptr;
            if (req.width == 0 || req.height == 0 || deviceSource == hostSource)
            {
                failed.error = "compress: size, and either a source image or host pixels, are required";
                return failed;
            }
            if (mipChain(req.mipmaps) && !graphics)
            {
                failed.error = "compress: mipmaps need a graphics queue";
                return failed;
            }
            if (mipChain(req.mipmaps) && req.pixelFormat == VK_FORMAT_UNDEFINED)
            {
                failed.error = "compress: mipmaps need a working pixelFormat";
                return failed;
            }
            if (req.mipmaps == TextureMipmapMode::Clamp && hostSource && !textureFormatCanBlit(physical, req.pixelFormat))
            {
                failed.error = "compress: source format cannot be blitted for mipmaps";
                return failed;
            }
            if ((req.mipmaps == TextureMipmapMode::Tile || (deviceSource && mipChain(req.mipmaps))) && !textureFormatCanDraw(physical, req.pixelFormat))
            {
                failed.error = "compress: source format cannot be drawn for mipmaps";
                return failed;
            }
            if (!isSupported(req.format))
            {
                failed.error = "compress: format is not supported";
                return failed;
            }

            VkFormat written = req.format;
            AstcFootprint foot;
            const bool astc = astcFootprint(req.format, foot);
            if (astc && req.effort == CompressEffort::Fast)
                written = astc4x4(foot.srgb);
            if (astc && req.effort == CompressEffort::High &&
                AstcArmCompute::sizeIndex(foot.w, foot.h) < 0)
            {
                failed.error = "compress: ASTC footprint is not supported at High effort";
                return failed;
            }

            const int effort = refinePasses(req.effort);
            const bool uniformMetric = req.metric == CompressMetric::Uniform;
            std::string error;

            auto failCodec = [&] (const std::string& message)
            {
                failed.error = message;
                return failed;
            };

            if (req.output == CompressOutput::Image && !canRenderFormat(physical, written))
            {
                failed.error = "compress: format cannot be sampled on this device";
                return failed;
            }

            auto recordLevel = [&] (BlockBatch& batch, VkImageView encView, u32 encW, u32 encH)
            {
                auto finish = [&] (const auto& codec)
                {
                    error = codec.error;
                    return codec.success;
                };
                switch (written)
                {
                    case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
                    case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
                    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
                    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
                    {
                        if (!ensure(bc1, bc1Ready, "BC1", error))
                            return false;
                        const bool punch = written == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ||
                                           written == VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
                        Bc1ComputeEncodeResult codec = bc1.record(
                            encView, encW, encH, punch, effort,
                            batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_BC3_UNORM_BLOCK:
                    case VK_FORMAT_BC3_SRGB_BLOCK:
                    {
                        if (!ensure(bc4, bc4Ready, "BC3", error))
                            return false;
                        Bc4ComputeEncodeResult codec = bc4.record(
                            Bc4Mode::BC3, encView, encW, encH,
                            0, effort, batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_BC4_UNORM_BLOCK:
                    {
                        if (!ensure(bc4, bc4Ready, "BC4", error))
                            return false;
                        Bc4ComputeEncodeResult codec = bc4.record(
                            Bc4Mode::BC4, encView, encW, encH,
                            0, effort, batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_BC5_UNORM_BLOCK:
                    {
                        if (!ensure(bc4, bc4Ready, "BC5", error))
                            return false;
                        Bc4ComputeEncodeResult codec = bc4.record(
                            Bc4Mode::BC5, encView, encW, encH,
                            0, effort, batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_BC6H_UFLOAT_BLOCK:
                    {
                        if (!ensure(bc6h, bc6hReady, "BC6H", error))
                            return false;
                        Bc6hComputeEncodeResult codec = bc6h.record(
                            encView, encW, encH,
                            uniformMetric, batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_BC7_UNORM_BLOCK:
                    case VK_FORMAT_BC7_SRGB_BLOCK:
                    {
                        if (!ensure(bc7, bc7Ready, "BC7", error))
                            return false;
                        Bc7ComputeEncodeResult codec = bc7.record(
                            encView, encW, encH,
                            req.effort == CompressEffort::High, uniformMetric,
                            batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
                    case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
                    {
                        if (!ensure(etc2, etc2Ready, "ETC2", error))
                            return false;
                        Etc2ComputeEncodeResult codec = etc2.record(
                            encView, encW, encH,
                            uniformMetric, batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
                    case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
                    {
                        if (!ensure(etc2a1, etc2a1Ready, "ETC2 A1", error))
                            return false;
                        Etc2A1ComputeEncodeResult codec = etc2a1.record(
                            encView, encW, encH,
                            uniformMetric, batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
                    case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
                    {
                        if (!ensure(etc2rgba, etc2rgbaReady, "ETC2 RGBA", error))
                            return false;
                        Etc2RgbaComputeEncodeResult codec = etc2rgba.record(
                            encView, encW, encH,
                            uniformMetric, batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_EAC_R11_UNORM_BLOCK:
                    case VK_FORMAT_EAC_R11_SNORM_BLOCK:
                    {
                        if (!ensure(eac, eacReady, "EAC", error))
                            return false;
                        const u32 signedMode = written == VK_FORMAT_EAC_R11_SNORM_BLOCK ? 1u : 0u;
                        EacComputeEncodeResult codec = eac.record(
                            encView, encW, encH, 0, signedMode,
                            batch);
                        return finish(codec);
                    }
                    case VK_FORMAT_EAC_R11G11_UNORM_BLOCK:
                    case VK_FORMAT_EAC_R11G11_SNORM_BLOCK:
                    {
                        if (!ensure(eacrg, eacrgReady, "EAC RG", error))
                            return false;
                        const u32 signedMode = written == VK_FORMAT_EAC_R11G11_SNORM_BLOCK ? 1u : 0u;
                        EacRgComputeEncodeResult codec = eacrg.record(
                            encView, encW, encH, signedMode,
                            batch);
                        return finish(codec);
                    }
                    default:
                        break;
                }

                if (!astc)
                {
                    error = "compress: format is not supported";
                    return false;
                }

                if (req.effort == CompressEffort::Fast)
                {
                    if (!ensure(astcFast, astcFastReady, "ASTC", error))
                    {
                        return false;
                    }
                    AstcNieppComputeEncodeResult codec = astcFast.record(
                        encView, encW, encH,
                        batch);
                    return finish(codec);
                }
                else
                {
                    if (!ensure(astcHigh, astcHighReady, "ASTC", error))
                    {
                        return false;
                    }
                    AstcArmComputeEncodeResult codec = astcHigh.record(
                        encView, encW, encH,
                        foot.w, foot.h, 0, batch);
                    return finish(codec);
                }
            };

            const u32 levels = mipChain(req.mipmaps) ? textureLevelCount(req.width, req.height) : 1;
            const bool convert = req.sourceLinear && isSrgbBlock(written);
            const bool mipCodes = deviceSource && convert && req.pixelFormat == VK_FORMAT_R8G8B8A8_SRGB;
            const bool render = req.output == CompressOutput::Image;
            Uploaded source;
            std::vector<Uploaded> coded(levels);
            BlockBatch batch { device };
            batch.cleanup.emplace_back([&]
            {
                keep.retireViews();
                for (auto& level : coded)
                    releaseUploaded(level);
                releaseUploaded(source);
            });

            VkCommandBufferAllocateInfo alloc {
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
            };
            if (vkAllocateCommandBuffers(device, &alloc, &batch.cmd) != VK_SUCCESS)
                return failCodec("compress: command buffer allocation failed");
            const VkCommandBuffer cmd = batch.cmd;
            batch.cleanup.emplace_back([this, cmd] { vkFreeCommandBuffers(device, pool, 1, &cmd); });
            VkCommandBufferBeginInfo begin {
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            };
            if (vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS)
                return failCodec("compress: command buffer begin failed");

            if (hostSource)
            {
                if (!uploadPixels(batch, req, source, error))
                    return failCodec(error);
            }
            else if (levels > 1)
            {
                VkImageCreateInfo info {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                    .flags = mipCodes ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : VkImageCreateFlags(0),
                    .imageType = VK_IMAGE_TYPE_2D, .format = req.pixelFormat,
                    .extent = { std::max(1u, req.width >> 1), std::max(1u, req.height >> 1), 1 },
                    .mipLevels = levels - 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                    .tiling = VK_IMAGE_TILING_OPTIMAL,
                    .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                };
                source.image = allocator.createImage(info, MemoryUsage::GpuOnly);
                if (!source.image || !drawTextureMipChain(device, cmd, source.image.image, req.pixelFormat,
                    req.width, req.height, levels, keep, req.sourceView, req.mipmaps))
                    return failCodec("compress: source mip generation failed");
            }

            // Each dispatch writes an aligned SSBO slice. Only the file copy
            // removes alignment padding, so the file layout is device independent.
            std::vector<VkBufferImageCopy> regions(levels);
            std::vector<VkBufferCopy> slices(levels);
            VkDeviceSize bytes = 0;
            VkDeviceSize packed = 0;
            const VkDeviceSize alignment = std::max<VkDeviceSize>(16, limits.minStorageBufferOffsetAlignment);
            for (u32 level = 0; level < levels; ++level)
            {
                const u32 w = std::max(1u, req.width >> level);
                const u32 h = std::max(1u, req.height >> level);
                const VkDeviceSize size = blockByteCount(written, w, h);
                if (!size || size > limits.maxStorageBufferRange)
                    return failCodec("compress: unsupported block buffer size");
                bytes = (bytes + alignment - 1) & ~(alignment - 1);
                regions[level] = {
                    .bufferOffset = bytes,
                    .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 },
                    .imageExtent = { w, h, 1 },
                };
                slices[level] = { bytes, packed, size };
                bytes += size;
                packed += size;
            }
            if (capacity < bytes)
            {
                if (scratch)
                    allocator.destroyBuffer(scratch);
                capacity = 0;
                scratch = allocator.createBuffer(bytes,
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::GpuOnly);
                if (!scratch)
                    return failCodec("compress: block buffer allocation failed");
                capacity = bytes;
            }

            const bool bc7Chain = deviceSource && levels > 1 && (!convert || mipCodes) &&
                (written == VK_FORMAT_BC7_SRGB_BLOCK || written == VK_FORMAT_BC7_UNORM_BLOCK) &&
                bytes <= limits.maxStorageBufferRange;
            auto mipView = [&](u32 level, u32 count)
            {
                if (count == 1 && !mipCodes && (deviceSource || req.mipmaps == TextureMipmapMode::Tile))
                    return keep.levelView(deviceSource ? level - 1 : level);

                VkImageViewUsageCreateInfo usage {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
                };
                VkImageViewCreateInfo info {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                    .pNext = &usage,
                    .image = source.image.image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                    .format = mipCodes ? VK_FORMAT_R8G8B8A8_UNORM : req.pixelFormat,
                    .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, deviceSource ? level - 1 : level, count, 0, 1 },
                };
                VkImageView view = VK_NULL_HANDLE;
                if (vkCreateImageView(device, &info, nullptr, &view) == VK_SUCCESS)
                    batch.cleanup.emplace_back([this, view] { vkDestroyImageView(device, view, nullptr); });
                else
                    view = VK_NULL_HANDLE;
                return view;
            };

            // Filtering uses the sRGB view. The UNORM alias exposes the
            // stored codes directly, without a second OETF or an RGBA copy.
            VkImageView baseView = deviceSource ? req.sourceView : source.view;
            const bool baseCodes = deviceSource && convert && req.sourceCodeView;
            if (baseCodes)
                baseView = req.sourceCodeView;
            for (u32 level = 0; level < levels; ++level)
            {
                VkImageView view = level ? mipView(level, 1) : baseView;
                if (!view)
                    return failCodec("compress: source mip view failed");
                const bool codes = level ? mipCodes : baseCodes;
                const auto extent = regions[level].imageExtent;
                if (convert && !codes)
                {
                    if (!encodeSrgbCodes(batch, view, extent.width, extent.height, coded[level], error))
                        return failCodec(error);
                    view = coded[level].view;
                }
                if (bc7Chain)
                {
                    if (!ensure(bc7, bc7Ready, "BC7", error))
                        return failCodec(error);
                    VkImageView mips = mipView(1, levels - 1);
                    if (!mips)
                        return failCodec("compress: BC7 mip view failed");
                    batch.output = { scratch.buffer, 0, bytes };
                    auto result = bc7.record(view, req.width, req.height,
                        req.effort == CompressEffort::High, uniformMetric, batch, mips, levels, u32(alignment / 16));
                    if (!result.success)
                        return failCodec(result.error);
                    break;
                }
                batch.output = { scratch.buffer, slices[level].srcOffset, slices[level].size };
                if (!recordLevel(batch, view, extent.width, extent.height))
                    return failCodec(error);
            }

            VkMemoryBarrier ready {
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 1, &ready, 0, nullptr, 0, nullptr);

            CompressResult done = failed;
            BufferAllocation readback;
            if (render)
            {
                VkImageCreateInfo info {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                    .imageType = VK_IMAGE_TYPE_2D, .format = written,
                    .extent = { req.width, req.height, 1 },
                    .mipLevels = levels, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                    .tiling = VK_IMAGE_TILING_OPTIMAL,
                    .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                };
                done.image = allocator.createImage(info, MemoryUsage::GpuOnly);
                if (!done.image)
                    return failCodec("compress: image allocation failed");
                VkImageViewCreateInfo view {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                    .image = done.image.image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = written,
                    .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1 },
                };
                if (vkCreateImageView(device, &view, nullptr, &done.view) != VK_SUCCESS)
                {
                    allocator.destroyImage(done.image);
                    return failCodec("compress: image view failed");
                }
                VkImageMemoryBarrier barrier {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                    .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = done.image.image, .subresourceRange = view.subresourceRange,
                };
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &barrier);
                vkCmdCopyBufferToImage(cmd, scratch.buffer, done.image.image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, levels, regions.data());
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
                barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &barrier);
            }
            else
            {
                readback = allocator.createBuffer(packed, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, true);
                batch.cleanup.emplace_back([this, readback] { if (readback) allocator.destroyBuffer(readback); });
                if (!readback.mapped)
                    return failCodec("compress: readback allocation failed");
                vkCmdCopyBuffer(cmd, scratch.buffer, readback.buffer, levels, slices.data());
                ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                ready.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                    0, 1, &ready, 0, nullptr, 0, nullptr);
            }

            const u64 start = Time::us();
            if (vkEndCommandBuffer(cmd) != VK_SUCCESS || submitter.submitAndWait(cmd) != VK_SUCCESS)
            {
                if (done.view)
                    vkDestroyImageView(device, done.view, nullptr);
                if (done.image)
                    allocator.destroyImage(done.image);
                return failCodec("compress: submission failed");
            }
            done.encode_ms = double(Time::us() - start) / 1000.0;
            for (auto& diagnostic : batch.diagnostics)
                diagnostic();
            if (readback)
            {
                allocator.invalidate(readback.allocation, 0, packed);
                const u8* data = static_cast<const u8*>(readback.mapped);
                done.blocks.assign(data, data + packed);
            }
            done.levels = levels;
            done.format = written;
            done.status = TextureStatus::Ready;
            return done;
        }

        void process()
        {
            Job job;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (processing || queueJobs.empty())
                    return;
                job = std::move(queueJobs.front());
                queueJobs.pop_front();
                processing = true;
            }

            CompressResult result;
            if (job.cancelled)
            {
                result.handle = job.handle;
                result.requested = job.request.format;
                result.status = TextureStatus::Cancelled;
                result.width = job.request.width;
                result.height = job.request.height;
            }
            else
            {
                result = run(job);
            }

            if (job.callback)
                job.callback(result);

            std::lock_guard<std::mutex> lock(mutex);
            processing = false;
        }
    };

    TextureCompressor::TextureCompressor(VkPhysicalDevice physicalDevice, VkDevice device,
                                         VkQueue queue, u32 queueFamilyIndex, Allocator& allocator,
                                         const TextureCompressorConfig& config)
        : m(std::make_unique<Impl>(physicalDevice, device, queue, queueFamilyIndex, allocator, config))
    {
    }

    TextureCompressor::~TextureCompressor() = default;

    bool TextureCompressor::canEncode(VkFormat format) const
    {
        return isSupported(format);
    }

    std::vector<VkFormat> TextureCompressor::encodeFormats() const
    {
        return supportedFormatList();
    }

    bool TextureCompressor::canRender(VkFormat format) const
    {
        return canRenderFormat(m->physical, format);
    }

    std::vector<VkFormat> TextureCompressor::renderFormats() const
    {
        std::vector<VkFormat> formats;
        for (VkFormat format : encodeFormats())
        {
            if (canRender(format))
                formats.push_back(format);
        }
        return formats;
    }

    CompressResult TextureCompressor::compress(const CompressRequest& request, Callback callback)
    {
        CompressResult queued;
        queued.requested = request.format;
        queued.width = request.width;
        queued.height = request.height;
        queued.status = TextureStatus::Failed;

        {
            std::lock_guard<std::mutex> lock(m->mutex);
            Impl::Job job;
            job.request = request;
            job.callback = std::move(callback);
            job.handle = m->nextHandle++;
            queued.handle = job.handle;
            m->queueJobs.push_back(std::move(job));
        }

        if (m->config.wake)
            m->config.wake();
        return queued;
    }

    CompressResult TextureCompressor::compress(const CompressRequest& request)
    {
        CompressResult done;
        bool ready = false;
        compress(request, [&] (const CompressResult& result)
        {
            done = result;
            ready = true;
        });
        while (!ready)
            process();
        return done;
    }

    void TextureCompressor::cancel(Handle handle)
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        for (Impl::Job& job : m->queueJobs)
        {
            if (job.handle == handle)
                job.cancelled = true;
        }
    }

    void TextureCompressor::process()
    {
        m->process();
    }

    void TextureCompressor::wait()
    {
        while (pending())
            process();
    }

    bool TextureCompressor::pending() const
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        return !m->queueJobs.empty() || m->processing;
    }

} // namespace mango::vulkan
