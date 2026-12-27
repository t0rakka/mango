/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <mango/core/exception.hpp>
#include <mango/core/hash.hpp>
#include <mango/core/hash_map.hpp>
#include <mango/core/pointer.hpp>
#include <mango/import3d/import_3ds.hpp>

// Autodesk 3D Studio R4
namespace
{
    using namespace mango;
    using namespace mango::import3d;

    // A child owns only its declared payload. Advancing the parent before dispatch
    // also handles empty optional chunks and extensions on known leaf records.
    struct Chunk
    {
        const u8* p = nullptr;
        size_t remaining = 0;
        u16 id = 0;

        const u8* take(size_t bytes)
        {
            if (bytes > remaining)
                MANGO_EXCEPTION("[Import3DS] Truncated chunk {:#06x}.", id);
            const u8* data = p;
            p += bytes;
            remaining -= bytes;
            return data;
        }

        u8 byte() { return *take(1); }
        u16 word() { return littleEndian::uload16(take(2)); }
        u32 dword() { return littleEndian::uload32(take(4)); }

        float rawScalar() { return littleEndian::uload32f(take(4)); }

        float scalar()
        {
            float value = rawScalar();
            if (!std::isfinite(value))
                MANGO_EXCEPTION("[Import3DS] Non-finite value in chunk {:#06x}.", id);
            return value;
        }

        float32x3 vector() { return float32x3 { scalar(), scalar(), scalar() }; }

        std::string text()
        {
            auto end = static_cast<const u8*>(std::memchr(p, 0, remaining));
            if (!end)
                MANGO_EXCEPTION("[Import3DS] Unterminated string in chunk {:#06x}.", id);
            size_t length = end - p;
            return std::string(reinterpret_cast<const char*>(take(length + 1)), length);
        }

        bool next(Chunk& child)
        {
            if (!remaining)
                return false;
            u16 type = word();
            u32 size = dword();
            if (size < 6)
                MANGO_EXCEPTION("[Import3DS] Invalid chunk size for {:#06x}.", type);
            child = { take(size - 6), size - 6, type };
            return true;
        }

        matrix4x4 matrix()
        {
            matrix4x4 m(1.0f);
            for (int i = 0; i < 4; ++i)
                m[i] = float32x4(vector(), i == 3 ? 1.0f : 0.0f);
            return m;
        }
    };

    // 3DS Z-up to Mango Y-up, including the handedness change.
    float32x3 remap(float32x3 v)
    {
        return float32x3(-v.x, v.z, -v.y);
    }

    float32x3 unit(float32x3 v, float32x3 fallback)
    {
        float d = dot(v, v);
        return d > 0 && std::isfinite(d) ? v / std::sqrt(d) : fallback;
    }

    float32x3 readColor(Chunk c)
    {
        if (c.id == 0x0010 || c.id == 0x0013)
            return c.vector();
        const u8* rgb = c.take(3);
        return float32x3(rgb[0], rgb[1], rgb[2]) / 255.0f;
    }

    float32x3 color(Chunk c)
    {
        float32x3 value = 0;
        Chunk item;
        while (c.next(item))
        {
            if (item.id == 0x0012 || item.id == 0x0013)
                return readColor(item); // Prefer the linear variant when both are present.
            if (item.id == 0x0010 || item.id == 0x0011)
                value = readColor(item);
        }
        return value;
    }

    float percent(Chunk c)
    {
        Chunk item;
        while (c.next(item))
        {
            if (item.id == 0x0030)
                return std::min(item.word() * 0.01f, 1.0f);
            if (item.id == 0x0031)
                return std::clamp(item.scalar(), 0.0f, 1.0f);
        }
        return 0;
    }

    struct Texture3DS
    {
        std::string filename;
        UvTransform transform;
        float amount = 1;
    };

