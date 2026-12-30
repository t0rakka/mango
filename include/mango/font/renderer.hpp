/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <memory>
#include <string>
#include <string_view>

#include <mango/core/configure.hpp>
#include <mango/core/memory.hpp>
#include <mango/filesystem/file.hpp>
#include <mango/filesystem/path.hpp>
#include <mango/math/geometry.hpp>
#include <mango/math/math.hpp>
#include <mango/math/vector.hpp>

namespace mango::font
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

    // Shared layout, metrics, shaping and glyph queue. The graphics backend
    // provides the outline atlas and consumes the queue in encode().
    class TextRenderer : public NonCopyable
    {
    protected:
        struct Impl;
        std::unique_ptr<Impl> m_impl;

        TextRenderer();
        ~TextRenderer();

    public:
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

        // Phase A: queue text for this frame (CPU only).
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

    };

} // namespace mango::font
