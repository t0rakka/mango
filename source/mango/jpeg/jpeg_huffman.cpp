/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2023 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cstring>
#include "jpeg.hpp"

namespace mango::image::jpeg
{

    // ----------------------------------------------------------------------------
    // HuffmanDecoder
    // ----------------------------------------------------------------------------

    void HuffmanDecoder::restart()
    {
        for (int i = 0; i < JPEG_MAX_COMPS_IN_SCAN; ++i)
        {
            last_dc_value[i] = 0;
        }

        eob_run = 0;
    }

    // ----------------------------------------------------------------------------
    // HuffmanTable
    // ----------------------------------------------------------------------------

    bool HuffmanTable::configure()
    {
#if defined(JPEG_ENABLE_IGJ_HUFFMAN)
        int p, i, l, si;
        int lookbits, ctr;
        char huffsize[257];
        unsigned int huffcode[257];
        unsigned int code;

        /* Figure C.1: make table of Huffman code length for each symbol */
        p = 0;
        for (l = 1; l <= 16; l++) {
            i = size[l];
            while (i--)
                huffsize[p++] = (char)l;
            }
            huffsize[p] = 0;

            /* Figure C.2: generate the codes themselves */
            /* We also validate that the counts represent a legal Huffman code tree. */

            code = 0;
            si = huffsize[0];
            p = 0;
            while (huffsize[p]) {
                while (((int)huffsize[p]) == si) {
                    huffcode[p++] = code;
                    code++;
                }
                code <<= 1;
                si++;
            }

            /* Figure F.15: generate decoding tables for bit-sequential decoding */

            p = 0;
            for (l = 1; l <= 16; l++) {
            if (size[l]) {
                valoffset[l] = (int)p - (int)huffcode[p];
                p += size[l];
                maxcode[l] = huffcode[p - 1]; /* maximum code of length l */
            } else {
                maxcode[l] = -1;    /* -1 if no codes of this length */
            }
        }
        valoffset[17] = 0;
        maxcode[17] = 0xFFFFFL; /* ensures jpeg_huff_decode terminates */

        /* Compute lookahead tables to speed up decoding.
        * First we set all the table entries to 0, indicating "too long";
        * then we iterate through the Huffman codes that are short enough and
        * fill in all the entries that correspond to bit sequences starting
        * with that code.
        */

        for (i = 0; i < JPEG_HUFF_LOOKUP_SIZE; i++)
            lookup[i] = (JPEG_HUFF_LOOKUP_BITS + 1) << JPEG_HUFF_LOOKUP_BITS;

        p = 0;
        for (l = 1; l <= JPEG_HUFF_LOOKUP_BITS; l++) {
            for (i = 1; i <= (int)size[l]; i++, p++) {
                /* l = current code's length, p = its index in huffcode[] & huffval[]. */
                /* Generate left-justified code followed by all possible bit sequences */
                lookbits = huffcode[p] << (JPEG_HUFF_LOOKUP_BITS - l);
                for (ctr = 1 << (JPEG_HUFF_LOOKUP_BITS - l); ctr > 0; ctr--) {
                    lookup[lookbits] = (l << JPEG_HUFF_LOOKUP_BITS) | value[p];
                    lookbits++;
                }
            }
        }

        return true;

#else

        u8 huffsize[257];
        u32 huffcode[257];

        // Figure C.1: make table of Huffman code length for each symbol
        int p = 0;
        for (int j = 1; j <= 16; ++j)
        {
            int count = int(size[j]);
            while (count-- > 0)
            {
                huffsize[p++] = u8(j);
            }
        }
        huffsize[p] = 0;

        // Figure C.2: generate the codes themselves
        u32 code = 0;
        int si = huffsize[0];
        p = 0;
        while (huffsize[p])
        {
            while ((int(huffsize[p])) == si)
            {
                huffcode[p++] = code;
                code++;
            }
            code <<= 1;
            si++;
        }

        // Figure F.15: generate decoding tables for bit-sequential decoding
        p = 0;
        for (int j = 1; j <= 16; j++)
        {
            if (size[j])
            {
                valueOffset[j] = p - int(huffcode[p]);
                p += size[j];
                maxcode[j] = huffcode[p - 1]; // maximum code of length j
                maxcode[j] <<= (JPEG_REGISTER_BITS - j); // left justify
                maxcode[j] |= (HuffmanType(1) << (JPEG_REGISTER_BITS - j)) - 1;
            }
            else
            {
                maxcode[j] = 0xfffff;
            }
        }
        valueOffset[18] = 0;
        // All-ones sentinel: maxcode[1..16] are left-justified, so a small
        // constant like 0xfffff never stops the walk and an invalid code would
        // run size past 16 into out-of-bounds table memory.
        maxcode[17] = ~HuffmanType(0);

        // Compute lookahead tables to speed up decoding.
        // First we set all the table entries to 0, indicating "too long";
        // then we iterate through the Huffman codes that are short enough and
        // fill in all the entries that correspond to bit sequences starting
        // with that code.

        for (int i = 0; i < JPEG_HUFF_LOOKUP_SIZE; i++)
        {
            lookupSize[i] = JPEG_HUFF_LOOKUP_BITS + 1;
            lookupValue[i] = 0;
        }

        p = 0;

        for (int bits = 1; bits <= JPEG_HUFF_LOOKUP_BITS; ++bits)
        {
            int ishift = JPEG_HUFF_LOOKUP_BITS - bits;
            int isize = size[bits];

            u8 current_size = u8(bits);

            for (int i = 1; i <= isize; ++i)
            {
                u8 current_value = value[p];
                int lookbits = huffcode[p] << ishift;
                ++p;

                // Generate left-justified code followed by all possible bit sequences
                int count = 1 << ishift;
                for (int mask = 0; mask < count; ++mask)
                {
                    int x = lookbits | mask;
                    if (x >= JPEG_HUFF_LOOKUP_SIZE)
                    {
                        // overflow
                        return false;
                    }

                    lookupSize[x] = current_size;
                    lookupValue[x] = current_value;
                }
            }
        }

        return true;
#endif
    }

