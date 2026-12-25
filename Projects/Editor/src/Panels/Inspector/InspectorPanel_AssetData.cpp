/// @file    InspectorPanel_AssetData.cpp
/// @brief   .fzdata アセット用 Inspector の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InspectorAssetDataSave.hpp"
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include "InspectorCommon.hpp"
#include "../../Material/MaterialAuthoringEditing.hpp"
#include <optional>
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <Editor/Panels/Inspector/InspectorPanel.hpp>
#include <Editor/Panels/Animation/AnimationGraphInspector.hpp>
#include <Editor/Panels/Animation/AnimationMaskPreview.hpp>
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Panels/Preview/CurveAssetPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/Settings/ImportSettingsSchema.hpp>
#include <Editor/Animation/AnimatorMaskAudit.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Authoring/FluidInspector.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Material/MaterialInspectorWidgets.hpp>
#include <Editor/VFX/ParticleMaterialInspector.hpp>
#include <Editor/Inspector/Widgets/PostProcessInspectorWidgets.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/VFX/VfxAssetSummary.hpp>
#include <Editor/Inspector/ImGuiReflector.hpp>
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Audio/Synthesis/Synth.hpp>
#include <Engine/Application.hpp>
#include <Engine/Asset/Data/DataAsset.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Editor/Script/Managed/ManagedDataAssetEditor.hpp>
#include <Editor/UI/Localization.hpp>
#include <Tools/TerrainPaintLibrary.hpp>
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveAsset.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialAsset.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldFile.hpp>
#include <Engine/Asset/RenderSettings/PostProcessProfile.hpp>
#include <Engine/Asset/Audio/SynthAsset.hpp>
#include <Engine/Asset/Terrain/TerrainAsset.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor {

using inspector_asset::DataAssetFrame;
using inspector_asset::DataAssetState;
using inspector_asset::FinishDataAssetUndo;
using inspector_asset::PushDataAssetCommand;
using inspector_asset::SaveDataAsset;
using inspector_asset::SynchronizeDataAssetProject;

