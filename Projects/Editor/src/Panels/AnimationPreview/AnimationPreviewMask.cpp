/// @file    AnimationPreviewMask.cpp
/// @brief   Avatar Mask のウェイトをメッシュ色で見せる専用プレビュー。
/// @author  Hasegawa Jin
/// @date    2026-09-16

/// @note 通常の Animation Preview と GPU・カメラは共有するが、「対象は .mask とその骨格 FBX」
/// @note 「再生しない」「色は Weight」と入口も出口も別物。同じファイルに置くと、
/// @note どちらの都合で書かれた分岐かが読めなくなるため分ける。
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include "AnimationPreviewInternal.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

using namespace fbzz::editor::animpreview;

void SetAnimationMaskPreviewSelection(EditorContext& ctx, std::string_view nodePath)
{
    auto& pv = *ctx.animationPreview;
    pv.maskPreview.selectedNodePath = std::string(nodePath);
    pv.maskPreview.pendingSelectionPath = pv.maskPreview.selectedNodePath;
}

bool ConsumeAnimationMaskPreviewSelection(EditorContext& ctx, std::string& nodePath)
{
    auto& pv = *ctx.animationPreview;
    if (pv.maskPreview.pendingSelectionPath.empty()) {
        return false;
    }
    nodePath = std::move(pv.maskPreview.pendingSelectionPath);
    return true;
}

void ClearAnimationMaskPreviewSelection(EditorContext& ctx)
{
    auto& pv = *ctx.animationPreview;
    pv.maskPreview.selectedNodePath.clear();
    pv.maskPreview.pendingSelectionPath.clear();
}

bool DrawAnimationMaskPreviewWidget(EditorContext& ctx,
                                    std::string_view modelPath,
                                    std::string_view maskPath,
                                    float previewHeight,
                                    const asset::AvatarMaskAsset* maskOverride)
{
    auto& pv = *ctx.animationPreview;
    if (modelPath.empty() || maskPath.empty()) {
        return false;
    }

    PreviewTarget target;
    if (!ResolvePathTarget(pv, std::string(modelPath), target)) {
        return false;
    }
    target.modelPath = NormalizeAssetPath(std::string(modelPath));
    target.label = util::path_util::GetFilename(target.modelPath);

    const std::string normalizedMaskPath = NormalizeAssetPath(std::string(maskPath));
    const bool targetChanged = pv.maskPreview.modelPath != target.modelPath
        || pv.maskPreview.maskPath != normalizedMaskPath || pv.state.target.modelPath != target.modelPath;
    if (targetChanged &&
        pv.maskPreview.pendingSelectionPath.empty()) {
        ClearAnimationMaskPreviewSelection(ctx);
    }
    pv.maskPreview.active = true;
    pv.maskPreview.modelPath = target.modelPath;
    pv.maskPreview.maskPath = normalizedMaskPath;
    if (maskOverride) {
        pv.maskPreview.mask = *maskOverride;
        pv.maskPreview.loaded = true;
    } else {
        pv.maskPreview.mask = asset::AvatarMaskAsset{};
        const std::string resolvedMask =
            asset::AssetManager::ResolveAssetPath(pv.maskPreview.maskPath);
        pv.maskPreview.loaded = asset::LoadAvatarMaskAsset(
            resolvedMask.empty() ? pv.maskPreview.maskPath : resolvedMask, pv.maskPreview.mask);
    }

    pv.state.target = target;
    pv.state.origin = TargetOrigin::Manual;
    pv.state.time = 0.0f;
    pv.state.playing = false;
    if (targetChanged) {
        pv.state.needsFraming = true;
    }
    const bool previousShowMesh = pv.state.showMesh;
    const bool previousShowBones = pv.state.showBones;
    pv.state.showMesh = true;
    pv.state.showBones = true;
    const bool result = DrawAnimationPreviewWidget(ctx, previewHeight);
    pv.state.showMesh = previousShowMesh;
    pv.state.showBones = previousShowBones;
    pv.maskPreview.active = false;
    pv.maskPreview.loaded = false;
    return result;
}

