/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2025 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cstring>
#include <thread>
#include <mango/core/print.hpp>
#include <mango/image/inspect.hpp>
#include <mango/image/surface.hpp>

#include <openjpeg.h>

#if defined(IMAGE_FORMAT_HTJ2K)
#include "htj2k.hpp"
#endif

namespace
{
    using namespace mango;
    using namespace mango::image;

    // ------------------------------------------------------------
    // OpenJPEG interface
    // ------------------------------------------------------------

    struct MemoryStreamReader
    {
        ConstMemory memory;
        size_t offset;
        opj_stream_t* stream;

        MemoryStreamReader(ConstMemory memory)
            : memory(memory)
            , offset(0)
            , stream(nullptr)
        {
            constexpr bool is_reader = true;

            stream = opj_stream_default_create(is_reader);
            if (stream)
            {
                opj_stream_set_read_function(stream, stream_read);
                opj_stream_set_seek_function(stream, stream_seek);
                opj_stream_set_skip_function(stream, stream_skip);
                opj_stream_set_user_data(stream, this, stream_free_user_data);
                opj_stream_set_user_data_length(stream, memory.size);
            }
        }

        ~MemoryStreamReader()
        {
            if (stream)
            {
                opj_stream_destroy(stream);
            }
        }

        static
        OPJ_SIZE_T stream_read(void* buffer, OPJ_SIZE_T bytes, void* data)
        {
            MemoryStreamReader& reader = *reinterpret_cast<MemoryStreamReader*>(data);
            ConstMemory& memory = reader.memory;

            if (reader.offset >= memory.size)
                return (OPJ_SIZE_T) -1;

            if (bytes > (memory.size - reader.offset))
                bytes = memory.size - reader.offset;

            std::memcpy(buffer, memory + reader.offset, bytes);
            reader.offset += bytes;

            return bytes;
        }

        static
        OPJ_OFF_T stream_skip(OPJ_OFF_T bytes, void* data)
        {
            MemoryStreamReader& reader = *reinterpret_cast<MemoryStreamReader*>(data);
            ConstMemory& memory = reader.memory;

            if (bytes < 0)
                return -1;

            OPJ_OFF_T left = memory.size - reader.offset;
            if (bytes > left)
                bytes = left;

            reader.offset += bytes;

            return bytes;
        }

        static
        OPJ_BOOL stream_seek(OPJ_OFF_T bytes, void* data)
        {
            MemoryStreamReader& reader = *reinterpret_cast<MemoryStreamReader*>(data);
            ConstMemory& memory = reader.memory;

            if (bytes < 0 || bytes > (OPJ_OFF_T)memory.size)
                return OPJ_FALSE;

            reader.offset = (OPJ_SIZE_T)bytes;

            return OPJ_TRUE;
        }

        static
        void stream_free_user_data(void* data)
        {
            MANGO_UNREFERENCED(data);
        }
    };

    struct StreamWriter
    {
        Stream& output;
        opj_stream_t* stream;

        StreamWriter(Stream& output)
            : output(output)
            , stream(nullptr)
        {
            constexpr bool is_reader = false;

            stream = opj_stream_default_create(is_reader);
            if (stream)
            {
                opj_stream_set_write_function(stream, stream_write);
                opj_stream_set_seek_function(stream, stream_seek);
                opj_stream_set_skip_function(stream, stream_skip);
                opj_stream_set_user_data(stream, &output, stream_free_user_data);
            }
        }

        ~StreamWriter()
        {
            if (stream)
            {
                opj_stream_destroy(stream);
            }
        }

        static
        OPJ_SIZE_T stream_write(void* buffer, OPJ_SIZE_T bytes, void* data)
        {
            Stream& output = *reinterpret_cast<Stream*>(data);
            output.write(buffer, bytes);
            return bytes;
        }

        static
        OPJ_OFF_T stream_skip(OPJ_OFF_T bytes, void* data)
        {
            Stream& output = *reinterpret_cast<Stream*>(data);
            output.seek(bytes, Stream::SeekMode::Current);
            return bytes;
        }

        static
        OPJ_BOOL stream_seek(OPJ_OFF_T bytes, void* data)
        {
            Stream& output = *reinterpret_cast<Stream*>(data);
            output.seek(bytes, Stream::SeekMode::Begin);
            return true;
        }

        static
        void stream_free_user_data(void* data)
        {
            MANGO_UNREFERENCED(data);
        }
    };

    struct CallbackManager
    {
        int level; // 0: none, 1: error, 2: error + warning, 3: everything

        CallbackManager(opj_codec_t* codec, int level)
            : level(level)
        {
            opj_set_info_handler(codec, info_callback, this);
            opj_set_warning_handler(codec, warning_callback, this);
            opj_set_error_handler(codec, error_callback, this);
        }

        static
        void error_callback(const char *msg, void* data)
        {
            CallbackManager& manager = *reinterpret_cast<CallbackManager*>(data);
            if (manager.level >= 1)
            {
                fprintf(stdout, "[ERROR] %s", msg);
            }
        }

        static
        void warning_callback(const char *msg, void *data)
        {
            CallbackManager& manager = *reinterpret_cast<CallbackManager*>(data);
            if (manager.level >= 2)
            {
                fprintf(stdout, "[WARNING] %s", msg);
            }
        }

        static
        void info_callback(const char *msg, void *data)
        {
            CallbackManager& manager = *reinterpret_cast<CallbackManager*>(data);
            if (manager.level >= 3)
            {
                fprintf(stdout, "[INFO] %s", msg);
            }
        }
    };

