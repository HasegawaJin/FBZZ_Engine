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


} // namespace fbzz::scene