    Texture3DS readTexture(Chunk c)
    {
        Texture3DS map;
        auto& uv = map.transform;
        Chunk item;
        while (c.next(item))
        {
            switch (item.id)
            {
                case 0x0030: map.amount = item.word() * 0.01f; break;
                case 0x0031: map.amount = item.scalar(); break;
                case 0xa300: map.filename = item.text(); break;
                case 0xa351: MANGO_UNREFERENCED(item.word()); break; // tiling flags
                case 0xa353: MANGO_UNREFERENCED(item.scalar()); break; // blur
                case 0xa354: uv.scale.x = item.scalar(); break;
                case 0xa356: uv.scale.y = item.scalar(); break;
                case 0xa358: uv.offset.x = item.scalar(); break;
                case 0xa35a: uv.offset.y = item.scalar(); break;
                case 0xa35c: uv.rotation = item.scalar(); break;
                case 0xa360: case 0xa362: case 0xa364: case 0xa366: case 0xa368:
                    MANGO_UNREFERENCED(readColor(item)); // tint
                    break;
            }
        }

        // 3DS offsets move the map, and scaling/rotation use the texture centre.
        // Convert to Mango's top-left UVs and origin-based scale, rotate, offset.
        uv.rotation = -uv.rotation;
        const float cs = std::cos(uv.rotation);
        const float sn = std::sin(uv.rotation);
        float x = 0.5f * uv.scale.x;
        float y = 0.5f * uv.scale.y;
        uv.offset = float32x2(0.5f - uv.offset.x - cs * x + sn * y,
                              0.5f + uv.offset.y - sn * x - cs * y);
        return map;
    }

    struct Material3DS
    {
        std::string name;
        float32x3 diffuse = 1;
        float shininess = -1;
        float transparency = 0;
        float illumination = 0;
        bool twosided = false;
        Texture3DS base, opacity, emissive;
    };

    Material3DS readMaterial(Chunk c)
    {
        Material3DS m;
        Chunk item;
        while (c.next(item))
        {
            switch (item.id)
            {
                case 0xa000: m.name = item.text(); break;
                case 0xa010: case 0xa030: MANGO_UNREFERENCED(color(item)); break; // ambient, specular
                case 0xa020: m.diffuse = color(item); break;
                case 0xa040: m.shininess = percent(item); break;
                case 0xa041: case 0xa052: case 0xa053: MANGO_UNREFERENCED(percent(item)); break;
                case 0xa050: m.transparency = percent(item); break;
                case 0xa080: m.illumination = 1; break;
                case 0xa081: m.twosided = true; break;
                case 0xa082: case 0xa083: case 0xa085: // decal, additive, wireframe
                case 0xa088: case 0xa08c: case 0xa08e: // face mapping, soften, absolute wire
                case 0xa240: case 0xa250: // falloff and reflection blur switches
                    MANGO_UNREFERENCED(item.id);
                    break;
                case 0xa084: m.illumination = percent(item); break;
                case 0xa087: MANGO_UNREFERENCED(item.scalar()); break; // wire width
                case 0xa100: case 0xa252: MANGO_UNREFERENCED(item.word()); break;
                case 0xa200: m.base = readTexture(item); break;
                case 0xa210: m.opacity = readTexture(item); break;
                case 0xa33d: m.emissive = readTexture(item); break;
                // Secondary diffuse, specular, reflection, height (not a normal
                // map), gloss and their masks have no equivalent scene binding.
                case 0xa33a: case 0xa204: case 0xa220: case 0xa230: case 0xa33c:
                case 0xa33e: case 0xa340: case 0xa342: case 0xa344: case 0xa346:
                case 0xa348: case 0xa34a: case 0xa34c:
                    MANGO_UNREFERENCED(readTexture(item));
                    break;
                case 0xa310: // automatic cubic reflection
                    MANGO_UNREFERENCED(item.dword());
                    MANGO_UNREFERENCED(item.dword());
                    MANGO_UNREFERENCED(item.dword());
                    break;
            }
        }
        return m;
    }

    struct Face3DS
    {
        u16 index[3];
        u16 flags;
        u32 smoothing = 0;
        u32 group = 0; // zero is reserved for unassigned faces
    };

    struct Mesh3DS
    {
        std::string name;
        std::vector<float32x3> positions;
        std::vector<float32x2> mappings;
        std::vector<Face3DS> faces;
        std::vector<std::string> groups;
        matrix4x4 axis { 1.0f };
    };

    void readFaces(Chunk c, Mesh3DS& mesh)
    {
        mesh.faces.resize(c.word());
        for (auto& face : mesh.faces)
        {
            for (auto& index : face.index)
                index = c.word();
            face.flags = c.word();
        }

        Chunk item;
        while (c.next(item))
        {
            switch (item.id)
            {
                case 0x4130:
                {
                    mesh.groups.push_back(item.text());
                    int count = item.word();
                    for (int i = 0; i < count; ++i)
                    {
                        u16 index = item.word();
                        if (index >= mesh.faces.size())
                            MANGO_EXCEPTION("[Import3DS] Invalid material face index {}.", index);
                        // As in the original per-face reader, the last assignment wins.
                        mesh.faces[index].group = u32(mesh.groups.size());
                    }
                    break;
                }
                case 0x4150:
                    for (auto& face : mesh.faces)
                        face.smoothing = item.dword();
                    break;
                case 0x4190:
                    for (int i = 0; i < 6; ++i)
                        MANGO_UNREFERENCED(item.text()); // box map
                    break;
            }
        }
    }

