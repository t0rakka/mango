/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#define MANGO_IMPLEMENT_MAIN
#include <mango/core/core.hpp>
#include <mango/math/math.hpp>
#include <mango/vulkan/vulkan.hpp>

using namespace mango;
using namespace mango::math;
using namespace mango::vulkan;

// Nine copies of one cube. Columns, left to right: one mip level, trilinear,
// anisotropic. Rows, top to bottom: far, mid, near, so the screen size changes
// with distance. Anisotropy is a sampler setting: the image needs the mip chain,
// and the device feature is enabled when the GPU has it.

static const char* g_vertex_shader = R"(#version 450
    layout(push_constant) uniform Push
    {
        layout(row_major) mat4 mvp;
    } pc;

    layout(location = 0) in vec3 inPosition;
    layout(location = 1) in vec2 inUv;
    layout(location = 0) out vec2 uv;

    void main()
    {
        gl_Position = vec4(inPosition, 1.0) * pc.mvp;
        uv = inUv;
    }
)";

static const char* g_fragment_shader = R"(#version 450
    layout(binding = 0) uniform sampler2D tex;
    layout(location = 0) in vec2 uv;
    layout(location = 0) out vec4 outColor;

    layout(push_constant) uniform Push
    {
        layout(row_major) mat4 mvp;
        int encode;
    } pc;

    vec3 srgbEncode(vec3 c)
    {
        c = clamp(c, 0.0, 1.0);
        return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c));
    }

    void main()
    {
        vec3 rgb = texture(tex, uv).rgb;
        if (pc.encode != 0)
            rgb = srgbEncode(rgb);
        outColor = vec4(rgb, 1.0);
    }
)";

namespace
{

    struct Vertex
    {
        float position[3];
        float uv[2];
    };

    struct Push
    {
        Matrix4x4 mvp;
        s32 encode = 0;
    };

    void addFace(std::vector<Vertex>& vertices, std::vector<u16>& indices,
                 float ax, float ay, float az,
                 float bx, float by, float bz,
                 float cx, float cy, float cz,
                 float dx, float dy, float dz)
    {
        const u16 base = u16(vertices.size());
        vertices.push_back({ { ax, ay, az }, { 0.0f, 1.0f } });
        vertices.push_back({ { bx, by, bz }, { 1.0f, 1.0f } });
        vertices.push_back({ { cx, cy, cz }, { 1.0f, 0.0f } });
        vertices.push_back({ { dx, dy, dz }, { 0.0f, 0.0f } });
        indices.insert(indices.end(), { u16(base), u16(base + 1), u16(base + 2), u16(base + 2), u16(base + 3), u16(base) });
    }

    void buildCube(std::vector<Vertex>& vertices, std::vector<u16>& indices)
    {
        const float n = -0.5f;
        const float p = 0.5f;
        addFace(vertices, indices, n, n, n,  p, n, n,  p, p, n,  n, p, n);
        addFace(vertices, indices, p, n, n,  p, n, p,  p, p, p,  p, p, n);
        addFace(vertices, indices, p, n, p,  n, n, p,  n, p, p,  p, p, p);
        addFace(vertices, indices, n, n, p,  n, n, n,  n, p, n,  n, p, p);
        addFace(vertices, indices, n, p, n,  p, p, n,  p, p, p,  n, p, p);
        addFace(vertices, indices, n, n, p,  p, n, p,  p, n, n,  n, n, n);
    }

} // namespace

class MipmapWindow : public VulkanWindow
{
    std::unique_ptr<Allocator> m_allocator;
    std::unique_ptr<TextureDecoder> m_decoder;
    std::string m_filename;

    ImageAllocation m_plain;
    ImageAllocation m_mips;
    VkImageView m_plain_view = VK_NULL_HANDLE;
    VkImageView m_mips_view = VK_NULL_HANDLE;
    u32 m_mip_levels = 1;
    int m_ready = 0;

    VkSampler m_samplers[3] {};
    VkDescriptorSet m_sets[3] {};
    VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;

    VkShaderModule m_vertex = VK_NULL_HANDLE;
    VkShaderModule m_fragment = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;

    VkBuffer m_vertices = VK_NULL_HANDLE;
    VkDeviceMemory m_vertex_memory = VK_NULL_HANDLE;
    VkBuffer m_indices = VK_NULL_HANDLE;
    VkDeviceMemory m_index_memory = VK_NULL_HANDLE;
    u32 m_index_count = 0;

