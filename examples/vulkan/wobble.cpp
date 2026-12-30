/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#define MANGO_IMPLEMENT_MAIN
#include <mango/mango.hpp>
#include <mango/core/parallel.hpp>
#include <mango/vulkan/framebuffer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using namespace mango;
using namespace mango::image;
using namespace mango::math;
using namespace mango::vulkan;

namespace
{
    struct VulkanDemoArgs
    {
        bool info = false;
        bool validate = false;
    };

    inline
    void configureVulkanDemoParser(const CommandLine& commands, VulkanDemoArgs& args)
    {
        commands.usage("[options]");

        commands.flag("--info", "enable verbose info output",
            [&]()
            {
                args.info = true;
            });

        commands.flag("--validate", "enable Khronos validation layer",
            [&]()
            {
                args.validate = true;
            });
    }

    constexpr int width = 512;
    constexpr int height = 288;
    constexpr float tau = 6.283185307f;
    using RGB = float32x3;

    float saturate(float x)
    {
        return std::clamp(x, 0.0f, 1.0f);
    }

    float square(float x)
    {
        return x * x;
    }

    float fract(float x)
    {
        return x - std::floor(x);
    }

    float hash(u32 i)
    {
        i ^= i >> 16;
        i *= 0x7feb352du;
        i ^= i >> 15;
        i *= 0x846ca68bu;
        i ^= i >> 16;
        return float(i >> 8) * (1.0f / 16777216.0f);
    }

    float noise(float x)
    {
        const u32 i = u32(int(std::floor(x)));
        const float u = fract(x);
        return std::lerp(hash(i), hash(i + 1), u * u * (3 - 2 * u));
    }

    template <typename Function>
    void rows(int first, int last, Function draw)
    {
        parallel_for(first, last, [&](int begin, int end)
        {
            for (int y = begin; y < end; ++y)
                draw(y);
        }, 4);
    }

    float stars(int x, int y, float t)
    {
        float s = hash(u32(y * width + x));
        return s > 0.994f ? square((s - 0.994f) * 165) * (1.2f + std::sin(t * 3 + s * 5000)) : 0;
    }

    float grain(float x, float y, int period)
    {
        int ix = int(std::floor(x));
        int iy = int(std::floor(y));
        auto corner = [=](int dx, int dy)
        {
            return hash(((ix + dx) & (period - 1)) + 1024 * ((iy + dy) & (period - 1)));
        };
        float u = fract(x);
        float v = fract(y);
        u *= u * (3 - 2 * u);
        v *= v * (3 - 2 * v);
        return std::lerp(std::lerp(corner(0, 0), corner(1, 0), u),
                         std::lerp(corner(0, 1), corner(1, 1), u), v) - 0.5f;
    }

