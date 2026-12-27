/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "usd_layer.hpp"

#include <mango/core/exception.hpp>
#include <mango/core/half.hpp>

#include <cstring>
#include <limits>
#include <unordered_map>

#if defined(MANGO_IMPORT3D_LZ4)
    #include <lz4.h>
#endif

namespace mango::import3d::usd
{
namespace
{

    constexpr uint64_t kArrayBit = 1ull << 63;
    constexpr uint64_t kInlineBit = 1ull << 62;
    constexpr uint64_t kCompressedBit = 1ull << 61;
    constexpr size_t kMinCompressed = 16;

    enum Type : uint32_t
    {
        TypeBool = 1, TypeUChar = 2, TypeInt = 3, TypeUInt = 4, TypeInt64 = 5, TypeUInt64 = 6,
        TypeHalf = 7, TypeFloat = 8, TypeDouble = 9, TypeString = 10, TypeToken = 11, TypeAsset = 12,
        TypeMatrix2d = 13, TypeMatrix3d = 14, TypeMatrix4d = 15,
        TypeQuatd = 16, TypeQuatf = 17, TypeQuath = 18,
        TypeVec2d = 19, TypeVec2f = 20, TypeVec2h = 21, TypeVec2i = 22,
        TypeVec3d = 23, TypeVec3f = 24, TypeVec3h = 25, TypeVec3i = 26,
        TypeVec4d = 27, TypeVec4f = 28, TypeVec4h = 29, TypeVec4i = 30,
        TypeTokenListOp = 32, TypeStringListOp = 33, TypePathListOp = 34,
        TypeReferenceListOp = 35, TypePathVector = 40, TypeTokenVector = 41,
        TypeSpecifier = 42, TypeVariantSelectionMap = 45, TypeTimeSamples = 46,
        TypePayload = 47, TypePayloadListOp = 55,
    };

    struct Rep
    {
        uint64_t data = 0;
        bool array() const { return (data & kArrayBit) != 0; }
        bool inlined() const { return (data & kInlineBit) != 0; }
        bool compressed() const { return (data & kCompressedBit) != 0; }
        uint32_t type() const { return uint32_t((data >> 48) & 0xff); }
        uint64_t payload() const { return data & ((1ull << 48) - 1); }
    };

    // Returns the number of bytes written, or 0 on failure. The destination
    // capacity is an upper bound; crate integer blocks do not fill it.
    size_t decompress(const char* src, size_t srcSize, char* dst, size_t dstCap)
    {
#if !defined(MANGO_IMPORT3D_LZ4)
        (void)src; (void)srcSize; (void)dst; (void)dstCap;
        MANGO_EXCEPTION("[ImportUSD] crate files need lz4");
#else
        if (!srcSize || !dstCap)
            return 0;
        const int chunks = int(static_cast<unsigned char>(*src++));
        --srcSize;
        if (chunks == 0)
        {
            const int n = LZ4_decompress_safe(src, dst, int(srcSize), int(dstCap));
            return n < 0 ? 0 : size_t(n);
        }
        size_t filled = 0;
        for (int i = 0; i < chunks; ++i)
        {
            if (srcSize < sizeof(int32_t) || filled >= dstCap)
                return 0;
            int32_t chunk = 0;
            std::memcpy(&chunk, src, sizeof(chunk));
            src += sizeof(chunk);
            srcSize -= sizeof(chunk);
            if (chunk < 0 || size_t(chunk) > srcSize)
                return 0;
            const int room = int(std::min(dstCap - filled, size_t(0x7E000000)));
            const int n = LZ4_decompress_safe(src, dst + filled, chunk, room);
            if (n < 0)
                return 0;
            src += chunk;
            srcSize -= size_t(chunk);
            filled += size_t(n);
        }
        return filled;
#endif
    }

    template <typename Int>
    void decodeInts(const char* data, size_t count, Int* out)
    {
        using SInt = std::make_signed_t<Int>;
        using Small = std::conditional_t<sizeof(Int) == 4, int8_t, int16_t>;
        using Medium = std::conditional_t<sizeof(Int) == 4, int16_t, int32_t>;
        SInt common {};
        std::memcpy(&common, data, sizeof(common));
        data += sizeof(common);
        const char* codes = data;
        const char* bits = data + (count * 2 + 7) / 8;
        SInt prev = 0;
        auto take = [&] (int n)
        {
            const uint8_t code = uint8_t(*codes++);
            for (int i = 0; i < n; ++i)
            {
                switch ((code >> (2 * i)) & 3)
                {
                    case 0: prev += common; break;
                    case 1:
                    {
                        Small s {};
                        std::memcpy(&s, bits, sizeof(s));
                        bits += sizeof(s);
                        prev += SInt(s);
                        break;
                    }
                    case 2:
                    {
                        Medium s {};
                        std::memcpy(&s, bits, sizeof(s));
                        bits += sizeof(s);
                        prev += SInt(s);
                        break;
                    }
                    default:
                    {
                        SInt s {};
                        std::memcpy(&s, bits, sizeof(s));
                        bits += sizeof(s);
                        prev += s;
                        break;
                    }
                }
                *out++ = Int(prev);
            }
        };
        size_t left = count;
        while (left >= 4)
        {
            take(4);
            left -= 4;
        }
        if (left)
            take(int(left));
    }

