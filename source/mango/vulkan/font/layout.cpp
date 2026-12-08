/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cmath>

#include "layout.hpp"
#include "shape.hpp"

namespace mango::font
{

    namespace
    {
        bool isWhitespace(char32_t cp)
        {
            return cp == ' ' || cp == '\t' || cp == '\r';
        }

        bool isBreakable(char32_t cp)
        {
            return isWhitespace(cp) || cp >= 0x3000;
        }

        float measureShapedWidth(const ShapedRun& run)
        {
            return run.width;
        }

        char32_t clusterCodepoint(std::u32string_view text, u32 cluster)
        {
            return cluster < text.size() ? text[cluster] : 0;
        }

        // One HarfBuzz run for the whole segment, then wrap on its advances.
        void layoutSegment(LayoutResult& result, const Face& face, std::u32string_view segment,
            float origin_x, float max_width, bool word_wrap, vulkan::TextAlign align,
            float line_height, float bottom, bool clip, bool& truncated,
            float& y, float& max_line_width)
        {
            if (segment.empty())
            {
                return;
            }

            const ShapedRun shaped = shapeText(face, segment);
            const u32 count = u32(shaped.glyphs.size());
            if (count == 0)
            {
                return;
            }

            struct Slice
            {
                u32 begin = 0;
                u32 end = 0;
                float width = 0.0f;
            };

            std::vector<Slice> slices;
            if (!word_wrap || max_width <= 0.0f)
            {
                slices.push_back({ 0, count, shaped.width });
            }
            else
            {
                u32 i = 0;
                while (i < count)
                {
                    while (i < count && isWhitespace(clusterCodepoint(segment, shaped.glyphs[i].cluster)))
                    {
                        const u32 cluster = shaped.glyphs[i].cluster;
                        while (i < count && shaped.glyphs[i].cluster == cluster)
                        {
                            ++i;
                        }
                    }

                    if (i >= count)
                    {
                        break;
                    }

                    const u32 line_begin = i;
                    float width = 0.0f;
                    u32 break_end = i;
                    float break_width = 0.0f;
                    bool overflow = false;

                    while (i < count)
                    {
                        const u32 cluster = shaped.glyphs[i].cluster;
                        u32 next = i;
                        float cluster_width = 0.0f;
                        while (next < count && shaped.glyphs[next].cluster == cluster)
                        {
                            cluster_width += shaped.glyphs[next].x_advance;
                            ++next;
                        }

                        if (i != line_begin && width + cluster_width > max_width)
                        {
                            overflow = true;
                            break;
                        }

                        width += cluster_width;
                        i = next;
                        if (isBreakable(clusterCodepoint(segment, cluster)))
                        {
                            break_end = i;
                            break_width = width;
                        }

                        if (width > max_width)
                        {
                            break;
                        }
                    }

                    u32 line_end = i;
                    float line_width = width;
                    if (overflow && break_end > line_begin)
                    {
                        line_end = break_end;
                        line_width = break_width;
                        i = break_end;
                    }

                    if (line_end > line_begin)
                    {
                        slices.push_back({ line_begin, line_end, line_width });
                    }
                }
            }

            for (const Slice& slice : slices)
            {
                if (clip && y > bottom)
                {
                    truncated = true;
                    return;
                }

                LayoutLine line;
                line.width = slice.width;
                line.glyphs.reserve(slice.end - slice.begin);

                float pen_x = origin_x;
                switch (align)
                {
                    case vulkan::TextAlign::Center:
                        pen_x = origin_x + (max_width - line.width) * 0.5f;
                        break;
                    case vulkan::TextAlign::Right:
                        pen_x = origin_x + max_width - line.width;
                        break;
                    case vulkan::TextAlign::Left:
                    default:
                        break;
                }

                float cursor_x = pen_x;
                for (u32 g = slice.begin; g < slice.end; ++g)
                {
                    const ShapedGlyph& glyph = shaped.glyphs[g];
                    PositionedGlyph pg;
                    pg.glyph_index = glyph.glyph_index;
                    pg.codepoint = u32(clusterCodepoint(segment, glyph.cluster));
                    pg.x = cursor_x + glyph.x_offset;
                    pg.y = y + glyph.y_offset;
                    line.glyphs.push_back(pg);
                    cursor_x += glyph.x_advance;
                }

                max_line_width = std::max(max_line_width, line.width);
                result.lines.push_back(std::move(line));
                y += line_height;
            }
        }

    } // namespace

    float measureTextWidth(const Face& face, const std::u32string& codepoints)
    {
        return measureShapedWidth(shapeText(face, codepoints));
    }

    LayoutResult layoutParagraph(const Face& face, const math::Rectangle& bounds,
                                 const std::u32string& codepoints,
                                 const vulkan::ParagraphStyle& style)
    {
        LayoutResult result;

        const float line_height = face.lineHeightPixels() * style.lineSpacing;
        float max_width = 0.0f;
        float y = bounds.position.y + face.ascenderPixels();
        const float bottom = bounds.position.y + bounds.size.y;
        const bool clip = style.overflow == vulkan::TextOverflow::Clip;
        bool truncated = false;

        size_t begin = 0;
        while (begin <= codepoints.size() && !truncated)
        {
            const size_t newline = codepoints.find(U'\n', begin);
            const size_t end = newline == std::u32string::npos ? codepoints.size() : newline;
            const std::u32string_view segment(codepoints.data() + begin, end - begin);
            layoutSegment(result, face, segment, bounds.position.x, bounds.size.x, style.wordWrap,
                style.align, line_height, bottom, clip, truncated, y, max_width);

            if (newline == std::u32string::npos)
            {
                break;
            }

            begin = newline + 1;
        }

        result.metrics.truncated = truncated;
        result.metrics.width = max_width;
        result.metrics.lineCount = u32(result.lines.size());
        result.metrics.height = result.lines.empty() ? 0.0f : (y - bounds.position.y - face.ascenderPixels() + line_height);
        return result;
    }

} // namespace mango::font
