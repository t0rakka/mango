/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2025 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/system.hpp>
#include <mango/core/pointer.hpp>
#include <mango/image/image.hpp>

namespace
{
    using namespace mango;
    using namespace mango::image;

    // ------------------------------------------------------------
    // .dds information
    // ------------------------------------------------------------

    // Format information:
    // http://msdn.microsoft.com/en-us/library/windows/apps/jj651550.aspx
    // http://msdn.microsoft.com/en-us/library/windows/desktop/bb943991(v=vs.85).aspx
    //
    // Data Conversion Rules:
    // http://msdn.microsoft.com/en-us/library/windows/desktop/dd607323%28v=vs.85%29.aspx
    //
    // BC6H compression:
    // http://msdn.microsoft.com/en-us/library/windows/desktop/hh308952(v=vs.85).aspx

    // ------------------------------------------------------------
    // FOURCC
    // ------------------------------------------------------------

    enum
    {
        // chunks
        FOURCC_DDS          = u32_mask('D', 'D', 'S', ' '),
        FOURCC_GLI1         = u32_mask('G', 'L', 'I', '1'),
        FOURCC_DX10         = u32_mask('D', 'X', '1', '0'),

        // unorm
        FOURCC_R8G8B8       = 20,
        FOURCC_A8R8G8B8     = 21,
        FOURCC_X8R8G8B8     = 22,
        FOURCC_R5G6B5       = 23,
        FOURCC_X1R5G5B5     = 24,
        FOURCC_A1R5G5B5     = 25,
        FOURCC_A4R4G4B4     = 26,
        FOURCC_R3G3B2       = 27,
        FOURCC_A8           = 28,
        FOURCC_A8R3G3B2     = 29,
        FOURCC_X4R4G4B4     = 30,
        FOURCC_A2B10G10R10  = 31,
        FOURCC_A8B8G8R8     = 32,
        FOURCC_X8B8G8R8     = 33,
        FOURCC_G16R16       = 34,
        FOURCC_A2R10G10B10  = 35,
        FOURCC_A16B16G16R16 = 36,
        FOURCC_L8           = 50,
        FOURCC_A8L8         = 51,
        FOURCC_A4L4         = 52,

        // half
        FOURCC_R16F         = 111,
        FOURCC_GR16F        = 112,
        FOURCC_ABGR16F      = 113,

        // float
        FOURCC_R32F         = 114,
        FOURCC_GR32F        = 115,
        FOURCC_ABGR32F      = 116,
    };

    // ------------------------------------------------------------
    // DXGI / DX10
    // ------------------------------------------------------------

    enum : u32
    {
        DXGI_FORMAT_UNKNOWN                     = 0,
        DXGI_FORMAT_R32G32B32A32_TYPELESS       = 1,
        DXGI_FORMAT_R32G32B32A32_FLOAT          = 2,
        DXGI_FORMAT_R32G32B32A32_UINT           = 3,
        DXGI_FORMAT_R32G32B32A32_SINT           = 4,
        DXGI_FORMAT_R32G32B32_TYPELESS          = 5,
        DXGI_FORMAT_R32G32B32_FLOAT             = 6,
        DXGI_FORMAT_R32G32B32_UINT              = 7,
        DXGI_FORMAT_R32G32B32_SINT              = 8,
        DXGI_FORMAT_R16G16B16A16_TYPELESS       = 9,
        DXGI_FORMAT_R16G16B16A16_FLOAT          = 10,
        DXGI_FORMAT_R16G16B16A16_UNORM          = 11,
        DXGI_FORMAT_R16G16B16A16_UINT           = 12,
        DXGI_FORMAT_R16G16B16A16_SNORM          = 13,
        DXGI_FORMAT_R16G16B16A16_SINT           = 14,
        DXGI_FORMAT_R32G32_TYPELESS             = 15,
        DXGI_FORMAT_R32G32_FLOAT                = 16,
        DXGI_FORMAT_R32G32_UINT                 = 17,
        DXGI_FORMAT_R32G32_SINT                 = 18,
        DXGI_FORMAT_R32G8X24_TYPELESS           = 19,
        DXGI_FORMAT_D32_FLOAT_S8X24_UINT        = 20,
        DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS    = 21,
        DXGI_FORMAT_X32_TYPELESS_G8X24_UINT     = 22,
        DXGI_FORMAT_R10G10B10A2_TYPELESS        = 23,
        DXGI_FORMAT_R10G10B10A2_UNORM           = 24,
        DXGI_FORMAT_R10G10B10A2_UINT            = 25,
        DXGI_FORMAT_R11G11B10_FLOAT             = 26,
        DXGI_FORMAT_R8G8B8A8_TYPELESS           = 27,
        DXGI_FORMAT_R8G8B8A8_UNORM              = 28,
        DXGI_FORMAT_R8G8B8A8_UNORM_SRGB         = 29,
        DXGI_FORMAT_R8G8B8A8_UINT               = 30,
        DXGI_FORMAT_R8G8B8A8_SNORM              = 31,
        DXGI_FORMAT_R8G8B8A8_SINT               = 32,
        DXGI_FORMAT_R16G16_TYPELESS             = 33,
        DXGI_FORMAT_R16G16_FLOAT                = 34,
        DXGI_FORMAT_R16G16_UNORM                = 35,
        DXGI_FORMAT_R16G16_UINT                 = 36,
        DXGI_FORMAT_R16G16_SNORM                = 37,
        DXGI_FORMAT_R16G16_SINT                 = 38,
        DXGI_FORMAT_R32_TYPELESS                = 39,
        DXGI_FORMAT_D32_FLOAT                   = 40,
        DXGI_FORMAT_R32_FLOAT                   = 41,
        DXGI_FORMAT_R32_UINT                    = 42,
        DXGI_FORMAT_R32_SINT                    = 43,
        DXGI_FORMAT_R24G8_TYPELESS              = 44,
        DXGI_FORMAT_D24_UNORM_S8_UINT           = 45,
        DXGI_FORMAT_R24_UNORM_X8_TYPELESS       = 46,
        DXGI_FORMAT_X24_TYPELESS_G8_UINT        = 47,
        DXGI_FORMAT_R8G8_TYPELESS               = 48,
        DXGI_FORMAT_R8G8_UNORM                  = 49,
        DXGI_FORMAT_R8G8_UINT                   = 50,
        DXGI_FORMAT_R8G8_SNORM                  = 51,
        DXGI_FORMAT_R8G8_SINT                   = 52,
        DXGI_FORMAT_R16_TYPELESS                = 53,
        DXGI_FORMAT_R16_FLOAT                   = 54,
        DXGI_FORMAT_D16_UNORM                   = 55,
        DXGI_FORMAT_R16_UNORM                   = 56,
        DXGI_FORMAT_R16_UINT                    = 57,
        DXGI_FORMAT_R16_SNORM                   = 58,
        DXGI_FORMAT_R16_SINT                    = 59,
        DXGI_FORMAT_R8_TYPELESS                 = 60,
        DXGI_FORMAT_R8_UNORM                    = 61,
        DXGI_FORMAT_R8_UINT                     = 62,
        DXGI_FORMAT_R8_SNORM                    = 63,
        DXGI_FORMAT_R8_SINT                     = 64,
        DXGI_FORMAT_A8_UNORM                    = 65,
        DXGI_FORMAT_R1_UNORM                    = 66,
        DXGI_FORMAT_R9G9B9E5_SHAREDEXP          = 67,
        DXGI_FORMAT_R8G8_B8G8_UNORM             = 68,
        DXGI_FORMAT_G8R8_G8B8_UNORM             = 69,
        DXGI_FORMAT_BC1_TYPELESS                = 70,
        DXGI_FORMAT_BC1_UNORM                   = 71,
        DXGI_FORMAT_BC1_UNORM_SRGB              = 72,
        DXGI_FORMAT_BC2_TYPELESS                = 73,
        DXGI_FORMAT_BC2_UNORM                   = 74,
        DXGI_FORMAT_BC2_UNORM_SRGB              = 75,
        DXGI_FORMAT_BC3_TYPELESS                = 76,
        DXGI_FORMAT_BC3_UNORM                   = 77,
        DXGI_FORMAT_BC3_UNORM_SRGB              = 78,
        DXGI_FORMAT_BC4_TYPELESS                = 79,
        DXGI_FORMAT_BC4_UNORM                   = 80,
        DXGI_FORMAT_BC4_SNORM                   = 81,
        DXGI_FORMAT_BC5_TYPELESS                = 82,
        DXGI_FORMAT_BC5_UNORM                   = 83,
        DXGI_FORMAT_BC5_SNORM                   = 84,
        DXGI_FORMAT_B5G6R5_UNORM                = 85,
        DXGI_FORMAT_B5G5R5A1_UNORM              = 86,
        DXGI_FORMAT_B8G8R8A8_UNORM              = 87,
        DXGI_FORMAT_B8G8R8X8_UNORM              = 88,
        DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM  = 89,
        DXGI_FORMAT_B8G8R8A8_TYPELESS           = 90,
        DXGI_FORMAT_B8G8R8A8_UNORM_SRGB         = 91,
        DXGI_FORMAT_B8G8R8X8_TYPELESS           = 92,
        DXGI_FORMAT_B8G8R8X8_UNORM_SRGB         = 93,
        DXGI_FORMAT_BC6H_TYPELESS               = 94,
        DXGI_FORMAT_BC6H_UF16                   = 95,
        DXGI_FORMAT_BC6H_SF16                   = 96,
        DXGI_FORMAT_BC7_TYPELESS                = 97,
        DXGI_FORMAT_BC7_UNORM                   = 98,
        DXGI_FORMAT_BC7_UNORM_SRGB              = 99,
        DXGI_FORMAT_AYUV                        = 100,
        DXGI_FORMAT_Y410                        = 101,
        DXGI_FORMAT_Y416                        = 102,
        DXGI_FORMAT_NV12                        = 103,
        DXGI_FORMAT_P010                        = 104,
        DXGI_FORMAT_P016                        = 105,
        DXGI_FORMAT_420_OPAQUE                  = 106,
        DXGI_FORMAT_YUY2                        = 107,
        DXGI_FORMAT_Y210                        = 108,
        DXGI_FORMAT_Y216                        = 109,
        DXGI_FORMAT_NV11                        = 110,
        DXGI_FORMAT_AI44                        = 111,
        DXGI_FORMAT_IA44                        = 112,
        DXGI_FORMAT_P8                          = 113,
        DXGI_FORMAT_A8P8                        = 114,
        DXGI_FORMAT_B4G4R4A4_UNORM              = 115,

