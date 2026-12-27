/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2024 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/cpuinfo.hpp>
#include <mango/core/pointer.hpp>
#include <mango/core/thread.hpp>
#include <mango/math/vector.hpp>
#include "jpeg.hpp"
#include <algorithm>
#include <cstring>

namespace
{
    using namespace mango;
    using namespace mango::math;
    using namespace mango::image;
    using namespace mango::image::jpeg;

    static constexpr int BLOCK_SIZE = 64;

#if 1
    // ------------------------------------------------------
    // original
    // ------------------------------------------------------

    // Table K.1 – Luminance quantization table

    const u8 g_luminance_quant_table [] =
    {
        16, 11, 10, 16, 24, 40, 51, 61,
        12, 12, 14, 19, 26, 58, 60, 55,
        14, 13, 16, 24, 40, 57, 69, 56,
        14, 17, 22, 29, 51, 87, 80, 62,
        18, 22, 37, 56, 68,109,103, 77,
        24, 35, 55, 64, 81,104,113, 92,
        49, 64, 78, 87,103,121,120,101,
        72, 92, 95, 98,112,100,103, 99
    };

    // Table K.2 – Chrominance quantization table

    const u8 g_chrominance_quant_table [] =
    {
        17, 18, 24, 47, 99, 99, 99, 99,
        18, 21, 26, 66, 99, 99, 99, 99,
        24, 26, 56, 99, 99, 99, 99, 99,
        47, 66, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99
    };

#else
    // ------------------------------------------------------
    // experimental
    // ------------------------------------------------------

    // Table K.1 – Luminance quantization table

    const u8 g_luminance_quant_table [] =
    {
        16, 11, 12, 14, 12, 10, 16, 14,
        13, 14, 18, 17, 16, 19, 24, 40,
        26, 24, 22, 22, 24, 49, 35, 37,
        29, 40, 58, 51, 61, 60, 57, 51,
        56, 55, 64, 72, 92, 78, 64, 68,
        87, 69, 55, 56, 80,109, 81, 87,
        95, 98, 103,104,103,62, 77,113,
        121,112,100,120, 92,101,103,99
    };

    // Table K.2 – Chrominance quantization table

    const u8 g_chrominance_quant_table [] =
    {
        17, 18, 18, 24, 21, 24, 47, 26,
        26, 47, 99, 66, 56, 66, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99
    };

#endif

    // Table K.3 – Table for luminance DC coefficient differences

    const u32 g_luminance_dc_code_table [] =
    {
        0x00000000, 0x00000004, 0x0000000c, 0x00000020, 0x00000050, 0x000000c0, 0x00000380, 0x00000f00, 0x00003e00, 0x0000fc00, 0x0003f800, 0x000ff000,
    };

    const u16 g_luminance_dc_size_table [] =
    {
        0x0002, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x000a, 0x000c, 0x000e, 0x0010, 0x0012, 0x0014,
    };

    // Table K.4 – Table for chrominance DC coefficient differences

    const u32 g_chrominance_dc_code_table [] =
    {
        0x00000000, 0x00000002, 0x00000008, 0x00000030, 0x000000e0, 0x000003c0, 0x00000f80, 0x00003f00, 0x0000fe00, 0x0003fc00, 0x000ff800, 0x003ff000,
    };

    const u16 g_chrominance_dc_size_table [] =
    {
        0x0002, 0x0003, 0x0004, 0x0006, 0x0008, 0x000a, 0x000c, 0x000e, 0x0010, 0x0012, 0x0014, 0x0016,
    };

    // Table K.5 – Table for luminance AC coefficients

    alignas(64)
    const u32 g_luminance_ac_code_table [] =
    {
        0x0000000a, 0x000007f9, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
        0x00000000, 0x00000018, 0x00000038, 0x00000074, 0x00000076, 0x000000f4, 0x000000f6, 0x000001f4, 0x000003f0, 0x000003f2, 0x000003f4, 0x000007f2, 0x000007f4, 0x00000ff0, 0x0001ffd6, 0x0001ffea,
        0x00000004, 0x0000006c, 0x000003e4, 0x000007dc, 0x00000fe0, 0x00001fdc, 0x00003fd8, 0x00003fdc, 0x0001ff00, 0x0003fef8, 0x0003ff1c, 0x0003ff40, 0x0003ff64, 0x0003ff88, 0x0003ffb0, 0x0003ffd8,
        0x00000020, 0x000003c8, 0x00001fb8, 0x00007fa8, 0x0007fcb0, 0x0007fcf0, 0x0007fd30, 0x0007fd70, 0x0007fdb0, 0x0007fdf8, 0x0007fe40, 0x0007fe88, 0x0007fed0, 0x0007ff18, 0x0007ff68, 0x0007ffb8,
        0x000000b0, 0x00001f60, 0x0000ff40, 0x000ff8f0, 0x000ff970, 0x000ff9f0, 0x000ffa70, 0x000ffaf0, 0x000ffb70, 0x000ffc00, 0x000ffc90, 0x000ffd20, 0x000ffdb0, 0x000ffe40, 0x000ffee0, 0x000fff80,
        0x00000340, 0x0000fec0, 0x001ff120, 0x001ff200, 0x001ff300, 0x001ff400, 0x001ff500, 0x001ff600, 0x001ff700, 0x001ff820, 0x001ff940, 0x001ffa60, 0x001ffb80, 0x001ffca0, 0x001ffde0, 0x001fff20,
        0x00001e00, 0x003fe100, 0x003fe280, 0x003fe440, 0x003fe640, 0x003fe840, 0x003fea40, 0x003fec40, 0x003fee40, 0x003ff080, 0x003ff2c0, 0x003ff500, 0x003ff740, 0x003ff980, 0x003ffc00, 0x003ffe80,
        0x00007c00, 0x007fc280, 0x007fc580, 0x007fc900, 0x007fcd00, 0x007fd100, 0x007fd500, 0x007fd900, 0x007fdd00, 0x007fe180, 0x007fe600, 0x007fea80, 0x007fef00, 0x007ff380, 0x007ff880, 0x007ffd80,
        0x0003f600, 0x00ff8600, 0x00ff8c00, 0x00ff9300, 0x00ff9b00, 0x00ffa300, 0x00ffab00, 0x00ffb300, 0x00ffbb00, 0x00ffc400, 0x00ffcd00, 0x00ffd600, 0x00ffdf00, 0x00ffe800, 0x00fff200, 0x00fffc00,
        0x01ff0400, 0x01ff0e00, 0x01ff1a00, 0x01ff2800, 0x01ff3800, 0x01ff4800, 0x01ff5800, 0x01ff6800, 0x01ff7800, 0x01ff8a00, 0x01ff9c00, 0x01ffae00, 0x01ffc000, 0x01ffd200, 0x01ffe600, 0x01fffa00,
        0x03fe0c00, 0x03fe2000, 0x03fe3800, 0x03fe5400, 0x03fe7400, 0x03fe9400, 0x03feb400, 0x03fed400, 0x03fef400, 0x03ff1800, 0x03ff3c00, 0x03ff6000, 0x03ff8400, 0x03ffa800, 0x03ffd000, 0x03fff800,
    };

    alignas(64)
    const u16 g_luminance_ac_size_table [] =
    {
        0x0004, 0x000b, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
        0x0003, 0x0005, 0x0006, 0x0007, 0x0007, 0x0008, 0x0008, 0x0009, 0x000a, 0x000a, 0x000a, 0x000b, 0x000b, 0x000c, 0x0011, 0x0011,
        0x0004, 0x0007, 0x000a, 0x000b, 0x000c, 0x000d, 0x000e, 0x000e, 0x0011, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0006, 0x000a, 0x000d, 0x000f, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013,
        0x0008, 0x000d, 0x0010, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014,
        0x000a, 0x0010, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015,
        0x000d, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016,
        0x000f, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017,
        0x0012, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018,
        0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019,
        0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a,
    };

    // Table K.6 – Table for chrominance AC coefficients

    alignas(64)
    const u32 g_chrominance_ac_code_table [] =
    {
        0x00000000, 0x000003fa, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
        0x00000002, 0x00000016, 0x00000034, 0x00000036, 0x00000074, 0x00000076, 0x000000f2, 0x000000f4, 0x000001f2, 0x000003ee, 0x000003f0, 0x000003f2, 0x000003f4, 0x00000ff2, 0x00007fc0, 0x0000ff86,
        0x00000010, 0x000000e4, 0x000003dc, 0x000003e0, 0x000007d8, 0x00000fe4, 0x00001fdc, 0x00001fe0, 0x0003fedc, 0x0003ff00, 0x0003ff24, 0x0003ff48, 0x0003ff6c, 0x0003ff90, 0x0003ffb4, 0x0003ffd8,
        0x00000050, 0x000007b0, 0x00001fb8, 0x00001fc0, 0x0007fcb8, 0x0007fcf8, 0x0007fd38, 0x0007fd78, 0x0007fdc0, 0x0007fe08, 0x0007fe50, 0x0007fe98, 0x0007fee0, 0x0007ff28, 0x0007ff70, 0x0007ffb8,
        0x00000180, 0x00001f50, 0x0000ff60, 0x0000ff70, 0x000ff980, 0x000ffa00, 0x000ffa80, 0x000ffb00, 0x000ffb90, 0x000ffc20, 0x000ffcb0, 0x000ffd40, 0x000ffdd0, 0x000ffe60, 0x000ffef0, 0x000fff80,
        0x00000320, 0x0000fec0, 0x000ff840, 0x001ff220, 0x001ff320, 0x001ff420, 0x001ff520, 0x001ff620, 0x001ff740, 0x001ff860, 0x001ff980, 0x001ffaa0, 0x001ffbc0, 0x001ffce0, 0x001ffe00, 0x001fff20,
        0x00000e00, 0x0003fd40, 0x003fe300, 0x003fe480, 0x003fe680, 0x003fe880, 0x003fea80, 0x003fec80, 0x003feec0, 0x003ff100, 0x003ff340, 0x003ff580, 0x003ff7c0, 0x003ffa00, 0x003ffc40, 0x003ffe80,
        0x00003c00, 0x007fc400, 0x007fc680, 0x007fc980, 0x007fcd80, 0x007fd180, 0x007fd580, 0x007fd980, 0x007fde00, 0x007fe280, 0x007fe700, 0x007feb80, 0x007ff000, 0x007ff480, 0x007ff900, 0x007ffd80,
        0x0001f400, 0x00ff8900, 0x00ff8e00, 0x00ff9400, 0x00ff9c00, 0x00ffa400, 0x00ffac00, 0x00ffb400, 0x00ffbd00, 0x00ffc600, 0x00ffcf00, 0x00ffd800, 0x00ffe100, 0x00ffea00, 0x00fff300, 0x00fffc00,
        0x0007ec00, 0x01ff1400, 0x01ff1e00, 0x01ff2a00, 0x01ff3a00, 0x01ff4a00, 0x01ff5a00, 0x01ff6a00, 0x01ff7c00, 0x01ff8e00, 0x01ffa000, 0x01ffb200, 0x01ffc400, 0x01ffd600, 0x01ffe800, 0x01fffa00,
        0x003fd000, 0x03fe2c00, 0x03fe4000, 0x03fe5800, 0x03fe7800, 0x03fe9800, 0x03feb800, 0x03fed800, 0x03fefc00, 0x03ff2000, 0x03ff4400, 0x03ff6800, 0x03ff8c00, 0x03ffb000, 0x03ffd400, 0x03fff800,
    };

    alignas(64)
    const u16 g_chrominance_ac_size_table [] =
    {
        0x0002, 0x000a, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
        0x0003, 0x0005, 0x0006, 0x0006, 0x0007, 0x0007, 0x0008, 0x0008, 0x0009, 0x000a, 0x000a, 0x000a, 0x000a, 0x000c, 0x000f, 0x0010,
        0x0005, 0x0008, 0x000a, 0x000a, 0x000b, 0x000c, 0x000d, 0x000d, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0007, 0x000b, 0x000d, 0x000d, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013, 0x0013,
        0x0009, 0x000d, 0x0010, 0x0010, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014, 0x0014,
        0x000a, 0x0010, 0x0014, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015, 0x0015,
        0x000c, 0x0012, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016, 0x0016,
        0x000e, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017, 0x0017,
        0x0011, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018, 0x0018,
        0x0013, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019, 0x0019,
        0x0016, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a, 0x001a,
    };

    const u8 g_marker_data [] =
    {
        0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
        0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
        0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25,
        0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67,
        0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
        0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
        0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
        0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
        0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41,
        0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18,
        0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66,
        0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4,
        0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
        0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
    };

    // ----------------------------------------------------------------------------
    // HuffmanEncoder
    // ----------------------------------------------------------------------------

    static inline
    u8* writeStuffedBytes(u8* output, HuffmanType code, int count)
    {
        code = byteswap(code);
        for (int i = 0; i < count; ++i)
        {
            u8 value = u8(code & 0xff);
            u8 is_stuff_byte = value == 0xff;
            code >>= 8;
            output[0] = value;
            output[1] = 0;
            output += is_stuff_byte + 1;
        }
        return output;
    }

#ifdef MANGO_CPU_64BIT

    static inline
    u8* flushStuffedBytes(u8* output, HuffmanType code)
    {
#if defined(MANGO_ENABLE_NEON)
        uint8x8_t v = vcreate_u8(code);
        uint8x8_t ones = vdup_n_u8(0xff);
        uint8x8_t cmp = vceq_u8(v, ones);
        u64 mask = vget_lane_u64(vreinterpret_u64_u8(cmp), 0);
#else
        u64 mask = code & 0x8080808080808080ull & ~(code + 0x0101010101010101ull);
#endif
        if (mask)
        {
            // code has 0xff bytes - use slow path
            output = writeStuffedBytes(output, code, 8);
        }
        else
        {
            // code does not have 0xff bytes - fast path
            bigEndian::ustore64(output, code);
            output += 8;
        }

        return output;
    }

#else

    static inline
    u8* flushStuffedBytes(u8* output, HuffmanType code)
    {
        // check if any of the bytes is 0xff
        if (code & 0x80808080 & ~(code + 0x01010101))
        {
            output = writeStuffedBytes(output, code, 4);
        }
        else
        {
            bigEndian::ustore32(output, code);
            output += 4;
        }
        return output;
    }

#endif

    struct HuffmanEncoder
    {
        HuffmanType code;
        int space;

        int last_dc_value[3] = { 0, 0, 0 };
        void (*fdct)(s16* dest, const s16* data, const s16* qtable);

        HuffmanEncoder()
        {
            code = 0;
            space = JPEG_REGISTER_BITS;
        }

        ~HuffmanEncoder()
        {
        }

        u8* putBits(u8* output, HuffmanType data, int numbits)
        {
            space -= numbits;
            if (space < 0)
            {
                output = flushStuffedBytes(output, code | (data >> -space));
                space += JPEG_REGISTER_BITS;
                code = data << space;
            }
            else
            {
                code |= (data << space);
            }
            return output;
        }

        u8* flush(u8* output)
        {
            int count = ((JPEG_REGISTER_BITS - space) + 7) >> 3;
            output = writeStuffedBytes(output, code, count);
            return output;
        }
    };

    struct jpegEncoder
    {
        Surface m_surface;
        SampleType m_sample;
        const ImageEncodeOptions& m_options;

        int mcu_width;
        int mcu_height;
        int mcu_stride;
        int horizontal_mcus;
        int vertical_mcus;
        int cols_in_right_mcus;
        int rows_in_bottom_mcus;

        u8 luminance_qtable[BLOCK_SIZE];
        u8 chrominance_qtable[BLOCK_SIZE];
        AlignedStorage<s16> inverse_luminance_qtable;
        AlignedStorage<s16> inverse_chrominance_qtable;

        // MCU configuration
        struct Channel
        {
            int component;
            const s16* qtable;
            const u32* dc_code;
            const u16* dc_size;
            const u32* ac_code;
            const u16* ac_size;
        };
        Channel channel[3];
        int components;          // SOF component count (1 or 3)
        int blocks_in_mcu;       // 1, 3, 4, or 6
        u8 block_channel[6];     // channel[] index per MCU block
        u8 y_sampling;           // SOF Y sampling: 0x11 / 0x21 / 0x12 / 0x22
        int bytes_per_pixel;
        int tiles_x;             // 8x8 tiles per MCU horizontally
        int tiles_y;             // 8x8 tiles per MCU vertically

        std::string info;

        u64 restart_offset = 0;
        std::vector<u32> restart_offsets;

        using ReadFunc = void (*)(s16*, const u8*, size_t, int, int);
        // Writes Cb[64], Cr[64] only — Y stays in tiles[i] (first plane of each 444 tile).
        using SubsampleFunc = void (*)(s16* chroma, const s16* tiles);

        void (*read_8x8) (s16* block, const u8* input, size_t stride, int rows, int cols);
        void (*read_clip)(s16* block, const u8* input, size_t stride, int rows, int cols);
        SubsampleFunc subsample; // nullptr when MCU is a single 8x8 tile
        void (*fdct)     (s16* dest, const s16* data, const s16* qtable);
        // Two independent 8x8 blocks, one in each 128-bit lane. Null when AVX2 is off.
        void (*fdct2)    (s16* dest0, s16* dest1, const s16* data0, const s16* data1, const s16* qtable0, const s16* qtable1) = nullptr;
        u8*  (*encode)   (HuffmanEncoder& encoder, u8* p, const s16* input, const Channel& channel);

