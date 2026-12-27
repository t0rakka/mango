/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#define MANGO_IMPLEMENT_MAIN
#include <mango/mango.hpp>
#include <mango/vulkan/framebuffer.hpp>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <vector>

using namespace mango;
using namespace mango::image;
using namespace mango::vulkan;

namespace
{
    constexpr int counts[] = { 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256 };

    int stepColors(int count, bool increase)
    {
        if (increase)
        {
            auto next = std::upper_bound(std::begin(counts), std::end(counts), count);
            return next == std::end(counts) ? count : *next;
        }
        auto current = std::lower_bound(std::begin(counts), std::end(counts), count);
        return current == std::begin(counts) ? count : *--current;
    }

    void drawPalette(const Surface& dest, const Palette& palette)
    {
        // Wrap large palettes into rows and keep the bottom strip compact.
        const int count = int(palette.size);
        const int columns = std::min(count, std::max(16, dest.width / 32));
        const int rows = (count + columns - 1) / columns;
        const int height = std::min(dest.height, std::max(rows, std::min(dest.height / 5, rows * 48)));
        const int top = dest.height - height;
        for (int y = top; y < dest.height; ++y)
        {
            Color* scan = dest.address<Color>(0, y);
            const int first = (y - top) * rows / height * columns;
            const int n = std::min(columns, count - first);
            for (int i = 0; i < n; ++i)
                std::fill(scan + i * dest.width / n, scan + (i + 1) * dest.width / n, palette[first + i]);
        }
    }

    void savePoster(const Surface& image, const std::string& filename, bool dithered)
    {
        try
        {
            const auto stem = filesystem::removeExtension(filesystem::removePath(filename));
            const auto base = fmt::format("{}-{}c{}", stem, image.palette->size, dithered ? "-dither" : "");
            std::string path = base + ".png";
            for (int i = 2; std::filesystem::exists(std::u8string(path.begin(), path.end())); ++i)
                path = fmt::format("{}-{}.png", base, i);
            const auto status = image.save(path);
            if (status)
                printLine("Saved {}", path);
            else
                printLine("PNG export failed. {}", status.info);
        }
        catch (const std::exception& error)
        {
            printLine("PNG export failed. {}", error.what());
        }
    }

    class QuantizeWindow : public VulkanFramebuffer
    {
        const std::string& m_filename;
        const Surface& m_source;
        const ColorQuantizer& m_trainer;
        QuantizeOptions m_options;
        Bitmap& m_indexed;
        std::unique_ptr<Bitmap> m_other;
        bool m_indexedDither;
        bool m_once;
        bool m_original = false;
        bool m_paletteVisible = false;
        bool m_dirty = true;

        const Surface& current()
        {
            if (int(m_indexed.palette->size) != m_options.colors)
            {
                const auto status = m_trainer.mapReduced(m_indexed, m_source, m_options.colors,
                    m_options.dithering, m_options.multithread);
                if (!status)
                    MANGO_EXCEPTION("{}", status.info);
                m_indexedDither = m_options.dithering;
                m_other.reset();
                printLine("{} colors | selection {:.3f} ms | mapping {:.3f} ms",
                    m_options.colors, status.selection_ms, status.mapping_ms);
            }
            if (m_options.dithering == m_indexedDither)
                return m_indexed;
            if (!m_other)
            {
                m_other = std::make_unique<Bitmap>(m_source.width, m_source.height, IndexedFormat(8));
                ColorQuantizer mapper(*m_indexed.palette);
                const auto status = mapper.map(*m_other, m_source, m_options.dithering, m_options.multithread);
                if (!status)
                    MANGO_EXCEPTION("{}", status.info);
                printLine("{} colors | mapping {:.3f} ms", m_options.colors, status.mapping_ms);
            }
            return *m_other;
        }

    public:
        QuantizeWindow(VulkanContext& context, const std::string& filename, const Surface& source,
                       const ColorQuantizer& trainer, QuantizeOptions options, Bitmap& image,
                       std::unique_ptr<Bitmap> other, bool once)
            : VulkanFramebuffer(context, source.width, source.height, RGBA_DIRECT)
            , m_filename(filename)
            , m_source(source)
            , m_trainer(trainer)
            , m_options(options)
            , m_indexed(image)
            , m_other(std::move(other))
            , m_indexedDither(options.dithering)
            , m_once(once)
        {
        }

        void onKeyPress(Keycode key, u32) override
        {
            switch (key)
            {
                case KEYCODE_ESC: requestQuit(); return;
                case KEYCODE_F: toggleFullscreen(); return;
                case KEYCODE_S: savePoster(current(), m_filename, m_options.dithering); return;
                case KEYCODE_SPACE: m_original = !m_original; break;
                case KEYCODE_P: m_paletteVisible = !m_paletteVisible; break;
                case KEYCODE_D:
                    m_options.dithering = !m_options.dithering;
                    m_original = false;
                    break;
                case KEYCODE_LEFT:
                case KEYCODE_RIGHT:
                    m_options.colors = stepColors(m_options.colors, key == KEYCODE_RIGHT);
                    m_original = false;
                    break;
                default: return;
            }
            m_dirty = true;
            requestFrameIn(0);
        }