    static constexpr
    u8 JP2_RFC3745_MAGIC [] =
    {
        0x00, 0x00, 0x00, 0x0c,
        0x6a, 0x50, 0x20, 0x20,
        0x0d, 0x0a, 0x87, 0x0a
    };

    static constexpr
    u8 J2K_CODESTREAM_MAGIC [] =
    {
        0xff, 0x4f, 0xff, 0x51
    };

    static
    opj_codec_t* create_codec(ConstMemory memory)
    {
        if (memory.size < 12)
        {
            return nullptr;
        }

        printLine(Print::Debug, "[header]");
        std::string ms = "  magic: | ";
        for (int i = 0; i < 12; ++i)
        {
            ms += fmt::format("{:#04x}", memory[i]);
            if (!((i - 3) % 4))
            {
                ms += "| ";

            }
        }
        printLine(Print::Debug, ms);

        opj_codec_t* codec = nullptr;

        if (!std::memcmp(memory.address, JP2_RFC3745_MAGIC, 12) ||
            !std::memcmp(memory.address, JP2_RFC3745_MAGIC + 8, 4))
        {
            printLine(Print::Debug, "  codec: JP2");
            codec = opj_create_decompress(OPJ_CODEC_JP2);
        }
        else if (!std::memcmp(memory.address, J2K_CODESTREAM_MAGIC, 4))
        {
            printLine(Print::Debug, "  codec: J2K");
            codec = opj_create_decompress(OPJ_CODEC_J2K);
        }

        return codec;
    }

    static
    opj_image_t* to_opj_image(const Surface& surface, int nr_comp, int sub_dx, int sub_dy)
    {
        int width = surface.width;
        int height = surface.height;

        opj_image_cmptparm_t cmptparm[4];
        std::memset(cmptparm, 0, nr_comp * sizeof(opj_image_cmptparm_t));

        for (int comp = 0; comp < nr_comp; ++comp)
        {
            cmptparm[comp].prec = 8;
            cmptparm[comp].sgnd = 0;
            cmptparm[comp].dx = sub_dx;
            cmptparm[comp].dy = sub_dy;
            cmptparm[comp].w = width;
            cmptparm[comp].h = height;
        }

        OPJ_COLOR_SPACE color_space = nr_comp <= 2 ? OPJ_CLRSPC_GRAY : OPJ_CLRSPC_SRGB;

        opj_image_t* image = opj_image_create(nr_comp, &cmptparm[0], color_space);
        if (!image)
        {
            return nullptr;
        }

        image->x0 = 0;
        image->y0 = 0;
        image->x1 = (width - 1) * sub_dx + 1;
        image->y1 = (height - 1) * sub_dy + 1;

        const u8* buffer = surface.image;
        size_t stride = surface.stride;

        size_t offset = 0;

        for (int y = 0; y < height; ++y)
        {
            const u8* src = buffer;

            for (int x = 0; x < width; ++x)
            {
                for (int ch = 0; ch < nr_comp; ++ch)
                {
                    image->comps[ch].data[offset] = src[ch];
                }

                ++offset;
                src += nr_comp;
            }

            buffer += stride;
        }

        return image;
    }

    using ImageProcessFunc = void (*)(const Surface& surface, const opj_image_t& image);

