/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/core.hpp>
#include <mango/image/image.hpp>
#include <mango/filesystem/filesystem.hpp>

using namespace mango;
using namespace mango::filesystem;
using namespace mango::image;

#ifdef MANGO_ENABLE_BLEND2D
    #define ENABLE_BLEND2D
#endif

#ifdef MANGO_ENABLE_PNG
    #define ENABLE_LIBPNG
#endif
#define ENABLE_LODEPNG
#define ENABLE_STB
#define ENABLE_SPNG
#define ENABLE_MANGO

#if !(defined(MANGO_COMPILER_MSVC) && defined(__AVX2__))
    // ICE (Internal Compiler Error) when compiling wuffs(png) with msvc (avx2)
    // "error MSB6006: "CL.exe" exited with code -529706956."
    #define ENABLE_WUFFS
#endif

#if defined(__PCLMUL__)
    #define ENABLE_FPNG
#endif

#include "fpnge/fpnge.h"
#ifdef CAN_COMPILE_FPNGE
    // FPNGE is very strict how it is compiled: clang (avx2 + pclmul)
    #define ENABLE_FPNGE
#endif

// ----------------------------------------------------------------------
// options
// ----------------------------------------------------------------------

bool g_option_save = true;
bool g_option_tracing = false;
bool g_option_multithread = true;
bool g_option_mango_only = false;
int g_option_compression = 4;
int g_option_count = 1;

// ----------------------------------------------------------------------
// utils
// ----------------------------------------------------------------------

void load_none(Memory memory)
{
    MANGO_UNREFERENCED(memory);
}

size_t save_none(const Bitmap& bitmap)
{
    MANGO_UNREFERENCED(bitmap);
    return 0;
}

template <typename Load, typename Save>
void test(const char* name, Load load, Save save, Memory memory, const Bitmap& bitmap)
{
    std::string msg;
    msg += name;

    u64 time0 = Time::us();

    load(memory);
    u64 time1 = Time::us();

    size_t size = save(bitmap);
    u64 time2 = Time::us();

    if (load != load_none)
        msg += fmt::format("  {:7}.{} ", (time1 - time0) / 1000, (time1 - time0) % 10);
    else
        msg += "        N/A ";

    if (save != save_none)
        msg += fmt::format("  {:7}.{} ", (time2 - time1) / 1000, (time2 - time1) % 10);
    else
        msg += "        N/A ";

    msg += fmt::format("  {:8}", size / 1024);
    printLine(msg);
}

// ----------------------------------------------------------------------
// libpng
// ----------------------------------------------------------------------

#if defined ENABLE_LIBPNG

#include <png.h>

struct png_source
{
    u8* data;
    int size;
    int offset;
};

void suppress_png_warnings(png_structp png_ptr, png_const_charp warning_msg)
{
    // Do nothing, suppressing the warning
}

static void png_read_callback(png_structp png_ptr, png_bytep data, png_size_t length)
{
    png_source* source = (png_source*) png_get_io_ptr(png_ptr);
    std::memcpy(data, source->data + source->offset, length);
    source->offset += int(length);
}

void load_libpng(Memory memory)
{
    png_structp png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, suppress_png_warnings);
    png_infop info_ptr = png_create_info_struct(png_ptr);

    png_source source;
    source.data = memory.address + 8;
    source.size = int(memory.size);
    source.offset = 0;
    png_set_read_fn(png_ptr, &source, png_read_callback);

    png_set_sig_bytes(png_ptr, 8);
    png_read_info(png_ptr, info_ptr);

    //int width = png_get_image_width(png_ptr, info_ptr);
    int height = png_get_image_height(png_ptr, info_ptr);
    //png_byte color_type = png_get_color_type(png_ptr, info_ptr);
    //png_byte bit_depth = png_get_bit_depth(png_ptr, info_ptr);

    int number_of_passes = png_set_interlace_handling(png_ptr);
    (void) number_of_passes;
    png_read_update_info(png_ptr, info_ptr);

    size_t stride = png_get_rowbytes(png_ptr, info_ptr);
    u8* image = (u8*)malloc(stride * height);
    png_bytep *row_pointers = (png_bytep*) malloc(sizeof(png_bytep) * height);


    for (int y = 0; y < height; y++)
    {
        row_pointers[y] = image + stride * y;
    }

    png_read_image(png_ptr, row_pointers);

    free(row_pointers);
    free(image);
}

