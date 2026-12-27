/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cmath>
#include <mango/core/pointer.hpp>
#include <mango/core/system.hpp>
#include <mango/core/buffer.hpp>
#include <mango/core/compress.hpp>
#include <mango/image/image.hpp>
#include <mango/image/compression.hpp>

#include <map>
#include <cstring>
#include "../../external/basisu/transcoder/basisu_transcoder.h"

// GPU upload path: ImageDecoder::memory(level, depth, face, options)
//   - options.compression == NONE: native level texels (BC/ASTC/UASTC, HDR BC6H, …) after
//     Zstd/Zlib supercompression; UASTC returns ASTC 4x4 block data without expanding.
//   - Basis ETC1S / UASTC: options.compression selects an OSS basisu transcode target from
//     ImageHeader::supercompression (BC7, ETC2, …). ETC1S has no native GPU payload.
// decode() to Surface remains CPU convenience (RGBA32 / decompress). Gated by IMAGE_FORMAT_KTX2.

namespace
{
    using namespace mango;
    using namespace mango::image;
    using namespace mango::vulkan;

    // ------------------------------------------------------------
    // Khronos Basic Data Format Descriptor Block
    // ------------------------------------------------------------

    // https://www.khronos.org/registry/DataFormat/specs/1.3/dataformat.1.3.html#_anchor_id_basicdescriptor_xreflabel_basicdescriptor_khronos_basic_data_format_descriptor_block

    // Vendor ids
    enum : u32
    {
        KHR_DF_VENDORID_KHRONOS = 0U,
    };

    // Descriptor types
    enum : u32
    {
        KHR_DF_KHR_DESCRIPTORTYPE_BASICFORMAT = 0U,
    };

    enum : u8
    {
        KHR_DF_MODEL_UNSPECIFIED  = 0U, // No interpretation of color channels defined
        KHR_DF_MODEL_RGBSDA       = 1U, // Color primaries (red, green, blue) + alpha, depth and stencil 
        KHR_DF_MODEL_YUVSDA       = 2U, // Color differences (Y', Cb, Cr) + alpha, depth and stencil 
        KHR_DF_MODEL_YIQSDA       = 3U, // Color differences (Y', I, Q) + alpha, depth and stencil         
        KHR_DF_MODEL_LABSDA       = 4U, // Perceptual color (CIE L*a*b*) + alpha, depth and stencil 
        KHR_DF_MODEL_CMYKA        = 5U, // Subtractive colors (cyan, magenta, yellow, black) + alpha 
        KHR_DF_MODEL_XYZW         = 6U, // Non-color coordinate data (X, Y, Z, W) 
        KHR_DF_MODEL_HSVA_ANG     = 7U, // Hue, saturation, value, hue angle on color circle, plus alpha 
        KHR_DF_MODEL_HSLA_ANG     = 8U, // Hue, saturation, lightness, hue angle on color circle, plus alpha 
        KHR_DF_MODEL_HSVA_HEX     = 7U, // Hue, saturation, value, hue on color hexagon, plus alpha 
        KHR_DF_MODEL_HSLA_HEX     = 8U, // Hue, saturation, lightness, hue on color hexagon, plus alpha 
        KHR_DF_MODEL_YCGCOA       = 9U, // Lightweight approximate color difference (luma, orange, green) 

        // Compressed formats start at 128
        KHR_DF_MODEL_DXT1A         = 128U,
        KHR_DF_MODEL_BC1A          = 128U,

        // DXT2/DXT3/BC2, with explicit 4-bit alpha
        KHR_DF_MODEL_DXT2          = 129U,
        KHR_DF_MODEL_DXT3          = 129U,
        KHR_DF_MODEL_BC2           = 129U,

        // DXT4/DXT5/BC3, with interpolated alpha
        KHR_DF_MODEL_DXT4          = 130U,
        KHR_DF_MODEL_DXT5          = 130U,
        KHR_DF_MODEL_BC3           = 130U,

        // BC4 - single channel interpolated 8-bit data
        KHR_DF_MODEL_BC4           = 131U,

        // BC5 - two channel interpolated 8-bit data
        KHR_DF_MODEL_BC5           = 132U,

        // BC6H - DX11 format for 16-bit float channels
        KHR_DF_MODEL_BC6H          = 133U,

        // BC7 - DX11 format
        KHR_DF_MODEL_BC7           = 134U,

        // Mobile compressed formats
        KHR_DF_MODEL_ETC1          = 160U,
        KHR_DF_MODEL_ETC2          = 161U,
        KHR_DF_MODEL_ASTC          = 162U,
        KHR_DF_MODEL_ETC1S         = 163U, // Basis Universal ETC1S Format
        KHR_DF_MODEL_PVRTC         = 164U,
        KHR_DF_MODEL_PVRTC2        = 165U,
        KDF_DF_MODEL_UASTC         = 166U, // Basis Universal UASTC LDR 4x4
        KDF_DF_MODEL_UASTC_HDR_4X4 = 167U, // Basis Universal UASTC HDR 4x4 (FastHDR)
        KDF_DF_MODEL_UASTC_HDR_6X6I = 168U, // UASTC HDR 6x6 intermediate (KTX2 supercompression scheme 4)
    };

    enum : u8
    {
        // Unspecified format with nominal channel numbering
        KHR_DF_CHANNEL_UNSPECIFIED_0  = 0U,
        KHR_DF_CHANNEL_UNSPECIFIED_1  = 1U,
        KHR_DF_CHANNEL_UNSPECIFIED_2  = 2U,
        KHR_DF_CHANNEL_UNSPECIFIED_3  = 3U,
        KHR_DF_CHANNEL_UNSPECIFIED_4  = 4U,
        KHR_DF_CHANNEL_UNSPECIFIED_5  = 5U,
        KHR_DF_CHANNEL_UNSPECIFIED_6  = 6U,
        KHR_DF_CHANNEL_UNSPECIFIED_7  = 7U,
        KHR_DF_CHANNEL_UNSPECIFIED_8  = 8U,
        KHR_DF_CHANNEL_UNSPECIFIED_9  = 9U,
        KHR_DF_CHANNEL_UNSPECIFIED_10 = 10U,
        KHR_DF_CHANNEL_UNSPECIFIED_11 = 11U,
        KHR_DF_CHANNEL_UNSPECIFIED_12 = 12U,
        KHR_DF_CHANNEL_UNSPECIFIED_13 = 13U,
        KHR_DF_CHANNEL_UNSPECIFIED_14 = 14U,
        KHR_DF_CHANNEL_UNSPECIFIED_15 = 15U,

        // MODEL_RGBSDA - red, green, blue, stencil, depth, alpha
        KHR_DF_CHANNEL_RGBSDA_RED     =  0U,
        KHR_DF_CHANNEL_RGBSDA_R       =  0U,
        KHR_DF_CHANNEL_RGBSDA_GREEN   =  1U,
        KHR_DF_CHANNEL_RGBSDA_G       =  1U,
        KHR_DF_CHANNEL_RGBSDA_BLUE    =  2U,
        KHR_DF_CHANNEL_RGBSDA_B       =  2U,
        KHR_DF_CHANNEL_RGBSDA_STENCIL = 13U,
        KHR_DF_CHANNEL_RGBSDA_S       = 13U,
        KHR_DF_CHANNEL_RGBSDA_DEPTH   = 14U,
        KHR_DF_CHANNEL_RGBSDA_D       = 14U,
        KHR_DF_CHANNEL_RGBSDA_ALPHA   = 15U,
        KHR_DF_CHANNEL_RGBSDA_A       = 15U,

        // MODEL_YUVSDA - luma, Cb, Cr, stencil, depth, alpha
        KHR_DF_CHANNEL_YUVSDA_Y       =  0U,
        KHR_DF_CHANNEL_YUVSDA_CB      =  1U,
        KHR_DF_CHANNEL_YUVSDA_U       =  1U,
        KHR_DF_CHANNEL_YUVSDA_CR      =  2U,
        KHR_DF_CHANNEL_YUVSDA_V       =  2U,
        KHR_DF_CHANNEL_YUVSDA_STENCIL = 13U,
        KHR_DF_CHANNEL_YUVSDA_S       = 13U,
        KHR_DF_CHANNEL_YUVSDA_DEPTH   = 14U,
        KHR_DF_CHANNEL_YUVSDA_D       = 14U,
        KHR_DF_CHANNEL_YUVSDA_ALPHA   = 15U,
        KHR_DF_CHANNEL_YUVSDA_A       = 15U,

        // MODEL_YIQSDA - luma, in-phase, quadrature, stencil, depth, alpha
        KHR_DF_CHANNEL_YIQSDA_Y       =  0U,
        KHR_DF_CHANNEL_YIQSDA_I       =  1U,
        KHR_DF_CHANNEL_YIQSDA_Q       =  2U,
        KHR_DF_CHANNEL_YIQSDA_STENCIL = 13U,
        KHR_DF_CHANNEL_YIQSDA_S       = 13U,
        KHR_DF_CHANNEL_YIQSDA_DEPTH   = 14U,
        KHR_DF_CHANNEL_YIQSDA_D       = 14U,
        KHR_DF_CHANNEL_YIQSDA_ALPHA   = 15U,
        KHR_DF_CHANNEL_YIQSDA_A       = 15U,

        // MODEL_LABSDA - CIELAB/L*a*b* luma, red-green, blue-yellow, stencil, depth, alpha
        KHR_DF_CHANNEL_LABSDA_L       =  0U,
        KHR_DF_CHANNEL_LABSDA_A       =  1U,
        KHR_DF_CHANNEL_LABSDA_B       =  2U,
        KHR_DF_CHANNEL_LABSDA_STENCIL = 13U,
        KHR_DF_CHANNEL_LABSDA_S       = 13U,
        KHR_DF_CHANNEL_LABSDA_DEPTH   = 14U,
        KHR_DF_CHANNEL_LABSDA_D       = 14U,
        KHR_DF_CHANNEL_LABSDA_ALPHA   = 15U,

        // MODEL_CMYKA - cyan, magenta, yellow, key/blacK, alpha
        KHR_DF_CHANNEL_CMYKSDA_CYAN    =  0U,
        KHR_DF_CHANNEL_CMYKSDA_C       =  0U,
        KHR_DF_CHANNEL_CMYKSDA_MAGENTA =  1U,
        KHR_DF_CHANNEL_CMYKSDA_M       =  1U,
        KHR_DF_CHANNEL_CMYKSDA_YELLOW  =  2U,
        KHR_DF_CHANNEL_CMYKSDA_Y       =  2U,
        KHR_DF_CHANNEL_CMYKSDA_KEY     =  3U,
        KHR_DF_CHANNEL_CMYKSDA_BLACK   =  3U,
        KHR_DF_CHANNEL_CMYKSDA_K       =  3U,
        KHR_DF_CHANNEL_CMYKSDA_ALPHA   = 15U,
        KHR_DF_CHANNEL_CMYKSDA_A       = 15U,

        // MODEL_XYZW - coordinates x, y, z, w
        KHR_DF_CHANNEL_XYZW_X          = 0U,
        KHR_DF_CHANNEL_XYZW_Y          = 1U,
        KHR_DF_CHANNEL_XYZW_Z          = 2U,
        KHR_DF_CHANNEL_XYZW_W          = 3U,

        // MODEL_HSVA_ANG - value (luma), saturation, hue, alpha, angular projection, conical space
        KHR_DF_CHANNEL_HSVA_ANG_VALUE      = 0U,
        KHR_DF_CHANNEL_HSVA_ANG_V          = 0U,
        KHR_DF_CHANNEL_HSVA_ANG_SATURATION = 1U,
        KHR_DF_CHANNEL_HSVA_ANG_S          = 1U,
        KHR_DF_CHANNEL_HSVA_ANG_HUE        = 2U,
        KHR_DF_CHANNEL_HSVA_ANG_H          = 2U,
        KHR_DF_CHANNEL_HSVA_ANG_ALPHA      = 15U,
        KHR_DF_CHANNEL_HSVA_ANG_A          = 15U,

        // MODEL_HSLA_ANG - lightness (luma), saturation, hue, alpha, angular projection, double conical space
        KHR_DF_CHANNEL_HSLA_ANG_LIGHTNESS  = 0U,
        KHR_DF_CHANNEL_HSLA_ANG_L          = 0U,
        KHR_DF_CHANNEL_HSLA_ANG_SATURATION = 1U,
        KHR_DF_CHANNEL_HSLA_ANG_S          = 1U,
        KHR_DF_CHANNEL_HSLA_ANG_HUE        = 2U,
        KHR_DF_CHANNEL_HSLA_ANG_H          = 2U,
        KHR_DF_CHANNEL_HSLA_ANG_ALPHA      = 15U,
        KHR_DF_CHANNEL_HSLA_ANG_A          = 15U,

        // MODEL_HSVA_HEX - value (luma), saturation, hue, alpha, hexagonal projection, conical space
        KHR_DF_CHANNEL_HSVA_HEX_VALUE      = 0U,
        KHR_DF_CHANNEL_HSVA_HEX_V          = 0U,
        KHR_DF_CHANNEL_HSVA_HEX_SATURATION = 1U,
        KHR_DF_CHANNEL_HSVA_HEX_S          = 1U,
        KHR_DF_CHANNEL_HSVA_HEX_HUE        = 2U,
        KHR_DF_CHANNEL_HSVA_HEX_H          = 2U,
        KHR_DF_CHANNEL_HSVA_HEX_ALPHA      = 15U,
        KHR_DF_CHANNEL_HSVA_HEX_A          = 15U,

