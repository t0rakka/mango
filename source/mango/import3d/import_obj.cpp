/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2024 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <array>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <mango/core/print.hpp>
#include <mango/core/string.hpp>
#include <mango/core/timer.hpp>
#include <mango/import3d/import_obj.hpp>
#include "../../external/fast_float/fast_float.h"
#include "../../external/earcut/earcut.hpp"

/*
    Wavefront OBJ importer

    https://en.wikipedia.org/wiki/Wavefront_.obj_file
*/

namespace
{
    using namespace mango;
    using namespace mango::import3d;

    // TU-local parsers: keep fast_float in this translation unit for speed/inlining.

    static inline
    float parseFloat(std::string_view s)
    {
        float value = 0.0f;
        fast_float::from_chars(s.data(), s.data() + s.size(), value);
        return value;
    }

    static inline
    int parseInt(std::string_view s)
    {
        int value = 0;
        std::from_chars(s.data(), s.data() + s.size(), value);
        return value;
    }

    static float polygonArea2D(const float* x, const float* y, size_t count)
    {
        float area = 0.0f;

        for (size_t i = 1; i < count; ++i)
        {
            const float avg_height = (y[i - 1] + y[i]) * 0.5f;
            const float width = x[i] - x[i - 1];
            area += width * avg_height;
        }

        const float avg_height = (y[0] + y[count - 1]) * 0.5f;
        const float width = x[0] - x[count - 1];
        area += width * avg_height;

        return std::abs(area);
    }

    enum class ProjectionPlane
    {
        X,
        Y,
        Z,
    };

    static std::vector<uint32_t> triangulatePolygon(
        const std::vector<float32x3>& positions,
        const s32* positionIndices,
        size_t count)
    {
        std::array<float, 128> xs;
        std::array<float, 128> ys;
        std::array<float, 128> zs;

        for (size_t i = 0; i < count; ++i)
        {
            const float32x3& p = positions[positionIndices[i] - 1];
            xs[i] = p.x;
            ys[i] = p.y;
            zs[i] = p.z;
        }

        const float area_x = polygonArea2D(ys.data(), zs.data(), count);
        const float area_y = polygonArea2D(xs.data(), zs.data(), count);
        const float area_z = polygonArea2D(xs.data(), ys.data(), count);

        if (std::max({ area_x, area_y, area_z }) < FLT_MIN)
            return {};

        ProjectionPlane plane;

        if (area_x > area_y)
            plane = area_x > area_z ? ProjectionPlane::X : ProjectionPlane::Z;
        else
            plane = area_y > area_z ? ProjectionPlane::Y : ProjectionPlane::Z;

        std::vector<std::array<float, 2>> polygon;
        polygon.reserve(count);

        switch (plane)
        {
            case ProjectionPlane::X:
                for (size_t i = 0; i < count; ++i)
                    polygon.push_back({ ys[i], zs[i] });
                break;

            case ProjectionPlane::Y:
                for (size_t i = 0; i < count; ++i)
                    polygon.push_back({ xs[i], zs[i] });
                break;

            case ProjectionPlane::Z:
                for (size_t i = 0; i < count; ++i)
                    polygon.push_back({ xs[i], ys[i] });
                break;
        }

        std::array<std::vector<std::array<float, 2>>, 1> complex;
        complex[0] = std::move(polygon);

        std::vector<uint32_t> result = mapbox::earcut(complex);
        if (result.empty() || result.size() % 3 != 0)
            return {};

        for (size_t k = 0; k < result.size(); k += 3)
            std::swap(result[k], result[k + 1]);

        return result;
    }

} // namespace

namespace mango::import3d
{

    // Open-addressed map from a face corner to a welded vertex index.
    struct WeldMap
    {
        struct Slot
        {
            u32 position = 0;
            u32 texcoord = 0;
            u32 normal = 0;
            u32 smoothing = 0;
            u32 index = 0;
        };

        struct Bind
        {
            u32 texcoord = 0;
            u32 normal = 0;
            u32 smoothing = 0;
            u32 index = ~0u;
        };

        // OBJ position indices are file-global, but welding is group-local.
        // Allocate bindings only for the pages of positions used by this group.
        static constexpr size_t pageSize = 256;
        std::vector<size_t> pages;
        std::vector<Bind> primary;
        std::vector<Slot> slots;
        std::vector<u8> occupied;
        size_t mask = 0;
        size_t count = 0;

        void clear()
        {
            pages.clear();
            primary.clear();
            slots.clear();
            occupied.clear();
            mask = 0;
            count = 0;
        }

        static u32 mix(u32 position, u32 texcoord, u32 normal, u32 smoothing)
        {
            u32 h = position * 0x9E3779B1u;
            h ^= texcoord + 0x7F4A7C15u + (h << 6) + (h >> 2);
            h ^= normal + 0x85EBCA6Bu + (h << 6) + (h >> 2);
            h ^= smoothing + 0xC2B2AE35u + (h << 6) + (h >> 2);
            return h;
        }