size_t save_libpng(const Bitmap& bitmap)
{
    if (!g_option_save)
    {
        return 0;
    }

    const char* filename = "output-libpng.png";

    int width = bitmap.width;
    int height = bitmap.height;

    std::vector<u8*> row_pointer_array(height);
    for (int y = 0; y < height; ++y)
    {
        row_pointer_array[y] = bitmap.address(0, y);
    }

    u8** row_pointers = row_pointer_array.data();

    FILE *fp = fopen(filename, "wb");
    if(!fp)
        abort();

    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png)
        abort();

    png_infop info = png_create_info_struct(png);
    if (!info) abort();

    if (setjmp(png_jmpbuf(png)))
        abort();

    png_init_io(png, fp);

    // Output is 8bit depth, RGBA format.
    png_set_IHDR(
        png,
        info,
        width, height,
        8,
        PNG_COLOR_TYPE_RGBA,
        PNG_INTERLACE_NONE,
        PNG_COMPRESSION_TYPE_DEFAULT,
        PNG_FILTER_TYPE_DEFAULT
    );
    png_write_info(png, info);

    // To remove the alpha channel for PNG_COLOR_TYPE_RGB format,
    // Use png_set_filler().
    //png_set_filler(png, 0, PNG_FILLER_AFTER);

    png_write_image(png, row_pointers);
    png_write_end(png, NULL);

    fclose(fp);

    png_destroy_write_struct(&png, &info);

    return getFileSize(filename);
}

#endif

// ----------------------------------------------------------------------
// lodepng
// ----------------------------------------------------------------------

#if defined ENABLE_LODEPNG

#include "lodepng/lodepng.h"

void load_lodepng(Memory memory)
{
    u32 width, height;
    u8* image;
    int error = lodepng_decode32(&image, &width, &height, memory.address, memory.size);
    MANGO_UNREFERENCED(error); // NOTE: ignored in benchmarking situation
    free(image);
}

size_t save_lodepng(const Bitmap& bitmap)
{
    if (!g_option_save)
    {
        return 0;
    }

    const char* filename = "output-lodepng.png";

    LodePNGEncoderSettings settings;
    settings.filter_strategy = LFS_ZERO;
    lodepng_encoder_settings_init(&settings);

    lodepng_encode32_file(filename, bitmap.image, bitmap.width, bitmap.height);
    return getFileSize(filename);
}

#endif

// ----------------------------------------------------------------------
// stb
// ----------------------------------------------------------------------

#if defined(ENABLE_STB)

#define STB_IMAGE_IMPLEMENTATION
#include "../jpeg_benchmark/stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../jpeg_benchmark/stb_image_write.h"

void load_stb(Memory memory)
{
    int width, height, bpp;
    u8* image = stbi_load_from_memory(memory.address, int(memory.size), &width, &height, &bpp, 4);
    free(image);
}

size_t save_stb(const Bitmap& bitmap)
{
    if (!g_option_save)
    {
        return 0;
    }

    const char* filename = "output-stb.png";
    stbi_write_png(filename, bitmap.width, bitmap.height, 4, bitmap.image, bitmap.width * 4);
    return getFileSize(filename);
}

#endif

// ----------------------------------------------------------------------
// spng
// ----------------------------------------------------------------------

// https://libspng.org/

#if defined(ENABLE_SPNG)

#include "spng/spng.h"

struct read_fn_state
{
    unsigned char *data;
    size_t bytes_left;
};

int read_fn(struct spng_ctx *ctx, void *user, void *data, size_t n)
{
    struct read_fn_state *state = (struct read_fn_state *) user;
    if(n > state->bytes_left) return SPNG_IO_EOF;

    unsigned char *dst = (u8*)data;
    unsigned char *src = state->data;

    memcpy(dst, src, n);

    state->bytes_left -= n;
    state->data += n;

    return 0;
}

