/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/

// VMA pulls in platform headers (windows.h on Win32); keep them lean.
#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
#endif

#include <mango/vulkan/vulkan_api.hpp>

// This is the single translation unit that compiles the VMA implementation, unless
// the application compiles it (MANGO_VMA_IMPLEMENTATION OFF defines MANGO_VMA_EXTERNAL).
// With the Vulkan prototypes (the default) VMA binds to the entry points mango links
// against. Under VK_NO_PROTOTYPES (MANGO_VULKAN_HEADER naming volk.h or a similar
// loader header) VMA fetches its functions through the vkGetInstanceProcAddr and
// vkGetDeviceProcAddr that header declares; see the Allocator constructor.
#if !defined(MANGO_VMA_EXTERNAL) && defined(VK_NO_PROTOTYPES)
    #define VMA_STATIC_VULKAN_FUNCTIONS 0
    #define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#endif

// The implementation is a vendored third-party header; silence its (benign)
// warnings so a -Wall build of mango stays clean.
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wnullability-completeness"
    #pragma clang diagnostic ignored "-Wunused-variable"
    #pragma clang diagnostic ignored "-Wunused-parameter"
    #pragma clang diagnostic ignored "-Wmissing-field-initializers"
    #pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#elif defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wunused-variable"
    #pragma GCC diagnostic ignored "-Wunused-parameter"
    #pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    #pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif

#if !defined(MANGO_VMA_EXTERNAL)
    #define VMA_IMPLEMENTATION
#endif
#include <vk_mem_alloc.h>

#if defined(__clang__)
    #pragma clang diagnostic pop
#elif defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

#include <mango/vulkan/allocator.hpp>
#include <mango/vulkan/compiler.hpp>
#include <mango/core/print.hpp>

namespace mango::vulkan
{

    namespace
    {
        // All paths use VMA_MEMORY_USAGE_AUTO and let the host-access flags drive
        // whether the allocation lands in host-visible memory. This is the modern,
        // recommended VMA usage and lets it exploit ReBAR (device-local host-visible)
        // when present.
        VmaAllocationCreateInfo makeAllocationCreateInfo(MemoryUsage usage, bool mapped)
        {
            VmaAllocationCreateInfo info = {};
            info.usage = VMA_MEMORY_USAGE_AUTO;

            switch (usage)
            {
                case MemoryUsage::Upload:
                    info.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
                    break;
                case MemoryUsage::Readback:
                    info.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
                    break;
                case MemoryUsage::GpuOnly:
                case MemoryUsage::Auto:
                    break;
            }

            if (mapped)
            {
                // MAPPED_BIT requires a host-access flag; default to sequential write
                // for a GpuOnly/Auto request that nonetheless asked to be mapped.
                if (!(info.flags & (VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT)))
                {
                    info.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
                }

                info.flags |= VMA_ALLOCATION_CREATE_MAPPED_BIT;
            }

            return info;
        }

    } // namespace

    Allocator::Allocator(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device, u32 apiVersion)
        : m_device(device)
    {
        VmaAllocatorCreateInfo createInfo = {};
        createInfo.physicalDevice = physicalDevice;
        createInfo.device = device;
        createInfo.instance = instance;
        createInfo.vulkanApiVersion = apiVersion;
        // JPEG compute addresses coefficient buffers larger than maxStorageBufferRange
        // through vkGetBufferDeviceAddress. The device must have bufferDeviceAddress enabled.
        if (apiVersion >= VK_API_VERSION_1_2)
        {
            createInfo.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
        }

#if defined(VK_NO_PROTOTYPES)
        // VMA loads the rest of its functions from these two. With the application's
        // VMA (MANGO_VMA_IMPLEMENTATION OFF) that VMA must be compiled with
        // VMA_DYNAMIC_VULKAN_FUNCTIONS 1 for this; the adopting constructor has no such need.
        VmaVulkanFunctions functions = {};
        functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
        createInfo.pVulkanFunctions = &functions;
#endif

        VkResult result = vmaCreateAllocator(&createInfo, &m_allocator);
        if (result != VK_SUCCESS)
        {
            printLine(Print::Error, "vmaCreateAllocator: {}", getString(result));
            m_allocator = VK_NULL_HANDLE;
        }
    }

