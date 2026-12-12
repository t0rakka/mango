/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "usd_layer.hpp"

#include <mango/core/exception.hpp>

#include <cctype>
#include <cstdlib>

namespace mango::import3d::usd
{

namespace
{

    struct Scan
    {
        const char* p;
        const char* end;

        explicit Scan(ConstMemory memory)
            : p(reinterpret_cast<const char*>(memory.address))
            , end(p + memory.size)
        {
        }

        bool done() const { return p >= end; }

        void skip()
        {
            for (;;)
            {
                while (p < end && std::isspace(static_cast<unsigned char>(*p)))
                    ++p;
                if (p < end && *p == '#')
                {
                    while (p < end && *p != '\n')
                        ++p;
                    continue;
                }
                if (p + 1 < end && p[0] == '/' && p[1] == '/')
                {
                    while (p < end && *p != '\n')
                        ++p;
                    continue;
                }
                break;
            }
        }

        bool eat(char c)
        {
            skip();
            if (p < end && *p == c)
            {
                ++p;
                return true;
            }
            return false;
        }

        void expect(char c)
        {
            if (!eat(c))
                MANGO_EXCEPTION("[ImportUSD] expected '{}' in USDA", c);
        }

        bool starts(std::string_view word) const
        {
            if (size_t(end - p) < word.size())
                return false;
            if (std::string_view(p, word.size()) != word)
                return false;
            const char after = p + word.size() < end ? p[word.size()] : 0;
            return !std::isalnum(static_cast<unsigned char>(after)) && after != '_' && after != ':';
        }

        bool eatWord(std::string_view word)
        {
            skip();
            if (!starts(word))
                return false;
            p += word.size();
            return true;
        }

        std::string ident()
        {
            skip();
            const char* s = p;
            if (p < end && (*p == '<' || *p == '@'))
                return rawString();
            while (p < end)
            {
                const unsigned char c = static_cast<unsigned char>(*p);
                if (std::isalnum(c) || c == '_' || c == ':' || c == '.' || c == '-' || c == '[' || c == ']')
                    ++p;
                else
                    break;
            }
            if (p == s)
                MANGO_EXCEPTION("[ImportUSD] expected identifier in USDA");
            return std::string(s, p);
        }

        std::string quoted()
        {
            skip();
            if (p >= end || (*p != '"' && *p != '\''))
                MANGO_EXCEPTION("[ImportUSD] expected string in USDA");
            const char quote = *p++;
            // USDA allows triple-quoted strings: """...""" / '''...'''
            const bool triple = p + 1 < end && p[0] == quote && p[1] == quote;
            if (triple)
                p += 2;
            std::string out;
            while (p < end)
            {
                if (triple)
                {
                    if (p + 2 < end && p[0] == quote && p[1] == quote && p[2] == quote)
                    {
                        p += 3;
                        return out;
                    }
                }
                else if (*p == quote)
                {
                    ++p;
                    return out;
                }
                if (*p == '\\' && p + 1 < end)
                {
                    ++p;
                    out.push_back(*p++);
                    continue;
                }
                out.push_back(*p++);
            }
            MANGO_EXCEPTION("[ImportUSD] unterminated string in USDA");
        }

        std::string rawString()
        {
            skip();
            if (p >= end)
                return {};
            if (*p == '"')
                return quoted();
            if (*p == '@')
            {
                ++p;
                std::string out;
                while (p < end && *p != '@')
                {
                    if (*p == '\\' && p + 1 < end)
                    {
                        ++p;
                        out.push_back(*p++);
                        continue;
                    }
                    out.push_back(*p++);
                }
                if (p < end && *p == '@')
                    ++p;
                return out;
            }
            if (*p == '<')
            {
                const char* s = p;
                while (p < end && *p != '>')
                    ++p;
                if (p < end)
                    ++p;
                return std::string(s, p);
            }
            return ident();
        }