    static
    Format storageFormatForComponents(u32 components, bool has_alpha)
    {
        switch (components)
        {
            case 1:
                return LuminanceFormat(8, Format::UNORM, 8, 0);

            case 2:
                return LuminanceFormat(16, Format::UNORM, 8, 8);

            case 3:
                return Format(24, Format::UNORM, Format::RGB, 8, 8, 8, 0);

            case 4:
                return has_alpha
                    ? Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8)
                    : Format(24, Format::UNORM, Format::RGB, 8, 8, 8, 0);

            default:
                return Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        }
    }

    // Mango pipeline convention (PNG/JXL): color images are reported as 8-bit RGBA.
    // Opaque RGB is decoded into 24-bit storage and expanded on resolve.
    static
    Format headerFormatForComponents(u32 components)
    {
        switch (components)
        {
            case 1:
                return LuminanceFormat(8, Format::UNORM, 8, 0);

            case 2:
                return LuminanceFormat(16, Format::UNORM, 8, 8);

            default:
                return Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        }
    }

    static
    void process_generic_1_comp(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        for (int y = 0; y < height; ++y)
        {
            u8* dest = surface.image + y * stride;

            s32* src0 = image.comps[0].data + (y / image.comps[0].dy) * image.comps[0].w;
            u32 prec0 = image.comps[0].prec;
            u32 bias0 = image.comps[0].sgnd ? 1 << (prec0 - 1) : 0;

            for (int x = 0; x < width; ++x)
            {
                u32 s = src0[x / image.comps[0].dx];
                s = u32_scale(s + bias0, prec0, 8);
                dest[x] = u8(s);
            }
        }
    }

    static
    void process_generic_2_comp(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        for (int y = 0; y < height; ++y)
        {
            u16* dest = reinterpret_cast<u16*>(surface.image + y * stride);

            s32* src0 = image.comps[0].data + (y / image.comps[0].dy) * image.comps[0].w;
            s32* src1 = image.comps[1].data + (y / image.comps[1].dy) * image.comps[1].w;

            u32 prec0 = image.comps[0].prec;
            u32 prec1 = image.comps[1].prec;

            u32 bias0 = image.comps[0].sgnd ? 1 << (prec0 - 1) : 0;
            u32 bias1 = image.comps[1].sgnd ? 1 << (prec1 - 1) : 0;

            for (int x = 0; x < width; ++x)
            {
                u32 s = src0[x / image.comps[0].dx];
                u32 a = src1[x / image.comps[1].dx];
                s = u32_scale(s + bias0, prec0, 8);
                a = u32_scale(a + bias1, prec1, 8);
                dest[x] = u16((a << 8) | s);
            }
        }
    }

    static
    void process_generic_3_comp(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        bool is_yuv = (image.comps[0].dx == 1 && image.comps[0].dy == 1) &&
                       image.comps[1].dx != 1;

        for (int y = 0; y < height; ++y)
        {
            u8* dest = surface.image + y * stride;

            s32* src0 = image.comps[0].data + (y / image.comps[0].dy) * image.comps[0].w;
            s32* src1 = image.comps[1].data + (y / image.comps[1].dy) * image.comps[1].w;
            s32* src2 = image.comps[2].data + (y / image.comps[2].dy) * image.comps[2].w;

            u32 prec0 = image.comps[0].prec;
            u32 prec1 = image.comps[1].prec;
            u32 prec2 = image.comps[2].prec;

            u32 bias0 = image.comps[0].sgnd ? 1 << (prec0 - 1) : 0;
            u32 bias1 = image.comps[1].sgnd ? 1 << (prec1 - 1) : 0;
            u32 bias2 = image.comps[2].sgnd ? 1 << (prec2 - 1) : 0;

            for (int x = 0; x < width; ++x)
            {
                u32 s0 = src0[x / image.comps[0].dx];
                u32 s1 = src1[x / image.comps[1].dx];
                u32 s2 = src2[x / image.comps[2].dx];

                s0 = u32_scale(s0 + bias0, prec0, 8);
                s1 = u32_scale(s1 + bias1, prec1, 8);
                s2 = u32_scale(s2 + bias2, prec2, 8);

                u32 r = s0;
                u32 g = s1;
                u32 b = s2;

                if (is_yuv)
                {
                    s32 cb = s1;
                    s32 cr = s2;
                    r = s0 + ((cr * 91750 - 11711232) >> 16);
                    g = s0 + ((cb * -22479 + cr * -46596 + 8874368) >> 16);
                    b = s0 + ((cb * 115671 - 14773120) >> 16);
                    r = byteclamp(r);
                    g = byteclamp(g);
                    b = byteclamp(b);
                }

                u8* pixel = dest + x * 3;
                pixel[0] = u8(r);
                pixel[1] = u8(g);
                pixel[2] = u8(b);
            }
        }
    }

    static
    void process_generic_4_comp(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        int alpha_idx = -1;
        u32 color_idx[3] {};
        u32 color_count = 0;

        for (u32 i = 0; i < image.numcomps; ++i)
        {
            if (image.comps[i].alpha)
            {
                alpha_idx = int(i);
            }
            else if (color_count < 3)
            {
                color_idx[color_count++] = i;
            }
        }

        if (alpha_idx < 0 || color_count < 3)
        {
            process_generic_3_comp(surface, image);
            return;
        }

        bool is_yuv = (image.comps[color_idx[0]].dx == 1 && image.comps[color_idx[0]].dy == 1) &&
                       image.comps[color_idx[1]].dx != 1;

        const opj_image_comp_t& comp_r = image.comps[color_idx[0]];
        const opj_image_comp_t& comp_g = image.comps[color_idx[1]];
        const opj_image_comp_t& comp_b = image.comps[color_idx[2]];
        const opj_image_comp_t& comp_a = image.comps[alpha_idx];

        for (int y = 0; y < height; ++y)
        {
            u32* dest = reinterpret_cast<u32*>(surface.image + y * stride);

            s32* src_r = comp_r.data + (y / comp_r.dy) * comp_r.w;
            s32* src_g = comp_g.data + (y / comp_g.dy) * comp_g.w;
            s32* src_b = comp_b.data + (y / comp_b.dy) * comp_b.w;
            s32* src_a = comp_a.data + (y / comp_a.dy) * comp_a.w;

            u32 bias_r = comp_r.sgnd ? 1 << (comp_r.prec - 1) : 0;
            u32 bias_g = comp_g.sgnd ? 1 << (comp_g.prec - 1) : 0;
            u32 bias_b = comp_b.sgnd ? 1 << (comp_b.prec - 1) : 0;
            u32 bias_a = comp_a.sgnd ? 1 << (comp_a.prec - 1) : 0;

            for (int x = 0; x < width; ++x)
            {
                u32 r = u32_scale(src_r[x / comp_r.dx] + bias_r, comp_r.prec, 8);
                u32 g = u32_scale(src_g[x / comp_g.dx] + bias_g, comp_g.prec, 8);
                u32 b = u32_scale(src_b[x / comp_b.dx] + bias_b, comp_b.prec, 8);
                u32 a = u32_scale(src_a[x / comp_a.dx] + bias_a, comp_a.prec, 8);

                if (is_yuv)
                {
                    s32 cb = g;
                    s32 cr = b;
                    u32 y0 = r;
                    r = y0 + ((cr * 91750 - 11711232) >> 16);
                    g = y0 + ((cb * -22479 + cr * -46596 + 8874368) >> 16);
                    b = y0 + ((cb * 115671 - 14773120) >> 16);
                    r = byteclamp(r);
                    g = byteclamp(g);
                    b = byteclamp(b);
                }

                dest[x] = makeRGBA(r, g, b, a);
            }
        }
    }

    static
    void process_unorm_8bit_y(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        for (int y = 0; y < height; ++y)
        {
            u8* dest = surface.image + y * stride;
            s32* src0 = image.comps[0].data + y * image.comps[0].w;

            for (int x = 0; x < width; ++x)
            {
                u32 s = src0[x];
                dest[x] = u8(s);
            }
        }
    }

    static
    void process_unorm_8bit_ya(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        for (int y = 0; y < height; ++y)
        {
            u16* dest = reinterpret_cast<u16*>(surface.image + y * stride);
            s32* src0 = image.comps[0].data + y * image.comps[0].w;
            s32* src1 = image.comps[1].data + y * image.comps[1].w;

            for (int x = 0; x < width; ++x)
            {
                u32 s = src0[x];
                u32 a = src1[x];
                dest[x] = u16((a << 8) | s);
            }
        }
    }

    static
    void process_unorm_8bit_rgb(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        for (int y = 0; y < height; ++y)
        {
            u8* dest = surface.image + y * stride;

            s32* src0 = image.comps[0].data + y * image.comps[0].w;
            s32* src1 = image.comps[1].data + y * image.comps[1].w;
            s32* src2 = image.comps[2].data + y * image.comps[2].w;

            for (int x = 0; x < width; ++x)
            {
                dest[x * 3 + 0] = u8(src0[x]);
                dest[x * 3 + 1] = u8(src1[x]);
                dest[x * 3 + 2] = u8(src2[x]);
            }
        }
    }

    static
    void process_unorm_8bit_rgba(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        int alpha_idx = -1;
        u32 color_idx[3] {};
        u32 color_count = 0;

        for (u32 i = 0; i < image.numcomps; ++i)
        {
            if (image.comps[i].alpha)
            {
                alpha_idx = int(i);
            }
            else if (color_count < 3)
            {
                color_idx[color_count++] = i;
            }
        }

        if (alpha_idx < 0 || color_count < 3)
        {
            process_unorm_8bit_rgb(surface, image);
            return;
        }

        for (int y = 0; y < height; ++y)
        {
            u32* dest = reinterpret_cast<u32*>(surface.image + y * stride);

            s32* src_r = image.comps[color_idx[0]].data + y * image.comps[color_idx[0]].w;
            s32* src_g = image.comps[color_idx[1]].data + y * image.comps[color_idx[1]].w;
            s32* src_b = image.comps[color_idx[2]].data + y * image.comps[color_idx[2]].w;
            s32* src_a = image.comps[alpha_idx].data + y * image.comps[alpha_idx].w;

            for (int x = 0; x < width; ++x)
            {
                s32 r = src_r[x];
                s32 g = src_g[x];
                s32 b = src_b[x];
                s32 a = src_a[x];
                dest[x] = makeRGBA(r, g, b, a);
            }
        }
    }

