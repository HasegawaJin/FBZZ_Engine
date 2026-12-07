/// @file    InspectorAssetDataSave.hpp
/// @brief   データアセット (.fzdata) と物理マテリアル (.physmat) の Inspector 編集で共有する、保存待ちと Undo 追跡の状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/Panels/Inspector/InspectorPanel.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialAsset.hpp>
#include <imgui.h>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::editor::inspector_asset {

/// @brief 保存待ちに入れたアセット 1 件の状態。
struct PendingDataAssetSave {
    int  lastDrawFrame = -1; ///< 最後にこのアセットを Inspector が描いた ImGui フレーム番号。
    bool attempted     = false; ///< 現在の保存待ちで保存を試みたか。失敗後は再編集まで再試行しない。
};

/// @brief .fzdata の編集 1 回分の Undo を、操作の終わりまでまとめて追跡する状態。
struct FzDataUndoTracker {
    std::string path; ///< 追跡中のデータアセットのパス。
    std::string before; ///< 編集を始める前のスナップショット。
    ImGuiID     activeId = 0; ///< 編集中の ImGui ウィジェット ID。
    bool        active   = false; ///< 編集操作が進行中か。
    bool        changed  = false; ///< 進行中の操作で値が変わったか。
    std::string deferredBefore; ///< 入力が有効になるまで持ち越す、空 name の追加前のスナップショット。
    int         lastDrawFrame = -1; ///< 最後に追跡を更新した ImGui フレーム番号。
};

/// @brief データアセットと物理マテリアルの保存待ち・失敗記録・Undo 追跡をまとめた状態。
struct DataAssetInspectorState {
    std::unordered_map<std::string, PendingDataAssetSave> pending; ///< 絶対パスごとの .fzdata の保存待ち。
    std::unordered_set<std::string> saveFailures; ///< 保存に失敗した .fzdata の絶対パス。
    std::unordered_map<std::string, PendingDataAssetSave> pendingPhysics; ///< 絶対パスごとの .physmat の保存待ち。
    std::unordered_set<std::string> physicsFailures; ///< 保存に失敗した .physmat の絶対パス。
    FzDataUndoTracker undo; ///< 進行中の .fzdata 編集の Undo 追跡。
    std::string projectRoot; ///< この状態を作ったプロジェクトのルート。変わったら状態を捨てる。
    bool projectInitialized = false; ///< projectRoot を一度でも設定したか。
    bool refreshRequested   = false; ///< 保存が成功し、Asset Browser の再読み込みを要求する必要があるか。
};

/// @brief Inspector が共有するデータアセットの保存状態を返す (プロセスで 1 つ)。
[[nodiscard]] DataAssetInspectorState& DataAssetState();

/// @brief 現在の ImGui フレーム番号を返す。ImGui のコンテキストが無ければ -1。
[[nodiscard]] int DataAssetFrame();

/// @brief プロジェクトが切り替わっていたら保存状態を捨てる。
/// @param[in] ctx 現在のプロジェクトルートを持つコンテキスト。
void SynchronizeDataAssetProject(const EditorContext& ctx);

/// @brief データアセットを保存待ちへ登録して、すぐ保存する。
/// @param[in] path 保存するデータアセットのパス。
/// @return 保存に成功したら true。
bool SaveDataAsset(const std::string& path);

/// @brief 物理マテリアルの編集を保存待ちに登録する。保存は AssetDirtyRegistry が呼ぶ。
/// @param[in] path 物理マテリアルのパス。
/// @param[in] handle 保存する内容を指す物理マテリアルのハンドル。
void QueuePhysicsMaterialSave(const std::string& path,
                              asset::AssetHandle<asset::PhysicsMaterialAsset> handle);

/// @brief データアセットの編集 1 回分を Undo コマンドとして積む。
/// @param[in,out] ctx Undo スタックを持つコンテキスト。
/// @param[in] path 編集したデータアセットのパス。
/// @param[in] before 編集前のスナップショット。
/// @param[in] after 編集後のスナップショット。空なら有効な入力になるまで before を持ち越す。
void PushDataAssetCommand(EditorContext& ctx, const std::string& path,
                          const std::string& before, const std::string& after);

/// @brief 進行中の .fzdata 編集の Undo を確定して、追跡状態を初期化する。
/// @param[in,out] ctx Undo スタックを持つコンテキスト。
void FinishDataAssetUndo(EditorContext& ctx);

} // namespace fbzz::editor::inspector_asset
