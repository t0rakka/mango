/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/font/renderer.hpp>
#include <webgpu/webgpu_cpp.h>

namespace mango::webgpu
{
    using font::Font;
    using font::FontHinting;
    using font::TextStyle;
    using font::TextAlign;
    using font::TextOverflow;
    using font::ParagraphStyle;
    using font::TextMetrics;
    using font::TextCursor;

    class FontRenderer : public font::TextRenderer
    {
    public:
        FontRenderer(const wgpu::Device& device, wgpu::TextureFormat format);

        // Set the bottom edge for cursor-based paragraph layout before drawing.
        void resize(u32 width, u32 height);

        // Composite into a single-sample color attachment with the given
        // dimensions. Submit all encodes before the next beginFrame().
        void encode(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target,
                    u32 width, u32 height);

    private:
        struct Backend;
    };

} // namespace mango::webgpu