unsigned char *getimage_libspng(unsigned char *buf, size_t size, size_t *out_size, int fmt, int flags, struct spng_ihdr *info)
{
    int r;
    size_t siz;
    unsigned char *out = NULL;
    struct spng_ihdr ihdr;

    spng_ctx *ctx = spng_ctx_new(0);

    if(ctx==NULL)
    {
        printLine("spng_ctx_new() failed");
        return NULL;
    }

    spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE);

    r = spng_set_png_buffer(ctx, buf, size);

    if(r)
    {
        printLine("spng_set_png_buffer() error: {}", spng_strerror(r));
        goto err;
    }

    r = spng_get_ihdr(ctx, &ihdr);

    if(r)
    {
        printLine("spng_get_ihdr() error: {}", spng_strerror(r));
        goto err;
    }

    memcpy(info, &ihdr, sizeof(struct spng_ihdr));

    r = spng_decoded_image_size(ctx, fmt, &siz);
    if(r) goto err;

    *out_size = siz;

    out = (unsigned char*)malloc(siz);
    if(out==NULL) goto err;

    r = spng_decode_image(ctx, out, siz,  fmt, flags);

    if(r)
    {
        printLine("spng_decode_image() error: {}", spng_strerror(r));
        goto err;
    }

    spng_ctx_free(ctx);

goto skip_err;

err:
    spng_ctx_free(ctx);
    if(out !=NULL) free(out);
    return NULL;

skip_err:

    return out;
}

void load_spng(Memory memory)
{
    struct spng_ihdr ihdr;
    size_t img_spng_size;
    u8* image = getimage_libspng(memory.address, memory.size, &img_spng_size, SPNG_FMT_RGBA8, 0, &ihdr);
    free(image);
}