        // MODEL_HSLA_HEX - lightness (luma), saturation, hue, alpha, hexagonal projection, double conical space
        KHR_DF_CHANNEL_HSLA_HEX_LIGHTNESS  = 0U,
        KHR_DF_CHANNEL_HSLA_HEX_L          = 0U,
        KHR_DF_CHANNEL_HSLA_HEX_SATURATION = 1U,
        KHR_DF_CHANNEL_HSLA_HEX_S          = 1U,
        KHR_DF_CHANNEL_HSLA_HEX_HUE        = 2U,
        KHR_DF_CHANNEL_HSLA_HEX_H          = 2U,
        KHR_DF_CHANNEL_HSLA_HEX_ALPHA      = 15U,
        KHR_DF_CHANNEL_HSLA_HEX_A          = 15U,

        // MODEL_YCGCOA - luma, green delta, orange delta, alpha
        KHR_DF_CHANNEL_YCGCOA_Y       =  0U,
        KHR_DF_CHANNEL_YCGCOA_CG      =  1U,
        KHR_DF_CHANNEL_YCGCOA_CO      =  2U,
        KHR_DF_CHANNEL_YCGCOA_ALPHA   = 15U,
        KHR_DF_CHANNEL_YCGCOA_A       = 15U,

        // MODEL_DXT1A/MODEL_BC1A
        KHR_DF_CHANNEL_DXT1A_COLOR = 0U,
        KHR_DF_CHANNEL_BC1A_COLOR  = 0U,
        KHR_DF_CHANNEL_DXT1A_ALPHAPRESENT = 1U,
        KHR_DF_CHANNEL_BC1A_ALPHAPRESENT  = 1U,

        // MODEL_DXT2/3/MODEL_BC2
        KHR_DF_CHANNEL_DXT2_COLOR =  0U,
        KHR_DF_CHANNEL_DXT3_COLOR =  0U,
        KHR_DF_CHANNEL_BC2_COLOR  =  0U,
        KHR_DF_CHANNEL_DXT2_ALPHA = 15U,
        KHR_DF_CHANNEL_DXT3_ALPHA = 15U,
        KHR_DF_CHANNEL_BC2_ALPHA  = 15U,

        // MODEL_DXT4/5/MODEL_BC3
        KHR_DF_CHANNEL_DXT4_COLOR =  0U,
        KHR_DF_CHANNEL_DXT5_COLOR =  0U,
        KHR_DF_CHANNEL_BC3_COLOR  =  0U,
        KHR_DF_CHANNEL_DXT4_ALPHA = 15U,
        KHR_DF_CHANNEL_DXT5_ALPHA = 15U,
        KHR_DF_CHANNEL_BC3_ALPHA  = 15U,

        // MODEL_BC4
        KHR_DF_CHANNEL_BC4_DATA   = 0U,

        // MODEL_BC5
        KHR_DF_CHANNEL_BC5_RED    = 0U,
        KHR_DF_CHANNEL_BC5_R      = 0U,
        KHR_DF_CHANNEL_BC5_GREEN  = 1U,
        KHR_DF_CHANNEL_BC5_G      = 1U,

        // MODEL_BC6H
        KHR_DF_CHANNEL_BC6H_COLOR = 0U,

        // MODEL_BC7
        KHR_DF_CHANNEL_BC7_DATA   = 0U,

        // MODEL_ETC1
        KHR_DF_CHANNEL_ETC1_DATA  = 0U,
        KHR_DF_CHANNEL_ETC1_COLOR = 0U,

        // MODEL_ETC2
        KHR_DF_CHANNEL_ETC2_RED   = 0U,
        KHR_DF_CHANNEL_ETC2_R     = 0U,
        KHR_DF_CHANNEL_ETC2_GREEN = 1U,
        KHR_DF_CHANNEL_ETC2_G     = 1U,
        KHR_DF_CHANNEL_ETC2_COLOR = 2U,
        KHR_DF_CHANNEL_ETC2_ALPHA = 15U,
        KHR_DF_CHANNEL_ETC2_A     = 15U,

        // MODEL_ASTC
        KHR_DF_CHANNEL_ASTC_DATA  = 0U,

        // Common channel names shared by multiple formats
        KHR_DF_CHANNEL_COMMON_LUMA    =  0U,
        KHR_DF_CHANNEL_COMMON_L       =  0U,
        KHR_DF_CHANNEL_COMMON_STENCIL = 13U,
        KHR_DF_CHANNEL_COMMON_S       = 13U,
        KHR_DF_CHANNEL_COMMON_DEPTH   = 14U,
        KHR_DF_CHANNEL_COMMON_D       = 14U,
        KHR_DF_CHANNEL_COMMON_ALPHA   = 15U,
        KHR_DF_CHANNEL_COMMON_A       = 15U,

        // Basis Universal ETC1S Format
        KHR_DF_CHANNEL_ETC1S_RGB      = 0,
        KHR_DF_CHANNEL_ETC1S_RRR      = 3,
        KHR_DF_CHANNEL_ETC1S_GGG      = 4,
        KHR_DF_CHANNEL_ETC1S_AAA      = 15,

        // Basis Universal UASTC Format
        KHR_DF_CHANNEL_UASTC_RGB      = 0,
        KHR_DF_CHANNEL_UASTC_RGBA     = 3,
        KHR_DF_CHANNEL_UASTC_RRR      = 4,
        KHR_DF_CHANNEL_UASTC_RRRG     = 5,
        KHR_DF_CHANNEL_UASTC_RG       = 6,
    };

    enum : u8
    {
        KHR_DF_PRIMARIES_UNSPECIFIED = 0U, // No color primaries defined
        KHR_DF_PRIMARIES_BT709       = 1U, // Color primaries of ITU-R BT.709 and sRGB
        KHR_DF_PRIMARIES_SRGB        = 1U, // Synonym for KHR_DF_PRIMARIES_BT709
        KHR_DF_PRIMARIES_BT601_EBU   = 2U, // Color primaries of ITU-R BT.601 (625-line EBU variant)
        KHR_DF_PRIMARIES_BT601_SMPTE = 3U, // Color primaries of ITU-R BT.601 (525-line SMPTE C variant)
        KHR_DF_PRIMARIES_BT2020      = 4U, // Color primaries of ITU-R BT.2020
        KHR_DF_PRIMARIES_CIEXYZ      = 5U, // CIE theoretical color coordinate space
        KHR_DF_PRIMARIES_ACES        = 6U, // Academy Color Encoding System primaries
    };

    enum : u8
    {
        KHR_DF_TRANSFER_UNSPECIFIED = 0U, // No transfer function defined
        KHR_DF_TRANSFER_LINEAR      = 1U, // Linear transfer function (value proportional to intensity)
        KHR_DF_TRANSFER_SRGB        = 2U, // Perceptually-linear transfer function of sRGH (~2.4)
        KHR_DF_TRANSFER_ITU         = 3U, // Perceptually-linear transfer function of ITU specifications (~1/.45)
        KHR_DF_TRANSFER_NTSC        = 4U, // Perceptually-linear gamma function of NTSC (simple 2.2 gamma)
        KHR_DF_TRANSFER_SLOG        = 5U, // Sony S-log used by Sony video cameras
        KHR_DF_TRANSFER_SLOG2       = 6U, // Sony S-log 2 used by Sony video cameras
    };

    enum : u32
    {
        KHR_DF_FLAG_ALPHA_STRAIGHT      = 0U,
        KHR_DF_FLAG_ALPHA_PREMULTIPLIED = 1U
    };

    enum : u8
    {
        KHR_DF_SAMPLE_DATATYPE_LINEAR   = 1U << 4U,
        KHR_DF_SAMPLE_DATATYPE_EXPONENT = 1U << 5U,
        KHR_DF_SAMPLE_DATATYPE_SIGNED   = 1U << 6U,
        KHR_DF_SAMPLE_DATATYPE_FLOAT    = 1U << 7U
    };

    ColorPrimaries khr_df_to_primaries(u8 value)
    {
        switch (value)
        {
            case KHR_DF_PRIMARIES_BT709:       return ColorPrimaries::BT709;
            case KHR_DF_PRIMARIES_BT601_EBU:   return ColorPrimaries::BT601_625;
            case KHR_DF_PRIMARIES_BT601_SMPTE: return ColorPrimaries::BT601_525;
            case KHR_DF_PRIMARIES_BT2020:      return ColorPrimaries::BT2020;
            case KHR_DF_PRIMARIES_CIEXYZ:      return ColorPrimaries::SMPTE428;
            case KHR_DF_PRIMARIES_ACES:        return ColorPrimaries::ACES_AP0;
            default:                           return ColorPrimaries::Unspecified;
        }
    }

    TransferFunction khr_df_to_transfer(u8 value)
    {
        switch (value)
        {
            case KHR_DF_TRANSFER_LINEAR: return TransferFunction::Linear;
            case KHR_DF_TRANSFER_SRGB:   return TransferFunction::sRGB;
            case KHR_DF_TRANSFER_ITU:    return TransferFunction::BT709;
            case KHR_DF_TRANSFER_NTSC:   return TransferFunction::Gamma22;
            default:                     return TransferFunction::Unspecified;
        }
    }

    // ------------------------------------------------------------
    // KTX2
    // ------------------------------------------------------------

    // KTX2 Format Specification:
    // https://www.khronos.org/registry/KTX/specs/2.0/ktxspec_v2.html
    // https://www.khronos.org/registry/DataFormat/specs/1.3/dataformat.1.3.html

    enum : u32
    {
        SUPERCOMPRESSION_NONE = 0,
        SUPERCOMPRESSION_BASIS_LZ = 1,
        SUPERCOMPRESSION_ZSTANDARD = 2,
        SUPERCOMPRESSION_ZLIB = 3,
        SUPERCOMPRESSION_UASTC_HDR_6x6I = 4,
    };

    constexpr size_t KTX2_IDENTIFIER_SIZE = 12;
    constexpr size_t KTX2_HEADER_SIZE = KTX2_IDENTIFIER_SIZE + 9 * 4 + 4 * 4 + 8 * 2; // identifier + fields + index
    constexpr size_t KTX2_LEVEL_INDEX_ENTRY_SIZE = 8 * 3;
    constexpr u32 KTX2_MAX_LEVEL_COUNT = 32;

    static Format rgba16fFormat()
    {
        return Format(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16);
    }

    static
    bool containsRegion(size_t memory_size, u64 offset, u64 length)
    {
        if (length > memory_size)
            return false;

        return offset <= memory_size - length;
    }

    struct VulkanFormatDesc
    {
        Format format;
        u32 compression;
        const char* name;
    };