    struct Field
    {
        uint32_t token = 0;
        Rep value;
    };

    struct SpecRec
    {
        uint32_t path = 0;
        uint32_t fieldSet = 0;
        uint32_t type = 0;
    };

    class Crate
    {
    public:
        explicit Crate(ConstMemory memory)
            : m_data(reinterpret_cast<const uint8_t*>(memory.address))
            , m_size(size_t(memory.size))
        {
            if (m_size < 88 || std::memcmp(m_data, "PXR-USDC", 8) != 0)
                MANGO_EXCEPTION("[ImportUSD] not a crate file");
            m_version = int(m_data[8]) * 100 + int(m_data[9]);
            if (m_data[8] != 0 || m_data[9] < 4)
                MANGO_EXCEPTION("[ImportUSD] crate {}.{} is older than 0.4", int(m_data[8]), int(m_data[9]));
            int64_t toc = 0;
            std::memcpy(&toc, m_data + 16, sizeof(toc));
            if (toc < 0 || size_t(toc) >= m_size)
                MANGO_EXCEPTION("[ImportUSD] crate table of contents is outside the file");
            readContents(size_t(toc));
        }

        std::unique_ptr<Layer> layer(const std::string& id, const filesystem::Path& anchor)
        {
            auto out = std::make_unique<Layer>();
            out->id = id;
            out->anchor = anchor;
            out->root = std::make_unique<PrimSpec>();
            out->root->name = "/";
            std::unordered_map<std::string, PrimSpec*> index;
            index["/"] = out->root.get();

            for (const SpecRec& spec : m_specs)
            {
                if (spec.path >= m_paths.size())
                    continue;
                const std::string& path = m_paths[spec.path];
                if (spec.type == 6 || spec.type == 7)
                    ensure(index, path)->specifier = specifierOf(spec);
            }
            for (const SpecRec& spec : m_specs)
            {
                if (spec.path >= m_paths.size())
                    continue;
                const std::string& path = m_paths[spec.path];
                if (spec.type == 6 || spec.type == 7)
                    applyPrim(index, path, spec);
                else if (spec.type == 1 || spec.type == 8)
                    applyProperty(index, path, spec);
            }
            if (PrimSpec* meta = index["/"])
            {
                if (const auto it = meta->attributes.find("defaultPrim"); it != meta->attributes.end())
                    out->defaultPrim = it->second.value.s;
                if (const auto it = meta->attributes.find("upAxis"); it != meta->attributes.end())
                    out->upAxis = it->second.value.s;
                if (const auto it = meta->attributes.find("subLayers"); it != meta->attributes.end())
                    out->subLayers = it->second.value.strings;
            }
            return out;
        }

    private:
        const uint8_t* m_data;
        size_t m_size;
        size_t m_pos = 0;
        int m_version = 0;
        std::vector<std::string> m_tokens;
        std::vector<uint32_t> m_strings; // STRINGS section: indices into m_tokens
        std::vector<std::string> m_paths;
        std::vector<Field> m_fields;
        std::vector<uint32_t> m_fieldSets;
        std::vector<SpecRec> m_specs;

        void seek(size_t at)
        {
            if (at > m_size)
                MANGO_EXCEPTION("[ImportUSD] crate seek past end");
            m_pos = at;
        }

        template <typename T>
        T read()
        {
            if (m_pos + sizeof(T) > m_size)
                MANGO_EXCEPTION("[ImportUSD] crate ended early");
            T v {};
            std::memcpy(&v, m_data + m_pos, sizeof(v));
            m_pos += sizeof(T);
            return v;
        }

        void raw(void* dst, size_t n)
        {
            if (m_pos + n > m_size)
                MANGO_EXCEPTION("[ImportUSD] crate ended early");
            std::memcpy(dst, m_data + m_pos, n);
            m_pos += n;
        }