    // Use the same wind-bent silhouette for the tree and its shadow.
    template <typename Plot>
    void palm(float t, int base, int ground, float scale, float lean, Plot plot)
    {
        float depth = 0;
        auto stamp = [&](int x, int y, RGB color) { plot(x, y, depth, color); };
        float wind = std::sin(t * 1.7f + base);
        int trunk = int(188 * scale);
        int top = ground - trunk;
        int crown = base;
        for (int i = 0; i <= trunk; ++i)
        {
            float h = float(i) / trunk;
            crown = base + int(scale * (lean * h + 24 * std::sin(3.14f * h) + 2 * h * wind));
            float radius = scale * (5 + 7 * square(1 - h));
            for (int j = -int(radius); j <= int(radius); ++j)
            {
                float light = square(0.5f + 0.5f * j / radius);
                float band = fract((i + 2 * light) / (7 * scale));
                RGB bark = RGB(0.36f, 0.16f, 0.065f) * ((0.21f + light) * (0.34f + band));
                stamp(crown + j, ground - i, bark + RGB(0.018f, 0.026f, 0.04f));
                if (i == 0 && std::abs(j) < radius * 0.8f)
                    stamp(crown + j, ground + 1, bark);
            }
        }

        // Fan out from the crown. Upright spears sit behind the broad,
        // older fronds that bend down under their own weight.
        struct Frond
        {
            float reach, arch, drop, breadth, light;
        };
        constexpr Frond fronds[] =
        {
            { -55,  42, -39, 26, 0.72f },
            {  78,  45, -44, 32, 0.91f },
            { -126, 36,  -7, 37, 1.14f },
            {  127, 40,   7, 36, 1.25f },
            { -102, 20,  38, 40, 0.76f },
            {  102, 22,  53, 38, 0.80f },
            { -57,  14,  70, 32, 0.48f },
            {  42,  12,  66, 29, 0.54f },
        };
        for (const auto& leaf : fronds)
        {
            float side = leaf.reach > 0 ? 1 : -1;
            float seed = base + leaf.reach;
            float gust = std::sin(t * 1.9f + seed);
            float reach = leaf.reach * (0.91f + 0.17f * hash(u32(int(seed))));
            float drop = leaf.drop + 6 * gust + 9 * std::cos(seed);
            float arch = leaf.arch + 4 * wind;
            // Fronds pointing towards the viewer land farther down the beach.
            float tipDepth = scale * (-0.065f * leaf.drop + 3 * gust);
            // Leave room for each broad blade to show its central fold.
            int blades = int(std::abs(reach) * 0.24f) + 8;
            for (int j = blades; j > 0; --j)
            {
                float u = float(j) / blades;
                depth = tipDepth * u;
                float spread = std::sin(3.141593f * u);
                float x = crown + scale * (reach * u + 3 * wind * u * u);
                float y = top + scale * (drop * u - 4 * arch * u * (1 - u));
                float split = hash(u32(int(seed) * 317 + j));
                float length = scale * leaf.breadth * (0.16f + spread) * (0.70f + 0.44f * split);
                // On drooping fronds the leaflets hang back towards the trunk.
                float bend = side * (0.28f + 0.51f * u + 0.18f * split - 0.012f * leaf.drop) + 0.14f * gust;
                float light = leaf.light * (0.64f + 0.5f * split);
                RGB green = lerp(RGB(0.008f, 0.058f, 0.046f), RGB(0.13f, 0.66f, 0.058f), square(light * 0.79f));
                for (float k = 0; k < length; k += 0.5f)
                {
                    float f = k / length;
                    int px = int(x + k * bend * (1.25f - 0.33f * f));
                    int py = int(y + k * (0.48f + 0.61f * f));
                    RGB blade = green * (1.28f - 0.82f * f);
                    float taper = saturate(k * 0.19f) * (1 - f * f * f);
                    int radius = int(scale * (3.8f + split) * taper);
                    for (int b = -radius; b <= radius; ++b)
                        stamp(px + b, py, blade * (b * side < 0 ? 0.67f : 1.08f));
                }
            }

            // Trace the rib after the blades so the curved spine stays unbroken.
            for (int j = 0; j < 420; ++j)
            {
                float u = j / 420.0f;
                depth = tipDepth * u;
                int x = crown + int(scale * (reach * u + 3 * wind * u * u));
                int y = top + int(scale * (drop * u - 4 * arch * u * (1 - u)));
                stamp(x, y, RGB(0.19f, 0.36f, 0.047f) * (leaf.light * (1 - 0.74f * u)));
            }
        }
    }

