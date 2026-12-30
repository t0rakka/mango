/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include <mango/filesystem/hbs.hpp>

/*
    HBS archives and Unicode filenames.

    The filenames are written as escaped UTF-8 so that the encoding of this file, or the
    compiler options, do not matter. The test creates and inspects the files with native()
    and the standard library, not with mango: a mistake in the conversions of mango would
    otherwise cancel itself out.
*/

using namespace mango;
using namespace mango::filesystem;
using mango::test::Case;
using mango::test::run_cases;

namespace fs = std::filesystem;

#define CHECK CORE_CHECK

namespace
{

    // names; a hexadecimal escape does not end before a digit or a..f, the literals are split there

    #define NAME_LOYLY      "l\xc3\xb6yly.png"
    #define NAME_NIHONGO    "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e.png"
    #define NAME_AAO        "\xc3\xa4\xc3\xb6\xc3\xa5 \xc3\x84\xc3\x96\xc3\x85.png"
    #define NAME_CHINESE    "\xe4\xb8\xad\xe6\x96\x87\xe7\x9b\xae\xe5\xbd\x95/\xe6\xb5\x8b\xe8\xaf\x95.png"
    #define NAME_ROCKET     "\xf0\x9f\x9a\x80.png"

    // SMB replaces ':' with a private use character: U+F022 (Apple), U+F03A (Cygwin, WSL)
    #define NAME_COLON_1    "Screenshot from 2012-08-28 21\xef\x80\xa2" "18\xef\x80\xa2" "57.png"
    #define NAME_COLON_2    "Screenshot from 2012-08-28 21\xef\x80\xba" "18\xef\x80\xba" "57.png"

    const std::string g_root = "filesystem_hbs_test/";
    const std::string g_source = g_root + "l\xc3\xa4hde \xe6\xba\x90 \xf0\x9f\x93\x81/";
    const std::string g_target = g_root + "kohde \xe7\x9b\xae\xe7\x9a\x84/\xf0\x9f\x93\xa6 \xc3\xbc/";
    const std::string g_archive = g_root + "\xc3\xa4rkisto \xe6\x9b\xb8 \xf0\x9f\x9a\x80.hbs";

    using Tree = std::map<std::string, std::string>; // filename, contents

    fs::path native(const std::string& name)
    {
        return fs::path(std::u8string(name.begin(), name.end()));
    }

    std::string utf8(const fs::path& path)
    {
        const std::u8string s = path.generic_u8string();
        return std::string(s.begin(), s.end());
    }

    void writeFile(const std::string& filename, const std::string& data)
    {
        fs::create_directories(native(filename).parent_path());
        std::ofstream file(native(filename), std::ios::binary);
        file.write(data.data(), std::streamsize(data.size()));
        if (!file.flush())
            MANGO_EXCEPTION("Writing \"{}\" failed.", filename);
    }

    Tree readTree(const std::string& root)
    {
        Tree tree;
        for (const auto& entry : fs::recursive_directory_iterator(native(root)))
        {
            const std::string name = utf8(entry.path().lexically_relative(native(root)));
            if (entry.is_directory())
            {
                tree[name + "/"];
            }
            else
            {
                std::ifstream file(entry.path(), std::ios::binary);
                tree[name].assign(std::istreambuf_iterator<char>(file), {});
            }
        }
        return tree;
    }

    std::string makeData(size_t size, u32 seed)
    {
        std::string data;
        while (data.size() < size)
            data += fmt::format("{} mango {} ", seed, data.size() * 7 % 1009);
        data.resize(size);
        return data;
    }

    // Removes only what the test has created
    struct Workspace
    {
        Workspace()
        {
            fs::remove_all(native(g_root));
            fs::create_directories(native(g_root));
        }

        ~Workspace()
        {
            std::error_code error;
            fs::remove_all(native(g_root), error);
        }
    };

    template <typename Func>
    std::string getError(Func func)
    {
        try
        {
            func();
        }
        catch (const Exception& e)
        {
            return e.what();
        }
        return {};
    }

    bool contains(const std::string& text, const std::string& part)
    {
        return text.find(part) != std::string::npos;
    }

    bool exists(const std::string& filename)
    {
        return fs::exists(native(filename));
    }

    // ------------------------------------------------------------------------
    // tests
    // ------------------------------------------------------------------------

