/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/mango.hpp>
#include <algorithm>
#include <atomic>

using namespace mango;
using namespace mango::filesystem;
using namespace mango::image;

namespace
{

    struct ImageEncoderArgs
    {
        ImageEncodeOptions options;
        std::string output_filename;
        std::string request_format;
        std::vector<std::string> filenames;

        bool luminance = false;
        bool linear = false;
        bool lossless = false;

        bool list_encoders = false;
        std::string probe_extension;

        int width = 0;
        int height = 0;
        int reduce = 0;
        int quantize_colors = 0;
        bool dither = false;

        std::string error;
    };

    std::string normalizeFormatExtension(std::string_view value)
    {
        if (value.empty())
        {
            return {};
        }

        std::string extension(value);
        if (extension.front() != '.')
        {
            extension.insert(extension.begin(), '.');
        }

        return toLower(extension);
    }

    bool hasWildcard(std::string_view value)
    {
        return value.find_first_of("*?") != std::string_view::npos;
    }

    void addInputFilename(ImageEncoderArgs& args, std::string_view token)
    {
        if (!hasWildcard(token))
        {
            if (isImageDecoder(std::string(token)))
            {
                args.filenames.emplace_back(token);
            }
            return;
        }

        // Windows (and some shells) do not expand globs into argv; do it here.
        std::string directory(getPath(token));
        if (directory.empty())
        {
            directory = "./";
        }

        Path path(directory);
        const FileIndex& index = path;
        auto filenames = index.matchFilenames(removePath(token));

        size_t matches = 0;

        for (const std::string& name : filenames)
        {
            if (!isImageDecoder(name))
            {
                continue;
            }

            args.filenames.emplace_back(directory + name);
            ++matches;
        }

        if (!matches)
        {
            printLine("No files matched: \"{}\"", token);
        }
    }

    const char* yesNo(bool value)
    {
        return value ? "yes" : "no";
    }

    void printEncodeCapabilities(const std::string& extension)
    {
        const ImageEncodeCapabilities caps = getImageEncodeCapabilities(extension);

        printLine("extension: {}", extension);
        printLine("  encoder: {}", yesNo(caps.encoder));

        if (!caps.encoder)
            return;

        printLine("  indexed: {}", yesNo(caps.indexed()));
        printLine("  indexed_auto_quantize: {}", yesNo(caps.indexedAutoQuantize()));
        printLine("  float: {}", yesNo(caps.floatFormat()));
        printLine("  unorm16: {}", yesNo(caps.unorm16()));
        printLine("  luminance: {}", yesNo(caps.luminance()));
        printLine("  alpha: {}", yesNo(caps.alpha()));
        printLine("  linear: {}", yesNo(caps.linear()));
        printLine("  lossless: {}", yesNo(caps.lossless()));
        printLine("  lossy: {}", yesNo(caps.lossy()));
    }

    void listEncoders()
    {
        std::vector<std::string> extensions = listImageEncoderExtensions();
        std::sort(extensions.begin(), extensions.end());

        printLine("{:<8}  {:^3} {:^3} {:^3} {:^3} {:^3} {:^3} {:^3} {:^3} {:^3}",
            "ext", "idx", "aut", "flt", "u16", "lum", "alp", "lin", "ls", "lsy");
        printLine("{:-<8}  {:-^3} {:-^3} {:-^3} {:-^3} {:-^3} {:-^3} {:-^3} {:-^3} {:-^3}",
            "", "", "", "", "", "", "", "", "", "");

        for (const std::string& extension : extensions)
        {
            const ImageEncodeCapabilities caps = getImageEncodeCapabilities(extension);
            printLine("{:<8}  {:^3} {:^3} {:^3} {:^3} {:^3} {:^3} {:^3} {:^3} {:^3}",
                extension,
                yesNo(caps.indexed()),
                yesNo(caps.indexedAutoQuantize()),
                yesNo(caps.floatFormat()),
                yesNo(caps.unorm16()),
                yesNo(caps.luminance()),
                yesNo(caps.alpha()),
                yesNo(caps.linear()),
                yesNo(caps.lossless()),
                yesNo(caps.lossy()));
        }
    }