        jpegEncoder(const Surface& surface, SampleType sample, const ImageEncodeOptions& options);
        ~jpegEncoder();

        void writeMarkers(BigEndianStream& p, int interval);

        void encodeScan(Buffer& buffer, HuffmanEncoder& huffman, const u8* src, size_t stride, int rows);
        void encodeInterval(Buffer& buffer, int y0, int y1, int restartCounter, const u8* image, size_t stride);
        ImageEncodeStatus encodeImage(Stream& stream);
    };

    // ----------------------------------------------------------------------------
    // fdct_scalar
    // ----------------------------------------------------------------------------

    static
    void fdct_scalar(s16* dest, const s16* data, const s16* qtable)
    {
        constexpr s16 c1 = 1420; // cos 1PI/16 * root(2)
        constexpr s16 c2 = 1338; // cos 2PI/16 * root(2)
        constexpr s16 c3 = 1204; // cos 3PI/16 * root(2)
        constexpr s16 c5 = 805;  // cos 5PI/16 * root(2)
        constexpr s16 c6 = 554;  // cos 6PI/16 * root(2)
        constexpr s16 c7 = 283;  // cos 7PI/16 * root(2)

        s16 temp[64];

        for (int i = 0; i < 8; ++i)
        {
            s16 x8 = data [0] + data [7];
            s16 x0 = data [0] - data [7];
            s16 x7 = data [1] + data [6];
            s16 x1 = data [1] - data [6];
            s16 x6 = data [2] + data [5];
            s16 x2 = data [2] - data [5];
            s16 x5 = data [3] + data [4];
            s16 x3 = data [3] - data [4];
            s16 x4 = x8 + x5;
            x8 = x8 - x5;
            x5 = x7 + x6;
            x7 = x7 - x6;
            temp[i * 8 + 0] = x4 + x5;
            temp[i * 8 + 4] = x4 - x5;
            temp[i * 8 + 2] = (x8 * c2 + x7 * c6) >> 10;
            temp[i * 8 + 6] = (x8 * c6 - x7 * c2) >> 10;
            temp[i * 8 + 7] = (x0 * c7 - x1 * c5 + x2 * c3 - x3 * c1) >> 10;
            temp[i * 8 + 5] = (x0 * c5 - x1 * c1 + x2 * c7 + x3 * c3) >> 10;
            temp[i * 8 + 3] = (x0 * c3 - x1 * c7 - x2 * c1 - x3 * c5) >> 10;
            temp[i * 8 + 1] = (x0 * c1 + x1 * c3 + x2 * c5 + x3 * c7) >> 10;
            data += 8;
        }

        for (int i = 0; i < 8; ++i)
        {
            s16 x8 = temp [i +  0] + temp [i + 56];
            s16 x0 = temp [i +  0] - temp [i + 56];
            s16 x7 = temp [i +  8] + temp [i + 48];
            s16 x1 = temp [i +  8] - temp [i + 48];
            s16 x6 = temp [i + 16] + temp [i + 40];
            s16 x2 = temp [i + 16] - temp [i + 40];
            s16 x5 = temp [i + 24] + temp [i + 32];
            s16 x3 = temp [i + 24] - temp [i + 32];
            s16 x4 = x8 + x5;
            x8 = x8 - x5;
            x5 = x7 + x6;
            x7 = x7 - x6;
            s16 v0 = (x4 + x5) >> 3;
            s16 v4 = (x4 - x5) >> 3;
            s16 v2 = (x8 * c2 + x7 * c6) >> 13;
            s16 v6 = (x8 * c6 - x7 * c2) >> 13;
            s16 v7 = (x0 * c7 - x1 * c5 + x2 * c3 - x3 * c1) >> 13;
            s16 v5 = (x0 * c5 - x1 * c1 + x2 * c7 + x3 * c3) >> 13;
            s16 v3 = (x0 * c3 - x1 * c7 - x2 * c1 - x3 * c5) >> 13;
            s16 v1 = (x0 * c1 + x1 * c3 + x2 * c5 + x3 * c7) >> 13;
            dest[i + 8 * 0] = (v0 * qtable[i + 8 * 0] + 0x4000) >> 15;
            dest[i + 8 * 1] = (v1 * qtable[i + 8 * 1] + 0x4000) >> 15;
            dest[i + 8 * 2] = (v2 * qtable[i + 8 * 2] + 0x4000) >> 15;
            dest[i + 8 * 3] = (v3 * qtable[i + 8 * 3] + 0x4000) >> 15;
            dest[i + 8 * 4] = (v4 * qtable[i + 8 * 4] + 0x4000) >> 15;
            dest[i + 8 * 5] = (v5 * qtable[i + 8 * 5] + 0x4000) >> 15;
            dest[i + 8 * 6] = (v6 * qtable[i + 8 * 6] + 0x4000) >> 15;
            dest[i + 8 * 7] = (v7 * qtable[i + 8 * 7] + 0x4000) >> 15;
        }
    }

#if defined(MANGO_ENABLE_SSE2)

    // ----------------------------------------------------------------------------
    // fdct sse2
    // ----------------------------------------------------------------------------

    static inline
    void interleave16(__m128i& a, __m128i& b)
    {
        __m128i c = a;
        a = _mm_unpacklo_epi16(a, b);
        b = _mm_unpackhi_epi16(c, b);
    }

    #define JPEG_TRANSPOSE16() \
        interleave16(v0, v4); \
        interleave16(v2, v6); \
        interleave16(v1, v5); \
        interleave16(v3, v7); \
        interleave16(v0, v2); \
        interleave16(v1, v3); \
        interleave16(v4, v6); \
        interleave16(v5, v7); \
        interleave16(v0, v1); \
        interleave16(v2, v3); \
        interleave16(v4, v5); \
        interleave16(v6, v7)

    #define JPEG_CONST16_SSE2(x, y) \
        _mm_setr_epi16(x, y, x, y, x, y, x, y)

    static inline
    __m128i transform_term(__m128i s0, __m128i s1, __m128i c, int n)
    {
        s0 = _mm_madd_epi16(s0, c);
        s1 = _mm_madd_epi16(s1, c);
        s0 = _mm_srai_epi32(s0, n);
        s1 = _mm_srai_epi32(s1, n);
        return _mm_packs_epi32(s0, s1);
    }

    static inline
    __m128i transform_add_term(__m128i s0, __m128i s1, __m128i s2, __m128i s3, __m128i c0, __m128i c1, int n)
    {
        s0 = _mm_madd_epi16(s0, c0);
        s1 = _mm_madd_epi16(s1, c0);
        s0 = _mm_add_epi32(s0, _mm_madd_epi16(s2, c1));
        s1 = _mm_add_epi32(s1, _mm_madd_epi16(s3, c1));
        s0 = _mm_srai_epi32(s0, n);
        s1 = _mm_srai_epi32(s1, n);
        return _mm_packs_epi32(s0, s1);
    }

    static inline
    __m128i transform_sub_term(__m128i s0, __m128i s1, __m128i s2, __m128i s3, __m128i c0, __m128i c1, int n)
    {
        s0 = _mm_madd_epi16(s0, c0);
        s1 = _mm_madd_epi16(s1, c0);
        s0 = _mm_sub_epi32(s0, _mm_madd_epi16(s2, c1));
        s1 = _mm_sub_epi32(s1, _mm_madd_epi16(s3, c1));
        s0 = _mm_srai_epi32(s0, n);
        s1 = _mm_srai_epi32(s1, n);
        return _mm_packs_epi32(s0, s1);
    }

    static inline
    __m128i quantize(__m128i v, __m128i q, __m128i one, __m128i bias)
    {
        __m128i lo = _mm_madd_epi16(_mm_unpacklo_epi16(v, one), _mm_unpacklo_epi16(q, bias));
        __m128i hi = _mm_madd_epi16(_mm_unpackhi_epi16(v, one), _mm_unpackhi_epi16(q, bias));
        lo = _mm_srai_epi32(lo, 15);
        hi = _mm_srai_epi32(hi, 15);
        v = _mm_packs_epi32(lo, hi);
        return v;
    }

    static
    void fdct_sse2(s16* dest, const s16* data, const s16* qtable)
    {
        constexpr s16 c1 = 1420; // cos 1PI/16 * root(2)
        constexpr s16 c2 = 1338; // cos 2PI/16 * root(2)
        constexpr s16 c3 = 1204; // cos 3PI/16 * root(2)
        constexpr s16 c5 = 805;  // cos 5PI/16 * root(2)
        constexpr s16 c6 = 554;  // cos 6PI/16 * root(2)
        constexpr s16 c7 = 283;  // cos 7PI/16 * root(2)

        const __m128i c26p = JPEG_CONST16_SSE2(c2, c6);
        const __m128i c62n = JPEG_CONST16_SSE2(c6,-c2);
        const __m128i c75n = JPEG_CONST16_SSE2(c7,-c5);
        const __m128i c31n = JPEG_CONST16_SSE2(c3,-c1);
        const __m128i c51n = JPEG_CONST16_SSE2(c5,-c1);
        const __m128i c73p = JPEG_CONST16_SSE2(c7, c3);
        const __m128i c37n = JPEG_CONST16_SSE2(c3,-c7);
        const __m128i c15p = JPEG_CONST16_SSE2(c1, c5);
        const __m128i c13p = JPEG_CONST16_SSE2(c1, c3);
        const __m128i c57p = JPEG_CONST16_SSE2(c5, c7);

        // load

        const __m128i* s = reinterpret_cast<const __m128i *>(data);
        __m128i v0 = _mm_loadu_si128(s + 0);
        __m128i v1 = _mm_loadu_si128(s + 1);
        __m128i v2 = _mm_loadu_si128(s + 2);
        __m128i v3 = _mm_loadu_si128(s + 3);
        __m128i v4 = _mm_loadu_si128(s + 4);
        __m128i v5 = _mm_loadu_si128(s + 5);
        __m128i v6 = _mm_loadu_si128(s + 6);
        __m128i v7 = _mm_loadu_si128(s + 7);

        // pass 1

        JPEG_TRANSPOSE16();

        __m128i x8 = _mm_add_epi16(v0, v7);
        __m128i x7 = _mm_add_epi16(v1, v6);
        __m128i x6 = _mm_add_epi16(v2, v5);
        __m128i x5 = _mm_add_epi16(v3, v4);
        __m128i x0 = _mm_sub_epi16(v0, v7);
        __m128i x1 = _mm_sub_epi16(v1, v6);
        __m128i x2 = _mm_sub_epi16(v2, v5);
        __m128i x3 = _mm_sub_epi16(v3, v4);

        __m128i x4;
        x4 = _mm_add_epi16(x8, x5);
        x8 = _mm_sub_epi16(x8, x5);
        x5 = _mm_add_epi16(x7, x6);
        x7 = _mm_sub_epi16(x7, x6);

        __m128i x87_lo = _mm_unpacklo_epi16(x8, x7);
        __m128i x87_hi = _mm_unpackhi_epi16(x8, x7);
        __m128i x01_lo = _mm_unpacklo_epi16(x0, x1);
        __m128i x01_hi = _mm_unpackhi_epi16(x0, x1);
        __m128i x23_lo = _mm_unpacklo_epi16(x2, x3);
        __m128i x23_hi = _mm_unpackhi_epi16(x2, x3);

        // transform

        v0 = _mm_add_epi16(x4, x5);
        v4 = _mm_sub_epi16(x4, x5);
        v2 = transform_term(x87_lo, x87_hi, c26p, 10);
        v6 = transform_term(x87_lo, x87_hi, c62n, 10);
        v7 = transform_add_term(x01_lo, x01_hi, x23_lo, x23_hi, c75n, c31n, 10);
        v5 = transform_add_term(x01_lo, x01_hi, x23_lo, x23_hi, c51n, c73p, 10);
        v3 = transform_sub_term(x01_lo, x01_hi, x23_lo, x23_hi, c37n, c15p, 10);
        v1 = transform_add_term(x01_lo, x01_hi, x23_lo, x23_hi, c13p, c57p, 10);

        // pass 2

        JPEG_TRANSPOSE16();

        x8 = _mm_add_epi16(v0, v7);
        x7 = _mm_add_epi16(v1, v6);
        x6 = _mm_add_epi16(v2, v5);
        x5 = _mm_add_epi16(v3, v4);
        x0 = _mm_sub_epi16(v0, v7);
        x1 = _mm_sub_epi16(v1, v6);
        x2 = _mm_sub_epi16(v2, v5);
        x3 = _mm_sub_epi16(v3, v4);

        x4 = _mm_add_epi16(x8, x5);
        x8 = _mm_sub_epi16(x8, x5);
        x5 = _mm_add_epi16(x7, x6);
        x7 = _mm_sub_epi16(x7, x6);

        x87_lo = _mm_unpacklo_epi16(x8, x7);
        x87_hi = _mm_unpackhi_epi16(x8, x7);
        x01_lo = _mm_unpacklo_epi16(x0, x1);
        x01_hi = _mm_unpackhi_epi16(x0, x1);
        x23_lo = _mm_unpacklo_epi16(x2, x3);
        x23_hi = _mm_unpackhi_epi16(x2, x3);

        // transform

        v0 = _mm_srai_epi16(_mm_add_epi16(x4, x5), 3);
        v4 = _mm_srai_epi16(_mm_sub_epi16(x4, x5), 3);
        v2 = transform_term(x87_lo, x87_hi, c26p, 13);
        v6 = transform_term(x87_lo, x87_hi, c62n, 13);
        v7 = transform_add_term(x01_lo, x01_hi, x23_lo, x23_hi, c75n, c31n, 13);
        v5 = transform_add_term(x01_lo, x01_hi, x23_lo, x23_hi, c51n, c73p, 13);
        v3 = transform_sub_term(x01_lo, x01_hi, x23_lo, x23_hi, c37n, c15p, 13);
        v1 = transform_add_term(x01_lo, x01_hi, x23_lo, x23_hi, c13p, c57p, 13);

        // quantize

        const __m128i one = _mm_set1_epi16(1);
        const __m128i bias = _mm_set1_epi16(0x4000);
        const __m128i* q = reinterpret_cast<const __m128i*>(qtable);

        v0 = quantize(v0, q[0], one, bias);
        v1 = quantize(v1, q[1], one, bias);
        v2 = quantize(v2, q[2], one, bias);
        v3 = quantize(v3, q[3], one, bias);
        v4 = quantize(v4, q[4], one, bias);
        v5 = quantize(v5, q[5], one, bias);
        v6 = quantize(v6, q[6], one, bias);
        v7 = quantize(v7, q[7], one, bias);

        // store

        __m128i* d = reinterpret_cast<__m128i *>(dest);
        _mm_storeu_si128(d + 0, v0);
        _mm_storeu_si128(d + 1, v1);
        _mm_storeu_si128(d + 2, v2);
        _mm_storeu_si128(d + 3, v3);
        _mm_storeu_si128(d + 4, v4);
        _mm_storeu_si128(d + 5, v5);
        _mm_storeu_si128(d + 6, v6);
        _mm_storeu_si128(d + 7, v7);
    }

#endif // defined(MANGO_ENABLE_SSE2)

#if defined(MANGO_ENABLE_AVX2)

    // ----------------------------------------------------------------------------
    // fdct_avx2_x2
    //
    // The SSE2 transform, widened so each 128-bit lane is an independent block.
    // add / sub / madd / packs / unpack all stay inside a lane, which is the
    // part the single-block kernel spends on extract + insert.
    // ----------------------------------------------------------------------------

