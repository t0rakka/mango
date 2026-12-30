/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/image/jpeg.hpp>

namespace mango::image::jpeg::compute
{

constexpr int kLb = 10;
constexpr int kLut = 1 << kLb;

// 16-bit LUT entries two per word, Huffman values four per word: the whole
// thing fits in shared memory next to the sync state.
struct TablesGpu
{
    s32 maxc[8 * 18];
    s32 voff[8 * 18];
    u32 hv[8 * 256 / 4];
    u32 lut[8 * kLut / 2];
};

inline int symEntryHost(int sym, int len, bool dc)
{
    int s = sym & 15;
    int r = sym >> 4;
    int za = dc ? 1 : (s ? r + 1 : (r == 15 ? 16 : 64));
    return (len + s) | (s << 5) | (za << 9);
}

inline void buildSlot(const image::jpeg::HuffmanCodeTable& src, bool dc,
    std::vector<u16>& lut, std::vector<u8>& hv, TablesGpu& dst, int slot)
{
    for (int i = 0; i < 18; ++i)
        dst.maxc[slot * 18 + i] = -1;
    dst.maxc[slot * 18 + 17] = 0x7fffffff;
    int code = 0;
    int p = 0;
    for (int len = 1; len <= 16; ++len)
    {
        int nl = src.bits[len - 1];
        if (nl)
        {
            dst.voff[slot * 18 + len] = p - code;
            for (int k = 0; k < nl && p + k < 256; ++k)
            {
                int sym = src.values[p + k];
                hv[slot * 256 + p + k] = u8(sym);
                if (len <= kLb)
                {
                    int lo = (code + k) << (kLb - len);
                    int n = 1 << (kLb - len);
                    u16 ent = u16(symEntryHost(sym, len, dc));
                    for (int i = 0; i < n; ++i)
                        lut[slot * kLut + lo + i] = ent;
                }
            }
            p += nl;
            code += nl;
            dst.maxc[slot * 18 + len] = code - 1;
        }
        code <<= 1;
    }
}

inline const char* classify(const image::jpeg::JpegInfo& info)
{
    if (!info.valid)
        return "invalid JPEG header";
    if (info.ultrahdr)
        return "UltraHDR gain map";
    if (info.arithmetic)
        return "arithmetic coding";
    if (info.lossless)
        return "lossless";
    if (info.differential)
        return "hierarchical (differential)";
    if (info.progressive)
        return "progressive";
    if (info.multiscan)
        return "multi-scan sequential";
    if (info.precision != 8)
        return "12-bit precision";
    if (info.components != 1 && info.components != 3)
        return info.components == 4 ? "CMYK / 4 components" : "unsupported component count";
    if (info.rgb)
        return "RGB colorspace (no YCbCr)";

    if (info.components == 3)
    {
        const image::jpeg::ComponentInfo& y = info.component[0];
        const image::jpeg::ComponentInfo& cb = info.component[1];
        const image::jpeg::ComponentInfo& cr = info.component[2];
        const bool luma = (y.hsf == 1 || y.hsf == 2) && (y.vsf == 1 || y.vsf == 2);
        const bool chroma = cb.hsf == 1 && cb.vsf == 1 && cr.hsf == 1 && cr.vsf == 1;
        if (!luma || !chroma)
            return "chroma sampling";
    }

    if (info.xblock != 8 && info.xblock != 16)
        return "MCU width";
    if (info.yblock != 8 && info.yblock != 16)
        return "MCU height";
    if (info.blocks_in_mcu < 1 || info.blocks_in_mcu > 10)
        return "MCU block count";

    return nullptr;
}

} // namespace mango::image::jpeg::compute