void InspectorPanel::DrawDataAssetInspector(EditorContext& ctx, const std::string& absPath)
{
    if (DrawManagedDataAssetInspector(ctx, absPath)) {
        return;
    }
    // DataAsset (純共有 ScriptableObject)
    SynchronizeDataAssetProject(ctx);
    const std::string relPath = NormalizeAssetPath(absPath);
    asset::DataAsset* data = asset::DataAssetRegistry::Resolve(relPath);
    if (!data) {
        widgets::NoteText(LOCT("Failed to load .fzdata (type not registered, or parse failure)"), {1.0f, 0.3f, 0.3f, 1.0f});
        return;
    }

    const std::string savePath = asset::AssetManager::ResolveAssetPath(relPath);
    auto& dataAssetState = DataAssetState();
    auto& fzdataUndo = dataAssetState.undo;
    const int fzdataDrawFrame = DataAssetFrame();
    // 別アセットを描く前に旧操作を確定し、選択間で before/after を混ぜない。
    if (fzdataUndo.path != savePath || fzdataUndo.lastDrawFrame < fzdataDrawFrame - 1) {
        FinishDataAssetUndo(ctx);
    }
    if (auto it = dataAssetState.pending.find(savePath); it != dataAssetState.pending.end()) {
        it->second.lastDrawFrame = fzdataDrawFrame;
    }

    ImGui::TextDisabled(LOCT("Type: %s"), data->GetTypeName());
    ImGui::Separator();

    // 編集前の状態を控える。DataAsset は多態基底で値コピーできないため、.mat のような
    // 構造体まるごとのコピーでなく TOML 直列化を控えに使う。どのウィジェットが掴まれるかは
    // 描画前には分からないため毎フレーム取るが、選択中の 1 アセットに対する文字列 1 本ぶんで済む。
    const bool canRecordFzDataUndo = CanRecordEditorUndo(ctx);
    const std::string fzdataBeforeDraw = canRecordFzDataUndo
        ? asset::DataAssetRegistry::Snapshot(relPath)
        : std::string{};
    const ImGuiID fzdataActiveBefore = ImGui::GetActiveID();

    // 各オーバーライドのパラメーターは共通リフレクタで描く。Reflect() が既にレンジと
    // カラーヒントを持ち、ImGuiReflector がそれをプロパティ行・カラーピッカー・ファイル
    // スロットへ翻訳するため、効果ごとの専用 UI が要らず効果の追加は Engine 側だけで閉じる。
    ImGuiReflector reflector;
    reflector.m_projectRoot = ctx.projectRoot;

    bool editedByCustomUi = false;
    if (auto* profile = asset::TryAsExactDataAsset<asset::PostProcessProfile>(data)) {
        // PostProcessProfile だけは専用 UI を使う。中身は「効果のリスト」で、追加・削除・
        // 並べ替え・一時無効化という配列固有の操作は汎用のフィールド列挙では表現できない。
        // 編集対象は Registry の共有実体そのものなので、変更は全参照へ即反映される。
        // レンダー設定を渡すと「このパイプラインでは効かない」効果に警告が出る。
        const PostProcessInspectorResult inspectorResult =
            DrawVolumeOverrideListInspector(*profile, reflector,
                                            &ctx.projectSettings.render);
        editedByCustomUi = inspectorResult.changed;
    } else {
        // Inspector の共通リフレクタでフィールドを描画する (スクリプトと同じ UI)。
        data->Reflect(reflector);
    }

    // 自動保存: 値が編集され、操作 (ドラッグ/入力) が終わった瞬間にディスクへ書き戻す
    // (ScriptableObject 的な「いじったら保存されている」体験)。連続ドラッグ中の大量書き込みを
    // 避けるため、アクティブ操作が無くなったフレームでだけ保存する。
    const bool editedThisFrame =
        (GImGui && GImGui->ActiveIdHasBeenEditedThisFrame) || reflector.m_changed || editedByCustomUi;
    if (editedThisFrame) {
        QueueDataAssetSave(savePath);
    }

    // Undo 記録
    // .fzdata は自動保存でディスクへ即書き戻すため、Undo が無いと値を壊しても戻せない。
    // 記録の粒度は .mat と同じ「ウィジェットを掴んでから離すまで = 1 操作」。
    // フレーム単位で積むとドラッグ 1 回が数十件の中間値で履歴を埋めてしまう。
    const ImGuiID fzdataActiveAfter = ImGui::GetActiveID();
    // 型付き snapshot が作れない編集中も、別形式/Scene 選択や非Undo区間をまたいで操作を結合しない。
    if (!canRecordFzDataUndo) {
        fzdataUndo = {};
    }
    fzdataUndo.path = savePath;
    fzdataUndo.lastDrawFrame = fzdataDrawFrame;

    auto pushFzDataCommand = [&ctx, &savePath](const std::string& before,
                                            const std::string& after) {
        PushDataAssetCommand(ctx, savePath, before, after);
    };

    if (!canRecordFzDataUndo) {
        fzdataUndo.active = false;
    } else {
        if (!fzdataUndo.active) {
            if (fzdataActiveAfter != 0 && fzdataActiveAfter != fzdataActiveBefore) {
                fzdataUndo.path     = savePath;
                fzdataUndo.before   = fzdataBeforeDraw;
                fzdataUndo.activeId = fzdataActiveAfter;
                fzdataUndo.active   = true;
                fzdataUndo.changed  = editedThisFrame;
            } else if (editedThisFrame) {
                // 掴まずに 1 フレームで確定した編集 (オーバーライドの追加・削除など)。
                // 掴み→離しの経路に乗らないので、その場で 1 操作として積む。
                pushFzDataCommand(fzdataBeforeDraw,
                                  asset::DataAssetRegistry::Snapshot(relPath));
            }
        } else if (fzdataActiveAfter == fzdataUndo.activeId) {
            // ドラッグ継続中
            fzdataUndo.changed |= editedThisFrame;
        } else {
            // 離したフレーム。ボタンは「離した瞬間」に効くので、この 1 回ぶんも拾う。
            fzdataUndo.changed |= editedThisFrame;
            if (fzdataUndo.changed)
                pushFzDataCommand(fzdataUndo.before,
                                  asset::DataAssetRegistry::Snapshot(relPath));
            fzdataUndo.active  = false;
            fzdataUndo.changed = false;
            // 離した直後に別ウィジェットを掴んでいたら、そこから記録し直す。
            if (fzdataActiveAfter != 0) {
                fzdataUndo.path     = savePath;
                fzdataUndo.before   = asset::DataAssetRegistry::Snapshot(relPath);
                fzdataUndo.activeId = fzdataActiveAfter;
                fzdataUndo.active   = true;
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    // 保険の手動保存 (自動保存があるので通常は不要)。
    if (ImGui::Button(LOC("Save .fzdata"))) {
        (void)SaveDataAsset(savePath);
    }
    ImGui::SameLine();
    if (dataAssetState.saveFailures.contains(savePath)) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "%s", LOCT("Could not save .fzdata"));
    } else
        ImGui::TextDisabled(AssetDirtyRegistry::IsDirty(savePath)
                            ? LOCT("Saving on release...") : LOCT("Auto-saved"));
}

} // namespace fbzz::editor