        std::vector<uint32_t> readPacked(size_t count)
        {
            const uint64_t packed = read<uint64_t>();
            if (m_pos + packed > m_size)
                MANGO_EXCEPTION("[ImportUSD] crate block is truncated");
            const size_t work = count ? sizeof(int32_t) + (count * 2 + 7) / 8 + count * sizeof(int32_t) : 1;
            std::vector<char> decoded(work);
            if (count && !decompress(reinterpret_cast<const char*>(m_data + m_pos), size_t(packed), decoded.data(), work))
                MANGO_EXCEPTION("[ImportUSD] crate block failed to decompress");
            m_pos += size_t(packed);
            std::vector<uint32_t> out(count);
            if (count)
                decodeInts(decoded.data(), count, out.data());
            return out;
        }

        std::string token(uint32_t index) const
        {
            if (index >= m_tokens.size())
                return {};
            return m_tokens[index];
        }

        // Asset paths / dictionary keys use the STRINGS table (token indirection).
        std::string stringAt(uint32_t index) const
        {
            if (index >= m_strings.size())
                return {};
            return token(m_strings[index]);
        }

        void readContents(size_t toc)
        {
            seek(toc);
            const uint64_t sections = read<uint64_t>();
            struct Section { char name[16]; int64_t start; int64_t size; };
            std::vector<Section> list;
            list.resize(size_t(sections));
            if (sections)
                raw(list.data(), list.size() * sizeof(Section));
            auto find = [&] (const char* name) -> const Section*
            {
                for (const Section& section : list)
                    if (std::strncmp(section.name, name, 16) == 0)
                        return &section;
                return nullptr;
            };
            if (const Section* section = find("TOKENS"))
                readTokens(size_t(section->start));
            if (const Section* section = find("STRINGS"))
                readStrings(size_t(section->start));
            if (const Section* section = find("FIELDS"))
                readFields(size_t(section->start));
            if (const Section* section = find("FIELDSETS"))
                readFieldSets(size_t(section->start));
            if (const Section* section = find("PATHS"))
                readPaths(size_t(section->start));
            if (const Section* section = find("SPECS"))
                readSpecs(size_t(section->start));
        }

        void readTokens(size_t start)
        {
            seek(start);
            const uint64_t count = read<uint64_t>();
            const uint64_t rawSize = read<uint64_t>();
            const uint64_t packed = read<uint64_t>();
            std::vector<char> chars;
            chars.resize(size_t(rawSize));
            const size_t got = chars.empty() ? 0 : decompress(reinterpret_cast<const char*>(m_data + m_pos), size_t(packed), chars.data(), chars.size());
            if (!chars.empty() && got != chars.size())
                MANGO_EXCEPTION("[ImportUSD] crate tokens failed to decompress");
            m_pos += size_t(packed);
            m_tokens.clear();
            size_t at = 0;
            for (uint64_t i = 0; i < count && at < chars.size(); ++i)
            {
                m_tokens.emplace_back(chars.data() + at);
                at += m_tokens.back().size() + 1;
            }
        }

        void readStrings(size_t start)
        {
            seek(start);
            const uint64_t count = read<uint64_t>();
            m_strings.resize(size_t(count));
            for (uint64_t i = 0; i < count; ++i)
                m_strings[size_t(i)] = read<uint32_t>();
        }

        void readFields(size_t start)
        {
            seek(start);
            const uint64_t count = read<uint64_t>();
            const auto names = readPacked(size_t(count));
            const uint64_t packed = read<uint64_t>();
            std::vector<uint64_t> reps;
            reps.resize(size_t(count));
            const size_t got = count ? decompress(reinterpret_cast<const char*>(m_data + m_pos), size_t(packed),
                    reinterpret_cast<char*>(reps.data()), reps.size() * sizeof(uint64_t)) : 0;
            if (count && got != reps.size() * sizeof(uint64_t))
                MANGO_EXCEPTION("[ImportUSD] crate fields failed to decompress");
            m_pos += size_t(packed);
            m_fields.resize(size_t(count));
            for (size_t i = 0; i < names.size(); ++i)
            {
                m_fields[i].token = names[i];
                m_fields[i].value.data = reps[i];
            }
        }

        void readFieldSets(size_t start)
        {
            seek(start);
            const uint64_t count = read<uint64_t>();
            m_fieldSets = readPacked(size_t(count));
        }

