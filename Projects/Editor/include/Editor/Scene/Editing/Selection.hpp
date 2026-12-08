/// @file    Selection.hpp
/// @brief   Editor の選択状態を変更する唯一の入口
/// @author  Hasegawa Jin
/// @date    2026-08-26
///
/// @note 選択は Hierarchy/Scene View/検索/コマンドパレット/Map/AI Operator の多くの面から起きるが、
///       選択に伴う後始末 (アセット選択との排他・Hierarchy への反映等) は Hierarchy パネルにしか
///       無く、他の面から選ぶと取りこぼしが残っていた。副作用をここへ集約し同じ状態へ収束させる。
#pragma once

#include <Editor/EditorContext.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <string>
#include <vector>

namespace fbzz::editor {

struct EditorContext;

/// 選んだ対象を Hierarchy 上で見せに行くかどうか。
enum class SelectionReveal {
    Show,  ///< 畳まれた祖先を開き、その行までスクロールする
    Skip   ///< Hierarchy 自身のクリックなど、対象が既に見えている経路
};

/// 単一選択にする。無効な id は「選択なし」と同じ。
void SelectEntity(EditorContext& ctx, scene::EntityID id,
                  SelectionReveal reveal = SelectionReveal::Show);

/// 選択を ids で置き換える。先頭がプライマリ選択になる。
void SelectEntities(EditorContext& ctx, std::vector<scene::EntityID> ids,
                    SelectionReveal reveal = SelectionReveal::Show);

/// 選択へ 1 件加える。既に入っていれば順序を変えない。
void AddToSelection(EditorContext& ctx, scene::EntityID id,
                    SelectionReveal reveal = SelectionReveal::Show);

/// Ctrl+クリック相当。選択済みなら外し、未選択なら加える。
void ToggleSelection(EditorContext& ctx, scene::EntityID id,
                     SelectionReveal reveal = SelectionReveal::Show);

/// GameObject の選択を解除する。アセット選択には触れない。
void ClearEntitySelection(EditorContext& ctx);

/// 実体を失った EntityID を選択リストから掃除する。
void PruneSelection(EditorContext& ctx);

/// Inspector の表示対象をアセットへ移す。空パスはアセット選択の解除。
void SelectAsset(EditorContext& ctx, std::string absolutePath);

/// アセット選択だけを解除する。
void ClearAssetSelection(EditorContext& ctx);

/// GameObject の選択を ids で置き換える。他チャンネルの選択 (アセット・Animation Graph) には触れない。
/// @note Play 開始・終了でシーンを差し替えた直後の復元用。SelectEntities と違いアセット選択を奪わず、Hierarchy への reveal もしない。
void RestoreEntitySelection(EditorContext& ctx, std::vector<scene::EntityID> ids);

/// Animation Graph の選択を selection で置き換える。アセット・GameObject の選択には触れない。
/// @note Animation Graph パネルが毎フレーム、自分の選択状態を公開する経路。
void SelectAnimationGraphNode(EditorContext& ctx, EditorContext::AnimationGraphSelection selection);

/// Animation Graph の選択を解除する。アセット・GameObject の選択には触れない。
void ClearAnimationGraphSelection(EditorContext& ctx);

/// レイヤー名の変更を Animation Graph の選択へ反映する。選択が oldName のレイヤーを指していなければ何もしない。
void RenameAnimationGraphSelectionLayer(EditorContext& ctx, const std::string& oldName, const std::string& newName);

/// 選択を変えずに、対象を Hierarchy 上で見えるようにする。
void RevealInHierarchy(EditorContext& ctx, scene::EntityID id);

} // namespace fbzz::editor