    static inline
    __m256i load_row2(const s16* a, const s16* b)
    {
        return _mm256_setr_m128i(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(a)),
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(b)));
    }

    static inline
    void store_row2(__m256i v, s16* a, s16* b)
    {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a), _mm256_castsi256_si128(v));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(b), _mm256_extracti128_si256(v, 1));
    }

    static inline
    void interleave16_x2(__m256i& a, __m256i& b)
    {
        __m256i c = a;
        a = _mm256_unpacklo_epi16(a, b);
        b = _mm256_unpackhi_epi16(c, b);
    }

    #define JPEG_TRANSPOSE16_X2() \
        interleave16_x2(v0, v4); \
        interleave16_x2(v2, v6); \
        interleave16_x2(v1, v5); \
        interleave16_x2(v3, v7); \
        interleave16_x2(v0, v2); \
        interleave16_x2(v1, v3); \
        interleave16_x2(v4, v6); \
        interleave16_x2(v5, v7); \
        interleave16_x2(v0, v1); \
        interleave16_x2(v2, v3); \
        interleave16_x2(v4, v5); \
        interleave16_x2(v6, v7)

    #define JPEG_CONST16_X2(x, y) \
        _mm256_setr_epi16(x, y, x, y, x, y, x, y, x, y, x, y, x, y, x, y)

    template <int n>
    static inline
    __m256i transform_term_x2(__m256i s0, __m256i s1, __m256i c)
    {
        s0 = _mm256_madd_epi16(s0, c);
        s1 = _mm256_madd_epi16(s1, c);
        s0 = _mm256_srai_epi32(s0, n);
        s1 = _mm256_srai_epi32(s1, n);
        return _mm256_packs_epi32(s0, s1);
    }

    template <int n>
    static inline
    __m256i transform_add_term_x2(__m256i s0, __m256i s1, __m256i s2, __m256i s3, __m256i c0, __m256i c1)
    {
        s0 = _mm256_madd_epi16(s0, c0);
        s1 = _mm256_madd_epi16(s1, c0);
        s0 = _mm256_add_epi32(s0, _mm256_madd_epi16(s2, c1));
        s1 = _mm256_add_epi32(s1, _mm256_madd_epi16(s3, c1));
        s0 = _mm256_srai_epi32(s0, n);
        s1 = _mm256_srai_epi32(s1, n);
        return _mm256_packs_epi32(s0, s1);
    }

    template <int n>
    static inline
    __m256i transform_sub_term_x2(__m256i s0, __m256i s1, __m256i s2, __m256i s3, __m256i c0, __m256i c1)
    {
        s0 = _mm256_madd_epi16(s0, c0);
        s1 = _mm256_madd_epi16(s1, c0);
        s0 = _mm256_sub_epi32(s0, _mm256_madd_epi16(s2, c1));
        s1 = _mm256_sub_epi32(s1, _mm256_madd_epi16(s3, c1));
        s0 = _mm256_srai_epi32(s0, n);
        s1 = _mm256_srai_epi32(s1, n);
        return _mm256_packs_epi32(s0, s1);
    }

    static inline
    __m256i quantize_x2(__m256i v, __m256i q, __m256i one, __m256i bias)
    {
        __m256i lo = _mm256_madd_epi16(_mm256_unpacklo_epi16(v, one), _mm256_unpacklo_epi16(q, bias));
        __m256i hi = _mm256_madd_epi16(_mm256_unpackhi_epi16(v, one), _mm256_unpackhi_epi16(q, bias));
        lo = _mm256_srai_epi32(lo, 15);
        hi = _mm256_srai_epi32(hi, 15);
        return _mm256_packs_epi32(lo, hi);
    }

    static
    void fdct_avx2_x2(s16* dest0, s16* dest1, const s16* data0, const s16* data1, const s16* qtable0, const s16* qtable1)
    {
        constexpr s16 c1 = 1420; // cos 1PI/16 * root(2)
        constexpr s16 c2 = 1338; // cos 2PI/16 * root(2)
        constexpr s16 c3 = 1204; // cos 3PI/16 * root(2)
        constexpr s16 c5 = 805;  // cos 5PI/16 * root(2)
        constexpr s16 c6 = 554;  // cos 6PI/16 * root(2)
        constexpr s16 c7 = 283;  // cos 7PI/16 * root(2)

        const __m256i c26p = JPEG_CONST16_X2(c2, c6);
        const __m256i c62n = JPEG_CONST16_X2(c6,-c2);
        const __m256i c75n = JPEG_CONST16_X2(c7,-c5);
        const __m256i c31n = JPEG_CONST16_X2(c3,-c1);
        const __m256i c51n = JPEG_CONST16_X2(c5,-c1);
        const __m256i c73p = JPEG_CONST16_X2(c7, c3);
        const __m256i c37n = JPEG_CONST16_X2(c3,-c7);
        const __m256i c15p = JPEG_CONST16_X2(c1, c5);
        const __m256i c13p = JPEG_CONST16_X2(c1, c3);
        const __m256i c57p = JPEG_CONST16_X2(c5, c7);

        __m256i v0 = load_row2(data0 +  0, data1 +  0);
        __m256i v1 = load_row2(data0 +  8, data1 +  8);
        __m256i v2 = load_row2(data0 + 16, data1 + 16);
        __m256i v3 = load_row2(data0 + 24, data1 + 24);
        __m256i v4 = load_row2(data0 + 32, data1 + 32);
        __m256i v5 = load_row2(data0 + 40, data1 + 40);
        __m256i v6 = load_row2(data0 + 48, data1 + 48);
        __m256i v7 = load_row2(data0 + 56, data1 + 56);

        // pass 1

        JPEG_TRANSPOSE16_X2();

        __m256i x8 = _mm256_add_epi16(v0, v7);
        __m256i x7 = _mm256_add_epi16(v1, v6);
        __m256i x6 = _mm256_add_epi16(v2, v5);
        __m256i x5 = _mm256_add_epi16(v3, v4);
        __m256i x0 = _mm256_sub_epi16(v0, v7);
        __m256i x1 = _mm256_sub_epi16(v1, v6);
        __m256i x2 = _mm256_sub_epi16(v2, v5);
        __m256i x3 = _mm256_sub_epi16(v3, v4);

        __m256i x4;
        x4 = _mm256_add_epi16(x8, x5);
        x8 = _mm256_sub_epi16(x8, x5);
        x5 = _mm256_add_epi16(x7, x6);
        x7 = _mm256_sub_epi16(x7, x6);

        __m256i x87_lo = _mm256_unpacklo_epi16(x8, x7);
        __m256i x87_hi = _mm256_unpackhi_epi16(x8, x7);
        __m256i x01_lo = _mm256_unpacklo_epi16(x0, x1);
        __m256i x01_hi = _mm256_unpackhi_epi16(x0, x1);
        __m256i x23_lo = _mm256_unpacklo_epi16(x2, x3);
        __m256i x23_hi = _mm256_unpackhi_epi16(x2, x3);

        v0 = _mm256_add_epi16(x4, x5);
        v4 = _mm256_sub_epi16(x4, x5);
        v2 = transform_term_x2<10>(x87_lo, x87_hi, c26p);
        v6 = transform_term_x2<10>(x87_lo, x87_hi, c62n);
        v7 = transform_add_term_x2<10>(x01_lo, x01_hi, x23_lo, x23_hi, c75n, c31n);
        v5 = transform_add_term_x2<10>(x01_lo, x01_hi, x23_lo, x23_hi, c51n, c73p);
        v3 = transform_sub_term_x2<10>(x01_lo, x01_hi, x23_lo, x23_hi, c37n, c15p);
        v1 = transform_add_term_x2<10>(x01_lo, x01_hi, x23_lo, x23_hi, c13p, c57p);

        // pass 2

        JPEG_TRANSPOSE16_X2();

        x8 = _mm256_add_epi16(v0, v7);
        x7 = _mm256_add_epi16(v1, v6);
        x6 = _mm256_add_epi16(v2, v5);
        x5 = _mm256_add_epi16(v3, v4);
        x0 = _mm256_sub_epi16(v0, v7);
        x1 = _mm256_sub_epi16(v1, v6);
        x2 = _mm256_sub_epi16(v2, v5);
        x3 = _mm256_sub_epi16(v3, v4);

        x4 = _mm256_add_epi16(x8, x5);
        x8 = _mm256_sub_epi16(x8, x5);
        x5 = _mm256_add_epi16(x7, x6);
        x7 = _mm256_sub_epi16(x7, x6);

        x87_lo = _mm256_unpacklo_epi16(x8, x7);
        x87_hi = _mm256_unpackhi_epi16(x8, x7);
        x01_lo = _mm256_unpacklo_epi16(x0, x1);
        x01_hi = _mm256_unpackhi_epi16(x0, x1);
        x23_lo = _mm256_unpacklo_epi16(x2, x3);
        x23_hi = _mm256_unpackhi_epi16(x2, x3);

        v0 = _mm256_srai_epi16(_mm256_add_epi16(x4, x5), 3);
        v4 = _mm256_srai_epi16(_mm256_sub_epi16(x4, x5), 3);
        v2 = transform_term_x2<13>(x87_lo, x87_hi, c26p);
        v6 = transform_term_x2<13>(x87_lo, x87_hi, c62n);
        v7 = transform_add_term_x2<13>(x01_lo, x01_hi, x23_lo, x23_hi, c75n, c31n);
        v5 = transform_add_term_x2<13>(x01_lo, x01_hi, x23_lo, x23_hi, c51n, c73p);
        v3 = transform_sub_term_x2<13>(x01_lo, x01_hi, x23_lo, x23_hi, c37n, c15p);
        v1 = transform_add_term_x2<13>(x01_lo, x01_hi, x23_lo, x23_hi, c13p, c57p);

        const __m256i one = _mm256_set1_epi16(1);
        const __m256i bias = _mm256_set1_epi16(0x4000);

        v0 = quantize_x2(v0, load_row2(qtable0 +  0, qtable1 +  0), one, bias);
        v1 = quantize_x2(v1, load_row2(qtable0 +  8, qtable1 +  8), one, bias);
        v2 = quantize_x2(v2, load_row2(qtable0 + 16, qtable1 + 16), one, bias);
        v3 = quantize_x2(v3, load_row2(qtable0 + 24, qtable1 + 24), one, bias);
        v4 = quantize_x2(v4, load_row2(qtable0 + 32, qtable1 + 32), one, bias);
        v5 = quantize_x2(v5, load_row2(qtable0 + 40, qtable1 + 40), one, bias);
        v6 = quantize_x2(v6, load_row2(qtable0 + 48, qtable1 + 48), one, bias);
        v7 = quantize_x2(v7, load_row2(qtable0 + 56, qtable1 + 56), one, bias);

        store_row2(v0, dest0 +  0, dest1 +  0);
        store_row2(v1, dest0 +  8, dest1 +  8);
        store_row2(v2, dest0 + 16, dest1 + 16);
        store_row2(v3, dest0 + 24, dest1 + 24);
        store_row2(v4, dest0 + 32, dest1 + 32);
        store_row2(v5, dest0 + 40, dest1 + 40);
        store_row2(v6, dest0 + 48, dest1 + 48);
        store_row2(v7, dest0 + 56, dest1 + 56);
    }

    #undef JPEG_TRANSPOSE16_X2
    #undef JPEG_CONST16_X2

#endif // defined(MANGO_ENABLE_AVX2)

#if defined(MANGO_ENABLE_NEON)

    // ----------------------------------------------------------------------------
    // fdct_neon
    // ----------------------------------------------------------------------------

    static inline
    void dct_trn16(int16x8_t& x, int16x8_t& y)
    {
        int16x8x2_t t = vtrnq_s16(x, y);
        x = t.val[0];
        y = t.val[1];
    }

    static inline
    void dct_trn32(int16x8_t& x, int16x8_t& y)
    {
        int32x4x2_t t = vtrnq_s32(vreinterpretq_s32_s16(x), vreinterpretq_s32_s16(y));
        x = vreinterpretq_s16_s32(t.val[0]);
        y = vreinterpretq_s16_s32(t.val[1]);
    }

    static inline
    void dct_trn64(int16x8_t& x, int16x8_t& y)
    {
        int16x8_t x0 = x;
        int16x8_t y0 = y;
        x = vcombine_s16(vget_low_s16(x0), vget_low_s16(y0));
        y = vcombine_s16(vget_high_s16(x0), vget_high_s16(y0));
    }

    static inline
    int16x8_t packs_s32(int32x4_t a, int32x4_t b)
    {
        return vcombine_s16(vqmovn_s32(a), vqmovn_s32(b));
    }

    static inline
    int16x8_t quantize(int16x8_t v, int16x8_t q, int32x4_t bias)
    {
        int32x4_t lo = vmlal_s16(bias, vget_low_s16(v), vget_low_s16(q));
        int32x4_t hi = vmlal_s16(bias, vget_high_s16(v), vget_high_s16(q));
        lo = vshrq_n_s32(lo, 15);
        hi = vshrq_n_s32(hi, 15);
        v = packs_s32(lo, hi);
        return v;
    }

    #define JPEG_TRANSPOSE16() \
        dct_trn16(v0, v1); \
        dct_trn16(v2, v3); \
        dct_trn16(v4, v5); \
        dct_trn16(v6, v7); \
        dct_trn32(v0, v2); \
        dct_trn32(v1, v3); \
        dct_trn32(v4, v6); \
        dct_trn32(v5, v7); \
        dct_trn64(v0, v4); \
        dct_trn64(v1, v5); \
        dct_trn64(v2, v6); \
        dct_trn64(v3, v7)

    #define JPEG_MUL2(v, x0, c0, x1, c1, f1, n) { \
        int32x4_t lo; \
        int32x4_t hi; \
        lo = vmull_s16(vget_low_s16(x0), c0); \
        lo = vml##f1##l_s16(lo, vget_low_s16(x1), c1); \
        lo = vshrq_n_s32(lo, n); \
        hi = vmull_s16(vget_high_s16(x0), c0); \
        hi = vml##f1##l_s16(hi, vget_high_s16(x1), c1); \
        hi = vshrq_n_s32(hi, n); \
        v = packs_s32(lo, hi); }

    #define JPEG_MUL4(v, x0, c0, x1, c1, x2, c2, x3, c3, f1, f2, f3, n) { \
        int32x4_t lo; \
        int32x4_t hi; \
        lo = vmull_s16(vget_low_s16(x0), c0); \
        lo = vml##f1##l_s16(lo, vget_low_s16(x1), c1); \
        lo = vml##f2##l_s16(lo, vget_low_s16(x2), c2); \
        lo = vml##f3##l_s16(lo, vget_low_s16(x3), c3); \
        lo = vshrq_n_s32(lo, n); \
        hi = vmull_s16(vget_high_s16(x0), c0); \
        hi = vml##f1##l_s16(hi, vget_high_s16(x1), c1); \
        hi = vml##f2##l_s16(hi, vget_high_s16(x2), c2); \
        hi = vml##f3##l_s16(hi, vget_high_s16(x3), c3); \
        hi = vshrq_n_s32(hi, n); \
        v = packs_s32(lo, hi); }

    #define JPEG_TRANSFORM(n) \
        JPEG_MUL2(v2, x8, c2, x7, c6, a, n); \
        JPEG_MUL2(v6, x8, c6, x7, c2, s, n); \
        JPEG_MUL4(v7, x0, c7, x1, c5, x2, c3, x3, c1, s, a, s, n); \
        JPEG_MUL4(v5, x0, c5, x1, c1, x2, c7, x3, c3, s, a, a, n); \
        JPEG_MUL4(v3, x0, c3, x1, c7, x2, c1, x3, c5, s, s, s, n); \
        JPEG_MUL4(v1, x0, c1, x1, c3, x2, c5, x3, c7, a, a, a, n);

    static
    void fdct_neon(s16* dest, const s16* data, const s16* qtable)
    {
        const int16x4_t c1 = vdup_n_s16(1420); // cos 1PI/16 * root(2)
        const int16x4_t c2 = vdup_n_s16(1338); // cos 2PI/16 * root(2)
        const int16x4_t c3 = vdup_n_s16(1204); // cos 3PI/16 * root(2)
        const int16x4_t c5 = vdup_n_s16(805);  // cos 5PI/16 * root(2)
        const int16x4_t c6 = vdup_n_s16(554);  // cos 6PI/16 * root(2)
        const int16x4_t c7 = vdup_n_s16(283);  // cos 7PI/16 * root(2)

        // load

        int16x8_t v0 = vld1q_s16(data + 0 * 8);
        int16x8_t v1 = vld1q_s16(data + 1 * 8);
        int16x8_t v2 = vld1q_s16(data + 2 * 8);
        int16x8_t v3 = vld1q_s16(data + 3 * 8);
        int16x8_t v4 = vld1q_s16(data + 4 * 8);
        int16x8_t v5 = vld1q_s16(data + 5 * 8);
        int16x8_t v6 = vld1q_s16(data + 6 * 8);
        int16x8_t v7 = vld1q_s16(data + 7 * 8);

        // pass 1

        JPEG_TRANSPOSE16();

        int16x8_t x8 = vaddq_s16(v0, v7);
        int16x8_t x0 = vsubq_s16(v0, v7);
        int16x8_t x7 = vaddq_s16(v1, v6);
        int16x8_t x1 = vsubq_s16(v1, v6);
        int16x8_t x6 = vaddq_s16(v2, v5);
        int16x8_t x2 = vsubq_s16(v2, v5);
        int16x8_t x5 = vaddq_s16(v3, v4);
        int16x8_t x3 = vsubq_s16(v3, v4);
        int16x8_t x4 = vaddq_s16(x8, x5);
        x8 = vsubq_s16(x8, x5);
        x5 = vaddq_s16(x7, x6);
        x7 = vsubq_s16(x7, x6);

        v0 = vaddq_s16(x4, x5);
        v4 = vsubq_s16(x4, x5);

        JPEG_TRANSFORM(10);

        // pass 2

        JPEG_TRANSPOSE16();

        x8 = vaddq_s16(v0, v7);
        x0 = vsubq_s16(v0, v7);
        x7 = vaddq_s16(v1, v6);
        x1 = vsubq_s16(v1, v6);
        x6 = vaddq_s16(v2, v5);
        x2 = vsubq_s16(v2, v5);
        x5 = vaddq_s16(v3, v4);
        x3 = vsubq_s16(v3, v4);
        x4 = vaddq_s16(x8, x5);
        x8 = vsubq_s16(x8, x5);
        x5 = vaddq_s16(x7, x6);
        x7 = vsubq_s16(x7, x6);

        v0 = vshrq_n_s16(vaddq_s16(x4, x5), 3);
        v4 = vshrq_n_s16(vsubq_s16(x4, x5), 3);

        JPEG_TRANSFORM(13);

        // quantize

        const int32x4_t bias = vdupq_n_s32(0x4000);
        const int16x8_t* q = reinterpret_cast<const int16x8_t *>(qtable);

        v0 = quantize(v0, q[0], bias);
        v1 = quantize(v1, q[1], bias);
        v2 = quantize(v2, q[2], bias);
        v3 = quantize(v3, q[3], bias);
        v4 = quantize(v4, q[4], bias);
        v5 = quantize(v5, q[5], bias);
        v6 = quantize(v6, q[6], bias);
        v7 = quantize(v7, q[7], bias);

        // store

        vst1q_s16(dest + 0 * 8, v0);
        vst1q_s16(dest + 1 * 8, v1);
        vst1q_s16(dest + 2 * 8, v2);
        vst1q_s16(dest + 3 * 8, v3);
        vst1q_s16(dest + 4 * 8, v4);
        vst1q_s16(dest + 5 * 8, v5);
        vst1q_s16(dest + 6 * 8, v6);
        vst1q_s16(dest + 7 * 8, v7);
    }

