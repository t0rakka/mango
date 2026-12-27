/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2024 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <mango/core/hash.hpp>
#include <mango/core/hash_map.hpp>
#include <mango/image/surface.hpp>
#include <mango/math/spline.hpp>
#include <mango/import3d/mesh.hpp>

namespace
{
    using namespace mango;
    using namespace mango::import3d;

    // dP = T du + B dv on a triangle. Cramer's rule is the unique solution.
    static bool triangleDerivatives(const Vertex& v0, const Vertex& v1, const Vertex& v2,
        float32x3& sdir, float32x3& tdir, int& side)
    {
        const float32x3 e1 = v1.position - v0.position;
        const float32x3 e2 = v2.position - v0.position;
        const float s1 = v1.texcoord.x - v0.texcoord.x;
        const float t1 = v1.texcoord.y - v0.texcoord.y;
        const float s2 = v2.texcoord.x - v0.texcoord.x;
        const float t2 = v2.texcoord.y - v0.texcoord.y;
        const float denom = s1 * t2 - s2 * t1;
        if (denom == 0.0f)
            return false;

        const float r = 1.0f / denom;
        sdir = (e1 * t2 - e2 * t1) * r;
        tdir = (e2 * s1 - e1 * s2) * r;
        side = denom < 0.0f ? 1 : 0;
        return true;
    }

    // T ⟂ N, and w so that cross(N, T) * w points the same way as dP/dv.
    static float32x4 orthogonalFrame(const float32x3& normal, const float32x3& sdir, const float32x3& tdir)
    {
        float32x3 aligned = sdir - normal * dot(normal, sdir);
        const float len2 = square(aligned);
        if (len2 > 1.0e-12f)
            aligned = aligned * (1.0f / std::sqrt(len2));
        else
            aligned = float32x3(1.0f, 0.0f, 0.0f);

        const float w = dot(cross(normal, sdir), tdir) < 0.0f ? -1.0f : 1.0f;
        return float32x4(aligned.x, aligned.y, aligned.z, w);
    }

    struct FrameKey
    {
        float px, py, pz;
        float nx, ny, nz;
        float u, v;
    };

    static_assert(sizeof(FrameKey) == sizeof(float) * 8);

    struct FrameHash
    {
        size_t operator () (const FrameKey& key) const
        {
            return size_t(xx3hash64(0, { reinterpret_cast<const u8*>(&key), sizeof(key) }));
        }
    };

    static bool operator == (const FrameKey& a, const FrameKey& b)
    {
        return std::memcmp(&a, &b, sizeof(FrameKey)) == 0;
    }

    static FrameKey frameKey(const Vertex& vertex)
    {
        return
        {
            vertex.position.x, vertex.position.y, vertex.position.z,
            vertex.normal.x, vertex.normal.y, vertex.normal.z,
            vertex.texcoord.x, vertex.texcoord.y,
        };
    }

    struct FrameAccum
    {
        float32x3 tangent[2] = { float32x3(0.0f), float32x3(0.0f) };
        float32x3 bitangent[2] = { float32x3(0.0f), float32x3(0.0f) };
    };

} // namespace

namespace mango::import3d
{

    static
    constexpr float pi2 = float(math::pi * 2.0);

    // --------------------------------------------------------------------
    // texture
    // --------------------------------------------------------------------

    Texture createTexture(const filesystem::Path& path, const std::string& filename)
    {
        std::shared_ptr<image::Bitmap> texture;

        if (filename.empty())
        {
            return texture;
        }

        filesystem::File file(path, filename);

        image::Format format(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8);
        texture = std::make_shared<image::Bitmap>(file, filename, format);

        return texture;
    }

    Texture createTexture(ConstMemory memory)
    {
        image::Format format(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8);
        std::shared_ptr<image::Bitmap> texture = std::make_shared<image::Bitmap>(memory, "", format);

        return texture;
    }

