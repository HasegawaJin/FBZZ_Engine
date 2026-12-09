/// @file    PrefabEditOperators.cpp
/// @brief   Prefab の作成・Apply・Revert と、保存済みの配置のままの実体化を行う Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの prefab.create / prefab.apply / prefab.revert / prefab.instantiate が持っていた編集の実体をここへ寄せた。
/// @note prefab.instantiate_asset は Create メニューの prefab.instantiate と違い、Prefab ルートの名前・位置・選択を変えない (親の下でも保存済みのローカル配置を保つ)。
/// @see Docs/design/prefab-safety.md
#include "SceneEditInternal.hpp"

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Editor/Scene/Persistence/SceneIO.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Util/Types/Uuid.hpp>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

using scene::EntityID;
using scene::GameObject;
using scene_edit::DirtyNotifier;
using scene_edit::NodeNotFound;
using scene_edit::NoScene;
using scene_edit::Param;

/// @brief projectRoot 配下の Prefab パスを正規化する。外へ出るなら false。
/// @param[out] prefabPath 正規化した絶対パス。
bool ResolvePrefabPathUnderProject(const EditorContext& ctx, const std::string& requestedPath, std::filesystem::path& prefabPath)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path rootPath = fs::weakly_canonical(fs::path(ctx.projectRoot), ec);
    prefabPath = fs::weakly_canonical(rootPath / fs::path(requestedPath), ec);
    const fs::path relativePath = fs::relative(prefabPath, rootPath, ec);
    return !(ec || relativePath.empty() || relativePath.begin()->generic_string() == "..");
}

/// @brief 選択のうち、選択済みの祖先を持たない最初の GameObject の instanceId を返す。
/// @note SaveSelectionAndConnect が接続する最初のルートと同じ。Prefab 化の応答の id を適用前に返すために使う。
std::string FirstSelectionRootGuid(scene::Scene& scene, const std::vector<std::string>& selectionGuids)
{
    std::vector<GameObject*> selected;
    for (const std::string& guid : selectionGuids)
        if (GameObject* go = scene.FindByGuid(guid)) {
            selected.push_back(go);
        }
    for (GameObject* go : selected) {
        bool hasSelectedAncestor = false;
        for (GameObject* ancestor = go->GetParent(); ancestor != nullptr; ancestor = ancestor->GetParent())
            if (std::find(selected.begin(), selected.end(), ancestor) != selected.end()) {
                hasSelectedAncestor = true;
                break;
            }
        if (!hasSelectedAncestor) {
            return go->instanceId;
        }
    }
    return {};
}

