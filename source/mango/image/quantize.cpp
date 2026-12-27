/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
/*
    Original NeuQuant implementation (C) 1994 Anthony Becker
    Based on Self Organizing Map (SOM) neural network algorithm by Kohonen
*/
#include <mango/math/vector.hpp>
#include <mango/image/quantize.hpp>
#include <mango/core/thread.hpp>
#include <mango/core/timer.hpp>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <vector>

namespace
{
    using namespace mango;

    // ------------------------------------------------------------
    // constants
    // ------------------------------------------------------------

    enum
    {
        NETSIZE = 256,
        INITRAD = NETSIZE >> 3
    };

    #define prime1          499
    #define prime2          491
    #define prime3          487
    #define prime4          503

    #define netbiasshift	4
    #define ncycles         100

    #define intbiasshift    16
    #define intbias         ((int(1)) << intbiasshift)
    #define gammashift      10
    #define betashift       10
    #define beta            (intbias >> betashift)
    #define betagamma       (intbias << (gammashift - betashift))

    #define radiusbiasshift	6
    #define radiusbias      ((int(1)) << radiusbiasshift)
    #define initradius      (INITRAD * radiusbias)
    #define radiusdec       30

    #define alphabiasshift  10
    #define radbiasshift    8

    // ------------------------------------------------------------
    // NeuQuant
    // ------------------------------------------------------------

    template <typename Vector>
    auto minimumLane(const Vector& v)
    {
        // A hardware vector need not contain an aliasable array of scalars.
        // Store to actual scalar objects before reducing the lanes.
        typename Vector::ScalarType lanes[Vector::VectorSize];
        Vector::ustore(lanes, v);
        auto result = lanes[0];
        for (int i = 1; i < Vector::VectorSize; ++i)
            result = std::min(result, lanes[i]);
        return result;
    }

    int sampleFactor(float quality)
    {
        if (!std::isfinite(quality))
            MANGO_EXCEPTION("[ColorQuantizer] Quality must be finite.");
        return std::max(1, 30 - int(std::clamp(quality, 0.0f, 1.0f) * 29.0f + 1.0f));
    }

    struct NeuQuant
    {
        const image::Surface& m_source;
        int m_sample_factor; // 1..30

        int network[3][NETSIZE];
        int bias[NETSIZE];
        int freq[NETSIZE];
        int radpower[INITRAD];

        NeuQuant(const image::Surface& source, int sample_factor);

        int contest(int r, int g, int b);
        void alterSingle(int alpha, int i, int r, int g, int b);
        void alterNeigh(int rad, int i, int r, int g, int b);
        void learn();
        void unbias();
    };

    NeuQuant::NeuQuant(const image::Surface& source, int sample_factor)
        : m_source(source)
        , m_sample_factor(sample_factor)
    {
        for (int i = 0; i < NETSIZE; ++i)
        {
            network[0][i] = network[1][i] = network[2][i] = (i << (netbiasshift + 8)) / NETSIZE;
            freq[i] = intbias / NETSIZE;
            bias[i] = 0;
        }

        learn();
        unbias();
    }

    int NeuQuant::contest(int r, int g, int b)
    {
        using math::int32x4;

        // A sample updates all neurons before the next sample can be processed.
        // Compare four neurons at a time, keeping the index in the low byte so
        // equal distances always choose the earliest neuron in network order.
        int32x4 best = INT_MAX;
        int32x4 adjusted = INT_MAX;
        int32x4 indices(0, 1, 2, 3);
        for (int i = 0; i < NETSIZE; i += 4)
        {
            const int32x4 distance = abs(int32x4::uload(network[0] + i) - r) +
                                     abs(int32x4::uload(network[1] + i) - g) +
                                     abs(int32x4::uload(network[2] + i) - b);
            const int32x4 f = int32x4::uload(freq + i);
            const int32x4 p = int32x4::uload(bias + i);
            const int32x4 score = distance - (p >> (intbiasshift - netbiasshift));
            best = min(best, (distance << 8) + indices);
            adjusted = min(adjusted, (score << 8) + indices);
            indices += 4;

            const int32x4 decay = f >> betashift;
            int32x4::ustore(freq + i, f - decay);
            int32x4::ustore(bias + i, p + (decay << gammashift));
        }

        const int index = minimumLane(best) & 255;
        freq[index] += beta;
        bias[index] -= betagamma;
        return minimumLane(adjusted) & 255;
    }

