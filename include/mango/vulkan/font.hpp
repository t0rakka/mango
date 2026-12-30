/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.

    Scanline Sweeper vector font rendering (Vulkan).
    https://rookandpossum.com/papers/scanline_sweeper_preprint.pdf

    FontRenderer is not thread-safe.

    Typical frame:
        renderer.beginFrame();
        auto cursor = renderer.cursorTopLeft(font, 8, 32, style);
        renderer.drawLine(cursor, font, "Hello", style);
        // Application owns its render target: bind it after creation/resize,
        // clear it, encode text into it, then resolve/present separately.
        renderer.bindTarget(targetView);
        renderer.encode(commandBuffer, { .imageView = targetView, .extent = extent, .frameIndex = frameIndex });
        // Multiple encode() calls per beginFrame() are supported (e.g. layered UI:
        // quads then fonts per window). Each encode uses a distinct upload slot.
        //
        // Keep one pixel height and hinting for a batch of draw() calls. Repeated
        // strings are shaped once and reused. One encode() per beginFrame() is enough
        // unless later text must composite above other draws.
*/
#pragma once

#include <mango/font/renderer.hpp>
#include <mango/vulkan/allocator.hpp>

namespace mango::vulkan
{

    using font::Font;
    using font::FontHinting;
    using font::TextStyle;
    using font::TextAlign;
    using font::TextOverflow;
    using font::ParagraphStyle;
    using font::TextMetrics;
    using font::TextCursor;

    struct EncodeTarget
    {
        VkImageView imageView = VK_NULL_HANDLE;
        VkExtent2D extent {};
        // Frames-in-flight slot (0 .. N-1), e.g. Swapchain::frameIndex() when presenting.
        u32 frameIndex = 0;
    };

    class FontRenderer : public font::TextRenderer
    {
    public:
        struct CreateInfo
        {
            VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
            VkDevice device = VK_NULL_HANDLE;
            VkQueue queue = VK_NULL_HANDLE;
            u32 queueFamily = 0;
            Allocator* allocator = nullptr;
            // Logical device must enable shaderStorageImageReadWithoutFormat and
            // shaderStorageImageWriteWithoutFormat (mango VulkanWindow does by default).
        };

        explicit FontRenderer(const CreateInfo& info);
        ~FontRenderer();

        // Sizes tile buffers for the target. Instance and index buffers grow in
        // encode() when a batch needs more room than the last reservation.
        void resize(VkExtent2D extent);

        // Bind the storage-image target. Call after creating or recreating the
        // render target (not from encode). Waits for the device by default so
        // in-flight encodes cannot see a torn descriptor write. Pass
        // waitDevice=false when the caller already knows no submitted work still
        // uses the previous binding (e.g. after its own fence wait). Resize and
        // atlas growth still wait internally — those paths are infrequent.
        void bindTarget(VkImageView imageView, bool waitDevice = true);

        // Phase B: composite queued text into target.
        // Target must be in VK_IMAGE_LAYOUT_GENERAL with storage usage. Any
        // storage-compatible image view format is supported (8-bit UNORM/sRGB,
        // fp16, etc.) when the logical device has shaderStorageImage*WithoutFormat.
        void encode(VkCommandBuffer commandBuffer, const EncodeTarget& target);

    private:
        struct Backend;
        Backend* backend();
    };

} // namespace mango::vulkan
