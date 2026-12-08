/// @file    SceneFileOperators.hpp
/// @brief   シーンファイルを開く・保存する Operator (scene.open / scene.save) の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note ダイアログ経路は EditorApp が持つので、組み立て側が関数で渡す。パスを明示した経路 (AI バス・自動化) はダイアログを開かず ctx のコールバックで直接実行する。
/// @see Docs/design/editor-operator-model.md
#pragma once

#include <Editor/Op/EditorOperator.hpp>

#include <functional>

namespace fbzz::editor {

/// @brief scene.open を作る。
/// @param[in] openDialog path を省略したときに呼ぶ、ファイルダイアログから開く処理。空なら NO_HOST を返す。
/// @note path を渡す (または immediate=true) と、ダイアログを開かず openScenePathImmediate で開く。未保存の変更があれば discardUnsaved=true を明示させる。
[[nodiscard]] EditorOperator MakeSceneOpenOperator(std::function<void()> openDialog);

/// @brief scene.save を作る。
/// @param[in] saveInteractive path も immediate も無いときに呼ぶ、通常の保存 (シーンと未保存アセット)。空なら NO_HOST を返す。
/// @note path を渡す (または immediate=true) と、アセットの一括保存やダイアログ無しで saveScenePathImmediate へ書く。path 省略は現在の保存先への上書きで、未保存のシーンは NO_SCENE_PATH で拒否する。
[[nodiscard]] EditorOperator MakeSceneSaveOperator(std::function<OpResult()> saveInteractive);

/// @brief ダイアログ経路を持たない scene.open / scene.save を登録する。EditorApp に結線していない文脈 (テスト・AI バスの代替登録簿) 用。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterSceneFileOperators(OperatorRegistry& registry);

} // namespace fbzz::editor
