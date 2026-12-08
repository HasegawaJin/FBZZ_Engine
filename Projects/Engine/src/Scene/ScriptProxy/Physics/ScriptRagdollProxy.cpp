/// @file    ScriptRagdollProxy.cpp
/// @brief   ScriptRagdollProxy の Script 転送。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Scene/ScriptSceneProxy.hpp>
#include <Engine/Scene/ScriptProxy/Physics/ScriptRagdollProxy.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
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
namespace fbzz::scene {
using namespace script_proxy_detail;
namespace {

RagdollComponent* EnsureRagdoll(const Script* script)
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
    if (auto* ragdoll = object->GetComponent<RagdollComponent>()) {
        return ragdoll;
    }
    return &object->AddComponent<RagdollComponent>();
}

} // namespace

/// @brief スクリプトからラグドールを操作する。

void ScriptRagdollProxy::Begin(float holdSeconds, float maxWeight, float gravityScale) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }
    ragdoll->beginRequested  = true;
    ragdoll->activeRequested = false;
    ragdoll->endRequested    = false;
    ragdoll->holdRemaining   = holdSeconds > 0.0f ? holdSeconds : 0.0f;
    ragdoll->activationWeight  = math::Clamp01(maxWeight);
    ragdoll->activationGravity = gravityScale < 0.0f ? 0.0f : gravityScale;
}


void ScriptRagdollProxy::SetStandingGuard(bool enabled, float maxDistance, float maxDegrees) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }
    ragdoll->standingGuard = enabled;
    ragdoll->standingMaxDistance = std::max(maxDistance, 0.0f);
    ragdoll->standingMaxDegrees = std::clamp(maxDegrees, 0.0f, 180.0f);
}


void ScriptRagdollProxy::SetProfile(ScriptRagdollProfile profile) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->profile = profile == ScriptRagdollProfile::Humanoid
            ? RagdollProfileKind::Humanoid : RagdollProfileKind::Mech;
    }
}


void ScriptRagdollProxy::SetExcludedBranches(const std::vector<std::string>& rootBoneNames) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->excludedRootBones = rootBoneNames;
    }
}


void ScriptRagdollProxy::SetRootAnchor(float scale, float sag, float tiltDegrees) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->rootAnchor = std::max(scale, 0.0f);
        ragdoll->rootAnchorSag = std::max(sag, 0.0f);
        ragdoll->rootAnchorTilt = std::max(tiltDegrees, 0.0f) * math::PI / 180.0f;
    }
}


void ScriptRagdollProxy::SetContacts(bool world, bool dynamic, bool self, bool whileActive) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->contactWorld = world;
        ragdoll->contactDynamic = dynamic;
        ragdoll->contactSelf = self;
        ragdoll->contactWhileActive = whileActive;
    }
}


void ScriptRagdollProxy::SetGroundPlane(bool enabled, float offset) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->groundPlane = enabled;
        ragdoll->groundOffset = offset;
    }
}


void ScriptRagdollProxy::BeginActive(float holdSeconds) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }
    // 既に立って走っているなら捕獲し直さない。目標はどのみち毎フレーム取り直すので
    // 呼び直す意味が無く、Begin すると押されて沈んでいた勢いだけが消える。
    if (ragdoll->IsStanding()) {
        ragdoll->endRequested  = false;
        ragdoll->holdRemaining = holdSeconds > 0.0f ? holdSeconds : 0.0f;
        // 戻りかけの適用率を始点にして、連撃でも姿勢が跳ねないようにする。
        if (ragdoll->phase == RagdollPhase::BlendOut) {
            ragdoll->phaseStartWeight = math::Clamp01(ragdoll->weight);
            ragdoll->phase      = RagdollPhase::BlendIn;
            ragdoll->phaseTimer = 0.0f;
        }
        return;
    }
    ragdoll->beginRequested  = true;
    ragdoll->activeRequested = true;
    ragdoll->endRequested    = false;
    ragdoll->holdRemaining   = holdSeconds > 0.0f ? holdSeconds : 0.0f;
    // 立っている絵はクリップと一致するので、薄く乗せる理由が無い。
    ragdoll->activationWeight  = 1.0f;
    ragdoll->activationGravity = 1.0f;
}


void ScriptRagdollProxy::End() const
{
    auto* ragdoll = SelfComponent<RagdollComponent>(script);
    if (!ragdoll) {
        return;
    }
    ragdoll->beginRequested = false;
    ragdoll->activeRequested = false;
    ragdoll->startTriggered = true;
    if (ragdoll->phase == RagdollPhase::Idle) {
        ragdoll->pendingImpulses.clear();
        return;
    }
    ragdoll->endRequested  = true;
    ragdoll->holdRemaining = 0.0f;
}


void ScriptRagdollProxy::SetRoots(const std::vector<std::string>& rootBoneNames,
                                  int maxDepth) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }

    // 先頭を rootBoneName、残りを extraRootBones へ分ける。呼ぶ側にこの非対称を
    // 見せないための口なので、ここで畳む。空なら «骨格の根から» (＝全身) に戻る。
    ragdoll->rootBoneName = rootBoneNames.empty() ? std::string{} : rootBoneNames.front();
    ragdoll->extraRootBones.clear();
    for (std::size_t i = 1; i < rootBoneNames.size(); ++i) {
        ragdoll->extraRootBones.push_back(rootBoneNames[i]);
    }
    ragdoll->maxDepth = maxDepth;
}


int ScriptRagdollProxy::GetRootCount() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    if (!ragdoll) {
        return 0;
    }
    if (ragdoll->rootBoneName.empty() && ragdoll->extraRootBones.empty()) {
        return 0;
    }
    return 1 + static_cast<int>(ragdoll->extraRootBones.size());
}