    void Mesh::computeTangents()
    {
        if (flags & Vertex::Tangent)
        {
            // already have tangents
            return;
        }

        if (!(flags & Vertex::Normal) || !(flags & Vertex::Texcoord))
        {
            // normals and texcoords are required for tangents
            return;
        }

        // Opposite UV orientations stay in separate bins so a mirrored shell
        // does not cancel the tangent. The later weld keeps those vertices apart.
        // Save the bin indices and UV orientation so the second pass does
        // not need to recompute derivatives or hash the same corners again.
        struct TriangleFrame
        {
            u32 bin[3];
            int side;
        };

        FlatHashMap<FrameKey, u32, FrameHash> index;
        index.reserve(triangles.size());
        std::vector<FrameAccum> bins;
        bins.reserve(triangles.size());
        std::vector<TriangleFrame> frames(triangles.size());

        for (size_t t = 0; t < triangles.size(); ++t)
        {
            const Triangle& triangle = triangles[t];
            TriangleFrame& frame = frames[t];
            float32x3 sdir, tdir;
            if (!triangleDerivatives(triangle.vertex[0], triangle.vertex[1], triangle.vertex[2], sdir, tdir, frame.side))
            {
                frame.side = -1;
                continue;
            }

            for (int i = 0; i < 3; ++i)
            {
                auto [it, inserted] = index.try_emplace(frameKey(triangle.vertex[i]), u32(bins.size()));
                if (inserted)
                    bins.emplace_back();

                frame.bin[i] = it->second;
                FrameAccum& bin = bins[frame.bin[i]];
                bin.tangent[frame.side] = bin.tangent[frame.side] + sdir;
                bin.bitangent[frame.side] = bin.bitangent[frame.side] + tdir;
            }
        }

        for (size_t t = 0; t < triangles.size(); ++t)
        {
            const TriangleFrame& frame = frames[t];
            for (int i = 0; i < 3; ++i)
            {
                Vertex& vertex = triangles[t].vertex[i];
                if (frame.side < 0)
                {
                    vertex.tangent = float32x4(1.0f, 0.0f, 0.0f, 1.0f);
                    continue;
                }

                const FrameAccum& bin = bins[frame.bin[i]];
                vertex.tangent = orthogonalFrame(vertex.normal, bin.tangent[frame.side], bin.bitangent[frame.side]);
            }
        }

        flags |= Vertex::Tangent;
    }

    IndexedMesh::IndexedMesh()
    {
    }

    void IndexedMesh::computeTangents()
    {
        if (flags & Vertex::Tangent)
        {
            return;
        }

        if (!(flags & Vertex::Normal) || !(flags & Vertex::Texcoord) || indices.size() < 3)
        {
            return;
        }

        const size_t vertexCount = vertices.size();
        std::vector<FrameAccum> accumulated(vertexCount);
        std::vector<s8> sideOfTriangle(indices.size() / 3, -1);

        for (size_t tri = 0, i = 0; i + 2 < indices.size(); i += 3, ++tri)
        {
            const u32 i0 = indices[i + 0];
            const u32 i1 = indices[i + 1];
            const u32 i2 = indices[i + 2];
            if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
                continue;

            float32x3 sdir, tdir;
            int side = 0;
            if (!triangleDerivatives(vertices[i0], vertices[i1], vertices[i2], sdir, tdir, side))
                continue;

            sideOfTriangle[tri] = s8(side);
            const u32 corner[3] = { i0, i1, i2 };
            for (u32 index : corner)
            {
                accumulated[index].tangent[side] = accumulated[index].tangent[side] + sdir;
                accumulated[index].bitangent[side] = accumulated[index].bitangent[side] + tdir;
            }
        }

        std::vector<u32> opposite;
        for (size_t i = 0; i < vertexCount; ++i)
        {
            const bool positive = square(accumulated[i].tangent[0]) > 1.0e-20f;
            const bool negative = square(accumulated[i].tangent[1]) > 1.0e-20f;
            if (!positive && !negative)
            {
                vertices[i].tangent = float32x4(1.0f, 0.0f, 0.0f, 1.0f);
                continue;
            }

            const int primary = positive ? 0 : 1;
            vertices[i].tangent = orthogonalFrame(vertices[i].normal,
                accumulated[i].tangent[primary], accumulated[i].bitangent[primary]);

            if (positive && negative)
            {
                if (opposite.empty())
                    opposite.resize(vertexCount, ~0u);
                opposite[i] = u32(vertices.size());
                vertices.push_back(vertices[i]);
                vertices.back().tangent = orthogonalFrame(vertices[i].normal,
                    accumulated[i].tangent[1], accumulated[i].bitangent[1]);
            }
        }

        flags |= Vertex::Tangent;
        if (opposite.empty())
            return;

        for (size_t tri = 0, i = 0; i + 2 < indices.size(); i += 3, ++tri)
        {
            if (sideOfTriangle[tri] != 1)
                continue;

            for (int c = 0; c < 3; ++c)
            {
                const u32 index = indices[i + c];
                if (index < vertexCount && opposite[index] != ~0u)
                    indices[i + c] = opposite[index];
            }
        }
    }

    IndexedMesh::IndexedMesh(const Mesh& mesh, u32 material)
    {
        append(mesh, material);
    }