        void onFrame(const FrameInfo&) override
        {
            if (m_dirty)
            {
                const Surface& indexed = current();
                setTitle(fmt::format("Quantize | {} colors | {} | Left/Right colors   D dither   P palette   Space original   S save",
                    m_options.colors, m_original ? "Original" : m_options.dithering ? "Floyd-Steinberg" : "No dithering"));
                // One RGBA framebuffer can show the full original and the indexed preview.
                Surface dest = lock();
                dest.blit(0, 0, m_original ? m_source : indexed);
                if (m_paletteVisible)
                    drawPalette(dest, *indexed.palette);
                unlock();
                m_dirty = false;
            }
            present(FILTER_NEAREST);
            if (m_once)
                requestQuit();
        }
    };

}

int mangoMain(const mango::CommandLine& commands)
try
{
    QuantizeOptions options;
    bool benchmark = false;
    bool compare = false;
    bool validate = false;
    bool once = false;
    commands.usage("[options] <image>");
    commands.requirePositional("image");
    commands.optionInt("--colors", "palette size, 1..256 (default 256)", [&](int n) { options.colors = n; });
    commands.optionFloat("--quality", "training quality, 0..1 (default 0.9)", [&](float q) { options.quality = q; });
    commands.flag("--no-dither", "disable Floyd-Steinberg diffusion", [&] { options.dithering = false; });
    commands.flag("--single-thread", "disable parallel mapping", [&] { options.multithread = false; });
    commands.flag("--compare", "time both mappings serially with one palette, press D to switch", [&] { compare = true; });
    commands.flag("--benchmark", "print timings without opening a window", [&] { benchmark = true; });
    commands.flag("--validate", "enable Vulkan validation", [&] { validate = true; });
    commands.flag("--once", "quit after presenting one frame", [&] { once = true; });
    if (!commands.parse())
        return 1;
    if (commands.positionals().size() != 1)
    {
        printLine("Expected one image filename.");
        return 1;
    }

    const std::string filename(commands.positionals().front());
    if (options.colors < 1 || options.colors > 256 || !(options.quality >= 0 && options.quality <= 1))
    {
        printLine("Expected 1..256 colors and quality in [0, 1].");
        return 1;
    }
    Bitmap decoded(filename);
    if (!decoded.image)
    {
        printLine("Could not decode {}", filename);
        return 1;
    }
    Bitmap indexed(decoded.width, decoded.height, IndexedFormat(8));
    const u64 start = Time::us();
    TemporaryBitmap source(decoded, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
    const u64 converted = Time::us();
    ColorQuantizer trainer(source, options.quality);
    const u64 trained = Time::us();
    if (compare)
        options.multithread = false;
    const auto status = trainer.mapReduced(indexed, source, options.colors, options.dithering, options.multithread);
    const u64 mapped = Time::us();
    if (!status)
    {
        printLine("{}", status.info);
        return 1;
    }

    printLine("{}x{} | {} colors | quality {:.3f} | {} samples",
        source.width, source.height, status.palette.size, options.quality, trainer.getSampleCount());
    printLine("RGBA conversion       {:9.3f} ms", (converted - start) / 1000.0);
    printLine("NeuQuant training     {:9.3f} ms", (trained - converted) / 1000.0);
    printLine("Palette selection     {:9.3f} ms", status.selection_ms);
    printLine("{:22}{:9.3f} ms", status.dithered ? "Mapping + diffusion" :
        status.parallel ? "Parallel mapping" : "Serial mapping", status.mapping_ms);
    printLine("Quantization total    {:9.3f} ms", (mapped - start) / 1000.0);

    std::unique_ptr<Bitmap> other;
    if (compare)
    {
        other = std::make_unique<Bitmap>(source.width, source.height, IndexedFormat(8));
        ColorQuantizer mapper(status.palette);
        const auto second = mapper.map(*other, source, !options.dithering, false);
        if (!second)
        {
            printLine("{}", second.info);
            return 1;
        }
        const double plain = status.dithered ? second.mapping_ms : status.mapping_ms;
        const double dither = status.dithered ? status.mapping_ms : second.mapping_ms;
        printLine("Same palette, serial mapping with diffusion {:.3f} ms, without {:.3f} ms", dither, plain);
        printLine("Estimated dithering cost {:+.3f} ms", dither - plain);
    }
    if (benchmark)
        return 0;

    std::vector<const char*> layers;
    if (validate)
        layers.push_back("VK_LAYER_KHRONOS_validation");
    VkApplicationInfo app =
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "quantize",
        .apiVersion = VK_MAKE_VERSION(1, 3, 0),
    };
    Instance instance(app, layers, vulkan::requiredSurfaceExtensions());
    VulkanContext context(instance);
    printLine("Left/right adjust colors, D dithering, P palette, Space original, S save indexed PNG, F fullscreen, Esc quit");
    QuantizeWindow window(context, filename, source, trainer, options, indexed, std::move(other), once);
    EventLoopConfig config;
    config.mode = FrameMode::OnDemand;
    EventLoop loop;
    loop.attach(window, config);
    loop.run();
    return 0;
}
catch (const std::exception& error)
{
    printLine("Quantize failed. {}", error.what());
    return 1;
}