        double number()
        {
            skip();
            char* stop = nullptr;
            const double v = std::strtod(p, &stop);
            if (stop == p)
                MANGO_EXCEPTION("[ImportUSD] expected number in USDA");
            p = stop;
            return v;
        }
    };

    void skipValue(Scan& in);

    void skipTuple(Scan& in, char open, char close)
    {
        in.expect(open);
        int depth = 1;
        while (in.p < in.end && depth)
        {
            in.skip();
            if (in.p >= in.end)
                break;
            if (*in.p == '"' || *in.p == '\'')
            {
                in.quoted();
                continue;
            }
            if (*in.p == '@')
            {
                in.rawString();
                continue;
            }
            if (*in.p == open)
                ++depth;
            else if (*in.p == close)
                --depth;
            ++in.p;
        }
    }

    void skipValue(Scan& in)
    {
        in.skip();
        if (in.p >= in.end)
            return;
        if (*in.p == '(' || *in.p == '[')
        {
            skipTuple(in, *in.p, *in.p == '(' ? ')' : ']');
            return;
        }
        if (*in.p == '{')
        {
            skipTuple(in, '{', '}');
            return;
        }
        if (*in.p == '"' || *in.p == '\'' || *in.p == '@' || *in.p == '<')
        {
            in.rawString();
            return;
        }
        if (*in.p == '-' || *in.p == '+' || *in.p == '.' || std::isdigit(static_cast<unsigned char>(*in.p)))
        {
            in.number();
            return;
        }
        in.ident();
    }

    Value parseScalar(Scan& in)
    {
        in.skip();
        Value value;
        if (in.p < in.end && (*in.p == '"' || *in.p == '\''))
        {
            value.kind = Value::Kind::String;
            value.s = in.quoted();
            return value;
        }
        if (in.p < in.end && *in.p == '@')
        {
            value.kind = Value::Kind::String;
            value.s = in.rawString();
            return value;
        }
        if (in.p < in.end && *in.p == '<')
        {
            value.kind = Value::Kind::String;
            value.s = in.rawString();
            return value;
        }
        if (in.starts("true") || in.starts("false"))
        {
            value.kind = Value::Kind::Bool;
            value.b = in.eatWord("true");
            if (!value.b)
                in.eatWord("false");
            return value;
        }
        if (in.p < in.end && (*in.p == '-' || *in.p == '+' || *in.p == '.' || std::isdigit(static_cast<unsigned char>(*in.p))))
        {
            value.kind = Value::Kind::Float;
            value.f = in.number();
            value.i = int64_t(value.f);
            return value;
        }
        value.kind = Value::Kind::String;
        value.s = in.ident();
        return value;
    }

    std::vector<double> parseNumbers(Scan& in, char open, char close)
    {
        std::vector<double> out;
        in.expect(open);
        while (!in.eat(close))
        {
            if (in.eat(','))
                continue;
            in.skip();
            // matrix4d / nested tuples: ( (1,0,0,0), (0,1,0,0), ... )
            if (in.p < in.end && *in.p == '(')
            {
                const std::vector<double> nested = parseNumbers(in, '(', ')');
                out.insert(out.end(), nested.begin(), nested.end());
                continue;
            }
            out.push_back(in.number());
        }
        return out;
    }

    Value parseTuple(Scan& in)
    {
        const std::vector<double> n = parseNumbers(in, '(', ')');
        Value value;
        value.numbers = n;
        if (n.size() == 2)
        {
            value.kind = Value::Kind::Float2;
            value.v[0] = n[0];
            value.v[1] = n[1];
        }
        else if (n.size() == 3)
        {
            value.kind = Value::Kind::Float3;
            value.v[0] = n[0];
            value.v[1] = n[1];
            value.v[2] = n[2];
        }
        else if (n.size() == 4)
        {
            value.kind = Value::Kind::Float4;
            for (int i = 0; i < 4; ++i)
                value.v[i] = n[i];
        }
        else if (n.size() == 16)
        {
            value.kind = Value::Kind::Matrix;
        }
        else if (n.size() == 1)
        {
            value.kind = Value::Kind::Float;
            value.f = n[0];
        }
        return value;
    }

