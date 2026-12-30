/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <emscripten/emscripten.h>
#include <emscripten/wget.h>
#include <mango/core/core.hpp>
#include <mango/filesystem/filesystem.hpp>

using namespace mango;

namespace
{
    bool checkArchive(ConstMemory bytes)
    {
        printLine("Downloaded {} bytes", bytes.size);
        filesystem::Path archive(bytes, ".hbs");
        for (const char* name : { "lorem-1.txt", "lorem-2.txt" })
        {
            if (!archive.isFile(name))
            {
                printLine("Missing member: {}", name);
                return false;
            }

            filesystem::File file(archive, name);
            const u32 checksum = crc32(0, file);
            printLine("{}: {} bytes, CRC32 {:#010x}", name, file.size(), checksum);
            // Same fixture and expected contents as tests/ziptest.cpp.
            if (checksum != 0xe65308f5)
                return false;
        }
        return true;
    }

    void finish(bool ok)
    {
        // Exit from an Emscripten event-loop callback so the runtime catches
        // its exit signal and the download callback can release the buffer.
        if (ok)
            emscripten_async_call([](void*) { emscripten_force_exit(0); }, nullptr, 0);
        else
            emscripten_async_call([](void*) { emscripten_force_exit(1); }, nullptr, 0);
    }

    void loaded(unsigned, void*, void* data, unsigned size)
    {
        // The mount borrows the response bytes. Destroy it before freeing them.
        finish(checkArchive(ConstMemory(static_cast<const u8*>(data), size)));
    }

    void failed(unsigned, void*, int status, const char* message)
    {
        printLine("Download failed: HTTP {} {}", status, message ? message : "");
        finish(false);
    }
}

int main()
{
    printLine("Fetching test.hbs");
    emscripten_async_wget2_data("test.hbs", "GET", "", nullptr, 1, loaded, failed, nullptr);
    emscripten_exit_with_live_runtime();
}
