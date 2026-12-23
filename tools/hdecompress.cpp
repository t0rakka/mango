/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cstdio>
#include <vector>
#include <mango/mango.hpp>

using namespace mango;
using namespace mango::filesystem;

namespace
{
    constexpr u64 KB = 1 << 10;
    constexpr u64 MB = 1 << 20;
    static constexpr int status_line_width = 70;

    template <typename... T>
    void replaceLine(fmt::format_string<T...> fmt, T&&... args)
    {
        print("\r{:<{}}\n", fmt::format(fmt, std::forward<T>(args)...), status_line_width);
        std::fflush(stdout);
    }

    void progress(u64 i, u64 N, int width, const char* label = "Processing")
    {
        double fraction = N ? double(i) / N : 1.0;
        int filled = int(fraction * width);

        print("\r{}: [{:=>{}}{: <{}}] {:5.1f}%\r", label, "", filled, "", width - filled, fraction * 100.0);
        std::fflush(stdout);
    }

} // namespace

struct State
{
    bool print_list { false };
    bool print_tree { false };
    bool verify { false };
    bool decompress { false };
    u64 total_bytes = 0;
    u64 file_count = 0;
    u32 verify_errors { 0 };
};

struct DecompressArgs
{
    std::string archive;
    std::string destination;
    bool print_list = false;
    bool print_tree = false;
    bool verify = false;
    std::string error;
};

struct ListEntry
{
    std::string name;
    u64 size;
    u32 checksum;
};

void collectList(const Path& path, const std::string& prefix, std::vector<ListEntry>& entries)
{
    for (auto& node : path)
    {
        if (node.isDirectory())
        {
            if (!node.isContainer())
            {
                collectList(Path(path, node.name), prefix, entries);
            }
        }
        else
        {
            std::string name = removePrefix(path.pathname() + node.name, prefix);
            entries.push_back({ name, node.size, node.checksum });
        }
    }
}

void enumerate(const Path& path, State& state, std::string destination, std::string prefix, int depth)
{
    std::string pathname = removePrefix(path.pathname(), prefix);
    std::string current = destination + pathname;

    for (auto& node : path)
    {
        if (node.isDirectory())
        {
            if (!node.isContainer())
            {
                if (state.print_tree)
                {
                    printLine(depth * 2, "+ {}", node.name);
                }

                Path temp(path, node.name);
                enumerate(temp, state, current, prefix + pathname, depth + 1);
            }
        }
        else
        {
            if (state.print_tree)
            {
                printLine(depth * 2, "- {}", node.name);
            }

            state.total_bytes += node.size;
            ++state.file_count;
        }
    }
}

void printList(const std::vector<ListEntry>& entries)
{
    for (const auto& entry : entries)
    {
        printLine("{:12}  0x{:08x}  {}", entry.size, entry.checksum, entry.name);
    }
}

namespace
{

    class ConsoleObserver : public hbs::ReadObserver
    {
    protected:
        const char* m_label;

    public:
        ConsoleObserver(const char* label)
            : m_label(label)
        {
        }

        void onUpdate(u64 bytes, u64 total_bytes) override
        {
            progress(bytes, total_bytes, 42, m_label);
        }
    };

    void processArchive(const hbs::Archive& archive,
        const std::string& destination,
        bool extract,
        bool check_checksums,
        State& state)
    {
        ConsoleObserver observer(extract ? "Extracting" : "Verifying");
        hbs::ReadResult result;

        try
        {
            if (extract)
            {
                hbs::ReadOptions options;
                options.checksum = check_checksums;
                result = hbs::extractArchive(archive, destination, options, &observer);
            }
            else
            {
                result = hbs::verifyArchive(archive, &observer);
            }
        }
        catch (...)
        {
            // the message goes below the progress
            printLine("");
            throw;
        }

        const u64 elapsed = std::max(u64(1), result.read_ms);

        replaceLine("{} {} {} ({:0.1f} MB) in {:0.2f} seconds ({} MB/s)",
            extract ? "Extracted" : "Verified",
            result.files,
            extract ? "files" : "archive entries",
            result.bytes / double(MB),
            elapsed / 1000.0,
            result.bytes / (elapsed * KB));

        for (const auto& error : result.errors)
        {
            const hbs::File& file = archive.files[error.file];
            printLine(Print::Error, "ERROR: {} checksum: {:08x}, expected: {:08x}",
                destination + file.filename, error.checksum, file.checksum);
        }

        state.verify_errors = u32(result.errors.size());
    }

    void printBanner()
    {
        printLine("");
        printLine("HBS Decompression Tool version 0.4");
        printLine("Copyright (C) 2026 Twilight 3D Finland, Oy. All rights reserved.");
        printLine("");
    }

