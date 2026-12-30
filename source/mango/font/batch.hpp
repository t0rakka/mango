/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <deque>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include <mango/core/print.hpp>
#include <mango/core/exception.hpp>
#include <mango/core/string.hpp>
#include <mango/math/math.hpp>

#include "font_internal.hpp"
#include "layout.hpp"
#include "shape.hpp"

namespace mango::font
{
    using math::float32x4;

    struct GlyphAtlasSlot
    {
        u32 contour_offset = 0;
        u32 contour_count = 0;
    };

    struct GpuGlyphInstance
    {
        float header[4] = {};
        float color[4] = {};
        float params0[4] = {};
        float params1[4] = {};
    };

    struct GlyphDrawParams
    {
        float screen_x = 0.0f;
        float screen_y = 0.0f;
        float em_window_x0 = 0.0f;
        float em_window_y0 = 0.0f;
        float em_per_pixel = 1.0f;
        u32 pixel_width = 1;
        u32 pixel_height = 1;
        float stem_darkening = 1.0f;
        float32x4 color { 1.0f, 1.0f, 1.0f, 1.0f };
    };

    struct GlyphRect
    {
        float x0 = 0.0f;
        float y0 = 0.0f;
        float x1 = 0.0f;
        float y1 = 0.0f;
    };

    struct CachedGlyph
    {
        font::GlyphGpuData cpu;
        GlyphAtlasSlot atlas;
    };

    struct FaceSlot
    {
        font::Face face;
        std::unordered_map<u64, CachedGlyph> glyphCache;
        float pixelHeight = 32.0f;
        u32 generation = 0;
        bool used = false;
    };

    // Geometry of one drawable glyph, relative to pen x = 0 and baseline y = 0.
    // Color and stem darkening are applied when the run is drawn.
    struct PreparedGlyph
    {
        GlyphAtlasSlot atlas;
        float screen_dx = 0.0f;
        float screen_dy = 0.0f;
        float em_window_x0 = 0.0f;
        float em_window_y0 = 0.0f;
        float em_per_pixel = 1.0f;
        u32 pixel_width = 1;
        u32 pixel_height = 1;
    };

    struct PreparedCluster
    {
        u32 cluster = 0;
        float advance_end = 0.0f;
    };

    struct PreparedRun
    {
        std::vector<PreparedGlyph> glyphs;
        std::vector<PreparedCluster> clusters;
        u32 codepoint_count = 0;
        float width = 0.0f;
    };

    struct PreparedKey
    {
        u32 face = 0;
        u32 height_bits = 0;
        u32 hinting = 0;
        std::string text;
    };

    struct PreparedKeyView
    {
        u32 face = 0;
        u32 height_bits = 0;
        u32 hinting = 0;
        std::string_view text;
    };

    struct PreparedHash
    {
        using is_transparent = void;
        static size_t mix(u32 face, u32 height_bits, u32 hinting, std::string_view text)
        {
            size_t hash = size_t(1469598103934665603ull);
            auto absorb = [&](u64 value)
            {
                hash ^= size_t(value);
                hash *= 1099511628211ull;
            };
            absorb(face);
            absorb(height_bits);
            absorb(hinting);
            for (unsigned char byte : text)
            {
                absorb(byte);
            }
            return hash;
        }
        size_t operator () (const PreparedKey& key) const noexcept
        {
            return mix(key.face, key.height_bits, key.hinting, key.text);
        }
        size_t operator () (const PreparedKeyView& key) const noexcept
        {
            return mix(key.face, key.height_bits, key.hinting, key.text);
        }
    };

    struct PreparedEqual
    {
        using is_transparent = void;
        bool operator () (const PreparedKey& a, const PreparedKey& b) const noexcept
        {
            return a.face == b.face && a.height_bits == b.height_bits &&
                a.hinting == b.hinting && a.text == b.text;
        }
        bool operator () (const PreparedKey& a, const PreparedKeyView& b) const noexcept
        {
            return a.face == b.face && a.height_bits == b.height_bits &&
                a.hinting == b.hinting && a.text == b.text;
        }
        bool operator () (const PreparedKeyView& a, const PreparedKey& b) const noexcept
        {
            return (*this)(b, a);
        }
    };

    inline font::Hinting toFontHinting(FontHinting hinting)
    {
        switch (hinting)
        {
            case FontHinting::Light:  return font::Hinting::Light;
            case FontHinting::Medium: return font::Hinting::Medium;
            case FontHinting::Mono:   return font::Hinting::Mono;
            default:                  return font::Hinting::None;
        }
    }

