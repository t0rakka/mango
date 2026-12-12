/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "jpeg.hpp"

namespace
{
    using namespace mango;
    using namespace mango::image::jpeg;

    struct IDCT
    {
        int x0, x1, x2, x3;
        int y0, y1, y2, y3;

        void compute(int s0, int s1, int s2, int s3, int s4, int s5, int s6, int s7)
        {
            const int n0 = (s2 + s6) * 2217;
            const int t2 = n0 + s6 * -7567;
            const int t3 = n0 + s2 * 3135;
            const int t0 = (s0 + s4) << 12;
            const int t1 = (s0 - s4) << 12;
            x0 = t0 + t3;
            x3 = t0 - t3;
            x1 = t1 + t2;
            x2 = t1 - t2;

            int p1 = s7 + s1;
            int p2 = s5 + s3;
            int p3 = s7 + s3;
            int p4 = s5 + s1;
            int p5 = (p3 + p4) * 4816;
            p1 = p1 * -3685 + p5;
            p2 = p2 * -10497 + p5;
            p3 = p3 * -8034;
            p4 = p4 * -1597;
            y0 = p1 + p3 + s7 * 1223;
            y1 = p2 + p4 + s5 * 8410;
            y2 = p2 + p3 + s3 * 12586;
            y3 = p1 + p4 + s1 * 6149;
        }
    };

    template <int PRECISION>
    void idct(u8* dest, const s16* data, const s16* qt)
    {
        int temp[64];

        for (int i = 0; i < 8; ++i)
        {
            if (data[i + 8 * 1] || data[i + 8 * 2] || data[i + 8 * 3] || data[i + 8 * 4] ||
                data[i + 8 * 5] || data[i + 8 * 6] || data[i + 8 * 7])
            {
                // dequantize
                const int s0 = data[i + 8 * 0] * qt[i + 8 * 0];
                const int s1 = data[i + 8 * 1] * qt[i + 8 * 1];
                const int s2 = data[i + 8 * 2] * qt[i + 8 * 2];
                const int s3 = data[i + 8 * 3] * qt[i + 8 * 3];
                const int s4 = data[i + 8 * 4] * qt[i + 8 * 4];
                const int s5 = data[i + 8 * 5] * qt[i + 8 * 5];
                const int s6 = data[i + 8 * 6] * qt[i + 8 * 6];
                const int s7 = data[i + 8 * 7] * qt[i + 8 * 7];

                IDCT idct;
                idct.compute(s0, s1, s2, s3, s4, s5, s6, s7);

                const int bias = 0x200;
                idct.x0 += bias;
                idct.x1 += bias;
                idct.x2 += bias;
                idct.x3 += bias;
                temp[i * 8 + 0] = (idct.x0 + idct.y3) >> 10;
                temp[i * 8 + 1] = (idct.x1 + idct.y2) >> 10;
                temp[i * 8 + 2] = (idct.x2 + idct.y1) >> 10;
                temp[i * 8 + 3] = (idct.x3 + idct.y0) >> 10;
                temp[i * 8 + 4] = (idct.x3 - idct.y0) >> 10;
                temp[i * 8 + 5] = (idct.x2 - idct.y1) >> 10;
                temp[i * 8 + 6] = (idct.x1 - idct.y2) >> 10;
                temp[i * 8 + 7] = (idct.x0 - idct.y3) >> 10;
            }
            else
            {
                int dc = (data[i] * qt[i]) << 2;
                temp[i * 8 + 0] = dc;
                temp[i * 8 + 1] = dc;
                temp[i * 8 + 2] = dc;
                temp[i * 8 + 3] = dc;
                temp[i * 8 + 4] = dc;
                temp[i * 8 + 5] = dc;
                temp[i * 8 + 6] = dc;
                temp[i * 8 + 7] = dc;
            }
        }

        const int shift = PRECISION + 9;

        for (int i = 0; i < 8; ++i)
        {
            IDCT idct;
            idct.compute(temp[i + 0], temp[i + 8], temp[i + 16], temp[i + 24],
                         temp[i + 32], temp[i + 40], temp[i + 48], temp[i + 56]);

            const int bias = 0x10000 + (128 << shift);
            idct.x0 += bias;
            idct.x1 += bias;
            idct.x2 += bias;
            idct.x3 += bias;
            dest[0] = u8_clamp((idct.x0 + idct.y3) >> shift);
            dest[1] = u8_clamp((idct.x1 + idct.y2) >> shift);
            dest[2] = u8_clamp((idct.x2 + idct.y1) >> shift);
            dest[3] = u8_clamp((idct.x3 + idct.y0) >> shift);
            dest[4] = u8_clamp((idct.x3 - idct.y0) >> shift);
            dest[5] = u8_clamp((idct.x2 - idct.y1) >> shift);
            dest[6] = u8_clamp((idct.x1 - idct.y2) >> shift);
            dest[7] = u8_clamp((idct.x0 - idct.y3) >> shift);
            dest += 8;
        }
    }

} // namespace

namespace mango::image::jpeg
{

    // ------------------------------------------------------------------------------------------------
    // Generic C++ implementation
    // ------------------------------------------------------------------------------------------------

    void idct8(u8* dest, const s16* data, const s16* qt)
    {
        idct<8>(dest, data, qt);
    }

    void idct12(u8* dest, const s16* data, const s16* qt)
    {
        idct<12>(dest, data, qt);
    }

    // libjpeg jidctred. samples is 4, 2, or 1 (reduction by 2, 4, 8).
    static int idct_descale(int x, int n)
    {
        return (x + (1 << (n - 1))) >> n;
    }

    static int idct_u8(int v)
    {
        return v < 0 ? 0 : v > 255 ? 255 : v;
    }

    static void idct_4x4(u8* dest, const s16* c, const s16* q)
    {
        int ws[4 * 8];
        for (int col = 0; col < 8; ++col)
        {
            if (col == 4)
                continue;
            const int s0 = c[0 * 8 + col] * q[0 * 8 + col];
            const int s1 = c[1 * 8 + col] * q[1 * 8 + col];
            const int s2 = c[2 * 8 + col] * q[2 * 8 + col];
            const int s3 = c[3 * 8 + col] * q[3 * 8 + col];
            const int s5 = c[5 * 8 + col] * q[5 * 8 + col];
            const int s6 = c[6 * 8 + col] * q[6 * 8 + col];
            const int s7 = c[7 * 8 + col] * q[7 * 8 + col];
            int o0, o1, o2, o3;
            if ((c[1 * 8 + col] | c[2 * 8 + col] | c[3 * 8 + col] | c[5 * 8 + col] | c[6 * 8 + col] | c[7 * 8 + col]) == 0)
            {
                const int dc = s0 << 2;
                o0 = o1 = o2 = o3 = dc;
            }
            else
            {
                const int tmp0 = s0 << 14;
                const int tmp2 = s2 * 15137 + s6 * -6270;
                const int tmp10 = tmp0 + tmp2;
                const int tmp12 = tmp0 - tmp2;
                const int odd0 = s7 * -1730 + s5 * 11893 + s3 * -17799 + s1 * 8697;
                const int odd2 = s7 * -4176 + s5 * -4926 + s3 * 7373 + s1 * 20995;
                o0 = idct_descale(tmp10 + odd2, 12);
                o3 = idct_descale(tmp10 - odd2, 12);
                o1 = idct_descale(tmp12 + odd0, 12);
                o2 = idct_descale(tmp12 - odd0, 12);
            }
            ws[0 * 8 + col] = o0;
            ws[1 * 8 + col] = o1;
            ws[2 * 8 + col] = o2;
            ws[3 * 8 + col] = o3;
        }
        for (int row = 0; row < 4; ++row)
        {
            const int w0 = ws[row * 8 + 0];
            const int w1 = ws[row * 8 + 1];
            const int w2 = ws[row * 8 + 2];
            const int w3 = ws[row * 8 + 3];
            const int w5 = ws[row * 8 + 5];
            const int w6 = ws[row * 8 + 6];
            const int w7 = ws[row * 8 + 7];
            if ((w1 | w2 | w3 | w5 | w6 | w7) == 0)
            {
                const int dc = idct_u8(idct_descale(w0, 5) + 128);
                dest[row * 4 + 0] = dest[row * 4 + 1] = dest[row * 4 + 2] = dest[row * 4 + 3] = u8(dc);
            }
            else
            {
                const int tmp0 = w0 << 14;
                const int tmp2 = w2 * 15137 + w6 * -6270;
                const int tmp10 = tmp0 + tmp2;
                const int tmp12 = tmp0 - tmp2;
                const int odd0 = w7 * -1730 + w5 * 11893 + w3 * -17799 + w1 * 8697;
                const int odd2 = w7 * -4176 + w5 * -4926 + w3 * 7373 + w1 * 20995;
                dest[row * 4 + 0] = u8(idct_u8(idct_descale(tmp10 + odd2, 19) + 128));
                dest[row * 4 + 3] = u8(idct_u8(idct_descale(tmp10 - odd2, 19) + 128));
                dest[row * 4 + 1] = u8(idct_u8(idct_descale(tmp12 + odd0, 19) + 128));
                dest[row * 4 + 2] = u8(idct_u8(idct_descale(tmp12 - odd0, 19) + 128));
            }
        }
    }

    static void idct_2x2(u8* dest, const s16* c, const s16* q)
    {
        int ws[2 * 8];
        for (int col = 0; col < 8; ++col)
        {
            if (col == 2 || col == 4 || col == 6)
                continue;
            const int s0 = c[0 * 8 + col] * q[0 * 8 + col];
            const int s1 = c[1 * 8 + col] * q[1 * 8 + col];
            const int s3 = c[3 * 8 + col] * q[3 * 8 + col];
            const int s5 = c[5 * 8 + col] * q[5 * 8 + col];
            const int s7 = c[7 * 8 + col] * q[7 * 8 + col];
            int o0, o1;
            if ((c[1 * 8 + col] | c[3 * 8 + col] | c[5 * 8 + col] | c[7 * 8 + col]) == 0)
            {
                const int dc = s0 << 2;
                o0 = o1 = dc;
            }
            else
            {
                const int tmp10 = s0 << 15;
                const int odd = s7 * -5906 + s5 * 6967 + s3 * -10426 + s1 * 29692;
                o0 = idct_descale(tmp10 + odd, 13);
                o1 = idct_descale(tmp10 - odd, 13);
            }
            ws[0 * 8 + col] = o0;
            ws[1 * 8 + col] = o1;
        }
        for (int row = 0; row < 2; ++row)
        {
            const int w0 = ws[row * 8 + 0];
            const int w1 = ws[row * 8 + 1];
            const int w3 = ws[row * 8 + 3];
            const int w5 = ws[row * 8 + 5];
            const int w7 = ws[row * 8 + 7];
            if ((w1 | w3 | w5 | w7) == 0)
            {
                const int dc = idct_u8(idct_descale(w0, 5) + 128);
                dest[row * 2 + 0] = dest[row * 2 + 1] = u8(dc);
            }
            else
            {
                const int tmp10 = w0 << 15;
                const int odd = w7 * -5906 + w5 * 6967 + w3 * -10426 + w1 * 29692;
                dest[row * 2 + 0] = u8(idct_u8(idct_descale(tmp10 + odd, 20) + 128));
                dest[row * 2 + 1] = u8(idct_u8(idct_descale(tmp10 - odd, 20) + 128));
            }
        }
    }

