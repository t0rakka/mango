/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cstddef>
#include <utility>
#include <cmath>
#include <cstdio>
#include <vector>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/webgpu.hpp>

using namespace mango;
using namespace mango::webgpu;

namespace
{
    constexpr int W = 640, H = 384, pitch = 257;
    constexpr size_t capacity = 4096;

    // Three 16-byte groups match Raster::Quad. Tile offsets and pitch are
    // in texels. Negative source width mirrors X. Depth and under are
    // reserved for clients with a terrain/cover pass.
    struct Quad
    {
        s32 x, y, w, h;
        s32 start, sw, sh, stride;
        u32 argb;
        s32 clip, depth, under;
    };
    static_assert(sizeof(Quad) == 48 && offsetof(Quad, start) == 16 && offsetof(Quad, argb) == 32);

    constexpr auto shader = R"(
        struct Quad { rect: vec4i, tile: vec4i, style: vec4i }
        @group(0) @binding(0) var image: texture_2d<f32>;
        @group(0) @binding(1) var<storage, read> batch: array<Quad>;
        struct Vertex {
            @builtin(position) pos: vec4f,
            @location(0) @interpolate(flat) index: u32,
        }
        fn corner(i: u32) -> vec2f { return vec2f(f32(i&1u),f32(i>>1u)); }

        @vertex fn sprite(@builtin(vertex_index) i: u32, @builtin(instance_index) n: u32) -> Vertex {
            let r = batch[n].rect;
            let p = vec2f(r.xy) + corner(i)*vec2f(r.zw);
            return Vertex(vec4f(p/vec2f(320,-192)+vec2f(-1,1),0,1),n);
        }
        @fragment fn sampleTile(v: Vertex) -> @location(0) vec4f {
            let q = batch[v.index];
            let p = vec2i(v.pos.xy);
            if p.y >= q.style.y { discard; }
            var uv = (p-q.rect.xy)*abs(q.tile.yz)/q.rect.zw;
            if q.tile.y < 0 { uv.x = -1-q.tile.y-uv.x; }
            let at = q.tile.x + uv.y*q.tile.w + uv.x;
            let stride = i32(textureDimensions(image).x);
            let texel = textureLoad(image,vec2i(at%stride,at/stride),0);
            let tint = unpack4x8unorm(u32(q.style.x)).bgra;
            let rgb = select(tint.rgb,texel.rgb,all(tint.rgb==vec3f(1)));
            return vec4f(rgb,texel.a*tint.a);
        }