    inline u64 glyphCacheKey(u32 id, Hinting hinting, float pixelHeight, bool by_glyph_index)
    {
        // Unhinted outlines are independent of size. Face identity is
        // implicit in the owning slot, leaving all 32 bits for the ID.
        const u64 ppem = hinting == Hinting::None ? 0 :
            u64(std::clamp(std::round(pixelHeight), 1.0f, 65535.0f));
        return id | (ppem << 32) | (u64(hinting) << 48) | (u64(by_glyph_index) << 56);
    }

    inline float effectivePixelHeight(const FaceSlot& slot, float stylePixelHeight)
    {
        return stylePixelHeight > 0.0f ? stylePixelHeight : slot.pixelHeight;
    }

    inline GlyphDrawParams makeGlyphDrawParams(float origin_x, float baseline_y,
                                               const CachedGlyph& cached,
                                               float pixel_scale, float em_per_pixel,
                                               float32x4 color, float stemDarkening)
    {
        const float float_left = origin_x + cached.cpu.bounds_min.x * pixel_scale;
        const float float_right = origin_x + cached.cpu.bounds_max.x * pixel_scale;
        const float float_top = baseline_y - cached.cpu.bounds_max.y * pixel_scale;
        const float float_bottom = baseline_y - cached.cpu.bounds_min.y * pixel_scale;
        // Keep float screen origins for subpixel pen alignment, but size the
        // raster window to the enclosing integer pixel rect so partial rows at
        // the top/left edges are not rejected by gid < 0 in the shader.
        const float bbox_left = std::floor(float_left);
        const float bbox_top = std::floor(float_top);
        const float bbox_right = std::ceil(float_right);
        const float bbox_bottom = std::ceil(float_bottom);
        GlyphDrawParams params;
        params.screen_x = float_left;
        params.screen_y = float_top;
        params.em_window_x0 = cached.cpu.bounds_min.x;
        params.em_window_y0 = (baseline_y - float_top - 1.0f) * em_per_pixel;
        params.em_per_pixel = em_per_pixel;
        params.pixel_width = std::max(1u, u32(bbox_right - bbox_left));
        params.pixel_height = std::max(1u, u32(bbox_bottom - bbox_top));
        params.color = color;
        params.stem_darkening = stemDarkening;
        return params;
    }

    struct TextRenderer::Impl
    {
        virtual ~Impl() = default;
        virtual GlyphAtlasSlot appendGlyphToAtlas(const GlyphGpuData& glyph) = 0;

        u32 encodesInFrame = 0;
        u32 targetHeight = 0;
        std::deque<FaceSlot> faces;
        std::unordered_map<PreparedKey, PreparedRun, PreparedHash, PreparedEqual> preparedRuns;
        std::vector<GpuGlyphInstance> pendingInstances;
        std::vector<GlyphRect> pendingRects;
        std::u32string utf32Scratch;

        FaceSlot* validateHandle(Font font)
        {
            if (!font || font.index >= faces.size())
            {
                return nullptr;
            }

            FaceSlot& slot = faces[font.index];
            if (!slot.used || slot.generation != font.generation)
            {
                return nullptr;
            }

            return &slot;
        }

        const FaceSlot* validateHandle(Font font) const
        {
            if (!font || font.index >= faces.size())
            {
                return nullptr;
            }

            const FaceSlot& slot = faces[font.index];
            if (!slot.used || slot.generation != font.generation)
            {
                return nullptr;
            }

            return &slot;
        }

        u32 allocateFaceSlot()
        {
            for (u32 i = 0; i < u32(faces.size()); ++i)
            {
                if (!faces[i].used)
                {
                    return i;
                }
            }

            faces.emplace_back();
            return u32(faces.size() - 1);
        }