    Value parseArray(Scan& in)
    {
        in.expect('[');
        Value value;
        in.skip();
        if (in.p < in.end && (*in.p == '"' || *in.p == '<' || std::isalpha(static_cast<unsigned char>(*in.p))))
        {
            value.kind = Value::Kind::StringArray;
            while (!in.eat(']'))
            {
                if (in.eat(','))
                    continue;
                value.strings.push_back(in.p < in.end && *in.p == '"' ? in.quoted() : in.rawString());
            }
            return value;
        }
        value.kind = Value::Kind::FloatArray;
        while (!in.eat(']'))
        {
            if (in.eat(','))
                continue;
            in.skip();
            if (in.p < in.end && *in.p == '(')
            {
                const std::vector<double> tuple = parseNumbers(in, '(', ')');
                if (tuple.size() == 2)
                {
                    if (value.numbers.empty())
                        value.kind = Value::Kind::Vec2Array;
                    value.numbers.insert(value.numbers.end(), tuple.begin(), tuple.end());
                }
                else if (tuple.size() == 3)
                {
                    if (value.numbers.empty())
                        value.kind = Value::Kind::Vec3Array;
                    value.numbers.insert(value.numbers.end(), tuple.begin(), tuple.end());
                }
                else
                {
                    value.numbers.insert(value.numbers.end(), tuple.begin(), tuple.end());
                }
            }
            else
            {
                value.numbers.push_back(in.number());
            }
        }
        return value;
    }

    Ref parseRef(Scan& in)
    {
        Ref ref;
        in.skip();
        if (in.p < in.end && *in.p == '@')
            ref.asset = in.rawString();
        in.skip();
        if (in.p < in.end && *in.p == '<')
            ref.prim = in.rawString();
        if (!ref.prim.empty() && ref.prim.front() == '<')
            ref.prim.erase(ref.prim.begin());
        if (!ref.prim.empty() && ref.prim.back() == '>')
            ref.prim.pop_back();
        return ref;
    }

    std::vector<Ref> parseRefList(Scan& in)
    {
        std::vector<Ref> refs;
        in.skip();
        if (in.p < in.end && *in.p == '[')
        {
            in.expect('[');
            while (!in.eat(']'))
            {
                if (in.eat(','))
                    continue;
                refs.push_back(parseRef(in));
            }
            return refs;
        }
        refs.push_back(parseRef(in));
        return refs;
    }

    void addRefs(ListOp& op, std::string_view how, const std::vector<Ref>& refs)
    {
        if (how == "prepend")
            op.prependedRefs.insert(op.prependedRefs.end(), refs.begin(), refs.end());
        else if (how == "append")
            op.appendedRefs.insert(op.appendedRefs.end(), refs.begin(), refs.end());
        else
        {
            op.explicitList = true;
            op.explicitRefs = refs;
        }
    }

    std::string takeQualifier(Scan& in)
    {
        if (in.eatWord("prepend"))
            return "prepend";
        if (in.eatWord("append"))
            return "append";
        if (in.eatWord("add"))
            return "add";
        if (in.eatWord("delete"))
            return "delete";
        return {};
    }