    bool test_unicode_roundtrip()
    {
        Workspace workspace;

        // One of every kind of block: .png is stored, the others are merged, single and split
        Tree expected;
        u32 seed = 0;
        for (const char* name : { NAME_LOYLY, NAME_NIHONGO, NAME_AAO, NAME_CHINESE, NAME_ROCKET, NAME_COLON_1, NAME_COLON_2 })
        {
            const std::string filename = name;
            expected[filename] = makeData(3000 + seed, seed);
            ++seed;
            expected["1/\xc3\xb6/\xe6\x97\xa5/\xf0\x9f\x9a\x80/" + filename] = makeData(100000 + seed, seed);
            ++seed;
            expected[filename + ".txt"] = makeData(2000 + seed, seed);
            ++seed;
        }
        expected["iso \xe6\xb5\x8b.txt"] = makeData(300000, 100);
        expected["jaettu \xf0\x9f\x9a\x80.txt"] = makeData(9 << 20, 101);
        expected["tyhj\xc3\xa4.txt"] = "";

        for (const auto& [name, data] : expected)
            writeFile(g_source + name, data);
        fs::create_directories(native(g_source + "tyhj\xc3\xa4 \xf0\x9f\x93\x81"));

        expected = readTree(g_source);
        CHECK(expected.count("tyhj\xc3\xa4 \xf0\x9f\x93\x81/") == 1);
        CHECK(expected.count(NAME_ROCKET) == 1);

        // compress; the second time replaces the archive
        for (int i = 0; i < 2; ++i)
        {
            hbs::writeArchive(g_archive, { g_source });
            CHECK(exists(g_archive));
            CHECK(!exists(g_archive + ".partial"));
        }

        // there must not be anything with an incorrectly decoded name
        size_t count = 0;
        for (const auto& entry : fs::directory_iterator(native(g_root)))
        {
            MANGO_UNREFERENCED(entry);
            ++count;
        }
        CHECK(count == 2);

        filesystem::File file(g_archive);
        const hbs::Archive archive = hbs::readArchive(file);

        std::set<std::string> names;
        for (const auto& member : archive.files)
        {
            CHECK(is_utf8(member.filename));
            names.insert(member.filename);
        }
        CHECK(names.size() == expected.size());
        // Mount the archive directly from memory, as a browser asset loader does.
        filesystem::Path mounted(file, ".hbs");
        for (const auto& [name, data] : expected)
        {
            CHECK(names.count(name) == 1);
            if (name.back() != '/')
            {
                filesystem::File member(mounted, name);
                CHECK(member.size() == data.size());
                CHECK(data.empty() || !std::memcmp(member.data(), data.data(), data.size()));
            }
        }

        CHECK(hbs::verifyArchive(archive).errors.empty());

        CHECK(hbs::extractArchive(archive, g_target).errors.empty());
        CHECK(readTree(g_target) == expected);

        return true;
    }

    bool test_single_file_inputs()
    {
        Workspace workspace;

        writeFile(g_source + NAME_LOYLY, "sauna");
        writeFile(g_source + NAME_CHINESE, "test");

        const hbs::Inputs inputs = hbs::gatherInputs({ g_source + NAME_LOYLY, g_source + NAME_CHINESE });
        CHECK(inputs.files.size() == 2);
        CHECK(inputs.files[0].name == NAME_LOYLY);
        CHECK(inputs.files[0].size == 5);
        CHECK(inputs.files[1].name == "\xe6\xb5\x8b\xe8\xaf\x95.png");
        CHECK(inputs.files[1].size == 4);

        const auto absolute = utf8(fs::absolute(native(g_source + NAME_LOYLY)));
        const auto single = hbs::gatherInputs({ absolute });
        CHECK(single.files.size() == 1 && single.files.front().size == 5 && single.bytes == 5);

        const std::string error = getError([] { hbs::gatherInputs({ g_source + NAME_ROCKET }); });
        CHECK(contains(error, "Not a file or directory"));

        return true;
    }