    int HuffmanTable::decode(BitBuffer& buffer) const
    {
#if defined(JPEG_ENABLE_IGJ_HUFFMAN)
        int s;

        buffer.ensure();
        s = buffer.peekBits(JPEG_HUFF_LOOKUP_BITS);
        s = lookup[s];
        int nb = s >> JPEG_HUFF_LOOKUP_BITS;
        buffer.remain -= nb;
        s = s & (JPEG_HUFF_LOOKUP_SIZE - 1);
        if (nb > JPEG_HUFF_LOOKUP_BITS)
        {
            s = (buffer.data >> buffer.remain) & ((1 << (nb)) - 1);
            while (s > maxcode[nb])
            {
                s <<= 1;
                s |= buffer.getBits(1);
                nb++;
            }
            if (nb > 16)
                s = 0;
            else
                s = value[(s + valoffset[nb]) & 0xff];
        }

        return s;
#else
        buffer.ensure();

        int index = buffer.peekBits(JPEG_HUFF_LOOKUP_BITS);
        int c_size = lookupSize[index];

        int symbol;

        if (c_size <= JPEG_HUFF_LOOKUP_BITS)
        {
            symbol = lookupValue[index];
        }
        else
        {
            HuffmanType x = (buffer.data << (JPEG_REGISTER_BITS - buffer.remain));
            while (c_size < 17 && x > maxcode[c_size])
            {
                ++c_size;
            }

            if (c_size > 16)
            {
                // Invalid code. Consume a byte's worth so the stream still moves.
                buffer.remain -= 16;
                return 0;
            }

            HuffmanType offset = (x >> (JPEG_REGISTER_BITS - c_size)) + valueOffset[c_size];
            if (offset > 255)
                symbol = 0; // decoding error
            else
                symbol = value[offset];
        }

        buffer.remain -= c_size;

        return symbol;
#endif
    }

    // ----------------------------------------------------------------------------
    // huffman decoding functions
    // ----------------------------------------------------------------------------

    void huff_decode_mcu_lossless(s32* output, DecodeState* state)
    {
        HuffmanDecoder& huffman = state->huffman;
        BitBuffer& buffer = state->buffer;

        for (int j = 0; j < state->blocks; ++j)
        {
            const DecodeBlock* block = state->block + j;
            const HuffmanTable* dc = &huffman.table[0][block->dc];

            int s = dc->decode(buffer);
            if (s)
            {
                // Lossless JPEG: category 16 means 2^(P-1), not receive(16).
                if (s == 16)
                {
                    s = 1 << (state->precision - 1);
                }
                else
                {
                    s = buffer.receive(s);
                }
            }

            output[j] = s;
        }
    }

    namespace
    {

#if !defined(JPEG_ENABLE_IGJ_HUFFMAN)

#if defined(_MSC_VER)
#define JPEG_HUFF_NOINLINE __declspec(noinline)
#else
#define JPEG_HUFF_NOINLINE __attribute__((noinline))
#endif

