/// @file    AnimatorClipLoading.cpp
/// @brief   Animator のクリップと AvatarMask の読み込み。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp から役割ごとに分けた。関数の中身と呼び出し順は変えていない。
#include "AnimatorSystemInternal.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Engine/Scene/Components/Animation/AnimatorControllerBinding.hpp>
#include <Core/Logger/Logger.hpp>

namespace fbzz::scene {


namespace animator_system_detail {

/// @brief 全レイヤーのステート・BlendTree・Additive 基準・外部参照が指すクリップを animator.clips へ読み込む。
/// @note clips を作り直すと clip ポインタが無効になるので、それをキーにする rootMotionSamples も捨てる。
void LoadClips(AnimatorComponent& animator)
{
    animator.boneBake = {};
    animator.clips.clear();
    animator.sharedClips.clear();
    animator.clipSourcePaths.clear();
    animator.rootMotionSamples.clear();

    std::vector<std::string> sources;
    auto addSource = [&sources](const std::string& sourcePath) {
        if (sourcePath.empty()) {
            return;
        }
        if (std::find(sources.begin(), sources.end(), sourcePath) == sources.end()) {
            sources.push_back(sourcePath);
        }
    };
    const auto addStateSources = [&addSource](const AnimationState& state) {
        addSource(state.sourcePath);
        for (const auto& motion : state.blendTree1D.motions) {
            addSource(motion.sourcePath);
        }
        for (const auto& motion : state.blendTree2D.motions) {
            addSource(motion.sourcePath);
        }
    };

    // 追加 Layer にだけ接続された Motion も集める。漏れると Layer のステートが動かない。
    for (const auto& state : animator.states) {
        addStateSources(state);
    }
    for (const auto& layer : animator.layers)
    {
        for (const auto& state : layer.states) {
            addStateSources(state);
        }
        // Additive 基準はステートから参照されないことがある。未ロードだと先頭キーへ黙って縮退する。
        addSource(layer.additiveReference.sourcePath);
    }
    // ステートから辿れない演出専用クリップ (.sequence の AnimationTrack 等)。
    for (const auto& src : animator.externalClipSources) {
        addSource(src);
    }

    for (const auto& src : sources) {
        if (src.empty()) {
            continue;
        }

        // Controller は .anim を GUID で持つので拡張子判定は解決後に行う。前だと .anim をモデルとして読んでクラッシュする。
        const std::string resolvedSource = asset::AssetManager::ResolveAssetPath(src);
        const auto hasAnimExtension = [](const std::string& path) {
            if (path.size() < 5) {
                return false;
            }
            const size_t offset = path.size() - 5;
            for (size_t i = 0; i < 5; ++i) {
                const char c = static_cast<char>(std::tolower(
                    static_cast<unsigned char>(path[offset + i])));
                constexpr char suffix[] = ".anim";
                if (c != suffix[i]) {
                    return false;
                }
            }
            return true;
        };

        // インポート済みクリップは .anim に分離され、.fzasset には含まれない。
        if (hasAnimExtension(resolvedSource)) {
            auto h = asset::AssetManager::Load<asset::AnimationClip>(src);
            if (!h.IsValid()) {
                FBZZ_LOG_WARN("AnimatorSystem: .anim source '%s' failed to load", src.c_str());
                continue;
            }
            const auto* clip = asset::AssetManager::Get<asset::AnimationClip>(h);
            if (clip) {
                animator.sharedClips.push_back({h, {}, 0});
                animator.clipSourcePaths.push_back(src);
            }
            continue;
        }

        const auto modelHandle = asset::AssetManager::Load<asset::Model>(src);
        const auto* model = asset::AssetManager::Get(modelHandle);
        if (!model) {
            FBZZ_LOG_WARN("AnimatorSystem: clip source '%s' failed to load", src.c_str());
            continue;
        }
        for (std::uint32_t ci = 0; ci < model->clips.size(); ++ci) {
            animator.sharedClips.push_back({{}, modelHandle, ci});
            animator.clipSourcePaths.push_back(src);
        }
    }
    animator.clipsLoaded = true;
    animator.clipsAttemptGeneration = asset::AssetManager::GetFlushGeneration();
}

/// @brief .mask をパスが変わったときだけ読み込む。Base Layer と各 AnimationLayer で共用する。
/// @note 毎フレーム TOML をパースすると数十体で破綻する。
/// @note 作り直しの根拠: ref.path が前回読んだ ref.loadedPath と変わったとき。空になったら読んだ結果を捨てる。
void SyncAvatarMask(AnimationMaskRef& ref)
{
    if (ref.path.empty()) {
        if (ref.loaded || ref.failed) {
            ref.loaded = false;
            ref.failed = false;
            ref.asset = asset::AvatarMaskAsset{};
            ref.loadedPath.clear();
        }
        return;
    }
    if ((ref.loaded || ref.failed) && ref.loadedPath == ref.path) {
        return;
    }

    ref.loadedPath = ref.path;
    ref.asset      = asset::AvatarMaskAsset{};
    const std::string resolved = asset::AssetManager::ResolveAssetPath(ref.path);
    ref.loaded = asset::LoadAvatarMaskAsset(resolved, ref.asset);
    ref.failed = !ref.loaded;
    if (ref.failed) {
        // 読めないマスクはレイヤーを黙らせるので ERROR で出す。
        FBZZ_LOG_ERROR("AnimatorSystem: avatar mask load failed [%s] "
                       "- layer is disabled until it loads", ref.path.c_str());
    }
}

void RefreshAnimatorAssets(AnimatorComponent& animator)
{
    if (!animator.controllerPath.empty() &&
        animator.loadedControllerPath != animator.controllerPath) {
        asset::AnimatorControllerAsset controller;
        if (asset::LoadAnimatorControllerAsset(animator.controllerPath, controller)) {
            scene::ApplyAnimatorControllerAsset(controller, animator);
        }
        animator.loadedControllerPath = animator.controllerPath;
        animator.appliedAssetGeneration = asset::AssetManager::GetAssetGeneration();
    }

    // アセットがディスクで書き換わったら派生キャッシュを捨てる。loadedControllerPath は残す (消すと保存のたびに再生が頭へ戻る)。
    if (const int assetGeneration = asset::AssetManager::GetAssetGeneration();
        animator.appliedAssetGeneration != assetGeneration) {
        animator.appliedAssetGeneration = assetGeneration;

        if (!animator.controllerPath.empty()) {
            asset::AnimatorControllerAsset controller;
            if (asset::LoadAnimatorControllerAsset(animator.controllerPath, controller)) {
                scene::ApplyAnimatorControllerAsset(controller, animator);
            }
        }
        // クリップ参照と直接読込の mask は、資産更新後に明示的に再解決する。
        animator.clipsLoaded = false;
        animator.baseLayerMask.Invalidate();
        for (auto& layer : animator.layers) {
            layer.mask.Invalidate();
        }
    }

    // 空クリップの再試行は FlushFailed() で世代が進んだときだけ。毎フレーム試すと WARN が溢れる。
    const bool needsRetry = !animator.clipsLoaded ||
        (animator.ClipCount() == 0 &&
         !animator.states.empty() &&
         asset::AssetManager::GetFlushGeneration() > animator.clipsAttemptGeneration);
    if (needsRetry) {
        LoadClips(animator);
        animator.poseStateName.clear();
    }
}

} // namespace animator_system_detail
} // namespace fbzz::scene
