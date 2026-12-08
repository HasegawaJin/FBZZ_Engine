/// @file    InspectorAvatarMaskEditor.hpp
/// @brief   .mask (Avatar Mask) Inspector の編集セッション。ルール操作・UI セクション・Undo 記録をまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <imgui.h>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor {

struct EditorContext;

namespace inspector_mask {

/// @brief マスクルールの 1 ボーン分の見え方。
enum class MaskRuleState { Inherit, Include, Exclude, Mixed };

/// @brief Left / Right などの左右表記を入れ替えたボーンパスを返す。
/// @param[in] path 元のボーンパス。
/// @return 左右を反転したパス。左右表記が無ければ path と同じ。
[[nodiscard]] std::string MirrorBonePath(std::string path);

/// @brief 骨格の元ファイルの更新時刻とサイズから、変更検知用の署名文字列を作る。
/// @param[in] sourcePath .mask の skeletonSourcePath。空・解決不能・読めないときは空文字列を返す。
/// @return "更新時刻:サイズ" 形式の署名。
[[nodiscard]] std::string BuildSourceSignature(const std::string& sourcePath);

/// @brief ステータスボタンを押したときの次の状態 (Inherit → Include → Exclude → Inherit)。
/// @param[in] state 現在の状態。Mixed は Include へ進む。
[[nodiscard]] MaskRuleState CycleRuleState(MaskRuleState state);

/// @brief 1 フレーム分の .mask Inspector 編集セッション。
/// @note コンストラクターが描画前の値と操作中ウィジェットを記録し、DrawApplyBar が 1 回の操作を 1 件の Undo にまとめる。
class AvatarMaskEditor {
public:
    /// @param[in,out] ctx      エディター文脈。
    /// @param[in,out] state    draft と UI 状態。draft は事前に読み込み済みであること。
    /// @param[in]     absPath  .mask の絶対パス。
    /// @param[in]     reloaded このフレームで draft を読み直したか (Undo 追跡を捨てる)。
    AvatarMaskEditor(EditorContext& ctx, AvatarMaskInspectorState& state, const std::string& absPath, bool reloaded);

    /// @brief Default Include の切り替えを描く。
    void DrawDefaultInclude();
    /// @brief 骨格の元ファイル欄と、元ファイル変更の警告を描く。
    void DrawSkeletonSource();
    /// @brief Humanoid プリセットのボタン列を描く。
    void DrawPresetButtons();
    /// @brief 保存済みプリセットの読み込み欄を描く。
    void DrawSavedPresets();
    /// @brief 身体部位ごとの追加 / 除外ボタンを描く。
    void DrawBodyParts();
    /// @brief Mirror / All Include / All Exclude を描く。
    void DrawQuickActions();
    /// @brief ドロップゾーンとボーン階層ツリーを描く。
    void DrawHierarchy();
    /// @brief エントリ表 (Advanced Rules) を描く。
    void DrawAdvancedRules();
    /// @brief Undo の確定、Dirty 登録、Apply / Revert ボタンを描く。
    void DrawApplyBar();

private:
    /// @name ルール操作 (InspectorAvatarMaskRules.cpp)
    /// @{
    [[nodiscard]] asset::AvatarMaskEntry* FindEntry(std::string_view path);
    [[nodiscard]] int FindEntryIndex(std::string_view path) const;
    [[nodiscard]] MaskRuleState RuleState(std::string_view path);
    void SetRule(std::string path, MaskRuleState state, float weight = 1.0f);
    [[nodiscard]] std::string NodePath(int nodeIndex) const;
    void SetNodeRule(int nodeIndex, MaskRuleState state);
    void ClearBranchEntries(int nodeIndex);
    void ApplyBranchRule(int nodeIndex, MaskRuleState state);
    void AddNameRule(const std::string& name);
    void AddBodyPartRules(asset::HumanoidBodyPart part);
    void ReplaceWithPreset(const char* preset);
    void MirrorMask();
    /// @brief 保存前に重複ルールを正規化し、元ファイルの署名を取り直す。
    void PrepareForSave();
    /// @}

    /// @name 階層ツリー (InspectorAvatarMaskHierarchy.cpp)
    /// @{
    struct BranchWeightFlags {
        bool hasIncluded = false; ///< 枝のどこかに weight が効いているノードがあるか。
        bool hasExcluded = false; ///< 枝のどこかに weight が効いていないノードがあるか。
    };
    void DrawDropZone(const char* label, MaskRuleState state);
    void CollectNodes(int nodeIndex, std::vector<bool>& visited);
    [[nodiscard]] bool IsNodeVisible(int nodeIndex);
    [[nodiscard]] BranchWeightFlags CollectBranchWeights(int nodeIndex);
    [[nodiscard]] MaskRuleState DisplayState(int nodeIndex);
    void NextRule(MaskRuleState state, int nodeIndex);
    void DrawNode(int nodeIndex, int depth);
    void DrawHierarchyWarnings();
    /// @}

    /// @name Undo (InspectorAvatarMaskUndo.cpp)
    /// @{
    void PushUndoCommand(const asset::AvatarMaskAsset& before, const asset::AvatarMaskAsset& after);
    void RecordUndo();
    /// @}

    EditorContext& m_ctx; ///< エディター文脈。
    AvatarMaskInspectorState& m_state; ///< draft と UI 状態。
    const std::string& m_absPath; ///< .mask の絶対パス。
    asset::AvatarMaskAsset& m_mask; ///< 編集中のマスク。
    const asset::Skeleton* m_skeleton = nullptr; ///< skeletonSourcePath から読んだ骨格。読めなければ null。
    std::string m_currentSourceSignature; ///< 元ファイルの現在の署名。
    bool m_sourceSignatureMissing = false; ///< マスクに保存済みの署名が無いか。
    bool m_sourceChanged = false; ///< 元ファイルが保存時から変わったか。
    bool m_dirty = false; ///< このフレームで値が変わったか。
    bool m_canRecordUndo = false; ///< Undo を記録できる状態か。
    asset::AvatarMaskAsset m_before; ///< このフレームの描画前の値。
    ImGuiID m_activeBefore = 0; ///< 描画前に操作中だったウィジェット ID。
    std::string m_searchText; ///< 階層の検索語 (小文字)。
    std::vector<int> m_flatNodes; ///< 階層を深さ優先で並べたノード番号。範囲選択の順序になる。
    std::vector<BranchWeightFlags> m_branchWeights; ///< 枝ごとの weight 集計のキャッシュ。
    std::vector<bool> m_branchWeightCached; ///< m_branchWeights のうち計算済みの要素。
};

} // namespace inspector_mask
} // namespace fbzz::editor