    Mesh3DS readMesh(Chunk c, const std::string& name)
    {
        Mesh3DS mesh;
        mesh.name = name;
        Chunk item;
        while (c.next(item))
        {
            switch (item.id)
            {
                case 0x4110:
                    mesh.positions.resize(item.word());
                    for (auto& v : mesh.positions)
                        v = remap(item.vector());
                    break;
                case 0x4111:
                    // Some exporters emit a six-byte chunk with no count at all.
                    if (item.remaining)
                    {
                        int count = item.word();
                        for (int i = 0; i < count; ++i)
                            MANGO_UNREFERENCED(item.word());
                    }
                    break;
                case 0x4120: readFaces(item, mesh); break;
                case 0x4140:
                    mesh.mappings.resize(item.word());
                    for (auto& uv : mesh.mappings)
                    {
                        // Some exporters leave NaNs on unmapped corners.
                        const float u = item.rawScalar();
                        const float v = item.rawScalar();
                        uv.x = std::isfinite(u) ? u : 0;
                        uv.y = std::isfinite(v) ? 1.0f - v : 0;
                    }
                    break;
                case 0x4160:
                {
                    const matrix4x4 basis(-1,0,0,0, 0,0,-1,0, 0,1,0,0, 0,0,0,1);
                    mesh.axis = transpose(basis) * item.matrix() * basis;
                    break;
                }
                case 0x4165: MANGO_UNREFERENCED(item.byte()); break; // mesh palette index
                case 0x4170: // mapping gizmo
                    if (item.remaining == 86)
                        MANGO_UNREFERENCED(item.word()); // projection
                    MANGO_UNREFERENCED(item.scalar()); // tile U
                    MANGO_UNREFERENCED(item.scalar()); // tile V
                    MANGO_UNREFERENCED(item.vector()); // position
                    MANGO_UNREFERENCED(item.scalar()); // scale
                    MANGO_UNREFERENCED(item.matrix());
                    MANGO_UNREFERENCED(item.vector()); // planar size, cylinder height
                    break;
            }
        }
        for (const auto& face : mesh.faces)
            for (u16 index : face.index)
                if (index >= mesh.positions.size())
                    MANGO_EXCEPTION("[Import3DS] Invalid vertex index {} in '{}'.", index, name);
        return mesh;
    }

    // Scene currently has no camera or light bindings. Read the records anyway,
    // keeping their named keyframer nodes available as transform parents.
    void readLightProperties(Chunk c, bool spot)
    {
        Chunk item;
        while (c.next(item))
        {
            switch (item.id)
            {
                case 0x0010: case 0x0011: case 0x0012: case 0x0013:
                    MANGO_UNREFERENCED(readColor(item));
                    break;
                case 0x4610:
                    MANGO_UNREFERENCED(item.vector()); // target
                    MANGO_UNREFERENCED(item.scalar()); // hotspot
                    MANGO_UNREFERENCED(item.scalar()); // falloff
                    if (!spot)
                        readLightProperties(item, true);
                    break;
                case 0x4620: case 0x4625: case 0x4627: case 0x4630: // off, attenuate, shadows
                case 0x4650: case 0x4651: case 0x4652: // cone, rectangular, overshoot
                    MANGO_UNREFERENCED(item.id);
                    break;
                case 0x4641:
                    MANGO_UNREFERENCED(item.scalar()); // shadow bias
                    MANGO_UNREFERENCED(item.scalar()); // shadow filter
                    MANGO_UNREFERENCED(item.word());   // map size
                    break;
                case 0x4653: case 0x4654: MANGO_UNREFERENCED(item.text()); break;
                case 0x4656: case 0x4657: case 0x4658: // roll, aspect, ray bias
                case 0x4659: case 0x465a: case 0x465b: // inner/outer range, multiplier
                    MANGO_UNREFERENCED(item.scalar());
                    break;
            }
        }
    }

