/// @file    AnimatorOperatorSupport.hpp
/// @brief   Animator を編集する Operator 群 (ステートマシン・レイヤー・駆動・Avatar Mask) が共有する、対象の解決・Undo command の組み立て・応答データ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 対象の解決と command の組み立てを Operator 側に置き、Op 層の内側 (この領域の Operator) と照会側のバスが同じ定義を使う。
/// @note 既存の Operator が持つ GameObject の解決 (AnimationOperators.cpp の ResolveAnimatorOwner) は「選択中へフォールバックし、無ければ poll で弾く」形で、エラーの符号を返す必要があるここの Operator とは契約が違うため共有しない。
#pragma once

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OpData.hpp>
#include "Op/OperatorSupport.hpp"
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fbzz::editor::animator_op {

/// @brief 編集対象の Animator と、それを持つ GameObject の instanceId。
struct AnimatorTarget {
    scene::AnimatorComponent* animator = nullptr; ///< 対象の Animator。
    std::string               instanceId;         ///< Animator を持つ GameObject の instanceId。command が実行のたびに引き直す。
};

/// @brief ステート編集の対象グラフ (Base Layer か、指定レイヤーの独自ステートマシンか) への参照。
/// @note 3 つのポインタはすべて非 null。
struct GraphView {
    std::vector<scene::AnimationState>*      states       = nullptr; ///< ステート一覧。
    std::vector<scene::AnimationTransition>* anyState     = nullptr; ///< Any State からの遷移。
    std::string*                             defaultState = nullptr; ///< 既定ステート名。
};

/// @name Operator の宣言
/// @{

/// @brief 対象 GameObject の引数 "node"。省略すると選択中。
[[nodiscard]] OpParam NodeParam();

/// @brief 引数 dryRun を宣言する。バスの dryRun が Operator を通り、検証だけして状態を変えない応答を返せるようにする。
[[nodiscard]] OpParam DryRunParam();

/// @brief 適用前の command を返す Mutation (deferredApply) の宣言を作る。
/// @param[in] id Operator の ID。
/// @param[in] label 表示名。
/// @param[in] desc 説明。
/// @param[in] undoLabel Undo 履歴に出す名前。
/// @return deferredApply を宣言した Mutation の Operator。
[[nodiscard]] EditorOperator MakeDeferredMutation(const char* id, const char* label, const char* desc, const char* undoLabel);
/// @}

/// @name 実行時の補助
/// @{

/// @brief node 引数 (省略時は選択中) から Animator を解決する。
/// @param[out] target 解決できた対象。
/// @param[out] error 失敗時のエラー。符号は NO_SCENE / NODE_NOT_FOUND / NOT_PRESENT。
/// @return 解決できたら true。
/// @note 引数は順に、実行文脈、node 引数を含む Operator の引数。
[[nodiscard]] bool ResolveAnimatorTarget(const OpContext& context, const OpArgs& args, AnimatorTarget& target, OpResult& error);

/// @brief レイヤー名からグラフを引く。空なら Base Layer。
/// @param[in,out] animator 対象の Animator。
/// @param[in] layerName レイヤー名。空なら Base Layer。
/// @param[out] out 解決したグラフ。失敗時は未変更。
/// @return 指定したレイヤーが無ければ false。
[[nodiscard]] bool FindGraph(scene::AnimatorComponent& animator, const std::string& layerName, GraphView& out);

/// @brief Undo / Redo の中でグラフを引く。レイヤーが消えていたら Base Layer へ落とす。
/// @param[in,out] animator 対象の Animator。
/// @param[in] layerName レイヤー名。
/// @return 指定したレイヤーのグラフ。レイヤーが無ければ Base Layer のグラフ。
/// @note ラムダは実行時に GameObject を引き直すので対象レイヤーもその場で解決する。落ちるより Undo スタックを壊さない方が安全。
[[nodiscard]] GraphView ViewGraph(scene::AnimatorComponent& animator, const std::string& layerName);

/// @return 名前に一致するステートの添字。無ければ -1。
[[nodiscard]] int FindStateIndex(const std::vector<scene::AnimationState>& states, const std::string& name);

/// @brief Animator ステートマシンの構造編集を Undo 可能な ICommand にまとめる。
/// @param[in] context 実行文脈。シーンと dirty 通知を取る。
/// @param[in] instanceId 対象 GameObject の instanceId。
/// @param[in] description 履歴に出す名前。
/// @param[in] edit 適用時に Animator へ行う編集。
/// @note どの編集も states / anyStateTransitions / parameters / layers を丸ごとスナップショットして復元する (clip 実体を含まない軽量ベクトル)。復元後はランタイム遷移状態を消し、消えたステートを指したまま再生が続くのを防ぐ。
[[nodiscard]] std::unique_ptr<ICommand> MakeAnimatorEditCommand(const OpContext& context, const std::string& instanceId,
                                                                std::string description,
                                                                std::function<void(scene::AnimatorComponent&)> edit);

/// @name 引数の有無を保つ読み取り
/// @note バスは型が合うキーだけを引数へ写すため、引数があるかどうかがそのまま「指定された」を表す。
/// @{
[[nodiscard]] std::optional<std::string> ArgString(const OpArgs& args, const char* name);
[[nodiscard]] std::optional<float>       ArgFloat(const OpArgs& args, const char* name);
[[nodiscard]] std::optional<int>         ArgInt(const OpArgs& args, const char* name);
[[nodiscard]] std::optional<bool>        ArgBool(const OpArgs& args, const char* name);
/// @}

/// @brief 指定されたキー (値がある) だけを書き換える。部分更新の Fields から対象へ写すときに使う。
template <typename T, typename U>
void AssignIf(const std::optional<T>& value, U& target)
{
    if (value) {
        target = *value;
    }
}

/// @brief Data 引数が数値ならその値を返す。
/// @param[in] data 読む Data 引数。
/// @param[out] out 読んだ数値。
/// @return 整数でも小数でもなければ false。
[[nodiscard]] bool ReadDataNumber(const OpData& data, double& out);
/// @}

/// @name 応答・照会が共有するデータ
/// @{

/// @return パラメーターの型名 ("float" / "int" / "bool" / "trigger")。
[[nodiscard]] const char* AnimatorParamTypeName(scene::ParamType type);

/// @brief パラメーターの宣言型に応じた現在値 (Trigger は bool として扱う)。
/// @param[in] param 対象のパラメーター。
/// @return 宣言型に応じた現在値の Data。
[[nodiscard]] OpData AnimatorParamValueData(const scene::AnimatorParameter& param);

/// @brief 再生状態・ブレンド・ベイク状態・クリップ一覧。animation.state の応答であり、animation.control の応答でもある。
/// @param[in] animator 対象の Animator。
/// @return 状態を表す Data。
[[nodiscard]] OpData BuildAnimatorStateData(const scene::AnimatorComponent& animator);

/// @brief プロジェクト相対パスを解決し、.mask かどうかを検証する。
/// @param[in] path "Assets/..." 相対も絶対も受ける。projectRoot 配下へ閉じ込める。
/// @param[out] outAbsPath 解決した絶対パス。
/// @param[out] error 失敗時のエラー (BAD_ARG)。
[[nodiscard]] bool ResolveAvatarMaskPath(const EditorContext& ctx, const std::string& path, std::string& outAbsPath, OpResult& error);

/// @brief Avatar Mask の内容。avatarMask.get と avatarMask.write の応答。
/// @param[in] path 呼び出し側が渡した path (解決前の値)。
[[nodiscard]] OpData AvatarMaskData(const asset::AvatarMaskAsset& mask, const std::string& path);
/// @}

} // namespace fbzz::editor::animator_op
