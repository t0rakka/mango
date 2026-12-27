/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/exception.hpp>
#include <mango/core/string.hpp>
#include <mango/import3d/import.hpp>

namespace
{
    using namespace mango;

    // Same rule as image::getLowerCaseExtension: a bare token without a
    // dot is treated as an extension ("gltf" → ".gltf").
    std::string lowerCaseExtension(const std::string& filename)
    {
        std::string extension = filesystem::getExtension(filename);
        return toLower(extension.empty() ? std::string(".") + filename : extension);
    }

    // Keep in sync with isImport3D / importScene.
    constexpr const char* kImport3DExtensions[] = {
        ".gltf", ".glb",
        ".usd", ".usda", ".usdc", ".usdz",
        ".fbx",
        ".obj",
        ".3ds",
        ".lwo",
    };

} // namespace

namespace mango::import3d
{

    std::shared_ptr<Scene> importScene(const filesystem::Path& path, const std::string& filename)
    {
        // Resolve folder containing the scene file; assets are relative to this.
        const std::string dir = filesystem::getPath(filename);
        const std::string file = filesystem::removePath(filename);
        const filesystem::Path scenePath(path, dir);

        const std::string ext = lowerCaseExtension(filename);

        if (ext == ".gltf" || ext == ".glb")
            return std::make_shared<ImportGLTF>(scenePath, file);
        if (ext == ".usd" || ext == ".usda" || ext == ".usdc" || ext == ".usdz")
            return std::make_shared<ImportUSD>(scenePath, file);
        if (ext == ".fbx")
            return std::make_shared<ImportFBX>(scenePath, file);
        if (ext == ".obj")
            return std::make_shared<ImportOBJ>(scenePath, file);
        if (ext == ".3ds")
            return std::make_shared<Import3DS>(scenePath, file);
        if (ext == ".lwo")
            return std::make_shared<ImportLWO>(scenePath, file);

        MANGO_EXCEPTION("[import3d] Unsupported format '{}' (expected .gltf/.glb/.usd/.usda/.usdc/.usdz/.fbx/.obj/.3ds/.lwo).", ext);
    }

    bool isImport3D(const std::string& filename)
    {
        const std::string ext = lowerCaseExtension(filename);
        for (const char* known : kImport3DExtensions)
        {
            if (ext == known)
                return true;
        }
        return false;
    }

    std::vector<std::string> getImport3DExtensions()
    {
        return { std::begin(kImport3DExtensions), std::end(kImport3DExtensions) };
    }

} // namespace mango::import3d
