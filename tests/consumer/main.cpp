#include <cstdio>
#include <mutex>
#include <volk.h>
#include <vk_mem_alloc.h>
#include <mango/vulkan/texture_compressor.hpp>

// Links the codec library; a device is needed to run it, so it is only built here.
// The application loads Vulkan with volk and owns the VmaAllocator mango allocates from.
static void encode_with_device(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family, VkInstance instance)
{
    if (volkInitialize() != VK_SUCCESS) {
        std::printf("mango_consumer: no Vulkan loader\n");
        return;
    }
    volkLoadInstance(instance);
    volkLoadDevice(device);

    VmaVulkanFunctions functions = {};
    functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo create_info = {};
    create_info.physicalDevice = physical;
    create_info.device = device;
    create_info.instance = instance;
    create_info.vulkanApiVersion = VK_API_VERSION_1_1;
    create_info.pVulkanFunctions = &functions;
    VmaAllocator vma = VK_NULL_HANDLE;
    if (vmaCreateAllocator(&create_info, &vma) != VK_SUCCESS) {
        std::printf("mango_consumer: vmaCreateAllocator failed\n");
        return;
    }

    {
        // The application's queue lock, held by mango only for each submit.
        std::mutex queue_mutex;
        mango::vulkan::TextureCompressorConfig config;
        config.submit = [&queue_mutex](VkQueue q, uint32_t count, const VkSubmitInfo* submits, VkFence fence)
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            return vkQueueSubmit(q, count, submits, fence);
        };

        mango::vulkan::Allocator allocator(vma, device);
        mango::vulkan::TextureCompressor compressor(physical, device, queue, family, allocator, config);
        std::printf("encodable formats: %zu\n", compressor.encodeFormats().size());
    }
    vmaDestroyAllocator(vma);
}

int main(int argc, char** argv)
{
    if (argc > 1000) {
        encode_with_device(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, VK_NULL_HANDLE);
    }
    std::printf("mango_consumer: linked (%s)\n", argv[0]);
    return 0;
}