        void insertNew(const Slot& slot)
        {
            size_t i = mix(slot.position, slot.texcoord, slot.normal, slot.smoothing) & mask;
            while (occupied[i])
                i = (i + 1) & mask;
            occupied[i] = 1;
            slots[i] = slot;
            ++count;
        }

        void grow()
        {
            const size_t capacity = slots.empty() ? 1024 : slots.size() * 2;
            std::vector<Slot> oldSlots = std::move(slots);
            std::vector<u8> oldOccupied = std::move(occupied);
            slots.assign(capacity, {});
            occupied.assign(capacity, 0);
            mask = capacity - 1;
            count = 0;
            for (size_t i = 0; i < oldOccupied.size(); ++i)
            {
                if (oldOccupied[i])
                    insertNew(oldSlots[i]);
            }
        }

        u32 findOrInsert(u32 position, u32 texcoord, u32 normal, u32 smoothing, u32 newIndex, bool& created)
        {
            const size_t page = position / pageSize;
            if (page >= pages.size())
                pages.resize(page + 1, SIZE_MAX);

            size_t& base = pages[page];
            if (base == SIZE_MAX)
            {
                base = primary.size();
                primary.resize(base + pageSize);
            }

            Bind& bind = primary[base + position % pageSize];
            if (bind.index == ~0u)
            {
                bind = { texcoord, normal, smoothing, newIndex };
                created = true;
                return newIndex;
            }

            if (bind.texcoord == texcoord && bind.normal == normal && bind.smoothing == smoothing)
            {
                created = false;
                return bind.index;
            }

            if (slots.empty() || (count + 1) * 2 > slots.size())
                grow();

            size_t i = mix(position, texcoord, normal, smoothing) & mask;
            for (;;)
            {
                if (!occupied[i])
                {
                    occupied[i] = 1;
                    slots[i] = { position, texcoord, normal, smoothing, newIndex };
                    ++count;
                    created = true;
                    return newIndex;
                }

                const Slot& slot = slots[i];
                if (slot.position == position && slot.texcoord == texcoord &&
                    slot.normal == normal && slot.smoothing == smoothing)
                {
                    created = false;
                    return slot.index;
                }

                i = (i + 1) & mask;
            }
        }
    };

    struct GroupOBJ
    {
        std::string name;
        IndexedMesh mesh;
        std::vector<u32> srcPosition;
        u32 runStart = 0;
        u32 runMaterial = 0;
        bool openRun = false;
    };

    struct MaterialOBJ
    {
        std::string name;

        float ns = 0.0f; // specular exponent
        float ni = 1.0f; // optical density / refraction index
        float tr = 1.0f; // transparency (1.0 = opaque)
        float tf = 1.0f; // transmission filter (for transparency)

        u32 illum = 2; // illumination model

        float32x3 ka { 0.0f, 0.0f, 0.0f }; // ambient color
        float32x3 kd { 1.0f, 1.0f, 1.0f }; // diffuse color
        float32x3 ks { 0.0f, 0.0f, 0.0f }; // specular color
        float32x3 ke { 0.0f, 0.0f, 0.0f }; // emissive color

        float pr = 0.5f; // roughness (Exocortex PBR)
        float pm = 0.0f; // metallic
        bool has_pr = false;
        bool has_pm = false;
        bool has_d = false; // dissolve: Tr ignored when d is present

        // Exocortex PBR extension — http://exocortex.com/blog/extending_wavefront_mtl_to_support_pbr
        // pr/pm/maps above; sheen / clearcoat / anisotropy below.
        float ps = 0.0f;    // sheen strength
        float pc = 0.0f;    // clearcoat strength
        float pcr = 0.0f;   // clearcoat roughness
        float aniso = 0.0f;
        float anisor = 0.0f;
        bool has_ps = false;
        bool has_pc = false;
        bool has_pcr = false;
        bool has_aniso = false;
        bool has_anisor = false;

        std::string map_ka;    // ambient texture
        std::string map_kd;    // diffuse texture
        std::string map_ks;    // specular texture
        std::string map_ke;    // emissive texture
        std::string map_bump;  // normal texture
        std::string map_ns;    // specular exponent texture
        std::string map_d;     // alpha texture
        std::string map_disp;  // displacement texture
        std::string map_decal; // stencil texture
        std::string map_refl;  // reflection texture
        std::string map_pr;    // roughness texture
        std::string map_pm;    // metallic texture
        std::string map_norm;  // normal map (PBR; preferred over bump when present)
        std::string map_ps;    // sheen texture (Exocortex)
    };

    struct ObjectOBJ
    {
        std::string name;
        std::vector<GroupOBJ> groups;
    };

    struct ReaderOBJ
    {
        const filesystem::Path& m_path;

        std::vector<float32x3> positions;
        std::vector<float32x4> colors;
        std::vector<float32x3> normals;
        std::vector<float32x2> texcoords;