#if 0

    static
    void process_unorm_8bit_yuv(const Surface& surface, const opj_image_t& image)
    {
        int width = surface.width;
        int height = surface.height;
        size_t stride = surface.stride;

        for (int y = 0; y < height; ++y)
        {
            u32* dest = reinterpret_cast<u32*>(surface.image + y * stride);

            s32* src0 = image.comps[0].data + y * image.comps[0].w;
            s32* src1 = image.comps[1].data + y * image.comps[1].w;
            s32* src2 = image.comps[2].data + y * image.comps[2].w;

            for (int x = 0; x < width; ++x)
            {
                s32 s0 = src0[x];
                s32 cb = src1[x];
                s32 cr = src2[x];

                s32 r = s0 + ((cr * 91750 - 11711232) >> 16);
                s32 g = s0 + ((cb * -22479 + cr * -46596 + 8874368) >> 16);
                s32 b = s0 + ((cb * 115671 - 14773120) >> 16);
                r = byteclamp(r);
                g = byteclamp(g);
                b = byteclamp(b);

                s32 a = 0xff;

                dest[x] = makeRGBA(r, g, b, a);
            }
        }
    }

#endif

    const char* j2k_prog_order_name(OPJ_PROG_ORDER prg)
    {
        switch (prg)
        {
            case OPJ_LRCP: return "LRCP";
            case OPJ_RLCP: return "RLCP";
            case OPJ_RPCL: return "RPCL";
            case OPJ_PCRL: return "PCRL";
            case OPJ_CPRL: return "CPRL";
            default: return nullptr;
        }
    }

    // ------------------------------------------------------------
    // ImageDecoder
    // ------------------------------------------------------------

    struct Interface : ImageDecodeInterface
    {
        ImageProcessFunc m_process_func = nullptr;
        Format m_storage_format;
        MemoryStreamReader m_memory_reader;

        opj_codec_t* m_codec = nullptr;
        opj_stream_t* m_stream = nullptr;
        opj_image_t* m_image = nullptr;

        bool m_codestream_inspected = false;
        bool m_j2k_lossless = false;
        bool m_j2k_tiled = false;
        int m_tile_width = 0;
        int m_tile_height = 0;
        OPJ_UINT32 m_num_layers = 1;
        OPJ_PROG_ORDER m_prog_order = OPJ_PROG_UNKNOWN;

        Interface(ConstMemory memory)
            : m_memory_reader(memory)
        {
            m_codec = create_codec(memory);
            if (!m_codec)
            {
                header.setError("[ImageDecoder.JP2] Incorrect identifier.");
                return;
            }

            m_stream = m_memory_reader.stream;
            if (!m_stream)
            {
                header.setError("[ImageDecoder.JP2] opj_stream_create_default_memory_stream FAILED.");
                return;
            }

            opj_dparameters_t parameters;
            opj_set_default_decoder_parameters(&parameters);

            if (!opj_setup_decoder(m_codec, &parameters))
            {
                header.setError("[ImageDecoder.JP2] opj_setup_decoder FAILED.");
                return;
            }

            CallbackManager callback_manager(m_codec, 0);

            size_t num_thread = std::max(std::thread::hardware_concurrency(), 1u);
            opj_codec_set_threads(m_codec, int(num_thread));

            if (!opj_read_header(m_stream, m_codec, &m_image))
            {
                header.setError("[ImageDecoder.JP2] opj_read_header FAILED.");
                return;
            }

            if (!m_image)
            {
                header.setError("[ImageDecoder.JP2] Incorrect image.");
                return;
            }

            u32 width = m_image->x1 - m_image->x0;
            u32 height = m_image->y1 - m_image->y0;
            u32 components = m_image->numcomps;

            if (!isValidImageDecodeDimensions(int(width), int(height)))
            {
                header.setError("[ImageDecoder.JP2] Incorrect image dimensions ({} x {}).", width, height);
                return;
            }

            printLine(Print::Debug, "[image]");
            printLine(Print::Debug, "  dimensions: {} x {}", width, height);
            printLine(Print::Debug, "  color space: {}", int(m_image->color_space));

            printLine(Print::Debug, "[components]");

            bool is_signed = false;
            bool is_subsampled = false;
            bool is_8bit = true;
            bool has_alpha = false;

            for (u32 i = 0; i < components; ++i)
            {
                const opj_image_comp_t& comp = m_image->comps[i];

                printLine(Print::Debug, "  #{}: {} x {}, bits: {}, alpha: {}, sgnd: {}, dx: {}, dy: {}", 
                    i, comp.w, comp.h, comp.prec, comp.alpha, comp.sgnd, comp.dx, comp.dy);

                if (comp.alpha)
                {
                    has_alpha = true;
                }

                if (comp.w != width || comp.h != height || comp.dx != 1 || comp.dy != 1)
                {
                    is_subsampled = true;
                }

                if (comp.sgnd)
                {
                    is_signed = true;
                }

                if (comp.prec != 8)
                {
                    is_8bit = false;
                }
            }

            if (components < 1 || components > 4)
            {
                header.setError("[ImageDecoder.JP2] Incorrect number of components ({}).", components);
                return;
            }

            Format format = headerFormatForComponents(components);
            m_storage_format = storageFormatForComponents(components, has_alpha);

            switch (components)
            {
                case 1:
                    m_process_func = process_generic_1_comp;
                    break;

                case 2:
                    m_process_func = process_generic_2_comp;
                    break;

                case 3:
                    m_process_func = process_generic_3_comp;
                    break;

                case 4:
                    m_process_func = has_alpha ? process_generic_4_comp : process_generic_3_comp;
                    break;
            }

            bool is_standard = is_8bit && !is_signed && !is_subsampled;

            switch (m_image->color_space)
            {
                case OPJ_CLRSPC_UNKNOWN:
                case OPJ_CLRSPC_UNSPECIFIED:
                    // OpenJPEG reports UNKNOWN when the codestream omits an enumerated
                    // colour space (common for ICC-tagged JP2 such as relax.jp2).
                    // Determine heuristically from component count and layout.
                    switch (components)
                    {
                        case 1:
                            if (is_standard)
                            {
                                m_process_func = process_unorm_8bit_y;
                            }
                            break;
                        case 2:
                            if (is_standard)
                            {
                                m_process_func = process_unorm_8bit_ya;
                            }
                            break;
                        case 3:
                            if (is_standard)
                            {
                                m_process_func = process_unorm_8bit_rgb;
                            }
                            break;
                        case 4:
                            if (is_standard)
                            {
                                m_process_func = has_alpha ? process_unorm_8bit_rgba : process_unorm_8bit_rgb;
                            }
                            break;
                    }
                    break;

                case OPJ_CLRSPC_SRGB:
                    if (components < 3)
                    {
                        header.setError("[ImageDecoder.JP2] Incorrect number of components ({}).", components);
                        return;
                    }
                    if (is_standard)
                    {
                        if (components == 3)
                        {
                            m_process_func = process_unorm_8bit_rgb;
                        }
                        else
                        {
                            m_process_func = has_alpha ? process_unorm_8bit_rgba : process_unorm_8bit_rgb;
                        }
                    }
                    break;

                case OPJ_CLRSPC_GRAY:
                    if (components > 2)
                    {
                        header.setError("[ImageDecoder.JP2] Incorrect number of components ({}).", components);
                        return;
                    }
                    if (is_standard)
                    {
                        if (components == 1)
                        {
                            m_process_func = process_unorm_8bit_y;
                        }
                        else
                        {
                            m_process_func = process_unorm_8bit_ya;
                        }
                    }
                    break;

                case OPJ_CLRSPC_SYCC:
                case OPJ_CLRSPC_EYCC:
                case OPJ_CLRSPC_CMYK:
                    header.setError("[ImageDecoder.JP2] Unsupported color space ({}).", int(m_image->color_space));
                    return;

                default:
                    header.setError("[ImageDecoder.JP2] Incorrect color space ({}).", int(m_image->color_space));
                    return;
            }

            header.width   = width;
            header.height  = height;
            header.depth   = 0;
            header.levels  = 0;
            header.faces   = 0;
            header.format  = format;
            header.compression = TextureCompression::NONE;

            // OpenJPEG applies the codestream MCT and returns display-ready 8-bit
            // components for standard layouts (same values opj_decompress writes).
            // Forwarding the embedded ICC for a second lcms transform corrupts the
            // image (e.g. relax.jp2). Only expose ICC on non-standard decode paths.
            if (!is_standard && m_image->icc_profile_len)
            {
                icc.address = m_image->icc_profile_buf;
                icc.size = m_image->icc_profile_len;

                header.color.primaries = ColorPrimaries::Unspecified;
                header.color.transfer = TransferFunction::Unspecified;
            }

            if (opj_codestream_info_v2_t* cstr = opj_get_cstr_info(m_codec))
            {
                m_codestream_inspected = true;
                m_tile_width = int(cstr->tdx);
                m_tile_height = int(cstr->tdy);
                m_j2k_tiled = cstr->tw > 1 || cstr->th > 1 ||
                    (cstr->tdx > 0 && cstr->tdx < width) ||
                    (cstr->tdy > 0 && cstr->tdy < height);

                m_num_layers = cstr->m_default_tile_info.numlayers;
                m_prog_order = cstr->m_default_tile_info.prg;

                opj_tccp_info_t* tccp = cstr->m_default_tile_info.tccp_info;
                if (tccp && cstr->nbcomps > 0)
                {
                    m_j2k_lossless = true;
                    for (OPJ_UINT32 i = 0; i < cstr->nbcomps; ++i)
                    {
                        if (tccp[i].qmfbid != 1)
                        {
                            m_j2k_lossless = false;
                            break;
                        }
                    }
                }

                opj_destroy_cstr_info(&cstr);
            }
        }

        ~Interface()
        {
            if (m_image)
            {
                opj_image_destroy(m_image);
            }

            if (m_codec)
            {
                opj_destroy_codec(m_codec);
            }
        }

        void populateInspect(ImageInspect& report) const override
        {
            if (!m_image)
                return;

            report.encoding = "JPEG 2000";
            if (m_codestream_inspected)
            {
                if (const char* prg = j2k_prog_order_name(m_prog_order))
                {
                    report.encoding += " (";
                    report.encoding += prg;
                    report.encoding += ")";
                }

                report.lossless = m_j2k_lossless ? InspectTriState::Yes : InspectTriState::No;
                report.progressive = m_num_layers > 1 ? InspectTriState::Yes : InspectTriState::No;
                report.tiling.tiled = m_j2k_tiled ? InspectTriState::Yes : InspectTriState::No;
                if (m_j2k_tiled)
                {
                    report.tiling.width = m_tile_width;
                    report.tiling.height = m_tile_height;
                }
            }

            bool has_alpha = false;
            int max_prec = 0;
            int chroma_dx = 1;
            int chroma_dy = 1;

            for (u32 i = 0; i < m_image->numcomps; ++i)
            {
                const opj_image_comp_t& comp = m_image->comps[i];
                max_prec = std::max(max_prec, int(comp.prec));
                if (comp.alpha)
                    has_alpha = true;
                if (i > 0)
                {
                    chroma_dx = std::max(chroma_dx, int(comp.dx));
                    chroma_dy = std::max(chroma_dy, int(comp.dy));
                }
            }

            report.bit_depth = max_prec;
            report.alpha = has_alpha;

            if (chroma_dx == 1 && chroma_dy == 1)
                report.chroma_subsampling = "4:4:4";
            else if (chroma_dx == 2 && chroma_dy == 1)
                report.chroma_subsampling = "4:2:2";
            else if (chroma_dx == 2 && chroma_dy == 2)
                report.chroma_subsampling = "4:2:0";
        }

        ImageDecodeStatus decode(const Surface& dest, const ImageDecodeOptions& options, int level, int depth, int face) override
        {
            MANGO_UNREFERENCED(level);
            MANGO_UNREFERENCED(depth);
            MANGO_UNREFERENCED(face);

            if (options.multithread)
            {
                // NOTE: It is too late to configure the number of threads here;
                //       it has to be done before opj_read_header is called.
            }

            ImageDecodeStatus status;

            if (!opj_set_decode_area(m_codec, m_image, 0, 0, 0, 0))
            {
                status.setError("[ImageDecoder.JP2] opj_set_decode_area FAILED.");
                return status;
            }

            if (!opj_decode(m_codec, m_stream, m_image))
            {
                status.setError("[ImageDecoder.JP2] opj_decode FAILED.");
                return status;
            }

            if (!opj_end_decompress(m_codec, m_stream))
            {
                status.setError("[ImageDecoder.JP2] opj_end_decompress FAILED.");
                return status;
            }

            if (m_process_func)
            {
                DecodeTargetBitmap target(dest, header.width, header.height, m_storage_format);
                m_process_func(target, *m_image);
                target.resolve();
                status.direct = target.isDirect();
            }

            return status;
        }
    };