    void idct_reduced(u8* dest, const s16* data, const s16* qt, int samples)
    {
        if (samples == 4)
            idct_4x4(dest, data, qt);
        else if (samples == 2)
            idct_2x2(dest, data, qt);
        else
            dest[0] = u8(idct_u8(idct_descale(data[0] * qt[0], 3) + 128));
    }

#if defined(MANGO_ENABLE_SSE2)

    // ------------------------------------------------------------------------------------------------
    // SSE2 implementation
    // ------------------------------------------------------------------------------------------------

    // Copyright 2009 Intel Corporation
    // All Rights Reserved
    //
    // Permission is granted to use, copy, distribute and prepare derivative works of this
    // software for any purpose and without fee, provided, that the above copyright notice
    // and this statement appear in all copies.  Intel makes no representations about the
    // suitability of this software for any purpose.  THIS SOFTWARE IS PROVIDED "AS IS."
    // INTEL SPECIFICALLY DISCLAIMS ALL WARRANTIES, EXPRESS OR IMPLIED, AND ALL LIABILITY,
    // INCLUDING CONSEQUENTIAL AND OTHER INDIRECT DAMAGES, FOR THE USE OF THIS SOFTWARE,
    // INCLUDING LIABILITY FOR INFRINGEMENT OF ANY PROPRIETARY RIGHTS, AND INCLUDING THE
    // WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE.  Intel does not
    // assume any responsibility for any errors which may appear in this software nor any
    // responsibility to update it.
    //
    // From:
    // https://software.intel.com/sites/default/files/m/d/4/1/d/8/UsingIntelAVXToImplementIDCT-r1_5.pdf
    // https://software.intel.com/file/29048
    //
    // Requires SSE
    //

    // Table for rows 0,4 - constants are multiplied on cos_4_16
    alignas(64) static
    s16 shortM128_tab_i_04 [] =
    {
        16384, 21407, 16384, 8867, 16384, -8867, 16384, -21407,
        16384, 8867, -16384, -21407, -16384, 21407, 16384, -8867,
        22725, 19266, 19266, -4520, 12873, -22725, 4520, -12873,
        12873, 4520, -22725, -12873, 4520, 19266, 19266, -22725
    };

    // Table for rows 1,7 - constants are multiplied on cos_1_16
    alignas(64) static
    s16 shortM128_tab_i_17 [] =
    {
        22725, 29692, 22725, 12299, 22725, -12299, 22725, -29692,
        22725, 12299, -22725, -29692, -22725, 29692, 22725, -12299,
        31521, 26722, 26722, -6270, 17855, -31521, 6270, -17855,
        17855, 6270, -31521, -17855, 6270, 26722, 26722, -31521
    };

    // Table for rows 2,6 - constants are multiplied on cos_2_16
    alignas(64) static
    s16 shortM128_tab_i_26 [] =
    {
        21407, 27969, 21407, 11585, 21407, -11585, 21407, -27969,
        21407, 11585, -21407, -27969, -21407, 27969, 21407, -11585,
        29692, 25172, 25172, -5906, 16819, -29692, 5906, -16819,
        16819, 5906, -29692, -16819, 5906, 25172, 25172, -29692
    };

    // Table for rows 3,5 - constants are multiplied on cos_3_16
    alignas(64) static
    s16 shortM128_tab_i_35 [] =
    {
        19266, 25172, 19266, 10426, 19266, -10426, 19266, -25172,
        19266, 10426, -19266, -25172, -19266, 25172, 19266, -10426,
        26722, 22654, 22654, -5315, 15137, -26722, 5315, -15137,
        15137, 5315, -26722, -15137, 5315, 22654, 22654, -26722
    };

