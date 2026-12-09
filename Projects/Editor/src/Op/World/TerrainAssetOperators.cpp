/// @file    TerrainAssetOperators.cpp
/// @brief   TerrainComponent と .terrain アセットの間の作成・保存・読み込みを行う Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note Inspector のボタンから直接ファイルを読み書きしていた処理を、メニュー・AI バス・Undo と同じ経路に載せるために移した。
/// @see Docs/design/editor-operator-model.md
#include <Tools/TerrainAssetFiles.hpp>

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/EditorContext.hpp>
#include <Tools/TerrainAuthoring.hpp>
#include <Tools/TerrainSnapshotCommand.hpp>
#include <Tools/WorldAuthoring.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>

#include <cctype>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

std::string SanitizeTerrainAssetName(const std::string& name)
{
    std::string result = name.empty() ? "Terrain" : name;
    for (char& c : result) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ' ';
        if (!ok) {
            c = '_';
        }
    }
    return result;
}

/// @brief node 引数 (空なら選択中) の GameObject を返す。見つからなければ nullptr。
scene::GameObject* ResolveTerrainOwner(const OpContext& context, const std::string& nodeId)
{
    if (context.ctx.activeScene == nullptr) {
        return nullptr;
    }
    if (nodeId.empty()) {
        return context.ctx.GetSelectedGO();
    }
    return context.ctx.activeScene->FindByGuid(nodeId);
}

scene::TerrainComponent* ResolveTerrain(const OpContext& context, const OpArgs& args)
{
    auto* owner = ResolveTerrainOwner(context, args.GetString("node"));
    return owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
}

OpParam NodeParameter()
{
    OpParam param;
    param.name = "node";
    param.type = OpParamType::NodeId;
    param.desc = "Target terrain. Defaults to the selected one.";
    param.required = false;
    param.defaultValue = std::string{};
    return param;
}

/// @brief terrainAssetPath だけを差し替える、検査つきの Undo コマンドを作る。適用済みの編集を履歴へ載せるために使う。
std::unique_ptr<ICommand> MakeTerrainAssetPathCommand(EditorContext& context, std::string nodeId,
    std::string before, std::string after, std::string label)
{
    EditorContext* editorContext = &context;
    const auto apply = [editorContext, nodeId = std::move(nodeId)](const std::string& expected,
        const std::string& value, std::string& reason) {
        if (editorContext->activeScene == nullptr) {
            reason = "There is no scene to edit.";
            return false;
        }
        scene::GameObject* owner = editorContext->activeScene->FindByGuid(nodeId);
        auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
        if (terrain == nullptr) {
            reason = "There is no target terrain.";
            return false;
        }
        if (terrain->terrainAssetPath != expected) {
            reason = "The asset path of the target terrain has changed.";
            return false;
        }
        terrain->terrainAssetPath = value;
        if (editorContext->markSceneDirty) {
            editorContext->markSceneDirty();
        }
        reason.clear();
        return true;
    };
    return std::make_unique<CheckedLambdaCommand>(std::move(label), [apply, before, after](std::string& reason) { return apply(before, after, reason); }, [apply, before, after](std::string& reason) { return apply(after, before, reason); });
}

EditorOperator TerrainAssetOperator(const char* id, const char* label, OpKind kind)
{
    EditorOperator op;
    op.id = id;
    op.label = label;
    op.category = "Terrain";
    op.kind = kind;
    op.undoLabel = label;
    op.params = {NodeParameter()};
    return op;
}

/// @brief 新しい .terrain を作り、現在の地形をそこへ保存してリンクする。
OpResult CreateTerrainAsset(OpContext& context, const OpArgs& args)
{
    auto* owner = ResolveTerrainOwner(context, args.GetString("node"));
    auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
    if (terrain == nullptr) {
        return OpResult::Err("NO_TERRAIN", "The target has no TerrainComponent.");
    }
    if (!terrain->terrainAssetPath.empty()) {
        return OpResult::Err("ALREADY_LINKED", "Already linked to an asset: " + terrain->terrainAssetPath);
    }

    // 保存に失敗したときは何も変えない。先にファイルを書いてから、成功した場合だけパスを結ぶ。
    const std::string assetPath = UniqueTerrainAssetPath(context.ctx, owner->name);
    if (!scene::TerrainAssetSerializer::Save(*terrain, TerrainAssetDiskPath(context.ctx, assetPath))) {
        return OpResult::Err("SAVE_FAILED", "Cannot save the terrain asset: " + assetPath);
    }

    terrain->terrainAssetPath = assetPath;
    context.ctx.requests.Post(request::RefreshAssetBrowser{});
    if (context.ctx.markSceneDirty) {
        context.ctx.markSceneDirty();
    }

    OpResult result;
    result.command = MakeTerrainAssetPathCommand(context.ctx, owner->instanceId, std::string{}, assetPath, "Create Terrain Asset");
    auto data = OpData::MakeObject();
    data.Set("assetPath", assetPath);
    result.data = std::move(data);
    return result;
}