    void IndexedMesh::append(const Mesh& mesh, u32 material)
    {
        // NOTE: This starts a new primitive with it's own unique vertices!
        // Store only output indices. Even if every corner is unique, at most
        // three of every four slots are needed, so probing always terminates.
        const size_t capacity = std::bit_ceil(mesh.triangles.size() * 4);
        std::vector<u32> slots(capacity, ~0u);

        // SIMD alignment can leave padding between joint and weight. Hash the
        // contiguous attributes and compare weights separately on a match.
        constexpr size_t prefixSize = offsetof(Vertex, joint) + sizeof(Vertex::joint);
        static_assert(prefixSize == 16 * sizeof(float) + 4 * sizeof(u16));
        auto equal = [](const Vertex& a, const Vertex& b)
        {
            return std::memcmp(&a, &b, prefixSize) == 0 &&
                   std::memcmp(&a.weight, &b.weight, sizeof(a.weight)) == 0;
        };

        size_t startIndex = indices.size();
        if (indices.empty())
            indices.reserve(mesh.triangles.size() * 3);

        for (const Triangle& triangle : mesh.triangles)
        {
            for (const Vertex& vertex : triangle.vertex)
            {
                const u64 hash = xx3hash64(0, { reinterpret_cast<const u8*>(&vertex), prefixSize });
                size_t slot = hash & (capacity - 1);
                while (slots[slot] != ~0u && !equal(vertices[slots[slot]], vertex))
                    slot = (slot + 1) & (capacity - 1);

                if (slots[slot] == ~0u)
                {
                    slots[slot] = u32(vertices.size());
                    vertices.push_back(vertex);
                    boundingBox.extend(vertex.position);
                }

                indices.push_back(slots[slot]);
            }
        }

        size_t endIndex = indices.size();

        Primitive primitive;

        primitive.type = Primitive::Type::TriangleList;
        primitive.start = u32(startIndex);
        primitive.count = u32(endIndex - startIndex);
        primitive.base = 0;
        primitive.material = material;

        primitives.push_back(primitive);

        flags |= mesh.flags;
    }

    // --------------------------------------------------------------------
    // shapes
    // --------------------------------------------------------------------

    std::unique_ptr<IndexedMesh> createCube(float32x3 size)
    {
        const float32x3 pos = size * 0.5f;
        const float32x3 neg = -pos;

        const float32x3 positions [] =
        {
            float32x3(neg.x, neg.y, neg.z),
            float32x3(pos.x, neg.y, neg.z),
            float32x3(neg.x, pos.y, neg.z),
            float32x3(pos.x, pos.y, neg.z),
            float32x3(neg.x, neg.y, pos.z),
            float32x3(pos.x, neg.y, pos.z),
            float32x3(neg.x, pos.y, pos.z),
            float32x3(pos.x, pos.y, pos.z),
        };

        const float32x3 normals [] =
        {
            float32x3( 1.0f, 0.0f, 0.0f),
            float32x3(-1.0f, 0.0f, 0.0f),
            float32x3( 0.0f, 1.0f, 0.0f),
            float32x3( 0.0f,-1.0f, 0.0f),
            float32x3( 0.0f, 0.0f, 1.0f),
            float32x3( 0.0f, 0.0f,-1.0f),
        };

        // .w = +1 so B = cross(N, T) points along +V.
        const float32x4 tangents [] =
        {
            float32x4( 0.0f, 0.0f, 1.0f, 1.0f),
            float32x4( 0.0f, 0.0f,-1.0f, 1.0f),
            float32x4( 1.0f, 0.0f, 0.0f, 1.0f),
            float32x4( 1.0f, 0.0f, 0.0f, 1.0f),
            float32x4(-1.0f, 0.0f, 0.0f, 1.0f),
            float32x4( 1.0f, 0.0f, 0.0f, 1.0f),
        };

        const float32x2 texcoords [] =
        {
            float32x2(0.0f, 1.0f),
            float32x2(0.0f, 0.0f),
            float32x2(1.0f, 0.0f),
            float32x2(1.0f, 1.0f),
        };

        // Quads listed so (0,2,1)/(0,3,2) are CW when viewed from outside.
        const u32 faces [] =
        {
            1, 3, 7, 5,
            4, 6, 2, 0,
            2, 6, 7, 3,
            4, 0, 1, 5,
            5, 7, 6, 4,
            0, 2, 3, 1,
        };

        // Two CW-outside triangles per face (viewed with outward normal toward you).
        const u32 indices [] =
        {
            0,  2,  1,  0,  3,  2,
            4,  6,  5,  4,  7,  6,
            8, 10,  9,  8, 11, 10,
           12, 14, 13, 12, 15, 14,
           16, 18, 17, 16, 19, 18,
           20, 22, 21, 20, 23, 22,
        };

        // create mesh

        auto ptr = std::make_unique<IndexedMesh>();
        IndexedMesh& mesh = *ptr;

        mesh.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord | Vertex::Tangent;

        for (int i = 0; i < 6; ++i)
        {
            Vertex vertex;

            vertex.normal = normals[i];
            vertex.tangent = tangents[i];

            for (int j = 0; j < 4; ++j)
            {
                vertex.position = positions[faces[i * 4 + j]];
                vertex.texcoord = texcoords[j];
                mesh.vertices.push_back(vertex);
            }
        }

        mesh.indices.insert(mesh.indices.begin(), indices + 0, indices + 36);

        Primitive primitive;

        primitive.type = Primitive::Type::TriangleList;
        primitive.start = 0;
        primitive.count = 36;
        primitive.base = 0;
        primitive.material = 0;

        mesh.primitives.push_back(primitive);

        mesh.boundingBox.extend(pos);
        mesh.boundingBox.extend(neg);

        return ptr;
    }