        bool has_vertex_colors = false;

        std::vector<ObjectOBJ> m_objects;
        std::vector<MaterialOBJ> m_materials;

        MaterialOBJ* m_current_material = nullptr;
        u32 m_face_material = 0;
        u32 m_smoothing_group = 0;
        u32 m_object = ~0u;
        u32 m_group = ~0u;
        WeldMap m_weld;

        ReaderOBJ(const filesystem::Path& path, const std::string& filename);

        void parse_mtl(const std::string_view& s);

        void parse_mtllib(const std::string_view* tokens, size_t count);
        void parse_usemtl(const std::string_view* tokens, size_t count);
        void parse_o(const std::string_view* tokens, size_t count);
        void parse_g(const std::string_view* tokens, size_t count);
        void parse_s(const std::string_view* tokens, size_t count);
        void parseFaceLine(const char*& p, const char* end);
        void parseCommand(std::string_view line);

        ObjectOBJ& currentObject()
        {
            if (m_object == ~0u || m_object >= m_objects.size())
            {
                ObjectOBJ object;
                object.name = "default";
                m_objects.push_back(std::move(object));
                m_object = u32(m_objects.size() - 1);
                m_group = ~0u;
            }

            return m_objects[m_object];
        }

        GroupOBJ& currentGroup()
        {
            ObjectOBJ& object = currentObject();
            if (m_group == ~0u || object.groups.empty())
            {
                GroupOBJ group;
                group.name = "default";
                group.mesh.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord;
                object.groups.push_back(std::move(group));
                m_group = u32(object.groups.size() - 1);
                m_weld.clear();
            }

            return object.groups[m_group];
        }

        void closeRun(GroupOBJ& group)
        {
            if (!group.openRun)
                return;

            IndexedMesh& mesh = group.mesh;
            if (mesh.indices.size() > group.runStart)
            {
                Primitive primitive;
                primitive.type = Primitive::Type::TriangleList;
                primitive.start = group.runStart;
                primitive.count = u32(mesh.indices.size() - group.runStart);
                primitive.base = 0;
                primitive.material = group.runMaterial;
                mesh.primitives.push_back(primitive);
            }

            group.openRun = false;
        }

        void beginRun(GroupOBJ& group)
        {
            if (group.openRun && group.runMaterial != m_face_material)
                closeRun(group);

            if (!group.openRun)
            {
                group.openRun = true;
                group.runMaterial = m_face_material;
                group.runStart = u32(group.mesh.indices.size());
            }
        }

        std::string map_filename(const std::string_view* tokens, size_t count) const
        {
            // skip parameters
            size_t index = count - 1;

            std::string filename(tokens[index]);
            replace(filename, "\\", "/");
            return filename;
        }

        float parse_float(const std::string_view* tokens, size_t count) const
        {
            if (count != 1)
            {
                // error
            }

            float value = parseFloat(tokens[0]);
            return value;
        }

        float32x3 parse_float32x3(const std::string_view* tokens, size_t count) const
        {
            if (count != 3)
            {
                // error
            }

            float value[3];

            for (size_t i = 0; i < count; ++i)
            {
                value[i] = parseFloat(tokens[i]);
            }

            return float32x3(value[0], value[1], value[2]);
        }
    };

    static const char* skipSpace(const char* p, const char* end)
    {
        while (p < end && (*p == ' ' || *p == '\t'))
            ++p;
        return p;
    }

    static constexpr double kPow10[] =
    {
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9,
        1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18
    };

    // OBJ coordinates are almost always plain decimals. Those are scanned directly.
    // Anything with an exponent, a leading dot, or a long integer falls back to fast_float.
    static bool readFloat(const char*& p, const char* end, float& out)
    {
        while (p < end && (*p == ' ' || *p == '\t'))
            ++p;
        if (p >= end || *p == '\n' || *p == '\r')
            return false;

        const char* start = p;
        bool neg = false;
        if (*p == '-')
        {
            neg = true;
            ++p;
        }
        else if (*p == '+')
        {
            ++p;
        }

        if (p >= end || *p < '0' || *p > '9')
        {
            p = start;
            const auto result = fast_float::from_chars(p, end, out);
            if (result.ptr == p)
                return false;
            p = result.ptr;
            return true;
        }

        u64 ip = 0;
        int digits = 0;
        while (p < end && *p >= '0' && *p <= '9')
        {
            if (digits >= 15)
            {
                p = start;
                const auto result = fast_float::from_chars(p, end, out);
                if (result.ptr == p)
                    return false;
                p = result.ptr;
                return true;
            }
            ip = ip * 10 + u64(*p - '0');
            ++p;
            ++digits;
        }

        u64 fp = 0;
        int frac = 0;
        if (p < end && *p == '.')
        {
            ++p;
            while (p < end && *p >= '0' && *p <= '9')
            {
                if (frac < 18)
                {
                    fp = fp * 10 + u64(*p - '0');
                    ++frac;
                }
                ++p;
            }
        }

        if (p < end && (*p == 'e' || *p == 'E'))
        {
            p = start;
            const auto result = fast_float::from_chars(p, end, out);
            if (result.ptr == p)
                return false;
            p = result.ptr;
            return true;
        }

        double value = double(ip);
        if (frac)
            value += double(fp) / kPow10[frac];
        out = neg ? float(-value) : float(value);
        return true;
    }

