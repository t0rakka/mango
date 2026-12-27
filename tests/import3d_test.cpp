/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cstddef>
#include <cstring>
#include <mango/image/surface.hpp>
#include <mango/import3d/import_gltf.hpp>
#include <mango/import3d/import_obj.hpp>
#include <mango/import3d/import_usd.hpp>
#include "core_test.hpp"

using namespace mango;
using namespace mango::import3d;

namespace
{
    bool checkTriangle(const Scene& scene)
    {
        CORE_CHECK(scene.meshes.size() == 1);
        const auto& mesh = *scene.meshes.front();
        CORE_CHECK(mesh.indices.size() == 3);
        CORE_CHECK(mesh.vertices.size() == 3);
        bool origin = false;
        bool right = false;
        bool top = false;
        for (auto index : mesh.indices)
        {
            CORE_CHECK(index < mesh.vertices.size());
            const auto& p = mesh.vertices[index].position;
            origin |= p.x == 0 && p.y == 0;
            right |= p.x == 1 && p.y == 0;
            top |= p.x == 0 && p.y == 0.5f;
        }
        CORE_CHECK(origin && right && top);
        return true;
    }

    bool obj()
    {
        ImportOBJ scene(filesystem::Path("data/import3d/"), "corners.obj.txt");
        CORE_CHECK(checkTriangle(scene));
        CORE_CHECK(scene.meshes.front()->flags & Vertex::Color);
        return true;
    }

    bool usd()
    {
        filesystem::Path path("data/import3d/");
        CORE_CHECK(checkTriangle(ImportUSD(path, "triangle.usda")));
        CORE_CHECK(checkTriangle(ImportUSD(path, "layer.usda")));
        return true;
    }

    bool deferredImages()
    {
        std::shared_ptr<SceneResources> resources;
        std::vector<ImageSource> images;
        {
            ImportGLTF scene(filesystem::Path("data/import3d/"), "embedded.gltf");
            resources = scene.resources;
            images = scene.images;
        }

        // Two views share a buffer. The middle image has its own data URI.
        CORE_CHECK(images.size() == 3);
        CORE_CHECK(images[0].memory.address == images[2].memory.address);
        for (const auto& source : images)
        {
            CORE_CHECK(source.isMemory());
            CORE_CHECK(source.extension == ".png");
            image::Bitmap bitmap(source.memory, source.extension);
            CORE_CHECK(bitmap.width == 1 && bitmap.height == 1);
        }
        return true;
    }

    bool weldSkin()
    {
        Mesh mesh;
        mesh.flags = Vertex::Position | Vertex::Joints | Vertex::Weights;
        auto& corners = mesh.triangles.emplace_back().vertex;
        // Different padding must not split identical corners, but weights must.
        constexpr size_t start = offsetof(Vertex, joint) + sizeof(Vertex::joint);
        constexpr size_t padding = offsetof(Vertex, weight) - start;
        if constexpr (padding > 0)
        {
            std::memset(reinterpret_cast<u8*>(&corners[0]) + start, 0, padding);
            std::memset(reinterpret_cast<u8*>(&corners[1]) + start, 0xff, padding);
        }
        corners[2].weight.x = 1;
        IndexedMesh indexed(mesh, 0);
        CORE_CHECK(indexed.vertices.size() == 2);
        CORE_CHECK(indexed.indices.size() == 3);
        CORE_CHECK(indexed.indices[0] == indexed.indices[1]);
        CORE_CHECK(indexed.indices[0] != indexed.indices[2]);
        return true;
    }

    bool mirroredUV()
    {
        IndexedMesh indexed;
        indexed.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord;
        indexed.vertices.resize(4);
        for (auto& vertex : indexed.vertices)
            vertex.normal.z = 1;
        indexed.vertices[1].position.x = 1;
        indexed.vertices[1].texcoord.x = 1;
        indexed.vertices[2].position.y = 1;
        indexed.vertices[2].texcoord.y = 1;
        indexed.vertices[3].position.y = 1;
        indexed.vertices[3].texcoord.y = -1;
        indexed.indices = { 0, 1, 2, 0, 1, 3 };

        Mesh mesh;
        mesh.flags = indexed.flags;
        mesh.triangles.resize(2);
        for (size_t i = 0; i < indexed.indices.size(); ++i)
            mesh.triangles[i / 3].vertex[i % 3] = indexed.vertices[indexed.indices[i]];

        mesh.computeTangents();
        indexed.computeTangents();
        CORE_CHECK(indexed.vertices.size() == 6);
        for (size_t i = 0; i < indexed.indices.size(); ++i)
        {
            const auto& a = mesh.triangles[i / 3].vertex[i % 3].tangent;
            CORE_CHECK(indexed.indices[i] < indexed.vertices.size());
            const auto& b = indexed.vertices[indexed.indices[i]].tangent;
            CORE_CHECK(a.x == 1 && b.x == 1);
            CORE_CHECK(a.w == (i < 3 ? 1 : -1) && a.w == b.w);
        }
        return true;
    }
}

int main(int argc, char* argv[])
{
    const test::Case cases[] =
    {
        { "obj", obj },
        { "usd", usd },
        { "deferred glTF images", deferredImages },
        { "weld skin", weldSkin },
        { "mirrored UV", mirroredUV },
    };
    return test::run_cases("import3d", cases, std::size(cases), argc, argv);
}
