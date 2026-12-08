/// @file    ScriptAnimationProxies.cpp
/// @brief   Animator / IK / MotionWarp / Sequence / SpringBone の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptAnimatorProxy.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptIKProxy.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptMotionWarpProxy.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptSequenceProxy.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptSpringBoneProxy.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/Animation/MotionWarpComponent.hpp>
#include <Engine/Scene/Components/Animation/SequencePlayerComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Reflection/References/EntityRef.hpp>
#include <limits>
#include <type_traits>
#include <string_view>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Engine/Scene/Animation/IKTargetReferences.hpp>
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;
namespace {

IKSolverComponent* SelfIK(const Script* script)
{
    return SelfComponent<IKSolverComponent>(script);
}


IKChain* FindChainByTarget(IKSolverComponent* ik, std::string_view targetName)
{
    if (!ik) {
        return nullptr;
    }
    for (IKChain& c : ik->chains)
        if (c.targetName == targetName) {
            return &c;
        }
    return nullptr;
}


MotionWarpComponent* SelfMotionWarp(const Script* script)
{
    return SelfComponent<MotionWarpComponent>(script);
}


/// @brief Player は「演出の再生窓口」であって、事前に置いておくものとは限らない。
/// @brief sequence.Bind(key, target) の 1 行で始められるよう、無ければその場で足す。
SequencePlayerComponent* EnsureSequencePlayer(GameObject* object)
{
    if (!object || !object->IsValid()) {
        return nullptr;
    }
    if (auto* player = object->GetComponent<SequencePlayerComponent>()) {
        return player;
    }
    return &object->AddComponent<SequencePlayerComponent>();
}


SequencePlayerComponent* SelfSequencePlayer(const Script* script, bool ensure)
{
    if (!script) {
        return nullptr;
    }
    // m_gameObject は protected で、friend なのは Proxy 型だけ。free function から
    // 直接は引けないため、公開されている scene プロキシ経由で取り出す。
    GameObject* object = ScriptProxyFor<ScriptSceneProxy>(script).Self();
    if (!object || !object->IsValid()) {
        return nullptr;
    }
    if (auto* player = object->GetComponent<SequencePlayerComponent>()) {
        return player;
    }
    return ensure ? EnsureSequencePlayer(object) : nullptr;
}


void BindSequenceKey(SequencePlayerComponent* player,
                     std::string_view key,
                     GameObject* target)
{
    if (!player || key.empty()) {
        return;
    }
    player->Bind(key, EntityRef{ target && target->IsValid() ? target->GetID()
                                                             : EntityID::INVALID });
}


SpringBoneChain* FindSpringChain(const Script* script, std::string_view rootBoneName)
{
    auto* spring = SelfComponent<SpringBoneComponent>(script);
    if (!spring) {
        return nullptr;
    }
    for (SpringBoneChain& chain : spring->chains)
        if (chain.rootBoneName == rootBoneName) {
            return &chain;
        }
    return nullptr;
}

} // namespace
void ScriptAnimatorProxy::SetFloat(std::string_view name, float v) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->SetFloat(name, v);
    }
}


void ScriptAnimatorProxy::SetInt(std::string_view name, int v) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->SetInt(name, v);
    }
}


void ScriptAnimatorProxy::SetBool(std::string_view name, bool v) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->SetBool(name, v);
    }
}


void ScriptAnimatorProxy::SetTrigger(std::string_view name) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->SetTrigger(name);
    }
}


bool ScriptAnimatorProxy::IsInState(std::string_view name) const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a && a->IsInState(name);
}


void ScriptAnimatorProxy::SetFloat(GameObject* go, std::string_view name, float v) const
{
    if (auto* a = ObjectComponent<AnimatorComponent>(go)) {
        a->SetFloat(name, v);
    }
}


void ScriptAnimatorProxy::SetInt(GameObject* go, std::string_view name, int v) const
{
    if (auto* a = ObjectComponent<AnimatorComponent>(go)) {
        a->SetInt(name, v);
    }
}


void ScriptAnimatorProxy::SetBool(GameObject* go, std::string_view name, bool v) const
{
    if (auto* a = ObjectComponent<AnimatorComponent>(go)) {
        a->SetBool(name, v);
    }
}


