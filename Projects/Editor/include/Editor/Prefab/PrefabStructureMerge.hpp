/// @file    PrefabStructureMerge.hpp
/// @brief   レビュー済みの 3 者間 Prefab 階層更新。検査付きの Undo / Redo を持つ。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once
#include <Engine/Reflection/References/Entity.hpp>
#include <toml++/toml.hpp>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene { class Scene; }
namespace fbzz::editor {
struct EditorContext;
class ICommand;
class OperatorRegistry;

struct PrefabStructureChange {
    std::string sourceId;
    std::string action;
    std::string beforeParent;
    std::string afterParent;
};

struct PrefabStructureConflict {
    std::string sourceId;
    std::string path;
    std::string reason;
};

struct PrefabStructureMergeResult {
    toml::table document;
    std::vector<PrefabStructureChange> changes;
    std::vector<PrefabStructureConflict> conflicts;
    [[nodiscard]] bool CanApply() const { return conflicts.empty() && !document.empty(); }
};

/// @brief ソース ID をキーにした基準・インスタンス・現在のテンプレートの文書を、シーンを変更せずにマージする。
/// @note インスタンスだけの ID はテンプレートの ID と重ならないこと。親はすべて ID で指し、変更のないルートはちょうど 1 つ。
/// @note Local property overrides win; delete/edit, divergent reparent, orphan, cycle and nested boundaries are conflicts.
/// @see Docs/design/prefab-structural-merge.md
[[nodiscard]] PrefabStructureMergeResult MergePrefabStructure(
    const toml::table& baseline, const toml::table& instance, const toml::table& incoming);

struct PrefabStructureMergePlan {
    std::string rootGuid;
    std::string assetReference;
    std::string diskPath;
    std::string projectRoot;
    std::string sourceText;
    std::string sceneBefore;
    toml::table instanceDocument;
    PrefabStructureMergeResult merge;
    std::unordered_map<std::string, std::string> preserveGuids;
    std::unordered_map<std::string, std::string> originalSourceIds;
};

/// @note Captures a passive snapshot; no save callback or asset write is performed. False still returns conflict diagnostics.
bool PreviewPrefabStructureMerge(scene::Scene& scene, scene::EntityID rootEntity,
                                 const std::string& projectRoot, PrefabStructureMergePlan& out);

/// @note 既存の安全な Prefab 置き換えを使う前に、対象のシーン・ソースのバイト列・レビュー済みマージを再検証する。
/// @note Low-level caller owns dirty state and Undo; editor users use MakePrefabStructureMergeCommand.
bool ApplyPrefabStructureMerge(scene::Scene& scene, const PrefabStructureMergePlan& plan,
                               std::vector<scene::EntityID>& outRoots, std::string& reason);

/// @brief Create an unexecuted checked command for UndoStack::Execute or an Operator result.
/// @note 既存のシーンスナップショットが、削除したオブジェクトと外部参照をまとめて復元する。古い履歴が編集を上書きすることはない。
[[nodiscard]] std::unique_ptr<ICommand> MakePrefabStructureMergeCommand(
    EditorContext& context, const PrefabStructureMergePlan& plan);

/// @return Apply がオブジェクトを置き換えたとき true。呼び出し側は、このフレームでキャッシュした GameObject ポインターの描画をやめること。
bool DrawPrefabStructureMergeReview(EditorContext& context, scene::EntityID root);

/// @brief 既存の Operator レジストリを通して、クエリのプレビューと、受領証に結びついた明示的な Apply を登録する。
void RegisterPrefabStructureMergeOperators(OperatorRegistry& registry);
} // namespace fbzz::editor