    Allocator::Allocator(VmaAllocator allocator, VkDevice device)
        : m_allocator(allocator)
        , m_device(device)
        , m_owner(false)
    {
    }

    Allocator::~Allocator()
    {
        if (m_owner && m_allocator != VK_NULL_HANDLE)
        {
            vmaDestroyAllocator(m_allocator);
            m_allocator = VK_NULL_HANDLE;
        }
    }

    ImageAllocation Allocator::createImage(const VkImageCreateInfo& imageInfo, MemoryUsage usage)
    {
        ImageAllocation out;
        if (m_allocator == VK_NULL_HANDLE)
        {
            return out;
        }

        VmaAllocationCreateInfo allocInfo = makeAllocationCreateInfo(usage, false);

        VkResult result = vmaCreateImage(m_allocator, &imageInfo, &allocInfo,
                                         &out.image, &out.allocation, nullptr);
        if (result != VK_SUCCESS)
        {
            printLine(Print::Error, "vmaCreateImage: {}", getString(result));
            out = {};
        }

        return out;
    }

    BufferAllocation Allocator::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                             MemoryUsage memoryUsage, bool mapped)
    {
        BufferAllocation out;
        if (m_allocator == VK_NULL_HANDLE || size == 0)
        {
            return out;
        }

        VkBufferCreateInfo bufferInfo =
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };

        VmaAllocationCreateInfo allocInfo = makeAllocationCreateInfo(memoryUsage, mapped);

        VmaAllocationInfo allocationInfo = {};
        VkResult result = vmaCreateBuffer(m_allocator, &bufferInfo, &allocInfo,
                                          &out.buffer, &out.allocation, &allocationInfo);
        if (result != VK_SUCCESS)
        {
            printLine(Print::Error, "vmaCreateBuffer: {}", getString(result));
            out = {};
            return out;
        }

        if (mapped)
        {
            out.mapped = allocationInfo.pMappedData;
        }

        return out;
    }

    void Allocator::destroyImage(const ImageAllocation& image)
    {
        if (m_allocator != VK_NULL_HANDLE && image.image != VK_NULL_HANDLE)
        {
            vmaDestroyImage(m_allocator, image.image, image.allocation);
        }
    }

    void Allocator::destroyBuffer(const BufferAllocation& buffer)
    {
        if (m_allocator != VK_NULL_HANDLE && buffer.buffer != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(m_allocator, buffer.buffer, buffer.allocation);
        }
    }

    void* Allocator::map(VmaAllocation allocation)
    {
        void* data = nullptr;
        if (m_allocator != VK_NULL_HANDLE && allocation != VK_NULL_HANDLE)
        {
            vmaMapMemory(m_allocator, allocation, &data);
        }
        return data;
    }

    void Allocator::unmap(VmaAllocation allocation)
    {
        if (m_allocator != VK_NULL_HANDLE && allocation != VK_NULL_HANDLE)
        {
            vmaUnmapMemory(m_allocator, allocation);
        }
    }

    void Allocator::flush(VmaAllocation allocation, VkDeviceSize offset, VkDeviceSize size)
    {
        if (m_allocator != VK_NULL_HANDLE && allocation != VK_NULL_HANDLE)
        {
            vmaFlushAllocation(m_allocator, allocation, offset, size);
        }
    }

    void Allocator::invalidate(VmaAllocation allocation, VkDeviceSize offset, VkDeviceSize size)
    {
        if (m_allocator != VK_NULL_HANDLE && allocation != VK_NULL_HANDLE)
        {
            vmaInvalidateAllocation(m_allocator, allocation, offset, size);
        }
    }

} // namespace mango::vulkan