void ScriptAnimatorProxy::SetTrigger(GameObject* go, std::string_view name) const
{
    if (auto* a = ObjectComponent<AnimatorComponent>(go)) {
        a->SetTrigger(name);
    }
}


bool ScriptAnimatorProxy::IsInState(GameObject* go, std::string_view name) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a && a->IsInState(name);
}


float ScriptAnimatorProxy::GetFloat(std::string_view name) const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a ? a->GetFloat(name) : 0.0f;
}


int ScriptAnimatorProxy::GetInt(std::string_view name) const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a ? a->GetInt(name) : 0;
}


bool ScriptAnimatorProxy::GetBool(std::string_view name) const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a && a->GetBool(name);
}


float ScriptAnimatorProxy::GetNormalizedTime() const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a ? a->GetNormalizedTime() : 0.0f;
}


float ScriptAnimatorProxy::GetFloat(GameObject* go, std::string_view name) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a ? a->GetFloat(name) : 0.0f;
}


int ScriptAnimatorProxy::GetInt(GameObject* go, std::string_view name) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a ? a->GetInt(name) : 0;
}


bool ScriptAnimatorProxy::GetBool(GameObject* go, std::string_view name) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a && a->GetBool(name);
}


float ScriptAnimatorProxy::GetNormalizedTime(GameObject* go) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a ? a->GetNormalizedTime() : 0.0f;
}


std::string ScriptAnimatorProxy::GetCurrentState() const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a ? a->currentStateName : std::string{};
}


std::string ScriptAnimatorProxy::GetCurrentState(GameObject* go) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a ? a->currentStateName : std::string{};
}


std::string ScriptAnimatorProxy::GetBlendToState() const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a ? a->GetBlendToState() : std::string{};
}


std::string ScriptAnimatorProxy::GetBlendToState(GameObject* go) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a ? a->GetBlendToState() : std::string{};
}


float ScriptAnimatorProxy::GetBlendToNormalizedTime() const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a ? a->GetBlendToNormalizedTime() : 0.0f;
}


float ScriptAnimatorProxy::GetBlendToNormalizedTime(GameObject* go) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a ? a->GetBlendToNormalizedTime() : 0.0f;
}


void ScriptAnimatorProxy::SetSpeed(float speed) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->speed = speed;
    }
}


void ScriptAnimatorProxy::SetLocalTimeScale(float scale) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->localTimeScale = std::clamp(scale, 0.0f, 8.0f);
    }
}


float ScriptAnimatorProxy::GetSpeed() const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a ? a->speed : 1.0f;
}


void ScriptAnimatorProxy::Play(std::string_view stateName) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->currentStateName = std::string(stateName);
        a->stateTime        = 0.0f;
        a->blendToState.clear();
        a->blendWeight      = 0.0f;
    }
}


void ScriptAnimatorProxy::SetSpeed(GameObject* go, float speed) const
{
    if (auto* a = ObjectComponent<AnimatorComponent>(go)) {
        a->speed = speed;
    }
}


float ScriptAnimatorProxy::GetSpeed(GameObject* go) const
{
    const auto* a = ObjectComponent<AnimatorComponent>(go);
    return a ? a->speed : 1.0f;
}


void ScriptAnimatorProxy::SetPlaying(bool playing) const
{
    if (auto* a = SelfComponent<AnimatorComponent>(script)) {
        a->playing = playing;
    }
}


bool ScriptAnimatorProxy::IsPlaying() const
{
    const auto* a = SelfComponent<AnimatorComponent>(script);
    return a && a->playing;
}


void ScriptAnimatorProxy::Play(GameObject* go, std::string_view stateName) const
{
    if (auto* a = ObjectComponent<AnimatorComponent>(go)) {
        a->currentStateName = std::string(stateName);
        a->stateTime        = 0.0f;
        a->blendToState.clear();
        a->blendWeight      = 0.0f;
    }
}


void ScriptAnimatorProxy::SetLayerWeight(std::string_view layerName, float weight) const
{
    // 名前引きと診断は AnimatorComponent 側に集約してある (このファイルの方針どおり
    // «Script から自 GameObject の Animator を引くだけ» に留める)。以前ここだけ
    // 探索を書き写していたため、レイヤー名を間違えたときの報告が漏れていた。
    if (auto* animator = SelfComponent<AnimatorComponent>(script)) {
        animator->SetLayerWeight(layerName, weight);
    }
}


