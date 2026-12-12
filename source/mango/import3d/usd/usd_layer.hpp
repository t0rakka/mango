/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <mango/core/configure.hpp>
#include <mango/core/memory.hpp>
#include <mango/filesystem/filesystem.hpp>
#include <mango/math/math.hpp>

namespace mango::import3d::usd
{

    struct Ref
    {
        std::string asset;
        std::string prim;
    };

    struct ListOp
    {
        bool explicitList = false;
        std::vector<std::string> prepended;
        std::vector<std::string> appended;
        std::vector<std::string> deleted;
        std::vector<std::string> explicitItems;
        std::vector<Ref> prependedRefs;
        std::vector<Ref> appendedRefs;
        std::vector<Ref> explicitRefs;
    };

    struct Value
    {
        enum class Kind
        {
            None,
            Bool,
            Int,
            Float,
            String,
            Float2,
            Float3,
            Float4,
            Quat,     // xyzw
            Matrix,   // 16 floats, row-major
            IntArray,
            FloatArray,
            Vec2Array,
            Vec3Array,
            StringArray,
        };

        Kind kind = Kind::None;
        bool b = false;
        int64_t i = 0;
        double f = 0;
        std::string s;
        double v[4] {};
        std::vector<double> numbers;
        std::vector<std::string> strings;
    };

    struct Attribute
    {
        Value value;
        std::string connection; // path, empty if none
    };

    struct PrimSpec
    {
        std::string name;
        std::string typeName;
        enum class Specifier { Def, Over, Class } specifier = Specifier::Def;

        std::vector<std::unique_ptr<PrimSpec>> children;
        std::map<std::string, Attribute> attributes;
        std::map<std::string, std::string> variantSelection;
        // set -> variant -> opinions merged onto this prim
        std::map<std::string, std::map<std::string, std::unique_ptr<PrimSpec>>> variants;

        ListOp references;
        ListOp payloads;
        ListOp inherits;
        bool hasReferences = false;
        bool hasPayloads = false;
        bool hasInherits = false;
    };

    struct Layer
    {
        std::string id;
        filesystem::Path anchor { "." };
        std::vector<std::string> subLayers; // strong to weak
        std::string defaultPrim;
        std::string upAxis = "Y";
        std::unique_ptr<PrimSpec> root;
    };

    std::unique_ptr<Layer> parseText(ConstMemory memory, const std::string& id, const filesystem::Path& anchor);
    std::unique_ptr<Layer> parseCrate(ConstMemory memory, const std::string& id, const filesystem::Path& anchor);
    std::unique_ptr<Layer> parseLayer(ConstMemory memory, const std::string& id, const filesystem::Path& anchor);

} // namespace mango::import3d::usd