#endif // defined(MANGO_ENABLE_NEON)

    static inline
    u8* encode_dc(HuffmanEncoder& encoder, u8* p, s16 dc, const jpegEncoder::Channel& channel)
    {
        int coeff = dc - encoder.last_dc_value[channel.component];
        encoder.last_dc_value[channel.component] = dc;

        int absCoeff = std::abs(coeff);
        coeff -= (absCoeff != coeff);

        u32 size = absCoeff ? u32_log2(absCoeff) + 1 : 0;
        u32 mask = (1 << size) - 1;

        p = encoder.putBits(p, channel.dc_code[size] | (coeff & mask), channel.dc_size[size]);

        return p;
    }

    // ----------------------------------------------------------------------------
    // encode_block_scalar
    // ----------------------------------------------------------------------------

    static
    u8* encode_block_scalar(HuffmanEncoder& encoder, u8* p, const s16* input, const jpegEncoder::Channel& channel)
    {
        s16 block[64];
        encoder.fdct(block, input, channel.qtable);

        p = encode_dc(encoder, p, block[0], channel);
        const u8 zigzag_table_inverse [] =
        {
             0,  1,  8, 16,  9,  2,  3, 10,
            17, 24, 32, 25, 18, 11,  4,  5,
            12, 19, 26, 33, 40, 48, 41, 34,
            27, 20, 13,  6,  7, 14, 21, 28,
            35, 42, 49, 56, 57, 50, 43, 36,
            29, 22, 15, 23, 30, 37, 44, 51,
            58, 59, 52, 45, 38, 31, 39, 46,
            53, 60, 61, 54, 47, 55, 62, 63,
        };

        const u32* ac_code = channel.ac_code;
        const u16* ac_size = channel.ac_size;
        const u32 zero16_code = ac_code[1];
        const u32 zero16_size = ac_size[1];

        int counter = 0;

        for (int i = 1; i < 64; ++i)
        {
            int coeff = block[zigzag_table_inverse[i]];
            if (coeff)
            {
                while (counter > 15)
                {
                    counter -= 16;
                    p = encoder.putBits(p, zero16_code, zero16_size);
                }

                int absCoeff = std::abs(coeff);
                coeff -= (absCoeff != coeff);

                u32 size = u32_log2(absCoeff) + 1;
                u32 mask = (1 << size) - 1;

                int index = counter + size * 16;
                p = encoder.putBits(p, ac_code[index] | (coeff & mask), ac_size[index]);

                counter = 0;
            }
            else
            {
                ++counter;
            }
        }

        if (counter)
        {
            // only zeros left
            p = encoder.putBits(p, ac_code[0], ac_size[0]);
        }

        return p;
    }

#if defined(MANGO_ENABLE_SSE4_1)

    // ----------------------------------------------------------------------------
    // encode_block_sse41
    // ----------------------------------------------------------------------------

    constexpr s8 lane(s8 v, s8 offset)
    {
        return v == -1 ? -1 : (v & 7) * 2 + offset;
    }

    static inline
    int16x8 shuffle(__m128i v, s8 c0, s8 c1, s8 c2, s8 c3, s8 c4, s8 c5, s8 c6, s8 c7)
    {
        const __m128i s = _mm_setr_epi8(
            lane(c0, 0), lane(c0, 1), lane(c1, 0), lane(c1, 1),
            lane(c2, 0), lane(c2, 1), lane(c3, 0), lane(c3, 1),
            lane(c4, 0), lane(c4, 1), lane(c5, 0), lane(c5, 1),
            lane(c6, 0), lane(c6, 1), lane(c7, 0), lane(c7, 1));
        return int16x8(_mm_shuffle_epi8(v, s));
    }

    u64 zigzag_sse41(s16* out, const s16* in)
    {
        const __m128i* src = reinterpret_cast<const __m128i *>(in);

        const __m128i v0 = _mm_loadu_si128(src + 0); //  0 .. 7
        const __m128i v1 = _mm_loadu_si128(src + 1); //  8 .. 15
        const __m128i v2 = _mm_loadu_si128(src + 2); // 16 .. 23
        const __m128i v3 = _mm_loadu_si128(src + 3); // 24 .. 31
        const __m128i v4 = _mm_loadu_si128(src + 4); // 32 .. 39
        const __m128i v5 = _mm_loadu_si128(src + 5); // 40 .. 47
        const __m128i v6 = _mm_loadu_si128(src + 6); // 48 .. 55
        const __m128i v7 = _mm_loadu_si128(src + 7); // 56 .. 63

        constexpr s8 z = -1;

        // ------------------------------------------------------------------------
        //      0,  1,  8, 16,  9,  2,  3, 10,
        // ------------------------------------------------------------------------
        // v0:  x   x   -   -   -   x   x   -
        // v1:  -   -   x   -   x   -   -   x
        // v2:  -   -   -   x   -   -   -   -
        // v3:  -   -   -   -   -   -   -   -
        // v4:  -   -   -   -   -   -   -   -
        // v5:  -   -   -   -   -   -   -   -
        // v6:  -   -   -   -   -   -   -   -
        // v7:  -   -   -   -   -   -   -   -

        __m128i row0 = shuffle(v0, 0, 1, z,  z, z, 2, 3,  z) |
                       shuffle(v1, z, z, 8,  z, 9, z, z, 10) |
                       shuffle(v2, z, z, z, 16, z, z, z,  z);

        // ------------------------------------------------------------------------
        //     17, 24, 32, 25, 18, 11,  4,  5,
        // ------------------------------------------------------------------------
        // v0:  -   -   -   -   -   -   x   x
        // v1:  -   -   -   -   -   x   -   -
        // v2:  x   -   -   -   x   -   -   -
        // v3:  -   x   -   x   -   -   -   -
        // v4:  -   -   x   -   -   -   -   -
        // v5:  -   -   -   -   -   -   -   -
        // v6:  -   -   -   -   -   -   -   -
        // v7:  -   -   -   -   -   -   -   -

        __m128i row1 = shuffle(v0,  z,  z, z,  z,  z,  z, 4, 5) |
                       shuffle(v1,  z,  z, z,  z,  z, 11, z, z) |
                       shuffle(v2, 17,  z, z,  z, 18,  z, z, z) |
                       shuffle(v3,  z, 24, z, 25,  z,  z, z, z) |
                       shuffle(v4,  z, z, 32,  z,  z,  z, z, z);

        // ------------------------------------------------------------------------
        //     12, 19, 26, 33, 40, 48, 41, 34,
        // ------------------------------------------------------------------------
        // v0:  -   -   -   -   -   -   -   -
        // v1:  x   -   -   -   -   -   -   -
        // v2:  -   x   -   -   -   -   -   -
        // v3:  -   -   x   -   -   -   -   -
        // v4:  -   -   -   x   -   -   -   x
        // v5:  -   -   -   -   x   -   x   -
        // v6:  -   -   -   -   -   x   -   -
        // v7:  -   -   -   -   -   -   -   -

        __m128i row2 = shuffle(v1, 12,  z,  z,  z,  z,  z,  z,  z) |
                       shuffle(v2,  z, 19,  z,  z,  z,  z,  z,  z) |
                       shuffle(v3,  z,  z, 26,  z,  z,  z,  z,  z) |
                       shuffle(v4,  z,  z,  z, 33,  z,  z,  z, 34) |
                       shuffle(v5,  z,  z,  z,  z, 40,  z, 41,  z) |
                       shuffle(v6,  z,  z,  z,  z,  z, 48,  z,  z);

        // ------------------------------------------------------------------------
        //     27, 20, 13,  6,  7, 14, 21, 28,
        // ------------------------------------------------------------------------
        // v0:  -   -   -   x   x   -   -   -
        // v1:  -   -   x   -   -   x   -   -
        // v2:  -   x   -   -   -   -   x   -
        // v3:  x   -   -   -   -   -   -   x
        // v4:  -   -   -   -   -   -   -   -
        // v5:  -   -   -   -   -   -   -   -
        // v6:  -   -   -   -   -   -   -   -
        // v7:  -   -   -   -   -   -   -   -

        __m128i row3 = shuffle(v0,  z,  z,  z, 6, 7,  z,  z,  z) |
                       shuffle(v1,  z,  z, 13, z, z, 14,  z,  z) |
                       shuffle(v2,  z, 20,  z, z, z,  z, 21,  z) |
                       shuffle(v3, 27,  z,  z, z, z,  z,  z, 28);

        // ------------------------------------------------------------------------
        //     35, 42, 49, 56, 57, 50, 43, 36,
        // ------------------------------------------------------------------------
        // v0:  -   -   -   -   -   -   -   -
        // v1:  -   -   -   -   -   -   -   -
        // v2:  -   -   -   -   -   -   -   -
        // v3:  -   -   -   -   -   -   -   -
        // v4:  x   -   -   -   -   -   -   x
        // v5:  -   x   -   -   -   -   x   -
        // v6:  -   -   x   -   -   x   -   -
        // v7:  -   -   -   x   x   -   -   -

        __m128i row4 = shuffle(v4, 35,  z,  z,  z,  z,  z,  z, 36) |
                       shuffle(v5,  z, 42,  z,  z,  z,  z, 43,  z) |
                       shuffle(v6,  z,  z, 49,  z,  z, 50,  z,  z) |
                       shuffle(v7,  z,  z,  z, 56, 57,  z,  z,  z);

        // ------------------------------------------------------------------------
        //     29, 22, 15, 23, 30, 37, 44, 51,
        // ------------------------------------------------------------------------
        // v0:  -   -   -   -   -   -   -   -
        // v1:  -   -   x   -   -   -   -   -
        // v2:  -   x   -   x   -   -   -   -
        // v3:  x   -   -   -   x   -   -   -
        // v4:  -   -   -   -   -   x   -   -
        // v5:  -   -   -   -   -   -   x   -
        // v6:  -   -   -   -   -   -   -   x
        // v7:  -   -   -   -   -   -   -   -

        __m128i row5 = shuffle(v1,  z,  z, 15,  z,  z,  z,  z,  z) |
                       shuffle(v2,  z, 22,  z, 23,  z,  z,  z,  z) |
                       shuffle(v3, 29,  z,  z,  z, 30,  z,  z,  z) |
                       shuffle(v4,  z,  z,  z,  z,  z, 37,  z,  z) |
                       shuffle(v5,  z,  z,  z,  z,  z,  z, 44,  z) |
                       shuffle(v6,  z,  z,  z,  z,  z,  z,  z, 51);

        // ------------------------------------------------------------------------
        //     58, 59, 52, 45, 38, 31, 39, 46,
        // ------------------------------------------------------------------------
        // v0:  -   -   -   -   -   -   -   -
        // v1:  -   -   -   -   -   -   -   -
        // v2:  -   -   -   -   -   -   -   -
        // v3:  -   -   -   -   -   x   -   -
        // v4:  -   -   -   -   x   -   x   -
        // v5:  -   -   -   x   -   -   -   x
        // v6:  -   -   x   -   -   -   -   -
        // v7:  x   x   -   -   -   -   -   -

        __m128i row6 = shuffle(v3,  z,  z,  z,  z,  z, 31,  z,  z) |
                       shuffle(v4,  z,  z,  z,  z, 38,  z, 39,  z) |
                       shuffle(v5,  z,  z,  z, 45,  z,  z,  z, 46) |
                       shuffle(v6,  z,  z, 52,  z,  z,  z,  z,  z) |
                       shuffle(v7, 58, 59,  z,  z,  z,  z,  z,  z);

        // ------------------------------------------------------------------------
        //     53, 60, 61, 54, 47, 55, 62, 63,
        // ------------------------------------------------------------------------
        // v0:  -   -   -   -   -   -   -   -
        // v1:  -   -   -   -   -   -   -   -
        // v2:  -   -   -   -   -   -   -   -
        // v3:  -   -   -   -   -   -   -   -
        // v4:  -   -   -   -   -   -   -   -
        // v5:  -   -   -   -   x   -   -   -
        // v6:  x   -   -   x   -   x   -   -
        // v7:  -   x   x   -   -   -   x   x

        __m128i row7 = shuffle(v5,  z,  z,  z,  z, 47,  z,  z,  z) |
                       shuffle(v6, 53,  z,  z, 54,  z, 55,  z,  z) |
                       shuffle(v7,  z, 60, 61,  z,  z,  z, 62, 63);

        // compute zeromask
        const __m128i zero = _mm_setzero_si128();
        __m128i zero0 = _mm_packs_epi16(_mm_cmpeq_epi16(row0, zero), _mm_cmpeq_epi16(row1, zero));
        __m128i zero1 = _mm_packs_epi16(_mm_cmpeq_epi16(row2, zero), _mm_cmpeq_epi16(row3, zero));
        __m128i zero2 = _mm_packs_epi16(_mm_cmpeq_epi16(row4, zero), _mm_cmpeq_epi16(row5, zero));
        __m128i zero3 = _mm_packs_epi16(_mm_cmpeq_epi16(row6, zero), _mm_cmpeq_epi16(row7, zero));
        u64 mask_lo = u64(_mm_movemask_epi8(zero0)) | ((u64(_mm_movemask_epi8(zero1))) << 16);
        u64 mask_hi = u64(_mm_movemask_epi8(zero2)) | ((u64(_mm_movemask_epi8(zero3))) << 16);
        u64 zeromask = ~((mask_hi << 32) | mask_lo);

        __m128i* dest = reinterpret_cast<__m128i *>(out);
        _mm_storeu_si128(dest + 0, row0);
        _mm_storeu_si128(dest + 1, row1);
        _mm_storeu_si128(dest + 2, row2);
        _mm_storeu_si128(dest + 3, row3);
        _mm_storeu_si128(dest + 4, row4);
        _mm_storeu_si128(dest + 5, row5);
        _mm_storeu_si128(dest + 6, row6);
        _mm_storeu_si128(dest + 7, row7);

        return zeromask;
    }

    static
    u8* encode_block_sse41_dct(HuffmanEncoder& encoder, u8* p, const s16* block, const jpegEncoder::Channel& channel)
    {
        s16 temp[64];
        u64 zeromask = zigzag_sse41(temp, block);

        p = encode_dc(encoder, p, temp[0], channel);
        zeromask >>= 1;

        const u32* ac_code = channel.ac_code;
        const u16* ac_size = channel.ac_size;
        const u32 zero16_code = ac_code[1];
        const u32 zero16_size = ac_size[1];

        for (int i = 1; i < 64; ++i)
        {
            if (!zeromask)
            {
                // only zeros left
                p = encoder.putBits(p, ac_code[0], ac_size[0]);
                break;
            }

            int counter = u64_tzcnt(zeromask); // BMI
            zeromask >>= (counter + 1);
            i += counter;

            while (counter > 15)
            {
                counter -= 16;
                p = encoder.putBits(p, zero16_code, zero16_size);
            }

            int coeff = temp[i];
            int absCoeff = std::abs(coeff);
            coeff -= (absCoeff != coeff);

            u32 size = u32_log2(absCoeff) + 1;
            u32 mask = (1 << size) - 1;

            int index = counter + size * 16;
            p = encoder.putBits(p, ac_code[index] | (coeff & mask), ac_size[index]);
        }

        return p;
    }

    static
    u8* encode_block_sse41(HuffmanEncoder& encoder, u8* p, const s16* input, const jpegEncoder::Channel& channel)
    {
        s16 block[64];
        encoder.fdct(block, input, channel.qtable);
        return encode_block_sse41_dct(encoder, p, block, channel);
    }

#endif // defined(MANGO_ENABLE_SSE4_1)

#if defined(MANGO_ENABLE_AVX512)

    // ----------------------------------------------------------------------------
    // encode_block_avx512
    // ----------------------------------------------------------------------------

//#define PROTOTYPE_PARALLEL_COEFFICIENTS
#ifdef PROTOTYPE_PARALLEL_COEFFICIENTS

    static inline
    __m512i getSymbolSize(__m512i absCoeff)
    {
        int16x32 value(absCoeff);
        int16x32 base(0);
        int16x32 temp;
        mask16x32 mask;

        temp = value & 0xff00;
        mask = temp != 0;
        base = select(mask, base | 8, base);
        value = select(mask, temp, value);

        temp = value & 0xf0f0;
        mask = temp != 0;
        base = select(mask, base | 4, base);
        value = select(mask, temp, value);

        temp = value & 0xcccc;
        mask = temp != 0;
        base = select(mask, base | 2, base);
        value = select(mask, temp, value);

        temp = value & 0xaaaa;
        mask = temp != 0;
        base = select(mask, base | 1, base);
        value = select(mask, temp, value);

        base += 1;

        return base;
    }

    static
    inline __m512i absSymbolSize(__m512i* ptr_sz, __m512i coeff)
    {
        __m512i absCoeff = _mm512_abs_epi16(coeff);

        __m512i one = _mm512_set1_epi16(1);
        __mmask32 mask = ~_mm512_cmpeq_epi16_mask(absCoeff, coeff);
        coeff = _mm512_mask_sub_epi16(coeff, mask, coeff, one);

        __m512i sz = getSymbolSize(absCoeff);
        _mm512_storeu_si512(ptr_sz, sz);

        return coeff;
    }

