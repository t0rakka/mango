/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "usd_layer.hpp"

#include <mango/core/string.hpp>
#include <mango/core/exception.hpp>
#include <mango/core/print.hpp>
#include <mango/import3d/mesh.hpp>
#include <mango/math/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace mango::import3d::usd
{

namespace
{

    using import3d::ImageSample;
    using import3d::IndexedMesh;
    using import3d::Material;
    using import3d::Primitive;
    using import3d::Scene;
    using import3d::Vertex;

        struct Source
        {
            filesystem::Path anchor { "." };
            std::string file;
            std::shared_ptr<Layer> layer;
        };

    struct Stage
    {
        std::unordered_map<std::string, Source> cache;
        std::unordered_set<std::string> stack;

        u32 layersLoaded = 0;

        Layer* load(const filesystem::Path& anchor, const std::string& asset)
        {
            const std::string key = anchor.pathname() + "|" + asset;
            if (const auto it = cache.find(key); it != cache.end())
                return it->second.layer.get();
            if (!stack.insert(key).second)
                MANGO_EXCEPTION("[ImportUSD] layer cycle at {}", asset);
            const auto t0 = std::chrono::steady_clock::now();
            filesystem::File file(anchor, asset);
            if (!file.size())
                MANGO_EXCEPTION("[ImportUSD] missing layer {}", asset);
            const std::string dir = filesystem::getPath(asset);
            const std::string name = filesystem::removePath(asset);
            filesystem::Path child(anchor, dir);
            auto layer = parseLayer(ConstMemory(file.data(), file.size()), asset, child);
            Source source;
            source.anchor = child;
            source.file = name;
            source.layer = std::move(layer);
            Layer* raw = source.layer.get();
            cache.emplace(key, std::move(source));
            stack.erase(key);
            ++layersLoaded;
            const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            printLine(Print::Verbose, "[ImportUSD]   layer[{}] '{}' ({:.3f} seconds, {:.1f} MB)",
                layersLoaded, asset, sec, double(file.size()) / (1024.0 * 1024.0));
            return raw;
        }

        void gather(Layer* layer, std::vector<Layer*>& out)
        {
            out.push_back(layer);
            for (const std::string& sub : layer->subLayers)
                gather(load(layer->anchor, sub), out);
        }
    };

    double elapsedSeconds(std::chrono::steady_clock::time_point t0)
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    const PrimSpec* findPrim(const PrimSpec& prim, const std::string& path, const std::string& at)
    {
        if (at == path)
            return &prim;
        for (const auto& child : prim.children)
        {
            const std::string next = at == "/" ? "/" + child->name : at + "/" + child->name;
            if (const PrimSpec* found = findPrim(*child, path, next))
                return found;
        }
        return nullptr;
    }

    PrimSpec copySpec(const PrimSpec& src)
    {
        PrimSpec dst;
        dst.name = src.name;
        dst.typeName = src.typeName;
        dst.specifier = src.specifier;
        dst.attributes = src.attributes;
        dst.variantSelection = src.variantSelection;
        dst.references = src.references;
        dst.payloads = src.payloads;
        dst.inherits = src.inherits;
        dst.hasReferences = src.hasReferences;
        dst.hasPayloads = src.hasPayloads;
        dst.hasInherits = src.hasInherits;
        for (const auto& child : src.children)
            dst.children.push_back(std::make_unique<PrimSpec>(copySpec(*child)));
        return dst;
    }

    void mergeMissing(PrimSpec& dst, const PrimSpec& src)
    {
        if (dst.name.empty())
            dst.name = src.name;
        if (dst.typeName.empty())
            dst.typeName = src.typeName;
        for (const auto& [name, attr] : src.attributes)
            dst.attributes.try_emplace(name, attr);
        for (const auto& [set, sel] : src.variantSelection)
            dst.variantSelection.emplace(set, sel);
        for (const auto& child : src.children)
        {
            const auto it = std::find_if(dst.children.begin(), dst.children.end(), [&] (const auto& have)
            {
                return have->name == child->name;
            });
            if (it == dst.children.end())
                dst.children.push_back(std::make_unique<PrimSpec>(copySpec(*child)));
            else
                mergeMissing(**it, *child);
        }
    }

    std::vector<Ref> refsOf(const ListOp& op)
    {
        if (op.explicitList)
            return op.explicitRefs;
        std::vector<Ref> refs = op.prependedRefs;
        refs.insert(refs.end(), op.appendedRefs.begin(), op.appendedRefs.end());
        return refs;
    }

    PrimSpec composeAt(Stage& stage, const std::vector<Layer*>& layers, const std::string& path);

    void applyArcs(Stage& stage, const std::vector<Layer*>& layers, const Layer& layer, const PrimSpec& spec, PrimSpec& dst)
    {
        for (const auto& [set, sel] : dst.variantSelection)
        {
            const auto setIt = spec.variants.find(set);
            if (setIt == spec.variants.end())
                continue;
            const auto selIt = setIt->second.find(sel);
            if (selIt != setIt->second.end() && selIt->second)
                mergeMissing(dst, *selIt->second);
        }
        if (spec.hasInherits)
        {
            for (const std::string& target : spec.inherits.prepended)
            {
                PrimSpec inherited = composeAt(stage, layers, target);
                mergeMissing(dst, inherited);
            }
        }
        for (const Ref& ref : refsOf(spec.references))
        {
            if (ref.asset.empty())
                continue;
            Layer* next = stage.load(layer.anchor, ref.asset);
            std::vector<Layer*> stack;
            stage.gather(next, stack);
            const std::string target = ref.prim.empty() ? "/" : ref.prim;
            PrimSpec referenced = composeAt(stage, stack, target);
            mergeMissing(dst, referenced);
        }
        for (const Ref& ref : refsOf(spec.payloads))
        {
            if (ref.asset.empty())
                continue;
            Layer* next = stage.load(layer.anchor, ref.asset);
            std::vector<Layer*> stack;
            stage.gather(next, stack);
            PrimSpec referenced = composeAt(stage, stack, ref.prim.empty() ? "/" : ref.prim);
            mergeMissing(dst, referenced);
        }
    }

    PrimSpec composeAt(Stage& stage, const std::vector<Layer*>& layers, const std::string& path)
    {
        PrimSpec dst;
        std::vector<std::pair<const Layer*, const PrimSpec*>> specs;
        for (const Layer* layer : layers)
        {
            if (const PrimSpec* spec = findPrim(*layer->root, path, "/"))
                specs.emplace_back(layer, spec);
        }
        // Strongest layer first — keep its specifier so `class` prims stay Class
        // and are skipped at scene emit (instead of leaking into the draw list).
        if (!specs.empty())
            dst.specifier = specs.front().second->specifier;
        for (const auto& [layer, spec] : specs)
        {
            (void)layer;
            mergeMissing(dst, *spec);
        }
        for (const auto& [layer, spec] : specs)
            applyArcs(stage, layers, *layer, *spec, dst);
        return dst;
    }

    bool needsComposition(const PrimSpec& prim)
    {
        if (prim.hasReferences || prim.hasPayloads || prim.hasInherits || !prim.variants.empty())
            return true;
        for (const auto& child : prim.children)
        {
            if (needsComposition(*child))
                return true;
        }
        return false;
    }

    void composeChildren(Stage& stage, const std::vector<Layer*>& layers, PrimSpec& prim, const std::string& path)
    {
        for (auto& child : prim.children)
        {
            // Children introduced by inherits/references may have no local path.
            // Retain their prior opinions when composing the local layer stack.
            const std::string childPath = path == "/" ? "/" + child->name : path + "/" + child->name;
            PrimSpec full = composeAt(stage, layers, childPath);
            mergeMissing(full, *child);
            *child = std::move(full);
            composeChildren(stage, layers, *child, childPath);
        }
    }

    const Attribute* attr(const PrimSpec& prim, const std::string& name)
    {
        const auto it = prim.attributes.find(name);
        return it == prim.attributes.end() ? nullptr : &it->second;
    }

    std::string text(const Attribute* attribute)
    {
        return attribute && attribute->value.kind == Value::Kind::String ? attribute->value.s : std::string();
    }

    math::Matrix4x4 opMatrix(const std::string& name, const Value& value)
    {
        if (name.find("translate") != std::string::npos && value.kind == Value::Kind::Float3)
            return math::Matrix4x4::translate(float(value.v[0]), float(value.v[1]), float(value.v[2]));
        if (name.find("scale") != std::string::npos && value.kind == Value::Kind::Float3)
            return math::Matrix4x4::scale(float(value.v[0]), float(value.v[1]), float(value.v[2]));
        // USD rotateXYZ / rotateX/Y/Z are authored in degrees.
        if (name.find("rotateXYZ") != std::string::npos && value.kind == Value::Kind::Float3)
        {
            constexpr float kDeg = 0.017453292519943295f;
            return math::Matrix4x4::rotateXYZ(
                float(value.v[0]) * kDeg, float(value.v[1]) * kDeg, float(value.v[2]) * kDeg);
        }
        if (name.find("orient") != std::string::npos && value.kind == Value::Kind::Quat)
            return math::Matrix4x4(math::Quaternion(float(value.v[0]), float(value.v[1]), float(value.v[2]), float(value.v[3])));
        if (value.kind == Value::Kind::Matrix && value.numbers.size() == 16)
        {
            float m[16];
            for (int i = 0; i < 16; ++i)
                m[i] = float(value.numbers[size_t(i)]);
            return math::Matrix4x4(m);
        }
        return math::Matrix4x4(1.0f);
    }

    math::Matrix4x4 localTransform(const PrimSpec& prim)
    {
        const Attribute* order = attr(prim, "xformOpOrder");
        math::Matrix4x4 m(1.0f);
        if (!order || order->value.strings.empty())
            return m;
        // Last op in the list is the most local, so it is applied first.
        // Row-vector product built from the end yields scale * rotate * translate
        // for the usual [translate, orient, scale] order.
        for (auto it = order->value.strings.rbegin(); it != order->value.strings.rend(); ++it)
        {
            const Attribute* op = attr(prim, *it);
            if (!op)
                continue;
            m = m * opMatrix(*it, op->value);
        }
        return m;
    }

    void triangulate(const PrimSpec& prim, IndexedMesh& mesh)
    {
        const Attribute* points = attr(prim, "points");
        const Attribute* counts = attr(prim, "faceVertexCounts");
        const Attribute* indices = attr(prim, "faceVertexIndices");
        if (!points || !counts || !indices || points->value.kind != Value::Kind::Vec3Array)
            return;
        const std::vector<double>& xyz = points->value.numbers;
        const std::vector<double>& faces = counts->value.numbers;
        const std::vector<double>& corners = indices->value.numbers;
        const bool right = text(attr(prim, "orientation")) != "leftHanded";
        const Attribute* uv = attr(prim, "primvars:st");
        if (!uv)
            uv = attr(prim, "primvars:UV");
        // A fan emits three corners per triangle. Count only complete faces.
        size_t consumed = 0;
        size_t outputCount = 0;
        for (double countValue : faces)
        {
            const int count = int(countValue);
            if (count < 3 || size_t(count) > corners.size() - consumed)
                break;
            consumed += size_t(count);
            outputCount += size_t(count - 2) * 3;
        }
        mesh.vertices.reserve(outputCount);
        mesh.indices.reserve(outputCount);

        size_t cursor = 0;
        for (double countValue : faces)
        {
            const int count = int(countValue);
            if (count < 3 || cursor + size_t(count) > corners.size())
                break;
            const int i0 = int(corners[cursor]);
            for (int i = 1; i + 1 < count; ++i)
            {
                int a = i0;
                int b = int(corners[cursor + size_t(i)]);
                int c = int(corners[cursor + size_t(i + 1)]);
                if (right)
                    std::swap(b, c);
                Vertex v[3];
                const int ids[3] = { a, b, c };
                for (int k = 0; k < 3; ++k)
                {
                    const size_t p = size_t(ids[k]) * 3;
                    if (p + 2 < xyz.size())
                        v[k].position = float32x3(float(xyz[p]), float(xyz[p + 1]), float(xyz[p + 2]));
                    if (uv && uv->value.kind == Value::Kind::Vec2Array)
                    {
                        const size_t t = size_t(ids[k]) * 2;
                        if (t + 1 < uv->value.numbers.size())
                        {
                            v[k].texcoord = float32x2(float(uv->value.numbers[t]), 1.0f - float(uv->value.numbers[t + 1]));
                            mesh.flags |= Vertex::Texcoord;
                        }
                    }
                }
                mesh.vertices.insert(mesh.vertices.end(), v, v + 3);
                const u32 base = u32(mesh.indices.size());
                mesh.indices.push_back(base);
                mesh.indices.push_back(base + 1);
                mesh.indices.push_back(base + 2);
            }
            cursor += size_t(count);
        }
        mesh.flags |= Vertex::Position;
        if (mesh.primitives.empty())
        {
            Primitive primitive;
            primitive.count = u32(mesh.indices.size());
            mesh.primitives.push_back(primitive);
        }
    }

    u32 materialIndex(Scene& scene, const PrimSpec& prim, const std::unordered_map<std::string, const PrimSpec*>& byPath, const std::string& primPath)
    {
        const Attribute* binding = attr(prim, "material:binding");
        if (!binding || binding->connection.empty())
            return 0;
        std::string path = binding->connection;
        if (!path.empty() && path.front() == '<')
            path = path.substr(1, path.size() - (path.back() == '>' ? 2 : 1));
        const auto it = byPath.find(path);
        if (it == byPath.end())
            return 0;
        const PrimSpec& materialPrim = *it->second;
        const Attribute* surface = attr(materialPrim, "outputs:surface");
        std::string shaderPath = surface ? surface->connection : std::string();
        const size_t dot = shaderPath.rfind('.');
        if (dot != std::string::npos)
            shaderPath = shaderPath.substr(0, dot);
        if (!shaderPath.empty() && shaderPath.front() == '<')
            shaderPath = shaderPath.substr(1, shaderPath.size() - (shaderPath.back() == '>' ? 2 : 1));
        const auto shaderIt = byPath.find(shaderPath);
        const PrimSpec* shader = shaderIt == byPath.end() ? nullptr : shaderIt->second;
        Material material;
        material.name = materialPrim.name;
        if (shader)
        {
            if (const Attribute* color = attr(*shader, "inputs:diffuseColor"))
            {
                if (color->value.kind == Value::Kind::Float3)
                    material.baseColorFactor = float32x4(float(color->value.v[0]), float(color->value.v[1]), float(color->value.v[2]), 1.0f);
            }
            if (const Attribute* rough = attr(*shader, "inputs:roughness"); rough && rough->value.kind == Value::Kind::Float)
                material.roughnessFactor = float(rough->value.f);
            if (const Attribute* metal = attr(*shader, "inputs:metallic"); metal && metal->value.kind == Value::Kind::Float)
                material.metallicFactor = float(metal->value.f);
        }
        (void)primPath;
        scene.materials.push_back(std::move(material));
        return u32(scene.materials.size() - 1);
    }

    u32 emitMesh(Scene& scene, const PrimSpec& prim, const std::unordered_map<std::string, const PrimSpec*>& byPath,
                 const std::string& path)
    {
        auto indexed = std::make_unique<IndexedMesh>();
        triangulate(prim, *indexed);
        if (indexed->indices.empty())
            return ~0u;
        if (indexed->flags & Vertex::Texcoord)
            indexed->computeTangents();
        const u32 mesh = u32(scene.meshes.size());
        indexed->primitives.back().material = materialIndex(scene, prim, byPath, path);
        scene.meshes.push_back(std::move(indexed));
        return mesh;
    }

    // First Mesh under prim (depth-first) → scene mesh index, or ~0u.
    u32 collectPrototypeMesh(Scene& scene, const PrimSpec& prim, const std::string& path,
                             const std::unordered_map<std::string, const PrimSpec*>& byPath)
    {
        if (prim.typeName == "Mesh" || attr(prim, "points"))
            return emitMesh(scene, prim, byPath, path);
        for (const auto& child : prim.children)
        {
            const std::string childPath = path + "/" + child->name;
            const u32 mesh = collectPrototypeMesh(scene, *child, childPath, byPath);
            if (mesh != ~0u)
                return mesh;
        }
        return ~0u;
    }

    math::Matrix4x4 instanceTransform(const std::vector<double>& positions, const std::vector<double>& orients,
                                      const std::vector<double>& scales, size_t i)
    {
        math::Matrix4x4 m(1.0f);
        if (scales.size() >= (i + 1) * 3)
        {
            m = math::Matrix4x4::scale(float(scales[i * 3 + 0]), float(scales[i * 3 + 1]), float(scales[i * 3 + 2]));
        }
        if (orients.size() >= (i + 1) * 4)
        {
            // Stored xyzw from crate; Quaternion ctor is (x,y,z,w).
            const float qx = float(orients[i * 4 + 0]);
            const float qy = float(orients[i * 4 + 1]);
            const float qz = float(orients[i * 4 + 2]);
            const float qw = float(orients[i * 4 + 3]);
            m = m * math::Matrix4x4(math::Quaternion(qx, qy, qz, qw));
        }
        if (positions.size() >= (i + 1) * 3)
        {
            m = m * math::Matrix4x4::translate(
                float(positions[i * 3 + 0]), float(positions[i * 3 + 1]), float(positions[i * 3 + 2]));
        }
        return m;
    }

    u32 meshInstancePool(Scene& scene, u32 mesh)
    {
        for (u32 i = 0; i < scene.meshInstances.size(); ++i)
        {
            if (scene.meshInstances[i].mesh == mesh)
                return i;
        }
        MeshInstances pool;
        pool.mesh = mesh;
        scene.meshInstances.push_back(std::move(pool));
        return u32(scene.meshInstances.size() - 1);
    }

    void expandPointInstancer(Scene& scene, const PrimSpec& prim, const std::string& path,
                              const math::Matrix4x4& parentWorld,
                              const std::unordered_map<std::string, const PrimSpec*>& byPath)
    {
        const Attribute* positions = attr(prim, "positions");
        const Attribute* protoIndices = attr(prim, "protoIndices");
        if (!positions || !protoIndices || positions->value.kind != Value::Kind::Vec3Array)
        {
            printLine(Print::Verbose, "[ImportUSD] PointInstancer '{}' missing positions/protoIndices — skipped", path);
            return;
        }

        // Prototype meshes: prefer `prototypes` relationship targets, else Prototypes/* children.
        std::vector<u32> protoMeshes;
        std::vector<std::string> protoPaths;
        if (const Attribute* prototypes = attr(prim, "prototypes"))
        {
            auto addTarget = [&] (const std::string& target)
            {
                std::string p = target;
                if (!p.empty() && p.front() == '<')
                    p = p.substr(1, p.size() - (p.back() == '>' ? 2 : 1));
                if (std::find(protoPaths.begin(), protoPaths.end(), p) != protoPaths.end())
                    return;
                const auto it = byPath.find(p);
                if (it == byPath.end())
                    return;
                const u32 mesh = collectPrototypeMesh(scene, *it->second, p, byPath);
                if (mesh != ~0u)
                {
                    protoMeshes.push_back(mesh);
                    protoPaths.push_back(p);
                }
            };
            if (!prototypes->connection.empty())
                addTarget(prototypes->connection);
            for (const std::string& s : prototypes->value.strings)
                addTarget(s);
        }
        if (protoMeshes.empty())
        {
            for (const auto& child : prim.children)
            {
                if (child->name != "Prototypes")
                    continue;
                for (const auto& proto : child->children)
                {
                    const std::string p = path + "/Prototypes/" + proto->name;
                    const u32 mesh = collectPrototypeMesh(scene, *proto, p, byPath);
                    if (mesh != ~0u)
                    {
                        protoMeshes.push_back(mesh);
                        protoPaths.push_back(p);
                    }
                }
            }
        }
        if (protoMeshes.empty())
        {
            printLine(Print::Verbose, "[ImportUSD] PointInstancer '{}' has no prototype meshes — skipped", path);
            return;
        }

        const std::vector<double>& pos = positions->value.numbers;
        const std::vector<double>& idx = protoIndices->value.numbers;
        static const std::vector<double> kEmpty;
        const Attribute* orientAttr = attr(prim, "orientations");
        const Attribute* scaleAttr = attr(prim, "scales");
        const std::vector<double>& orients = orientAttr ? orientAttr->value.numbers : kEmpty;
        const std::vector<double>& scales = scaleAttr ? scaleAttr->value.numbers : kEmpty;

        const size_t count = idx.size();
        printLine(Print::Verbose, "[ImportUSD] PointInstancer '{}' — {} instances, {} prototypes",
            path, count, protoMeshes.size());
        const auto t0 = std::chrono::steady_clock::now();

        // One compact transform pool per prototype mesh (not millions of Nodes).
        std::vector<u32> poolOfProto(protoMeshes.size());
        for (size_t p = 0; p < protoMeshes.size(); ++p)
        {
            poolOfProto[p] = meshInstancePool(scene, protoMeshes[p]);
            scene.meshInstances[poolOfProto[p]].transforms.reserve(
                scene.meshInstances[poolOfProto[p]].transforms.size() + count);
        }

        size_t written = 0;
        for (size_t i = 0; i < count; ++i)
        {
            const int proto = int(idx[i]);
            if (proto < 0 || size_t(proto) >= protoMeshes.size())
                continue;
            // Row-vector: world = local * parentWorld.
            const math::Matrix4x4 local = instanceTransform(pos, orients, scales, i);
            scene.meshInstances[poolOfProto[size_t(proto)]].transforms.push_back(local * parentWorld);
            ++written;
            if ((written % 250000) == 0)
            {
                printLine(Print::Verbose, "[ImportUSD]   ... {} / {} instances ({:.3f} seconds)",
                    written, count, elapsedSeconds(t0));
            }
        }
        printLine(Print::Verbose, "[ImportUSD]   PointInstancer '{}' done — {} transforms ({:.3f} seconds)",
            path, written, elapsedSeconds(t0));
    }

    void addNode(Scene& scene, const PrimSpec& prim, const std::string& path, u32 parent, bool isRoot,
                 const std::unordered_map<std::string, const PrimSpec*>& byPath, const math::Matrix4x4& axis,
                 const math::Matrix4x4& parentWorld)
    {
        if (prim.specifier == PrimSpec::Specifier::Class)
            return;
        if (prim.typeName == "Material" || prim.typeName == "Shader" || prim.typeName == "GeomSubset")
            return;
        import3d::Node node;
        node.name = prim.name.empty() ? prim.typeName : prim.name;
        node.transform = localTransform(prim);
        if (isRoot)
            node.transform = node.transform * axis;
        const bool mesh = prim.typeName == "Mesh" || attr(prim, "points");
        if (mesh)
        {
            const u32 meshIndex = emitMesh(scene, prim, byPath, path);
            if (meshIndex != ~0u)
                node.mesh = meshIndex;
        }
        const u32 index = u32(scene.nodes.size());
        scene.nodes.push_back(std::move(node));
        if (isRoot)
            scene.roots.push_back(index);
        else if (parent < scene.nodes.size())
            scene.nodes[parent].children.push_back(index);

        const math::Matrix4x4 world = scene.nodes[index].transform * parentWorld;

        if (prim.typeName == "PointInstancer")
        {
            // TEMP: skip vegetation/debris scatter (millions of instances thrash the GPU).
            // Prototypes are templates only — do not emit them at the PI origin either.
            printLine(Print::Verbose, "[ImportUSD] PointInstancer '{}' — skipped (instances disabled)", path);
            return;
        }

        for (const auto& child : prim.children)
        {
            const std::string childPath = path == "/" ? "/" + child->name : path + "/" + child->name;
            addNode(scene, *child, childPath, index, false, byPath, axis, world);
        }
    }

    void indexPrims(const PrimSpec& prim, const std::string& path, std::unordered_map<std::string, const PrimSpec*>& out)
    {
        out[path] = &prim;
        for (const auto& child : prim.children)
            indexPrims(*child, path == "/" ? "/" + child->name : path + "/" + child->name, out);
    }

} // namespace

void importStage(Scene& scene, const filesystem::Path& anchor, const std::string& filename, int subdivision)
{
    (void)subdivision;
    const auto tTotal = std::chrono::steady_clock::now();
    printLine(Print::Verbose, "[ImportUSD] loading '{}'", filename);

    filesystem::File file(anchor, filename);
    if (!file.size())
        MANGO_EXCEPTION("[ImportUSD] cannot read {}", filename);

    filesystem::Path layerAnchor = anchor;
    std::string layerFile = filename;
    std::unique_ptr<filesystem::Path> package;
    const u8* bytes = file.data();
    if (file.size() >= 4 && bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4)
    {
        package = std::make_unique<filesystem::Path>(ConstMemory(bytes, file.size()), ".zip");
        for (const filesystem::FileInfo& info : *package)
        {
            const std::string ext = toLower(filesystem::getExtension(info.name));
            if (ext == ".usd" || ext == ".usda" || ext == ".usdc")
            {
                layerFile = info.name;
                layerAnchor = filesystem::Path(*package, filesystem::getPath(info.name));
                break;
            }
        }
        if (layerFile == filename)
            MANGO_EXCEPTION("[ImportUSD] usdz package has no usd layer");
    }

    Stage stage;
    const std::string key = layerAnchor.pathname() + "|" + layerFile;
    std::shared_ptr<filesystem::File> packed;
    ConstMemory layerMemory = file;
    if (package)
    {
        packed = std::make_shared<filesystem::File>(*package, layerFile);
        if (!packed->size())
            MANGO_EXCEPTION("[ImportUSD] usdz layer {} is empty", layerFile);
        layerMemory = *packed;
    }

    auto t0 = std::chrono::steady_clock::now();
    Source root;
    root.anchor = layerAnchor;
    root.file = layerFile;
    root.layer = parseLayer(layerMemory, layerFile, layerAnchor);
    Layer* layer = root.layer.get();
    stage.cache.emplace(key, std::move(root));
    printLine(Print::Verbose, "[ImportUSD] root layer parsed ({:.3f} seconds)", elapsedSeconds(t0));

    t0 = std::chrono::steady_clock::now();
    printLine(Print::Verbose, "[ImportUSD] resolving subLayers ({} authored)...", layer->subLayers.size());
    std::vector<Layer*> layers;
    stage.gather(layer, layers);
    printLine(Print::Verbose, "[ImportUSD] {} layers ready ({:.3f} seconds)",
        layers.size(), elapsedSeconds(t0));

    t0 = std::chrono::steady_clock::now();
    printLine(Print::Verbose, "[ImportUSD] composing stage...");
    // A standalone layer with no composition arcs already has the final tree.
    PrimSpec composed;
    const PrimSpec* rootPrim = layer->root.get();
    if (layers.size() > 1 || needsComposition(*rootPrim))
    {
        composed = composeAt(stage, layers, "/");
        composeChildren(stage, layers, composed, "/");
        rootPrim = &composed;
    }
    printLine(Print::Verbose, "[ImportUSD] compose done ({:.3f} seconds)", elapsedSeconds(t0));

    math::Matrix4x4 axis(1.0f);
    if (layer->upAxis == "Z" || layer->upAxis == "z")
    {
        float c[16] = {
            1, 0, 0, 0,
            0, 0, -1, 0,
            0, 1, 0, 0,
            0, 0, 0, 1
        };
        axis = math::Matrix4x4(c);
    }
    const math::Matrix4x4 reflect = math::Matrix4x4::scale(1.0f, 1.0f, -1.0f);
    axis = reflect * axis * reflect;

    t0 = std::chrono::steady_clock::now();
    printLine(Print::Verbose, "[ImportUSD] building scene nodes / PointInstancers...");
    std::unordered_map<std::string, const PrimSpec*> byPath;
    indexPrims(*rootPrim, "/", byPath);
    const math::Matrix4x4 identity(1.0f);
    for (const auto& child : rootPrim->children)
        addNode(scene, *child, "/" + child->name, 0, true, byPath, axis, identity);
    printLine(Print::Verbose, "[ImportUSD] scene emit done ({:.3f} seconds)", elapsedSeconds(t0));

    size_t instanceCount = 0;
    for (const MeshInstances& pool : scene.meshInstances)
        instanceCount += pool.transforms.size();
    printLine(Print::Verbose,
        "[ImportUSD] {} nodes, {} meshes, {} materials, {} instances ({} pools) — total {:.3f} seconds",
        scene.nodes.size(), scene.meshes.size(), scene.materials.size(),
        instanceCount, scene.meshInstances.size(), elapsedSeconds(tTotal));
}

} // namespace mango::import3d::usd