    std::unique_ptr<IndexedMesh> createIcosahedron(float radius)
    {
        const float sqrt5 = std::sqrt(5.0f);
        const float phi = (1.0f + sqrt5) * 0.5f; // "golden ratio"

        const float ratio = std::sqrt(10.0f + (2.0f * sqrt5)) / (4.0f * phi);
        const float a = (radius / ratio) * 0.5;
        const float b = (radius / ratio) / (2.0f * phi);

        const float32x3 points [] =
        {
            float32x3( 0,  b, -a),
            float32x3( b,  a,  0),
            float32x3(-b,  a,  0),
            float32x3( 0,  b,  a),
            float32x3( 0, -b,  a),
            float32x3(-a,  0,  b),
            float32x3( 0, -b, -a),
            float32x3( a,  0, -b),
            float32x3( a,  0,  b),
            float32x3(-a,  0, -b),
            float32x3( b, -a,  0),
            float32x3(-b, -a,  0),
        };

        // CW-outside face index triples.
        const u32 faces [] =
        {
            2, 0, 1, 1, 3, 2, 5, 3, 4, 4, 3, 8,
            7, 0, 6, 6, 0, 9, 11, 4, 10, 10, 6, 11,
            9, 2, 5, 5, 11, 9, 8, 1, 7, 7, 10, 8,
            2, 3, 5, 8, 3, 1, 9, 0, 2, 1, 0, 7,
            11, 6, 9, 7, 6, 10, 5, 4, 11, 10, 4, 8,
        };

        Mesh mesh;

        mesh.flags = Vertex::Position | Vertex::Normal;

        for (int i = 0; i < 20; ++i)
        {
            const float32x3 p0 = points[faces[i * 3 + 0]];
            const float32x3 p1 = points[faces[i * 3 + 1]];
            const float32x3 p2 = points[faces[i * 3 + 2]];
            const float32x3 faceNormal = normalize(cross(p0 - p2, p0 - p1));

            Triangle triangle;
            triangle.vertex[0].position = p0;
            triangle.vertex[1].position = p1;
            triangle.vertex[2].position = p2;
            triangle.vertex[0].normal = faceNormal;
            triangle.vertex[1].normal = faceNormal;
            triangle.vertex[2].normal = faceNormal;
            mesh.triangles.push_back(triangle);
        }

        return std::make_unique<IndexedMesh>(mesh, 0);
    }