    void tradeWinds(RGB* pixels, float t)
    {
        constexpr int horizon = 146;
        constexpr float glintX = 291;
        rows(0, horizon, [&](int y)
        {
            float h = float(y) / horizon;
            for (int x = 0; x < width; ++x)
            {
                float u = (x - 3 * t) / 66;
                float v = y / 30.0f;
                float cloud = grain(u, v, 64) + 0.48f * grain(u * 2, v * 2, 128)
                    + 0.24f * grain(u * 5, v * 5, 256) + 0.1f * grain(u * 11, v * 11, 512);
                RGB sky = lerp(RGB(0.82f, 2.64f, 5.2f), RGB(1.7f, 4.7f, 6), h);
                sky += RGB(3.2f, 3.2f, 2.6f) * square(saturate(3.8f * (cloud - 0.26f)));
                pixels[y * width + x] = sky;
            }
        });

        // Stacks of limestone rise out of the bay. Vertical fluting under
        // the vegetation gives the sunlit faces a different grain to the tops.
        auto cliff = [&](int center, int span, int peak, float haze)
        {
            for (int x = std::max(0, center - span); x < std::min(width, center + span); ++x)
            {
                float u = float(x - center) / span;
                float ridge = std::pow(1 - std::abs(u), 0.28f);
                float top = horizon - peak * ridge * (0.72f + 0.34f * noise(x * 0.071f + center)) - 4 * noise(x);
                for (int y = int(top); y < horizon; ++y)
                {
                    float grit = grain(x / 4.0f, y / 9.0f, 256);
                    float flute = noise(x * 0.17f + y * 0.025f) + 0.5f * noise(x + y * 0.04f);
                    float light = saturate(0.52f - u * 0.46f + grit * 0.47f);
                    RGB rock = RGB(0.11f, 0.21f, 0.28f) + RGB(1.65f, 1.24f, 0.82f) * (square(light) * flute);
                    if (y - top < peak * (0.08f + 0.27f * grit + 0.15f * flute) || y > horizon - 7 - grit * 9)
                        rock = RGB(0.022f, 0.12f, 0.115f) + RGB(0.25f, 0.55f, 0.033f) * (square(light) * flute);
                    rock *= 0.72f + 0.54f * hash(y * width + x);
                    pixels[y * width + x] = lerp(rock, RGB(0.55f, 1.65f, 2.28f), haze);
                }
            }
        };
        cliff(77, 120, 45, 0.48f);
        cliff(388, 78, 35, 0.54f);
        cliff(361, 19, 51, 0.16f);
        cliff(470, 79, 95, 0.035f);
        cliff(506, 42, 116, 0.01f);
        cliff(25, 99, 64, 0.09f);

        struct Tree
        {
            int base, ground;
            float scale, lean;
        };
        constexpr Tree trees[] = { {29, 229, 0.76f, -23}, {42, 257, 1, 82}, {528, 299, 1.26f, -48} };

        // Project the silhouettes onto the beach. A shared mask keeps overlapping
        // leaves from darkening the same patch of sand more than once.
        constexpr int first = 224;
        std::array<u8, width * (height - first)> shade {};
        for (auto tree : trees)
        {
            if (tree.ground >= height)
                continue;
            palm(t, tree.base, tree.ground, tree.scale, tree.lean, [&](int x, int y, float depth, RGB)
            {
                float elevation = float(tree.ground - y);
                int sx = int(x + elevation * 0.34f);
                int sy = tree.ground + int(elevation * 0.114f + depth);
                if (unsigned(sx) < width && sy >= first && sy < height)
                    shade[(sy - first) * width + sx] = 1;
            });
        }

        rows(horizon, height, [&](int y)
        {
            float d = float(y - horizon) / (height - horizon);
            for (int x = 0; x < width; ++x)
            {
                float beach = 233 - 38 * std::cos(x * 0.009f) + 6 * std::sin(t * 1.8f + x * 0.035f);
                float ripple = grain(x / (6 + d * 26) + t, 3 * std::sqrt(y - horizon + 1.0f) - t, 256);
                float fine = noise(y * 113 + x * 0.21f + 1.7f * t);
                float shore = beach - y + 7 * ripple + 2 * fine;
                float sparkle = square(saturate(5 * (fine + ripple - 0.98f)));
                RGB sand = RGB(4.9f, 2.73f, 1.15f) * (0.86f + 0.28f * hash(y * width + x));
                if (y >= first + 1)
                {
                    // Soften the projected edges before blending the sand with the surf.
                    int coverage = 0;
                    for (int j = -1; j <= 1; ++j)
                    {
                        int row = (std::min(y + j, height - 1) - first) * width;
                        for (int i = -2; i <= 2; ++i)
                            coverage += shade[row + std::clamp(x + i, 0, width - 1)];
                    }
                    float shadow = coverage / 15.0f;
                    for (auto tree : trees)
                    {
                        float dx = (x - tree.base) / (26 * tree.scale);
                        float dy = (y - tree.ground) / (5 * tree.scale);
                        shadow = std::max(shadow, 1 - dx * dx - dy * dy);
                    }
                    sand *= lerp(RGB(1), RGB(0.16f, 0.25f, 0.44f), shadow);
                }
                float shallow = saturate((y - horizon) / (beach - horizon));
                RGB sea = lerp(RGB(0.016f, 0.33f, 1.18f), RGB(0.055f, 3.5f, 2.37f), std::sqrt(shallow));
                sea *= 0.87f + 0.68f * ripple + 0.34f * fine;
                int sy = horizon - 1 - std::clamp(int(1.3f * (y - horizon) + 21 * ripple), 0, horizon - 1);
                int sx = std::clamp(x + int(ripple * 18), 0, width - 1);
                sea += pixels[sy * width + sx] * (0.22f * square(1 - shallow));
                sea += RGB(6, 6, 5) * sparkle * (0.13f + 1 / (1 + square((x - glintX) / 41.0f)));
                RGB color = lerp(sand, sea, saturate((shore + 4) / 26));
                float crest = fract((shore + t * 9) / 25);
                if (shore > 0 && (shore < 2 + 4 * fine || (crest < 0.07f && shallow + ripple > 0.78f)))
                    color += RGB(5, 7, 7) * (0.32f + fine);
                pixels[y * width + x] = color;
            }
        });

        // A small flock glides through the gap between the cliffs.
        for (int i = 0; i < 5; ++i)
        {
            int cx = int(fract(0.43f + t * 0.026f + 0.035f * i) * (width + 20)) - 10;
            int cy = int(89 + 29 * hash(i + 8) + 4 * std::sin(t + i));
            float wing = std::sin(t * 4 + 7 * i);
            for (int j = -5; j <= 5; ++j)
            {
                int y = cy - int(2 * std::sin(0.63f * std::abs(j)) + 0.45f * std::abs(j) * wing);
                if (unsigned(cx + j) < width)
                    pixels[y * width + cx + j] = RGB(0.045f, 0.14f, 0.24f);
            }
        }

        for (auto tree : trees)
        {
            palm(t, tree.base, tree.ground, tree.scale, tree.lean, [&](int x, int y, float, RGB color)
            {
                if (unsigned(x) < width && unsigned(y) < height)
                    pixels[y * width + x] = color;
            });
        }
    }