    void configureParser(const CommandLine& commands, ImageEncoderArgs& args)
    {
        args.options.compression = 8;

        commands.usage("[options] <inputs...>");

        commands.option("--format", "output format (png, .png, ...)",
            [&](std::string_view value)
            {
                const std::string extension = normalizeFormatExtension(value);

                if (!isImageEncoder(extension))
                {
                    args.error = fmt::format("Unsupported output format: {}", value);
                    return;
                }

                printLine("Active output format: {}", extension);
                args.request_format = extension;
            });

        commands.option("--output", "output filename (single input only)",
            [&](std::string_view value)
            {
                args.output_filename = value;
            });

        commands.option2D("--size", "resize to exact dimensions (e.g. 600x400)",
            [&](int width, int height)
            {
                if (!isValidImageDecodeDimensions(width, height))
                    args.error = "Requested --size exceeds Mango's image dimensions.";
                args.width = width;
                args.height = height;
            });

        commands.optionInt("--reduce", "divide each dimension by N (1 = unchanged, 2 = half)",
            [&](int value)
            {
                if (value < 1)
                    args.error = "Expected --reduce to be a positive integer.";
                args.reduce = value;
            });

        commands.optionInt("--compression", "PNG libdeflate 0..12, zlib 0..9, fpng fixed; JXL 1..10, WP2 0..6",
            [&](int value)
            {
                args.options.compression = value;
            });

        commands.optionInt("--quality", "quality level 0..100 (jpg, png quantize, ...)",
            [&](int value)
            {
                if (value < 0 || value > 100)
                {
                    args.error = fmt::format("Invalid --quality {} (use 0..100)", value);
                    return;
                }
                args.options.quality = value / 100.0f;
            });

        commands.option("--subsampling", "JPEG MCU size: 8x8, 16x8, 8x16, 16x16 (default 8x8)",
            [&](std::string_view value)
            {
                if (value == "8x8")
                    args.options.subsampling = SubSampling::MCU_8x8;
                else if (value == "16x8")
                    args.options.subsampling = SubSampling::MCU_16x8;
                else if (value == "8x16")
                    args.options.subsampling = SubSampling::MCU_8x16;
                else if (value == "16x16")
                    args.options.subsampling = SubSampling::MCU_16x16;
                else
                    args.error = fmt::format("Invalid --subsampling \"{}\" (use 8x8, 16x8, 8x16, or 16x16)", value);
            });

        commands.option2D("--astc", "ASTC block size (e.g. 4x4)",
            [&](int width, int height)
            {
                args.options.astc_block_width = width;
                args.options.astc_block_height = height;
            });

        commands.flag("--luminance", "encode as luminance",
            [&]()
            {
                args.luminance = true;
            });

        commands.flag("--lossless", "lossless encoding",
            [&]()
            {
                args.lossless = true;
            });

        commands.flag("--linear", "treat input as sRGB and convert to linear",
            [&]()
            {
                args.linear = true;
            });

        auto palette = [&](int value)
        {
            if (value < 1 || value > 256)
                args.error = "Expected a palette size of 1..256 colors.";
            args.quantize_colors = value;
        };

        commands.optionInt("--palette", "reduce to 1..256 colors before encoding", palette);
        commands.optionInt("--quantize", "alias for --palette", palette);

        auto dither = [&](bool enabled)
        {
            args.dither = enabled;
        };

        commands.optionBool("--dither", "Floyd-Steinberg dithering with --palette (default off)", dither);
        commands.optionBool("--dithering", "alias for --dither", dither);

        commands.flag("--info", "enable decoder/encoder diagnostic output",
            [&]()
            {
                printEnable(Print::Debug, true);
            });

        commands.flag("--list-encoders", "list registered output formats and encode capabilities",
            [&]()
            {
                args.list_encoders = true;
            });

        commands.option("--probe", "print encode capabilities for a format (e.g. png or .png)",
            [&](std::string_view value)
            {
                args.probe_extension = normalizeFormatExtension(value);
            });

        commands.positional([&](std::string_view token)
        {
            addInputFilename(args, token);
        });
    }

