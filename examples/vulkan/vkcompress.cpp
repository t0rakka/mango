/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cstdio>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#define MANGO_IMPLEMENT_MAIN
#include <mango/core/core.hpp>
#include <mango/filesystem/filesystem.hpp>
#include <mango/image/image.hpp>
#include <mango/vulkan/vulkan.hpp>

using namespace mango;
using namespace mango::vulkan;

namespace
{

    struct Args
    {
        std::vector<std::string> files;
        std::string format;
        bool fast = true;
        bool validate = false;
        bool cpu = false;
    };

    bool isSrgbFormat(VkFormat format)
    {
        return getString(format).find("SRGB") != std::string_view::npos;
    }

    VkImageView createSampleView(VkDevice device, VkImage image, VkFormat format)
    {
        VkImageViewUsageCreateInfo usage =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
            .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
        };
        VkImageViewCreateInfo info =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = &usage,
            .image = image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        VkImageView view = VK_NULL_HANDLE;
        if (vkCreateImageView(device, &info, nullptr, &view) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        return view;
    }

    // sRGB block formats store codes and decode to linear in the sampler.
    // Every other supported format stores the sampled numbers as-is.
    VkFormat chooseFormat(const std::string& name, const TextureInfo& info)
    {
        // Codes are available when the stored format differs from the view the
        // decoder samples. That view already returns linear light.
        const bool codes = !info.linear && info.image_format != info.format;
        auto family = [&] (VkFormat unorm, VkFormat srgb)
        {
            return codes ? srgb : unorm;
        };

        if (name.empty() || name == "auto")
        {
            if (info.needs_tonemap || info.linear)
                return VK_FORMAT_BC6H_UFLOAT_BLOCK;
            // JPEG stores codes in a UNORM image and decodes them with an sRGB
            // view, so the encoder can sample the codes and emit an sRGB block.
            // A PNG is created as an sRGB image: the only sample is already
            // linear, and an sRGB block would decode it a second time.
            return codes ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
        }
        if (name == "bc1")
            return family(VK_FORMAT_BC1_RGB_UNORM_BLOCK, VK_FORMAT_BC1_RGB_SRGB_BLOCK);
        if (name == "bc1a")
            return family(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK);
        if (name == "bc3")
            return family(VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK);
        if (name == "bc4")
            return VK_FORMAT_BC4_UNORM_BLOCK;
        if (name == "bc5")
            return VK_FORMAT_BC5_UNORM_BLOCK;
        if (name == "bc6h")
            return VK_FORMAT_BC6H_UFLOAT_BLOCK;
        if (name == "bc7")
            return family(VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK);
        if (name == "etc2")
            return family(VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK);
        if (name == "etc2a")
            return family(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK);
        if (name == "eac")
            return VK_FORMAT_EAC_R11_UNORM_BLOCK;
        if (name == "eacrg")
            return VK_FORMAT_EAC_R11G11_UNORM_BLOCK;
        if (name == "astc" || name == "astc8")
            return family(VK_FORMAT_ASTC_8x8_UNORM_BLOCK, VK_FORMAT_ASTC_8x8_SRGB_BLOCK);
        if (name == "astc4")
            return family(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_SRGB_BLOCK);
        if (name == "astc5")
            return family(VK_FORMAT_ASTC_5x5_UNORM_BLOCK, VK_FORMAT_ASTC_5x5_SRGB_BLOCK);
        if (name == "astc6")
            return family(VK_FORMAT_ASTC_6x6_UNORM_BLOCK, VK_FORMAT_ASTC_6x6_SRGB_BLOCK);
        if (name == "astc10")
            return family(VK_FORMAT_ASTC_10x10_UNORM_BLOCK, VK_FORMAT_ASTC_10x10_SRGB_BLOCK);
        if (name == "astc12")
            return family(VK_FORMAT_ASTC_12x12_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_SRGB_BLOCK);
        return VK_FORMAT_UNDEFINED;
    }

} // namespace

static const char* g_vertexShader = R"(#version 450
    layout(push_constant) uniform Push
    {
        vec4 rect;
        int tonemap;
        int encode;
    } pc;

    layout(location = 0) out vec2 uv;

    void main()
    {
        vec2 p = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
        uv = p;
        gl_Position = vec4(pc.rect.xy + p * pc.rect.zw, 0.0, 1.0);
    }
)";

