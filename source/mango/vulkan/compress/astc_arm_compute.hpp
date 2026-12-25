/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <string>

#include <mango/core/configure.hpp>
#include <mango/vulkan/vulkan_api.hpp>
#include <mango/vulkan/allocator.hpp>
#include "../queue_submitter.hpp"

namespace mango::vulkan
{
    struct BlockBatch;

    using mango::u32;
    using mango::u64;
    using mango::u8;

    struct AstcArmComputeAvailability
    {
        bool supported = false;
        const char* reason = "not queried";
    };

    AstcArmComputeAvailability queryAstcArmCompute(VkPhysicalDevice physicalDevice);

    struct AstcArmComputeEncodeResult
    {
        bool success = false;
        std::string error;
    };

    class AstcArmCompute
    {
    public:
        static constexpr int kSizeCount = 14;

        AstcArmCompute() = default;
        ~AstcArmCompute();

        AstcArmCompute(const AstcArmCompute&) = delete;
        AstcArmCompute& operator=(const AstcArmCompute&) = delete;

        bool create(VkPhysicalDevice physical, VkDevice device,
                    QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error);
        void destroy();
        bool ready() const { return m_ready; }

        // block_w/block_h must be a valid ASTC 2D footprint.
        AstcArmComputeEncodeResult record(
            VkImageView src_view,
            u32 width, u32 height,
            int block_w, int block_h,
            int effort,
            BlockBatch& batch);

        static int sizeIndex(int block_w, int block_h);
        static void sizeDims(int index, int& block_w, int& block_h);

    private:
        static constexpr int kPassCount = 7;

        struct SizePipe
        {
            VkShaderModule shader[kPassCount] = {};
            VkPipeline pipeline[kPassCount] = {};
            u32 maxTop = 0;     // MAX_TOP baked into the shaders
            std::string defineKey; // ASTC_ARM_DEFINES fingerprint
        };

        VkPhysicalDevice m_physical = VK_NULL_HANDLE;
        VkDevice m_device = VK_NULL_HANDLE;
        QueueSubmitter* m_submitter = nullptr;
        VkCommandPool m_pool = VK_NULL_HANDLE;
        Allocator* m_allocator = nullptr;

        VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
        VkPipelineLayout m_pipeline_layout = VK_NULL_HANDLE;
        VkDescriptorPool m_desc_pool = VK_NULL_HANDLE;
        VkSampler m_sampler = VK_NULL_HANDLE;
        BufferAllocation m_tables;
        BufferAllocation m_scratch[7] {};
        VkDeviceSize m_tables_bytes = 0;
        VkDeviceSize m_max_storage_range = 0; // VkPhysicalDeviceLimits::maxStorageBufferRange
        SizePipe m_sizes[kSizeCount];
        bool m_ready = false;

        VkResult submitOneTime(const std::function<void(VkCommandBuffer)>& record) const;
        bool buildSize(int index, u32 ntop, std::string& error);
    };

} // namespace mango::vulkan
