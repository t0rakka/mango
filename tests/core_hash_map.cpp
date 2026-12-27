/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/hash_map.hpp>
#include "core_test.hpp"

namespace
{
    bool flat_containers()
    {
        mango::FlatHashMap<std::string, int> counts;
        ++counts["mesh"];
        ++counts["mesh"];
        counts.reserve(1024);
        CORE_CHECK(counts.at("mesh") == 2);

        mango::FlatHashSet<int, std::hash<int>> keys;
        CORE_CHECK(keys.insert(7).second);
        CORE_CHECK(!keys.insert(7).second);
        CORE_CHECK(keys.erase(7) == 1);
        return true;
    }

    bool node_containers()
    {
        mango::NodeHashMap<int, int> map;
        mango::NodeHashSet<int> set;
        const int* value = &map[1];
        const int* key = &*set.insert(1).first;
        map.reserve(1024);
        set.reserve(1024);
        CORE_CHECK(value == &map.at(1));
        CORE_CHECK(key == &*set.find(1));
        return true;
    }
}

int main(int argc, char* argv[])
{
    const mango::test::Case cases[] =
    {
        { "flat containers", flat_containers },
        { "node address stability", node_containers },
    };
    return mango::test::run_cases("core_hash_map", cases, std::size(cases), argc, argv);
}