void RegisterPrefabCreate(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("prefab.create", "Create Prefab", "Prefab",
        "Creates a .prefab from the selection (or ids) and connects the original objects as its instances. Goes through the same SaveSelectionAndConnect as saving from the Hierarchy.",
        "Create Prefab");
    op.params = {
        Param("path", OpParamType::String, "Destination .prefab / .vfx path (relative to projectRoot; need not exist yet)", true),
        Param("ids", OpParamType::Data, "Array of instanceIds of the GameObjects to make a Prefab. Defaults to the current selection when omitted", false),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        EditorContext& ctx = c.ctx;
        scene::Scene* scene = ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        if (ctx.projectRoot.empty()) {
            return OpResult::Err("NO_PROJECT", "projectRoot is not set");
        }

        // 対象ノード: ids があればそれを、無ければ現在の選択を使う。
        std::vector<std::string> selectionGuids;
        if (const OpData* ids = args.GetData("ids"); ids != nullptr && ids->IsArray()) {
            for (const OpData& value : ids->AsArray())
                if (value.IsString() && !value.AsString().empty()) {
                    selectionGuids.push_back(value.AsString());
                }
        } else {
            for (EntityID id : ctx.selectedEntities)
                if (GameObject* go = scene->GetGameObject(id); go != nullptr && !go->instanceId.empty()) {
                    selectionGuids.push_back(go->instanceId);
                }
        }
        if (selectionGuids.empty()) {
            return OpResult::Err("NO_SELECTION", "There is nothing to make into a prefab (specify ids or a selection)");
        }

        // 保存先 .prefab パスを projectRoot 配下へ正規化する (まだ存在しなくてよい)。
        const std::string requestedPath = args.GetString("path");
        if (requestedPath.empty()) {
            return OpResult::Err("BAD_PATH", "Specify the destination path (.prefab)");
        }
        std::filesystem::path prefabPath;
        if (!ResolvePrefabPathUnderProject(ctx, requestedPath, prefabPath)) {
            return OpResult::Err("BAD_PATH", "Specify a Prefab under projectRoot");
        }
        if (!IsInstantiableAssetExtension(util::StringUtils::ToLowerCopy(prefabPath.extension().string()))) {
            return OpResult::Err("BAD_PATH", "The destination must have a .prefab / .vfx extension");
        }

        const std::string diskPath = prefabPath.generic_string();
        auto connectedGuids = std::make_shared<std::vector<std::string>>();
        const auto markDirty = DirtyNotifier(ctx);
        OpResult result = DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Create Prefab"),
            [scene, selectionGuids, diskPath, connectedGuids, markDirty]() {
                // guid → EntityID を毎回解決する (redo でも最新 Scene に追随)。
                std::vector<EntityID> selection;
                for (const std::string& guid : selectionGuids)
                    if (GameObject* go = scene->FindByGuid(guid)) {
                        selection.push_back(go->GetID());
                    }
                if (selection.empty()) {
                    return;
                }

                std::vector<EntityID> roots;
                if (!PrefabSerializer::SaveSelectionAndConnect(*scene, selection, diskPath, roots)) {
                    return;
                }

                connectedGuids->clear();
                for (EntityID id : roots)
                    if (GameObject* go = scene->GetGameObject(id)) {
                        connectedGuids->push_back(go->instanceId);
                    }
                markDirty();
            },
            [scene, diskPath, connectedGuids, markDirty]() {
                std::error_code rec;
                std::filesystem::remove(std::filesystem::path(diskPath), rec);
                for (const std::string& guid : *connectedGuids)
                    if (GameObject* go = scene->FindByGuid(guid)) {
                        go->prefabAssetPath.clear();
                    }
                markDirty();
            }));

        // 接続されるルートはシーンを書き換えず分かるので、応答の id は適用前に返す。
        if (const std::string first = FirstSelectionRootGuid(*scene, selectionGuids); !first.empty()) {
            result.data.Set("createdId", first);
        }
        return result;
    };
    registry.Register(std::move(op));
}

/// @brief prefab.apply / prefab.revert が共有する対象の検証。Prefab インスタンスのルートを返す。
/// @param[out] failure 失敗時のエラー。
GameObject* ResolvePrefabInstance(const OpContext& c, const OpArgs& args, std::string& id, OpResult& failure)
{
    scene::Scene* scene = c.ctx.activeScene;
    if (scene == nullptr) {
        failure = NoScene();
        return nullptr;
    }
    if (c.ctx.projectRoot.empty()) {
        failure = OpResult::Err("NO_PROJECT", "projectRoot is not set");
        return nullptr;
    }
    id = args.GetString("node");
    GameObject* go = scene->FindByGuid(id);
    if (go == nullptr) {
        failure = NodeNotFound(id);
        return nullptr;
    }
    if (go->prefabAssetPath.empty()) {
        failure = OpResult::Err("NOT_PREFAB_INSTANCE", "Not a prefab instance: " + id);
        return nullptr;
    }
    return go;
}