    void readCamera(Chunk c)
    {
        MANGO_UNREFERENCED(c.vector()); // position
        MANGO_UNREFERENCED(c.vector()); // target
        MANGO_UNREFERENCED(c.scalar()); // bank
        MANGO_UNREFERENCED(c.scalar()); // lens
        Chunk item;
        while (c.next(item))
        {
            if (item.id == 0x4710)
                MANGO_UNREFERENCED(item.id); // show cone
            if (item.id == 0x4720)
            {
                MANGO_UNREFERENCED(item.scalar()); // near
                MANGO_UNREFERENCED(item.scalar()); // far
            }
        }
    }

    void readViewport(Chunk c)
    {
        if (c.id == 0x7001)
        {
            // Layout style, active view and swap state.
            for (int i = 0; i < 7; ++i)
                MANGO_UNREFERENCED(c.word());
        }
        Chunk view;
        while (c.next(view))
        {
            switch (view.id)
            {
                case 0x3010: case 0x3020: case 0x3030: case 0x3040:
                case 0x3050: case 0x3060: case 0x3070:
                    MANGO_UNREFERENCED(view.vector()); // position
                    MANGO_UNREFERENCED(view.scalar()); // width
                    if (view.id == 0x3070)
                        MANGO_UNREFERENCED(view.vector()); // user angles
                    break;
                case 0x3080: MANGO_UNREFERENCED(view.text()); break;
                case 0x7012:
                    for (int i = 0; i < 7; ++i)
                        MANGO_UNREFERENCED(view.word()); // flags, rectangle, type
                    // Unused views can have uninitialized zoom, centre and angles.
                    for (int i = 0; i < 6; ++i)
                        MANGO_UNREFERENCED(view.rawScalar());
                    MANGO_UNREFERENCED(view.take(11)); // fixed-width camera name
                    break;
                case 0x7020:
                    for (int i = 0; i < 4; ++i)
                        MANGO_UNREFERENCED(view.word()); // viewport rectangle
                    break;
            }
        }
    }

    struct Node3DS
    {
        u32 id = 0;
        u16 parent = 0xffff;
        std::string name, instance;
        bool object = false;
        bool keyed = false;
        float32x3 position = 0;
        float32x3 pivot = 0;
        float32x3 scale = 1;
        matrix4x4 rotation { 1.0f };
    };

    // Use the first transform samples for a static pose. Later rotation keys
    // are incremental, so they cannot be treated as absolute orientations.
    void readTrack(Chunk c, Node3DS& node)
    {
        MANGO_UNREFERENCED(c.word()); // track flags
        MANGO_UNREFERENCED(c.dword());
        MANGO_UNREFERENCED(c.dword());
        const u32 count = c.dword();
        for (u32 i = 0; i < count; ++i)
        {
            const s32 frame = s32(c.dword());
            MANGO_UNREFERENCED(frame);
            const u16 flags = c.word();
            // Optional tension, continuity, bias, ease-to and ease-from.
            for (int bit = 0; bit < 5; ++bit)
                if (flags & (1 << bit))
                    MANGO_UNREFERENCED(c.scalar());

            switch (c.id)
            {
                case 0xb020:
                {
                    float32x3 position = remap(c.vector());
                    if (!i)
                    {
                        node.position = position;
                        node.keyed = true;
                    }
                    break;
                }
                case 0xb021:
                {
                    float angle = c.scalar();
                    float32x3 axis = remap(c.vector());
                    if (!i && dot(axis, axis) > 0)
                    {
                        // The handedness change cancels 3DS's negative rotation angle.
                        node.rotation = matrix4x4::rotate(angle, unit(axis, float32x3(1, 0, 0)));
                        node.keyed = true;
                    }
                    break;
                }
                case 0xb022:
                {
                    float32x3 scale = c.vector();
                    if (!i)
                    {
                        node.scale = float32x3(scale.x, scale.z, scale.y);
                        node.keyed = true;
                    }
                    break;
                }
                case 0xb023: case 0xb024: case 0xb027: case 0xb028:
                    MANGO_UNREFERENCED(c.scalar()); // FOV, roll, hotspot, falloff
                    break;
                case 0xb025: MANGO_UNREFERENCED(c.vector()); break; // color
                case 0xb026: MANGO_UNREFERENCED(c.text()); break; // morph target
                case 0xb029: break; // hide keys have no payload
            }
        }
    }

