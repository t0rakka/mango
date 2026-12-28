/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"

#include <array>
#include <vector>

using namespace mango;
using namespace mango::image;
using mango::test::Case;
using mango::test::run_cases;

#define CHECK CORE_CHECK

namespace
{

    // 1x1 indexed PNG, 2-entry PLTE (black, red), pixel index 1.
    constexpr u8 kPngIndexed1x1[] =
    {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x03, 0x00, 0x00, 0x00, 0x28, 0xcb, 0x34,
        0xbb, 0x00, 0x00, 0x00, 0x06, 0x50, 0x4c, 0x54, 0x45, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x1b,
        0xff, 0x8d, 0x22, 0x00, 0x00, 0x00, 0x0a, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60, 0x04,
        0x00, 0x00, 0x03, 0x00, 0x02, 0xe6, 0x7d, 0xa7, 0x67, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
        0x44, 0xae, 0x42, 0x60, 0x82
    };

    // 1x1 8 bpp BMP, 2 color table entries, preferred decode format is BGRA.
    constexpr u8 kBmpIndexed1x1[] =
    {
        0x42, 0x4d, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3e, 0x00, 0x00, 0x00, 0x28, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
        0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x01, 0x00,
        0x00, 0x00
    };

    bool check_header_palette(ConstMemory memory, const char* extension, int expected_palette, bool expect_indexed_format)
    {
        ImageDecoder decoder(memory, extension);
        CHECK(decoder.isDecoder());

        ImageHeader header = decoder.header();
        CHECK(header.success);
        CHECK(header.width == 1);
        CHECK(header.height == 1);
        CHECK(header.palette == expected_palette);
        CHECK(header.format.isIndexed() == expect_indexed_format);

        ImageInspect report = inspect(memory, extension);
        CHECK(report.success);
        CHECK(report.palette_colors == expected_palette);
        CHECK(report.header.palette == expected_palette);

        return true;
    }

    bool test_png_indexed_header_and_inspect()
    {
        return check_header_palette(ConstMemory(kPngIndexed1x1, sizeof(kPngIndexed1x1)), "fixture.png", 2, true);
    }

    bool test_bmp_indexed_header_and_inspect()
    {
        // BMP expands indexed sources to BGRA, but still reports palette size.
        return check_header_palette(ConstMemory(kBmpIndexed1x1, sizeof(kBmpIndexed1x1)), "fixture.bmp", 2, false);
    }

    bool test_gif_encode_roundtrip_palette()
    {
        Palette palette(16);
        for (int i = 0; i < 16; ++i)
        {
            palette[i] = Color(u8(i * 15), 0, 0, 255);
        }

        std::array<u8, 1> indices { 3 };
        Surface surface(1, 1, IndexedFormat(8), 1, indices.data(), &palette);

        Buffer encoded;
        MemoryStream stream;
        ImageEncodeStatus status = surface.save(stream, ".gif");
        CHECK(status.success);
        CHECK(stream.size() > 0);

        ConstMemory encoded_memory = stream;
        ImageDecoder decoder(encoded_memory, ".gif");
        CHECK(decoder.isDecoder());

        ImageHeader header = decoder.header();
        CHECK(header.success);
        CHECK(header.width == 1);
        CHECK(header.height == 1);
        CHECK(header.palette > 0);
        CHECK(header.format.isIndexed());

        ImageInspect report = inspect(encoded_memory, "roundtrip.gif");
        CHECK(report.success);
        CHECK(report.palette_colors == header.palette);

        return true;
    }