        void readPaths(size_t start)
        {
            seek(start);
            m_paths.assign(size_t(read<uint64_t>()), {});
            const uint64_t encoded = read<uint64_t>();
            const auto indexes = readPacked(size_t(encoded));
            const auto elementsU = readPacked(size_t(encoded));
            const auto jumpsU = readPacked(size_t(encoded));
            std::vector<int32_t> elements(elementsU.size());
            std::vector<int32_t> jumps(jumpsU.size());
            for (size_t i = 0; i < elementsU.size(); ++i)
                elements[i] = int32_t(elementsU[i]);
            for (size_t i = 0; i < jumpsU.size(); ++i)
                jumps[i] = int32_t(jumpsU[i]);
            size_t cursor = 0;
            walkPaths(cursor, indexes, elements, jumps, {});
        }

        void walkPaths(size_t& cursor, const std::vector<uint32_t>& indexes, const std::vector<int32_t>& elements,
                       const std::vector<int32_t>& jumps, const std::string& parentIn)
        {
            std::string parent = parentIn;
            bool child = false;
            bool sibling = false;
            do
            {
                if (cursor >= indexes.size())
                    return;
                const size_t here = cursor++;
                std::string path = "/";
                if (!parent.empty())
                {
                    int32_t element = elements[here];
                    const bool property = element < 0;
                    element = std::abs(element);
                    const std::string name = token(uint32_t(element));
                    path = property ? parent + "." + name : (parent == "/" ? "/" + name : parent + "/" + name);
                }
                if (indexes[here] < m_paths.size())
                    m_paths[indexes[here]] = path;
                const int32_t jump = here < jumps.size() ? jumps[here] : 0;
                child = jump > 0 || jump == -1;
                sibling = jump >= 0;
                if (child && sibling)
                {
                    size_t side = here + size_t(jump);
                    walkPaths(side, indexes, elements, jumps, parent);
                }
                if (child)
                    parent = path;
            }
            while (child || sibling);
        }

        void readSpecs(size_t start)
        {
            seek(start);
            const uint64_t count = read<uint64_t>();
            const auto paths = readPacked(size_t(count));
            const auto fields = readPacked(size_t(count));
            const auto types = readPacked(size_t(count));
            m_specs.resize(size_t(count));
            for (size_t i = 0; i < m_specs.size(); ++i)
            {
                m_specs[i].path = paths[i];
                m_specs[i].fieldSet = fields[i];
                m_specs[i].type = types[i];
            }
        }

        std::vector<Field> fieldsOf(uint32_t set) const
        {
            std::vector<Field> out;
            for (size_t i = set; i < m_fieldSets.size(); ++i)
            {
                const uint32_t index = m_fieldSets[i];
                if (index == 0xffffffffu)
                    break;
                if (index < m_fields.size())
                    out.push_back(m_fields[index]);
            }
            return out;
        }

        PrimSpec::Specifier specifierOf(const SpecRec& spec) const
        {
            for (const Field& field : fieldsOf(spec.fieldSet))
            {
                if (token(field.token) == "specifier" && field.value.inlined())
                {
                    const uint32_t v = uint32_t(field.value.payload());
                    if (v == 2)
                        return PrimSpec::Specifier::Class;
                    if (v == 1)
                        return PrimSpec::Specifier::Over;
                }
            }
            return PrimSpec::Specifier::Def;
        }

        PrimSpec* ensure(std::unordered_map<std::string, PrimSpec*>& index, const std::string& path)
        {
            if (const auto it = index.find(path); it != index.end())
                return it->second;
            if (path.empty() || path == "/")
                return index["/"];
            const size_t slash = path.rfind('/');
            const std::string parent = slash == 0 ? "/" : path.substr(0, slash);
            const std::string name = path.substr(slash + 1);
            PrimSpec* owner = ensure(index, parent);
            if (name.size() > 2 && name.front() == '{' && name.back() == '}')
            {
                const size_t eq = name.find('=');
                const std::string set = name.substr(1, eq - 1);
                const std::string sel = name.substr(eq + 1, name.size() - eq - 2);
                auto& slot = owner->variants[set][sel];
                if (!slot)
                {
                    slot = std::make_unique<PrimSpec>();
                    slot->name = name;
                }
                index[path] = slot.get();
                return slot.get();
            }
            for (const auto& child : owner->children)
            {
                if (child->name == name)
                {
                    index[path] = child.get();
                    return child.get();
                }
            }
            auto child = std::make_unique<PrimSpec>();
            child->name = name;
            PrimSpec* raw = child.get();
            owner->children.push_back(std::move(child));
            index[path] = raw;
            return raw;
        }