    void idct_sse2_n(u8* dest, const s16* src, const s16* const* qt, int blocks, int idx, int count)
    {
        const __m128i* table04 = reinterpret_cast<const __m128i*>(shortM128_tab_i_04);
        const __m128i* table26 = reinterpret_cast<const __m128i*>(shortM128_tab_i_26);
        const __m128i* table35 = reinterpret_cast<const __m128i*>(shortM128_tab_i_35);
        const __m128i* table17 = reinterpret_cast<const __m128i*>(shortM128_tab_i_17);
        const __m128i round_inv_row = _mm_set1_epi32(2048);
        const __m128i tg = _mm_set_epi16(-19195, -19195, -21746, -21746, 27146, 27146, 13036, 13036);
        const __m128i one = _mm_set1_epi16(1);
        const s16 bias = 128 << 5;
        const __m128i round_inv_col = _mm_set1_epi16(16 + bias);
        const __m128i round_inv_corr = _mm_sub_epi16(round_inv_col, one);

        for (int n = 0; n < count; ++n)
        {
            const __m128i* data = reinterpret_cast<const __m128i *>(src);
            const __m128i* qtable = reinterpret_cast<const __m128i *>(qt[idx]);

            // Load and dequantize
            __m128i v0 = _mm_mullo_epi16(data[0], qtable[0]);
            __m128i v1 = _mm_mullo_epi16(data[1], qtable[1]);
            __m128i v2 = _mm_mullo_epi16(data[2], qtable[2]);
            __m128i v3 = _mm_mullo_epi16(data[3], qtable[3]);
            __m128i v4 = _mm_mullo_epi16(data[4], qtable[4]);
            __m128i v5 = _mm_mullo_epi16(data[5], qtable[5]);
            __m128i v6 = _mm_mullo_epi16(data[6], qtable[6]);
            __m128i v7 = _mm_mullo_epi16(data[7], qtable[7]);

            __m128i r_xmm0, r_xmm1, r_xmm2, r_xmm3, r_xmm4, r_xmm5, r_xmm6, r_xmm7;
            __m128i row0, row1, row2, row3, row4, row5, row6, row7;

            // row 1 and Row 3

            r_xmm0 = _mm_shufflelo_epi16(v0, 0xd8);
            r_xmm1 = _mm_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm_madd_epi16(r_xmm1, table04[0]);
            r_xmm3 = _mm_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm_madd_epi16(r_xmm3, table04[2]);
            r_xmm2 = _mm_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm_madd_epi16(r_xmm2, table04[1]);

            r_xmm4 = _mm_shufflehi_epi16(v2, 0xd8);
            r_xmm1 = _mm_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm_madd_epi16(r_xmm0, table04[3]);
            r_xmm5 = _mm_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm_madd_epi16(r_xmm5, table26[0]);
            r_xmm1 = _mm_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm_madd_epi16(r_xmm6, table26[1]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm_madd_epi16(r_xmm7, table26[2]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm_madd_epi16(r_xmm4, table26[3]);
            r_xmm5 = _mm_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm_shuffle_epi32(r_xmm2, 0x1b);
            row0 = _mm_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm_add_epi32(r_xmm4, r_xmm5);
            r_xmm6 = _mm_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm_shuffle_epi32(r_xmm6, 0x1b);
            row2 = _mm_packs_epi32(r_xmm4, r_xmm6);

            // row 5 and row 7

            r_xmm0 = _mm_shufflelo_epi16(v4, 0xd8);
            r_xmm1 = _mm_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm_madd_epi16(r_xmm1, table04[0]);
            r_xmm3 = _mm_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm_madd_epi16(r_xmm3, table04[2]);
            r_xmm2 = _mm_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm_madd_epi16(r_xmm2, table04[1]);
            r_xmm4 = _mm_shufflehi_epi16(v6, 0xd8);
            r_xmm1 = _mm_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm_madd_epi16(r_xmm0, table04[3]);
            r_xmm5 = _mm_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm_madd_epi16(r_xmm5, table26[0]);
            r_xmm1 = _mm_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm_madd_epi16(r_xmm6, table26[1]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm_madd_epi16(r_xmm7, table26[2]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm_madd_epi16(r_xmm4, table26[3]);
            r_xmm5 = _mm_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm_shuffle_epi32(r_xmm2, 0x1b);
            row4 = _mm_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm_add_epi32(r_xmm4, r_xmm5);
            r_xmm6 = _mm_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm_shuffle_epi32(r_xmm6, 0x1b);
            row6 = _mm_packs_epi32(r_xmm4, r_xmm6);

            // row 4 and row 2

            r_xmm0 = _mm_shufflelo_epi16(v3, 0xd8);
            r_xmm1 = _mm_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm_madd_epi16(r_xmm1, table35[0]);
            r_xmm3 = _mm_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm_madd_epi16(r_xmm3, table35[2]);
            r_xmm2 = _mm_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm_madd_epi16(r_xmm2, table35[1]);
            r_xmm4 = _mm_shufflehi_epi16(v1, 0xd8);
            r_xmm1 = _mm_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm_madd_epi16(r_xmm0, table35[3]);
            r_xmm5 = _mm_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm_madd_epi16(r_xmm5, table17[0]);
            r_xmm1 = _mm_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm_madd_epi16(r_xmm6, table17[1]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm_madd_epi16(r_xmm7, table17[2]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm_madd_epi16(r_xmm4, table17[3]);
            r_xmm5 = _mm_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm_shuffle_epi32(r_xmm2, 0x1b);
            row3 = _mm_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm_add_epi32(r_xmm5, r_xmm4);
            r_xmm6 = _mm_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm_shuffle_epi32(r_xmm6, 0x1b);
            row1 = _mm_packs_epi32(r_xmm4, r_xmm6);

            // row 6 and row 8

            r_xmm0 = _mm_shufflelo_epi16(v5, 0xd8);
            r_xmm1 = _mm_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm_madd_epi16(r_xmm1, table35[0]);
            r_xmm3 = _mm_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm_madd_epi16(r_xmm3, table35[2]);
            r_xmm2 = _mm_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm_madd_epi16(r_xmm2, table35[1]);
            r_xmm4 = _mm_shufflehi_epi16(v7, 0xd8);
            r_xmm1 = _mm_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm_madd_epi16(r_xmm0, table35[3]);
            r_xmm5 = _mm_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm_madd_epi16(r_xmm5, table17[0]);
            r_xmm1 = _mm_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm_madd_epi16(r_xmm6, table17[1]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm_madd_epi16(r_xmm7, table17[2]);
            r_xmm0 = _mm_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm_madd_epi16(r_xmm4, table17[3]);
            r_xmm5 = _mm_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm_shuffle_epi32(r_xmm2, 0x1b);
            row5 = _mm_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm_add_epi32(r_xmm5, r_xmm4);
            r_xmm6 = _mm_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm_shuffle_epi32(r_xmm6, 0x1b);
            row7 = _mm_packs_epi32(r_xmm4, r_xmm6);

            r_xmm1 = _mm_shuffle_epi32(tg, 0xaa);
            r_xmm0 = _mm_mulhi_epi16(r_xmm1, row5);
            r_xmm1 = _mm_mulhi_epi16(r_xmm1, row3);
            r_xmm5 = _mm_shuffle_epi32(tg, 0x00);
            r_xmm4 = _mm_mulhi_epi16(r_xmm5, row7);
            r_xmm5 = _mm_mulhi_epi16(r_xmm5, row1);
            r_xmm0 = _mm_adds_epi16(r_xmm0, row5);
            r_xmm1 = _mm_adds_epi16(r_xmm1, row3);
            r_xmm0 = _mm_adds_epi16(r_xmm0, row3);
            r_xmm3 = _mm_shuffle_epi32(tg, 0x55);
            r_xmm7 = _mm_mulhi_epi16(r_xmm3, row6);
            r_xmm3 = _mm_mulhi_epi16(r_xmm3, row2);
            r_xmm5 = _mm_subs_epi16(r_xmm5, row7);
            r_xmm4 = _mm_adds_epi16(r_xmm4, row1);
            r_xmm2 = _mm_subs_epi16(row5, r_xmm1);
            r_xmm1 = _mm_adds_epi16(r_xmm0, r_xmm4);
            r_xmm1 = _mm_adds_epi16(r_xmm1, one);
            r_xmm4 = _mm_subs_epi16(r_xmm4, r_xmm0);
            r_xmm6 = _mm_adds_epi16(r_xmm5, r_xmm2);
            r_xmm5 = _mm_subs_epi16(r_xmm5, r_xmm2);
            r_xmm5 = _mm_adds_epi16(r_xmm5, one);

            __m128i temp7 = r_xmm1;
            __m128i temp3 = r_xmm6;

            r_xmm0 = _mm_shuffle_epi32(tg, 0xff);
            r_xmm1 = _mm_subs_epi16(r_xmm4, r_xmm5);
            r_xmm4 = _mm_adds_epi16(r_xmm4, r_xmm5);
            r_xmm2 = _mm_mulhi_epi16(r_xmm0, r_xmm4);
            r_xmm7 = _mm_adds_epi16(r_xmm7, row2);
            r_xmm3 = _mm_subs_epi16(r_xmm3, row6);
            r_xmm0 = _mm_mulhi_epi16(r_xmm0, r_xmm1);
            r_xmm0 = _mm_adds_epi16(r_xmm0, r_xmm1);
            r_xmm5 = _mm_adds_epi16(row0, row4);
            r_xmm6 = _mm_subs_epi16(row0, row4);
            r_xmm4 = _mm_adds_epi16(r_xmm4, r_xmm2);

            r_xmm4 = _mm_or_si128(r_xmm4, one);
            r_xmm0 = _mm_or_si128(r_xmm0, one);

            r_xmm1 = _mm_subs_epi16(r_xmm6, r_xmm3);
            r_xmm1 = _mm_adds_epi16(r_xmm1, round_inv_corr);
            r_xmm2 = _mm_subs_epi16(r_xmm5, r_xmm7);
            r_xmm2 = _mm_adds_epi16(r_xmm2, round_inv_corr);
            r_xmm5 = _mm_adds_epi16(r_xmm5, r_xmm7);
            r_xmm5 = _mm_adds_epi16(r_xmm5, round_inv_col);
            r_xmm6 = _mm_adds_epi16(r_xmm6, r_xmm3);
            r_xmm6 = _mm_adds_epi16(r_xmm6, round_inv_col);

            __m128i r0 = _mm_adds_epi16(r_xmm5, temp7);
            __m128i r1 = _mm_adds_epi16(r_xmm6, r_xmm4);
            __m128i r2 = _mm_adds_epi16(r_xmm1, r_xmm0);
            __m128i r3 = _mm_adds_epi16(r_xmm2, temp3);
            __m128i r4 = _mm_subs_epi16(r_xmm2, temp3);
            __m128i r5 = _mm_subs_epi16(r_xmm1, r_xmm0);
            __m128i r6 = _mm_subs_epi16(r_xmm6, r_xmm4);
            __m128i r7 = _mm_subs_epi16(r_xmm5, temp7);

            r0 = _mm_srai_epi16(r0, 5);
            r1 = _mm_srai_epi16(r1, 5);
            r2 = _mm_srai_epi16(r2, 5);
            r3 = _mm_srai_epi16(r3, 5);
            r4 = _mm_srai_epi16(r4, 5);
            r5 = _mm_srai_epi16(r5, 5);
            r6 = _mm_srai_epi16(r6, 5);
            r7 = _mm_srai_epi16(r7, 5);

            __m128i s0 = _mm_packus_epi16(r0, r1);
            __m128i s1 = _mm_packus_epi16(r2, r3);
            __m128i s2 = _mm_packus_epi16(r4, r5);
            __m128i s3 = _mm_packus_epi16(r6, r7);

            // store
            __m128i* d = reinterpret_cast<__m128i *>(dest);
            _mm_storeu_si128(d + 0, s0);
            _mm_storeu_si128(d + 1, s1);
            _mm_storeu_si128(d + 2, s2);
            _mm_storeu_si128(d + 3, s3);

            dest += 64;
            src += 64;

            if (++idx == blocks)
            {
                idx = 0;
            }
        }
    }

    void idct_sse2(u8* dest, const s16* src, const s16* qt)
    {
        const s16* q[2] = { qt, qt };
        idct_sse2_n(dest, src, q, 1, 0, 1);
    }

#if defined(MANGO_ENABLE_AVX2)

    // Linear dual 8x8 iDCT: consecutive blocks in 128-bit lanes, fused dequant.
    void idct_avx2(u8* dest, const s16* src, const s16* const* qt, int blocks, int idx, int count)
    {
        const __m128i* table04 = reinterpret_cast<const __m128i*>(shortM128_tab_i_04);
        const __m128i* table26 = reinterpret_cast<const __m128i*>(shortM128_tab_i_26);
        const __m128i* table35 = reinterpret_cast<const __m128i*>(shortM128_tab_i_35);
        const __m128i* table17 = reinterpret_cast<const __m128i*>(shortM128_tab_i_17);
        const __m256i round_inv_row = _mm256_set1_epi32(2048);
        const __m256i tg = _mm256_broadcastsi128_si256(_mm_set_epi16(-19195, -19195, -21746, -21746, 27146, 27146, 13036, 13036));
        const __m256i one = _mm256_set1_epi16(1);
        const s16 bias = 128 << 5;
        const __m256i round_inv_col = _mm256_set1_epi16(16 + bias);
        const __m256i round_inv_corr = _mm256_sub_epi16(round_inv_col, one);

        for (int n = 0; n < count; n += 2)
        {
            const __m128i* data0 = reinterpret_cast<const __m128i *>(src + 0);
            const __m128i* data1 = reinterpret_cast<const __m128i *>(src + 64);
            const __m128i* q0 = reinterpret_cast<const __m128i *>(qt[idx + 0]);
            const __m128i* q1 = reinterpret_cast<const __m128i *>(qt[idx + 1]);

            __m256i v0 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[0], &data0[0]), _mm256_loadu2_m128i(&q1[0], &q0[0]));
            __m256i v1 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[1], &data0[1]), _mm256_loadu2_m128i(&q1[1], &q0[1]));
            __m256i v2 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[2], &data0[2]), _mm256_loadu2_m128i(&q1[2], &q0[2]));
            __m256i v3 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[3], &data0[3]), _mm256_loadu2_m128i(&q1[3], &q0[3]));
            __m256i v4 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[4], &data0[4]), _mm256_loadu2_m128i(&q1[4], &q0[4]));
            __m256i v5 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[5], &data0[5]), _mm256_loadu2_m128i(&q1[5], &q0[5]));
            __m256i v6 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[6], &data0[6]), _mm256_loadu2_m128i(&q1[6], &q0[6]));
            __m256i v7 = _mm256_mullo_epi16(_mm256_loadu2_m128i(&data1[7], &data0[7]), _mm256_loadu2_m128i(&q1[7], &q0[7]));

            __m256i r_xmm0, r_xmm1, r_xmm2, r_xmm3, r_xmm4, r_xmm5, r_xmm6, r_xmm7;
            __m256i row0, row1, row2, row3, row4, row5, row6, row7;

            // row 1 and Row 3

            r_xmm0 = _mm256_shufflelo_epi16(v0, 0xd8);
            r_xmm1 = _mm256_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm256_madd_epi16(r_xmm1, _mm256_broadcastsi128_si256(table04[0]));
            r_xmm3 = _mm256_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm256_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm256_madd_epi16(r_xmm3, _mm256_broadcastsi128_si256(table04[2]));
            r_xmm2 = _mm256_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm256_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm256_madd_epi16(r_xmm2, _mm256_broadcastsi128_si256(table04[1]));

            r_xmm4 = _mm256_shufflehi_epi16(v2, 0xd8);
            r_xmm1 = _mm256_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm256_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm256_madd_epi16(r_xmm0, _mm256_broadcastsi128_si256(table04[3]));
            r_xmm5 = _mm256_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm256_madd_epi16(r_xmm5, _mm256_broadcastsi128_si256(table26[0]));
            r_xmm1 = _mm256_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm256_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm256_madd_epi16(r_xmm6, _mm256_broadcastsi128_si256(table26[1]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm256_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm256_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm256_madd_epi16(r_xmm7, _mm256_broadcastsi128_si256(table26[2]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm256_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm256_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm256_madd_epi16(r_xmm4, _mm256_broadcastsi128_si256(table26[3]));
            r_xmm5 = _mm256_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm256_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm256_shuffle_epi32(r_xmm2, 0x1b);
            row0 = _mm256_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm256_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm256_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm256_add_epi32(r_xmm4, r_xmm5);
            r_xmm6 = _mm256_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm256_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm6, 0x1b);
            row2 = _mm256_packs_epi32(r_xmm4, r_xmm6);

            // row 5 and row 7

            r_xmm0 = _mm256_shufflelo_epi16(v4, 0xd8);
            r_xmm1 = _mm256_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm256_madd_epi16(r_xmm1, _mm256_broadcastsi128_si256(table04[0]));
            r_xmm3 = _mm256_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm256_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm256_madd_epi16(r_xmm3, _mm256_broadcastsi128_si256(table04[2]));
            r_xmm2 = _mm256_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm256_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm256_madd_epi16(r_xmm2, _mm256_broadcastsi128_si256(table04[1]));
            r_xmm4 = _mm256_shufflehi_epi16(v6, 0xd8);
            r_xmm1 = _mm256_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm256_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm256_madd_epi16(r_xmm0, _mm256_broadcastsi128_si256(table04[3]));
            r_xmm5 = _mm256_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm256_madd_epi16(r_xmm5, _mm256_broadcastsi128_si256(table26[0]));
            r_xmm1 = _mm256_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm256_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm256_madd_epi16(r_xmm6, _mm256_broadcastsi128_si256(table26[1]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm256_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm256_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm256_madd_epi16(r_xmm7, _mm256_broadcastsi128_si256(table26[2]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm256_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm256_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm256_madd_epi16(r_xmm4, _mm256_broadcastsi128_si256(table26[3]));
            r_xmm5 = _mm256_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm256_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm256_shuffle_epi32(r_xmm2, 0x1b);
            row4 = _mm256_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm256_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm256_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm256_add_epi32(r_xmm4, r_xmm5);
            r_xmm6 = _mm256_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm256_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm6, 0x1b);
            row6 = _mm256_packs_epi32(r_xmm4, r_xmm6);

            // row 4 and row 2

            r_xmm0 = _mm256_shufflelo_epi16(v3, 0xd8);
            r_xmm1 = _mm256_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm256_madd_epi16(r_xmm1, _mm256_broadcastsi128_si256(table35[0]));
            r_xmm3 = _mm256_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm256_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm256_madd_epi16(r_xmm3, _mm256_broadcastsi128_si256(table35[2]));
            r_xmm2 = _mm256_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm256_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm256_madd_epi16(r_xmm2, _mm256_broadcastsi128_si256(table35[1]));
            r_xmm4 = _mm256_shufflehi_epi16(v1, 0xd8);
            r_xmm1 = _mm256_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm256_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm256_madd_epi16(r_xmm0, _mm256_broadcastsi128_si256(table35[3]));
            r_xmm5 = _mm256_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm256_madd_epi16(r_xmm5, _mm256_broadcastsi128_si256(table17[0]));
            r_xmm1 = _mm256_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm256_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm256_madd_epi16(r_xmm6, _mm256_broadcastsi128_si256(table17[1]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm256_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm256_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm256_madd_epi16(r_xmm7, _mm256_broadcastsi128_si256(table17[2]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm256_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm256_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm256_madd_epi16(r_xmm4, _mm256_broadcastsi128_si256(table17[3]));
            r_xmm5 = _mm256_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm256_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm256_shuffle_epi32(r_xmm2, 0x1b);
            row3 = _mm256_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm256_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm256_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm256_add_epi32(r_xmm5, r_xmm4);
            r_xmm6 = _mm256_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm256_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm6, 0x1b);
            row1 = _mm256_packs_epi32(r_xmm4, r_xmm6);

            // row 6 and row 8

            r_xmm0 = _mm256_shufflelo_epi16(v5, 0xd8);
            r_xmm1 = _mm256_shuffle_epi32(r_xmm0, 0x00);
            r_xmm1 = _mm256_madd_epi16(r_xmm1, _mm256_broadcastsi128_si256(table35[0]));
            r_xmm3 = _mm256_shuffle_epi32(r_xmm0, 0x55);
            r_xmm0 = _mm256_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm256_madd_epi16(r_xmm3, _mm256_broadcastsi128_si256(table35[2]));
            r_xmm2 = _mm256_shuffle_epi32(r_xmm0, 0xaa);
            r_xmm0 = _mm256_shuffle_epi32(r_xmm0, 0xff);
            r_xmm2 = _mm256_madd_epi16(r_xmm2, _mm256_broadcastsi128_si256(table35[1]));
            r_xmm4 = _mm256_shufflehi_epi16(v7, 0xd8);
            r_xmm1 = _mm256_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm256_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm256_madd_epi16(r_xmm0, _mm256_broadcastsi128_si256(table35[3]));
            r_xmm5 = _mm256_shuffle_epi32(r_xmm4, 0x00);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm4, 0xaa);
            r_xmm5 = _mm256_madd_epi16(r_xmm5, _mm256_broadcastsi128_si256(table17[0]));
            r_xmm1 = _mm256_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm256_shuffle_epi32(r_xmm4, 0x55);
            r_xmm6 = _mm256_madd_epi16(r_xmm6, _mm256_broadcastsi128_si256(table17[1]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm256_shuffle_epi32(r_xmm4, 0xff);
            r_xmm2 = _mm256_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm256_madd_epi16(r_xmm7, _mm256_broadcastsi128_si256(table17[2]));
            r_xmm0 = _mm256_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm256_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm256_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm256_madd_epi16(r_xmm4, _mm256_broadcastsi128_si256(table17[3]));
            r_xmm5 = _mm256_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm256_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm256_shuffle_epi32(r_xmm2, 0x1b);
            row5 = _mm256_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm256_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm256_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm256_add_epi32(r_xmm5, r_xmm4);
            r_xmm6 = _mm256_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm256_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm256_shuffle_epi32(r_xmm6, 0x1b);
            row7 = _mm256_packs_epi32(r_xmm4, r_xmm6);

            r_xmm1 = _mm256_shuffle_epi32(tg, 0xaa);
            r_xmm0 = _mm256_mulhi_epi16(r_xmm1, row5);
            r_xmm1 = _mm256_mulhi_epi16(r_xmm1, row3);
            r_xmm5 = _mm256_shuffle_epi32(tg, 0x00);
            r_xmm4 = _mm256_mulhi_epi16(r_xmm5, row7);
            r_xmm5 = _mm256_mulhi_epi16(r_xmm5, row1);
            r_xmm0 = _mm256_adds_epi16(r_xmm0, row5);
            r_xmm1 = _mm256_adds_epi16(r_xmm1, row3);
            r_xmm0 = _mm256_adds_epi16(r_xmm0, row3);
            r_xmm3 = _mm256_shuffle_epi32(tg, 0x55);
            r_xmm7 = _mm256_mulhi_epi16(r_xmm3, row6);
            r_xmm3 = _mm256_mulhi_epi16(r_xmm3, row2);
            r_xmm5 = _mm256_subs_epi16(r_xmm5, row7);
            r_xmm4 = _mm256_adds_epi16(r_xmm4, row1);
            r_xmm2 = _mm256_subs_epi16(row5, r_xmm1);
            r_xmm1 = _mm256_adds_epi16(r_xmm0, r_xmm4);
            r_xmm1 = _mm256_adds_epi16(r_xmm1, one);
            r_xmm4 = _mm256_subs_epi16(r_xmm4, r_xmm0);
            r_xmm6 = _mm256_adds_epi16(r_xmm5, r_xmm2);
            r_xmm5 = _mm256_subs_epi16(r_xmm5, r_xmm2);
            r_xmm5 = _mm256_adds_epi16(r_xmm5, one);

            __m256i temp7 = r_xmm1;
            __m256i temp3 = r_xmm6;

            r_xmm0 = _mm256_shuffle_epi32(tg, 0xff);
            r_xmm1 = _mm256_subs_epi16(r_xmm4, r_xmm5);
            r_xmm4 = _mm256_adds_epi16(r_xmm4, r_xmm5);
            r_xmm2 = _mm256_mulhi_epi16(r_xmm0, r_xmm4);
            r_xmm7 = _mm256_adds_epi16(r_xmm7, row2);
            r_xmm3 = _mm256_subs_epi16(r_xmm3, row6);
            r_xmm0 = _mm256_mulhi_epi16(r_xmm0, r_xmm1);
            r_xmm0 = _mm256_adds_epi16(r_xmm0, r_xmm1);
            r_xmm5 = _mm256_adds_epi16(row0, row4);
            r_xmm6 = _mm256_subs_epi16(row0, row4);
            r_xmm4 = _mm256_adds_epi16(r_xmm4, r_xmm2);

            r_xmm4 = _mm256_or_si256(r_xmm4, one);
            r_xmm0 = _mm256_or_si256(r_xmm0, one);

            r_xmm1 = _mm256_subs_epi16(r_xmm6, r_xmm3);
            r_xmm1 = _mm256_adds_epi16(r_xmm1, round_inv_corr);
            r_xmm2 = _mm256_subs_epi16(r_xmm5, r_xmm7);
            r_xmm2 = _mm256_adds_epi16(r_xmm2, round_inv_corr);
            r_xmm5 = _mm256_adds_epi16(r_xmm5, r_xmm7);
            r_xmm5 = _mm256_adds_epi16(r_xmm5, round_inv_col);
            r_xmm6 = _mm256_adds_epi16(r_xmm6, r_xmm3);
            r_xmm6 = _mm256_adds_epi16(r_xmm6, round_inv_col);

            __m256i r0 = _mm256_adds_epi16(r_xmm5, temp7);
            __m256i r1 = _mm256_adds_epi16(r_xmm6, r_xmm4);
            __m256i r2 = _mm256_adds_epi16(r_xmm1, r_xmm0);
            __m256i r3 = _mm256_adds_epi16(r_xmm2, temp3);
            __m256i r4 = _mm256_subs_epi16(r_xmm2, temp3);
            __m256i r5 = _mm256_subs_epi16(r_xmm1, r_xmm0);
            __m256i r6 = _mm256_subs_epi16(r_xmm6, r_xmm4);
            __m256i r7 = _mm256_subs_epi16(r_xmm5, temp7);

            r0 = _mm256_srai_epi16(r0, 5);
            r1 = _mm256_srai_epi16(r1, 5);
            r2 = _mm256_srai_epi16(r2, 5);
            r3 = _mm256_srai_epi16(r3, 5);
            r4 = _mm256_srai_epi16(r4, 5);
            r5 = _mm256_srai_epi16(r5, 5);
            r6 = _mm256_srai_epi16(r6, 5);
            r7 = _mm256_srai_epi16(r7, 5);

            __m256i s0 = _mm256_packus_epi16(r0, r1);
            __m256i s1 = _mm256_packus_epi16(r2, r3);
            __m256i s2 = _mm256_packus_epi16(r4, r5);
            __m256i s3 = _mm256_packus_epi16(r6, r7);

            __m128i* d = reinterpret_cast<__m128i*>(dest);
            _mm256_storeu2_m128i(d + 4, d + 0, s0);
            _mm256_storeu2_m128i(d + 5, d + 1, s1);
            _mm256_storeu2_m128i(d + 6, d + 2, s2);
            _mm256_storeu2_m128i(d + 7, d + 3, s3);

            dest += 128;
            src += 128;

            idx += 2;
            while (idx >= blocks)
            {
                idx -= blocks;
            }
        }
    }

#endif // MANGO_ENABLE_AVX2

#if defined(MANGO_ENABLE_AVX512)

    #define transpose4x128(s0, s1, s2, s3) do { \
        __m512i t0 = _mm512_shuffle_i32x4(s0, s1, 0x44); \
        __m512i t1 = _mm512_shuffle_i32x4(s0, s1, 0xEE); \
        __m512i t2 = _mm512_shuffle_i32x4(s2, s3, 0x44); \
        __m512i t3 = _mm512_shuffle_i32x4(s2, s3, 0xEE); \
        s0 = _mm512_shuffle_i32x4(t0, t2, 0x88); \
        s1 = _mm512_shuffle_i32x4(t0, t2, 0xDD); \
        s2 = _mm512_shuffle_i32x4(t1, t3, 0x88); \
        s3 = _mm512_shuffle_i32x4(t1, t3, 0xDD); \
    } while (0)

    // Linear quad 8x8 iDCT: consecutive blocks in 128-bit lanes, fused dequant.
    void idct_avx512(u8* dest, const s16* src, const s16* const* qt, int blocks, int idx, int count)
    {
        const __m512i round_inv_row = _mm512_set1_epi32(2048);
        const __m512i tg = _mm512_broadcast_i32x4(_mm_set_epi16(-19195, -19195, -21746, -21746, 27146, 27146, 13036, 13036));
        const __m512i one = _mm512_set1_epi16(1);
        const s16 bias = 128 << 5;
        const __m512i round_inv_col = _mm512_set1_epi16(16 + bias);
        const __m512i round_inv_corr = _mm512_sub_epi16(round_inv_col, one);

        const __m128i* table04 = reinterpret_cast<const __m128i*>(shortM128_tab_i_04);
        const __m128i* table26 = reinterpret_cast<const __m128i*>(shortM128_tab_i_26);
        const __m128i* table35 = reinterpret_cast<const __m128i*>(shortM128_tab_i_35);
        const __m128i* table17 = reinterpret_cast<const __m128i*>(shortM128_tab_i_17);

        for (int n = 0; n < count; n += 4)
        {
            const s16* qtable0 = qt[idx + 0];
            const s16* qtable1 = qt[idx + 1];
            const s16* qtable2 = qt[idx + 2];
            const s16* qtable3 = qt[idx + 3];

            __m512i s0 = _mm512_loadu_si512(src + 0);
            __m512i s1 = _mm512_loadu_si512(src + 64);
            __m512i s2 = _mm512_loadu_si512(src + 128);
            __m512i s3 = _mm512_loadu_si512(src + 192);
            transpose4x128(s0, s1, s2, s3);

            __m512i q0 = _mm512_loadu_si512(qtable0 + 0);
            __m512i q1 = _mm512_loadu_si512(qtable1 + 0);
            __m512i q2 = _mm512_loadu_si512(qtable2 + 0);
            __m512i q3 = _mm512_loadu_si512(qtable3 + 0);
            transpose4x128(q0, q1, q2, q3);

            __m512i v0 = _mm512_mullo_epi16(s0, q0);
            __m512i v1 = _mm512_mullo_epi16(s1, q1);
            __m512i v2 = _mm512_mullo_epi16(s2, q2);
            __m512i v3 = _mm512_mullo_epi16(s3, q3);

            __m512i s4 = _mm512_loadu_si512(src + 32);
            __m512i s5 = _mm512_loadu_si512(src + 96);
            __m512i s6 = _mm512_loadu_si512(src + 160);
            __m512i s7 = _mm512_loadu_si512(src + 224);
            transpose4x128(s4, s5, s6, s7);

            __m512i q4 = _mm512_loadu_si512(qtable0 + 32);
            __m512i q5 = _mm512_loadu_si512(qtable1 + 32);
            __m512i q6 = _mm512_loadu_si512(qtable2 + 32);
            __m512i q7 = _mm512_loadu_si512(qtable3 + 32);
            transpose4x128(q4, q5, q6, q7);

            __m512i v4 = _mm512_mullo_epi16(s4, q4);
            __m512i v5 = _mm512_mullo_epi16(s5, q5);
            __m512i v6 = _mm512_mullo_epi16(s6, q6);
            __m512i v7 = _mm512_mullo_epi16(s7, q7);

            __m512i r_xmm0, r_xmm1, r_xmm2, r_xmm3, r_xmm4, r_xmm5, r_xmm6, r_xmm7;
            __m512i row0, row1, row2, row3, row4, row5, row6, row7;

            // row 1 and Row 3

            r_xmm0 = _mm512_shufflelo_epi16(v0, 0xd8);
            r_xmm1 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x00));
            r_xmm1 = _mm512_madd_epi16(r_xmm1, _mm512_broadcast_i32x4(table04[0]));
            r_xmm3 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x55));
            r_xmm0 = _mm512_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm512_madd_epi16(r_xmm3, _mm512_broadcast_i32x4(table04[2]));
            r_xmm2 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xaa));
            r_xmm0 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_madd_epi16(r_xmm2, _mm512_broadcast_i32x4(table04[1]));

            r_xmm4 = _mm512_shufflehi_epi16(v2, 0xd8);
            r_xmm1 = _mm512_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm512_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm512_madd_epi16(r_xmm0, _mm512_broadcast_i32x4(table04[3]));
            r_xmm5 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x00));
            r_xmm6 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xaa));
            r_xmm5 = _mm512_madd_epi16(r_xmm5, _mm512_broadcast_i32x4(table26[0]));
            r_xmm1 = _mm512_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x55));
            r_xmm6 = _mm512_madd_epi16(r_xmm6, _mm512_broadcast_i32x4(table26[1]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm512_madd_epi16(r_xmm7, _mm512_broadcast_i32x4(table26[2]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm512_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm512_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm512_madd_epi16(r_xmm4, _mm512_broadcast_i32x4(table26[3]));
            r_xmm5 = _mm512_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm512_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm512_shuffle_epi32(r_xmm2, (_MM_PERM_ENUM)(0x1b));
            row0 = _mm512_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm512_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm512_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm512_add_epi32(r_xmm4, r_xmm5);
            r_xmm6 = _mm512_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm512_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm512_shuffle_epi32(r_xmm6, (_MM_PERM_ENUM)(0x1b));
            row2 = _mm512_packs_epi32(r_xmm4, r_xmm6);

            // row 5 and row 7

            r_xmm0 = _mm512_shufflelo_epi16(v4, 0xd8);
            r_xmm1 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x00));
            r_xmm1 = _mm512_madd_epi16(r_xmm1, _mm512_broadcast_i32x4(table04[0]));
            r_xmm3 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x55));
            r_xmm0 = _mm512_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm512_madd_epi16(r_xmm3, _mm512_broadcast_i32x4(table04[2]));
            r_xmm2 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xaa));
            r_xmm0 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_madd_epi16(r_xmm2, _mm512_broadcast_i32x4(table04[1]));
            r_xmm4 = _mm512_shufflehi_epi16(v6, 0xd8);
            r_xmm1 = _mm512_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm512_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm512_madd_epi16(r_xmm0, _mm512_broadcast_i32x4(table04[3]));
            r_xmm5 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x00));
            r_xmm6 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xaa));
            r_xmm5 = _mm512_madd_epi16(r_xmm5, _mm512_broadcast_i32x4(table26[0]));
            r_xmm1 = _mm512_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x55));
            r_xmm6 = _mm512_madd_epi16(r_xmm6, _mm512_broadcast_i32x4(table26[1]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm512_madd_epi16(r_xmm7, _mm512_broadcast_i32x4(table26[2]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm512_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm512_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm512_madd_epi16(r_xmm4, _mm512_broadcast_i32x4(table26[3]));
            r_xmm5 = _mm512_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm512_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm512_shuffle_epi32(r_xmm2, (_MM_PERM_ENUM)(0x1b));
            row4 = _mm512_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm512_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm512_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm512_add_epi32(r_xmm4, r_xmm5);
            r_xmm6 = _mm512_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm512_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm512_shuffle_epi32(r_xmm6, (_MM_PERM_ENUM)(0x1b));
            row6 = _mm512_packs_epi32(r_xmm4, r_xmm6);

            // row 4 and row 2

            r_xmm0 = _mm512_shufflelo_epi16(v3, 0xd8);
            r_xmm1 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x00));
            r_xmm1 = _mm512_madd_epi16(r_xmm1, _mm512_broadcast_i32x4(table35[0]));
            r_xmm3 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x55));
            r_xmm0 = _mm512_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm512_madd_epi16(r_xmm3, _mm512_broadcast_i32x4(table35[2]));
            r_xmm2 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xaa));
            r_xmm0 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_madd_epi16(r_xmm2, _mm512_broadcast_i32x4(table35[1]));
            r_xmm4 = _mm512_shufflehi_epi16(v1, 0xd8);
            r_xmm1 = _mm512_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm512_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm512_madd_epi16(r_xmm0, _mm512_broadcast_i32x4(table35[3]));
            r_xmm5 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x00));
            r_xmm6 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xaa));
            r_xmm5 = _mm512_madd_epi16(r_xmm5, _mm512_broadcast_i32x4(table17[0]));
            r_xmm1 = _mm512_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x55));
            r_xmm6 = _mm512_madd_epi16(r_xmm6, _mm512_broadcast_i32x4(table17[1]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm512_madd_epi16(r_xmm7, _mm512_broadcast_i32x4(table17[2]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm512_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm512_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm512_madd_epi16(r_xmm4, _mm512_broadcast_i32x4(table17[3]));
            r_xmm5 = _mm512_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm512_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm512_shuffle_epi32(r_xmm2, (_MM_PERM_ENUM)(0x1b));
            row3 = _mm512_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm512_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm512_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm512_add_epi32(r_xmm5, r_xmm4);
            r_xmm6 = _mm512_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm512_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm512_shuffle_epi32(r_xmm6, (_MM_PERM_ENUM)(0x1b));
            row1 = _mm512_packs_epi32(r_xmm4, r_xmm6);

            // row 6 and row 8

            r_xmm0 = _mm512_shufflelo_epi16(v5, 0xd8);
            r_xmm1 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x00));
            r_xmm1 = _mm512_madd_epi16(r_xmm1, _mm512_broadcast_i32x4(table35[0]));
            r_xmm3 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0x55));
            r_xmm0 = _mm512_shufflehi_epi16(r_xmm0, 0xd8);
            r_xmm3 = _mm512_madd_epi16(r_xmm3, _mm512_broadcast_i32x4(table35[2]));
            r_xmm2 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xaa));
            r_xmm0 = _mm512_shuffle_epi32(r_xmm0, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_madd_epi16(r_xmm2, _mm512_broadcast_i32x4(table35[1]));
            r_xmm4 = _mm512_shufflehi_epi16(v7, 0xd8);
            r_xmm1 = _mm512_add_epi32(r_xmm1, round_inv_row);
            r_xmm4 = _mm512_shufflelo_epi16(r_xmm4, 0xd8);
            r_xmm0 = _mm512_madd_epi16(r_xmm0, _mm512_broadcast_i32x4(table35[3]));
            r_xmm5 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x00));
            r_xmm6 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xaa));
            r_xmm5 = _mm512_madd_epi16(r_xmm5, _mm512_broadcast_i32x4(table17[0]));
            r_xmm1 = _mm512_add_epi32(r_xmm1, r_xmm2);
            r_xmm7 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0x55));
            r_xmm6 = _mm512_madd_epi16(r_xmm6, _mm512_broadcast_i32x4(table17[1]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm3);
            r_xmm4 = _mm512_shuffle_epi32(r_xmm4, (_MM_PERM_ENUM)(0xff));
            r_xmm2 = _mm512_sub_epi32(r_xmm1, r_xmm0);
            r_xmm7 = _mm512_madd_epi16(r_xmm7, _mm512_broadcast_i32x4(table17[2]));
            r_xmm0 = _mm512_add_epi32(r_xmm0, r_xmm1);
            r_xmm2 = _mm512_srai_epi32(r_xmm2, 12);
            r_xmm5 = _mm512_add_epi32(r_xmm5, round_inv_row);
            r_xmm4 = _mm512_madd_epi16(r_xmm4, _mm512_broadcast_i32x4(table17[3]));
            r_xmm5 = _mm512_add_epi32(r_xmm5, r_xmm6);
            r_xmm0 = _mm512_srai_epi32(r_xmm0, 12);
            r_xmm2 = _mm512_shuffle_epi32(r_xmm2, (_MM_PERM_ENUM)(0x1b));
            row5 = _mm512_packs_epi32(r_xmm0, r_xmm2);

            r_xmm4 = _mm512_add_epi32(r_xmm4, r_xmm7);
            r_xmm6 = _mm512_sub_epi32(r_xmm5, r_xmm4);
            r_xmm4 = _mm512_add_epi32(r_xmm5, r_xmm4);
            r_xmm6 = _mm512_srai_epi32(r_xmm6, 12);
            r_xmm4 = _mm512_srai_epi32(r_xmm4, 12);
            r_xmm6 = _mm512_shuffle_epi32(r_xmm6, (_MM_PERM_ENUM)(0x1b));
            row7 = _mm512_packs_epi32(r_xmm4, r_xmm6);

            r_xmm1 = _mm512_shuffle_epi32(tg, (_MM_PERM_ENUM)(0xaa));
            r_xmm0 = _mm512_mulhi_epi16(r_xmm1, row5);
            r_xmm1 = _mm512_mulhi_epi16(r_xmm1, row3);
            r_xmm5 = _mm512_shuffle_epi32(tg, (_MM_PERM_ENUM)(0x00));
            r_xmm4 = _mm512_mulhi_epi16(r_xmm5, row7);
            r_xmm5 = _mm512_mulhi_epi16(r_xmm5, row1);
            r_xmm0 = _mm512_adds_epi16(r_xmm0, row5);
            r_xmm1 = _mm512_adds_epi16(r_xmm1, row3);
            r_xmm0 = _mm512_adds_epi16(r_xmm0, row3);
            r_xmm3 = _mm512_shuffle_epi32(tg, (_MM_PERM_ENUM)(0x55));
            r_xmm7 = _mm512_mulhi_epi16(r_xmm3, row6);
            r_xmm3 = _mm512_mulhi_epi16(r_xmm3, row2);
            r_xmm5 = _mm512_subs_epi16(r_xmm5, row7);
            r_xmm4 = _mm512_adds_epi16(r_xmm4, row1);
            r_xmm2 = _mm512_subs_epi16(row5, r_xmm1);
            r_xmm1 = _mm512_adds_epi16(r_xmm0, r_xmm4);
            r_xmm1 = _mm512_adds_epi16(r_xmm1, one);
            r_xmm4 = _mm512_subs_epi16(r_xmm4, r_xmm0);
            r_xmm6 = _mm512_adds_epi16(r_xmm5, r_xmm2);
            r_xmm5 = _mm512_subs_epi16(r_xmm5, r_xmm2);
            r_xmm5 = _mm512_adds_epi16(r_xmm5, one);

            __m512i temp7 = r_xmm1;
            __m512i temp3 = r_xmm6;

            r_xmm0 = _mm512_shuffle_epi32(tg, (_MM_PERM_ENUM)(0xff));
            r_xmm1 = _mm512_subs_epi16(r_xmm4, r_xmm5);
            r_xmm4 = _mm512_adds_epi16(r_xmm4, r_xmm5);
            r_xmm2 = _mm512_mulhi_epi16(r_xmm0, r_xmm4);
            r_xmm7 = _mm512_adds_epi16(r_xmm7, row2);
            r_xmm3 = _mm512_subs_epi16(r_xmm3, row6);
            r_xmm0 = _mm512_mulhi_epi16(r_xmm0, r_xmm1);
            r_xmm0 = _mm512_adds_epi16(r_xmm0, r_xmm1);
            r_xmm5 = _mm512_adds_epi16(row0, row4);
            r_xmm6 = _mm512_subs_epi16(row0, row4);
            r_xmm4 = _mm512_adds_epi16(r_xmm4, r_xmm2);

            r_xmm4 = _mm512_or_si512(r_xmm4, one);
            r_xmm0 = _mm512_or_si512(r_xmm0, one);

            r_xmm1 = _mm512_subs_epi16(r_xmm6, r_xmm3);
            r_xmm1 = _mm512_adds_epi16(r_xmm1, round_inv_corr);
            r_xmm2 = _mm512_subs_epi16(r_xmm5, r_xmm7);
            r_xmm2 = _mm512_adds_epi16(r_xmm2, round_inv_corr);
            r_xmm5 = _mm512_adds_epi16(r_xmm5, r_xmm7);
            r_xmm5 = _mm512_adds_epi16(r_xmm5, round_inv_col);
            r_xmm6 = _mm512_adds_epi16(r_xmm6, r_xmm3);
            r_xmm6 = _mm512_adds_epi16(r_xmm6, round_inv_col);

            __m512i r0 = _mm512_adds_epi16(r_xmm5, temp7);
            __m512i r1 = _mm512_adds_epi16(r_xmm6, r_xmm4);
            __m512i r2 = _mm512_adds_epi16(r_xmm1, r_xmm0);
            __m512i r3 = _mm512_adds_epi16(r_xmm2, temp3);
            __m512i r4 = _mm512_subs_epi16(r_xmm2, temp3);
            __m512i r5 = _mm512_subs_epi16(r_xmm1, r_xmm0);
            __m512i r6 = _mm512_subs_epi16(r_xmm6, r_xmm4);
            __m512i r7 = _mm512_subs_epi16(r_xmm5, temp7);

            r0 = _mm512_srai_epi16(r0, 5);
            r1 = _mm512_srai_epi16(r1, 5);
            r2 = _mm512_srai_epi16(r2, 5);
            r3 = _mm512_srai_epi16(r3, 5);
            r4 = _mm512_srai_epi16(r4, 5);
            r5 = _mm512_srai_epi16(r5, 5);
            r6 = _mm512_srai_epi16(r6, 5);
            r7 = _mm512_srai_epi16(r7, 5);

            __m512i c0 = _mm512_packus_epi16(r0, r1);
            __m512i c1 = _mm512_packus_epi16(r2, r3);
            __m512i c2 = _mm512_packus_epi16(r4, r5);
            __m512i c3 = _mm512_packus_epi16(r6, r7);
            transpose4x128(c0, c1, c2, c3);

            // store
            _mm512_storeu_si512(dest +   0, c0);
            _mm512_storeu_si512(dest +  64, c1);
            _mm512_storeu_si512(dest + 128, c2);
            _mm512_storeu_si512(dest + 192, c3);

            dest += 256;
            src += 256;
            idx += 4;

            while (idx >= blocks)
            {
                idx -= blocks;
            }
        }
    }