    std::unique_ptr<IndexedMesh> createDodecahedron(float radius)
    {
        const float sqrt5 = std::sqrt(5.0f);
        const float phi = (1.0f + sqrt5) * 0.5f; // "golden ratio"

        const float a = phi;
        const float b = 1.0f / phi;

        const float scale = radius / sqrt(3.0f);

        const float32x3 points [] =
        {
            float32x3( 1,  1,  1),
            float32x3( 1,  1, -1),
            float32x3( 1, -1,  1),
            float32x3( 1, -1, -1),
            float32x3(-1,  1,  1),
            float32x3(-1,  1, -1),
            float32x3(-1, -1,  1),
            float32x3(-1, -1, -1),
            float32x3( 0,  b,  a),
            float32x3( 0,  b, -a),
            float32x3( 0, -b,  a),
            float32x3( 0, -b, -a),
            float32x3( b,  a,  0),
            float32x3( b, -a,  0),
            float32x3(-b,  a,  0),
            float32x3(-b, -a,  0),
            float32x3( a,  0,  b),
            float32x3( a,  0, -b),
            float32x3(-a,  0,  b),
            float32x3(-a,  0, -b),
        };

        const u32 faces [] =
        {
            8, 10, 2, 16, 0,
            12, 14, 4, 8, 0,
            16, 17, 1, 12, 0,
            17, 3, 11, 9, 1,
            9, 5, 14, 12, 1,
            10, 6, 15, 13, 2,
            13, 3, 17, 16, 2,
            13, 15, 7, 11, 3,
            18, 6, 10, 8, 4,
            14, 5, 19, 18, 4,
            9, 11, 7, 19, 5,
            6, 18, 19, 7, 15,
        };

        Mesh mesh;

        mesh.flags = Vertex::Position | Vertex::Normal;

        for (int i = 0; i < 12; ++i)
        {
            float32x3 p0 = points[faces[i * 5 + 0]] * scale;
            float32x3 p1 = points[faces[i * 5 + 1]] * scale;
            float32x3 p2 = points[faces[i * 5 + 2]] * scale;
            float32x3 p3 = points[faces[i * 5 + 3]] * scale;
            float32x3 p4 = points[faces[i * 5 + 4]] * scale;

            float32x3 normal = normalize(cross(p0 - p1, p0 - p2));

            Triangle triangle;

            triangle.vertex[0].normal = normal;
            triangle.vertex[1].normal = normal;
            triangle.vertex[2].normal = normal;

            triangle.vertex[0].position = p0;
            triangle.vertex[1].position = p2;
            triangle.vertex[2].position = p1;

            mesh.triangles.push_back(triangle);

            triangle.vertex[0].position = p0;
            triangle.vertex[1].position = p3;
            triangle.vertex[2].position = p2;

            mesh.triangles.push_back(triangle);

            triangle.vertex[0].position = p0;
            triangle.vertex[1].position = p4;
            triangle.vertex[2].position = p3;

            mesh.triangles.push_back(triangle);
        }

        return std::make_unique<IndexedMesh>(mesh, 0);
    }

    std::unique_ptr<IndexedMesh> createTorus(TorusParameters params)
    {
        const float is = pi2 / params.innerSegments;
        const float js = pi2 / params.outerSegments;

        const float uscale = 4.0f / float(params.innerSegments);
        const float vscale = 1.0f / float(params.outerSegments);

        const size_t numVertex = (params.innerSegments + 1) * (params.outerSegments + 1);

        std::vector<float32x3> positions(numVertex);
        std::vector<float32x3> normals(numVertex);
        std::vector<float32x4> tangents(numVertex);
        std::vector<float32x2> texcoords(numVertex);

        auto ptr = std::make_unique<IndexedMesh>();
        IndexedMesh& mesh = *ptr;

        mesh.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord | Vertex::Tangent;

        for (int i = 0; i < params.innerSegments + 1; ++i)
        {
            for (int j = 0; j < params.outerSegments + 1; ++j)
            {
                const float icos = std::cos(i * is);
                const float isin = std::sin(i * is);
                const float jcos = std::cos(j * js);
                const float jsin = std::sin(j * js);

                float32x3 position(
                    icos * (params.innerRadius + jcos * params.outerRadius),
                    isin * (params.innerRadius + jcos * params.outerRadius),
                    jsin * params.outerRadius);
                float32x3 tangent = normalize(float32x3(-position.y, position.x, 0.0f));

                Vertex vertex;

                vertex.position = position;
                vertex.normal   = normalize(float32x3(jcos * icos, jcos * isin, jsin));
                vertex.texcoord = float32x2(i * uscale, j * vscale);
                vertex.tangent  = float32x4(tangent, 1.0f);

                mesh.vertices.push_back(vertex);
                mesh.boundingBox.extend(position);
            }
        }

        for (int i = 0; i < params.innerSegments; ++i)
        {
            int ci = (i + 0) * (params.outerSegments + 1);
            int ni = (i + 1) * (params.outerSegments + 1);

            for (int j = 0; j < params.outerSegments; ++j)
            {
                int a = ci + j + 0;
                int b = ni + j + 0;
                int c = ci + j + 1;
                int d = ni + j + 1;

                // CW when viewed from outside
                mesh.indices.push_back(a);
                mesh.indices.push_back(c);
                mesh.indices.push_back(b);

                mesh.indices.push_back(b);
                mesh.indices.push_back(c);
                mesh.indices.push_back(d);
            }
        }

        Primitive primitive;

        primitive.type = Primitive::Type::TriangleList;
        primitive.start = 0;
        primitive.count = u32(mesh.indices.size());
        primitive.base = 0;
        primitive.material = 0;

        mesh.primitives.push_back(primitive);

        return ptr;
    }

