/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cmath>
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <mango/core/endian.hpp>
#include <mango/core/cpuinfo.hpp>
#include <mango/core/thread.hpp>
#include "jpeg.hpp"

namespace mango::image::jpeg
{

    // ----------------------------------------------------------------------------
    // utilities
    // ----------------------------------------------------------------------------

    static inline
    bool isRestartMarker(const u8* p)
    {
        bool is = false;

        if (p[0] == 0xff)
        {
            int index = p[1] - 0xd0;
            is = index >= 0 && index <= 7;
        }

        return is;
    }

    static
    void jpegPrintMemory(const u8* ptr)
    {
        if (isEnable(Print::Debug))
        {
            printf("  Memory: ");

            for (int i = 0; i < 8; ++i)
            {
                printf("%.2x ", ptr[i - 8]);
            }

            printf("| ");

            for (int i = 0; i < 8; ++i)
            {
                printf("%.2x ", ptr[i]);
            }

            printf("\n");
        }
    }

    static
    const SampleFormat g_format_table [] =
    {
        { SampleType::U8_Y,    LuminanceFormat(8, Format::UNORM, 8, 0) },
        { SampleType::U8_BGR,  Format(24, Format::UNORM, Format::BGR, 8, 8, 8) },
        { SampleType::U8_RGB,  Format(24, Format::UNORM, Format::RGB, 8, 8, 8) },
        { SampleType::U8_BGRA, Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8) },
        { SampleType::U8_RGBA, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8) },
    };

    SampleFormat getSampleFormat(const Format& format)
    {
        for (auto sampleFormat : g_format_table)
        {
            if (format == sampleFormat.format)
            {
                return sampleFormat;
            }
        }

        // set default format
        return { SampleType::U8_RGBA, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8) };
    }

    // ----------------------------------------------------------------------------
    // BitBuffer
    // ----------------------------------------------------------------------------

    void BitBuffer::restart()
    {
        data = 0;
        remain = 0;
    }

    void BitBuffer::fill()
    {
        // Six entropy bytes. A 0x00 is the second half of a stuffed 0xFF00, and a
        // 0xFF starts either that pair or a marker (RST). The slow path leaves ptr
        // on the marker so the caller can skip it. Swallowing 0xFF here steps past
        // the marker and the next seek lands on the one after, so every other MCU
        // row is dropped inside a restart task.
#if defined(MANGO_CPU_64BIT) && defined(MANGO_ENABLE_SSE2)
        if (ptr + 8 <= end)
        {
            u64 x = uload64(ptr);
            const __m128i bytes = _mm_set_epi64x(0, x);
            const __m128i special = _mm_or_si128(
                _mm_cmpeq_epi8(bytes, _mm_setzero_si128()),
                _mm_cmpeq_epi8(bytes, _mm_set1_epi8(char(0xff))));
            const u32 mask = _mm_movemask_epi8(special) & 0x3f;
            if (!mask)
            {
                data = (data << 48) | (byteswap(x) >> 16);
                remain += 48;
                ptr += 6;
                return;
            }
        }
#elif defined(MANGO_CPU_64BIT) && defined(MANGO_ENABLE_NEON)
        if (ptr + 8 <= end)
        {
            const u64 x = uload64(ptr);
            constexpr u64 a = 0x0101010101010101ull;
            constexpr u64 m = 0x8080808080808080ull;
            constexpr u64 consumed = 0x0000ffffffffffffull;
            const u64 low = x & consumed;
            const u64 has0 = (low - a) & ~low & m;
            const u64 hasFF = ((~x) - a) & x & m & consumed;
            if (!(has0 | hasFF))
            {
                data = (data << 48) | (byteswap(x) >> 16);
                remain += 48;
                ptr += 6;
                return;
            }
        }
#endif

        while (remain <= (JPEG_REGISTER_BITS - 8))
        {
            const u8* x = ptr;

            int value = ptr < end ? *ptr++ : 0;
            if (value == 0xff)
            {
                int b = ptr < end ? *ptr++ : 0;
                if (b)
                {
                    // Found a marker; keep returning zero until it has been processed
                    ptr = x;
                    value = 0;
                }
            }

            remain += 8;
            data = (data << 8) | value;
        }
    }

    // ----------------------------------------------------------------------------
    // Parser
    // ----------------------------------------------------------------------------

    StreamDecoder::StreamDecoder(ImageDecodeInterface* interface, ConstMemory memory, u32 flags)
        : m_interface(interface)
        , m_memory(memory)
        , quantTableVector(64 * JPEG_MAX_COMPS_IN_SCAN)
    {
        restartInterval = 0;
        restartCounter = 0;

        if (flags & Flags::RELAXED_PARSER)
        {
            m_relaxed_parser = true;
        }

        for (int i = 0; i < JPEG_MAX_COMPS_IN_SCAN; ++i)
        {
            quantTable[i].table = quantTableVector.data() + i * 64;
        }

        // Slots DHT never fills would otherwise have a garbage code-length
        // count. extractEntropy memcpy's that many bytes into a 256-byte table.
        for (int tc = 0; tc < 2; ++tc)
        {
            for (int th = 0; th < JPEG_MAX_COMPS_IN_SCAN; ++th)
            {
                std::memset(decodeState.huffman.table[tc][th].size, 0,
                    sizeof(decodeState.huffman.table[tc][th].size));
            }
        }

        m_sink.surface = nullptr;

        if (isJPEG(m_memory))
        {
            parse(m_memory, false);
        }
        else
        {
            header.setError("Incorrect SOI marker.");
        }
    }

    StreamDecoder::~StreamDecoder()
    {
        for (s16* p : m_coeff_pool)
        {
            aligned_free(p);
        }
        m_coeff_pool.clear();
    }

    void StreamDecoder::setIdctScale(int scale)
    {
        m_idct_scale = (scale == 2 || scale == 4 || scale == 8) ? scale : 1;
    }

    void StreamDecoder::applyOutputScale()
    {
        const int scale = (m_idct_scale == 2 || m_idct_scale == 4 || m_idct_scale == 8) ? m_idct_scale : 1;
        if (scale == 1 || is_lossless || m_precision != 8 || m_file_width <= 0 || m_file_xblock < scale || m_file_yblock < scale)
        {
            processState.samples = 8;
            return;
        }

        processState.samples = 8 / scale;
        m_width = (m_file_width + scale - 1) / scale;
        m_height = (m_file_height + scale - 1) / scale;
        xblock = m_file_xblock / scale;
        yblock = m_file_yblock / scale;

        const int xmask = xblock - 1;
        const int ymask = yblock - 1;
        m_aligned_width = (m_width + xmask) & ~xmask;
        m_aligned_height = (m_height + ymask) & ~ymask;
        xmcu = m_aligned_width / xblock;
        ymcu = m_aligned_height / yblock;
        mcus = xmcu * ymcu;
    }

    void StreamDecoder::setCoeffOrder(CoeffOrder order)
    {
        m_coeff_order = order;
        if (order == CoeffOrder::Spectral)
        {
            ensureSpectralQuantTables();
        }
    }

    void StreamDecoder::setCoeffSink(CoeffSink sink, void* user)
    {
        m_coeff_sink = sink;
        m_coeff_sink_user = user;
    }

    void StreamDecoder::setCoeffStorage(s16* data, size_t samples)
    {
        m_coeff_storage = data;
        m_coeff_storage_samples = data ? samples : 0;
    }

    StreamDecoder::CoeffSpan StreamDecoder::bindCoeffSpan(int mcu_y0, size_t samples)
    {
        const size_t stride = size_t(xmcu) * size_t(blocks_in_mcu) * 64;
        const size_t offset = size_t(mcu_y0) * stride;
        if (!m_coeff_storage || offset + samples > m_coeff_storage_samples)
            return {};
        // *_spectral / arithmetic MCU writers zero each MCU. No band memset.
        return { m_coeff_storage + offset, false };
    }

    void StreamDecoder::discardCoeffSpan(CoeffSpan span)
    {
        if (span.recycle && span.data)
            releaseCoeffBuffer(span.data);
    }

    s16* StreamDecoder::progressiveCoeffBase()
    {
        if (m_coefficients_only && m_coeff_storage)
            return m_coeff_storage;
        return blockVector.data();
    }

    void StreamDecoder::ensureSpectralQuantTables()
    {
        if (quantSpectralVector.size() == quantTableVector.size() && quantSpectralVector.size() > 0)
        {
            return;
        }

        quantSpectralVector.resize(quantTableVector.size());
        for (int t = 0; t < JPEG_MAX_COMPS_IN_SCAN; ++t)
        {
            const s16* natural = quantTable[t].table;
            s16* spectral = quantSpectralVector.data() + t * 64;
            for (int i = 0; i < 64; ++i)
            {
                // DQT file order i landed in natural[zigzag[i]]
                spectral[i] = natural[zigzagTable[i]];
            }
        }
    }

    const s16* StreamDecoder::spectralQuantTable(int index) const
    {
        if (index < 0 || index >= JPEG_MAX_COMPS_IN_SCAN || quantSpectralVector.size() == 0)
        {
            return nullptr;
        }
        return quantSpectralVector.data() + index * 64;
    }

    void StreamDecoder::selectEntropyDecode()
    {
        // Progressive / multiscan accumulate into blockVector in Natural order.
        // Baseline Spectral coeff path uses *_spectral MCU writers (no zigzag scatter).
        const bool spectral = m_coefficients_only &&
            m_coeff_order == CoeffOrder::Spectral &&
            !is_progressive && !is_multiscan;

        if (decodeState.is_arithmetic)
        {
            decodeState.decode = spectral ? arith_decode_mcu_spectral : arith_decode_mcu;
        }
        else
        {
            decodeState.decode = spectral ? huff_decode_mcu_spectral : huff_decode_mcu;
        }
    }

    s16* StreamDecoder::acquireCoeffBuffer(size_t samples)
    {
        const size_t bytes = samples * sizeof(s16);
        std::lock_guard<std::mutex> lock(m_coeff_pool_mutex);

        if (bytes > m_coeff_pool_bytes)
        {
            for (s16* p : m_coeff_pool)
            {
                aligned_free(p);
            }
            m_coeff_pool.clear();
            m_coeff_pool_bytes = bytes;
        }

        if (!m_coeff_pool.empty())
        {
            s16* p = m_coeff_pool.back();
            m_coeff_pool.pop_back();
            return p;
        }

        return reinterpret_cast<s16*>(aligned_malloc(m_coeff_pool_bytes, 64));
    }

    void StreamDecoder::releaseCoeffBuffer(s16* data)
    {
        if (!data)
        {
            return;
        }

        std::lock_guard<std::mutex> lock(m_coeff_pool_mutex);
        m_coeff_pool.push_back(data);
    }

    void StreamDecoder::emitCoeffBand(s16* data, size_t samples, int mcu_y0, int mcu_y1, bool last, bool recycle)
    {
        if (!m_coeff_sink || !data)
        {
            if (recycle)
                releaseCoeffBuffer(data);
            return;
        }

        CoeffView view;
        view.data = data;
        view.samples = samples;
        view.mcu_y0 = mcu_y0;
        view.mcu_y1 = mcu_y1;
        view.last = last;

        // Index under the lock. The sink runs unlocked so workers that finish
        // out of order can publish their own coefficient ranges concurrently.
        {
            std::lock_guard<std::mutex> lock(m_coeff_emit_mutex);
            view.index = m_coeff_band_index++;
        }
        m_coeff_sink(view, m_coeff_sink_user);

        // Internal bands are reusable once the callback returns. Caller storage
        // (setCoeffStorage) is never recycled here.
        if (recycle)
            releaseCoeffBuffer(data);
    }

    // ----------------------------------------------------------------------------
    // UltraHDR gain map collapse
    // ----------------------------------------------------------------------------

    static inline
    float srgbToLinear(float c)
    {
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    void applyGainMap(const Surface& dest, const Surface& base, const Surface& gain,
                      const GainMapMetadata& metadata, ImageDecodeInterface* interface)
    {
        const int width = dest.width;
        const int height = dest.height;

        // sRGB EOTF: 8-bit base sample -> scene linear
        float srgbLinear[256];
        for (int i = 0; i < 256; ++i)
        {
            srgbLinear[i] = srgbToLinear(i / 255.0f);
        }

        // per-channel gain factor LUT (full HDR rendition: display weight = 1)
        float gainFactor[3][256];
        for (int c = 0; c < 3; ++c)
        {
            const float lo = metadata.gainMapMin[c];
            const float hi = metadata.gainMapMax[c];
            const float gamma = metadata.gainMapGamma[c];
            const float invGamma = gamma != 0.0f ? 1.0f / gamma : 1.0f;

            for (int i = 0; i < 256; ++i)
            {
                float g = i / 255.0f;
                if (gamma != 1.0f)
                {
                    g = std::pow(g, invGamma);
                }
                const float logBoost = lo * (1.0f - g) + hi * g;
                gainFactor[c][i] = std::exp2(logBoost);
            }
        }

        // when metadata is identical across channels (single-channel gain map)
        // the map is gray and one sample drives all three channels
        const bool singleChannel =
            metadata.gainMapMin[0] == metadata.gainMapMin[1] && metadata.gainMapMin[1] == metadata.gainMapMin[2] &&
            metadata.gainMapMax[0] == metadata.gainMapMax[1] && metadata.gainMapMax[1] == metadata.gainMapMax[2] &&
            metadata.gainMapGamma[0] == metadata.gainMapGamma[1] && metadata.gainMapGamma[1] == metadata.gainMapGamma[2];

        // base rendition is the HDR image (gain map recovers SDR); we already want
        // HDR so pass the base through unchanged. UltraHDR base images are SDR.
        const bool baseIsHDR = metadata.baseRenditionIsHDR;

        const int gw = gain.width;
        const int gh = gain.height;
        const bool sameSize = (gw == width && gh == height);
        const float scaleX = float(gw) / float(width);
        const float scaleY = float(gh) / float(height);

        ConcurrentQueue queue("jpeg.ultrahdr");

        const int bandHeight = 64;

        for (int y0 = 0; y0 < height; y0 += bandHeight)
        {
            const int y1 = std::min(y0 + bandHeight, height);

            queue.enqueue([&, y0, y1]
            {
                if (interface && interface->cancelled)
                {
                    return;
                }

                // bilinear sample of a gain map channel at fractional (fx, fy),
                // returned in [0, 255]
                auto sampleGain = [&] (float fx, float fy, int c) -> float
                {
                    if (fx < 0.0f) fx = 0.0f;
                    if (fy < 0.0f) fy = 0.0f;
                    float maxX = float(gw - 1);
                    float maxY = float(gh - 1);
                    if (fx > maxX) fx = maxX;
                    if (fy > maxY) fy = maxY;

                    const int x0 = int(fx);
                    const int y0g = int(fy);
                    const int x1 = std::min(x0 + 1, gw - 1);
                    const int y1g = std::min(y0g + 1, gh - 1);
                    const float tx = fx - float(x0);
                    const float ty = fy - float(y0g);

                    const u8* r0 = gain.address(0, y0g);
                    const u8* r1 = gain.address(0, y1g);
                    const float a = float(r0[x0 * 4 + c]);
                    const float b = float(r0[x1 * 4 + c]);
                    const float cc = float(r1[x0 * 4 + c]);
                    const float d = float(r1[x1 * 4 + c]);
                    const float top = a + (b - a) * tx;
                    const float bot = cc + (d - cc) * tx;
                    return top + (bot - top) * ty;
                };

                // interpolate the gain factor LUT at a fractional 8-bit position
                auto factorFromSample = [&] (float s255, int c) -> float
                {
                    if (s255 < 0.0f) s255 = 0.0f;
                    if (s255 > 255.0f) s255 = 255.0f;
                    const int i0 = int(s255);
                    const int i1 = std::min(i0 + 1, 255);
                    const float t = s255 - float(i0);
                    return gainFactor[c][i0] + (gainFactor[c][i1] - gainFactor[c][i0]) * t;
                };

                for (int y = y0; y < y1; ++y)
                {
                    const u8* baseRow = base.address(0, y);
                    float16* destRow = dest.address<float16>(0, y);
                    const float fy = sameSize ? float(y) : ((float(y) + 0.5f) * scaleY - 0.5f);

                    for (int x = 0; x < width; ++x)
                    {
                        const u8* bp = baseRow + x * 4;
                        const float fx = sameSize ? float(x) : ((float(x) + 0.5f) * scaleX - 0.5f);

                        if (baseIsHDR)
                        {
                            destRow[x * 4 + 0] = float16(srgbLinear[bp[0]]);
                            destRow[x * 4 + 1] = float16(srgbLinear[bp[1]]);
                            destRow[x * 4 + 2] = float16(srgbLinear[bp[2]]);
                            destRow[x * 4 + 3] = float16(1.0f);
                            continue;
                        }

                        if (singleChannel)
                        {
                            const float s = sampleGain(fx, fy, 0);
                            for (int c = 0; c < 3; ++c)
                            {
                                const float lin = srgbLinear[bp[c]];
                                const float factor = factorFromSample(s, c);
                                const float hdr = (lin + metadata.offsetSdr[c]) * factor - metadata.offsetHdr[c];
                                destRow[x * 4 + c] = float16(hdr);
                            }
                        }
                        else
                        {
                            for (int c = 0; c < 3; ++c)
                            {
                                const float lin = srgbLinear[bp[c]];
                                const float s = sampleGain(fx, fy, c);
                                const float factor = factorFromSample(s, c);
                                const float hdr = (lin + metadata.offsetSdr[c]) * factor - metadata.offsetHdr[c];
                                destRow[x * 4 + c] = float16(hdr);
                            }
                        }

                        destRow[x * 4 + 3] = float16(1.0f);
                    }
                }

                if (interface)
                {
                    const float progress = float(y1) / float(height);
                    ImageDecodeRect rect { 0, y0, width, y1 - y0, progress };
                    interface->clipAndDispatch(dest, rect);
                }
            });
        }

        queue.wait();
    }

    void applyAppleGainMap(const Surface& dest, const Surface& base, const Surface& gain,
                           float headroom, ImageDecodeInterface* interface)
    {
        const int width = dest.width;
        const int height = dest.height;

        // base (Display-P3) sample -> linear; P3 shares the sRGB transfer curve
        float toLinear[256];
        for (int i = 0; i < 256; ++i)
        {
            toLinear[i] = srgbToLinear(i / 255.0f);
        }

        // Apple linear-blend reconstruction: L_hdr = L_sdr * (1 + (headroom - 1) * g)
        const float boost = headroom - 1.0f;

        const int gw = gain.width;
        const int gh = gain.height;
        const bool sameSize = (gw == width && gh == height);
        const float scaleX = float(gw) / float(width);
        const float scaleY = float(gh) / float(height);

        ConcurrentQueue queue("jpeg.ultrahdr.apple");

        const int bandHeight = 64;

        for (int y0 = 0; y0 < height; y0 += bandHeight)
        {
            const int y1 = std::min(y0 + bandHeight, height);

            queue.enqueue([&, y0, y1]
            {
                if (interface && interface->cancelled)
                {
                    return;
                }

                // the gain map is single channel (grayscale); sample channel 0
                auto sampleGain = [&] (float fx, float fy) -> float
                {
                    if (fx < 0.0f) fx = 0.0f;
                    if (fy < 0.0f) fy = 0.0f;
                    const float maxX = float(gw - 1);
                    const float maxY = float(gh - 1);
                    if (fx > maxX) fx = maxX;
                    if (fy > maxY) fy = maxY;

                    const int x0 = int(fx);
                    const int y0g = int(fy);
                    const int x1 = std::min(x0 + 1, gw - 1);
                    const int y1g = std::min(y0g + 1, gh - 1);
                    const float tx = fx - float(x0);
                    const float ty = fy - float(y0g);

                    const u8* r0 = gain.address(0, y0g);
                    const u8* r1 = gain.address(0, y1g);
                    const float a = float(r0[x0 * 4]);
                    const float b = float(r0[x1 * 4]);
                    const float cc = float(r1[x0 * 4]);
                    const float d = float(r1[x1 * 4]);
                    const float top = a + (b - a) * tx;
                    const float bot = cc + (d - cc) * tx;
                    return (top + (bot - top) * ty) / 255.0f;
                };

                for (int y = y0; y < y1; ++y)
                {
                    const u8* baseRow = base.address(0, y);
                    float16* destRow = dest.address<float16>(0, y);
                    const float fy = sameSize ? float(y) : ((float(y) + 0.5f) * scaleY - 0.5f);

                    for (int x = 0; x < width; ++x)
                    {
                        const u8* bp = baseRow + x * 4;
                        const float fx = sameSize ? float(x) : ((float(x) + 0.5f) * scaleX - 0.5f);
                        const float g = sampleGain(fx, fy);
                        const float mult = 1.0f + boost * g;

                        destRow[x * 4 + 0] = float16(toLinear[bp[0]] * mult);
                        destRow[x * 4 + 1] = float16(toLinear[bp[1]] * mult);
                        destRow[x * 4 + 2] = float16(toLinear[bp[2]] * mult);
                        destRow[x * 4 + 3] = float16(1.0f);
                    }
                }

                if (interface)
                {
                    const float progress = float(y1) / float(height);
                    ImageDecodeRect rect { 0, y0, width, y1 - y0, progress };
                    interface->clipAndDispatch(dest, rect);
                }
            });
        }

        queue.wait();
    }

    // ----------------------------------------------------------------------------
    // entropy scan
    // ----------------------------------------------------------------------------

    // First 0xff in [p, end - 1) followed by a non-zero byte, or nullptr. Stuffed
    // 0xff 0x00 pairs are skipped without leaving the vector loop.
    static
    const u8* findMarkerCandidate(const u8* p, const u8* end)
    {
#if defined(MANGO_ENABLE_SSE2)
        const __m128i ff = _mm_set1_epi8(-1);
        const __m128i zero = _mm_setzero_si128();
        while (end - p >= 17)
        {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
            const __m128i n = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 1));
            const __m128i hit = _mm_andnot_si128(_mm_cmpeq_epi8(n, zero), _mm_cmpeq_epi8(v, ff));
            const u32 mask = u32(_mm_movemask_epi8(hit));
            if (mask)
                return p + u32_tzcnt(mask);
            p += 16;
        }