float ScriptAnimatorProxy::GetLayerWeight(std::string_view layerName) const
{
    if (const auto* animator = SelfComponent<AnimatorComponent>(script))
        for (const auto& layer : animator->layers)
            if (layer.name == layerName) {
                return layer.weight;
            }
    return 0.0f;
}

/// @name レイヤー制御 / Slot
/// @note 判定と状態遷移は AnimatorComponent 側のメソッドに集約済み。ここは Script から
/// @note 自 GameObject の Animator を引くだけの薄い委譲に留める。


std::string ScriptAnimatorProxy::GetLayerState(std::string_view layerName) const
{
    if (const auto* animator = SelfComponent<AnimatorComponent>(script)) {
        return animator->GetLayerState(layerName);
    }
    return {};
}


bool ScriptAnimatorProxy::IsLayerInState(
    std::string_view layerName, std::string_view stateName) const
{
    if (const auto* animator = SelfComponent<AnimatorComponent>(script)) {
        return animator->IsLayerInState(layerName, stateName);
    }
    return false;
}


void ScriptAnimatorProxy::PlayLayerState(
    std::string_view layerName, std::string_view stateName) const
{
    if (auto* animator = SelfComponent<AnimatorComponent>(script)) {
        animator->PlayLayerState(layerName, stateName);
    }
}


void ScriptAnimatorProxy::SetLayerMask(
    std::string_view layerName, std::string_view maskPath) const
{
    auto* animator = SelfComponent<AnimatorComponent>(script);
    if (!animator) {
        return;
    }
    AnimationLayer* layer = animator->FindLayer(layerName);
    if (!layer) {
        ReportUnknownAnimationLayer("SetLayerMask", layerName, animator->layers);
        return;
    }
    layer->mask.path = std::string(maskPath);
    // ロード済みキャッシュを落とし、次フレームの AnimatorSystem に読み直させる。
    layer->mask.Invalidate();
}


std::string ScriptAnimatorProxy::GetLayerMask(std::string_view layerName) const
{
    auto* animator = SelfComponent<AnimatorComponent>(script);
    if (!animator) {
        return {};
    }
    const AnimationLayer* layer = animator->FindLayer(layerName);
    return layer ? layer->mask.path : std::string{};
}


void ScriptAnimatorProxy::PlaySlot(std::string_view layerName,
                                   std::string_view sourcePath,
                                   std::string_view clipName,
                                   float fadeIn, float fadeOut,
                                   float speed, bool loop) const
{
    if (auto* animator = SelfComponent<AnimatorComponent>(script)) {
        animator->PlaySlot(layerName, sourcePath, clipName, fadeIn, fadeOut, speed, loop);
    }
}


void ScriptAnimatorProxy::StopSlot(std::string_view layerName, float fadeOut) const
{
    if (auto* animator = SelfComponent<AnimatorComponent>(script)) {
        animator->StopSlot(layerName, fadeOut);
    }
}


bool ScriptAnimatorProxy::IsSlotPlaying(std::string_view layerName) const
{
    if (const auto* animator = SelfComponent<AnimatorComponent>(script)) {
        return animator->IsSlotPlaying(layerName);
    }
    return false;
}


float ScriptAnimatorProxy::GetSlotWeight(std::string_view layerName) const
{
    if (const auto* animator = SelfComponent<AnimatorComponent>(script)) {
        return animator->GetSlotWeight(layerName);
    }
    return 0.0f;
}


void ScriptAnimatorProxy::SetSlotSpeed(std::string_view layerName, float speed) const
{
    auto* animator = SelfComponent<AnimatorComponent>(script);
    if (!animator) {
        return;
    }
    AnimationLayer* layer = animator->FindLayer(layerName);
    if (!layer) {
        ReportUnknownAnimationLayer("SetSlotSpeed", layerName, animator->layers);
        return;
    }
    if (layer->slot.active) {
        layer->slot.speed = speed;
    }
}


float ScriptAnimatorProxy::GetSlotTime(std::string_view layerName) const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    if (!animator) {
        return 0.0f;
    }
    const AnimationLayer* layer = animator->FindLayer(layerName);
    return layer && layer->slot.active ? layer->slot.time : 0.0f;
}