void RequestAnimationMaskPreview(EditorContext& ctx, std::string_view maskPath, std::string_view modelPath)
{
    auto& pv = *ctx.animationPreview;
    if (maskPath.empty()) {
        return;
    }
    pv.maskPreviewRequest.maskPath = std::string(maskPath);
    pv.maskPreviewRequest.modelPath = std::string(modelPath);
    pv.maskPreviewRequest.pending = true;
}

void DrawAnimationMaskPreviewPanelContent(EditorContext& ctx)
{
    auto& pv = *ctx.animationPreview;
    auto& modelPath = pv.panelModelPath;
    auto& maskPath = pv.panelMaskPath;
    auto& lastSelectedAsset = pv.panelLastSelectedAsset;

    // 外部からの指定は選択追従より強い。押した本人が「今これを見たい」と言っている。
    if (pv.maskPreviewRequest.pending) {
        pv.maskPreviewRequest.pending = false;
        maskPath = NormalizeAssetPath(pv.maskPreviewRequest.maskPath);
        lastSelectedAsset = maskPath;
        if (!pv.maskPreviewRequest.modelPath.empty()) {
            modelPath = NormalizeAssetPath(pv.maskPreviewRequest.modelPath);
        } else {
            asset::AvatarMaskAsset requested;
            const std::string resolved = asset::AssetManager::ResolveAssetPath(maskPath);
            if (asset::LoadAvatarMaskAsset(resolved.empty() ? maskPath : resolved, requested) &&
                !requested.skeletonSourcePath.empty()) {
                modelPath = requested.skeletonSourcePath;
            }
        }
        ClearAnimationMaskPreviewSelection(ctx);
    }

    const std::string selected = NormalizeAssetPath(ctx.selectedAssetPath);
    const std::string selectedExt = util::StringUtils::ToLower(
        util::path_util::GetExtension(selected));
    if (selected != lastSelectedAsset) {
        lastSelectedAsset = selected;
        if (asset::IsModelSourcePath(selectedExt) || selectedExt == asset::FZASSET_EXTENSION || asset::ClassifyAssetExtension(selectedExt) == asset::AssetKind::GenericAsset) {
            modelPath = selected;
        } else if (asset::ClassifyAssetExtension(selectedExt) == asset::AssetKind::AvatarMask || asset::ClassifyAssetExtension(selectedExt) == asset::AssetKind::AvatarMaskPreset) {
            maskPath = selected;
            asset::AvatarMaskAsset selectedMask;
            const std::string resolved = asset::AssetManager::ResolveAssetPath(selected);
            if (asset::LoadAvatarMaskAsset(
                    resolved.empty() ? selected : resolved, selectedMask)) {
                if (!selectedMask.skeletonSourcePath.empty()) {
                    modelPath = selectedMask.skeletonSourcePath;
                }
            }
        }
    }

    ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "%s", LOCT("Animation Mask Preview"));
    // スキンメッシュは「そのメッシュのノード」ではなく「頂点を動かすボーン」で色が決まる。
    // メッシュノードで引くと、マスク対象がアーマチュアの外にあるため常に 0 になっていた。
    ImGui::TextDisabled("%s", LOCT("Skinned mesh is colored by the mask weight of the bones that skin it."));
    widgets::AssetPathField("Model", modelPath, ".fbx,.fzasset,.asset,.obj,.gltf,.glb", ctx.projectRoot);
    widgets::AssetPathField("Mask", maskPath, ".mask,.maskpreset", ctx.projectRoot);

    // ウェイトの読み方を色見本で示す。数値を出すより «赤 = 効かない» が一目で通る。
    const struct {
        float weight;
        const char* label;
    } legend[] = {
        {0.0f, "0.0 Excluded"}, {0.5f, "0.5 Blended"}, {1.0f, "1.0 Included"}};
    for (int i = 0; i < 3; ++i) {
        if (i > 0) {
            ImGui::SameLine(0.0f, 14.0f);
        }
        ImGui::TextColored(MaskWeightColor(legend[i].weight), "%s", legend[i].label);
    }

    const float previewHeight =
        (std::max)(ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 3.0f,
                   160.0f);
    if (!DrawAnimationMaskPreviewWidget(ctx, modelPath, maskPath, previewHeight)) {
        ImGui::TextDisabled(LOCT("Specify a model and a .mask."));
    }
}