// Scene-linear files (EXR, Radiance, PQ/HLG). An sRGB photo is not in this set.
bool imageIsSceneHdr(const std::string& filename)
{
    try
    {
        filesystem::File file(filename);
        image::ImageDecoder decoder(file, filename);
        if (!decoder.isDecoder())
            return false;
        const image::ImageHeader header = decoder.header();
        if (!header)
            return false;
        if (header.format.isFloat() || header.linear)
            return true;
        const image::TransferFunction transfer = header.color.transfer;
        return transfer == image::TransferFunction::PQ || transfer == image::TransferFunction::HLG;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

class CompressWindow : public VulkanWindow
{
protected:
    struct Push
    {
        float rect[4];
        s32 tonemap;
        s32 encode;
    };

    // Samples are linear. Reinhard runs only when the block holds scene values
    // and the swapchain fell back to SDR. encodeOutput() does PQ/HLG on HDR
    // and sRGB on SDR; the encode field is unused.
    std::string fragmentShader() const
    {
        const VkSurfaceFormatKHR surface = swapchain().getSurfaceFormat();
        OutputTransformOptions options = defaultOutputOptions(surface);
        if (!isHDR(surface))
            options.tonemap = TonemapMode::None;

        std::string source = R"(#version 450
    layout(push_constant) uniform Push
    {
        vec4 rect;
        int tonemap;
        int encode;
    } pc;

    layout(binding = 0) uniform sampler2D tex;

    layout(location = 0) in vec2 uv;
    layout(location = 0) out vec4 outColor;
)";
        source += getOutputTransformGLSL(surface, options);
        source += R"(
    void main()
    {
        vec4 c = texture(tex, uv);
        vec3 rgb = c.rgb;
        if (pc.tonemap != 0)
            rgb = rgb / (1.0 + rgb);

        ivec2 cell = ivec2(gl_FragCoord.xy) / 16;
        vec3 checker = vec3(((cell.x + cell.y) & 1) != 0 ? 0.20 : 0.10);
        rgb = mix(checker, rgb, clamp(c.a, 0.0, 1.0));

        outColor = encodeOutput(vec4(rgb, 1.0));
    }
)";
        return source;
    }

    struct Shown
    {
        ImageAllocation image;
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorSet sets[2] {};
        u32 width = 0;
        u32 height = 0;
        bool tonemap = false;

        explicit operator bool() const
        {
            return image.image != VK_NULL_HANDLE;
        }
    };

    struct SourceHold
    {
        ImageAllocation image;
        VkImageView decoderView = VK_NULL_HANDLE;
        VkImageView codeView = VK_NULL_HANDLE;
        // Linear light written as sRGB codes, for an sRGB block of an HDR source.
        ImageAllocation bakedImage;
        VkImageView bakedView = VK_NULL_HANDLE;
        TextureInfo info;
        std::string name;
        bool tonemap = false;
    };

    const Args& m_args;
    std::unique_ptr<Allocator> m_allocator;
    std::unique_ptr<TextureDecoder> m_decoder;
    std::unique_ptr<TextureCompressor> m_compressor;

    VkShaderModule m_vertexShader = VK_NULL_HANDLE;
    VkShaderModule m_fragmentShader = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkSampler m_samplers[2] {};
    int m_filter = 1;

    VkDescriptorSetLayout m_bakeSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_bakePool = VK_NULL_HANDLE;
    VkPipelineLayout m_bakeLayout = VK_NULL_HANDLE;
    VkPipeline m_bakePipeline = VK_NULL_HANDLE;
    VkSampler m_bakeSampler = VK_NULL_HANDLE;

    Shown m_current;
    std::deque<Shown> m_retired;
    u64 m_frame = 0;
    size_t m_index = 0;
    TextureDecoder::Handle m_wanted = 0;
    std::unordered_map<TextureDecoder::Handle, std::unique_ptr<filesystem::File>> m_files;

    SourceHold m_source;
    std::vector<VkFormat> m_formats;
    size_t m_formatIndex = 0;
    bool m_formatChosen = false;
    bool m_fast = false;
    u64 m_generation = 0;
    TextureCompressor::Handle m_compressHandle = 0;

    void createShaders()
    {
        Compiler compiler;
        const std::string fragment = fragmentShader();
        Shader vs = compiler.compile(g_vertexShader, ShaderStage::Vertex);
        Shader fs = compiler.compile(fragment.c_str(), ShaderStage::Fragment);
        if (!vs || !fs)
        {
            printLine(Print::Error, "shader compile failed:\n{}\n{}", vs.log, fs.log);
            return;
        }
        m_vertexShader = Compiler::createShaderModule(device(), vs);
        m_fragmentShader = Compiler::createShaderModule(device(), fs);
    }

    void createPipeline()
    {
        VkDescriptorSetLayoutBinding binding =
        {
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        };
        VkDescriptorSetLayoutCreateInfo layoutInfo =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 1,
            .pBindings = &binding,
        };
        vkCreateDescriptorSetLayout(device(), &layoutInfo, nullptr, &m_setLayout);

        VkDescriptorPoolSize poolSize = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32 };
        VkDescriptorPoolCreateInfo poolInfo =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 32,
            .poolSizeCount = 1,
            .pPoolSizes = &poolSize,
        };
        vkCreateDescriptorPool(device(), &poolInfo, nullptr, &m_descriptorPool);

        VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push) };
        VkPipelineLayoutCreateInfo pipelineLayoutInfo =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &m_setLayout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &range,
        };
        vkCreatePipelineLayout(device(), &pipelineLayoutInfo, nullptr, &m_pipelineLayout);

        VkPipelineShaderStageCreateInfo stages[] =
        {
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_VERTEX_BIT,
                .module = m_vertexShader,
                .pName = "main",
            },
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                .module = m_fragmentShader,
                .pName = "main",
            },
        };
        VkPipelineVertexInputStateCreateInfo vertexInput = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo inputAssembly =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
        };
        VkPipelineViewportStateCreateInfo viewportState =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1,
        };
        VkDynamicState dynamicStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamicState =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = dynamicStates,
        };
        VkPipelineRasterizationStateCreateInfo rasterizer =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .frontFace = VK_FRONT_FACE_CLOCKWISE,
            .lineWidth = 1.0f,
        };
        VkPipelineMultisampleStateCreateInfo multisampling =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        VkPipelineColorBlendAttachmentState blendAttachment =
        {
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        VkPipelineColorBlendStateCreateInfo colorBlending =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &blendAttachment,
        };
        VkFormat colorFormat = swapchain().getFormat();
        VkPipelineRenderingCreateInfo renderingInfo =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount = 1,
            .pColorAttachmentFormats = &colorFormat,
        };
        VkGraphicsPipelineCreateInfo pipelineInfo =
        {
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = &renderingInfo,
            .stageCount = 2,
            .pStages = stages,
            .pVertexInputState = &vertexInput,
            .pInputAssemblyState = &inputAssembly,
            .pViewportState = &viewportState,
            .pRasterizationState = &rasterizer,
            .pMultisampleState = &multisampling,
            .pColorBlendState = &colorBlending,
            .pDynamicState = &dynamicState,
            .layout = m_pipelineLayout,
        };
        vkCreateGraphicsPipelines(device(), VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_pipeline);

        for (int i = 0; i < 2; ++i)
        {
            const VkFilter filter = i ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            VkSamplerCreateInfo samplerInfo =
            {
                .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter = filter,
                .minFilter = filter,
                .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .maxLod = 0.0f,
            };
            vkCreateSampler(device(), &samplerInfo, nullptr, &m_samplers[i]);
        }
    }

    void destroyShown(Shown& shown)
    {
        if (shown.sets[0])
            vkFreeDescriptorSets(device(), m_descriptorPool, 2, shown.sets);
        if (shown.view)
            vkDestroyImageView(device(), shown.view, nullptr);
        if (shown.image)
            m_allocator->destroyImage(shown.image);
        shown = Shown();
    }

    void retire(Shown& shown)
    {
        if (shown)
            m_retired.push_back(std::move(shown));
        shown = Shown();
    }

    void collectRetired(bool all)
    {
        while (!m_retired.empty() && (all || m_frame >= 4))
        {
            // The deque stores the frame the texture was retired on the Shown
            // only indirectly: drop after a few presents by counting depth.
            if (!all && m_retired.size() < 4)
                break;
            destroyShown(m_retired.front());
            m_retired.pop_front();
        }
    }

    void releaseSource(SourceHold& hold)
    {
        if (hold.bakedView)
            vkDestroyImageView(device(), hold.bakedView, nullptr);
        if (hold.bakedImage)
            m_allocator->destroyImage(hold.bakedImage);
        if (hold.codeView)
            vkDestroyImageView(device(), hold.codeView, nullptr);
        if (hold.decoderView)
            vkDestroyImageView(device(), hold.decoderView, nullptr);
        if (hold.image)
            m_allocator->destroyImage(hold.image);
        hold = SourceHold();
    }

    bool ensureBakePipeline()
    {
        if (m_bakePipeline)
            return true;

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
                ivec2 size = textureSize(src, 0);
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
            printLine(Print::Error, "sRGB bake compile failed:\n{}", shader.log);
            return false;
        }
        VkShaderModule module = Compiler::createShaderModule(device(), shader);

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
        vkCreateDescriptorSetLayout(device(), &setInfo, nullptr, &m_bakeSetLayout);

        VkPipelineLayoutCreateInfo layoutInfo =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &m_bakeSetLayout,
        };
        vkCreatePipelineLayout(device(), &layoutInfo, nullptr, &m_bakeLayout);

        VkComputePipelineCreateInfo pipeInfo =
        {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" },
            .layout = m_bakeLayout,
        };
        vkCreateComputePipelines(device(), VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_bakePipeline);
        vkDestroyShaderModule(device(), module, nullptr);

        VkDescriptorPoolSize sizes[2] =
        {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
        };
        VkDescriptorPoolCreateInfo poolInfo =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 1,
            .poolSizeCount = 2,
            .pPoolSizes = sizes,
        };
        vkCreateDescriptorPool(device(), &poolInfo, nullptr, &m_bakePool);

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
        vkCreateSampler(device(), &samplerInfo, nullptr, &m_bakeSampler);
        return m_bakePipeline != VK_NULL_HANDLE;
    }

    // An sRGB block stores codes. HDR and other linear sources have no codes
    // of their own, so write the linear sample through the sRGB OETF first.
    bool ensureBakedCodes()
    {
        if (m_source.bakedView)
            return true;
        if (!m_source.decoderView || !ensureBakePipeline())
            return false;

        const u32 width = m_source.info.width;
        const u32 height = m_source.info.height;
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
        m_source.bakedImage = m_allocator->createImage(imageInfo, MemoryUsage::GpuOnly);
        if (!m_source.bakedImage)
            return false;

        VkImageViewCreateInfo viewInfo =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = m_source.bakedImage.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        if (vkCreateImageView(device(), &viewInfo, nullptr, &m_source.bakedView) != VK_SUCCESS)
            return false;

        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo allocInfo =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_bakePool,
            .descriptorSetCount = 1,
            .pSetLayouts = &m_bakeSetLayout,
        };
        vkAllocateDescriptorSets(device(), &allocInfo, &set);

        VkDescriptorImageInfo srcInfo =
        {
            .sampler = m_bakeSampler,
            .imageView = m_source.decoderView,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        VkDescriptorImageInfo dstInfo =
        {
            .imageView = m_source.bakedView,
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
        vkUpdateDescriptorSets(device(), 2, writes, 0, nullptr);

        VkCommandBufferAllocateInfo cmdInfo =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = commandPool(),
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(device(), &cmdInfo, &cmd);
        VkCommandBufferBeginInfo beginInfo =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        vkBeginCommandBuffer(cmd, &beginInfo);

        auto barrier = [&] (VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst)
        {
            VkImageMemoryBarrier imageBarrier =
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = src,
                .dstAccessMask = dst,
                .oldLayout = from,
                .newLayout = to,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_source.bakedImage.image,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                0, 0, nullptr, 0, nullptr, 1, &imageBarrier);
        };
        barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bakePipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bakeLayout, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);

        barrier(VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        vkEndCommandBuffer(cmd);

        VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
        vkQueueSubmit(graphicsQueue(), 1, &submit, VK_NULL_HANDLE);
        vkQueueWaitIdle(graphicsQueue());
        vkFreeDescriptorSets(device(), m_bakePool, 1, &set);
        vkFreeCommandBuffers(device(), commandPool(), 1, &cmd);
        return true;
    }

    void request(size_t index)
    {
        if (m_args.files.empty())
            return;

        m_index = index % m_args.files.size();
        const std::string& filename = m_args.files[m_index];
        ++m_generation;
        if (m_compressHandle && m_compressor)
            m_compressor->cancel(m_compressHandle);
        m_compressHandle = 0;
        if (m_wanted)
            m_decoder->cancel(m_wanted);

        vkQueueWaitIdle(graphicsQueue());

        std::unique_ptr<filesystem::File> file;
        try
        {
            file = std::make_unique<filesystem::File>(filename);
        }
        catch (const std::exception& e)
        {
            printLine(Print::Error, "{}: {}", filename, e.what());
            return;
        }

        const size_t requested = m_index;
        TextureDecoder::Texture texture = m_decoder->decode(*file, filename,
            [this, filename, requested] (const TextureResult& result)
            {
                onDecoded(filename, requested, result);
            });
        if (!texture)
        {
            printLine("{}: header failed ({})", filename, texture.error);
            m_wanted = 0;
            return;
        }
        m_wanted = texture.handle;
        m_files[texture.handle] = std::move(file);
    }

    void selectInitialFormat(const TextureInfo& info)
    {
        if (m_formatChosen || m_formats.empty())
            return;
        m_formatChosen = true;
        const VkFormat want = chooseFormat(m_args.format, info);
        for (size_t i = 0; i < m_formats.size(); ++i)
        {
            if (m_formats[i] == want)
            {
                m_formatIndex = i;
                return;
            }
        }
    }

    void compressCurrent()
    {
        if (!m_source.image || m_formats.empty() || !m_compressor)
            return;

        const VkFormat format = m_formats[m_formatIndex];
        // sRGB blocks store codes. Use the file's codes when it has them, and
        // encode linear light (HDR) to codes otherwise. Anything else stores
        // the linear sample directly.
        VkImageView sample = m_source.decoderView;
        bool codes = false;
        if (isSrgbFormat(format))
        {
            if (m_source.codeView)
            {
                sample = m_source.codeView;
                codes = true;
            }
            else if (ensureBakedCodes())
            {
                sample = m_source.bakedView;
                codes = true;
            }
        }
        const u64 generation = ++m_generation;
        if (m_compressHandle)
            m_compressor->cancel(m_compressHandle);

        CompressRequest request;
        request.format = format;
        request.effort = m_fast ? CompressEffort::Fast : CompressEffort::High;
        request.width = m_source.info.width;
        request.height = m_source.info.height;
        request.source = codes && m_source.bakedView == sample ? m_source.bakedImage.image : m_source.image.image;
        request.sourceView = sample;
        request.sourceLinear = !codes;

        CompressResult queued = m_compressor->compress(request,
            [this, generation, tonemap = m_source.info.needs_tonemap && !codes] (const CompressResult& compressed)
            {
                if (generation != m_generation)
                {
                    if (compressed.view)
                        vkDestroyImageView(device(), compressed.view, nullptr);
                    if (compressed.image)
                        m_allocator->destroyImage(compressed.image);
                    return;
                }
                onCompressed(compressed, tonemap);
            });
        m_compressHandle = queued.handle;
    }

    void stepFormat(int delta)
    {
        if (m_formats.empty() || !m_source.image)
            return;
        const int count = int(m_formats.size());
        int index = int(m_formatIndex) + delta;
        index %= count;
        if (index < 0)
            index += count;
        m_formatIndex = size_t(index);
        m_formatChosen = true;
        compressCurrent();
    }

    void onDecoded(const std::string& filename, size_t index, const TextureResult& result)
    {
        m_files.erase(result.handle);
        if (index != m_index || result.handle != m_wanted)
        {
            if (result.image)
                m_allocator->destroyImage(result.image);
            return;
        }
        m_wanted = 0;

        if (result.status != TextureStatus::Ready)
        {
            printLine("{}: decode {} ({})", filename, getString(result.status), result.error);
            if (result.image)
                m_allocator->destroyImage(result.image);
            return;
        }

        VkImageView decoderView = createTextureView(device(), result.image, result.info);
        if (!decoderView)
        {
            printLine("{}: could not create a texture view", filename);
            m_allocator->destroyImage(result.image);
            return;
        }

        VkImageView codeView = VK_NULL_HANDLE;
        if (result.info.image_format != result.info.format)
        {
            codeView = createSampleView(device(), result.image.image, result.info.image_format);
            if (!codeView)
            {
                printLine("{}: could not create a view of the stored format", filename);
                vkDestroyImageView(device(), decoderView, nullptr);
                m_allocator->destroyImage(result.image);
                return;
            }
        }

        releaseSource(m_source);
        m_source.image = result.image;
        m_source.decoderView = decoderView;
        m_source.codeView = codeView;
        m_source.info = result.info;
        m_source.name = filename;

        selectInitialFormat(result.info);
        compressCurrent();
    }

    void onCompressed(const CompressResult& result, bool tonemap)
    {
        m_compressHandle = 0;

        if (result.status != TextureStatus::Ready)
        {
            printLine("{}: compress {} ({})", m_source.name, getString(result.status), result.error);
            if (result.view)
                vkDestroyImageView(device(), result.view, nullptr);
            if (result.image)
                m_allocator->destroyImage(result.image);
            return;
        }

        const char* effort = m_fast ? "fast" : "high";
        std::string format = std::string(getString(result.format));
        if (result.format != result.requested)
            format += fmt::format(" (asked {})", getString(result.requested));

        printLine("{}  {} x {}  {}  {}  {:.2f} ms",
            filesystem::removePath(m_source.name), result.width, result.height,
            format, effort, result.encode_ms);

        Shown shown;
        shown.image = result.image;
        shown.view = result.view;
        shown.width = result.width;
        shown.height = result.height;
        shown.tonemap = tonemap;

        VkDescriptorSetLayout layouts[2] = { m_setLayout, m_setLayout };
        VkDescriptorSetAllocateInfo allocInfo =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_descriptorPool,
            .descriptorSetCount = 2,
            .pSetLayouts = layouts,
        };
        vkAllocateDescriptorSets(device(), &allocInfo, shown.sets);
        for (int i = 0; i < 2; ++i)
        {
            VkDescriptorImageInfo imageInfo =
            {
                .sampler = m_samplers[i],
                .imageView = shown.view,
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            VkWriteDescriptorSet write =
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = shown.sets[i],
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfo,
            };
            vkUpdateDescriptorSets(device(), 1, &write, 0, nullptr);
        }

        retire(m_current);
        m_current = std::move(shown);
        setTitle(fmt::format("{}  {}  {:.2f} ms  {}",
            format, effort, result.encode_ms, filesystem::removePath(m_source.name)));
        invalidate();
    }

    void recordCommandBuffer(VkCommandBuffer cmd, u32 imageIndex, VkExtent2D extent)
    {
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo beginInfo =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        vkBeginCommandBuffer(cmd, &beginInfo);
        swapchain().transitionImageToColorAttachment(cmd, imageIndex);

        VkRenderingAttachmentInfo colorAttachment =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = swapchain().getImageView(imageIndex),
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue = { .color = {{ 0.05f, 0.05f, 0.05f, 1.0f }} },
        };
        VkRenderingInfo renderingInfo =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea = { .extent = extent },
            .layerCount = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments = &colorAttachment,
        };
        vkCmdBeginRendering(cmd, &renderingInfo);

        if (m_current && m_pipeline)
        {
            VkViewport viewport = { 0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f };
            VkRect2D scissor = { { 0, 0 }, extent };
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);

            const float ww = float(extent.width);
            const float wh = float(extent.height);
            const float iw = float(m_current.width);
            const float ih = float(m_current.height);
            const float scale = std::min({ ww / iw, wh / ih, 1.0f });
            const float w = 2.0f * iw * scale / ww;
            const float h = 2.0f * ih * scale / wh;

            Push push = {};
            push.rect[0] = -w * 0.5f;
            push.rect[1] = -h * 0.5f;
            push.rect[2] = w;
            push.rect[3] = h;
            // HDR swapchain encodes scene values as PQ/HLG. Reinhard is the
            // fallback for a display that only offered SDR.
            const bool hdrSurface = isHDR(swapchain().getSurfaceFormat());
            push.tonemap = m_current.tonemap && !hdrSurface ? 1 : 0;
            push.encode = 0;

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 1,
                &m_current.sets[m_filter], 0, nullptr);
            vkCmdPushConstants(cmd, m_pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                0, sizeof(Push), &push);
            vkCmdDraw(cmd, 4, 1, 0, 0);
        }

        vkCmdEndRendering(cmd);
        swapchain().transitionImageToPresent(cmd, imageIndex);
        vkEndCommandBuffer(cmd);
    }