#if defined(IMAGE_FORMAT_HTJ2K)
    // Keep JP2 palette, ICC, channel mapping and YCbCr handling with OpenJPEG.
    // OpenJPH consumes raw codestreams, so unwrap only simple RGB/gray JPH.
    static bool nextBox(ConstMemory& data, u32& type, ConstMemory& payload)
    {
        if (data.size < 8)
            return false;
        u64 size = bigEndian::uload32(data.address);
        type = littleEndian::uload32(data.address + 4);
        size_t header = 8;
        if (size == 1)
        {
            if (data.size < 16)
                return false;
            size = bigEndian::uload64(data.address + 8);
            header = 16;
        }
        else if (!size)
        {
            size = data.size;
        }
        if (size < header || size > data.size)
            return false;
        payload = ConstMemory(data.address + header, size_t(size) - header);
        data.address += size;
        data.size -= size;
        return true;
    }

    static ConstMemory htCodestream(ConstMemory memory)
    {
        if (memory.size >= 24 && !std::memcmp(memory.address, JP2_RFC3745_MAGIC, 12) &&
            !std::memcmp(memory.address + 16, "ftypjph ", 8))
        {
            ConstMemory box, stream;
            u32 type;
            while (memory.size)
            {
                if (!nextBox(memory, type, box))
                    return {};
                if (type == u32_mask('j','p','2','c'))
                    stream = box;
                if (type != u32_mask('j','p','2','h'))
                    continue;

                while (box.size)
                {
                    ConstMemory field;
                    if (!nextBox(box, type, field))
                        return {};
                    if (type == u32_mask('c','o','l','r'))
                    {
                        if (field.size < 7 || field.address[0] != 1)
                            return {};
                        const u32 color = bigEndian::uload32(field.address + 3);
                        if (color != 16 && color != 17)
                            return {};
                    }
                    if (type == u32_mask('c','m','a','p') || type == u32_mask('p','c','l','r') ||
                        type == u32_mask('c','d','e','f'))
                        return {};
                }
            }
            memory = stream;
        }
        if (memory.size >= 8 && !std::memcmp(memory.address, J2K_CODESTREAM_MAGIC, 4) &&
            (memory.address[6] & 0x40))
            return memory;
        return {};
    }

    struct InterfaceHT : ImageDecodeInterface
    {
        ConstMemory memory;
        int precision = 0;
        bool reversible = true;

        explicit InterfaceHT(ConstMemory bytes)
            : memory(bytes)
        {
            htj2k::Reader reader(memory);
            auto siz = reader.stream.access_siz();
            auto cod = reader.stream.access_cod();
            const u32 count = siz.get_num_components();
            const u32 w = siz.get_image_extent().x - siz.get_image_offset().x;
            const u32 h = siz.get_image_extent().y - siz.get_image_offset().y;
            if (!count || count > 4 || !isValidImageDecodeDimensions(int(w), int(h)))
            {
                header.setError("Invalid HTJ2K dimensions or component count.");
                return;
            }
            for (u32 c = 0; c < count; ++c)
            {
                const int bits = int(siz.get_bit_depth(c));
                if (bits < 1 || bits > 32 || siz.get_recon_width(c) != w || siz.get_recon_height(c) != h)
                {
                    header.setError("Unsupported HTJ2K component layout.");
                    return;
                }
                precision = std::max(precision, bits);
                reversible &= cod.is_reversible(c);
            }
            header.width = int(w);
            header.height = int(h);
            header.alpha = count == 2 || count == 4;
            const int bits = precision <= 8 ? 8 : precision <= 16 ? 16 : 32;
            const auto type = bits == 32 ? Format::FLOAT32 : Format::UNORM;
            header.format = count <= 2
                ? Format(LuminanceFormat(bits * count, type, bits, header.alpha ? bits : 0))
                : Format(bits * 4, type, Format::RGBA, bits, bits, bits, bits);
        }

        void populateInspect(ImageInspect& report) const override
        {
            report.encoding = "HTJ2K";
            report.lossless = reversible ? InspectTriState::Yes : InspectTriState::No;
            report.bit_depth = precision;
            report.alpha = header.alpha;
        }

        ImageDecodeStatus decode(const Surface& dest, const ImageDecodeOptions&, int level, int depth, int face) override
        {
            ImageDecodeStatus status;
            if (!header || level || depth || face)
            {
                status.setError("Invalid HTJ2K image or subresource.");
                return status;
            }
            try
            {
                htj2k::Reader reader(memory);
                auto siz = reader.stream.access_siz();
                reader.stream.set_planar(false);
                reader.stream.create();
                const u32 count = siz.get_num_components();
                const int step = header.format.bytes();
                const int bytes = step / (count == 3 ? 4 : count);
                DecodeTargetBitmap target(dest, header.width, header.height, header.format);
                for (int y = 0; y < header.height; ++y)
                {
                    for (u32 c = 0; c < count; ++c)
                    {
                        const auto* row = reader.pull(c, header.width);
                        if (!row)
                        {
                            status.setError("Incomplete HTJ2K scanline.");
                            return status;
                        }
                        const u32 bits = siz.get_bit_depth(c);
                        const u32 bias = siz.is_signed(c) ? 1u << (bits - 1) : 0;
                        const u64 maximum = (u64(1) << bits) - 1;
                        u8* dst = target.address(0, y) + c * bytes;
                        for (int x = 0; x < header.width; ++x)
                        {
                            const u32 v = u32(row[x]) + bias;
                            if (bytes == 1)
                                dst[x * step] = u8((v * 255ull + maximum / 2) / maximum);
                            else if (bytes == 2)
                                ustore16(dst + x * step, u16((v * 65535ull + maximum / 2) / maximum));
                            else
                                ustore32f(dst + x * step, float(double(v) / double(maximum)));
                        }
                    }
                    if (count == 3)
                    {
                        u8* dst = target.address(0, y) + 3 * bytes;
                        for (int x = 0; x < header.width; ++x)
                        {
                            if (bytes == 4)
                                ustore32f(dst + x * step, 1.0f);
                            else
                                std::memset(dst + x * step, 0xff, bytes);
                        }
                    }
                }
                reader.stream.close();
                target.resolve();
                status.direct = target.isDirect();
            }
            catch (const std::exception&)
            {
                status.setError("HTJ2K decompression failed.");
            }
            return status;
        }
    };

