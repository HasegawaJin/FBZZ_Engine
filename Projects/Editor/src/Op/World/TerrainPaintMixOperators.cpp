/// @file    TerrainPaintMixOperators.cpp
/// @brief   配合の保存と呼び出しを共通の操作登録簿へ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#include "Tools/TerrainPaintMix.hpp"
#include "Tools/TerrainInstancePaint.hpp"
#include "Tools/TerrainTool.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <filesystem>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {
void RegisterTerrainPaintMixOperators(OperatorRegistry& registry)
{
    for (bool save : {true, false}) {
        EditorOperator op;
        op.id = save ? "terrain.paint_mix.save" : "terrain.paint_mix.use";
        op.label = save ? "Save Terrain Paint Mix" : "Use Terrain Paint Mix";
        op.category = "Terrain";
        op.kind = OpKind::Action;
        OpParam path;
        path.name = "path";
        path.type = OpParamType::String;
        path.required = true;
        OpParam name;
        name.name = "name";
        name.type = OpParamType::String;
        name.required = false;
        name.defaultValue = std::string{"New Mix"};
        op.params = {path, name};
        op.poll = [](const OpContext& context, const OpArgs&) {
            return context.ctx.terrainTool && !context.ctx.projectRoot.empty()
                && (!context.ctx.playMode || context.ctx.playMode->IsInEditor());
        };
        op.exec = [save](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            auto path = util::path_util::FromUtf8(args.GetString("path"));
            if (path.is_relative()) {
                path = util::path_util::FromUtf8(ctx.projectRoot) / path;
            }
            path = path.lexically_normal();
            const auto absolute = util::path_util::ToUtf8(path);
            if (asset::ClassifyAssetExtension(util::path_util::ToUtf8(path.extension())) != asset::AssetKind::TerrainMix || !util::path_util::IsChildPathText(absolute, asset::ProjectAssetsDirText(ctx.projectRoot))) {
                return OpResult::Err("BAD_PATH", "Specify a .terrainmix inside the project Assets for the mix.");
            }
            if (save) {
                const auto mix = ctx.terrainTool->InstancePaint().CaptureMix(args.GetString("name", "New Mix"));
                if (!SaveTerrainPaintMix(absolute, mix)) {
                    return OpResult::Err("WRITE_FAILED", "Check the mix or the save location.");
                }
                if (asset::AssetDatabase::GuidFromPath(absolute).empty()) {
                    return OpResult::Err("META_FAILED", "Could not create the .meta of the mix.");
                }
                AssetSearch::Rebuild();
                ctx.requests.Post(request::RefreshAssetBrowser{});
            } else {
                TerrainPaintMix mix;
                if (!LoadTerrainPaintMix(absolute, mix)) {
                    return OpResult::Err("INVALID_MIX", "Cannot load the mix.");
                }
                for (const auto& source : mix.sources)
                    if (!asset::ResolveMeshInstanceDefinition(source.reference)) {
                        return OpResult::Err("NO_TEMPLATE", "Cannot resolve the assets contained in the mix. The current mix is kept.");
                    }
                ctx.terrainTool->InstancePaint().ApplyMix(mix);
            }
            auto result = OpResult::Ok();
            result.message = save ? "Saved the mix." : "Loaded the mix.";
            return result;
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