    Node3DS readNode(Chunk c, u32 index)
    {
        Node3DS node;
        node.id = index;
        node.object = c.id == 0xb002;
        Chunk item;
        while (c.next(item))
        {
            switch (item.id)
            {
                case 0xb010:
                    node.name = item.text();
                    MANGO_UNREFERENCED(item.dword()); // node flags
                    node.parent = item.word();
                    break;
                case 0xb011: node.instance = item.text(); break;
                case 0xb013: node.pivot = remap(item.vector()); break;
                case 0xb014:
                    MANGO_UNREFERENCED(item.vector()); // bounding box
                    MANGO_UNREFERENCED(item.vector());
                    break;
                case 0xb015: MANGO_UNREFERENCED(item.scalar()); break; // morph smoothing
                case 0xb020: case 0xb021: case 0xb022: case 0xb023: case 0xb024:
                case 0xb025: case 0xb026: case 0xb027: case 0xb028: case 0xb029:
                    readTrack(item, node);
                    break;
                case 0xb030: node.id = item.word(); break;
            }
        }
        return node;
    }

    struct Reader3DS
    {
        float masterScale = 1;
        std::vector<Material3DS> materials;
        std::vector<Mesh3DS> meshes;
        std::vector<Node3DS> nodes;

        explicit Reader3DS(ConstMemory memory)
        {
            Chunk file { memory.address, memory.size };
            Chunk main, item;
            if (!file.next(main) || main.id != 0x4d4d)
                MANGO_EXCEPTION("[Import3DS] Incorrect header.");
            while (main.next(item))
            {
                switch (item.id)
                {
                    case 0x0002: MANGO_UNREFERENCED(item.dword()); break; // version
                    case 0x3d3d: readEditor(item); break;
                    case 0xb000: readKeyframer(item); break;
                }
            }
        }

        void readObject(Chunk c)
        {
            const std::string name = c.text();
            Chunk item;
            while (c.next(item))
            {
                switch (item.id)
                {
                    case 0x4010: case 0x4011: case 0x4012: case 0x4013:
                    case 0x4014: case 0x4015: case 0x4016: case 0x4017:
                        MANGO_UNREFERENCED(item.id); // editor visibility, shadows, frozen, etc.
                        break;
                    case 0x4100: meshes.push_back(readMesh(item, name)); break;
                    case 0x4600:
                        MANGO_UNREFERENCED(item.vector()); // position
                        readLightProperties(item, false);
                        break;
                    case 0x4700: readCamera(item); break;
                }
            }
        }

        void readEditor(Chunk c)
        {
            Chunk item;
            while (c.next(item))
            {
                switch (item.id)
                {
                    case 0x3000: case 0x7001: readViewport(item); break;
                    case 0x3d3e: MANGO_UNREFERENCED(item.dword()); break;
                    case 0x0100: masterScale = item.scalar(); break;
                    case 0xafff: materials.push_back(readMaterial(item)); break;
                    case 0x4000: readObject(item); break;
                    case 0x1101: case 0x1201: case 0x1301: // background mode
                    case 0x2201: case 0x2301: case 0x2303: // fog and distance cue switches
                        MANGO_UNREFERENCED(item.id);
                        break;
                    case 0x1100: MANGO_UNREFERENCED(item.text()); break; // background
                    case 0x1400: case 0x1410: case 0x1450: case 0x1460:
                        MANGO_UNREFERENCED(item.scalar()); // shadows
                        break;
                    case 0x1420: case 0x1430: MANGO_UNREFERENCED(item.word()); break;
                    case 0x1440: MANGO_UNREFERENCED(item.dword()); break;
                    case 0x1500: MANGO_UNREFERENCED(item.vector()); break;
                    case 0x1300: // gradient midpoint
                        MANGO_UNREFERENCED(item.scalar());
                        [[fallthrough]];
                    case 0x1200: case 0x2100: // background and ambient colors
                    case 0x2200: case 0x2300: case 0x2302: // fog and distance cue
                    {
                        if (item.id >= 0x2200)
                        {
                            MANGO_UNREFERENCED(item.vector());
                            if (item.id == 0x2302)
                                MANGO_UNREFERENCED(item.dword());
                            else
                                MANGO_UNREFERENCED(item.scalar());
                        }
                        Chunk value;
                        while (item.next(value))
                            if (value.id >= 0x0010 && value.id <= 0x0013)
                                MANGO_UNREFERENCED(readColor(value));
                        break;
                    }
                }
            }
        }