        void applyPrim(std::unordered_map<std::string, PrimSpec*>& index, const std::string& path, const SpecRec& spec)
        {
            PrimSpec* prim = ensure(index, path);
            for (const Field& field : fieldsOf(spec.fieldSet))
            {
                const std::string name = token(field.token);
                if (name == "typeName" && (field.value.inlined() || field.value.type() == TypeToken))
                    prim->typeName = token(uint32_t(field.value.payload()));
                else if (name == "defaultPrim" && field.value.inlined())
                    prim->attributes[name].value = stringValue(token(uint32_t(field.value.payload())));
                else if (name == "upAxis" && field.value.inlined())
                    prim->attributes[name].value = stringValue(token(uint32_t(field.value.payload())));
                else if (name == "subLayers")
                    prim->attributes[name].value = unpack(field.value);
                else if (name == "references")
                {
                    prim->hasReferences = true;
                    prim->references = unpackRefs(field.value, /*hasLayerOffset*/ true, /*hasCustomData*/ true);
                }
                else if (name == "payload")
                {
                    prim->hasPayloads = true;
                    prim->payloads = unpackRefs(field.value, /*hasLayerOffset*/ m_version >= 8, /*hasCustomData*/ false);
                }
                else if (name == "inheritPaths")
                {
                    prim->hasInherits = true;
                    prim->inherits.prepended = unpackPathListOp(field.value);
                }
                else if (name == "variantSelection")
                {
                    const Value map = unpack(field.value);
                    for (size_t i = 0; i + 1 < map.strings.size(); i += 2)
                        prim->variantSelection[map.strings[i]] = map.strings[i + 1];
                }
            }
        }

        void applyProperty(std::unordered_map<std::string, PrimSpec*>& index, const std::string& path, const SpecRec& spec)
        {
            const size_t dot = path.rfind('.');
            if (dot == std::string::npos)
                return;
            PrimSpec* prim = ensure(index, path.substr(0, dot));
            const std::string name = path.substr(dot + 1);
            Attribute attr;
            bool sampled = false;
            for (const Field& field : fieldsOf(spec.fieldSet))
            {
                const std::string fieldName = token(field.token);
                if (fieldName == "default")
                    attr.value = unpack(field.value);
                else if (fieldName == "timeSamples" && attr.value.kind == Value::Kind::None)
                {
                    attr.value = firstSample(field.value);
                    sampled = true;
                }
                else if (fieldName == "targetPaths" || fieldName == "connectionPaths")
                {
                    Value targets;
                    if (field.value.type() == TypePathListOp || field.value.type() == TypePathVector)
                    {
                        targets.kind = Value::Kind::StringArray;
                        targets.strings = unpackPathListOp(field.value);
                        // PathVector falls through unpackPathListOp's non-listop branch via unpack().
                        if (targets.strings.empty() && field.value.type() == TypePathVector)
                            targets = unpack(field.value);
                    }
                    else
                    {
                        targets = unpack(field.value);
                    }
                    if (!targets.strings.empty())
                    {
                        attr.connection = targets.strings.front();
                        attr.value = targets; // keep full target list for PointInstancer prototypes
                    }
                }
            }
            if (attr.value.kind != Value::Kind::None || !attr.connection.empty() || sampled)
                prim->attributes[name] = std::move(attr);
        }

        static Value stringValue(std::string text)
        {
            Value value;
            value.kind = Value::Kind::String;
            value.s = std::move(text);
            return value;
        }

        Value unpack(Rep rep)
        {
            if (rep.type() == 0)
                return {};
            if (rep.array())
                return unpackArray(rep);
            if (rep.inlined() || alwaysInline(rep.type()))
                return unpackInline(rep);
            const size_t saved = m_pos;
            seek(size_t(rep.payload()));
            Value value = unpackBody(rep.type());
            seek(saved);
            return value;
        }

        static bool alwaysInline(uint32_t type)
        {
            switch (type)
            {
                case TypeBool: case TypeUChar: case TypeInt: case TypeUInt:
                case TypeInt64: case TypeUInt64: case TypeHalf: case TypeFloat:
                case TypeToken: case TypeString: case TypeAsset: case TypeSpecifier:
                    return true;
                default:
                    return false;
            }
        }

        Value unpackInline(Rep rep)
        {
            const uint32_t bits = uint32_t(rep.payload());
            Value value;
            switch (rep.type())
            {
                case TypeBool:
                    value.kind = Value::Kind::Bool;
                    value.b = bits != 0;
                    break;
                case TypeInt: case TypeUInt: case TypeInt64: case TypeUInt64: case TypeSpecifier:
                    value.kind = Value::Kind::Int;
                    value.i = int32_t(bits);
                    break;
                case TypeFloat:
                {
                    float f = 0;
                    std::memcpy(&f, &bits, sizeof(f));
                    value.kind = Value::Kind::Float;
                    value.f = f;
                    break;
                }
                case TypeToken: case TypeAsset: case TypeString:
                    value = stringValue(token(bits));
                    break;
                default:
                    break;
            }
            return value;
        }

