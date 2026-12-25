/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2025 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cstring>
#include <mango/core/pointer.hpp>
#include <mango/core/system.hpp>
#include <mango/image/image.hpp>

namespace
{
    using namespace mango;
    using namespace mango::image;

    // KTX Format Specification:
    // https://registry.khronos.org/KTX/specs/1.0/ktxspec.v1.html

    // OpenGL glTexImage2D specification:
    // https://www.khronos.org/registry/OpenGL-Refpages/gl4/html/glTexImage2D.xhtml

    // ----------------------------------------------------------------------------
    // format conversion
    // ----------------------------------------------------------------------------

    enum : u32
    {
        KTX_BYTE                          = 0x1400,
        KTX_UNSIGNED_BYTE                 = 0x1401,
        KTX_SHORT                         = 0x1402,
        KTX_UNSIGNED_SHORT                = 0x1403,
        KTX_INT                           = 0x1404,
        KTX_UNSIGNED_INT                  = 0x1405,
        KTX_FLOAT                         = 0x1406,
        KTX_HALF_FLOAT                    = 0x140B,

        KTX_UNSIGNED_BYTE_3_3_2           = 0x8032,
        KTX_UNSIGNED_SHORT_4_4_4_4        = 0x8033,
        KTX_UNSIGNED_SHORT_5_5_5_1        = 0x8034,
        KTX_UNSIGNED_INT_8_8_8_8          = 0x8035,
        KTX_UNSIGNED_INT_10_10_10_2       = 0x8036,
        KTX_UNSIGNED_BYTE_2_3_3_REV       = 0x8362,
        KTX_UNSIGNED_SHORT_5_6_5          = 0x8363,
        KTX_UNSIGNED_SHORT_5_6_5_REV      = 0x8364,
        KTX_UNSIGNED_SHORT_4_4_4_4_REV    = 0x8365,
        KTX_UNSIGNED_SHORT_1_5_5_5_REV    = 0x8366,
        KTX_UNSIGNED_INT_8_8_8_8_REV      = 0x8367,
        KTX_UNSIGNED_INT_2_10_10_10_REV   = 0x8368,

        KTX_R11F_G11F_B10F                = 0x8C3A,
        KTX_UNSIGNED_INT_10F_11F_11F_REV  = 0x8C3B,
        KTX_RGB9_E5                       = 0x8C3D,
        KTX_UNSIGNED_INT_5_9_9_9_REV      = 0x8C3E,
        KTX_INT_2_10_10_10_REV            = 0x8D9F,

        KTX_RED                           = 0x1903,
        KTX_GREEN                         = 0x1904,
        KTX_BLUE                          = 0x1905,
        KTX_RG                            = 0x8227,
        KTX_RGB                           = 0x1907,
        KTX_RGBA                          = 0x1908,
        KTX_LUMINANCE                     = 0x1909,
        KTX_LUMINANCE_ALPHA               = 0x190a,
        KTX_BGR                           = 0x80E0,
        KTX_BGRA                          = 0x80E1,
        //KTX_ABGR_EXT                      = 0x8000,

        KTX_RED_INTEGER                   = 0x8D94,
        KTX_GREEN_INTEGER                 = 0x8D95,
        KTX_BLUE_INTEGER                  = 0x8D96,
        KTX_RG_INTEGER                    = 0x8228,
        KTX_RGB_INTEGER                   = 0x8D98,
        KTX_RGBA_INTEGER                  = 0x8D99,
        KTX_BGR_INTEGER                   = 0x8D9A,
        KTX_BGRA_INTEGER                  = 0x8D9B,

#if 0 // sized internal format stuff; not needed here...
        KTX_R8                            = 0x8229,
        KTX_R16                           = 0x822A,
        KTX_RG8                           = 0x822B,
        KTX_RG16                          = 0x822C,
        KTX_R16F                          = 0x822D,
        KTX_R32F                          = 0x822E,
        KTX_RG16F                         = 0x822F,
        KTX_RG32F                         = 0x8230,
        KTX_R8I                           = 0x8231,
        KTX_R8UI                          = 0x8232,
        KTX_R16I                          = 0x8233,
        KTX_R16UI                         = 0x8234,
        KTX_R32I                          = 0x8235,
        KTX_R32UI                         = 0x8236,
        KTX_RG8I                          = 0x8237,
        KTX_RG8UI                         = 0x8238,
        KTX_RG16I                         = 0x8239,
        KTX_RG16UI                        = 0x823A,
        KTX_RG32I                         = 0x823B,
        KTX_RG32UI                        = 0x823C,