    VkImage m_depth = VK_NULL_HANDLE;
    VkDeviceMemory m_depth_memory = VK_NULL_HANDLE;
    VkImageView m_depth_view = VK_NULL_HANDLE;
    VkFormat m_depth_format = VK_FORMAT_D32_SFLOAT;

    float m_max_anisotropy = 1.0f;
    bool m_anisotropy = false;
    u64 m_start = 0;

    void createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer, VkDeviceMemory& memory, const void* src)
    {
        VkBufferCreateInfo info =
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        vkCreateBuffer(device(), &info, nullptr, &buffer);
        VkMemoryRequirements requirements {};
        vkGetBufferMemoryRequirements(device(), buffer, &requirements);
        VkMemoryAllocateInfo alloc =
        {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = requirements.size,
            .memoryTypeIndex = findMemoryType(requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
        };
        vkAllocateMemory(device(), &alloc, nullptr, &memory);
        vkBindBufferMemory(device(), buffer, memory, 0);
        void* data = nullptr;
        vkMapMemory(device(), memory, 0, size, 0, &data);
        std::memcpy(data, src, size_t(size));
        vkUnmapMemory(device(), memory);
    }

    void createGeometry()
    {
        std::vector<Vertex> vertices;
        std::vector<u16> indices;
        buildCube(vertices, indices);
        m_index_count = u32(indices.size());
        createBuffer(vertices.size() * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, m_vertices, m_vertex_memory, vertices.data());
        createBuffer(indices.size() * sizeof(u16), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, m_indices, m_index_memory, indices.data());
    }

    void chooseDepthFormat()
    {
        const VkFormat candidates[] = { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT };
        for (VkFormat format : candidates)
        {
            VkFormatProperties properties {};
            vkGetPhysicalDeviceFormatProperties(physicalDevice(), format, &properties);
            if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            {
                m_depth_format = format;
                return;
            }
        }
    }

    void createDepth(VkExtent2D extent)
    {
        VkImageCreateInfo info =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = m_depth_format,
            .extent = { extent.width, extent.height, 1 },
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        vkCreateImage(device(), &info, nullptr, &m_depth);
        VkMemoryRequirements requirements {};
        vkGetImageMemoryRequirements(device(), m_depth, &requirements);
        VkMemoryAllocateInfo alloc =
        {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = requirements.size,
            .memoryTypeIndex = findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };
        vkAllocateMemory(device(), &alloc, nullptr, &m_depth_memory);
        vkBindImageMemory(device(), m_depth, m_depth_memory, 0);

        VkImageViewCreateInfo view =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = m_depth,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = m_depth_format,
            .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 },
        };
        vkCreateImageView(device(), &view, nullptr, &m_depth_view);
    }

    void destroyDepth()
    {
        if (m_depth_view)
            vkDestroyImageView(device(), m_depth_view, nullptr);
        if (m_depth)
            vkDestroyImage(device(), m_depth, nullptr);
        if (m_depth_memory)
            vkFreeMemory(device(), m_depth_memory, nullptr);
        m_depth_view = VK_NULL_HANDLE;
        m_depth = VK_NULL_HANDLE;
        m_depth_memory = VK_NULL_HANDLE;
    }

    void createSamplers()
    {
        VkPhysicalDeviceFeatures features {};
        vkGetPhysicalDeviceFeatures(physicalDevice(), &features);
        VkPhysicalDeviceProperties properties {};
        vkGetPhysicalDeviceProperties(physicalDevice(), &properties);
        m_anisotropy = features.samplerAnisotropy == VK_TRUE;
        m_max_anisotropy = std::min(16.0f, properties.limits.maxSamplerAnisotropy);

        const float lod = float(m_mip_levels);
        for (int i = 0; i < 3; ++i)
        {
            VkSamplerCreateInfo info =
            {
                .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter = VK_FILTER_LINEAR,
                .minFilter = VK_FILTER_LINEAR,
                .mipmapMode = i == 0 ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR,
                .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .anisotropyEnable = (i == 2 && m_anisotropy) ? VK_TRUE : VK_FALSE,
                .maxAnisotropy = (i == 2 && m_anisotropy) ? m_max_anisotropy : 1.0f,
                .maxLod = i == 0 ? 0.0f : lod,
            };
            vkCreateSampler(device(), &info, nullptr, &m_samplers[i]);
        }
    }

    void bindTextures()
    {
        VkDescriptorSetLayoutBinding binding =
        {
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        };
        VkDescriptorSetLayoutCreateInfo layout =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 1,
            .pBindings = &binding,
        };
        vkCreateDescriptorSetLayout(device(), &layout, nullptr, &m_set_layout);

        VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 };
        VkDescriptorPoolCreateInfo pool =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 3,
            .poolSizeCount = 1,
            .pPoolSizes = &size,
        };
        vkCreateDescriptorPool(device(), &pool, nullptr, &m_pool);

        VkDescriptorSetLayout layouts[3] = { m_set_layout, m_set_layout, m_set_layout };
        VkDescriptorSetAllocateInfo alloc =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_pool,
            .descriptorSetCount = 3,
            .pSetLayouts = layouts,
        };
        vkAllocateDescriptorSets(device(), &alloc, m_sets);

        VkImageView views[3] = { m_plain_view, m_mips_view, m_mips_view };
        for (int i = 0; i < 3; ++i)
        {
            VkDescriptorImageInfo image =
            {
                .sampler = m_samplers[i],
                .imageView = views[i],
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            VkWriteDescriptorSet write =
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_sets[i],
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &image,
            };
            vkUpdateDescriptorSets(device(), 1, &write, 0, nullptr);
        }
    }

    void createPipeline()
    {
        Compiler compiler;
        Shader vertex = compiler.compile(g_vertex_shader, ShaderStage::Vertex);
        Shader fragment = compiler.compile(g_fragment_shader, ShaderStage::Fragment);
        if (!vertex || !fragment)
        {
            printLine(Print::Error, "shader compile failed\n{}\n{}", vertex.log, fragment.log);
            return;
        }
        m_vertex = Compiler::createShaderModule(device(), vertex);
        m_fragment = Compiler::createShaderModule(device(), fragment);

        VkPushConstantRange range =
        {
            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            .offset = 0,
            .size = sizeof(Push),
        };
        VkPipelineLayoutCreateInfo layout =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &m_set_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &range,
        };
        vkCreatePipelineLayout(device(), &layout, nullptr, &m_layout);

        VkPipelineShaderStageCreateInfo stages[2] =
        {
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = m_vertex, .pName = "main" },
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = m_fragment, .pName = "main" },
        };
        VkVertexInputBindingDescription binding = { 0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX };
        VkVertexInputAttributeDescription attributes[2] =
        {
            { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position) },
            { 1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv) },
        };
        VkPipelineVertexInputStateCreateInfo vertex_input =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = 1,
            .pVertexBindingDescriptions = &binding,
            .vertexAttributeDescriptionCount = 2,
            .pVertexAttributeDescriptions = attributes,
        };
        VkPipelineInputAssemblyStateCreateInfo assembly =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
        VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamic =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = dynamics,
        };
        VkPipelineRasterizationStateCreateInfo raster =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_BACK_BIT,
            .frontFace = VK_FRONT_FACE_CLOCKWISE,
            .lineWidth = 1.0f,
        };
        VkPipelineMultisampleStateCreateInfo multisample =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        VkPipelineDepthStencilStateCreateInfo depth =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp = VK_COMPARE_OP_LESS,
        };
        VkPipelineColorBlendAttachmentState blend =
        {
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        VkPipelineColorBlendStateCreateInfo blending =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &blend,
        };
        VkFormat color = swapchain().getFormat();
        VkPipelineRenderingCreateInfo rendering =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount = 1,
            .pColorAttachmentFormats = &color,
            .depthAttachmentFormat = m_depth_format,
        };
        VkGraphicsPipelineCreateInfo info =
        {
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = &rendering,
            .stageCount = 2,
            .pStages = stages,
            .pVertexInputState = &vertex_input,
            .pInputAssemblyState = &assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &raster,
            .pMultisampleState = &multisample,
            .pDepthStencilState = &depth,
            .pColorBlendState = &blending,
            .pDynamicState = &dynamic,
            .layout = m_layout,
        };
        vkCreateGraphicsPipelines(device(), VK_NULL_HANDLE, 1, &info, nullptr, &m_pipeline);
    }

    void onReady(bool mipmaps, const TextureResult& result)
    {
        if (result.status != TextureStatus::Ready)
        {
            printLine(Print::Error, "decode failed: {}", result.error);
            return;
        }
        printLine("{}: {} x {}, {} levels, {}", mipmaps ? "mipmaps" : "base",
            result.info.width, result.info.height, result.info.levels, getString(result.info.format));
        if (!mipmaps)
        {
            m_plain = result.image;
            m_plain_view = createTextureView(device(), result.image, result.info);
        }
        else
        {
            m_mips = result.image;
            m_mips_view = createTextureView(device(), result.image, result.info);
            m_mip_levels = result.info.levels;
        }
        ++m_ready;
    }

    Matrix4x4 cubeMatrix(int column, int row, float time, float aspect) const
    {
        float xfov = 1.05f;
        float yfov = xfov;
        if (aspect > 1.0f)
            yfov /= aspect;
        else
            xfov *= aspect;

        // Top is a bit past the old far distance (15.6), bottom a bit inside
        // the old near distance (3.6). The middle splits those two screen sizes.
        const float distance[3] = { 18.0f, 5.0f, 2.9f };
        const float row_ndc[3] = { 0.78f, 0.28f, -0.42f };
        const float column_ndc[3] = { -0.58f, 0.0f, 0.58f };
        const float z = distance[row];
        const float x = column_ndc[column] * z * std::tan(xfov * 0.5f);
        const float y = row_ndc[row] * z * std::tan(yfov * 0.5f);

        Matrix4x4 model = Matrix4x4::scale(0.42f)
            * Matrix4x4::rotateXYZ(time * 0.35f, time * 0.45f, time * 0.10f)
            * Matrix4x4::translate(x, y, 0.0f);
        Matrix4x4 view = Matrix4x4::translate(0.0f, 0.0f, -z);
        return model * view * Matrix4x4::perspectiveVK(xfov, yfov, 0.1f, 50.0f);
    }