#elif defined(MANGO_ENABLE_NEON64)
        const uint8x16_t ff = vdupq_n_u8(0xff);
        while (end - p >= 17)
        {
            const uint8x16_t v = vld1q_u8(p);
            const uint8x16_t n = vld1q_u8(p + 1);
            const uint8x16_t hit = vandq_u8(vceqq_u8(v, ff), vtstq_u8(n, n));
            const u64 mask = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(hit), 4)), 0);
            if (mask)
                return p + (u64_tzcnt(mask) >> 2);
            p += 16;
        }
#endif

        for ( ; p + 1 < end; ++p)
        {
            if (p[0] == 0xff && p[1] != 0)
                return p;
        }

        return nullptr;
    }

    // ----------------------------------------------------------------------------
    // UltraHDR detection helpers
    // ----------------------------------------------------------------------------

    // Walk markers from the start of a JPEG stream and return the offset just past
    // the primary image's EOI, correctly skipping APPn/table segments and entropy
    // byte-stuffing so an embedded thumbnail's EOI is not mistaken for the end.
    static
    const u8* findPrimaryEnd(ConstMemory memory)
    {
        const u8* p = memory.address;
        const u8* end = memory.address + memory.size;

        if (p + 2 > end)
            return end;

        p += 2; // skip SOI

        while (p + 2 <= end)
        {
            if (p[0] != 0xff)
            {
                ++p;
                continue;
            }

            const u8 m = p[1];

            if (m == 0xff)
            {
                ++p; // fill byte
                continue;
            }

            if (m == 0x01 || (m >= 0xd0 && m <= 0xd7))
            {
                p += 2; // TEM / RSTn (standalone)
                continue;
            }

            if (m == 0xd9)
                return p + 2; // EOI

            if (m == 0xd8)
            {
                p += 2; // unexpected nested SOI; skip
                continue;
            }

            if (p + 4 > end)
                return end;

            const u32 len = (u32(p[2]) << 8) | p[3];

            if (m == 0xda) // SOS: scan entropy coded data
            {
                p = p + 2 + len;

                while (p < end)
                {
                    p = findMarkerCandidate(p, end);
                    if (!p)
                        return end;

                    const u8 mm = p[1];

                    if (mm == 0xff || (mm >= 0xd0 && mm <= 0xd7))
                    {
                        p += 2; // fill / RSTn
                        continue;
                    }

                    if (mm == 0xd9)
                        return p + 2; // EOI

                    // another scan or tables between scans
                    if (p + 4 > end)
                        return end;

                    const u32 l2 = (u32(p[2]) << 8) | p[3];
                    p = p + 2 + l2;
                }

                return end;
            }

            p = p + 2 + len;
        }

        return end;
    }

    static
    const u8* findNextSOI(const u8* from, const u8* end)
    {
        for (const u8* q = from; q + 2 <= end; ++q)
        {
            if (q[0] == 0xff && q[1] == 0xd8)
                return q;
        }

        return nullptr;
    }

    static
    const u8* findBytes(const u8* p, const u8* end, const char* needle, size_t n)
    {
        if (n == 0 || size_t(end - p) < n)
            return nullptr;

        const u8* last = end - n;

        for (const u8* q = p; q <= last; ++q)
        {
            if (q[0] == u8(needle[0]) && !std::memcmp(q, needle, n))
                return q;
        }

        return nullptr;
    }

    // Walk the marker segments of a JPEG stream starting at its SOI and return
    // the first SOS (or EOI / end). Entropy data is never touched, so the result
    // bounds the stream's metadata: APPn, tables and frame header.
    static
    const u8* findFirstSOS(const u8* p, const u8* end)
    {
        if (p + 2 > end)
            return end;

        p += 2; // SOI

        while (p + 4 <= end)
        {
            if (p[0] != 0xff || p[1] == 0xff)
            {
                ++p;
                continue;
            }

            const u8 m = p[1];
            if (m == 0xda || m == 0xd9)
                return p;

            if (m == 0x01 || m == 0xd8 || (m >= 0xd0 && m <= 0xd7))
            {
                p += 2;
                continue;
            }

            p += 2 + bigEndian::uload16(p + 2);
        }

        return end;
    }

    // Secondary images listed in an MPF index (CIPA DC-007): a TIFF header with
    // an MPEntry tag (0xb002), 16 bytes per image whose data offset is relative
    // to the TIFF header; the primary image has offset 0.
    static
    void findMpfImages(ConstMemory mpf, const u8* fstart, const u8* fend, std::vector<const u8*>& images)
    {
        const u8* base = mpf.address;
        const size_t size = mpf.size;
        if (!base || size < 8)
            return;

        bool little;
        if (base[0] == 'I' && base[1] == 'I')
            little = true;
        else if (base[0] == 'M' && base[1] == 'M')
            little = false;
        else
            return;

        auto load16 = [&] (size_t offset) -> u32
        {
            return little ? littleEndian::uload16(base + offset) : bigEndian::uload16(base + offset);
        };

        auto load32 = [&] (size_t offset) -> u32
        {
            return little ? littleEndian::uload32(base + offset) : bigEndian::uload32(base + offset);
        };

        const size_t ifd = load32(4);
        if (ifd + 2 > size)
            return;

        const u32 count = load16(ifd);
        for (u32 i = 0; i < count; ++i)
        {
            const size_t entry = ifd + 2 + size_t(i) * 12;
            if (entry + 12 > size)
                return;

            if (load16(entry) != 0xb002)
                continue;

            const size_t bytes = load32(entry + 4);
            const size_t offset = load32(entry + 8);
            if (bytes % 16 || offset > size || bytes > size - offset)
                return;

            for (size_t k = 0; k < bytes / 16; ++k)
            {
                const size_t image_offset = load32(offset + k * 16 + 8);
                if (!image_offset)
                    continue;

                const u8* soi = base + image_offset;
                if (soi >= fstart && soi < fend && fend - soi >= 2 && soi[0] == 0xff && soi[1] == 0xd8)
                    images.push_back(soi);
            }
            return;
        }
    }

    // Parse a scalar XMP value, accepting either the attribute form
    // (prefix:Name="value") or the element form (<prefix:Name>value</...>).
    static
    bool parseXmpFloat(const u8* start, const u8* end, const char* token, float& out)
    {
        const size_t token_length = std::strlen(token);
        const u8* p = findBytes(start, end, token, token_length);
        if (!p)
            return false;

        p += token_length;

        // skip to the value delimiter
        while (p < end && *p != '"' && *p != '>')
            ++p;

        if (p >= end)
            return false;

        const u8 closing = (*p == '"') ? u8('"') : u8('<');
        ++p;

        const u8* vstart = p;
        while (p < end && *p != closing)
            ++p;

        if (p >= end)
            return false;

        std::string value(reinterpret_cast<const char*>(vstart), size_t(p - vstart));
        try
        {
            out = std::stof(value);
        }
        catch (...)
        {
            return false;
        }

        return true;
    }

    static inline
    bool xmlIsSpace(u8 c)
    {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }

    static
    bool toFloat(const u8* s, const u8* e, float& out)
    {
        while (s < e && xmlIsSpace(*s))
            ++s;

        if (s >= e)
            return false;

        std::string value(reinterpret_cast<const char*>(s), size_t(e - s));
        try
        {
            out = std::stof(value); // tolerates trailing whitespace / markup
        }
        catch (...)
        {
            return false;
        }

        return true;
    }

    // Parse a possibly per-channel XMP value into out[3]. Accepts the attribute form
    // (name="v"), a scalar element (<name>v</name>), and the per-channel rdf:Seq list
    // (<name><rdf:Seq><rdf:li>r</rdf:li><rdf:li>g</rdf:li><rdf:li>b</rdf:li></rdf:Seq></name>),
    // which is what Adobe / Lightroom write. A scalar is replicated to all channels.
    // Returns the number of components found (0 = absent).
    static
    int parseXmpVec3(const u8* start, const u8* end, const std::string& name, float out[3])
    {
        const u8* p = findBytes(start, end, name.c_str(), name.size());
        if (!p)
            return 0;

        p += name.size();

        while (p < end && xmlIsSpace(*p))
            ++p;

        if (p >= end)
            return 0;

        if (*p == '=')
        {
            // attribute form: ="value" (or ='value')
            ++p;
            while (p < end && *p != '"' && *p != '\'')
                ++p;
            if (p >= end)
                return 0;

            const u8 quote = *p++;
            const u8* v = p;
            while (p < end && *p != quote)
                ++p;
            if (p >= end)
                return 0;

            float f;
            if (!toFloat(v, p, f))
                return 0;

            out[0] = out[1] = out[2] = f;
            return 1;
        }

        if (*p != '>')
            return 0;

        ++p;

        // bound the element by its closing tag
        const std::string closeTag = "</" + name + ">";
        const u8* close = findBytes(p, end, closeTag.c_str(), closeTag.size());
        const u8* region_end = close ? close : end;

        // per-channel rdf:Seq list
        int n = 0;
        const u8* q = p;
        while (n < 3)
        {
            const u8* li = findBytes(q, region_end, "<rdf:li>", 8);
            if (!li)
                break;
            li += 8;

            const u8* li_end = findBytes(li, region_end, "</rdf:li>", 9);
            if (!li_end)
                break;

            float f;
            if (toFloat(li, li_end, f))
                out[n++] = f;

            q = li_end + 9;
        }

        if (n == 0)
        {
            // scalar element text
            float f;
            if (!toFloat(p, region_end, f))
                return 0;

            out[0] = out[1] = out[2] = f;
            return 1;
        }

        // replicate trailing channel if fewer than three were present
        for (int i = n; i < 3; ++i)
            out[i] = out[n - 1];

        return n;
    }

    // Read a single SRATIONAL/RATIONAL tag from the Apple MakerNote ("Apple iOS"
    // big-endian IFD; value offsets are relative to the MakerNote start).
    static
    bool readAppleMakerRational(const u8* maker, const u8* end, u16 wanted, float& out)
    {
        if (maker + 16 > end)
            return false;

        // layout: "Apple iOS\0\0\x01" (12 bytes), byte order (2), IFD count (2), entries
        const bool big = maker[12] == 'M';

        auto read16 = [big] (const u8* q) -> u16
        {
            return big ? bigEndian::uload16(q) : littleEndian::uload16(q);
        };
        auto read32 = [big] (const u8* q) -> u32
        {
            return big ? bigEndian::uload32(q) : littleEndian::uload32(q);
        };

        const u16 count = read16(maker + 14);
        const u8* entry = maker + 16;

        for (u16 i = 0; i < count; ++i, entry += 12)
        {
            if (entry + 12 > end)
                break;

            const u16 tag = read16(entry);
            if (tag != wanted)
                continue;

            const u32 offset = read32(entry + 8);
            const u8* value = maker + offset;
            if (value + 8 > end)
                return false;

            const s32 numerator = s32(read32(value));
            const s32 denominator = s32(read32(value + 4));
            if (denominator == 0)
                return false;

            out = float(numerator) / float(denominator);
            return true;
        }

        return false;
    }

    // Derive the Apple HDR headroom (linear ratio) from MakerNote keys 33 and 48,
    // used when the "new" XMP HDRGainMapHeadroom is absent (older captures).
    static
    bool appleHeadroomFromMakerNote(const u8* start, const u8* end, float& headroom)
    {
        const u8 magic[] = { 'A', 'p', 'p', 'l', 'e', ' ', 'i', 'O', 'S', 0, 0, 0x01 };
        const u8* maker = findBytes(start, end, reinterpret_cast<const char*>(magic), sizeof(magic));
        if (!maker)
            return false;

        float maker33 = 0.0f;
        float maker48 = 0.0f;
        if (!readAppleMakerRational(maker, end, 33, maker33))
            return false;
        readAppleMakerRational(maker, end, 48, maker48); // optional; defaults to 0

        float stops;
        if (maker33 < 1.0f)
        {
            stops = (maker48 <= 0.01f) ? (-20.0f * maker48 + 1.601f)
                                       : (-0.101f * maker48 + 1.601f);
        }
        else
        {
            stops = (maker48 <= 0.01f) ? (-70.0f * maker48 + 3.0f)
                                       : (-0.303f * maker48 + 2.303f);
        }

        if (stops < 0.0f)
            stops = 0.0f;

        headroom = std::exp2(stops);
        return true;
    }

    // Identify the RGB primaries of an embedded ICC profile by matching its
    // RGB-to-PCS matrix (the rXYZ/gXYZ/bXYZ tags, D50-adapted) against the known
    // color spaces. The matrix is a reliable discriminator even when the profile
    // 'desc' is empty, which is common for camera-generated UltraHDR captures.
    // Returns Unspecified when there is no profile or no confident match.
    static
    ColorPrimaries primariesFromICC(const u8* data, size_t size)
    {
        if (!data || size < 132)
            return ColorPrimaries::Unspecified;

        auto u32be = [] (const u8* p) -> u32
        {
            return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
        };

        auto s15f16 = [] (const u8* p) -> float
        {
            return float(s32(u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | u32(p[3]))) / 65536.0f;
        };

        const u32 ntags = u32be(data + 128);
        if (size_t(ntags) > (size - 132) / 12)
            return ColorPrimaries::Unspecified;

        auto findTag = [&] (const char* sig) -> const u8*
        {
            const u8* table = data + 132;
            for (u32 i = 0; i < ntags; ++i)
            {
                const u8* entry = table + i * 12;
                if (!std::memcmp(entry, sig, 4))
                {
                    const u32 off = u32be(entry + 4);
                    const u32 sz = u32be(entry + 8);
                    if (sz >= 20 && off <= size && sz <= size - off)
                        return data + off;
                }
            }
            return nullptr;
        };

        const u8* r = findTag("rXYZ");
        const u8* g = findTag("gXYZ");
        const u8* b = findTag("bXYZ");
        if (!r || !g || !b)
            return ColorPrimaries::Unspecified;

        // XYZType: signature (4) + reserved (4) + XYZNumber (3 x s15Fixed16)
        const float m[9] =
        {
            s15f16(r + 8), s15f16(r + 12), s15f16(r + 16),
            s15f16(g + 8), s15f16(g + 12), s15f16(g + 16),
            s15f16(b + 8), s15f16(b + 12), s15f16(b + 16),
        };

        struct Reference
        {
            ColorPrimaries primaries;
            float m[9];
        };

        static const Reference references[] =
        {
            { ColorPrimaries::BT709,     { 0.4360f, 0.2225f,  0.0139f, 0.3851f, 0.7169f, 0.0971f, 0.1431f, 0.0606f, 0.7139f } },
            { ColorPrimaries::DisplayP3, { 0.5151f, 0.2412f, -0.0011f, 0.2920f, 0.6922f, 0.0419f, 0.1571f, 0.0666f, 0.7845f } },
            { ColorPrimaries::BT2020,    { 0.6734f, 0.2789f, -0.0019f, 0.1656f, 0.6757f, 0.0299f, 0.1250f, 0.0454f, 0.7967f } },
            { ColorPrimaries::AdobeRGB,  { 0.6097f, 0.3111f,  0.0195f, 0.2052f, 0.6257f, 0.0609f, 0.1492f, 0.0632f, 0.7446f } },
        };

        ColorPrimaries best = ColorPrimaries::Unspecified;
        float best_dist = 0.005f; // sum of squared component differences

        for (const Reference& ref : references)
        {
            float dist = 0.0f;
            for (int i = 0; i < 9; ++i)
            {
                const float diff = m[i] - ref.m[i];
                dist += diff * diff;
            }

            if (dist < best_dist)
            {
                best_dist = dist;
                best = ref.primaries;
            }
        }

        return best;
    }

    // ----------------------------------------------------------------------------
    // Parser
    // ----------------------------------------------------------------------------

    Parser::Parser(ImageDecodeInterface* interface, ConstMemory memory, u32 flags)
        : m_interface(interface)
        , m_base(interface, memory, flags)
        , header(m_base.header)
        , exif_memory(m_base.exif_memory)
        , icc_buffer(m_base.icc_buffer)
    {
        detectUltraHDR(memory);
    }

    Parser::~Parser()
    {
    }

    void Parser::setMemory(ConstMemory memory)
    {
        m_gainmap_kind = GainMapKind::None;
        m_gainmap.reset();
        m_base.setMemory(memory);
        detectUltraHDR(memory);
    }

    void Parser::setSourceIcc(ConstMemory icc)
    {
        m_base.setSourceIcc(icc);
    }

    void Parser::detectUltraHDR(ConstMemory memory)
    {
        if (!m_base.header)
            return;

        const u8* fstart = memory.address;
        const u8* fend = memory.address + memory.size;

        // Both conventions append the gain map as a second JPEG after the primary
        // image and index it with MPF. Without an index only an XMP container
        // (Adobe GContainer) can describe one, and only then is the primary
        // image's entropy data walked to find its end. Ordinary single-image
        // files are decided from their metadata alone.
        std::vector<const u8*> candidates;
        findMpfImages(m_base.mpfIndex(), fstart, fend, candidates);
        if (candidates.empty())
        {
            if (!m_base.gainMapContainer())
                return;

            const u8* soi = findNextSOI(findPrimaryEnd(memory), fend);
            if (!soi)
                return;
            candidates.push_back(soi);
        }

        // Signals and gain map parameters live in the metadata (APPn segments)
        // of the primary image and of the gain map image.
        const u8* primary_meta = findFirstSOS(fstart, fend);
        const u8* soi = nullptr;
        const u8* gain_meta = nullptr;
        bool isoSignal = false;
        bool appleSignal = false;

        for (const u8* candidate : candidates)
        {
            const u8* candidate_meta = findFirstSOS(candidate, fend);
            auto signal = [&] (const char* needle, size_t n)
            {
                return findBytes(fstart, primary_meta, needle, n) || findBytes(candidate, candidate_meta, needle, n);
            };

            // require a recognized gain map signal to avoid false positives on generic
            // multi-picture (MPF) JPEGs that carry an unrelated second image
            isoSignal = signal("hdr-gain-map", 12) || signal("hdrgm:", 6);
            appleSignal = signal("aux:hdrgainmap", 14) || signal("HDRGainMap:", 11);
            if (isoSignal || appleSignal)
            {
                soi = candidate;
                gain_meta = candidate_meta;
                break;
            }
        }

        if (!soi)
            return;

        // First match in the primary metadata, then in the gain map's.
        auto xmpVec3 = [&] (const char* token, float (&out)[3])
        {
            return parseXmpVec3(fstart, primary_meta, token, out) || parseXmpVec3(soi, gain_meta, token, out);
        };

        auto xmpBytes = [&] (const char* needle, size_t n)
        {
            const u8* q = findBytes(fstart, primary_meta, needle, n);
            if (q)
                return std::make_pair(q, primary_meta);
            q = findBytes(soi, gain_meta, needle, n);
            return std::make_pair(q, gain_meta);
        };

        ConstMemory gainMemory(soi, size_t(fend - soi));

        auto gm = std::make_unique<StreamDecoder>(m_interface, gainMemory, 0);
        if (!gm->header)
            return;

        if (isoSignal)
        {
            // ISO 21496-1 / Adobe "hdrgm": gather metadata (writers place it in the
            // base or gain map XMP); absent fields keep their spec defaults. The
            // gain map shaping values may be per-channel (Adobe rdf:Seq lists).
            GainMapMetadata meta;
            float v3[3];

            auto copy3 = [] (float (&dst)[3], const float src[3])
            {
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
            };

            if (xmpVec3("hdrgm:GainMapMin", v3)) copy3(meta.gainMapMin, v3);
            if (xmpVec3("hdrgm:GainMapMax", v3)) copy3(meta.gainMapMax, v3);
            if (xmpVec3("hdrgm:Gamma", v3)) copy3(meta.gainMapGamma, v3);
            if (xmpVec3("hdrgm:OffsetSDR", v3)) copy3(meta.offsetSdr, v3);
            if (xmpVec3("hdrgm:OffsetHDR", v3)) copy3(meta.offsetHdr, v3);
            if (xmpVec3("hdrgm:HDRCapacityMin", v3)) meta.hdrCapacityMin = v3[0];
            if (xmpVec3("hdrgm:HDRCapacityMax", v3)) meta.hdrCapacityMax = v3[0];

            const auto [base_is_hdr, region_end] = xmpBytes("BaseRenditionIsHDR", 18);
            if (base_is_hdr)
            {
                const u8* tail = std::min(base_is_hdr + 64, region_end);
                meta.baseRenditionIsHDR = findBytes(base_is_hdr, tail, "True", 4) != nullptr;
            }

            m_gainmap = std::move(gm);
            m_gainmap_meta = meta;
            m_gainmap_kind = GainMapKind::ISO;

            // result is scene-linear in the base image's primaries; honor the base
            // ICC when present (e.g. Samsung tags Display-P3), default to Rec.709.
            // Conversion to the client's working space is left to linearize().
            ColorPrimaries primaries = primariesFromICC(icc_buffer.data(), icc_buffer.size());
            if (primaries == ColorPrimaries::Unspecified)
                primaries = ColorPrimaries::BT709;

            header.format = Format(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16);
            header.color = ColorInfo { .primaries = primaries, .transfer = TransferFunction::Linear };
            header.linear = true;
        }
        else
        {
            // Apple HDRGainMap: prefer the explicit XMP headroom, fall back to the
            // MakerNote-derived value used by older captures
            float headroom = 0.0f;
            bool found = parseXmpFloat(fstart, primary_meta, "HDRGainMap:HDRGainMapHeadroom", headroom) ||
                         parseXmpFloat(soi, gain_meta, "HDRGainMap:HDRGainMapHeadroom", headroom);
            if (!found)
            {
                // the MakerNote sits in the primary image's Exif
                found = appleHeadroomFromMakerNote(fstart, primary_meta, headroom);
            }

            // without a usable headroom there is nothing to reconstruct
            if (!found || headroom <= 1.0f)
                return;

            m_gainmap = std::move(gm);
            m_apple_headroom = headroom;
            m_gainmap_kind = GainMapKind::Apple;

            // result is scene-linear in the file's native (Display-P3) primaries;
            // any conversion is left to the client (ColorInfo carries the signalling)
            header.format = Format(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16);
            header.color = ColorInfo { .primaries = ColorPrimaries::DisplayP3, .transfer = TransferFunction::Linear };
            header.linear = true;
        }
    }

    ImageDecodeStatus Parser::decodeUltraHDR(const Surface& target, const ImageDecodeOptions& options)
    {
        ImageDecodeStatus status;

        const int width = m_base.header.width;
        const int height = m_base.header.height;

        const Format rgba8(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        Bitmap baseImage(width, height, rgba8);
        Bitmap gainImage(m_gainmap->header.width, m_gainmap->header.height, rgba8);

        // decode both streams into known RGBA8 scratch surfaces; suppress the
        // client callback during this intermediate work (cancellation still works)
        ImageDecodeCallback saved;
        if (m_interface)
        {
            saved = m_interface->callback;
            m_interface->callback = nullptr;
        }

        ImageDecodeStatus base_status;
        ImageDecodeStatus gain_status;

        if (options.multithread)
        {
            // The two streams are completely isolated: separate decoders, scratch
            // surfaces and source ranges (the only shared state is m_interface, whose
            // callback is suppressed and whose 'cancelled' flag is read-only here).
            // Decode them on separate threads so their serial entropy phases overlap
            // instead of running back to back; each still fans its own blocks out to
            // the shared thread pool. (We use a dedicated thread rather than enqueuing
            // onto a ConcurrentQueue because the pool pins a nested queue to a single
            // worker, which would serialize the gain map's internal decode.)
            std::thread gainThread([&]
            {
                gain_status = m_gainmap->decode(gainImage, options);
            });

            base_status = m_base.decode(baseImage, options);
            gainThread.join();
        }
        else
        {
            base_status = m_base.decode(baseImage, options);
            gain_status = m_gainmap->decode(gainImage, options);
        }

        if (m_interface)
        {
            m_interface->callback = saved;
        }

        if (!base_status)
        {
            status.setError(base_status.info);
            return status;
        }

        if (!gain_status)
        {
            status.setError(gain_status.info);
            return status;
        }

        const Format f16(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16);

        const bool passthrough =
            target.format == f16 && target.width >= width && target.height >= height;

        std::unique_ptr<Bitmap> scratch;
        const Surface* sink = &target;
        if (!passthrough)
        {
            scratch = std::make_unique<Bitmap>(width, height, f16);
            sink = scratch.get();
        }

        ImageDecodeInterface* collapseInterface = passthrough ? m_interface : nullptr;

        if (m_gainmap_kind == GainMapKind::Apple)
        {
            applyAppleGainMap(*sink, baseImage, gainImage, m_apple_headroom, collapseInterface);
        }
        else
        {
            applyGainMap(*sink, baseImage, gainImage, m_gainmap_meta, collapseInterface);
        }

        if (passthrough)
        {
            status.direct = true;
        }
        else
        {
            target.blit(0, 0, *sink);

            if (m_interface)
            {
                const float progress = 1.0f;
                ImageDecodeRect rect { 0, 0, width, height, progress };
                m_interface->clipAndDispatch(target, rect);
            }

            status.direct = false;
        }

        return status;
    }

    ImageDecodeStatus Parser::decode(const Surface& target, const ImageDecodeOptions& options)
    {
        if (m_gainmap_kind != GainMapKind::None)
        {
            return decodeUltraHDR(target, options);
        }

        return m_base.decode(target, options);
    }

    void StreamDecoder::setMemory(ConstMemory memory)
    {
        m_memory = memory;
        m_mpf = ConstMemory();
        m_gainmap_container = false;
        parse(m_memory, false);
    }

    void StreamDecoder::setSourceIcc(ConstMemory icc)
    {
        m_source_icc.reset();

        if (icc.address && icc.size)
        {
            m_source_icc.append(icc);
        }
    }

    ConstMemory StreamDecoder::getCmykIcc() const
    {
        if (icc_buffer.size())
        {
            return icc_buffer;
        }

        if (m_source_icc.size())
        {
            return m_source_icc;
        }

        return ConstMemory();
    }

    bool StreamDecoder::isJPEG(ConstMemory memory) const
    {
        if (!memory.address || memory.size < 4)
            return false;

        if (bigEndian::uload16(memory.address) != MARKER_SOI)
            return false;

        return true;
    }

    // p points at the marker length word.
    // span.end is the first byte after the segment. span.next is where parsing
    // resumes, including the ancient (0xff, 0xff, id) skip. Both are null when
    // the segment is truncated.
    struct MarkerSpan
    {
        const u8* end = nullptr;
        const u8* next = nullptr;
    };

    static
    MarkerSpan spanMarker(const u8* p, const u8* end)
    {
        MarkerSpan span;
        if (size_t(end - p) < 2)
            return span;

        const u32 size = bigEndian::uload16(p);
        if (size < 2 || size > size_t(end - p))
            return span;

        span.end = p + size;
        span.next = span.end;
        if (size_t(end - span.next) >= 2 && span.next[1] == 0xff)
            ++span.next;
        return span;
    }

    const u8* StreamDecoder::stepMarker(const u8* p, const u8* end) const
    {
        if (p + 2 > end)
            return end;

        u16 size = bigEndian::uload16(p);
        p += size;

        if (p + 1 > end)
            return end;

        // HACK: some really ancient jpeg encoders encode markers sometimes as
        // (0xff, 0xff, ID) ; this will skip to the "correct" 0xff (the second one)
        p += (p[1] == 0xff);

        return p;
    }

    const u8* StreamDecoder::seekMarker(const u8* start, const u8* end) const
    {
        const u8* p = start;
        --end; // markers are two bytes: don't look at the last byte

        while (p < end)
        {
            p = findMarkerCandidate(p, end + 1);
            if (!p)
            {
                // found nothing
                return end + 1;
            }

            if (p[1] == 0xff)
            {
                // workaround for ancient encoder using 0xff, 0xff as padding
                p += 2;
                continue;
            }

            // found a marker
            return p;
        }

        printLine(Print::Debug, "  Seek: {} bytes", p - start);

        // found nothing
        return end + 1;
    }

    void StreamDecoder::processSOI()
    {
        printLine(Print::Debug, "[ SOI ]");
        restartInterval = 0;
    }

    void StreamDecoder::processEOI()
    {
        printLine(Print::Debug, "[ EOI ]");
    }

    void StreamDecoder::processCOM(const u8* p)
    {
        printLine(Print::Debug, "[ COM ]");
        MANGO_UNREFERENCED(p);
    }

    void StreamDecoder::processTEM(const u8* p)
    {
        printLine(Print::Debug, "[ TEM ]");
        MANGO_UNREFERENCED(p);
    }

    void StreamDecoder::processRES(const u8* p)
    {
        printLine(Print::Debug, "[ RES ]");

        // Reserved for jpeg extensions
        MANGO_UNREFERENCED(p);
    }

    void StreamDecoder::processJPG(const u8* p)
    {
        printLine(Print::Debug, "[ JPG ]");

        // Reserved for jpeg extensions
        MANGO_UNREFERENCED(p);
    }

    void StreamDecoder::processJPG(const u8* p, u16 marker)
    {
        printLine(Print::Debug, "[ JPG{} ]", marker - MARKER_JPG0);

        // Reserved for jpeg extensions
        MANGO_UNREFERENCED(p);
        MANGO_UNREFERENCED(marker);
    }

    void StreamDecoder::processAPP(const u8* p, const u8* end, u16 marker)
    {
        printLine(Print::Debug, "[ APP{} ]", marker - MARKER_APP0);

        if (size_t(end - p) < 2)
        {
            header.setError("Truncated JPEG marker.");
            return;
        }

        int size = bigEndian::uload16(p) - 2;
        p += 2;
        if (size < 0 || size > int(end - p))
        {
            header.setError("Truncated JPEG marker.");
            return;
        }

        switch (marker)
        {
            case MARKER_APP0:
            {
                const u8 magicJFIF [] = { 0x4a, 0x46, 0x49, 0x46, 0 }; // 'JFIF', 0
                const u8 magicJFXX [] = { 0x4a, 0x46, 0x58, 0x58, 0 }; // 'JFXX', 0
                const size_t magicJFIF_length = 5;

                // 5 byte id + version, units, density, thumbnail size
                if (size >= 14 &&
                    (!std::memcmp(p, magicJFIF, magicJFIF_length) || !std::memcmp(p, magicJFXX, magicJFIF_length)))
                {
                    // Skip the identifier
                    p += magicJFIF_length;
                    size -= magicJFIF_length;

                    printLine(Print::Debug, "  JFIF: {} bytes", size);

                    int version = p[0] * 100 + p[1];
                    int units = p[2]; // 0 - no units, 1 - dots per inch, 2 - dots per cm
                    int Xdensity = (p[3] << 16) | p[4];
                    int Ydensity = (p[5] << 16) | p[6];
                    int Xthumbnail = p[7];
                    int Ythumbnail = p[8];

                    const char* unit_str = "";

                    switch (units)
                    {
                        case 1: unit_str = "dpi"; break;
                        case 2: unit_str = "cpi"; break;
                    }

                    printLine(Print::Debug, "    version: {}", version);
                    printLine(Print::Debug, "    density: {} x {} {}", Xdensity, Ydensity, unit_str);
                    printLine(Print::Debug, "    thumbnail: {} x {}", Xthumbnail, Ythumbnail);

                    // NOTE: This marker is parsed but JFIF is not supported
                    MANGO_UNREFERENCED(version);
                    MANGO_UNREFERENCED(Xdensity);
                    MANGO_UNREFERENCED(Ydensity);
                    MANGO_UNREFERENCED(Xthumbnail);
                    MANGO_UNREFERENCED(Ythumbnail);
                    MANGO_UNREFERENCED(unit_str);
                }

                break;
            }

            case MARKER_APP1:
            {
                const u8 magicExif0 [] = { 0x45, 0x78, 0x69, 0x66, 0, 0 }; // 'Exif', 0, 0
                const u8 magicExif255 [] = { 0x45, 0x78, 0x69, 0x66, 0, 0xff }; // 'Exif', 0, 0xff
                const size_t magicExif_length = 6;

                const char* xmp_id = "http://ns.adobe.com/xap/1.0/";
                const size_t xmp_id_length = std::strlen(xmp_id) + 1; // +1 for null terminator

                if (size >= magicExif_length &&
                    (!std::memcmp(p, magicExif0, magicExif_length) || !std::memcmp(p, magicExif255, magicExif_length)))
                {
                    // Skip the identifier
                    p += magicExif_length;
                    size -= magicExif_length;

                    exif_memory = ConstMemory(p, size);
                    printLine(Print::Debug, "  EXIF: {} bytes", size);
                }
                else if (size >= xmp_id_length && !std::memcmp(p, xmp_id, xmp_id_length))
                {
                    // Skip the identifier
                    p += xmp_id_length;
                    size -= int(xmp_id_length);
                    printLine(Print::Debug, "  XMP: {} bytes", size);

                    // UltraHDR detection reads the packet itself; only remember whether
                    // it can describe an appended gain map.
                    const u8* xmp_end = p + size;
                    m_gainmap_container = m_gainmap_container ||
                        findBytes(p, xmp_end, "hdrgm", 5) ||
                        findBytes(p, xmp_end, "GContainer", 10) ||
                        findBytes(p, xmp_end, "hdrgainmap", 10) ||
                        findBytes(p, xmp_end, "HDRGainMap", 10);
                }

                break;
            }

            case MARKER_APP2:
            {
                const u8 magicICC[] = { 0x49, 0x43, 0x43, 0x5f, 0x50, 0x52, 0x4f, 0x46, 0x49, 0x4c, 0x45, 0 }; // 'ICC_PROFILE', 0

                if (size >= 14 && !std::memcmp(p, magicICC, 12))
                {
                    // skip magic
                    p += 12;
                    size -= 12;

                    // read sequence information
                    u8 sequence_number = p[0];
                    u8 sequence_total = p[1];
                    p += 2;
                    size -= 2;

                    printLine(Print::Debug, "  ICC: {} / {} ({} bytes)", sequence_number, sequence_total, size);
                    MANGO_UNREFERENCED(sequence_number);
                    MANGO_UNREFERENCED(sequence_total);

                    // append ICC segment (JPEG markers have a maximum size and are split)
                    icc_buffer.append(p, size);
                }
                else if (size >= 8 && !std::memcmp(p, "MPF\0", 4))
                {
                    m_mpf = ConstMemory(p + 4, size - 4);
                    printLine(Print::Debug, "  MPF: {} bytes", size - 4);
                }

                break;
            }

            case MARKER_APP3:
            {
                const u8 magicMETA[] = { 0x4d, 0x45, 0x54, 0x41, 0, 0 }; // 'META', 0, 0
                const u8 magicMeta[] = { 0x4d, 0x65, 0x74, 0x61, 0, 0 }; // 'Meta', 0, 0

                if (size >= 6 && (!std::memcmp(p, magicMETA, 6) || !std::memcmp(p, magicMeta, 6)))
                {
                    p += 6;
                    size -= 6;
                    exif_memory = ConstMemory(p, size);
                    printLine(Print::Debug, "  EXIF: {} bytes", size);
                }

                break;
            }

            case MARKER_APP14:
            {
                const u8 magic_adobe[] = { 0x41, 0x64, 0x6f, 0x62, 0x65 }; // 'Adobe'
                const u8 magic_mango[] = { 0x4d, 0x61, 0x6e, 0x67, 0x6f, 0x31 }; // 'Mango1'

                if (size == 12 && !std::memcmp(p, magic_adobe, 5))
                {
                    u16 version = bigEndian::uload16(p + 5);
                    //u16 flags0 = bigEndian::uload16(p + 7);
                    //u16 flags1 = bigEndian::uload16(p + 9);
                    u8 color_transform = p[11]; // 0 - CMYK, 1 - YCbCr, 2 - YCCK
                    if (color_transform <= 2)
                    {
                        processState.colorspace = ColorSpace(color_transform);
                    }
                    printLine(Print::Debug, "  Version: {}", version);
                    printLine(Print::Debug, "  ColorTransform: {}", color_transform);
                    MANGO_UNREFERENCED(version);
                    MANGO_UNREFERENCED(color_transform);
                }
                else if (size >= 10 && !std::memcmp(p, magic_mango, 6))
                {
                    m_decode_interval = bigEndian::uload32(p + 6);
                    p += 10;
                    int intervals = (size - 10) / sizeof(u32);

                    for (int i = 0; i < intervals; ++i)
                    {
                        u32 offset = bigEndian::uload32(p);
                        p += sizeof(u32);
                        m_restart_offsets.push_back(offset);
                    }
                }
                break;
            }
        }
    }

    void StreamDecoder::processSOF(const u8* p, const u8* end, u16 marker)
    {
        printLine(Print::Debug, "[ SOF{} ]", marker - MARKER_SOF0);

        if (size_t(end - p) < 8)
        {
            header.setError("Truncated SOF marker.");
            return;
        }

        is_baseline = (marker == MARKER_SOF0);
        is_progressive = false;
        is_multiscan = false;
        is_lossless = false;
        is_differential = false;

        u16 length = bigEndian::uload16(p + 0);
        if (length < 8 || size_t(length) > size_t(end - p))
        {
            header.setError("Truncated SOF marker.");
            return;
        }

        m_precision = p[2];
        decodeState.precision = m_precision;
        m_height = bigEndian::uload16(p + 3);
        m_width  = bigEndian::uload16(p + 5);
        m_components = p[7];
        p += 8;

        printLine(Print::Debug, "  Image: {} x {} x {}", m_width, m_height, m_precision);

        u16 correct_length = 8 + 3 * m_components;
        if (length != correct_length)
        {
            header.setError("Incorrect chunk length ({}, should be {}).", length, correct_length);
            return;
        }

        if (m_width <= 0 || m_height <= 0 || m_width > 65535 || m_height > 65535)
        {
            // NOTE: ysize of 0 is allowed in the specs but we won't
            header.setError("Incorrect dimensions ({} x {})", m_width, m_height);
            return;
        }

        if (m_components < 1 || m_components > 4)
        {
            // NOTE: only progressive is required to have 1..4 components,
            //       other modes allow 1..255 but we are extra strict here :)
            header.setError("Incorrect number of components ({})", m_components);
            return;
        }

        decodeState.is_arithmetic = marker > MARKER_SOF7;
        m_compression = decodeState.is_arithmetic ? "Arithmetic" : "Huffman";

        switch (marker)
        {
            // Huffman
            case MARKER_SOF0:  m_encoding = "Baseline DCT"; break;
            case MARKER_SOF1:  m_encoding = "Extended sequential DCT"; break;
            case MARKER_SOF2:  m_encoding = "Progressive DCT"; break;
            case MARKER_SOF3:  m_encoding = "Lossless"; break;
            case MARKER_SOF5:  m_encoding = "Differential sequential DCT"; break;
            case MARKER_SOF6:  m_encoding = "Differential progressive DCT"; break;
            case MARKER_SOF7:  m_encoding = "Differential lossless"; break;

            // Arithmetic
            case MARKER_SOF9:  m_encoding = "Extended sequential DCT"; break;
            case MARKER_SOF10: m_encoding = "Progressive DCT"; break;
            case MARKER_SOF11: m_encoding = "Lossless"; break;
            case MARKER_SOF13: m_encoding = "Differential sequential DCT"; break;
            case MARKER_SOF14: m_encoding = "Differential progressive DCT"; break;
            case MARKER_SOF15: m_encoding = "Differential lossless"; break;
        }

        printLine(Print::Debug, "  Encoding: {}", m_encoding);
        printLine(Print::Debug, "  Compression: {}", m_compression);

        switch (marker)
        {
            case MARKER_SOF2:
            case MARKER_SOF6:
            case MARKER_SOF10:
            case MARKER_SOF14:
                is_progressive = true;
                break;
        }

        switch (marker)
        {
            case MARKER_SOF7:
            case MARKER_SOF15:
                is_differential = true;
                [[fallthrough]];
            case MARKER_SOF3:
            case MARKER_SOF11:
                is_lossless = true;
                break;
        }

        if (is_baseline)
        {
            if (m_precision != 8)
            {
                header.setError("Incorrect precision ({}, allowed: 8)", m_precision);
                return;
            }
        }
        else if (is_lossless)
        {
            if (m_precision < 2 || m_precision > 16)
            {
                header.setError("Incorrect precision ({}, allowed: 2..16)", m_precision);
                return;
            }
        }
        else
        {
            if (m_precision != 8 && m_precision != 12)
            {
                header.setError("Incorrect precision ({}, allowed: 8, 12)", m_precision);
                return;
            }
        }

        Hmax = 0;
        Vmax = 0;
        blocks_in_mcu = 0;
        int offset = 0;

        processState.frames = m_components;

        for (int i = 0; i < m_components; ++i)
        {
            if (offset >= JPEG_MAX_BLOCKS_IN_MCU)
            {
                header.setError("Incorrect blocks offset ({} >= {}).", offset, JPEG_MAX_BLOCKS_IN_MCU);
                return;
            }

            Frame& frame = processState.frame[i];

            frame.compid = p[0];
            u8 hv = p[1];
            frame.hsf = (hv >> 4) & 0xf;
            frame.vsf = (hv >> 0) & 0xf;
            frame.tq = p[2];
            frame.offset = offset;
            p += 3;

            u8 max_tq = is_lossless ? 0 : 3;
            if (frame.tq > max_tq)
            {
                header.setError("Incorrect quantization table index ({})", frame.tq);
                return;
            }

            if (m_components == 1)
            {
                // Optimization: force block size to 8x8 with grayscale images
                frame.hsf = 1;
                frame.vsf = 1;
            }

            if (m_components == 3)
            {
                // This is a bit weak logic to detect RGB colorspace
                switch (frame.compid)
                {
                    case 'R':
                    case 'G':
                    case 'B':
                        m_rgb_colorspace = true;
                        break;
                    default:
                        break;
                }
            }

            Hmax = std::max(Hmax, frame.hsf);
            Vmax = std::max(Vmax, frame.vsf);
            blocks_in_mcu += frame.hsf * frame.vsf;

            if (frame.hsf < 1 || frame.hsf > 4 || frame.vsf < 1 || frame.vsf > 4)
            {
                header.setError("Incorrect frame sampling rate ({} x {})", frame.hsf, frame.vsf);
                return;
            }

            if (blocks_in_mcu > JPEG_MAX_BLOCKS_IN_MCU)
            {
                header.setError("Incorrect number of blocks in MCU ({} >= {}).", blocks_in_mcu, JPEG_MAX_BLOCKS_IN_MCU);
                return;
            }

            for (int y = 0; y < frame.vsf; ++y)
            {
                for (int x = 0; x < frame.hsf; ++x)
                {
                    processState.block[offset].qt = quantTable[frame.tq].table;
                    if (!processState.block[offset].qt)
                    {
                        header.setError("No quantization table for index ({})", frame.tq);
                        return;
                    }

                    ++offset;
                }
            }

            printLine(Print::Debug, "  Frame: {}, compid: {}, Hsf: {}, Vsf: {}, Tq: {}, offset: {}",
                i, frame.compid, frame.hsf, frame.vsf, frame.tq, frame.offset);

            frames.push_back(frame);
        }

        processState.blocks = offset;

        xblock = 8 * Hmax;
        yblock = 8 * Vmax;

        if (!xblock || !yblock)
        {
            header.setError("Incorrect dimensions ({} x {})", xblock, yblock);
            return;
        }

        m_file_width = m_width;
        m_file_height = m_height;
        m_file_xblock = xblock;
        m_file_yblock = yblock;

        printLine(Print::Debug, "  Blocks in MCU: {}", blocks_in_mcu);
        printLine(Print::Debug, "  MCU: {} x {}", xblock, yblock);

        // Align to next MCU boundary
        int xmask = xblock - 1;
        int ymask = yblock - 1;
        m_aligned_width  = (m_width  + xmask) & ~xmask;
        m_aligned_height = (m_height + ymask) & ~ymask;

        // MCU resolution
        xmcu = m_aligned_width  / xblock;
        ymcu = m_aligned_height / yblock;
        mcus = xmcu * ymcu;

        // Header stays the file size. A reduced iDCT only changes where decode writes.
        header.width = m_file_width;
        header.height = m_file_height;
        applyOutputScale();

        printLine(Print::Debug, "  {} MCUs ({} x {}) -> ({} x {})", mcus, xmcu, ymcu, xmcu * xblock, ymcu * yblock);
        printLine(Print::Debug, "  Image: {} x {}", m_width, m_height);
        header.format = m_components > 1
            ? Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8)
            : LuminanceFormat(8, Format::UNORM, 8, 0);
        header.alpha = false;

        MANGO_UNREFERENCED(length);
    }

    const u8* StreamDecoder::processSOS(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ SOS ]");

        u16 length = bigEndian::uload16(p);
        u8 components = p[2]; // Ns
        p += 3;

        u16 correct_length = 6 + 2 * components;
        if (length != correct_length)
        {
            header.setError("Incorrect chunk length ({}, should be {}).", length, correct_length);
            return p;
        }

        if (components < 1 || components > 4)
        {
            header.setError("Incorrect number of components ({}).", components);
            return p;
        }

        if (components != processState.frames && !is_progressive)
        {
            if (!is_multiscan)
            {
                is_multiscan = true;

                // allocate blocks (zeroed once; each SOS scan adds its components)
                size_t num_blocks = size_t(mcus) * blocks_in_mcu;
                blockVector.resize(num_blocks * 64);
                std::memset(blockVector, 0, blockVector.size() * sizeof(s16));
            }
        }

        decodeState.comps_in_scan = components;

        printLine(Print::Debug, "  components: {}{}", components, is_multiscan ? " (MultiScan)" : "");
        MANGO_UNREFERENCED(length);

        decodeState.blocks = 0;

        for (int i = 0; i < components; ++i)
        {
            u8 cs = p[0]; // Scan component selector
            u8 x = p[1];
            p += 2;
            int dc = (x >> 4) & 0xf; // DC entropy coding table destination selector
            int ac = (x >> 0) & 0xf; // AC entropy coding table destination selector

            // default limits
            int max_dc = 3;
            int max_ac = 3;

            if (is_baseline && !m_relaxed_parser)
            {
                max_dc = 1;
                max_ac = 1;
            }
            else if (is_lossless)
            {
                max_ac = 0;
            }

            if (dc > max_dc || ac > max_ac)
            {
                header.setError("Incorrect coding table selector (DC: {}, AC: {}).", dc, ac);
                return p;
            }

            // find frame
            Frame* frame = nullptr;
            int pred = 0;

            for (size_t j = 0; j < frames.size(); ++j)
            {
                if (frames[j].compid == cs)
                {
                    pred = int(j);
                    frame = &frames[j];
                }
            }

            if (!frame)
            {
                header.setError("Incorrect scan component selector ({})", cs);
                return p;
            }

            scanFrame = frame;

            const int size = frame->hsf * frame->vsf;
            int offset = frame->offset;

            std::string cs_name;
            if (cs >= 32 && cs < 128)
            {
                cs_name = fmt::format(" ({:c})", cs);
            }

            printLine(Print::Debug, "  Component: {}{}, DC: {}, AC: {}, offset: {}, size: {}",
                cs, cs_name, dc, ac, frame->offset, size);

            for (int j = 0; j < size; ++j)
            {
                if (offset >= JPEG_MAX_BLOCKS_IN_MCU)
                {
                    header.setError("Incorrect number of blocks in MCU ({} >= {}).", offset, JPEG_MAX_BLOCKS_IN_MCU);
                    return p;
                }

                DecodeBlock& block = decodeState.block[decodeState.blocks];

                block.offset = offset * 64;
                block.pred = pred;
                block.dc = dc;
                block.ac = ac;

                printLine(Print::Debug, "      - offset: {}, pred: {},", offset * 64, pred);
                ++offset;
                ++decodeState.blocks;
            }
        }

        int Ss = p[0];
        int Se = p[1];

        u8 x = p[2];
        int Al = (x >> 0) & 0xf;
        int Ah = (x >> 4) & 0xf;
        p += 3;

        decodeState.spectral_start = Ss;
        decodeState.spectral_end = Se;
        decodeState.successive_low = Al;
        decodeState.successive_high = Ah;

        printLine(Print::Debug, "  Spectral range: ({}, {})", Ss, Se);

        // default limits
        int min_ss = 0;
        int max_ss = 0;

        int min_se = 63;
        int max_se = 63;

        int min_ah = 0;
        int max_ah = 0;

        int min_al = 0;
        int max_al = 0;

        if (is_progressive)
        {
            max_ss = 63;
            min_se = Ss;
            max_ah = 13;
            max_al = 13;
        }
        else if (is_lossless)
        {
            min_ss = 1; max_ss = 7;
            min_se = 0; max_se = 0;
            max_al = 15;
        }

        if (Ss < min_ss || Ss > max_ss ||
            Se < min_se || Se > max_se ||
            Ah < min_ah || Ah > max_ah ||
            Al < min_al || Al > max_al)
        {
            header.setError("Incorrect spectral range.");
            return p;
        }

        bool dc_scan = (decodeState.spectral_start == 0);
        bool refine_scan = (decodeState.successive_high != 0);

        restartCounter = restartInterval;

        // GPU ingest: DHT/SOS are bound, entropy starts at p. Do not decode.
        if (m_bind_scan_only)
        {
            decodeState.buffer.ptr = p;
            decodeState.buffer.end = end;
            return p;
        }

        if (decodeState.is_arithmetic)
        {
            ArithmeticDecoder& arithmetic = decodeState.arithmetic;

            decodeState.buffer.ptr = p;
            decodeState.buffer.end = end;

            // restart
            decodeState.buffer.restart();
            arithmetic.restart(decodeState.buffer);

            if (is_lossless)
            {
                decodeLossless();
            }
            else if (is_multiscan)
            {
                selectEntropyDecode();
                decodeMultiScan();
            }
            else if (is_progressive)
            {
                if (dc_scan)
                {
                    if (!refine_scan)
                    {
                        printLine(Print::Debug, "  * decode_dc_first()");
                        decodeState.decode = arith_decode_dc_first;
                    }
                    else
                    {
                        printLine(Print::Debug, "  * decode_dc_refine()");
                        decodeState.decode = arith_decode_dc_refine;
                    }
                }
                else
                {
                    if (!refine_scan)
                    {
                        printLine(Print::Debug, "  * decode_ac_first()");
                        decodeState.decode = arith_decode_ac_first;
                    }
                    else
                    {
                        printLine(Print::Debug, "  * decode_ac_refine()");
                        decodeState.decode = arith_decode_ac_refine;
                    }
                }

                decodeProgressive();
            }
            else
            {
                selectEntropyDecode();
                decodeSequential();
            }

            p = decodeState.buffer.ptr;
        }
        else
        {
            HuffmanDecoder& huffman = decodeState.huffman;

            decodeState.buffer.ptr = p;
            decodeState.buffer.end = end;

            // restart
            decodeState.buffer.restart();
            huffman.restart();

            if (is_lossless)
            {
                decodeLossless();
            }
            else if (is_multiscan)
            {
                selectEntropyDecode();
                decodeMultiScan();
            }
            else if (is_progressive)
            {
                if (dc_scan)
                {
                    if (!refine_scan)
                    {
                        printLine(Print::Debug, "  * decode_dc_first()");
                        decodeState.decode = huff_decode_dc_first;
                    }
                    else
                    {
                        printLine(Print::Debug, "  * decode_dc_refine()");
                        decodeState.decode = huff_decode_dc_refine;
                    }
                }
                else
                {
                    if (!refine_scan)
                    {
                        printLine(Print::Debug, "  * decode_ac_first()");
                        decodeState.decode = huff_decode_ac_first;
                    }
                    else
                    {
                        printLine(Print::Debug, "  * decode_ac_refine()");
                        decodeState.decode = huff_decode_ac_refine;
                    }
                }

                decodeProgressive();
            }
            else
            {
                selectEntropyDecode();
                decodeSequential();
            }

            p = decodeState.buffer.ptr;
        }

        // Progressive / multiscan Huffman often leaves the bit reader short of the
        // next marker (padding / unread fill). Without a seek the parser treats
        // entropy bytes as a marker and fails with "Incorrect JPEG data."
        if (is_progressive || is_multiscan)
            p = seekMarker(p, end);

        jpegPrintMemory(p);

        return p;
    }

    void StreamDecoder::processDQT(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ DQT ]");

        if (size_t(end - p) < 2)
        {
            header.setError("Truncated DQT marker.");
            return;
        }

        int Lq = bigEndian::uload16(p); // Quantization table definition length
        p += 2;
        Lq -= 2;
        if (Lq < 0 || Lq > int(end - p))
        {
            header.setError("Truncated DQT marker.");
            return;
        }

        while (Lq > 0)
        {
            u8 x = *p++;
            --Lq;
            u8 Pq = (x >> 4) & 0xf; // Quantization table element precision (0 = 8 bits, 1 = 16 bits)
            u8 Tq = (x >> 0) & 0xf; // Quantization table destination identifier (0..3)

            const int bits = (Pq + 1) * 8;
            printLine(Print::Debug, "  Quantization table #{} element precision: {} bits", Tq, bits);

            //const u8 max_pq = is_baseline ? 0 : 1;
            const u8 max_pq = 1; // relaxed limit; lots of non-conforming files out in the wild
            if (Pq > max_pq)
            {
                header.setError("Incorrect quantization table element precision ({})", Pq);
                return;
            }

            if (Tq > 3)
            {
                header.setError("Incorrect quantization table ({})", Tq);
                return;
            }

            const int bytes = (Pq + 1) * 64;
            if (Lq < bytes)
            {
                header.setError("Truncated DQT marker.");
                return;
            }

            QuantTable& table = quantTable[Tq];
            table.bits = bits;

            if (Pq == 0)
            {
                for (int i = 0; i < 64; ++i)
                {
                    table.table[zigzagTable[i]] = *p++;
                }
            }
            else
            {
                for (int i = 0; i < 64; ++i)
                {
                    table.table[zigzagTable[i]] = bigEndian::uload16(p);
                    p += 2;
                }
            }

            Lq -= bytes;
        }
    }

    void StreamDecoder::processDHT(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ DHT ]");

        int Lh = bigEndian::uload16(p); // Huffman table definition length
        p += 2;
        Lh -= 2;

        std::vector<HuffmanTable*> tables;

        for ( ; Lh > 0; )
        {
            u8 x = p[0];
            u8 Tc = (x >> 4) & 0xf; // Table class - 0 = DC table or lossless table, 1 = AC table.
            u8 Th = (x >> 0) & 0xf; // Huffman table identifier

            u8 max_tc = is_lossless ? 0 : 1; 
            u8 max_th = is_baseline && !m_relaxed_parser ? 1 : 3;

            if (Tc > max_tc)
            {
                header.setError("Incorrect huffman table class ({})", Tc);
                return;
            }

            if (Th > max_th)
            {
                header.setError("Incorrect huffman table identifier ({})", Th);
                return;
            }

            HuffmanTable& table = decodeState.huffman.table[Tc][Th];
            decodeState.huffman.maxTc = std::max(decodeState.huffman.maxTc, int(Tc));
            decodeState.huffman.maxTh = std::max(decodeState.huffman.maxTh, int(Th));

            printLine(Print::Debug, "  Huffman table #{} table class: {}", Th, Tc);

            if (size_t(end - p) < 17)
            {
                header.setError("Data overflow.");
                return;
            }

            int count = 0;
            for (int i = 1; i <= 16; ++i)
            {
                u8 L = p[i]; // Number of Huffman codes of length i bits
                table.size[i] = L;
                count += L;
            }

            if (isEnable(Print::Debug))
            {
                std::string ms = "    codes: ";
                for (int i = 1; i <= 16; ++i)
                    ms += fmt::format("{} ", table.size[i]);
                printLine(Print::Debug, ms);
            }

            p += 17;
            Lh -= 17;

            if (Lh < 0 || count > 256)
            {
                header.setError("Incorrect huffman table data.");
                return;
            }

            if (size_t(end - p) < size_t(count))
            {
                header.setError("Data overflow.");
                return;
            }

            std::memcpy(table.value, p, count);
            p += count;
            Lh -= count;

            if (Lh < 0)
            {
                header.setError("Incorrect huffman table data.");
                return;
            }

            tables.push_back(&table);
        }

        if (Lh != 0)
        {
            header.setError("Corrupted DHT data.");
            return;
        }

        // configure tables only after the data is determined to be correct
        for (HuffmanTable* table : tables)
        {
            if (!table->configure())
            {
                header.setError("Corrupted DHT - Huffman table generation failed.");
                return;
            }
        }
    }

    void StreamDecoder::processDAC(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ DAC ]");

        if (size_t(end - p) < 2)
        {
            header.setError("Truncated DAC marker.");
            return;
        }

        u16 La = bigEndian::uload16(p); // Arithmetic coding conditioning definition length
        if (La < 2 || size_t(La) > size_t(end - p))
        {
            header.setError("Truncated DAC marker.");
            return;
        }
        p += 2;

        if (is_baseline)
        {
            header.setError("BaselineDCT does not support Arithmetic Coding tables.");
            return;
        }

        int n = (La - 2) / 2;

        printLine(Print::Debug, "  n: {}", n);

        if (n > 32)
        {
            header.setError("Too many DAC entries ({}).", n);
            return;
        }

        for (int i = 0; i < n; ++i)
        {
            u8 x = p[0];
            u8 Tc = (x >> 4) & 0xf; // Table class - 0 = DC table or lossless table, 1 = AC table
            u8 Tb = (x >> 0) & 0xf; // Arithmetic coding conditioning table destination identifier
            u8 Cs = p[1]; // Conditioning table value
            p += 2;

            u8 max_tc = is_lossless ? 0 : 1;
            u8 max_tb = 3;
            u8 min_cs = (Tc == 0 || is_lossless) ? 0 : 1;
            u8 max_cs = (Tc == 0 || is_lossless) ? 255 : 63;

            if (Tc > max_tc || Tb > max_tb)
            {
                header.setError("Incorrect Arithmetic table selector (Tc: {}, Tb: {}).", Tc, Tb);
                return;
            }

            if (Cs < min_cs || Cs > max_cs)
            {
                header.setError("Incorrect Arithmetic conditioning table ({}).", Cs);
                return;
            }

            switch (Tc)
            {
                case 0:
                    // DC table
                    decodeState.arithmetic.dc_L[Tb] = (Cs & 0xf);
                    decodeState.arithmetic.dc_U[Tb] = (Cs >> 4);
                    break;

                case 1:
                    // AC table
                    decodeState.arithmetic.ac_K[Tb] = Cs;
                    break;

                default:
                    header.setError("Incorrect Arithmetic table class ({}).", Tc);
                    return;
            }

            printLine(Print::Debug, "  Tc: {}, Tb: {}, Cs: {}", Tc, Tb, Cs);
        }
    }

    void StreamDecoder::processDNL(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ DNL ]");

        if (size_t(end - p) < 4)
        {
            header.setError("Truncated DNL marker.");
            return;
        }

        u16 Ld = bigEndian::uload16(p + 0); // Define number of lines segment length
        u16 NL = bigEndian::uload16(p + 2); // Number of lines

        // NOTE: ysize = NL, but cannot test this until find files that use this marker
        MANGO_UNREFERENCED(NL);
        MANGO_UNREFERENCED(Ld);
    }

    void StreamDecoder::processDRI(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ DRI ]");

        if (size_t(end - p) < 4)
        {
            header.setError("Truncated DRI marker.");
            return;
        }

        int Lh = bigEndian::uload16(p + 0); // length
        if (Lh != 4)
        {
            // signal error
        }

        restartInterval = bigEndian::uload16(p + 2); // number of MCU in restart interval
        printLine(Print::Debug, "  Restart interval: {}", restartInterval);
    }

    void StreamDecoder::processDHP(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ DHP ]");

        // NOTE: This marker is parsed but not used

        if (size_t(end - p) < 4)
        {
            header.setError("Truncated DHP marker.");
            return;
        }

        // Get length of DHP segment (includes the length bytes)
        const int length = bigEndian::uload16(p) - 2;
        if (length < 2 || p + 2 + length > end)
        {
            header.setError("Truncated DHP marker.");
            return;
        }
        p += 2;

        // Get precision (usually 8 or 12 bits)
        const int precision = *p++;

        // Number of components in the frame
        const int ncomponents = *p++;

        printLine(Print::Debug, "  Precision: {}", precision);
        printLine(Print::Debug, "  Components: {}", ncomponents);

        if (2 + 3 * ncomponents > length)
        {
            header.setError("Truncated DHP marker.");
            return;
        }

        // Parse component specifications
        for (int i = 0; i < ncomponents; ++i)
        {
            const int id = *p++;
            const int sampling = *p++;
            const int h_sampling = (sampling >> 4) & 0x0F;  // horizontal sampling factor
            const int v_sampling = sampling & 0x0F;         // vertical sampling factor
            const int quant_table_selector = *p++;

            printLine(Print::Debug, "  Component[{}]:", i);
            printLine(Print::Debug, "    ID: {}", id);
            printLine(Print::Debug, "    Sampling: {}x{}", h_sampling, v_sampling);
            printLine(Print::Debug, "    Quant Table: {}", quant_table_selector);
        }
    }

    void StreamDecoder::processEXP(const u8* p, const u8* end)
    {
        printLine(Print::Debug, "[ EXP ]");

        if (size_t(end - p) < 3)
        {
            header.setError("Truncated EXP marker.");
            return;
        }

        u16 Le = bigEndian::uload16(p); // Expand reference components segment length
        u8 x = p[2];
        u8 Eh = (x >> 4) & 0xf; // Expand horizontally
        u8 Ev = (x >> 0) & 0xf; // Expand vertically

        // Unsupported marker
        MANGO_UNREFERENCED(Le);
        MANGO_UNREFERENCED(Eh);
        MANGO_UNREFERENCED(Ev);
    }

    void StreamDecoder::parse(ConstMemory memory, bool decode)
    {
        const u8* end = memory.end();
        const u8* p = memory.address;

        for ( ; p < end; )
        {
            if (!header)
            {
                // we are in error state -> abort parsing
                break;
            }

            if (m_interface->cancelled)
            {
                // decoding is cancelled
                break;
            }

            u16 marker = bigEndian::uload16(p);
            p += 2;

            u64 time0 = Time::us();

            switch (marker)
            {
                case MARKER_SOI:
                    processSOI();
                    break;

                case MARKER_EOI:
                    processEOI();
                    p = end; // terminate parsing
                    break;

                case MARKER_DHT:
                case MARKER_DAC:
                case MARKER_DQT:
                case MARKER_DNL:
                case MARKER_DRI:
                case MARKER_DHP:
                case MARKER_EXP:
                case MARKER_COM:
                case MARKER_TEM:
                case MARKER_RES:
                case MARKER_APP0:
                case MARKER_APP1:
                case MARKER_APP2:
                case MARKER_APP3:
                case MARKER_APP4:
                case MARKER_APP5:
                case MARKER_APP6:
                case MARKER_APP7:
                case MARKER_APP8:
                case MARKER_APP9:
                case MARKER_APP10:
                case MARKER_APP11:
                case MARKER_APP12:
                case MARKER_APP13:
                case MARKER_APP14:
                case MARKER_APP15:
                case MARKER_JPG:
                case MARKER_JPG0:
                case MARKER_JPG1:
                case MARKER_JPG2:
                case MARKER_JPG3:
                case MARKER_JPG4:
                case MARKER_JPG5:
                case MARKER_JPG6:
                case MARKER_JPG7:
                case MARKER_JPG8:
                case MARKER_JPG9:
                case MARKER_JPG10:
                case MARKER_JPG11:
                case MARKER_JPG12:
                case MARKER_JPG13:
                case MARKER_SOF0:
                case MARKER_SOF1:
                case MARKER_SOF2:
                case MARKER_SOF3:
                case MARKER_SOF5:
                case MARKER_SOF6:
                case MARKER_SOF7:
                case MARKER_SOF9:
                case MARKER_SOF10:
                case MARKER_SOF11:
                case MARKER_SOF13:
                case MARKER_SOF14:
                case MARKER_SOF15:
                {
                    const MarkerSpan span = spanMarker(p, end);
                    if (!span.next)
                    {
                        header.setError("Truncated JPEG marker.");
                        p = end;
                        break;
                    }

                    bool sof = false;
                    switch (marker)
                    {
                        case MARKER_DHT: processDHT(p, span.end); break;
                        case MARKER_DAC: processDAC(p, span.end); break;
                        case MARKER_DQT: processDQT(p, span.end); break;
                        case MARKER_DNL: processDNL(p, span.end); break;
                        case MARKER_DRI: processDRI(p, span.end); break;
                        case MARKER_DHP: processDHP(p, span.end); break;
                        case MARKER_EXP: processEXP(p, span.end); break;
                        case MARKER_COM: processCOM(p); break;
                        case MARKER_TEM: processTEM(p); break;
                        case MARKER_RES: processRES(p); break;
                        case MARKER_JPG: processJPG(p); break;
                        case MARKER_SOF0:
                        case MARKER_SOF1:
                        case MARKER_SOF2:
                        case MARKER_SOF3:
                        case MARKER_SOF5:
                        case MARKER_SOF6:
                        case MARKER_SOF7:
                        case MARKER_SOF9:
                        case MARKER_SOF10:
                        case MARKER_SOF11:
                        case MARKER_SOF13:
                        case MARKER_SOF14:
                        case MARKER_SOF15:
                            processSOF(p, span.end, marker);
                            sof = true;
                            break;
                        default:
                            if (marker >= MARKER_APP0 && marker <= MARKER_APP15)
                                processAPP(p, span.end, marker);
                            else
                                processJPG(p, marker);
                            break;
                    }

                    p = span.next;
                    if (marker == MARKER_COM)
                        p = seekMarker(p, end);
                    if (sof && !decode)
                    {
                        // parse header mode (no decoding)
                        scan_memory = ConstMemory(p, end - p);
                        p = end;
                    }
                    break;
                }

                case MARKER_RST0:
                case MARKER_RST1:
                case MARKER_RST2:
                case MARKER_RST3:
                case MARKER_RST4:
                case MARKER_RST5:
                case MARKER_RST6:
                case MARKER_RST7:
                    break;

                case MARKER_SOS:
                    if (decode)
                    {
                        p = processSOS(p, end);
                        if (m_bind_scan_only)
                            return;
                    }
                    else
                    {
                        // parse header mode (no decoding)
                        scan_memory = ConstMemory(p - 2, end - p + 2);
                        return;
                    }
                    break;

                default:
                    printLine(Print::Debug, "[ {:#x} ]", marker);
                    header.setError("Incorrect JPEG data (marker {:#x}).", marker);
                    p = end; // terminate parsing
                    break;
            }

            u64 time1 = Time::us();
            printLine(Print::Debug, "  Time: {} us", time1 - time0);
            printLine(Print::Debug, "");

            MANGO_UNREFERENCED(time0);
            MANGO_UNREFERENCED(time1);
        }
    }

    bool StreamDecoder::handleRestart()
    {
        if (restartInterval > 0 && !--restartCounter)
        {
            restartCounter = restartInterval;

            if (isRestartMarker(decodeState.buffer.ptr))
            {
                decodeState.restart();
                decodeState.buffer.ptr += 2;
                return true;
            }
        }

        return false;
    }

    void StreamDecoder::configureCPU(SampleType sample, const ImageDecodeOptions& options)
    {
        u64 flags = options.simd ? cpu::getFlags() : 0;
        MANGO_UNREFERENCED(flags);

        // configure idct

        processState.idct = idct8;
        processState.idct1 = nullptr;
        processState.idct2 = nullptr;
        processState.idct4 = nullptr;

        m_idct_name = "scalar (8 bit)";

#if defined(MANGO_ENABLE_NEON)
        if (flags & ARM_NEON)
        {
            processState.idct = idct_neon;
            processState.idct1 = idct_neon_n;
            m_idct_name = "NEON";
        }
#endif

#if defined(MANGO_ENABLE_SSE2)
        if (flags & INTEL_SSE2)
        {
            processState.idct = idct_sse2;
            processState.idct1 = idct_sse2_n;
            m_idct_name = "SSE2";
        }
#endif

#if defined(MANGO_ENABLE_AVX2)
        if (flags & INTEL_AVX2)
        {
            processState.idct2 = idct_avx2;
            m_idct_name = "AVX2";
        }
#endif

#if defined(MANGO_ENABLE_AVX512)
        if ((flags & INTEL_AVX512F) && (flags & INTEL_AVX512BW))
        {
            processState.idct4 = idct_avx512;
            m_idct_name = "AVX-512";
        }
#endif

        if (processState.samples != 8)
        {
            processState.idct = idct8;
            processState.idct1 = nullptr;
            processState.idct2 = nullptr;
            processState.idct4 = nullptr;
            m_idct_name = processState.samples == 4 ? "scalar 4x4"
                : processState.samples == 2 ? "scalar 2x2" : "scalar 1x1";
        }

        if (m_precision == 12)
        {
            // Force 12 bit idct
            // This will round down to 8 bit precision until we have a 12 bit capable color conversion
            processState.idct = idct12;
            processState.idct1 = nullptr;
            processState.idct2 = nullptr;
            processState.idct4 = nullptr;
            m_idct_name = "scalar (12 bit)";
        }

        // configure block processing

        ColorFunc color_y     = nullptr;
        ColorFunc color_cmyk  = process_cmyk_rgba;
        ColorFunc color_rgb   = nullptr;
        ColorFunc color_ycbcr = nullptr;

        ColorFunc color_ycbcr_8x8   = nullptr;
        ColorFunc color_ycbcr_8x16  = nullptr;
        ColorFunc color_ycbcr_16x8  = nullptr;
        ColorFunc color_ycbcr_16x16 = nullptr;

#define BIND_YCBCR(size, func) \
        do { color_ycbcr_##size = (func##_color); } while (0)

        switch (sample)
        {
            case SampleType::U8_Y:
                color_y     = process_y_8bit;
                color_rgb   = nullptr; // could support if compute luminance from RGB
                color_ycbcr = process_ycbcr_8bit;
                break;
            case SampleType::U8_BGR:
                color_y     = process_y_24bit;
                color_rgb   = process_rgb_bgr;
                color_ycbcr = process_ycbcr_bgr;
                BIND_YCBCR(8x8,   process_ycbcr_bgr_8x8);
                BIND_YCBCR(8x16,  process_ycbcr_bgr_8x16);
                BIND_YCBCR(16x8,  process_ycbcr_bgr_16x8);
                BIND_YCBCR(16x16, process_ycbcr_bgr_16x16);
                break;
            case SampleType::U8_RGB:
                color_y     = process_y_24bit;
                color_rgb   = process_rgb_rgb;
                color_ycbcr = process_ycbcr_rgb;
                BIND_YCBCR(8x8,   process_ycbcr_rgb_8x8);
                BIND_YCBCR(8x16,  process_ycbcr_rgb_8x16);
                BIND_YCBCR(16x8,  process_ycbcr_rgb_16x8);
                BIND_YCBCR(16x16, process_ycbcr_rgb_16x16);
                break;
            case SampleType::U8_BGRA:
                color_y     = process_y_32bit;
                color_rgb   = process_rgb_bgra;
                color_ycbcr = process_ycbcr_bgra;
                BIND_YCBCR(8x8,   process_ycbcr_bgra_8x8);
                BIND_YCBCR(8x16,  process_ycbcr_bgra_8x16);
                BIND_YCBCR(16x8,  process_ycbcr_bgra_16x8);
                BIND_YCBCR(16x16, process_ycbcr_bgra_16x16);
                break;
            case SampleType::U8_RGBA:
                color_y     = process_y_32bit;
                color_rgb   = process_rgb_rgba;
                color_ycbcr = process_ycbcr_rgba;
                BIND_YCBCR(8x8,   process_ycbcr_rgba_8x8);
                BIND_YCBCR(8x16,  process_ycbcr_rgba_8x16);
                BIND_YCBCR(16x8,  process_ycbcr_rgba_16x8);
                BIND_YCBCR(16x16, process_ycbcr_rgba_16x16);
                break;
        }

        const char* simd_8x8   = "";
        const char* simd_8x16  = "";
        const char* simd_16x8  = "";
        const char* simd_16x16 = "";

#if defined(MANGO_ENABLE_NEON)

        if (flags & ARM_NEON)
        {
            switch (sample)
            {
                case SampleType::U8_Y:
                    break;
                case SampleType::U8_BGR:
                    BIND_YCBCR(8x8,   process_ycbcr_bgr_8x8_neon);
                    BIND_YCBCR(8x16,  process_ycbcr_bgr_8x16_neon);
                    BIND_YCBCR(16x8,  process_ycbcr_bgr_16x8_neon);
                    BIND_YCBCR(16x16, process_ycbcr_bgr_16x16_neon);
                    simd_8x8   = "NEON";
                    simd_8x16  = "NEON";
                    simd_16x8  = "NEON";
                    simd_16x16 = "NEON";
                    break;
                case SampleType::U8_RGB:
                    BIND_YCBCR(8x8,   process_ycbcr_rgb_8x8_neon);
                    BIND_YCBCR(8x16,  process_ycbcr_rgb_8x16_neon);
                    BIND_YCBCR(16x8,  process_ycbcr_rgb_16x8_neon);
                    BIND_YCBCR(16x16, process_ycbcr_rgb_16x16_neon);
                    simd_8x8   = "NEON";
                    simd_8x16  = "NEON";
                    simd_16x8  = "NEON";
                    simd_16x16 = "NEON";
                    break;
                case SampleType::U8_BGRA:
                    BIND_YCBCR(8x8,   process_ycbcr_bgra_8x8_neon);
                    BIND_YCBCR(8x16,  process_ycbcr_bgra_8x16_neon);
                    BIND_YCBCR(16x8,  process_ycbcr_bgra_16x8_neon);
                    BIND_YCBCR(16x16, process_ycbcr_bgra_16x16_neon);
                    simd_8x8   = "NEON";
                    simd_8x16  = "NEON";
                    simd_16x8  = "NEON";
                    simd_16x16 = "NEON";
                    break;
                case SampleType::U8_RGBA:
                    BIND_YCBCR(8x8,   process_ycbcr_rgba_8x8_neon);
                    BIND_YCBCR(8x16,  process_ycbcr_rgba_8x16_neon);
                    BIND_YCBCR(16x8,  process_ycbcr_rgba_16x8_neon);
                    BIND_YCBCR(16x16, process_ycbcr_rgba_16x16_neon);
                    simd_8x8   = "NEON";
                    simd_8x16  = "NEON";
                    simd_16x8  = "NEON";
                    simd_16x16 = "NEON";
                    break;
            }
        }

#endif

#if defined(MANGO_ENABLE_SSE2)

        if (flags & INTEL_SSE2)
        {
            switch (sample)
            {
                case SampleType::U8_Y:
                    break;
                case SampleType::U8_BGR:
                    break;
                case SampleType::U8_RGB:
                    break;
                case SampleType::U8_BGRA:
                    BIND_YCBCR(8x8,   process_ycbcr_bgra_8x8_sse2);
                    BIND_YCBCR(8x16,  process_ycbcr_bgra_8x16_sse2);
                    BIND_YCBCR(16x8,  process_ycbcr_bgra_16x8_sse2);
                    BIND_YCBCR(16x16, process_ycbcr_bgra_16x16_sse2);
                    simd_8x8   = "SSE2";
                    simd_8x16  = "SSE2";
                    simd_16x8  = "SSE2";
                    simd_16x16 = "SSE2";
                    break;
                case SampleType::U8_RGBA:
                    BIND_YCBCR(8x8,   process_ycbcr_rgba_8x8_sse2);
                    BIND_YCBCR(8x16,  process_ycbcr_rgba_8x16_sse2);
                    BIND_YCBCR(16x8,  process_ycbcr_rgba_16x8_sse2);
                    BIND_YCBCR(16x16, process_ycbcr_rgba_16x16_sse2);
                    simd_8x8   = "SSE2";
                    simd_8x16  = "SSE2";
                    simd_16x8  = "SSE2";
                    simd_16x16 = "SSE2";
                    break;
            }
        }

#endif // MANGO_ENABLE_SSE2

#if defined(MANGO_ENABLE_SSE4_1)

        if (flags & INTEL_SSE4_1)
        {
            switch (sample)
            {
                case SampleType::U8_Y:
                    break;
                case SampleType::U8_BGR:
                    BIND_YCBCR(8x8,   process_ycbcr_bgr_8x8_sse41);
                    BIND_YCBCR(8x16,  process_ycbcr_bgr_8x16_sse41);
                    BIND_YCBCR(16x8,  process_ycbcr_bgr_16x8_sse41);
                    BIND_YCBCR(16x16, process_ycbcr_bgr_16x16_sse41);
                    simd_8x8   = "SSE4.1";
                    simd_8x16  = "SSE4.1";
                    simd_16x8  = "SSE4.1";
                    simd_16x16 = "SSE4.1";
                    break;
                case SampleType::U8_RGB:
                    BIND_YCBCR(8x8,   process_ycbcr_rgb_8x8_sse41);
                    BIND_YCBCR(8x16,  process_ycbcr_rgb_8x16_sse41);
                    BIND_YCBCR(16x8,  process_ycbcr_rgb_16x8_sse41);
                    BIND_YCBCR(16x16, process_ycbcr_rgb_16x16_sse41);
                    simd_8x8   = "SSE4.1";
                    simd_8x16  = "SSE4.1";
                    simd_16x8  = "SSE4.1";
                    simd_16x16 = "SSE4.1";
                    break;
                case SampleType::U8_BGRA:
                    break;
                case SampleType::U8_RGBA:
                    break;
            }
        }

#endif // MANGO_ENABLE_SSE4_1

#if defined(MANGO_ENABLE_AVX2)

        if (flags & INTEL_AVX2)
        {
            switch (sample)
            {
                case SampleType::U8_Y:
                    break;
                case SampleType::U8_BGR:
                    break;
                case SampleType::U8_RGB:
                    break;
                case SampleType::U8_BGRA:
                    break;
                case SampleType::U8_RGBA:
                    BIND_YCBCR(8x8, process_ycbcr_rgba_8x8_avx2);
                    simd_8x8   = "AVX2";
                    break;
            }
        }

#endif // MANGO_ENABLE_AVX2

        std::string id;

        processState.color = nullptr;

        // determine jpeg type -> select innerloops
        switch (m_components)
        {
            case 1:
                processState.color = color_y;
                id = "Y";
                break;

            case 3:
                processState.color = color_ycbcr;
                id = "YCbCr";

                // The 8-wide kernels read 8x8 blocks. A reduced iDCT uses the generic path.
                if (processState.samples == 8 && blocks_in_mcu <= 6)
                {
                    if (xblock == 8 && yblock == 8)
                    {
                        if (color_ycbcr_8x8)
                        {
                            processState.color = color_ycbcr_8x8;
                            id = fmt::format("YCbCr 8x8 {}", simd_8x8);
                        }
                    }

                    if (xblock == 8 && yblock == 16)
                    {
                        if (color_ycbcr_8x16)
                        {
                            processState.color = color_ycbcr_8x16;
                            id = fmt::format("YCbCr 8x16 {}", simd_8x16);
                        }
                    }

                    if (xblock == 16 && yblock == 8)
                    {
                        if (color_ycbcr_16x8)
                        {
                            processState.color = color_ycbcr_16x8;
                            id = fmt::format("YCbCr 16x8 {}", simd_16x8);
                        }
                    }

                    if (xblock == 16 && yblock == 16)
                    {
                        if (color_ycbcr_16x16)
                        {
                            processState.color = color_ycbcr_16x16;
                            id = fmt::format("YCbCr 16x16 {}", simd_16x16);
                        }
                    }
                }
                break;

            case 4:
                if (getCmykIcc().size && processState.colorspace == ColorSpace::CMYK)
                {
                    // Raw CMYK + ICC: store plates, invert Adobe encoding, LittleCMS to sRGB.
                    processState.color = process_cmyk_store_rgba;
                    m_cmyk_store_mode = true;
                }
                else
                {
                    // YCCK (and CMYK without ICC): convert in the MCU kernel.
                    processState.color = color_cmyk;
                    m_cmyk_store_mode = false;
                }
                id = "CMYK";
                break;
        }

        if (m_rgb_colorspace || options.jpeg_colorspace_rgb)
        {
            processState.color = color_rgb;
            id = "RGB";
        }

#undef BIND_YCBCR

        m_ycbcr_name = id;

        printLine(Print::Debug, "[ConfigureCPU]");
        printLine(Print::Debug, "  Color: {}", id);
        printLine(Print::Debug, "  iDCT: {}", m_idct_name);
        printLine(Print::Debug, "");
    }

    ImageDecodeStatus StreamDecoder::decode(const Surface& target, const ImageDecodeOptions& options)
    {
        m_decode_status = ImageDecodeStatus();
        m_cmyk_store_mode = false;
        m_cmyk_icc_applied = false;

        if (!scan_memory.address || !header)
        {
            m_decode_status.setError(header.info);
            return m_decode_status;
        }

        if (options.jpeg_idct_scale == 2 || options.jpeg_idct_scale == 4 || options.jpeg_idct_scale == 8)
            m_idct_scale = options.jpeg_idct_scale;
        applyOutputScale();

        // determine if we need a full-surface temporary storage
        if (is_progressive || is_multiscan)
        {
            // allocate blocks (zeroed: multiscan fills components across separate SOS scans)
            size_t num_blocks = size_t(mcus) * blocks_in_mcu;
            blockVector.resize(num_blocks * 64);
            std::memset(blockVector, 0, blockVector.size() * sizeof(s16));
        }

        // find best matching format
        SampleFormat sf = getSampleFormat(target.format);

        // configure innerloops based on CPU caps
        configureCPU(sf.sample, options);

        // configure multithreading
        m_hardware_concurrency = int(options.multithread ? ThreadPool::getHardwareConcurrency() : 1);

        if (m_components == 4)
        {
            // CMYK / YCCK is the slow path; keep entropy + finish serial for correctness.
            m_hardware_concurrency = 1;
        }

        if (is_lossless)
        {
            // lossless only supports L8 and RGBA
            if (m_components == 1)
            {
                sf.sample = SampleType::U8_Y;
                sf.format = LuminanceFormat(8, Format::UNORM, 8, 0);
            }
            else
            {
                sf.sample = SampleType::U8_RGBA;
                sf.format = Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
            }

            // must decode in scan order for predictors
            m_hardware_concurrency = 1;
        }
        else if (m_components == 4)
        {
            // CMYK / YCCK is in the slow-path anyway so force RGBA
            sf.sample = SampleType::U8_RGBA;
            sf.format = Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        }

        m_decode_status.direct = true;

        if (target.width < m_width || target.height < m_height)
        {
            m_decode_status.direct = false;
        }

        if (target.format != sf.format)
        {
            m_decode_status.direct = false;
        }

        // set decoding target surface
        m_sink.interface = m_interface;
        m_sink.target = &target;
        m_sink.surface = &target;
        m_sink.direct = m_decode_status.direct;

        std::unique_ptr<Bitmap> temp;

        if (!m_decode_status.direct)
        {
            // create a temporary decoding target
            temp = std::make_unique<Bitmap>(m_aligned_width, m_aligned_height, sf.format);
            m_sink.surface = temp.get();
        }

        // ICC CMYK stores raw plates during MCU assembly; band callbacks would upload
        // pre-transform data (ifap tiles) and leave a mix of wrong/correct pixels.
        ImageDecodeCallback saved_callback;
        const bool suppress_cmyk_callbacks = m_cmyk_store_mode && m_interface;
        if (suppress_cmyk_callbacks)
        {
            saved_callback = m_interface->callback;
            m_interface->callback = nullptr;
        }

        // decoding
        parse(scan_memory, true);

        if (!header)
        {
            blockVector.resize(0);
            if (suppress_cmyk_callbacks)
            {
                m_interface->callback = saved_callback;
            }
            m_decode_status.setError(header.info);
            return m_decode_status;
        }

        if (m_interface->cancelled)
        {
            blockVector.resize(0);
            if (suppress_cmyk_callbacks)
            {
                m_interface->callback = saved_callback;
            }
            m_decode_status.info = getInfo();
            return m_decode_status;
        }

        if ((is_progressive || is_multiscan) && !is_lossless)
        {
            finishProgressive();
        }

        if (is_lossless && !m_sink.direct)
        {
            // lossless writes the working surface in one pass (no band blits)
            Surface source(*m_sink.surface, 0, 0, m_width, m_height);
            m_sink.target->blit(0, 0, source);
        }
        else if (m_components == 4 && m_cmyk_store_mode)
        {
            ConstMemory profile = getCmykIcc();
            Surface surface = m_decode_status.direct
                ? Surface(*m_sink.surface, 0, 0, m_width, m_height)
                : Surface(*m_sink.surface, 0, 0, m_width, m_height);

            if (profile.size && transform_cmyk_surface_to_srgb(surface, profile, processState.colorspace == ColorSpace::CMYK))
            {
                m_cmyk_icc_applied = true;
                icc_buffer.reset();
                m_source_icc.reset();

                if (!m_decode_status.direct)
                {
                    m_sink.target->blit(0, 0, surface);
                }
            }
            else
            {
                simple_cmyk_surface_to_rgba(surface);

                if (!m_decode_status.direct)
                {
                    m_sink.target->blit(0, 0, surface);
                }
            }
        }

        if (suppress_cmyk_callbacks)
        {
            m_interface->callback = saved_callback;

            // Async decoders rely on band callbacks; ICC CMYK suppressed them during
            // assembly. ImageDecoder::launch() does not dispatch when async=true.
            if (saved_callback && !m_interface->cancelled)
            {
                ImageDecodeRect rect;

                rect.x = 0;
                rect.y = 0;
                rect.width = m_width;
                rect.height = m_height;
                rect.progress = 1.0f;

                m_interface->clipAndDispatch(*m_sink.target, rect);
            }
        }

        blockVector.resize(0);
        m_decode_status.info = getInfo();

        return m_decode_status;
    }

    ImageDecodeStatus StreamDecoder::decodeCoefficients(const ImageDecodeOptions& options)
    {
        m_decode_status = ImageDecodeStatus();
        m_coeff_band_index = 0;

        if (!m_coeff_sink)
        {
            m_decode_status.setError("Coefficient sink is not registered.");
            return m_decode_status;
        }

        if (!scan_memory.address || !header)
        {
            m_decode_status.setError(header.info);
            return m_decode_status;
        }

        if (is_lossless)
        {
            m_decode_status.setError("Lossless JPEG has no DCT coefficients.");
            return m_decode_status;
        }

        const size_t frame_samples = size_t(xmcu) * size_t(ymcu) * size_t(blocks_in_mcu) * 64;
        if (!m_coeff_storage || m_coeff_storage_samples < frame_samples)
        {
            m_decode_status.setError("decodeCoefficients requires setCoeffStorage() for the full frame.");
            return m_decode_status;
        }

        if (m_coeff_order == CoeffOrder::Spectral)
        {
            ensureSpectralQuantTables();
        }

        if (is_progressive || is_multiscan)
        {
            std::memset(m_coeff_storage, 0, frame_samples * sizeof(s16));
        }

        // Coefficient path: Spectral MCU writes. Parallel Huffman when the scan
        // has independent restart segments (Mango1 offsets, or DRI with
        // restartInterval == xmcu — same rules as decodeSequentialMT).
        m_coefficients_only = true;
        m_hardware_concurrency = int(options.multithread ? ThreadPool::getHardwareConcurrency() : 1);
        m_sink.interface = m_interface;
        m_sink.target = nullptr;
        m_sink.surface = nullptr;
        m_sink.direct = true;

        parse(scan_memory, true);

        if (!header)
        {
            blockVector.resize(0);
            m_coefficients_only = false;
            m_decode_status.setError(header.info);
            return m_decode_status;
        }

        if (m_interface && m_interface->cancelled)
        {
            blockVector.resize(0);
            m_coefficients_only = false;
            m_decode_status.info = getInfo();
            return m_decode_status;
        }

        if ((is_progressive || is_multiscan) && !is_lossless)
        {
            finishProgressive();
        }

        blockVector.resize(0);
        m_coefficients_only = false;
        m_decode_status.direct = true;
        m_decode_status.info = getInfo();
        return m_decode_status;
    }

    std::string StreamDecoder::chromaSubsampling() const
    {
        if (m_components <= 1)
            return "grayscale";

        if (Hmax == 1 && Vmax == 1)
            return "4:4:4";
        if (Hmax == 2 && Vmax == 1)
            return "4:2:2";
        if (Hmax == 2 && Vmax == 2)
            return "4:2:0";

        return fmt::format("custom (H{}V{})", Hmax, Vmax);
    }

    std::string StreamDecoder::getInfo() const
    {
        std::string info = m_encoding;

        info += ", ";
        info += m_compression;

        if (!m_idct_name.empty())
        {
            info += ", iDCT: ";
            info += m_idct_name;
        }

        if (!m_ycbcr_name.empty())
        {
            info += ", ";
            info += m_ycbcr_name;
        }

        if (restartInterval > 0)
        {
            info += " [RST]";
        }

        return info;
    }

    int StreamDecoder::getTaskSize(int tasks) const
    {
        // Cap concurrency for scheduling; keep each queue job fat enough that
        // Huffman ≫ enqueue overhead (64+ core boxes otherwise get N≈1..2).
        constexpr int max_threads = 64;
        constexpr int min_rows_per_task = 8;
        const int threads = std::min(m_hardware_concurrency, max_threads);
        if (threads <= 1)
        {
            return 0;
        }
        return std::min(tasks, std::max(tasks / threads, min_rows_per_task));
    }

    const u8* StreamDecoder::skipRestartMarkers(const u8* p, const u8* end, int count) const
    {
        for (int n = 0; n < count; ++n)
        {
            p = seekMarker(p, end);
            if (!isRestartMarker(p))
            {
                return end;
            }
            p += 2;
        }
        return p;
    }

    void StreamDecoder::decodeLossless()
    {
        int predictor = decodeState.spectral_start;
        int pointTransform = decodeState.successive_low;

        auto decodeFunction = huff_decode_mcu_lossless;

        if (decodeState.is_arithmetic)
        {
            decodeFunction = arith_decode_mcu_lossless;
        }

        const int xsize = m_width;
        const int ysize = m_height;
        const int n_components = decodeState.comps_in_scan;

        const int initPredictor = 1 << (m_precision - pointTransform - 1);
        const int sample_mask = 0xffff;

        std::vector<int> scanLineCache[JPEG_MAX_BLOCKS_IN_MCU];
        std::vector<int> prevRowCache[JPEG_MAX_BLOCKS_IN_MCU];

        for (int i = 0; i < n_components; ++i)
        {
            scanLineCache[i] = std::vector<int>(xsize, 0);
            prevRowCache[i] = std::vector<int>(xsize, 0);
        }

        bool first = true;
        bool firstRowOfInterval = true;

        for (int y = 0; y < ysize; ++y)
        {
            if (m_interface->cancelled)
            {
                break;
            }

            u8* image = m_sink.surface->address<u8>(0, y);

            for (int x = 0; x < xsize; ++x)
            {
                int data[JPEG_MAX_BLOCKS_IN_MCU];
                const bool init = first;

                decodeFunction(data, &decodeState);

                if (handleRestart())
                {
                    first = true;
                    firstRowOfInterval = true;
                }
                else
                {
                    first = false;
                }

                for (int currentComponent = 0; currentComponent < n_components; ++currentComponent)
                {
                    int* cache = scanLineCache[currentComponent].data();
                    const int* prev_row = prevRowCache[currentComponent].data();
                    int P = initPredictor;
                    int sample = 0;

                    if (!decodeState.is_arithmetic)
                    {
                        if (!init)
                        {
                            if (firstRowOfInterval)
                            {
                                // First row of scan/restart interval always uses horizontal predictor (1).
                                P = cache[x - 1];
                            }
                            else if (x == 0)
                            {
                                // First column of remaining rows uses vertical predictor (2).
                                P = prev_row[0];
                            }
                            else
                            {
                                const int Ra = cache[x - 1];
                                const int Rb = prev_row[x];
                                const int Rc = prev_row[x - 1];

                                switch (predictor)
                                {
                                    case 0:
                                        P = 0;
                                        break;
                                    case 1:
                                        P = Ra;
                                        break;
                                    case 2:
                                        P = Rb;
                                        break;
                                    case 3:
                                        P = Rc;
                                        break;
                                    case 4:
                                        P = Ra + Rb - Rc;
                                        break;
                                    case 5:
                                        P = Ra + ((Rb - Rc) >> 1);
                                        break;
                                    case 6:
                                        P = Rb + ((Ra - Rc) >> 1);
                                        break;
                                    case 7:
                                        P = (Ra + Rb) >> 1;
                                        break;
                                }
                            }
                        }

                        const int diff = data[currentComponent];
                        sample = (diff + P) & sample_mask;
                    }
                    else
                    {
                        sample = data[currentComponent] & sample_mask;
                    }

                    cache[x] = sample;

                    if (pointTransform > 0)
                    {
                        sample <<= pointTransform;
                    }

                    data[currentComponent] = s16(sample >> (m_precision - 8));
                }

                if (n_components == 1)
                {
                    image[0] = u8_clamp(data[0]);
                    image += 1;
                }
                else
                {
                    image[0] = u8_clamp(data[0]); // red
                    image[1] = u8_clamp(data[1]); // green
                    image[2] = u8_clamp(data[2]); // blue
                    image[3] = 0xff;
                    image += 4;
                }
            }

            for (int i = 0; i < n_components; ++i)
            {
                prevRowCache[i] = scanLineCache[i];
            }

            if (!first)
            {
                firstRowOfInterval = false;
            }
        }
    }

    void StreamDecoder::decodeSequential()
    {
        if (m_coefficients_only)
        {
            decodeSequentialCoefficients();
            return;
        }

        if (m_hardware_concurrency > 1)
        {
            int n = getTaskSize(ymcu);
            decodeSequentialMT(n);
        }
        else
        {
            decodeSequentialST();
        }
    }

    void StreamDecoder::decodeSequentialCoefficients()
    {
        const int mcu_data_size = blocks_in_mcu * 64;

        auto emitRows = [&](int y0, int y1, const u8* row0_ptr, auto advance_row)
        {
            const int rows = y1 - y0;
            const size_t samples = size_t(rows) * size_t(xmcu) * size_t(mcu_data_size);
            const bool last = (y1 >= ymcu);

            CoeffSpan span = bindCoeffSpan(y0, samples);
            if (!span.data)
            {
                header.setError("Coefficient band allocation failed.");
                return false;
            }

            const u8* ptr = row0_ptr;
            s16* out = span.data;

            for (int row = y0; row < y1; ++row)
            {
                DecodeState state = decodeState;
                state.buffer.ptr = ptr;

                for (int x = 0; x < xmcu; ++x)
                {
                    state.decode(out, &state);
                    out += mcu_data_size;
                }

                ptr = advance_row(state.buffer.ptr, row);
                if (!ptr)
                {
                    discardCoeffSpan(span);
                    header.setError("Coefficient restart segment truncated.");
                    return false;
                }
            }

            emitCoeffBand(span.data, samples, y0, y1, last, span.recycle);
            return true;
        };

        // -----------------------------------------------------------------
        // Mango1: APP14 offsets → independent MCU-row entropy (same as pixel MT)
        // -----------------------------------------------------------------
        if (!m_restart_offsets.empty())
        {
            if (m_restart_offsets.size() < size_t(ymcu))
            {
                header.setError("Mango1 restart offset table is shorter than ymcu.");
                return;
            }

            const u32* offsets = m_restart_offsets.data();
            const u8* scan_start = decodeState.buffer.ptr;
            const int N = (m_hardware_concurrency > 1) ? std::max(getTaskSize(ymcu), 1) : ymcu;

            if (m_hardware_concurrency > 1 && N < ymcu)
            {
                ConcurrentQueue queue("jpeg.coeff.mango1");

                for (int y = 0; y < ymcu; y += N)
                {
                    if (m_interface && m_interface->cancelled)
                    {
                        queue.cancel();
                        break;
                    }

                    const int y0 = y;
                    const int y1 = std::min(y + N, ymcu);
                    const int rows = y1 - y0;
                    const size_t samples = size_t(rows) * size_t(xmcu) * size_t(mcu_data_size);
                    const bool last = (y1 >= ymcu);
                    const u8* row0_ptr = (y0 == 0) ? scan_start : (m_memory.address + offsets[y0 - 1]);

                    CoeffSpan span = bindCoeffSpan(y0, samples);
                    if (!span.data)
                    {
                        header.setError("Coefficient band allocation failed.");
                        queue.cancel();
                        return;
                    }

                    queue.enqueue([=, this]
                    {
                        if (m_interface && m_interface->cancelled)
                        {
                            discardCoeffSpan(span);
                            return;
                        }

                        const u8* ptr = row0_ptr;
                        s16* out = span.data;

                        for (int row = y0; row < y1; ++row)
                        {
                            if (m_interface && m_interface->cancelled)
                            {
                                discardCoeffSpan(span);
                                return;
                            }

                            // Fresh state each row: DC predictors restart at segment boundary
                            // (offsets point past each RST; same model as decodeSequentialMT).
                            DecodeState state = decodeState;
                            state.buffer.ptr = ptr;
                            ptr = m_memory.address + offsets[row];

                            for (int x = 0; x < xmcu; ++x)
                            {
                                state.decode(out, &state);
                                out += mcu_data_size;
                            }
                        }

                        emitCoeffBand(span.data, samples, y0, y1, last, span.recycle);
                    });
                }

                queue.wait();
            }
            else
            {
                for (int y = 0; y < ymcu; )
                {
                    if (m_interface && m_interface->cancelled)
                        break;

                    const int y0 = y;
                    const int y1 = std::min(y + std::max(N, 1), ymcu);
                    const u8* row0_ptr = (y0 == 0) ? scan_start : (m_memory.address + offsets[y0 - 1]);

                    if (!emitRows(y0, y1, row0_ptr, [&](const u8*, int row) -> const u8*
                    {
                        return m_memory.address + offsets[row];
                    }))
                    {
                        return;
                    }

                    y = y1;
                }
            }

            decodeState.buffer.ptr = m_memory.address + offsets[ymcu - 1];
            return;
        }

        // -----------------------------------------------------------------
        // Standard DRI with one restart per MCU row → parallel (pixel MT twin)
        // -----------------------------------------------------------------
        if (restartInterval == xmcu && m_hardware_concurrency > 1)
        {
            ConcurrentQueue queue("jpeg.coeff.dri");
            const int N = std::max(getTaskSize(ymcu), 1);
            const u8* p = decodeState.buffer.ptr;

            for (int y = 0; y < ymcu; y += N)
            {
                if (m_interface && m_interface->cancelled)
                {
                    queue.cancel();
                    break;
                }

                const int y0 = y;
                const int y1 = std::min(y + N, ymcu);
                const int rows = y1 - y0;
                const size_t samples = size_t(rows) * size_t(xmcu) * size_t(mcu_data_size);
                const bool last = (y1 >= ymcu);

                CoeffSpan span = bindCoeffSpan(y0, samples);
                if (!span.data)
                {
                    header.setError("Coefficient band allocation failed.");
                    queue.cancel();
                    return;
                }

                queue.enqueue([=, this] (const u8* p_start)
                {
                    if (m_interface && m_interface->cancelled)
                    {
                        discardCoeffSpan(span);
                        return;
                    }

                    const u8* ptr = p_start;
                    s16* out = span.data;

                    for (int row = y0; row < y1; ++row)
                    {
                        if (m_interface && m_interface->cancelled)
                        {
                            discardCoeffSpan(span);
                            return;
                        }

                        // Fresh state each row — DC cleared; RST skipped after the row.
                        DecodeState state = decodeState;
                        state.buffer.ptr = ptr;

                        for (int x = 0; x < xmcu; ++x)
                        {
                            state.decode(out, &state);
                            out += mcu_data_size;
                        }

                        ptr = seekMarker(state.buffer.ptr, state.buffer.end);
                        if (isRestartMarker(ptr))
                        {
                            ptr += 2;
                        }

                        if (ptr >= state.buffer.end)
                        {
                            discardCoeffSpan(span);
                            return;
                        }
                    }

                    emitCoeffBand(span.data, samples, y0, y1, last, span.recycle);
                }, p);

                // One walk to the N-th RST → start of the next task's first row.
                p = skipRestartMarkers(p, decodeState.buffer.end, y1 - y0);
                if (p >= decodeState.buffer.end)
                {
                    break;
                }
            }

            queue.wait();
            p = seekMarker(p - 12, decodeState.buffer.end);
            decodeState.buffer.ptr = p;
            return;
        }

        // -----------------------------------------------------------------
        // Serial entropy → recycled coeff bands (no DRI, or odd DRI spacing)
        // -----------------------------------------------------------------
        // Matches decodeSequentialST restart handling: count MCUs, restart(),
        // seekMarker, skip RSTn. Correct for any restartInterval including
        // mid-row markers (spec-violating but tolerated).
        const int N = 8;
        int restart_counter = 0;

        for (int y = 0; y < ymcu; y += N)
        {
            if (m_interface && m_interface->cancelled)
            {
                break;
            }

            const int y0 = y;
            const int y1 = std::min(y + N, ymcu);
            const int rows = y1 - y0;
            const size_t samples = size_t(rows) * size_t(xmcu) * size_t(mcu_data_size);
            const bool last = (y1 >= ymcu);

            CoeffSpan span = bindCoeffSpan(y0, samples);
            if (!span.data)
            {
                header.setError("Coefficient band allocation failed.");
                return;
            }

            s16* out = span.data;
            bool out_of_data = false;

            for (int row = y0; row < y1 && !out_of_data; ++row)
            {
                for (int x = 0; x < xmcu; ++x)
                {
                    decodeState.decode(out, &decodeState);
                    out += mcu_data_size;

                    if (restartInterval && ++restart_counter == restartInterval)
                    {
                        decodeState.restart();
                        restart_counter = 0;

                        const u8* p = decodeState.buffer.ptr;
                        p = seekMarker(p, decodeState.buffer.end);
                        if (isRestartMarker(p))
                        {
                            p += 2;
                        }

                        if (p >= decodeState.buffer.end)
                        {
                            out_of_data = true;
                            break;
                        }

                        decodeState.buffer.ptr = p;
                    }
                }

                if (decodeState.buffer.ptr >= decodeState.buffer.end)
                {
                    out_of_data = true;
                }
            }

            emitCoeffBand(span.data, samples, y0, y1, last || out_of_data, span.recycle);

            if (out_of_data)
            {
                break;
            }
        }

        const u8* p = seekMarker(decodeState.buffer.ptr - 12, decodeState.buffer.end);
        decodeState.buffer.ptr = p;
    }

    void StreamDecoder::decodeSequentialST()
    {
        if (restartInterval)
        {
            // ---------------------------------------------------------------
            // standard jpeg with DRI marker present
            // ---------------------------------------------------------------

            const size_t stride = m_sink.surface->stride;
            const size_t bytes_per_pixel = m_sink.surface->format.bytes();
            const size_t xstride = bytes_per_pixel * xblock;
            const size_t ystride = stride * yblock;
            const int N = 8;

            const int mcu_data_size = blocks_in_mcu * 64;
            AlignedStorage<s16> data(JPEG_MCU_TILE * JPEG_MAX_SAMPLES_IN_MCU);

            u8* image = m_sink.surface->image;

            int restart_counter = 0;

            for (int scan = 0; scan < ymcu; scan += N)
            {
                if (m_interface->cancelled)
                {
                    break;
                }

                int y0 = scan;
                int y1 = std::min(scan + N, ymcu);

                for (int y = y0; y < y1; ++y)
                {
                    const int xmcu_last = xmcu - 1;
                    const int ymcu_last = ymcu - 1;

                    const int xclip = m_width  % xblock;
                    const int yclip = m_height % yblock;
                    const int xblock_last = xclip ? xclip : xblock;
                    const int yblock_last = yclip ? yclip : yblock;

                    u8* dest = image + y * ystride;
                    const int ysize = y == ymcu_last ? yblock_last : yblock;

                    int n = 0;
                    u8* span_dest = dest;

                    auto flush = [&]()
                    {
                        if (n > 0)
                        {
                            process_span(span_dest, stride, data, n, xblock, ysize);
                            span_dest += size_t(n) * xstride;
                            n = 0;
                        }
                    };

                    for (int x = 0; x < xmcu; ++x)
                    {
                        s16* slot = data + n * mcu_data_size;
                        decodeState.decode(slot, &decodeState);

                        const bool last_clipped = (x == xmcu_last && xblock_last != xblock);
                        if (last_clipped)
                        {
                            flush();
                            process_and_clip(span_dest, stride, slot, xblock_last, ysize);
                            span_dest += xstride;
                        }
                        else
                        {
                            ++n;
                            if (n == JPEG_MCU_TILE)
                            {
                                flush();
                            }
                        }

                        if (++restart_counter == restartInterval)
                        {
                            flush();
                            decodeState.restart();
                            restart_counter = 0;

                            const u8* p = decodeState.buffer.ptr;
                            p = seekMarker(p, decodeState.buffer.end);
                            if (isRestartMarker(p))
                            {
                                p += 2;
                            }

                            if (p >= decodeState.buffer.end)
                            {
                                // out of data
                                break;
                            }

                            decodeState.buffer.ptr = p;
                        }
                    }

                    flush();
                }

                ImageDecodeRect rect;

                rect.x = 0;
                rect.y = y0 * yblock;
                rect.width = m_width;
                rect.height = std::min(m_height, y1 * yblock) - y0 * yblock;
                rect.progress = float(rect.height) / m_height;

                blit_and_update(rect);
            }

            // update parser pointer
            const u8* p = seekMarker(decodeState.buffer.ptr - 12, decodeState.buffer.end);
            decodeState.buffer.ptr = p;
        }
        else
        {
            // ---------------------------------------------------------------
            // standard jpeg - Huffman/Arithmetic decoder must be serial
            // ---------------------------------------------------------------

            const int mcu_data_size = blocks_in_mcu * 64;
            const int N = 8;
            const int ncount = N * xmcu;

            void* aligned_ptr = aligned_malloc(ncount * mcu_data_size * sizeof(s16), 64);
            s16* data = reinterpret_cast<s16*>(aligned_ptr);

            for (int y = 0; y < ymcu; y += N)
            {
                if (m_interface->cancelled)
                {
                    break;
                }

                const int y0 = y;
                const int y1 = std::min(y + N, ymcu);
                const int count = (y1 - y0) * xmcu;

                for (int i = 0; i < count; ++i)
                {
                    decodeState.decode(data + i * mcu_data_size, &decodeState);
                }

                if (decodeState.buffer.ptr >= decodeState.buffer.end)
                {
                    // out of data
                    break;
                }

                process_range(y0, y1, data);
            }

            aligned_free(data);

            // update parser pointer
            const u8* p = seekMarker(decodeState.buffer.ptr - 12, decodeState.buffer.end);
            decodeState.buffer.ptr = p;
        }
    }

    void StreamDecoder::decodeSequentialMT(int N)
    {
        ConcurrentQueue queue("jpeg.sequential");

        if (!m_restart_offsets.empty())
        {
            // -----------------------------------------------------------------
            // custom mango encoded file (APP14:'Mango1' chunk present)
            // -----------------------------------------------------------------

            const size_t stride = m_sink.surface->stride;
            const size_t bytes_per_pixel = m_sink.surface->format.bytes();
            const size_t xstride = bytes_per_pixel * xblock;
            const size_t ystride = stride * yblock;

            const u8* p = decodeState.buffer.ptr;
            u8* image = m_sink.surface->image;

            const u32* offsets = m_restart_offsets.data();

            // Precompute constants
            const int xmcu_last = xmcu - 1;
            const int ymcu_last = ymcu - 1;
            const int xclip = m_width  % xblock;
            const int yclip = m_height % yblock;
            const int xblock_last = xclip ? xclip : xblock;
            const int yblock_last = yclip ? yclip : yblock;

            for (int y = 0; y < ymcu; y += N)
            {
                if (m_interface->cancelled)
                {
                    queue.cancel();
                    break;
                }

                int y0 = y;
                int y1 = std::min(y + N, ymcu);

                // enqueue task
                queue.enqueue([=, this]
                {
                    AlignedStorage<s16> data(JPEG_MCU_TILE * JPEG_MAX_SAMPLES_IN_MCU);
                    const int mcu_data_size = blocks_in_mcu * 64;

                    const u8* ptr = p;

                    for (int i = y0; i < y1; ++i)
                    {
                        if (m_interface->cancelled)
                        {
                            return;
                        }

                        DecodeState state = decodeState;
                        state.buffer.ptr = ptr;
                        ptr = m_memory.address + offsets[i];

                        u8* dest = image + i * ystride;
                        const int height = (i == ymcu_last) ? yblock_last : yblock;

                        for (int x = 0; x < xmcu_last; )
                        {
                            const int n = std::min(JPEG_MCU_TILE, xmcu_last - x);
                            for (int k = 0; k < n; ++k)
                            {
                                state.decode(data + k * mcu_data_size, &state);
                            }
                            process_span(dest, stride, data, n, xblock, height);
                            dest += size_t(n) * xstride;
                            x += n;
                        }

                        // last column
                        state.decode(data, &state);
                        process_and_clip(dest, stride, data, xblock_last, height);
                    }

                    ImageDecodeRect rect;

                    rect.x = 0;
                    rect.y = y0 * yblock;
                    rect.width = m_width;
                    rect.height = std::min(m_height, y1 * yblock) - y0 * yblock;
                    rect.progress = float(rect.height) / m_height;

                    blit_and_update(rect);
                });

                // use last offset in the range
                p = m_memory.address + offsets[y1 - 1];
            }

            // update parser pointer
            decodeState.buffer.ptr = p;
        }
        else if (restartInterval)
        {
            // ---------------------------------------------------------------
            // standard jpeg with DRI marker present
            // ---------------------------------------------------------------

            //if (restartInterval < xmcu || restartInterval % xmcu)
            if (restartInterval != xmcu)
            {
                // restart markers are in middle of MCU scan which is against the specification
                // we can still handle this in sequential code
                decodeSequentialST();
                return;
            }

            const u8* p = decodeState.buffer.ptr;

            const size_t stride = m_sink.surface->stride;
            const size_t bytes_per_pixel = m_sink.surface->format.bytes();
            const size_t xstride = bytes_per_pixel * xblock;
            const size_t ystride = stride * yblock;

            u8* image = m_sink.surface->image;

            // Precompute constants
            const int xmcu_last = xmcu - 1;
            const int ymcu_last = ymcu - 1;
            const int xclip = m_width  % xblock;
            const int yclip = m_height % yblock;
            const int xblock_last = xclip ? xclip : xblock;
            const int yblock_last = yclip ? yclip : yblock;

            for (int y = 0; y < ymcu; y += N)
            {
                if (m_interface->cancelled)
                {
                    queue.cancel();
                    break;
                }

                int y0 = y;
                int y1 = std::min(y + N, ymcu);

                // enqueue task
                queue.enqueue([=, this] (const u8* p_start)
                {
                    AlignedStorage<s16> data(JPEG_MCU_TILE * JPEG_MAX_SAMPLES_IN_MCU);
                    const int mcu_data_size = blocks_in_mcu * 64;
                    const u8* p = p_start;

                    for (int y = y0; y < y1; ++y)
                    {
                        if (m_interface->cancelled)
                        {
                            return;
                        }

                        DecodeState state = decodeState;
                        state.buffer.ptr = p;

                        u8* dest = image + y * ystride;
                        const int height = (y == ymcu_last) ? yblock_last : yblock;

                        for (int x = 0; x < xmcu_last; )
                        {
                            const int n = std::min(JPEG_MCU_TILE, xmcu_last - x);
                            for (int k = 0; k < n; ++k)
                            {
                                state.decode(data + k * mcu_data_size, &state);
                            }
                            process_span(dest, stride, data, n, xblock, height);
                            dest += size_t(n) * xstride;
                            x += n;
                        }

                        // last column
                        state.decode(data, &state);
                        process_and_clip(dest, stride, data, xblock_last, height);

                        p = seekMarker(state.buffer.ptr, state.buffer.end);
                        if (isRestartMarker(p))
                        {
                            p += 2;
                        }

                        if (p >= state.buffer.end)
                        {
                            // out of data
                            return;
                        }
                    }

                    ImageDecodeRect rect;

                    rect.x = 0;
                    rect.y = y0 * yblock;
                    rect.width = m_width;
                    rect.height = std::min(m_height, y1 * yblock) - y0 * yblock;
                    rect.progress = float(rect.height) / m_height;

                    blit_and_update(rect);
                }, p);

                // skip N restart intervals (handled by the task queue)
                p = skipRestartMarkers(p, decodeState.buffer.end, y1 - y0);
                if (p >= decodeState.buffer.end)
                {
                    // out of data
                    break;
                }
            }

            // update parser pointer
            p = seekMarker(p - 12, decodeState.buffer.end);
            decodeState.buffer.ptr = p;
        }
        else
        {
            // ---------------------------------------------------------------
            // standard jpeg - Huffman/Arithmetic decoder must be serial
            // ---------------------------------------------------------------

            const int mcu_data_size = blocks_in_mcu * 64;

            for (int y = 0; y < ymcu; y += N)
            {
                if (m_interface->cancelled)
                {
                    // NOTE: Don't cancel queue it deallocates memory
                    break;
                }

                const int y0 = y;
                const int y1 = std::min(y + N, ymcu);
                const int count = (y1 - y0) * xmcu;
                printLine(Print::Debug, "  Process: [{}, {}] --> ThreadPool.", y0, y1 - 1);

                void* aligned_ptr = aligned_malloc(count * mcu_data_size * sizeof(s16), 64);
                s16* data = reinterpret_cast<s16*>(aligned_ptr);

                for (int i = 0; i < count; ++i)
                {
                    decodeState.decode(data + i * mcu_data_size, &decodeState);
                }

                // enqueue task
                queue.enqueue([=, this]
                {
                    if (!m_interface->cancelled)
                    {
                        process_range(y0, y1, data);
                    }

                    aligned_free(aligned_ptr);
                });
            }

            // update parser pointer
            const u8* p = seekMarker(decodeState.buffer.ptr - 12, decodeState.buffer.end);
            decodeState.buffer.ptr = p;
        }
    }

    void StreamDecoder::decodeMultiScan()
    {
        s16* data = progressiveCoeffBase();
        data += decodeState.block[0].offset;

        for (int y = 0; y < ymcu; ++y)
        {
            if (m_interface->cancelled)
            {
                break;
            }

            for (int x = 0; x < xmcu; ++x)
            {
                decodeState.decode(data, &decodeState);
                data += blocks_in_mcu * 64;
            }

            if (isRestartMarker(decodeState.buffer.ptr))
            {
                decodeState.restart();
                decodeState.buffer.ptr += 2;
            }
        }
    }

    void StreamDecoder::decodeProgressive()
    {
        if (decodeState.spectral_start == 0)
        {
            if (decodeState.comps_in_scan == 1 && decodeState.blocks > 1)
            {
                decodeState.block[0].offset = 0;
                decodeState.blocks = 1;

                decodeProgressiveAC();
            }
            else
            {
                decodeProgressiveDC();
            }
        }
        else
        {
            decodeProgressiveAC();
        }
    }

    void StreamDecoder::decodeProgressiveDC()
    {
        if (restartInterval)
        {
            s16* data = progressiveCoeffBase();

            const u8* p = decodeState.buffer.ptr;

            ConcurrentQueue queue("jpeg.progressive.dc");

            for (int i = 0; i < mcus; i += restartInterval)
            {
                if (m_interface->cancelled)
                {
                    queue.cancel();
                    break;
                }

                // enqueue task
                queue.enqueue([=, this]
                {
                    DecodeState state = decodeState;
                    state.buffer.ptr = p;

                    s16* dest = data + i * blocks_in_mcu * 64;

                    const int left = std::min(restartInterval, mcus - i);
                    for (int j = 0; j < left; ++j)
                    {
                        if (!(j & 0x200) && m_interface->cancelled)
                        {
                            break;
                        }
                        state.decode(dest, &state);
                        dest += blocks_in_mcu * 64;
                    }
                });

                p = seekMarker(decodeState.buffer.ptr, decodeState.buffer.end);
                if (isRestartMarker(p))
                {
                    p += 2;
                }
            }

            decodeState.buffer.ptr = p;
        }
        else
        {
            s16* data = progressiveCoeffBase();

            for (int i = 0; i < mcus; ++i)
            {
                if (!(i & 0x200) && m_interface->cancelled)
                {
                    break;
                }

                decodeState.decode(data, &decodeState);
                data += blocks_in_mcu * 64;
            }
        }
    }

    void StreamDecoder::decodeProgressiveAC()
    {
        if (restartInterval)
        {
            s16* data = progressiveCoeffBase();

            const int hsf = scanFrame->hsf;
            const int vsf = scanFrame->vsf;
            const int hsize = (Hmax / hsf) * 8;
            const int vsize = (Vmax / vsf) * 8;

            printLine(Print::Debug, "    hsf: {}, vsf: {}, blocks: {}", hsf, vsf, decodeState.blocks);

            const int scan_offset = scanFrame->offset;
            const int xs = div_ceil(m_width, hsize);
            const int ys = div_ceil(m_height, vsize);
            const int cnt = xs * ys;

            printLine(Print::Debug, "    blocks: {} x {} ({} x {})", xs, ys, xs * hsize, ys * vsize);

            MANGO_UNREFERENCED(xs);
            MANGO_UNREFERENCED(ys);
            MANGO_UNREFERENCED(hsize);
            MANGO_UNREFERENCED(vsize);

            ConcurrentQueue queue("jpeg.progressive.ac");

            const u8* p = decodeState.buffer.ptr;

            for (int i = 0; i < cnt; i += restartInterval)
            {
                if (m_interface->cancelled)
                {
                    queue.cancel();
                    break;
                }

                // enqueue task
                queue.enqueue([=, this]
                {
                    DecodeState state = decodeState;
                    state.buffer.ptr = p;

                    const int left = std::min(restartInterval, mcus - i);
                    for (int j = 0; j < left; ++j)
                    {
                        if (!(j & 0x200) && m_interface->cancelled)
                        {
                            break;
                        }

                        int n = i + j;
                        int x = n % xmcu;
                        int y = n / xmcu;

                        int mcu_yoffset = (y / vsf) * xmcu;
                        int block_yoffset = ((y % vsf) * hsf) + scan_offset;

                        int mcu_offset = (mcu_yoffset + (x / hsf)) * blocks_in_mcu;
                        int block_offset = (x % hsf) + block_yoffset;
                        s16* mcudata = data + (block_offset + mcu_offset) * 64;

                        state.decode(mcudata, &state);
                    }
                });

                p = seekMarker(decodeState.buffer.ptr, decodeState.buffer.end);
                if (isRestartMarker(p))
                {
                    p += 2;
                }
            }

            decodeState.buffer.ptr = p;
        }
        else
        {
            s16* data = progressiveCoeffBase();

            const int hsf = scanFrame->hsf;
            const int vsf = scanFrame->vsf;
            const int hsize = (Hmax / hsf) * 8;
            const int vsize = (Vmax / vsf) * 8;

            printLine(Print::Debug, "    hsf: {}, vsf: {}, blocks: {}", hsf, vsf, decodeState.blocks);

            const int scan_offset = scanFrame->offset;
            const int xs = div_ceil(m_width, hsize);
            const int ys = div_ceil(m_height, vsize);

            printLine(Print::Debug, "    blocks: {} x {} ({} x {})", xs, ys, xs * hsize, ys * vsize);

            for (int y = 0; y < ys; ++y)
            {
                if (m_interface->cancelled)
                {
                    break;
                }

                int mcu_yoffset = (y / vsf) * xmcu;
                int block_yoffset = ((y % vsf) * hsf) + scan_offset;

                for (int x = 0; x < xs; ++x)
                {
                    int mcu_offset = (mcu_yoffset + (x / hsf)) * blocks_in_mcu;
                    int block_offset = (x % hsf) + block_yoffset;
                    s16* mcudata = data + (block_offset + mcu_offset) * 64;

                    decodeState.decode(mcudata, &decodeState);
                }
            }
        }
    }

    void StreamDecoder::finishProgressive()
    {
        if (m_coefficients_only)
        {
            // Progressive scans already accumulated in the caller storage.
            const size_t samples = size_t(mcus) * size_t(blocks_in_mcu) * 64;
            emitCoeffBand(m_coeff_storage, samples, 0, ymcu, true, false);
            return;
        }

        int n = getTaskSize(ymcu);
        if (n)
        {
            ConcurrentQueue queue("jpeg.progressive.finish");

            size_t mcu_stride = size_t(xmcu) * blocks_in_mcu * 64;

            for (int y = 0; y < ymcu; y += n)
            {
                if (m_interface->cancelled)
                {
                    queue.cancel();
                    break;
                }

                const int y0 = y;
                const int y1 = std::min(y + n, ymcu);

                s16* data = blockVector + y0 * mcu_stride;

                printLine(Print::Debug, "  Process: [{}, {}] --> ThreadPool.", y0, y1 - 1);

                // enqueue task
                queue.enqueue([=, this]
                {
                    process_range(y0, y1, data);
                });
            }
        }
        else
        {
            s16* data = progressiveCoeffBase();
            process_range(0, ymcu, data);
        }
    }

    void StreamDecoder::process_range(int y0, int y1, const s16* data)
    {
        const size_t stride = m_sink.surface->stride;
        const size_t bytes_per_pixel = m_sink.surface->format.bytes();
        const size_t xstride = bytes_per_pixel * xblock;
        const size_t ystride = stride * yblock;

        u8* image = m_sink.surface->image;

        const int mcu_data_size = blocks_in_mcu * 64;

        const int xmcu_last = xmcu - 1;
        const int ymcu_last = ymcu - 1;

        const int xclip = m_width  % xblock;
        const int yclip = m_height % yblock;
        const int xblock_last = xclip ? xclip : xblock;
        const int yblock_last = yclip ? yclip : yblock;

        for (int y = y0; y < y1; ++y)
        {
            if (m_interface->cancelled)
            {
                break;
            }

            u8* dest = image + y * ystride;
            int ysize = y == ymcu_last ? yblock_last : yblock;

            process_span(dest, stride, data, xmcu_last, xblock, ysize);
            data += xmcu_last * mcu_data_size;
            dest += xmcu_last * xstride;

            // last column
            process_and_clip(dest, stride, data, xblock_last, ysize);
            data += mcu_data_size;
        }

        ImageDecodeRect rect;

        rect.x = 0;
        rect.y = y0 * yblock;
        rect.width = m_width;
        rect.height = std::min(m_height, y1 * yblock) - y0 * yblock;
        rect.progress = float(rect.height) / m_height;

        blit_and_update(rect);
    }

    void StreamDecoder::color_and_clip(u8* dest, size_t stride, const u8* spatial, int width, int height)
    {
        if (xblock != width || yblock != height)
        {
            u8 temp[JPEG_MAX_SAMPLES_IN_MCU * 4];

            const int bytes_per_scan = width * m_sink.surface->format.bytes();
            const int block_stride = xblock * 4;
            u8* src = temp;

            processState.color(temp, block_stride, spatial, &processState, width, height, 1, 0);

            for (int y = 0; y < height; ++y)
            {
                std::memcpy(dest, src, bytes_per_scan);
                src += block_stride;
                dest += stride;
            }
        }
        else
        {
            processState.color(dest, stride, spatial, &processState, width, height, 1, 0);
        }
    }

    void StreamDecoder::process_span(u8* dest, size_t stride, const s16* data, int count, int width, int height)
    {
        const int mcu_data_size = blocks_in_mcu * 64;
        const size_t xstride = m_sink.surface->format.bytes() * xblock;
        const size_t spatial_stride = processState.spatialMCUBytes();

        alignas(64) u8 slab[JPEG_MCU_TILE * JPEG_MAX_SAMPLES_IN_MCU];

        int remaining = count;
        while (remaining > 0)
        {
            const int n = std::min(remaining, JPEG_MCU_TILE);

            processState.idctSpan(slab, data, n * processState.blocks);

            if (width == xblock && height == yblock)
            {
                processState.color(dest, stride, slab, &processState, width, height, n, xstride);
                dest += size_t(n) * xstride;
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    color_and_clip(dest, stride, slab + i * spatial_stride, width, height);
                    dest += xstride;
                }
            }

            data += n * mcu_data_size;
            remaining -= n;
        }
    }

    void StreamDecoder::process_and_clip(u8* dest, size_t stride, const s16* data, int width, int height)
    {
        alignas(64) u8 spatial[JPEG_MAX_SAMPLES_IN_MCU];
        processState.idctMCU(spatial, data);
        color_and_clip(dest, stride, spatial, width, height);
    }

    void StreamDecoder::blit_and_update(const ImageDecodeRect& rect)
    {
        m_sink.finalize(rect);
    }

    EntropyStream StreamDecoder::extractEntropy(EntropyExtract mode)
    {
        EntropyStream out;

        if (!header)
        {
            out.error = header.info.empty() ? "JPEG header is not valid" : header.info;
            return out;
        }
        if (is_progressive || is_lossless || is_differential || decodeState.is_arithmetic)
        {
            out.error = "entropy extract supports baseline Huffman only";
            return out;
        }
        if (!scan_memory.address || !scan_memory.size)
        {
            out.error = "JPEG scan is missing";
            return out;
        }
        if (ymcu <= 0 || xmcu <= 0)
        {
            out.error = "JPEG MCU grid is missing";
            return out;
        }

        const bool mango = hasMango1();
        if (mango)
        {
            if (m_decode_interval <= 0)
            {
                out.error = "Mango1 interval is missing";
                return out;
            }
            const int rows_per_segment = m_decode_interval;
            const int segment_count = (ymcu + rows_per_segment - 1) / rows_per_segment;
            if (m_restart_offsets.size() != size_t(segment_count))
            {
                out.error = "Mango1 offset count does not match the interval";
                return out;
            }
        }

        m_bind_scan_only = true;
        parse(scan_memory, true);
        m_bind_scan_only = false;

        if (!header)
        {
            out.error = header.info.empty() ? "failed to bind SOS" : header.info;
            return out;
        }

        const u8* const base = m_memory.address;
        const u8* const file_end = base + m_memory.size;
        const u8* const entropy = decodeState.buffer.ptr;
        if (!entropy || entropy < base || entropy >= file_end)
        {
            out.error = "entropy start is outside the file";
            return out;
        }
        if (decodeState.blocks <= 0 || decodeState.blocks > 10)
        {
            out.error = "unsupported MCU block count";
            return out;
        }

        int rows_per_segment = 0;
        size_t packed = 0;

        if (mango)
        {
            rows_per_segment = m_decode_interval;
            const int segment_count = (ymcu + rows_per_segment - 1) / rows_per_segment;
            out.segments.reserve(size_t(segment_count));

            for (int s = 0; s < segment_count; ++s)
            {
                const int y0 = s * rows_per_segment;
                const int y1 = std::min(y0 + rows_per_segment, ymcu);
                const u8* begin = (s == 0) ? entropy : (base + m_restart_offsets[size_t(s - 1)]);
                const u8* end = base + m_restart_offsets[size_t(s)];

                if (begin < base || end > file_end || begin >= end)
                {
                    out.error = "Mango1 segment is outside the file";
                    out.segments.clear();
                    return out;
                }

                // Older files end every interval, including the last, with RSTn and
                // the offset points just past it. New files replace the final RSTn
                // with EOI and store that offset on the EOI byte, so the last
                // segment has no marker to strip.
                const bool last = (s + 1 == segment_count);
                const bool eoi = last && (end + 2 <= file_end) && bigEndian::uload16(end) == MARKER_EOI;
                if ((end - begin) >= 2 && isRestartMarker(end - 2))
                {
                    end -= 2;
                }
                else if (!eoi)
                {
                    out.error = "Mango1 segment is missing its trailing RST marker";
                    out.segments.clear();
                    return out;
                }

                EntropySegment seg;
                seg.bytes = ConstMemory(begin, size_t(end - begin));
                seg.mcu_y0 = y0;
                seg.mcu_y1 = y1;
                seg.mcus = (y1 - y0) * xmcu;
                seg.packed_offset = packed;
                seg.packed_size = seg.bytes.size;
                packed += seg.bytes.size;
                out.segments.push_back(seg);
            }

            const EntropySegment& tail = out.segments.back();
            out.scan = ConstMemory(entropy, size_t(tail.bytes.end() - entropy));
        }
        else if (mode == EntropyExtract::Deferred)
        {
            if (restartInterval > 0 && restartInterval % xmcu != 0)
            {
                out.error = "restart interval does not end on an MCU row";
                return out;
            }

            rows_per_segment = restartInterval > 0 ? restartInterval / xmcu : ymcu;
            const int segment_count = (ymcu + rows_per_segment - 1) / rows_per_segment;
            out.segments.resize(size_t(segment_count));
            for (int s = 0; s < segment_count; ++s)
            {
                EntropySegment& seg = out.segments[size_t(s)];
                seg.mcu_y0 = s * rows_per_segment;
                seg.mcu_y1 = std::min(seg.mcu_y0 + rows_per_segment, ymcu);
                seg.mcus = (seg.mcu_y1 - seg.mcu_y0) * xmcu;
            }

            out.scan = ConstMemory(entropy, size_t(decodeState.buffer.end - entropy));
        }
        else if (restartInterval > 0)
        {
            // Same shape as Mango1: each interval is a whole number of MCU rows.
            // The CPU decoder already locates RSTn with seekMarker (0xFF00 stuffed).
            if (restartInterval % xmcu != 0)
            {
                out.error = "restart interval does not end on an MCU row";
                return out;
            }

            rows_per_segment = restartInterval / xmcu;
            const int total_mcus = xmcu * ymcu;
            const int segment_count = (total_mcus + restartInterval - 1) / restartInterval;
            const u8* const scan_end = decodeState.buffer.end;
            const u8* cursor = entropy;
            bool last_was_rst = false;
            const u8* last_rst = nullptr;

            out.segments.reserve(size_t(segment_count));
            for (int s = 0; s < segment_count; ++s)
            {
                const bool last = (s + 1 == segment_count);
                const u8* marker = seekMarker(cursor, scan_end);
                const bool rst = (marker + 1 < scan_end) && isRestartMarker(marker);
                if (!last && !rst)
                {
                    out.error = "restart marker is missing";
                    out.segments.clear();
                    return out;
                }

                const u8* seg_end = rst ? marker : (marker < scan_end ? marker : scan_end);
                if (cursor < entropy || seg_end > scan_end || cursor >= seg_end)
                {
                    out.error = "restart segment is outside the scan";
                    out.segments.clear();
                    return out;
                }

                const int y0 = s * rows_per_segment;
                const int y1 = std::min(y0 + rows_per_segment, ymcu);
                EntropySegment seg;
                seg.bytes = ConstMemory(cursor, size_t(seg_end - cursor));
                seg.mcu_y0 = y0;
                seg.mcu_y1 = y1;
                seg.mcus = (y1 - y0) * xmcu;
                seg.packed_offset = packed;
                seg.packed_size = seg.bytes.size;
                packed += seg.bytes.size;
                out.segments.push_back(seg);

                if (rst)
                {
                    last_was_rst = true;
                    last_rst = marker;
                    cursor = marker + 2;
                }
                else
                {
                    last_was_rst = false;
                }
            }

            if (last_was_rst)
            {
                const u8* extra = seekMarker(last_rst + 2, scan_end);
                if ((extra + 1 < scan_end) && isRestartMarker(extra))
                {
                    out.error = "too many restart markers";
                    out.segments.clear();
                    return out;
                }
            }

            out.scan = ConstMemory(entropy, size_t(scan_end - entropy));
        }
        else
        {
            // No restart markers. One segment is the whole scan; the GPU
            // overlaps chunks inside it and self-synchronizes.
            rows_per_segment = ymcu;
            const u8* const scan_end = decodeState.buffer.end;
            const u8* marker = seekMarker(entropy, scan_end);
            const u8* seg_end = (marker < scan_end) ? marker : scan_end;
            if (seg_end <= entropy)
            {
                out.error = "entropy scan is empty";
                return out;
            }

            EntropySegment seg;
            seg.bytes = ConstMemory(entropy, size_t(seg_end - entropy));
            seg.mcu_y0 = 0;
            seg.mcu_y1 = ymcu;
            seg.mcus = ymcu * xmcu;
            seg.packed_offset = 0;
            seg.packed_size = seg.bytes.size;
            packed = seg.bytes.size;
            out.segments.push_back(seg);
            out.scan = ConstMemory(entropy, size_t(scan_end - entropy));
        }

        out.packed_bytes = packed;
        out.blocks_in_mcu = decodeState.blocks;
        for (int i = 0; i < decodeState.blocks; ++i)
        {
            out.block[i].component = decodeState.block[i].pred;
            out.block[i].dc = decodeState.block[i].dc;
            out.block[i].ac = decodeState.block[i].ac;
        }

        const HuffmanDecoder& huff = decodeState.huffman;
        for (int tc = 0; tc < 2; ++tc)
        {
            for (int th = 0; th < 4; ++th)
            {
                const HuffmanTable& table = huff.table[tc][th];
                int count = 0;
                for (int len = 1; len <= 16; ++len)
                    count += table.size[len];
                if (count <= 0 || count > 256)
                    continue;

                HuffmanCodeTable codes;
                codes.cls = tc;
                codes.id = th;
                codes.nvalues = count;
                for (int len = 0; len < 16; ++len)
                    codes.bits[len] = table.size[len + 1];
                std::memcpy(codes.values, table.value, size_t(count));
                out.huffman.push_back(codes);
            }
        }
        if (out.huffman.empty())
        {
            out.error = "no Huffman tables in scan";
            out.segments.clear();
            return out;
        }

        out.width = m_width;
        out.height = m_height;
        out.xblock = xblock;
        out.yblock = yblock;
        out.xmcu = xmcu;
        out.ymcu = ymcu;
        out.rows_per_segment = rows_per_segment;
        out.ok = true;
        return out;
    }

    // Copies [p, end) to out up to the first marker, dropping the 0x00 stuffed
    // after every 0xFF. 0xFF 0xFF padding is copied through (and is not a
    // marker prefix) and a lone 0xFF on the last byte is data, as in seekMarker. Returns the marker or end.
    // Whole 16-byte blocks are stored, so bytes past the returned out may be
    // written, but never past out + (end - p).
    static
    const u8* unstuffToMarker(u8*& out_ref, const u8* p, const u8* end)
    {
        u8* out = out_ref;

#if defined(MANGO_ENABLE_SSE2)
        const __m128i ff = _mm_set1_epi8(-1);
        while (end - p >= 17)
        {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out), v);
            const u32 mask = u32(_mm_movemask_epi8(_mm_cmpeq_epi8(v, ff)));
            if (!mask)
            {
                p += 16;
                out += 16;
                continue;
            }

            const int n = u32_tzcnt(mask);
            const u8 next = p[n + 1];
            if (next != 0x00 && next != 0xff)
            {
                out_ref = out + n;
                return p + n;
            }

            out += n + 1;
            p += n + 2;
            if (next == 0xff)
            {
                *out++ = 0xff;
                if (p < end && *p == 0)
                    ++p;
            }
        }