    void configureParser(const CommandLine& commands, DecompressArgs& args)
    {
        commands.usage("[options] <archive> [destination]");

        commands.flag("--list", "list archive contents",
            [&]()
            {
                args.print_list = true;
            });

        commands.flag("--tree", "print archive as a directory tree",
            [&]()
            {
                args.print_tree = true;
            });

        commands.flag("--verify", "verify checksums without extracting",
            [&]()
            {
                args.verify = true;
            });

        commands.positional([&](std::string_view token)
        {
            if (args.archive.empty())
            {
                args.archive = token;
            }
            else if (args.destination.empty())
            {
                args.destination = token;
            }
            else
            {
                args.error = "Too many positional arguments.";
            }
        });
    }

    bool validateArgs(DecompressArgs& args)
    {
        if (args.archive.empty())
        {
            args.error = "Missing archive.";
            return false;
        }

        if (args.print_list && args.print_tree)
        {
            args.error = "Use --list or --tree, not both.";
            return false;
        }

        if (!args.destination.empty() && (args.print_list || args.print_tree))
        {
            args.error = "Cannot combine extract with --list or --tree.";
            return false;
        }

        if (args.destination.empty() && !args.verify && !args.print_list && !args.print_tree)
        {
            args.error = "No mode selected. Use --list, --tree, --verify, or a destination folder.";
            return false;
        }

        return true;
    }

    int runDecompress(const DecompressArgs& args)
    {
        State state;
        state.print_list = args.print_list;
        state.print_tree = args.print_tree;
        state.verify = args.verify;

        std::string destination = args.destination;
        if (!destination.empty())
        {
            state.decompress = true;
            destination += "/";
        }

        try
        {
            File archive_file(args.archive);

            if (state.print_list || state.print_tree)
            {
                Path path(archive_file, ".hbs");
                std::string prefix = path.pathname();

                if (state.print_list)
                {
                    u64 list_time0 = Time::ms();

                    std::vector<ListEntry> entries;
                    collectList(path, prefix, entries);
                    printList(entries);

                    state.file_count = entries.size();
                    state.total_bytes = 0;

                    for (const auto& entry : entries)
                    {
                        state.total_bytes += entry.size;
                    }

                    u64 list_time1 = Time::ms();

                    printLine("");
                    printLine("List: {} files ({:0.1f} MB) in {:0.2f} seconds",
                        state.file_count,
                        state.total_bytes / double(MB),
                        (list_time1 - list_time0) / 1000.0);
                    printLine("");
                }
                else
                {
                    u64 tree_time0 = Time::ms();

                    enumerate(path, state, destination, prefix, 0);

                    u64 tree_time1 = Time::ms();

                    printLine("");
                    printLine("Tree: {} files ({:0.1f} MB) in {:0.2f} seconds",
                        state.file_count,
                        state.total_bytes / double(MB),
                        (tree_time1 - tree_time0) / 1000.0);
                    printLine("");
                }
            }

            if (state.decompress || state.verify)
            {
                const hbs::Archive archive = hbs::readArchive(archive_file);

                if (state.verify)
                {
                    bool do_extract = false;
                    bool do_checksum = true;
                    processArchive(archive, destination, do_extract, do_checksum, state);

                    if (state.verify_errors > 0)
                    {
                        printLine("Status: FAILED (count: {})", state.verify_errors);
                    }
                    else
                    {
                        printLine("Status: PASSED");

                        if (state.decompress)
                        {
                            printLine("");

                            bool do_extract = true;
                            bool do_checksum = false;
                            processArchive(archive, destination, do_extract, do_checksum, state);
                            printLine("");
                        }
                    }
                }
                else
                {
                    bool do_extract = true;
                    bool do_checksum = true;
                    processArchive(archive, destination, do_extract, do_checksum, state);
                    printLine("");
                }
            }
        }
        catch (std::exception& e)
        {
            printLine(Print::Error, "{}", e.what());
            return 1;
        }

        if (state.verify_errors > 0)
        {
            return 1;
        }

        return 0;
    }

} // namespace

int main(int argc, const char* argv[])
{
    CommandLine commands(argc, argv);
    DecompressArgs args;

    configureParser(commands, args);

    if (argc < 2)
    {
        printBanner();
        commands.printHelp();
        return 0;
    }

    if (!commands.parse())
    {
        return 1;
    }

    if (!args.error.empty())
    {
        printLine(Print::Error, "{}", args.error);
        return 1;
    }

    if (!validateArgs(args))
    {
        printLine(Print::Error, "{}", args.error);
        return 1;
    }

    return runDecompress(args);
}