    // Environment map evaluated from the reflected view vector.
    RGB chrome(float32x3 n, float t)
    {
        float32x3 r = n * (2 * n.z) - float32x3(0, 0, 1);
        float h = r.y + 0.23f * r.x + 0.17f * std::sin(t + r.z * 4);
        // A midnight blue environment with narrow strips of reflected sky.
        RGB color = h < 0 ? RGB(0.002f, 0.023f, 0.21f) * (1.5f + h) :
            RGB(0.001f, 0.009f, 0.071f) * (0.2f + h);
        color += RGB(0.64f, 1.64f, 5.2f) / (1 + square((h + 0.23f) * 28));
        color += RGB(0.012f, 0.18f, 2.8f) / (1 + square((h - 0.59f) * 18));
        color += RGB(0.02f, 0.32f, 2.2f) / (1 + square((r.x + 0.78f) * 24));
        color += RGB(1.8f, 3.4f, 8) / (1 + square((r.x - 0.84f) * 52));
        return color + RGB(0.022f, 0.51f, 2.8f) * square(square(1 - n.z));
    }

    // Orthographic trefoil. Intersect each scanline with short pieces of the
    // swept tube, keeping only the nearest surface at each pixel.
    void quicksilver(RGB* pixels, float t)
    {
        constexpr int segments = 256;
        constexpr float radius = 23;
        std::array<float32x3, segments + 1> path;
        const float tilt = 0.78f * std::sin(t * 0.59f);
        const float roll = t * 0.42f;
        for (int i = 0; i <= segments; ++i)
        {
            float a = tau * i / segments;
            float r = 76 + 38 * std::cos(3 * a);
            float x = r * std::sin(2 * a + roll);
            float y = -r * std::cos(2 * a + roll);
            float z = 47 * std::sin(3 * a);
            path[i] = float32x3(256 + x, 144 + y * std::cos(tilt) - z * std::sin(tilt),
                                y * std::sin(tilt) + z * std::cos(tilt));
        }

        // Smooth the cylinder normals at the joins with the curve tangents.
        std::array<float32x3, segments + 1> tangent;
        for (int i = 0; i <= segments; ++i)
            tangent[i] = normalize(path[(i + 1) % segments] - path[(i + segments - 1) % segments]);

        // Orbiting lights pass behind the knot on the far half of the orbit.
        std::array<float32x3, 5> lights;
        for (int i = 0; i < 5; ++i)
        {
            float a = t * 1.37f + tau * i / 5;
            lights[i] = float32x3(256 + 188 * std::cos(a), 144 + 40 * std::sin(a) - 46 * std::cos(a),
                                  161 * std::sin(a));
        }

        rows(0, height, [&](int y)
        {
            std::array<float, width> depth;
            depth.fill(-1000);
            std::array<float32x3, width> normal;
            for (int i = 0; i < segments; ++i)
            {
                const auto& a = path[i];
                const auto& b = path[i + 1];
                if (y < std::min(a.y, b.y) - radius || y > std::max(a.y, b.y) + radius)
                    continue;

                const float32x3 v = b - a;
                float xy = std::max(0.000001f, v.x * v.x + v.y * v.y);
                float len2 = xy + v.z * v.z;
                int left = int(std::min(a.x, b.x) - radius);
                int right = int(std::max(a.x, b.x) + radius);
                for (int x = left; x <= right; ++x)
                {
                    // Maximise z along the segment, including the spherical caps.
                    float u = ((x - a.x) * v.x + (y - a.y) * v.y) / xy;
                    float dist2 = square(x - a.x - u * v.x) + square(y - a.y - u * v.y);
                    if (dist2 >= radius * radius)
                        continue;
                    u = saturate(u + v.z * std::sqrt((radius * radius - dist2) / (xy * len2)));
                    float32x3 center = a + v * u;
                    float dx = x - center.x;
                    float dy = y - center.y;
                    float dz2 = radius * radius - dx * dx - dy * dy;
                    if (dz2 <= 0)
                        continue;
                    float dz = std::sqrt(dz2);
                    if (center.z + dz > depth[x])
                    {
                        depth[x] = center.z + dz;
                        float32x3 n(dx, dy, dz);
                        float32x3 axis = normalize(tangent[i] + (tangent[i + 1] - tangent[i]) * u);
                        normal[x] = normalize(n - axis * dot(n, axis));
                    }
                }
            }

            for (const auto& light : lights)
            {
                float size = 10 + light.z * 0.033f;
                float dy = y - light.y;
                if (std::abs(dy) > size)
                    continue;
                for (int x = int(light.x - size); x <= light.x + size; ++x)
                {
                    float dx = x - light.x;
                    float dz2 = size * size - dx * dx - dy * dy;
                    if (dz2 > 0 && light.z > depth[x])
                    {
                        depth[x] = light.z;
                        normal[x] = float32x3(dx, dy, std::sqrt(dz2)) / size;
                    }
                }
            }

            for (int x = 0; x < width; ++x)
            {
                float dx = x - 256;
                float dy = y - 144;
                float r = std::sqrt(dx * dx + dy * dy);
                RGB color = RGB(0.004f, 0.002f, 0.028f) + RGB(0.005f, 0.035f, 0.23f) / (1 + square((r - 108) / 46));
                color += RGB(0.055f, 0.45f, 2.45f) / (1 + square((r - 125) * 2));
                color += RGB(0.15f, 0.65f, 2) * stars(x, y, t);
                if (depth[x] > -1000)
                    color = chrome(normal[x], t) * (0.85f + 0.003f * depth[x]);
                pixels[y * width + x] = color;
            }
        });
    }