        Value unpackBody(uint32_t type)
        {
            switch (type)
            {
                case TypeDouble:
                {
                    Value value;
                    value.kind = Value::Kind::Float;
                    value.f = read<double>();
                    return value;
                }
                case TypeMatrix4d:
                {
                    Value value;
                    value.kind = Value::Kind::Matrix;
                    value.numbers.resize(16);
                    for (double& n : value.numbers)
                        n = read<double>();
                    return value;
                }
                case TypeQuatd:
                case TypeQuatf:
                case TypeQuath:
                {
                    // On-disk GfQuat is (real, i, j, k) = (w, x, y, z).
                    Value value;
                    value.kind = Value::Kind::Quat;
                    auto rd = [&] () -> float
                    {
                        if (type == TypeQuatd)
                            return float(read<double>());
                        if (type == TypeQuath)
                        {
                            Half h;
                            h = read<u16>();
                            return float(h);
                        }
                        return read<float>();
                    };
                    value.v[3] = rd(); // w
                    value.v[0] = rd(); // x
                    value.v[1] = rd(); // y
                    value.v[2] = rd(); // z
                    return value;
                }
                case TypeVec2d:
                case TypeVec2f:
                case TypeVec2h:
                case TypeVec2i:
                {
                    Value value;
                    value.kind = Value::Kind::Float2;
                    for (int i = 0; i < 2; ++i)
                    {
                        if (type == TypeVec2d)
                            value.v[i] = read<double>();
                        else if (type == TypeVec2h)
                        {
                            Half h;
                            h = read<u16>();
                            value.v[i] = float(h);
                        }
                        else if (type == TypeVec2i)
                            value.v[i] = double(read<int32_t>());
                        else
                            value.v[i] = read<float>();
                    }
                    return value;
                }
                case TypeVec3d:
                case TypeVec3f:
                case TypeVec3h:
                case TypeVec3i:
                {
                    // xformOp:translate / rotateXYZ are almost always double3 in crates.
                    Value value;
                    value.kind = Value::Kind::Float3;
                    for (int i = 0; i < 3; ++i)
                    {
                        if (type == TypeVec3d)
                            value.v[i] = read<double>();
                        else if (type == TypeVec3h)
                        {
                            Half h;
                            h = read<u16>();
                            value.v[i] = float(h);
                        }
                        else if (type == TypeVec3i)
                            value.v[i] = double(read<int32_t>());
                        else
                            value.v[i] = read<float>();
                    }
                    return value;
                }
                case TypeVec4d:
                case TypeVec4f:
                case TypeVec4h:
                case TypeVec4i:
                {
                    Value value;
                    value.kind = Value::Kind::Float4;
                    for (int i = 0; i < 4; ++i)
                    {
                        if (type == TypeVec4d)
                            value.v[i] = read<double>();
                        else if (type == TypeVec4h)
                        {
                            Half h;
                            h = read<u16>();
                            value.v[i] = float(h);
                        }
                        else if (type == TypeVec4i)
                            value.v[i] = double(read<int32_t>());
                        else
                            value.v[i] = read<float>();
                    }
                    return value;
                }
                case TypeTokenVector:
                case TypePathVector:
                case 50:
                {
                    Value value;
                    value.kind = Value::Kind::StringArray;
                    const uint64_t count = read<uint64_t>();
                    value.strings.resize(size_t(count));
                    for (uint64_t i = 0; i < count; ++i)
                    {
                        const uint32_t index = read<uint32_t>();
                        value.strings[size_t(i)] = type == TypePathVector
                            ? (index < m_paths.size() ? m_paths[index] : std::string())
                            : token(index);
                    }
                    return value;
                }
                case TypeVariantSelectionMap:
                {
                    Value value;
                    value.kind = Value::Kind::StringArray;
                    const uint64_t count = read<uint64_t>();
                    for (uint64_t i = 0; i < count; ++i)
                    {
                        value.strings.push_back(token(read<uint32_t>()));
                        value.strings.push_back(token(read<uint32_t>()));
                    }
                    return value;
                }
                default:
                    return {};
            }
        }