void RegisterPrefabApply(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("prefab.apply", "Apply Prefab", "Prefab",
        "Writes the current state of a Prefab instance back to the original .prefab and propagates it to other instances of the same Prefab.",
        "Apply Prefab");
    op.caution = "Rewrites the original .prefab file. Undo writes back the asset and scene snapshots.";
    op.params = { Param("node", OpParamType::NodeId, "Root of the Prefab instance", true) };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        std::string id;
        OpResult failure;
        if (ResolvePrefabInstance(c, args, id, failure) == nullptr) {
            return failure;
        }

        scene::Scene* scene = c.ctx.activeScene;
        const std::string projectRoot = c.ctx.projectRoot;
        auto beforeContent = std::make_shared<std::string>();
        auto existedBefore = std::make_shared<bool>(false);
        // Propagate は他インスタンスを作り直すため、アセットだけ戻してもシーンは新定義のまま残る。シーンのスナップショットも併せて持つ。
        auto beforeScene = std::make_shared<std::string>();
        auto afterScene  = std::make_shared<std::string>();
        auto captured    = std::make_shared<bool>(false);
        const auto markDirty = DirtyNotifier(c.ctx);

        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Apply Prefab"),
            [scene, id, projectRoot, beforeContent, existedBefore, beforeScene, afterScene, captured, markDirty]() {
                GameObject* target = scene->FindByGuid(id);
                if (target == nullptr || target->prefabAssetPath.empty()) {
                    return;
                }
                if (!*captured) {
                    // Apply 前のアセット内容とシーンを退避して undo で書き戻せるようにする。
                    const std::string disk = ToProjectAssetDiskPath(projectRoot, target->prefabAssetPath);
                    *existedBefore = util::file_io::ReadText(disk, *beforeContent);
                    *beforeScene = SceneIO::Serialize(*scene);
                    // Apply だけでは同じ .prefab の他インスタンスが新定義へ揃わず、画面の実体だけ古いままになる。
                    (void)PrefabSerializer::ApplyAndPropagate(*scene, target->GetID(), projectRoot);
                    *afterScene = SceneIO::Serialize(*scene);
                    *captured = true;
                } else if (!afterScene->empty()) {
                    SceneIO::Deserialize(*scene, *afterScene);
                }
                markDirty();
            },
            [scene, id, projectRoot, beforeContent, existedBefore, beforeScene, markDirty]() {
                // アセットを戻し、伝播で作り直された実体もシーンごと戻す。
                if (GameObject* target = scene->FindByGuid(id); target != nullptr && !target->prefabAssetPath.empty()) {
                    const std::string disk = ToProjectAssetDiskPath(projectRoot, target->prefabAssetPath);
                    if (*existedBefore) {
                        util::file_io::WriteText(disk, *beforeContent);
                    } else {
                        std::filesystem::remove(std::filesystem::path(disk));
                    }
                }
                if (!beforeScene->empty()) {
                    SceneIO::Deserialize(*scene, *beforeScene);
                }
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

void RegisterPrefabRevert(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("prefab.revert", "Revert Prefab", "Prefab",
        "Resets a Prefab instance to the definition of the original .prefab. Local changes are lost.", "Revert Prefab");
    op.caution = "Discards local changes of the instance. Undo writes back the scene snapshot.";
    op.params = { Param("node", OpParamType::NodeId, "Root of the Prefab instance", true) };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        std::string id;
        OpResult failure;
        if (ResolvePrefabInstance(c, args, id, failure) == nullptr) {
            return failure;
        }

        scene::Scene* scene = c.ctx.activeScene;
        const std::string projectRoot = c.ctx.projectRoot;
        auto before   = std::make_shared<std::string>();
        auto after    = std::make_shared<std::string>();
        auto captured = std::make_shared<bool>(false);
        const auto markDirty = DirtyNotifier(c.ctx);

        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Revert Prefab"),
            [scene, id, projectRoot, before, after, captured, markDirty]() {
                // 初回は revert を実行して前後スナップショットを取り、redo 以降は after を復元する。
                if (!*captured) {
                    *before = SceneIO::Serialize(*scene);
                    GameObject* target = scene->FindByGuid(id);
                    if (target == nullptr) {
                        return;
                    }
                    std::vector<EntityID> newRoots;
                    if (!PrefabSerializer::Revert(*scene, target->GetID(), newRoots, projectRoot)) {
                        return;
                    }
                    *after = SceneIO::Serialize(*scene);
                    *captured = true;
                } else if (!after->empty()) {
                    SceneIO::Deserialize(*scene, *after);
                }
                markDirty();
            },
            [scene, before, captured, markDirty]() {
                if (*captured && !before->empty()) {
                    SceneIO::Deserialize(*scene, *before);
                }
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

void RegisterPrefabInstantiateAsset(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("prefab.instantiate_asset", "Instantiate Prefab As Saved", "Prefab",
        "Instantiates a .prefab / .vfx into the scene. Does not change the root name, local placement or selection, and sets a parent only when parent is specified.",
        "Instantiate Prefab");
    op.params = {
        Param("path", OpParamType::String, "Path of the .prefab / .vfx (relative to projectRoot)", true),
        Param("parent", OpParamType::String, "instanceId of the parent. Defaults to the root when omitted", false),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        EditorContext& ctx = c.ctx;
        scene::Scene* scene = ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        if (ctx.projectRoot.empty()) {
            return OpResult::Err("NO_PROJECT", "projectRoot is not set");
        }
        const std::string requestedPath = args.GetString("path");
        const std::string parentId = args.GetString("parent");
        std::filesystem::path prefabPath;
        if (!ResolvePrefabPathUnderProject(ctx, requestedPath, prefabPath)) {
            return OpResult::Err("BAD_PATH", "Specify a Prefab under projectRoot");
        }
        std::error_code ec;
        if (!IsInstantiableAssetExtension(util::StringUtils::ToLowerCopy(prefabPath.extension().string()))
            || !std::filesystem::is_regular_file(prefabPath, ec)) {
            return OpResult::Err("PREFAB_NOT_FOUND", "Prefab not found: " + requestedPath);
        }
        if (!parentId.empty() && scene->FindByGuid(parentId) == nullptr) {
            return OpResult::Err("NODE_NOT_FOUND", "parent was not found: " + parentId);
        }

        // 先頭ルートの instanceId は適用前に決める。応答の id を適用前に返せ、Redo も同じ ID を名乗る。
        const std::string primaryGuid = util::GenerateUUID();
        auto rootGuids = std::make_shared<std::vector<std::string>>(1, primaryGuid);
        const auto markDirty = DirtyNotifier(ctx);

        OpResult result = DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Instantiate Prefab"),
            [scene, prefabPath, parentId, rootGuids, markDirty]() {
                std::vector<EntityID> roots;
                if (!PrefabSerializer::Instantiate(*scene, prefabPath.generic_string(), roots)) {
                    return;
                }
                for (size_t index = 0; index < roots.size(); ++index) {
                    GameObject* root = scene->GetGameObject(roots[index]);
                    if (root == nullptr) {
                        continue;
                    }
                    if (index < rootGuids->size()) {
                        root->instanceId = (*rootGuids)[index];
                    } else {
                        rootGuids->push_back(root->instanceId);
                    }
                    if (!parentId.empty()) {
                        if (GameObject* parent = scene->FindByGuid(parentId)) {
                            root->SetParent(*parent);
                        }
                    }
                }
                markDirty();
            },
            [scene, rootGuids, markDirty]() {
                for (const std::string& guid : *rootGuids) {
                    if (GameObject* root = scene->FindByGuid(guid)) {
                        scene->DestroyGameObject(root->GetID());
                    }
                }
                markDirty();
            }));
        result.data.Set("createdId", primaryGuid);
        return result;
    };
    registry.Register(std::move(op));
}

} // namespace

void RegisterPrefabEditOperators(OperatorRegistry& registry)
{
    RegisterPrefabCreate(registry);
    RegisterPrefabApply(registry);
    RegisterPrefabRevert(registry);
    RegisterPrefabInstantiateAsset(registry);
}

} // namespace fbzz::editor