        void readKeyframer(Chunk c)
        {
            Chunk item;
            while (c.next(item))
            {
                switch (item.id)
                {
                    case 0x3000: case 0x7001: readViewport(item); break;
                    case 0xb001: case 0xb002: case 0xb003: case 0xb004:
                    case 0xb005: case 0xb006: case 0xb007:
                        nodes.push_back(readNode(item, u32(nodes.size())));
                        break;
                    case 0xb008:
                        MANGO_UNREFERENCED(item.dword()); // first frame
                        MANGO_UNREFERENCED(item.dword()); // last frame
                        break;
                    case 0xb009: MANGO_UNREFERENCED(item.dword()); break; // current frame
                    case 0xb00a:
                        MANGO_UNREFERENCED(item.word()); // revision
                        MANGO_UNREFERENCED(item.text()); // scene filename
                        MANGO_UNREFERENCED(item.dword()); // duration
                        break;
                }
            }
        }
    };

    void unwrapTexcoord(float& a, float& b, float& c)
    {
        float s0 = std::min({a, b, c});
        float s1 = std::max({a, b, c});
        float d = s1 - s0;
        if (d > 0.8f)
        {
            d = std::ceil(d);
            a += (a < 0.5f) * d;
            b += (b < 0.5f) * d;
            c += (c < 0.5f) * d;
        }
    }

    void fixTexcoordWrapping(Triangle& triangle, u32 flags)
    {
        enum
        {
            WRAP_U = 0x0008,
            WRAP_V = 0x0010,
        };

        if (flags & WRAP_U)
        {
            float& x0 = triangle.vertex[0].texcoord.x;
            float& x1 = triangle.vertex[1].texcoord.x;
            float& x2 = triangle.vertex[2].texcoord.x;
            unwrapTexcoord(x0, x1, x2);
        }

        if (flags & WRAP_V)
        {
            float& y0 = triangle.vertex[0].texcoord.y;
            float& y1 = triangle.vertex[1].texcoord.y;
            float& y2 = triangle.vertex[2].texcoord.y;
            unwrapTexcoord(y0, y1, y2);
        }
    }

    // UV seams can split a position into several vertex indices. Share normal
    // contributions by position while retaining the per-corner texture coords.
    struct PositionHash
    {
        size_t operator () (const float32x3& p) const
        {
            return size_t(xx3hash64(0, { reinterpret_cast<const u8*>(&p), sizeof(p) }));
        }
    };

    struct PositionEqual
    {
        bool operator () (const float32x3& a, const float32x3& b) const
        {
            return std::memcmp(&a, &b, sizeof(a)) == 0;
        }
    };

    struct Corner
    {
        u32 next;
        float32x3 weighted;
    };

    std::unique_ptr<IndexedMesh> buildMesh(const Mesh3DS& mesh, const std::vector<u32>& materials)
    {
        auto result = std::make_unique<IndexedMesh>();
        if (mesh.faces.empty())
            return result;

        FlatHashMap<float32x3, u32, PositionHash, PositionEqual> sharing;
        sharing.reserve(mesh.positions.size());
        std::vector<u32> positionGroup;
        positionGroup.reserve(mesh.positions.size());
        for (const auto& position : mesh.positions)
        {
            auto it = sharing.try_emplace(position, u32(sharing.size())).first;
            positionGroup.push_back(it->second);
        }

        const size_t count = mesh.faces.size();
        std::vector<u32> first(sharing.size(), ~0u);
        std::vector<Corner> corners(count * 3);
        std::vector<float32x3> normals(count);
        std::vector<size_t> sizes(materials.size());
        for (size_t i = count; i-- > 0;)
        {
            const auto& face = mesh.faces[i];
            ++sizes[face.group];
            const auto& a = mesh.positions[face.index[0]];
            const auto& b = mesh.positions[face.index[1]];
            const auto& c = mesh.positions[face.index[2]];
            // Preserve the file's clockwise outside winding.
            const float32x3 n = cross(c - a, b - a);
            const float area = std::sqrt(dot(n, n));
            normals[i] = unit(n, float32x3(0, 1, 0));
            if (!face.smoothing || !(area > 0) || !std::isfinite(area))
                continue;
            for (int j = 0; j < 3; ++j)
            {
                const u16 v = face.index[j];
                const auto& p = mesh.positions[v];
                const auto e0 = mesh.positions[face.index[(j + 1) % 3]] - p;
                const auto e1 = mesh.positions[face.index[(j + 2) % 3]] - p;
                const float angle = std::atan2(area, dot(e0, e1));
                u32& head = first[positionGroup[v]];
                corners[i * 3 + j] = { head, normals[i] * angle };
                head = u32(i * 3 + j);
            }
        }

        std::vector<Mesh> groups(materials.size());
        for (size_t i = 0; i < groups.size(); ++i)
        {
            groups[i].flags = Vertex::Position | Vertex::Normal;
            if (!mesh.mappings.empty())
                groups[i].flags |= Vertex::Texcoord;
            groups[i].triangles.reserve(sizes[i]);
        }

        for (size_t i = 0; i < count; ++i)
        {
            const auto& face = mesh.faces[i];
            Triangle& triangle = groups[face.group].triangles.emplace_back();
            for (int j = 0; j < 3; ++j)
            {
                const u16 v = face.index[j];
                Vertex& vertex = triangle.vertex[j];
                vertex.position = mesh.positions[v];
                if (v < mesh.mappings.size())
                    vertex.texcoord = mesh.mappings[v];
                vertex.normal = normals[i];
                if (face.smoothing)
                {
                    float32x3 normal = 0;
                    for (u32 k = first[positionGroup[v]]; k != ~0u; k = corners[k].next)
                        if (face.smoothing & mesh.faces[k / 3].smoothing)
                            normal += corners[k].weighted;
                    vertex.normal = unit(normal, normals[i]);
                }
            }
            fixTexcoordWrapping(triangle, face.flags);
        }
        for (size_t i = 0; i < groups.size(); ++i)
            if (!groups[i].triangles.empty())
                result->append(groups[i], materials[i]);
        return result;
    }