    ImageEncodeStatus saveWithQuantize(Bitmap& bitmap, const std::string& output, const ImageEncoderArgs& args,
        int colors, const ImageEncodeCapabilities& caps)
    {
        ImageEncodeOptions encode_options = args.options;
        encode_options.lossless = args.lossless;

        const std::string extension = normalizeFormatExtension(getExtension(output));

        if (colors > 0)
        {
            const bool dither = args.dither;
            encode_options.dithering = dither;

            IndexedEncodeTarget target;
            auto indexed = quantizeToIndexedBitmap(
                bitmap, colors, dither, encode_options.quality, extension, &target);

            if (caps.indexed() || caps.indexedAutoQuantize())
            {
                printLine("  quantize: {} colors -> table {} ({}-bit indices), dithering: {}",
                    target.color_count, target.table_size, target.index_bit_depth,
                    dither ? "on" : "off");

                return indexed->save(output, encode_options);
            }

            // Apply the same color reduction to truecolor output (e.g. JPEG).
            printLine("  quantize: {} colors -> RGB, dithering: {}", colors, dither ? "on" : "off");
            const Format rgba(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
            Bitmap expanded(*indexed, rgba);
            encode_options.dithering = false;
            return expanded.save(output, encode_options);
        }

        encode_options.dithering = args.dither;

        return bitmap.save(output, encode_options);
    }

    bool runEncoder(const ImageEncoderArgs& args)
    {
        std::atomic<bool> success = true;
        ConcurrentQueue q;

        for (const auto& filename : args.filenames)
        {
            std::string output(removePath(filename));

            if (!args.output_filename.empty() && args.filenames.size() == 1)
            {
                output = args.output_filename;
            }
            else if (!args.request_format.empty())
            {
                output = std::string(removeExtension(output)) + args.request_format;
            }

            const auto extension = normalizeFormatExtension(getExtension(output));
            const auto caps = getImageEncodeCapabilities(extension);
            printLine("Processing: \"{}\" --> \"{}\"", filename, output);

            q.enqueue([&args, &success, filename, output, caps]
            {
                auto bitmap = std::make_unique<Bitmap>(filename);
                if (!bitmap->image)
                {
                    success = false;
                    return;
                }

                const int divisor = std::max(1, args.reduce);
                const int width = args.width ? args.width : std::max(1, bitmap->width / divisor);
                const int height = args.height ? args.height : std::max(1, bitmap->height / divisor);
                int colors = args.quantize_colors;

                if (width != bitmap->width || height != bitmap->height)
                {
                    // Filter resolved colors. Palette indices have no spatial meaning.
                    if (!colors && bitmap->palette && !args.luminance)
                    {
                        const Palette& palette = *bitmap->palette;
                        // The RGB quantizer would discard palette transparency.
                        if ((caps.indexed() || caps.indexedAutoQuantize()) &&
                            std::all_of(palette.color, palette.color + palette.size, [](Color c) { return c.a == 255; }))
                        {
                            colors = int(palette.size);
                        }
                    }

                    Format format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
                    format.flags |= bitmap->format.flags & Format::MASK;
                    TemporaryBitmap source(*bitmap, format);
                    auto resized = std::make_unique<Bitmap>(width, height, format);
                    u32_bicubic_blit(*resized, source, 0, 0, float(source.width), float(source.height));
                    printLine("  resize: {}x{} -> {}x{}", source.width, source.height, width, height);
                    bitmap = std::move(resized);
                }

                if (args.luminance)
                {
                    bitmap = std::make_unique<LuminanceBitmap>(*bitmap, false, args.linear);
                }
                else if (args.linear && !bitmap->format.isLinear())
                {
                    srgbToLinear(*bitmap);
                }

                ImageEncodeStatus status = saveWithQuantize(*bitmap, output, args, colors, caps);

                if (!status)
                {
                    success = false;
                    fmt::print(stderr, "Failed to write {}: {}\n", output, status.info);
                }
            });
        }

        q.wait();
        return success;
    }

} // namespace

int main(int argc, const char* argv[])
{
    CommandLine commands(argc, argv);
    ImageEncoderArgs args;

    configureParser(commands, args);

    if (argc < 2)
    {
        commands.printHelp();
        return 0;
    }

    if (!commands.parse())
    {
        return 1;
    }

    if (!args.error.empty())
    {
        printLine("{}", args.error);
        return 1;
    }

    if (args.list_encoders)
    {
        listEncoders();
        return 0;
    }

    if (!args.probe_extension.empty())
    {
        printEncodeCapabilities(args.probe_extension);
        return 0;
    }

    if (args.width && args.reduce)
    {
        printLine("Choose either --size or --reduce.");
        return 1;
    }

    if (args.dither && !args.quantize_colors)
    {
        printLine("--dither requires --palette or --quantize.");
        return 1;
    }

    return runEncoder(args) ? 0 : 1;
}
