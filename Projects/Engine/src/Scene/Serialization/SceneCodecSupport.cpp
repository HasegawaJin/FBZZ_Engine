/// @file    SceneCodecSupport.cpp
/// @brief   シーンの保存・復元コーデックが共有する TOML 文字列変換。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneCodecSupport.hpp"
#include <Engine/Core/Diagnostics/Logger.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <cctype>
#include <sstream>
#include <utility>

namespace fbzz::scene::scene_codec {

std::string TomlTableToString(const toml::table& table)
{
    std::ostringstream oss;
    oss << table;
    return oss.str();
}

toml::table TomlTableFromString(const std::string& text)
{
    if (text.empty()) {
        return {};
    }

    auto result = toml::parse(text);
    if (!result) {
        FBZZ_LOG_WARN("SceneSerializer: failed to parse preserved Script fields");
        return {};
    }
    return std::move(result.table());
}

renderer::Mesh* ResolveMesh(const std::string& path, renderer::ResourceManager* resources)
{
    if (resources == nullptr) {
        return nullptr;
    }
    return ResolveMeshPath(path, *resources);
}

std::string ResolveAssetDiskPathForScene(const std::string& scenePath, const std::string& assetPath)
{
    if (assetPath.empty()) {
        return {};
    }

    std::string normalizedAsset = assetPath;
    for (char& c : normalizedAsset) {
        if (c == '\\') {
            c = '/';
        }
    }

    const bool isWindowsAbsolute =
        normalizedAsset.size() >= 3
        && std::isalpha(static_cast<unsigned char>(normalizedAsset[0]))
        && normalizedAsset[1] == ':'
        && normalizedAsset[2] == '/';
    if (isWindowsAbsolute || normalizedAsset.starts_with("/")) {
        return normalizedAsset;
    }

    if (!normalizedAsset.starts_with("Assets/")) {
        return normalizedAsset;
    }

    std::string normalizedScene = scenePath;
    for (char& c : normalizedScene) {
        if (c == '\\') {
            c = '/';
        }
    }

    const std::string marker = "/Assets/";
    const size_t assetsPos = normalizedScene.find(marker);
    if (assetsPos == std::string::npos) {
        return normalizedAsset;
    }

    return normalizedScene.substr(0, assetsPos + 1) + normalizedAsset;
}

} // namespace fbzz::scene::scene_codec