void ScriptAnimatorProxy::SetStateSpeed(std::string_view stateName, float speed) const
{
    auto* animator = SelfComponent<AnimatorComponent>(script);
    if (!animator) {
        return;
    }
    for (AnimationState& state : animator->states)
        if (state.name == stateName) {
            state.speed = speed;
            return;
        }
}


float ScriptAnimatorProxy::GetStateSpeed(std::string_view stateName) const
{
    if (const auto* animator = SelfComponent<AnimatorComponent>(script))
        for (const AnimationState& state : animator->states)
            if (state.name == stateName) {
                return state.speed;
            }
    return 1.0f;
}


void ScriptAnimatorProxy::SetMorphWeight(std::string_view morphName, float weight) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    GameObject* owner = script->m_gameObject;
    SkinnedMeshRenderer* renderer = owner->GetComponent<SkinnedMeshRenderer>();
    if (!renderer) {
        for (int i = 0; i < owner->GetChildCount(); ++i) {
            GameObject* child = owner->GetChild(i);
            if (child && (renderer = child->GetComponent<SkinnedMeshRenderer>())) {
                break;
            }
        }
    }
    if (renderer) {
        renderer->morphWeights[std::string(morphName)] = weight;
    }
}


float ScriptAnimatorProxy::GetMorphWeight(std::string_view morphName) const
{
    if (!script || !script->m_gameObject) {
        return 0.0f;
    }
    GameObject* owner = script->m_gameObject;
    SkinnedMeshRenderer* renderer = owner->GetComponent<SkinnedMeshRenderer>();
    if (!renderer) {
        for (int i = 0; i < owner->GetChildCount(); ++i) {
            GameObject* child = owner->GetChild(i);
            if (child && (renderer = child->GetComponent<SkinnedMeshRenderer>())) {
                break;
            }
        }
    }
    if (!renderer) {
        return 0.0f;
    }
    const auto it = renderer->morphWeights.find(std::string(morphName));
    return it != renderer->morphWeights.end() ? it->second : 0.0f;
}


math::Vector3 ScriptAnimatorProxy::GetRootMotionDeltaPosition() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotionDeltaPosition : math::Vector3::ZERO;
}


math::Quaternion ScriptAnimatorProxy::GetRootMotionDeltaRotation() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotionDeltaRotation : math::Quaternion::Identity();
}


math::Vector3 ScriptAnimatorProxy::GetRootMotionWorldDelta() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotionWorldDelta : math::Vector3::ZERO;
}


math::Vector3 ScriptAnimatorProxy::GetRootMotionWorldVelocity() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotionWorldVelocity : math::Vector3::ZERO;
}


float ScriptAnimatorProxy::GetRootMotionDeltaTime() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotionDeltaTime : 0.0f;
}


bool ScriptAnimatorProxy::IsRootMotionAppliedByEngine() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator && animator->rootMotionAppliedByEngine;
}


void ScriptAnimatorProxy::SetRootMotionMode(int mode) const
{
    auto* animator = SelfComponent<AnimatorComponent>(script);
    if (!animator) {
        return;
    }
    if (mode < static_cast<int>(RootMotionMode::None) ||
        mode > static_cast<int>(RootMotionMode::ApplyToRigidBody)) {
        return;
    }
    animator->rootMotion.mode = static_cast<RootMotionMode>(mode);
}


int ScriptAnimatorProxy::GetRootMotionMode() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? static_cast<int>(animator->rootMotion.mode)
                    : static_cast<int>(RootMotionMode::None);
}


void ScriptAnimatorProxy::SetRootMotionPositionScale(float scale) const
{
    if (auto* animator = SelfComponent<AnimatorComponent>(script)) {
        animator->rootMotion.positionScale = scale;
    }
}


float ScriptAnimatorProxy::GetRootMotionPositionScale() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotion.positionScale : 1.0f;
}


void ScriptAnimatorProxy::SetRootMotionRotationScale(float scale) const
{
    if (auto* animator = SelfComponent<AnimatorComponent>(script)) {
        animator->rootMotion.rotationScale = scale;
    }
}


float ScriptAnimatorProxy::GetRootMotionRotationScale() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotion.rotationScale : 1.0f;
}


std::string ScriptAnimatorProxy::GetRootMotionNodeName() const
{
    const auto* animator = SelfComponent<AnimatorComponent>(script);
    return animator ? animator->rootMotion.nodeName : std::string{};
}