size_t save_spng(const Bitmap& bitmap)
{
    if (!g_option_save)
    {
        return 0;
    }

    const char* filename = "output-spng.png";

    struct spng_ihdr ihdr;

    ihdr.width = bitmap.width;
    ihdr.height = bitmap.height;
    ihdr.bit_depth = 8;
    ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR_ALPHA;
    ihdr.compression_method = 0;
    ihdr.filter_method = SPNG_DISABLE_FILTERING;
    ihdr.interlace_method = SPNG_INTERLACE_NONE;

    unsigned char *image = bitmap.image;
    size_t image_size = bitmap.width * bitmap.height * 4;

    spng_ctx *enc = spng_ctx_new(SPNG_CTX_ENCODER);

    spng_set_option(enc, SPNG_ENCODE_TO_BUFFER, 1);
    spng_set_option(enc, SPNG_FILTER_CHOICE, SPNG_FILTER_CHOICE_UP); // same as fpng uses
    spng_set_option(enc, SPNG_IMG_COMPRESSION_LEVEL, 3);

    spng_set_ihdr(enc, &ihdr);
    int r = spng_encode_image(enc, image, image_size, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if(r)
    {
        printLine("spng_encode_image() error: {}", spng_strerror(r));
        spng_ctx_free(enc);
        return 0;
    }

    size_t png_size;
    void *png_buf = NULL;

    png_buf = spng_get_png_buffer(enc, &png_size, &r);
    if(png_buf == NULL)
    {
        printLine("spng_get_png_buffer() error: {}", spng_strerror(r));
    }

    {
        OutputFileStream file(filename);
        file.write(png_buf, png_size);
    }

    free(png_buf);
    spng_ctx_free(enc);

    return getFileSize(filename);
}

#endif

// ----------------------------------------------------------------------
// Blend2D
// ----------------------------------------------------------------------

#if defined(ENABLE_BLEND2D)

#include <blend2d.h>

void load_blend2d(Memory memory)
{
    BLImage img;
    BLResult result = img.readFromData(memory.address, memory.size);
    if (result != BL_SUCCESS)
    {
    }
}

#endif

// ----------------------------------------------------------------------
// FPNG
// ----------------------------------------------------------------------

#if defined(ENABLE_FPNG)

#include "fpng/fpng.h"

#if 0
// NOTE: disabled as can only decode fpng encoded files

void load_fpng(Memory memory)
{
    u32 width;
    u32 height;
    u32 channels;
    std::vector<u8> data;
    int x = fpng::fpng_decode_memory(memory.address, memory.size, data, width, height, channels, 4);

    const char* error = nullptr;
    switch (x)
    {
        case fpng::FPNG_DECODE_SUCCESS:
            break;
        case fpng::FPNG_DECODE_NOT_FPNG:
            error = "FPNG_DECODE_NOT_FPNG";
            break;
        case fpng::FPNG_DECODE_INVALID_ARG:
            error = "FPNG_DECODE_INVALID_ARG";
            break;
        case fpng::FPNG_DECODE_FAILED_NOT_PNG:
            error = "FPNG_DECODE_FAILED_NOT_PNG";
            break;
        case fpng::FPNG_DECODE_FAILED_HEADER_CRC32:
            error = "FPNG_DECODE_FAILED_HEADER_CRC32";
            break;
        case fpng::FPNG_DECODE_FAILED_INVALID_DIMENSIONS:
            error = "FPNG_DECODE_FAILED_INVALID_DIMENSIONS";
            break;
        case fpng::FPNG_DECODE_FAILED_DIMENSIONS_TOO_LARGE:
            error = "FPNG_DECODE_FAILED_DIMENSIONS_TOO_LARGE";
            break;
        case fpng::FPNG_DECODE_FAILED_CHUNK_PARSING:
            error = "FPNG_DECODE_FAILED_CHUNK_PARSING";
            break;
        case fpng::FPNG_DECODE_FAILED_INVALID_IDAT:
            error = "FPNG_DECODE_FAILED_INVALID_IDAT";
            break;
    }

    if (error)
    {
        printLine(error);
    }
}

#endif // 0

size_t save_fpng(const Bitmap& bitmap)
{
    if (!g_option_save)
    {
        return 0;
    }

    const char* filename = "output-fpng.png";
    fpng::fpng_encode_image_to_file(filename, bitmap.image, bitmap.width, bitmap.height, 4, false);
    return getFileSize(filename);
}

#endif

// ----------------------------------------------------------------------
// fpnge
// ----------------------------------------------------------------------

#if defined(ENABLE_FPNGE)

size_t save_fpnge(const Bitmap& bitmap)
{
    if (!g_option_save)
    {
        return 0;
    }

    const char* filename = "output-fpnge.png";

    u8* output = nullptr;
    size_t size = FPNGEEncode(1, 4, bitmap.image, bitmap.width, bitmap.stride, bitmap.height, &output);

    OutputFileStream file(filename);
    file.write(output, size);
    free(output);

    return size;
}

#endif

// ----------------------------------------------------------------------
// wuffs
// ----------------------------------------------------------------------

#if defined(ENABLE_WUFFS)

#define WUFFS_IMPLEMENTATION

#define WUFFS_CONFIG__MODULES
#define WUFFS_CONFIG__MODULE__ADLER32
#define WUFFS_CONFIG__MODULE__AUX__BASE
#define WUFFS_CONFIG__MODULE__AUX__IMAGE
#define WUFFS_CONFIG__MODULE__BASE
#define WUFFS_CONFIG__MODULE__CRC32
#define WUFFS_CONFIG__MODULE__DEFLATE
#define WUFFS_CONFIG__MODULE__PNG
#define WUFFS_CONFIG__MODULE__ZLIB

#include "wuffs/wuffs-v0.4.c"

class WuffsCallbacks : public wuffs_aux::DecodeImageCallbacks
{
public:
    Buffer buffer;
    Surface surface;

    WuffsCallbacks()
    {
    }

    ~WuffsCallbacks()
    {
    }

private:
    wuffs_base__pixel_format SelectPixfmt(const wuffs_base__image_config& image_config) override
    {
        return wuffs_base__make_pixel_format(WUFFS_BASE__PIXEL_FORMAT__BGRA_NONPREMUL);
    }

    AllocPixbufResult AllocPixbuf(const wuffs_base__image_config& image_config, bool allow_uninitialized_memory) override
    {
        u32 width = image_config.pixcfg.width();
        u32 height = image_config.pixcfg.height();
        buffer.resize(width * height * 4);

        surface = Surface(width, height, Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8), width * 4, buffer);

        wuffs_base__pixel_buffer pixbuf;
        wuffs_base__status status = pixbuf.set_interleaved(
            &image_config.pixcfg,
            wuffs_base__make_table_u8(buffer, surface.stride, surface.height, surface.stride),
            wuffs_base__empty_slice_u8());
        if (!status.is_ok())
        {
            return AllocPixbufResult(status.message());
        }
        return AllocPixbufResult(wuffs_aux::MemOwner(NULL, &free), pixbuf);
    }
};

void load_wuffs(Memory memory)
{
    wuffs_aux::sync_io::MemoryInput input(memory.address, memory.size);
    WuffsCallbacks cb;

    wuffs_aux::DecodeImageResult res = wuffs_aux::DecodeImage(cb, input);
    if (!res.error_message.empty())
    {
        printLine(res.error_message);
    }
}

#endif

// ----------------------------------------------------------------------
// mango
// ----------------------------------------------------------------------