        KTX_R8_SNORM                      = 0x8F94,
        KTX_RG8_SNORM                     = 0x8F95,
        KTX_RGB8_SNORM                    = 0x8F96,
        KTX_RGBA8_SNORM                   = 0x8F97,
        KTX_R16_SNORM                     = 0x8F98,
        KTX_RG16_SNORM                    = 0x8F99,
        KTX_RGB16_SNORM                   = 0x8F9A,
        KTX_RGBA16_SNORM                  = 0x8F9B,

        KTX_R3_G3_B2                      = 0x2A10,
        KTX_RGB4                          = 0x804F,
        KTX_RGB5                          = 0x8050,
        KTX_RGB8                          = 0x8051,
        KTX_RGB10                         = 0x8052,
        KTX_RGB12                         = 0x8053,
        KTX_RGB16                         = 0x8054,
        KTX_RGBA2                         = 0x8055,
        KTX_RGBA4                         = 0x8056,
        KTX_RGB5_A1                       = 0x8057,
        KTX_RGBA8                         = 0x8058,
        KTX_RGB10_A2                      = 0x8059,
        KTX_RGBA12                        = 0x805A,
        KTX_RGBA16                        = 0x805B,

        KTX_SRGB                          = 0x8C40,
        KTX_SRGB8                         = 0x8C41,
        KTX_SRGB_ALPHA                    = 0x8C42,
        KTX_SRGB8_ALPHA8                  = 0x8C43,
        KTX_COMPRESSED_SRGB               = 0x8C48,
        KTX_COMPRESSED_SRGB_ALPHA         = 0x8C49,
        KTX_COMPRESSED_RED                = 0x8225,
        KTX_COMPRESSED_RG                 = 0x8226,
        KTX_RGBA32F                       = 0x8814,
        KTX_RGB32F                        = 0x8815,
        KTX_RGBA16F                       = 0x881A,
        KTX_RGB16F                        = 0x881B,

        KTX_RGBA32UI                      = 0x8D70,
        KTX_RGB32UI                       = 0x8D71,
        KTX_RGBA16UI                      = 0x8D76,
        KTX_RGB16UI                       = 0x8D77,
        KTX_RGBA8UI                       = 0x8D7C,
        KTX_RGB8UI                        = 0x8D7D,
        KTX_RGBA32I                       = 0x8D82,
        KTX_RGB32I                        = 0x8D83,
        KTX_RGBA16I                       = 0x8D88,
        KTX_RGB16I                        = 0x8D89,
        KTX_RGBA8I                        = 0x8D8E,
        KTX_RGB8I                         = 0x8D8F,
        KTX_RGB565                        = 0x8D62,
#endif
    };

#if 0
    enum : u32
    {
        KTX_COMPRESSED_RGB                            = 0x84ED,
        KTX_COMPRESSED_RGBA                           = 0x84EE,

        KTX_COMPRESSED_RED_RGTC1                      = 0x8DBB,
        KTX_COMPRESSED_SIGNED_RED_RGTC1               = 0x8DBC,
        KTX_COMPRESSED_RG_RGTC2                       = 0x8DBD,
        KTX_COMPRESSED_SIGNED_RG_RGTC2                = 0x8DBE,

        KTX_COMPRESSED_RGBA_BPTC_UNORM                = 0x8E8C,
        KTX_COMPRESSED_SRGB_ALPHA_BPTC_UNORM          = 0x8E8D,
        KTX_COMPRESSED_RGB_BPTC_SIGNED_FLOAT          = 0x8E8E,
        KTX_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT        = 0x8E8F,

