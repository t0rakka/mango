/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/core/external/gtl/phmap.hpp>

namespace mango
{

    // Flat containers store elements inline. Rehashing invalidates references
    // and pointers. Use node containers when element addresses must be stable.
    // Optional arguments follow GTL's order: hash, equality and allocator.
    template <typename Key, typename Value, typename... Options>
    using FlatHashMap = gtl::flat_hash_map<Key, Value, Options...>;

    template <typename Key, typename... Options>
    using FlatHashSet = gtl::flat_hash_set<Key, Options...>;

    template <typename Key, typename Value, typename... Options>
    using NodeHashMap = gtl::node_hash_map<Key, Value, Options...>;

    template <typename Key, typename... Options>
    using NodeHashSet = gtl::node_hash_set<Key, Options...>;

} // namespace mango
