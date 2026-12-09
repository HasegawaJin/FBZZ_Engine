/// @file    MaterialAuthoringEditing.hpp
/// @brief   Editor の編集下書きは、反映と保存の直前に生きているアセット・スロットを引き直す。
/// @author  Hasegawa Jin
/// @date    2026-10-13
#pragma once
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Core/Logger/Logger.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <optional>
#include <string>
#include <utility>

namespace fbzz::editor::material_edit_detail {
using CommitResult = asset::detail::MaterialAuthoringCommitResult;

/// @brief マテリアルアセットの編集を始める。
/// @param[in] handle 編集するマテリアルアセット。
/// @return 編集の下書き。アセットが解決できなければ nullopt。
[[nodiscard]] inline std::optional<asset::MaterialAsset::AuthoringEdit> BeginAssetEdit(
    asset::AssetHandle<asset::MaterialAsset> handle)
{
    if (auto* source = asset::AssetManager::Get<asset::MaterialAsset>(handle)) {
        return source->BeginAuthoringEdit();
    }
    return std::nullopt;
}

/// @brief マテリアルアセットの編集を確定する。
/// @param[in] handle 確定先のマテリアルアセット。
/// @param[in,out] edit 確定する編集。
/// @return 確定結果。アセットが解決できなければ CONFLICT。
/// @note 引き直した直後の生きている所有者だけを借りる。呼び出し側の通知や保存は、実際の確定結果に従って行う。
[[nodiscard]] inline CommitResult FinishAssetEdit(asset::AssetHandle<asset::MaterialAsset> handle,
    asset::MaterialAsset::AuthoringEdit& edit)
{
    const auto result = [&] {
        if (auto* live = asset::AssetManager::Get<asset::MaterialAsset>(handle)) {
            return edit.Commit(*live);
        }
        edit.Cancel();
        return CommitResult::CONFLICT;
    }();
    if (result == CommitResult::CONFLICT)
        FBZZ_LOG_WARN("Material authoring edit conflict; refreshing the Inspector on the next draw");
    return result;
}

/// @brief マテリアルアセットの現在の内容をファイルへ保存する。
/// @param[in] path 保存先のパス。
/// @param[in] handle 保存するマテリアルアセット。
/// @return 保存できたら true。
/// @note 変更できない値の写しを渡すため、ファイル入出力や呼び出し側のコールバックの間も寿命が保たれる。保存済みの生のアセットは、その境界を越えない。
[[nodiscard]] inline bool SaveAssetSnapshot(const std::string& path, asset::AssetHandle<asset::MaterialAsset> handle)
{
    const auto snapshot = asset::ReadMaterialAuthoring(handle);
    return snapshot && asset::SaveMaterialAssetToFile(path, snapshot->Data());
}

/// @brief マテリアルアセットの編集内容を、渡した値で丸ごと置き換える。
/// @param[in] handle 置き換え先のマテリアルアセット。
/// @param[in] values 置き換える編集内容。
/// @return 置き換えられたら true。アセットが解決できなければ false。
/// @note Undo は完全な値の写しを復元する。生きている所有者を直接触るのはこの関数の中だけで、通知や保存のコールバックの前にスコープを抜ける。
[[nodiscard]] inline bool ReplaceAssetAuthoring(asset::AssetHandle<asset::MaterialAsset> handle,
    const asset::MaterialAssetAuthoring& values)
{
    auto* live = asset::AssetManager::Get<asset::MaterialAsset>(handle);
    if (!live) {
        return false;
    }
    live->ReplaceAuthoring(values);
    return true;
}

/// @brief マテリアルスロットを指す対象。
/// @note シーンの寿命・GUID・スロット番号・所有者の同一性を控え、コールバックの編集が作り直された所有者を指さないようにする。
class SlotTarget final {
public:
    /// @brief 所有オブジェクトとスロット番号から、現在のシーンを対象にして作る。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] owner 所有オブジェクト。
    /// @param[in] slot マテリアルスロットの番号。
    SlotTarget(EditorContext& context, const scene::GameObject& owner, size_t slot)
        : SlotTarget(context, context.activeScene,
            context.activeScene ? context.activeScene->GetRenderSceneGeneration() : 0, owner.instanceId, slot) {}
    /// @brief シーンと世代を明示して作る。作成時の編集用スナップショットを控える。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] scene 対象シーン。
    /// @param[in] generation 記録時のシーン世代。
    /// @param[in] ownerId 所有オブジェクトの GUID。
    /// @param[in] slot マテリアルスロットの番号。
    SlotTarget(EditorContext& context, scene::Scene* scene, uint64_t generation, std::string ownerId, size_t slot)
        : m_context(context), m_scene(scene), m_sceneGeneration(generation), m_ownerId(std::move(ownerId)), m_slot(slot)
    {
        if (auto* live = ResolveWithoutIdentity()) {
            m_owner = live->ReadAuthoring();
        }
    }
    /// @brief 作成時と同じ所有者のスロットを探す。
    /// @return スロット。シーンが変わった、所有者が作り直された、スロットが無いなら nullptr。
    [[nodiscard]] scene::MaterialSlot* Resolve() const
    {
        auto* live = ResolveWithoutIdentity();
        const auto current = live ? live->ReadAuthoring() : scene::MaterialSlot::AuthoringSnapshotPtr{};
        return m_owner && current && m_owner->OwnerToken() == current->OwnerToken() ? live : nullptr;
    }
    /// @brief 編集を確定する。対象が変わっていれば取り消す。
    /// @param[in,out] edit 確定する編集。
    /// @return 確定できたら成功、対象が変わっていれば CONFLICT。
    [[nodiscard]] CommitResult Finish(scene::MaterialSlot::AuthoringEdit& edit) const
    {
        const auto result = [&] {
            if (auto* live = Resolve()) {
                return edit.Commit(*live);
            }
            edit.Cancel();
            return CommitResult::CONFLICT;
        }();
        if (result == CommitResult::CONFLICT)
            FBZZ_LOG_WARN("Material slot edit conflict; refreshing the Inspector on the next draw");
        return result;
    }
private:
    /// @brief 所有者の同一性を確かめずにスロットを探す。
    /// @return スロット。シーンやその世代が違う、所有者やスロットが無いなら nullptr。
    scene::MaterialSlot* ResolveWithoutIdentity() const
    {
        if (!m_scene || m_context.activeScene != m_scene
            || m_context.activeScene->GetRenderSceneGeneration() != m_sceneGeneration) {
            return nullptr;
        }
        auto* owner = m_context.activeScene->FindByGuid(m_ownerId);
        auto* materials = owner ? owner->GetComponent<scene::MaterialComponent>() : nullptr;
        return materials && m_slot < materials->SlotCount() ? &materials->RawSlotAt(m_slot) : nullptr;
    }
    EditorContext& m_context; ///< 操作対象のエディターコンテキスト。
    scene::Scene* m_scene = nullptr; ///< 対象シーン。
    uint64_t m_sceneGeneration = 0; ///< 記録時のシーン世代。
    std::string m_ownerId; ///< 所有オブジェクトの GUID。
    size_t m_slot = 0; ///< マテリアルスロットの番号。
    scene::MaterialSlot::AuthoringSnapshotPtr m_owner; ///< 対象スロットの編集用スナップショット。
};

/// @brief スロットのマテリアル参照を、パスを指定して割り当てる。
/// @param[in] target 割り当て先のスロット。
/// @param[in] path 割り当てるマテリアルのパス。
/// @return 確定結果。対象が変わっていれば CONFLICT。
/// @note 同じパスの再指定でも参照を引き直す。内部のキャッシュを無効にするたびに、現在のスロットの所有者を取り直す。
[[nodiscard]] inline CommitResult AssignSlotReference(const SlotTarget& target, const std::string& path)
{
    auto* live = target.Resolve();
    if (!live) {
        return CommitResult::CONFLICT;
    }
    auto edit = live->BeginAuthoringEdit();
    edit.Draft().materialPath = path;
    edit.Draft().materialAsset = {};
    const auto result = target.Finish(edit);
    if (result != CommitResult::CONFLICT)
        if (auto* current = target.Resolve()) {
            current->InvalidateResolvedMaterialReference();
        }
    return result;
}

/// @brief スロットのマテリアルパスの編集を確定し、参照を引き直す。
/// @param[in] target 確定先のスロット。
/// @param[in,out] edit 確定する編集。
/// @param[in] fieldAccepted 入力欄が値を受け付けたか。
/// @return 確定結果。対象が変わっていれば CONFLICT。
/// @note 受け付けた入力が同じパスでも、解決済みと内部のキャッシュは捨てる。呼び出し側へ dirty の印を求めるのは、編集内容が実際に反映されたときだけ。
[[nodiscard]] inline CommitResult FinishSlotPathEdit(const SlotTarget& target,
    scene::MaterialSlot::AuthoringEdit& edit, bool fieldAccepted)
{
    if (fieldAccepted) {
        edit.Draft().materialAsset = {};
    }
    const auto result = target.Finish(edit);
    if (result == CommitResult::CONFLICT || (result == CommitResult::UNCHANGED && !fieldAccepted)) {
        return result;
    }
    if (auto* current = target.Resolve()) {
        current->InvalidateResolvedMaterialReference();
    }
    if (auto* current = target.Resolve()) {
        auto referenceEdit = current->BeginAuthoringEdit();
        const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(referenceEdit.Draft().materialPath);
        referenceEdit.Draft().materialAsset = handle;
        const auto referenceResult = target.Finish(referenceEdit);
        if (result == CommitResult::UNCHANGED) {
            return referenceResult;
        }
    }
    return result;
}
/// @brief マテリアルの内容が変わったので、それを使うテレインと水面へ再構築を依頼する。
/// @param[in,out] ctx 編集中のシーンを持つコンテキスト。
/// @param[in] materialPath 正規化済みのマテリアルのパス。
inline void RequestDependentRebuild(EditorContext& ctx, const std::string& materialPath)
{
    if (!ctx.activeScene) {
        return;
    }
    for (auto [terrain] : ctx.activeScene->View<scene::TerrainComponent>()) {
        for (const auto& layerMaterial : terrain.layerMaterials) {
            if (NormalizeAssetPath(layerMaterial) == materialPath) {
                terrain.RequestSplatRebuild();
                terrain.RequestMaterialRebuild();
                break;
            }
        }
    }
    for (auto [water] : ctx.activeScene->View<scene::WaterComponent>()) {
        if (NormalizeAssetPath(water.materialPath) == materialPath) {
            water.texDirty = true;
            water.foamDirty = true;
        }
    }
}

/// @brief 追跡対象が変わった (または外部で更新された) なら Undo の追跡を捨て、今の公開スナップショットを控える。
inline void BeginUndoTracking(MaterialUndoTracker& undo, asset::AssetHandle<asset::MaterialAsset> handle)
{
    const auto initialPublication = asset::ReadMaterialAuthoring(handle);
    if (undo.target != handle || (undo.expected && undo.expected != initialPublication)) {
        undo.active = false;
        undo.changed = false;
        undo.target = handle;
    }
    undo.expected = initialPublication;
}

/// @brief ウィジェットを掴んでから離すまでを 1 操作として、離した時点で Undo コマンドを積む。
/// @param[in,out] undo 追跡状態。
/// @param[in] activeBefore 描画前にアクティブだったウィジェット ID。
/// @param[in] canRecord Undo を記録できるか。
/// @param[in] conflict 外部更新と衝突したか。
/// @param[in] dirty この描画で値が変わったか。
/// @param[in] beforeDraw 描画前の内容。
/// @param[in] current 描画後の内容。
/// @param[in] push 前後の内容から Undo コマンドを積む関数。
template <typename PushCommand>
void TrackUndo(MaterialUndoTracker& undo, ImGuiID activeBefore, bool canRecord, bool conflict, bool dirty,
    const asset::MaterialAssetAuthoring& beforeDraw, const asset::MaterialAssetAuthoring& current, PushCommand&& push)
{
    const ImGuiID activeAfter = ImGui::GetActiveID();
    if (!canRecord || conflict) {
        undo.active = false;
        undo.changed = false;
    } else if (!undo.active && activeAfter != 0 && activeAfter != activeBefore) {
        undo.activeId = activeAfter;
        undo.before = beforeDraw;
        undo.active = true;
        undo.changed = dirty;
    } else if (undo.active && activeAfter == undo.activeId) {
        undo.changed |= dirty;
    } else if (undo.active && activeAfter != undo.activeId) {
        if (undo.changed) {
            push(undo.before, current);
        }
        undo.active = false;
        undo.changed = false;
    } else if (!undo.active && dirty && activeAfter == 0) {
        push(beforeDraw, current);
    }
}
} // namespace fbzz::editor::material_edit_detail