#endif // MANGO_ENABLE_AVX512

#endif // MANGO_ENABLE_SSE2

#if defined(MANGO_ENABLE_NEON)

    // ------------------------------------------------------------------------------------------------
    // NEON implementation
    // ------------------------------------------------------------------------------------------------

    // Table for rows 0,4 - constants are multiplied on cos_4_16
    alignas(64) static
    s16 shortM128_tab_i_04 [] =
    {
        16384, 21407, 16384, 8867, 16384, -8867, 16384, -21407,
        16384, 8867, -16384, -21407, -16384, 21407, 16384, -8867,
        22725, 19266, 19266, -4520, 12873, -22725, 4520, -12873,
        12873, 4520, -22725, -12873, 4520, 19266, 19266, -22725
    };

    // Table for rows 1,7 - constants are multiplied on cos_1_16
    alignas(64) static
    s16 shortM128_tab_i_17 [] =
    {
        22725, 29692, 22725, 12299, 22725, -12299, 22725, -29692,
        22725, 12299, -22725, -29692, -22725, 29692, 22725, -12299,
        31521, 26722, 26722, -6270, 17855, -31521, 6270, -17855,
        17855, 6270, -31521, -17855, 6270, 26722, 26722, -31521
    };

    // Table for rows 2,6 - constants are multiplied on cos_2_16
    alignas(64) static
    s16 shortM128_tab_i_26 [] =
    {
        21407, 27969, 21407, 11585, 21407, -11585, 21407, -27969,
        21407, 11585, -21407, -27969, -21407, 27969, 21407, -11585,
        29692, 25172, 25172, -5906, 16819, -29692, 5906, -16819,
        16819, 5906, -29692, -16819, 5906, 25172, 25172, -29692
    };

    // Table for rows 3,5 - constants are multiplied on cos_3_16
    alignas(64) static
    s16 shortM128_tab_i_35 [] =
    {
        19266, 25172, 19266, 10426, 19266, -10426, 19266, -25172,
        19266, 10426, -19266, -25172, -19266, 25172, 19266, -10426,
        26722, 22654, 22654, -5315, 15137, -26722, 5315, -15137,
        15137, 5315, -26722, -15137, 5315, 22654, 22654, -26722
    };

    // SSE PSHUFLW/H imm 0xd8: swap int16 lanes 1<->2 in low / high 64-bit half.