#endif // PROTOTYPE_PARALLEL_COEFFICIENTS

    u64 zigzag_avx512bw(s16* out, const s16* in)
    {
        static const u16 zigzag_shuffle [] =
        {
             0,  1,  8, 16,  9,  2,  3, 10,
            17, 24, 32, 25, 18, 11,  4,  5,
            12, 19, 26, 33, 40, 48, 41, 34,
            27, 20, 13,  6,  7, 14, 21, 28,
            35, 42, 49, 56, 57, 50, 43, 36,
            29, 22, 15, 23, 30, 37, 44, 51,
            58, 59, 52, 45, 38, 31, 39, 46,
            53, 60, 61, 54, 47, 55, 62, 63
        };

        const __m512i* src = reinterpret_cast<const __m512i *>(in);
        const __m512i* table = reinterpret_cast<const __m512i *>(zigzag_shuffle);

        const __m512i src0 = _mm512_loadu_si512(src + 0);
        const __m512i src1 = _mm512_loadu_si512(src + 1);
        const __m512i table0 = _mm512_loadu_si512(table + 0);
        const __m512i table1 = _mm512_loadu_si512(table + 1);
        const __m512i v0 = _mm512_permutex2var_epi16(src0, table0, src1);
        const __m512i v1 = _mm512_permutex2var_epi16(src0, table1, src1);

        // compute zeromask
        const __m512i zero = _mm512_setzero_si512();
        __mmask32 mask_lo = _mm512_cmpneq_epu16_mask(v0, zero);
        __mmask32 mask_hi = _mm512_cmpneq_epu16_mask(v1, zero);
        u64 zeromask = (u64(mask_hi) << 32) | mask_lo;

        __m512i* dest = reinterpret_cast<__m512i *>(out);

        _mm512_storeu_si512(dest + 0, v0);
        _mm512_storeu_si512(dest + 1, v1);

        return zeromask;
    }

    static
    u8* encode_block_avx512bw(HuffmanEncoder& encoder, u8* p, const s16* input, const jpegEncoder::Channel& channel)
    {
        s16 block[64];
        encoder.fdct(block, input, channel.qtable);

        s16 temp[64];
        u64 zeromask = zigzag_avx512bw(temp, block);

        p = encode_dc(encoder, p, temp[0], channel);
        zeromask >>= 1;

        const u32* ac_code = channel.ac_code;
        const u16* ac_size = channel.ac_size;
        const u32 zero16_code = ac_code[1];
        const u32 zero16_size = ac_size[1];

#ifdef PROTOTYPE_PARALLEL_COEFFICIENTS
        s16 s_coeff[64];
        s16 s_size[64];
        __m512i c0 = *(__m512i*)(temp + 0);
        __m512i c1 = *(__m512i*)(temp + 32);
        c0 = absSymbolSize( (__m512i*)(s_size + 0), c0);
        c1 = absSymbolSize( (__m512i*)(s_size + 32), c1);
        *(__m512i*)(s_coeff + 0) = c0;
        *(__m512i*)(s_coeff + 32) = c1;
#endif

        for (int i = 1; i < 64; ++i)
        {
            if (!zeromask)
            {
                // only zeros left
                p = encoder.putBits(p, ac_code[0], ac_size[0]);
                break;
            }

            int counter = u64_tzcnt(zeromask); // BMI
            zeromask >>= (counter + 1);
            i += counter;

            while (counter > 15)
            {
                counter -= 16;
                p = encoder.putBits(p, zero16_code, zero16_size);
            }

#ifdef PROTOTYPE_PARALLEL_COEFFICIENTS
            int coeff = s_coeff[i];
            u32 size = s_size[i];
            u32 mask = (1 << size) - 1;
#else
            int coeff = temp[i];
            int absCoeff = std::abs(coeff);
            coeff -= (absCoeff != coeff);

            u32 size = u32_log2(absCoeff) + 1;
            u32 mask = (1 << size) - 1;
#endif

            int index = counter + size * 16;
            p = encoder.putBits(p, ac_code[index] | (coeff & mask), ac_size[index]);
        }

        return p;
    }

#endif // defined(MANGO_ENABLE_AVX512)

#if defined(MANGO_ENABLE_NEON64)

    // ----------------------------------------------------------------------------
    // encode_block_neon
    // ----------------------------------------------------------------------------

#if defined(MANGO_COMPILER_GCC)

    static inline
    uint8x16x4_t jpeg_vld1q_u8_x4(const u8* p)
    {
        uint8x16x4_t result;
        result.val[0] = vld1q_u8(p +  0);
        result.val[1] = vld1q_u8(p + 16);
        result.val[2] = vld1q_u8(p + 32);
        result.val[3] = vld1q_u8(p + 48);
        return result;
    }

    static inline
    int8x16x4_t jpeg_vld1q_s8_x4(const s8* p)
    {
        int8x16x4_t result;
        result.val[0] = vld1q_s8(p +  0);
        result.val[1] = vld1q_s8(p + 16);
        result.val[2] = vld1q_s8(p + 32);
        result.val[3] = vld1q_s8(p + 48);
        return result;
    }

#else

    static inline
    uint8x16x4_t jpeg_vld1q_u8_x4(const u8 *p)
    {
        return vld1q_u8_x4(p);
    }

    static inline
    int8x16x4_t jpeg_vld1q_s8_x4(const s8 *p)
    {
        return vld1q_s8_x4(p);
    }

#endif // MANGO_COMPILER_GCC

    u64 zigzag_neon64(s16* out, const s16* in)
    {

#define ID(x) x * 2 + 0, x * 2 + 1
#define ID_255 255, 255

        const u8 zigzag_shuffle [] =
        {
            ID( 0), ID( 1), ID( 8), ID(16), ID(9),  ID( 2), ID( 3), ID(10),
            ID(17), ID(24), ID_255, ID(25), ID(18), ID(11), ID( 4), ID( 5),
            ID_255, ID( 3), ID(10), ID(17), ID(24), ID_255, ID(25), ID(18),
            ID(27), ID(20), ID(13), ID( 6), ID( 7), ID(14), ID(21), ID(28),
            ID( 3), ID(10), ID(17), ID(24), ID(25), ID(18), ID(11), ID( 4),
            ID(13), ID( 6), ID_255, ID( 7), ID(14), ID(21), ID(28), ID_255,
            ID(26), ID(27), ID(20), ID(13), ID( 6), ID_255, ID(7),  ID(14),
            ID(13), ID(20), ID(21), ID(14), ID( 7), ID(15), ID(22), ID(23),
        };

#undef ID
#undef ID_255

        const uint8x16x4_t idx_rows_0123 = jpeg_vld1q_u8_x4(zigzag_shuffle + 0 * 8);
        const uint8x16x4_t idx_rows_4567 = jpeg_vld1q_u8_x4(zigzag_shuffle + 8 * 8);

        const int8x16x4_t tbl_rows_0123 = jpeg_vld1q_s8_x4((s8 *)(in + 0 * 8));
        const int8x16x4_t tbl_rows_4567 = jpeg_vld1q_s8_x4((s8 *)(in + 4 * 8));

        const int8x16x4_t tbl_rows_2345 =
        {{
            tbl_rows_0123.val[2], tbl_rows_0123.val[3],
            tbl_rows_4567.val[0], tbl_rows_4567.val[1]
        }};
        const int8x16x3_t tbl_rows_567 =
        {{
            tbl_rows_4567.val[1], tbl_rows_4567.val[2], tbl_rows_4567.val[3]
        }};

        // shuffle coefficients
        int16x8_t row0 = vreinterpretq_s16_s8(vqtbl4q_s8(tbl_rows_0123, idx_rows_0123.val[0]));
        int16x8_t row1 = vreinterpretq_s16_s8(vqtbl4q_s8(tbl_rows_0123, idx_rows_0123.val[1]));
        int16x8_t row2 = vreinterpretq_s16_s8(vqtbl4q_s8(tbl_rows_2345, idx_rows_0123.val[2]));
        int16x8_t row3 = vreinterpretq_s16_s8(vqtbl4q_s8(tbl_rows_0123, idx_rows_0123.val[3]));
        int16x8_t row4 = vreinterpretq_s16_s8(vqtbl4q_s8(tbl_rows_4567, idx_rows_4567.val[0]));
        int16x8_t row5 = vreinterpretq_s16_s8(vqtbl4q_s8(tbl_rows_2345, idx_rows_4567.val[1]));
        int16x8_t row6 = vreinterpretq_s16_s8(vqtbl4q_s8(tbl_rows_4567, idx_rows_4567.val[2]));
        int16x8_t row7 = vreinterpretq_s16_s8(vqtbl3q_s8(tbl_rows_567, idx_rows_4567.val[3]));

        // patch "holes" left in the shuffle table (ID_255)
        row1 = vsetq_lane_s16(vgetq_lane_s16(vreinterpretq_s16_s8(tbl_rows_4567.val[0]), 0), row1, 2);
        row2 = vsetq_lane_s16(vgetq_lane_s16(vreinterpretq_s16_s8(tbl_rows_0123.val[1]), 4), row2, 0);
        row2 = vsetq_lane_s16(vgetq_lane_s16(vreinterpretq_s16_s8(tbl_rows_4567.val[2]), 0), row2, 5);
        row5 = vsetq_lane_s16(vgetq_lane_s16(vreinterpretq_s16_s8(tbl_rows_0123.val[1]), 7), row5, 2);
        row5 = vsetq_lane_s16(vgetq_lane_s16(vreinterpretq_s16_s8(tbl_rows_4567.val[2]), 3), row5, 7);
        row6 = vsetq_lane_s16(vgetq_lane_s16(vreinterpretq_s16_s8(tbl_rows_0123.val[3]), 7), row6, 5);

        // zeromask
        const uint16x8_t zero = vdupq_n_u16(0);
        uint8x8_t gt0 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row0), zero));
        uint8x8_t gt1 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row1), zero));
        uint8x8_t gt2 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row2), zero));
        uint8x8_t gt3 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row3), zero));
        uint8x8_t gt4 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row4), zero));
        uint8x8_t gt5 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row5), zero));
        uint8x8_t gt6 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row6), zero));
        uint8x8_t gt7 = vmovn_u16(vcgtq_u16(vreinterpretq_u16_s16(row7), zero));

        const uint8x16_t mask = { 1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128 };
        uint8x16_t gt01 = vandq_u8(vcombine_u8(gt0, gt1), mask);
        uint8x16_t gt23 = vandq_u8(vcombine_u8(gt2, gt3), mask);
        uint8x16_t gt45 = vandq_u8(vcombine_u8(gt4, gt5), mask);
        uint8x16_t gt67 = vandq_u8(vcombine_u8(gt6, gt7), mask);
        uint8x16_t gt0123 = vpaddq_u8(gt01, gt23);
        uint8x16_t gt4567 = vpaddq_u8(gt45, gt67);
        uint8x16_t gt01234567 = vpaddq_u8(gt0123, gt4567);
        uint8x16_t x = vpaddq_u8(gt01234567, gt01234567);
        u64 zeromask = vgetq_lane_u64(vreinterpretq_u64_u8(x), 0);

        vst1q_s16(out + 0 * 8, row0);
        vst1q_s16(out + 1 * 8, row1);
        vst1q_s16(out + 2 * 8, row2);
        vst1q_s16(out + 3 * 8, row3);
        vst1q_s16(out + 4 * 8, row4);
        vst1q_s16(out + 5 * 8, row5);
        vst1q_s16(out + 6 * 8, row6);
        vst1q_s16(out + 7 * 8, row7);

        return zeromask;
    }

    static
    u8* encode_block_neon64(HuffmanEncoder& encoder, u8* p, const s16* input, const jpegEncoder::Channel& channel)
    {
        s16 block[64];
        encoder.fdct(block, input, channel.qtable);

        s16 temp[64];
        u64 zeromask = zigzag_neon64(temp, block);

        p = encode_dc(encoder, p, temp[0], channel);
        zeromask >>= 1;

        const u32* ac_code = channel.ac_code;
        const u16* ac_size = channel.ac_size;
        const u32 zero16_code = ac_code[1];
        const u32 zero16_size = ac_size[1];

        for (int i = 1; i < 64; ++i)
        {
            if (!zeromask)
            {
                // only zeros left
                p = encoder.putBits(p, ac_code[0], ac_size[0]);
                break;
            }

            int counter = u64_tzcnt(zeromask);
            zeromask >>= (counter + 1);
            i += counter;

            while (counter > 15)
            {
                counter -= 16;
                p = encoder.putBits(p, zero16_code, zero16_size);
            }

            int coeff = temp[i];
            int absCoeff = std::abs(coeff);
            coeff -= (absCoeff != coeff);

            u32 size = u32_log2(absCoeff) + 1;
            u32 mask = (1 << size) - 1;

            int index = counter + size * 16;
            p = encoder.putBits(p, ac_code[index] | (coeff & mask), ac_size[index]);
        }

        return p;
    }

#endif // defined(MANGO_ENABLE_NEON64)

    // ----------------------------------------------------------------------------
    // read_xxx_format
    // ----------------------------------------------------------------------------

    static
    void compute_1x1_ycbcr(s16* dest, int r, int g, int b)
    {
        int y = (76 * r + 151 * g + 29 * b) >> 8;
        int cr = ((r - y) * 182) >> 8;
        int cb = ((b - y) * 144) >> 8;
        dest[0 * 64] = s16(y - 128);
        dest[1 * 64] = s16(cb);
        dest[2 * 64] = s16(cr);
    }

    static
    void read_8x8_y_format_clip(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        for (int y = 0; y < rows; ++y)
        {
            for (int x = 0; x < cols; ++x)
            {
                *block++ = input[x] - 128;
            }

            // replicate last column
            if (cols < 8)
            {
                const int count = 8 - cols;
                std::fill_n(block, count, block[-1]);
                block += count;
            }

            input += stride;
        }

        // replicate last row
        for (int y = rows; y < 8; ++y)
        {
            std::memcpy(block, block - 8, 16);
            block += 8;
        }
    }

    static
    void read_8x8_bgr_format_clip(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        for (int y = 0; y < rows; ++y)
        {
            const u8* scan = input;

            for (int x = 0; x < cols; ++x)
            {
                int r = scan[2];
                int g = scan[1];
                int b = scan[0];
                compute_1x1_ycbcr(block, r, g, b);
                ++block;
                scan += 3;
            }

            // replicate last column
            if (cols < 8)
            {
                const int count = 8 - cols;
                std::fill_n(block + 0 * 64, count, block[0 * 64 - 1]);
                std::fill_n(block + 1 * 64, count, block[1 * 64 - 1]);
                std::fill_n(block + 2 * 64, count, block[2 * 64 - 1]);
                block += count;
            }

            input += stride;
        }

        // replicate last row
        for (int y = rows; y < 8; ++y)
        {
            std::memcpy(block + 0 * 64, block + 0 * 64 - 8, 16);
            std::memcpy(block + 1 * 64, block + 1 * 64 - 8, 16);
            std::memcpy(block + 2 * 64, block + 2 * 64 - 8, 16);
            block += 8;
        }
    }

    static
    void read_8x8_rgb_format_clip(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        for (int y = 0; y < rows; ++y)
        {
            const u8* scan = input;
            for (int x = 0; x < cols; ++x)
            {
                int r = scan[0];
                int g = scan[1];
                int b = scan[2];
                compute_1x1_ycbcr(block, r, g, b);
                ++block;
                scan += 3;
            }

            // replicate last column
            if (cols < 8)
            {
                const int count = 8 - cols;
                std::fill_n(block + 0 * 64, count, block[0 * 64 - 1]);
                std::fill_n(block + 1 * 64, count, block[1 * 64 - 1]);
                std::fill_n(block + 2 * 64, count, block[2 * 64 - 1]);
                block += count;
            }

            input += stride;
        }

        // replicate last row
        for (int y = rows; y < 8; ++y)
        {
            std::memcpy(block + 0 * 64, block + 0 * 64 - 8, 16);
            std::memcpy(block + 1 * 64, block + 1 * 64 - 8, 16);
            std::memcpy(block + 2 * 64, block + 2 * 64 - 8, 16);
            block += 8;
        }
    }

    static
    void read_8x8_bgra_format_clip(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        for (int y = 0; y < rows; ++y)
        {
            const u8* scan = input;
            for (int x = 0; x < cols; ++x)
            {
                s16 r = scan[2];
                s16 g = scan[1];
                s16 b = scan[0];
                compute_1x1_ycbcr(block, r, g, b);
                ++block;
                scan += 4;
            }

            // replicate last column
            if (cols < 8)
            {
                const int count = 8 - cols;
                std::fill_n(block + 0 * 64, count, block[0 * 64 - 1]);
                std::fill_n(block + 1 * 64, count, block[1 * 64 - 1]);
                std::fill_n(block + 2 * 64, count, block[2 * 64 - 1]);
                block += count;
            }

            input += stride;
        }

        // replicate last row
        for (int y = rows; y < 8; ++y)
        {
            std::memcpy(block + 0 * 64, block + 0 * 64 - 8, 16);
            std::memcpy(block + 1 * 64, block + 1 * 64 - 8, 16);
            std::memcpy(block + 2 * 64, block + 2 * 64 - 8, 16);
            block += 8;
        }
    }

    static
    void read_8x8_rgba_format_clip(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        for (int y = 0; y < rows; ++y)
        {
            const u8* scan = input;
            for (int x = 0; x < cols; ++x)
            {
                int r = scan[0];
                int g = scan[1];
                int b = scan[2];
                compute_1x1_ycbcr(block, r, g, b);
                ++block;
                scan += 4;
            }

            // replicate last column
            if (cols < 8)
            {
                const int count = 8 - cols;
                std::fill_n(block + 0 * 64, count, block[0 * 64 - 1]);
                std::fill_n(block + 1 * 64, count, block[1 * 64 - 1]);
                std::fill_n(block + 2 * 64, count, block[2 * 64 - 1]);
                block += count;
            }

            input += stride;
        }

        // replicate last row
        for (int y = rows; y < 8; ++y)
        {
            std::memcpy(block + 0 * 64, block + 0 * 64 - 8, 16);
            std::memcpy(block + 1 * 64, block + 1 * 64 - 8, 16);
            std::memcpy(block + 2 * 64, block + 2 * 64 - 8, 16);
            block += 8;
        }
    }

