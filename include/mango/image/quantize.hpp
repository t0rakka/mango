/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2024 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <string>
#include <memory>
#include <mango/core/exception.hpp>
#include <mango/image/surface.hpp>

namespace mango::image
{

    struct QuantizeOptions
    {
        int colors = 256;       // 1..256
        float quality = 0.90f;  // 0..1, controls training sample count
        bool dithering = true;
        bool multithread = true; // independent rows only, without error diffusion
    };

    struct QuantizeStatus : Status
    {
        Palette palette {};    // actual colors, without encoder padding
        size_t samples = 0;
        bool dithered = false;
        bool parallel = false;
        double conversion_ms = 0;
        double training_ms = 0;
        double selection_ms = 0;
        double mapping_ms = 0; // includes Floyd-Steinberg error diffusion when enabled
        double total_ms = 0;
    };

    // Train an RGB palette and write one byte per pixel to a matching indexed
    // surface. Also populate dest.palette when present. Source alpha is ignored.
    QuantizeStatus quantizeToIndexed(const Surface& dest, const Surface& source,
        const QuantizeOptions& options = {});

    struct IndexedEncodeTarget
    {
        int color_count = 0;     // requested palette colors (after clamp 1..256)
        int table_size = 256;    // power-of-two palette table (padded)
        int index_bit_depth = 8; // 1, 2, 4, or 8 index bits on wire
    };

    // Round requested color count for a given output extension.
    IndexedEncodeTarget resolveIndexedEncodeTarget(int requested_colors, const std::string& extension);

    // Build indexed bitmap for encoders that register ImageEncoderCapability::INDEXED.
    std::unique_ptr<Bitmap> quantizeToIndexedBitmap(const Surface& source, int requested_colors,
        bool dither, float quality, const std::string& extension,
        IndexedEncodeTarget* out_target = nullptr);

    class ColorQuantizer
    {
    protected:
        enum { NETSIZE = 256 };

        Palette m_palette;
        size_t m_samples = 0;
        // A full palette is sorted by green with padding for unaligned
        // eight-color searches on either side of the starting position.
        s16 m_channels[3][NETSIZE + 16];
        u8 m_indices[NETSIZE];
        int m_netindex[NETSIZE];

    public:
        ColorQuantizer(const Surface& source, float quality = 0.90f);
        ColorQuantizer(const Palette& palette);
        ~ColorQuantizer();

        // get generated palette
        const Palette& getPalette() const;
        size_t getSampleCount() const { return m_samples; }

        // Reuse a trained 256-color network to select and map a new palette.
        QuantizeStatus mapReduced(const Surface& dest, const Surface& source,
            int colors, bool dithering = true, bool multithread = true) const;

        // quantize ANY image with the quantization network (the original color image is recommended)
        void quantize(const Surface& dest, const Surface& source, bool dithering = true);

        // Map with an existing palette, skipping training and selection.
        QuantizeStatus map(const Surface& dest, const Surface& source,
            bool dithering = true, bool multithread = true) const;

    protected:
        void buildIndex();
        int getIndex(int r, int g, int b) const;
    };

    class QuantizedBitmap : public Bitmap
    {
    public:
        QuantizedBitmap(const Surface& source, float quality = 0.90f, bool dithering = true);
        QuantizedBitmap(const Surface& source, const Palette& palette, bool dithering = true);
        ~QuantizedBitmap();
    };

} // namespace mango::image