void ScriptRagdollProxy::Push(const math::Vector3& velocity) const
{
    auto* ragdoll = SelfComponent<RagdollComponent>(script);
    if (!ragdoll) {
        return;
    }
    ragdoll->pendingImpulses.push_back(RagdollImpulse{ math::Vector3::ZERO, velocity, 0.0f });
}


void ScriptRagdollProxy::PushAt(const math::Vector3& origin,
                                const math::Vector3& velocity,
                                float radius) const
{
    auto* ragdoll = SelfComponent<RagdollComponent>(script);
    if (!ragdoll) {
        return;
    }
    ragdoll->pendingImpulses.push_back(
        RagdollImpulse{ origin, velocity, radius < 0.0f ? 0.0f : radius });
}


void ScriptRagdollProxy::PushAngular(const math::Vector3& angularVelocity) const
{
    PushAngularAt(math::Vector3::ZERO, angularVelocity, 0.0f);
}


void ScriptRagdollProxy::PushAngularAt(const math::Vector3& origin,
                                      const math::Vector3& angularVelocity, float radius) const
{
    if (auto* ragdoll = SelfComponent<RagdollComponent>(script)) {
        ragdoll->pendingImpulses.push_back(RagdollImpulse{
            origin, math::Vector3::ZERO, std::max(radius, 0.0f), angularVelocity});
    }
}


bool ScriptRagdollProxy::IsActive() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll && ragdoll->IsActive();
}


bool ScriptRagdollProxy::IsStanding() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll && ragdoll->IsStanding();
}


float ScriptRagdollProxy::GetWeight() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll ? ragdoll->weight : 0.0f;
}


float ScriptRagdollProxy::GetDeviation() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll ? ragdoll->runtimeDeviation : 0.0f;
}


const char* ScriptRagdollProxy::GetStatus() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    // «コンポーネントがそもそも無い» は «止まっている» と区別が付かないと調べようがない。
    if (!ragdoll) {
        return "NoComponent";
    }
    switch (ragdoll->runtimeStatus) {
    case RagdollStatus::Idle:
        return "Idle";
    case RagdollStatus::Disabled:
        return "Disabled";
    case RagdollStatus::NotPlaying:
        return "NotPlaying";
    case RagdollStatus::NoAnimator:
        return "NoAnimator";
    case RagdollStatus::NoSkinnedMesh:
        return "NoSkinnedMesh";
    case RagdollStatus::NoParticles:
        return "NoParticles";
    case RagdollStatus::NoBones:
        return "NoBones";
    case RagdollStatus::Running:
        return "Running";
    case RagdollStatus::InvalidPhysicsAsset:
        return "InvalidPhysicsAsset";
    }
    return "Unknown";
}


int ScriptRagdollProxy::GetParticleCount() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll ? ragdoll->runtimeBodyCount : 0;
}


int ScriptRagdollProxy::GetSaturatedJointCount() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll ? ragdoll->runtimeSaturated : 0;
}


int ScriptRagdollProxy::GetLimitedJointCount() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll ? ragdoll->runtimeLimited : 0;
}


int ScriptRagdollProxy::GetContactCount() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll ? ragdoll->runtimeContacts : 0;
}


int ScriptRagdollProxy::GetUnmatchedBoneCount() const
{
    const auto* ragdoll = SelfComponent<RagdollComponent>(script);
    return ragdoll ? ragdoll->runtimeUnmatched : 0;
}


void ScriptRagdollProxy::SetRoot(const char* rootBoneName, int maxDepth) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }
    const std::string next = rootBoneName ? rootBoneName : "";
    if (ragdoll->rootBoneName == next && ragdoll->maxDepth == maxDepth) {
        return;
    }
    // 骨の並びが変わるので剛体も組み直しになるが、ここで壊す必要はない。
    // RagdollSystem が «組んだときの root / maxDepth» と突き合わせて自分で組み直す。
    ragdoll->rootBoneName = next;
    ragdoll->maxDepth     = maxDepth;
}


void ScriptRagdollProxy::SetGravity(float gravity) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->gravity = gravity < 0.0f ? 0.0f : gravity;
    }
}


void ScriptRagdollProxy::SetBlend(float blendIn, float blendOut) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }
    ragdoll->blendIn  = blendIn  < 0.0f ? 0.0f : blendIn;
    ragdoll->blendOut = blendOut < 0.0f ? 0.0f : blendOut;
}


void ScriptRagdollProxy::SetMuscle(float stiffness, float falloff, float damping) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }
    // どれもプロファイルが与えた値への «倍率»。1 でプロファイルどおり。
    ragdoll->driveScale   = stiffness < 0.0f ? 0.0f : stiffness;
    ragdoll->driveFalloff = math::Clamp01(falloff);
    ragdoll->driveDamping = damping < 0.0f ? 0.0f : damping;
}


void ScriptRagdollProxy::SetRecovery(float impactSlack, float recoverySeconds) const
{
    auto* ragdoll = EnsureRagdoll(script);
    if (!ragdoll) {
        return;
    }
    ragdoll->impactSlack     = math::Clamp01(impactSlack);
    ragdoll->recoverySeconds = recoverySeconds < 0.0f ? 0.0f : recoverySeconds;
}


void ScriptRagdollProxy::SetCollapse(float distance) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->collapseDistance = distance < 0.0f ? 0.0f : distance;
    }
}


void ScriptRagdollProxy::SetEnabled(bool enabled) const
{
    if (auto* ragdoll = EnsureRagdoll(script)) {
        ragdoll->enabled = enabled;
    }
}

} // namespace fbzz::scene