    // OBJ indices are short decimals. A direct scan beats from_chars on this path.
    static int readIndex(const char*& p, const char* end)
    {
        int sign = 1;
        if (p < end && *p == '-')
        {
            sign = -1;
            ++p;
        }

        int value = 0;
        const char* start = p;
        while (p < end && *p >= '0' && *p <= '9')
        {
            value = value * 10 + (*p - '0');
            ++p;
        }

        return p == start ? 0 : sign * value;
    }

    // "pos", "pos/tex", "pos//nrm", "pos/tex/nrm". Returns false when the line is exhausted.
    static bool readCorner(const char*& p, const char* end, int value[3])
    {
        p = skipSpace(p, end);
        if (p >= end)
            return false;

        value[0] = readIndex(p, end);
        value[1] = 0;
        value[2] = 0;
        if (value[0] == 0 && (p >= end || *p != '/'))
            return false;

        if (p < end && *p == '/')
        {
            ++p;
            if (p < end && *p != '/')
                value[1] = readIndex(p, end);
            if (p < end && *p == '/')
            {
                ++p;
                if (p < end && *p != ' ' && *p != '\t')
                    value[2] = readIndex(p, end);
            }
        }

        return value[0] != 0;
    }

    ReaderOBJ::ReaderOBJ(const filesystem::Path& path, const std::string& filename)
        : m_path(path)
    {
        filesystem::File file(path, filename);
        const char* begin = reinterpret_cast<const char*>(file.data());
        const char* end = begin + file.size();

        // One slot per ~32 bytes of a typical "v x y z" line. Growth still handles the rest.
        const size_t guess = file.size() / 48;
        positions.reserve(guess);
        normals.reserve(guess);
        texcoords.reserve(guess);

        // Numeric readers stop at CR/LF. Scan only the unconsumed tail
        // (including comments) instead of finding each line end up front.
        auto nextLine = [end](const char* p)
        {
            while (p < end && *p != '\n' && *p != '\r')
                ++p;
            if (p < end && *p == '\r')
                ++p;
            if (p < end && *p == '\n')
                ++p;
            return p;
        };

        for (const char* p = begin; p < end; p = nextLine(p))
        {
            p = skipSpace(p, end);
            if (p == end || *p == '#' || *p == '\n' || *p == '\r')
                continue;

            if (end - p >= 2 && p[0] == 'v' && p[1] == ' ')
            {
                p += 2;
                float x, y, z;
                if (!readFloat(p, end, x) || !readFloat(p, end, y) || !readFloat(p, end, z))
                    continue;

                positions.emplace_back(x, y, -z);

                float r, g, b;
                if (readFloat(p, end, r) && readFloat(p, end, g) && readFloat(p, end, b))
                {
                    if (!has_vertex_colors)
                    {
                        has_vertex_colors = true;
                        colors.resize(positions.size() - 1, float32x4(1.0f, 1.0f, 1.0f, 1.0f));
                    }
                    colors.emplace_back(r, g, b, 1.0f);
                }
                else if (has_vertex_colors)
                {
                    colors.emplace_back(1.0f, 1.0f, 1.0f, 1.0f);
                }
            }
            else if (end - p >= 3 && p[0] == 'v' && p[1] == 'n' && p[2] == ' ')
            {
                p += 3;
                float x, y, z;
                if (readFloat(p, end, x) && readFloat(p, end, y) && readFloat(p, end, z))
                    normals.emplace_back(x, y, -z);
            }
            else if (end - p >= 3 && p[0] == 'v' && p[1] == 't' && p[2] == ' ')
            {
                p += 3;
                float u, v;
                if (readFloat(p, end, u) && readFloat(p, end, v))
                    texcoords.emplace_back(u, v);
            }
            else if (end - p >= 2 && p[0] == 'f' && p[1] == ' ')
            {
                p += 2;
                parseFaceLine(p, end);
            }
            else
            {
                const char* line = p;
                while (p < end && *p != '\n' && *p != '\r')
                    ++p;
                parseCommand(std::string_view(line, size_t(p - line)));
            }
        }
    }