    bool test_write_protected_archive()
    {
        Workspace workspace;

        writeFile(g_source + NAME_LOYLY, "sauna");
        writeFile(g_archive, "keep");

        const fs::perms write = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
        fs::permissions(native(g_archive), write, fs::perm_options::remove);
        const std::string error = getError([] { hbs::writeArchive(g_archive, { g_source }); });
        fs::permissions(native(g_archive), fs::perms::owner_write, fs::perm_options::add);

        CHECK(contains(error, "write protected"));
        CHECK(fs::file_size(native(g_archive)) == 4);

        return true;
    }

    bool test_unsafe_names()
    {
        Workspace workspace;

        writeFile(g_source + NAME_LOYLY, "sauna");

        std::vector<std::string> names { "../a.txt", "\xc3\xb6/../../a.txt", "/a.txt" };
#if defined(MANGO_PLATFORM_WINDOWS)
        names.push_back("C:/a.txt");
        names.push_back(".\x80./a.txt"); // ".." after the conversion, which drops malformed bytes
#endif

        for (const std::string& name : names)
        {
            hbs::Inputs inputs = hbs::gatherInputs({ g_source });
            inputs.files[0].name = name;
            hbs::writeArchive(g_archive, hbs::planLayout(inputs));

            filesystem::File file(g_archive);
            const hbs::Archive archive = hbs::readArchive(file);
            const std::string error = getError([&] { hbs::extractArchive(archive, g_target); });
            CHECK(contains(error, "not inside the destination folder"));
        }
        CHECK(!exists(g_target));

        return true;
    }

    // Calls a function when the files have been read and closed, but not yet checked
    class ChangeObserver : public hbs::WriteObserver
    {
    protected:
        std::function<void()> m_change;
        std::atomic<bool> m_done { false };

    public:
        ChangeObserver(std::function<void()> change)
            : m_change(change)
        {
        }

        void onTaskEnd(size_t block) override
        {
            MANGO_UNREFERENCED(block);
            if (!m_done.exchange(true))
                m_change();
        }
    };

    // The source must have only one block, so that there are no other tasks when it is changed
    std::string compressAndChange(std::function<void()> change)
    {
        ChangeObserver observer(change);
        return getError([&] { hbs::writeArchive(g_archive, { g_source }, {}, &observer); });
    }

    bool test_changes_are_detected()
    {
        // stored and compressed files are read in different ways
        for (const std::string name : { NAME_ROCKET, NAME_CHINESE, "\xe6\x97\xa5.txt" })
        {
            Workspace workspace;

            const std::string filename = g_source + name;
            const fs::path path = native(filename);
            std::string error;

            writeFile(filename, makeData(5000, 1));
            CHECK(compressAndChange([] {}).empty());
            CHECK(exists(g_archive));
            fs::remove(native(g_archive));

            // same size
            error = compressAndChange([&]
            {
                std::error_code ec;
                fs::last_write_time(path, fs::last_write_time(path, ec) + std::chrono::seconds(10), ec);
            });
            CHECK(contains(error, "Tree modified") && contains(error, "was modified") && contains(error, filename));
            CHECK(!exists(g_archive) && !exists(g_archive + ".partial"));

            // same time
            error = compressAndChange([&]
            {
                std::error_code ec;
                const auto time = fs::last_write_time(path, ec);
                fs::resize_file(path, 4000, ec);
                fs::last_write_time(path, time, ec);
            });
            CHECK(contains(error, "Tree modified") && contains(error, "was modified") && contains(error, filename));
            CHECK(!exists(g_archive) && !exists(g_archive + ".partial"));

            error = compressAndChange([&]
            {
                std::error_code ec;
                fs::remove(path, ec);
            });
            CHECK(contains(error, "Tree modified") && contains(error, "was removed") && contains(error, filename));
            CHECK(!exists(g_archive) && !exists(g_archive + ".partial"));

            // removed before it is read
            writeFile(filename, makeData(5000, 1));
            const hbs::Layout layout = hbs::planLayout(hbs::gatherInputs({ g_source }));
            fs::remove(path);
            error = getError([&] { hbs::writeArchive(g_archive, layout); });
            CHECK(contains(error, "Tree modified") && contains(error, "was removed") && contains(error, filename));
            CHECK(!exists(g_archive) && !exists(g_archive + ".partial"));
        }

        return true;
    }

