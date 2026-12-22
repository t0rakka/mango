/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <deque>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include <mango/vulkan/font.hpp>
#include <mango/vulkan/allocator.hpp>
#include <mango/vulkan/compiler.hpp>
#include <mango/core/print.hpp>
#include <mango/core/exception.hpp>
#include <mango/core/string.hpp>
#include <mango/math/math.hpp>

#include "font_internal.hpp"
#include "layout.hpp"
#include "shape.hpp"
#include "shaders.hpp"

namespace mango::vulkan
{

    namespace
    {
        using namespace mango::math;

        static constexpr u32 kTileSize = 64;
        static constexpr u32 kMaxFramesInFlight = 4;
        // Multiple encode() calls per beginFrame() (e.g. UI window layers) each need a
        // distinct upload slot — otherwise later encodes clobber staging buffers that
        // earlier dispatches in the same command buffer will read at submit time.
        static constexpr u32 kMaxEncodesPerFrame = 16;
        static constexpr u32 kMaxBatchSlots = kMaxFramesInFlight * kMaxEncodesPerFrame;
        static constexpr VkDeviceSize kAtlasInitialBytes = 256 * 1024;
        // Starting reservation. encode() grows the instance and index buffers when
        // a batch needs more, so a dense grid is not capped at this count.
        static constexpr u32 kBatchGlyphFloor = 4096;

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

        struct GpuTileInfo
        {
            u32 glyph_start = 0;
            u32 glyph_count = 0;
        };

        struct BatchPushConstants
        {
            u32 tile_origin_x = 0;
            u32 tile_origin_y = 0;
            u32 tiles_x = 0;
            u32 tiles_y = 0;
            u32 tile_size = kTileSize;
            u32 workgroup_size = 8;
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

        struct GlyphTileRange
        {
            u32 tx0 = 0;
            u32 ty0 = 0;
            u32 tx1 = 0;
            u32 ty1 = 0;
        };

        struct TextBounds
        {
            u32 x0 = 0;
            u32 y0 = 0;
            u32 x1 = 0;
            u32 y1 = 0;

            bool empty() const
            {
                return x1 <= x0 || y1 <= y0;
            }
        };

        struct FaceSlot
        {
            font::Face face;
            float pixelHeight = 32.0f;
            u32 generation = 0;
            bool used = false;
        };

        struct CachedGlyph
        {
            font::GlyphGpuData cpu;
            GlyphAtlasSlot atlas;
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
                size_t hash = 1469598103934665603ull;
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

        static font::Hinting toFontHinting(FontHinting hinting)
        {
            switch (hinting)
            {
                case FontHinting::Light:  return font::Hinting::Light;
                case FontHinting::Medium: return font::Hinting::Medium;
                case FontHinting::Mono:   return font::Hinting::Mono;
                default:                  return font::Hinting::None;
            }
        }

        static u32 cacheKeyFaceIndex(u64 key)
        {
            if (key & (1ull << 63))
            {
                return u32((key >> 48) & 0xffff);
            }

            return u32(key >> 32);
        }

        static u64 glyphCacheKey(u32 faceIndex, u32 id, font::Hinting hinting, float pixelHeight, bool by_glyph_index)
        {
            u64 key;
            if (hinting != font::Hinting::None)
            {
                const u64 ppem = u64(std::min(65535.0f, std::round(std::max(1.0f, pixelHeight))));
                const u64 tier = (u64(hinting) << 16) | ppem;
                key = (1ull << 63) | (u64(faceIndex) << 48) | (tier << 32) | u64(id);
            }
            else
            {
                key = (u64(faceIndex) << 32) | u64(id);
            }

            if (by_glyph_index)
            {
                key |= (1ull << 62);
            }

            return key;
        }

        static float effectivePixelHeight(const FaceSlot& slot, float stylePixelHeight)
        {
            return stylePixelHeight > 0.0f ? stylePixelHeight : slot.pixelHeight;
        }

        static GlyphDrawParams makeGlyphDrawParams(float origin_x, float baseline_y,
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

    } // namespace

    struct FontRenderer::Impl
    {
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        u32 queueFamily = 0;
        Allocator* allocator = nullptr;

        VkExtent2D extent { 0, 0 };

        VkShaderModule computeShader = VK_NULL_HANDLE;

        VkDescriptorSetLayout targetDescriptorSetLayout = VK_NULL_HANDLE;
        VkDescriptorSetLayout batchDescriptorSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout computePipelineLayout = VK_NULL_HANDLE;
        VkPipeline computePipeline = VK_NULL_HANDLE;

        VkDescriptorPool targetDescriptorPool = VK_NULL_HANDLE;
        VkDescriptorPool batchDescriptorPool = VK_NULL_HANDLE;
        VkDescriptorSet targetDescriptorSet = VK_NULL_HANDLE;
        VkImageView boundTargetView = VK_NULL_HANDLE;
        VkDescriptorSet batchDescriptorSets[kMaxBatchSlots] = {};

