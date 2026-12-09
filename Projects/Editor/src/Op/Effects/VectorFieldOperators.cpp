/// @file    VectorFieldOperators.cpp
/// @brief   速度場の照会と手続きベイクを直接APIへ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldFile.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <cmath>
#include <filesystem>
#include <Engine/Asset/Registry/AssetKind.hpp>
namespace fbzz::editor {
void RegisterVectorFieldOperators(OperatorRegistry& registry)
{
    for (const bool bake : {false, true}) {
        EditorOperator op;
        op.id = bake ? "asset.vector_field.bake" : "asset.vector_field.inspect";
        op.label = op.id;
        op.category = "Assets";
        op.kind = bake ? OpKind::Action : OpKind::Query;
        op.desc = "Reads a velocity-field PNG/FGA inside Assets. bake saves a PNG and meta from Curl/Vortex/Tornado/Sphere/Turbulence. Re-baking an existing velocity field requires overwrite=true.";
        OpParam path;
        path.name = "path";
        op.params.push_back(path);
        if (bake) {
            OpParam p;
            p.name = "recipe";
            p.enumValues = {"Curl", "Vortex", "Tornado", "Sphere", "Turbulence"};
            op.params.push_back(p);
            for (const char* name : {"resolution", "seed"}) {
                p = {};
                p.name = name;
                p.type = OpParamType::Int;
                p.required = false;
                op.params.push_back(p);
            }
            p = {};
            p.name = "extents";
            p.type = OpParamType::Vec3;
            p.required = false;
            op.params.push_back(p);
            p = {};
            p.name = "strength";
            p.type = OpParamType::Float;
            p.required = false;
            op.params.push_back(p);
            p = {};
            p.name = "overwrite";
            p.type = OpParamType::Bool;
            p.required = false;
            op.params.push_back(p);
        }
        op.poll = [bake](const OpContext& context, const OpArgs&) { return !bake || !context.ctx.playMode || context.ctx.playMode->IsInEditor(); };
        op.exec = [bake](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            auto requested = args.GetString("path");
            if (requested.starts_with("guid:")) {
                requested = asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(requested));
            }
            if (ctx.projectRoot.empty() || requested.empty()) {
                return OpResult::Err("BAD_PATH", "Specify a velocity field inside Assets.");
            }
            const auto root = util::path_util::FromUtf8(ctx.projectRoot);
            auto file = util::path_util::FromUtf8(requested);
            if (file.is_relative()) {
                file = root / file;
            }
            // 正規化した Assets からの相対パスを確認してから、読み書き可能な形式を判定する。
            std::error_code error;
            file = std::filesystem::weakly_canonical(file, error);
            const auto assets = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(root), error);
            const auto relative = file.lexically_relative(assets);
            constexpr char INVALID_ASSET_PATH[] = "Specify a PNG/FGA inside Assets.";
            if (error || relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
                return OpResult::Err("BAD_PATH", INVALID_ASSET_PATH);
            }

            const auto extension = file.extension();
            if (bake && extension != ".png") {
                return OpResult::Err("BAD_PATH", "The output must be a .png.");
            }
            if (!bake && extension != ".png" && asset::ClassifyAssetExtension(util::path_util::ToUtf8(extension)) != asset::AssetKind::VelocityField) {
                return OpResult::Err("BAD_PATH", INVALID_ASSET_PATH);
            }
            const auto path = util::path_util::ToUtf8(file);
            fluid::VectorFieldAsset field;
            if (bake) {
                // サンプルの解像度、乱数シード、強さ、各軸の大きさを検査してからベイクする。
                const int resolution = args.GetInt("resolution", 32);
                const int seed = args.GetInt("seed", 1);
                const float strength = args.GetFloat("strength", 1);
                const auto extents = args.GetVec3("extents", {5, 5, 5});
                constexpr char INVALID_BAKE_SETTINGS[] = "Resolution 8..64, seed 1..100000, extents 0.01..1000, strength -100..100.";
                if (resolution < 8 || resolution > 64 || seed < 1 || seed > 100000) {
                    return OpResult::Err("BAD_ARG", INVALID_BAKE_SETTINGS);
                }
                if (!std::isfinite(strength) || strength < -100 || strength > 100) {
                    return OpResult::Err("BAD_ARG", INVALID_BAKE_SETTINGS);
                }
                const auto validExtent = [](float extent) {
                    return std::isfinite(extent) && extent >= 0.01f && extent <= 1000;
                };
                if (!validExtent(extents.x) || !validExtent(extents.y) || !validExtent(extents.z)) {
                    return OpResult::Err("BAD_ARG", INVALID_BAKE_SETTINGS);
                }

                if (util::file_io::Exists(file) && (!args.GetBool("overwrite") || !asset::IsVectorFieldPng(path))) {
                    return OpResult::Err("EXISTS", "Only an existing velocity field can be re-baked, with overwrite=true.");
                }
                if (!util::file_io::Exists(file) && util::file_io::Exists(asset::MetaSidecarPath(path))) {
                    return OpResult::Err("EXISTS", "A meta file remains at the output location.");
                }
                const auto recipe = args.GetString("recipe");
                fluid::VectorFieldRecipe selected = fluid::VectorFieldRecipe::Curl;
                for (int i = 0; i < 5; ++i) {
                    if (recipe == fluid::VectorFieldRecipeName(static_cast<fluid::VectorFieldRecipe>(i))) {
                        selected = static_cast<fluid::VectorFieldRecipe>(i);
                    }
                }
                fluid::BakeVectorField(selected, static_cast<std::uint32_t>(resolution), extents, static_cast<std::uint32_t>(seed), strength, field);
                if (!util::dir_util::EnsureDirectory(file.parent_path()) || !asset::SaveVectorField(path, field)) {
                    return OpResult::Err("SAVE_FAILED", "Cannot save the velocity field.");
                }
                asset::AssetManager::Unload<fluid::VectorFieldAsset>(path);
                asset::AssetManager::BumpAssetGeneration();
                ctx.requests.Post(request::RefreshAssetBrowser{});
            } else if (!(asset::ClassifyAssetExtension(util::path_util::ToUtf8(file.extension())) == asset::AssetKind::VelocityField ? asset::ImportFgaFile(path, field) : asset::LoadVectorFieldFile(path, field))) {
                return OpResult::Err("READ_FAILED", "Cannot read the velocity field.");
            }
            const auto guid = bake ? asset::AssetDatabase::GuidFromPath(path) : asset::AssetDatabase::TryGetGuidFromPath(path);
            OpData data = OpData::MakeObject();
            data.Set("path", OpData(path));
            data.Set("reference", OpData(guid.empty() ? "" : "guid:" + guid));
            data.Set("sizeX", OpData(field.sizeX));
            data.Set("sizeY", OpData(field.sizeY));
            data.Set("sizeZ", OpData(field.sizeZ));
            data.Set("boundsMin", OpData(field.boundsMin));
            data.Set("boundsMax", OpData(field.boundsMax));
            data.Set("maxMagnitude", OpData(field.maxMagnitude));
            data.Set("sampleCount", OpData(static_cast<std::int64_t>(field.data.size())));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