    bool test_change_review()
    {
        for (bool accept : { false, true })
        {
            Workspace workspace;
            const auto a = g_source + "a.txt";
            const auto b = g_source + "b.txt";
            const auto c = g_source + "c.txt";
            const auto d = g_source + "d.txt";
            writeFile(c, "old");
            writeFile(d, "old");
            writeFile(a, "first");
            writeFile(b, "second");
            const auto expected = readTree(g_source);
            ChangeObserver observer([&]
            {
                std::error_code ec;
                fs::last_write_time(native(a), fs::last_write_time(native(a), ec) + std::chrono::seconds(10), ec);
                fs::remove(native(b), ec);
                for (const auto& name : {c, d})
                {
                    const auto time = fs::last_write_time(native(name), ec);
                    fs::resize_file(native(name), 7, ec);
                    fs::last_write_time(native(name), time + std::chrono::seconds(name == c ? 0 : 10), ec);
                }
            });

            int calls = 0;
            bool pending = false;
            std::map<std::string, hbs::SourceChange> seen;
            auto review = [&](const std::vector<hbs::SourceChange>& changes)
            {
                ++calls;
                pending = !exists(g_archive) && exists(g_archive + ".partial");
                for (const auto& change : changes)
                    seen.emplace(change.filename, change);
                return accept;
            };
            auto error = getError([&] { hbs::writeArchive(g_archive, { g_source }, {}, &observer, review); });
            CHECK(calls == 1 && pending);
            CHECK(seen.size() == 4);
            CHECK(seen.at(a).kind == hbs::SourceChange::Kind::Modified);
            CHECK(seen.at(b).kind == hbs::SourceChange::Kind::Removed);
            CHECK(seen.at(a).reason == "timestamp changed");
            CHECK(seen.at(b).reason == "file removed");
            CHECK(seen.at(c).reason == "size changed from 3 to 7 bytes");
            CHECK(seen.at(d).reason == "size changed from 3 to 7 bytes, timestamp changed");
            CHECK(!exists(g_archive + ".partial"));
            CHECK(exists(g_archive) == accept);
            CHECK(error.empty() == accept);
            if (accept)
            {
                filesystem::File file(g_archive);
                const auto archive = hbs::readArchive(file);
                CHECK(hbs::verifyArchive(archive).errors.empty());
                CHECK(hbs::extractArchive(archive, g_target).errors.empty());
                CHECK(readTree(g_target) == expected);
            }
        }
        return true;
    }

    bool test_legacy()
    {
        filesystem::File file("data/ziptest/test.hbs");
        const auto archive = hbs::readArchive(file);
        CHECK(archive.version == HBS_VERSION_1_0);
        CHECK(!archive.supportsStoredVerification());
        CHECK(contains(getError([&] { hbs::verifyStoredArchive(archive); }), "1.1"));
        CHECK(!archive.files.empty());
        CHECK(hbs::verifyArchive(archive).errors.empty());
        return true;
    }

    bool test_integrity()
    {
        Workspace workspace;
        writeFile(g_source + "packed.txt", std::string(200000, 'a'));
        writeFile(g_source + "raw.png", makeData(100000, 30));
        writeFile(g_source + "a.png", "one");
        writeFile(g_source + "b.png", "two");
        writeFile(g_source + "empty", "");

        hbs::WriteOptions options;
        u64 checked = 0;
        options.verifyWrite = [&](u64 done, u64) { checked = done; return true; };
        const auto result = hbs::writeArchive(g_archive, { g_source }, options);
        filesystem::File file(g_archive);
        CHECK(checked == file.size() && crc32c(0, file) == result.archive_crc);
        Buffer bytes(file.data(), size_t(file.size()));
        const auto archive = hbs::readArchive(bytes);
        CHECK(archive.version == HBS_VERSION_1_1);
        CHECK(hbs::verifyArchive(archive).errors.empty());
        const size_t table = bytes.size() - size_t(archive.index_bytes);
        CHECK(crc32c(0, ConstMemory(bytes.data(), table)) == archive.payload_crc);
        CHECK(hbs::verifyStoredArchive(archive).passed());
        auto wrong = archive;
        for (auto& block : wrong.blocks)
            block.method = 0xffffffff; // fast verification never calls a payload codec
        CHECK(hbs::verifyStoredArchive(wrong).passed());
        wrong = archive;
        wrong.payload_crc ^= 1;
        CHECK(!hbs::verifyStoredArchive(wrong).passed());
        struct Cancel : hbs::ReadObserver
        {
            bool isCancelled() const override { return true; }
        } cancel;
        CHECK(contains(getError([&] { hbs::verifyStoredArchive(archive, &cancel); }), "Cancelled"));
        CHECK(contains(getError([&] { hbs::verifyArchive(wrong); }), "Payload checksum"));
        for (const auto& block : archive.blocks)
        {
            CHECK(block.checksum == crc32c(0, ConstMemory(bytes.data() + block.offset, size_t(block.compressed))));
            if (block.compressed)
            {
                bytes.data()[block.offset] ^= 1;
                CHECK(!hbs::verifyArchive(archive).errors.empty());
                auto fast = hbs::verifyStoredArchive(archive);
                CHECK(!fast.passed() && !fast.payload_match);
                CHECK(fast.damaged_blocks.size() == 1 && &archive.blocks[fast.damaged_blocks[0]] == &block);
                CHECK(!fast.affected_files.empty());
                bytes.data()[block.offset] ^= 1;
            }
        }
        for (auto offset : { table + 12, bytes.size() - 33, bytes.size() - 32, bytes.size() - 28, bytes.size() - 20 })
        {
            bytes.data()[offset] ^= 2;
            CHECK(!getError([&] { hbs::readArchive(bytes); }).empty());
            bytes.data()[offset] ^= 2;
        }
        return true;
    }

