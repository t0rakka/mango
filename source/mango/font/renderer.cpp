/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "batch.hpp"

namespace mango::font
{
    TextRenderer::TextRenderer() = default;
    TextRenderer::~TextRenderer() = default;

    Font TextRenderer::load(ConstMemory memory)
    {
        const u32 index = m_impl->allocateFaceSlot();
        FaceSlot& slot = m_impl->faces[index];

        if (!slot.face.load(memory))
        {
            return {};
        }

        slot.used = true;
        slot.pixelHeight = 32.0f;
        slot.face.setPixelHeight(slot.pixelHeight);

        Font font = { .index = index, .generation = slot.generation };
        return font;
    }

    Font TextRenderer::load(const std::string& path)
    {
        filesystem::File file(path);
        return load(ConstMemory(file));
    }

    Font TextRenderer::load(const filesystem::File& file)
    {
        return load(ConstMemory(file));
    }

    Font TextRenderer::load(const filesystem::Path& path, const std::string& filename)
    {
        filesystem::File file(path, filename);
        return load(ConstMemory(file));
    }

    void TextRenderer::unload(Font font)
    {
        FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return;
        }

        m_impl->removeGlyphCacheForFace(font.index);
        slot->generation++;
        slot->used = false;
    }

    void TextRenderer::setSize(Font font, float pixelHeight)
    {
        FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return;
        }

        const float h = std::max(1.0f, pixelHeight);
        if (std::abs(slot->pixelHeight - h) < 1e-4f)
        {
            return;
        }

        slot->pixelHeight = h;
        slot->face.setPixelHeight(h);
    }

    float TextRenderer::size(Font font) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        return slot ? slot->pixelHeight : 0.0f;
    }

    float TextRenderer::lineHeight(Font font, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return 0.0f;
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        float height = 0.0f;
        m_impl->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            height = face.lineHeightPixels() * style.lineSpacing;
        });
        return height;
    }

    float TextRenderer::ascender(Font font, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return 0.0f;
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        float asc = 0.0f;
        m_impl->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            asc = face.ascenderPixels();
        });
        return asc;
    }

    float TextRenderer::descender(Font font, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return 0.0f;
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        float desc = 0.0f;
        m_impl->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            desc = face.descenderPixels();
        });
        return desc;
    }

    void TextRenderer::warmup(Font font, std::string_view utf8)
    {
        FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return;
        }

        const std::u32string codepoints = utf32_from_utf8(utf8);
        m_impl->withFaceAtHeight(font.index, slot->pixelHeight, font::Hinting::None, [&](font::Face& face, float height)
        {
            const font::ShapedRun shaped = font::shapeText(face, codepoints);
            const bool by_glyph_index = font::textShapingEnabled();
            for (const font::ShapedGlyph& glyph : shaped.glyphs)
            {
                const u32 cache_id = by_glyph_index ? glyph.glyph_index
                    : (glyph.cluster < codepoints.size() ? u32(codepoints[glyph.cluster]) : glyph.glyph_index);
                m_impl->cacheGlyph(font.index, cache_id, height, font::Hinting::None, by_glyph_index);
            }
        });
    }

    TextMetrics TextRenderer::measure(Font font, std::string_view utf8, const TextStyle& style) const
    {
        TextMetrics metrics;
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return metrics;
        }

        metrics.width = m_impl->preparedRun(
            font.index, utf8, style.pixelHeight, toFontHinting(style.hinting)).width;
        metrics.height = lineHeight(font, style);
        metrics.lineCount = 1;
        return metrics;
    }

    TextMetrics TextRenderer::measureParagraph(Font font, const math::Rectangle& bounds,
                                       std::string_view utf8, const ParagraphStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return {};
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        const std::u32string codepoints = utf32_from_utf8(utf8);
        TextMetrics metrics;
        m_impl->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            metrics = font::layoutParagraph(face, bounds, codepoints, style).metrics;
        });
        return metrics;
    }

    float TextRenderer::textWidth(Font font, std::string_view utf8, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot || utf8.empty())
        {
            return 0.0f;
        }

        return m_impl->preparedRun(
            font.index, utf8, style.pixelHeight, toFontHinting(style.hinting)).width;
    }

    size_t TextRenderer::fitPrefix(Font font, std::string_view utf8, float maxWidth, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot || utf8.empty() || maxWidth <= 0.0f)
        {
            return 0;
        }

        const auto& run = m_impl->preparedRun(
            font.index, utf8, style.pixelHeight, toFontHinting(style.hinting));
        if (run.width <= maxWidth)
        {
            return utf8.size();
        }

        u32 end_cp = 0;
        for (size_t i = 0; i < run.clusters.size(); ++i)
        {
            if (run.clusters[i].advance_end > maxWidth)
            {
                break;
            }

            end_cp = (i + 1 < run.clusters.size()) ? run.clusters[i + 1].cluster : run.codepoint_count;
        }

        size_t bytes = 0;
        u32 seen = 0;
        while (bytes < utf8.size() && seen < end_cp)
        {
            const unsigned char lead = static_cast<unsigned char>(utf8[bytes]);
            bytes += lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
            ++seen;
        }

        return std::min(bytes, utf8.size());
    }

    void TextRenderer::beginFrame()
    {
        m_impl->pendingInstances.clear();
        m_impl->pendingRects.clear();
        m_impl->encodesInFrame = 0;
    }

    TextCursor TextRenderer::cursor(Font font, float x, float baseline_y) const
    {
        MANGO_UNREFERENCED(font);
        return TextCursor { x, baseline_y };
    }

    TextCursor TextRenderer::cursorTopLeft(Font font, float x, float top, const TextStyle& style) const
    {
        return TextCursor { x, top + ascender(font, style) };
    }

    void TextRenderer::draw(Font font, float x, float y, std::string_view utf8, const TextStyle& style)
    {
        FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return;
        }

        m_impl->queueGlyphsForLine(font.index, x, y, utf8, style.color, style.pixelHeight,
            style.stemDarkening, style.hinting);
    }

    void TextRenderer::draw(TextCursor& cursor, Font font, std::string_view utf8, const TextStyle& style)
    {
        draw(font, cursor.x, cursor.y, utf8, style);
    }

    void TextRenderer::newline(TextCursor& cursor, Font font, const TextStyle& style)
    {
        cursor.y += lineHeight(font, style);
    }

    void TextRenderer::drawLine(TextCursor& cursor, Font font, std::string_view utf8, const TextStyle& style)
    {
        draw(cursor, font, utf8, style);
        newline(cursor, font, style);
    }

    void TextRenderer::drawParagraph(Font font, const math::Rectangle& bounds,
                           std::string_view utf8, const ParagraphStyle& style)
    {
        FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return;
        }

        utf32_from_utf8(m_impl->utf32Scratch, utf8);
        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        m_impl->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float height)
        {
            const font::LayoutResult layout = font::layoutParagraph(face, bounds, m_impl->utf32Scratch, style);
            for (const font::LayoutLine& line : layout.lines)
            {
                m_impl->queueGlyphsForLayoutLine(font.index, line, style.color, height, style.stemDarkening, style.hinting);
            }
        });
    }

    void TextRenderer::drawParagraph(TextCursor& cursor, Font font, float width,
                             std::string_view utf8, const ParagraphStyle& style)
    {
        const float asc = ascender(font, style);
        const float top = cursor.y - asc;
        const float height = float(m_impl->targetHeight) - top;
        const math::Rectangle bounds(cursor.x, top, width, std::max(height, 0.0f));

        FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return;
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        utf32_from_utf8(m_impl->utf32Scratch, utf8);
        m_impl->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float pixelHeight)
        {
            const font::LayoutResult layout = font::layoutParagraph(face, bounds, m_impl->utf32Scratch, style);
            for (const font::LayoutLine& line : layout.lines)
            {
                m_impl->queueGlyphsForLayoutLine(font.index, line, style.color, pixelHeight, style.stemDarkening, style.hinting);
            }

            if (!layout.lines.empty())
            {
                cursor.y = layout.lines.back().glyphs[0].y + lineHeight(font, style);
            }
        });
    }

} // namespace mango::font