    void NeuQuant::alterSingle(int alpha, int i, int r, int g, int b)
    {
        network[0][i] -= (alpha * (network[0][i] - r)) >> alphabiasshift;
        network[1][i] -= (alpha * (network[1][i] - g)) >> alphabiasshift;
        network[2][i] -= (alpha * (network[2][i] - b)) >> alphabiasshift;
    }

    void NeuQuant::alterNeigh(int rad, int i, int r, int g, int b)
    {
        const int lo = std::max(i - rad, -1);
        const int hi = std::min(i + rad, int(NETSIZE));
        int	j = i + 1;
        int	k = i - 1;

        const int* q = radpower;
        while ((j < hi) || (k > lo))
        {
            const int weight = *(++q);
            auto update = [&](int index)
            {
                network[0][index] -= (weight * (network[0][index] - r)) >> (alphabiasshift + radbiasshift);
                network[1][index] -= (weight * (network[1][index] - g)) >> (alphabiasshift + radbiasshift);
                network[2][index] -= (weight * (network[2][index] - b)) >> (alphabiasshift + radbiasshift);
            };
            if (j < hi)
                update(j++);
            if (k > lo)
                update(k--);
        }
    }

    void NeuQuant::learn()
    {
        const int alphadec = 30 + ((m_sample_factor - 1) / 3);

        const size_t width = m_source.width;
        const size_t pixels = width * m_source.height;
        const size_t samplepixels = pixels / m_sample_factor;
        if (!samplepixels)
            return;
        const size_t delta = samplepixels / ncycles;
        int alpha = int(1) << alphabiasshift;
        int radius = initradius;

        int rad = radius >> radiusbiasshift;
        if (rad > 1)
        {
            int	radrad = rad * rad;
            int	adder = 1;
            int	bigalpha = (alpha << radbiasshift) / radrad;

            for (int i = 0; i < rad; ++i)
            {
                radpower[i] = bigalpha * radrad;
                radrad -= adder;
                adder += 2;
            }
        }
        else
        {
            rad = 0;
        }

        // Walk logical pixels so cropped, padded and flipped surfaces use
        // exactly the same samples as their tightly packed equivalents.
        const size_t step = (pixels % prime1 ? prime1 : pixels % prime2 ? prime2 :
                             pixels % prime3 ? prime3 : prime4) % pixels;
        const bool packed = m_source.stride == width * 4;
        size_t pos = 0;
        size_t phase = 0;
        for (size_t i = 0; i < samplepixels; ++i)
        {
            const u8* p = packed ? m_source.image + pos * 4
                : m_source.address(int(pos % width), int(pos / width));
            const int r = p[0] << netbiasshift;
            const int g = p[1] << netbiasshift;
            const int b = p[2] << netbiasshift;
            const int j = contest(r, g, b);
            alterSingle(alpha, j, r, g, b);
            if (rad)
            {
                alterNeigh(rad, j, r, g, b);
            }

            pos += step;
            if (pos >= pixels)
                pos -= pixels;

            if (++phase == delta)
            {
                phase = 0;

                alpha -= alpha / alphadec;
                radius -= radius / radiusdec;
                rad = radius >> radiusbiasshift;

                if (rad > 1)
                {
                    int	radrad = rad * rad;
                    int	adder = 1;
                    int	bigalpha = (alpha << radbiasshift) / radrad;

                    for (int k = 0; k < rad; ++k)
                    {
                        radpower[k] = bigalpha * radrad;
                        radrad -= adder;
                        adder += 2;
                    }
                }
                else
                {
                    rad = 0;
                }
            }
        }
    }

    void NeuQuant::unbias()
    {
        for (int i = 0; i < NETSIZE; ++i)
        {
            for (int j = 0; j < 3; ++j)
            {
                constexpr int c_bias = 1 << (netbiasshift - 1);
                network[j][i] = math::clamp((network[j][i] + c_bias) >> netbiasshift, 0, 255);
            }
        }
    }

} // namespace

namespace mango::image
{

    // ----------------------------------------------------------------------------
    // ColorQuantizer
    // ----------------------------------------------------------------------------

    ColorQuantizer::ColorQuantizer(const Surface& source, float quality)
    {
        const int sample_factor = sampleFactor(quality);

        // convert to correct format when required
        TemporaryBitmap temp(source, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));

        m_samples = size_t(temp.width) * temp.height / sample_factor;
        NeuQuant nq(temp, sample_factor);

        m_palette.size = NETSIZE;