        struct Screen {
            @builtin(position) pos: vec4f,
            @location(0) uv: vec2f,
        }
        @vertex fn screen(@builtin(vertex_index) i: u32) -> Screen {
            let uv = corner(i);
            return Screen(vec4f(uv*vec2f(2,-2)+vec2f(-1,1),0,1),uv);
        }
        @fragment fn present(v: Screen) -> @location(0) vec4f {
            let size = textureDimensions(image);
            return textureLoad(image,min(vec2u(v.uv*vec2f(size)),size-1u),0);
        }
    )";

    struct Tile
    {
        int x, y, w, h;
    };
    constexpr Tile white{0, 0, 1, 1}, disk{0, 1, 80, 80}, cloud{81, 1, 64, 16};
    constexpr Tile ship{146, 1, 72, 32}, tower{82, 20, 20, 60}, ridge{0, 82, 256, 44};

    u32 mixColor(u32 a, u32 b, int i, int n)
    {
        u32 result = 0xff000000;
        for (int shift : {0, 8, 16})
            result |= ((((a >> shift) & 255) * (n - i) + ((b >> shift) & 255) * i) / n) << shift;
        return result;
    }

    // Original pixel art packed into an odd-width atlas with no tile padding.
    wgpu::Texture makeAtlas(const wgpu::Device& device)
    {
        image::Bitmap atlas(pitch, 128, image::Format(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8));
        atlas.clear(0, 0, 0, 0);
        auto pixel = [&](Tile tile, int x, int y, u32 rgb) {
            auto p = atlas.address(tile.x + x, tile.y + y);
            p[0] = u8(rgb >> 16);
            p[1] = u8(rgb >> 8);
            p[2] = u8(rgb);
            p[3] = 255;
        };
        pixel(white, 0, 0, 0xffffff);
        pixel(white, 1, 0, 0xff0000);
        pixel(white, 2, 0, 0x00ffff);
        for (int y = 0; y < disk.h; ++y)
            for (int x = 0; x < disk.w; ++x)
                if ((2 * x - 79) * (2 * x - 79) + (2 * y - 79) * (2 * y - 79) < 6400)
                    pixel(disk, x, y, mixColor(0xfff8b5, 0xff8757, y, 80));

        for (int x = 0; x < cloud.w; ++x)
        {
            int top = 14;
            for (auto [cx, r] : {std::pair{14, 6}, {25, 10}, {35, 14}, {49, 8}, {56, 5}})
                top = std::min(top, 14 - int(std::sqrt(std::max(0, r * r - (x - cx) * (x - cx)))));
            for (int y = top; y <= 14; ++y)
                pixel(cloud, x, y, y <= top + 1 ? 0xffdf9a : y < 11 ? 0xff9979 : 0xe8757b);
        }
        for (int x = 0; x < ridge.w; ++x)
        {
            int top = 22 + int(9 * std::sin(x * 0.098) + 10 * std::sin(x * 0.049) + 3 * std::sin(x * 0.32));
            for (int y = top; y < ridge.h; ++y)
                pixel(ridge, x, y, 0xffffff);
        }
        for (int y = 0; y < tower.h; ++y)
        {
            int inset = y < 5 ? 7 : y < 10 ? 5 : y < 16 ? 2 : 0;
            for (int x = inset; x < tower.w - inset; ++x)
            {
                bool lit = y % 5 < 2 && x % 4 < 2 && (x * 7 + y / 5 * 13) % 11 < 6;
                pixel(tower, x, y, lit ? 0xffbf6f : x < 5 ? 0x684166 : 0x352e55);
            }
        }

        // Balloon envelope, tail fins, rigging, cabin and propeller.
        for (int y = 0; y < 32; ++y)
        {
            for (int x = 0; x < 72; ++x)
            {
                int dx = x - 39, dy = y - 12;
                if (x >= 4 && x < 21 && std::abs(dy) <= 13 - (x - 4) / 2)
                    pixel(ship, x, y, x < 8 ? 0xffb450 : 0x8c3444);
                if (dx * dx * 121 + dy * dy * 900 <= 900 * 121)
                {
                    u32 c = y < 4 ? 0xfff3b2 : y < 9 ? 0xffba57 : y < 14 ? 0xf16a42 : y < 17 ? 0xd54341 : 0x852f4a;
                    if ((x + dy * dy / 32) % 13 == 0)
                        c = 0xc34641;
                    if (y == 11 || y == 12)
                        c = 0xffef99;
                    if (dx * dx * 121 + dy * dy * 900 > 900 * 101)
                        c = y < 10 ? 0xffdc84 : 0x4d2649;
                    pixel(ship, x, y, c);
                }
                if ((x == 29 || x == 47) && y >= 22 && y <= 26)
                    pixel(ship, x, y, 0x3e2142);
                if (x >= 24 && x < 54 && y >= 25 && y <= 30)
                    pixel(ship, x, y, y == 25 ? 0xffb35d : y < 29 && x % 5 < 3 ? 0x93f6ec : 0x302240);
                if (x >= 27 && x < 51 && y == 31)
                    pixel(ship, x, y, 0x201836);
                if (x == 21 && y >= 24 && y <= 30)
                    pixel(ship, x, y, 0xffeda0);
            }
        }
        return createTexture(device, atlas);
    }

    class Harbor : public WebGPUWindow
    {
        wgpu::Buffer instances;
        wgpu::Texture scene;
        wgpu::TextureView sceneView;
        wgpu::RenderPipeline sprites, screen;
        wgpu::BindGroup drawGroup, screenGroup;
        std::vector<Quad> batch;
        double last = 0, time = 0;
        float x = 186, y = 116;
        bool flip = false, paused = false;
        bool left = false, right = false, up = false, down = false;

        void add(Tile tile, int px, int py, int w, int h, u32 tint = 0xffffffff, bool mirror = false, int clip = H)
        {
            batch.push_back(
                {px, py, w, h, tile.y * pitch + tile.x, mirror ? -tile.w : tile.w, tile.h, pitch, tint, clip, 0, 0});
        }

        void compose()
        {
            const float t = float(time);
            batch.clear();
            for (int j = 0; j < 124; ++j)
            {
                u32 color = j < 82 ? mixColor(0x252253, 0xd55978, j, 82) : mixColor(0xd55978, 0xffbb70, j - 82, 42);
                add(white, 0, j * 2, W, 2, color);
            }
            for (int i = 0; i < 80; ++i)
                add(white, (i * 193) % W, (i * 71) % 113, 2, 2, 0xa0ffe3bb);
            add(disk, 375, 49, 188, 188, 0x24ffb55e);
            add(disk, 397, 71, 144, 144);
            for (int i = 0; i < 12; ++i)
            {
                int scale = 1 + i % 3;
                int cx = (i * 191 + int(t * (4 + scale))) % 900 - 220;
                add(cloud, cx, 42 + i * 47 % 146, 64 * scale, 12 * scale, 0xb0ffffff, i % 2);
            }
            for (int i = 0; i < 4; ++i)
            {
                add(ridge, 256 * i - int(t * 8) % 256, 155, 256, 96, 0xffae536b);
                add(ridge, 256 * i - int(t * 16) % 256, 182, 256, 74, 0xff754265, true);
            }
            for (int i = 0; i < 2; ++i)
                add(ship, 700 - (int(t * 18) + i * 371) % 810, 60 + i * 44, 72, 32, 0xc0ffffff, true);

            constexpr int water = 252;
            for (int j = 0; j < H - water; ++j)
                add(white, 0, water + j, W, 1, mixColor(0xc05b76, 0x25244c, j, H - water));
            for (int i = 0; i < 110; ++i)
            {
                int j = i * 47 % 130;
                int cx = 468 + int((20 + j * .5f) * std::sin(t * 2 + i * 3.7f));
                add(white, cx - 22, water + j, 12 + i * 7 % 54, 1 + i % 2, 0xa0ffb360);
            }
            // Clipped skylines on both banks frame the channel.
            for (int i = 0; i < 25; ++i)
            {
                int cx = i * 28 - 16;
                if (cx > 323 && cx < 550)
                    continue;
                int h = 26 + (i * 79) % 72;
                add(tower, cx, water - h, 32, h + 17, 0xffffffff, i % 2, water);
                add(white, cx, water, 32, h / 3, 0x56352e55);
            }
            for (int i = 0; i < 70; ++i)
                add(white, (i * 157 + int(t * 24)) % 710 - 55, water + i * 41 % 130, 8 + i * 19 % 46, 2, 0x6ab87898);

            int px = int(x), py = int(y + 4 * std::sin(t * 2));
            for (int i = 0; i < 9; ++i)
            {
                int size = 5 + i * 2;
                int dx = (int(t * 50) + i * 13) % 117;
                add(disk, px + (flip ? 162 + dx : 54 - dx) - size / 2, py + 77 - dx / 4, size, size, 0x50fff1de);
            }
            add(ship, px, py, 216, 96, 0xffffffff, flip);

            // Foreground viaduct. The columns and overhead rail deliberately
            // cross the viewport boundary and occlude the moving sprite.
            for (int i = 0; i < 8; ++i)
            {
                int cx = 106 * i - int(t * 54) % 106;
                add(white, cx, 342, 17, 48, 0xff171934);
                for (int k = 0; k < 10; ++k)
                {
                    add(white, cx + 17 + k * 3, 344, 3, 33 - k * 3, 0xff171934);
                    add(white, cx - k * 3, 344, 3, 33 - k * 3, 0xff171934);
                }
                add(white, cx, 294, 4, 50, 0xff171934);
                add(white, cx - 4, 288, 12, 10, 0xff171934);
                add(disk, cx - 14, 277, 32, 32, 0x48ff9751);
                add(white, cx - 2, 290, 8, 6, 0xffffd66f);
                for (int k = 1; k < 6; ++k)
                    add(white, cx + k * 18, 325, 3, 20, 0xff171934);
            }
            add(white, 0, 325, W, 3, 0xff171934);
            add(white, 0, 340, W, 13, 0xff171934);
            add(white, 0, 339, W, 2, 0xffa45564);
        }

        wgpu::RenderPipeline pipeline(const char* vertex, const char* fragment, wgpu::TextureFormat format,
                                      const wgpu::ShaderModule& module, bool blend)
        {
            using namespace wgpu;
            BlendState state;
            state.color.srcFactor = BlendFactor::SrcAlpha;
            state.color.dstFactor = BlendFactor::OneMinusSrcAlpha;
            state.alpha.srcFactor = BlendFactor::One;
            state.alpha.dstFactor = BlendFactor::OneMinusSrcAlpha;
            ColorTargetState target;
            target.format = format;
            target.blend = blend ? &state : nullptr;
            FragmentState fs;
            fs.module = module;
            fs.entryPoint = fragment;
            fs.targetCount = 1;
            fs.targets = &target;
            RenderPipelineDescriptor desc;
            desc.vertex.module = module;
            desc.vertex.entryPoint = vertex;
            desc.primitive.topology = PrimitiveTopology::TriangleStrip;
            desc.fragment = &fs;
            return device().CreateRenderPipeline(&desc);
        }

        void drawPass(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target, bool present)
        {
            wgpu::RenderPassColorAttachment color;
            color.view = target;
            color.loadOp = wgpu::LoadOp::Clear;
            color.storeOp = wgpu::StoreOp::Store;
            color.clearValue = {0, 0, 0, 1};
            wgpu::RenderPassDescriptor desc;
            desc.colorAttachmentCount = 1;
            desc.colorAttachments = &color;
            auto pass = encoder.BeginRenderPass(&desc);
            if (present)
            {
                const float scale = std::min(float(width()) / W, float(height()) / H);
                float w = W * scale, h = H * scale;
                pass.SetViewport((width() - w) / 2, (height() - h) / 2, w, h, 0, 1);
                pass.SetPipeline(screen);
                pass.SetBindGroup(0, screenGroup);
                pass.Draw(4);
            }
            else
            {
                pass.SetPipeline(sprites);
                pass.SetBindGroup(0, drawGroup);
                pass.Draw(4, u32(batch.size()));
            }
            pass.End();
        }

        void verify()
        {
            // Adjacent red/cyan texels followed by a transparent one. Read
            // both sides of the seam and the row immediately below the clip.
            add({1, 0, 2, 1}, 0, 0, 6, 2);
            add({1, 0, 2, 1}, 6, 0, 6, 2, 0xffffffff, true);
            add(white, 12, 0, 4, 2, 0xff00ff00);
            add({3, 0, 1, 1}, 12, 0, 1, 2);
            add(white, 13, 0, 2, 2, 0x80ff0000, false, 1);
            add(white, 14, 0, 1, 2, 0x800000ff);
            add({1, 0, 1, 1}, 15, 0, 1, 2, 0xff123456);
            queue().WriteBuffer(instances, 0, batch.data(), batch.size() * sizeof(Quad));
            auto encoder = device().CreateCommandEncoder();
            drawPass(encoder, sceneView, false);
            auto buffer = createBuffer(device(), wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst, 512);
            wgpu::TexelCopyTextureInfo src;
            src.texture = scene;
            wgpu::TexelCopyBufferInfo dst;
            dst.buffer = buffer;
            dst.layout.bytesPerRow = 256;
            wgpu::Extent3D size{16, 2, 1};
            encoder.CopyTextureToBuffer(&src, &dst, &size);
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
            buffer.MapAsync(wgpu::MapMode::Read, 0, 512, wgpu::CallbackMode::AllowSpontaneous,
                            [buffer](wgpu::MapAsyncStatus result, wgpu::StringView) {
                                if (result != wgpu::MapAsyncStatus::Success)
                                {
                                    std::fprintf(stderr, "Sprite check readback failed\n");
                                    return;
                                }
                                auto pixels = static_cast<const u8*>(buffer.GetConstMappedRange(0, 512));
                                auto matches = [&](int x, int y, int r, int g, int b) {
                                    auto p = pixels + y * 256 + x * 4;
                                    return std::abs(p[0] - r) <= 1 && std::abs(p[1] - g) <= 1 &&
                                           std::abs(p[2] - b) <= 1 && p[3] == 255;
                                };
                                bool ok = matches(2, 0, 255, 0, 0) && matches(3, 0, 0, 255, 255) &&
                                          matches(8, 0, 0, 255, 255) && matches(9, 0, 255, 0, 0) &&
                                          matches(12, 0, 0, 255, 0) && matches(13, 0, 128, 127, 0) &&
                                          matches(13, 1, 0, 255, 0) && matches(14, 0, 64, 63, 128) &&
                                          matches(15, 1, 18, 52, 86);
                                buffer.Unmap();
                                std::fprintf(ok ? stdout : stderr, "Sprite checks %s\n", ok ? "passed" : "failed");
                            });
        }

        void onDeviceReady() override
        {
            using namespace wgpu;
            auto atlas = makeAtlas(device());
            batch.reserve(capacity);
            instances = createBuffer(device(), BufferUsage::Storage | BufferUsage::CopyDst, capacity * sizeof(Quad));
            TextureDescriptor texture;
            texture.size = {W, H, 1};
            texture.format = TextureFormat::RGBA8Unorm;
            texture.usage = TextureUsage::RenderAttachment | TextureUsage::TextureBinding | TextureUsage::CopySrc;
            scene = device().CreateTexture(&texture);
            sceneView = scene.CreateView();
            auto module = createShader(device(), shader);
            sprites = pipeline("sprite", "sampleTile", texture.format, module, true);
            screen = pipeline("screen", "present", format(), module, false);
            BindGroupEntry bindings[2];
            bindings[0].binding = 0;
            bindings[0].textureView = atlas.CreateView();
            bindings[1].binding = 1;
            bindings[1].buffer = instances;
            BindGroupDescriptor desc;
            desc.layout = sprites.GetBindGroupLayout(0);
            desc.entryCount = 2;
            desc.entries = bindings;
            drawGroup = device().CreateBindGroup(&desc);
            bindings[0].textureView = sceneView;
            desc.layout = screen.GetBindGroupLayout(0);
            desc.entryCount = 1;
            screenGroup = device().CreateBindGroup(&desc);
            verify();
        }

        bool onKey(std::string_view code, bool pressed, bool repeat) override
        {
            if (code == "ArrowLeft")
                left = pressed;
            else if (code == "ArrowRight")
                right = pressed;
            else if (code == "ArrowUp")
                up = pressed;
            else if (code == "ArrowDown")
                down = pressed;
            else if (code == "Space")
            {
                if (pressed && !repeat)
                    paused = !paused;
            }
            else
                return false;
            return true;
        }

        void onMouse(double mx, double my, uint32_t buttons) override
        {
            if (!(buttons & 1) || paused || !width() || !height())
                return;
            const double scale = std::min(double(width()) / W, double(height()) / H);
            const float px = float((mx - width() * 0.5) / scale + W * 0.5);
            const float py = float((my - height() * 0.5) / scale + H * 0.5);
            if (std::abs(px - x - 108) > 1)
                flip = px < x + 108;
            x = std::clamp(px - 108, 0.0f, float(W - 216));
            y = std::clamp(py - 48, 0.0f, float(H - 100));
        }

        void onFocus(bool focused) override
        {
            if (!focused)
                left = right = up = down = false;
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            float dt = paused ? 0 : float(std::min(seconds - last, 0.1));
            last = seconds;
            time += dt;
            if (left != right && !paused)
                flip = left;
            x = std::clamp(x + (right - left) * dt * 180, 0.0f, float(W - 216));
            y = std::clamp(y + (down - up) * dt * 150, 0.0f, float(H - 100));
            compose();
            queue().WriteBuffer(instances, 0, batch.data(), batch.size() * sizeof(Quad));
            auto encoder = device().CreateCommandEncoder();
            drawPass(encoder, sceneView, false);
            drawPass(encoder, target, true);
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<Harbor>());
}