    void buildNodes(Scene& scene, const Reader3DS& reader)
    {
        // Several keyframer objects can instance one editor mesh. Duplicate
        // editor names are paired in file order before reusing the first mesh.
        std::unordered_map<std::string, std::vector<u32>> byName;
        for (size_t i = reader.meshes.size(); i-- > 0;)
            byName[reader.meshes[i].name].push_back(u32(i));

        const u32 count = u32(reader.nodes.size());
        scene.nodes.resize(count);
        std::unordered_map<u32, u32> ids;
        for (u32 i = 0; i < count; ++i)
            ids.emplace(reader.nodes[i].id, i);

        Node root;
        root.transform = matrix4x4::scale(reader.masterScale);
        std::vector<u32> parents(count, ~0u);
        for (u32 i = 0; i < count; ++i)
        {
            u16 parent = reader.nodes[i].parent;
            auto it = ids.find(parent);
            if (parent != 0xffff && it != ids.end())
                parents[i] = it->second;
        }

        // Check parent links iteratively, including forward references.
        std::vector<u8> state(count);
        for (u32 i = 0; i < count; ++i)
        {
            u32 j = i;
            while (j != ~0u && !state[j])
            {
                state[j] = 1;
                j = parents[j];
            }
            if (j != ~0u && state[j] == 1)
                MANGO_EXCEPTION("[Import3DS] Cyclic node hierarchy.");
            for (j = i; j != ~0u && state[j] == 1; j = parents[j])
                state[j] = 2;

            Node& parent = parents[i] == ~0u ? root : scene.nodes[parents[i]];
            parent.children.push_back(i);
        }

        std::vector<bool> used(reader.meshes.size());
        for (u32 i = 0; i < count; ++i)
        {
            const Node3DS& key = reader.nodes[i];
            Node& node = scene.nodes[i];
            node.name = key.instance.empty() ? key.name : key.instance;
            node.transform = matrix4x4::scale(key.scale.x, key.scale.y, key.scale.z) *
                key.rotation * matrix4x4::translate(key.position.x, key.position.y, key.position.z);

            auto it = byName.find(key.name);
            if (!key.object || it == byName.end())
                continue;
            auto& indices = it->second;
            const u32 index = indices.back();
            if (indices.size() > 1)
                indices.pop_back();
            used[index] = true;

            // Editor points are in world coordinates. Undo the mesh basis
            // before applying a keyed pose. The pivot belongs to the geometry,
            // never to the transforms inherited by the object's children.
            const auto& axis = reader.meshes[index].axis;
            const float det = axis.determinant3x3();
            matrix4x4 local(1.0f);
            if (key.keyed && det != 0 && std::isfinite(det))
            {
                local = inverse(axis);
                if (det < 0)
                    local = local * matrix4x4::scale(-1, 1, 1);
            }
            local = local * matrix4x4::translate(-key.pivot.x, -key.pivot.y, -key.pivot.z);
            if (node.children.empty())
            {
                node.mesh = index;
                node.transform = local * node.transform;
            }
            else
            {
                Node geometry;
                geometry.name = key.name;
                geometry.mesh = index;
                geometry.transform = local;
                node.children.push_back(u32(scene.nodes.size()));
                scene.nodes.push_back(std::move(geometry));
            }
        }

        // Files without a keyframer (or with only partial tracks) also have
        // ordinary editor meshes. Their points already include the placement.
        for (u32 i = 0; i < reader.meshes.size(); ++i)
        {
            if (used[i])
                continue;
            Node node;
            node.name = reader.meshes[i].name;
            node.mesh = i;
            root.children.push_back(u32(scene.nodes.size()));
            scene.nodes.push_back(std::move(node));
        }
        scene.roots.push_back(u32(scene.nodes.size()));
        scene.nodes.push_back(std::move(root));
    }

} // namespace

