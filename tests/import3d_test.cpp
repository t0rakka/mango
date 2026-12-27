/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mango/image/surface.hpp>
#include <mango/import3d/import_3ds.hpp>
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

    bool studio()
    {
        // Four faces, one overlapping material assignment, two unassigned
        // faces, an empty point-flag chunk and a UV seam at the shared corner.
        Import3DS scene(filesystem::Path("data/import3d/"), "corner.3ds");
        CORE_CHECK(scene.meshes.size() == 1 && scene.materials.size() == 3);
        const auto& mesh = *scene.meshes[0];
        CORE_CHECK(mesh.indices.size() == 12 && mesh.primitives.size() == 3);
        CORE_CHECK(mesh.primitives[0].material == 2 && mesh.primitives[0].count == 6);
        CORE_CHECK(mesh.primitives[1].material == 0 && mesh.primitives[1].count == 3);
        CORE_CHECK(mesh.primitives[2].material == 1 && mesh.primitives[2].count == 3);
        for (const auto& v : mesh.vertices)
        {
            CORE_CHECK(std::abs(dot(v.normal, v.normal) - 1) < 0.0001f);
            CORE_CHECK(std::isfinite(v.texcoord.x) && std::isfinite(v.texcoord.y));
        }
        CORE_CHECK(mesh.vertices[mesh.indices[0]].normal.x == -1);
        // The 90 and 45 degree corners share a smoothing group across a UV seam.
        for (int corner : { 6, 9 })
        {
            const auto& n = mesh.vertices[mesh.indices[corner]].normal;
            CORE_CHECK(std::abs(n.y - 0.894427f) < 0.0001f && std::abs(2 * n.z + n.y) < 0.0001f);
        }

        const auto& red = scene.materials[0];
        CORE_CHECK(red.baseColorFactor.y == 0.25f && red.emissiveFactor.z == 0.25f);
        const auto& glass = scene.materials[1];
        CORE_CHECK(glass.twosided && glass.alphaMode == Material::AlphaMode::Blend);
        CORE_CHECK(glass.baseColorFactor.w == 0.75f && glass.roughnessFactor < 0.1f);
        CORE_CHECK(scene.images.size() == 2 && glass.opacity && glass.baseColor);
        CORE_CHECK(glass.emissive.image == glass.baseColor.image);
        CORE_CHECK(glass.baseColor.transform.scale.x == 2);
        CORE_CHECK(glass.baseColor.transform.offset.y == 0.25f);

        // Forward parent reference, a pivot affecting only the first instance,
        // and a second position key which must not replace the first pose.
        CORE_CHECK(scene.animations.empty() && scene.roots.size() == 1);
        const auto& root = scene.nodes.at(scene.roots[0]);
        CORE_CHECK(root.children.size() == 1);
        const auto& parent = scene.nodes.at(root.children[0]);
        CORE_CHECK(parent.name == "parent" && parent.children.size() == 1);
        const auto& object = scene.nodes.at(parent.children[0]);
        CORE_CHECK(object.name == "corner" && object.children.size() == 2);
        for (u32 child : object.children)
        {
            const auto& node = scene.nodes.at(child);
            CORE_CHECK(node.mesh == 0);
            const auto world = node.transform * object.transform * parent.transform * root.transform;
            const auto point = float32x3(-10, 0, 0) * world;
            CORE_CHECK(std::abs(point.x - (node.name == "copy" ? -19 : -15)) < 0.0001f);
        }
        return true;
    }

    bool mirroredStudio()
    {
        // A mirrored basis, nonuniform scaling, a quarter turn about source Z
        // and a master scale of two. There are no material groups.
        Import3DS scene(filesystem::Path("data/import3d/"), "mirror.3ds");
        CORE_CHECK(scene.meshes.size() == 1 && scene.meshes[0]->indices.size() == 3);
        CORE_CHECK(scene.materials.size() == 1 && scene.meshes[0]->primitives.at(0).material == 0);
        const auto& root = scene.nodes.at(scene.roots.at(0));
        const auto& node = scene.nodes.at(root.children.at(0));
        CORE_CHECK(node.mesh == 0 && node.name == "mirror");
        const auto point = float32x3(-11, 0, 0) * node.transform * root.transform;
        CORE_CHECK(std::abs(point.x) < 0.0001f && std::abs(point.z - 4) < 0.0001f);
        return true;
    }

    bool malformedStudio()
    {
        for (const char* name : { "bad-face.3ds", "bad-index.3ds", "bad-length.3ds", "bad-string.3ds", "bad-parent.3ds" })
        {
            try
            {
                Import3DS scene(filesystem::Path("data/import3d/"), name);
                CORE_CHECK(false);
            }
            catch (const Exception& e)
            {
                CORE_CHECK(std::string_view(e.what()).starts_with("[Import3DS]"));
            }
        }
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
        { "3ds", studio },
        { "3ds mirrored", mirroredStudio },
        { "3ds malformed", malformedStudio },
        { "usd", usd },
        { "deferred glTF images", deferredImages },
        { "weld skin", weldSkin },
        { "mirrored UV", mirroredUV },
    };
    return test::run_cases("import3d", cases, std::size(cases), argc, argv);
}