public:
    MipmapWindow(VulkanContext& context, const std::string& filename)
        : VulkanWindow(context, 1280, 720, 0)
        , m_filename(filename)
    {
        m_start = Time::us();
    }

    ~MipmapWindow()
    {
        if (device() == VK_NULL_HANDLE)
            return;
        m_decoder.reset();
        vkDeviceWaitIdle(device());
        if (m_plain_view)
            vkDestroyImageView(device(), m_plain_view, nullptr);
        if (m_mips_view)
            vkDestroyImageView(device(), m_mips_view, nullptr);
        if (m_plain)
            m_allocator->destroyImage(m_plain);
        if (m_mips)
            m_allocator->destroyImage(m_mips);
        for (VkSampler sampler : m_samplers)
            if (sampler)
                vkDestroySampler(device(), sampler, nullptr);
        if (m_pipeline)
            vkDestroyPipeline(device(), m_pipeline, nullptr);
        if (m_layout)
            vkDestroyPipelineLayout(device(), m_layout, nullptr);
        if (m_pool)
            vkDestroyDescriptorPool(device(), m_pool, nullptr);
        if (m_set_layout)
            vkDestroyDescriptorSetLayout(device(), m_set_layout, nullptr);
        if (m_vertex)
            vkDestroyShaderModule(device(), m_vertex, nullptr);
        if (m_fragment)
            vkDestroyShaderModule(device(), m_fragment, nullptr);
        if (m_vertices)
            vkDestroyBuffer(device(), m_vertices, nullptr);
        if (m_vertex_memory)
            vkFreeMemory(device(), m_vertex_memory, nullptr);
        if (m_indices)
            vkDestroyBuffer(device(), m_indices, nullptr);
        if (m_index_memory)
            vkFreeMemory(device(), m_index_memory, nullptr);
        destroyDepth();
    }

    void onDeviceReady() override
    {
        m_allocator = std::make_unique<Allocator>(instance(), physicalDevice(), device(), VK_API_VERSION_1_3);
        TextureDecoderConfig config;
        config.wake = [this] { invalidate(); requestFrameIn(0); };
        m_decoder = std::make_unique<TextureDecoder>(context(), *m_allocator, config);

        auto file = std::make_unique<filesystem::File>(m_filename);
        ConstMemory memory = *file;
        if (memory.size == 0)
        {
            printLine(Print::Error, "texture not found: {}", m_filename);
            printLine(Print::Error, "drop it at examples/vulkan/data/encounter.png, or pass a path");
            return;
        }

        m_decoder->decode(memory, m_filename, [this] (const TextureResult& result) { onReady(false, result); }, TextureMipmapMode::None);
        m_decoder->decode(memory, m_filename, [this] (const TextureResult& result) { onReady(true, result); }, TextureMipmapMode::Clamp);
        m_decoder->wait();

        if (m_ready != 2)
        {
            printLine(Print::Error, "both textures did not become ready");
            return;
        }

        createSamplers();
        bindTextures();
        createGeometry();
        chooseDepthFormat();
        createPipeline();

        printLine("left: no mipmaps");
        printLine("middle: {} mip levels, trilinear", m_mip_levels);
        if (m_anisotropy)
            printLine("right: same chain, anisotropy {:.0f}", m_max_anisotropy);
        else
            printLine("right: anisotropy is not supported; drawn as trilinear");
    }

    void onSwapchainResize(VkExtent2D extent) override
    {
        vkDeviceWaitIdle(device());
        destroyDepth();
        createDepth(extent);
    }

    void onFrame(const FrameInfo&) override
    {
        if (!m_pipeline || m_ready != 2)
            return;

        auto frame = beginDraw();
        if (!frame)
            return;

        const VkExtent2D extent = swapchainExtent();
        VkCommandBuffer cmd = commandBuffer(frame.imageIndex());
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        vkBeginCommandBuffer(cmd, &begin);
        swapchain().transitionImageToColorAttachment(cmd, frame.imageIndex());

        VkRenderingAttachmentInfo color =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = swapchain().getImageView(frame.imageIndex()),
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue = { .color = {{ 0.08f, 0.08f, 0.09f, 1.0f }} },
        };
        VkRenderingAttachmentInfo depth =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = m_depth_view,
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .clearValue = { .depthStencil = { 1.0f, 0 } },
        };
        VkRenderingInfo rendering =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea = { .extent = extent },
            .layerCount = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments = &color,
            .pDepthAttachment = &depth,
        };
        vkCmdBeginRendering(cmd, &rendering);

        VkViewport viewport = { 0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f };
        VkRect2D scissor = { { 0, 0 }, extent };
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
        VkBuffer buffers[] = { m_vertices };
        VkDeviceSize offsets[] = { 0 };
        vkCmdBindVertexBuffers(cmd, 0, 1, buffers, offsets);
        vkCmdBindIndexBuffer(cmd, m_indices, 0, VK_INDEX_TYPE_UINT16);

        const float time = float(Time::us() - m_start) / 1.0e6f;
        const float aspect = float(extent.width) / float(std::max(1u, extent.height));
        const bool encode = getString(swapchain().getFormat()).find("SRGB") == std::string_view::npos;
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                Push push;
                push.mvp = cubeMatrix(column, row, time, aspect);
                push.encode = encode ? 1 : 0;
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &m_sets[column], 0, nullptr);
                vkCmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
                vkCmdDrawIndexed(cmd, m_index_count, 1, 0, 0, 0);
            }
        }

        vkCmdEndRendering(cmd);
        swapchain().transitionImageToPresent(cmd, frame.imageIndex());
        vkEndCommandBuffer(cmd);
        frame.submitAndPresent(graphicsQueue(), cmd);
    }

    void onKeyPress(Keycode code, u32) override
    {
        if (code == KEYCODE_ESC)
            requestQuit();
        else if (code == KEYCODE_F)
            toggleFullscreen();
    }
};

