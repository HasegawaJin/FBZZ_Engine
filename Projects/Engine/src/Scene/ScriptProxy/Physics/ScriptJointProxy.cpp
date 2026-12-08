/// @file    ScriptJointProxy.cpp
/// @brief   Joint 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Physics/ScriptJointProxy.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Physics/JointComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Reflection/References/EntityRef.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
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
#include <Engine/Scene/Systems/Physics/JointSync.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;
namespace {

/// @brief 自分の剛体を、有効なときだけ非所有で返す。
physics::RigidBody* SelfRigidBody(const Script* script)
{
    auto* component = SelfComponent<RigidBodyComponent>(script);
    return component && component->enabled ? component->rigidBody.get() : nullptr;
}


} // namespace


float ScriptJointProxy::GetDistance() const
{
    const auto* joint = SelfComponent<JointComponent>(script);
    return joint ? joint->resolvedDistance : 0.0f;
}


float ScriptJointProxy::GetCurrentDistance() const
{
    auto* joint = SelfComponent<JointComponent>(script);
    if (!joint || !script || !script->m_gameObject || !script->m_scene) {
        return 0.0f;
    }
    const physics::RigidBody* self = SelfRigidBody(script);
    const physics::RigidBody* other =
        ResolveJointPartner(*script->m_scene, *script->m_gameObject, *joint);
    if (!self || !other) {
        return 0.0f;
    }
    return (other->GetPosition() - self->GetPosition()).Length();
}


} // namespace fbzz::scene