#if defined(ENABLE_MANGO)

void load_mango(Memory memory)
{
    ImageDecoder decoder(memory, ".png");

    ImageHeader header = decoder.header();
    Bitmap bitmap(header.width, header.height, header.format);

    ImageDecodeOptions options;
    options.multithread = g_option_multithread;

    std::unique_ptr<filesystem::OutputFileStream> output;

    if (g_option_tracing)
    {
        output = std::make_unique<filesystem::OutputFileStream>("result.trace");
        startTrace(output.get());
    }

    decoder.decode(bitmap, options);

    if (g_option_tracing)
    {
        stopTrace();
    }
}

size_t save_mango(const Bitmap& bitmap)
{
    if (!g_option_save)
    {
        return 0;
    }

    const char* filename = "output-mango.png";

    ImageEncodeOptions options;
    options.compression = g_option_compression;
    bitmap.save(filename, options);

    return getFileSize(filename);
}

#endif

// ----------------------------------------------------------------------
// test_file
// ----------------------------------------------------------------------

void test_file(const std::string& filename)
{
    Bitmap bitmap(filename, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));

    File file(filename);
    Buffer buffer(file);

    printLine("image: {} x {} ({} KB)", bitmap.width, bitmap.height, file.size() / 1024);
    printLine("---------------------------------------------------");
    printLine("          decode(ms)  encode(ms)   size(KB)        ");
    printLine("---------------------------------------------------");

    if (!g_option_mango_only)
    {

#if defined ENABLE_LIBPNG
    test("libpng:  ", load_libpng, save_libpng, buffer, bitmap);
#endif

#if defined ENABLE_LODEPNG
    test("lodepng: ", load_lodepng, save_lodepng, buffer, bitmap);
#endif

#if defined(ENABLE_STB)
    test("stb:     ", load_stb, save_stb, buffer, bitmap);
#endif

#if defined(ENABLE_SPNG)
    test("spng:    ", load_spng, save_spng, buffer, bitmap);
#endif

#if defined(ENABLE_BLEND2D)
    test("blend2d: ", load_blend2d, save_none, buffer, bitmap);
#endif

#if defined(ENABLE_FPNG)
    test("fpng:    ", load_none, save_fpng, buffer, bitmap);
#endif

#if defined(ENABLE_FPNGE)
    test("fpnge:   ", load_none, save_fpnge, buffer, bitmap);
#endif

#if defined(ENABLE_WUFFS)
    test("wuffs:   ", load_wuffs, save_none, buffer, bitmap);
#endif

    } // !g_option_mango_only

#if defined(ENABLE_MANGO)
    auto print_mango_row = [](const char* name, u64 load_us, u64 save_us, size_t bytes)
    {
        std::string msg = name;
        msg += fmt::format("  {:7}.{} ", load_us / 1000, (load_us / 100) % 10);
        if (g_option_save)
            msg += fmt::format("  {:7}.{} ", save_us / 1000, (save_us / 100) % 10);
        else
            msg += "        N/A ";
        msg += fmt::format("  {:8}", bytes / 1024);
        printLine(msg);
    };

    const int run_count = std::max(1, g_option_count);
    u64 load_total = 0;
    u64 save_total = 0;
    u64 load_lowest = ~0ull;
    u64 save_lowest = ~0ull;
    size_t size = 0;

    for (int i = 0; i < run_count; ++i)
    {
        u64 time0 = Time::us();
        load_mango(buffer);
        u64 time1 = Time::us();
        size = save_mango(bitmap);
        u64 time2 = Time::us();

        const u64 load = time1 - time0;
        const u64 save = time2 - time1;
        load_total += load;
        save_total += save;
        load_lowest = std::min(load_lowest, load);
        save_lowest = std::min(save_lowest, save);

        print_mango_row(i == 0 ? "mango:   " : "         ", load, save, size);
    }

    if (run_count > 1)
    {
        printLine("---------------------------------------------------");
        print_mango_row("average: ", load_total / u64(run_count), save_total / u64(run_count), size);
        print_mango_row("lowest : ", load_lowest, save_lowest, size);
        printLine("---------------------------------------------------");
    }
#endif
}

// ----------------------------------------------------------------------
// test_folder
// ----------------------------------------------------------------------

bool isImageFormatPNG(const FileInfo& node)
{
    std::string ext = mango::toLower(filesystem::getExtension(node.name));
    return !node.isDirectory() && (ext == ".png");
}

