/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "shape.hpp"

#include <unordered_map>

#ifdef MANGO_HAS_HARFBUZZ
#include <hb.h>
#include <hb-ft.h>
#endif

namespace mango::font
{

    namespace
    {

        struct ShapeEntry
        {
            float height = 0.0f;
            Hinting hinting = Hinting::None;
            ShapedRun run;
        };

        struct U32Hash
        {
            using is_transparent = void;

            size_t operator () (std::u32string_view text) const noexcept
            {
                size_t hash = size_t(1469598103934665603ull);
                for (char32_t code : text)
                {
                    hash ^= size_t(code);
                    hash *= 1099511628211ull;
                }
                return hash;
            }

            size_t operator () (const std::u32string& text) const noexcept
            {
                return (*this)(std::u32string_view(text));
            }
        };

        struct U32Equal
        {
            using is_transparent = void;

            bool operator () (std::u32string_view a, std::u32string_view b) const noexcept
            {
                return a == b;
            }
        };

        using ShapeMap = std::unordered_map<std::u32string, ShapeEntry, U32Hash, U32Equal>;

        std::unordered_map<const Face*, ShapeMap> g_shape_cache;

        const ShapedRun* findCachedShape(const Face& face, std::u32string_view text)
        {
            const auto face_it = g_shape_cache.find(&face);
            if (face_it == g_shape_cache.end())
            {
                return nullptr;
            }

            const auto it = face_it->second.find(text);
            if (it == face_it->second.end())
            {
                return nullptr;
            }

            if (it->second.height != face.pixelHeight() || it->second.hinting != face.hinting())
            {
                return nullptr;
            }

            return &it->second.run;
        }

        void storeCachedShape(const Face& face, std::u32string_view text, const ShapedRun& run)
        {
            ShapeMap& map = g_shape_cache[&face];
            const auto it = map.find(text);
            if (it != map.end())
            {
                it->second.height = face.pixelHeight();
                it->second.hinting = face.hinting();
                it->second.run = run;
                return;
            }

            // Limit the number of distinct strings retained by dynamic HUDs.
            if (map.size() >= 1024)
                map.clear();

            ShapeEntry entry;
            entry.height = face.pixelHeight();
            entry.hinting = face.hinting();
            entry.run = run;
            map.emplace(text, std::move(entry));
        }

    } // namespace

    void discardShapeCache(const Face& face)
    {
        g_shape_cache.erase(&face);
    }

    bool textShapingEnabled()
    {
#ifdef MANGO_HAS_HARFBUZZ
        return true;
#else
        return false;
#endif
    }

    namespace
    {

        ShapedRun shapeTextFallback(const Face& face, std::u32string_view text)
        {
            ShapedRun run;
            if (text.empty())
            {
                return run;
            }

            run.glyphs.reserve(text.size());
            float pen_x = 0.0f;

            for (size_t i = 0; i < text.size(); ++i)
            {
                const u32 cp = u32(text[i]);
                const u32 next = (i + 1 < text.size()) ? u32(text[i + 1]) : 0;

                ShapedGlyph glyph;
                glyph.glyph_index = face.glyphIndex(cp);
                glyph.cluster = u32(i);
                glyph.x_advance = face.advancePixels(cp);
                if (next)
                {
                    glyph.x_advance += face.kerningPixels(cp, next);
                }

                run.glyphs.push_back(glyph);
                pen_x += glyph.x_advance;
            }

            run.width = pen_x;
            return run;
        }

#ifdef MANGO_HAS_HARFBUZZ

        ShapedRun shapeTextHarfbuzz(Face& face, std::u32string_view text)
        {
            ShapedRun run;
            if (text.empty())
            {
                return run;
            }

            face.syncHarfbuzzFont();
            hb_font_t* hb_font = face.harfbuzzFont();
            hb_buffer_t* buffer = face.shapingBuffer();
            if (!hb_font || !buffer)
            {
                return shapeTextFallback(face, text);
            }

            hb_buffer_clear_contents(buffer);
            hb_buffer_add_utf32(buffer, reinterpret_cast<const uint32_t*>(text.data()),
                int(text.size()), 0, int(text.size()));
            hb_buffer_guess_segment_properties(buffer);

            const hb_feature_t features[] =
            {
                { HB_TAG('l', 'i', 'g', 'a'), 1, 0, HB_FEATURE_GLOBAL_END },
                { HB_TAG('c', 'l', 'i', 'g'), 1, 0, HB_FEATURE_GLOBAL_END },
                { HB_TAG('k', 'e', 'r', 'n'), 1, 0, HB_FEATURE_GLOBAL_END },
            };

            hb_shape(hb_font, buffer, features, std::size(features));

            const unsigned count = hb_buffer_get_length(buffer);
            const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buffer, nullptr);
            const hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(buffer, nullptr);

            run.glyphs.reserve(count);
            float pen_x = 0.0f;

            for (unsigned i = 0; i < count; ++i)
            {
                ShapedGlyph glyph;
                glyph.glyph_index = u32(info[i].codepoint);
                glyph.cluster = info[i].cluster;
                glyph.x_offset = float(pos[i].x_offset) / 64.0f;
                glyph.y_offset = float(pos[i].y_offset) / 64.0f;
                glyph.x_advance = float(pos[i].x_advance) / 64.0f;
                glyph.y_advance = float(pos[i].y_advance) / 64.0f;

                run.glyphs.push_back(glyph);
                pen_x += glyph.x_advance;
            }

            run.width = pen_x;
            return run;
        }

#endif

    } // namespace

    ShapedRun shapeText(const Face& face, std::u32string_view text)
    {
        if (!face || text.empty())
        {
            return {};
        }

        if (const ShapedRun* cached = findCachedShape(face, text))
        {
            return *cached;
        }

        ShapedRun run;
#ifdef MANGO_HAS_HARFBUZZ
        run = shapeTextHarfbuzz(const_cast<Face&>(face), text);
#else
        run = shapeTextFallback(face, text);
#endif
        storeCachedShape(face, text, run);
        return run;
    }

} // namespace mango::font