    // Build a seamless relief map once. The joints, mineral stains and fine
    // pits all wrap in both directions as the camera travels down the tunnel.
    struct Masonry
    {
        static constexpr int size = 2048;
        // RG holds signed surface slopes, B the stone value and A the mineral tint.
        using Texel = std::array<u8, 4>;
        std::array<std::vector<Texel>, 7> levels;

        Masonry()
        {
            auto& stone = levels[0];
            stone.resize(size * size);
            std::vector<float> relief(size * size);
            rows(0, size, [&](int y)
            {
                for (int x = 0; x < size; ++x)
                {
                    float u = float(x) / size;
                    float v = float(y) / size;
                    float veins = grain(u * 8, v * 8, 8);
                    float grit = grain(u * 64, v * 64, 64) + 0.55f * grain(u * 128, v * 128, 128)
                        + 0.36f * grain(u * 256, v * 256, 256) + 0.22f * grain(u * 512, v * 512, 512);
                    float sand = hash(y * size + x) - 0.5f;
                    float course = v * 14 + 0.08f * veins + 0.025f * grit;
                    int row = int(std::floor(course + 14)) % 14;
                    float block = u * 16 + hash(row) + 0.065f * grit;
                    u32 id = row * 16 + int(std::floor(block + 16)) % 16;
                    float dx = (0.5f - std::abs(fract(block) - 0.5f)) * (size / 16.0f);
                    float dy = (0.5f - std::abs(fract(course) - 0.5f)) * (size / 14.0f);
                    float edge = std::min(dx, dy) - 1.5f + sand - 9 * square(grit);
                    float bevel = 1 - square(1 - saturate(edge / 8));
                    // Copper seams follow a fractured, layered basalt surface.
                    float strata = grain(u * 16 + veins, v * 16 + veins, 16);
                    float fault = std::abs(strata + 0.115f * grit + 0.29f * veins + 0.24f * hash(id) - 0.12f);
                    float mineral = 0.48f / (1 + square(fault * 19)) + 0.52f / (1 + square(fault * 97));
                    float value = 0.42f + 0.34f * hash(id + 17) + 0.43f * grit + 0.19f * sand + 0.38f * veins;
                    relief[y * size + x] = bevel * (6 + hash(id) + 2.7f * grit + 0.41f * sand - 1.8f * mineral);
                    auto& texel = stone[y * size + x];
                    texel[2] = u8(255 * saturate(value) * (0.08f + 0.92f * bevel));
                    texel[3] = u8(255 * saturate(mineral));
                }
            });

            // Store derivatives instead of baked light so the highlights can move.
            rows(0, size, [&](int y)
            {
                for (int x = 0; x < size; ++x)
                {
                    auto h = [&](int dx, int dy)
                    {
                        return relief[((y + dy) & (size - 1)) * size + ((x + dx) & (size - 1))];
                    };
                    auto& texel = stone[y * size + x];
                    texel[0] = u8(std::clamp(128 + 32 * (h(-1, 0) - h(1, 0)), 0.0f, 255.0f));
                    texel[1] = u8(std::clamp(128 + 32 * (h(0, -1) - h(0, 1)), 0.0f, 255.0f));
                }
            });

            for (size_t i = 1; i < levels.size(); ++i)
            {
                int side = size >> i;
                levels[i].resize(side * side);
                const auto& src = levels[i - 1];
                rows(0, side, [&](int y)
                {
                    for (int x = 0; x < side; ++x)
                    {
                        int k = y * 4 * side + 2 * x;
                        for (int c = 0; c < 4; ++c)
                        {
                            int sum = src[k][c] + src[k + 1][c] + src[k + 2 * side][c] + src[k + 2 * side + 1][c];
                            levels[i][y * side + x][c] = u8((sum + 2) / 4);
                        }
                    }
                });
            }
        }