    static
    VulkanFormatDesc g_vulkan_format_array [] =
    {
        // 0 .. 1
        { Format(), TextureCompression::NONE, "UNDEFINED" },
        { Format(8, Format::UNORM, Format::RG, 4, 4, 0, 0), TextureCompression::NONE, "R4G4_UNORM_PACK8" },

        // 2 .. 8
        { Format(16, Format::UNORM, Format::RGBA, 4, 4, 4, 4), TextureCompression::NONE, "R4G4B4A4_UNORM_PACK16" },
        { Format(16, Format::UNORM, Format::BGRA, 4, 4, 4, 4), TextureCompression::NONE, "B4G4R4A4_UNORM_PACK16" },
        { Format(16, Format::UNORM, Format::RGB, 5, 6, 5, 0), TextureCompression::NONE, "R5G6B5_UNORM_PACK16" },
        { Format(16, Format::UNORM, Format::BGR, 5, 6, 5, 0), TextureCompression::NONE, "B5G6R5_UNORM_PACK16" },
        { Format(16, Format::UNORM, Format::RGBA, 5, 5, 5, 1), TextureCompression::NONE, "R5G5B5A1_UNORM_PACK16" },
        { Format(16, Format::UNORM, Format::BGRA, 5, 5, 5, 1), TextureCompression::NONE, "B5G5R5A1_UNORM_PACK16" },
        { Format(16, Format::UNORM, Format::ARGB, 1, 5, 5, 5), TextureCompression::NONE, "A1R5G5B5_UNORM_PACK16" },

        // 9 .. 15
        { Format(8, Format::UNORM, Format::R, 8, 0, 0, 0), TextureCompression::NONE, "R8_UNORM" },
        { Format(8, Format::SNORM, Format::R, 8, 0, 0, 0), TextureCompression::NONE, "R8_SNORM" },
        { Format(8, Format::UNORM, Format::R, 8, 0, 0, 0), TextureCompression::NONE, "R8_USCALED" },
        { Format(8, Format::SNORM, Format::R, 8, 0, 0, 0), TextureCompression::NONE, "R8_SSCALED" },
        { Format(8, Format::UINT, Format::R, 8, 0, 0, 0), TextureCompression::NONE, "R8_UINT" },
        { Format(8, Format::SINT, Format::R, 8, 0, 0, 0), TextureCompression::NONE, "R8_SINT" },
        { Format(8, Format::UNORM, Format::R, 8, 0, 0, 0), TextureCompression::NONE,"R8_SRGB" },

        // 16 .. 22
        { Format(16, Format::UNORM, Format::RG, 8, 8, 0, 0), TextureCompression::NONE, "R8G8_UNORM" },
        { Format(16, Format::SNORM, Format::RG, 8, 8, 0, 0), TextureCompression::NONE, "R8G8_SNORM" },
        { Format(16, Format::UNORM, Format::RG, 8, 8, 0, 0), TextureCompression::NONE, "R8G8_USCALED" },
        { Format(16, Format::SNORM, Format::RG, 8, 8, 0, 0), TextureCompression::NONE, "R8G8_SSCALED" },
        { Format(16, Format::UINT, Format::RG, 8, 8, 0, 0), TextureCompression::NONE, "R8G8_UINT" },
        { Format(16, Format::SINT, Format::RG, 8, 8, 0, 0), TextureCompression::NONE, "R8G8_SINT" },
        { Format(16, Format::UNORM, Format::RG, 8, 8, 0, 0), TextureCompression::NONE, "R8G8_SRGB" },

        // 23 .. 29
        { Format(24, Format::UNORM, Format::RGB, 8, 8, 8, 0), TextureCompression::NONE, "R8G8B8_UNORM" },
        { Format(24, Format::SNORM, Format::RGB, 8, 8, 8, 0), TextureCompression::NONE, "R8G8B8_SNORM" },
        { Format(24, Format::UNORM, Format::RGB, 8, 8, 8, 0), TextureCompression::NONE, "R8G8B8_USCALED" },
        { Format(24, Format::SNORM, Format::RGB, 8, 8, 8, 0), TextureCompression::NONE, "R8G8B8_SSCALED" },
        { Format(24, Format::UINT, Format::RGB, 8, 8, 8, 0), TextureCompression::NONE, "R8G8B8_UINT" },
        { Format(24, Format::SINT, Format::RGB, 8, 8, 8, 0), TextureCompression::NONE, "R8G8B8_SINT" },
        { Format(24, Format::UNORM, Format::RGB, 8, 8, 8, 0), TextureCompression::NONE, "R8G8B8_SRGB" },

        // 30 .. 36
        { Format(24, Format::UNORM, Format::BGR, 8, 8, 8, 0), TextureCompression::NONE, "B8G8R8_UNORM" },
        { Format(24, Format::SNORM, Format::BGR, 8, 8, 8, 0), TextureCompression::NONE, "B8G8R8_SNORM" },
        { Format(24, Format::UNORM, Format::BGR, 8, 8, 8, 0), TextureCompression::NONE, "B8G8R8_USCALED" },
        { Format(24, Format::SNORM, Format::BGR, 8, 8, 8, 0), TextureCompression::NONE, "B8G8R8_SSCALED" },
        { Format(24, Format::UINT, Format::BGR, 8, 8, 8, 0), TextureCompression::NONE, "B8G8R8_UINT" },
        { Format(24, Format::SINT, Format::BGR, 8, 8, 8, 0), TextureCompression::NONE, "B8G8R8_SINT" },
        { Format(24, Format::UNORM, Format::BGR, 8, 8, 8, 0), TextureCompression::NONE, "B8G8R8_SRGB" },

        // 37 .. 43
        { Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8), TextureCompression::NONE, "R8G8B8A8_UNORM" },
        { Format(32, Format::SNORM, Format::RGBA, 8, 8, 8, 8), TextureCompression::NONE, "R8G8B8A8_SNORM" },
        { Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8), TextureCompression::NONE, "R8G8B8A8_USCALED" },
        { Format(32, Format::SNORM, Format::RGBA, 8, 8, 8, 8), TextureCompression::NONE, "R8G8B8A8_SSCALED" },
        { Format(32, Format::UINT, Format::RGBA, 8, 8, 8, 8), TextureCompression::NONE, "R8G8B8A8_UINT" },
        { Format(32, Format::SINT, Format::RGBA, 8, 8, 8, 8), TextureCompression::NONE, "R8G8B8A8_SINT" },
        { Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8), TextureCompression::NONE, "R8G8B8A8_SRGB" },

        // 44 .. 50
        { Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8), TextureCompression::NONE, "B8G8R8A8_UNORM" },
        { Format(32, Format::SNORM, Format::BGRA, 8, 8, 8, 8), TextureCompression::NONE, "B8G8R8A8_SNORM" },
        { Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8), TextureCompression::NONE, "B8G8R8A8_USCALED" },
        { Format(32, Format::SNORM, Format::BGRA, 8, 8, 8, 8), TextureCompression::NONE, "B8G8R8A8_SSCALED" },
        { Format(32, Format::UINT, Format::BGRA, 8, 8, 8, 8), TextureCompression::NONE, "B8G8R8A8_UINT" },
        { Format(32, Format::SINT, Format::BGRA, 8, 8, 8, 8), TextureCompression::NONE, "B8G8R8A8_SINT" },
        { Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8), TextureCompression::NONE,"B8G8R8A8_SRGB" },

        // 51 .. 57
        { Format(32, Format::UNORM, Format::ABGR, 8, 8, 8, 8), TextureCompression::NONE, "A8B8G8R8_UNORM_PACK32" },
        { Format(32, Format::SNORM, Format::ABGR, 8, 8, 8, 8), TextureCompression::NONE, "A8B8G8R8_SNORM_PACK32" },
        { Format(32, Format::UNORM, Format::ABGR, 8, 8, 8, 8), TextureCompression::NONE, "A8B8G8R8_USCALED_PACK32" },
        { Format(32, Format::SNORM, Format::ABGR, 8, 8, 8, 8), TextureCompression::NONE, "A8B8G8R8_SSCALED_PACK32" },
        { Format(32, Format::UINT, Format::ABGR, 8, 8, 8, 8), TextureCompression::NONE, "A8B8G8R8_UINT_PACK32" },
        { Format(32, Format::SINT, Format::ABGR, 8, 8, 8, 8), TextureCompression::NONE, "A8B8G8R8_SINT_PACK32" },
        { Format(32, Format::UNORM, Format::ABGR, 8, 8, 8, 8), TextureCompression::NONE, "A8B8G8R8_SRGB_PACK32" },

        // 58 .. 63
        { Format(32, Format::UNORM, Format::ARGB, 2, 10, 10, 10), TextureCompression::NONE, "A2R10G10B10_UNORM_PACK32" },
        { Format(32, Format::SNORM, Format::ARGB, 2, 10, 10, 10), TextureCompression::NONE, "A2R10G10B10_SNORM_PACK32" },
        { Format(32, Format::UNORM, Format::ARGB, 2, 10, 10, 10), TextureCompression::NONE, "A2R10G10B10_USCALED_PACK32" },
        { Format(32, Format::SNORM, Format::ARGB, 2, 10, 10, 10), TextureCompression::NONE, "A2R10G10B10_SSCALED_PACK32" },
        { Format(32, Format::UINT, Format::ARGB, 2, 10, 10, 10), TextureCompression::NONE, "A2R10G10B10_UINT_PACK32" },
        { Format(32, Format::SINT, Format::ARGB, 2, 10, 10, 10), TextureCompression::NONE, "A2R10G10B10_SINT_PACK32" },

        // 64 .. 69
        { Format(32, Format::UNORM, Format::ABGR, 2, 10, 10, 10), TextureCompression::NONE, "A2B10G10R10_UNORM_PACK32" },
        { Format(32, Format::SNORM, Format::ABGR, 2, 10, 10, 10), TextureCompression::NONE, "A2B10G10R10_SNORM_PACK32" },
        { Format(32, Format::UNORM, Format::ABGR, 2, 10, 10, 10), TextureCompression::NONE, "A2B10G10R10_USCALED_PACK32" },
        { Format(32, Format::SNORM, Format::ABGR, 2, 10, 10, 10), TextureCompression::NONE, "A2B10G10R10_SSCALED_PACK32" },
        { Format(32, Format::UINT, Format::ABGR, 2, 10, 10, 10), TextureCompression::NONE, "A2B10G10R10_UINT_PACK32" },
        { Format(32, Format::SINT, Format::ABGR, 2, 10, 10, 10), TextureCompression::NONE, "A2B10G10R10_SINT_PACK32" },

        // 70 .. 76
        { Format(16, Format::UNORM, Format::R, 16, 0, 0, 0), TextureCompression::NONE, "R16_UNORM" },
        { Format(16, Format::SNORM, Format::R, 16, 0, 0, 0), TextureCompression::NONE, "R16_SNORM" },
        { Format(16, Format::UNORM, Format::R, 16, 0, 0, 0), TextureCompression::NONE, "R16_USCALED" },
        { Format(16, Format::SNORM, Format::R, 16, 0, 0, 0), TextureCompression::NONE, "R16_SSCALED" },
        { Format(16, Format::UINT, Format::R, 16, 0, 0, 0), TextureCompression::NONE, "R16_UINT" },
        { Format(16, Format::SINT, Format::R, 16, 0, 0, 0), TextureCompression::NONE, "R16_SINT" },
        { Format(16, Format::FLOAT16, Format::R, 16, 0, 0, 0), TextureCompression::NONE, "R16_SFLOAT" },

        // 77 .. 83
        { Format(32, Format::UNORM, Format::RG, 16, 16, 0, 0), TextureCompression::NONE, "R16G16_UNORM" },
        { Format(32, Format::SNORM, Format::RG, 16, 16, 0, 0), TextureCompression::NONE, "R16G16_SNORM" },
        { Format(32, Format::UNORM, Format::RG, 16, 16, 0, 0), TextureCompression::NONE, "R16G16_USCALED" },
        { Format(32, Format::SNORM, Format::RG, 16, 16, 0, 0), TextureCompression::NONE, "R16G16_SSCALED" },
        { Format(32, Format::UINT, Format::RG, 16, 16, 0, 0), TextureCompression::NONE, "R16G16_UINT" },
        { Format(32, Format::SINT, Format::RG, 16, 16, 0, 0), TextureCompression::NONE, "R16G16_SINT" },
        { Format(32, Format::FLOAT16, Format::RG, 16, 16, 0, 0), TextureCompression::NONE, "R16G16_SFLOAT" },

        // 84 .. 90
        { Format(48, Format::UNORM, Format::RGB, 16, 16, 16, 0), TextureCompression::NONE, "R16G16B16_UNORM" },
        { Format(48, Format::SNORM, Format::RGB, 16, 16, 16, 0), TextureCompression::NONE, "R16G16B16_SNORM" },
        { Format(48, Format::UNORM, Format::RGB, 16, 16, 16, 0), TextureCompression::NONE, "R16G16B16_USCALED" },
        { Format(48, Format::SNORM, Format::RGB, 16, 16, 16, 0), TextureCompression::NONE, "R16G16B16_SSCALED" },
        { Format(48, Format::UINT, Format::RGB, 16, 16, 16, 0), TextureCompression::NONE, "R16G16B16_UINT" },
        { Format(48, Format::SINT, Format::RGB, 16, 16, 16, 0), TextureCompression::NONE, "R16G16B16_SINT" },
        { Format(48, Format::FLOAT16, Format::RGB, 16, 16, 16, 0), TextureCompression::NONE, "R16G16B16_SFLOAT" },

        // 91 .. 97
        { Format(64, Format::UNORM, Format::RGBA, 16, 16, 16, 16), TextureCompression::NONE, "R16G16B16A16_UNORM" },
        { Format(64, Format::SNORM, Format::RGBA, 16, 16, 16, 16), TextureCompression::NONE, "R16G16B16A16_SNORM" },
        { Format(64, Format::UNORM, Format::RGBA, 16, 16, 16, 16), TextureCompression::NONE, "R16G16B16A16_USCALED" },
        { Format(64, Format::SNORM, Format::RGBA, 16, 16, 16, 16), TextureCompression::NONE, "R16G16B16A16_SSCALED" },
        { Format(64, Format::UINT, Format::RGBA, 16, 16, 16, 16), TextureCompression::NONE, "R16G16B16A16_UINT" },
        { Format(64, Format::SINT, Format::RGBA, 16, 16, 16, 16), TextureCompression::NONE, "R16G16B16A16_SINT" },
        { Format(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16), TextureCompression::NONE, "R16G16B16A16_SFLOAT" },

        // 98 .. 100
        { Format(32, Format::UINT, Format::R, 32, 0, 0, 0), TextureCompression::NONE, "R32_UINT" },
        { Format(32, Format::SINT, Format::R, 32, 0, 0, 0), TextureCompression::NONE, "R32_SINT" },
        { Format(32, Format::FLOAT32, Format::R, 32, 0, 0, 0), TextureCompression::NONE, "R32_SFLOAT" },

        // 101 .. 103
        { Format(64, Format::UINT, Format::RG, 32, 32, 0, 0), TextureCompression::NONE, "R32G32_UINT" },
        { Format(64, Format::SINT, Format::RG, 32, 32, 0, 0), TextureCompression::NONE, "R32G32_SINT" },
        { Format(64, Format::FLOAT32, Format::RG, 32, 32, 0, 0), TextureCompression::NONE, "R32G32_SFLOAT" },

        // 104 .. 106
        { Format(96, Format::UINT, Format::RGB, 32, 32, 32, 0), TextureCompression::NONE, "R32G32B32_UINT" },
        { Format(96, Format::SINT, Format::RGB, 32, 32, 32, 0), TextureCompression::NONE, "R32G32B32_SINT" },
        { Format(96, Format::FLOAT32, Format::RGB, 32, 32, 32, 0), TextureCompression::NONE, "R32G32B32_SFLOAT" },

        // 107 .. 109
        { Format(128, Format::UINT, Format::RGBA, 32, 32, 32, 32), TextureCompression::NONE, "R32G32B32A32_UINT" },
        { Format(128, Format::SINT, Format::RGBA, 32, 32, 32, 32), TextureCompression::NONE, "R32G32B32A32_SINT" },
        { Format(128, Format::FLOAT32, Format::RGBA, 32, 32, 32, 32), TextureCompression::NONE, "R32G32B32A32_SFLOAT" },

        // 110 .. 112
        { Format(64, Format::UINT, Format::R, 64, 0, 0, 0), TextureCompression::NONE, "R64_UINT" },
        { Format(64, Format::SINT, Format::R, 64, 0, 0, 0), TextureCompression::NONE, "R64_SINT" },
        { Format(64, Format::FLOAT64, Format::R, 64, 0, 0, 0), TextureCompression::NONE, "R64_SFLOAT" },

        // 113 .. 115
        { Format(128, Format::UINT, Format::RG, 64, 64, 0, 0), TextureCompression::NONE, "R64G64_UINT" },
        { Format(128, Format::SINT, Format::RG, 64, 64, 0, 0), TextureCompression::NONE, "R64G64_SINT" },
        { Format(128, Format::FLOAT64, Format::RG, 64, 64, 0, 0), TextureCompression::NONE, "R64G64_SFLOAT" },

        // 116 .. 118
        { Format(192, Format::UINT, Format::RGB, 64, 64, 64, 0), TextureCompression::NONE, "R64G64B64_UINT" },
        { Format(192, Format::SINT, Format::RGB, 64, 64, 64, 0), TextureCompression::NONE, "R64G64B64_SINT" },
        { Format(192, Format::FLOAT64, Format::RGB, 64, 64, 64, 0), TextureCompression::NONE, "R64G64B64_SFLOAT" },

        // 119 .. 121
        { Format(256, Format::UINT, Format::RGBA, 64, 64, 64, 64), TextureCompression::NONE, "R64G64B64A64_UINT" },
        { Format(256, Format::SINT, Format::RGBA, 64, 64, 64, 64), TextureCompression::NONE, "R64G64B64A64_SINT" },
        { Format(256, Format::FLOAT64, Format::RGBA, 64, 64, 64, 64), TextureCompression::NONE, "R64G64B64A64_SFLOAT" },

        // 122 .. 123
        { Format(), TextureCompression::R11F_G11F_B10F, "B10G11R11_UFLOAT_PACK32" },
        { Format(), TextureCompression::RGB9_E5, "E5B9G9R9_UFLOAT_PACK32" },

         // 124 .. 130
        { Format(), TextureCompression::NONE, "D16_UNORM" },
        { Format(), TextureCompression::NONE, "X8_D24_UNORM_PACK32" },
        { Format(), TextureCompression::NONE, "D32_SFLOAT" },
        { Format(), TextureCompression::NONE, "S8_UINT" },
        { Format(), TextureCompression::NONE, "D16_UNORM_S8_UINT" },
        { Format(), TextureCompression::NONE, "D24_UNORM_S8_UINT" },
        { Format(), TextureCompression::NONE, "D32_SFLOAT_S8_UINT" },

        // 131 .. 146
        { Format(), TextureCompression::BC1_UNORM, "BC1_RGB_UNORM_BLOCK" },
        { Format(), TextureCompression::BC1_UNORM_SRGB, "BC1_RGB_SRGB_BLOCK" },
        { Format(), TextureCompression::BC1_UNORM_ALPHA, "BC1_RGBA_UNORM_BLOCK" },
        { Format(), TextureCompression::BC1_UNORM_ALPHA_SRGB, "BC1_RGBA_SRGB_BLOCK" },
        { Format(), TextureCompression::BC2_UNORM, "BC2_UNORM_BLOCK" },
        { Format(), TextureCompression::BC2_UNORM_SRGB, "BC2_SRGB_BLOCK" },
        { Format(), TextureCompression::BC3_UNORM, "BC3_UNORM_BLOCK" },
        { Format(), TextureCompression::BC3_UNORM_SRGB, "BC3_SRGB_BLOCK" },
        { Format(), TextureCompression::BC4_UNORM, "BC4_UNORM_BLOCK" },
        { Format(), TextureCompression::BC4_SNORM, "BC4_SNORM_BLOCK" },
        { Format(), TextureCompression::BC5_UNORM, "BC5_UNORM_BLOCK" },
        { Format(), TextureCompression::BC5_SNORM, "BC5_SNORM_BLOCK" },
        { Format(), TextureCompression::BC6H_UF16, "BC6H_UFLOAT_BLOCK" },
        { Format(), TextureCompression::BC6H_SF16, "BC6H_SFLOAT_BLOCK" },
        { Format(), TextureCompression::BC7_UNORM, "BC7_UNORM_BLOCK" },
        { Format(), TextureCompression::BC7_UNORM_SRGB, "BC7_SRGB_BLOCK" },

        // 147 .. 152
        { Format(), TextureCompression::ETC2_RGB, "ETC2_R8G8B8_UNORM_BLOCK" },
        { Format(), TextureCompression::ETC2_SRGB, "ETC2_R8G8B8_SRGB_BLOCK" },
        { Format(), TextureCompression::ETC2_RGB_ALPHA1, "ETC2_R8G8B8A1_UNORM_BLOCK" },
        { Format(), TextureCompression::ETC2_SRGB_ALPHA1, "ETC2_R8G8B8A1_SRGB_BLOCK" },
        { Format(), TextureCompression::ETC2_RGBA, "ETC2_R8G8B8A8_UNORM_BLOCK" },
        { Format(), TextureCompression::ETC2_SRGB_ALPHA8, "ETC2_R8G8B8A8_SRGB_BLOCK" },

        // 153 .. 156
        { Format(), TextureCompression::EAC_R11, "EAC_R11_UNORM_BLOCK" },
        { Format(), TextureCompression::EAC_SIGNED_R11, "EAC_R11_SNORM_BLOCK" },
        { Format(), TextureCompression::EAC_RG11, "EAC_R11G11_UNORM_BLOCK" },
        { Format(), TextureCompression::EAC_SIGNED_RG11, "EAC_R11G11_SNORM_BLOCK" },

        // 157 .. 184
        { Format(), TextureCompression::ASTC_UNORM_4x4, "ASTC_4x4_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_4x4, "ASTC_4x4_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_5x4, "ASTC_5x4_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_5x4, "ASTC_5x4_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_5x5, "ASTC_5x5_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_5x5, "ASTC_5x5_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_6x5, "ASTC_6x5_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_6x5, "ASTC_6x5_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_6x6, "ASTC_6x6_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_6x6, "ASTC_6x6_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_8x5, "ASTC_8x5_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_8x5, "ASTC_8x5_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_8x6, "ASTC_8x6_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_8x6, "ASTC_8x6_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_8x8, "ASTC_8x8_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_8x8, "ASTC_8x8_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_10x5, "ASTC_10x5_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_10x5, "ASTC_10x5_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_10x6, "ASTC_10x6_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_10x6, "ASTC_10x6_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_10x8, "ASTC_10x8_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_10x8, "ASTC_10x8_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_10x10, "ASTC_10x10_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_10x10, "ASTC_10x10_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_12x10, "ASTC_12x10_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_12x10, "ASTC_12x10_SRGB_BLOCK" },
        { Format(), TextureCompression::ASTC_UNORM_12x12, "ASTC_12x12_UNORM_BLOCK" },
        { Format(), TextureCompression::ASTC_SRGB_12x12, "ASTC_12x12_SRGB_BLOCK" },
    };

    static
    std::map<u32, VulkanFormatDesc> g_vulkan_format_map =
    {
        { 1000054000, { Format(), TextureCompression::PVRTC1_2BPP_UNORM_BLOCK_IMG, "PVRTC1_2BPP_UNORM_BLOCK_IMG" } },
        { 1000054001, { Format(), TextureCompression::PVRTC1_4BPP_UNORM_BLOCK_IMG, "PVRTC1_4BPP_UNORM_BLOCK_IMG" } },
        { 1000054002, { Format(), TextureCompression::PVRTC2_2BPP_UNORM_BLOCK_IMG, "PVRTC2_2BPP_UNORM_BLOCK_IMG" } },
        { 1000054003, { Format(), TextureCompression::PVRTC2_4BPP_UNORM_BLOCK_IMG, "PVRTC2_4BPP_UNORM_BLOCK_IMG" } },
        { 1000054004, { Format(), TextureCompression::PVRTC1_2BPP_SRGB_BLOCK_IMG, "PVRTC1_2BPP_SRGB_BLOCK_IMG" } },
        { 1000054005, { Format(), TextureCompression::PVRTC1_4BPP_SRGB_BLOCK_IMG, "PVRTC1_4BPP_SRGB_BLOCK_IMG" } },
        { 1000054006, { Format(), TextureCompression::PVRTC2_2BPP_SRGB_BLOCK_IMG, "PVRTC2_2BPP_SRGB_BLOCK_IMG" } },
        { 1000054007, { Format(), TextureCompression::PVRTC2_4BPP_SRGB_BLOCK_IMG, "PVRTC2_4BPP_SRGB_BLOCK_IMG" } },
        { 1000066000, { Format(), TextureCompression::ASTC_FLOAT_4x4, "ASTC_4x4_SFLOAT_BLOCK" } },
        { 1000066001, { Format(), TextureCompression::ASTC_FLOAT_5x4, "ASTC_5x4_SFLOAT_BLOCK" } },
        { 1000066002, { Format(), TextureCompression::ASTC_FLOAT_5x5, "ASTC_5x5_SFLOAT_BLOCK" } },
        { 1000066003, { Format(), TextureCompression::ASTC_FLOAT_6x5, "ASTC_6x5_SFLOAT_BLOCK" } },
        { 1000066004, { Format(), TextureCompression::ASTC_FLOAT_6x6, "ASTC_6x6_SFLOAT_BLOCK" } },
        { 1000066005, { Format(), TextureCompression::ASTC_FLOAT_8x5, "ASTC_8x5_SFLOAT_BLOCK" } },
        { 1000066006, { Format(), TextureCompression::ASTC_FLOAT_8x6, "ASTC_8x6_SFLOAT_BLOCK" } },
        { 1000066007, { Format(), TextureCompression::ASTC_FLOAT_8x8, "ASTC_8x8_SFLOAT_BLOCK" } },
        { 1000066008, { Format(), TextureCompression::ASTC_FLOAT_10x5, "ASTC_10x5_SFLOAT_BLOCK" } },
        { 1000066009, { Format(), TextureCompression::ASTC_FLOAT_10x6, "ASTC_10x6_SFLOAT_BLOCK" } },
        { 1000066010, { Format(), TextureCompression::ASTC_FLOAT_10x8, "ASTC_10x8_SFLOAT_BLOCK" } },
        { 1000066011, { Format(), TextureCompression::ASTC_FLOAT_10x10, "ASTC_10x10_SFLOAT_BLOCK" } },
        { 1000066012, { Format(), TextureCompression::ASTC_FLOAT_12x10, "ASTC_12x10_SFLOAT_BLOCK" } },
        { 1000066013, { Format(), TextureCompression::ASTC_FLOAT_12x12, "ASTC_12x12_SFLOAT_BLOCK" } },
    };

    static
    VulkanFormatDesc getFormatDesc(u32 vkformat)
    {
        VulkanFormatDesc desc;

        const u32 maxIndex = u32(std::size(g_vulkan_format_array));

        if (vkformat < maxIndex)
        {
            desc = g_vulkan_format_array[vkformat];
        }
        else
        {
            // not in the array -> check the map
            auto it = g_vulkan_format_map.find(vkformat);
            if (it != g_vulkan_format_map.end())
            {
                desc = it->second;
            }
            else
            {
                // not found -> select undefined format
                desc = g_vulkan_format_array[0];
            }
        }

        if (desc.compression != TextureCompression::NONE)
        {
            // patch preferred decoding format
            TextureCompression info(desc.compression);
            desc.format = info.format;
        }

        return desc;
    }

    static
    bool isFormatProhibited(u32 vkformat)
    {
        bool prohibited = false;
        switch (vkformat)
        {
            case FORMAT_A8B8G8R8_UNORM_PACK32:
            case FORMAT_A8B8G8R8_SNORM_PACK32:
            case FORMAT_A8B8G8R8_UINT_PACK32:
            case FORMAT_A8B8G8R8_SINT_PACK32:
            case FORMAT_A8B8G8R8_SRGB_PACK32:
            case FORMAT_R8_USCALED:
            case FORMAT_R8_SSCALED:
            case FORMAT_R8G8_USCALED:
            case FORMAT_R8G8_SSCALED:
            case FORMAT_R8G8B8_USCALED:
            case FORMAT_R8G8B8_SSCALED:
            case FORMAT_B8G8R8_USCALED:
            case FORMAT_B8G8R8_SSCALED:
            case FORMAT_R8G8B8A8_USCALED:
            case FORMAT_R8G8B8A8_SSCALED:
            case FORMAT_B8G8R8A8_USCALED:
            case FORMAT_B8G8R8A8_SSCALED:
            case FORMAT_A8B8G8R8_USCALED_PACK32:
            case FORMAT_A8B8G8R8_SSCALED_PACK32:
            case FORMAT_A2R10G10B10_USCALED_PACK32:
            case FORMAT_A2R10G10B10_SSCALED_PACK32:
            case FORMAT_A2B10G10R10_USCALED_PACK32:
            case FORMAT_A2B10G10R10_SSCALED_PACK32:
            case FORMAT_R16_USCALED:
            case FORMAT_R16_SSCALED:
            case FORMAT_R16G16_USCALED:
            case FORMAT_R16G16_SSCALED:
            case FORMAT_R16G16B16_USCALED:
            case FORMAT_R16G16B16_SSCALED:
            case FORMAT_R16G16B16A16_USCALED:
            case FORMAT_R16G16B16A16_SSCALED:
            case FORMAT_G8B8G8R8_422_UNORM:
            case FORMAT_B8G8R8G8_422_UNORM:
            case FORMAT_G8_B8_R8_3PLANE_420_UNORM:
            case FORMAT_G8_B8R8_2PLANE_420_UNORM:
            case FORMAT_G8_B8_R8_3PLANE_422_UNORM:
            case FORMAT_G8_B8R8_2PLANE_422_UNORM:
            case FORMAT_G8_B8_R8_3PLANE_444_UNORM:
            case FORMAT_R10X6_UNORM_PACK16:
            case FORMAT_R10X6G10X6_UNORM_2PACK16:
            case FORMAT_R10X6G10X6B10X6A10X6_UNORM_4PACK16:
            case FORMAT_G10X6B10X6G10X6R10X6_422_UNORM_4PACK16:
            case FORMAT_B10X6G10X6R10X6G10X6_422_UNORM_4PACK16:
            case FORMAT_G10X6_B10X6_R10X6_3PLANE_420_UNORM_3PACK16:
            case FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16:
            case FORMAT_G10X6_B10X6_R10X6_3PLANE_422_UNORM_3PACK16:
            case FORMAT_G10X6_B10X6R10X6_2PLANE_422_UNORM_3PACK16:
            case FORMAT_G10X6_B10X6_R10X6_3PLANE_444_UNORM_3PACK16:
            case FORMAT_R12X4_UNORM_PACK16:
            case FORMAT_R12X4G12X4_UNORM_2PACK16:
            case FORMAT_R12X4G12X4B12X4A12X4_UNORM_4PACK16:
            case FORMAT_G12X4B12X4G12X4R12X4_422_UNORM_4PACK16:
            case FORMAT_B12X4G12X4R12X4G12X4_422_UNORM_4PACK16:
            case FORMAT_G12X4_B12X4_R12X4_3PLANE_420_UNORM_3PACK16:
            case FORMAT_G12X4_B12X4R12X4_2PLANE_420_UNORM_3PACK16:
            case FORMAT_G12X4_B12X4_R12X4_3PLANE_422_UNORM_3PACK16:
            case FORMAT_G12X4_B12X4R12X4_2PLANE_422_UNORM_3PACK16:
            case FORMAT_G12X4_B12X4_R12X4_3PLANE_444_UNORM_3PACK16:
            case FORMAT_G16B16G16R16_422_UNORM:
            case FORMAT_B16G16R16G16_422_UNORM:
            case FORMAT_G16_B16_R16_3PLANE_420_UNORM:
            case FORMAT_G16_B16R16_2PLANE_420_UNORM:
            case FORMAT_G16_B16_R16_3PLANE_422_UNORM:
            case FORMAT_G16_B16R16_2PLANE_422_UNORM:
            case FORMAT_G16_B16_R16_3PLANE_444_UNORM:
                prohibited = true;
                break;
        }
        return prohibited;
    }

    struct HeaderKTX2
    {
        u32 vkFormat = 0;
        u32 typeSize = 0;
        u32 pixelWidth = 0;
        u32 pixelHeight = 0;
        u32 pixelDepth = 0;
        u32 layerCount = 0;
        u32 faceCount = 0;
        u32 levelCount = 0;
        u32 supercompressionScheme = 0;

        bool read(LittleEndianConstPointer p, const u8* end)
        {
            constexpr u8 identifier [] =
            {
                0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32,
                0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A
            };

            if (p + KTX2_IDENTIFIER_SIZE > end)
                return false;

            if (std::memcmp(p, identifier, sizeof(identifier)))
                return false;

            p += sizeof(identifier);

            if (p + 9 * 4 > end)
                return false;

            vkFormat = p.read32();
            typeSize = p.read32();
            pixelWidth = p.read32();
            pixelHeight = p.read32();
            pixelDepth = p.read32();
            layerCount = p.read32();
            faceCount = p.read32();
            levelCount = p.read32();
            supercompressionScheme = p.read32();

            return true;
        }
    };

    struct LevelKTX2
    {
        u64 offset;
        u64 length;
        u64 uncompressed_length;
        ConstMemory memory;
    };

    // ------------------------------------------------------------
    // Basis Universal Helper Classes
    // ------------------------------------------------------------

    struct BasisImageDesc
    {
        u32 imageFlags;
        u32 rgbSliceByteOffset;
        u32 rgbSliceByteLength;
        u32 alphaSliceByteOffset;
        u32 alphaSliceByteLength;
    };

    struct BasisLZ
    {
        u16 endpointCount;
        u16 selectorCount;
        u32 endpointsByteLength;
        u32 selectorsByteLength;
        u32 tablesByteLength;
        u32 extendedByteLength;

        const u8* imageDescData;

        const u8* endpointsData;
        const u8* selectorsData;
        const u8* tablesData;
        const u8* extendedData;

        int m_image_count = 0;

        bool read(ConstMemory memory, int imageCount)
        {
            if (imageCount <= 0 || imageCount > 4096)
                return false;

            if (memory.size < 20)
                return false;

            LittleEndianConstPointer p = memory.address;
            const u8* end = memory.end();

            endpointCount = p.read16();
            selectorCount = p.read16();
            endpointsByteLength = p.read32();
            selectorsByteLength = p.read32();
            tablesByteLength = p.read32();
            extendedByteLength = p.read32();

            printLine(Print::Debug, "");
            printLine(Print::Debug, "[BasisLZ]");
            printLine(Print::Debug, "  endpointCount: {}", endpointCount);
            printLine(Print::Debug, "  selectorCount: {}", selectorCount);
            printLine(Print::Debug, "  endpointsByteLength: {}", endpointsByteLength);
            printLine(Print::Debug, "  selectorsByteLength: {}", selectorsByteLength);
            printLine(Print::Debug, "  tablesByteLength:    {}", tablesByteLength);
            printLine(Print::Debug, "  extendedByteLength:  {}", extendedByteLength);

            const u64 image_desc_bytes = u64(imageCount) * 20;
            const u64 payload_bytes = image_desc_bytes +
                u64(endpointsByteLength) +
                u64(selectorsByteLength) +
                u64(tablesByteLength) +
                u64(extendedByteLength);

            if (payload_bytes > memory.size - 20)
                return false;

            imageDescData = p;
            p += image_desc_bytes;

            if (p + endpointsByteLength > end)
                return false;
            endpointsData = p;
            p += endpointsByteLength;

            if (p + selectorsByteLength > end)
                return false;
            selectorsData = p;
            p += selectorsByteLength;

            if (p + tablesByteLength > end)
                return false;
            tablesData = p;
            p += tablesByteLength;

            if (p + extendedByteLength > end)
                return false;
            extendedData = p;
            m_image_count = imageCount;

            return true;
        }

        bool readImageDesc(int imageIndex, BasisImageDesc& desc) const
        {
            if (imageIndex < 0 || imageIndex >= m_image_count || !imageDescData)
                return false;

            const u8* p = imageDescData + imageIndex * 20;
            const u8* end = imageDescData + m_image_count * 20;

            if (p + 20 > end)
                return false;

            LittleEndianConstPointer ptr = p;

            desc.imageFlags = ptr.read32();
            desc.rgbSliceByteOffset = ptr.read32();
            desc.rgbSliceByteLength = ptr.read32();
            desc.alphaSliceByteOffset = ptr.read32();
            desc.alphaSliceByteLength = ptr.read32();

            printLine(Print::Debug, "");
            printLine(Print::Debug, "[BasisImageDesc]");
            printLine(Print::Debug, "  rgb offset: {}, length: {}", desc.rgbSliceByteOffset, desc.rgbSliceByteLength);
            printLine(Print::Debug, "  alpha offset: {}, length: {}", desc.alphaSliceByteOffset, desc.alphaSliceByteLength);

            return true;
        }
    };

    static
    std::mutex g_basis_mutex;

    static
    void initialize_basisu_only_once()
    {
        // This should only be called once but it does have initialization
        // flag internally so we just want to make sure there are no concurrent
        // callers entering the initialization while it may be running.
        std::lock_guard guard(g_basis_mutex);
        basist::basisu_transcoder_init();
    }

    // All OSS basisu GPU block transcode targets (see transcoder_texture_format).
    // Viewers pick a format supported by their Vulkan device; BC* is the usual
    // desktop / MoltenVK subset, ETC/ASTC/PVRTC are mobile or extension-heavy.
    static constexpr u32 BASISU_GPU_TARGET_MASK =
        SUPERCOMPRESS_ETC1_RGB |
        SUPERCOMPRESS_ETC2_RGBA |
        SUPERCOMPRESS_BC1_UNORM |
        SUPERCOMPRESS_BC3_UNORM |
        SUPERCOMPRESS_BC4_UNORM |
        SUPERCOMPRESS_BC5_UNORM |
        SUPERCOMPRESS_BC7_UNORM |
        SUPERCOMPRESS_PVRTC_RGB_4BPP |
        SUPERCOMPRESS_PVRTC_RGBA_4BPP |
        SUPERCOMPRESS_ASTC_RGBA_4x4 |
        SUPERCOMPRESS_ATC_RGB |
        SUPERCOMPRESS_ATC_RGBA |
        SUPERCOMPRESS_FXT1_RGB |
        SUPERCOMPRESS_PVRTC2_RGBA_4BPP |
        SUPERCOMPRESS_EAC_R11 |
        SUPERCOMPRESS_EAC_RG11;

    static constexpr u32 BASISU_UASTC_HDR_TARGET_MASK =
        SUPERCOMPRESS_BC6H_UF16 |
        SUPERCOMPRESS_ASTC_HDR_4x4 |
        SUPERCOMPRESS_ASTC_HDR_6x6;

    static u32 supercompressFlagFromTextureCompression(u32 compression)
    {
        switch (compression)
        {
            case TextureCompression::ETC1_RGB:                    return SUPERCOMPRESS_ETC1_RGB;
            case TextureCompression::ETC2_RGBA:                   return SUPERCOMPRESS_ETC2_RGBA;
            case TextureCompression::BC1_UNORM:                   return SUPERCOMPRESS_BC1_UNORM;
            case TextureCompression::BC3_UNORM:                   return SUPERCOMPRESS_BC3_UNORM;
            case TextureCompression::BC4_UNORM:                   return SUPERCOMPRESS_BC4_UNORM;
            case TextureCompression::BC5_UNORM:                   return SUPERCOMPRESS_BC5_UNORM;
            case TextureCompression::BC7_UNORM:                   return SUPERCOMPRESS_BC7_UNORM;
            case TextureCompression::PVRTC_RGB_4BPP:              return SUPERCOMPRESS_PVRTC_RGB_4BPP;
            case TextureCompression::PVRTC_RGBA_4BPP:             return SUPERCOMPRESS_PVRTC_RGBA_4BPP;
            case TextureCompression::ASTC_UNORM_4x4:              return SUPERCOMPRESS_ASTC_RGBA_4x4;
            case TextureCompression::ATC_RGB:                     return SUPERCOMPRESS_ATC_RGB;
            case TextureCompression::ATC_RGBA_INTERPOLATED_ALPHA: return SUPERCOMPRESS_ATC_RGBA;
            case TextureCompression::FXT1_RGB:                    return SUPERCOMPRESS_FXT1_RGB;
            case TextureCompression::PVRTC2_RGBA_4BPP:            return SUPERCOMPRESS_PVRTC2_RGBA_4BPP;
            case TextureCompression::EAC_R11:                     return SUPERCOMPRESS_EAC_R11;
            case TextureCompression::EAC_RG11:                    return SUPERCOMPRESS_EAC_RG11;
            case TextureCompression::BC6H_UF16:                   return SUPERCOMPRESS_BC6H_UF16;
            case TextureCompression::ASTC_FLOAT_4x4:              return SUPERCOMPRESS_ASTC_HDR_4x4;
            case TextureCompression::ASTC_FLOAT_6x6:              return SUPERCOMPRESS_ASTC_HDR_6x6;
            default:                                              return 0;
        }
    }

    static bool basisuFormatFromTextureCompression(u32 compression, basist::transcoder_texture_format& out)
    {
        switch (compression)
        {
            case TextureCompression::ETC1_RGB:
                out = basist::transcoder_texture_format::cTFETC1_RGB;
                return true;
            case TextureCompression::ETC2_RGBA:
                out = basist::transcoder_texture_format::cTFETC2_RGBA;
                return true;
            case TextureCompression::BC1_UNORM:
                out = basist::transcoder_texture_format::cTFBC1_RGB;
                return true;
            case TextureCompression::BC3_UNORM:
                out = basist::transcoder_texture_format::cTFBC3_RGBA;
                return true;
            case TextureCompression::BC4_UNORM:
                out = basist::transcoder_texture_format::cTFBC4_R;
                return true;
            case TextureCompression::BC5_UNORM:
                out = basist::transcoder_texture_format::cTFBC5_RG;
                return true;
            case TextureCompression::BC7_UNORM:
                out = basist::transcoder_texture_format::cTFBC7_RGBA;
                return true;
            case TextureCompression::PVRTC_RGB_4BPP:
                out = basist::transcoder_texture_format::cTFPVRTC1_4_RGB;
                return true;
            case TextureCompression::PVRTC_RGBA_4BPP:
                out = basist::transcoder_texture_format::cTFPVRTC1_4_RGBA;
                return true;
            case TextureCompression::ASTC_UNORM_4x4:
                out = basist::transcoder_texture_format::cTFASTC_4x4_RGBA;
                return true;
            case TextureCompression::ATC_RGB:
                out = basist::transcoder_texture_format::cTFATC_RGB;
                return true;
            case TextureCompression::ATC_RGBA_INTERPOLATED_ALPHA:
                out = basist::transcoder_texture_format::cTFATC_RGBA;
                return true;
            case TextureCompression::FXT1_RGB:
                out = basist::transcoder_texture_format::cTFFXT1_RGB;
                return true;
            case TextureCompression::PVRTC2_RGBA_4BPP:
                out = basist::transcoder_texture_format::cTFPVRTC2_4_RGBA;
                return true;
            case TextureCompression::EAC_R11:
                out = basist::transcoder_texture_format::cTFETC2_EAC_R11;
                return true;
            case TextureCompression::EAC_RG11:
                out = basist::transcoder_texture_format::cTFETC2_EAC_RG11;
                return true;
            case TextureCompression::BC6H_UF16:
                out = basist::transcoder_texture_format::cTFBC6H;
                return true;
            case TextureCompression::ASTC_FLOAT_4x4:
                out = basist::transcoder_texture_format::cTFASTC_HDR_4x4_RGBA;
                return true;
            case TextureCompression::ASTC_FLOAT_6x6:
                out = basist::transcoder_texture_format::cTFASTC_HDR_6x6_RGBA;
                return true;
            default:
                return false;
        }
    }

    static
    int ktxSwizzleChannel(char c)
    {
        switch (c)
        {
            case 'r': return 0;
            case 'g': return 1;
            case 'b': return 2;
            case 'a': return 3;
            default: return -1;
        }
    }

    static
    bool applyKtxSwizzleToFormat(Format& format, const char* swizzle_value)
    {
        char swz[4] = { 'r', 'g', 'b', 'a' };
        for (int i = 0; i < 4; ++i)
        {
            const char c = swizzle_value[i];
            if (!c)
                break;
            swz[i] = c;
        }

        for (int i = 0; i < 4; ++i)
        {
            if (swz[i] == '0' || swz[i] == '1')
                return false;
            if (ktxSwizzleChannel(swz[i]) < 0)
                return false;
        }

        const int i0 = ktxSwizzleChannel(swz[0]);
        const int i1 = ktxSwizzleChannel(swz[1]);
        const int i2 = ktxSwizzleChannel(swz[2]);
        const int i3 = ktxSwizzleChannel(swz[3]);

        if (i0 == 0 && i1 == 1 && i2 == 2 && i3 == 3)
            return true;

        const Format::Order order = Format::Order(u8_mask(i0, i1, i2, i3));
        format = Format(format.bits, format.type, order,
            format.size[0], format.size[1], format.size[2], format.size[3], format.flags);
        return true;
    }

