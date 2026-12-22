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

#include <string>
#include <string_view>

#include <mango/core/configure.hpp>
#include <mango/core/memory.hpp>
#include <mango/filesystem/file.hpp>
#include <mango/filesystem/path.hpp>
#include <mango/math/geometry.hpp>
#include <mango/math/math.hpp>
#include <mango/math/vector.hpp>
#include <mango/vulkan/allocator.hpp>

namespace mango::vulkan
{

    struct Font
    {
        u32 index = ~0u;
        u32 generation = 0;

        operator bool () const noexcept
        {
            return index != ~0u;
        }

        friend bool operator == (const Font& a, const Font& b) noexcept
        {
            return a.index == b.index && a.generation == b.generation;
        }

        friend bool operator != (const Font& a, const Font& b) noexcept
        {
            return !(a == b);
        }
    };

    // None: unhinted outlines, font-table layout metrics (smooth fractional zoom).
    // Light / Medium / Mono: grid-fitted outlines at integer ppem; FT layout metrics; not for animation.
    // Maps to FreeType FT_LOAD_TARGET_* (see face_freetype.cpp).
    enum class FontHinting
    {
        None,    // Smooth fractional scaling (default)
        Light,   // FT_LOAD_TARGET_LIGHT — softer, less grid snap
        Medium,  // FT_LOAD_TARGET_NORMAL — standard hinting
        Mono,    // FT_LOAD_TARGET_MONO — strong grid-fit (crispest stems)
    };

    struct TextStyle
    {
        // RGB: glyph color. A: coverage scale (0..1) for fading text in/out.
        math::float32x4 color { 1.0f, 1.0f, 1.0f, 1.0f };
        float lineSpacing = 1.0f;
        // 0 = use the size from setSize(); otherwise rasterize at this pixel height.
        float pixelHeight = 0.0f;
        // Boost sub-pixel stem coverage at small sizes. 0 = off, 1 = default.
        float stemDarkening = 1.0f;
        // None = smooth scale; hinted modes snap to integer ppem (not for animation).
        FontHinting hinting = FontHinting::None;
    };

    enum class TextAlign
    {
        Left,
        Center,
        Right,
    };

    enum class TextOverflow
    {
        Clip,
        Ellipsis,
    };

    struct ParagraphStyle : TextStyle
    {
        TextAlign align = TextAlign::Left;
        bool wordWrap = true;
        TextOverflow overflow = TextOverflow::Clip;
    };

    struct TextMetrics
    {
        float width = 0.0f;
        float height = 0.0f;
        u32 lineCount = 0;
        bool truncated = false;
    };

    // Baseline position for sequential text layout.
    struct TextCursor
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    struct EncodeTarget
    {
        VkImageView imageView = VK_NULL_HANDLE;
        VkExtent2D extent {};
        // Frames-in-flight slot (0 .. N-1), e.g. Swapchain::frameIndex() when presenting.
        u32 frameIndex = 0;
    };

    class FontRenderer : public NonCopyable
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

        Font load(const std::string& path);
        Font load(ConstMemory memory);
        Font load(const filesystem::File& file);
        Font load(const filesystem::Path& path, const std::string& filename);

        void unload(Font font);

        void setSize(Font font, float pixelHeight);
        float size(Font font) const;

        void warmup(Font font, std::string_view utf8);

        TextMetrics measure(Font font, std::string_view utf8, const TextStyle& style = {}) const;
        TextMetrics measureParagraph(Font font, const math::Rectangle& bounds,
                                     std::string_view utf8,
                                     const ParagraphStyle& style = {}) const;
        float textWidth(Font font, std::string_view utf8, const TextStyle& style = {}) const;
        // Byte length of the longest prefix of utf8 whose shaped width is <= maxWidth.
        // Returns utf8.size() when the whole string fits.
        size_t fitPrefix(Font font, std::string_view utf8, float maxWidth, const TextStyle& style = {}) const;
        float lineHeight(Font font, const TextStyle& style = {}) const;
        float ascender(Font font, const TextStyle& style = {}) const;
        float descender(Font font, const TextStyle& style = {}) const;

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

        // Phase A: queue text for this frame (CPU only, no VkCommandBuffer).
        void beginFrame();

        TextCursor cursor(Font font, float x, float baseline_y) const;
        TextCursor cursorTopLeft(Font font, float x, float top, const TextStyle& style = {}) const;

        void draw(Font font, float x, float y, std::string_view utf8, const TextStyle& style = {});
        void draw(TextCursor& cursor, Font font, std::string_view utf8, const TextStyle& style = {});
        void drawLine(TextCursor& cursor, Font font, std::string_view utf8, const TextStyle& style = {});
        void newline(TextCursor& cursor, Font font, const TextStyle& style = {});

        void drawParagraph(Font font, const math::Rectangle& bounds,
                           std::string_view utf8, const ParagraphStyle& style = {});
        void drawParagraph(TextCursor& cursor, Font font, float width,
                           std::string_view utf8, const ParagraphStyle& style = {});

        // Phase B: composite queued text into target.
        // Target must be in VK_IMAGE_LAYOUT_GENERAL with storage usage. Any
        // storage-compatible image view format is supported (8-bit UNORM/sRGB,
        // fp16, etc.) when the logical device has shaderStorageImage*WithoutFormat.
        void encode(VkCommandBuffer commandBuffer, const EncodeTarget& target);

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };

} // namespace mango::vulkan