void ScriptAnimatorProxy::SetRootMotionNodeName(std::string_view nodeName) const
{
    auto* animator = SelfComponent<AnimatorComponent>(script);
    if (!animator) {
        return;
    }
    animator->rootMotion.nodeName = nodeName;
    // 名前を指定したら解決方法も NodeName へ切り替える。空なら クリップ指定へ戻す。
    animator->rootMotion.source = nodeName.empty()
        ? RootMotionSource::ClipDefined
        : RootMotionSource::NodeName;
    // トラックが変わるとサンプル位置の連続性が失われるため、キャッシュを捨てる。
    animator->rootMotionSamples.clear();
}


void ScriptIKProxy::SetChainEnabled(std::string_view targetName, bool enabled) const
{
    if (auto* c = FindChainByTarget(SelfIK(script), targetName)) {
        c->enabled = enabled;
    }
}


bool ScriptIKProxy::IsChainEnabled(std::string_view targetName) const
{
    const auto* c = FindChainByTarget(SelfIK(script), targetName);
    return c && c->enabled;
}


bool ScriptIKProxy::HasChain(std::string_view targetName) const
{
    return FindChainByTarget(SelfIK(script), targetName) != nullptr;
}


void ScriptIKProxy::SetAllEnabled(bool enabled) const
{
    auto* ik = SelfIK(script);
    if (!ik) {
        return;
    }
    for (IKChain& c : ik->chains) {
        c.enabled = enabled;
    }
}


void ScriptIKProxy::SetChainWeight(std::string_view targetName, float weight) const
{
    if (auto* c = FindChainByTarget(SelfIK(script), targetName)) {
        c->weight = weight < 0.0f ? 0.0f : (weight > 1.0f ? 1.0f : weight);
    }
}


float ScriptIKProxy::GetChainWeight(std::string_view targetName) const
{
    auto* c = FindChainByTarget(SelfIK(script), targetName);
    return c ? c->weight : 0.0f;
}


void ScriptIKProxy::SetChainTarget(std::string_view targetName, EntityID target) const
{
    if (!script || !script->m_scene) {
        return;
    }
    if (auto* c = FindChainByTarget(SelfIK(script), targetName)) {
        (void)SetIKTargetReference(*script->m_scene, *c, target);
    }
}


void ScriptIKProxy::SetChainTarget(std::string_view targetName, const GameObject& target) const
{
    if (script && script->m_scene && target.GetScene() == script->m_scene
        && script->m_scene->GetGameObject(target.GetID()) == &target) {
        SetChainTarget(targetName, target.GetID());
    }
}


void ScriptIKProxy::SetChainPole(std::string_view targetName, EntityID target) const
{
    if (!script || !script->m_scene) {
        return;
    }
    if (auto* chain = FindChainByTarget(SelfIK(script), targetName)) {
        (void)SetIKPoleReference(*script->m_scene, *chain, target);
    }
}


void ScriptIKProxy::SetChainPole(std::string_view targetName, const GameObject& target) const
{
    if (script && script->m_scene && target.GetScene() == script->m_scene
        && script->m_scene->GetGameObject(target.GetID()) == &target) {
        SetChainPole(targetName, target.GetID());
    }
}


void ScriptIKProxy::SetEnabled(bool enabled) const
{
    if (auto* ik = SelfIK(script)) {
        ik->enabled = enabled;
    }
}


void ScriptMotionWarpProxy::WarpTo(const math::Vector3& position, float duration) const
{
    auto* warp = SelfMotionWarp(script);
    if (!warp || !std::isfinite(duration) || duration <= 0.0f
        || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
        return;
    }
    warp->target.active       = true;
    warp->target.position     = position;
    warp->target.warpPosition = true;
    warp->target.warpRotation = false;
    warp->target.duration     = duration;
    warp->target.remaining    = duration;
    warp->runtimeTargetSource = MotionWarpTargetSource::NUMERIC;
    ++warp->runtimeWarpCount;
}


