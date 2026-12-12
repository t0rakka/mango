/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/import3d/mesh.hpp>

namespace mango::import3d
{

    // Read-only USD stage.
    //
    // Layers are flattened in OpenUSD strength order: within a layer stack the
    // root layer wins, then its sublayers in listed order. Across arcs the
    // order is local, inherits, variants, references, payloads. The winning
    // opinion is kept. Animation curves are not imported; an attribute that
    // has only time samples contributes the first sample.
    //
    // subdivision will be the number of Catmull–Clark steps when a mesh asks
    // for a subdivision scheme. This first reader always triangulates the
    // polygon cage. Keep it at 0 for large sets; the tessellator is next.
    struct UsdImportOptions
    {
        int subdivision = 0;
    };

    struct ImportUSD : Scene
    {
        ImportUSD(const filesystem::Path& path, const std::string& filename);
        ImportUSD(const filesystem::Path& path, const std::string& filename, const UsdImportOptions& options);
    };

} // namespace mango::import3d