    void parseMeta(Scan& in, Layer* layer, PrimSpec* prim)
    {
        if (!in.eat('('))
            return;
        while (!in.eat(')'))
        {
            const std::string how = takeQualifier(in);
            const std::string key = in.ident();
            in.expect('=');
            if (key == "subLayers" && layer)
            {
                in.expect('[');
                while (!in.eat(']'))
                {
                    if (in.eat(','))
                        continue;
                    layer->subLayers.push_back(in.rawString());
                }
            }
            else if (key == "defaultPrim" && layer)
            {
                layer->defaultPrim = in.quoted();
            }
            else if (key == "upAxis" && layer)
            {
                layer->upAxis = in.quoted();
            }
            else if ((key == "references" || key == "payload") && prim)
            {
                ListOp& op = key == "references" ? prim->references : prim->payloads;
                if (key == "references")
                    prim->hasReferences = true;
                else
                    prim->hasPayloads = true;
                addRefs(op, how.empty() ? "explicit" : how, parseRefList(in));
            }
            else if (key == "inherits" && prim)
            {
                prim->hasInherits = true;
                const std::vector<Ref> refs = parseRefList(in);
                for (const Ref& ref : refs)
                    prim->inherits.prepended.push_back(ref.prim.empty() ? ref.asset : ref.prim);
            }
            else if (key == "variants" && prim)
            {
                in.expect('{');
                while (!in.eat('}'))
                {
                    in.ident(); // string / token
                    const std::string set = in.ident();
                    in.expect('=');
                    prim->variantSelection[set] = in.quoted();
                }
            }
            else
            {
                skipValue(in);
            }
        }
    }

    void parseBody(Scan& in, PrimSpec& prim);
    std::unique_ptr<PrimSpec> parsePrim(Scan& in, PrimSpec::Specifier spec);

    std::unique_ptr<PrimSpec> parseVariantBody(Scan& in)
    {
        auto body = std::make_unique<PrimSpec>();
        parseBody(in, *body);
        return body;
    }

    void parseVariantSet(Scan& in, PrimSpec& prim)
    {
        const std::string set = in.quoted();
        in.expect('=');
        in.skip();
        if (in.p < in.end && *in.p == '"')
        {
            const std::string sel = in.quoted();
            prim.variantSelection[set] = sel;
            if (in.eat('('))
            {
                int depth = 1;
                while (in.p < in.end && depth)
                {
                    if (*in.p == '(')
                        ++depth;
                    else if (*in.p == ')')
                        --depth;
                    ++in.p;
                }
            }
            prim.variants[set][sel] = parseVariantBody(in);
            return;
        }
        in.expect('{');
        while (!in.eat('}'))
        {
            const std::string sel = in.quoted();
            prim.variants[set][sel] = parseVariantBody(in);
        }
    }

    void parseProperty(Scan& in, PrimSpec& prim, std::string type)
    {
        std::string name = in.ident();
        Attribute attr;
        if (name.size() > 8 && name.ends_with(".connect"))
        {
            name.resize(name.size() - 8);
            in.expect('=');
            attr.connection = in.rawString();
            prim.attributes[name] = std::move(attr);
            return;
        }
        if (in.eat('('))
        {
            int depth = 1;
            while (in.p < in.end && depth)
            {
                if (*in.p == '(')
                    ++depth;
                else if (*in.p == ')')
                    --depth;
                ++in.p;
            }
        }
        if (!in.eat('='))
            return;
        in.skip();
        if (in.eatWord("None"))
            return;
        if (in.p < in.end && *in.p == '(')
            attr.value = parseTuple(in);
        else if (in.p < in.end && *in.p == '[')
            attr.value = parseArray(in);
        else if (type == "quatf" || type == "quatd" || type == "quath")
        {
            attr.value = parseTuple(in);
            attr.value.kind = Value::Kind::Quat;
        }
        else if (type == "matrix4d")
        {
            attr.value = parseTuple(in);
            attr.value.kind = Value::Kind::Matrix;
        }
        else
        {
            attr.value = parseScalar(in);
            if (type == "int" || type == "int64" || type == "uint")
            {
                attr.value.kind = Value::Kind::Int;
                attr.value.i = int64_t(attr.value.f);
            }
            else if (type == "bool" || type == "token" || type == "string" || type == "asset")
            {
                if (attr.value.kind == Value::Kind::Float)
                {
                    attr.value.kind = Value::Kind::String;
                }
            }
        }
        // A path written as the value is a connection.
        if (attr.value.kind == Value::Kind::String && !attr.value.s.empty() && attr.value.s.front() == '<')
            attr.connection = attr.value.s;
        if (in.eat('('))
        {
            int depth = 1;
            while (in.p < in.end && depth)
            {
                if (*in.p == '(')
                    ++depth;
                else if (*in.p == ')')
                    --depth;
                ++in.p;
            }
        }
        prim.attributes[name] = std::move(attr);
    }