public:
    CompressWindow(VulkanContext& context, const Args& args, const VulkanDeviceConfig& config)
        : VulkanWindow(context, 1280, 800, 0, &config)
        , m_args(args)
        , m_fast(args.fast)
    {
    }

    ~CompressWindow()
    {
        if (device() == VK_NULL_HANDLE)
            return;

        m_compressor.reset();
        m_decoder.reset();
        vkDeviceWaitIdle(device());

        releaseSource(m_source);

        retire(m_current);
        while (!m_retired.empty())
        {
            destroyShown(m_retired.front());
            m_retired.pop_front();
        }

        for (VkSampler sampler : m_samplers)
            if (sampler)
                vkDestroySampler(device(), sampler, nullptr);
        if (m_bakeSampler)
            vkDestroySampler(device(), m_bakeSampler, nullptr);
        if (m_bakePipeline)
            vkDestroyPipeline(device(), m_bakePipeline, nullptr);
        if (m_bakeLayout)
            vkDestroyPipelineLayout(device(), m_bakeLayout, nullptr);
        if (m_bakePool)
            vkDestroyDescriptorPool(device(), m_bakePool, nullptr);
        if (m_bakeSetLayout)
            vkDestroyDescriptorSetLayout(device(), m_bakeSetLayout, nullptr);
        if (m_pipeline)
            vkDestroyPipeline(device(), m_pipeline, nullptr);
        if (m_pipelineLayout)
            vkDestroyPipelineLayout(device(), m_pipelineLayout, nullptr);
        if (m_descriptorPool)
            vkDestroyDescriptorPool(device(), m_descriptorPool, nullptr);
        if (m_setLayout)
            vkDestroyDescriptorSetLayout(device(), m_setLayout, nullptr);
        if (m_vertexShader)
            vkDestroyShaderModule(device(), m_vertexShader, nullptr);
        if (m_fragmentShader)
            vkDestroyShaderModule(device(), m_fragmentShader, nullptr);
        m_allocator.reset();
    }

    void onDeviceReady() override
    {
        m_allocator = std::make_unique<Allocator>(instance(), physicalDevice(), device(), VK_API_VERSION_1_3);

        auto wake = [this]
        {
            invalidate();
            requestFrameIn(0);
        };

        TextureDecoderConfig decoderConfig;
        decoderConfig.compute = !m_args.cpu;
        decoderConfig.wake = wake;
        m_decoder = std::make_unique<TextureDecoder>(context(), *m_allocator, decoderConfig);

        TextureCompressorConfig compressorConfig;
        compressorConfig.wake = wake;
        m_compressor = std::make_unique<TextureCompressor>(context(), *m_allocator, compressorConfig);

        createShaders();
        createPipeline();

        const VkSurfaceFormatKHR surface = swapchain().getSurfaceFormat();
        printLine("swapchain : {} | {} ({})", getString(surface.format), getString(surface.colorSpace),
            isHDR(surface) ? "HDR" : "SDR");
        printLine("effort    : {}", m_fast ? "fast" : "high");

        m_formats = m_compressor->supportedFormats();
        printLine("formats   : {}", m_formats.size());
        for (VkFormat format : m_formats)
            printLine("  {}", getString(format));
        printLine("");
        request(0);
    }

    void onFrame(const FrameInfo& info) override
    {
        MANGO_UNREFERENCED(info);
        if (!m_decoder || !m_compressor)
            return;

        m_decoder->process();
        m_compressor->process();
        if (m_decoder->pending())
            m_decoder->wait();
        if (m_compressor->pending())
            m_compressor->wait();

        auto frame = beginDraw();
        if (!frame)
            return;

        ++m_frame;
        collectRetired(false);

        const VkExtent2D extent = swapchainExtent();
        VkCommandBuffer cmd = commandBuffer(frame.imageIndex());
        recordCommandBuffer(cmd, frame.imageIndex(), extent);
        frame.submitAndPresent(graphicsQueue(), cmd);
    }

    void onKeyPress(Keycode code, u32 mask) override
    {
        MANGO_UNREFERENCED(mask);
        const size_t count = std::max<size_t>(m_args.files.size(), 1);
        switch (code)
        {
            case KEYCODE_ESC:
                requestQuit();
                break;
            case KEYCODE_F:
                toggleFullscreen();
                break;
            case KEYCODE_1:
                m_filter = 0;
                invalidate();
                break;
            case KEYCODE_2:
                m_filter = 1;
                invalidate();
                break;
            case KEYCODE_LEFT:
            case KEYCODE_UP:
                stepFormat(-1);
                break;
            case KEYCODE_RIGHT:
            case KEYCODE_DOWN:
                stepFormat(1);
                break;
            case KEYCODE_SPACE:
            case KEYCODE_R:
                compressCurrent();
                break;
            case KEYCODE_E:
                m_fast = !m_fast;
                compressCurrent();
                break;
            case KEYCODE_PAGE_UP:
                request(m_index + count - 1);
                break;
            case KEYCODE_PAGE_DOWN:
                request(m_index + 1);
                break;
            default:
                break;
        }
    }
};