void scan(const Path& path, FileIndex& index)
{
    for (auto node : path)
    {
        if (node.isDirectory() && !node.isContainer())
        {
            Path child(path, node.name);
            scan(child, index);
        }
        else
        {
            if (isImageFormatPNG(node))
            {
                FileInfo info;

                info.size = node.size;
                info.flags = node.flags;
                info.name = path.pathname() + node.name;

                index.files.push_back(info);
            }
        }
    }
}

using DecodeFunction = void (*)(Memory);

struct TestCodec
{
    DecodeFunction decode;
    const char* name;
    u64 time = 0;
};

void test_folder(Path& path)
{
    FileIndex index;
    scan(path, index);

    std::vector<TestCodec> codecs;

    if (!g_option_mango_only)
    {
#if defined ENABLE_LIBPNG
        codecs.push_back({ load_libpng, "libpng" });
#endif
#if defined ENABLE_LODEPNG
        codecs.push_back({ load_lodepng, "lodepng" });
#endif
#if defined(ENABLE_STB)
        codecs.push_back({ load_stb, "stb" });
#endif
#if defined(ENABLE_SPNG)
        codecs.push_back({ load_spng, "spng" });
#endif
#if defined(ENABLE_BLEND2D)
        codecs.push_back({ load_blend2d, "blend2d" });
#endif
#if defined(ENABLE_WUFFS)
        codecs.push_back({ load_wuffs, "wuffs" });
#endif
    }

#if defined(ENABLE_MANGO)
    codecs.push_back({ load_mango, "mango" });
#endif

    printLine("Decoding {} images.", index.size());

    u64 samples = 0;

    for (auto node : index)
    {
        InputFileStream file(node.name);
        Buffer buffer(file);

        ImageDecoder decoder(buffer, node.name);
        ImageHeader header = decoder.header();

        samples += header.width * header.height;

        for (auto& codec : codecs)
        {
            u64 time0 = Time::ms();

            codec.decode(buffer);

            u64 time1 = Time::ms();
            codec.time += (time1 - time0);
        }

        print(".");
        fflush(stdout);
    }

    printLine("");
    printLine("");
    printLine("---------------------------------------------");
    printLine("decoder      time(s)       MP/s              ");
    printLine("---------------------------------------------");

    for (const auto& codec : codecs)
    {
        double time = codec.time / 1000.0;
        double mps = codec.time ? samples / 1000.0 / codec.time : 0;
        printLine("{:<8} {:>10.3f}    {:>8.1f}", codec.name, time, mps);
    }
}

// ----------------------------------------------------------------------
// main()
// ----------------------------------------------------------------------

namespace
{

    void configureParser(const CommandLine& commands)
    {
        commands.usage("[options] <file.png | folder/>");

        commands.flag("--nomt", "disable multi-threaded codec",
            []()
            {
                g_option_multithread = false;
            });

        commands.optionInt("--compression", "Mango PNG level (libdeflate 0..12, zlib 0..9, fpng fixed)",
            [](int value)
            {
                g_option_compression = value;
            });

        commands.flag("--debug", "enable debug output",
            []()
            {
                printEnable(Print::Debug, true);
            });

        commands.flag("--trace", "enable tracing",
            []()
            {
                g_option_tracing = true;
            });

        commands.flag("--save", "disable save testing",
            []()
            {
                g_option_save = false;
            });

        commands.flag("--mango", "benchmark mango codec only",
            []()
            {
                g_option_mango_only = true;
            });

        commands.optionInt("--count", "total mango benchmark runs (minimum 1)",
            [](int value)
            {
                g_option_count = value;
            });
    }

} // namespace

int main(int argc, const char* argv[])
{
    CommandLine commands(argc, argv);
    configureParser(commands);

    if (argc < 2)
    {
        commands.printHelp();
        return 1;
    }

    if (!commands.parse())
    {
        return 1;
    }

    const auto& positionals = commands.positionals();
    if (positionals.empty())
    {
        printLine("Missing file or folder.");
        return 1;
    }

    printLine(getSystemInfo());

    std::string filename = std::string(positionals.front());
    if (filename.empty())
    {
        return 1;
    }

    // high-tech logic to determine which test to run
    if (filename.back() == '/')
    {
        Path path(filename);
        test_folder(path);
    }
    else
    {
        test_file(filename);
    }
}