/// @brief 現在の地形を、リンク先の .terrain へ上書き保存する。シーンの内容は変わらない。
OpResult SaveTerrainAsset(OpContext& context, const OpArgs& args)
{
    auto* terrain = ResolveTerrain(context, args);
    if (terrain == nullptr) {
        return OpResult::Err("NO_TERRAIN", "The target has no TerrainComponent.");
    }
    if (terrain->terrainAssetPath.empty()) {
        return OpResult::Err("NOT_LINKED", "Not linked to a terrain asset.");
    }
    if (!scene::TerrainAssetSerializer::Save(*terrain, TerrainAssetDiskPath(context.ctx, terrain->terrainAssetPath))) {
        return OpResult::Err("SAVE_FAILED", "Cannot save the terrain asset: " + terrain->terrainAssetPath);
    }
    context.ctx.requests.Post(request::RefreshAssetBrowser{});
    return OpResult::Ok();
}

/// @brief リンク先の .terrain を読み込んで地形を置き換える。有効フラグとアセットパスは読み込み前の値を保つ。
OpResult LoadTerrainAsset(OpContext& context, const OpArgs& args)
{
    auto* owner = ResolveTerrainOwner(context, args.GetString("node"));
    auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
    if (terrain == nullptr) {
        return OpResult::Err("NO_TERRAIN", "The target has no TerrainComponent.");
    }
    if (terrain->terrainAssetPath.empty()) {
        return OpResult::Err("NOT_LINKED", "Not linked to a terrain asset.");
    }

    // 読み込み前の値を Undo 用に控える。enabled と terrainAssetPath は読み込みの対象外。
    scene::TerrainComponent before = *terrain;
    const bool enabled = terrain->enabled;
    const std::string assetPath = terrain->terrainAssetPath;
    if (!scene::TerrainAssetSerializer::Load(TerrainAssetDiskPath(context.ctx, assetPath), *terrain)) {
        return OpResult::Err("LOAD_FAILED", "Cannot load the terrain asset: " + assetPath);
    }
    terrain->enabled = enabled;
    terrain->terrainAssetPath = assetPath;

    // 形状・塗り・物理が変わるため、PCG の影響範囲も含めて 1 つの履歴にまとめる。
    std::vector<scene::WorldCellBounds> pcgBounds;
    CollectTerrainPcgBounds(*owner, before, *terrain, pcgBounds);
    auto command = MakeTerrainSnapshotCommand(context.ctx, owner->instanceId, std::move(before), *terrain, "Load Terrain Asset");
    OpResult result;
    result.command = RefreshTerrainPcg(context, pcgBounds, std::move(command));
    if (context.ctx.markSceneDirty) {
        context.ctx.markSceneDirty();
    }
    return result;
}

} // namespace

std::string UniqueTerrainAssetPath(const EditorContext& ctx, const std::string& objectName)
{
    const std::string assetRoot = asset::ProjectAssetsDirTextOrRelative(ctx.projectRoot);
    const std::string terrainDir = assetRoot + "/Terrain";
    util::dir_util::EnsureDirectory(terrainDir);

    const std::string base = terrainDir + "/" + SanitizeTerrainAssetName(objectName);
    std::string path = base + ".terrain";
    for (int i = 1; util::file_io::Exists(path) && i < 10000; ++i) {
        path = base + " " + std::to_string(i) + ".terrain";
    }
    return NormalizeAssetPath(path);
}

std::string TerrainAssetDiskPath(const EditorContext& ctx, const std::string& assetPath)
{
    return ToProjectAssetDiskPath(ctx.projectRoot, assetPath);
}

void RegisterTerrainAssetOperators(OperatorRegistry& registry)
{
    EditorOperator create = TerrainAssetOperator("terrain.asset.create", "Create Terrain Asset", OpKind::Mutation);
    create.desc = "Creates a new .terrain, saves the current terrain to it, and links the terrain to that asset.";
    create.poll = [](const OpContext& context, const OpArgs& args) {
        const auto* terrain = ResolveTerrain(context, args);
        return terrain != nullptr && terrain->terrainAssetPath.empty();
    };
    create.exec = CreateTerrainAsset;
    registry.Register(std::move(create));

    EditorOperator save = TerrainAssetOperator("terrain.asset.save", "Save Terrain Asset", OpKind::Action);
    save.desc = "Overwrites the linked .terrain with the current terrain.";
    save.poll = [](const OpContext& context, const OpArgs& args) {
        const auto* terrain = ResolveTerrain(context, args);
        return terrain != nullptr && !terrain->terrainAssetPath.empty();
    };
    save.exec = SaveTerrainAsset;
    registry.Register(std::move(save));

    EditorOperator load = TerrainAssetOperator("terrain.asset.load", "Load Terrain Asset", OpKind::Mutation);
    load.desc = "Loads the linked .terrain and replaces the terrain.";
    load.caution = "The current terrain edits will be replaced. Can be undone with Undo.";
    load.poll = [](const OpContext& context, const OpArgs& args) {
        const auto* terrain = ResolveTerrain(context, args);
        return terrain != nullptr && !terrain->terrainAssetPath.empty();
    };
    load.exec = LoadTerrainAsset;
    registry.Register(std::move(load));
}

} // namespace fbzz::editor