        void removeGlyphCacheForFace(u32 faceIndex)
        {
            faces[faceIndex].glyphCache.clear();
            for (auto it = preparedRuns.begin(); it != preparedRuns.end(); )
            {
                if (it->first.face == faceIndex)
                {
                    it = preparedRuns.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }

        void withFaceAtHeight(u32 faceIndex, float pixelHeight, font::Hinting hinting, auto&& fn)
        {
            FaceSlot& slot = faces[faceIndex];
            const float height = effectivePixelHeight(slot, pixelHeight);
            const font::Hinting savedHinting = slot.face.hinting();
            const float saved = slot.pixelHeight;
            slot.face.setHinting(hinting);
            slot.face.setPixelHeight(height);
            fn(slot.face, height);
            slot.face.setHinting(savedHinting);
            slot.face.setPixelHeight(saved);
        }

        void cacheGlyph(u32 faceIndex, u32 id, float pixelHeight, font::Hinting hinting, bool by_glyph_index)
        {
            auto& glyphCache = faces[faceIndex].glyphCache;
            const u64 key = glyphCacheKey(id, hinting, pixelHeight, by_glyph_index);
            if (glyphCache.find(key) != glyphCache.end())
            {
                return;
            }

            FaceSlot& slot = faces[faceIndex];
            const float height = effectivePixelHeight(slot, pixelHeight);
            const font::Hinting savedHinting = slot.face.hinting();
            const float savedHeight = slot.pixelHeight;
            slot.face.setHinting(hinting);
            slot.face.setPixelHeight(height);

            CachedGlyph cached;
            cached.cpu = by_glyph_index
                ? slot.face.loadGpuGlyphByIndex(id)
                : slot.face.loadGpuGlyph(id);

            slot.face.setHinting(savedHinting);
            slot.face.setPixelHeight(savedHeight);

            if (!cached.cpu.curve_bytes.empty())
            {
                cached.atlas = appendGlyphToAtlas(cached.cpu);
            }

            glyphCache.emplace(key, std::move(cached));
        }

        const CachedGlyph& getCachedGlyph(u32 faceIndex, u32 id, float pixelHeight, font::Hinting hinting, bool by_glyph_index)
        {
            auto& glyphCache = faces[faceIndex].glyphCache;
            const u64 key = glyphCacheKey(id, hinting, pixelHeight, by_glyph_index);
            auto it = glyphCache.find(key);
            if (it == glyphCache.end())
            {
                cacheGlyph(faceIndex, id, pixelHeight, hinting, by_glyph_index);
                it = glyphCache.find(key);
            }
            return it->second;
        }

        const PreparedRun& preparedRun(u32 faceIndex, std::string_view utf8,
                                       float pixelHeight, font::Hinting hinting)
        {
            const float height = effectivePixelHeight(faces[faceIndex], pixelHeight);
            const PreparedKeyView view
            {
                faceIndex,
                std::bit_cast<u32>(height),
                u32(hinting),
                utf8,
            };

            auto found = preparedRuns.find(view);
            if (found != preparedRuns.end())
            {
                return found->second;
            }

            utf32_from_utf8(utf32Scratch, utf8);
            const std::u32string_view codepoints = utf32Scratch;

            PreparedRun run;
            withFaceAtHeight(faceIndex, height, hinting, [&](font::Face& face, float faceHeight)
            {
                const float pixel_scale = face.pixelScale();
                const float em_per_pixel = face.emPerPixel();
                const font::ShapedRun shaped = font::shapeText(face, codepoints);
                const bool by_glyph_index = font::textShapingEnabled();
                run.width = shaped.width;
                run.codepoint_count = u32(codepoints.size());
                run.clusters.reserve(shaped.glyphs.size());

                float pen_x = 0.0f;
                for (const font::ShapedGlyph& glyph : shaped.glyphs)
                {
                    const u32 cache_id = by_glyph_index ? glyph.glyph_index
                        : (glyph.cluster < codepoints.size() ? u32(codepoints[glyph.cluster]) : glyph.glyph_index);
                    const CachedGlyph& cached = getCachedGlyph(faceIndex, cache_id, faceHeight, hinting, by_glyph_index);

                    if (!cached.cpu.curve_bytes.empty())
                    {
                        const GlyphDrawParams params = makeGlyphDrawParams(
                            pen_x + glyph.x_offset, glyph.y_offset, cached, pixel_scale, em_per_pixel,
                            float32x4(1.0f, 1.0f, 1.0f, 1.0f), 1.0f);

                        PreparedGlyph prepared;
                        prepared.atlas = cached.atlas;
                        prepared.screen_dx = params.screen_x;
                        prepared.screen_dy = params.screen_y;
                        prepared.em_window_x0 = params.em_window_x0;
                        prepared.em_window_y0 = params.em_window_y0;
                        prepared.em_per_pixel = params.em_per_pixel;
                        prepared.pixel_width = params.pixel_width;
                        prepared.pixel_height = params.pixel_height;
                        run.glyphs.push_back(prepared);
                    }

                    pen_x += glyph.x_advance;
                    run.clusters.push_back({ glyph.cluster, pen_x });
                }
            });

            // Animated sizes and live counters generate unique keys every frame.
            // Queued instances already own all geometry needed for this frame.
            if (preparedRuns.size() >= 1024)
                preparedRuns.clear();

            PreparedKey key;
            key.face = faceIndex;
            key.height_bits = view.height_bits;
            key.hinting = view.hinting;
            key.text.assign(utf8);
            auto inserted = preparedRuns.emplace(std::move(key), std::move(run));
            return inserted.first->second;
        }

        void queueGlyphsForLine(u32 faceIndex, float pen_x, float baseline_y,
                                std::string_view utf8, float32x4 color, float pixelHeight,
                                float stemDarkening, FontHinting hinting)
        {
            if (utf8.empty())
            {
                return;
            }

            const PreparedRun& run = preparedRun(faceIndex, utf8, pixelHeight, toFontHinting(hinting));
            for (const PreparedGlyph& glyph : run.glyphs)
            {
                GlyphDrawParams params;
                params.screen_x = pen_x + glyph.screen_dx;
                params.screen_y = baseline_y + glyph.screen_dy;
                params.em_window_x0 = glyph.em_window_x0;
                params.em_window_y0 = glyph.em_window_y0;
                params.em_per_pixel = glyph.em_per_pixel;
                params.pixel_width = glyph.pixel_width;
                params.pixel_height = glyph.pixel_height;
                params.color = color;
                params.stem_darkening = stemDarkening;
                queueGlyph(glyph.atlas, params);
            }
        }

        void queueGlyph(const GlyphAtlasSlot& atlas, const GlyphDrawParams& params)
        {
            if (!atlas.contour_count)
            {
                return;
            }

            const u32 pixel_width = std::max(1u, params.pixel_width);
            const u32 pixel_height = std::max(1u, params.pixel_height);

            GpuGlyphInstance gpu {};
            gpu.header[0] = float(atlas.contour_offset);
            gpu.header[1] = float(atlas.contour_count);
            gpu.header[2] = params.stem_darkening;
            gpu.color[0] = params.color.x;
            gpu.color[1] = params.color.y;
            gpu.color[2] = params.color.z;
            gpu.color[3] = params.color.w;
            gpu.params0[0] = params.em_window_x0;
            gpu.params0[1] = params.em_window_y0;
            gpu.params0[2] = params.em_per_pixel;
            gpu.params0[3] = params.em_per_pixel;
            gpu.params1[0] = params.screen_x;
            gpu.params1[1] = params.screen_y;
            gpu.params1[2] = float(pixel_width);
            gpu.params1[3] = float(pixel_height);

            pendingInstances.push_back(gpu);
            // Match the shader's fractional window. Rounding the origin
            // down before adding the extent drops the last partial pixel
            // whenever that pixel starts a new Vulkan tile.
            pendingRects.push_back(
            {
                std::floor(params.screen_x),
                std::floor(params.screen_y),
                std::ceil(params.screen_x + float(pixel_width)),
                std::ceil(params.screen_y + float(pixel_height)),
            });
        }

        void queueGlyphsForLayoutLine(u32 faceIndex, const font::LayoutLine& line, float32x4 color,
                                      float pixelHeight, float stemDarkening, FontHinting hinting)
        {
            if (line.glyphs.empty())
            {
                return;
            }

            const font::Hinting fontHinting = toFontHinting(hinting);
            withFaceAtHeight(faceIndex, pixelHeight, fontHinting, [&](font::Face& face, float height)
            {
                const float pixel_scale = face.pixelScale();
                const float em_per_pixel = face.emPerPixel();

                for (const font::PositionedGlyph& pg : line.glyphs)
                {
                    const bool by_glyph_index = font::textShapingEnabled();
                    const u32 cache_id = by_glyph_index ? pg.glyph_index : pg.codepoint;
                    const CachedGlyph& cached = getCachedGlyph(faceIndex, cache_id, height, fontHinting, by_glyph_index);

                    if (cached.cpu.curve_bytes.empty())
                    {
                        continue;
                    }

                    queueGlyph(cached.atlas,
                        makeGlyphDrawParams(pg.x, pg.y, cached, pixel_scale, em_per_pixel, color, stemDarkening));
                }
            });
        }

    };

} // namespace mango::font
