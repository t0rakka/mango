/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/core/memory.hpp>
#include <ojph_codestream.h>
#include <ojph_file.h>
#include <ojph_mem.h>
#include <ojph_message.h>
#include <ojph_params.h>

namespace mango::image::htj2k
{
    // One instance per image or EXR chunk. The memory and file must outlive
    // the codestream. OpenJPH reports decoding errors via exceptions.
    struct Reader
    {
        ojph::mem_infile input;
        ojph::codestream stream;

        explicit Reader(ConstMemory bytes)
        {
            static const bool configured = []
            {
                ojph::set_info_stream(nullptr);
                ojph::set_warning_stream(nullptr);
                ojph::set_error_stream(nullptr);
                return true;
            }();
            (void)configured;
            input.open(bytes.address, bytes.size);
            stream.read_headers(&input);
        }

        const ojph::si32* pull(u32 component, size_t width)
        {
            ojph::ui32 index = 0;
            auto* line = stream.pull(index);
            if (!line || index != component || line->size < width)
                return nullptr;
            return line->i32;
        }
    };
}