    bool test_animator_cel()
    {
        std::array<u8, 804> cel {};
        cel[0] = 0x19;
        cel[1] = 0x91;
        cel[2] = cel[4] = 2;
        cel[6] = 118; // canvas position does not offset the pixel array
        cel[8] = 44;
        cel[10] = 8;
        cel[12] = 4;
        cel[35] = 63;
        cel[36] = 32;
        cel[37] = 1;
        cel[801] = cel[802] = 1;
        ConstMemory memory(cel.data(), cel.size());
        CHECK(detectImageFormatExtension(memory) == ".cel");
        Bitmap indexed(memory, ".CEL");
        CHECK(indexed.image && indexed.width == 2 && indexed.height == 2);
        CHECK(indexed.palette && indexed.palette->size == 256);
        CHECK(*indexed.address(0, 1) == 1 && *indexed.address(1, 1) == 0);
        Bitmap rgba(memory, "", Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
        CHECK(rgba.image);
        const u8 expected[] = { 0, 0, 0, 255, 255, 130, 4, 255 };
        CHECK(!std::memcmp(rgba.address(0, 0), expected, sizeof(expected)));
        CHECK(!ImageDecoder(ConstMemory(cel.data(), 803), ".cel").header());
        CHECK(!ImageDecoder(ConstMemory(cel.data(), 31), ".cel").header());
        cel[11] = 1;
        CHECK(!ImageDecoder(memory, ".cel").header());
        cel[11] = 0;
        cel[2] = 0;
        CHECK(!ImageDecoder(memory, ".cel").header());
        return true;
    }

    bool test_pcx_indexed_header_and_inspect()
    {
        std::vector<u8> pcx(128, 0);
        pcx[0] = 0x0a; // manufacturer
        pcx[1] = 5;    // version
        pcx[2] = 1;    // RLE
        pcx[3] = 8;    // bits per pixel
        // xmin/ymin/xmax/ymax = 0 => 1x1
        pcx[65] = 1;   // NPlanes
        pcx[66] = 1;   // BytesPerLine low
        pcx[67] = 0;   // BytesPerLine high
        pcx.push_back(1); // one raw index byte
        pcx.push_back(0x0c); // VGA palette marker
        pcx.insert(pcx.end(), 768, 0);

        return check_header_palette(ConstMemory(pcx.data(), pcx.size()), "fixture.pcx", 256, true);
    }

    bool test_truecolor_bmp_has_no_palette()
    {
        Bitmap bitmap(2, 2, Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8));
        bitmap.clear(0xff112233);

        MemoryStream stream;
        CHECK(bitmap.save(stream, ".bmp").success);

        ConstMemory encoded_memory = stream;
        ImageDecoder decoder(encoded_memory, ".bmp");
        CHECK(decoder.isDecoder());

        ImageHeader header = decoder.header();
        CHECK(header.success);
        CHECK(header.palette == 0);

        ImageInspect report = inspect(encoded_memory, "truecolor.bmp");
        CHECK(report.success);
        CHECK(report.palette_colors == 0);

        return true;
    }

