/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <string>
#include <thread>
#include <atomic>
#include <memory>
#include <future>
#include <functional>
#include <mango/core/memory.hpp>
#include <mango/core/exception.hpp>
#include <mango/image/format.hpp>
#include <mango/image/color.hpp>
#include <mango/image/compression.hpp>
#include <mango/image/exif.hpp>

namespace mango::filesystem
{
    class Path;
} // namespace mango::filesystem

namespace mango::image
{
    class Surface;
    struct ImageInspect;

    /*
        These flags indicate when supercompressed blocks are stored in the image file.
        This kind of data can be extracted from the file by two mechanisms:

        1. decoded into Surface (CPU convenience path)
        2. the compressed memory block and TextureCompression format can be queried
           via memory(..., options) with options.compression set to a target from
           this mask (GPU upload path — the intended use of Basis/UASTC)

    */
    enum : u32
    {
        SUPERCOMPRESS_ETC1_RGB         = 0x00000001,
        SUPERCOMPRESS_BC1_UNORM        = 0x00000002,
        SUPERCOMPRESS_BC4_UNORM        = 0x00000004,
        SUPERCOMPRESS_BC7_UNORM        = 0x00000008,
        SUPERCOMPRESS_PVRTC_RGB_4BPP   = 0x00000010,
        SUPERCOMPRESS_PVRTC_RGBA_4BPP  = 0x00000020,
        SUPERCOMPRESS_ATC_RGB          = 0x00000040,
        SUPERCOMPRESS_ASTC_RGBA_4x4    = 0x00000080,
        SUPERCOMPRESS_ATC_RGBA         = 0x00000100,
        SUPERCOMPRESS_FXT1_RGB         = 0x00000200,
        SUPERCOMPRESS_EAC_R11          = 0x00000400,
        SUPERCOMPRESS_PVRTC2_RGBA_4BPP = 0x00000800,
        SUPERCOMPRESS_EAC_RG11         = 0x00001000,
        // Source markers for KTX2 Basis supercompression (transcode targets are the BC* flags).
        SUPERCOMPRESS_BASISU_ETC1S     = 0x00002000,
        SUPERCOMPRESS_BASISU_UASTC     = 0x00004000,
        SUPERCOMPRESS_ETC2_RGBA        = 0x00008000,
        SUPERCOMPRESS_BC3_UNORM        = 0x00010000,
        SUPERCOMPRESS_BC5_UNORM        = 0x00020000,
        SUPERCOMPRESS_BC6H_UF16        = 0x00040000,
        SUPERCOMPRESS_ASTC_HDR_4x4     = 0x00080000, // ASTC 4x4 HDR (TextureCompression::ASTC_FLOAT_4x4)
        SUPERCOMPRESS_ASTC_HDR_6x6     = 0x00100000, // ASTC 6x6 HDR (TextureCompression::ASTC_FLOAT_6x6)
        SUPERCOMPRESS_BASISU_UASTC_HDR = 0x00200000, // KTX2 UASTC HDR 4x4 / 6x6i payload (BasisLZ or scheme 4)
    };

    struct ImageHeader : Status
    {
        int     width = 0;   // width
        int     height = 0;  // height
        int     depth = 0;   // depth
        int     levels = 0;  // mipmap levels
        int     faces = 0;   // cubemap faces
        int     frames = 0;  // animation frame count: 0 = not animated, > 0 = animation (1 is a degenerate animation, aliases with 0)
        bool    premultiplied = false; // alpha is premultiplied
        bool    linear = false; // linear colorspace (non-linear is sRGB); mirrors color.isLinear()
        bool    alpha = false; // encoded stream carries alpha/transparency (not decode padding)
        bool    block_transform = false; // raw blocks require orientation or channel conversion
        int     palette = 0; // palette color count (0 = no palette)

        // Color space signalling (primaries, transfer function, exact chromaticities).
        // Defaults to sRGB: integer image formats are sRGB by near-universal convention,
        // so a decoder that does not override this reports sRGB. Linear/HDR/float decoders
        // set TransferFunction::Linear (and keep 'linear' consistent).
        ColorInfo color { .primaries = ColorPrimaries::BT709, .transfer = TransferFunction::sRGB };

        Format  format; // preferred format (fastest available "direct" decoding is possible)
        u32     compression = TextureCompression::NONE;
        u32     supercompression = 0; // mask of supported compression formats
    };

    struct ImageDecodeStatus : Status
    {
        bool direct = false; // decoding doesn't use temporary storage