        float32x4 sample(float u, float v, int level) const
        {
            int side = size >> level;
            float x = fract(u) * side - 0.5f + side;
            float y = fract(v) * side - 0.5f + side;
            auto texel = [&](int dx, int dy)
            {
                const auto& p = levels[level][((int(y) + dy) & (side - 1)) * side + ((int(x) + dx) & (side - 1))];
                return float32x4(p[0], p[1], p[2], p[3]);
            };
            return lerp(lerp(texel(0, 0), texel(1, 0), fract(x)),
                        lerp(texel(0, 1), texel(1, 1), fract(x)), fract(y));
        }
    };

    void slipstream(RGB* pixels, float t)
    {
        static const Masonry wall;
        float cx = 256 + 66 * std::sin(t * 0.73f);
        float cy = 144 + 38 * std::cos(t * 0.91f);
        rows(0, height, [&](int y)
        {
            for (int x = 0; x < width; ++x)
            {
                float dx = x - cx;
                float dy = y - cy;
                float r = std::sqrt(dx * dx + dy * dy + 1);
                float z = 285 / r;
                float angle = std::atan2(dy, dx);
                float u = angle / tau + 0.067f * std::sin(z + t) + t * 0.045f;
                float v = z * 0.16f + t * 0.19f;

                // The projected depth gradient grows quadratically towards the centre.
                float footprint = Masonry::size * 0.16f * z / r;
                float lod = std::clamp(std::log2(footprint), 0.0f, float(wall.levels.size() - 1));
                int level = int(lod);
                float32x4 rock = wall.sample(u, v, level);
                if (lod > level)
                    rock = lerp(rock, wall.sample(u, v, level + 1), fract(lod));

                // Tangent frame: around the wall, along the tunnel, towards its axis.
                float32x3 n = normalize(float32x3(rock.x - 128, rock.y - 128, 49));
                float a = angle + 1.1f + 0.88f * std::sin(z + t);
                float32x3 light = normalize(float32x3(-0.74f * std::sin(a), 1.86f - z, 1 - 0.74f * std::cos(a)));
                float32x3 view = normalize(float32x3(0, -z, 1));
                float diffuse = saturate(dot(n, light));
                float specular = saturate(dot(n, normalize(light + view)));
                // Blinn-Phong exponent 32 keeps a narrow glint on worn edges.
                specular = square(square(square(square(square(specular)))));
                float beam = 0.22f + 1.5f * square(0.5f + 0.5f * std::cos(a));
                float falloff = 1 / (1 + square(square(z / 3.4f)));
                RGB tint = lerp(RGB(0.15f, 0.185f, 0.235f), RGB(2.85f, 0.86f, 0.14f), rock.w / 255.0f);
                RGB ambient(0.18f, 0.28f, 0.42f);
                RGB sun(1.98f, 1.68f, 1.41f);
                RGB color = tint * (ambient + sun * (beam * diffuse));
                color += RGB(3.9f, 3.65f, 3.32f) * (specular * beam * diffuse);
                pixels[y * width + x] = color * (rock.z / 255.0f * falloff);
            }
        });
    }