        inline int huff_extend(int value, int nbits)
        {
            // Unsigned so the mask stays 32-bit. The signed form collapsed
            // to a 16-bit variable shift on the AC path.
            const unsigned v = unsigned(value);
            const unsigned mask = mango::u32_extract_bits(~0u, 0, unsigned(nbits));
            const unsigned top = v >> (unsigned(nbits) - 1u);
            return int(v - (mask & (top - 1u)));
        }

        // Next bits sit at the top of the register, so a 9-bit peek is a constant
        // shift. remain == 0 and remain == 64 would shift by 64, which is undefined.
        // Out of line: inlined, the 0 and 64 live in callee-saved registers for the
        // whole MCU and push a lookup pointer onto the stack.
        JPEG_HUFF_NOINLINE
        HuffmanType huff_align(HuffmanType data, int remain)
        {
            if (remain <= 0 || remain >= JPEG_REGISTER_BITS)
                return remain == JPEG_REGISTER_BITS ? data : 0;
            return data << (JPEG_REGISTER_BITS - remain);
        }

        JPEG_HUFF_NOINLINE
        HuffmanType huff_realign(HuffmanType top, int remain)
        {
            if (remain <= 0 || remain >= JPEG_REGISTER_BITS)
                return remain == JPEG_REGISTER_BITS ? top : 0;
            return top >> (JPEG_REGISTER_BITS - remain);
        }

        // ptr stays in the buffer: only fill() advances it. Writes buffer.remain.
        JPEG_HUFF_NOINLINE
        HuffmanType huff_refill(BitBuffer& buffer, HuffmanType top, int remain)
        {
            buffer.data = huff_realign(top, remain);
            buffer.remain = remain;
            buffer.fill();
            return huff_align(buffer.data, buffer.remain);
        }

        // Codes longer than the 9-bit lookup. Out of line so maxcode and valueOffset
        // are not live on the fast path. top is already left-justified.
        // Returns the symbol in bits 0..7 and the code length in bits 8..15.
        JPEG_HUFF_NOINLINE
        int huff_decode_long(const HuffmanTable& table, HuffmanType top, int size)
        {
            while (size < 17 && top > table.maxcode[size])
            {
                ++size;
            }

            // Invalid bitstream: do not index past maxcode[16] / value[255].
            // Return symbol 0 with a non-zero length so the caller still advances.
            if (size > 16)
                return 16 << 8;

            HuffmanType offset = (top >> (JPEG_REGISTER_BITS - size)) + table.valueOffset[size];
            if (offset > 255)
                return size << 8;
            int symbol = table.value[offset];
            return symbol | (size << 8);
        }

#define JPEG_HUFF_REFILL()                         \
        do                                         \
        {                                          \
            top = huff_refill(buffer, top, remain); \
            remain = buffer.remain;                \
        } while (0)

#endif

