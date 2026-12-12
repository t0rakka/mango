/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/import3d/import_usd.hpp>

#include "usd/usd_layer.hpp"

namespace mango::import3d::usd
{
    void importStage(Scene& scene, const filesystem::Path& anchor, const std::string& filename, int subdivision);
}

namespace mango::import3d
{

ImportUSD::ImportUSD(const filesystem::Path& path, const std::string& filename)
    : ImportUSD(path, filename, {})
{
}

ImportUSD::ImportUSD(const filesystem::Path& path, const std::string& filename, const UsdImportOptions& options)
    : Scene(path)
{
    usd::importStage(*this, path, filename, options.subdivision);
}

} // namespace mango::import3d