#elif defined(MANGO_ENABLE_NEON64)
        const uint8x16_t ff = vdupq_n_u8(0xff);
        while (end - p >= 17)
        {
            const uint8x16_t v = vld1q_u8(p);
            vst1q_u8(out, v);
            const uint8x16_t hit = vceqq_u8(v, ff);
            const u64 mask = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(hit), 4)), 0);
            if (!mask)
            {
                p += 16;
                out += 16;
                continue;
            }

            const int n = int(u64_tzcnt(mask) >> 2);
            const u8 next = p[n + 1];
            if (next != 0x00 && next != 0xff)
            {
                out_ref = out + n;
                return p + n;
            }

            out += n + 1;
            p += n + 2;
            if (next == 0xff)
            {
                *out++ = 0xff;
                if (p < end && *p == 0)
                    ++p;
            }
        }
#endif

        while (p < end)
        {
            const void* hit = std::memchr(p, 0xff, size_t(end - p));
            const u8* f = hit ? static_cast<const u8*>(hit) : end;
            std::memcpy(out, p, size_t(f - p));
            out += f - p;
            p = f;
            if (p == end)
                break;

            if (p + 1 == end)
            {
                *out++ = 0xff;
                ++p;
                break;
            }

            const u8 next = p[1];
            if (next != 0x00 && next != 0xff)
                break;

            *out++ = 0xff;
            p += 2;
            if (next == 0xff)
            {
                *out++ = 0xff;
                if (p < end && *p == 0)
                    ++p;
            }
        }

        out_ref = out;
        return p;
    }

    bool StreamDecoder::packEntropy(EntropyStream& stream, u8* dest) const
    {
        auto fail = [&] (const char* message)
        {
            stream.error = message;
            stream.ok = false;
            stream.segments.clear();
            stream.packed_bytes = 0;
            return false;
        };

        if (!stream.ok || stream.segments.empty() || !stream.scan.address)
        {
            if (stream.error.empty())
                stream.error = "entropy stream is not valid";
            return false;
        }

        u8* out = dest;
        const size_t nseg = stream.segments.size();

        if (stream.segments[0].bytes.address)
        {
            // Resolved segments (Views, Mango1): they hold no markers, unless
            // a file was written that way; markers are copied through.
            for (EntropySegment& seg : stream.segments)
            {
                seg.packed_offset = size_t(out - dest);
                const u8* p = seg.bytes.address;
                const u8* end = seg.bytes.address + seg.bytes.size;
                while (p < end)
                {
                    p = unstuffToMarker(out, p, end);
                    if (p < end)
                    {
                        *out++ = p[0];
                        *out++ = p[1];
                        p += 2;
                    }
                }
                seg.packed_size = size_t(out - dest) - seg.packed_offset;
            }

            stream.packed_bytes = size_t(out - dest);
            return true;
        }

        const u8* const scan_end = stream.scan.address + stream.scan.size;
        const u8* cursor = stream.scan.address;
        bool last_was_rst = false;
        const u8* last_rst = nullptr;

        for (size_t s = 0; s < nseg; ++s)
        {
            EntropySegment& seg = stream.segments[s];
            const bool last = (s + 1 == nseg);
            seg.packed_offset = size_t(out - dest);
            const u8* marker = unstuffToMarker(out, cursor, scan_end);
            const bool rst = (marker + 1 < scan_end) && isRestartMarker(marker);

            // Without DRI there is one segment, which ends on any marker.
            if (!last && !rst)
                return fail("restart marker is missing");
            if (marker <= cursor)
                return fail(restartInterval > 0 ? "restart segment is outside the scan" : "entropy scan is empty");

            seg.bytes = ConstMemory(cursor, size_t(marker - cursor));
            seg.packed_size = size_t(out - dest) - seg.packed_offset;

            last_was_rst = rst;
            if (rst)
            {
                last_rst = marker;
                cursor = marker + 2;
            }
        }

        if (restartInterval > 0 && last_was_rst)
        {
            const u8* extra = seekMarker(last_rst + 2, scan_end);
            if ((extra + 1 < scan_end) && isRestartMarker(extra))
                return fail("too many restart markers");
        }

        stream.packed_bytes = size_t(out - dest);
        return true;
    }

} // namespace mango::image::jpeg
