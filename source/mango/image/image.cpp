/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cstring>
#include <map>
#include <set>
#include <vector>
#include <mango/core/string.hpp>
#include <mango/core/endian.hpp>
#include <mango/core/system.hpp>
#include <mango/math/vector.hpp>
#include <mango/image/image.hpp>
#include <mango/filesystem/filesystem.hpp>

namespace mango::image
{
    const char* detectImageCodecPNM(ConstMemory memory);

    std::string detectImageFormatExtension(ConstMemory memory)
    {
        // Recognize image format from header signature
        struct Signature
        {
            u8 data[16];
            u32 mask;
            const char* name;
        };

        static
        const Signature signatures [] =
        {
            { { 0xff, 0xd8, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0007, ".jpg" },
            { { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x00ff, ".png" },
            { { 0x00, 0x00, 0x00, 0x0c, 0x6a, 0x50, 0x20, 0x20, 0x0d, 0x0a, 0x87, 0x0a, 0x00, 0x00, 0x00, 0x00 }, 0x0fff, ".jp2" },
            { { 0x00, 0x00, 0x00, 0x0c, 0x4a, 0x58, 0x4c, 0x20, 0x0d, 0x0a, 0x87, 0x0a, 0x00, 0x00, 0x00, 0x00 }, 0x0fff, ".jxl" },
            { { 0x23, 0x3f, 0x52, 0x41, 0x44, 0x49, 0x41, 0x4e, 0x43, 0x45, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x07ff, ".hdr" },
            { { 0x47, 0x49, 0x46, 0x38, 0x37, 0x61, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x003f, ".gif" },
            { { 0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x003f, ".gif" },
            { { 0x71, 0x6f, 0x69, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".qoi" },
            { { 0x76, 0x2f, 0x31, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".exr" },
            { { 0x42, 0x50, 0x47, 0xfb, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".bpg" },
            { { 0x50, 0x31, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0007, ".pbm" },
            { { 0x50, 0x34, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0007, ".pbm" },
            { { 0x50, 0x32, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0007, ".pgm" },
            { { 0x50, 0x35, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0007, ".pgm" },
            { { 0x50, 0x33, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0007, ".ppm" },
            { { 0x50, 0x36, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0007, ".ppm" },
            { { 0xab, 0x4b, 0x54, 0x58, 0x20, 0x31, 0x31, 0xbb, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x00 }, 0x0fff, ".ktx" },
            { { 0xab, 0x4b, 0x54, 0x58, 0x20, 0x32, 0x30, 0xbb, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x00 }, 0x0fff, ".ktx2" },
            { { 0x13, 0xab, 0xa1, 0x5c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".astc" },
            { { 0x52, 0x49, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x00, 0x00, 0x00, 0x00 }, 0x0f0f, ".webp" },
            { { 0x46, 0x4f, 0x52, 0x4d, 0x00, 0x00, 0x00, 0x00, 0x49, 0x4c, 0x42, 0x4d, 0x00, 0x00, 0x00, 0x00 }, 0x0f0f, ".ilbm" },
            { { 0x46, 0x4f, 0x52, 0x4d, 0x00, 0x00, 0x00, 0x00, 0x50, 0x42, 0x4d, 0x20, 0x00, 0x00, 0x00, 0x00 }, 0x0f0f, ".iff" },
            { { 0x46, 0x4f, 0x52, 0x34, 0x00, 0x00, 0x00, 0x00, 0x43, 0x49, 0x4d, 0x47, 0x00, 0x00, 0x00, 0x00 }, 0x0f0f, ".iff" },
            { { 0x44, 0x44, 0x53, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".dds" },
            { { 0x50, 0x4b, 0x4d, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".pkm" },
            { { 0x50, 0x56, 0x52, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".pvr" },
            { { 0x03, 0x52, 0x56, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".pvr" },
            { { 0x42, 0x4d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x0003, ".bmp" },
            { { 0x53, 0x80, 0xf6, 0x34, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".pic" },
            { { 0x38, 0x42, 0x50, 0x53, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x001f, ".psd" },
            { { 0x38, 0x42, 0x50, 0x53, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x001f, ".psb" },
            { { 0x49, 0x49, 0xbc, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0xffff, ".jxr" },
            { { 0x49, 0x49, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".tiff" },
            { { 0x4d, 0x4d, 0x00, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".tiff" },
            { { 0x49, 0x49, 0x2b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".tiff" },
            { { 0x4d, 0x4d, 0x00, 0x2b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0x000f, ".tiff" },
        };

        // Raw JPEG 2000 begins with SOC and SIZ. Rsiz bit 14 signals HTJ2K.
        if (memory.size >= 8 && bigEndian::uload32(memory.address) == 0xff4fff51)
            return (bigEndian::uload16(memory.address + 6) & 0x4000) ? ".jhc" : ".j2k";

        if (memory.size >= 16)
        {
            math::uint8x16 current = math::u8x16_uload(memory.address);

            for (const Signature& signature : signatures)
            {
                math::uint8x16 data = math::u8x16_uload(signature.data);
                u32 mask = math::maskToInt(current == data);

                if (signature.mask == (mask & signature.mask))
                {
                    // JP2 and JPH share a signature. The file type box gives the major brand.
                    if (memory.size >= 24 && std::strcmp(signature.name, ".jp2") == 0 &&
                        std::memcmp(memory.address + 16, "ftypjph ", 8) == 0)
                        return ".jph";
                    return signature.name;
                }
            }
        }

        // Animator CEL has only a two-byte magic. Check the indexed layout too.
        if (memory.size >= 800 && littleEndian::uload16(memory.address) == 0x9119 &&
            memory.address[10] == 8 && memory.address[11] == 0)
            return ".cel";

        if (const char* pnm = detectImageCodecPNM(memory))
            return pnm;

#if defined(IMAGE_FORMAT_RETRO)
        // Mac PICT files often start with a 512-byte zero header, so the
        // first bytes match no signature. The version opcode at offset 522
        // identifies the picture even when the filename says .jpg.
        if (memory.size >= 512 + 12)
        {
            bool padding = true;
            for (size_t i = 0; i < 32; ++i)
            {
                if (memory.address[i])
                {
                    padding = false;
                    break;
                }
            }

            if (padding)
            {
                const u8* pict = memory.address + 512;
                const u16 version = bigEndian::uload16(pict + 10);
                if (version == 0x0011 || version == 0x1101)
                {
                    const s16 top = s16(bigEndian::uload16(pict + 2));
                    const s16 left = s16(bigEndian::uload16(pict + 4));
                    const s16 bottom = s16(bigEndian::uload16(pict + 6));
                    const s16 right = s16(bigEndian::uload16(pict + 8));
                    if (right > left && bottom > top)
                        return ".pict";
                }
            }
        }
#endif

        return "";
    }

} // namespace mango::image

namespace
{
    using namespace mango;

    std::string getLowerCaseExtension(const std::string& filename)
    {
        // strip the filename away and make the extension (.ext) lower-case only
        std::string extension = filesystem::getExtension(filename);
        return toLower(extension.empty() ? std::string(".") + filename : extension);
    }

} // namespace

namespace mango::image
{

    // ----------------------------------------------------------------------------
    // ImageServer
    // ----------------------------------------------------------------------------

    void registerImageCodecTGA();
    void registerImageCodecPKM();
    void registerImageCodecDDS();
    void registerImageCodecPNG();
    void registerImageCodecJPG();
    void registerImageCodecBMP();
    void registerImageCodecCEL();
    void registerImageCodecPCX();
#if defined(IMAGE_FORMAT_IFF)
    void registerImageCodecIFF();
#endif
#if defined(IMAGE_FORMAT_TIFF)
    void registerImageCodecTIFF();
#endif
    void registerImageCodecHDR();
    void registerImageCodecGIF();
    void registerImageCodecKTX();
#if defined(IMAGE_FORMAT_KTX2)
    void registerImageCodecKTX2();
#endif
    void registerImageCodecPVR();
    void registerImageCodecASTC();
#if defined(MANGO_ENABLE_ZSTD)
    void registerImageCodecZPNG();
#endif
    void registerImageCodecSGI();
    void registerImageCodecPNM();
#if defined(IMAGE_FORMAT_RETRO)
    void registerImageCodecATARI();
    void registerImageCodecATARI8();
    void registerImageCodecC64();
    void registerImageCodecMSX();
    void registerImageCodecRETRO();
    void registerImageCodecPICT();
#endif
#if defined(IMAGE_FORMAT_EXR)
    void registerImageCodecEXR();
#endif
    void registerImageCodecQOI();
    void registerImageCodecPIC();
#if defined(IMAGE_FORMAT_PSD)
    void registerImageCodecPSD();
#endif
    void registerImageCodecRAW();
#if defined(IMAGE_FORMAT_CAMERA)
    void registerImageCodecCAMERA();
#endif
#if defined(IMAGE_FORMAT_JXR)
    void registerImageCodecJXR();
#endif
#if defined(IMAGE_FORMAT_JXL)
    void registerImageCodecJXL();
#endif
#if defined(IMAGE_FORMAT_JP2)
    void registerImageCodecJP2();
#endif
#if defined(IMAGE_FORMAT_HEIF)
    void registerImageCodecHEIF();
#endif
#if defined(IMAGE_FORMAT_AVIF)
    void registerImageCodecAVIF();
#endif
#if defined(IMAGE_FORMAT_WEBP)
    void registerImageCodecWEBP();
#endif
#if defined(IMAGE_FORMAT_WP2)
    void registerImageCodecWP2();
#endif

    class ImageServer
    {
    protected:
        std::map<std::string, ImageDecoder::CreateDecodeFunc> m_decoders;
        std::map<std::string, ImageEncoder::EncodeFunc> m_encoders;
        std::map<std::string, u32> m_encoder_capabilities;

    public:
        ImageServer()
        {
            registerImageCodecTGA();
            registerImageCodecPKM();
            registerImageCodecDDS();
            registerImageCodecPNG();
            registerImageCodecJPG();
            registerImageCodecBMP();
            registerImageCodecCEL();
            registerImageCodecPCX();
#if defined(IMAGE_FORMAT_IFF)
            registerImageCodecIFF();
#endif
#if defined(IMAGE_FORMAT_TIFF)
            registerImageCodecTIFF();
#endif
            registerImageCodecHDR();
            registerImageCodecGIF();
            registerImageCodecKTX();
#if defined(IMAGE_FORMAT_KTX2)
            registerImageCodecKTX2();
#endif
            registerImageCodecPVR();
            registerImageCodecASTC();
#if defined(MANGO_ENABLE_ZSTD)
            registerImageCodecZPNG();
#endif
            registerImageCodecSGI();
            registerImageCodecPNM();
#if defined(IMAGE_FORMAT_RETRO)
            registerImageCodecATARI();
            registerImageCodecATARI8();
            registerImageCodecC64();
            registerImageCodecMSX();
            registerImageCodecRETRO();
            registerImageCodecPICT();
#endif
#if defined(IMAGE_FORMAT_EXR)
            registerImageCodecEXR();
#endif
            registerImageCodecQOI();
            registerImageCodecPIC();
#if defined(IMAGE_FORMAT_PSD)
            registerImageCodecPSD();
#endif
            registerImageCodecRAW();
#if defined(IMAGE_FORMAT_CAMERA)
            registerImageCodecCAMERA();
#endif
#if defined(IMAGE_FORMAT_JXR)
            registerImageCodecJXR();
#endif
#if defined(IMAGE_FORMAT_JXL)
            registerImageCodecJXL();
#endif
#if defined(IMAGE_FORMAT_JP2)
            registerImageCodecJP2();
#endif
#if defined(IMAGE_FORMAT_HEIF)
            registerImageCodecHEIF();
#endif
#if defined(IMAGE_FORMAT_AVIF)
            registerImageCodecAVIF();
#endif
#if defined(IMAGE_FORMAT_WEBP)
            registerImageCodecWEBP();
#endif
#if defined(IMAGE_FORMAT_WP2)
            registerImageCodecWP2();
#endif
        }

        ~ImageServer()
        {
        }

        void registerImageDecoder(ImageDecoder::CreateDecodeFunc func, const std::string& extension)
        {
            std::string s = toLower(extension);
            m_decoders[s] = func;
        }

        void registerImageEncoder(ImageEncoder::EncodeFunc func, const std::string& extension, ImageEncoderCapability capabilities = ImageEncoderCapability(u32(0)))
        {
            std::string s = toLower(extension);
            m_encoders[s] = func;
            m_encoder_capabilities[s] = u32(capabilities);
        }

        ImageDecoder::CreateDecodeFunc getImageDecoder(const std::string& extension) const
        {
            auto i = m_decoders.find(extension);
            return i != m_decoders.end() ? i->second : nullptr;
        }

        ImageEncoder::EncodeFunc getImageEncoder(const std::string& extension) const
        {
            auto i = m_encoders.find(extension);
            return i != m_encoders.end() ? i->second : nullptr;
        }

        u32 getImageEncoderCapabilities(const std::string& extension) const
        {
            auto i = m_encoder_capabilities.find(extension);
            return i != m_encoder_capabilities.end() ? i->second : 0;
        }

        std::vector<std::string> listImageEncoderExtensions() const
        {
            std::vector<std::string> extensions;
            extensions.reserve(m_encoders.size());

            for (const auto& node : m_encoders)
            {
                extensions.push_back(node.first);
            }

            return extensions;
        }

        std::vector<std::string> listImageEncoderExtensions(u32 require_flags, u32 exclude_flags) const
        {
            std::vector<std::string> extensions;
            extensions.reserve(m_encoders.size());

            for (const auto& node : m_encoders)
            {
                u32 flags = 0;
                auto ci = m_encoder_capabilities.find(node.first);
                if (ci != m_encoder_capabilities.end())
                {
                    flags = ci->second;
                }

                ImageEncodeCapabilities caps;
                caps.encoder = true;
                caps.flags = flags;

                if (caps.matches(require_flags, exclude_flags))
                {
                    extensions.push_back(node.first);
                }
            }

            return extensions;
        }
    } g_imageServer;

    void registerImageDecoder(ImageDecoder::CreateDecodeFunc func, const std::string& extension)
    {
        g_imageServer.registerImageDecoder(func, extension);
    }

    void registerImageEncoder(ImageEncoder::EncodeFunc func, const std::string& extension, ImageEncoderCapability capabilities)
    {
        g_imageServer.registerImageEncoder(func, extension, capabilities);
    }

    bool isImageDecoder(const std::string& filename)
    {
        std::string extension = getLowerCaseExtension(filename);
        auto func = g_imageServer.getImageDecoder(extension);
        return func != nullptr;
    }

    bool isImageEncoder(const std::string& filename)
    {
        std::string extension = getLowerCaseExtension(filename);
        auto func = g_imageServer.getImageEncoder(extension);
        return func != nullptr;
    }

    ImageEncodeCapabilities getImageEncodeCapabilities(const std::string& filename)
    {
        std::string extension = getLowerCaseExtension(filename);

        ImageEncodeCapabilities caps;
        caps.encoder = g_imageServer.getImageEncoder(extension) != nullptr;
        caps.flags = caps.encoder ? g_imageServer.getImageEncoderCapabilities(extension) : 0;
        return caps;
    }

    bool ImageEncodeCapabilities::matches(u32 require_flags, u32 exclude_flags) const
    {
        if (!encoder)
        {
            return false;
        }

        if (require_flags && (flags & require_flags) != require_flags)
        {
            return false;
        }

        if (exclude_flags && (flags & exclude_flags))
        {
            return false;
        }

        return true;
    }

    bool ImageEncodeCapabilities::matches(ImageEncoderCapability require, u32 exclude_flags) const
    {
        return matches(u32(require), exclude_flags);
    }

    bool isImageEncoderIndexed(const std::string& filename)
    {
        return getImageEncodeCapabilities(filename).indexed();
    }

    std::vector<std::string> listImageEncoderExtensions()
    {
        return g_imageServer.listImageEncoderExtensions();
    }

    std::vector<std::string> getImageEncoders(u32 require_capability_flags, u32 exclude_capability_flags)
    {
        return g_imageServer.listImageEncoderExtensions(require_capability_flags, exclude_capability_flags);
    }

    std::vector<std::string> getImageEncoders(ImageEncoderCapability require, u32 exclude_capability_flags)
    {
        return getImageEncoders(u32(require), exclude_capability_flags);
    }

    // ----------------------------------------------------------------------------
    // ImageDecodeInterface
    // ----------------------------------------------------------------------------

    ImageDecodeStatus ImageDecodeInterface::decode(const Surface& dest, const ImageDecodeOptions& options, int level, int depth, int face)
    {
        MANGO_UNREFERENCED(dest);
        MANGO_UNREFERENCED(options);
        MANGO_UNREFERENCED(level);
        MANGO_UNREFERENCED(depth);
        MANGO_UNREFERENCED(face);

        return ImageDecodeStatus();
    }

    ConstMemory ImageDecodeInterface::memory(int level, int depth, int face)
    {
        MANGO_UNREFERENCED(level);
        MANGO_UNREFERENCED(depth);
        MANGO_UNREFERENCED(face);

        return ConstMemory();
    }

    ConstMemory ImageDecodeInterface::memory(int level, int depth, int face, const ImageDecodeOptions& options)
    {
        MANGO_UNREFERENCED(options);
        return memory(level, depth, face);
    }

    void ImageDecodeInterface::populateInspect(ImageInspect& report) const
    {
        MANGO_UNREFERENCED(report);
    }

    void ImageDecodeInterface::clipAndDispatch(const Surface& dest, ImageDecodeRect rect)
    {
        if (!callback)
        {
            return;
        }

        if (rect.x < 0)
        {
            rect.width += rect.x;
            rect.x = 0;
        }

        if (rect.y < 0)
        {
            rect.height += rect.y;
            rect.y = 0;
        }

        if (rect.x >= dest.width || rect.y >= dest.height || rect.width <= 0 || rect.height <= 0)
        {
            return;
        }

        if (rect.x + rect.width > dest.width)
        {
            rect.width = dest.width - rect.x;
        }

        if (rect.y + rect.height > dest.height)
        {
            rect.height = dest.height - rect.y;
        }

        if (rect.width > 0 && rect.height > 0)
        {
            callback(rect);
        }
    }

    // ----------------------------------------------------------------------------
    // ImageDecoder
    // ----------------------------------------------------------------------------

    // Many camera raw formats are TIFF containers (DNG, NEF, CR2, ARW, ORF, ...)
    // and therefore share TIFF's "II*\0" / "MM\0*" signature. The signature alone
    // cannot tell them apart from an ordinary TIFF without parsing the IFD, so when
    // the filename uses one of these dedicated raw extensions we route to the camera
    // (LibRaw) decoder instead of the TIFF decoder.
    static bool isTIFFContainerRawExtension(const std::string& extension)
    {
        static const std::set<std::string> extensions =
        {
            ".dng", ".cr2", ".nef", ".nrw", ".arw", ".sr2", ".srf",
            ".orf", ".pef", ".srw", ".rw2", ".3fr", ".fff", ".iiq",
            ".mos", ".mef", ".rwl", ".dcr", ".kdc", ".erf", ".gpr"
        };
        return extensions.find(extension) != extensions.end();
    }

    static ImageDecodeInterface* createDecodeInterface(ConstMemory memory, const std::string& filename)
    {
        // Inspect signature to determine image format
        std::string extension = detectImageFormatExtension(memory);
        if (extension.empty())
        {
            // signature wasn't recognized -> trust the filename
            extension = getLowerCaseExtension(filename);
        }
        else if (extension == ".tiff")
        {
            // Disambiguate TIFF-container camera raws from ordinary TIFF using the
            // filename; only redirects when a decoder for that extension exists
            // (i.e. the camera codec is enabled).
            std::string fileExtension = getLowerCaseExtension(filename);
            if (isTIFFContainerRawExtension(fileExtension) &&
                g_imageServer.getImageDecoder(fileExtension))
            {
                extension = fileExtension;
            }
        }

        ImageDecoder::CreateDecodeFunc create = g_imageServer.getImageDecoder(extension);
        if (!create)
        {
            return nullptr;
        }

        ImageDecodeInterface* x = create(memory);
        x->name = fmt::format("ImageDecoder:{}", filesystem::removePath(filename));
        x->filename = filename;
        return x;
    }

    // Builds a companion-file loader. 'open' maps a relative/absolute sibling name to
    // a File; the loader probes the requested extension plus upper/lower-case variants
    // (retro sidecars are inconsistent, e.g. .PL5 vs .pl5) and keeps the opened files
    // alive for the lifetime of the decoder.
    template <typename OpenFunc>
    static std::function<ConstMemory(const std::string&)> makeCompanionLoader(std::string base, OpenFunc open)
    {
        auto store = std::make_shared<std::vector<std::unique_ptr<filesystem::File>>>();

        return [store, base, open] (const std::string& extension) -> ConstMemory
        {
            const std::string variants [] =
            {
                extension, toUpper(extension), toLower(extension)
            };

            for (const std::string& variant : variants)
            {
                try
                {
                    std::unique_ptr<filesystem::File> file = open(base + variant);
                    ConstMemory memory = *file;
                    if (memory.size)
                    {
                        store->push_back(std::move(file));
                        return memory;
                    }
                }
                catch (...)
                {
                    // not found / not accessible: try the next variant
                }
            }

            return ConstMemory();
        };
    }

    ImageDecoder::ImageDecoder(ConstMemory memory, const std::string& filename)
    {
        ImageDecodeInterface* x = createDecodeInterface(memory, filename);
        if (x)
        {
            // Companion sidecars are resolved by re-opening the full virtual path.
            // This works through mounted archives but re-parses the container chain;
            // use the Path overload to reuse an already-mounted mapper.
            if (!filename.empty())
            {
                x->acquireCompanion = makeCompanionLoader(filesystem::removeExtension(filename),
                    [] (const std::string& name)
                    {
                        return std::make_unique<filesystem::File>(name);
                    });
            }

            m_interface.reset(x);
        }
    }

    ImageDecoder::ImageDecoder(ConstMemory memory, const filesystem::Path& path, const std::string& filename)
    {
        ImageDecodeInterface* x = createDecodeInterface(memory, filename);
        if (x)
        {
            // Resolve sidecars through the already-mounted Path (lightweight: no
            // re-parsing of the container chain). The caller guarantees 'path'
            // outlives this decoder.
            const filesystem::Path* p = &path;
            x->acquireCompanion = makeCompanionLoader(filesystem::removeExtension(filename),
                [p] (const std::string& name)
                {
                    return std::make_unique<filesystem::File>(*p, name);
                });

            m_interface.reset(x);
        }
    }

    ImageDecoder::~ImageDecoder()
    {
    }

    bool ImageDecoder::isDecoder() const
    {
        return m_interface != nullptr;
    }

    bool ImageDecoder::isAsyncDecoder() const
    {
        return m_interface ? m_interface->async : false;
    }

    ImageHeader ImageDecoder::header()
    {
        ImageHeader header;

        if (m_interface)
        {
            header = m_interface->header;
        }
        else
        {
            header.setError("[WARNING] header() is not supported for this extension.");
        }

        return header;
    }

    ImageDecodeStatus ImageDecoder::decode(const Surface& dest, const ImageDecodeOptions& options, int level, int depth, int face)
    {
        ImageDecodeStatus status;

        if (m_interface)
        {
            Trace trace("ImageDecoder", m_interface->name);
            status = m_interface->decode(dest, options, level, depth, face);
        }
        else
        {
            status.setError("[WARNING] decode() is not supported for this extension.");
        }

        return status;
    }

    ImageDecodeFuture ImageDecoder::launch(ImageDecodeCallback callback, const Surface& dest, const ImageDecodeOptions& options, int level, int depth, int face)
    {
        if (m_interface)
        {
            if (m_interface.use_count() > 1)
            {
                MANGO_EXCEPTION("[ImageDecoder] async decoding already in progress.");
            }

            m_interface->callback = std::move(callback);
        }

        return std::async(std::launch::async, [=] (std::shared_ptr<ImageDecodeInterface> interface)
        {
            ImageDecodeStatus status;

            if (interface)
            {
                Trace trace("ImageDecoder", interface->name);
                status = interface->decode(dest, options, level, depth, face);

                if (!interface->async)
                {
                    ImageDecodeRect rect;

                    rect.x = 0;
                    rect.y = 0;
                    rect.width = interface->header.width;
                    rect.height = interface->header.height;
                    rect.progress = 1.0f;

                    interface->clipAndDispatch(dest, rect);
                }
            }
            else
            {
                status.setError("[WARNING] decode() is not supported for this extension.");
            }

            return status;
        }, m_interface);
    }

    void ImageDecoder::cancel()
    {
        if (m_interface)
        {
            m_interface->cancelled = true;
        }
    }

    ConstMemory ImageDecoder::memory(int level, int depth, int face, const ImageDecodeOptions& options)
    {
        ConstMemory memory;

        if (m_interface)
        {
            memory = m_interface->memory(level, depth, face, options);
        }

        return memory;
    }

    ConstMemory ImageDecoder::icc()
    {
        ConstMemory memory;

        if (m_interface)
        {
            memory = m_interface->icc;
        }

        return memory;
    }

    ConstMemory ImageDecoder::exif()
    {
        ConstMemory memory;

        if (m_interface)
        {
            memory = m_interface->exif;
        }

        return memory;
    }

    ImageInspect ImageDecoder::inspect(ConstMemory memory) const
    {
        ImageInspect report;

        if (!m_interface)
        {
            report.setError("[ImageInspect] Decoder is not available.");
            return report;
        }

        populateImageInspect(report, *m_interface, memory);
        m_interface->populateInspect(report);
        return report;
    }

    // ----------------------------------------------------------------------------
    // ImageEncoder
    // ----------------------------------------------------------------------------

    ImageEncoder::ImageEncoder(const std::string& filename)
    {
        std::string extension = getLowerCaseExtension(filename);
        m_encode_func = g_imageServer.getImageEncoder(extension);
    }

    ImageEncoder::~ImageEncoder()
    {
    }

    bool ImageEncoder::isEncoder() const
    {
        return m_encode_func != nullptr;
    }

    ImageEncodeStatus ImageEncoder::encode(Stream& output, const Surface& source, const ImageEncodeOptions& options)
    {
        ImageEncodeStatus status;

        if (m_encode_func)
        {
            status = m_encode_func(output, source, options);
        }
        else
        {
            status.setError("[WARNING] ImageEncoder::encode() is not supported for this extension.");
        }

        return status;
    }

} // namespace mango::image