    bool test_readback_failure()
    {
        Workspace workspace;
        writeFile(g_archive, "original");
        writeFile(g_source + "test.txt", "test data");
        for (bool cancel : { true, false })
        {
            hbs::WriteOptions options;
            options.verifyWrite = [&](u64 done, u64)
            {
                if (cancel)
                    return false;
                if (!done)
                {
                    std::fstream f(native(g_archive + ".partial"), std::ios::in | std::ios::out | std::ios::binary);
                    f.put('X');
                }
                return true;
            };
            const auto error = getError([&] { hbs::writeArchive(g_archive, { g_source }, options); });
            CHECK(contains(error, cancel ? "Cancelled" : "Readback checksum mismatch"));
            CHECK(!exists(g_archive + ".partial"));
            filesystem::File old(g_archive);
            CHECK(old.size() == 8 && !std::memcmp(old.data(), "original", 8));
        }
        return true;
    }

    bool test_stream_order()
    {
        Workspace workspace;
        writeFile(g_source + "large.jpg", std::string(12 << 20, 'a'));
        writeFile(g_source + "small.jpg", std::string(1 << 20, 'b'));
        writeFile(g_source + "packed.txt", std::string(2 << 20, 'c'));
        // Incompressible split file becomes a single contiguous raw block.
        std::string data(9 << 20, ' ');
        u32 seed = 42;
        for (char& byte : data)
        {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            byte = char(seed);
        }
        writeFile(g_source + "fallback.bin", data);

        struct Observer : hbs::InputObserver
        {
            std::atomic<u64> input { 0 };
            void onInput(u64 bytes) override { input += bytes; }
        } observer;
        struct CancelStream : hbs::WriteObserver
        {
            std::atomic<bool> cancelled { false };
            void onWriteProgress(u64 input, u64) override { cancelled = input > 0; }
            bool isCancelled() const override { return cancelled; }
        } cancel;
        const auto error = getError([&] { hbs::writeArchive(g_archive, { g_source + "large.jpg" }, {}, &cancel); });
        CHECK(contains(error, "Cancelled"));
        CHECK(!exists(g_archive) && !exists(g_archive + ".partial"));

        hbs::writeArchive(g_archive, { g_source }, {}, &observer);
        CHECK(observer.input == (24 << 20));
        filesystem::File file(g_archive);
        const auto archive = hbs::readArchive(file);
        CHECK(archive.blocks.size() == 4);
        std::map<u64, u64> offsets;
        for (const auto& block : archive.blocks)
            offsets[block.uncompressed] = block.offset;
        CHECK(offsets.size() == 4);
        CHECK(offsets.at(1 << 20) < offsets.at(9 << 20));
        CHECK(offsets.at(2 << 20) < offsets.at(9 << 20));
        CHECK(offsets.at(9 << 20) < offsets.at(12 << 20));
        CHECK(hbs::verifyStoredArchive(archive).passed());
        CHECK(hbs::verifyArchive(archive).errors.empty());
        return true;
    }

