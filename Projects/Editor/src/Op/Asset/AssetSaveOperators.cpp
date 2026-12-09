/// @file    AssetSaveOperators.cpp
/// @brief   マテリアルとプレハブをファイルへ保存する Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note Inspector のボタンから直接ファイルを書かず、メニュー・AI バスと同じ経路に載せる。Inspector は Operator を呼ぶだけで、ディレクトリ作成も保存も行わない。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Material/MaterialAuthoringEditing.hpp>

#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

/// @brief ファイル名に使えない文字をアンダースコアへ置き換える。空なら fallback を返す。
std::string SanitizePrefabFileName(const std::string& name, const char* fallback)
{
    std::string safeName;
    for (const char c : name) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ' ';
        safeName += ok ? c : '_';
    }
    if (safeName.empty()) {
        safeName = fallback;
    }
    return safeName;
}

/// @brief 読み込み済みの .mat の現在値を、Assets 起点のパスが指すファイルへ保存する。
OpResult SaveMaterialAsset(OpContext& context, const OpArgs& args)
{
    const std::string assetPath = args.GetString("path");
    if (assetPath.empty()) {
        return OpResult::Err("NO_PATH", "The path of the .mat to save is not specified");
    }

    // 保存するのは Inspector が編集を確定した後の値。同じパスのハンドルは読み込みキャッシュで共有される。
    const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(assetPath);
    if (!material_edit_detail::SaveAssetSnapshot(ToProjectAssetDiskPath(context.ctx.projectRoot, assetPath), handle)) {
        return OpResult::Err("SAVE_FAILED", "Could not save the material: " + assetPath);
    }
    context.ctx.requests.Post(request::RefreshAssetBrowser{});
    return OpResult::Ok();
}

/// @brief 選択中のオブジェクトを Assets/Prefabs の .prefab として保存し、元のオブジェクトをそのインスタンスとして接続する。
OpResult SaveSelectionAsPrefab(OpContext& context, const OpArgs&)
{
    EditorContext& editor = context.ctx;
    scene::GameObject* primary = editor.GetSelectedGO();
    if (editor.activeScene == nullptr || editor.selectedEntities.empty() || primary == nullptr) {
        return OpResult::Err("NO_SELECTION", "No object is selected to save");
    }

    // 保存先: <projectRoot>/Assets/Prefabs/<name>.prefab (重複時は連番付き)。
    const std::string assetRoot = asset::ProjectAssetsDirTextOrRelative(editor.projectRoot);
    const std::string prefabDir = assetRoot + "/Prefabs";
    util::dir_util::EnsureDirectory(prefabDir);

    const std::string base = prefabDir + "/" + SanitizePrefabFileName(primary->name, "Prefab");
    std::string savePath = base + ".prefab";
    for (int i = 1; util::file_io::Exists(savePath) && i < 10000; ++i) {
        savePath = base + " " + std::to_string(i) + ".prefab";
    }

    // SaveSelection だけだと元の GO が通常オブジェクトのまま残り、Apply/Revert が出ない「繋がっていない」状態になる。
    // そのため保存と同時にインスタンスとして接続する。
    std::vector<scene::EntityID> connectedRoots;
    if (!PrefabSerializer::SaveSelectionAndConnect(*editor.activeScene, editor.selectedEntities, savePath, connectedRoots)) {
        return OpResult::Err("SAVE_FAILED", "Could not save the prefab: " + savePath);
    }
    editor.requests.Post(request::RefreshAssetBrowser{});
    if (editor.markSceneDirty) {
        editor.markSceneDirty();
    }
    OpResult result;
    auto data = OpData::MakeObject();
    data.Set("prefabPath", savePath);
    result.data = std::move(data);
    return result;
}

} // namespace

void RegisterAssetSaveOperators(OperatorRegistry& registry)
{
    EditorOperator saveMaterial;
    saveMaterial.id = "material.asset.save";
    saveMaterial.label = "Save Material Asset";
    saveMaterial.category = "Asset";
    saveMaterial.desc = "Saves the current values of the loaded .mat to the file at the given path relative to Assets.";
    saveMaterial.kind = OpKind::Action;
    OpParam path;
    path.name = "path";
    path.type = OpParamType::String;
    path.desc = "Path of the .mat to save, relative to Assets";
    path.required = true;
    saveMaterial.params = {path};
    saveMaterial.exec = SaveMaterialAsset;
    registry.Register(std::move(saveMaterial));

    EditorOperator savePrefab;
    savePrefab.id = "prefab.save_selection";
    savePrefab.label = "Save Selection as Prefab";
    savePrefab.category = "Prefab";
    savePrefab.desc = "Saves the selected object as a .prefab in Assets/Prefabs and connects the original object as its instance.";
    savePrefab.caution = "If the destination already has the same name, a serial number is appended. Creating the file is not removed by Undo.";
    savePrefab.kind = OpKind::Action;
    savePrefab.poll = [](const OpContext& context, const OpArgs&) {
        return context.ctx.activeScene != nullptr && !context.ctx.selectedEntities.empty();
    };
    savePrefab.exec = SaveSelectionAsPrefab;
    registry.Register(std::move(savePrefab));
}

} // namespace fbzz::editor