        BufferAllocation atlasContours;
        BufferAllocation atlasCurves;
        VkDeviceSize atlasContourCapacity = 0;
        VkDeviceSize atlasCurveCapacity = 0;
        VkDeviceSize atlasContourBytes = 0;
        VkDeviceSize atlasCurveBytes = 0;
        u32 atlasContourCount = 0;
        u32 atlasCurveCount = 0;

        BufferAllocation instanceBuffers[kMaxBatchSlots];
        BufferAllocation tileBuffers[kMaxBatchSlots];
        BufferAllocation tileGlyphBuffers[kMaxBatchSlots];
        VkDeviceSize instanceBufferCapacity[kMaxBatchSlots] = {};
        VkDeviceSize tileBufferCapacity[kMaxBatchSlots] = {};
        VkDeviceSize tileGlyphBufferCapacity[kMaxBatchSlots] = {};
        static constexpr u32 kFramesInFlight = 2;
        u32 framesInFlight = kFramesInFlight;
        u32 batchSlotCount = kFramesInFlight * kMaxEncodesPerFrame;
        u32 encodesInFrame = 0;

        std::deque<FaceSlot> faces;
        std::unordered_map<u64, CachedGlyph> glyphCache;
        std::unordered_map<PreparedKey, PreparedRun, PreparedHash, PreparedEqual> preparedRuns;
        std::vector<GpuGlyphInstance> pendingInstances;
        std::vector<GlyphRect> pendingRects;
        std::u32string utf32Scratch;

        std::vector<GpuTileInfo> batchTileInfos;
        std::vector<u32> batchTileGlyphs;
        std::vector<u32> batchTileFill;
        std::vector<GlyphTileRange> glyphTileRanges;

        Impl(VkDevice dev, VkQueue q, u32 family, Allocator& alloc)
            : device(dev)
            , queue(q)
            , queueFamily(family)
            , allocator(&alloc)
            , framesInFlight(kFramesInFlight)
            , batchSlotCount(kFramesInFlight * kMaxEncodesPerFrame)
            , encodesInFrame(0)
        {
            createDescriptorSetLayouts();
            createPipelines();
        }

        ~Impl()
        {
            if (device == VK_NULL_HANDLE)
            {
                return;
            }

            vkDeviceWaitIdle(device);

            if (computePipeline)
            {
                vkDestroyPipeline(device, computePipeline, nullptr);
            }

            if (computePipelineLayout)
            {
                vkDestroyPipelineLayout(device, computePipelineLayout, nullptr);
            }

            if (batchDescriptorPool)
            {
                vkDestroyDescriptorPool(device, batchDescriptorPool, nullptr);
            }

            destroyAtlas();
            destroyBatchBuffers();

            if (targetDescriptorPool)
            {
                vkDestroyDescriptorPool(device, targetDescriptorPool, nullptr);
            }

            if (batchDescriptorSetLayout)
            {
                vkDestroyDescriptorSetLayout(device, batchDescriptorSetLayout, nullptr);
            }

            if (targetDescriptorSetLayout)
            {
                vkDestroyDescriptorSetLayout(device, targetDescriptorSetLayout, nullptr);
            }

            if (computeShader)
            {
                vkDestroyShaderModule(device, computeShader, nullptr);
            }
        }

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
            for (auto it = glyphCache.begin(); it != glyphCache.end(); )
            {
                if (cacheKeyFaceIndex(it->first) == faceIndex)
                {
                    it = glyphCache.erase(it);
                }
                else
                {
                    ++it;
                }
            }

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
            const u64 key = glyphCacheKey(faceIndex, id, hinting, pixelHeight, by_glyph_index);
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
            const u64 key = glyphCacheKey(faceIndex, id, hinting, pixelHeight, by_glyph_index);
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

            PreparedKey key;
            key.face = faceIndex;
            key.height_bits = view.height_bits;
            key.hinting = view.hinting;
            key.text.assign(utf8);
            auto inserted = preparedRuns.emplace(std::move(key), std::move(run));
            return inserted.first->second;
        }