    void ReaderOBJ::parseFaceLine(const char*& p, const char* end)
    {
        constexpr size_t maxVertexPerFace = 128;

        s32 positionIndex[maxVertexPerFace];
        s32 texcoordIndex[maxVertexPerFace];
        s32 normalIndex[maxVertexPerFace];
        size_t count = 0;

        const s32 bias[3] =
        {
            s32(positions.size() + 1),
            s32(texcoords.size() + 1),
            s32(normals.size() + 1),
        };

        while (count < maxVertexPerFace)
        {
            int value[3];
            if (!readCorner(p, end, value))
                break;

            if (value[0] < 0) value[0] += bias[0];
            if (value[1] < 0) value[1] += bias[1];
            if (value[2] < 0) value[2] += bias[2];

            positionIndex[count] = value[0];
            texcoordIndex[count] = value[1];
            normalIndex[count] = value[2];
            ++count;
        }

        if (count < 3)
            return;

        GroupOBJ& group = currentGroup();
        IndexedMesh& mesh = group.mesh;
        beginRun(group);

        auto emit_corner = [&](size_t corner)
        {
            u32 position = u32(positionIndex[corner]);
            u32 texcoord = u32(texcoordIndex[corner]);
            u32 normal = u32(normalIndex[corner]);

            if (texcoord != 0 && texcoord > texcoords.size())
                texcoord = 0;
            if (normal != 0 && normal > normals.size())
                normal = 0;

            const u32 newIndex = u32(mesh.vertices.size());
            bool created = false;
            const u32 index = m_weld.findOrInsert(position, texcoord, normal, m_smoothing_group, newIndex, created);
            if (created)
            {
                mesh.vertices.emplace_back();
                Vertex& vertex = mesh.vertices.back();

                if (position > 0 && position <= positions.size())
                {
                    const float32x3& src = positions[position - 1];
                    vertex.position = src;

                    float32x3& lo = mesh.boundingBox.corner[0];
                    float32x3& hi = mesh.boundingBox.corner[1];
                    if (src.x < lo.x) lo.x = src.x;
                    if (src.y < lo.y) lo.y = src.y;
                    if (src.z < lo.z) lo.z = src.z;
                    if (src.x > hi.x) hi.x = src.x;
                    if (src.y > hi.y) hi.y = src.y;
                    if (src.z > hi.z) hi.z = src.z;
                }

                if (texcoord)
                {
                    vertex.texcoord = texcoords[texcoord - 1];
                    // OBJ UVs are bottom-left origin → Vulkan/glTF top-left (V down).
                    vertex.texcoord.y = 1.0f - vertex.texcoord.y;
                }

                if (normal)
                {
                    // File vn is outward; winding remap does not flip it.
                    vertex.normal = normals[normal - 1];
                }

                group.srcPosition.push_back(position);
            }

            mesh.indices.push_back(index);
        };

        auto emit_triangle = [&](size_t i0, size_t i1, size_t i2)
        {
            // Z-reflect already yields CW front faces — keep file corner order.
            emit_corner(i0);
            emit_corner(i1);
            emit_corner(i2);
        };

        if (count == 3)
        {
            emit_triangle(0, 1, 2);
        }
        else if (count == 4)
        {
            const float32x3& p0 = positions[positionIndex[0] - 1];
            const float32x3& p1 = positions[positionIndex[1] - 1];
            const float32x3& p2 = positions[positionIndex[2] - 1];
            const float32x3& p3 = positions[positionIndex[3] - 1];

            const float32x3 e02 = p0 - p2;
            const float32x3 e13 = p1 - p3;

            if (square(e02) < square(e13))
            {
                emit_triangle(0, 1, 2);
                emit_triangle(0, 2, 3);
            }
            else
            {
                emit_triangle(0, 1, 3);
                emit_triangle(1, 2, 3);
            }
        }
        else
        {
            const std::vector<uint32_t> indices = triangulatePolygon(positions, positionIndex, count);

            if (indices.empty())
            {
                for (size_t i = 0; i < count - 2; ++i)
                    emit_triangle(0, i + 1, i + 2);
            }
            else
            {
                for (size_t i = 0; i < indices.size(); i += 3)
                    emit_triangle(indices[i], indices[i + 1], indices[i + 2]);
            }
        }
    }

    void ReaderOBJ::parseCommand(std::string_view line)
    {
        std::vector<std::string_view> tokens;
        size_t first = 0;
        while (first < line.size())
        {
            size_t second = line.find_first_of(" \t", first);
            if (second == std::string_view::npos)
                second = line.size();
            if (first < second)
                tokens.emplace_back(line.data() + first, second - first);
            if (second >= line.size())
                break;
            first = second + 1;
        }

        if (tokens.empty())
            return;

        const std::string_view id = tokens[0];
        const std::string_view* data = tokens.data() + 1;
        const size_t count = tokens.size() - 1;

        if (id == "mtllib")
            parse_mtllib(data, count);
        else if (id == "usemtl")
            parse_usemtl(data, count);
        else if (id == "o")
            parse_o(data, count);
        else if (id == "g")
            parse_g(data, count);
        else if (id == "s")
            parse_s(data, count);
    }

