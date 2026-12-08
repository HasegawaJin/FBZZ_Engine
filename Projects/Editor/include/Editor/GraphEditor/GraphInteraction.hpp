/// @file    GraphInteraction.hpp
/// @brief   キャンバスが 1 フレームで解釈したユーザー操作。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note リンクの妥当性ルールはツール固有 (BehaviorTree は循環と親の重複、VFX はトポロジカルソート可能性、Animation は遷移の重複) で、キャンバスへコールバックで検証を渡すと呼び出しタイミングがキャンバスの都合になり Undo の境界と噛み合わせにくい。「作られようとした」という事実だけを返し、検証→適用→Undo の順序はツール側に委ねる。
#pragma once
#include <imgui.h>

#include <string>
#include <vector>

namespace fbzz::editor {

struct GraphNodeMove {
    int    nodeId   = 0; ///< 移動したノードの ID。
    ImVec2 position = {};   ///< 論理座標 (ズーム倍率を戻した後)
};

struct GraphGroupMove {
    int    groupId = 0; ///< 移動したグループの ID。
    ImVec2 delta   = {};     ///< 論理座標での今回フレームの移動量
};

struct GraphGroupResize {
    int    groupId = 0; ///< リサイズしたグループの ID。
    ImVec2 min     = {};     ///< 論理座標での現在の左上
    ImVec2 max     = {};     ///< 論理座標での現在の右下
};

struct GraphInteraction {
    /// @name リンク
    /// @{
    /// ピンからピンへドラッグして接続しようとした。
    bool linkCreated    = false;
    int  createdFromPin = 0; ///< 接続の始点にしたピンの ID。
    int  createdToPin   = 0; ///< 接続の終点にしたピンの ID。
    /// ピンの持ち主。GraphView から作った逆引き表で解決済み。
    /// @note ピンは GraphView のノードの中にあるため、ツール固有の規約 (Animation のピン ID の偶奇、VFX の出力ピン ID の総当り) を使わず、キャンバスが逆引きして答える。解決できない (view に無いピン) 場合は 0。
    int  createdFromNode = 0;
    int  createdToNode   = 0; ///< 終点ピンの持ち主のノード ID。

    /// ピンを外してノード本体へドロップした。
    /// @note 接続先のピンが確定していないため、どのピンへ繋ぐかはツールがノードの種別を見て決める必要があり、別に返す。
    bool linkDroppedOnNode = false;
    int  droppedFromPin    = 0; ///< ドラッグを始めたピンの ID。
    int  droppedFromNode   = 0; ///< ドラッグを始めたピンの持ち主のノード ID。
    int  droppedOnNode     = 0; ///< ドロップ先のノード ID。

    /// 接続ドラッグの継続中に掴んでいるピンと、その持ち主。していなければ 0。
    /// @note 減光自体はキャンバスが GraphView::linkDragFilter で行うが、ツール側も「接続中はコンテキストメニューを出さない」等の判断に使える。
    int draggingFromPin  = 0;
    int draggingFromNode = 0; ///< ドラッグ中のピンの持ち主のノード ID。

    std::vector<int> destroyedLinks;   ///< リンクをドラッグで切った
    /// @}

    /// @name 選択
    /// @{
    bool selectionChanged = false;
    std::vector<int> selectedNodes; ///< 選択中のノード ID。
    std::vector<int> selectedLinks; ///< 選択中のリンク ID。
    /// ピンの hover は型・接続方向・ポート固有メニューをツール側で解釈するために返す。
    int hoveredPin = -1;
    int hoveredPinNode = 0;   ///< hoveredPin の持ち主 (解決できなければ 0)
    /// @}

    /// @name 移動
    /// @{
    std::vector<GraphNodeMove> movedNodes;
    std::vector<GraphGroupMove> movedGroups; ///< 今回のフレームで移動したグループ。
    std::vector<GraphGroupResize> resizedGroups; ///< 今回のフレームでリサイズしたグループ。

    /// 1 操作 = 1 Undo にまとめるための境界通知。
    /// @note スナップショット方式 (VFXEditorSession) と LambdaCommand 方式 (AnimationGraphPanel) はどちらもツールのデータ構造に密結合しているため、キャンバスは Undo を持たず境界だけを教える。
    bool dragStarted = false;
    bool dragEnded   = false; ///< ドラッグが終わったフレームだけ true。
    /// @}

    /// @name コマンド (キーボードショートカット)
    /// @{
    bool deleteRequested    = false;   ///< Delete
    bool duplicateRequested = false;   ///< Ctrl+D
    bool copyRequested      = false;   ///< Ctrl+C
    bool cutRequested       = false;   ///< Ctrl+X
    bool pasteRequested     = false;   ///< Ctrl+V
    bool selectAllRequested = false;   ///< Ctrl+A
    bool clearSelectionRequested = false; ///< Escape
    bool frameAllRequested = false;    ///< Home
    bool frameSelectionRequested = false; ///< F
    /// @}

    /// @name 空白の右クリック
    /// @{
    bool   contextMenuRequested = false;
    ImVec2 contextSpawnPosition = {};  ///< 論理座標へ変換済み
    /// @}

    /// @name ノード上の右クリック
    /// @{
    bool nodeContextMenuRequested = false;
    int  contextMenuNode          = -1; ///< 右クリックされたノードの ID。なければ -1。
    bool nodeDoubleClicked        = false; ///< ノードがダブルクリックされたフレームだけ true。
    int  doubleClickedNode        = -1; ///< ダブルクリックされたノードの ID。なければ -1。
    bool pinContextMenuRequested = false; ///< ピンが右クリックされたフレームだけ true。
    int  contextMenuPin          = -1; ///< 右クリックされたピンの ID。なければ -1。
    bool groupContextMenuRequested = false; ///< グループが右クリックされたフレームだけ true。
    int  contextMenuGroup          = -1; ///< 右クリックされたグループの ID。なければ -1。
    bool linkContextMenuRequested = false; ///< リンクが右クリックされたフレームだけ true。
    int  contextMenuLink          = -1; ///< 右クリックされたリンクの ID。なければ -1。
    /// @}

    /// @name Asset Browser からの D&D
    /// @{
    bool        assetDropped = false;
    std::string droppedAssetPath; ///< ドロップされたアセットのパス。
    ImVec2      dropPosition = {};     ///< 論理座標へ変換済み

    int hoveredNode = -1; ///< ホバー中のノード ID。なければ -1。
    int hoveredLink = -1; ///< ホバー中のリンク ID。なければ -1。
    int hoveredGroup = -1; ///< ホバー中のグループ ID。なければ -1。
    bool groupClicked = false; ///< グループがクリックされたフレームだけ true。
    int clickedGroup = -1; ///< クリックされたグループの ID。なければ -1。

    /// キャンバス (ノードでもリンクでもミニマップでもない領域) がホバーされている。
    bool canvasHovered = false;
    /// @}
};

} // namespace fbzz::editor