    struct Scene
    {
        const char* name;
        void (*draw)(RGB*, float);
    };

    constexpr Scene scenes[] =
    {
        { "Trade Winds", tradeWinds },
        { "Quicksilver", quicksilver },
        { "Slipstream", slipstream },
    };

    void printBanner()
    {
        constexpr auto border = "+----------------------------------------------------------+";
        printLine(border);
        printLine("|{:^58}|", "W O B B L E");
        printLine("|{:^58}|", "VulkanFramebuffer CPU rendering example");
        printLine("|{:^58}|", fmt::format("{} x {}  /  Float RGBA  /  Vulkan presentation", width, height));
        printLine(border);
        printLine("|{:^58}|", fmt::format("[1] {}   [2] {}   [3] {}", scenes[0].name, scenes[1].name, scenes[2].name));
        printLine(border);
        printLine("|  Left / Right   Change scene          A     Auto cycle   |");
        printLine("|  Space          Pause / resume        F     Fullscreen   |");
        printLine("|                                       Esc   Quit         |");
        printLine(border);
    }

    // Separable bloom in linear light. Keep the centre sample sharp.
    struct Renderer
    {
        std::vector<RGB> pixels = std::vector<RGB>(width * height);
        std::vector<RGB> blur = std::vector<RGB>(width * height);

        void render(const Surface& surface, int scene, float time, float brightness)
        {
            scenes[scene].draw(pixels.data(), time);
            rows(0, height, [&](int y)
            {
                for (int x = 0; x < width; ++x)
                {
                    RGB sum(0);
                    for (int i = -6; i <= 6; ++i)
                        sum += pixels[y * width + std::clamp(x + i, 0, width - 1)] * float(7 - std::abs(i));
                    blur[y * width + x] = sum / 49.0f;
                }
            });
            rows(0, height, [&](int y)
            {
                auto* out = surface.address<float32x4>(0, y);
                for (int x = 0; x < width; ++x)
                {
                    RGB sum(0);
                    for (int i = -6; i <= 6; ++i)
                        sum += blur[std::clamp(y + i, 0, height - 1) * width + x] * float(7 - std::abs(i));
                    float vignette = 1 - 0.24f * (square((x - 256) / 256.0f) + square((y - 144) / 144.0f));
                    RGB c = (pixels[y * width + x] + sum * (0.39f / 49)) * (brightness * vignette);
                    out[x] = float32x4(c.x, c.y, c.z, 1);
                }
            });
        }
    };
}