        GlyphAtlasSlot appendGlyphToAtlas(const font::GlyphGpuData& glyph)
        {
            GlyphAtlasSlot slot;
            if (glyph.curve_bytes.empty())
            {
                return slot;
            }

            const u32 contour_count = u32(glyph.contours.size());
            const u32 curve_count = u32(glyph.curve_data.size() / 6);
            const u32 curve_index_base = atlasCurveCount;

            const VkDeviceSize contour_bytes = sizeof(font::GpuContourHeader) * contour_count;
            const VkDeviceSize curve_bytes = glyph.curve_bytes.size();

            ensureAtlasCapacity(atlasContourBytes + contour_bytes, atlasCurveBytes + curve_bytes);

            slot.contour_offset = atlasContourCount;
            slot.contour_count = contour_count;

            auto* contour_dst = reinterpret_cast<font::GpuContourHeader*>(
                static_cast<u8*>(atlasContours.mapped) + atlasContourBytes);

            for (u32 i = 0; i < contour_count; ++i)
            {
                contour_dst[i] = glyph.contours[i];
                contour_dst[i].curve_offset += curve_index_base;
            }

            std::memcpy(static_cast<u8*>(atlasCurves.mapped) + atlasCurveBytes,
                glyph.curve_bytes.data(), glyph.curve_bytes.size());

            atlasContourBytes += contour_bytes;
            atlasCurveBytes += curve_bytes;
            atlasContourCount += contour_count;
            atlasCurveCount += curve_count;

            return slot;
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
            pendingRects.push_back(
            {
                std::floor(params.screen_x),
                std::floor(params.screen_y),
                std::floor(params.screen_x) + float(pixel_width),
                std::floor(params.screen_y) + float(pixel_height),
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

        void resize(VkExtent2D newExtent)
        {
            if (newExtent.width == 0 || newExtent.height == 0)
            {
                return;
            }

            vkDeviceWaitIdle(device);
            extent = newExtent;
            boundTargetView = VK_NULL_HANDLE;
            reserveBatchBuffers(newExtent);
        }

        void bindTargetView(VkImageView imageView, bool waitDevice)
        {
            if (!imageView || !targetDescriptorSet)
            {
                return;
            }

            if (imageView == boundTargetView)
            {
                return;
            }

            if (waitDevice)
            {
                vkDeviceWaitIdle(device);
            }
            boundTargetView = imageView;
            writeTargetDescriptor(targetDescriptorSet, imageView);
        }

        void writeTargetDescriptor(VkDescriptorSet descriptorSet, VkImageView imageView)
        {
            if (!descriptorSet || !imageView)
            {
                return;
            }

            VkDescriptorImageInfo imageInfo = { VK_NULL_HANDLE, imageView, VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet write =
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descriptorSet,
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .pImageInfo = &imageInfo,
            };

            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        }

        static void batchCapacitiesForExtent(VkExtent2D extent,
            VkDeviceSize& instance_bytes, VkDeviceSize& tile_bytes, VkDeviceSize& index_bytes)
        {
            const u32 tiles_x = (extent.width + kTileSize - 1) / kTileSize;
            const u32 tiles_y = (extent.height + kTileSize - 1) / kTileSize;
            const u32 max_tiles = tiles_x * tiles_y;
            const u32 max_glyphs = kBatchGlyphFloor;
            const u32 max_indices = std::max(max_glyphs * 16u, max_tiles * 16u);

            instance_bytes = sizeof(GpuGlyphInstance) * max_glyphs;
            tile_bytes = sizeof(GpuTileInfo) * std::max(max_tiles, 1u);
            index_bytes = sizeof(u32) * max_indices;
        }

        void reserveBatchBuffers(VkExtent2D targetExtent)
        {
            VkDeviceSize instance_bytes = 0;
            VkDeviceSize tile_bytes = 0;
            VkDeviceSize index_bytes = 0;
            batchCapacitiesForExtent(targetExtent, instance_bytes, tile_bytes, index_bytes);

            for (u32 slot = 0; slot < batchSlotCount; ++slot)
            {
                ensureBatchBuffer(slot, instanceBuffers[slot], instanceBufferCapacity[slot], instance_bytes);
                ensureBatchBuffer(slot, tileBuffers[slot], tileBufferCapacity[slot], tile_bytes);
                ensureBatchBuffer(slot, tileGlyphBuffers[slot], tileGlyphBufferCapacity[slot], index_bytes);
            }
        }

        TextBounds computePendingBounds(VkExtent2D clip_extent) const
        {
            TextBounds bounds;
            if (pendingRects.empty() || clip_extent.width == 0 || clip_extent.height == 0)
            {
                return bounds;
            }

            float x0 = pendingRects[0].x0;
            float y0 = pendingRects[0].y0;
            float x1 = pendingRects[0].x1;
            float y1 = pendingRects[0].y1;

            for (const GlyphRect& rect : pendingRects)
            {
                x0 = std::min(x0, rect.x0);
                y0 = std::min(y0, rect.y0);
                x1 = std::max(x1, rect.x1);
                y1 = std::max(y1, rect.y1);
            }

            // Clip to the target in float space first. Casting a negative ceil() to u32
            // (text fully above/left of the image) used to wrap to ~4e9 and blow up tiling.
            const float clipped_x0 = std::max(0.0f, std::floor(x0));
            const float clipped_y0 = std::max(0.0f, std::floor(y0));
            const float clipped_x1 = std::min(float(clip_extent.width), std::ceil(x1));
            const float clipped_y1 = std::min(float(clip_extent.height), std::ceil(y1));
            if (clipped_x1 <= clipped_x0 || clipped_y1 <= clipped_y0)
            {
                return bounds;
            }

            bounds.x0 = u32(clipped_x0);
            bounds.y0 = u32(clipped_y0);
            bounds.x1 = u32(clipped_x1);
            bounds.y1 = u32(clipped_y1);
            return bounds;
        }

        void flushTextBatch(VkCommandBuffer cmd, const TextBounds& bounds, u32 frameIndex)
        {
            if (pendingInstances.empty() || bounds.empty() || !targetDescriptorSet)
            {
                return;
            }

            const u32 tile_origin_x = bounds.x0 / kTileSize * kTileSize;
            const u32 tile_origin_y = bounds.y0 / kTileSize * kTileSize;
            const u32 tile_size = kTileSize;
            const u32 tiles_x = (bounds.x1 - tile_origin_x + tile_size - 1) / tile_size;
            const u32 tiles_y = (bounds.y1 - tile_origin_y + tile_size - 1) / tile_size;
            if (tiles_x == 0 || tiles_y == 0)
            {
                return;
            }

            const u32 tile_count = tiles_x * tiles_y;
            batchTileInfos.assign(tile_count, {});

            const u32 glyph_count = u32(pendingRects.size());
            glyphTileRanges.resize(glyph_count);

            const float origin_x = float(tile_origin_x);
            const float origin_y = float(tile_origin_y);

            for (u32 i = 0; i < glyph_count; ++i)
            {
                const GlyphRect& rect = pendingRects[i];
                GlyphTileRange& range = glyphTileRanges[i];

                // Glyphs fully outside the clipped tile grid contribute nothing.
                if (rect.x1 <= origin_x || rect.y1 <= origin_y ||
                    rect.x0 >= float(bounds.x1) || rect.y0 >= float(bounds.y1))
                {
                    range.tx0 = 1;
                    range.ty0 = 1;
                    range.tx1 = 0;
                    range.ty1 = 0;
                    continue;
                }

                range.tx0 = u32(std::max(0.0f, rect.x0 - origin_x)) / tile_size;
                range.ty0 = u32(std::max(0.0f, rect.y0 - origin_y)) / tile_size;
                range.tx1 = std::min(tiles_x - 1, u32(std::max(0.0f, rect.x1 - 1.0f - origin_x)) / tile_size);
                range.ty1 = std::min(tiles_y - 1, u32(std::max(0.0f, rect.y1 - 1.0f - origin_y)) / tile_size);
                if (range.tx0 > range.tx1 || range.ty0 > range.ty1)
                {
                    continue;
                }

                for (u32 ty = range.ty0; ty <= range.ty1; ++ty)
                {
                    for (u32 tx = range.tx0; tx <= range.tx1; ++tx)
                    {
                        batchTileInfos[ty * tiles_x + tx].glyph_count++;
                    }
                }
            }

            u32 glyph_index_count = 0;
            for (GpuTileInfo& tile : batchTileInfos)
            {
                tile.glyph_start = glyph_index_count;
                glyph_index_count += tile.glyph_count;
            }

            batchTileGlyphs.resize(std::max(glyph_index_count, 1u));
            batchTileFill.assign(tile_count, 0);

            for (u32 i = 0; i < glyph_count; ++i)
            {
                const GlyphTileRange& range = glyphTileRanges[i];
                if (range.tx0 > range.tx1 || range.ty0 > range.ty1)
                {
                    continue;
                }

                for (u32 ty = range.ty0; ty <= range.ty1; ++ty)
                {
                    for (u32 tx = range.tx0; tx <= range.tx1; ++tx)
                    {
                        const u32 tile_index = ty * tiles_x + tx;
                        GpuTileInfo& tile = batchTileInfos[tile_index];
                        batchTileGlyphs[tile.glyph_start + batchTileFill[tile_index]++] = i;
                    }
                }
            }

            const VkDeviceSize instance_bytes = sizeof(GpuGlyphInstance) * pendingInstances.size();
            const VkDeviceSize tile_bytes = sizeof(GpuTileInfo) * batchTileInfos.size();
            const VkDeviceSize index_bytes = sizeof(u32) * batchTileGlyphs.size();

            if (encodesInFrame >= kMaxEncodesPerFrame)
            {
                printLine(Print::Error,
                    "FontRenderer: too many encode() calls in one frame (max {}); later text batches dropped",
                    kMaxEncodesPerFrame);
                return;
            }

            // Per-frame encode index so layered UI can encode multiple times without
            // clobbering host-visible staging that earlier dispatches still reference.
            const u32 slot = (frameIndex % framesInFlight) * kMaxEncodesPerFrame + encodesInFrame;
            ++encodesInFrame;

            BufferAllocation& instanceBuffer = instanceBuffers[slot];
            BufferAllocation& tileBuffer = tileBuffers[slot];
            BufferAllocation& tileGlyphBuffer = tileGlyphBuffers[slot];

            if (!growBatchBuffers(instance_bytes, tile_bytes, index_bytes))
            {
                printLine(Print::Error,
                    "FontRenderer: batch buffer allocation failed ({} instance bytes, {} tile bytes, {} index bytes)",
                    instance_bytes, tile_bytes, index_bytes);
                return;
            }

            std::memcpy(instanceBuffer.mapped, pendingInstances.data(), size_t(instance_bytes));
            std::memcpy(tileBuffer.mapped, batchTileInfos.data(), size_t(tile_bytes));
            std::memcpy(tileGlyphBuffer.mapped, batchTileGlyphs.data(), size_t(index_bytes));

            VkBufferMemoryBarrier bufferBarriers[3] =
            {
                {
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                    .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
                    .buffer = instanceBuffer.buffer,
                    .size = instance_bytes,
                },
                {
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                    .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
                    .buffer = tileBuffer.buffer,
                    .size = tile_bytes,
                },
                {
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                    .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
                    .buffer = tileGlyphBuffer.buffer,
                    .size = index_bytes,
                },
            };

            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_HOST_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 0, nullptr, 3, bufferBarriers, 0, nullptr);

            BatchPushConstants push {};
            push.tile_origin_x = tile_origin_x;
            push.tile_origin_y = tile_origin_y;
            push.tiles_x = tiles_x;
            push.tiles_y = tiles_y;
            push.tile_size = tile_size;
            push.workgroup_size = 8;

            const u32 subgroups_per_axis = (tile_size + push.workgroup_size - 1) / push.workgroup_size;

            VkDescriptorSet sets[] = { targetDescriptorSet, batchDescriptorSets[slot] };

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computePipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computePipelineLayout, 0, 2, sets, 0, nullptr);
            vkCmdPushConstants(cmd, computePipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, tiles_x * subgroups_per_axis, tiles_y * subgroups_per_axis, 1);
        }

        void createDescriptorSetLayouts()
        {
            VkDescriptorSetLayoutBinding targetBinding =
            {
                .binding = 0,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            };

            VkDescriptorSetLayoutCreateInfo targetLayoutInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .bindingCount = 1,
                .pBindings = &targetBinding,
            };

            vkCreateDescriptorSetLayout(device, &targetLayoutInfo, nullptr, &targetDescriptorSetLayout);

            VkDescriptorSetLayoutBinding batchBindings[] =
            {
                { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
                { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
                { .binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
                { .binding = 3, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
                { .binding = 4, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
            };

            VkDescriptorBindingFlags batchBindingFlags[] =
            {
                VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
            };

            VkDescriptorSetLayoutBindingFlagsCreateInfo batchBindingFlagsInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                .bindingCount = 5,
                .pBindingFlags = batchBindingFlags,
            };

            VkDescriptorSetLayoutCreateInfo batchLayoutInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .pNext = &batchBindingFlagsInfo,
                .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                .bindingCount = 5,
                .pBindings = batchBindings,
            };

            vkCreateDescriptorSetLayout(device, &batchLayoutInfo, nullptr, &batchDescriptorSetLayout);

            VkDescriptorPoolSize targetPoolSize = { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 };
            VkDescriptorPoolCreateInfo targetPoolInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .maxSets = 1,
                .poolSizeCount = 1,
                .pPoolSizes = &targetPoolSize,
            };

            vkCreateDescriptorPool(device, &targetPoolInfo, nullptr, &targetDescriptorPool);

            VkDescriptorSetAllocateInfo targetAllocInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = targetDescriptorPool,
                .descriptorSetCount = 1,
                .pSetLayouts = &targetDescriptorSetLayout,
            };

            vkAllocateDescriptorSets(device, &targetAllocInfo, &targetDescriptorSet);

            VkDescriptorPoolSize batchPoolSizes[] =
            {
                { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 5 * batchSlotCount },
            };

            VkDescriptorPoolCreateInfo batchPoolInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                .maxSets = batchSlotCount,
                .poolSizeCount = 1,
                .pPoolSizes = batchPoolSizes,
            };

            vkCreateDescriptorPool(device, &batchPoolInfo, nullptr, &batchDescriptorPool);

            VkDescriptorSetLayout batchLayouts[kMaxBatchSlots] = {};
            for (u32 i = 0; i < batchSlotCount; ++i)
            {
                batchLayouts[i] = batchDescriptorSetLayout;
            }

            VkDescriptorSetAllocateInfo batchAllocInfo =
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = batchDescriptorPool,
                .descriptorSetCount = batchSlotCount,
                .pSetLayouts = batchLayouts,
            };