namespace mango::import3d
{
    Import3DS::Import3DS(const filesystem::Path& path, const std::string& filename)
        : Scene(path)
    {
        filesystem::File file(path, filename);
        Reader3DS reader(file);

        std::unordered_map<std::string, u32> imageIndices;
        auto sample = [&](const Texture3DS& map, ImageSwizzle swizzle, ImageColorSpace space)
        {
            if (map.filename.empty())
                return ImageSample {};
            auto [it, inserted] = imageIndices.emplace(map.filename, u32(images.size()));
            if (inserted)
                images.push_back(ImageSource::fromFile(map.filename));
            ImageSample result = ImageSample::from(it->second, swizzle, space);
            result.transform = map.transform;
            return result;
        };

        std::unordered_map<std::string, u32> materialIndices;
        for (const auto& src : reader.materials)
        {
            materialIndices.emplace(src.name, u32(materials.size()));
            Material& m = materials.emplace_back();
            m.name = src.name;
            m.twosided = src.twosided;
            m.metallicFactor = 0;
            // Approximate a Phong exponent of 2^(10 * shininess) as roughness.
            m.roughnessFactor = src.shininess < 0 ? 0.5f :
                std::sqrt(2.0f / (2.0f + std::exp2(10.0f * src.shininess)));
            m.baseColor = sample(src.base, ImageSwizzle::rgba(), ImageColorSpace::sRGB);
            m.opacity = sample(src.opacity, ImageSwizzle::r(), ImageColorSpace::Linear);
            m.emissive = sample(src.emissive, ImageSwizzle::rgb1(), ImageColorSpace::sRGB);
            // Classic 3DS maps replace diffuse, which is often black on textured models.
            float32x3 diffuse = m.baseColor ? float32x3(1) : src.diffuse;
            m.baseColorFactor = float32x4(diffuse, 1 - src.transparency);
            if (src.transparency > 0 || m.opacity)
                m.alphaMode = Material::AlphaMode::Blend;
            if (m.emissive)
                m.emissiveFactor = float32x3(src.emissive.amount);
            else if (src.illumination > 0)
            {
                m.emissive = m.baseColor;
                m.emissiveFactor = diffuse * src.illumination;
            }
        }

        u32 fallback = ~0u;
        auto defaultMaterial = [&]()
        {
            if (fallback == ~0u)
            {
                fallback = u32(materials.size());
                auto& m = materials.emplace_back();
                m.metallicFactor = 0;
                m.roughnessFactor = 0.5f;
            }
            return fallback;
        };
        if (materials.empty())
            defaultMaterial();

        for (const auto& mesh : reader.meshes)
        {
            // Resolve names after the entire editor chunk, including materials
            // declared after the object that references them.
            std::vector<u32> groups(mesh.groups.size() + 1);
            if (std::any_of(mesh.faces.begin(), mesh.faces.end(), [](const Face3DS& f) { return !f.group; }))
                groups[0] = defaultMaterial();
            for (size_t i = 0; i < mesh.groups.size(); ++i)
            {
                auto it = materialIndices.find(mesh.groups[i]);
                groups[i + 1] = it == materialIndices.end() ? defaultMaterial() : it->second;
            }
            meshes.push_back(buildMesh(mesh, groups));
        }
        buildNodes(*this, reader);
    }

} // namespace mango::import3d