    void ReaderOBJ::parse_mtl(const std::string_view& s)
    {
        std::vector<std::string_view> tokens;

        size_t first = 0;

        while (first < s.size())
        {
            size_t second = s.find_first_of(" \t\n\r", first);

            if (first != second)
            {
                tokens.emplace_back(s.data() + first, second - first);

                char s0 = s[second + 0];
                char s1 = s[second + 1];

                if (s0 == '\n' || s0 == '\r' || s1 == '\n' || s1 == '\r')
                {
                    const std::string_view& id = tokens[0];
                    const std::string_view* data = tokens.data() + 1;
                    size_t count = tokens.size() - 1;

                    if (id == "newmtl")
                    {
                        MaterialOBJ material;
                        material.name = std::string(data[0]);

                        m_materials.push_back(material);
                        m_current_material = &m_materials.back();
                    }
                    else if (m_current_material)
                    {
                        if (id == "#")
                        {
                            // ignore comment
                        }
                        else if (id == "Ns")
                        {
                            m_current_material->ns = parse_float(data, count);
                        }
                        else if (id == "Ni")
                        {
                            m_current_material->ni = parse_float(data, count);
                        }
                        else if (id == "d")
                        {
                            m_current_material->tr = parse_float(data, count);
                            m_current_material->has_d = true;
                        }
                        else if (id == "Tr")
                        {
                            if (!m_current_material->has_d)
                                m_current_material->tr = 1.0f - parse_float(data, count);
                        }
                        else if (id == "Tf")
                        {
                            m_current_material->tf = parse_float(data, count);
                        }
                        else if (id == "illum")
                        {
                            m_current_material->illum = u32(parse_float(data, count));
                        }
                        else if (id == "Ka")
                        {
                            m_current_material->ka = parse_float32x3(data, count);
                        }
                        else if (id == "Kd")
                        {
                            m_current_material->kd = parse_float32x3(data, count);
                        }
                        else if (id == "Ks")
                        {
                            m_current_material->ks = parse_float32x3(data, count);
                        }
                        else if (id == "Ke")
                        {
                            m_current_material->ke = parse_float32x3(data, count);
                        }
                        else if (id == "map_Ka")
                        {
                            m_current_material->map_ka = map_filename(data, count);
                        }
                        else if (id == "map_Kd")
                        {
                            m_current_material->map_kd = map_filename(data, count);
                        }
                        else if (id == "map_Ks")
                        {
                            m_current_material->map_ks = map_filename(data, count);
                        }
                        else if (id == "map_Ke")
                        {
                            m_current_material->map_ke = map_filename(data, count);
                        }
                        else if (id == "map_bump" || id == "map_Bump"|| id == "bump")
                        {
                            m_current_material->map_bump = map_filename(data, count);
                        }
                        else if (id == "map_Ns")
                        {
                            m_current_material->map_ns = map_filename(data, count);
                        }
                        else if (id == "map_d")
                        {
                            m_current_material->map_d = map_filename(data, count);
                        }
                        else if (id == "disp")
                        {
                            m_current_material->map_disp = map_filename(data, count);
                        }
                        else if (id == "decal")
                        {
                            m_current_material->map_decal = map_filename(data, count);
                        }
                        else if (id == "refl")
                        {
                            m_current_material->map_refl = map_filename(data, count);
                        }
                        else if (id == "Pr")
                        {
                            m_current_material->pr = parse_float(data, count);
                            m_current_material->has_pr = true;
                        }
                        else if (id == "Pcr")
                        {
                            m_current_material->pcr = parse_float(data, count);
                            m_current_material->has_pcr = true;
                        }
                        else if (id == "Pc")
                        {
                            m_current_material->pc = parse_float(data, count);
                            m_current_material->has_pc = true;
                        }
                        else if (id == "Pm")
                        {
                            m_current_material->pm = parse_float(data, count);
                            m_current_material->has_pm = true;
                        }
                        else if (id == "Ps")
                        {
                            m_current_material->ps = parse_float(data, count);
                            m_current_material->has_ps = true;
                        }
                        else if (id == "anisor")
                        {
                            m_current_material->anisor = parse_float(data, count);
                            m_current_material->has_anisor = true;
                        }
                        else if (id == "aniso")
                        {
                            m_current_material->aniso = parse_float(data, count);
                            m_current_material->has_aniso = true;
                        }
                        else if (id == "map_Pr")
                        {
                            m_current_material->map_pr = map_filename(data, count);
                        }
                        else if (id == "map_Pm")
                        {
                            m_current_material->map_pm = map_filename(data, count);
                        }
                        else if (id == "map_Ps")
                        {
                            m_current_material->map_ps = map_filename(data, count);
                        }
                        else if (id == "norm")
                        {
                            m_current_material->map_norm = map_filename(data, count);
                        }
                        else
                        {
                            //printLine(Print::Verbose, "TODO: {}", id);
                        }

                        //printLine(Print::Verbose, "token: {} : {}", i, tokens[0]);
                    }

                    tokens.clear();
                }
            }

            if (second == std::string_view::npos)
                break;

            first = second + 1;
        }
    }