#if defined(__aarch64__)

    static inline
    int16x8_t shuffle_swap_i16_12_low(int16x8_t a)
    {
        int16x8_t b = vsetq_lane_s16(vgetq_lane_s16(a, 2), a, 1);
        return vsetq_lane_s16(vgetq_lane_s16(a, 1), b, 2);
    }

    static inline
    int16x8_t shuffle_swap_i16_12_high(int16x8_t a)
    {
        int16x8_t b = vsetq_lane_s16(vgetq_lane_s16(a, 6), a, 5);
        return vsetq_lane_s16(vgetq_lane_s16(a, 5), b, 6);
    }

#else

    static const uint8x16_t perm_swap_i16_12_low  = { 0,1,4,5,2,3,6,7, 8,9,10,11,12,13,14,15 };
    static const uint8x16_t perm_swap_i16_12_high = { 0,1,2,3,4,5,6,7, 8,9,12,13,10,11,14,15 };

    static inline
    int16x8_t shuffle_swap_i16_12_low(int16x8_t a)
    {
        return vreinterpretq_s16_u8(vqtbl1q_u8(vreinterpretq_u8_s16(a), perm_swap_i16_12_low));
    }

    static inline
    int16x8_t shuffle_swap_i16_12_high(int16x8_t a)
    {
        return vreinterpretq_s16_u8(vqtbl1q_u8(vreinterpretq_u8_s16(a), perm_swap_i16_12_high));
    }

