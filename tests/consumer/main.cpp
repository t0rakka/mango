#include <cstdio>
#include <volk.h>
#include <mango/vulkan/texture_compressor.hpp>

// Links the codec library; a device is needed to run it, so it is only built here.
// The application loads Vulkan with volk before mango calls any Vulkan function.
static void encode_with_device(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family, VkInstance instance)
{
    if (volkInitialize() != VK_SUCCESS) {
        std::printf("mango_consumer: no Vulkan loader\n");
        return;
    }
    volkLoadInstance(instance);
    volkLoadDevice(device);

    mango::vulkan::Allocator allocator(instance, physical, device, VK_API_VERSION_1_1);
    mango::vulkan::TextureCompressor compressor(physical, device, queue, family, allocator);
    std::printf("encodable formats: %zu\n", compressor.encodeFormats().size());
}

int main(int argc, char** argv)
{
    if (argc > 1000) {
        encode_with_device(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, VK_NULL_HANDLE);
    }
    std::printf("mango_consumer: linked (%s)\n", argv[0]);
    return 0;
}