int mangoMain(const CommandLine& commands)
{
    std::string filename = "data/encounter.png";
    bool custom = false;
    bool validate = false;
    commands.usage("[image] [options]");
    commands.flag("--validate", "enable Khronos validation", [&] { validate = true; });
    commands.positional([&] (std::string_view value) { filename = value; custom = true; });
    if (!commands.parse())
        return 1;

    if (!custom && filesystem::getFileSize(filename) == 0 && filesystem::getFileSize("examples/vulkan/data/encounter.png") > 0)
        filename = "examples/vulkan/data/encounter.png";

    std::vector<const char*> layers;
    if (validate)
        layers.push_back("VK_LAYER_KHRONOS_validation");

    InstanceExtensionProperties extensions;
    std::vector<const char*> enabled = requiredSurfaceExtensions();
    if (extensions.contains(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
        enabled.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);

    VkApplicationInfo application =
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "mipmap",
        .applicationVersion = 1,
        .pEngineName = "mango",
        .engineVersion = 1,
        .apiVersion = VK_API_VERSION_1_3,
    };
    Instance instance(application, layers, enabled);
    VulkanContext context(instance);
    MipmapWindow window(context, filename);
    window.setTitle("mipmap: no mips | trilinear | anisotropic");

    EventLoopConfig config;
    config.mode = FrameMode::Continuous;
    config.waitForFrame = true;
    EventLoop loop;
    loop.attach(window, config);
    loop.run();
    return 0;
}