#endif

#if defined(__aarch64__)

    template <unsigned int Index>
    static inline
    int16x8_t splat_epi32(int16x8_t a)
    {
        return vreinterpretq_s16_u32(vdupq_laneq_u32(vreinterpretq_u32_s16(a), Index));
    }

    // SSE PMADDWD: multiply adjacent int16 lanes and pairwise-sum to int32.
    static inline
    int32x4_t pmadd_i16_pairs(int16x8_t a, int16x8_t b)
    {
        int32x4_t low = vmull_s16(vget_low_s16(a), vget_low_s16(b));
        int32x4_t high = vmull_high_s16(a, b);
        return vpaddq_s32(low, high);
    }

#else

    template <unsigned int Index>
    static inline
    int16x8_t splat_epi32(int16x8_t a)
    {
        u32 s = vgetq_lane_u32(vreinterpretq_u32_s16(a), Index);
        return vreinterpretq_s16_u32(vdupq_n_u32(s));
    }

    static inline
    int32x4_t pmadd_i16_pairs(int16x8_t a, int16x8_t b)
    {
        int32x4_t low = vmull_s16(vget_low_s16(a), vget_low_s16(b));
        int32x4_t high = vmull_s16(vget_high_s16(a), vget_high_s16(b));
        int32x2_t low_sum = vpadd_s32(vget_low_s32(low), vget_high_s32(low));
        int32x2_t high_sum = vpadd_s32(vget_low_s32(high), vget_high_s32(high));
        return vcombine_s32(low_sum, high_sum);
    }