        Value unpackArray(Rep rep)
        {
            const size_t saved = m_pos;
            seek(size_t(rep.payload()));
            const uint64_t count = m_version >= 7 ? read<uint64_t>() : read<uint32_t>();
            Value value;
            const bool compress = rep.compressed() && count >= kMinCompressed;
            if (rep.type() == TypeFloat || rep.type() == TypeDouble)
            {
                value.kind = Value::Kind::FloatArray;
                readScalarArray(count, compress, rep.type() == TypeDouble, value.numbers);
            }
            else if (rep.type() == TypeVec2f || rep.type() == TypeVec3f || rep.type() == TypeVec4f ||
                     rep.type() == TypeVec2d || rep.type() == TypeVec3d || rep.type() == TypeVec4d)
            {
                // Vector arrays are raw POD — USD ignores the compressed bit here
                // (unlike scalar float arrays which use int/lut packing).
                const int width = (rep.type() == TypeVec2f || rep.type() == TypeVec2d) ? 2
                    : (rep.type() == TypeVec3f || rep.type() == TypeVec3d) ? 3 : 4;
                value.kind = width == 2 ? Value::Kind::Vec2Array
                    : width == 3 ? Value::Kind::Vec3Array : Value::Kind::FloatArray;
                const bool asDouble = rep.type() == TypeVec2d || rep.type() == TypeVec3d || rep.type() == TypeVec4d;
                value.numbers.resize(size_t(count) * size_t(width));
                for (double& n : value.numbers)
                    n = asDouble ? read<double>() : double(read<float>());
            }
            else if (rep.type() == TypeQuatf || rep.type() == TypeQuatd || rep.type() == TypeQuath)
            {
                // On-disk GfQuat is xyzw; we store wxyz in Value::Quat components v[3],v[0..2]
                // for scalar, and as flat xyzw sequences in FloatArray for arrays (PI expand).
                value.kind = Value::Kind::FloatArray;
                value.numbers.resize(size_t(count) * 4);
                for (uint64_t i = 0; i < count; ++i)
                {
                    float x = 0, y = 0, z = 0, w = 1;
                    if (rep.type() == TypeQuatd)
                    {
                        x = float(read<double>()); y = float(read<double>());
                        z = float(read<double>()); w = float(read<double>());
                    }
                    else if (rep.type() == TypeQuath)
                    {
                        auto half = [&] () {
                            Half h;
                            h = read<u16>();
                            return float(h);
                        };
                        x = half(); y = half(); z = half(); w = half();
                    }
                    else
                    {
                        x = read<float>(); y = read<float>();
                        z = read<float>(); w = read<float>();
                    }
                    value.numbers[size_t(i) * 4 + 0] = x;
                    value.numbers[size_t(i) * 4 + 1] = y;
                    value.numbers[size_t(i) * 4 + 2] = z;
                    value.numbers[size_t(i) * 4 + 3] = w;
                }
            }
            else if (rep.type() == TypeInt)
            {
                value.kind = Value::Kind::IntArray;
                std::vector<uint32_t> ints;
                ints.resize(size_t(count));
                if (compress)
                    ints = readPackedHere(size_t(count));
                else if (count)
                    rawInto(ints.data(), ints.size() * sizeof(uint32_t));
                value.numbers.reserve(ints.size());
                for (uint32_t n : ints)
                    value.numbers.push_back(int32_t(n));
            }
            else if (rep.type() == TypeToken || rep.type() == TypeString || rep.type() == TypeAsset)
            {
                value.kind = Value::Kind::StringArray;
                value.strings.resize(size_t(count));
                for (std::string& item : value.strings)
                    item = token(read<uint32_t>());
            }
            seek(saved);
            return value;
        }

        void rawInto(void* dst, size_t n)
        {
            raw(dst, n);
        }

        std::vector<uint32_t> readPackedHere(size_t count)
        {
            return readPacked(count);
        }

        void readScalarArray(uint64_t count, bool compress, bool asDouble, std::vector<double>& out)
        {
            out.resize(size_t(count));
            if (!compress)
            {
                for (double& n : out)
                    n = asDouble ? read<double>() : read<float>();
                return;
            }
            const char code = char(read<int8_t>());
            if (code == 'i')
            {
                const std::vector<uint32_t> ints = readPacked(size_t(count));
                for (size_t i = 0; i < ints.size() && i < out.size(); ++i)
                    out[i] = int32_t(ints[i]);
            }
            else if (code == 't')
            {
                const uint32_t lutSize = read<uint32_t>();
                std::vector<double> lut(lutSize);
                for (double& n : lut)
                    n = asDouble ? read<double>() : read<float>();
                const std::vector<uint32_t> indexes = readPacked(size_t(count));
                for (size_t i = 0; i < indexes.size() && i < out.size(); ++i)
                    if (indexes[i] < lut.size())
                        out[i] = lut[indexes[i]];
            }
        }