void RegisterAnimationMaskPreviewOperators(OperatorRegistry& registry)
{
    for (const std::string_view action : {"inspect", "open", "configure"}) {
        EditorOperator op;
        op.id = "animation.mask.preview." + std::string(action);
        op.label = op.id;
        op.category = "Animation Preview";
        op.kind = action == "inspect" ? OpKind::Query : OpKind::Action;
        op.desc = "Specifies the model, mask, bone selection and camera of the Avatar Mask preview. Angles are in radians.";
        if (action == "open") {
            op.params = {
                {"mask", OpParamType::String, "Avatar Mask asset path", true, {}},
                {"model", OpParamType::String, "Skeleton model override", false, {}}
            };
        } else if (action == "configure") {
            op.params = {
                {"nodePath", OpParamType::String, "Selected bone path", false, {}},
                {"yaw", OpParamType::Float, "Camera yaw", false, {}},
                {"pitch", OpParamType::Float, "Camera pitch", false, {}},
                {"distance", OpParamType::Float, "Camera distance", false, {}}
            };
        }
        op.exec = [action](OpContext& context, const OpArgs& args) {
            auto& pv = *context.ctx.animationPreview;
            if (action == "open") {
                const auto path = NormalizeAssetPath(args.GetString("mask"));
                const auto extension = util::StringUtils::ToLower(util::path_util::GetExtension(path));
                if (asset::ClassifyAssetExtension(extension) != asset::AssetKind::AvatarMask && asset::ClassifyAssetExtension(extension) != asset::AssetKind::AvatarMaskPreset) {
                    return OpResult::Err("BAD_ARG", "mask");
                }
                asset::AvatarMaskAsset mask;
                const auto resolved = asset::AssetManager::ResolveAssetPath(path);
                if (!asset::LoadAvatarMaskAsset(resolved.empty() ? path : resolved, mask)) {
                    return OpResult::Err("MASK_NOT_FOUND", path);
                }
                const auto model = NormalizeAssetPath(args.GetString("model", mask.skeletonSourcePath));
                PreviewTarget target;
                if (model.empty() || !ResolvePathTarget(pv, model, target)) {
                    return OpResult::Err("MODEL_NOT_FOUND", model);
                }
                pv.panelModelPath = model;
                pv.panelMaskPath = path;
                pv.panelLastSelectedAsset = NormalizeAssetPath(context.ctx.selectedAssetPath);
                pv.maskPreviewRequest.pending = false;
                ClearAnimationMaskPreviewSelection(context.ctx);
                pv.maskPreview.modelPath = model;
                pv.maskPreview.maskPath = path;
                target.modelPath = model;
                target.label = util::path_util::GetFilename(model);
                pv.state.target = std::move(target);
                pv.state.origin = TargetOrigin::Manual;
                pv.state.time = 0.0f;
                pv.state.playing = false;
                pv.state.needsFraming = true;
            } else if (action == "configure") {
                const float yaw = args.GetFloat("yaw", pv.state.yaw);
                const float pitch = args.GetFloat("pitch", pv.state.pitch);
                const float distance = args.GetFloat("distance", pv.state.distance);
                if (!std::isfinite(yaw) || !(pitch >= -1.35f && pitch <= 1.35f)
                    || !(distance >= 0.01f && distance <= 86400.0f)) {
                    return OpResult::Err("BAD_ARG", "yaw/pitch/distance");
                }
                pv.state.yaw = yaw;
                pv.state.pitch = pitch;
                pv.state.distance = distance;
                if (args.Has("distance")) {
                    pv.state.needsFraming = false;
                }
                if (args.Has("nodePath")) {
                    SetAnimationMaskPreviewSelection(context.ctx, args.GetString("nodePath"));
                }
            }
            auto data = OpData::MakeObject();
            data.Set("mask", pv.panelMaskPath);
            data.Set("model", pv.panelModelPath);
            data.Set("nodePath", pv.maskPreview.selectedNodePath);
            data.Set("yaw", pv.state.yaw);
            data.Set("pitch", pv.state.pitch);
            data.Set("distance", pv.state.distance);
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