#endif

    static inline
    int16x8_t mulhi(int16x8_t a, s16 b)
    {
        return vqrdmulhq_n_s16(a, b / 2);
    }

    static inline
    int16x8_t mulhi_v(int16x8_t a, int16x8_t c_half)
    {
        return vqrdmulhq_s16(a, c_half);
    }

    static inline
    int16x8_t packs_epi32(int32x4_t a, int32x4_t b)
    {
        return vcombine_s16(vqmovn_s32(a), vqmovn_s32(b));
    }

    static inline
    int32x4_t rev_epi32(int32x4_t a)
    {
        a = vrev64q_s32(a);
        a = vcombine_s32(vget_high_s32(a), vget_low_s32(a));
        return a;
    }

    void idct_neon_n(u8* dest, const s16* src, const s16* const* qt, int blocks, int idx, int count)
    {
        const int16x8_t* table04 = reinterpret_cast<const int16x8_t*>(shortM128_tab_i_04);
        const int16x8_t* table26 = reinterpret_cast<const int16x8_t*>(shortM128_tab_i_26);
        const int16x8_t* table35 = reinterpret_cast<const int16x8_t*>(shortM128_tab_i_35);
        const int16x8_t* table17 = reinterpret_cast<const int16x8_t*>(shortM128_tab_i_17);
        const int32x4_t round_inv_row = vdupq_n_s32(2048);
        const int16x8_t one = vdupq_n_s16(1);
        const int16x8_t round_inv_col = vdupq_n_s16(16 + (128 << 5));
        const int16x8_t round_inv_corr = vqsubq_s16(round_inv_col, one);
        const int16x8_t tg_m21746 = vdupq_n_s16(s16(-21746 / 2));
        const int16x8_t tg_13036 = vdupq_n_s16(s16(13036 / 2));
        const int16x8_t tg_27146 = vdupq_n_s16(s16(27146 / 2));
        const int16x8_t tg_m19195 = vdupq_n_s16(s16(-19195 / 2));

        for (int n = 0; n < count; ++n)
        {
            const int16x8_t* qtable = reinterpret_cast<const int16x8_t*>(qt[idx]);

            // load and dequantize
            int16x8_t v0 = vmulq_s16(vld1q_s16(src + 8 * 0), qtable[0]);
            int16x8_t v1 = vmulq_s16(vld1q_s16(src + 8 * 1), qtable[1]);
            int16x8_t v2 = vmulq_s16(vld1q_s16(src + 8 * 2), qtable[2]);
            int16x8_t v3 = vmulq_s16(vld1q_s16(src + 8 * 3), qtable[3]);
            int16x8_t v4 = vmulq_s16(vld1q_s16(src + 8 * 4), qtable[4]);
            int16x8_t v5 = vmulq_s16(vld1q_s16(src + 8 * 5), qtable[5]);
            int16x8_t v6 = vmulq_s16(vld1q_s16(src + 8 * 6), qtable[6]);
            int16x8_t v7 = vmulq_s16(vld1q_s16(src + 8 * 7), qtable[7]);

            int16x8_t row0, row1, row2, row3, row4, row5, row6, row7;
            int16x8_t w0, w1, w2, w3, w4, w5, w6, w7;
            int32x4_t t0, t1, t2, t3, t4, t5, t6, t7;

            // row1 and row3

        w0 = shuffle_swap_i16_12_low(v0);
        w1 = splat_epi32<0>(w0);
        t1 = pmadd_i16_pairs(w1, table04[0]);
        w3 = splat_epi32<1>(w0);

        w0 = shuffle_swap_i16_12_high(w0);
        t3 = pmadd_i16_pairs(w3, table04[2]);
        w2 = splat_epi32<2>(w0);
        w0 = splat_epi32<3>(w0);
        t2 = pmadd_i16_pairs(w2, table04[1]);

        w4 = shuffle_swap_i16_12_high(v2);
        t1 = vaddq_s32(t1, round_inv_row);
        w4 = shuffle_swap_i16_12_low(w4);
        t0 = pmadd_i16_pairs(w0, table04[3]);
        w5 = splat_epi32<0>(w4);
        w6 = splat_epi32<2>(w4);
        t5 = pmadd_i16_pairs(w5, table26[0]);
        t1 = vaddq_s32(t1, t2);
        w7 = splat_epi32<1>(w4);
        t6 = pmadd_i16_pairs(w6, table26[1]);
        t0 = vaddq_s32(t0, t3);
        w4 = splat_epi32<3>(w4);
        t2 = vsubq_s32(t1, t0);
        t7 = pmadd_i16_pairs(w7, table26[2]);
        t0 = vaddq_s32(t0, t1);
        t2 = vshrq_n_s32(t2, 12);
        t5 = vaddq_s32(t5, round_inv_row);
        t4 = pmadd_i16_pairs(w4, table26[3]);
        t5 = vaddq_s32(t5, t6);
        t6 = t5;
        t0 = vshrq_n_s32(t0, 12);
        t2 = rev_epi32(t2);
        row0 = packs_epi32(t0, t2);

        t4 = vaddq_s32(t4, t7);
        t6 = vsubq_s32(t5, t4);
        t4 = vaddq_s32(t4, t5);
        t6 = vshrq_n_s32(t6, 12);
        t4 = vshrq_n_s32(t4, 12);
        t6 = rev_epi32(t6);
        row2 = packs_epi32(t4, t6);

        // row5 and row7

        w0 = shuffle_swap_i16_12_low(v4);
        w1 = splat_epi32<0>(w0);
        t1 = pmadd_i16_pairs(w1, table04[0]);
        w3 = splat_epi32<1>(w0);
        w0 = shuffle_swap_i16_12_high(w0);
        t3 = pmadd_i16_pairs(w3, table04[2]);
        w2 = splat_epi32<2>(w0);
        w0 = splat_epi32<3>(w0);
        t2 = pmadd_i16_pairs(w2, table04[1]);
        w4 = shuffle_swap_i16_12_high(v6);
        t1 = vaddq_s32(t1, round_inv_row);
        w4 = shuffle_swap_i16_12_low(w4);
        t0 = pmadd_i16_pairs(w0, table04[3]);
        w5 = splat_epi32<0>(w4);
        w6 = splat_epi32<2>(w4);
        t5 = pmadd_i16_pairs(w5, table26[0]);
        t1 = vaddq_s32(t1, t2);
        w7 = splat_epi32<1>(w4);
        t6 = pmadd_i16_pairs(w6, table26[1]);
        t0 = vaddq_s32(t0, t3);
        w4 = splat_epi32<3>(w4);
        t2 = vsubq_s32(t1, t0);
        t7 = pmadd_i16_pairs(w7, table26[2]);
        t0 = vaddq_s32(t0, t1);

        t2 = vshrq_n_s32(t2, 12);
        t5 = vaddq_s32(t5, round_inv_row);
        t4 = pmadd_i16_pairs(w4, table26[3]);
        t5 = vaddq_s32(t5, t6);
        t6 = t5;
        t0 = vshrq_n_s32(t0, 12);
        t2 = rev_epi32(t2);
        row4 = packs_epi32(t0, t2);

        t4 = vaddq_s32(t4, t7);
        t6 = vsubq_s32(t5, t4);
        t4 = vaddq_s32(t4, t5);
        t6 = vshrq_n_s32(t6, 12);
        t4 = vshrq_n_s32(t4, 12);
        t6 = rev_epi32(t6);
        row6 = packs_epi32(t4, t6);

        // row4 and row2

        w0 = shuffle_swap_i16_12_low(v3);
        w1 = splat_epi32<0>(w0);
        t1 = pmadd_i16_pairs(w1, table35[0]);
        w3 = splat_epi32<1>(w0);
        w0 = shuffle_swap_i16_12_high(w0);
        t3 = pmadd_i16_pairs(w3, table35[2]);
        w2 = splat_epi32<2>(w0);
        w0 = splat_epi32<3>(w0);
        t2 = pmadd_i16_pairs(w2, table35[1]);
        w4 = shuffle_swap_i16_12_high(v1);
        t1 = vaddq_s32(t1, round_inv_row);
        w4 = shuffle_swap_i16_12_low(w4);
        t0 = pmadd_i16_pairs(w0, table35[3]);
        w5 = splat_epi32<0>(w4);
        w6 = splat_epi32<2>(w4);
        t5 = pmadd_i16_pairs(w5, table17[0]);
        t1 = vaddq_s32(t1, t2);
        w7 = splat_epi32<1>(w4);
        t6 = pmadd_i16_pairs(w6, table17[1]);
        t0 = vaddq_s32(t0, t3);
        w4 = splat_epi32<3>(w4);
        t2 = vsubq_s32(t1, t0);
        t7 = pmadd_i16_pairs(w7, table17[2]);
        t0 = vaddq_s32(t0, t1);
        t2 = vshrq_n_s32(t2, 12);
        t5 = vaddq_s32(t5, round_inv_row);
        t4 = pmadd_i16_pairs(w4, table17[3]);
        t5 = vaddq_s32(t5, t6);
        t0 = vshrq_n_s32(t0, 12);
        t2 = rev_epi32(t2);
        row3 = packs_epi32(t0, t2);

        t4 = vaddq_s32(t4, t7);
        t6 = vsubq_s32(t5, t4);
        t4 = vaddq_s32(t5, t4);
        t6 = vshrq_n_s32(t6, 12);
        t4 = vshrq_n_s32(t4, 12);
        t6 = rev_epi32(t6);
        row1 = packs_epi32(t4, t6);

        // row6 and row8

        w0 = shuffle_swap_i16_12_low(v5);
        w1 = splat_epi32<0>(w0);
        t1 = pmadd_i16_pairs(w1, table35[0]);
        w3 = splat_epi32<1>(w0);
        w0 = shuffle_swap_i16_12_high(w0);
        t3 = pmadd_i16_pairs(w3, table35[2]);
        w2 = splat_epi32<2>(w0);
        w0 = splat_epi32<3>(w0);
        t2 = pmadd_i16_pairs(w2, table35[1]);
        w4 = shuffle_swap_i16_12_high(v7);
        t1 = vaddq_s32(t1, round_inv_row);
        w4 = shuffle_swap_i16_12_low(w4);
        t0 = pmadd_i16_pairs(w0, table35[3]);
        w5 = splat_epi32<0>(w4);
        w6 = splat_epi32<2>(w4);
        t5 = pmadd_i16_pairs(w5, table17[0]);
        t1 = vaddq_s32(t1, t2);
        w7 = splat_epi32<1>(w4);
        t6 = pmadd_i16_pairs(w6, table17[1]);
        t0 = vaddq_s32(t0, t3);
        w4 = splat_epi32<3>(w4);
        t2 = vsubq_s32(t1, t0);
        t7 = pmadd_i16_pairs(w7, table17[2]);
        t0 = vaddq_s32(t0, t1);
        t2 = vshrq_n_s32(t2, 12);
        t5 = vaddq_s32(t5, round_inv_row);
        t4 = pmadd_i16_pairs(w4, table17[3]);
        t5 = vaddq_s32(t5, t6);
        t0 = vshrq_n_s32(t0, 12);
        t2 = rev_epi32(t2);
        row5 = packs_epi32(t0, t2);

        t4 = vaddq_s32(t4, t7);
        t6 = vsubq_s32(t5, t4);
        t4 = vaddq_s32(t5, t4);
        t6 = vshrq_n_s32(t6, 12);
        t4 = vshrq_n_s32(t4, 12);
        t6 = rev_epi32(t6);
        row7 = packs_epi32(t4, t6);

        w0 = mulhi_v(row5, tg_m21746);
        w1 = mulhi_v(row3, tg_m21746);
        w4 = mulhi_v(row7, tg_13036);
        w0 = vqaddq_s16(w0, row5);
        w5 = mulhi_v(row1, tg_13036);
        w1 = vqaddq_s16(w1, row3);

        w0 = vqaddq_s16(w0, row3);
        w2 = vqsubq_s16(row5, w1);
        w7 = mulhi_v(row6, tg_27146);
        w1 = w0;
        w3 = mulhi_v(row2, tg_27146);
        w5 = vqsubq_s16(w5, row7);
        w4 = vqaddq_s16(w4, row1);
        w0 = vqaddq_s16(w0, w4);
        w0 = vqaddq_s16(w0, one);
        w4 = vqsubq_s16(w4, w1);
        w6 = vqaddq_s16(w5, w2);
        w5 = vqsubq_s16(w5, w2);
        w5 = vqaddq_s16(w5, one);

        int16x8_t temp7 = w0;
        int16x8_t temp3 = w6;

        w1 = vqsubq_s16(w4, w5);
        w4 = vqaddq_s16(w4, w5);
        w2 = mulhi_v(w4, tg_m19195);
        w7 = vqaddq_s16(w7, row2);
        w3 = vqsubq_s16(w3, row6);
        w0 = mulhi_v(w1, tg_m19195);
        w0 = vqaddq_s16(w0, w1);
        w5 = vqaddq_s16(row0, row4);
        w6 = vqsubq_s16(row0, row4);
        w4 = vqaddq_s16(w4, w2);

        w4 = vorrq_s16(w4, one);
        w0 = vorrq_s16(w0, one);

        w1 = vqsubq_s16(w6, w3);
        w1 = vqaddq_s16(w1, round_inv_corr);
        w2 = vqsubq_s16(w5, w7);
        w2 = vqaddq_s16(w2, round_inv_corr);
        w5 = vqaddq_s16(w5, w7);
        w5 = vqaddq_s16(w5, round_inv_col);
        w6 = vqaddq_s16(w6, w3);
        w6 = vqaddq_s16(w6, round_inv_col);

        int16x8_t r0 = vqaddq_s16(w5, temp7);
        int16x8_t r1 = vqaddq_s16(w6, w4);
        int16x8_t r2 = vqaddq_s16(w1, w0);
        int16x8_t r3 = vqaddq_s16(w2, temp3);
        int16x8_t r4 = vqsubq_s16(w2, temp3);
        int16x8_t r5 = vqsubq_s16(w1, w0);
        int16x8_t r6 = vqsubq_s16(w6, w4);
        int16x8_t r7 = vqsubq_s16(w5, temp7);

        r0 = vshrq_n_s16(r0, 5);
        r1 = vshrq_n_s16(r1, 5);
        r2 = vshrq_n_s16(r2, 5);
        r3 = vshrq_n_s16(r3, 5);
        r4 = vshrq_n_s16(r4, 5);
        r5 = vshrq_n_s16(r5, 5);
        r6 = vshrq_n_s16(r6, 5);
        r7 = vshrq_n_s16(r7, 5);

        uint8x16_t s0 = vcombine_u8(vqmovun_s16(r0), vqmovun_s16(r1));
        uint8x16_t s1 = vcombine_u8(vqmovun_s16(r2), vqmovun_s16(r3));
        uint8x16_t s2 = vcombine_u8(vqmovun_s16(r4), vqmovun_s16(r5));
        uint8x16_t s3 = vcombine_u8(vqmovun_s16(r6), vqmovun_s16(r7));

            // store
            vst1q_u8(dest + 16 * 0, s0);
            vst1q_u8(dest + 16 * 1, s1);
            vst1q_u8(dest + 16 * 2, s2);
            vst1q_u8(dest + 16 * 3, s3);

            dest += 64;
            src += 64;

            if (++idx == blocks)
            {
                idx = 0;
            }
        }
    }

    void idct_neon(u8* dest, const s16* src, const s16* qt)
    {
        const s16* q[2] = { qt, qt };
        idct_neon_n(dest, src, q, 1, 0, 1);
    }

#endif // MANGO_ENABLE_NEON

} // namespace mango::image::jpeg