void ScriptMotionWarpProxy::WarpToPose(const math::Vector3& position,
                                       const math::Quaternion& rotation,
                                       float duration) const
{
    auto* warp = SelfMotionWarp(script);
    const float length = rotation.Length();
    if (!warp || !std::isfinite(duration) || duration <= 0.0f
        || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)
        || !std::isfinite(length) || length <= math::EPSILON) {
        return;
    }
    warp->target.active       = true;
    warp->target.position     = position;
    warp->target.rotation     = rotation.Normalized();
    warp->target.warpPosition = true;
    warp->target.warpRotation = true;
    warp->target.duration     = duration;
    warp->target.remaining    = duration;
    warp->runtimeTargetSource = MotionWarpTargetSource::NUMERIC;
    ++warp->runtimeWarpCount;
}


void ScriptMotionWarpProxy::SetAxisWeight(const math::Vector3& weight) const
{
    if (auto* warp = SelfMotionWarp(script)) {
        warp->target.positionAxisWeight = weight;
    }
}


bool ScriptMotionWarpProxy::SetTargetPoint(EntityID targetId, MotionWarpPointMode mode) const
{
    auto* warp = SelfMotionWarp(script);
    if (!warp || !script || !script->m_scene
        || (mode != MotionWarpPointMode::CAPTURED && mode != MotionWarpPointMode::LIVE)) {
        return false;
    }
    GameObject* target = targetId.IsValid() ? script->m_scene->GetGameObject(targetId) : nullptr;
    if (targetId.IsValid() && (!target || !target->GetComponent<TargetPointComponent>())) {
        return false;
    }
    if (target && mode == MotionWarpPointMode::LIVE
        && (target == script->m_gameObject || (script->m_gameObject && target->IsDescendantOf(*script->m_gameObject)))) {
        return false;
    }
    warp->targetReference = target ? ObjectReference{target->instanceId, target->GetID(), script->m_scene->GetRenderSceneGeneration()} : ObjectReference{};
    warp->targetPointMode = mode;
    return true;
}


bool ScriptMotionWarpProxy::SetTargetPoint(const GameObject& target, MotionWarpPointMode mode) const
{
    return script && script->m_scene && target.GetScene() == script->m_scene
        && script->m_scene->GetGameObject(target.GetID()) == &target && SetTargetPoint(target.GetID(), mode);
}


bool ScriptMotionWarpProxy::WarpToTarget(float duration) const
{
    auto* warp = SelfMotionWarp(script);
    return warp && script && script->m_scene && script->m_gameObject
        && BeginMotionWarpToTarget(*script->m_scene, script->m_gameObject->GetID(), *warp, duration);
}


GameObject* ScriptMotionWarpProxy::GetTargetPoint() const
{
    const auto* warp = SelfMotionWarp(script);
    auto* target = warp && script && script->m_scene && !warp->targetReference.guid.empty()
        ? script->m_scene->FindByGuid(warp->targetReference.guid) : nullptr;
    return target && target->GetComponent<TargetPointComponent>() ? target : nullptr;
}


MotionWarpPointMode ScriptMotionWarpProxy::GetTargetPointMode() const
{
    const auto* warp = SelfMotionWarp(script);
    return warp ? warp->targetPointMode : MotionWarpPointMode::CAPTURED;
}


void ScriptMotionWarpProxy::SetMaxSpeed(float metersPerSecond) const
{
    if (auto* warp = SelfMotionWarp(script)) {
        warp->target.maxSpeed = metersPerSecond;
    }
}


void ScriptMotionWarpProxy::Cancel() const
{
    if (auto* warp = SelfMotionWarp(script)) {
        warp->target.active    = false;
        warp->target.remaining = 0.0f;
    }
}


void ScriptMotionWarpProxy::SetEnabled(bool enabled) const
{
    if (auto* warp = SelfMotionWarp(script)) {
        warp->enabled = enabled;
    }
}


bool ScriptMotionWarpProxy::IsWarping() const
{
    const auto* warp = SelfMotionWarp(script);
    return warp && warp->enabled && warp->target.active;
}


float ScriptMotionWarpProxy::GetRemainingTime() const
{
    const auto* warp = SelfMotionWarp(script);
    return warp && warp->target.active ? warp->target.remaining : 0.0f;
}


float ScriptMotionWarpProxy::GetRemainingDistance() const
{
    const auto* warp = SelfMotionWarp(script);
    return warp ? warp->runtimeRemainingDistance : 0.0f;
}

void ScriptSequenceProxy::Bind(std::string_view key, GameObject* target) const
{
    BindSequenceKey(SelfSequencePlayer(script, true), key, target);
}


