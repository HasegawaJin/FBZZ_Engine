/// @file    AnimatorControllerBinding.cpp
/// @brief   Animator Controller アセットと AnimatorComponent の間でステートマシン定義をコピーする。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Engine/Scene/Components/Animation/AnimatorControllerBinding.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::scene {
namespace {

template<class To, class From>
To CopyControllerState(const From& source)
{
    To result;
    result.name = source.name;
    result.mode = source.mode;
    result.sourcePath = source.sourcePath;
    result.clipName = source.clipName;
    result.clipIndex = source.clipIndex;
    result.speed = source.speed;
    result.loop = source.loop;
    result.ikWeight = source.ikWeight;
    result.transitions = source.transitions;
    result.blendTree1D.paramName = source.blendTree1D.paramName;
    result.blendTree1D.dampTime = source.blendTree1D.dampTime;
    result.blendTree1D.syncNormalizedTime = source.blendTree1D.syncNormalizedTime;
    result.blendTree1D.motions = source.blendTree1D.motions;
    result.blendTree2D.paramX = source.blendTree2D.paramX;
    result.blendTree2D.paramY = source.blendTree2D.paramY;
    result.blendTree2D.type = source.blendTree2D.type;
    result.blendTree2D.dampTime = source.blendTree2D.dampTime;
    result.blendTree2D.syncNormalizedTime = source.blendTree2D.syncNormalizedTime;
    result.blendTree2D.motions = source.blendTree2D.motions;
    return result;
}
template<class To, class From>
std::vector<To> CopyControllerStates(const std::vector<From>& source)
{
    std::vector<To> result;
    result.reserve(source.size());
    for (const auto& state : source) {
        result.push_back(CopyControllerState<To>(state));
    }
    return result;
}
template<class To, class From>
std::vector<To> CopyControllerLayers(const std::vector<From>& source)
{
    std::vector<To> result;
    result.reserve(source.size());
    for (const auto& layer : source) {
        To converted;
        converted.name = layer.name;
        converted.weight = layer.weight;
        converted.mode = layer.mode;
        converted.enabled = layer.enabled;
        converted.additiveReference = layer.additiveReference;
        converted.defaultStateName = layer.defaultStateName;
        converted.anyStateTransitions = layer.anyStateTransitions;
        converted.retargetMappings = layer.retargetMappings;
        converted.mask.path = layer.mask.path;
        converted.slot.fadeInDuration = layer.slot.fadeInDuration;
        converted.slot.fadeOutDuration = layer.slot.fadeOutDuration;
        using State = typename decltype(converted.states)::value_type;
        converted.states = CopyControllerStates<State>(layer.states);
        result.push_back(std::move(converted));
    }
    return result;
}

} // namespace

void ApplyAnimatorControllerAsset(const asset::AnimatorControllerAsset& asset,
                                  AnimatorComponent& animator)
{
    // Controller の初回ロードや差し替えでは再生状態を初期化するが、Graph の保存後に
    // 同じ Controller をライブ Animator へ反映する場合は、現在のモーションを止めない。
    // loadedControllerPath は AnimatorSystem が初回ロード完了後に設定するため、
    // 「初回ロード」と「編集反映」を安全に区別できる。
    const bool preservePlayback =
        !animator.loadedControllerPath.empty() &&
        animator.loadedControllerPath == animator.controllerPath;
    const std::string previousStateName = animator.currentStateName;
    const float previousStateTime = animator.stateTime;
    const std::string previousBlendToState = animator.blendToState;
    const float previousBlendToTime = animator.blendToTime;
    const float previousBlendWeight = animator.blendWeight;
    const float previousBlendDuration = animator.blendDuration;
    const auto previousLayers = animator.layers;

    animator.defaultStateName = asset.defaultStateName;
    animator.states = CopyControllerStates<AnimationState>(asset.states);
    animator.anyStateTransitions = asset.anyStateTransitions;
    animator.parameters = asset.parameters;
    // 旧形式・手編集された Controller に残る Trigger の true も実行開始前に捨てる。
    // Trigger は SetTrigger() でのみ発火し、アセットの初期値にはしない。
    for (auto& parameter : animator.parameters) {
        if (parameter.type == ParamType::Trigger) {
            parameter.boolValue = false;
        }
    }
    animator.layers = CopyControllerLayers<AnimationLayer>(asset.layers);
    animator.baseLayerMask.path = asset.baseLayerMaskPath;
    animator.baseLayerMask.Invalidate();
    animator.currentStateName.clear();
    animator.blendToState.clear();
    animator.stateTime = 0.0f;
    animator.blendToTime = 0.0f;
    animator.blendWeight = 0.0f;
    animator.blendDuration = 0.25f;
    animator.clips.clear();
    animator.sharedClips.clear();
    animator.clipSourcePaths.clear();
    animator.clipsLoaded = false;
    // clips を捨てるとルートモーションのサンプルキャッシュが持つ clip ポインタが無効になる。
    animator.rootMotionSamples.clear();

    const auto stateExists = [](const std::vector<AnimationState>& states,
                                const std::string& name) {
        if (name.empty()) {
            return false;
        }
        return std::any_of(states.begin(), states.end(), [&](const auto& state) {
            return state.name == name;
        });
    };

    if (preservePlayback) {
        if (stateExists(animator.states, previousStateName)) {
            animator.currentStateName = previousStateName;
            animator.stateTime = previousStateTime;
            if (stateExists(animator.states, previousBlendToState)) {
                animator.blendToState = previousBlendToState;
                animator.blendToTime = previousBlendToTime;
                animator.blendWeight = previousBlendWeight;
                animator.blendDuration = previousBlendDuration;
            }
        }
    }

    // Layer の追加・名前変更だけで、既存 Layer のステート時間も巻き戻さない。
    // 初回 Controller 読込前に Script が PlayLayerState を呼んだ場合も、同名ステートが
    // Controller 側に存在するなら、その要求を復元して初回フレームから再生できる。
    for (auto& layer : animator.layers) {
        for (const auto& previousLayer : previousLayers) {
            if (previousLayer.name != layer.name) {
                continue;
            }
            if (stateExists(layer.states, previousLayer.runtime.currentStateName)) {
                layer.runtime = previousLayer.runtime;
            }
            break;
        }
    }
}

asset::AnimatorControllerAsset MakeAnimatorControllerAsset(
    const AnimatorComponent& animator)
{
    asset::AnimatorControllerAsset asset;
    asset.defaultStateName = animator.defaultStateName;
    asset.states = CopyControllerStates<asset::AnimationStateDefinition>(animator.states);
    asset.anyStateTransitions = animator.anyStateTransitions;
    asset.parameters = animator.parameters;
    asset.layers = CopyControllerLayers<asset::AnimationLayerDefinition>(animator.layers);
    asset.baseLayerMaskPath = animator.baseLayerMask.path;
    return asset;
}

} // namespace fbzz::scene
