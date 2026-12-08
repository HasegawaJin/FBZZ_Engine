/// @file    BehaviorTreeDocument.hpp
/// @brief   .behaviortree を読んで直す Operator と、AI の照会 (bt.schema / bt.lint / bt.templateCatalog) が共有する、フィールド目録・修復ヒント・テンプレート探索・Undo 付きの保存。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note bt.node.* / bt.blackboard.* / bt.repair / bt.template.apply の編集は Operator (bt.node_add 等) が実体を持つ。バスは payload を写して Operator を呼ぶだけで、ここのヘルパーは Operator と照会の両方が使う。
/// @note 構造編集の検査規則は Editor/GraphEditor/BehaviorTreeOps.hpp が実体。ここは「アセットを読み、木を書き換え、検証し、保存と取り消しの command にする」流れだけを持つ。
/// @see Docs/design/editor-operator-model.md
#pragma once

#include <Editor/Op/EditorOperator.hpp>
#include <Engine/AI/BehaviorTreeAsset.hpp>
#include <Engine/AI/BehaviorTreeTypes.hpp>

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor {
struct EditorContext;
} // namespace fbzz::editor

namespace fbzz::editor::btdoc {

/// @brief BT ノードのフィールド目録。受理集合を bt.schema で公開し、書き込み時も同じ表で弾く。
/// @note appliesTo はランタイムが実際に読むかで決める (Inspector の見た目ではない)。
struct FieldSpec {
    const char* name;
    const char* type;         ///< "float" | "int" | "bool" | "string" | "enum"
    const char* description;
    const char* enumValues;   ///< "" 以外なら | 区切りの受理値
    float       minValue;     ///< minValue == maxValue なら範囲指定なし
    float       maxValue;
};

/// @brief 全フィールドの目録。
[[nodiscard]] std::span<const FieldSpec> FieldSpecs();

/// @return 目録に無い名前は nullptr。
[[nodiscard]] const FieldSpec* FindFieldSpec(std::string_view field);

/// @brief そのフィールドをその種別のランタイムが読むか。
[[nodiscard]] bool FieldAppliesTo(std::string_view field, fbzz::ai::BTNodeType type);

/// @brief lint の code ごとに「どう直すか」を機械可読で持つ表 (vfx.lint の VFXFixHint と同役割)。
/// @note code の正本は Engine の CollectBehaviorTreeWarnings。autoFixable=false は設計判断が要るため AI に残す。
struct FixHint {
    const char* code;
    const char* severity;   ///< "error" 相当の実害があるものは "error"
    bool        autoFixable;
    const char* action;
    const char* caution;
};

/// @return 表に無い code は nullptr。
[[nodiscard]] const FixHint* FindFixHint(std::string_view code);

/// @brief 探索順「Project → 開発 Engine → 実行ファイル同梱」でテンプレート候補ディレクトリを列挙する。
/// @note Editor と揃えないと「AI では使えるのに Editor では出てこない」テンプレートが生まれる。
[[nodiscard]] std::vector<std::filesystem::path> TemplateRoots(const EditorContext& ctx);

/// @brief テンプレート名 (拡張子なし) かパスから実ファイルを解決する。
/// @param[in] requested 名前か projectRoot 配下のパス。
/// @param[out] outPath 見つかったファイル。
/// @return 見つかれば true。
[[nodiscard]] bool ResolveTemplate(const EditorContext& ctx, const std::string& requested, std::filesystem::path& outPath);

/// @brief projectRoot 配下のファイルへ解決する。外へ出るパスは false。
/// @note 未作成の末尾と親を許可し、既存リンクの解決後に境界を検証する。失敗時の出力は未変更。
/// @note Operator は editor.op.invoke からも呼ばれるため、バスと同じ境界検査を Operator 側が持つ。
/// @see https://learn.microsoft.com/en-us/cpp/standard-library/path-class?view=msvc-170#lexically_relative lexical 相対化。
[[nodiscard]] bool ResolveProjectFile(const EditorContext& ctx, const std::string& requested,
                                      std::filesystem::path& outPath, std::string& outRelative);

/// @brief 読み込んだ .behaviortree。
struct LoadedTree {
    std::filesystem::path       absolute; ///< 解決済みの絶対パス。
    fbzz::ai::BehaviorTreeAsset tree;     ///< 予約キーを補った木。
};

/// @brief projectRoot 配下の既存の .behaviortree を読む。
/// @param[in] path projectRoot 相対か絶対のパス。
/// @param[out] out 読んだ木。
/// @return 失敗は BT_NOT_FOUND / BT_PARSE_FAILED。
[[nodiscard]] OpResult LoadTree(const EditorContext& ctx, const std::string& path, LoadedTree& out);

/// @brief 木を書き換える関数。失敗は OpResult::Err。報告したい副作用は detail へ書く。
using TreeEdit = std::function<OpResult(fbzz::ai::BehaviorTreeAsset& tree, OpData& detail)>;

/// @brief 履歴に出す名前。自動実行 (AI) のときだけ「AI: 」を付け、editor.undoHistory で自分の編集を見分けられるようにする。
[[nodiscard]] std::string HistoryLabel(const OpContext& context, const char* label);

/// @brief 木を読み、edit で書き換え、検証し、保存と取り消しの未適用 command を返す。
/// @param[in] context 実行文脈。
/// @param[in] path projectRoot 配下の .behaviortree。
/// @param[in] label 履歴に出す名前 (「AI: 」を付ける前の文言)。
/// @param[in] edit 木を書き換える関数。
/// @return 成功時の command は未適用 (commandApplied == false)。detail が空でなければ data["detail"] に載る。
/// @note アセット丸ごとのスナップショット方式。差分 Undo は「親を付け替えたら order も変わる」ような連動を取りこぼしやすい。
/// @note 保存前に検証する。壊れた木を書くと、次に開いたときに「AI が壊した」のか「元から壊れていた」のか区別できなくなる。
[[nodiscard]] OpResult BuildTreeEdit(OpContext& context, const std::string& path, const char* label, const TreeEdit& edit);

} // namespace fbzz::editor::btdoc