        KTX_COMPRESSED_RGB8_ETC2                      = 0x9274,
        KTX_COMPRESSED_SRGB8_ETC2                     = 0x9275,
        KTX_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2  = 0x9276,
        KTX_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2 = 0x9277,
        KTX_COMPRESSED_RGBA8_ETC2_EAC                 = 0x9278,
        KTX_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC          = 0x9279,
        KTX_COMPRESSED_R11_EAC                        = 0x9270,
        KTX_COMPRESSED_SIGNED_R11_EAC                 = 0x9271,
        KTX_COMPRESSED_RG11_EAC                       = 0x9272,
        KTX_COMPRESSED_SIGNED_RG11_EAC                = 0x9273,

        KTX_COMPRESSED_RGBA_ASTC_4x4_KHR              = 0x93B0,
        KTX_COMPRESSED_RGBA_ASTC_5x4_KHR              = 0x93B1,
        KTX_COMPRESSED_RGBA_ASTC_5x5_KHR              = 0x93B2,
        KTX_COMPRESSED_RGBA_ASTC_6x5_KHR              = 0x93B3,
        KTX_COMPRESSED_RGBA_ASTC_6x6_KHR              = 0x93B4,
        KTX_COMPRESSED_RGBA_ASTC_8x5_KHR              = 0x93B5,
        KTX_COMPRESSED_RGBA_ASTC_8x6_KHR              = 0x93B6,
        KTX_COMPRESSED_RGBA_ASTC_8x8_KHR              = 0x93B7,
        KTX_COMPRESSED_RGBA_ASTC_10x5_KHR             = 0x93B8,
        KTX_COMPRESSED_RGBA_ASTC_10x6_KHR             = 0x93B9,
        KTX_COMPRESSED_RGBA_ASTC_10x8_KHR             = 0x93BA,
        KTX_COMPRESSED_RGBA_ASTC_10x10_KHR            = 0x93BB,
        KTX_COMPRESSED_RGBA_ASTC_12x10_KHR            = 0x93BC,
        KTX_COMPRESSED_RGBA_ASTC_12x12_KHR            = 0x93BD,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR      = 0x93D0,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_5x4_KHR      = 0x93D1,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_5x5_KHR      = 0x93D2,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_6x5_KHR      = 0x93D3,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_6x6_KHR      = 0x93D4,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_8x5_KHR      = 0x93D5,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_8x6_KHR      = 0x93D6,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_8x8_KHR      = 0x93D7,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_10x5_KHR     = 0x93D8,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_10x6_KHR     = 0x93D9,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_10x8_KHR     = 0x93DA,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_10x10_KHR    = 0x93DB,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_12x10_KHR    = 0x93DC,
        KTX_COMPRESSED_SRGB8_ALPHA8_ASTC_12x12_KHR    = 0x93DD,

        KTX_COMPRESSED_RGB_S3TC_DXT1_EXT              = 0x83F0,
        KTX_COMPRESSED_RGBA_S3TC_DXT1_EXT             = 0x83F1,
        KTX_COMPRESSED_RGBA_S3TC_DXT3_EXT             = 0x83F2,
        KTX_COMPRESSED_RGBA_S3TC_DXT5_EXT             = 0x83F3,
    };
#endif