    void ReaderOBJ::parse_mtllib(const std::string_view* tokens, size_t count)
    {
        if (count < 1)
            return;

        for (size_t i = 0; i < count; ++i)
        {
            std::string filename(tokens[i]);
            replace(filename, "\\", "/");
            printLine(Print::Verbose, "mtllib: {}", filename);

            filesystem::File file(m_path, filename);

            std::string_view s(reinterpret_cast<const char *>(file.data()), file.size());
            parse_mtl(s);
        }
    }

    void ReaderOBJ::parse_usemtl(const std::string_view* tokens, size_t count)
    {
        if (count != 1)
        {
            // error
        }

        std::string name(tokens[0]);

        for (size_t index = 0; index < m_materials.size(); ++index)
        {
            if (m_materials[index].name == name)
            {
                m_face_material = u32(index);
                return;
            }
        }
    }

    void ReaderOBJ::parse_o(const std::string_view* tokens, size_t count)
    {
        if (count != 1)
        {
            // error
            return;
        }

        ObjectOBJ object;
        object.name = std::string(tokens[0]);
        m_objects.push_back(std::move(object));
        m_object = u32(m_objects.size() - 1);
        m_group = ~0u;
        m_weld.clear();
    }

    void ReaderOBJ::parse_g(const std::string_view* tokens, size_t count)
    {
        if (count != 1)
        {
            // error
            return;
        }

        ObjectOBJ& object = currentObject();

        GroupOBJ group;
        group.name = std::string(tokens[0]);
        group.mesh.flags = Vertex::Position | Vertex::Normal | Vertex::Texcoord;
        object.groups.push_back(std::move(group));
        m_group = u32(object.groups.size() - 1);
        m_weld.clear();
    }

    void ReaderOBJ::parse_s(const std::string_view* tokens, size_t count)
    {
        if (count != 1)
        {
            return;
        }

        if (tokens[0] == "off")
        {
            m_smoothing_group = 0;
        }
        else
        {
            m_smoothing_group = u32(parseInt(tokens[0]));
        }
    }