    std::unique_ptr<IndexedMesh> createTorusknot(TorusknotParameters params)
    {
        // Torus knot generation
        // written by Jari Komppa aka Sol / Trauma
        // Tangent space generation added by t0rakka
        // Based on: http://www.blackpawn.com/texts/pqtorus/default.html

        params.scale *= 0.5f;
        params.thickness *= params.scale;

        const float uscale = params.uscale / float(params.facets);
        const float vscale = params.vscale / float(params.steps);

        auto ptr = std::make_unique<IndexedMesh>();
        IndexedMesh& mesh = *ptr;

        mesh.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord | Vertex::Tangent;

        const size_t numVertex = (params.steps + 1) * (params.facets + 1) + 1;
        mesh.vertices.resize(numVertex);

        float Pp = params.p * 0 * pi2 / params.steps;
        float Qp = params.q * 0 * pi2 / params.steps;
        float r = (0.5f * (2.0f + std::sin(Qp))) * params.scale;

        float32x3 centerpoint;
        centerpoint.x = r * std::cos(Pp);
        centerpoint.y = r * std::cos(Qp);
        centerpoint.z = r * std::sin(Pp);

        for (int i = 0; i < params.steps; ++i)
        {
            Pp = params.p * (i + 1) * pi2 / params.steps;
            Qp = params.q * (i + 1) * pi2 / params.steps;
            r = (0.5f * (2.0f + std::sin(Qp))) * params.scale;

            float32x3 nextpoint;
            nextpoint.x = r * std::cos(Pp);
            nextpoint.y = r * std::cos(Qp);
            nextpoint.z = r * std::sin(Pp);

            float32x3 T = nextpoint - centerpoint;
            float32x3 N = nextpoint + centerpoint;
            float32x3 B = cross(T, N);
            N = cross(B, T);
            B = normalize(B);
            N = normalize(N);

            for (int j = 0; j < params.facets; j++)
            {
                float pointx = std::sin(j * pi2 / params.facets) * params.thickness * ((std::sin(params.clumpOffset + params.clumps * i * pi2 / params.steps) * params.clumpScale) + 1);
                float pointy = std::cos(j * pi2 / params.facets) * params.thickness * ((std::cos(params.clumpOffset + params.clumps * i * pi2 / params.steps) * params.clumpScale) + 1);

                float32x3 normal = N * pointx + B * pointy;
                float32x3 tangent = normalize(B * pointx - N * pointy);

                const int offset = i * (params.facets + 1) + j;
                Vertex& vertex = mesh.vertices[offset];

                vertex.position = centerpoint + normal;
                vertex.normal   = normalize(normal);
                vertex.texcoord = float32x2(j * uscale, i * vscale);
                // T along +U (around tube); B = cross(N,T) along +V → w = +1.
                vertex.tangent  = float32x4(tangent, 1.0f);

                mesh.boundingBox.extend(vertex.position);
            }

            // create duplicate vertex for sideways wrapping
            // otherwise identical to first vertex in the 'ring' except for the U coordinate
            mesh.vertices[i * (params.facets + 1) + params.facets] = mesh.vertices[i * (params.facets + 1)];
            mesh.vertices[i * (params.facets + 1) + params.facets].texcoord.x = params.uscale;

            centerpoint = nextpoint;
        }

        // create duplicate ring of vertices for longways wrapping
        // otherwise identical to first 'ring' in the knot except for the V coordinate
        for (int j = 0; j < params.facets; ++j)
        {
            mesh.vertices[params.steps * (params.facets + 1) + j] = mesh.vertices[j];
            mesh.vertices[params.steps * (params.facets + 1) + j].texcoord.y = params.vscale;
        }

        // finally, there's one vertex that needs to be duplicated due to both U and V coordinate.
        mesh.vertices[params.steps * (params.facets + 1) + params.facets] = mesh.vertices[0];
        mesh.vertices[params.steps * (params.facets + 1) + params.facets].texcoord = float32x2(params.uscale, params.vscale);

        for (int i = 0; i < params.steps; ++i)
        {
            for (int j = 0; j < params.facets; ++j)
            {
                const u32 a = u32(j + 0 + (i + 0) * (params.facets + 1));
                const u32 b = u32(j + 1 + (i + 0) * (params.facets + 1));
                const u32 c = u32(j + 0 + (i + 1) * (params.facets + 1));
                const u32 d = u32(j + 1 + (i + 1) * (params.facets + 1));

                // CW when viewed from outside
                mesh.indices.push_back(a);
                mesh.indices.push_back(b);
                mesh.indices.push_back(c);

                mesh.indices.push_back(b);
                mesh.indices.push_back(d);
                mesh.indices.push_back(c);
            }
        }

        Primitive primitive;

        primitive.type = Primitive::Type::TriangleList;
        primitive.start = 0;
        primitive.count = u32(mesh.indices.size());
        primitive.base = 0;
        primitive.material = 0;

        mesh.primitives.push_back(primitive);

        return ptr;
    }