        DXGI_FORMAT_P208                        = 130,
        DXGI_FORMAT_V208                        = 131,
        DXGI_FORMAT_V408                        = 132,
        DXGI_FORMAT_ASTC_4X4_TYPELESS           = 133,
        DXGI_FORMAT_ASTC_4X4_UNORM              = 134,
        DXGI_FORMAT_ASTC_4X4_UNORM_SRGB         = 135,

        DXGI_FORMAT_ASTC_5X4_TYPELESS           = 137,
        DXGI_FORMAT_ASTC_5X4_UNORM              = 138,
        DXGI_FORMAT_ASTC_5X4_UNORM_SRGB         = 139,

        DXGI_FORMAT_ASTC_5X5_TYPELESS           = 141,
        DXGI_FORMAT_ASTC_5X5_UNORM              = 142,
        DXGI_FORMAT_ASTC_5X5_UNORM_SRGB         = 143,

        DXGI_FORMAT_ASTC_6X5_TYPELESS           = 145,
        DXGI_FORMAT_ASTC_6X5_UNORM              = 146,
        DXGI_FORMAT_ASTC_6X5_UNORM_SRGB         = 147,

        DXGI_FORMAT_ASTC_6X6_TYPELESS           = 149,
        DXGI_FORMAT_ASTC_6X6_UNORM              = 150,
        DXGI_FORMAT_ASTC_6X6_UNORM_SRGB         = 151,

        DXGI_FORMAT_ASTC_8X5_TYPELESS           = 153,
        DXGI_FORMAT_ASTC_8X5_UNORM              = 154,
        DXGI_FORMAT_ASTC_8X5_UNORM_SRGB         = 155,

        DXGI_FORMAT_ASTC_8X6_TYPELESS           = 157,
        DXGI_FORMAT_ASTC_8X6_UNORM              = 158,
        DXGI_FORMAT_ASTC_8X6_UNORM_SRGB         = 159,

        DXGI_FORMAT_ASTC_8X8_TYPELESS           = 161,
        DXGI_FORMAT_ASTC_8X8_UNORM              = 162,
        DXGI_FORMAT_ASTC_8X8_UNORM_SRGB         = 163,

        DXGI_FORMAT_ASTC_10X5_TYPELESS          = 165,
        DXGI_FORMAT_ASTC_10X5_UNORM             = 166,
        DXGI_FORMAT_ASTC_10X5_UNORM_SRGB        = 167,

        DXGI_FORMAT_ASTC_10X6_TYPELESS          = 169,
        DXGI_FORMAT_ASTC_10X6_UNORM             = 170,
        DXGI_FORMAT_ASTC_10X6_UNORM_SRGB        = 171,

        DXGI_FORMAT_ASTC_10X8_TYPELESS          = 173,
        DXGI_FORMAT_ASTC_10X8_UNORM             = 174,
        DXGI_FORMAT_ASTC_10X8_UNORM_SRGB        = 175,

        DXGI_FORMAT_ASTC_10X10_TYPELESS         = 177,
        DXGI_FORMAT_ASTC_10X10_UNORM            = 178,
        DXGI_FORMAT_ASTC_10X10_UNORM_SRGB       = 179,

        DXGI_FORMAT_ASTC_12X10_TYPELESS         = 181,
        DXGI_FORMAT_ASTC_12X10_UNORM            = 182,
        DXGI_FORMAT_ASTC_12X10_UNORM_SRGB       = 183,

        DXGI_FORMAT_ASTC_12X12_TYPELESS         = 185,
        DXGI_FORMAT_ASTC_12X12_UNORM            = 186,
        DXGI_FORMAT_ASTC_12X12_UNORM_SRGB       = 187,
    };

    struct FormatDXGI
    {
        u32 fourcc;
        u32 compression;
        Format format;
        bool srgb;
        const char* name;
    };

#define MAKE_FORMAT(bits, type, order, s0, s1, s2, s3) \
    Format(bits, Format::type, Format::order, s0, s1, s2, s3)

