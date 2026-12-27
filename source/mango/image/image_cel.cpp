/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/pointer.hpp>
#include <mango/image/image.hpp>

namespace
{
    using namespace mango;
    using namespace mango::image;

    // Autodesk Animator CEL. X/Y are placement on the original canvas.
    // Textures contain only the cropped rectangle, with no row padding.
    struct Interface : ImageDecodeInterface
    {
        static constexpr size_t pixelOffset = 32 + 256 * 3;
        const u8* data;

        explicit Interface(ConstMemory memory)
            : data(memory.address)
        {
            if (memory.size < pixelOffset || littleEndian::uload16(data) != 0x9119)
            {
                header.setError("[ImageDecoder.CEL] Invalid Animator CEL header or palette.");
                return;
            }
            if (data[10] != 8 || data[11] != 0)
            {
                header.setError("[ImageDecoder.CEL] Expected uncompressed 8-bit pixels.");
                return;
            }

            const int width = littleEndian::uload16(data + 2);
            const int height = littleEndian::uload16(data + 4);
            if (!isValidImageDecodeDimensions(width, height) ||
                size_t(width) * height > memory.size - pixelOffset)
            {
                header.setError("[ImageDecoder.CEL] Invalid dimensions or truncated pixels.");
                return;
            }
            header.width = width;
            header.height = height;
            header.format = IndexedFormat(8);
            header.palette = 256;
        }

        void populateInspect(ImageInspect& report) const override
        {
            report.encoding = "Autodesk Animator CEL";
            report.lossless = InspectTriState::Yes;
            report.bit_depth = 8;
            report.alpha = false;
        }

        ImageDecodeStatus decode(const Surface& dest, const ImageDecodeOptions&, int, int, int) override
        {
            ImageDecodeStatus status;
            if (!header.success)
            {
                status.setError(header.info);
                return status;
            }

            // Expand six-bit VGA components. Index zero is a valid opaque
            // color in 3DS maps, including black squares in checkerboards.
            auto expand = [](u8 v) { return u8((v << 2) | (v >> 4)); };
            Palette palette(256);
            const u8* p = data + 32;
            for (int i = 0; i < 256; ++i, p += 3)
                palette[i] = Color(expand(p[0]), expand(p[1]), expand(p[2]), 255);

            DecodeTargetBitmap target(dest, header.width, header.height, header.format, palette);
            for (int y = 0; y < header.height; ++y)
                std::memcpy(target.address(0, y), data + pixelOffset + size_t(y) * header.width, header.width);
            target.resolve();
            status.direct = target.isDirect();
            return status;
        }
    };
}

namespace mango::image
{
    void registerImageCodecCEL()
    {
        registerImageDecoder([](ConstMemory memory) -> ImageDecodeInterface* { return new Interface(memory); }, ".cel");
    }
}