    bool test_write_cancel()
    {
        Workspace workspace;
        writeFile(g_source + "stored.jpg", makeData(2 << 20, 3));
        writeFile(g_source + "packed.bin", makeData(2 << 20, 5));

        struct CancelOnRead : hbs::WriteObserver
        {
            mutable std::atomic<bool> cancel { false };

            void onStage(size_t, Stage stage) override
            {
                if (stage == Stage::Read)
                    cancel = true;
            }

            bool isCancelled() const override
            {
                return cancel.load();
            }
        } observer;

        const auto error = getError([&] { hbs::writeArchive(g_archive, { g_source }, {}, &observer); });
        CHECK(contains(error, "Cancelled"));
        CHECK(!exists(g_archive));
        CHECK(!exists(g_archive + ".partial"));
        return true;
    }

    bool test_index_cancel()
    {
        Workspace workspace;
        writeFile(g_source + "input.txt", "payload");
        writeFile(g_archive, "original");

        struct CancelOnIndex : hbs::WriteObserver
        {
            bool cancel = false;
            void onPhase(Phase phase) override { cancel = phase == Phase::Index; }
            bool isCancelled() const override { return cancel; }
        } observer;

        const auto error = getError([&] { hbs::writeArchive(g_archive, { g_source }, {}, &observer); });
        CHECK(contains(error, "Cancelled"));
        CHECK(!exists(g_archive + ".partial"));
        filesystem::File old(g_archive);
        CHECK(old.size() == 8 && !std::memcmp(old.data(), "original", 8));
        return true;
    }

    bool test_input_progress()
    {
        const auto codecs = getCompressors();
        if (std::none_of(codecs.begin(), codecs.end(), [](const auto& c) { return c.name == "lzma2"; }))
            return true;
        Workspace workspace;
        // HBS compresses once per block, even with an input observer.
        constexpr u64 size = 1 << 20;
        writeFile(g_source + "zeros.bin", std::string(size, '0'));
        struct Observer : hbs::InputObserver
        {
            u64 consumed = 0;
            u64 committed = 0;
            bool intermediate = false;

            void onInput(u64 bytes) override
            {
                consumed += bytes;
                intermediate |= !committed && consumed > 0 && consumed < (1 << 20);
            }

            void onWriteProgress(u64 input, u64) override { committed = input; }
        } observer;
        hbs::WriteOptions options;
        options.method = "lzma2";
        hbs::writeArchive(g_archive, { g_source }, options, &observer);
        CHECK(!observer.intermediate && observer.consumed == size && observer.committed == size);

        for (const char* name : {"none", "zstd"})
        {
            if (std::none_of(codecs.begin(), codecs.end(), [=](const auto& c) { return c.name == name; }))
                continue;
            options.method = name;
            options.level = 0;
            auto layout = hbs::planLayout(hbs::gatherInputs({ g_source }), options);
            CHECK(layout.blocks.size() == 1 && layout.blocks.front().kind == hbs::LayoutBlock::Kind::Stored);
        }
        return true;
    }