int mangoMain(const mango::CommandLine& commands)
{
    Args args;
    commands.usage("[options] file [file ...]");
    commands.flag("--fast", "ASTC niepp 4x4; other formats use no refine (default)", [&] { args.fast = true; });
    commands.flag("--high", "ASTC arm at effort 0; other formats refine once", [&] { args.fast = false; });
    commands.flag("--validate", "enable Khronos validation layer", [&] { args.validate = true; });
    commands.flag("--cpu", "decode on the CPU path", [&] { args.cpu = true; });
    commands.option("--format", "auto, bc1, bc1a, bc3, bc4, bc5, bc6h, bc7, etc2, etc2a, eac, eacrg, astc4, astc5, astc6, astc8, astc10, astc12",
        [&] (std::string_view value) { args.format = std::string(value); });
    commands.positional([&] (std::string_view token) { args.files.emplace_back(token); });

    if (!commands.parse())
        return 1;
    if (args.files.empty())
    {
        printLine("usage: compress [--high] [--format name] file [file ...]");
        printLine("  keys: left/right = format, E = fast/high, space/R = recompress, page up/down = file");
        printLine("        1/2 = nearest/linear, F = fullscreen, Esc = quit");
        return 1;
    }

    std::vector<const char*> layers;
    if (args.validate)
        layers.push_back("VK_LAYER_KHRONOS_validation");

    InstanceExtensionProperties instanceExtensions;
    std::vector<const char*> extensions = vulkan::requiredSurfaceExtensions();
    if (instanceExtensions.contains(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
        extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);

    VkApplicationInfo applicationInfo =
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "compress",
        .applicationVersion = 1,
        .pEngineName = "mango",
        .engineVersion = 1,
        .apiVersion = VK_MAKE_VERSION(1, 3, 0),
    };

    bool sceneHdr = false;
    for (const std::string& filename : args.files)
        sceneHdr = sceneHdr || imageIsSceneHdr(filename);

    VulkanDeviceConfig deviceConfig;
    applyRecommendedSurfaceFormats(deviceConfig,
        sceneHdr ? SurfaceFormatIntent::HDR : SurfaceFormatIntent::SDR);

    Instance instance(applicationInfo, layers, extensions);
    VulkanContext context(instance);
    CompressWindow window(context, args, deviceConfig);
    window.setTitle("compress");

    EventLoopConfig config;
    config.mode = FrameMode::OnDemand;
    EventLoop loop;
    loop.attach(window, config);
    loop.run();
    return 0;
}
