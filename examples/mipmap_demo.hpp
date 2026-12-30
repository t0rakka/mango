/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>
#include <mango/math/math.hpp>

namespace mipmap_demo
{
    using namespace mango;
    using math::Matrix4x4;

    struct Vertex
    {
        float position[3];
        float uv[2];
    };

    inline void addFace(std::vector<Vertex>& vertices, std::vector<u16>& indices,
                        float ax, float ay, float az,
                        float bx, float by, float bz,
                        float cx, float cy, float cz,
                        float dx, float dy, float dz)
    {
        const u16 base = u16(vertices.size());
        vertices.push_back({ { ax, ay, az }, { 0.0f, 1.0f } });
        vertices.push_back({ { bx, by, bz }, { 1.0f, 1.0f } });
        vertices.push_back({ { cx, cy, cz }, { 1.0f, 0.0f } });
        vertices.push_back({ { dx, dy, dz }, { 0.0f, 0.0f } });
        indices.insert(indices.end(), { u16(base), u16(base + 1), u16(base + 2), u16(base + 2), u16(base + 3), u16(base) });
    }

    enum class Mode { Cubes, Zoom, Ground };

    struct Animation
    {
        bool slow = false;
        double elapsed = 0;
        double last = -1;

        float advance(double seconds)
        {
            if (last >= 0)
                elapsed += std::clamp(seconds - last, 0.0, 0.1) * (slow ? 0.175 : 1.3);
            last = seconds;
            return float(elapsed);
        }
    };

    constexpr u32 cubeIndices = 36;
    constexpr u32 groundFirst = cubeIndices;
    constexpr u32 zoomFirst = groundFirst + 6;

    constexpr float columns[] = { -0.58f, 0.0f, 0.58f };
    constexpr float farRow = 0.78f;

    inline void buildGeometry(std::vector<Vertex>& vertices, std::vector<u16>& indices)
    {
        const float n = -0.5f;
        const float p = 0.5f;
        addFace(vertices, indices, n, n, n,  p, n, n,  p, p, n,  n, p, n);
        addFace(vertices, indices, p, n, n,  p, n, p,  p, p, p,  p, p, n);
        addFace(vertices, indices, p, n, p,  n, n, p,  n, p, p,  p, p, p);
        addFace(vertices, indices, n, n, p,  n, n, n,  n, p, n,  n, p, p);
        addFace(vertices, indices, n, p, n,  p, p, n,  p, p, p,  n, p, p);
        addFace(vertices, indices, n, n, p,  p, n, p,  p, n, n,  n, n, n);

        // One continuous plane across all three scissor rectangles.
        const u16 base = u16(vertices.size());
        addFace(vertices, indices, -192, -0.6f, 0, 192, -0.6f, 0,
                                    192, -0.6f, -96, -192, -0.6f, -96);
        // Both quads face the camera. Reuse the cube's back face for the blit.
        std::reverse(indices.begin() + groundFirst, indices.end());
        indices.insert(indices.end(), { 0, 2, 1, 2, 0, 3 });
        for (u16 i = base; i < base + 4; ++i)
        {
            vertices[i].uv[0] *= 256;
            vertices[i].uv[1] *= 64;
        }
    }

    inline Matrix4x4 groundMatrix(float time, float aspect)
    {
        // Put the horizon just below the labels. Scroll by whole tile periods.
        const float x = 0.033f * aspect;
        return Matrix4x4::translate(0, 0, std::fmod(time * 0.3f, 1.5f))
            * Matrix4x4::frustumVK(-x, x, -0.060f, 0.006f, 0.1f, 100.0f);
    }

    inline Matrix4x4 zoomMatrix(int column)
    {
        // Use the first cube face as a textured quad. Magnify the rendered
        // pixels about the distant cube's center, keeping the pixel grid intact.
        constexpr float zoom = 6;
        return Matrix4x4::scale(2 * zoom, -2 * zoom, 1)
            * Matrix4x4::translate(2 * (column - 1) / 3.0f - zoom * columns[column],
                                   zoom * farRow, 1);
    }

    struct Rect
    {
        u32 x, y, width, height;
    };

    inline Rect stripe(int column, u32 width, u32 height, bool zoom)
    {
        const u32 x = width * column / 3;
        const u32 w = width * (column + 1) / 3 - x;
        const u32 h = zoom ? std::min(w, height) : height;
        return { x, (height - h) / 2, w, h };
    }

    inline Matrix4x4 cubeMatrix(int column, int row, float time, float aspect)
    {
        // Fit all three columns and rows even in portrait and ultrawide
        // windows. Use the same pixel scale on both axes.
        const float tx = std::max(0.58f, 0.30f * aspect);
        const float ty = tx / aspect;
        const float xfov = 2 * std::atan(tx);
        const float yfov = 2 * std::atan(ty);

        const float distance[3] = { 18.0f, 5.0f, 2.9f };
        const float row_ndc[3] = { farRow, 0.28f, -0.42f };
        const float z = distance[row];
        const float x = columns[column] * z * tx;
        const float y = row_ndc[row] * z * ty;

        Matrix4x4 model = Matrix4x4::scale(0.42f)
            * Matrix4x4::rotateXYZ(time * 0.35f, time * 0.45f, time * 0.10f)
            * Matrix4x4::translate(x, y, 0.0f);
        Matrix4x4 view = Matrix4x4::translate(0.0f, 0.0f, -z);
        return model * view * Matrix4x4::perspectiveVK(xfov, yfov, 0.1f, 50.0f);
    }
} // namespace mipmap_demo