#ifdef MANGO_BIG_ENDIAN
    static
    void byteswapKtx2Surface(const Surface& surface, u32 type_size)
    {
        if (type_size <= 1)
            return;

        const int width = surface.width;
        const int height = surface.height;
        const int components = surface.format.bits / int(type_size * 8);

        for (int y = 0; y < height; ++y)
        {
            u8* scan = surface.address<u8>(0, y);
            const int count = width * components;

            if (type_size == 2)
            {
                u16* data = reinterpret_cast<u16*>(scan);
                for (int i = 0; i < count; ++i)
                    data[i] = byteswap(data[i]);
            }
            else if (type_size == 4)
            {
                u32* data = reinterpret_cast<u32*>(scan);
                for (int i = 0; i < count; ++i)
                    data[i] = byteswap(data[i]);
            }
            else if (type_size == 8)
            {
                u64* data = reinterpret_cast<u64*>(scan);
                for (int i = 0; i < count; ++i)
                    data[i] = byteswap(data[i]);
            }
        }
    }
#endif

    static
    void applyRuntimeKtxSwizzle(const Surface& dest, const char swz[4])
    {
        const int width = dest.width;
        const int height = dest.height;

        auto sample = [](char c, float r, float g, float b, float a) -> float
        {
            switch (c)
            {
                case 'r': return r;
                case 'g': return g;
                case 'b': return b;
                case 'a': return a;
                case '0': return 0.0f;
                case '1': return 1.0f;
                default: return 0.0f;
            }
        };

        if (dest.format.isFloat())
        {
            for (int y = 0; y < height; ++y)
            {
                float* row = dest.address<float>(0, y);
                for (int x = 0; x < width; ++x)
                {
                    float* p = row + x * 4;
                    const float r = p[0];
                    const float g = p[1];
                    const float b = p[2];
                    const float a = p[3];
                    p[0] = sample(swz[0], r, g, b, a);
                    p[1] = sample(swz[1], r, g, b, a);
                    p[2] = sample(swz[2], r, g, b, a);
                    p[3] = sample(swz[3], r, g, b, a);
                }
            }
        }
        else
        {
            for (int y = 0; y < height; ++y)
            {
                u8* row = dest.address<u8>(0, y);
                const int bytes = dest.format.bytes();
                for (int x = 0; x < width; ++x)
                {
                    u8* p = row + x * bytes;
                    const float r = float(p[0]) / 255.0f;
                    const float g = float(p[1]) / 255.0f;
                    const float b = float(p[2]) / 255.0f;
                    const float a = bytes > 3 ? float(p[3]) / 255.0f : 1.0f;
                    p[0] = u8(std::clamp(sample(swz[0], r, g, b, a), 0.0f, 1.0f) * 255.0f);
                    p[1] = u8(std::clamp(sample(swz[1], r, g, b, a), 0.0f, 1.0f) * 255.0f);
                    p[2] = u8(std::clamp(sample(swz[2], r, g, b, a), 0.0f, 1.0f) * 255.0f);
                    if (bytes > 3)
                        p[3] = u8(std::clamp(sample(swz[3], r, g, b, a), 0.0f, 1.0f) * 255.0f);
                }
            }
        }
    }

    // ------------------------------------------------------------
    // ImageDecoder
    // ------------------------------------------------------------

    struct Interface : ImageDecodeInterface
    {
        ConstMemory m_memory;

        std::vector<LevelKTX2> m_levels;
        BasisLZ m_basis;

        bool m_is_etc1s = false;
        bool m_is_uastc = false;
        bool m_is_uastc_hdr_4x4 = false;
        bool m_is_uastc_hdr_6x6i = false;
        bool m_uses_basis_lz = false;

        int basisSourceBlockWidth() const
        {
            return m_is_uastc_hdr_6x6i ? 6 : 4;
        }

        int basisSourceBlockHeight() const
        {
            return m_is_uastc_hdr_6x6i ? 6 : 4;
        }

        bool isBasisUastcHdr() const
        {
            return m_is_uastc_hdr_4x4 || m_is_uastc_hdr_6x6i;
        }

        // Block format stored in level data (vkFormat / UASTC). Distinct from header.format
        // used by decode(), which may be RGBA for Basis convenience.
        u32 m_gpu_compression = TextureCompression::NONE;

        u32 m_supercompression = 0;
        Buffer m_buffer;
        std::string m_decompress_error; // set when supercompression decode failed

        // Cached GPU block transcode for memory(..., options.compression).
        u32 m_cached_compression = TextureCompression::NONE;
        int m_cached_level = -1;
        int m_cached_depth = -1;
        int m_cached_face = -1;
        Buffer m_transcode_buffer;

        bool m_orientation_x = false;
        bool m_orientation_y = false;
        bool m_orientation_z = false;

        int m_texel_block_width = 0;
        int m_texel_block_height = 0;

        u32 m_type_size = 1;
        char m_swizzle[4] = { 'r', 'g', 'b', 'a' };
        bool m_swizzle_runtime = false;

        Interface(ConstMemory memory)
            : m_memory(memory)
        {
            if (memory.size < KTX2_HEADER_SIZE)
            {
                header.setError("[ImageDecoder.KTX2] Not enough data.");
                return;
            }

            LittleEndianConstPointer p = memory.address;
            const u8* end = memory.end();

            HeaderKTX2 ktx2_header;
            if (!ktx2_header.read(p, end))
            {
                header.setError("[ImageDecoder.KTX2] Incorrect identifier.");
                return;
            }

            p = memory.address + KTX2_IDENTIFIER_SIZE + 9 * 4;

            if (!ktx2_header.pixelWidth || !ktx2_header.pixelHeight ||
                !isValidImageDecodeDimensions(int(ktx2_header.pixelWidth), int(ktx2_header.pixelHeight)))
            {
                header.setError("[ImageDecoder.KTX2] Invalid dimensions ({} x {}).",
                    ktx2_header.pixelWidth, ktx2_header.pixelHeight);
                return;
            }

            if (ktx2_header.layerCount > 1)
            {
                header.setError("[ImageDecoder.KTX2] Layer arrays are not supported.");
                return;
            }

            if (ktx2_header.faceCount != 1 && ktx2_header.faceCount != 6)
            {
                header.setError("[ImageDecoder.KTX2] Incorrect number of faces ({}).", ktx2_header.faceCount);
                return;
            }

            const u32 level_index_count = ktx2_header.levelCount ? ktx2_header.levelCount : 1;
            if (level_index_count > KTX2_MAX_LEVEL_COUNT)
            {
                header.setError("[ImageDecoder.KTX2] Too many mipmap levels ({}).", level_index_count);
                return;
            }

            const size_t level_index_bytes = level_index_count * KTX2_LEVEL_INDEX_ENTRY_SIZE;
            if (memory.size < KTX2_HEADER_SIZE + level_index_bytes)
            {
                header.setError("[ImageDecoder.KTX2] Truncated level index.");
                return;
            }

            if (isFormatProhibited(ktx2_header.vkFormat))
            {
                header.setError("[ImageDecoder.KTX2] Prohibited format.");
                return;
            }

            VulkanFormatDesc desc = getFormatDesc(ktx2_header.vkFormat);

            header.width = ktx2_header.pixelWidth;
            header.height = ktx2_header.pixelHeight;
            header.depth = std::max(1u, ktx2_header.pixelDepth);
            header.levels = ktx2_header.levelCount;
            header.faces = ktx2_header.faceCount;
            header.format = desc.format;
            header.compression = desc.compression;
            m_gpu_compression = desc.compression;
            m_type_size = ktx2_header.typeSize;

            if (desc.compression != TextureCompression::NONE)
            {
                TextureCompression info(desc.compression);
                header.format = info.format;
                header.linear = info.isLinear();
                // A DFD can override the block transfer below. Without one,
                // keep the CPU colour plan consistent with the Vulkan format.
                header.color.transfer = header.linear ? TransferFunction::Linear : TransferFunction::sRGB;
            }

            printLine(Print::Debug, "");
            printLine(Print::Debug, "[HeaderKTX2]");
            printLine(Print::Debug, "  vkFormat: {} \"{}\"", ktx2_header.vkFormat, desc.name);
            printLine(Print::Debug, "  typeSize: {}", ktx2_header.typeSize);
            printLine(Print::Debug, "  supercompressionScheme: {}", ktx2_header.supercompressionScheme);

            m_supercompression = ktx2_header.supercompressionScheme;

            switch (m_supercompression)
            {
                case SUPERCOMPRESSION_NONE:
                    break;
                case SUPERCOMPRESSION_BASIS_LZ:
                case SUPERCOMPRESSION_UASTC_HDR_6x6I:
                    m_uses_basis_lz = true;
                    m_gpu_compression = TextureCompression::NONE;
                    header.format = Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
                    header.linear = false;
                    header.compression = TextureCompression::NONE;
                    break;
                case SUPERCOMPRESSION_ZSTANDARD:
                    break;
                case SUPERCOMPRESSION_ZLIB:
                    break;
                default:
                    header.setError("[ImageDecoder.KTX2] Unsupported supercompression scheme ({}).",
                        ktx2_header.supercompressionScheme);
                    return;
            }

            // Index
            u32 dfdByteOffset = p.read32();
            u32 dfdByteLength = p.read32();
            u32 kvdByteOffset = p.read32();
            u32 kvdByteLength = p.read32();
            u64 sgdByteOffset = p.read64();
            u64 sgdByteLength = p.read64();

            printLine(Print::Debug, "  dfdByteOffset: {}, dfdByteLength: {}", dfdByteOffset, dfdByteLength);
            printLine(Print::Debug, "  kvdByteOffset: {}, kvdByteLength: {}", kvdByteOffset, kvdByteLength);
            printLine(Print::Debug, "  sgdByteOffset: {}, sgdByteLength: {}", sgdByteOffset, sgdByteLength);

            if (dfdByteLength && !containsRegion(memory.size, dfdByteOffset, dfdByteLength))
            {
                header.setError("[ImageDecoder.KTX2] Data format descriptor out of bounds.");
                return;
            }

            if (kvdByteLength && !containsRegion(memory.size, kvdByteOffset, kvdByteLength))
            {
                header.setError("[ImageDecoder.KTX2] Key/value data out of bounds.");
                return;
            }

            if (sgdByteLength && !containsRegion(memory.size, sgdByteOffset, sgdByteLength))
            {
                header.setError("[ImageDecoder.KTX2] Supercompression global data out of bounds.");
                return;
            }

            if (m_uses_basis_lz && !sgdByteLength)
            {
                header.setError("[ImageDecoder.KTX2] Missing BasisLZ global data.");
                return;
            }

            const int levels = int(level_index_count);
            printLine(Print::Debug, "");
            printLine(Print::Debug, "[levels: {}]", levels);

            m_levels.reserve(levels);

            for (int i = 0; i < levels; ++i)
            {
                if (p + KTX2_LEVEL_INDEX_ENTRY_SIZE > end)
                {
                    header.setError("[ImageDecoder.KTX2] Truncated level index entry {}.", i);
                    return;
                }

                LevelKTX2 level;

                level.offset = p.read64();
                level.length = p.read64();
                level.uncompressed_length = p.read64();

                if (!containsRegion(memory.size, level.offset, level.length))
                {
                    header.setError("[ImageDecoder.KTX2] Level {} data out of bounds.", i);
                    return;
                }

                level.memory = ConstMemory(m_memory.address + level.offset, level.length);

                m_levels.push_back(level);
                printLine(Print::Debug, "  offset: {}, length: {}, uncompressed: {}", level.offset, level.length, level.uncompressed_length);
            }

            // Data Format Descriptor
            if (dfdByteLength)
            {
                p = memory.address + dfdByteOffset;
                const u8* dfd_end = p + dfdByteLength;

                if (p + 4 > dfd_end)
                {
                    header.setError("[ImageDecoder.KTX2] Truncated data format descriptor.");
                    return;
                }

                p += 4; // skip totalSize

                while (p < dfd_end)
                {
                    const u8* block = p;

                    if (p + 8 > dfd_end)
                    {
                        header.setError("[ImageDecoder.KTX2] Truncated data format descriptor block.");
                        return;
                    }

                    u32 v0 = p.read32();
                    u32 v1 = p.read32();

                    u32 vendor_id = v0 & 0x1ffff;
                    u32 descriptor_type = v0 >> 17;
                    u32 version_number = v1 & 0xffff;
                    u32 descriptor_block_size = v1 >> 16;

                    if (descriptor_block_size < 24 || block + descriptor_block_size > dfd_end)
                    {
                        header.setError("[ImageDecoder.KTX2] Invalid data format descriptor block size ({}).",
                            descriptor_block_size);
                        return;
                    }

                    printLine(Print::Debug, "");
                    printLine(Print::Debug, "[DataFormatDescriptor]");
                    printLine(Print::Debug, "  vendor: {}, version: {}", vendor_id, version_number);
                    printLine(Print::Debug, "  type: {}, size: {}", descriptor_type, descriptor_block_size);

                    if (p + 16 > block + descriptor_block_size)
                    {
                        header.setError("[ImageDecoder.KTX2] Truncated data format descriptor block.");
                        return;
                    }

                    u8 colorModel           = p[0];
                    u8 colorPrimaries       = p[1];
                    u8 transferFunction     = p[2];
                    u8 flags                = p[3];
                    u8 texelBlockDimension0 = p[4];
                    u8 texelBlockDimension1 = p[5];
                    u8 texelBlockDimension2 = p[6];
                    u8 texelBlockDimension3 = p[7];
                    p += 8;

                    switch (colorModel)
                    {
                        case KHR_DF_MODEL_ETC1S:
                            m_is_etc1s = true;
                            break;
                        case KDF_DF_MODEL_UASTC:
                            m_is_uastc = true;
                            m_gpu_compression = TextureCompression::ASTC_UNORM_4x4;
                            header.format = Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
                            header.linear = false;
                            header.compression = TextureCompression::NONE;
                            break;
                        case KDF_DF_MODEL_UASTC_HDR_4X4:
                            m_is_uastc_hdr_4x4 = true;
                            m_gpu_compression = TextureCompression::ASTC_FLOAT_4x4;
                            header.format = rgba16fFormat();
                            header.linear = true;
                            header.compression = TextureCompression::NONE;
                            header.color.transfer = TransferFunction::Linear;
                            break;
                        case KDF_DF_MODEL_UASTC_HDR_6X6I:
                            m_is_uastc_hdr_6x6i = true;
                            m_gpu_compression = TextureCompression::ASTC_FLOAT_6x6;
                            header.format = rgba16fFormat();
                            header.linear = true;
                            header.compression = TextureCompression::NONE;
                            header.color.transfer = TransferFunction::Linear;
                            break;
                        case KHR_DF_MODEL_ASTC:
                            if (ktx2_header.vkFormat == 1000066004u)
                            {
                                m_gpu_compression = TextureCompression::ASTC_FLOAT_6x6;
                                header.format = rgba16fFormat();
                                header.linear = true;
                                header.color.transfer = TransferFunction::Linear;
                            }
                            break;
                    }

                    texelBlockDimension0 += !!texelBlockDimension0;
                    texelBlockDimension1 += !!texelBlockDimension1;
                    texelBlockDimension2 += !!texelBlockDimension2;
                    texelBlockDimension3 += !!texelBlockDimension3;

                    m_texel_block_width = texelBlockDimension0;
                    m_texel_block_height = texelBlockDimension1;

                    // Forward the data-format-descriptor color signalling.
                    header.color.primaries = khr_df_to_primaries(colorPrimaries);

                    TransferFunction transfer = khr_df_to_transfer(transferFunction);
                    if (transfer != TransferFunction::Unspecified)
                    {
                        header.color.transfer = transfer;
                        header.linear = header.color.isLinear();
                    }
                    else
                    {
                        // The DFD did not signal a transfer function; mirror the
                        // format-derived linear flag so the two stay consistent.
                        header.color.transfer = header.linear ? TransferFunction::Linear
                                                              : TransferFunction::sRGB;
                    }

                    printLine(Print::Debug, "  colorModel: {}", colorModel);
                    printLine(Print::Debug, "  colorPrimaries: {}", colorPrimaries);
                    printLine(Print::Debug, "  transferFunction: {}", transferFunction);
                    printLine(Print::Debug, "  flags: {}", flags);
                    printLine(Print::Debug, "  dimensions: {} {} {} {}",
                        texelBlockDimension0, texelBlockDimension1,
                        texelBlockDimension2, texelBlockDimension3);

                    if (p + 8 > block + descriptor_block_size)
                    {
                        header.setError("[ImageDecoder.KTX2] Truncated data format descriptor block.");
                        return;
                    }

                    u8 bytesPlane0 = p[0];
                    u8 bytesPlane1 = p[1];
                    u8 bytesPlane2 = p[2];
                    u8 bytesPlane3 = p[3];
                    u8 bytesPlane4 = p[4];
                    u8 bytesPlane5 = p[5];
                    u8 bytesPlane6 = p[6];
                    u8 bytesPlane7 = p[7];
                    p += 8;

                    printLine(Print::Debug, "  planes: {} {} {} {} {} {} {} {}",
                        bytesPlane0, bytesPlane1, bytesPlane2, bytesPlane3,
                        bytesPlane4, bytesPlane5, bytesPlane6, bytesPlane7);

                    u32 sample_count = (descriptor_block_size - 24) / 16;
                    const size_t sample_bytes = size_t(sample_count) * 16;

                    if (p + sample_bytes > block + descriptor_block_size)
                    {
                        header.setError("[ImageDecoder.KTX2] Truncated data format descriptor samples.");
                        return;
                    }

                    p = block + descriptor_block_size;
                }
            }

            // Key / Value Data
            if (kvdByteLength)
            {
                p = memory.address + kvdByteOffset;
                const u8* kvd_end = p + kvdByteLength;

                printLine(Print::Debug, "");
                printLine(Print::Debug, "[Key/Value Data]");

                while (p < kvd_end)
                {
                    if (p + 4 > kvd_end)
                    {
                        header.setError("[ImageDecoder.KTX2] Truncated key/value data.");
                        return;
                    }

                    u32 length = p.read32();
                    if (length < 4 || p + length > kvd_end)
                    {
                        header.setError("[ImageDecoder.KTX2] Invalid key/value entry length ({}).", length);
                        return;
                    }

                    const u8* entry_end = p + length;
                    const char* key = p.cast<const char>();
                    const size_t key_bytes = size_t(entry_end - p);
                    const char* key_end = static_cast<const char*>(std::memchr(key, '\0', key_bytes));
                    if (!key_end)
                    {
                        header.setError("[ImageDecoder.KTX2] Unterminated key/value key.");
                        return;
                    }

                    const u8* value = p + std::strlen(key) + 1;

                    if (!strcmp(key, "KTXorientation"))
                    {
                        for ( ; value < entry_end && *value; ++value)
                        {
                            switch (*value)
                            {
                                case 'l':
                                    m_orientation_x = true;
                                    break;
                                case 'u':
                                    m_orientation_y = true;
                                    break;
                                case 'o':
                                    m_orientation_z = true;
                                    break;
                            }
                        }
                    }
                    else if (!strcmp(key, "KTXswizzle"))
                    {
                        char swizzle[5] = { 'r', 'g', 'b', 'a', 0 };
                        for (int i = 0; i < 4 && value + i < entry_end; ++i)
                            swizzle[i] = char(value[i]);

                        header.block_transform |= std::memcmp(swizzle, "rgba", 4) != 0;
                        std::memcpy(m_swizzle, swizzle, 4);
                        if (!applyKtxSwizzleToFormat(header.format, swizzle))
                            m_swizzle_runtime = true;
                    }

                    header.block_transform |= m_orientation_x || m_orientation_y || m_orientation_z;
                    printLine(Print::Debug, "  {}", key);

                    p = entry_end;
                    const u32 padding = (0 - length) & 3;
                    if (p + padding > kvd_end)
                    {
                        header.setError("[ImageDecoder.KTX2] Truncated key/value padding.");
                        return;
                    }

                    p += padding;
                }
            }

            // Supercompression Global Data
            if (sgdByteLength && m_uses_basis_lz)
            {
                int imageCount = std::max(1u, ktx2_header.levelCount) * ktx2_header.faceCount;
                if (!m_basis.read(ConstMemory(memory.address + sgdByteOffset, sgdByteLength), imageCount))
                {
                    header.setError("[ImageDecoder.KTX2] Invalid BasisLZ global data.");
                    return;
                }
            }

            if (m_uses_basis_lz && !m_is_etc1s && !isBasisUastcHdr())
            {
                header.setError("[ImageDecoder.KTX2] Unsupported BasisLZ payload (expected ETC1S or UASTC HDR DFD).");
                return;
            }

            if (m_is_uastc_hdr_4x4 && ktx2_header.vkFormat != 1000066000u)
            {
                header.setError("[ImageDecoder.KTX2] UASTC HDR 4x4 requires vkFormat ASTC_4x4_SFLOAT_BLOCK.");
                return;
            }

            if (m_is_uastc_hdr_6x6i && ktx2_header.vkFormat != 0)
            {
                header.setError("[ImageDecoder.KTX2] UASTC HDR 6x6i requires vkFormat VK_FORMAT_UNDEFINED.");
                return;
            }

            publishSupercompressionMask();
        }

        void publishSupercompressionMask()
        {
            if (m_is_etc1s)
            {
                header.supercompression = SUPERCOMPRESS_BASISU_ETC1S | BASISU_GPU_TARGET_MASK;
            }
            else if (m_is_uastc)
            {
                header.supercompression = SUPERCOMPRESS_BASISU_UASTC | BASISU_GPU_TARGET_MASK |
                    SUPERCOMPRESS_ASTC_RGBA_4x4;
            }
            else if (isBasisUastcHdr())
            {
                header.supercompression = SUPERCOMPRESS_BASISU_UASTC_HDR | BASISU_UASTC_HDR_TARGET_MASK;
            }
            else if (m_gpu_compression != TextureCompression::NONE)
            {
                const u32 flag = supercompressFlagFromTextureCompression(m_gpu_compression);
                header.supercompression = flag;
            }
        }

        void invalidateTranscodeCache()
        {
            m_cached_compression = TextureCompression::NONE;
            m_cached_level = -1;
            m_cached_depth = -1;
            m_cached_face = -1;
            m_transcode_buffer.resize(0);
        }

        bool isNativeGpuCompressionRequest(u32 compression) const
        {
            if (compression == TextureCompression::NONE)
            {
                return m_gpu_compression != TextureCompression::NONE;
            }

            return compression == m_gpu_compression;
        }

        ConstMemory nativeGpuLevelMemory(int level, int depth, int face)
        {
            invalidateTranscodeCache();
            header.compression = m_gpu_compression;
            return sourceLevelMemory(level, depth, face);
        }

        ~Interface()
        {
        }

        void populateInspect(ImageInspect& report) const override
        {
            const u32 gpu_compression = m_gpu_compression != TextureCompression::NONE
                ? m_gpu_compression : header.compression;
            const bool block_compressed = gpu_compression != TextureCompression::NONE;
            report.lossless = block_compressed ? InspectTriState::No : InspectTriState::Yes;
            report.progressive = InspectTriState::No;
            report.tiling.tiled = block_compressed ? InspectTriState::Yes : InspectTriState::No;

            if (block_compressed)
            {
                TextureCompression info(gpu_compression);
                report.tiling.width = info.width;
                report.tiling.height = info.height;
            }
            else if (m_texel_block_width > 1 || m_texel_block_height > 1)
            {
                report.tiling.width = m_texel_block_width;
                report.tiling.height = m_texel_block_height;
            }

            if (m_is_etc1s)
                report.encoding = "Basis ETC1S";
            else if (m_is_uastc_hdr_4x4)
                report.encoding = "Basis UASTC HDR 4x4";
            else if (m_is_uastc_hdr_6x6i)
                report.encoding = "Basis UASTC HDR 6x6i";
            else if (m_is_uastc)
                report.encoding = "Basis UASTC";
            else if (block_compressed)
                report.encoding = "block compressed";
            else
                report.encoding = "uncompressed";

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
            ImageDecodeOptions options;
            return memory(level, depth, face, options);
        }

        ConstMemory memory(int level, int depth, int face, const ImageDecodeOptions& options) override
        {
            if (!header.success)
            {
                return ConstMemory();
            }

            if (!decompress())
            {
                return ConstMemory();
            }

            const bool basis_transcode = m_is_etc1s || isBasisUastcHdr();

            if (!basis_transcode && !m_is_uastc)
            {
                if (isNativeGpuCompressionRequest(options.compression))
                {
                    return nativeGpuLevelMemory(level, depth, face);
                }

                return ConstMemory();
            }

            if (m_is_uastc && isNativeGpuCompressionRequest(options.compression))
            {
                return nativeGpuLevelMemory(level, depth, face);
            }

            u32 requested_compression = options.compression;
            if (requested_compression == TextureCompression::NONE)
            {
                if (m_is_etc1s)
                {
                    return ConstMemory();
                }

                if (isBasisUastcHdr())
                {
                    requested_compression = m_gpu_compression;
                }
                else
                {
                    return ConstMemory();
                }
            }

            const u32 flag = supercompressFlagFromTextureCompression(requested_compression);
            if (!flag || (header.supercompression & flag) == 0)
            {
                return ConstMemory();
            }

            basist::transcoder_texture_format fmt;
            if (!basisuFormatFromTextureCompression(requested_compression, fmt))
            {
                return ConstMemory();
            }

            if (m_cached_compression == requested_compression &&
                m_cached_level == level &&
                m_cached_depth == depth &&
                m_cached_face == face &&
                m_transcode_buffer.size() > 0)
            {
                header.compression = requested_compression;
                return ConstMemory(m_transcode_buffer);
            }

            ConstMemory source = sourceLevelMemory(level, depth, face);
            if (!source.address || !source.size)
            {
                return ConstMemory();
            }

            const int width = std::max(1, header.width >> level);
            const int height = std::max(1, header.height >> level);

            const int src_bw = isBasisUastcHdr() ? basisSourceBlockWidth() : int(basist::basis_get_block_width(fmt));
            const int src_bh = isBasisUastcHdr() ? basisSourceBlockHeight() : int(basist::basis_get_block_height(fmt));
            const int src_xblocks = std::max(1, (width + src_bw - 1) / src_bw);
            const int src_yblocks = std::max(1, (height + src_bh - 1) / src_bh);

            const int out_bw = int(basist::basis_get_block_width(fmt));
            const int out_bh = int(basist::basis_get_block_height(fmt));
            const int out_xblocks = std::max(1, (width + out_bw - 1) / out_bw);
            const int out_yblocks = std::max(1, (height + out_bh - 1) / out_bh);

            const u32 total_blocks = u32(out_xblocks) * u32(out_yblocks);
            const u32 bytes_per_block = basist::basis_get_bytes_per_block_or_pixel(fmt);
            const size_t output_bytes = size_t(total_blocks) * bytes_per_block;

            m_transcode_buffer.resize(output_bytes);

            initialize_basisu_only_once();
            bool ok = false;

            if (m_is_etc1s)
            {
                basist::basisu_lowlevel_etc1s_transcoder transcoder;
                transcoder.decode_palettes(
                    m_basis.endpointCount, m_basis.endpointsData, m_basis.endpointsByteLength,
                    m_basis.selectorCount, m_basis.selectorsData, m_basis.selectorsByteLength);
                transcoder.decode_tables(m_basis.tablesData, m_basis.tablesByteLength);

                const int imageIndex = level * header.faces + face;
                BasisImageDesc desc;
                if (!m_basis.readImageDesc(imageIndex, desc))
                {
                    m_transcode_buffer.resize(0);
                    return ConstMemory();
                }

                ok = transcoder.transcode_image(fmt,
                    m_transcode_buffer.data(), total_blocks,
                    source.address, u32(source.size),
                    u32(src_xblocks), u32(src_yblocks), u32(width), u32(height),
                    u32(level),
                    desc.rgbSliceByteOffset, desc.rgbSliceByteLength,
                    desc.alphaSliceByteOffset, desc.alphaSliceByteLength);
            }
            else if (m_is_uastc)
            {
                basist::basisu_lowlevel_uastc_ldr_4x4_transcoder transcoder;
                ok = transcoder.transcode_image(fmt,
                    m_transcode_buffer.data(), total_blocks,
                    source.address, u32(source.size),
                    u32(src_xblocks), u32(src_yblocks), u32(width), u32(height),
                    u32(level),
                    0, u32(source.size));
            }
            else if (m_is_uastc_hdr_4x4)
            {
                basist::basisu_lowlevel_uastc_hdr_4x4_transcoder transcoder;
                ok = transcoder.transcode_image(fmt,
                    m_transcode_buffer.data(), total_blocks,
                    source.address, u32(source.size),
                    u32(src_xblocks), u32(src_yblocks), u32(width), u32(height),
                    u32(level),
                    0, u32(source.size));
            }
            else if (m_is_uastc_hdr_6x6i)
            {
                basist::basisu_lowlevel_uastc_hdr_6x6_intermediate_transcoder transcoder;
                ok = transcoder.transcode_image(fmt,
                    m_transcode_buffer.data(), total_blocks,
                    source.address, u32(source.size),
                    u32(src_xblocks), u32(src_yblocks), u32(width), u32(height),
                    u32(level),
                    0, u32(source.size));
            }

            if (!ok)
            {
                m_transcode_buffer.resize(0);
                m_cached_compression = TextureCompression::NONE;
                m_cached_level = -1;
                return ConstMemory();
            }

            m_cached_compression = requested_compression;
            m_cached_level = level;
            m_cached_depth = depth;
            m_cached_face = face;
            header.compression = requested_compression;
            return ConstMemory(m_transcode_buffer);
        }

        ConstMemory sourceLevelMemory(int level, int depth, int face)
        {
            if (level < 0 || level >= int(m_levels.size()))
            {
                return ConstMemory();
            }

            if (depth < 0 || depth >= header.depth)
            {
                return ConstMemory();
            }

            if (face < 0 || face >= header.faces)
            {
                return ConstMemory();
            }

            if (!decompress())
            {
                return ConstMemory();
            }

            ConstMemory memory = m_levels[level].memory;

            if (m_orientation_z)
            {
                depth = header.depth - (depth + 1);
            }

            if (depth > 0)
            {
                memory.size /= header.depth;
                memory.address += depth * memory.size;
            }
            else if (face > 0)
            {
                memory.size /= header.faces;
                memory.address += face * memory.size;
            }

            return memory;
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

            if (!decompress())
            {
                status.setError("[ImageDecoder.KTX2] {}", m_decompress_error);
                return status;
            }

            const int maxLevel = int(m_levels.size() - 1);
            if (level < 0 || level > maxLevel)
            {
                status.setError("Incorrect level ({}) [{} .. {}]", level, 0, maxLevel);
                return status;
            }

            int width = std::max(1, header.width >> level);
            int height = std::max(1, header.height >> level);
            const Format& format = header.format;

            if (m_is_etc1s)
            {
                ConstMemory memory = sourceLevelMemory(level, depth, 0);

                Bitmap temp(width, height, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
                //printLine(Print::Debug, "memory: {} bytes", memory.size);

                initialize_basisu_only_once();
                basist::basisu_lowlevel_etc1s_transcoder transcoder;

                transcoder.decode_palettes(
                    m_basis.endpointCount, m_basis.endpointsData, m_basis.endpointsByteLength,
                    m_basis.selectorCount, m_basis.selectorsData, m_basis.selectorsByteLength);
                transcoder.decode_tables(m_basis.tablesData, m_basis.tablesByteLength);

                const int xblocks = std::max(1, (width + 3) / 4);
                const int yblocks = std::max(1, (height + 3) / 4);

                const int imageIndex = level * header.faces + face;
                BasisImageDesc desc;
                if (!m_basis.readImageDesc(imageIndex, desc))
                {
                    status.setError("[ImageDecoder.KTX2] Invalid BasisLZ image descriptor.");
                    return status;
                }

                const bool ok = transcoder.transcode_image(basist::transcoder_texture_format::cTFRGBA32,
                    temp.image, width * height,
                    memory.address, u32(memory.size),
                    xblocks, yblocks, width, height,
                    level,
                    desc.rgbSliceByteOffset, desc.rgbSliceByteLength,
                    desc.alphaSliceByteOffset, desc.alphaSliceByteLength);

                if (!ok)
                {
                    status.setError("[ImageDecoder.KTX2] Basis ETC1S transcode to RGBA failed.");
                    return status;
                }

                dest.blit(0, 0, temp);
                if (m_orientation_y)
                    dest.yflip();
            }
            else if (m_is_uastc)
            {
                ConstMemory memory = sourceLevelMemory(level, depth, face);

                Bitmap temp(width, height, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));

                initialize_basisu_only_once();
                basist::basisu_lowlevel_uastc_ldr_4x4_transcoder transcoder;

                const int xblocks = std::max(1, (width + 3) / 4);
                const int yblocks = std::max(1, (height + 3) / 4);

                u32 slice_offset = 0;
                u32 slice_length = u32(memory.size);

                const bool ok = transcoder.transcode_image(basist::transcoder_texture_format::cTFRGBA32,
                    temp.image, width * height,
                    memory.address, u32(memory.size),
                    xblocks, yblocks, width, height, level,
                    slice_offset, slice_length);

                if (!ok)
                {
                    status.setError("[ImageDecoder.KTX2] Basis UASTC transcode to RGBA failed.");
                    return status;
                }

                dest.blit(0, 0, temp);
                if (m_orientation_y)
                    dest.yflip();
            }
            else if (isBasisUastcHdr())
            {
                ConstMemory memory = sourceLevelMemory(level, depth, face);

                Bitmap temp(width, height, rgba16fFormat());

                initialize_basisu_only_once();

                const int bw = basisSourceBlockWidth();
                const int bh = basisSourceBlockHeight();
                const int xblocks = std::max(1, (width + bw - 1) / bw);
                const int yblocks = std::max(1, (height + bh - 1) / bh);

                u32 slice_offset = 0;
                u32 slice_length = u32(memory.size);

                bool ok = false;

                if (m_is_uastc_hdr_4x4)
                {
                    basist::basisu_lowlevel_uastc_hdr_4x4_transcoder transcoder;
                    ok = transcoder.transcode_image(basist::transcoder_texture_format::cTFRGBA_HALF,
                        temp.image, width * height,
                        memory.address, u32(memory.size),
                        u32(xblocks), u32(yblocks), u32(width), u32(height), u32(level),
                        slice_offset, slice_length);
                }
                else
                {
                    basist::basisu_lowlevel_uastc_hdr_6x6_intermediate_transcoder transcoder;
                    ok = transcoder.transcode_image(basist::transcoder_texture_format::cTFRGBA_HALF,
                        temp.image, width * height,
                        memory.address, u32(memory.size),
                        u32(xblocks), u32(yblocks), u32(width), u32(height), u32(level),
                        slice_offset, slice_length);
                }

                if (!ok)
                {
                    status.setError("[ImageDecoder.KTX2] Basis UASTC HDR transcode to RGBA16F failed.");
                    return status;
                }

                dest.blit(0, 0, temp);
                if (m_orientation_y)
                    dest.yflip();
            }
            else
            {
                ConstMemory memory = sourceLevelMemory(level, depth, face);

                if (header.compression != TextureCompression::NONE)
                {
                    TextureCompression info(header.compression);
                    TextureCompression::Status ts = info.decompress(dest, memory);
                    if (!ts)
                    {
                        status.setError(ts.info);
                    }
                    else if (m_orientation_y)
                    {
                        dest.yflip();
                    }
                }
                else
                {
                    printLine(Print::Debug, "surface: {} x {} ({} bits)", width, height, format.bits);
                    printLine(Print::Debug, "memory: {} bytes", memory.size);

                    // The image data is uncompressed in the file
                    Surface temp(width, height, format, width * format.bytes(), memory.address);

                    // Mirror the image when required
                    if (m_orientation_y)
                    {
                        temp.image += temp.stride * (height - 1);
                        temp.stride = 0 - temp.stride;
                    }

#ifdef MANGO_BIG_ENDIAN
                    if (m_type_size > 1)
                        byteswapKtx2Surface(temp, m_type_size);
#endif

                    dest.blit(0, 0, temp);
                }
            }

            if (status && m_swizzle_runtime)
                applyRuntimeKtxSwizzle(dest, m_swizzle);

            return status;
        }

        // Returns false when the supercompressed level data could not be decoded.
        bool decompress()
        {
            if (!m_decompress_error.empty())
            {
                return false;
            }

            if (m_supercompression == SUPERCOMPRESSION_ZSTANDARD ||
                m_supercompression == SUPERCOMPRESSION_ZLIB)
            {
                if (!m_buffer.size())
                {
                    // compute storage requirements
                    u64 uncompressed_size = 0;

                    for (auto level : m_levels)
                    {
                        uncompressed_size += level.uncompressed_length;
                        if (uncompressed_size < level.uncompressed_length)
                        {
                            m_decompress_error = "uncompressed size overflow";
                            return false;
                        }
                    }

                    if (!uncompressed_size)
                    {
                        return true;
                    }

                    // allocate storage
                    m_buffer.resize(uncompressed_size);

                    u8* data = m_buffer.data();

                    // decompress
                    for (auto& level : m_levels)
                    {
                        CompressionStatus status;
                        u64 bytes = level.uncompressed_length;
                        Memory dest(data, bytes);

                        switch (m_supercompression)
                        {
                            case SUPERCOMPRESSION_ZSTANDARD:
                                status = zstd::decompress(dest, level.memory);
                                break;
                            case SUPERCOMPRESSION_ZLIB:
                                status = zlib::decompress(dest, level.memory);
                                break;
                        }

                        if (!status || status.size != bytes)
                        {
                            m_decompress_error = status ? std::string("supercompressed level size mismatch") : status.info;
                            return false;
                        }

                        printLine(Print::Debug, "* decompressed: {} bytes", status.size);

                        level.memory = dest;
                        data += level.uncompressed_length;
                    }
                }
            }

            return true;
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

    void registerImageCodecKTX2()
    {
        registerImageDecoder(createInterface, ".ktx2");
    }

} // namespace mango::image