    std::unique_ptr<IndexedMesh> createSphere(float radius, int subdivisions)
    {
        subdivisions = std::max(0, subdivisions);
        const float r = std::max(radius, 1.0e-6f);

        const float sqrt5 = std::sqrt(5.0f);
        const float phi = (1.0f + sqrt5) * 0.5f;
        const float ratio = std::sqrt(10.0f + (2.0f * sqrt5)) / (4.0f * phi);
        const float a = (r / ratio) * 0.5f;
        const float b = (r / ratio) / (2.0f * phi);

        std::vector<float32x3> positions =
        {
            float32x3( 0,  b, -a),
            float32x3( b,  a,  0),
            float32x3(-b,  a,  0),
            float32x3( 0,  b,  a),
            float32x3( 0, -b,  a),
            float32x3(-a,  0,  b),
            float32x3( 0, -b, -a),
            float32x3( a,  0, -b),
            float32x3( a,  0,  b),
            float32x3(-a,  0, -b),
            float32x3( b, -a,  0),
            float32x3(-b, -a,  0),
        };

        for (float32x3& p : positions)
        {
            p = normalize(p) * r;
        }

        // CW-outside (same as createIcosahedron).
        std::vector<u32> indices =
        {
            2, 0, 1, 1, 3, 2, 5, 3, 4, 4, 3, 8,
            7, 0, 6, 6, 0, 9, 11, 4, 10, 10, 6, 11,
            9, 2, 5, 5, 11, 9, 8, 1, 7, 7, 10, 8,
            2, 3, 5, 8, 3, 1, 9, 0, 2, 1, 0, 7,
            11, 6, 9, 7, 6, 10, 5, 4, 11, 10, 4, 8,
        };

        for (int level = 0; level < subdivisions; ++level)
        {
            // Each edge of this closed mesh belongs to two triangles.
            FlatHashMap<u64, u32> midpointCache;
            midpointCache.reserve(indices.size() / 2);

            auto midpoint = [&](u32 i0, u32 i1) -> u32
            {
                if (i0 > i1)
                {
                    std::swap(i0, i1);
                }

                const u64 key = (u64(i0) << 32) | i1;
                const auto [it, inserted] = midpointCache.try_emplace(key, u32(positions.size()));
                if (inserted)
                {
                    positions.push_back(normalize(positions[i0] + positions[i1]) * r);
                }
                return it->second;
            };

            std::vector<u32> next;
            next.reserve(indices.size() * 4);

            for (size_t t = 0; t < indices.size(); t += 3)
            {
                const u32 i0 = indices[t + 0];
                const u32 i1 = indices[t + 1];
                const u32 i2 = indices[t + 2];
                const u32 a01 = midpoint(i0, i1);
                const u32 a12 = midpoint(i1, i2);
                const u32 a20 = midpoint(i2, i0);

                next.push_back(i0); next.push_back(a01); next.push_back(a20);
                next.push_back(i1); next.push_back(a12); next.push_back(a01);
                next.push_back(i2); next.push_back(a20); next.push_back(a12);
                next.push_back(a01); next.push_back(a12); next.push_back(a20);
            }

            indices.swap(next);
        }

        const float invTwoPi = 1.0f / float(math::pi * 2.0);
        const float invPi = 1.0f / float(math::pi);
        const float poleEps2 = r * r * 1.0e-8f;

        auto sphericalUV = [&](const float32x3& p) -> float32x2
        {
            const float u = 0.5f + std::atan2(p.z, p.x) * invTwoPi;
            const float v = 0.5f - std::asin(std::clamp(p.y / r, -1.0f, 1.0f)) * invPi;
            return float32x2(u, v);
        };

        auto isPole = [&](const float32x3& p) -> bool
        {
            return (p.x * p.x + p.z * p.z) < poleEps2;
        };

        // Emit triangles with per-corner UVs. Seam-crossing faces bump the low-u
        // side by +1 so the chart is continuous; IndexedMesh then duplicates verts
        // that differ only in texcoord (Position|Normal|Texcoord — no Tangent).
        Mesh mesh;
        mesh.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord;
        mesh.triangles.reserve(indices.size() / 3);

        for (size_t t = 0; t < indices.size(); t += 3)
        {
            const float32x3 p0 = positions[indices[t + 0]];
            const float32x3 p1 = positions[indices[t + 1]];
            const float32x3 p2 = positions[indices[t + 2]];

            float32x2 uv0 = sphericalUV(p0);
            float32x2 uv1 = sphericalUV(p1);
            float32x2 uv2 = sphericalUV(p2);

            // Poles: atan2 is arbitrary — inherit u from the other corners.
            if (isPole(p0))
            {
                uv0.x = 0.5f * (uv1.x + uv2.x);
            }
            if (isPole(p1))
            {
                uv1.x = 0.5f * (uv0.x + uv2.x);
            }
            if (isPole(p2))
            {
                uv2.x = 0.5f * (uv0.x + uv1.x);
            }

            const float uMin = std::min(uv0.x, std::min(uv1.x, uv2.x));
            const float uMax = std::max(uv0.x, std::max(uv1.x, uv2.x));
            if (uMax - uMin > 0.5f)
            {
                if (uv0.x < 0.5f)
                {
                    uv0.x += 1.0f;
                }
                if (uv1.x < 0.5f)
                {
                    uv1.x += 1.0f;
                }
                if (uv2.x < 0.5f)
                {
                    uv2.x += 1.0f;
                }
            }

            Triangle triangle;
            triangle.vertex[0].position = p0;
            triangle.vertex[0].normal = normalize(p0);
            triangle.vertex[0].texcoord = uv0;
            triangle.vertex[1].position = p1;
            triangle.vertex[1].normal = normalize(p1);
            triangle.vertex[1].texcoord = uv1;
            triangle.vertex[2].position = p2;
            triangle.vertex[2].normal = normalize(p2);
            triangle.vertex[2].texcoord = uv2;
            mesh.triangles.push_back(triangle);
        }

        return std::make_unique<IndexedMesh>(mesh, 0);
    }