    u32 ktx_astc_compression(u32 compression)
    {
        // This function forces all sRGB and UNORM astc formats to FLOAT HDR.
        //
        // The reason is a very sad story: .ktx format (1.0) uses OpenGL enumerations for the
        // compressed formats and OpenGL only recognizes Linear (UNORM) and non-linear (sRGB).
        // The distinction is made when texture is created; GL_RGBA is LDR and RGBA16F is HDR.
        //
        // This means we cannot know if the block data in .ktx file is LDR or HDR, but HDR data
        // cannot be decompressed by LDR mode so we must force the mode to HDR that works even for LDR data.
        // The downside is that when the hardware cannot decompress HDR the block data it is unusable.
        //
        // We can use the mango decoder to get the RGBA HDR data into a surface and not use hw decoder.
        // The best practise is to use .ktx2 container which can indicate the exact encoding used.

        switch (compression)
        {
            case TextureCompression::ASTC_UNORM_4x4:
            case TextureCompression::ASTC_SRGB_4x4:
                compression = TextureCompression::ASTC_FLOAT_4x4;
                break;

            case TextureCompression::ASTC_UNORM_5x4:
            case TextureCompression::ASTC_SRGB_5x4:
                compression = TextureCompression::ASTC_FLOAT_5x4;
                break;

            case TextureCompression::ASTC_UNORM_5x5:
            case TextureCompression::ASTC_SRGB_5x5:
                compression = TextureCompression::ASTC_FLOAT_5x5;
                break;

            case TextureCompression::ASTC_UNORM_6x5:
            case TextureCompression::ASTC_SRGB_6x5:
                compression = TextureCompression::ASTC_FLOAT_6x5;
                break;

            case TextureCompression::ASTC_UNORM_6x6:
            case TextureCompression::ASTC_SRGB_6x6:
                compression = TextureCompression::ASTC_FLOAT_6x6;
                break;

            case TextureCompression::ASTC_UNORM_8x5:
            case TextureCompression::ASTC_SRGB_8x5:
                compression = TextureCompression::ASTC_FLOAT_8x5;
                break;

            case TextureCompression::ASTC_UNORM_8x6:
            case TextureCompression::ASTC_SRGB_8x6:
                compression = TextureCompression::ASTC_FLOAT_8x6;
                break;

            case TextureCompression::ASTC_UNORM_8x8:
            case TextureCompression::ASTC_SRGB_8x8:
                compression = TextureCompression::ASTC_FLOAT_8x8;
                break;

            case TextureCompression::ASTC_UNORM_10x5:
            case TextureCompression::ASTC_SRGB_10x5:
                compression = TextureCompression::ASTC_FLOAT_10x5;
                break;

            case TextureCompression::ASTC_UNORM_10x6:
            case TextureCompression::ASTC_SRGB_10x6:
                compression = TextureCompression::ASTC_FLOAT_10x6;
                break;

            case TextureCompression::ASTC_UNORM_10x8:
            case TextureCompression::ASTC_SRGB_10x8:
                compression = TextureCompression::ASTC_FLOAT_10x8;
                break;

            case TextureCompression::ASTC_UNORM_10x10:
            case TextureCompression::ASTC_SRGB_10x10:
                compression = TextureCompression::ASTC_FLOAT_10x10;
                break;

            case TextureCompression::ASTC_UNORM_12x10:
            case TextureCompression::ASTC_SRGB_12x10:
                compression = TextureCompression::ASTC_FLOAT_12x10;
                break;

            case TextureCompression::ASTC_UNORM_12x12:
            case TextureCompression::ASTC_SRGB_12x12:
                compression = TextureCompression::ASTC_FLOAT_12x12;
                break;
        }

        return compression;
    }