    void parseBody(Scan& in, PrimSpec& prim)
    {
        in.expect('{');
        while (!in.eat('}'))
        {
            if (in.eatWord("variantSet"))
            {
                parseVariantSet(in, prim);
                continue;
            }
            PrimSpec::Specifier spec = PrimSpec::Specifier::Def;
            bool child = false;
            if (in.eatWord("def"))
            {
                spec = PrimSpec::Specifier::Def;
                child = true;
            }
            else if (in.eatWord("over"))
            {
                spec = PrimSpec::Specifier::Over;
                child = true;
            }
            else if (in.eatWord("class"))
            {
                spec = PrimSpec::Specifier::Class;
                child = true;
            }
            if (child)
            {
                prim.children.push_back(parsePrim(in, spec));
                continue;
            }

            // Property. Optional qualifiers, then a type, then a name.
            while (in.eatWord("custom") || in.eatWord("uniform") || in.eatWord("varying") || in.eatWord("config"))
            {
            }
            if (in.eatWord("rel"))
            {
                const std::string name = in.ident();
                in.skip();
                if (in.eat('('))
                {
                    int depth = 1;
                    while (in.p < in.end && depth)
                    {
                        if (*in.p == '(')
                            ++depth;
                        else if (*in.p == ')')
                            --depth;
                        ++in.p;
                    }
                }
                Attribute attr;
                if (in.eat('='))
                {
                    in.skip();
                    if (in.eatWord("None"))
                    {
                        // authored empty relationship
                    }
                    else if (in.p < in.end && *in.p == '[')
                    {
                        in.expect('[');
                        if (!in.eat(']'))
                        {
                            attr.connection = in.rawString();
                            while (!in.eat(']'))
                            {
                                in.eat(',');
                                in.rawString();
                            }
                        }
                    }
                    else
                    {
                        attr.connection = in.rawString();
                    }
                }
                prim.attributes[name] = std::move(attr);
                continue;
            }
            const std::string type = in.ident();
            parseProperty(in, prim, type);
        }
    }

    std::unique_ptr<PrimSpec> parsePrim(Scan& in, PrimSpec::Specifier spec)
    {
        auto prim = std::make_unique<PrimSpec>();
        prim->specifier = spec;
        in.skip();
        if (in.p < in.end && *in.p == '"')
        {
            prim->name = in.quoted();
        }
        else
        {
            const std::string first = in.ident();
            in.skip();
            if (in.p < in.end && *in.p == '"')
            {
                prim->typeName = first;
                prim->name = in.quoted();
            }
            else
            {
                prim->name = first;
            }
        }
        parseMeta(in, nullptr, prim.get());
        in.skip();
        if (in.p < in.end && *in.p == '{')
            parseBody(in, *prim);
        return prim;
    }

} // namespace

std::unique_ptr<Layer> parseText(ConstMemory memory, const std::string& id, const filesystem::Path& anchor)
{
    auto layer = std::make_unique<Layer>();
    layer->id = id;
    layer->anchor = anchor;
    layer->root = std::make_unique<PrimSpec>();
    layer->root->name = "/";

    Scan in(memory);
    in.skip();
    parseMeta(in, layer.get(), nullptr);
    while (!in.done())
    {
        in.skip();
        if (in.done())
            break;
        PrimSpec::Specifier spec = PrimSpec::Specifier::Def;
        if (in.eatWord("def"))
            spec = PrimSpec::Specifier::Def;
        else if (in.eatWord("over"))
            spec = PrimSpec::Specifier::Over;
        else if (in.eatWord("class"))
            spec = PrimSpec::Specifier::Class;
        else
        {
            in.p = in.end;
            break;
        }
        layer->root->children.push_back(parsePrim(in, spec));
    }
    return layer;
}

} // namespace mango::import3d::usd