            vkAllocateDescriptorSets(device, &batchAllocInfo, batchDescriptorSets);

            createAtlasBuffers();
            createBatchBuffers();
        }

        void createPipelines()
        {
            Compiler compiler;
            Shader compute = compiler.compile(font_shaders::computeShader(), ShaderStage::Compute);

            if (!compute)
            {
                printLine(Print::Error, "Font shader compilation failed.");
                if (!compute.log.empty()) printLine(Print::Error, "{}", compute.log);
                return;
            }

            computeShader = Compiler::createShaderModule(device, compute);

            VkPushConstantRange pushConstantRange =
            {
                .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
                .offset = 0,
                .size = sizeof(BatchPushConstants),
            };

            VkDescriptorSetLayout computeSetLayouts[] = { targetDescriptorSetLayout, batchDescriptorSetLayout };

            VkPipelineLayoutCreateInfo computeLayoutInfo =
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount = 2,
                .pSetLayouts = computeSetLayouts,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &pushConstantRange,
            };

            vkCreatePipelineLayout(device, &computeLayoutInfo, nullptr, &computePipelineLayout);

            VkPipelineShaderStageCreateInfo computeStage =
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = computeShader,
                .pName = "main",
            };

            VkComputePipelineCreateInfo computePipelineInfo =
            {
                .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage = computeStage,
                .layout = computePipelineLayout,
            };

            vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &computePipelineInfo, nullptr, &computePipeline);
        }

        void createAtlasBuffers()
        {
            atlasContourCapacity = kAtlasInitialBytes;
            atlasCurveCapacity = kAtlasInitialBytes;
            atlasContourBytes = 0;
            atlasCurveBytes = 0;
            atlasContourCount = 0;
            atlasCurveCount = 0;

            atlasContours = allocator->createBuffer(atlasContourCapacity,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);
            atlasCurves = allocator->createBuffer(atlasCurveCapacity,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);
            updateAtlasDescriptors();
        }

        void createBatchBuffers()
        {
            for (u32 i = 0; i < batchSlotCount; ++i)
            {
                instanceBufferCapacity[i] = 64 * 1024;
                tileBufferCapacity[i] = 16 * 1024;
                tileGlyphBufferCapacity[i] = 64 * 1024;

                instanceBuffers[i] = allocator->createBuffer(instanceBufferCapacity[i],
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);
                tileBuffers[i] = allocator->createBuffer(tileBufferCapacity[i],
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);
                tileGlyphBuffers[i] = allocator->createBuffer(tileGlyphBufferCapacity[i],
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);
                updateBatchDescriptors(i);
            }
        }

        void destroyAtlas()
        {
            if (atlasContours)
            {
                allocator->destroyBuffer(atlasContours);
            }

            if (atlasCurves)
            {
                allocator->destroyBuffer(atlasCurves);
            }

            atlasContourCapacity = 0;
            atlasCurveCapacity = 0;
            atlasContourBytes = 0;
            atlasCurveBytes = 0;
            atlasContourCount = 0;
            atlasCurveCount = 0;
        }

        void destroyBatchBuffers()
        {
            for (u32 i = 0; i < batchSlotCount; ++i)
            {
                if (instanceBuffers[i])
                {
                    allocator->destroyBuffer(instanceBuffers[i]);
                }

                if (tileBuffers[i])
                {
                    allocator->destroyBuffer(tileBuffers[i]);
                }

                if (tileGlyphBuffers[i])
                {
                    allocator->destroyBuffer(tileGlyphBuffers[i]);
                }

                instanceBufferCapacity[i] = 0;
                tileBufferCapacity[i] = 0;
                tileGlyphBufferCapacity[i] = 0;
            }
        }

        void ensureAtlasCapacity(VkDeviceSize contour_bytes, VkDeviceSize curve_bytes)
        {
            if (contour_bytes <= atlasContourCapacity && curve_bytes <= atlasCurveCapacity)
            {
                return;
            }

            VkDeviceSize new_contour_capacity = std::max(contour_bytes, atlasContourCapacity * 2);
            VkDeviceSize new_curve_capacity = std::max(curve_bytes, atlasCurveCapacity * 2);
            new_contour_capacity = std::max(new_contour_capacity, kAtlasInitialBytes);
            new_curve_capacity = std::max(new_curve_capacity, kAtlasInitialBytes);

            vkDeviceWaitIdle(device);

            auto new_contours = allocator->createBuffer(new_contour_capacity,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);
            auto new_curves = allocator->createBuffer(new_curve_capacity,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);

            if (atlasContourBytes)
            {
                std::memcpy(new_contours.mapped, atlasContours.mapped, size_t(atlasContourBytes));
            }

            if (atlasCurveBytes)
            {
                std::memcpy(new_curves.mapped, atlasCurves.mapped, size_t(atlasCurveBytes));
            }

            if (atlasContours)
            {
                allocator->destroyBuffer(atlasContours);
            }

            if (atlasCurves)
            {
                allocator->destroyBuffer(atlasCurves);
            }

            atlasContours = new_contours;
            atlasCurves = new_curves;
            atlasContourCapacity = new_contour_capacity;
            atlasCurveCapacity = new_curve_capacity;
            updateAtlasDescriptors();
        }

        bool batchBuffersFit(VkDeviceSize instance_bytes, VkDeviceSize tile_bytes, VkDeviceSize index_bytes) const
        {
            for (u32 slot = 0; slot < batchSlotCount; ++slot)
            {
                if (instance_bytes > instanceBufferCapacity[slot] ||
                    tile_bytes > tileBufferCapacity[slot] ||
                    index_bytes > tileGlyphBufferCapacity[slot])
                {
                    return false;
                }
            }
            return true;
        }

        bool growBatchBuffers(VkDeviceSize instance_bytes, VkDeviceSize tile_bytes, VkDeviceSize index_bytes)
        {
            if (batchBuffersFit(instance_bytes, tile_bytes, index_bytes))
            {
                return true;
            }

            // One wait covers every slot. A slot stays live until its frame-in-flight
            // comes around again, and growth replaces the buffers those submits read.
            vkDeviceWaitIdle(device);

            for (u32 slot = 0; slot < batchSlotCount; ++slot)
            {
                ensureBatchBuffer(slot, instanceBuffers[slot], instanceBufferCapacity[slot], instance_bytes);
                ensureBatchBuffer(slot, tileBuffers[slot], tileBufferCapacity[slot], tile_bytes);
                ensureBatchBuffer(slot, tileGlyphBuffers[slot], tileGlyphBufferCapacity[slot], index_bytes);
            }

            return batchBuffersFit(instance_bytes, tile_bytes, index_bytes);
        }

        void ensureBatchBuffer(u32 slot, BufferAllocation& buffer, VkDeviceSize& capacity, VkDeviceSize required)
        {
            required = std::max<VkDeviceSize>(required, 16);
            if (required <= capacity)
            {
                return;
            }

            VkDeviceSize new_capacity = std::max(required, capacity * 2);
            if (!capacity)
            {
                new_capacity = required;
            }

            auto new_buffer = allocator->createBuffer(new_capacity,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::Upload, true);

            if (buffer)
            {
                allocator->destroyBuffer(buffer);
            }

            buffer = new_buffer;
            capacity = new_capacity;
            updateBatchDescriptors(slot);
        }

        void updateAtlasDescriptors()
        {
            vkDeviceWaitIdle(device);

            VkDescriptorBufferInfo contourInfo = { atlasContours.buffer, 0, VK_WHOLE_SIZE };
            VkDescriptorBufferInfo curveInfo = { atlasCurves.buffer, 0, VK_WHOLE_SIZE };

            VkWriteDescriptorSet writes[kMaxBatchSlots * 2] = {};
            for (u32 i = 0; i < batchSlotCount; ++i)
            {
                writes[i * 2 + 0] =
                {
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = batchDescriptorSets[i],
                    .dstBinding = 0,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                    .pBufferInfo = &contourInfo,
                };
                writes[i * 2 + 1] =
                {
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = batchDescriptorSets[i],
                    .dstBinding = 1,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                    .pBufferInfo = &curveInfo,
                };
            }

            vkUpdateDescriptorSets(device, batchSlotCount * 2, writes, 0, nullptr);
        }

        void updateBatchDescriptors(u32 slot)
        {
            VkDescriptorBufferInfo instanceInfo = { instanceBuffers[slot].buffer, 0, VK_WHOLE_SIZE };
            VkDescriptorBufferInfo tileInfo = { tileBuffers[slot].buffer, 0, VK_WHOLE_SIZE };
            VkDescriptorBufferInfo indexInfo = { tileGlyphBuffers[slot].buffer, 0, VK_WHOLE_SIZE };

            VkWriteDescriptorSet writes[3] =
            {
                { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = batchDescriptorSets[slot], .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &instanceInfo },
                { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = batchDescriptorSets[slot], .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &tileInfo },
                { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = batchDescriptorSets[slot], .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &indexInfo },
            };

            vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
        }
    };

    FontRenderer::FontRenderer(const CreateInfo& info)
    {
        if (info.physicalDevice == VK_NULL_HANDLE || info.device == VK_NULL_HANDLE || info.allocator == nullptr)
        {
            MANGO_EXCEPTION("[FontRenderer] Invalid CreateInfo.");
        }

        VkPhysicalDeviceFeatures features {};
        vkGetPhysicalDeviceFeatures(info.physicalDevice, &features);
        if (!features.shaderStorageImageReadWithoutFormat || !features.shaderStorageImageWriteWithoutFormat)
        {
            MANGO_EXCEPTION("[FontRenderer] Physical device does not support shaderStorageImageReadWithoutFormat "
                            "and shaderStorageImageWriteWithoutFormat.");
        }

        m_impl = std::make_unique<Impl>(info.device, info.queue, info.queueFamily, *info.allocator);
    }

    FontRenderer::~FontRenderer()
    {
        if (m_impl && m_impl->device != VK_NULL_HANDLE)
        {
            vkDeviceWaitIdle(m_impl->device);
        }
    }

    Font FontRenderer::load(ConstMemory memory)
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

    Font FontRenderer::load(const std::string& path)
    {
        filesystem::File file(path);
        return load(ConstMemory(file));
    }

    Font FontRenderer::load(const filesystem::File& file)
    {
        return load(ConstMemory(file));
    }

    Font FontRenderer::load(const filesystem::Path& path, const std::string& filename)
    {
        filesystem::File file(path, filename);
        return load(ConstMemory(file));
    }

    void FontRenderer::unload(Font font)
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

    void FontRenderer::setSize(Font font, float pixelHeight)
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

    float FontRenderer::size(Font font) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        return slot ? slot->pixelHeight : 0.0f;
    }

    float FontRenderer::lineHeight(Font font, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return 0.0f;
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        float height = 0.0f;
        const_cast<Impl*>(m_impl.get())->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            height = face.lineHeightPixels() * style.lineSpacing;
        });
        return height;
    }

    float FontRenderer::ascender(Font font, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return 0.0f;
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        float asc = 0.0f;
        const_cast<Impl*>(m_impl.get())->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            asc = face.ascenderPixels();
        });
        return asc;
    }

    float FontRenderer::descender(Font font, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return 0.0f;
        }

        const float h = effectivePixelHeight(*slot, style.pixelHeight);
        const font::Hinting fontHinting = toFontHinting(style.hinting);
        float desc = 0.0f;
        const_cast<Impl*>(m_impl.get())->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            desc = face.descenderPixels();
        });
        return desc;
    }

    void FontRenderer::warmup(Font font, std::string_view utf8)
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

    TextMetrics FontRenderer::measure(Font font, std::string_view utf8, const TextStyle& style) const
    {
        TextMetrics metrics;
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return metrics;
        }

        metrics.width = const_cast<Impl*>(m_impl.get())->preparedRun(
            font.index, utf8, style.pixelHeight, toFontHinting(style.hinting)).width;
        metrics.height = lineHeight(font, style);
        metrics.lineCount = 1;
        return metrics;
    }

    TextMetrics FontRenderer::measureParagraph(Font font, const math::Rectangle& bounds,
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
        const_cast<Impl*>(m_impl.get())->withFaceAtHeight(font.index, h, fontHinting, [&](font::Face& face, float)
        {
            metrics = font::layoutParagraph(face, bounds, codepoints, style).metrics;
        });
        return metrics;
    }

    float FontRenderer::textWidth(Font font, std::string_view utf8, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot || utf8.empty())
        {
            return 0.0f;
        }

        return const_cast<Impl*>(m_impl.get())->preparedRun(
            font.index, utf8, style.pixelHeight, toFontHinting(style.hinting)).width;
    }

    size_t FontRenderer::fitPrefix(Font font, std::string_view utf8, float maxWidth, const TextStyle& style) const
    {
        const FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot || utf8.empty() || maxWidth <= 0.0f)
        {
            return 0;
        }

        const auto& run = const_cast<Impl*>(m_impl.get())->preparedRun(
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

    void FontRenderer::resize(VkExtent2D extent)
    {
        m_impl->resize(extent);
    }

    void FontRenderer::bindTarget(VkImageView imageView, bool waitDevice)
    {
        m_impl->bindTargetView(imageView, waitDevice);
    }

    void FontRenderer::beginFrame()
    {
        m_impl->pendingInstances.clear();
        m_impl->pendingRects.clear();
        m_impl->encodesInFrame = 0;
    }

    TextCursor FontRenderer::cursor(Font font, float x, float baseline_y) const
    {
        MANGO_UNREFERENCED(font);
        return TextCursor { x, baseline_y };
    }

    TextCursor FontRenderer::cursorTopLeft(Font font, float x, float top, const TextStyle& style) const
    {
        return TextCursor { x, top + ascender(font, style) };
    }

    void FontRenderer::draw(Font font, float x, float y, std::string_view utf8, const TextStyle& style)
    {
        FaceSlot* slot = m_impl->validateHandle(font);
        if (!slot)
        {
            return;
        }

        m_impl->queueGlyphsForLine(font.index, x, y, utf8, style.color, style.pixelHeight,
            style.stemDarkening, style.hinting);
    }

    void FontRenderer::draw(TextCursor& cursor, Font font, std::string_view utf8, const TextStyle& style)
    {
        draw(font, cursor.x, cursor.y, utf8, style);
    }

    void FontRenderer::newline(TextCursor& cursor, Font font, const TextStyle& style)
    {
        cursor.y += lineHeight(font, style);
    }

    void FontRenderer::drawLine(TextCursor& cursor, Font font, std::string_view utf8, const TextStyle& style)
    {
        draw(cursor, font, utf8, style);
        newline(cursor, font, style);
    }

    void FontRenderer::drawParagraph(Font font, const math::Rectangle& bounds,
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

    void FontRenderer::drawParagraph(TextCursor& cursor, Font font, float width,
                             std::string_view utf8, const ParagraphStyle& style)
    {
        const float asc = ascender(font, style);
        const float top = cursor.y - asc;
        const float height = float(m_impl->extent.height) - top;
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

    void FontRenderer::encode(VkCommandBuffer cmd, const EncodeTarget& target)
    {
        if (m_impl->pendingInstances.empty())
        {
            return;
        }

        if (!m_impl->computePipeline || !target.imageView)
        {
            return;
        }

        if (target.imageView != m_impl->boundTargetView)
        {
            printLine(Print::Error, "FontRenderer::encode: target image view is not bound; call bindTarget() after creating or recreating the render target.");
            return;
        }

        if (target.extent.width > 0 && target.extent.height > 0)
        {
            m_impl->extent = target.extent;
        }

        const TextBounds bounds = m_impl->computePendingBounds(target.extent);
        if (bounds.empty())
        {
            m_impl->pendingInstances.clear();
            m_impl->pendingRects.clear();
            return;
        }

        m_impl->flushTextBatch(cmd, bounds, target.frameIndex);
        m_impl->pendingInstances.clear();
        m_impl->pendingRects.clear();
    }

} // namespace mango::vulkan