class WobbleWindow : public VulkanFramebuffer
{
    Renderer m_renderer;
    int m_scene = 0;
    bool m_auto = true;
    bool m_paused = false;
    double m_time = 0;
    double m_elapsed = 0;
    int m_frames = 0;

public:
    explicit WobbleWindow(VulkanContext& context)
        : VulkanFramebuffer(context, width, height, RGBA_FLOAT)
    {
        setExposure(1);
        setWindowSize(width * 2, height * 2);
    }

    void onKeyPress(Keycode key, u32) override
    {
        switch (key)
        {
            case KEYCODE_ESC: requestQuit(); return;
            case KEYCODE_F: toggleFullscreen(); return;
            case KEYCODE_SPACE: m_paused = !m_paused; return;
            case KEYCODE_A:
                m_auto = !m_auto;
                if (m_auto)
                    m_time = 0;
                return;
            case KEYCODE_1: m_scene = 0; break;
            case KEYCODE_2: m_scene = 1; break;
            case KEYCODE_3: m_scene = 2; break;
            case KEYCODE_LEFT: m_scene = (m_scene + 2) % 3; break;
            case KEYCODE_RIGHT: m_scene = (m_scene + 1) % 3; break;
            default: return;
        }
        m_auto = false;
        m_time = 0;
    }

    void onFrame(const FrameInfo& info) override
    {
        constexpr double duration = 16;
        if (!m_paused)
            m_time += info.dt;
        if (m_auto && m_time >= duration)
        {
            m_scene = (m_scene + 1) % 3;
            m_time = 0;
        }
        ++m_frames;
        m_elapsed += info.dt;
        if (m_elapsed > 0.25)
        {
            setTitle(fmt::format("Wobble  |  {}  |  {}  |  {:.0f} fps  |  1-3 select   A auto   Space pause   F fullscreen",
                scenes[m_scene].name, m_paused ? "Paused" : m_auto ? "Auto" : "Manual", m_frames / m_elapsed));
            m_frames = 0;
            m_elapsed = 0;
        }

        float fade = m_auto && !m_paused ? saturate(float(std::min(m_time, duration - m_time)) * 2) : 1;
        Surface s = lock();
        m_renderer.render(s, m_scene, float(m_time), fade);
        unlock();
        present(VulkanFramebuffer::FILTER_NEAREST);
    }
};

int mangoMain(const mango::CommandLine& commands)
{
    VulkanDemoArgs args;
    configureVulkanDemoParser(commands, args);

    if (!commands.parse())
    {
        return 1;
    }

    printBanner();

    if (args.info)
    {
        printEnable(Print::Info, true);
    }

    std::vector<const char*> enabledLayers;

    if (args.validate)
    {
        enabledLayers.push_back("VK_LAYER_KHRONOS_validation");
    }

    std::vector<const char*> enabledExtensions = requiredSurfaceExtensions();

    InstanceExtensionProperties instanceExtensionProperties;
    if (instanceExtensionProperties.contains(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
    {
        enabledExtensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    }

    VkApplicationInfo applicationInfo =
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "wobble",
        .applicationVersion = 1,
        .pEngineName = "mango",
        .engineVersion = 1,
        .apiVersion = VK_MAKE_VERSION(1, 3, 0),
    };

    Instance instance(applicationInfo, enabledLayers, enabledExtensions);
    VulkanContext ctx(instance);
    WobbleWindow window(ctx);

    EventLoopConfig config;
    config.mode = FrameMode::Continuous;
    config.trackDisplayRefreshRate = true;
    config.waitForFrame = true;

    EventLoop loop;
    loop.attach(window, config);
    loop.run();

    return 0;
}