#if defined(MANGO_ENABLE_SSE2) || defined(MANGO_ENABLE_SSE4_1)

    static
    void compute_1x1_ycbcr_sse2(s16* dest, __m128i r, __m128i g, __m128i b)
    {
        const __m128i c076 = _mm_set1_epi16(76);
        const __m128i c151 = _mm_set1_epi16(151);
        const __m128i c029 = _mm_set1_epi16(29);
        const __m128i c128 = _mm_set1_epi16(128);
        const __m128i c182 = _mm_set1_epi16(182);
        const __m128i c144 = _mm_set1_epi16(144);

        // compute luminance
        __m128i s0 = _mm_mullo_epi16(r, c076);
        __m128i s1 = _mm_mullo_epi16(g, c151);
        __m128i s2 = _mm_mullo_epi16(b, c029);
        __m128i s = _mm_add_epi16(s0, _mm_add_epi16(s1, s2));
        s = _mm_srli_epi16(s, 8);

        // compute chroma
        __m128i cr = _mm_sub_epi16(r, s);
        __m128i cb = _mm_sub_epi16(b, s);
        cr = _mm_mullo_epi16(cr, c182);
        cb = _mm_mullo_epi16(cb, c144);
        cr = _mm_srai_epi16(cr, 8);
        cb = _mm_srai_epi16(cb, 8);

        // adjust bias
        s = _mm_sub_epi16(s, c128);

        // store
        __m128i* ptr = reinterpret_cast<__m128i*>(dest);
        _mm_storeu_si128(ptr +  0, s);
        _mm_storeu_si128(ptr +  8, cb);
        _mm_storeu_si128(ptr + 16, cr);
    }

#endif // defined(MANGO_ENABLE_SSE2) || defined(MANGO_ENABLE_SSE4_1)

#if defined(MANGO_ENABLE_SSE2)

    static
    void read_8x8_y_format_sse2(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        // load
        __m128i v0 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)); input += stride;
        __m128i v1 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)); input += stride;
        __m128i v2 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)); input += stride;
        __m128i v3 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)); input += stride;
        __m128i v4 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)); input += stride;
        __m128i v5 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)); input += stride;
        __m128i v6 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input)); input += stride;
        __m128i v7 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(input));

        // adjust bias
        __m128i bias = _mm_set1_epi8(-128);
        v0 = _mm_sub_epi8(v0, bias);
        v1 = _mm_sub_epi8(v1, bias);
        v2 = _mm_sub_epi8(v2, bias);
        v3 = _mm_sub_epi8(v3, bias);
        v4 = _mm_sub_epi8(v4, bias);
        v5 = _mm_sub_epi8(v5, bias);
        v6 = _mm_sub_epi8(v6, bias);
        v7 = _mm_sub_epi8(v7, bias);

        // sign-extend
#if defined(MANGO_ENABLE_SSE4_1)
        v0 = _mm_cvtepi8_epi16(v0);
        v1 = _mm_cvtepi8_epi16(v1);
        v2 = _mm_cvtepi8_epi16(v2);
        v3 = _mm_cvtepi8_epi16(v3);
        v4 = _mm_cvtepi8_epi16(v4);
        v5 = _mm_cvtepi8_epi16(v5);
        v6 = _mm_cvtepi8_epi16(v6);
        v7 = _mm_cvtepi8_epi16(v7);
#else
        __m128i zero = _mm_setzero_si128();
        v0 = _mm_unpacklo_epi8(v0, _mm_cmpgt_epi8(zero, v0));
        v1 = _mm_unpacklo_epi8(v1, _mm_cmpgt_epi8(zero, v1));
        v2 = _mm_unpacklo_epi8(v2, _mm_cmpgt_epi8(zero, v2));
        v3 = _mm_unpacklo_epi8(v3, _mm_cmpgt_epi8(zero, v3));
        v4 = _mm_unpacklo_epi8(v4, _mm_cmpgt_epi8(zero, v4));
        v5 = _mm_unpacklo_epi8(v5, _mm_cmpgt_epi8(zero, v5));
        v6 = _mm_unpacklo_epi8(v6, _mm_cmpgt_epi8(zero, v6));
        v7 = _mm_unpacklo_epi8(v7, _mm_cmpgt_epi8(zero, v7));
#endif

        // store
        __m128i* dest = reinterpret_cast<__m128i*>(block);
        _mm_storeu_si128(dest + 0, v0);
        _mm_storeu_si128(dest + 1, v1);
        _mm_storeu_si128(dest + 2, v2);
        _mm_storeu_si128(dest + 3, v3);
        _mm_storeu_si128(dest + 4, v4);
        _mm_storeu_si128(dest + 5, v5);
        _mm_storeu_si128(dest + 6, v6);
        _mm_storeu_si128(dest + 7, v7);
    }

    static
    void read_8x8_bgra_format_sse2(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        const __m128i mask = _mm_set1_epi32(0xff);

        for (int y = 0; y < 8; ++y)
        {
            const __m128i* ptr = reinterpret_cast<const __m128i*>(input);

            __m128i b0 = _mm_loadu_si128(ptr + 0);
            __m128i b1 = _mm_loadu_si128(ptr + 1);
            __m128i g0 = _mm_srli_epi32(b0, 8);
            __m128i g1 = _mm_srli_epi32(b1, 8);
            __m128i r0 = _mm_srli_epi32(b0, 16);
            __m128i r1 = _mm_srli_epi32(b1, 16);
            b0 = _mm_and_si128(b0, mask);
            b1 = _mm_and_si128(b1, mask);
            g0 = _mm_and_si128(g0, mask);
            g1 = _mm_and_si128(g1, mask);
            r0 = _mm_and_si128(r0, mask);
            r1 = _mm_and_si128(r1, mask);
            __m128i b = _mm_packs_epi32(b0, b1);
            __m128i g = _mm_packs_epi32(g0, g1);
            __m128i r = _mm_packs_epi32(r0, r1);

            compute_1x1_ycbcr_sse2(block, r, g, b);

            block += 8;
            input += stride;
        }
    }

    static
    void read_8x8_rgba_format_sse2(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        const __m128i mask = _mm_set1_epi32(0xff);

        for (int y = 0; y < 8; ++y)
        {
            const __m128i* ptr = reinterpret_cast<const __m128i*>(input);

            __m128i r0 = _mm_loadu_si128(ptr + 0);
            __m128i r1 = _mm_loadu_si128(ptr + 1);
            __m128i g0 = _mm_srli_epi32(r0, 8);
            __m128i b0 = _mm_srli_epi32(r0, 16);
            __m128i g1 = _mm_srli_epi32(r1, 8);
            __m128i b1 = _mm_srli_epi32(r1, 16);
            b0 = _mm_and_si128(b0, mask);
            b1 = _mm_and_si128(b1, mask);
            g0 = _mm_and_si128(g0, mask);
            g1 = _mm_and_si128(g1, mask);
            r0 = _mm_and_si128(r0, mask);
            r1 = _mm_and_si128(r1, mask);
            __m128i b = _mm_packs_epi32(b0, b1);
            __m128i g = _mm_packs_epi32(g0, g1);
            __m128i r = _mm_packs_epi32(r0, r1);

            compute_1x1_ycbcr_sse2(block, r, g, b);

            block += 8;
            input += stride;
        }
    }

#endif // MANGO_ENABLE_SSE2

#if defined(MANGO_ENABLE_SSE4_1)

    static
    void read_8x8_bgr_format_sse41(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        for (int y = 0; y < 8; ++y)
        {
            const __m128i* ptr = reinterpret_cast<const __m128i*>(input);

            // load
            __m128i v0 = _mm_loadu_si128(ptr + 0);
            __m128i v1 = _mm_loadl_epi64(ptr + 1);

            // unpack
            constexpr u8 n = 0x80;
            __m128i b0 = _mm_shuffle_epi8(v0, _mm_setr_epi8(0, n, 3, n, 6, n, 9, n, 12, n, 15, n, n, n, n, n));
            __m128i b1 = _mm_shuffle_epi8(v1, _mm_setr_epi8(n, n, n, n, n, n, n, n, n, n, n, n, 2, n, 5, n));
            __m128i g0 = _mm_shuffle_epi8(v0, _mm_setr_epi8(1, n, 4, n, 7, n, 10, n, 13, n, n, n, n, n, n, n));
            __m128i g1 = _mm_shuffle_epi8(v1, _mm_setr_epi8(n, n, n, n, n, n, n, n, n, n, 0, n, 3, n, 6, n));
            __m128i r0 = _mm_shuffle_epi8(v0, _mm_setr_epi8(2, n, 5, n, 8, n, 11, n, 14, n, n, n, n, n, n, n));
            __m128i r1 = _mm_shuffle_epi8(v1, _mm_setr_epi8(n, n, n, n, n, n, n, n, n, n, 1, n, 4, n, 7, n));
           __m128i b = _mm_or_si128(b0, b1);
           __m128i g = _mm_or_si128(g0, g1);
           __m128i r = _mm_or_si128(r0, r1);

            compute_1x1_ycbcr_sse2(block, r, g, b);

            block += 8;
            input += stride;
        }
    }

    static
    void read_8x8_rgb_format_sse41(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        for (int y = 0; y < 8; ++y)
        {
            const __m128i* ptr = reinterpret_cast<const __m128i*>(input);

            // load
            __m128i v0 = _mm_loadu_si128(ptr + 0);
            __m128i v1 = _mm_loadl_epi64(ptr + 1);

            // unpack
            constexpr u8 n = 0x80;
            __m128i r0 = _mm_shuffle_epi8(v0, _mm_setr_epi8(0, n, 3, n, 6, n, 9, n, 12, n, 15, n, n, n, n, n));
            __m128i r1 = _mm_shuffle_epi8(v1, _mm_setr_epi8(n, n, n, n, n, n, n, n, n, n, n, n, 2, n, 5, n));
            __m128i g0 = _mm_shuffle_epi8(v0, _mm_setr_epi8(1, n, 4, n, 7, n, 10, n, 13, n, n, n, n, n, n, n));
            __m128i g1 = _mm_shuffle_epi8(v1, _mm_setr_epi8(n, n, n, n, n, n, n, n, n, n, 0, n, 3, n, 6, n));
            __m128i b0 = _mm_shuffle_epi8(v0, _mm_setr_epi8(2, n, 5, n, 8, n, 11, n, 14, n, n, n, n, n, n, n));
            __m128i b1 = _mm_shuffle_epi8(v1, _mm_setr_epi8(n, n, n, n, n, n, n, n, n, n, 1, n, 4, n, 7, n));
           __m128i b = _mm_or_si128(b0, b1);
           __m128i g = _mm_or_si128(g0, g1);
           __m128i r = _mm_or_si128(r0, r1);

            compute_1x1_ycbcr_sse2(block, r, g, b);

            block += 8;
            input += stride;
        }
    }

#endif // MANGO_ENABLE_SSE4_1

#if defined(MANGO_ENABLE_NEON)

    static const int16x8_t ycbcr_c076 = vdupq_n_s16(76);
    static const int16x8_t ycbcr_c151 = vdupq_n_s16(151);
    static const int16x8_t ycbcr_c029 = vdupq_n_s16(29);
    static const int16x8_t ycbcr_c182 = vdupq_n_s16(182);
    static const int16x8_t ycbcr_c144 = vdupq_n_s16(144);
    static const int16x8_t ycbcr_c128 = vdupq_n_s16(128);

    static
    void compute_1x1_ycbcr_neon(s16* dest, int16x8_t r, int16x8_t g, int16x8_t b)
    {

        // compute luminance
        int16x8_t s = vmulq_s16(r, ycbcr_c076);
        s = vmlaq_s16(s, g, ycbcr_c151);
        s = vmlaq_s16(s, b, ycbcr_c029);
        s = vreinterpretq_s16_u16(vshrq_n_u16(vreinterpretq_u16_s16(s), 8));

        // compute chroma
        int16x8_t cr = vmulq_s16(vsubq_s16(r, s), ycbcr_c182);
        int16x8_t cb = vmulq_s16(vsubq_s16(b, s), ycbcr_c144);
        cr = vshrq_n_s16(cr, 8);
        cb = vshrq_n_s16(cb, 8);

        // adjust bias
        s = vsubq_s16(s, ycbcr_c128);

        // store
        vst1q_s16(dest +   0, s);
        vst1q_s16(dest +  64, cb);
        vst1q_s16(dest + 128, cr);
    }

    static
    void read_8x8_y_format_neon(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        for (int y = 0; y < 8; y += 2)
        {
            uint8x8_t v0 = vld1_u8(input + 0 * stride);
            uint8x8_t v1 = vld1_u8(input + 1 * stride);
            vst1q_s16(block + 0, vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v0)), ycbcr_c128));
            vst1q_s16(block + 8, vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v1)), ycbcr_c128));
            input += stride * 2;
            block += 16;
        }
    }

    static
    void read_8x8_bgra_format_neon(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        for (int y = 0; y < 8; y += 2)
        {
            const uint8x8x4_t row0 = vld4_u8(input + 0 * stride);
            const uint8x8x4_t row1 = vld4_u8(input + 1 * stride);
            compute_1x1_ycbcr_neon(block + 0, vreinterpretq_s16_u16(vmovl_u8(row0.val[2])),
                vreinterpretq_s16_u16(vmovl_u8(row0.val[1])), vreinterpretq_s16_u16(vmovl_u8(row0.val[0])));
            compute_1x1_ycbcr_neon(block + 8, vreinterpretq_s16_u16(vmovl_u8(row1.val[2])),
                vreinterpretq_s16_u16(vmovl_u8(row1.val[1])), vreinterpretq_s16_u16(vmovl_u8(row1.val[0])));
            input += stride * 2;
            block += 16;
        }
    }

    static
    void read_8x8_rgba_format_neon(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        for (int y = 0; y < 8; y += 2)
        {
            const uint8x8x4_t row0 = vld4_u8(input + 0 * stride);
            const uint8x8x4_t row1 = vld4_u8(input + 1 * stride);
            compute_1x1_ycbcr_neon(block + 0, vreinterpretq_s16_u16(vmovl_u8(row0.val[0])),
                vreinterpretq_s16_u16(vmovl_u8(row0.val[1])), vreinterpretq_s16_u16(vmovl_u8(row0.val[2])));
            compute_1x1_ycbcr_neon(block + 8, vreinterpretq_s16_u16(vmovl_u8(row1.val[0])),
                vreinterpretq_s16_u16(vmovl_u8(row1.val[1])), vreinterpretq_s16_u16(vmovl_u8(row1.val[2])));
            input += stride * 2;
            block += 16;
        }
    }

    static
    void read_8x8_bgr_format_neon(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        for (int y = 0; y < 8; y += 2)
        {
            const uint8x8x3_t row0 = vld3_u8(input + 0 * stride);
            const uint8x8x3_t row1 = vld3_u8(input + 1 * stride);
            compute_1x1_ycbcr_neon(block + 0, vreinterpretq_s16_u16(vmovl_u8(row0.val[2])),
                vreinterpretq_s16_u16(vmovl_u8(row0.val[1])), vreinterpretq_s16_u16(vmovl_u8(row0.val[0])));
            compute_1x1_ycbcr_neon(block + 8, vreinterpretq_s16_u16(vmovl_u8(row1.val[2])),
                vreinterpretq_s16_u16(vmovl_u8(row1.val[1])), vreinterpretq_s16_u16(vmovl_u8(row1.val[0])));
            input += stride * 2;
            block += 16;
        }
    }

    static
    void read_8x8_rgb_format_neon(s16* block, const u8* input, size_t stride, int rows, int cols)
    {
        MANGO_UNREFERENCED(rows);
        MANGO_UNREFERENCED(cols);

        for (int y = 0; y < 8; y += 2)
        {
            const uint8x8x3_t row0 = vld3_u8(input + 0 * stride);
            const uint8x8x3_t row1 = vld3_u8(input + 1 * stride);
            compute_1x1_ycbcr_neon(block + 0, vreinterpretq_s16_u16(vmovl_u8(row0.val[0])),
                vreinterpretq_s16_u16(vmovl_u8(row0.val[1])), vreinterpretq_s16_u16(vmovl_u8(row0.val[2])));
            compute_1x1_ycbcr_neon(block + 8, vreinterpretq_s16_u16(vmovl_u8(row1.val[0])),
                vreinterpretq_s16_u16(vmovl_u8(row1.val[1])), vreinterpretq_s16_u16(vmovl_u8(row1.val[2])));
            input += stride * 2;
            block += 16;
        }
    }