        Value firstSample(Rep rep)
        {
            const size_t saved = m_pos;
            seek(size_t(rep.payload()));
            auto inlineRep = [&] ()
            {
                const size_t start = m_pos;
                const int64_t offset = read<int64_t>();
                seek(start + size_t(offset));
                Rep found;
                found.data = read<uint64_t>();
                return found;
            };
            const Rep times = inlineRep();
            (void)times;
            const Rep values = inlineRep();
            (void)values;
            const uint64_t count = read<uint64_t>();
            Value value;
            if (count)
            {
                Rep sample;
                sample.data = read<uint64_t>();
                value = unpack(sample);
            }
            seek(saved);
            return value;
        }

        std::vector<std::string> unpackPathListOp(Rep rep)
        {
            std::vector<std::string> out;
            if (rep.inlined() || rep.type() != TypePathListOp)
            {
                // Some layers store a plain path vector.
                const Value value = unpack(rep);
                return value.strings;
            }
            const size_t saved = m_pos;
            seek(size_t(rep.payload()));
            const uint8_t bits = read<uint8_t>();
            auto take = [&] ()
            {
                const uint64_t count = read<uint64_t>();
                for (uint64_t i = 0; i < count; ++i)
                {
                    const uint32_t path = read<uint32_t>();
                    if (path < m_paths.size())
                        out.push_back(m_paths[path]);
                }
            };
            // Same ListOpHeader order as references: explicit, added, prepended,
            // appended, deleted, ordered. Deleted/ordered still consume path indices.
            if (bits & (1 << 1)) take();
            if (bits & (1 << 2)) take();
            if (bits & (1 << 5)) take();
            if (bits & (1 << 6)) take();
            if (bits & (1 << 3)) take();
            if (bits & (1 << 4)) take();
            seek(saved);
            return out;
        }

        // SdfReference: string, path, LayerOffset, VtDictionary
        // SdfPayload (v>=0.8): string, path, LayerOffset — no dictionary
        // SdfPayload (v<0.8): string, path
        // ListOpHeader bits match OpenUSD _ListOpHeader (prepend=bit5, append=bit6).
        ListOp unpackRefs(Rep rep, bool hasLayerOffset, bool hasCustomData)
        {
            ListOp op;
            if (rep.inlined())
                return op;
            const size_t saved = m_pos;
            seek(size_t(rep.payload()));
            const uint8_t bits = read<uint8_t>();
            auto skipCustomData = [&] ()
            {
                // Empty dict is a zero count. Non-empty: skip key+nested ValueRep pairs.
                uint64_t count = read<uint64_t>();
                while (count--)
                {
                    (void)stringAt(read<uint32_t>());
                    const size_t start = m_pos;
                    const int64_t offset = read<int64_t>();
                    seek(start + size_t(offset));
                    (void)read<uint64_t>(); // ValueRep — value body is before the rep
                }
            };
            auto take = [&] (std::vector<Ref>& dst)
            {
                const uint64_t count = read<uint64_t>();
                dst.resize(size_t(count));
                for (Ref& ref : dst)
                {
                    ref.asset = stringAt(read<uint32_t>());
                    const uint32_t path = read<uint32_t>();
                    ref.prim = path < m_paths.size() ? m_paths[path] : std::string();
                    if (hasLayerOffset)
                    {
                        (void)read<double>();
                        (void)read<double>();
                    }
                    if (hasCustomData)
                        skipCustomData();
                }
            };
            if (bits & (1 << 0))
                op.explicitList = true;
            // Read order: explicit, added, prepended, appended, deleted, ordered
            if (bits & (1 << 1))
                take(op.explicitRefs);
            if (bits & (1 << 2))
                take(op.prependedRefs); // added → treat as prepend for compose
            if (bits & (1 << 5))
                take(op.prependedRefs);
            if (bits & (1 << 6))
                take(op.appendedRefs);
            if (bits & (1 << 3))
            {
                std::vector<Ref> ignored;
                take(ignored);
            }
            if (bits & (1 << 4))
            {
                std::vector<Ref> ignored;
                take(ignored);
            }
            seek(saved);
            return op;
        }
    };

} // namespace

std::unique_ptr<Layer> parseCrate(ConstMemory memory, const std::string& id, const filesystem::Path& anchor)
{
    return Crate(memory).layer(id, anchor);
}

std::unique_ptr<Layer> parseLayer(ConstMemory memory, const std::string& id, const filesystem::Path& anchor)
{
    if (memory.size >= 8 && std::memcmp(memory.address, "PXR-USDC", 8) == 0)
        return parseCrate(memory, id, anchor);
    return parseText(memory, id, anchor);
}

} // namespace mango::import3d::usd