    bool test_ktx_luminance()
    {
        // KTX 1, two one-pixel rows padded to four bytes each.
        u8 file[] =
        {
            0xab, 0x4b, 0x54, 0x58, 0x20, 0x31, 0x31, 0xbb, 0x0d, 0x0a, 0x1a, 0x0a,
            1, 2, 3, 4, 1, 0x14, 0, 0, 1, 0, 0, 0,
            9, 0x19, 0, 0, 0x40, 0x80, 0, 0, 9, 0x19, 0, 0,
            1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
            8, 0, 0, 0, 37, 91, 0, 0, 203, 15, 0, 0
        };
        for (u32 internal : { 0x8040u, 0x1909u, 0x190au })
        {
            const bool alpha = internal == 0x190a;
            file[24] = file[32] = alpha ? 10 : 9;
            littleEndian::ustore32(file + 28, internal);
            ImageDecoder decoder(ConstMemory(file, sizeof(file)), ".ktx");
            const auto header = decoder.header();
            CHECK(header && header.format.isLuminance());
            CHECK(header.format.bits == (alpha ? 16 : 8));
            CHECK(decoder.inspect().alpha == alpha);
            Bitmap bitmap(1, 2, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
            CHECK(decoder.decode(bitmap));
            for (int y = 0; y < 2; ++y)
            {
                const u8* pixel = bitmap.address(0, y);
                CHECK(pixel[0] == file[68 + 4 * y]);
                CHECK(pixel[1] == pixel[0] && pixel[2] == pixel[0]);
                CHECK(pixel[3] == (alpha ? file[69 + 4 * y] : 255));
            }
        }
        return true;
    }

    bool test_dds_rgb9e5()
    {
        u8 file[148 + 4] = { 'D', 'D', 'S', ' ' };
        littleEndian::ustore32(file + 4, 124);
        littleEndian::ustore32(file + 8, 0x1007);
        file[12] = file[16] = 1;
        file[76] = 32;
        file[80] = 4;
        littleEndian::ustore32(file + 84, 0x30315844); // DX10
        littleEndian::ustore32(file + 108, 0x1000);
        file[132] = 3; // TEXTURE2D
        file[140] = 1;
        ConstMemory data(file, sizeof(file));
        CHECK(!ImageDecoder(data, ".dds").header());

        file[128] = 67; // R9G9B9E5_SHAREDEXP
        littleEndian::ustore32(file + 148, (16u << 27) | (64u << 18) | (128u << 9) | 256u);
        ImageDecoder decoder(data, ".dds");
        auto header = decoder.header();
        CHECK(header && header.linear && header.compression == TextureCompression::RGB9_E5);
        Bitmap bitmap(header);
        CHECK(decoder.decode(bitmap));
        const float* pixel = bitmap.address<float>(0, 0);
        CHECK(pixel[0] == 1.0f && pixel[1] == 0.5f && pixel[2] == 0.25f && pixel[3] == 1.0f);
        return true;
    }

    bool test_dds_gli1()
    {
        u8 file[148 + 8192] = { 'D', 'D', 'S', ' ' };
        littleEndian::ustore32(file + 4, 124);
        littleEndian::ustore32(file + 8, 0x21007);
        file[12] = file[16] = 16;
        file[28] = 5;
        file[76] = 32;
        file[80] = 4;
        littleEndian::ustore32(file + 84, u32_mask('G', 'L', 'I', '1'));
        littleEndian::ustore32(file + 108, 0x401008);
        file[132] = 3;
        file[140] = 1;
        ConstMemory data(file, sizeof(file));
        CHECK(!ImageDecoder(data, ".dds").header());
        file[128] = 113;
        CHECK(!ImageDecoder(data, ".dds").header());
        file[128] = 107;
        CHECK(!ImageDecoder(ConstMemory(file, 147), ".dds").header());
        file[140] = 2;
        CHECK(!ImageDecoder(data, ".dds").header());
        file[140] = 1;

        for (int id = 1; id <= 112; ++id)
        {
            file[128] = u8(id);
            ImageDecoder decoder(data, ".dds");
            auto header = decoder.header();
            CHECK(header && header.format.bits && header.levels == 5);
            CHECK(bool(header.compression) == (id >= 85));
            const bool srgb = id == 18 || id == 21 || id == 30 || id == 37 || id == 51 ||
                id == 86 || id == 88 || id == 90 || id == 92 || (id >= 98 && id <= 108 && id % 2 == 0);
            CHECK(header.linear == !srgb);
            CHECK(decoder.memory(0, 0, 0).address == file + 148);
        }

        // PVRTC2 has 8-byte tail mips. PVRTC1 uses 32-byte groups instead.
        file[128] = 107;
        ImageDecoder pvrtc(ConstMemory(file, 148 + 64 + 16 + 8 + 8 + 8), ".dds");
        CHECK(pvrtc.header().compression == TextureCompression::PVRTC2_RGBA_2BPP);
        CHECK(pvrtc.header().linear && pvrtc.memory(4, 0, 0).address == file + 148 + 96);
        Bitmap linear(pvrtc.header());
        CHECK(pvrtc.decode(linear));
        file[128] = 108;
        ImageDecoder srgb(data, ".dds");
        CHECK(srgb.header().compression == TextureCompression::PVRTC2_2BPP_SRGB_BLOCK_IMG);
        CHECK(!srgb.header().linear);
        Bitmap encoded(srgb.header());
        encoded.clear(1, 1, 1, 1);
        CHECK(srgb.decode(encoded));
        CHECK(*encoded.address<u32>(0, 0) == *linear.address<u32>(0, 0));
        for (int id = 97; id <= 104; ++id)
        {
            file[128] = u8(id);
            ImageDecoder first(data, ".dds");
            const size_t base = id == 99 || id == 100 || id == 103 || id == 104 ? 64 : 128;
            CHECK(first.memory(0, 0, 0).size == base);
            CHECK(first.memory(4, 0, 0).address == file + 148 + base + 3 * 32);
            CHECK(first.memory(4, 0, 0).size == 32);
        }

        file[128] = 25; // RGB8 SNORM
        file[148] = 0x80;
        file[149] = 0x7f;
        Bitmap rgb(16, 16, Format(128, Format::FLOAT32, Format::RGBA, 32, 32, 32, 32));
        CHECK(ImageDecoder(data, ".dds").decode(rgb));
        const float* pixel = rgb.address<float>(0, 0);
        CHECK(pixel[0] == -1 && pixel[1] == 1 && pixel[2] == 0 && pixel[3] == 1);

        // Same numeric ID, different namespaces.
        file[128] = 107;
        littleEndian::ustore32(file + 84, u32_mask('D', 'X', '1', '0'));
        CHECK(ImageDecoder(data, ".dds").header().compression == TextureCompression::YUY2);
        return true;
    }

    bool test_jpeg2000_decode()
    {
#if defined(IMAGE_FORMAT_HTJ2K)
        const bool ht = isImageDecoder(".jp2");
#else
        const bool ht = false;
#endif
        CHECK(isImageDecoder(".jhc") == ht);
        CHECK(isImageDecoder(".jph") == ht);
        if (!isImageDecoder(".jp2"))
            return true;

        // OpenJPH 0.33 lossless RGB ramps and an OpenJPEG classic control.
        for (const char* name : { "8.jhc", "16.jph", "classic.jp2" })
        {
            const std::string filename(name);
            filesystem::File file("data/jp2/" + filename);
            ImageDecoder decoder(file, "");
            auto h = decoder.header();
            if (!ht && filename != "classic.jp2")
            {
                CHECK(!h);
                CHECK(!ImageDecoder(file, ".jp2").header());
                continue;
            }
            CHECK(h && h.width == 64 && h.height == 32);
            const bool wide = filename == "16.jph";
            auto info = decoder.inspect();
            CHECK(info.bit_depth == (wide ? 16 : 8));
            CHECK((info.encoding == "HTJ2K") == (filename != "classic.jp2"));
            Bitmap image(h);
            CHECK(decoder.decode(image));
            for (int y = 0; y < h.height; ++y)
            {
                for (int x = 0; x < h.width; ++x)
                {
                    if (wide)
                    {
                        const u16* p = image.address<u16>(x, y);
                        CHECK(p[0] == x * 513 && p[1] == y * 513 && p[2] == (x + y) * 513 && p[3] == 65535);
                    }
                    else
                    {
                        const u8* p = image.address(x, y);
                        CHECK(p[0] == x && p[1] == y && p[2] == x + y && p[3] == 255);
                    }
                }
            }
        }
        return true;
    }

    bool test_jpeg2000_signatures()
    {
        u8 raw[] = { 0xff, 0x4f, 0xff, 0x51, 0, 47, 0, 0 };
        CHECK(detectImageFormatExtension({raw, 7}).empty());
        CHECK(detectImageFormatExtension({raw, sizeof(raw)}) == ".j2k");
        raw[6] = 0xc2;
        CHECK(detectImageFormatExtension({raw, sizeof(raw)}) == ".jhc");
        u8 boxed[] = {
            0, 0, 0, 12, 'j', 'P', ' ', ' ', 13, 10, 135, 10,
            0, 0, 0, 20, 'f', 't', 'y', 'p', 'j', 'p', '2', ' '
        };
        CHECK(detectImageFormatExtension({boxed, sizeof(boxed)}) == ".jp2");
        boxed[22] = 'h';
        CHECK(detectImageFormatExtension({boxed, sizeof(boxed)}) == ".jph");
        CHECK(formatDisplayName(".jhc") == "HTJ2K");
        CHECK(formatDisplayName(".jph") == "HTJ2K");
        return true;
    }

    bool test_qoi_runs()
    {
        // Runs cross scanlines and end on partial tiles. The gradient hits
        // the LUMA opcode with different red and green predictors.
        Bitmap source(263, 137, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
        source.clear(0xff445566);
        for (int x = 0; x < source.width; ++x)
            *source.address<Color>(x, 1) = Color(u8(5 * x), u8(5 * x + 17), u8(5 * x + 9), 255);
        for (const char* ext : { ".qoi", ".toi" })
        {
            MemoryStream encoded;
            CHECK(source.save(encoded, ext));
            Bitmap copy(source.width, source.height, source.format);
            CHECK(ImageDecoder(encoded, ext).decode(copy));
            for (int y = 0; y < source.height; ++y)
                CHECK(!std::memcmp(copy.address(0, y), source.address(0, y), source.width * 4));
        }
        return true;
    }

    bool test_block_rows()
    {
        for (auto format : { TextureCompression::BC1_UNORM, TextureCompression::BC3_UNORM })
        {
            TextureCompression codec(format);
            constexpr int width = 260;
            constexpr int height = 268;
            const size_t stride = width * codec.format.bytes() + 16;
            Bitmap image(width, height, codec.format, stride);
            Bitmap reference(width, height, codec.format, stride);
            Buffer data(codec.getBlockBytes(width, height));
            for (size_t i = 0; i < data.size(); ++i)
                data.data()[i] = u8(i * 23 + (i >> 8));

            const u8* block = data.data();
            for (int y = 0; y < height; y += codec.height)
            {
                for (int x = 0; x < width; x += codec.width)
                {
                    codec.decodeBlock(codec, reference.address(x, y), block, stride);
                    block += codec.bytes;
                }
            }

            CHECK(codec.decompress(image, data));
            for (int y = 0; y < height; ++y)
                CHECK(std::memcmp(image.address(0, y), reference.address(0, y), width * codec.format.bytes()) == 0);
        }
        return true;
    }

    const Case cases[] =
    {
        { "jpeg2000_decode", test_jpeg2000_decode },
        { "jpeg2000_signatures", test_jpeg2000_signatures },
        { "qoi_runs", test_qoi_runs },
        { "block_rows", test_block_rows },
        { "dds_gli1", test_dds_gli1 },
        { "dds_rgb9e5", test_dds_rgb9e5 },
        { "ktx_luminance", test_ktx_luminance },
        { "png_indexed_header_and_inspect", test_png_indexed_header_and_inspect },
        { "bmp_indexed_header_and_inspect", test_bmp_indexed_header_and_inspect },
        { "gif_encode_roundtrip_palette", test_gif_encode_roundtrip_palette },
        { "animator_cel", test_animator_cel },
        { "pcx_indexed_header_and_inspect", test_pcx_indexed_header_and_inspect },
        { "truecolor_bmp_has_no_palette", test_truecolor_bmp_has_no_palette },
    };

} // namespace

int main(int argc, char* argv[])
{
    return run_cases("image_inspect_test", cases, std::size(cases), argc, argv);
}