#endif // MANGO_ENABLE_NEON

    // ----------------------------------------------------------------------------
    // chroma subsample adapters (444 tiles -> MCU block layout)
    // ----------------------------------------------------------------------------

    static constexpr int TILE_SAMPLES = BLOCK_SIZE * 3; // Y|Cb|Cr per 8x8 tile
    static constexpr int MAX_TILES = 4;
    static constexpr int MAX_BLOCKS_IN_MCU = 6; // 16x16: Y0..Y3 + Cb + Cr

    static
    void average_chroma_v(s16* out, const s16* top, const s16* bot)
    {
        for (int y = 0; y < 4; ++y)
        {
            for (int x = 0; x < 8; ++x)
            {
                const int i = (y * 2) * 8 + x;
                out[y * 8 + x] = s16((top[i] + top[i + 8] + 1) >> 1);
                out[(y + 4) * 8 + x] = s16((bot[i] + bot[i + 8] + 1) >> 1);
            }
        }
    }

    static
    void average_chroma_h(s16* out, const s16* left, const s16* right)
    {
        for (int y = 0; y < 8; ++y)
        {
            for (int x = 0; x < 4; ++x)
            {
                const int i = y * 8 + x * 2;
                out[y * 8 + x] = s16((left[i] + left[i + 1] + 1) >> 1);
                out[y * 8 + x + 4] = s16((right[i] + right[i + 1] + 1) >> 1);
            }
        }
    }

    static
    void average_chroma_hv(s16* out, const s16* t0, const s16* t1, const s16* t2, const s16* t3)
    {
        for (int y = 0; y < 4; ++y)
        {
            for (int x = 0; x < 4; ++x)
            {
                const int i = (y * 2) * 8 + (x * 2);
                const int s0 = t0[i] + t0[i + 1] + t0[i + 8] + t0[i + 9];
                const int s1 = t1[i] + t1[i + 1] + t1[i + 8] + t1[i + 9];
                const int s2 = t2[i] + t2[i + 1] + t2[i + 8] + t2[i + 9];
                const int s3 = t3[i] + t3[i + 1] + t3[i + 8] + t3[i + 9];
                out[y * 8 + x] = s16((s0 + 2) >> 2);
                out[y * 8 + x + 4] = s16((s1 + 2) >> 2);
                out[(y + 4) * 8 + x] = s16((s2 + 2) >> 2);
                out[(y + 4) * 8 + x + 4] = s16((s3 + 2) >> 2);
            }
        }
    }

    // tiles: top, bottom — Y stays in tiles; chroma: Cb, Cr
    static
    void subsample_8x16(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;

        average_chroma_v(chroma + 0 * BLOCK_SIZE, t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE);
        average_chroma_v(chroma + 1 * BLOCK_SIZE, t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE);
    }

    // tiles: left, right — Y stays in tiles; chroma: Cb, Cr
    static
    void subsample_16x8(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;

        average_chroma_h(chroma + 0 * BLOCK_SIZE, t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE);
        average_chroma_h(chroma + 1 * BLOCK_SIZE, t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE);
    }

    // tiles: TL, TR, BL, BR — Y stays in tiles; chroma: Cb, Cr
    static
    void subsample_16x16(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;
        const s16* t2 = tiles + 2 * TILE_SAMPLES;
        const s16* t3 = tiles + 3 * TILE_SAMPLES;

        average_chroma_hv(chroma + 0 * BLOCK_SIZE,
            t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE,
            t2 + 1 * BLOCK_SIZE, t3 + 1 * BLOCK_SIZE);
        average_chroma_hv(chroma + 1 * BLOCK_SIZE,
            t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE,
            t2 + 2 * BLOCK_SIZE, t3 + 2 * BLOCK_SIZE);
    }

#if defined(MANGO_ENABLE_SSE2)

    // Vertical pair-avg: (a + b + 1) >> 1 across a full 8-wide row.
    static
    void average_chroma_v_sse2(s16* out, const s16* top, const s16* bot)
    {
        const __m128i bias = _mm_set1_epi16(1);

        for (int y = 0; y < 4; ++y)
        {
            const int row = y * 2 * 8;

            __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(top + row));
            __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(top + row + 8));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + y * 8),
                _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(a, b), bias), 1));

            a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bot + row));
            b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bot + row + 8));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + (y + 4) * 8),
                _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(a, b), bias), 1));
        }
    }

    // Horizontal pair-avg via pmaddwd×1: one 8-wide row -> 4 averages (low 64 bits).
    static inline
    __m128i average_chroma_h_row_sse2(const s16* row)
    {
        const __m128i ones = _mm_set1_epi16(1);
        const __m128i bias = _mm_set1_epi32(1);

        __m128i sum = _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(row)), ones);
        sum = _mm_srai_epi32(_mm_add_epi32(sum, bias), 1);
        return _mm_packs_epi32(sum, _mm_setzero_si128());
    }

    static
    void average_chroma_h_sse2(s16* out, const s16* left, const s16* right)
    {
        for (int y = 0; y < 8; ++y)
        {
            __m128i lo = average_chroma_h_row_sse2(left + y * 8);
            __m128i hi = average_chroma_h_row_sse2(right + y * 8);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + y * 8), _mm_unpacklo_epi64(lo, hi));
        }
    }

    // 2x2 box-avg: (a0+a1 + b0+b1 + 2) >> 2 per pair — matches scalar average_chroma_hv.
    static inline
    __m128i average_chroma_2x2_row_sse2(const s16* row0, const s16* row1)
    {
        const __m128i ones = _mm_set1_epi16(1);
        const __m128i bias = _mm_set1_epi32(2);

        __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row0));
        __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row1));
        __m128i sum = _mm_add_epi32(_mm_madd_epi16(a, ones), _mm_madd_epi16(b, ones));
        sum = _mm_srai_epi32(_mm_add_epi32(sum, bias), 2);
        return _mm_packs_epi32(sum, _mm_setzero_si128());
    }

    static
    void average_chroma_hv_sse2(s16* out, const s16* t0, const s16* t1, const s16* t2, const s16* t3)
    {
        for (int y = 0; y < 4; ++y)
        {
            const int row = y * 2 * 8;
            __m128i left  = average_chroma_2x2_row_sse2(t0 + row, t0 + row + 8);
            __m128i right = average_chroma_2x2_row_sse2(t1 + row, t1 + row + 8);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + y * 8), _mm_unpacklo_epi64(left, right));

            left  = average_chroma_2x2_row_sse2(t2 + row, t2 + row + 8);
            right = average_chroma_2x2_row_sse2(t3 + row, t3 + row + 8);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + (y + 4) * 8), _mm_unpacklo_epi64(left, right));
        }
    }

    // SIMD MCU adapters: box-filter Cb/Cr only (Y remains in tiles).

    static
    void subsample_8x16_sse2(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;

        average_chroma_v_sse2(chroma + 0 * BLOCK_SIZE, t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE);
        average_chroma_v_sse2(chroma + 1 * BLOCK_SIZE, t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE);
    }

    static
    void subsample_16x8_sse2(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;

        average_chroma_h_sse2(chroma + 0 * BLOCK_SIZE, t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE);
        average_chroma_h_sse2(chroma + 1 * BLOCK_SIZE, t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE);
    }

    static
    void subsample_16x16_sse2(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;
        const s16* t2 = tiles + 2 * TILE_SAMPLES;
        const s16* t3 = tiles + 3 * TILE_SAMPLES;

        average_chroma_hv_sse2(chroma + 0 * BLOCK_SIZE,
            t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE,
            t2 + 1 * BLOCK_SIZE, t3 + 1 * BLOCK_SIZE);
        average_chroma_hv_sse2(chroma + 1 * BLOCK_SIZE,
            t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE,
            t2 + 2 * BLOCK_SIZE, t3 + 2 * BLOCK_SIZE);
    }

#endif // MANGO_ENABLE_SSE2

#if defined(MANGO_ENABLE_NEON)

    static
    void average_chroma_v_neon(s16* out, const s16* top, const s16* bot)
    {
        for (int y = 0; y < 4; ++y)
        {
            const int row = y * 2 * 8;

            int16x8_t a = vld1q_s16(top + row);
            int16x8_t b = vld1q_s16(top + row + 8);
            vst1q_s16(out + y * 8, vrhaddq_s16(a, b));

            a = vld1q_s16(bot + row);
            b = vld1q_s16(bot + row + 8);
            vst1q_s16(out + (y + 4) * 8, vrhaddq_s16(a, b));
        }
    }

    static inline
    int16x4_t average_chroma_h_row_neon(const s16* row)
    {
        int32x4_t sum = vpaddlq_s16(vld1q_s16(row));
        sum = vshrq_n_s32(vaddq_s32(sum, vdupq_n_s32(1)), 1);
        return vqmovn_s32(sum);
    }

    static
    void average_chroma_h_neon(s16* out, const s16* left, const s16* right)
    {
        for (int y = 0; y < 8; ++y)
        {
            int16x4_t lo = average_chroma_h_row_neon(left + y * 8);
            int16x4_t hi = average_chroma_h_row_neon(right + y * 8);
            vst1q_s16(out + y * 8, vcombine_s16(lo, hi));
        }
    }

    static inline
    int16x4_t average_chroma_2x2_row_neon(const s16* row0, const s16* row1)
    {
        int32x4_t sum = vaddq_s32(vpaddlq_s16(vld1q_s16(row0)), vpaddlq_s16(vld1q_s16(row1)));
        sum = vshrq_n_s32(vaddq_s32(sum, vdupq_n_s32(2)), 2);
        return vqmovn_s32(sum);
    }

    static
    void average_chroma_hv_neon(s16* out, const s16* t0, const s16* t1, const s16* t2, const s16* t3)
    {
        for (int y = 0; y < 4; ++y)
        {
            const int row = y * 2 * 8;
            int16x4_t left  = average_chroma_2x2_row_neon(t0 + row, t0 + row + 8);
            int16x4_t right = average_chroma_2x2_row_neon(t1 + row, t1 + row + 8);
            vst1q_s16(out + y * 8, vcombine_s16(left, right));

            left  = average_chroma_2x2_row_neon(t2 + row, t2 + row + 8);
            right = average_chroma_2x2_row_neon(t3 + row, t3 + row + 8);
            vst1q_s16(out + (y + 4) * 8, vcombine_s16(left, right));
        }
    }

    static
    void subsample_8x16_neon(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;

        average_chroma_v_neon(chroma + 0 * BLOCK_SIZE, t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE);
        average_chroma_v_neon(chroma + 1 * BLOCK_SIZE, t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE);
    }

    static
    void subsample_16x8_neon(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;

        average_chroma_h_neon(chroma + 0 * BLOCK_SIZE, t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE);
        average_chroma_h_neon(chroma + 1 * BLOCK_SIZE, t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE);
    }

    static
    void subsample_16x16_neon(s16* chroma, const s16* tiles)
    {
        const s16* t0 = tiles + 0 * TILE_SAMPLES;
        const s16* t1 = tiles + 1 * TILE_SAMPLES;
        const s16* t2 = tiles + 2 * TILE_SAMPLES;
        const s16* t3 = tiles + 3 * TILE_SAMPLES;

        average_chroma_hv_neon(chroma + 0 * BLOCK_SIZE,
            t0 + 1 * BLOCK_SIZE, t1 + 1 * BLOCK_SIZE,
            t2 + 1 * BLOCK_SIZE, t3 + 1 * BLOCK_SIZE);
        average_chroma_hv_neon(chroma + 1 * BLOCK_SIZE,
            t0 + 2 * BLOCK_SIZE, t1 + 2 * BLOCK_SIZE,
            t2 + 2 * BLOCK_SIZE, t3 + 2 * BLOCK_SIZE);
    }