    bool resolve_format(Format& format, u32& compression, u32 gltype, u32 glformat)
    {
        Format::Type type = Format::NONE;
        Format::Order order = Format::RGBA;
        int components = 0;
        bool valid = true;

        switch (glformat)
        {
            case KTX_LUMINANCE:
            case KTX_LUMINANCE_ALPHA:
                type = Format::UNORM;
                components = glformat == KTX_LUMINANCE ? 1 : 2;
                break;
            case KTX_RED:
                type = Format::UNORM;
                order = Format::R;
                components = 1;
                break;
            case KTX_GREEN:
                type = Format::UNORM;
                order = Format::G;
                components = 1;
                break;
            case KTX_BLUE:
                type = Format::UNORM;
                order = Format::B;
                components = 1;
                break;
            case KTX_RG:
                type = Format::UNORM;
                order = Format::RG;
                components = 2;
                break;
            case KTX_RGB:
                type = Format::UNORM;
                order = Format::RGB;
                components = 3;
                break;
            case KTX_BGR:
                type = Format::UNORM;
                order = Format::BGR;
                components = 3;
                break;
            case KTX_RGBA:
                type = Format::UNORM;
                order = Format::RGBA;
                components = 4;
                break;
            case KTX_BGRA:
                type = Format::UNORM;
                order = Format::BGRA;
                components = 4;
                break;

            case KTX_RED_INTEGER:
                type = Format::UINT;
                order = Format::R;
                components = 1;
                break;
            case KTX_GREEN_INTEGER:
                type = Format::UINT;
                order = Format::G;
                components = 1;
                break;
            case KTX_BLUE_INTEGER:
                type = Format::UINT;
                order = Format::B;
                components = 1;
                break;
            case KTX_RG_INTEGER:
                type = Format::UINT;
                order = Format::RG;
                components = 2;
                break;
            case KTX_RGB_INTEGER:
                type = Format::UINT;
                order = Format::RGB;
                components = 3;
                break;
            case KTX_BGR_INTEGER:
                type = Format::UINT;
                order = Format::BGR;
                components = 3;
                break;
            case KTX_RGBA_INTEGER:
                type = Format::UINT;
                order = Format::RGBA;
                components = 4;
                break;
            case KTX_BGRA_INTEGER:
                type = Format::UINT;
                order = Format::BGRA;
                components = 4;
                break;

            default:
                valid = false;
                break;
        }

        int size = 0;

        switch (gltype)
        {
            case KTX_BYTE:
                size = 8;
                if (type == Format::UNORM) type = Format::SNORM;
                if (type == Format::UINT) type = Format::SINT;
                break;
            case KTX_UNSIGNED_BYTE:
                size = 8;
                break;
            case KTX_SHORT:
                size = 16;
                if (type == Format::UNORM) type = Format::SNORM;
                if (type == Format::UINT) type = Format::SINT;
                break;
            case KTX_UNSIGNED_SHORT:
                size = 16;
                break;
            case KTX_INT:
                size = 32;
                if (type == Format::UNORM) type = Format::SNORM;
                if (type == Format::UINT) type = Format::SINT;
                break;
            case KTX_UNSIGNED_INT:
                size = 32;
                break;
            case KTX_FLOAT:
                size = 32;
                type = Format::FLOAT32;
                break;
            case KTX_HALF_FLOAT:
                size = 16;
                type = Format::FLOAT16;
                break;

            case KTX_UNSIGNED_BYTE_3_3_2:
                format = Format(8,  Format::UNORM, Format::BGR, 2, 3, 3, 0);
                return true;
            case KTX_UNSIGNED_BYTE_2_3_3_REV:
                format = Format(8,  Format::UNORM, Format::RGB, 3, 3, 2, 0);
                return true;
            case KTX_UNSIGNED_SHORT_5_6_5:
                format = Format(16, Format::UNORM, Format::BGR, 5, 6, 5, 0);
                return true;
            case KTX_UNSIGNED_SHORT_5_6_5_REV:
                format = Format(16, Format::UNORM, Format::RGB, 5, 6, 5, 0);
                return true;

            case KTX_UNSIGNED_SHORT_4_4_4_4:
                if (order == Format::RGBA)
                    format = Format(16, Format::UNORM, Format::ABGR, 4, 4, 4, 4);
                else
                    format = Format(16, Format::UNORM, Format::ARGB, 4, 4, 4, 4);
                return true;
            case KTX_UNSIGNED_SHORT_4_4_4_4_REV:
                if (order == Format::RGBA)
                    format = Format(16, Format::UNORM, Format::RGBA, 4, 4, 4, 4);
                else
                    format = Format(16, Format::UNORM, Format::BGRA, 4, 4, 4, 4);
                return true;
            case KTX_UNSIGNED_SHORT_5_5_5_1:
                if (order == Format::RGBA)
                    format = Format(16, Format::UNORM, Format::ABGR, 1, 5, 5, 5);
                else
                    format = Format(16, Format::UNORM, Format::ARGB, 1, 5, 5, 5);
                return true;
            case KTX_UNSIGNED_SHORT_1_5_5_5_REV:
                if (order == Format::RGBA)
                    format = Format(16, Format::UNORM, Format::RGBA, 5, 5, 5, 1);
                else
                    format = Format(16, Format::UNORM, Format::BGRA, 5, 5, 5, 1);
                return true;
            case KTX_UNSIGNED_INT_8_8_8_8:
                if (order == Format::RGBA)
                    format = Format(32, Format::UNORM, Format::ABGR, 8, 8, 8, 8);
                else
                    format = Format(32, Format::UNORM, Format::ARGB, 8, 8, 8, 8);
                return true;
            case KTX_UNSIGNED_INT_8_8_8_8_REV:
                if (order == Format::RGBA)
                    format = Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
                else
                    format = Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8);
                return true;
            case KTX_UNSIGNED_INT_10_10_10_2:
                if (order == Format::RGBA)
                    format = Format(32, Format::UNORM, Format::ABGR, 2, 10, 10, 10);
                else
                    format = Format(32, Format::UNORM, Format::ARGB, 2, 10, 10, 10);
                return true;
            case KTX_UNSIGNED_INT_2_10_10_10_REV:
                if (order == Format::RGBA)
                    format = Format(32, Format::UNORM, Format::RGBA, 10, 10, 10, 2);
                else
                    format = Format(32, Format::UNORM, Format::BGRA, 10, 10, 10, 2);
                return true;

            case KTX_R11F_G11F_B10F:
                compression = TextureCompression::R11F_G11F_B10F;
                return true;
            case KTX_UNSIGNED_INT_10F_11F_11F_REV:
                compression = TextureCompression::R10F_G11F_B11F;
                return true;
            case KTX_RGB9_E5:
                compression = TextureCompression::RGB9_E5;
                return true;
            case KTX_UNSIGNED_INT_5_9_9_9_REV:
                if (order == Format::RGBA)
                    format = Format(16, Format::UNORM, Format::RGBA, 9, 9, 9, 5);
                else
                    format = Format(16, Format::UNORM, Format::BGRA, 9, 9, 9, 5);
                return true;

            case KTX_INT_2_10_10_10_REV:
                if (order == Format::RGBA)
                    format = Format(32, Format::SNORM, Format::RGBA, 10, 10, 10, 2);
                else
                    format = Format(32, Format::SNORM, Format::BGRA, 10, 10, 10, 2);
                return true;
        }