        // animation information
        // NOTE: ImageHeader::frames reports the total frame count up front when the format
        //       can provide it (e.g. GIF, APNG). These indices remain useful for streaming
        //       playback and for formats that only discover the count while decoding.
        int current_frame_index = 0;
        int next_frame_index = 0;

        // animation frame duration in (numerator / denominator) seconds
        int frame_delay_numerator = 1;    // 1 frame...
        int frame_delay_denominator = 60; // ... every 60th of a second
    };

    struct ImageDecodeOptions
    {
        bool simd = true;
        bool multithread = true;
        bool jpeg_colorspace_rgb = false; // assumes channel data is RGB instead of YCbCr

        // JPEG only. 1 is the full 8x8 iDCT. 2, 4 and 8 request a 4x4, 2x2, or
        // DC-only iDCT; the destination is then ceil(width/scale) by ceil(height/scale).
        // Sequential, progressive, Huffman and arithmetic DCT frames honor the scale.
        // Lossless and 12-bit frames ignore it and stay full size.
        int jpeg_idct_scale = 1;

        // Requested GPU block format for supercompressed sources (Basis/UASTC).
        // TextureCompression::NONE: return native GPU texel data when the file stores
        // block-compressed levels (BC/ASTC/UASTC, etc.) without expanding to RGBA/float.
        // For Basis ETC1S, NONE is not valid — pick a target from ImageHeader::supercompression.
        // Other values select a Basis transcode target (BC7, ETC2, …) supported by the mask.
        // GPU transcode target. Encoder effort levels belong to ImageEncodeOptions.
        u32 compression = TextureCompression::NONE;

        // OpenEXR color layer from inspect().layers. Empty selects the unnamed
        // layer when present, otherwise the first available color layer.
        std::string exr_layer;
    };

    struct ImageDecodeRect
    {
        int x;
        int y;
        int width;
        int height;
        float progress;
    };

    using ImageDecodeCallback = std::function<void(const ImageDecodeRect& rect)>;
    using ImageDecodeFuture = std::future<ImageDecodeStatus>;

    class ImageDecodeInterface : protected NonCopyable
    {
    public:
        bool async = false;
        ImageDecodeCallback callback;
        std::atomic<bool> cancelled { false };
        std::string name;
        ImageHeader header;

        // Non-owning views. Lifetime is tied to the decoder instance (or to side
        // buffers it owns, such as Interface::m_icc). Do not use after destruction.
        ConstMemory icc;
        ConstMemory exif;

        std::string filename; // not available for memory-only sources
        std::function<ConstMemory(const std::string& extension)> acquireCompanion;

        ImageDecodeInterface() = default;
        virtual ~ImageDecodeInterface() = default;

        virtual ImageDecodeStatus decode(const Surface& dest, const ImageDecodeOptions& options, int level, int depth, int face);
        virtual ConstMemory memory(int level, int depth, int face);
        virtual ConstMemory memory(int level, int depth, int face, const ImageDecodeOptions& options);
        virtual void populateInspect(ImageInspect& report) const;

        void clipAndDispatch(const Surface& dest, ImageDecodeRect rect);
    };

    class ImageDecoder : protected NonCopyable
    {
    public:
        ImageDecoder(ConstMemory memory, const std::string& filename);
        ImageDecoder(ConstMemory memory, const filesystem::Path& path, const std::string& filename);

        ~ImageDecoder();

        bool isDecoder() const;
        bool isAsyncDecoder() const;

        ImageHeader header();
        ImageDecodeStatus decode(const Surface& dest, const ImageDecodeOptions& options = ImageDecodeOptions(), int level = 0, int depth = 0, int face = 0);
        ImageDecodeFuture launch(ImageDecodeCallback callback, const Surface& dest, const ImageDecodeOptions& options = ImageDecodeOptions(), int level = 0, int depth = 0, int face = 0);
        void cancel();

        ConstMemory memory(int level, int depth, int face, const ImageDecodeOptions& options = {});
        ConstMemory icc();
        ConstMemory exif();
        ImageInspect inspect(ConstMemory memory = ConstMemory()) const;

        using CreateDecodeFunc = ImageDecodeInterface* (*)(ConstMemory memory);

    protected:
        std::shared_ptr<ImageDecodeInterface> m_interface;
    };

    void registerImageDecoder(ImageDecoder::CreateDecodeFunc func, const std::string& extension);
    bool isImageDecoder(const std::string& extension);

} // namespace mango::image
