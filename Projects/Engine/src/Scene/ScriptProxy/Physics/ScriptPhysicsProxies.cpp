/// @file    ScriptPhysicsProxies.cpp
/// @brief   Physics 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Physics/ScriptColliderProxy.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <Physics/World/World.hpp>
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
#include <Engine/Scene/Systems/Physics/ColliderSync.hpp>
#include <Core/Logger/Logger.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;
namespace {
ColliderComponent* SelfAnyCollider(const Script* script)
{
    if (!script) {
        return nullptr;
    }
    if (auto* c = script->GetComponent<BoxColliderComponent>()) {
        return c;
    }
    if (auto* c = script->GetComponent<AabbColliderComponent>()) {
        return c;
    }
    if (auto* c = script->GetComponent<SphereColliderComponent>()) {
        return c;
    }
    if (auto* c = script->GetComponent<CapsuleColliderComponent>()) {
        return c;
    }
    if (auto* c = script->GetComponent<CylinderColliderComponent>()) {
        return c;
    }
    if (auto* c = script->GetComponent<MeshColliderComponent>()) {
        return c;
    }
    if (auto* c = script->GetComponent<ConvexHullColliderComponent>()) {
        return c;
    }
    if (auto* c = script->GetComponent<TerrainColliderComponent>()) {
        return c;
    }
    return nullptr;
}


} // namespace
void ScriptColliderProxy::SetEnabled(bool enabled) const
{
    if (auto* c = SelfAnyCollider(script)) {
        c->SetEnabled(enabled);
    }
}


void ScriptColliderProxy::SetTrigger(bool trigger) const
{
    if (auto* c = SelfAnyCollider(script)) {
        c->SetTrigger(trigger);
    }
}


void ScriptColliderProxy::SetCenter(const math::Vector3& center) const
{
    if (auto* c = SelfAnyCollider(script)) {
        c->SetCenter(center);
    }
}


bool ScriptColliderProxy::HasCollider() const
{
    return SelfAnyCollider(script) != nullptr;
}


bool ScriptColliderProxy::IsEnabled() const
{
    const auto* c = SelfAnyCollider(script);
    return c && c->enabled;
}


bool ScriptColliderProxy::IsTrigger() const
{
    const auto* c = SelfAnyCollider(script);
    return c && c->isTrigger;
}


math::Vector3 ScriptColliderProxy::GetCenter() const
{
    const auto* c = SelfAnyCollider(script);
    return c ? c->center : math::Vector3::ZERO;
}


bool ScriptColliderProxy::TryGetPrimitiveWorldBounds(GameObject* object,
    math::Vector3& outMin, math::Vector3& outMax)
{
    physics::AABB bounds;
    if (!object || !TryGetPrimitiveColliderBounds(*object, bounds)) {
        return false;
    }
    outMin = bounds.min;
    outMax = bounds.max;
    return true;
}


void ScriptColliderProxy::SetBoxSize(const math::Vector3& size) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* c = script->m_gameObject->GetComponent<BoxColliderComponent>()) {
        c->SetSize(size);
    }
    if (auto* c = script->m_gameObject->GetComponent<AabbColliderComponent>()) {
        c->SetSize(size);
    }
}


void ScriptColliderProxy::SetSphereRadius(float radius) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* c = script->m_gameObject->GetComponent<SphereColliderComponent>()) {
        c->SetRadius(radius);
    }
}


void ScriptColliderProxy::SetCapsule(float radius, float halfHeight) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* c = script->m_gameObject->GetComponent<CapsuleColliderComponent>()) {
        c->SetCapsule(radius, halfHeight);
    }
}


void ScriptColliderProxy::SetCylinder(float radius, float halfHeight) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* c = script->m_gameObject->GetComponent<CylinderColliderComponent>()) {
        c->SetCylinder(radius, halfHeight);
    }
}


void ScriptColliderProxy::SetMesh(std::string_view meshPath, int meshIndex) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* c = script->m_gameObject->GetComponent<MeshColliderComponent>()) {
        c->SetMesh(std::string(meshPath), meshIndex);
    }
    if (auto* c = script->m_gameObject->GetComponent<ConvexHullColliderComponent>()) {
        c->SetMesh(std::string(meshPath), meshIndex);
    }
}


void ScriptColliderProxy::SetFriction(float staticFriction, float dynamicFriction) const
{
    auto* c = SelfAnyCollider(script);
    if (!c) {
        return;
    }
    // 共有アセット参照を外してから書く。残したままだと次のフレームで
    // ResolvePhysicsMaterial() に上書きされ、書いた値が消える。
    c->physicsMaterialPath.clear();
    c->material.staticFriction = staticFriction;
    c->material.dynamicFriction = dynamicFriction;
}


void ScriptColliderProxy::SetRestitution(float restitution) const
{
    auto* c = SelfAnyCollider(script);
    if (!c) {
        return;
    }
    c->physicsMaterialPath.clear();
    c->material.restitution = restitution;
}


void ScriptColliderProxy::SetDensity(float density) const
{
    auto* c = SelfAnyCollider(script);
    if (!c) {
        return;
    }
    c->physicsMaterialPath.clear();
    c->material.density = density;
}


void ScriptColliderProxy::SetPhysicsMaterial(std::string_view assetPath) const
{
    if (auto* c = SelfAnyCollider(script)) {
        c->SetPhysicsMaterialPath(std::string(assetPath));
    }
}


std::string ScriptColliderProxy::GetPhysicsMaterial() const
{
    const auto* c = SelfAnyCollider(script);
    return c ? c->physicsMaterialPath : std::string{};
}


float ScriptColliderProxy::GetRestitution() const
{
    const auto* c = SelfAnyCollider(script);
    return c ? c->material.restitution : 0.0f;
}


float ScriptColliderProxy::GetStaticFriction() const
{
    const auto* c = SelfAnyCollider(script);
    return c ? c->material.staticFriction : 0.0f;
}


float ScriptColliderProxy::GetDynamicFriction() const
{
    const auto* c = SelfAnyCollider(script);
    return c ? c->material.dynamicFriction : 0.0f;
}


float ScriptColliderProxy::GetDensity() const
{
    const auto* c = SelfAnyCollider(script);
    return c ? c->material.density : 0.0f;
}


bool ScriptColliderProxy::ApplyPhysicsMaterialPreset(std::string_view presetName) const
{
    auto* c = SelfAnyCollider(script);
    if (!c) {
        return false;
    }
    // string_view は終端 NUL を保証しないため、C API へ渡す前に string 化する。
    const std::string name(presetName);
    const auto* preset = physics::PhysicsMaterial::FindPreset(name.c_str());
    if (!preset) {
        FBZZ_LOG_WARN("Unknown physics material preset: %s", name.c_str());
        return false;
    }
    c->SetMaterial(*preset);
    return true;
}

} // namespace fbzz::scene