    bool test_fusion()
    {
        Workspace workspace;
        std::string data(12 << 20, ' ');
        u32 seed = 42;
        for (auto& byte : data)
        {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            byte = char(seed);
        }
        // One block saves 10%, but the entire file saves less than 5%.
        data.replace(0, 400000, 400000, 'X');
        writeFile(g_source + "mixed.bin", data);
        struct ProgressObserver : hbs::InputObserver
        {
            std::atomic<u64> inputBytes { 0 };
            std::atomic<unsigned> waits { 0 };
            std::atomic<unsigned> rereads { 0 };
            void onStage(size_t index, Stage stage) override
            {
                const unsigned bit = 1u << index;
                if (stage == Stage::Wait)
                    waits |= bit;
                if (stage == Stage::Read && (waits & bit))
                    rereads |= bit;
            }
            void onInput(u64 bytes) override { inputBytes += bytes; }
            u64 processed = 0;
            u64 written = 0;
            bool monotonic = true;
            bool intermediate = false;

            void onWriteProgress(u64 input, u64 payload) override
            {
                monotonic &= input > processed && payload >= written;
                intermediate |= processed > 0;
                processed = input;
                written = payload;
            }
        };
        for (size_t threshold : { 95, 98, 0 })
        {
            hbs::WriteOptions options;
            options.store_threshold = threshold;
            u64 last = 0;
            bool started = false;
            options.verifyWrite = [&](u64 done, u64 total)
            {
                const bool valid = (started ? done > last : done == 0) && done <= total;
                started = true;
                last = done;
                return valid;
            };
            ProgressObserver observer;
            if (!threshold)
                options.isStored = [](const std::string&, u64) { return true; };
            hbs::writeArchive(g_archive, { g_source }, options, &observer);
            filesystem::File file(g_archive);
            const auto archive = hbs::readArchive(file);
            u64 payload = 0;
            for (const auto& block : archive.blocks)
                payload += block.compressed;
            CHECK(started && last == file.size());
            CHECK(observer.intermediate && observer.monotonic);
            CHECK(observer.inputBytes == data.size());
            CHECK(hbs::verifyStoredArchive(archive).passed());
            CHECK(observer.processed == data.size() && observer.written == payload);
            const bool fused = threshold != 98;
            CHECK(archive.blocks.size() == (fused ? 1 : 3));
            if (!fused)
            {
                // Part 0 alone clears the savings threshold. Only raw parts
                // that finished before it should need a deferred read.
                CHECK(archive.blocks[0].method != Compressor::NONE);
                CHECK(observer.rereads == observer.waits.load());
                for (size_t i : {1, 2})
                {
                    CHECK(archive.blocks[i].method == Compressor::NONE);
                    if (observer.waits & (1u << i))
                        CHECK(archive.blocks[i].offset > archive.blocks[0].offset);
                }
            }
            CHECK(hbs::verifyArchive(archive).errors.empty());
            filesystem::File mapped(file, ".hbs", "mixed.bin");
            CHECK(mapped.size() == data.size() && !std::memcmp(mapped.data(), data.data(), data.size()));
            if (fused)
            {
                CHECK(archive.blocks[0].method == Compressor::NONE);
                CHECK(mapped.data() == file.data() + archive.blocks[0].offset);
            }
        }
        return true;
    }

    bool test_status_error_is_not_removal()
    {
#if defined(MANGO_PLATFORM_WINDOWS)
        printLine("    skipped: requires POSIX permissions");
#else
        Workspace workspace;

        const std::string filename = g_source + NAME_CHINESE;
        const fs::path folder = native(filename).parent_path();
        writeFile(filename, makeData(5000, 1));

        bool denied = false;
        const std::string error = compressAndChange([&]
        {
            std::error_code ec;
            fs::permissions(folder, fs::perms::none, ec);
            MANGO_UNREFERENCED(fs::file_size(native(filename), ec));
            denied = ec == std::errc::permission_denied;
        });
        fs::permissions(folder, fs::perms::owner_all);

        if (!denied)
        {
            printLine("    skipped: permissions do not apply to this user");
            return true;
        }

        const std::string reason = std::make_error_code(std::errc::permission_denied).message();
        CHECK(contains(error, filename) && contains(error, reason));
        CHECK(!contains(error, "Tree modified") && !contains(error, "removed"));
        CHECK(!exists(g_archive) && !exists(g_archive + ".partial"));
#endif
        return true;
    }

    const Case g_cases [] =
    {
        { "unicode roundtrip",           test_unicode_roundtrip },
        { "single file inputs",          test_single_file_inputs },
        { "write protected archive",     test_write_protected_archive },
        { "unsafe names",                test_unsafe_names },
        { "legacy 1.0",                  test_legacy },
        { "stored CRCs and index",       test_integrity },
        { "readback rollback",           test_readback_failure },
        { "index cancel",                test_index_cancel },
        { "write cancel",                test_write_cancel },
        { "contiguous streams last",     test_stream_order },
        { "input before commit",         test_input_progress },
        { "opportunistic fusion",        test_fusion },
        { "change review",               test_change_review },
        { "changes are detected",        test_changes_are_detected },
        { "status error is not removal", test_status_error_is_not_removal },
    };

} // namespace

int main(int argc, char* argv[])
{
    try
    {
        return run_cases("filesystem_hbs", g_cases, std::size(g_cases), argc, argv);
    }
    catch (const std::exception& e)
    {
        printLine("FAILED: {}", e.what());
        return 1;
    }
}