        if (!valid || !size)
            return false;

        if (glformat == KTX_LUMINANCE || glformat == KTX_LUMINANCE_ALPHA)
        {
            // Both sized and unsized internal formats use the same pixel layout.
            format = LuminanceFormat(components * size, type, size, components == 2 ? size : 0);
        }
        else
        {
            int bits = components * size;
            int s[4] = { 0 };
            for (int i = 0; i < components; ++i)
            {
                s[i] = size;
            }
            format = Format(bits, type, order, s[0], s[1], s[2], s[3]);
        }

        return true;
    }

    // ----------------------------------------------------------------------------
    // header
    // ----------------------------------------------------------------------------

    static constexpr int KTX_HEADER_SIZE = 64;

    struct HeaderKTX
    {
        u8 reserved_identifier[12];
        u32 endianness;
        u32 glType;
        u32 glTypeSize;
        u32 glFormat;
        u32 glInternalFormat;
        u32 glBaseInternalFormat;
        u32 pixelWidth;
        u32 pixelHeight;
        u32 pixelDepth;
        u32 numberOfArrayElements;
        u32 numberOfFaces;
        u32 numberOfMipmapLevels;
        u32 bytesOfKeyValueData;

        ImageHeader header;

        HeaderKTX(ConstMemory memory)
        {
            const u8 ktxIdentifier[] =
            {
                0xab, 0x4b, 0x54, 0x58, 0x20, 0x31,
                0x31, 0xbb, 0x0d, 0x0a, 0x1a, 0x0a
            };

            if (std::memcmp(ktxIdentifier, memory.address, sizeof(ktxIdentifier)))
            {
                header.setError("[ImageDecoder.KTX] Incorrect identifier.");
                return;
            }

            const u8* ptr = memory.address + sizeof(ktxIdentifier);

            endianness = u32_mask(ptr[0], ptr[1], ptr[2], ptr[3]);
            ptr += 4;

            if (endianness == 0x04030201)
            {
                // same endianness
                ConstPointer p = ptr;

                glType = p.read32();
                glTypeSize = p.read32();
                glFormat = p.read32();
                glInternalFormat = p.read32();
                glBaseInternalFormat = p.read32();
                pixelWidth = p.read32();
                pixelHeight = p.read32();
                pixelDepth = p.read32();
                numberOfArrayElements = p.read32();
                numberOfFaces = p.read32();
                numberOfMipmapLevels = p.read32();
                bytesOfKeyValueData = p.read32();

                ptr = p;
            }
            else if (endianness != 0x01020304)
            {
                // different endianness
                SwapEndianConstPointer p = ptr;

                glType = p.read32();
                glTypeSize = p.read32();
                glFormat = p.read32();
                glInternalFormat = p.read32();
                glBaseInternalFormat = p.read32();
                pixelWidth = p.read32();
                pixelHeight = p.read32();
                pixelDepth = p.read32();
                numberOfArrayElements = p.read32();
                numberOfFaces = p.read32();
                numberOfMipmapLevels = p.read32();
                bytesOfKeyValueData = p.read32();

                ptr = p;
            }
            else
            {
                header.setError("[ImageDecoder.KTX] Incorrect endianness.");
                return;
            }

            printLine(Print::Debug, "endianness: {:#x}", endianness);
            printLine(Print::Debug, "glType: {:#x}", glType);
            printLine(Print::Debug, "glTypeSize: {:#x}", glTypeSize);
            printLine(Print::Debug, "glFormat: {:#x}", glFormat);
            printLine(Print::Debug, "glInternalFormat: {:#x}", glInternalFormat);
            printLine(Print::Debug, "glBaseInternalFormat: {:#x}", glBaseInternalFormat);
            printLine(Print::Debug, "pixelWidth: {}", pixelWidth);
            printLine(Print::Debug, "pixelHeight: {}", pixelHeight);
            printLine(Print::Debug, "pixelDepth: {}", pixelDepth);
            printLine(Print::Debug, "numberOfArrayElements: {}", numberOfArrayElements);
            printLine(Print::Debug, "numberOfFaces: {}", numberOfFaces);
            printLine(Print::Debug, "numberOfMipmapLevels: {}", numberOfMipmapLevels);
            printLine(Print::Debug, "bytesOfKeyValueData: {}", bytesOfKeyValueData);

            // This is the raw metadata storage if find ktx file that uses it
            ConstMemory metadata(ptr, bytesOfKeyValueData);
            MANGO_UNREFERENCED(metadata);

            if (numberOfFaces != 1 && numberOfFaces != 6)
            {
                header.setError("[ImageDecoder.KTX] Incorrect number of faces.");
                return;
            }

            if (numberOfArrayElements != 0)
            {
                header.setError("[ImageDecoder.KTX] Incorrect number of array elements (not supported).");
                return;
            }

            if (!pixelWidth || !pixelHeight ||
                !isValidImageDecodeDimensions(int(pixelWidth), int(pixelHeight)))
            {
                header.setError("[ImageDecoder.KTX] Invalid dimensions ({} x {}).", pixelWidth, pixelHeight);
                return;
            }

            if (memory.size < KTX_HEADER_SIZE + bytesOfKeyValueData)
            {
                header.setError("[ImageDecoder.KTX] Truncated key/value data.");
                return;
            }

            numberOfMipmapLevels = std::max(1U, numberOfMipmapLevels);

            Format format;
            u32 compression = opengl::getTextureCompression(glInternalFormat);
            compression = ktx_astc_compression(compression);

            if (compression)
            {
                TextureCompression info(compression);
                format = info.format;
                header.linear = info.isLinear();
                header.color.transfer = header.linear ? TransferFunction::Linear : TransferFunction::sRGB;
            }
            else
            {
                bool valid = resolve_format(format, compression, glType, glFormat);
                if (!valid)
                {
                    header.setError("[ImageDecoder.KTX] Incorrect format.");
                }
            }

            header.width   = pixelWidth;
            header.height  = pixelHeight;
            header.depth   = 0;
            header.levels  = numberOfMipmapLevels;
            header.faces   = numberOfFaces;
            header.format  = format;
            header.compression = compression;
        }

        ~HeaderKTX()
        {
        }

        u32 read32ktx(const u8* p) const
        {
            u32 value = uload32(p);
            if (endianness != 0x04030201)
            {
                value = byteswap(value);
            }
            return value;
        }

        ConstMemory getMemory(ConstMemory memory, int level, int depth, int face) const
        {
            const u8* address = memory.address;
            const u8* const end = memory.end();
            address += KTX_HEADER_SIZE + bytesOfKeyValueData;

            const int maxLevel = int(numberOfMipmapLevels);
            const int maxFace = int(numberOfFaces);
            const int maxDepth = std::max(1, int(pixelDepth));

            ConstMemory data;

            for (int iLevel = 0; iLevel < maxLevel; ++iLevel)
            {
                if (address + 4 > end)
                {
                    return ConstMemory();
                }

                const int imageSize = read32ktx(address);
                const int imageSizeRounded = (imageSize + 3) & ~3;
                address += 4;

                if (imageSize < 0 || imageSizeRounded < 0 || address + imageSizeRounded > end)
                {
                    return ConstMemory();
                }

                for (int iFace = 0; iFace < maxFace; ++iFace)
                {
                    const size_t faceSize = size_t(imageSizeRounded);
                    const size_t sliceSize = faceSize / maxDepth;

                    if (iLevel == level && iFace == face && depth >= 0 && depth < maxDepth)
                    {
                        if (address + depth * sliceSize + sliceSize > end)
                        {
                            return ConstMemory();
                        }
                        data = ConstMemory(address + depth * sliceSize, sliceSize);
                    }

                    address += faceSize;
                }
            }

            return data;
        }
    };

    // ------------------------------------------------------------
    // ImageDecoder
    // ------------------------------------------------------------

    struct Interface : ImageDecodeInterface
    {
        ConstMemory m_memory;
        HeaderKTX m_ktx_header;

        Interface(ConstMemory memory)
            : m_memory(memory)
            , m_ktx_header(memory)
        {
            header = m_ktx_header.header;
        }

        ~Interface()
        {
        }

        void populateInspect(ImageInspect& report) const override
        {
            const bool block_compressed = header.compression != TextureCompression::NONE;
            report.lossless = block_compressed ? InspectTriState::No : InspectTriState::Yes;
            report.progressive = InspectTriState::No;
            report.tiling.tiled = block_compressed ? InspectTriState::Yes : InspectTriState::No;
            if (block_compressed)
            {
                TextureCompression info(header.compression);
                report.tiling.width = info.width;
                report.tiling.height = info.height;
                report.encoding = "block compressed";
            }
            else
            {
                report.encoding = "uncompressed";
            }
            report.alpha = header.format.size.a > 0;

            if (header.compression == TextureCompression::BC6H_UF16 ||
                header.compression == TextureCompression::BC6H_SF16 ||
                header.compression == TextureCompression::BPTC_RGB_UNSIGNED_FLOAT ||
                header.compression == TextureCompression::BPTC_RGB_SIGNED_FLOAT)
            {
                report.encoding = "BC6H HDR";
            }

            syncHdrInspectFromHeader(report);
        }

        ConstMemory memory(int level, int depth, int face) override
        {
            ConstMemory data = m_ktx_header.getMemory(m_memory, level, depth, face);
            return data;
        }

        ImageDecodeStatus decode(const Surface& dest, const ImageDecodeOptions& options, int level, int depth, int face) override
        {
            MANGO_UNREFERENCED(options);

            ImageDecodeStatus status;

            if (!header.success)
            {
                status.setError(header.info);
                return status;
            }

            ConstMemory data = m_ktx_header.getMemory(m_memory, level, depth, face);

            Format format = header.format;
            TextureCompression info = header.compression;

            if (info.compression != TextureCompression::NONE)
            {
                TextureCompression::Status cs = info.decompress(dest, data);

                status.info = cs.info;
                status.success = cs.success;
                status.direct = cs.direct;
            }
            else if (format != Format())
            {
                int width = std::max(1U, m_ktx_header.pixelWidth >> level);
                int height = std::max(1U, m_ktx_header.pixelHeight >> level);
                size_t stride = width * format.bytes();

                // KTX format stores data with GL_UNPACK_ALIGNMENT of 4
                stride = (stride + 3) & ~3;

                if (!data.address || stride > data.size / size_t(height))
                {
                    status.setError("[ImageDecoder.KTX] Truncated image data.");
                    return status;
                }

                Surface source(width, height, format, stride, data.address);
                dest.blit(0, 0, source);
            }
            else
            {
                status.setError("[ImageDecoder.KTX] Incorrect format.");
            }

            return status;
        }
    };

    ImageDecodeInterface* createInterface(ConstMemory memory)
    {
        ImageDecodeInterface* x = new Interface(memory);
        return x;
    }

} // namespace

namespace mango::image
{

    void registerImageCodecKTX()
    {
        registerImageDecoder(createInterface, ".ktx");
    }

} // namespace mango::image
