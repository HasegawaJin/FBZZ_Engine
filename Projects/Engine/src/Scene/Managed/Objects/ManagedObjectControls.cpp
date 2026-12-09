/// @file    ManagedObjectControls.cpp
/// @brief   寿命検証後の Component 操作と循環検出付きの階層検索。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/UI/UIButton.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Components/UI/UICanvasGroup.hpp>
#include <Engine/Scene/Components/UI/UIControls.hpp>
#include <Engine/Scene/Components/UI/UIImage.hpp>
#include <Engine/Scene/Components/UI/UIText.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include "ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXComponent.hpp>
#include <Engine/Scene/Components/Animation/SequencePlayerComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Physics/JointComponent.hpp>
#include <Engine/Scene/Components/Physics/WheelColliderComponent.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Scene/Components/Animation/MotionWarpComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/Components/UI/UIAnimator.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Audio/AudioSpatialComponents.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <cmath>
#include <iterator>
#include <vector>

namespace fbzz::scene::managed_detail {
namespace {
bool Text(std::string_view value)
{
    return !value.empty() && value.size() <= 1024U * 1024U && value.find('\0') == std::string_view::npos;
}
template<typename T>
ManagedBridgeStatus ComponentAccess(GameObject& target, ManagedBridgeOp op, bool& exists, uint64_t* lifetime)
{
    exists = target.GetComponent<T>() != nullptr;
    if (op == ManagedBridgeOp::COMPONENT_ADD) {
        if (!exists) {
            target.AddComponent<T>();
        }
        exists = true;
    } else if (op == ManagedBridgeOp::COMPONENT_REMOVE) {
        if (exists) {
            target.RemoveComponent<T>();
        }
    } else if (op != ManagedBridgeOp::COMPONENT_READ) return ManagedBridgeStatus::INVALID_ARGUMENT;
    if (lifetime && exists && target.GetScene()) {
        *lifetime = target.GetScene()->GetComponentLifetime<T>(target.GetID());
    }
    return ManagedBridgeStatus::OK;
}

/// @brief RigidBody の追加前に、Transform から Physics 実体 (facade) を作って Component へ載せる。
/// @param[in,out] target 追加先の GameObject。
/// @return 実体を用意できたら OK。Transform が有限でない・実体の状態が不正なら INVALID_ARGUMENT。
ManagedBridgeStatus PrepareRigidBodyForAdd(GameObject& target)
{
    auto* component = target.GetComponent<RigidBodyComponent>();
    if (component && component->rigidBody) {
        return ManagedBridgeStatus::OK;
    }
    const auto& pose = target.transform;
    const float length = pose.worldRotation.Length();
    if (!std::isfinite(pose.worldPosition.x) || !std::isfinite(pose.worldPosition.y) || !std::isfinite(pose.worldPosition.z)
        || !std::isfinite(pose.worldRotation.x) || !std::isfinite(pose.worldRotation.y) || !std::isfinite(pose.worldRotation.z)
        || !std::isfinite(pose.worldRotation.w) || !std::isfinite(length) || length < math::EPSILON) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // Component 追加と同じ呼出で facade を公開する。World の登録は既存 PrePhysics 同期が行う。
    auto body = std::make_unique<physics::RigidBody>();
    body->SetPosition(pose.worldPosition);
    body->SetRotation(pose.worldRotation);
    if (!body->IsFiniteState()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!component) {
        component = &target.AddComponent<RigidBodyComponent>();
    }
    component->rigidBody = std::move(body);
    return ManagedBridgeStatus::OK;
}

/// @brief ManagedNativeComponentKinds.inl の行数と、行が持つ kind の範囲を契約の COUNT と照合する。
/// @note 行数は COUNT から Registry に型を持たない TRANSFORM と UI の 2 つを引いた数と一致する。
/// @note 同じ kind の重複は switch の case 重複でコンパイルエラーになる。
constexpr uint32_t kManagedComponentKindRowKinds[] = {
#define FBZZ_MANAGED_COMPONENT_KIND(Kind, Type, CsType) static_cast<uint32_t>(ManagedNativeComponentKind::Kind),
#include "ManagedNativeComponentKinds.inl"
#undef FBZZ_MANAGED_COMPONENT_KIND
};
constexpr uint32_t kKindsWithoutRegistryTypeCount = 2U;
static_assert(std::size(kManagedComponentKindRowKinds) + kKindsWithoutRegistryTypeCount == static_cast<size_t>(ManagedNativeComponentKind::COUNT),
    "The row count of ManagedNativeComponentKinds.inl does not match ManagedNativeComponentKind::COUNT - 2");

constexpr bool AllRowKindsBelowCount()
{
    for (const uint32_t kind : kManagedComponentKindRowKinds) {
        if (kind >= static_cast<uint32_t>(ManagedNativeComponentKind::COUNT)) {
            return false;
        }
    }
    return true;
}
static_assert(AllRowKindsBelowCount(), "ManagedNativeComponentKinds.inl has a kind at or above COUNT");
} // namespace

ManagedBridgeStatus ManagedObjectControls::Read(GameObject& target, uint32_t selector, ManagedBridgeReply& reply, std::string& text)
{
    text.clear();
    switch (selector) {
    case 0:
        reply.integer = target.activeSelf();
        break;
    case 1:
        reply.integer = target.activeInHierarchy();
        break;
    case 2:
        reply.integer = target.layer;
        break;
    case 3:
        text = target.name;
        break;
    case 4:
        text = target.tag;
        break;
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedObjectControls::Write(GameObject& target, uint32_t selector, int64_t value, std::string_view text)
{
    switch (selector) {
    case 0:
        if (value != 0 && value != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        target.SetActive(value != 0);
        break;
    case 2:
        if (value < 0 || value >= 32) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        target.layer = static_cast<int>(value);
        break;
    case 3:
        if (!Text(text)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        target.name.assign(text);
        break;
    case 4:
        if (!Text(text)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        target.tag.assign(text);
        break;
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedObjectControls::Component(GameObject& target, uint32_t kind, ManagedBridgeOp op, bool& exists, uint64_t* lifetime)
{
    exists = false;
    if (lifetime) {
        *lifetime = 0;
    }
    if (kind == 7) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (kind >= target.m_pendingManagedComponentRemovals.size()) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (target.m_pendingManagedComponentRemovals.test(kind)) {
        if (op == ManagedBridgeOp::COMPONENT_READ) {
            return ManagedBridgeStatus::OK;
        }
        if (op == ManagedBridgeOp::COMPONENT_ADD) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    if (kind > 0 && op == ManagedBridgeOp::COMPONENT_REMOVE) {
        const auto status = Component(target, kind, ManagedBridgeOp::COMPONENT_READ, exists);
        if (status == ManagedBridgeStatus::OK && exists) {
            target.m_pendingManagedComponentRemovals.set(kind);
        }
        return status;
    }
    if (kind == static_cast<uint32_t>(ManagedNativeComponentKind::RIGID_BODY) && op == ManagedBridgeOp::COMPONENT_ADD) {
        // authored row の寿命は Physics 実体の初期化から独立する。Physics 操作は各 service が実体を検証する。
        const ManagedBridgeStatus prepared = PrepareRigidBodyForAdd(target);
        if (prepared != ManagedBridgeStatus::OK) {
            return prepared;
        }
    }
    switch (kind) {
    case static_cast<uint32_t>(ManagedNativeComponentKind::TRANSFORM):
        exists = true;
        return op == ManagedBridgeOp::COMPONENT_REMOVE ? ManagedBridgeStatus::UNSUPPORTED : ManagedBridgeStatus::OK;
    case static_cast<uint32_t>(ManagedNativeComponentKind::UI):
        exists = target.GetComponent<UIText>() || target.GetComponent<UIImage>() || target.GetComponent<UIButton>() || target.GetComponent<UICanvas>()
            || target.GetComponent<UISlider>() || target.GetComponent<UIToggle>() || target.GetComponent<UIScrollView>()
            || target.GetComponent<UIInputField>() || target.GetComponent<UICanvasGroup>() || target.GetComponent<UIDragSource>() || target.GetComponent<UIDropTarget>();
        return op == ManagedBridgeOp::COMPONENT_READ ? ManagedBridgeStatus::OK : ManagedBridgeStatus::UNSUPPORTED;
#define FBZZ_MANAGED_COMPONENT_KIND(Kind, Type, CsType)           \
    case static_cast<uint32_t>(ManagedNativeComponentKind::Kind): \
        return ComponentAccess<Type>(target, op, exists, lifetime);
#include "ManagedNativeComponentKinds.inl"
#undef FBZZ_MANAGED_COMPONENT_KIND
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

bool ManagedObjectControls::IsPendingComponentRemoval(const GameObject& target, uint32_t kind)
{
    return kind < target.m_pendingManagedComponentRemovals.size() && target.m_pendingManagedComponentRemovals.test(kind);
}

bool ManagedObjectControls::SetParent(GameObject& target, GameObject* parent)
{
    Scene* scene = target.GetScene();
    if (!scene || (parent && parent->GetScene() != scene)) {
        return false;
    }
    const size_t slots = scene->EntitySlotCount();
    std::vector<bool> ancestors(slots);
    for (GameObject* current = parent; current; current = current->GetParent()) {
        const uint32_t index = current->GetID().index;
        if (current == &target || index >= slots || ancestors[index] || scene->GetGameObject(current->GetID()) != current) {
            return false;
        }
        ancestors[index] = true;
    }
    const auto finite = [](const math::Vector3& value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); };
    const auto rotation = [](const math::Quaternion& value) {
        const float length = value.Length();
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w)
            && std::isfinite(length) && length >= 1e-6f;
    };
    struct Prepared {
        GameObject* object;
        Transform transform;
        size_t parentIndex;
    };
    std::vector<Prepared> prepared{{&target, target.transform, EntityID::INVALID_INDEX}};
    std::vector<bool> seen(slots);
    for (size_t index = 0; index < prepared.size(); ++index) {
        GameObject* object = prepared[index].object;
        if (!object || object->GetID().index >= slots || object->GetScene() != scene || seen[object->GetID().index]
            || scene->GetGameObject(object->GetID()) != object) {
            return false;
        }
        seen[object->GetID().index] = true;
        Transform& transform = prepared[index].transform;
        const Transform* parentTransform = index == 0 ? (parent ? &parent->transform : nullptr) : &prepared[prepared[index].parentIndex].transform;
        if (!finite(transform.position) || !finite(transform.scale) || !rotation(transform.rotation)
            || (parentTransform && !rotation(parentTransform->worldRotation * transform.rotation))) {
            return false;
        }
        UpdateWorldTransform(transform, parentTransform);
        if (!finite(transform.worldPosition) || !finite(transform.worldScale) || !rotation(transform.worldRotation)) {
            return false;
        }
        for (int childIndex = 0; childIndex < object->GetChildCount(); ++childIndex) {
            GameObject* child = object->GetChild(childIndex);
            if (!child || child->GetParent() != object || prepared.size() >= slots) {
                return false;
            }
            prepared.push_back({child, child->transform, index});
        }
    }
    if (!target.SetParent(parent)) {
        return false;
    }
    for (const Prepared& item : prepared) {
        item.object->transform = item.transform;
    }
    return true;
}

void ManagedObjectControls::FlushScriptRemovals(Scene& scene)
{
    std::vector<EntityID> objects;
    for (GameObject& object : scene.GameObjects()) {
        objects.push_back(object.GetID());
    }
    for (EntityID id : objects) {
        GameObject* object = scene.GetGameObject(id);
        if (!object) {
            continue;
        }
        const auto removed = object->m_pendingManagedComponentRemovals;
        object->m_pendingManagedComponentRemovals.reset();
        const auto remove = [&]<typename T>(uint32_t kind) {
            if (kind >= removed.size() || !removed.test(kind)) {
                return;
            }
            if constexpr (std::is_base_of_v<ColliderComponent, T>) {
                if (auto* collider = object->GetComponent<T>())
                    for (RigidBodyComponent* body : scene.GetComponents<RigidBodyComponent>())
                        if (body->rigidBody && body->rigidBody->GetInertiaCollider() == collider->collider.get()) {
                            body->rigidBody->SetInertiaFromCollider(nullptr);
                        }
            }
            object->RemoveComponent<T>();
        };
#define FBZZ_MANAGED_COMPONENT_KIND(Kind, Type, CsType) \
        remove.template operator()<Type>(static_cast<uint32_t>(ManagedNativeComponentKind::Kind));
#include "ManagedNativeComponentKinds.inl"
#undef FBZZ_MANAGED_COMPONENT_KIND
    }
    const auto entities = scene.GetEntities<ScriptComponent>();
    const std::vector<EntityID> snapshot(entities.begin(), entities.end());
    for (EntityID id : snapshot) {
        auto* component = scene.GetComponent<ScriptComponent>(id);
        auto* object = scene.GetGameObject(id);
        if (!component || !object) {
            continue;
        }
        for (size_t index = component->scripts.size(); index > 0; --index) {
            ScriptEntry& entry = component->scripts[index - 1];
            if (!entry.m_pendingRemoval) {
                continue;
            }
            if (entry.script) {
                entry.script->SetContext(&scene, object);
                entry.script->ExecuteProfiledCallback(&Script::OnDestroy, ScriptCallbackKind::DESTROY, "OnDestroy");
            }
            component->scripts.erase(component->scripts.begin() + static_cast<ptrdiff_t>(index - 1));
        }
    }
}

ManagedBridgeStatus ManagedObjectControls::Query(Scene& scene, GameObject* root, uint32_t scope, std::string_view name,
    std::string_view tag, std::string_view part, bool includeInactive, std::vector<GameObject*>& results)
{
    if (scope > 3 || (scope != 0 && !root)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (root && root->GetScene() != &scene) {
        return ManagedBridgeStatus::SCENE_MISMATCH;
    }
    struct Node {
        GameObject* object;
        bool active;
        uint32_t depth;
    };
    std::vector<Node> stack;
    std::vector<GameObject*> roots;
    if (scope == 0) {
        for (GameObject& object : scene.GameObjects()) if (!object.GetParent()) roots.push_back(&object);
    } else {
        roots.push_back(root);
    }
    for (auto item = roots.rbegin(); item != roots.rend(); ++item) {
        stack.push_back({*item, true, 0});
    }
    const size_t slots = scene.EntitySlotCount();
    std::vector<bool> seen(slots);
    std::vector<GameObject*> prepared;
    size_t visited = 0;
    while (!stack.empty()) {
        Node node = stack.back();
        stack.pop_back();
        GameObject* object = node.object;
        if (!object || object->GetScene() != &scene || object->GetID().index >= slots
            || scene.GetGameObject(object->GetID()) != object || seen[object->GetID().index]) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        seen[object->GetID().index] = true;
        ++visited;
        const bool active = node.active && object->activeSelf();
        const bool inScope = scope == 0 || (scope == 1 && node.depth == 1) || (scope == 2 && node.depth != 0) || scope == 3;
        if (inScope && (includeInactive || active) && (name.empty() || object->name == name)
            && (tag.empty() || object->tag == tag) && (part.empty() || object->prefabSourceId == part)) {
            prepared.push_back(object);
        }
        for (int index = object->GetChildCount() - 1; index >= 0; --index) {
            GameObject* child = object->GetChild(index);
            if (!child || child->GetParent() != object) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            stack.push_back({child, active, node.depth + 1});
        }
    }
    if (scope == 0 && visited != scene.GameObjectCount()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 指定 root より上の有効状態も条件に含め、破損した親経路は有限回で拒否する。
    if (scope != 0 && !includeInactive) {
        GameObject* parent = root->GetParent();
        std::vector<bool> ancestors(slots);
        while (parent) {
            const uint32_t index = parent->GetID().index;
            if (index >= slots || ancestors[index] || seen[index] || scene.GetGameObject(parent->GetID()) != parent) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ancestors[index] = true;
            if (!parent->activeSelf()) {
                prepared.clear();
            }
            parent = parent->GetParent();
        }
    }
    results = std::move(prepared);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