#endif // MANGO_ENABLE_NEON

    // ----------------------------------------------------------------------------
    // jpegEncoder
    // ----------------------------------------------------------------------------

    jpegEncoder::jpegEncoder(const Surface& surface, SampleType sample, const ImageEncodeOptions& options)
        : m_surface(surface)
        , m_sample(sample)
        , m_options(options)
        , inverse_luminance_qtable(64)
        , inverse_chrominance_qtable(64)
    {
        components = 0;

        channel[0].component = 0;
        channel[0].qtable = inverse_luminance_qtable;
        channel[0].dc_code = g_luminance_dc_code_table;
        channel[0].dc_size = g_luminance_dc_size_table;
        channel[0].ac_code = g_luminance_ac_code_table;
        channel[0].ac_size = g_luminance_ac_size_table;

        channel[1].component = 1;
        channel[1].qtable = inverse_chrominance_qtable;
        channel[1].dc_code = g_chrominance_dc_code_table;
        channel[1].dc_size = g_chrominance_dc_size_table;
        channel[1].ac_code = g_chrominance_ac_code_table;
        channel[1].ac_size = g_chrominance_ac_size_table;

        channel[2].component = 2;
        channel[2].qtable = inverse_chrominance_qtable;
        channel[2].dc_code = g_chrominance_dc_code_table;
        channel[2].dc_size = g_chrominance_dc_size_table;
        channel[2].ac_code = g_chrominance_ac_code_table;
        channel[2].ac_size = g_chrominance_ac_size_table;

        bytes_per_pixel = 0;
        read_8x8 = nullptr;
        read_clip = nullptr;
        subsample = nullptr;

        u64 flags = options.simd ? cpu::getFlags() : 0;
        MANGO_UNREFERENCED(flags);

        // select sampler

        const char* sampler_name = "Scalar";

        switch (sample)
        {
            case SampleType::U8_Y:
#if defined(MANGO_ENABLE_SSE2)
                if (flags & INTEL_SSE2)
                {
                    read_8x8 = read_8x8_y_format_sse2;
                    sampler_name = "Y 8x8 SSE2";
                }
#endif
#if defined(MANGO_ENABLE_NEON)
                if (flags & ARM_NEON)
                {
                    read_8x8 = read_8x8_y_format_neon;
                    sampler_name = "Y 8x8 NEON";
                }
#endif
                read_clip = read_8x8_y_format_clip;
                bytes_per_pixel = 1;
                components = 1;
                break;

            case SampleType::U8_BGR:
#if defined(MANGO_ENABLE_SSE4_1)
                if (flags & INTEL_SSE4_1)
                {
                    read_8x8 = read_8x8_bgr_format_sse41;
                    sampler_name = "BGR 8x8 SSE4.1";
                }
#endif
#if defined(MANGO_ENABLE_NEON)
                if (flags & ARM_NEON)
                {
                    read_8x8 = read_8x8_bgr_format_neon;
                    sampler_name = "BGR 8x8 NEON";
                }
#endif
                read_clip = read_8x8_bgr_format_clip;
                bytes_per_pixel = 3;
                components = 3;
                break;

            case SampleType::U8_RGB:
#if defined(MANGO_ENABLE_SSE4_1)
                if (flags & INTEL_SSE4_1)
                {
                    read_8x8 = read_8x8_rgb_format_sse41;
                    sampler_name = "RGB 8x8 SSE4.1";
                }
#endif
#if defined(MANGO_ENABLE_NEON)
                if (flags & ARM_NEON)
                {
                    read_8x8 = read_8x8_rgb_format_neon;
                    sampler_name = "RGB 8x8 NEON";
                }
#endif
                read_clip = read_8x8_rgb_format_clip;
                bytes_per_pixel = 3;
                components = 3;
                break;

            case SampleType::U8_BGRA:
#if defined(MANGO_ENABLE_SSE2)
                if (flags & INTEL_SSE2)
                {
                    read_8x8 = read_8x8_bgra_format_sse2;
                    sampler_name = "BGRA 8x8 SSE2";
                }
#endif
#if defined(MANGO_ENABLE_NEON)
                if (flags & ARM_NEON)
                {
                    read_8x8 = read_8x8_bgra_format_neon;
                    sampler_name = "BGRA 8x8 NEON";
                }
#endif
                read_clip = read_8x8_bgra_format_clip;
                bytes_per_pixel = 4;
                components = 3;
                break;

            case SampleType::U8_RGBA:
#if defined(MANGO_ENABLE_SSE2)
                if (flags & INTEL_SSE2)
                {
                    read_8x8 = read_8x8_rgba_format_sse2;
                    sampler_name = "RGBA 8x8 SSE2";
                }
#endif
#if defined(MANGO_ENABLE_NEON)
                if (flags & ARM_NEON)
                {
                    read_8x8 = read_8x8_rgba_format_neon;
                    sampler_name = "RGBA 8x8 NEON";
                }
#endif
                read_clip = read_8x8_rgba_format_clip;
                bytes_per_pixel = 4;
                components = 3;
                break;
        }

        if (!read_8x8)
        {
            // no accelerated 8x8 sampler found; use the default
            read_8x8 = read_clip;
        }

        // select fdct

        fdct = fdct_scalar;
        const char* fdct_name = "Scalar";

#if defined(MANGO_ENABLE_SSE2)
        if (flags & INTEL_SSE2)
        {
            fdct = fdct_sse2;
            fdct_name = "SSE2";
        }
#endif

#if defined(MANGO_ENABLE_AVX2)
        if ((flags & INTEL_AVX2) && components == 3)
        {
            // One block in each 128-bit lane. Grayscale has a single block, so it stays on SSE2.
            fdct2 = fdct_avx2_x2;
            fdct_name = "AVX2x2";
        }
#endif

#if defined(MANGO_ENABLE_NEON)
        {
            fdct = fdct_neon;
            fdct_name = "NEON";
        }
#endif

        // select block encoder

        encode = encode_block_scalar;
        const char* encode_name = "Scalar";

#if defined(MANGO_ENABLE_SSE4_1)
        if (flags & INTEL_SSE4_1)
        {
            encode = encode_block_sse41;
            encode_name = "SSE4.1";
        }
#endif

#if defined(MANGO_ENABLE_AVX512)
        if (flags & INTEL_AVX512BW)
        {
            encode = encode_block_avx512bw;
            encode_name = "AVX512BW";
        }
#endif

#if defined(MANGO_ENABLE_NEON64)
        {
            encode = encode_block_neon64;
            encode_name = "NEON64";
        }
#endif

        // MCU geometry (grayscale stays 8x8)
        mcu_width = 8;
        mcu_height = 8;
        subsample = nullptr;
        const char* subsample_name = nullptr;

        if (components == 3)
        {
            switch (m_options.subsampling)
            {
                case SubSampling::MCU_8x8: // 4:4:4
                    break;
                case SubSampling::MCU_16x8: // 4:2:2
                    mcu_width = 16;
                    mcu_height = 8;
                    subsample = subsample_16x8;
                    subsample_name = "16x8";
#if defined(MANGO_ENABLE_SSE2)
                    if (flags & INTEL_SSE2)
                    {
                        subsample = subsample_16x8_sse2;
                        subsample_name = "16x8 SSE2";
                    }
#endif
#if defined(MANGO_ENABLE_NEON)
                    if (flags & ARM_NEON)
                    {
                        subsample = subsample_16x8_neon;
                        subsample_name = "16x8 NEON";
                    }
#endif
                    break;
                case SubSampling::MCU_8x16: // 4:4:0
                    mcu_width = 8;
                    mcu_height = 16;
                    subsample = subsample_8x16;
                    subsample_name = "8x16";
#if defined(MANGO_ENABLE_SSE2)
                    if (flags & INTEL_SSE2)
                    {
                        subsample = subsample_8x16_sse2;
                        subsample_name = "8x16 SSE2";
                    }
#endif
#if defined(MANGO_ENABLE_NEON)
                    if (flags & ARM_NEON)
                    {
                        subsample = subsample_8x16_neon;
                        subsample_name = "8x16 NEON";
                    }
#endif
                    break;
                case SubSampling::MCU_16x16: // 4:2:0
                    mcu_width = 16;
                    mcu_height = 16;
                    subsample = subsample_16x16;
                    subsample_name = "16x16";
#if defined(MANGO_ENABLE_SSE2)
                    if (flags & INTEL_SSE2)
                    {
                        subsample = subsample_16x16_sse2;
                        subsample_name = "16x16 SSE2";
                    }
#endif
#if defined(MANGO_ENABLE_NEON)
                    if (flags & ARM_NEON)
                    {
                        subsample = subsample_16x16_neon;
                        subsample_name = "16x16 NEON";
                    }
#endif
                    break;
            }
        }

        tiles_x = mcu_width / 8;
        tiles_y = mcu_height / 8;
        y_sampling = u8((tiles_x << 4) | tiles_y);

        if (components == 1)
        {
            blocks_in_mcu = 1;
            block_channel[0] = 0;
        }
        else
        {
            const int ny = tiles_x * tiles_y;
            blocks_in_mcu = ny + 2; // Y tiles + Cb + Cr
            for (int i = 0; i < ny; ++i)
            {
                block_channel[i] = 0;
            }
            block_channel[ny + 0] = 1;
            block_channel[ny + 1] = 2;
        }

        horizontal_mcus = (m_surface.width + mcu_width - 1) / mcu_width;
        vertical_mcus   = (m_surface.height + mcu_height - 1) / mcu_height;

        rows_in_bottom_mcus = m_surface.height - (vertical_mcus - 1) * mcu_height;
        cols_in_right_mcus  = m_surface.width  - (horizontal_mcus - 1) * mcu_width;

        mcu_stride = mcu_width * bytes_per_pixel;

        // build encoder info string
        info = "fDCT: ";
        info += fdct_name;

        info += ", Color: ";
        info += sampler_name;

        info += ", Encoder: ";
        info += encode_name;

        info += fmt::format(", MCU: {}x{}", mcu_width, mcu_height);
        if (subsample_name)
        {
            info += ", Subsample: ";
            info += subsample_name;
        }

        // initialize quantization tables

        const u8 zigzag_table [] =
        {
             0,  1,  5,  6, 14, 15, 27, 28,
             2,  4,  7, 13, 16, 26, 29, 42,
             3,  8, 12, 17, 25, 30, 41, 43,
             9, 11, 18, 24, 31, 40, 44, 53,
            10, 19, 23, 32, 39, 45, 52, 54,
            20, 22, 33, 38, 46, 51, 55, 60,
            21, 34, 37, 47, 50, 56, 59, 61,
            35, 36, 48, 49, 57, 58, 62, 63
        };

        // configure quality
        u32 quality = u32(std::pow(1.0f + std::clamp(1.0f - options.quality, 0.0f, 1.0f), 11.0f) * 8.0f);

        for (int i = 0; i < 64; ++i)
        {
            u8 index = zigzag_table[i];

            // luminance
            u32 L = u32_clamp((g_luminance_quant_table[i] * quality + 0x200) >> 10, 2, 255);
            luminance_qtable[index] = u8(L);
            inverse_luminance_qtable[i] = u16(0x8000 / L);

            // chrominance
            u32 C = u32_clamp((g_chrominance_quant_table [i] * quality + 0x200) >> 10, 2, 255);
            chrominance_qtable[index] = u8(C);
            inverse_chrominance_qtable[i] = u16(0x8000 / C);
        }
    }

    jpegEncoder::~jpegEncoder()
    {
    }

    void jpegEncoder::writeMarkers(BigEndianStream& p, int interval)
    {
        // Start of image marker
        p.write16(MARKER_SOI);

        // ICC profile.  splitting to multiple markers if necessary
        if (m_options.icc.size)
        {
            const size_t magicICCLength = 12;
            const u8 magicICC[magicICCLength] = { 0x49, 0x43, 0x43, 0x5f, 0x50, 0x52, 0x4f, 0x46, 0x49, 0x4c, 0x45, 0 }; // 'ICC_PROFILE', 0

            const size_t iccMaxSegmentSize = 65000;  // marker size is 16bit minus icc stuff, if larger we need to split
            const size_t iccSegments = (m_options.icc.size + iccMaxSegmentSize - 1) / iccMaxSegmentSize;

            for(size_t i=0; i < iccSegments; i++)
            {
                const size_t size = i < (iccSegments - 1) ? iccMaxSegmentSize :  m_options.icc.size % iccMaxSegmentSize;
                p.write16(MARKER_APP2);
                p.write16(u16(size + magicICCLength + 4));
                p.write(magicICC, magicICCLength);
                p.write8(u8(i + 1)); // segment index, 1-based
                p.write8(u8(iccSegments));
                p.write(m_options.icc.slice(i * iccMaxSegmentSize), size);
            }
        }

        // MANGO marker
        const u8 magic_mango [] = { 0x4d, 0x61, 0x6e, 0x67, 0x6f, 0x31 }; // 'Mango1'
        const u32 magic_mango_size = sizeof(magic_mango);

        int intervals = div_ceil(vertical_mcus, interval);

        p.write16(MARKER_APP14);
        p.write16(u16(6 + magic_mango_size + intervals * sizeof(u32)));
        p.write(magic_mango, magic_mango_size);
        p.write32(interval);

        restart_offset = p.offset();

        for (int i = 0; i < intervals; ++i)
        {
            // reserve space for restart offsets
            p.write32(0);
        }

        // Quantization table marker
        p.write16(MARKER_DQT);
        p.write16(0x43); // quantization table length
        p.write8(0x00); // Pq, Tq

        // Lqt table
        p.write(luminance_qtable, 64);

        // Quantization table marker
        p.write16(MARKER_DQT);
        p.write16(0x43); // quantization table length
        p.write8(0x01); // Pq, Tq

        // Cqt table
        p.write(chrominance_qtable, 64);

        // Start of frame marker
        p.write16(MARKER_SOF0);

        u8 number_of_components = 0;

        switch (m_sample)
        {
            case SampleType::U8_Y:
                number_of_components = 1;
                break;

            case SampleType::U8_RGB:
            case SampleType::U8_BGR:
            case SampleType::U8_BGRA:
            case SampleType::U8_RGBA:
                number_of_components = 3;
                break;
        }

        u16 header_length = 8 + 3 * number_of_components;

        p.write16(header_length); // frame header length
        p.write8(8); // precision
        p.write16(u16(m_surface.height)); // image height
        p.write16(u16(m_surface.width)); // image width
        p.write8(number_of_components); // Nf

        // Y sampling from MCU size; Cb/Cr always 0x11
        if (number_of_components == 1)
        {
            p.write8(0x01);
            p.write8(0x11);
            p.write8(0x00);
        }
        else
        {
            p.write8(0x01);
            p.write8(y_sampling);
            p.write8(0x00);
            p.write8(0x02);
            p.write8(0x11);
            p.write8(0x01);
            p.write8(0x03);
            p.write8(0x11);
            p.write8(0x01);
        }

        // huffman table (DHT)
        p.write(g_marker_data, sizeof(g_marker_data));

        // Define Restart Interval (DRI)
        p.write16(MARKER_DRI);
        p.write16(4);
        p.write16(horizontal_mcus * interval);

        // Start of scan marker
        p.write16(MARKER_SOS);
        p.write16(6 + number_of_components * 2); // header length
        p.write8(number_of_components); // Ns

        const u8 nsdata[] =
        {
            0x01, 0x00,
            0x02, 0x11,
            0x03, 0x11,
        };

        p.write(nsdata, number_of_components * 2);
        p.write8(0x00);
        p.write8(0x3f);
        p.write8(0x00);
    }

    void jpegEncoder::encodeScan(Buffer& buffer, HuffmanEncoder& huffman, const u8* image, size_t stride, int rows)
    {
        const int right_mcu = horizontal_mcus - 1;

        constexpr int buffer_size = 8192;
        constexpr int flush_threshold = buffer_size - 2048;

        u8 temp[buffer_size]; // encoding buffer
        u8* ptr = temp;

        // 8x8 path: one contiguous Y|Cb|Cr (or Y) MCU.
        // Subsampled: 444 tiles stay in place for Y; only Cb/Cr are filtered out.
        s16 tiles[MAX_TILES * TILE_SAMPLES];
        s16 chroma[2 * BLOCK_SIZE];
        const s16* block_ptr[MAX_BLOCKS_IN_MCU];

        int cols = mcu_width;

        for (int x = 0; x < horizontal_mcus; ++x)
        {
            if (x >= right_mcu)
            {
                cols = cols_in_right_mcus;
            }

            if (!subsample)
            {
                ReadFunc reader = (rows < 8 || cols < 8) ? read_clip : read_8x8;
                reader(tiles, image, stride, rows, cols);

                for (int i = 0; i < blocks_in_mcu; ++i)
                {
                    block_ptr[i] = tiles + i * BLOCK_SIZE;
                }
            }
            else
            {
                for (int ty = 0; ty < tiles_y; ++ty)
                {
                    for (int tx = 0; tx < tiles_x; ++tx)
                    {
                        const int ox = tx * 8;
                        const int oy = ty * 8;
                        const int tc = std::min(8, std::max(0, cols - ox));
                        const int tr = std::min(8, std::max(0, rows - oy));
                        const int index = ty * tiles_x + tx;
                        s16* tile = tiles + index * TILE_SAMPLES;

                        if (tr > 0 && tc > 0)
                        {
                            ReadFunc reader = (tr < 8 || tc < 8) ? read_clip : read_8x8;
                            reader(tile, image + oy * stride + ox * bytes_per_pixel, stride, tr, tc);
                        }
                        else if (tx > 0)
                        {
                            std::memcpy(tile, tiles + (index - 1) * TILE_SAMPLES, TILE_SAMPLES * sizeof(s16));
                        }
                        else if (ty > 0)
                        {
                            std::memcpy(tile, tiles + (index - tiles_x) * TILE_SAMPLES, TILE_SAMPLES * sizeof(s16));
                        }
                        else
                        {
                            std::memset(tile, 0, TILE_SAMPLES * sizeof(s16));
                        }
                    }
                }

                subsample(chroma, tiles);

                const int ny = tiles_x * tiles_y;
                for (int i = 0; i < ny; ++i)
                {
                    block_ptr[i] = tiles + i * TILE_SAMPLES; // Y plane at start of each tile
                }
                block_ptr[ny + 0] = chroma + 0 * BLOCK_SIZE;
                block_ptr[ny + 1] = chroma + 1 * BLOCK_SIZE;
            }

#if defined(MANGO_ENABLE_AVX2) && defined(MANGO_ENABLE_SSE4_1)
            if (fdct2)
            {
                alignas(32) s16 dct0[64];
                alignas(32) s16 dct1[64];
                int i = 0;
                for (; i + 1 < blocks_in_mcu; i += 2)
                {
                    const Channel& c0 = channel[block_channel[i]];
                    const Channel& c1 = channel[block_channel[i + 1]];
                    fdct2(dct0, dct1, block_ptr[i], block_ptr[i + 1], c0.qtable, c1.qtable);
                    ptr = encode_block_sse41_dct(huffman, ptr, dct0, c0);
                    ptr = encode_block_sse41_dct(huffman, ptr, dct1, c1);
                }
                for (; i < blocks_in_mcu; ++i)
                {
                    ptr = encode(huffman, ptr, block_ptr[i], channel[block_channel[i]]);
                }
            }
            else
#endif
            {
                for (int i = 0; i < blocks_in_mcu; ++i)
                {
                    ptr = encode(huffman, ptr, block_ptr[i], channel[block_channel[i]]);
                }
            }

            if (ptr - temp > flush_threshold)
            {
                buffer.append(temp, ptr - temp);
                ptr = temp;
            }

            image += mcu_stride;
        }

        buffer.append(temp, ptr - temp);
    }

    void jpegEncoder::encodeInterval(Buffer& buffer, int y0, int y1, int restartCounter, const u8* image, size_t stride)
    {
        HuffmanEncoder huffman;
        huffman.fdct = fdct;

        for (int y = y0; y < y1; ++y)
        {
            int rows = mcu_height;

            if (y >= vertical_mcus - 1)
            {
                rows = rows_in_bottom_mcus;
            }

            encodeScan(buffer, huffman, image, stride, rows);
            image += stride * mcu_height;
        }

        // flush huffman encoder
        u8 temp[16];
        u8* ptr = huffman.flush(temp);
        buffer.append(temp, ptr - temp);

        // write restart marker
        BigEndianPointer p = buffer.append(2);
        p.write16(MARKER_RST0 + (restartCounter & 7));
    }

    ImageEncodeStatus jpegEncoder::encodeImage(Stream& stream)
    {
        const u8* image = m_surface.image;
        size_t stride = m_surface.stride;

        // Emscripten workaround: use MemoryStream because small writes into FileStream are slow
        MemoryStream temp;
        BigEndianStream s(temp);

        // encode MCUs
        int N = 1; // number of MCU scans per restart interval
        int restartCounter = 0;

        // writing marker data
        writeMarkers(s, N);

        if (m_options.multithread)
        {
            ConcurrentQueue queue;
            TicketQueue tk;

            for (int y = 0; y < vertical_mcus; y += N)
            {
                auto ticket = tk.acquire();

                queue.enqueue([this, &s, ticket, N, y, restartCounter, image, stride]
                {
                    Buffer buffer;
                    encodeInterval(buffer, y, std::min(vertical_mcus, y + N), restartCounter, image, stride);

                    Memory memory = buffer.acquire();

                    // tickets are consumed in acquired order
                    ticket.consume([this, &s, memory]
                    {
                        // write encoded data
                        s.write(memory);
                        Buffer::release(memory);

                        // store offset
                        u64 offset = s.offset();
                        restart_offsets.push_back(offset);
                    });
                });

                ++restartCounter;
                image += stride * mcu_height * N;
            }

            // wait until all work has been submitted
            queue.wait();

            // wait until all tickets have been consumed (encoded data has been written)
            tk.wait();
        }
        else
        {
            for (int y = 0; y < vertical_mcus; y += N)
            {
                Buffer buffer;
                encodeInterval(buffer, y, std::min(vertical_mcus, y + N), restartCounter, image, stride);

                // write encoded data
                s.write(buffer);

                // store offset
                u64 offset = s.offset();
                restart_offsets.push_back(offset);

                ++restartCounter;
                image += stride * mcu_height * N;
            }
        }

        // Write EOI marker
        if (!restart_offsets.empty())
        {
            // Each interval ends with RSTn and its Mango1 offset is the first byte
            // after that marker. The final RSTn is replaced by EOI, and that last
            // offset is moved back onto the EOI.
            s.seek(-2, Stream::SeekMode::Current);
            restart_offsets.back() -= 2;
        }
        s.write16(MARKER_EOI);

        // patch restart offsets
        s.seek(restart_offset, Stream::SeekMode::Begin);

        for (u32 offset : restart_offsets)
        {
            s.write32(offset);
        }

        // flush temporary buffer
        stream.write(temp);

        ImageEncodeStatus status;
        status.info = info;

        return status;
    }

} // namespace

namespace mango::image::jpeg
{

    ImageEncodeStatus encodeImage(Stream& stream, const Surface& surface, const ImageEncodeOptions& options)
    {
        SampleFormat sf = getSampleFormat(surface.format);

        // convert source surface to format supported in the encoder
        TemporaryBitmap temp(surface, sf.format);

        // encode
        jpegEncoder encoder(temp, sf.sample, options);
        ImageEncodeStatus status = encoder.encodeImage(stream);

        status.direct = surface.format == sf.format;

        return status;
    }

} // namespace mango::image::jpeg