    const FormatDXGI g_dxgi_table [] =
    {
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, MAKE_FORMAT(128, NONE, RGBA, 32, 32, 32, 32), false, "R32G32B32A32_TYPELESS" },
        { 0, 0, MAKE_FORMAT(128, FLOAT32, RGBA, 32, 32, 32, 32), false, "R32G32B32A32_FLOAT" },
        { 0, 0, MAKE_FORMAT(128, UINT, RGBA, 32, 32, 32, 32), false, "R32G32B32A32_UINT" },
        { 0, 0, MAKE_FORMAT(128, SINT, RGBA, 32, 32, 32, 32), false, "R32G32B32A32_SINT" },
        { 0, 0, MAKE_FORMAT(96, NONE, RGB, 32, 32, 32, 0), false, "R32G32B32_TYPELESS" },
        { 0, 0, MAKE_FORMAT(96, FLOAT32, RGB, 32, 32, 32, 0), false, "R32G32B32_FLOAT" },
        { 0, 0, MAKE_FORMAT(96, UINT, RGB, 32, 32, 32, 0), false, "R32G32B32_UINT" },
        { 0, 0, MAKE_FORMAT(96, SINT, RGB, 32, 32, 32, 0), false, "R32G32B32_SINT" },
        { 0, 0, MAKE_FORMAT(64, NONE, RGBA, 16, 16, 16, 16), false, "R16G16B16A16_TYPELESS" },
        { 0, 0, MAKE_FORMAT(64, FLOAT16, RGBA, 16, 16, 16, 16), false, "R16G16B16A16_FLOAT" },
        { 0, 0, MAKE_FORMAT(64, UNORM, RGBA, 16, 16, 16, 16), false, "R16G16B16A16_UNORM" },
        { 0, 0, MAKE_FORMAT(64, UINT, RGBA, 16, 16, 16, 16), false, "R16G16B16A16_UINT" },
        { 0, 0, MAKE_FORMAT(64, SNORM, RGBA, 16, 16, 16, 16), false, "R16G16B16A16_SNORM" },
        { 0, 0, MAKE_FORMAT(64, SINT, RGBA, 16, 16, 16, 16), false, "R16G16B16A16_SINT" },
        { 0, 0, MAKE_FORMAT(64, NONE, RG, 32, 32, 0, 0), false, "R32G32_TYPELESS" },
        { 0, 0, MAKE_FORMAT(64, FLOAT32, RG, 32, 32, 0, 0), false, "R32G32_FLOAT" },
        { 0, 0, MAKE_FORMAT(64, UINT, RG, 32, 32, 0, 0), false, "R32G32_UINT" },
        { 0, 0, MAKE_FORMAT(64, SINT, RG, 32, 32, 0, 0), false, "R32G32_SINT" },
        { 0, 0, Format(), false, "R32G8X24_TYPELESS" }, // not supported
        { 0, 0, Format(), false, "D32_FLOAT_S8X24_UINT" }, // not supported
        { 0, 0, Format(), false, "R32_FLOAT_X8X24_TYPELESS" }, // not supported
        { 0, 0, Format(), false, "X32_TYPELESS_G8X24_UINT" }, // not supported
        { 0, 0, MAKE_FORMAT(32, NONE, RGBA, 10, 10, 10, 2), false, "R10G10B10A2_TYPELESS" },
        { 0, 0, MAKE_FORMAT(32, UNORM, RGBA, 10, 10, 10, 2), false, "R10G10B10A2_UNORM" },
        { 0, 0, MAKE_FORMAT(32, UINT, RGBA, 10, 10, 10, 2), false, "R10G10B10A2_UINT" },
        { 0, 0, Format(), false, "R11G11B10_FLOAT" }, // not supported
        { 0, 0, MAKE_FORMAT(32, NONE, RGBA, 8, 8, 8, 8), false, "R8G8B8A8_TYPELESS" },
        { 0, 0, MAKE_FORMAT(32, UNORM, RGBA, 8, 8, 8, 8), false, "R8G8B8A8_UNORM" },
        { 0, 0, MAKE_FORMAT(32, UNORM, RGBA, 8, 8, 8, 8), true, "R8G8B8A8_UNORM_SRGB" },
        { 0, 0, MAKE_FORMAT(32, UINT, RGBA, 8, 8, 8, 8), false, "R8G8B8A8_UINT" },
        { 0, 0, MAKE_FORMAT(32, SNORM, RGBA, 8, 8, 8, 8), false, "R8G8B8A8_SNORM" },
        { 0, 0, MAKE_FORMAT(32, SINT, RGBA, 8, 8, 8, 8), false, "R8G8B8A8_SINT" },
        { 0, 0, MAKE_FORMAT(32, NONE, RG, 16, 16, 0, 0), false, "R16G16_TYPELESS" },
        { 0, 0, MAKE_FORMAT(32, FLOAT16, RG, 16, 16, 0, 0), false, "R16G16_FLOAT" },
        { 0, 0, MAKE_FORMAT(32, UNORM, RG, 16, 16, 0, 0), false, "R16G16_UNORM" },
        { 0, 0, MAKE_FORMAT(32, UINT, RG, 16, 16, 0, 0), false, "R16G16_UINT" },
        { 0, 0, MAKE_FORMAT(32, SNORM, RG, 16, 16, 0, 0), false, "R16G16_SNORM" },
        { 0, 0, MAKE_FORMAT(32, SINT, RG, 16, 16, 0, 0), false, "R16G16_SINT" },
        { 0, 0, MAKE_FORMAT(32, NONE, R, 32, 0, 0, 0), false, "R32_TYPELESS" },
        { 0, 0, Format(), false, "D32_FLOAT" }, // not supported
        { 0, 0, MAKE_FORMAT(32, FLOAT32, R, 32, 0, 0, 0), false, "R32_FLOAT" },
        { 0, 0, MAKE_FORMAT(32, UINT, R, 32, 0, 0, 0), false, "R32_UINT" },
        { 0, 0, MAKE_FORMAT(32, SINT, R, 32, 0, 0, 0), false, "R32_SINT" },
        { 0, 0, MAKE_FORMAT(32, NONE, RG, 24, 8, 0, 0), false, "R24G8_TYPELESS" },
        { 0, 0, Format(), false, "D24_UNORM_S8_UINT" }, // not supported
        { 0, 0, Format(), false, "R24_UNORM_X8_TYPELESS" }, // not supported
        { 0, 0, Format(), false, "X24_TYPELESS_G8_UINT" }, // not supported
        { 0, 0, MAKE_FORMAT(16, NONE, RG, 8, 8, 0, 0), false, "R8G8_TYPELESS" },
        { 0, 0, MAKE_FORMAT(16, UNORM, RG, 8, 8, 0, 0), false, "R8G8_UNORM" },
        { 0, 0, MAKE_FORMAT(16, UINT, RG, 8, 8, 0, 0), false, "R8G8_UINT" },
        { 0, 0, MAKE_FORMAT(16, SNORM, RG, 8, 8, 0, 0), false, "R8G8_SNORM" },
        { 0, 0, MAKE_FORMAT(16, SINT, RG, 8, 8, 0, 0), false, "R8G8_SINT" },
        { 0, 0, MAKE_FORMAT(16, NONE, R, 16, 0, 0, 0), false, "R16_TYPELESS" },
        { 0, 0, MAKE_FORMAT(16, FLOAT16, R, 16, 0, 0, 0), false, "R16_FLOAT" },
        { 0, 0, Format(), false, "D16_UNORM" }, // not supported
        { 0, 0, MAKE_FORMAT(16, UNORM, R, 16, 0, 0, 0), false, "R16_UNORM" },
        { 0, 0, MAKE_FORMAT(16, UINT, R, 16, 0, 0, 0), false, "R16_UINT" },
        { 0, 0, MAKE_FORMAT(16, SNORM, R, 16, 0, 0, 0), false, "R16_SNORM" },
        { 0, 0, MAKE_FORMAT(16, SINT, R, 16, 0, 0, 0), false, "R16_SINT" },
        { 0, 0, MAKE_FORMAT(8, NONE, R, 8, 0, 0, 0), false, "R8_TYPELESS" },
        { 0, 0, MAKE_FORMAT(8, UNORM, R, 8, 0, 0, 0), false, "R8_UNORM" },
        { 0, 0, MAKE_FORMAT(8, UINT, R, 8, 0, 0, 0), false, "R8_UINT" },
        { 0, 0, MAKE_FORMAT(8, SNORM, R, 8, 0, 0, 0), false, "R8_SNORM" },
        { 0, 0, MAKE_FORMAT(8, SINT, R, 8, 0, 0, 0), false, "R8_SINT" },
        { 0, 0, MAKE_FORMAT(8, UNORM, A, 8, 0, 0, 0), false, "A8_UNORM" },
        { 0, 0, Format(), false, "R1_UNORM" }, // not supported
        { 0, TextureCompression::RGB9_E5, Format(), false, "R9G9B9E5_SHAREDEXP" },
        { 0, 0, Format(), false, "R8G8_B8G8_UNORM" },  // not supported: could be handled by FOURCC
        { 0, 0, Format(), false, "G8R8_G8B8_UNORM" },  // not supported: could be handled by FOURCC
        { FOURCC_DXT1, TextureCompression::BC1_UNORM, Format(), false, "BC1_TYPELESS" },
        { FOURCC_DXT1, TextureCompression::BC1_UNORM, Format(), false, "BC1_UNORM" },
        { FOURCC_DXT1, TextureCompression::BC1_UNORM_SRGB, Format(), true, "BC1_UNORM_SRGB" },
        { FOURCC_DXT3, TextureCompression::BC2_UNORM, Format(), false, "BC2_TYPELESS" },
        { FOURCC_DXT3, TextureCompression::BC2_UNORM, Format(), false, "BC2_UNORM" },
        { FOURCC_DXT3, TextureCompression::BC2_UNORM_SRGB, Format(), true, "BC2_UNORM_SRGB" },
        { FOURCC_DXT5, TextureCompression::BC3_UNORM, Format(), false, "BC3_TYPELESS" },
        { FOURCC_DXT5, TextureCompression::BC3_UNORM, Format(), false, "BC3_UNORM" },
        { FOURCC_DXT5, TextureCompression::BC3_UNORM_SRGB, Format(), true, "BC3_UNORM_SRGB" },
        { FOURCC_BC4U, TextureCompression::BC4_UNORM, Format(), false, "BC4_TYPELESS" },
        { FOURCC_BC4U, TextureCompression::BC4_UNORM, Format(), false, "BC4_UNORM" },
        { FOURCC_BC4S, TextureCompression::BC4_SNORM, Format(), false, "BC4_SNORM" },
        { FOURCC_BC5U, TextureCompression::BC5_UNORM, Format(), false, "BC5_TYPELESS" },
        { FOURCC_BC5U, TextureCompression::BC5_UNORM, Format(), false, "BC5_UNORM" },
        { FOURCC_BC5S, TextureCompression::BC5_SNORM, Format(), false, "BC5_SNORM" },
        { 0, 0, MAKE_FORMAT(16, UNORM, BGR, 5, 6, 5, 0), false, "B5G6R5_UNORM" },
        { 0, 0, MAKE_FORMAT(16, UNORM, BGRA, 5, 5, 5, 1), false, "B5G5R5A1_UNORM" },
        { 0, 0, MAKE_FORMAT(32, UNORM, BGRA, 8, 8, 8, 8), false, "B8G8R8A8_UNORM" },
        { 0, 0, MAKE_FORMAT(32, UNORM, BGRA, 8, 8, 8, 0), false, "B8G8R8X8_UNORM" },
        { 0, 0, Format(), false, "R10G10B10_XR_BIAS_A2_UNORM" }, // not supported
        { 0, 0, MAKE_FORMAT(32, NONE, BGRA, 8, 8, 8, 8), false, "B8G8R8A8_TYPELESS" },
        { 0, 0, MAKE_FORMAT(32, UNORM, BGRA, 8, 8, 8, 8), true, "B8G8R8A8_UNORM_SRGB" },
        { 0, 0, MAKE_FORMAT(32, NONE, BGRA, 8, 8, 8, 0), false, "B8G8R8X8_TYPELESS" },
        { 0, 0, MAKE_FORMAT(32, UNORM, BGRA, 8, 8, 8, 0), true, "B8G8R8X8_UNORM_SRGB" },
        { 0, TextureCompression::BC6H_UF16, Format(), false, "BC6H_TYPELESS" }, // not supported
        { 0, TextureCompression::BC6H_UF16, Format(), false, "BC6H_UF16" }, // not supported
        { 0, TextureCompression::BC6H_SF16, Format(), false, "BC6H_SF16" }, // not supported
        { 0, TextureCompression::BC7_UNORM, Format(), false, "BC7_TYPELESS" }, // not supported
        { 0, TextureCompression::BC7_UNORM, Format(), false, "BC7_UNORM" }, // not supported
        { 0, TextureCompression::BC7_UNORM_SRGB, Format(), true, "BC7_UNORM_SRGB" }, // not supported
        { 0, 0, Format(), false, "AYUV" }, // not supported
        { 0, 0, Format(), false, "Y410" }, // not supported
        { 0, 0, Format(), false, "Y416" }, // not supported
        { 0, 0, Format(), false, "NV12" }, // not supported
        { 0, 0, Format(), false, "P010" }, // not supported
        { 0, 0, Format(), false, "P016" }, // not supported
        { 0, 0, Format(), false, "420_OPAQUE" }, // not supported
        { FOURCC_YUY2, 0, Format(), false, "YUY2" },
        { 0, 0, Format(), false, "Y210" }, // not supported
        { 0, 0, Format(), false, "Y216" }, // not supported
        { 0, 0, Format(), false, "NV11" }, // not supported
        { 0, 0, Format(), false, "AI44" }, // not supported
        { 0, 0, Format(), false, "IA44" }, // not supported
        { 0, 0, Format(), false, "P8" }, // not supported
        { 0, 0, Format(), false, "A8P8" }, // not supported
        { 0, 0, MAKE_FORMAT(16, UNORM, BGRA, 4, 4, 4, 4), false, "B4G4R4A4_UNORM" },

        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },
        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, 0, Format(), false, "P208" }, // not supported
        { 0, 0, Format(), false, "V208" }, // not supported
        { 0, 0, Format(), false, "V408" }, // not supported

        { FOURCC_ASTC4x4, TextureCompression::ASTC_FLOAT_4x4, Format(), false, "ASTC_4X4_TYPELESS" },
        { FOURCC_ASTC4x4, TextureCompression::ASTC_UNORM_4x4, Format(), false, "ASTC_4X4_UNORM" },
        { FOURCC_ASTC4x4, TextureCompression::ASTC_SRGB_4x4, Format(), true,  "ASTC_4X4_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_FLOAT_5x4, Format(), false, "ASTC_5X4_TYPELESS" }, // 137
        { 0, TextureCompression::ASTC_UNORM_5x4, Format(), false, "ASTC_5X4_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_5x4, Format(), true,  "ASTC_5X4_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { FOURCC_ASTC5x5, TextureCompression::ASTC_UNORM_5x5, Format(), false, "ASTC_5X5_TYPELESS" }, // 141
        { FOURCC_ASTC5x5, TextureCompression::ASTC_UNORM_5x5, Format(), false, "ASTC_5X5_UNORM" },
        { FOURCC_ASTC5x5, TextureCompression::ASTC_SRGB_5x5, Format(), true,  "ASTC_5X5_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_UNORM_6x5, Format(), false, "ASTC_6X5_TYPELESS" }, // 145
        { 0, TextureCompression::ASTC_UNORM_6x5, Format(), false, "ASTC_6X5_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_6x5, Format(), true,  "ASTC_6X5_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { FOURCC_ASTC6x6, TextureCompression::ASTC_UNORM_6x6, Format(), false, "ASTC_6X6_TYPELESS" }, // 149
        { FOURCC_ASTC6x6, TextureCompression::ASTC_UNORM_6x6, Format(), false, "ASTC_6X6_UNORM" },
        { FOURCC_ASTC6x6, TextureCompression::ASTC_SRGB_6x6, Format(), true,  "ASTC_6X6_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { FOURCC_ASTC8x5, TextureCompression::ASTC_UNORM_8x5, Format(), false, "ASTC_8X5_TYPELESS" }, // 153
        { FOURCC_ASTC8x5, TextureCompression::ASTC_UNORM_8x5, Format(), false, "ASTC_8X5_UNORM" },
        { FOURCC_ASTC8x5, TextureCompression::ASTC_SRGB_8x5, Format(), true,  "ASTC_8X5_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { FOURCC_ASTC8x6, TextureCompression::ASTC_UNORM_8x6, Format(), false, "ASTC_8X6_TYPELESS" }, // 157
        { FOURCC_ASTC8x6, TextureCompression::ASTC_UNORM_8x6, Format(), false, "ASTC_8X6_UNORM" },
        { FOURCC_ASTC8x6, TextureCompression::ASTC_SRGB_8x6, Format(), true,  "ASTC_8X6_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_UNORM_8x8, Format(), false, "ASTC_8X8_TYPELESS" }, // 161
        { 0, TextureCompression::ASTC_UNORM_8x8, Format(), false, "ASTC_8X8_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_8x8, Format(), true,  "ASTC_8X8_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { FOURCC_ASTC10x5, TextureCompression::ASTC_UNORM_10x5, Format(), false, "ASTC_10X5_TYPELESS" }, // 165
        { FOURCC_ASTC10x5, TextureCompression::ASTC_UNORM_10x5, Format(), false, "ASTC_10X5_UNORM" },
        { FOURCC_ASTC10x5, TextureCompression::ASTC_SRGB_10x5, Format(), true,  "ASTC_10X5_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_UNORM_10x6, Format(), false, "ASTC_10X6_TYPELESS" }, // 169
        { 0, TextureCompression::ASTC_UNORM_10x6, Format(), false, "ASTC_10X6_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_10x6, Format(), true,  "ASTC_10X6_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_UNORM_10x8, Format(), false, "ASTC_10X8_TYPELESS" }, // 173
        { 0, TextureCompression::ASTC_UNORM_10x8, Format(), false, "ASTC_10X8_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_10x8, Format(), true,  "ASTC_10X8_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_UNORM_10x10, Format(), false, "ASTC_10X10_TYPELESS" }, // 177
        { 0, TextureCompression::ASTC_UNORM_10x10, Format(), false, "ASTC_10X10_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_10x10, Format(), true,  "ASTC_10X10_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_UNORM_12x10, Format(), false, "ASTC_12X10_TYPELESS" }, // 181
        { 0, TextureCompression::ASTC_UNORM_12x10, Format(), false, "ASTC_12X10_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_12x10, Format(), true,  "ASTC_12X10_UNORM_SRGB" },

        { 0, 0, Format(), false, "UNKNOWN" },

        { 0, TextureCompression::ASTC_UNORM_12x12, Format(), false, "ASTC_12X12_TYPELESS" }, // 185
        { 0, TextureCompression::ASTC_UNORM_12x12, Format(), false, "ASTC_12X12_UNORM" },
        { 0, TextureCompression::ASTC_SRGB_12x12, Format(), true,  "ASTC_12X12_UNORM_SRGB" },
    };

    // GLI's dxgi_format_gli uses a separate number space behind the GLI1 FourCC.
    // https://github.com/g-truc/gli/blob/3542f883/gli/dx.hpp#L294-L427
    // Scaled and integer channels share storage. Depth and stencil map to R and G.
    const Format g_gli_pixels[] =
    {
        Format(),                                                        // 0: undefined
        LinearFormat(64, Format::UINT, Format::R, 64),                   // 1: R64_UINT
        LinearFormat(64, Format::SINT, Format::R, 64),                   // 2: R64_SINT
        LinearFormat(64, Format::FLOAT64, Format::R, 64),                // 3: R64_FLOAT
        LinearFormat(128, Format::UINT, Format::RG, 64, 64),             // 4: R64G64_UINT
        LinearFormat(128, Format::SINT, Format::RG, 64, 64),             // 5: R64G64_SINT
        LinearFormat(128, Format::FLOAT64, Format::RG, 64, 64),          // 6: R64G64_FLOAT
        LinearFormat(192, Format::UINT, Format::RGB, 64, 64, 64),        // 7: R64G64B64_UINT
        LinearFormat(192, Format::SINT, Format::RGB, 64, 64, 64),        // 8: R64G64B64_SINT
        LinearFormat(192, Format::FLOAT64, Format::RGB, 64, 64, 64),     // 9: R64G64B64_FLOAT
        LinearFormat(256, Format::UINT, Format::RGBA, 64, 64, 64, 64),   // 10: R64G64B64A64_UINT
        LinearFormat(256, Format::SINT, Format::RGBA, 64, 64, 64, 64),   // 11: R64G64B64A64_SINT
        LinearFormat(256, Format::FLOAT64, Format::RGBA, 64, 64, 64, 64), // 12: R64G64B64A64_FLOAT
        LinearFormat(8, Format::UNORM, Format::RG, 4, 4),                // 13: RG4_UNORM
        LinearFormat(16, Format::UNORM, Format::RGBA, 4, 4, 4, 4),       // 14: RGBA4_UNORM
        LinearFormat(16, Format::UNORM, Format::RGB, 5, 6, 5),           // 15: R5G6B5_UNORM
        LinearFormat(16, Format::UNORM, Format::RGBA, 5, 5, 5, 1),       // 16: R5G5B5A1_UNORM
        LinearFormat(16, Format::UNORM, Format::BGRA, 5, 5, 5, 1),       // 17: A1B5G5R5_UNORM
        Format(8, Format::UNORM, Format::R, 8),                          // 18: R8_SRGB
        LinearFormat(8, Format::UINT, Format::R, 8),                     // 19: R8_USCALED
        LinearFormat(8, Format::SINT, Format::R, 8),                     // 20: R8_SSCALED
        Format(16, Format::UNORM, Format::RG, 8, 8),                     // 21: R8G8_SRGB
        LinearFormat(16, Format::UINT, Format::RG, 8, 8),                // 22: R8G8_USCALED
        LinearFormat(16, Format::SINT, Format::RG, 8, 8),                // 23: R8G8_SSCALED
        LinearFormat(24, Format::UNORM, Format::RGB, 8, 8, 8),           // 24: R8G8B8_UNORM
        LinearFormat(24, Format::SNORM, Format::RGB, 8, 8, 8),           // 25: R8G8B8_SNORM
        LinearFormat(24, Format::UINT, Format::RGB, 8, 8, 8),            // 26: R8G8B8_USCALED
        LinearFormat(24, Format::SINT, Format::RGB, 8, 8, 8),            // 27: R8G8B8_SSCALED
        LinearFormat(24, Format::UINT, Format::RGB, 8, 8, 8),            // 28: R8G8B8_UINT
        LinearFormat(24, Format::SINT, Format::RGB, 8, 8, 8),            // 29: R8G8B8_SINT
        Format(24, Format::UNORM, Format::RGB, 8, 8, 8),                 // 30: R8G8B8_SRGB
        LinearFormat(24, Format::UNORM, Format::BGR, 8, 8, 8),           // 31: B8G8R8_UNORM
        LinearFormat(24, Format::SNORM, Format::BGR, 8, 8, 8),           // 32: B8G8R8_SNORM
        LinearFormat(24, Format::UINT, Format::BGR, 8, 8, 8),            // 33: B8G8R8_USCALED
        LinearFormat(24, Format::SINT, Format::BGR, 8, 8, 8),            // 34: B8G8R8_SSCALED
        LinearFormat(24, Format::UINT, Format::BGR, 8, 8, 8),            // 35: B8G8R8_UINT
        LinearFormat(24, Format::SINT, Format::BGR, 8, 8, 8),            // 36: B8G8R8_SINT
        Format(24, Format::UNORM, Format::BGR, 8, 8, 8),                 // 37: B8G8R8_SRGB
        LinearFormat(32, Format::UINT, Format::RGBA, 8, 8, 8, 8),        // 38: R8G8B8A8_USCALED
        LinearFormat(32, Format::SINT, Format::RGBA, 8, 8, 8, 8),        // 39: R8G8B8A8_SSCALED
        LinearFormat(32, Format::SNORM, Format::BGRA, 8, 8, 8, 8),       // 40: B8G8R8A8_SNORM
        LinearFormat(32, Format::UINT, Format::BGRA, 8, 8, 8, 8),        // 41: B8G8R8A8_USCALED
        LinearFormat(32, Format::SINT, Format::BGRA, 8, 8, 8, 8),        // 42: B8G8R8A8_SSCALED
        LinearFormat(32, Format::UINT, Format::BGRA, 8, 8, 8, 8),        // 43: B8G8R8A8_UINT
        LinearFormat(32, Format::SINT, Format::BGRA, 8, 8, 8, 8),        // 44: B8G8R8A8_SINT
        LinearFormat(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8),       // 45: R8G8B8A8_PACK_UNORM
        LinearFormat(32, Format::SNORM, Format::RGBA, 8, 8, 8, 8),       // 46: R8G8B8A8_PACK_SNORM
        LinearFormat(32, Format::UINT, Format::RGBA, 8, 8, 8, 8),        // 47: R8G8B8A8_PACK_USCALED
        LinearFormat(32, Format::SINT, Format::RGBA, 8, 8, 8, 8),        // 48: R8G8B8A8_PACK_SSCALED
        LinearFormat(32, Format::UINT, Format::RGBA, 8, 8, 8, 8),        // 49: R8G8B8A8_PACK_UINT
        LinearFormat(32, Format::SINT, Format::RGBA, 8, 8, 8, 8),        // 50: R8G8B8A8_PACK_SINT
        Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8),             // 51: R8G8B8A8_PACK_SRGB
        LinearFormat(32, Format::SNORM, Format::RGBA, 10, 10, 10, 2),    // 52: R10G10B10A2_SNORM
        LinearFormat(32, Format::UINT, Format::RGBA, 10, 10, 10, 2),     // 53: R10G10B10A2_USCALED
        LinearFormat(32, Format::SINT, Format::RGBA, 10, 10, 10, 2),     // 54: R10G10B10A2_SSCALED
        LinearFormat(32, Format::SINT, Format::RGBA, 10, 10, 10, 2),     // 55: R10G10B10A2_SINT
        LinearFormat(32, Format::UNORM, Format::BGRA, 10, 10, 10, 2),    // 56: B10G10R10A2_UNORM
        LinearFormat(32, Format::SNORM, Format::BGRA, 10, 10, 10, 2),    // 57: B10G10R10A2_SNORM
        LinearFormat(32, Format::UINT, Format::BGRA, 10, 10, 10, 2),     // 58: B10G10R10A2_USCALED
        LinearFormat(32, Format::SINT, Format::BGRA, 10, 10, 10, 2),     // 59: B10G10R10A2_SSCALED
        LinearFormat(32, Format::UINT, Format::BGRA, 10, 10, 10, 2),     // 60: B10G10R10A2_UINT
        LinearFormat(32, Format::SINT, Format::BGRA, 10, 10, 10, 2),     // 61: B10G10R10A2_SINT
        LinearFormat(16, Format::UINT, Format::R, 16),                   // 62: R16_USCALED
        LinearFormat(16, Format::SINT, Format::R, 16),                   // 63: R16_SSCALED
        LinearFormat(32, Format::UINT, Format::RG, 16, 16),              // 64: R16G16_USCALED
        LinearFormat(32, Format::SINT, Format::RG, 16, 16),              // 65: R16G16_SSCALED
        LinearFormat(48, Format::UNORM, Format::RGB, 16, 16, 16),        // 66: R16G16B16_UNORM
        LinearFormat(48, Format::SNORM, Format::RGB, 16, 16, 16),        // 67: R16G16B16_SNORM
        LinearFormat(48, Format::UINT, Format::RGB, 16, 16, 16),         // 68: R16G16B16_USCALED
        LinearFormat(48, Format::SINT, Format::RGB, 16, 16, 16),         // 69: R16G16B16_SSCALED
        LinearFormat(48, Format::UINT, Format::RGB, 16, 16, 16),         // 70: R16G16B16_UINT
        LinearFormat(48, Format::SINT, Format::RGB, 16, 16, 16),         // 71: R16G16B16_SINT
        LinearFormat(48, Format::FLOAT16, Format::RGB, 16, 16, 16),      // 72: R16G16B16_FLOAT
        LinearFormat(64, Format::UINT, Format::RGBA, 16, 16, 16, 16),    // 73: R16G16B16A16_USCALED
        LinearFormat(64, Format::SINT, Format::RGBA, 16, 16, 16, 16),    // 74: R16G16B16A16_SSCALED
        LinearFormat(8, Format::UINT, Format::R, 8),                     // 75: S8_UINT
        LinearFormat(24, Format::UNORM, Format::RG, 16, 8),              // 76: D16_UNORM_S8_UINT
        LinearFormat(32, Format::UNORM, Format::R, 24),                  // 77: D24_UNORM
        LuminanceFormat(8, Format::UNORM, 8, 0, Format::LINEAR),         // 78: L8_UNORM
        LinearFormat(8, Format::UNORM, Format::A, 8),                    // 79: A8_UNORM
        LuminanceFormat(16, Format::UNORM, 8, 8, Format::LINEAR),        // 80: LA8_UNORM
        LuminanceFormat(16, Format::UNORM, 16, 0, Format::LINEAR),       // 81: L16_UNORM
        LinearFormat(16, Format::UNORM, Format::A, 16),                  // 82: A16_UNORM
        LuminanceFormat(32, Format::UNORM, 16, 16, Format::LINEAR),      // 83: LA16_UNORM
        LinearFormat(8, Format::UNORM, Format::RGB, 3, 3, 2),            // 84: R3G3B2_UNORM
    };

    // The GLI enum names for PVRTC2 describe four words. Each word is 8 bytes.
    constexpr u32 gli_block_first = 85;
    constexpr u32 g_gli_blocks[] =
    {
        TextureCompression::BC1_UNORM,                       // 85: BC1_RGB_UNORM
        TextureCompression::BC1_UNORM_SRGB,                  // 86: BC1_RGB_SRGB
        TextureCompression::ETC2_RGB,                        // 87: RGB_ETC2_UNORM
        TextureCompression::ETC2_SRGB,                       // 88: RGB_ETC2_SRGB
        TextureCompression::ETC2_RGB_ALPHA1,                 // 89: RGBA_ETC2_A1_UNORM
        TextureCompression::ETC2_SRGB_ALPHA1,                // 90: RGBA_ETC2_A1_SRGB
        TextureCompression::ETC2_RGBA,                       // 91: RGBA_ETC2_UNORM
        TextureCompression::ETC2_SRGB_ALPHA8,                // 92: RGBA_ETC2_SRGB
        TextureCompression::EAC_R11,                         // 93: R11_EAC_UNORM
        TextureCompression::EAC_SIGNED_R11,                  // 94: R11_EAC_SNORM
        TextureCompression::EAC_RG11,                        // 95: RG11_EAC_UNORM
        TextureCompression::EAC_SIGNED_RG11,                 // 96: RG11_EAC_SNORM
        TextureCompression::PVRTC_RGB_4BPP,                  // 97: RGB_PVRTC1_8X8_UNORM
        TextureCompression::PVRTC_SRGB_4BPP,                 // 98: RGB_PVRTC1_8X8_SRGB
        TextureCompression::PVRTC_RGB_2BPP,                  // 99: RGB_PVRTC1_16X8_UNORM
        TextureCompression::PVRTC_SRGB_2BPP,                 // 100: RGB_PVRTC1_16X8_SRGB
        TextureCompression::PVRTC_RGBA_4BPP,                 // 101: RGBA_PVRTC1_8X8_UNORM
        TextureCompression::PVRTC_SRGB_ALPHA_4BPP,           // 102: RGBA_PVRTC1_8X8_SRGB
        TextureCompression::PVRTC_RGBA_2BPP,                 // 103: RGBA_PVRTC1_16X8_UNORM
        TextureCompression::PVRTC_SRGB_ALPHA_2BPP,           // 104: RGBA_PVRTC1_16X8_SRGB
        TextureCompression::PVRTC2_RGBA_4BPP,                // 105: RGBA_PVRTC2_8X8_UNORM
        TextureCompression::PVRTC2_4BPP_SRGB_BLOCK_IMG,      // 106: RGBA_PVRTC2_8X8_SRGB
        TextureCompression::PVRTC2_RGBA_2BPP,                // 107: RGBA_PVRTC2_16X8_UNORM
        TextureCompression::PVRTC2_2BPP_SRGB_BLOCK_IMG,      // 108: RGBA_PVRTC2_16X8_SRGB
        TextureCompression::ETC1_RGB,                        // 109: RGB_ETC_UNORM
        TextureCompression::ATC_RGB,                         // 110: RGB_ATC_UNORM
        TextureCompression::ATC_RGBA_EXPLICIT_ALPHA,         // 111: RGBA_ATCA_UNORM
        TextureCompression::ATC_RGBA_INTERPOLATED_ALPHA,     // 112: RGBA_ATCI_UNORM
    };
    static_assert(std::size(g_gli_pixels) == gli_block_first);

    struct HeaderDX10
    {
        u32 dxgiFormat;
        u32 resourceDimension;
        u32 miscFlag;
        u32 arraySize;
        u32 reserved;

        const u8* read(LittleEndianConstPointer p)
        {
            dxgiFormat = p.read32();
            resourceDimension = p.read32();
            miscFlag = p.read32();
            arraySize = p.read32();
            reserved = p.read32();
            return p;
        }
    };

    u32 fourcc_to_compression(u32 fourcc)
    {
        u32 compression = TextureCompression::NONE;

        switch (fourcc)
        {
            case FOURCC_DXT1:
                compression = TextureCompression::DXT1;
                break;
            case FOURCC_DXT2:
            case FOURCC_DXT3:
                compression = TextureCompression::DXT3;
                break;
            case FOURCC_DXT4:
            case FOURCC_DXT5:
            case FOURCC_RXGB:
                compression = TextureCompression::DXT5;
                break;
            case FOURCC_ATI1:
            case FOURCC_AT1N:
            case FOURCC_3DC1:
            case FOURCC_BC4U:
                compression = TextureCompression::RGTC1_RED;
                break;
            case FOURCC_BC4S:
                compression = TextureCompression::RGTC1_SIGNED_RED;
                break;
            case FOURCC_ATI2:
            case FOURCC_AT2N:
            case FOURCC_3DC2:
            case FOURCC_BC5U:
                compression = TextureCompression::RGTC2_RG;
                break;
            case FOURCC_BC5S:
                compression = TextureCompression::RGTC2_SIGNED_RG;
                break;
            case FOURCC_BC6H:
                compression = TextureCompression::BPTC_RGB_UNSIGNED_FLOAT;
                break;
            case FOURCC_BC7U:
                compression = TextureCompression::BPTC_RGBA_UNORM;
                break;
            case FOURCC_PTC1:
                compression = TextureCompression::PVRTC_RGB_2BPP;
                break;
            case FOURCC_PTC2:
                compression = TextureCompression::PVRTC_RGBA_2BPP;
                break;
            case FOURCC_PTC3:
                compression = TextureCompression::PVRTC_RGB_4BPP;
                break;
            case FOURCC_PTC4:
                compression = TextureCompression::PVRTC_RGBA_4BPP;
                break;
            case FOURCC_UYVY:
                compression = TextureCompression::UYVY;
                break;
            case FOURCC_YUY2:
                compression = TextureCompression::YUY2;
                break;
            case FOURCC_G8R8G8B8:
                compression = TextureCompression::G8R8G8B8;
                break;
            case FOURCC_R8G8B8G8:
                compression = TextureCompression::R8G8B8G8;
                break;
            case FOURCC_ASTC4x4:
                compression = TextureCompression::ASTC_SRGB_4x4;
                break;
            case FOURCC_ASTC5x5:
                compression = TextureCompression::ASTC_SRGB_5x5;
                break;
            case FOURCC_ASTC6x6:
                compression = TextureCompression::ASTC_SRGB_6x6;
                break;
            case FOURCC_ASTC8x5:
                compression = TextureCompression::ASTC_SRGB_8x5;
                break;
            case FOURCC_ASTC8x6:
                compression = TextureCompression::ASTC_SRGB_8x6;
                break;
            case FOURCC_ASTC10x5:
                compression = TextureCompression::ASTC_SRGB_10x5;
                break;
            case FOURCC_ATC:
                compression = TextureCompression::ATC_RGB;
                break;
            case FOURCC_ATCE:
                compression = TextureCompression::ATC_RGBA_EXPLICIT_ALPHA;
                break;
            case FOURCC_ATCI:
                compression = TextureCompression::ATC_RGBA_INTERPOLATED_ALPHA;
                break;
            case FOURCC_ETC:
            case FOURCC_ETC1:
                compression = TextureCompression::ETC1_RGB;
                break;
            case FOURCC_ETC2:
                compression = TextureCompression::ETC2_RGB;
                break;
            case FOURCC_ET2A:
                compression = TextureCompression::ETC2_RGB_ALPHA1;
                break;
        }

        return compression;
    }

    // ------------------------------------------------------------
    // DDS
    // ------------------------------------------------------------

    enum : u32
    {
        DDSD_CAPS           = 0x00000001,
        DDSD_HEIGHT         = 0x00000002,
        DDSD_WIDTH          = 0x00000004,
        DDSD_PITCH          = 0x00000008,
        DDSD_PIXELFORMAT    = 0x00001000,
        DDSD_MIPMAPCOUNT    = 0x00020000,
        DDSD_LINEARSIZE     = 0x00080000,
        DDSD_DEPTH          = 0x00800000
    };

    enum : u32
    {
        DDPF_ALPHA          = 0x00000001,
        DDPF_ALPHAONLY      = 0x00000002,
        DDPF_FOURCC         = 0x00000004,
        DDPF_PALETTE        = 0x00000020,
        DDPF_RGB            = 0x00000040,
        DDPF_YUV            = 0x00000200,
        DDPF_LUMINANCE      = 0x00020000,
        DDPF_NORMAL         = 0x80000000
    };

    enum : u32
    {
        DDSCAPS_COMPLEX     = 0x00000008,
        DDSCAPS_TEXTURE     = 0x00001000,
        DDSCAPS_MIPMAP      = 0x00400000
    };

    enum : u32
    {
        DDSCAPS2_CUBEMAP            = 0x00000200,
        DDSCAPS2_CUBEMAP_POSITIVEX  = 0x00000400,
        DDSCAPS2_CUBEMAP_NEGATIVEX  = 0x00000800,
        DDSCAPS2_CUBEMAP_POSITIVEY  = 0x00001000,
        DDSCAPS2_CUBEMAP_NEGATIVEY  = 0x00002000,
        DDSCAPS2_CUBEMAP_POSITIVEZ  = 0x00004000,
        DDSCAPS2_CUBEMAP_NEGATIVEZ  = 0x00008000,
        DDSCAPS2_CUBEMAP_ALLFACES   = 0x0000fc00,
        DDSCAPS2_VOLUME             = 0x00200000
    };

    struct FormatDDS
    {
        u32 size;
        u32 flags;
        u32 fourCC;
        u32 rgbBitCount;
        u32 rBitMask;
        u32 gBitMask;
        u32 bBitMask;
        u32 aBitMask;

        Format format;
        u32 compression = TextureCompression::NONE;
        bool premultiplied = false;

        const char* error = nullptr;

        void processFourCC()
        {
            char temp[4];
            ustore32(temp, fourCC);
            printLine(Print::Debug, ".dds fourcc: {:c}{:c}{:c}{:c}", temp[0], temp[1], temp[2], temp[3]);

            bool preserve_fourcc = false;

            switch (fourCC)
            {
                case FOURCC_GLI1:
                case FOURCC_DX10:
                    format = Format();
                    compression = TextureCompression::NONE;
                    preserve_fourcc = true;
                    break;

                case FOURCC_R8G8B8:
                    format = Format(24, Format::UNORM, Format::BGR, 8, 8, 8, 0);
                    break;
                case FOURCC_A8R8G8B8:
                    format = Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8);
                    break;
                case FOURCC_X8R8G8B8:
                    format = Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 0);
                    break;
                case FOURCC_R5G6B5:
                    format = Format(16, Format::UNORM, Format::BGR, 5, 6, 5, 0);
                    break;
                case FOURCC_X1R5G5B5:
                    format = Format(16, Format::UNORM, Format::BGRA, 5, 5, 5, 0);
                    break;
                case FOURCC_A1R5G5B5:
                    format = Format(16, Format::UNORM, Format::BGRA, 5, 5, 5, 1);
                    break;
                case FOURCC_A4R4G4B4:
                    format = Format(16, Format::UNORM, Format::BGRA, 4, 4, 4, 4);
                    break;
                case FOURCC_R3G3B2:
                    format = Format(8, Format::UNORM, Format::BGR, 2, 3, 3, 0);
                    break;
                case FOURCC_A8:
                    format = Format(8, Format::UNORM, Format::A, 0, 0, 0, 8);
                    break;
                case FOURCC_A8R3G3B2:
                    format = Format(16, Format::UNORM, Format::BGRA, 2, 3, 3, 8);
                    break;
                case FOURCC_X4R4G4B4:
                    format = Format(16, Format::UNORM, Format::BGRA, 4, 4, 4, 0);
                    break;
                case FOURCC_A2B10G10R10:
                    format = Format(32, Format::UNORM, Format::RGBA, 10, 10, 10, 2);
                    break;
                case FOURCC_A8B8G8R8:
                    format = Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
                    break;
                case FOURCC_X8B8G8R8:
                    format = Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 0);
                    break;
                case FOURCC_G16R16:
                    format = Format(32, Format::UNORM, Format::RG, 16, 16, 0, 0);
                    break;
                case FOURCC_A2R10G10B10:
                    format = Format(32, Format::UNORM, Format::BGRA, 10, 10, 10, 2);
                    break;
                case FOURCC_A16B16G16R16:
                    format = Format(64, Format::UNORM, Format::RGBA, 16, 16, 16, 16);
                    break;
                case FOURCC_L8:
                    format = LuminanceFormat(8, Format::UNORM, 8, 0);
                    break;
                case FOURCC_A8L8:
                    format = LuminanceFormat(16, Format::UNORM, 8, 8);
                    break;
                case FOURCC_A4L4:
                    format = LuminanceFormat(8, Format::UNORM, 4, 4);
                    break;

                case FOURCC_R16F:
                    format = MAKE_FORMAT(16, FLOAT16, R, 16, 0, 0, 0);
                    break;
                case FOURCC_GR16F:
                    format = MAKE_FORMAT(32, FLOAT16, RG, 16, 16, 0, 0);
                    break;
                case FOURCC_ABGR16F:
                    format = MAKE_FORMAT(64, FLOAT16, RGBA, 16, 16, 16, 16);
                    break;

                case FOURCC_R32F:
                    format = MAKE_FORMAT(32, FLOAT32, R, 32, 0, 0, 0);
                    break;
                case FOURCC_GR32F:
                    format = MAKE_FORMAT(64, FLOAT32, RG, 32, 32, 0, 0);
                    break;
                case FOURCC_ABGR32F:
                    format = MAKE_FORMAT(128, FLOAT32, RGBA, 32, 32, 32, 32);
                    break;

                case FOURCC_PTC2:
                    compression = TextureCompression::PVRTC_RGB_2BPP;
                    break;

                case FOURCC_DXT1:
                    if (flags & DDPF_ALPHA)
                    {
                        compression = TextureCompression::DXT1_ALPHA1;
                    }
                    else
                    {
                        compression = TextureCompression::DXT1;
                    }
                    break;

                case FOURCC_DXT2:
                case FOURCC_DXT3:
                case FOURCC_DXT4:
                case FOURCC_DXT5:
                case FOURCC_BC4U:
                case FOURCC_BC4S:
                case FOURCC_ATI1:
                case FOURCC_AT1N:
                case FOURCC_BC5U:
                case FOURCC_BC5S:
                case FOURCC_ATI2:
                case FOURCC_AT2N:
                case FOURCC_UYVY:
                case FOURCC_YUY2:
                case FOURCC_RXGB:
                case FOURCC_G8R8G8B8:
                case FOURCC_R8G8B8G8:
                case FOURCC_ASTC4x4:
                case FOURCC_ASTC5x5:
                case FOURCC_ASTC6x6:
                case FOURCC_ASTC8x5:
                case FOURCC_ASTC8x6:
                case FOURCC_ASTC10x5:
                    if (fourCC == FOURCC_DXT2 || fourCC == FOURCC_DXT4)
                        premultiplied = true;
                    compression = fourcc_to_compression(fourCC);
                    break;

                default:
                    preserve_fourcc = true;
                    error = "Unsupported fourcc.";
                    break;
            }

            if (!preserve_fourcc)
            {
                // mark fourcc as consumed (format has been evaluated with it)
                fourCC = 0;
            }
        }

        const u8* read(LittleEndianConstPointer p)
        {
            size = p.read32();
            if (size != 32)
            {
                error = "Incorrect format size.";
                return nullptr;
            }

            flags = p.read32();
            fourCC = p.read32();
            rgbBitCount = p.read32();
            rBitMask = p.read32();
            gBitMask = p.read32();
            bBitMask = p.read32();
            aBitMask = p.read32();

            printLine(Print::Debug, ".dds format: [bits: {}, red: {}, green: {}, blue: {}, alpha: {}]",
                rgbBitCount,
                u32_popcnt(rBitMask),
                u32_popcnt(gBitMask),
                u32_popcnt(bBitMask),
                u32_popcnt(aBitMask));
            printLine(Print::Debug, ".dds flags: {:08x}", flags);

            if (flags & DDPF_FOURCC)
            {
                processFourCC();
            }
            else
            {
                const u32 alphaMask = flags & DDPF_ALPHA ? aBitMask : 0;

                compression = TextureCompression::NONE;

                if (flags & DDPF_RGB)
                {
                    format = Format(rgbBitCount, rBitMask, gBitMask, bBitMask, alphaMask);
                }
                else if (flags & DDPF_LUMINANCE)
                {
                    format = LuminanceFormat(rgbBitCount, rBitMask, alphaMask);
                }
                else if (flags & DDPF_ALPHAONLY)
                {
                    format = LuminanceFormat(rgbBitCount, 0, aBitMask);
                }
                else if (flags & DDPF_YUV)
                {
                    error = "Unsupported mode (YUV).";
                }
                else if (flags & DDPF_PALETTE)
                {
                    error = "Unsupported mode (PALETTE).";
                }
                else
                {
                    error = "Unknown mode.";
                }
            }

            return p;
        }
    };

    struct HeaderDDS
    {
        u32 size;
        u32 flags;
        u32 height;
        u32 width;
        u32 pitchOrLinearSize;
        u32 depth;
        u32 mipMapCount;
        FormatDDS pixelFormat;
        u32 caps;
        u32 caps2;
        u32 caps3;
        u32 caps4;

        ImageHeader header;
        TextureCompression info;

        const u8* data = nullptr;
        const u8* data_end = nullptr;

        int gliPVRTC1Width = 0; // GLI groups PVRTC1 words in 8x8 or 16x8 tiles.

        void processGLI1(u32 id)
        {
            pixelFormat.fourCC = 0;
            if (id > 0 && id < gli_block_first)
            {
                pixelFormat.format = g_gli_pixels[id];
                header.linear = pixelFormat.format.isLinear();
            }
            else if (id >= gli_block_first && id - gli_block_first < std::size(g_gli_blocks))
            {
                pixelFormat.compression = g_gli_blocks[id - gli_block_first];
                if (id >= 97 && id <= 104)
                    gliPVRTC1Width = (id == 99 || id == 100 || id == 103 || id == 104) ? 16 : 8;
            }
            else
            {
                header.setError("[ImageDecoder.DDS] Unsupported GLI1 format ({}).", id);
            }
        }

        void processDX10(const HeaderDX10& header10)
        {
            printLine(Print::Debug, "DXGI format: {}", header10.dxgiFormat);

            if (header10.dxgiFormat >= u32(std::size(g_dxgi_table)))
            {
                header.setError("[ImageDecoder.DDS] DXGI index out of range.");
                return;
            }
            else if (!header10.dxgiFormat)
            {
                header.setError("[ImageDecoder.DDS] DX10 header specifies DXGI_FORMAT_UNKNOWN.");
                return;
            }

            const FormatDXGI& dxgi = g_dxgi_table[header10.dxgiFormat];

            if (dxgi.compression)
            {
                pixelFormat.fourCC = 0;
                pixelFormat.compression = dxgi.compression;
                return;
            }

            if (dxgi.fourcc)
            {
                pixelFormat.fourCC = dxgi.fourcc;
                pixelFormat.processFourCC();
                return;
            }

            if (!dxgi.format.bits)
            {
                header.setError("[ImageDecoder.DDS] DXGI format ({}) not supported.", header10.dxgiFormat);
                return;
            }

            pixelFormat.fourCC = 0;
            pixelFormat.compression = TextureCompression::NONE;

            header.linear = !dxgi.srgb;

            switch (dxgi.format.type)
            {
                case Format::FLOAT16:
                case Format::FLOAT32:
                case Format::UNORM:
                    pixelFormat.format = dxgi.format;
                    break;

                case Format::NONE:
                case Format::UINT:
                case Format::SINT:
                case Format::SNORM:
                case Format::FLOAT64:
                    header.setError("[ImageDecoder.DDS] DXGI format type not supported.");
                    return;
            }
        }

        void read(LittleEndianConstPointer p, const u8* end)
        {
            u32 magic = p.read32();
            if (magic != FOURCC_DDS)
            {
                header.setError("[ImageDecoder.DDS] Incorrect header.");
                return;
            }

            size = p.read32();
            if (size != 124)
            {
                header.setError("[ImageDecoder.DDS] Incorrect header size.");
                return;
            }

            flags = p.read32();
            height = p.read32();
            width = p.read32();
            pitchOrLinearSize = p.read32();
            depth = p.read32();
            mipMapCount = p.read32();
            p += 44;

            p = pixelFormat.read(p);
            if (pixelFormat.error)
            {
                header.setError("[ImageDecoder.DDS] %s", pixelFormat.error);
                return;
            }

            caps = p.read32();
            caps2 = p.read32();
            caps3 = p.read32();
            caps4 = p.read32();
            p += 4;

            printLine(Print::Debug, ".dds image: [{} x {}]", width, height);
            printLine(Print::Debug, "     depth: {}, mips: {}", depth, mipMapCount);

            if (pixelFormat.flags & DDPF_FOURCC)
            {
                if (pixelFormat.fourCC == FOURCC_DX10 || pixelFormat.fourCC == FOURCC_GLI1)
                {
                    if (end - p < 20)
                    {
                        header.setError("[ImageDecoder.DDS] Truncated extended header.");
                        return;
                    }
                    HeaderDX10 header10;
                    p = header10.read(p);
                    if (header10.arraySize > 1)
                    {
                        header.setError("[ImageDecoder.DDS] Arrays are not supported.");
                        return;
                    }
                    if (pixelFormat.fourCC == FOURCC_GLI1)
                        processGLI1(header10.dxgiFormat);
                    else
                        processDX10(header10);
                    if (!header)
                        return;
                }
            }

            data = p;
            data_end = end;

            if (!isValidImageDecodeDimensions(int(width), int(height)))
            {
                header.setError("[ImageDecoder.DDS] Incorrect image dimensions ({} x {}).", width, height);
                return;
            }

            // Configure header

            header.width   = width;
            header.height  = height;
            header.depth   = depth > 1 ? depth : 0;
            header.levels  = getMipmapCount();
            header.faces   = getFaceCount();

            u32 compression = pixelFormat.compression;
            if (compression)
            {
                info = compression;
                header.format = info.format;
                header.compression = compression;
                header.linear = info.format.isLinear();
            }
            else
            {
                header.format = pixelFormat.format;
                header.compression = TextureCompression::NONE;
            }

            if (gliPVRTC1Width && (!u32_is_power_of_two(width) || !u32_is_power_of_two(height)))
            {
                header.setError("[ImageDecoder.DDS] PVRTC1 requires power-of-two dimensions.");
                return;
            }
            header.premultiplied = pixelFormat.premultiplied;

            // Keep the transfer function consistent with the resolved linear flag (DXGI
            // _SRGB formats and the DDS color-space flag drive header.linear above).
            header.color.transfer = header.linear ? TransferFunction::Linear : TransferFunction::sRGB;
        }

        int getMipmapCount() const
        {
            int value = 1;

            if (flags & DDSD_MIPMAPCOUNT)
            {
                value = mipMapCount;
            }
            else if (caps & DDSCAPS_MIPMAP)
            {
                value = u32_log2(std::max(width, height)) + 1;
            }

            return value;
        }

        int getFaceCount() const
        {
            int value = 1;

            if (caps2 & DDSCAPS2_CUBEMAP)
            {
                u32 mask = (caps2 & DDSCAPS2_CUBEMAP_ALLFACES) >> 10;
                value = u32_popcnt(mask);
            }

            return value;
        }

        int getDepthCount() const
        {
            return depth > 0 ? depth : 1;
        }

        size_t getLevelSize(int xsize, int ysize) const
        {
            size_t pitch = 0;
            if (gliPVRTC1Width)
            {
                // GLI stores PVRTC1 in groups of 2x2 words, including tail mips.
                return size_t(div_ceil(xsize, gliPVRTC1Width)) * div_ceil(ysize, 8) * 32;
            }

            if (info.compression != TextureCompression::NONE)
            {
                const int xblocks = info.getBlocksX(xsize);
                const int yblocks = info.getBlocksY(ysize);
                pitch = size_t(xblocks) * info.bytes;
                ysize = yblocks;
            }
            else
            {
                const int bytesPerPixel = div_ceil(pixelFormat.format.bits, 8);
                pitch = size_t(xsize) * bytesPerPixel;
            }

            return ysize * pitch;
        }

        ConstMemory getMemory(int c_level, int c_depth, int c_face) const
        {
            const int maxFace = getFaceCount();
            const int maxLevel = getMipmapCount();
            const int maxDepth = getDepthCount();

            if (!header || !data || maxLevel < 1 || maxLevel > 32)
                return {};

            const u8* image = data;
            ConstMemory selected;

            for (int iDepth = 0; iDepth < maxDepth; ++iDepth)
            {
                for (int iFace = 0; iFace < maxFace; ++iFace)
                {
                    bool isDepthFace = (c_depth == iDepth) && (c_face == iFace);

                    for (int iLevel = 0; iLevel < maxLevel; ++iLevel)
                    {
                        const int xsize = std::max(1, int(width) >> iLevel);
                        const int ysize = std::max(1, int(height) >> iLevel);
                        const size_t bytes = getLevelSize(xsize, ysize);

                        if (!bytes || bytes > size_t(data_end - image))
                        {
                            return ConstMemory();
                        }

                        if (isDepthFace && iLevel == c_level)
                        {
                            // Store selected address
                            selected = ConstMemory(image, bytes);
                            return selected;
                        }

                        image += bytes;
                    }
                }
            }

            return selected;
        }
    };

    // ------------------------------------------------------------
    // ImageDecoder
    // ------------------------------------------------------------

    // GLI also carries numeric textures. Preserve their bytes on native reads.
    // The regular blitter only converts UNORM and floating-point channels.
    void blitNumeric(const Surface& dest, const Surface& source)
    {
        const Format& fmt = source.format;
        Bitmap row(source.width, 1, Format(128, Format::FLOAT32, Format::RGBA, 32, 32, 32, 32));
        for (int y = 0; y < source.height; ++y)
        {
            const u8* pixel = source.address(0, y);
            float* out = row.address<float>(0, 0);
            for (int x = 0; x < source.width; ++x, pixel += fmt.bytes())
            {
                for (int c = 0; c < 4; ++c)
                {
                    const int bits = fmt.size[c];
                    if (!bits)
                    {
                        *out++ = c == 3 ? 1.0f : 0.0f;
                        continue;
                    }
                    const int offset = fmt.offset[c];
                    const u8* p = pixel + offset / 8;
                    const int shift = offset % 8;
                    u64 raw = 0;
                    for (int i = 0; i < (shift + bits + 7) / 8; ++i)
                        raw |= u64(p[i]) << (8 * i);
                    raw = (raw >> shift) & (~u64(0) >> (64 - bits));
                    if (fmt.type == Format::UINT)
                    {
                        *out++ = float(raw);
                    }
                    else
                    {
                        const u64 sign = u64(1) << (bits - 1);
                        const float value = float(s64((raw ^ sign) - sign));
                        *out++ = fmt.type == Format::SNORM ? std::max(-1.0f, value / float(sign - 1)) : value;
                    }
                }
            }
            dest.blit(0, y, row);
        }
    }

    struct Interface : ImageDecodeInterface
    {
        HeaderDDS m_dds_header;

        Interface(ConstMemory memory)
        {
            if (memory.size < 128)
            {
                header.setError("[ImageDecoder.DDS] Truncated header.");
                return;
            }
            LittleEndianConstPointer p = memory.address;
            m_dds_header.read(p, memory.end());
            header = m_dds_header.header;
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
                if (m_dds_header.pixelFormat.fourCC)
                {
                    const u32 fourcc = m_dds_header.pixelFormat.fourCC;
                    char label[5] = {
                        char((fourcc >>  0) & 0xff),
                        char((fourcc >>  8) & 0xff),
                        char((fourcc >> 16) & 0xff),
                        char((fourcc >> 24) & 0xff),
                        '\0'
                    };
                    report.encoding = label;
                }
                else
                {
                    report.encoding = "block compressed";
                }
            }
            else
            {
                report.encoding = "uncompressed";
            }
            report.alpha = (m_dds_header.pixelFormat.flags & 0x00000001) != 0 ||
                           header.format.size.a > 0;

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
            return m_dds_header.getMemory(level, depth, face);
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

            ConstMemory imageMemory = m_dds_header.getMemory(level, depth, face);
            if (!imageMemory.size)
            {
                status.setError("[ImageDecoder.DDS] Missing image level.");
                return status;
            }
            u32 compression = header.compression;

            if (m_dds_header.pixelFormat.fourCC)
            {
                TextureCompression info = fourcc_to_compression(m_dds_header.pixelFormat.fourCC);
                TextureCompression::Status cs = info.decompress(dest, imageMemory);

                status.info = cs.info;
                status.success = cs.success;
                status.direct = cs.direct;
            }
            else if (compression != TextureCompression::NONE)
            {
                TextureCompression info = compression;
                const int w = std::max(1, header.width >> level);
                const int h = std::max(1, header.height >> level);
                const int dw = std::max(w, m_dds_header.gliPVRTC1Width);
                const int dh = m_dds_header.gliPVRTC1Width ? std::max(h, 8) : h;
                if (dw != w || dh != h || dest.width != w || dest.height != h)
                {
                    Bitmap decoded(dw, dh, info.format);
                    auto cs = info.decompress(decoded, imageMemory);
                    status.info = cs.info;
                    status.success = cs.success;
                    if (cs.success)
                        dest.blit(0, 0, Surface(decoded, 0, 0, w, h));
                    return status;
                }
                TextureCompression::Status cs = info.decompress(dest, imageMemory);

                status.info = cs.info;
                status.success = cs.success;
                status.direct = cs.direct;
            }
            else
            {
                Format format = header.format;
                int width = std::max(1, header.width >> level);
                int height = std::max(1, header.height >> level);
                size_t stride = size_t(width) * format.bytes();

                Surface source(width, height, format, stride, imageMemory.address);
                if (format != dest.format && (format.type == Format::SNORM ||
                    format.type == Format::UINT || format.type == Format::SINT))
                    blitNumeric(dest, source);
                else
                    dest.blit(0, 0, source);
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

    void registerImageCodecDDS()
    {
        registerImageDecoder(createInterface, ".dds");
    }

} // namespace mango::image