void ScriptSpringBoneProxy::EnsureChain(std::string_view rootBoneName, int maxDepth) const
{
    if (!script || !script->m_gameObject || rootBoneName.empty()) {
        return;
    }

    auto* spring = script->m_gameObject->GetComponent<SpringBoneComponent>();
    if (!spring) {
        spring = &script->m_gameObject->AddComponent<SpringBoneComponent>();
    }

    for (SpringBoneChain& chain : spring->chains) {
        if (chain.rootBoneName != rootBoneName) {
            continue;
        }
        // 段数が変わったら組み直させる。nodes を空にするのが «組み直せ» の合図。
        if (chain.maxDepth != maxDepth) {
            chain.maxDepth = maxDepth;
            chain.nodes.clear();
        }
        return;
    }

    SpringBoneChain chain{};
    chain.rootBoneName = std::string(rootBoneName);
    chain.maxDepth     = maxDepth;
    // 既定は «動かない»。Script が作るチェーンは、使う瞬間に weight を上げて使う。
    chain.weight       = 0.0f;
    chain.gravityPower = 0.0f;
    spring->chains.push_back(std::move(chain));
}


bool ScriptSpringBoneProxy::HasChain(std::string_view rootBoneName) const
{
    return FindSpringChain(script, rootBoneName) != nullptr;
}


void ScriptSpringBoneProxy::SetChainEnabled(std::string_view rootBoneName, bool enabled) const
{
    if (auto* chain = FindSpringChain(script, rootBoneName)) {
        chain->enabled = enabled;
    }
}


bool ScriptSpringBoneProxy::IsChainEnabled(std::string_view rootBoneName) const
{
    const auto* chain = FindSpringChain(script, rootBoneName);
    return chain && chain->enabled;
}


void ScriptSpringBoneProxy::SetWeight(std::string_view rootBoneName, float weight) const
{
    if (auto* chain = FindSpringChain(script, rootBoneName)) {
        chain->weight = math::Clamp01(weight);
    }
}


float ScriptSpringBoneProxy::GetWeight(std::string_view rootBoneName) const
{
    const auto* chain = FindSpringChain(script, rootBoneName);
    return chain ? chain->weight : 0.0f;
}


void ScriptSpringBoneProxy::SetSpring(std::string_view rootBoneName,
                                      float stiffness, float damping) const
{
    if (auto* chain = FindSpringChain(script, rootBoneName)) {
        chain->stiffness = math::Clamp01(stiffness);
        chain->damping   = math::Clamp01(damping);
    }
}


void ScriptSpringBoneProxy::SetLimitAngle(std::string_view rootBoneName, float degrees) const
{
    if (auto* chain = FindSpringChain(script, rootBoneName)) {
        chain->limitAngle = math::Clamp(degrees, 0.0f, 180.0f);
    }
}


void ScriptSpringBoneProxy::SetRadius(std::string_view rootBoneName, float radius) const
{
    if (auto* chain = FindSpringChain(script, rootBoneName)) {
        chain->radius = radius < 0.0f ? 0.0f : radius;
    }
}


void ScriptSpringBoneProxy::SetForce(std::string_view rootBoneName,
                                     const math::Vector3& direction,
                                     float power) const
{
    auto* chain = FindSpringChain(script, rootBoneName);
    if (!chain) {
        return;
    }
    chain->gravityDirection = direction;
    chain->gravityPower     = power;
}


void ScriptSpringBoneProxy::ClearForce(std::string_view rootBoneName) const
{
    if (auto* chain = FindSpringChain(script, rootBoneName)) {
        chain->gravityPower = 0.0f;
    }
}


void ScriptSpringBoneProxy::ResetAll() const
{
    // hasLastOwnerPosition を落とすと、次の更新で全チェーンが静止姿勢へ戻る
    // (SpringBoneSystem のテレポート復帰と同じ経路)。
    if (auto* spring = SelfComponent<SpringBoneComponent>(script)) {
        spring->hasLastOwnerPosition = false;
    }
}


void ScriptSpringBoneProxy::SetEnabled(bool enabled) const
{
    if (auto* spring = SelfComponent<SpringBoneComponent>(script)) {
        spring->enabled = enabled;
    }
}

} // namespace fbzz::scene