        for (int i = 0; i < NETSIZE; ++i)
        {
            int r = nq.network[0][i];
            int g = nq.network[1][i];
            int b = nq.network[2][i];
            m_palette.color[i] = Color(r, g, b, 0xff);
        }

        buildIndex();
    }

    ColorQuantizer::ColorQuantizer(const Palette& palette)
    {
        if (palette.size < 1 || palette.size > 256)
        {
            MANGO_EXCEPTION("[ColorQuantizer] The palette size must be between 1 and 256.");
        }

        m_palette = palette;
        if (palette.size == NETSIZE)
        {
            buildIndex();
        }
        else
        {
            // Duplicate the last entry to fill a vector. Earlier ties win.
            for (u32 i = 0; i < ((palette.size + 7) & ~7u); ++i)
            {
                const Color c = palette[std::min(i, palette.size - 1)];
                m_channels[0][i] = c.r;
                m_channels[1][i] = c.g;
                m_channels[2][i] = c.b;
            }
        }
    }

    ColorQuantizer::~ColorQuantizer()
    {
    }

    const Palette& ColorQuantizer::getPalette() const
    {
        return m_palette;
    }

    void ColorQuantizer::quantize(const Surface& dest, const Surface& source, bool dithering)
    {
        const auto status = map(dest, source, dithering);
        if (!status)
            MANGO_EXCEPTION("[ColorQuantizer] {}", status.info);
    }

    static bool validateSurfaces(QuantizeStatus& status, const Surface& dest, const Surface& source)
    {
        if (!dest.format.isIndexed() || dest.format.bits != 8)
            status.setError("Expected an 8-bit indexed destination.");
        else if (!source.image || !dest.image || source.width <= 0 || source.height <= 0 ||
                 dest.width != source.width || dest.height != source.height)
            status.setError("Expected non-empty surfaces of identical dimensions.");
        return status.success;
    }

    QuantizeStatus ColorQuantizer::map(const Surface& dest, const Surface& source,
        bool dithering, bool multithread) const
    {
        QuantizeStatus status;
        if (!validateSurfaces(status, dest, source))
            return status;

        const u64 start = Time::us();
        TemporaryBitmap rgba(source, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
        const int width = rgba.width;
        const int height = rgba.height;

        // A matching format can leave rgba pointing into the destination.
        // Snapshot overlapping rows before writing indices, including y-flips.
        auto bounds = [height](const Surface& surface)
        {
            const auto first = uintptr_t(surface.image);
            const auto last = uintptr_t(surface.address(0, height - 1));
            return std::pair(std::min(first, last), std::max(first, last) +
                size_t(surface.width) * surface.format.bytes());
        };
        const auto src = bounds(rgba);
        const auto dst = bounds(dest);
        std::unique_ptr<Bitmap> copy;
        if (src.first < dst.second && dst.first < src.second)
            copy = std::make_unique<Bitmap>(static_cast<const Surface&>(rgba));
        const Surface& temp = copy ? static_cast<const Surface&>(*copy) : static_cast<const Surface&>(rgba);
        const u64 converted = Time::us();
        status.dithered = dithering;

        // Private direct-mapped cache per task. Check the entire RGB key so
        // collisions can only cost time. Zero denotes an empty slot.
        auto lookup = [this](u32* cache, Color color)
        {
            const u32 key = u32(color) & 0xffffff;
            u32& slot = cache[(key * 2654435761u) >> 20];
            if (!slot || (slot >> 8) != key)
                slot = (key << 8) | getIndex(color.r, color.g, color.b);
            return u8(slot);
        };

        if (dithering)
        {
            // Only the current and next scanlines receive error. Preserve the
            // original clipping, integer rounding and right-edge behaviour.
            u32 cache[4096] {};
            std::vector<Color> rows(size_t(width) * 2);
            Color* s = rows.data();
            Color* n = s + width;
            const size_t bytes = size_t(width) * sizeof(Color);
            std::memcpy(s, temp.address(0, 0), bytes);
            for (int y = 0; y < height; ++y)
            {
                if (y + 1 < height)
                    std::memcpy(n, temp.address(0, y + 1), bytes);
                u8* d = dest.address(0, y);
                for (int x = 0; x < width; ++x)
                {
                    const u8 index = lookup(cache, s[x]);
                    d[x] = index;
                    if (x + 1 == width)
                        break;

                    const int r = s[x].r - m_palette[index].r;
                    const int g = s[x].g - m_palette[index].g;
                    const int b = s[x].b - m_palette[index].b;
                    auto distribute = [&](Color& color, int scale)
                    {
                        color.r = u8(math::clamp(color.r + r * scale / 16, 0, 255));
                        color.g = u8(math::clamp(color.g + g * scale / 16, 0, 255));
                        color.b = u8(math::clamp(color.b + b * scale / 16, 0, 255));
                    };
                    distribute(s[x + 1], 7);
                    if (y + 1 < height)
                    {
                        if (x > 0)
                            distribute(n[x - 1], 3);
                        distribute(n[x], 5);
                        distribute(n[x + 1], 1);
                    }
                }
                std::swap(s, n);
            }
        }
        else
        {
            auto mapRows = [&](int begin, int end)
            {
                u32 cache[4096] {};
                for (int y = begin; y < end; ++y)
                {
                    const Color* s = temp.address<Color>(0, y);
                    u8* d = dest.address(0, y);
                    for (int x = 0; x < width; ++x)
                    {
                        d[x] = lookup(cache, s[x]);
                    }
                }
            };
            const int rows = std::max(1, 65536 / width);
            if (multithread && height > rows && size_t(width) * height >= 131072 &&
                ThreadPool::getHardwareConcurrency() > 1)
            {
                status.parallel = true;
                ConcurrentQueue queue;
                for (int y = 0; y < height; y += rows)
                {
                    const int end = std::min(y + rows, height);
                    queue.enqueue([&, y, end] { mapRows(y, end); });
                }
                queue.wait();
            }
            else
            {
                mapRows(0, height);
            }
        }

        status.palette = m_palette;
        if (dest.palette)
            *dest.palette = m_palette;
        const u64 finish = Time::us();
        status.conversion_ms = (converted - start) / 1000.0;
        status.mapping_ms = (finish - converted) / 1000.0;
        status.total_ms = (finish - start) / 1000.0;
        return status;
    }

    void ColorQuantizer::buildIndex()
    {
        int previouscol = 0;
        int startpos = 0;

        for (int i = 0; i < NETSIZE; ++i)
            m_indices[i] = u8(i);

        // Preserve the original selection sort order for equal greens.
        for (int i = 0; i < NETSIZE; ++i)
        {
            int smallpos = i;
            int smallval = m_palette[m_indices[i]].g;
            for (int j = i + 1; j < NETSIZE; ++j)
            {
                const int green = m_palette[m_indices[j]].g;
                if (green < smallval)
                {
                    smallpos = j;
                    smallval = green;
                }
            }
            std::swap(m_indices[i], m_indices[smallpos]);

            if (smallval != previouscol)
            {
                m_netindex[previouscol] = (startpos + i) >> 1;
                for (int j = previouscol + 1; j < smallval; ++j)
                {
                    m_netindex[j] = i;
                }
                previouscol = smallval;
                startpos = i;
            }
        }

        m_netindex[previouscol] = (startpos + (NETSIZE - 1)) >> 1;
        for (int j = previouscol + 1; j < 256; ++j)
        {
            m_netindex[j] = NETSIZE - 1;
        }

        for (int i = 0; i < NETSIZE + 16; ++i)
        {
            const Color c = m_palette[m_indices[std::clamp(i - 8, 0, NETSIZE - 1)]];
            m_channels[0][i] = c.r;
            m_channels[1][i] = c.g;
            m_channels[2][i] = c.b;
        }
    }

    int ColorQuantizer::getIndex(int r, int g, int b) const
    {
        using math::int16x8;
        auto distances = [&](int i)
        {
            return abs(int16x8::uload(m_channels[0] + i) - s16(r)) +
                   abs(int16x8::uload(m_channels[1] + i) - s16(g)) +
                   abs(int16x8::uload(m_channels[2] + i) - s16(b));
        };

        const int lookup = int(m_palette.size);
        if (lookup < NETSIZE)
        {
            // 10 bits for Manhattan distance, 5 for the group of eight.
            // Break remaining ties by picking the first lane in that group.
            int16x8 codes = 32767;
            for (int i = 0; i < lookup; i += 8)
            {
                codes = min(codes, (distances(i) << 5) + s16(i >> 3));
            }
            const s16 best = minimumLane(codes);
            const int16x8 lanes = select(codes == int16x8(best), int16x8::ascend(), int16x8(8));
            return (best & 31) * 8 + minimumLane(lanes);
        }

        // Search outwards from the green index. The old scalar traversal
        // alternates right, left, right, left. Encode that order in the low
        // four bits so a tied distance picks exactly the same palette entry.
        const int split = m_netindex[g];
        const int16x8 right(0, 2, 4, 6, 8, 10, 12, 14);
        const int16x8 left(15, 13, 11, 9, 7, 5, 3, 1);
        int best = 766;
        int index = 0;
        for (int offset = 0; ; offset += 8)
        {
            const int hi = split + offset;
            const int lo = split - offset;
            const bool above = hi < NETSIZE && m_channels[1][hi + 8] - g < best;
            const bool below = lo > 0 && g - m_channels[1][lo + 7] < best;
            if (!above && !below)
                break;

            int16x8 codes = 32767;
            if (above)
                codes = (distances(hi + 8) << 4) + right;
            if (below)
                codes = min(codes, (distances(lo) << 4) + left);
            const int code = minimumLane(codes);
            if ((code >> 4) < best)
            {
                best = code >> 4;
                const int lane = (code & 15) >> 1;
                index = (code & 1) ? lo - 1 - lane : hi + lane;
            }
        }
        return m_indices[index];
    }

    // ----------------------------------------------------------------------------
    // QuantizedBitmap
    // ----------------------------------------------------------------------------

    QuantizedBitmap::QuantizedBitmap(const Surface& source, float quality, bool dithering)
        : Bitmap(source.width, source.height, IndexedFormat(8))
    {
        // convert to correct format when required
        TemporaryBitmap temp(source, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));

        ColorQuantizer qt(temp, quality);
        qt.quantize(*this, temp, dithering);
    }

    QuantizedBitmap::QuantizedBitmap(const Surface& source, const Palette& palette, bool dithering)
        : Bitmap(source.width, source.height, IndexedFormat(8))
    {
        ColorQuantizer qt(palette);
        qt.quantize(*this, source, dithering);
    }

    QuantizedBitmap::~QuantizedBitmap()
    {
    }

    static
    int pngIndexBitDepthFromTableSize(int table_size)
    {
        switch (table_size)
        {
            case 2: return 1;
            case 4: return 2;
            case 16: return 4;
            case 256: return 8;
            default: return 8;
        }
    }

    static
    int colorDistance(const Color& a, const Color& b)
    {
        return std::abs(int(a.r) - int(b.r)) +
               std::abs(int(a.g) - int(b.g)) +
               std::abs(int(a.b) - int(b.b));
    }

    static
    Color meanImageColor(const Surface& rgba)
    {
        u64 sum_r = 0;
        u64 sum_g = 0;
        u64 sum_b = 0;
        u64 count = 0;

        for (int y = 0; y < rgba.height; ++y)
        {
            const Color* scan = rgba.address<Color>(0, y);

            for (int x = 0; x < rgba.width; ++x)
            {
                sum_r += scan[x].r;
                sum_g += scan[x].g;
                sum_b += scan[x].b;
                ++count;
            }
        }

        if (!count)
        {
            return Color(0, 0, 0, 0xff);
        }

        return Color(u8(sum_r / count), u8(sum_g / count), u8(sum_b / count), 0xff);
    }

    static
    Palette selectRepresentativeColors(const Surface& rgba, const Palette& learned, int color_count)
    {
        Palette selected;
        selected.size = u32(color_count);

        if (color_count <= 0)
        {
            return selected;
        }

        if (color_count == 1)
        {
            const Color mean = meanImageColor(rgba);
            int best = 0;
            int bestd = colorDistance(mean, learned[0]);

            for (int i = 1; i < NETSIZE; ++i)
            {
                const int dist = colorDistance(mean, learned[i]);
                if (dist < bestd)
                {
                    bestd = dist;
                    best = i;
                }
            }

            selected[0] = learned[best];
            return selected;
        }

        int nearest[NETSIZE];
        std::fill_n(nearest, NETSIZE, 766);

        int first = 0;
        int first_score = -1;

        for (int i = 0; i < NETSIZE; ++i)
        {
            int score = 0;

            for (int j = 0; j < NETSIZE; ++j)
            {
                score = std::max(score, colorDistance(learned[i], learned[j]));
            }

            if (score > first_score)
            {
                first_score = score;
                first = i;
            }
        }

        selected[0] = learned[first];
        nearest[first] = -1;

        for (int k = 1; k < color_count; ++k)
        {
            int pick = -1;
            int pick_dist = -1;

            for (int i = 0; i < NETSIZE; ++i)
            {
                // Only the newest color can reduce the previous minimum.
                const int min_dist = std::min(nearest[i], colorDistance(learned[i], selected[k - 1]));
                nearest[i] = min_dist;
                if (min_dist > pick_dist)
                {
                    pick_dist = min_dist;
                    pick = i;
                }
            }

            selected[k] = learned[pick];
            nearest[pick] = -1;
        }

        return selected;
    }

    static
    int pngTableSizeFromColorCount(int color_count)
    {
        if (color_count <= 2)
            return 2;
        if (color_count <= 4)
            return 4;
        if (color_count <= 16)
            return 16;
        return 256;
    }

    static
    int gifTableSizeFromColorCount(int color_count)
    {
        int table_size = 2;
        while (table_size < color_count && table_size < 256)
        {
            table_size <<= 1;
        }
        return table_size;
    }

    static
    int indexBitDepthFromTableSize(int table_size)
    {
        int bits = 0;
        for (int size = table_size; size > 1; size >>= 1)
        {
            ++bits;
        }
        return bits;
    }

    IndexedEncodeTarget resolveIndexedEncodeTarget(int requested_colors, const std::string& extension)
    {
        IndexedEncodeTarget target;

        target.color_count = std::max(1, std::min(requested_colors, 256));

        if (extension == ".gif")
        {
            target.table_size = gifTableSizeFromColorCount(target.color_count);
            target.index_bit_depth = indexBitDepthFromTableSize(target.table_size);
        }
        else
        {
            // PNG and other 1/2/4/8-bit indexed encoders use PNG-style rounding.
            MANGO_UNREFERENCED(extension);
            target.table_size = pngTableSizeFromColorCount(target.color_count);
            target.index_bit_depth = pngIndexBitDepthFromTableSize(target.table_size);
        }

        return target;
    }

    QuantizeStatus ColorQuantizer::mapReduced(const Surface& dest, const Surface& source,
        int colors, bool dithering, bool multithread) const
    {
        QuantizeStatus status;
        if (!validateSurfaces(status, dest, source))
            return status;
        if (m_palette.size != NETSIZE || colors < 1 || colors > NETSIZE)
        {
            status.setError("Expected a full 256-color network and 1..256 output colors.");
            return status;
        }

        const u64 start = Time::us();
        TemporaryBitmap rgba(source, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
        const u64 converted = Time::us();
        ColorQuantizer quantizer(selectRepresentativeColors(rgba, m_palette, colors));
        const u64 selected = Time::us();
        status = quantizer.map(dest, rgba, dithering, multithread);
        status.conversion_ms += (converted - start) / 1000.0;
        status.selection_ms = (selected - converted) / 1000.0;
        status.total_ms = (Time::us() - start) / 1000.0;
        return status;
    }

    QuantizeStatus quantizeToIndexed(const Surface& dest, const Surface& source, const QuantizeOptions& options)
    {
        QuantizeStatus status;
        if (!validateSurfaces(status, dest, source))
            return status;
        if (options.colors < 1 || options.colors > 256 ||
            !(options.quality >= 0 && options.quality <= 1))
        {
            status.setError("Expected 1..256 colors and quality in [0, 1].");
            return status;
        }

        const u64 start = Time::us();
        TemporaryBitmap rgba(source, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
        const u64 converted = Time::us();
        ColorQuantizer trainer(rgba, options.quality);
        const u64 trained = Time::us();
        status = trainer.mapReduced(dest, rgba, options.colors, options.dithering, options.multithread);
        status.samples = trainer.getSampleCount();
        status.conversion_ms += (converted - start) / 1000.0;
        status.training_ms = (trained - converted) / 1000.0;
        status.total_ms = (Time::us() - start) / 1000.0;
        return status;
    }

    std::unique_ptr<Bitmap> quantizeToIndexedBitmap(const Surface& source, int requested_colors,
        bool dither, float quality, const std::string& extension,
        IndexedEncodeTarget* out_target)
    {
        IndexedEncodeTarget target = resolveIndexedEncodeTarget(requested_colors, extension);

        if (out_target)
        {
            *out_target = target;
        }

        auto bitmap = std::make_unique<Bitmap>(source.width, source.height, IndexedFormat(8));
        QuantizeOptions options;
        options.colors = target.color_count;
        options.quality = std::clamp(quality, 0.0f, 1.0f);
        options.dithering = dither;
        const auto status = quantizeToIndexed(*bitmap, source, options);
        if (!status)
            MANGO_EXCEPTION("[ColorQuantizer] {}", status.info);

        bitmap->palette->size = target.table_size;
        for (int i = target.color_count; i < target.table_size; ++i)
            (*bitmap->palette)[i] = Color(0, 0, 0, 0);

        return bitmap;
    }

} // namespace mango::image