#endif

    ImageDecodeInterface* createInterface(ConstMemory memory)
    {
#if defined(IMAGE_FORMAT_HTJ2K)
        const auto stream = htCodestream(memory);
        if (stream.size)
        {
            try
            {
                auto decoder = std::make_unique<InterfaceHT>(stream);
                if (decoder->header)
                    return decoder.release();
            }
            catch (const std::exception&)
            {
                // OpenJPEG can handle some layouts unsupported by OpenJPH.
            }
        }
#endif
        return new Interface(memory);
    }

    // ------------------------------------------------------------
    // ImageEncoder
    // ------------------------------------------------------------

    ImageEncodeStatus imageEncode(Stream& output, const Surface& surface, const ImageEncodeOptions& options)
    {
        Format format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        Bitmap bitmap(surface, format);

        int numcomps = 4;

        opj_cparameters_t parameters;
        opj_set_default_encoder_parameters(&parameters);

        char comment[] = "Created by MANGO OpenJPEG encoder.";

        if (!parameters.cp_comment)
        {
            parameters.cp_comment = comment;
        }

        if (!parameters.tcp_numlayers)
        {
            parameters.tcp_rates[0] = 0;
            parameters.tcp_numlayers++;
            parameters.cp_disto_alloc = 1;
        }

        if (options.lossless)
        {
            parameters.irreversible = 0;
        }
        else
        {
            parameters.irreversible = 1;
            parameters.tcp_numlayers = 1;
            parameters.cp_fixed_quality = 1;
            parameters.tcp_distoratio[0] = u32(std::clamp(options.quality, 0.0f, 1.0f) * 100.0f);
        }

        ImageEncodeStatus status;

        int sub_dx = parameters.subsampling_dx;
        int sub_dy = parameters.subsampling_dy;

        opj_image_t* image = to_opj_image(bitmap, numcomps, sub_dx, sub_dy);
        if (!image)
        {
            status.setError("[ImageEncoder.JP2] to_opj_image FAILED.");
            return status;
        }

        // ICC color profile
        if (options.icc.size > 0)
        {
            image->icc_profile_len = static_cast<OPJ_UINT32>(options.icc.size);
            image->icc_profile_buf = const_cast<u8*>(options.icc.address);
        }

        parameters.tcp_mct = image->numcomps == 3 ? 1 : 0;

        u32 s0 = std::clamp(u32_log2(bitmap.width) / 2 - 1, 1, 8);
        u32 s1 = std::clamp(u32_log2(bitmap.height) / 2 - 1, 1, 8);
        parameters.numresolution = std::max(s0, s1);

        OPJ_CODEC_FORMAT codec_format = OPJ_CODEC_JP2;

        opj_codec_t* codec = opj_create_compress(codec_format);
        if (!codec)
        {
            opj_image_destroy(image);
            status.setError("[ImageEncoder.JP2] opj_create_compress FAILED.");
            return status;
        }

        CallbackManager callback(codec, 0);

        if (options.multithread)
        {
            size_t num_thread = std::max(std::thread::hardware_concurrency(), 1u);
            opj_codec_set_threads(codec, int(num_thread));
        }

        opj_setup_encoder(codec, &parameters, image);

        StreamWriter writer(output);
        opj_stream_t* stream = writer.stream;
        if (!stream)
        {
            opj_image_destroy(image);
            opj_destroy_codec(codec);
            status.setError("[ImageEncoder.JP2] opj_stream_default_create FAILED.");
            return status;
        }

        if (!opj_start_compress(codec, image, stream))
        {
            opj_image_destroy(image);
            opj_destroy_codec(codec);
            status.setError("[ImageEncoder.JP2] opj_start_compress FAILED.");
            return status;
        }

        if (!opj_encode(codec, stream))
        {
            opj_image_destroy(image);
            opj_destroy_codec(codec);
            status.setError("[ImageEncoder.JP2] opj_encode FAILED.");
            return status;
        }

        opj_end_compress(codec, stream);

        opj_image_destroy(image);
        opj_destroy_codec(codec);

        printLine(Print::Debug, "Encoded: {} bytes", writer.output.size());

        return status;
    }

} // namespace

namespace mango::image
{

    void registerImageCodecJP2()
    {
        registerImageDecoder(createInterface, ".jp2");
        registerImageDecoder(createInterface, ".j2k");
        registerImageDecoder(createInterface, ".j2c");
        registerImageDecoder(createInterface, ".jpc");
#if defined(IMAGE_FORMAT_HTJ2K)
        registerImageDecoder(createInterface, ".jph");
        registerImageDecoder(createInterface, ".jhc");
#endif

        registerImageEncoder(imageEncode, ".jp2",
            ImageEncoderCapability::ALPHA |
            ImageEncoderCapability::LOSSLESS |
            ImageEncoderCapability::LOSSY);
    }

} // namespace mango::image
