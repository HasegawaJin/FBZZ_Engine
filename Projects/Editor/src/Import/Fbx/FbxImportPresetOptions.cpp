/// @file    FbxImportPresetOptions.cpp
/// @brief   FBX 取り込みプリセット (.import_presets/*.toml) の [options] を FbxImportOptions へ読む。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#include <Editor/Import/Fbx/FbxImportPresetOptions.hpp>
#include <toml++/toml.hpp>
#include <sstream>

namespace fbzz::editor {

bool ParseFbxImportPresetOptions(const std::string& tomlText, FbxImportOptions& options)
{
    std::istringstream stream(tomlText);
    const auto parsed = toml::parse(stream);
    if (!parsed) {
        return false;
    }
    const auto node = parsed.table()["options"];
    if (auto v = node["source_dcc"].value<int64_t>()) {
        options.sourceDcc = static_cast<FbxSourceDcc>(*v);
    }
    if (auto v = node["up_axis"].value<int64_t>()) {
        options.upAxis = static_cast<FbxUpAxis>(*v);
    }
    if (auto v = node["normal_map_convention"].value<int64_t>()) {
        options.normalMapConvention = static_cast<NormalMapConvention>(*v);
    }
    if (auto v = node["unit_scale_multiplier"].value<float>()) {
        options.unitScaleMultiplier = *v;
    }
    if (auto v = node["generate_normals"].value<bool>()) {
        options.generateNormals = *v;
    }
    if (auto v = node["generate_tangents"].value<bool>()) {
        options.generateTangents = *v;
    }
    if (auto v = node["generate_tex_descriptors"].value<bool>()) {
        options.generateTexDescriptors = *v;
    }
    if (auto v = node["default_compression"].value<int64_t>()) {
        options.defaultCompression = static_cast<asset::TextureCompression>(*v);
    }
    return true;
}

} // namespace fbzz::editor