    ImportOBJ::ImportOBJ(const filesystem::Path& path, const std::string& filename)
        : Scene(path)
    {

        u64 time0 = mango::Time::ms();

        ReaderOBJ reader(path, filename);

        u64 time1 = mango::Time::ms();

        printLine("Materials: {}", reader.m_materials.size());

        std::unordered_map<std::string, u32> imageIndexByKey;
        auto addFileImage = [&](const std::string& filename) -> u32
        {
            if (filename.empty())
                return ImageSample::none;

            auto it = imageIndexByKey.find(filename);
            if (it != imageIndexByKey.end())
                return it->second;

            u32 idx = u32(images.size());
            images.push_back(ImageSource::fromFile(filename));
            imageIndexByKey.emplace(filename, idx);
            return idx;
        };

        for (const MaterialOBJ& materialobj : reader.m_materials)
        {
            Material material;

            material.name = materialobj.name;

            material.baseColorFactor = float32x4(materialobj.kd, materialobj.tr);
            material.emissiveFactor = materialobj.ke;

            if (materialobj.has_pm)
                material.metallicFactor = materialobj.pm;
            else
                material.metallicFactor = 0.0f;

            if (materialobj.has_pr)
            {
                material.roughnessFactor = materialobj.pr;
            }
            else if (materialobj.ns > 0.0f)
            {
                // Blinn-Phong exponent → GGX roughness (common OBJ fallback).
                material.roughnessFactor = std::sqrt(2.0f / (materialobj.ns + 2.0f));
            }
            else
            {
                material.roughnessFactor = 0.5f;
            }

            const u32 kd = addFileImage(materialobj.map_kd);
            if (kd != ImageSample::none)
                material.baseColor = ImageSample::from(kd, ImageSwizzle::rgba(), ImageColorSpace::sRGB);

            const u32 ke = addFileImage(materialobj.map_ke);
            if (ke != ImageSample::none)
                material.emissive = ImageSample::from(ke, ImageSwizzle::rgb1(), ImageColorSpace::sRGB);

            const std::string& normalMap = !materialobj.map_norm.empty()
                ? materialobj.map_norm
                : materialobj.map_bump;
            const u32 normalTex = addFileImage(normalMap);
            if (normalTex != ImageSample::none)
                material.normal = ImageSample::from(normalTex, ImageSwizzle::rgb1(), ImageColorSpace::Linear);

            const u32 pr = addFileImage(materialobj.map_pr);
            if (pr != ImageSample::none)
                material.roughness = ImageSample::from(pr, ImageSwizzle::r(), ImageColorSpace::Linear);

            const u32 pm = addFileImage(materialobj.map_pm);
            if (pm != ImageSample::none)
                material.metallic = ImageSample::from(pm, ImageSwizzle::r(), ImageColorSpace::Linear);

            const u32 opacity = addFileImage(materialobj.map_d);
            if (opacity != ImageSample::none)
                material.opacity = ImageSample::from(opacity, ImageSwizzle::r(), ImageColorSpace::Linear);

            const u32 ka = addFileImage(materialobj.map_ka);
            if (ka != ImageSample::none)
                material.occlusion = ImageSample::from(ka, ImageSwizzle::r(), ImageColorSpace::Linear);

            if (materialobj.has_pc)
                material.clearcoatFactor = materialobj.pc;

            if (materialobj.has_pcr)
                material.clearcoatRoughnessFactor = materialobj.pcr;

            if (materialobj.has_ps)
                material.sheenColorFactor = float32x3(materialobj.ps, materialobj.ps, materialobj.ps);

            const u32 sheen = addFileImage(materialobj.map_ps);
            if (sheen != ImageSample::none)
                material.sheenColor = ImageSample::from(sheen, ImageSwizzle::rgb1(), ImageColorSpace::sRGB);

            if (materialobj.has_aniso)
                material.anisotropyStrength = materialobj.aniso;

            if (materialobj.has_anisor)
                material.anisotropyRotation = materialobj.anisor;

            if (materialobj.tr < 1.0f || material.opacity)
                material.alphaMode = Material::AlphaMode::Blend;

            materials.push_back(material);
        }

        if (materials.empty())
        {
            // create default material
            Material material;

            material.name = "default";

            material.baseColorFactor = float32x4(1.0f, 1.0f, 1.0f, 1.0f);
            material.emissiveFactor = 0.0f;
            material.metallicFactor = 0.0f;
            material.roughnessFactor = 0.5f;

            materials.push_back(material);
        }

        u64 time2 = mango::Time::ms();
        u64 tangent_us = 0;

        printLine("Objects: {}", reader.m_objects.size());

        for (auto& object : reader.m_objects)
        {
            for (auto& group : object.groups)
            {
                reader.closeRun(group);
                IndexedMesh& mesh = group.mesh;

                if (reader.has_vertex_colors)
                {
                    mesh.flags |= Vertex::Color;
                    const size_t n = std::min(mesh.vertices.size(), group.srcPosition.size());
                    for (size_t i = 0; i < n; ++i)
                    {
                        const u32 positionIndex = group.srcPosition[i];
                        if (positionIndex > 0 && positionIndex <= reader.colors.size())
                            mesh.vertices[i].color = reader.colors[positionIndex - 1];
                    }
                }

                // Fill any missing normals from CW face geometry (outward).
                {
                    const size_t vertexCount = mesh.vertices.size();
                    bool anyMissing = false;

                    for (const Vertex& vertex : mesh.vertices)
                    {
                        if (square(vertex.normal) < 1.0e-12f)
                        {
                            anyMissing = true;
                            break;
                        }
                    }

                    if (anyMissing)
                    {
                        std::vector<float32x3> accumulated(vertexCount, float32x3(0.0f));
                        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
                        {
                            const u32 i0 = mesh.indices[i + 0];
                            const u32 i1 = mesh.indices[i + 1];
                            const u32 i2 = mesh.indices[i + 2];

                            const float32x3& p0 = mesh.vertices[i0].position;
                            const float32x3& p1 = mesh.vertices[i1].position;
                            const float32x3& p2 = mesh.vertices[i2].position;

                            const float32x3 faceNormal = normalize(cross(p0 - p2, p0 - p1));
                            accumulated[i0] = accumulated[i0] + faceNormal;
                            accumulated[i1] = accumulated[i1] + faceNormal;
                            accumulated[i2] = accumulated[i2] + faceNormal;
                        }

                        for (size_t i = 0; i < vertexCount; ++i)
                        {
                            if (square(mesh.vertices[i].normal) < 1.0e-12f)
                            {
                                const float32x3& n = accumulated[i];
                                mesh.vertices[i].normal = square(n) > 1.0e-12f ? normalize(n) : float32x3(0.0f, 1.0f, 0.0f);
                            }
                        }
                    }
                }

                const u64 tangent0 = mango::Time::us();
                mesh.computeTangents();
                tangent_us += mango::Time::us() - tangent0;

                auto ptr = std::make_unique<IndexedMesh>(std::move(mesh));

                Node node;

                node.name = object.name;
                node.transform = matrix4x4(1.0f);
                node.mesh = u32(meshes.size());

                nodes.push_back(node);
                meshes.push_back(std::move(ptr));
            } // groups
        } // objects

        printLine("Nodes: {}", nodes.size());

        // NOTE: we don't care about hierarchy in the .obj scene
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            u32 index = u32(i);
            roots.push_back(index);
        }

        u64 time3 = mango::Time::ms();

        printLine(Print::Verbose, "Reading: {} ms", time1 - time0);
        printLine(Print::Verbose, "Textures: {} ms", time2 - time1);
        printLine(Print::Verbose, "Finish: {} ms (tangents {} ms)", time3 - time2, tangent_us / 1000);
    }

} // namespace mango::import3d