        template <bool Spectral>
        void huff_decode_mcu_t(s16* output, DecodeState* state)
        {
            HuffmanDecoder& huffman = state->huffman;
            BitBuffer& buffer = state->buffer;

            std::memset(output, 0, state->blocks * 64 * sizeof(s16));

#if defined(JPEG_ENABLE_IGJ_HUFFMAN)
            for (int j = 0; j < state->blocks; ++j)
            {
                const DecodeBlock* block = state->block + j;

                const HuffmanTable* dc = &huffman.table[0][block->dc];
                const HuffmanTable* ac = &huffman.table[1][block->ac];

                // DC
                int s = dc->decode(buffer);
                if (s)
                {
                    s = buffer.receive(s);
                }

                s += huffman.last_dc_value[block->pred];
                huffman.last_dc_value[block->pred] = s;

                output[0] = s16(s);

                // AC
                for (int i = 1; i < 64; )
                {
                    int symbol;

                    buffer.ensure();
                    symbol = buffer.peekBits(JPEG_HUFF_LOOKUP_BITS);
                    symbol = ac->lookup[symbol];
                    int nb = symbol >> JPEG_HUFF_LOOKUP_BITS;
                    buffer.remain -= nb;
                    symbol &= (JPEG_HUFF_LOOKUP_SIZE - 1);
                    if (nb > JPEG_HUFF_LOOKUP_BITS)
                    {
                        symbol = (buffer.data >> buffer.remain) & ((1 << (nb)) - 1);
                        while (symbol > ac->maxcode[nb])
                        {
                            symbol <<= 1;
                            symbol |= buffer.getBits(1);
                            nb++;
                        }
                        if (nb > 16)
                            symbol = 0; // invalid symbol
                        else
                            symbol = ac->value[(s + ac->valoffset[nb]) & 0xff];
                    }

                    if (symbol)
                    {
                        int bits = symbol & 15;
                        if (bits)
                        {
                            i += (symbol >> 4);
                            symbol = buffer.receive(bits);
                            // Keep stream aligned; drop coefficient if run past block.
                            if (i >= 64)
                                break;
                            if constexpr (Spectral)
                            {
                                output[i++] = s16(symbol);
                            }
                            else
                            {
                                output[zigzagTable[i++]] = s16(symbol);
                            }
                        }
                        else
                        {
                            // ZRL (sixteen zeroes)
                            i += 16;
                        }
                    }
                    else
                    {
                        // EOB (End of Block)
                        break;
                    }
                }

                output += 64;
            }
#else
            // Left-justified window. A 9-bit peek is "top >> 55", and fill() runs
            // only when fewer than 16 bits remain, the same edge ensure() used.
            int remain = buffer.remain;
            HuffmanType top = huff_align(buffer.data, remain);

            for (int j = 0; j < state->blocks; ++j)
            {
                const DecodeBlock* block = state->block + j;
                const int dcIndex = block->dc;
                const int acIndex = block->ac;
                const int pred = block->pred;
                const u8* dcSize = huffman.table[0][dcIndex].lookupSize;
                const u8* dcValue = huffman.table[0][dcIndex].lookupValue;
                const u8* acSize = huffman.table[1][acIndex].lookupSize;
                const u8* acValue = huffman.table[1][acIndex].lookupValue;

                // DC
                if (remain < 16) [[unlikely]]
                {
                    JPEG_HUFF_REFILL();
                }

                int index = int(top >> (JPEG_REGISTER_BITS - JPEG_HUFF_LOOKUP_BITS));
                int size = dcSize[index];
                int symbol;

                if (size <= JPEG_HUFF_LOOKUP_BITS) [[likely]]
                {
                    symbol = dcValue[index];
                }
                else
                {
                    const int packed = huff_decode_long(huffman.table[0][dcIndex], top, size);
                    symbol = packed & 0xff;
                    size = packed >> 8;
                }

                top <<= unsigned(size);
                remain -= size;

                if (symbol)
                {
                    if (remain < symbol) [[unlikely]]
                    {
                        JPEG_HUFF_REFILL();
                    }

                    const int magnitude = int(top >> (JPEG_REGISTER_BITS - symbol));
                    top <<= unsigned(symbol);
                    remain -= symbol;
                    symbol = huff_extend(magnitude, symbol);
                }

                symbol += huffman.last_dc_value[pred];
                huffman.last_dc_value[pred] = symbol;

                output[0] = s16(symbol);

                // AC. The two byte loads are independent, so they overlap.
                for (int i = 1; i < 64; )
                {
                    if (remain < 16) [[unlikely]]
                    {
                        JPEG_HUFF_REFILL();
                    }

                    index = int(top >> (JPEG_REGISTER_BITS - JPEG_HUFF_LOOKUP_BITS));
                    size = acSize[index];

                    if (size <= JPEG_HUFF_LOOKUP_BITS) [[likely]]
                    {
                        symbol = acValue[index];
                    }
                    else
                    {
                        const int packed = huff_decode_long(huffman.table[1][acIndex], top, size);
                        symbol = packed & 0xff;
                        size = packed >> 8;
                    }

                    top <<= unsigned(size);
                    remain -= size;

                    if (!symbol)
                    {
                        // EOB (End of Block)
                        break;
                    }

                    const int bits = symbol & 15;
                    if (!bits)
                    {
                        // ZRL (sixteen zeroes)
                        i += 16;
                        continue;
                    }

                    i += symbol >> 4;

                    if (remain < bits) [[unlikely]]
                    {
                        JPEG_HUFF_REFILL();
                    }

                    int magnitude = int(top >> (JPEG_REGISTER_BITS - bits));
                    top <<= unsigned(bits);
                    remain -= bits;
                    magnitude = huff_extend(magnitude, bits);

                    // Keep stream aligned; drop coefficient if run past block.
                    if (i >= 64)
                        break;

                    if constexpr (Spectral)
                    {
                        output[i++] = s16(magnitude);
                    }
                    else
                    {
                        output[zigzagTable[i++]] = s16(magnitude);
                    }
                }

                output += 64;
            }

            buffer.data = huff_realign(top, remain);
            buffer.remain = remain;
#endif
        }

#if !defined(JPEG_ENABLE_IGJ_HUFFMAN)
#undef JPEG_HUFF_REFILL
#undef JPEG_HUFF_NOINLINE
#endif

    } // namespace