    std::unique_ptr<IndexedMesh> createQuad(QuadParameters params)
    {
        const u32 subdivision = std::max(u32(1), params.subdivision);
        const float half = params.size * 0.5f;

        float32x3 normal = params.direction;
        if (dot(normal, normal) < 1.0e-20f)
        {
            normal = float32x3(0.0f, 1.0f, 0.0f);
        }
        else
        {
            normal = normalize(normal);
        }

        // Orthonormal tangent frame: T × B = N (RH), CW when viewed along N.
        const float32x3 helper = std::abs(normal.y) < 0.999f
            ? float32x3(0.0f, 1.0f, 0.0f)
            : float32x3(1.0f, 0.0f, 0.0f);
        const float32x3 tangent = normalize(cross(helper, normal));
        const float32x3 bitangent = cross(tangent, normal);

        auto ptr = std::make_unique<IndexedMesh>();
        IndexedMesh& mesh = *ptr;
        mesh.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord | Vertex::Tangent;

        const float32x4 tangentAttr(tangent, 1.0f);
        const u32 vertsPerSide = subdivision + 1;
        mesh.vertices.reserve(size_t(vertsPerSide) * size_t(vertsPerSide));

        for (u32 v = 0; v < vertsPerSide; ++v)
        {
            const float tv = float(v) / float(subdivision);
                const float bv = (tv * 2.0f - 1.0f) * half;

            for (u32 u = 0; u < vertsPerSide; ++u)
            {
                const float tu = float(u) / float(subdivision);
                const float bu = (tu * 2.0f - 1.0f) * half;

                Vertex vertex;
                vertex.position = params.origin + tangent * bu + bitangent * bv;
                vertex.normal = normal;
                vertex.texcoord = float32x2(tu, tv);
                vertex.tangent = tangentAttr;
                mesh.vertices.push_back(vertex);
                mesh.boundingBox.extend(vertex.position);
            }
        }

        mesh.indices.reserve(size_t(subdivision) * size_t(subdivision) * 6);

        for (u32 v = 0; v < subdivision; ++v)
        {
            for (u32 u = 0; u < subdivision; ++u)
            {
                const u32 i0 = v * vertsPerSide + u;
                const u32 i1 = i0 + 1;
                const u32 i2 = i0 + vertsPerSide;
                const u32 i3 = i2 + 1;

                // CW when viewed from outside (normal toward viewer).
                mesh.indices.push_back(i0);
                mesh.indices.push_back(i1);
                mesh.indices.push_back(i3);

                mesh.indices.push_back(i0);
                mesh.indices.push_back(i3);
                mesh.indices.push_back(i2);
            }
        }

        Primitive primitive;
        primitive.type = Primitive::Type::TriangleList;
        primitive.start = 0;
        primitive.count = u32(mesh.indices.size());
        primitive.base = 0;
        primitive.material = 0;
        mesh.primitives.push_back(primitive);

        return ptr;
    }

} // namespace mango::import3d