    void huff_decode_mcu(s16* output, DecodeState* state)
    {
        // write coefficients in linear order
        huff_decode_mcu_t<false>(output, state);
    }

    void huff_decode_mcu_spectral(s16* output, DecodeState* state)
    {
        // write coefficients in natural zigzag order
        huff_decode_mcu_t<true>(output, state);
    }

    void huff_decode_dc_first(s16* output, DecodeState* state)
    {
        HuffmanDecoder& huffman = state->huffman;
        BitBuffer& buffer = state->buffer;

        for (int j = 0; j < state->blocks; ++j)
        {
            const DecodeBlock* block = state->block + j;

            s16* dest = output + block->offset;
            const HuffmanTable* dc = &huffman.table[0][block->dc];

            std::memset(dest, 0, 64 * sizeof(s16));

            int s = dc->decode(buffer);
            if (s)
            {
                s = buffer.receive(s);
            }

            s += huffman.last_dc_value[block->pred];
            huffman.last_dc_value[block->pred] = s;

            dest[0] = s16(s << state->successive_low);
        }
    }

    void huff_decode_dc_refine(s16* output, DecodeState* state)
    {
        BitBuffer& buffer = state->buffer;

        for (int j = 0; j < state->blocks; ++j)
        {
            s16* dest = output + state->block[j].offset;
            dest[0] |= (buffer.getBits(1) << state->successive_low);
        }
    }

    void huff_decode_ac_first(s16* output, DecodeState* state)
    {
        HuffmanDecoder& huffman = state->huffman;
        BitBuffer& buffer = state->buffer;

        const HuffmanTable* ac = &huffman.table[1][state->block[0].ac];

        const int start = state->spectral_start;
        const int end = state->spectral_end;

        if (huffman.eob_run)
        {
            --huffman.eob_run;
        }
        else
        {
            // r is a zero-run only for a coefficient/ZRL; for EOB it is the EOBRUN field.
            for (int i = start; i <= end; ++i)
            {
                int s = ac->decode(buffer);
                int r = s >> 4;
                s &= 15;

                if (s)
                {
                    i += r;
                    s = buffer.receive(s);
                    if (i > end)
                        break;
                    output[zigzagTable[i]] = s16(s << state->successive_low);
                }
                else
                {
                    if (r != 15)
                    {
                        huffman.eob_run = 1 << r;
                        if (r)
                        {
                            huffman.eob_run += buffer.getBits(r);
                        }

                        --huffman.eob_run;
                        break;
                    }
                    i += 15; // ZRL
                }
            }
        }
    }

    void huff_decode_ac_refine(s16* output, DecodeState* state)
    {
        HuffmanDecoder& huffman = state->huffman;
        BitBuffer& buffer = state->buffer;

        const HuffmanTable* ac = &huffman.table[1][state->block[0].ac];

        const int start = state->spectral_start;
        const int end = state->spectral_end;

        const int p1 = 1 << state->successive_low;
        const int m1 = (-1) << state->successive_low;

        int k = start;

        if (!huffman.eob_run)
        {
            for ( ; k <= end; ++k)
            {
                int s = ac->decode(buffer);
                int r = s >> 4;
                s &= 15;

                if (s)
                {
                    if (buffer.getBits(1))
                        s = p1;
                    else
                        s = m1;
                }
                else
                {
                    if (r != 15)
                    {
                        huffman.eob_run = 1 << r;

                        if (r)
                        {
                            huffman.eob_run += buffer.getBits(r);
                        }

                        break;
                    }
                }

                do
                {
                    s16* coef = output + zigzagTable[k];
                    if (*coef != 0)
                    {
                        if (buffer.getBits(1))
                        {
                            if ((*coef & p1) == 0)
                            {
                                const int d = *coef >= 0 ? p1 : m1;
                                *coef += s16(d);
                            }
                        }
                    }
                    else
                    {
                        if (--r < 0)
                            break;
                    }

                    ++k;
                } while (k <= end);

                if (s && (k < 64))
                {
                    output[zigzagTable[k]] = s16(s);
                }
            }
        }

        if (huffman.eob_run > 0)
        {
            for ( ; k <= end; ++k)
            {
                s16* coef = output + zigzagTable[k];

                if (*coef != 0)
                {
                    if (buffer.getBits(1))
                    {
                        if ((*coef & p1) == 0)
                        {
                            const int d = *coef >= 0 ? p1 : m1;
                            *coef += s16(d);
                        }
                    }
                }
            }

            --huffman.eob_run;
        }
    }

} // namespace mango::image::jpeg
