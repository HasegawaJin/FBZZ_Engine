/// @file    ClothSystem.cpp
/// @brief   格子布の初期化、固定点と接触の同期、描画補間。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Systems/Physics/ClothSystem.hpp>
#include "../Geometry/RuntimeMeshUpload.hpp"
#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/Physics/ClothAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Physics/ClothComponent.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Physics/World/World.hpp>
#include <Engine/Scene/Fields/FlowFieldFrame.hpp>
#include <Engine/Scene/Systems/Physics/ColliderSync.hpp>
#include <Engine/Scene/Systems/Physics/PhysicsSystem.hpp>
#include <Engine/Scene/Systems/Geometry/RuntimeMeshSystem.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace fbzz::scene {
namespace {
using math::Vector3;
Vector3 ToWorld(const Transform& t, const Vector3& p)
{
    return t.worldPosition + t.worldRotation * Vector3{p.x * t.worldScale.x, p.y * t.worldScale.y, p.z * t.worldScale.z};
}
Vector3 ToLocal(const Transform& t, const Vector3& p)
{
    const Vector3 v = t.worldRotation.Inverse() * (p - t.worldPosition);
    return {v.x / t.worldScale.x, v.y / t.worldScale.y, v.z / t.worldScale.z};
}
void Fail(ClothComponent& cloth)
{
    if (!cloth.runtime.failed) {
        FBZZ_LOG_ERROR("Cloth: invalid settings, topology, attachment target or non-finite simulation; check Cloth fields and Transform scale.");
    }
    cloth.runtime.failed = true;
}
/// @brief 設定・姿勢を検証し、形状・アセット・ピンが変わったときだけ実行時の格子を作り直す。
/// @param[in,out] cloth 対象。作り直した結果は cloth.runtime へ入る。
/// @param[in] t 対象の Transform。
/// @param[in] force true なら変更が無くても作り直す。
/// @param[out] outSource 使用したクロスアセット。アセット無しなら nullptr。
/// @return 検証と作り直しに成功したら true。失敗時は runtime.failed が立つ。
/// @note 設定が公開フィールドで直接変わるため、生成は追加時ではなく毎回この差分判定で行う。
bool SyncClothRuntime(ClothComponent& cloth, const Transform& t, bool force, const asset::ClothAsset** outSource = nullptr)
{
    auto& state = cloth.runtime;
    const auto& q = t.worldRotation;
    const float poseValues[]{t.worldPosition.x, t.worldPosition.y, t.worldPosition.z, q.x, q.y, q.z, q.w};
    // 姿勢が有限で、回転が正規化されているか確かめる。外れていれば失敗にする。
    for (float v : poseValues) {
        if (!std::isfinite(v)) {
            Fail(cloth);
            return false;
        }
    }
    if (std::abs(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1.0f) > 0.01f) {
        Fail(cloth);
        return false;
    }
    // 形状を決める値 (寸法・分割・密度・ピン・スケール・移動距離) をまとめ、比較できるようにする。
    const std::array<float, 9> shape{cloth.width, cloth.height, static_cast<float>(cloth.segments),
        cloth.surfaceDensity, static_cast<float>((cloth.pinTop ? 1 : 0) | (cloth.pinLeft ? 2 : 0)),
        t.worldScale.x, t.worldScale.y, t.worldScale.z, cloth.teleportDistance};
    for (float v : shape) {
        if (!std::isfinite(v)) {
            Fail(cloth);
            return false;
        }
    }
    // メッシュを生成する寸法・分割数と、粒子の質量に使う面密度を確認する。
    if (cloth.width < 0.01f || cloth.height < 0.01f || cloth.width > 100.0f || cloth.height > 100.0f
        || cloth.segments < 2 || cloth.segments > 64 || cloth.surfaceDensity < 0.001f || cloth.surfaceDensity > 100.0f) {
        Fail(cloth);
        return false;
    }

    // シミュレーションを配置するワールド変換と、移動の再初期化距離を確認する。
    if (t.worldScale.x <= 0.0001f || t.worldScale.y <= 0.0001f || t.worldScale.z <= 0.0001f
        || cloth.teleportDistance <= 0.0f) {
        Fail(cloth);
        return false;
    }

    if (!state.solver.SetSettings(cloth.settings)) {
        Fail(cloth);
        return false;
    }
    // 布のアセットを読み込む (指定が無ければ null)。読み込めなければ初期化済みの印を落として失敗にする。
    const asset::ClothAsset* source = nullptr;
    if (!cloth.clothAssetPath.empty()) {
        source = asset::AssetManager::Get(asset::AssetManager::Load<asset::ClothAsset>(cloth.clothAssetPath));
        if (!source) {
            state.initialized = false;
            Fail(cloth);
            return false;
        }
    }
    const uint64_t revision = source ? source->revision : 0;
    if (outSource) {
        *outSource = source;
    }
    // アセット・ピンの変更、瞬間移動、形状の変化があったときだけ、粒子とメッシュを作り直す。それ以外は現在の状態を使い続ける。
    const bool authoringChanged = state.appliedAsset != cloth.clothAssetPath || state.assetRevision != revision
        || state.appliedOverridePins != cloth.overridePins || state.appliedPins != cloth.pinnedParticles;
    const bool teleported = (t.worldPosition - state.lastOrigin).LengthSq() > cloth.teleportDistance * cloth.teleportDistance;
    if (state.initialized && state.shape == shape && !force && !teleported && !authoringChanged) {
        return true;
    }
    const int row = cloth.segments + 1;
    state.mesh.Clear();
    state.restLocal.clear();
    state.pins.clear();
    std::vector<Vector3> positions;
    state.renderToParticle.clear();
    state.renderBindings.clear();
    std::vector<uint32_t> indices;
    // アセットがあればその粒子・面・ピンを使い、無ければ格子から粒子を作る。
    if (source) {
        state.mesh.Vertices() = source->vertices;
        state.mesh.Indices() = source->indices;
        state.restLocal = source->particles;
        state.renderToParticle = source->renderToParticle;
        state.renderBindings = source->renderBindings;
        state.pins = source->pins;
        for (const auto& local : state.restLocal) {
            positions.push_back(ToWorld(t, local));
        }
        if (!source->renderBindings.empty()) {
            indices = source->simulationIndices;
        } else {
            for (uint32_t index : source->indices) {
                indices.push_back(source->renderToParticle[index]);
            }
        }
    } else {
        // アセットが無ければ、格子の粒子を並べ、三角形の添字を組む。
        for (int y = 0; y < row; ++y) {
            for (int x = 0; x < row; ++x) {
                const float u = static_cast<float>(x) / cloth.segments;
                const float v = static_cast<float>(y) / cloth.segments;
                const Vector3 local{(u - 0.5f) * cloth.width, -v * cloth.height, 0.0f};
                state.restLocal.push_back(local);
                positions.push_back(ToWorld(t, local));
                state.mesh.AddVertex(local, Vector3::FORWARD, {u, v});
                if ((cloth.pinTop && y == 0) || (cloth.pinLeft && x == 0)) {
                    state.pins.push_back(static_cast<uint32_t>(y * row + x));
                }
            }
        }
        for (int y = 0; y < cloth.segments; ++y) {
            for (int x = 0; x < cloth.segments; ++x) {
                const uint32_t a = static_cast<uint32_t>(y * row + x), b = a + 1, c = a + row, d = c + 1;
                state.mesh.AddTriangle(a, c, b);
                state.mesh.AddTriangle(b, c, d);
            }
        }
            indices = state.mesh.Indices();
        for (uint32_t i = 0; i < positions.size(); ++i) {
            state.renderToParticle.push_back(i);
        }
    }
    // ピンが個別に指定されていれば、アセットのピンを置き換え、重複を除く。
    if (cloth.overridePins) {
        state.pins.clear();
        for (int pin : cloth.pinnedParticles) {
            if (pin < 0 || static_cast<size_t>(pin) >= positions.size()) {
                state.initialized = false;
                Fail(cloth);
                return false;
            }
            state.pins.push_back(static_cast<uint32_t>(pin));
        }
        std::sort(state.pins.begin(), state.pins.end());
        state.pins.erase(std::unique(state.pins.begin(), state.pins.end()), state.pins.end());
    }
    // 三角形の面積から粒子の質量を求めて逆数にする。ピンの粒子は逆質量 0 にして動かさない。
    std::vector<float> masses(positions.size(), 0.0f);
    for (size_t i = 0; i < indices.size(); i += 3) {
        const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
        const float mass = Vector3::Cross(positions[b] - positions[a], positions[c] - positions[a]).Length() * cloth.surfaceDensity / 6.0f;
        masses[a] += mass;
        masses[b] += mass;
        masses[c] += mass;
    }
    for (float& mass : masses) {
        mass = mass > 0.0f ? 1.0f / mass : 0.0f;
    }
    for (uint32_t pin : state.pins) {
        masses[pin] = 0.0f;
    }
    // 求解器を初期化する。
    if (!state.solver.Initialize(positions, indices, masses)) {
        state.initialized = false;
        Fail(cloth);
        return false;
    }
    state.previous = positions;
    state.appliedAttachments.clear();
    state.attachmentCenters.clear();
    state.skinCenters.clear();
    state.colliderPoses.clear();
    state.shape = shape;
    state.appliedAsset = cloth.clothAssetPath;
    state.assetRevision = revision;
    state.appliedOverridePins = cloth.overridePins;
    state.appliedPins = cloth.pinnedParticles;
    state.lastOrigin = t.worldPosition;
    state.initialized = true;
    state.failed = false;
    return true;
}

/// @note Physics は LateUpdate より先。Bone の前回確定姿勢に当フレームの PrePhysics Transform 更新を反映した座標を読む。
/// @see Docs/design/cloth.md ボーン追従の時間契約。
bool MotionConstraints(Scene& scene, const ClothComponent& cloth, std::vector<physics::ClothMotionConstraint>& result,
                       std::vector<Vector3>& skinCenters, const asset::ClothAsset* source)
{
    if (cloth.attachments.empty() && !cloth.useSkinning && cloth.maxDistances.empty()) {
        return true;
    }
    const auto& state = cloth.runtime;
    std::vector<float> distances(state.restLocal.size(), -1.0f);
    for (const auto& entry : cloth.maxDistances) {
        if (entry.particle < 0 || static_cast<size_t>(entry.particle) >= distances.size()
            || !std::isfinite(entry.distance) || entry.distance < 0 || distances[entry.particle] >= 0) {
            return false;
        }
        distances[entry.particle] = entry.distance;
    }
    const bool reuse = state.appliedAttachments == cloth.attachments
        && state.attachmentCenters.size() == cloth.attachments.size();
    std::vector<unsigned char> used(state.restLocal.size(), 0);
    std::vector<ObjectReference> targetReferences;
    std::vector<ControlPointBinding> targetBindings;
    std::unordered_set<std::uint32_t> stableBindingIds;
    targetReferences.reserve(cloth.attachments.size());
    targetBindings.reserve(cloth.attachments.size());
    for (size_t i = 0; i < cloth.attachments.size(); ++i) {
        const auto& attachment = cloth.attachments[i];
        if (attachment.particle < 0 || static_cast<size_t>(attachment.particle) >= used.size()
            || !std::isfinite(attachment.maxDistance) || attachment.maxDistance < 0.0f) {
            return false;
        }
        if (attachment.bindingId != 0 && !stableBindingIds.insert(attachment.bindingId).second) {
            return false;
        }
        const uint32_t particle = static_cast<uint32_t>(attachment.particle);
        if (used[particle]) {
            return false;
        }
        used[particle] = 1;
        std::uint64_t topologySignature = 0;
        std::uint32_t topologyParticleCount = 0;
        if (!ResolveClothTopologyForParticle(source, static_cast<std::uint32_t>(cloth.segments),
                attachment.particle, topologySignature, topologyParticleCount)
            || topologyParticleCount != state.restLocal.size()
            || (attachment.topologySignature != 0
                && attachment.topologySignature != topologySignature)) {
            return false;
        }
        ObjectReference reference = attachment.targetReference;
        if (reference.guid.empty() && attachment.target.IsValid()) {
            // EntityID だけを保存した旧 Cloth の取り付けには、元データを変更せず標準形式の一時参照を組み立てる。
            if (const GameObject* legacyTarget = scene.GetGameObject(attachment.target)) {
                reference.guid = legacyTarget->instanceId;
                reference.id = legacyTarget->GetID();
                reference.sceneGeneration = scene.GetRenderSceneGeneration();
            }
        }
        targetReferences.push_back(std::move(reference));
        targetBindings.push_back({static_cast<std::uint32_t>(i + 1), &targetReferences.back()});
    }
    std::vector<ResolvedControlPoint> resolvedTargets;
    ControlPointResolveStatus resolveStatus = ControlPointResolveStatus::SUCCESS;
    std::uint64_t resolveSignature = 0;
    if (!ResolveControlPointBindings(scene, state.owner, targetBindings, false,
            resolvedTargets, resolveStatus, resolveSignature)) {
        return false;
    }

    // 取り付けごとに、対象の姿勢が有限で正規化されていることを確かめ、取り付けの中心を求める。
    for (size_t i = 0; i < cloth.attachments.size(); ++i) {
        const auto& attachment = cloth.attachments[i];
        const ResolvedControlPoint& target = resolvedTargets[i];
        const auto& q = target.worldRotation;
        const float values[]{q.x, q.y, q.z, q.w,
            target.worldScale.x, target.worldScale.y, target.worldScale.z};
        for (float value : values) if (!std::isfinite(value)) return false;
        if (std::abs(q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w - 1.0f) > 0.01f
            || target.worldScale.x <= 0.0001f || target.worldScale.y <= 0.0001f
            || target.worldScale.z <= 0.0001f) {
            return false;
        }
        const Vector3 scaledOffset{attachment.localPosition.x * target.worldScale.x,
            attachment.localPosition.y * target.worldScale.y,
            attachment.localPosition.z * target.worldScale.z};
        const Vector3 center = target.worldPosition + target.worldRotation * scaledOffset;
        if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)) {
            return false;
        }
        const uint32_t particle = static_cast<uint32_t>(attachment.particle);
        const Vector3 previous = reuse ? state.attachmentCenters[i]
            : (attachment.maxDistance == 0.0f ? state.solver.Positions()[particle] : center);
        result.push_back({particle, previous, center, attachment.maxDistance});
    }
    // スキニングを使う設定のときは、アセットの重みと、対象のレンダラーが使えることを確かめる。
    if (cloth.useSkinning) {
        // スキン対象とクロスのソースが有効で、頂点数が合うことを確かめる。
        if (!source || source->skinWeights.size() != state.restLocal.size()
            || !std::isfinite(cloth.skinMaxDistance) || cloth.skinMaxDistance < 0.0f) {
            return false;
        }
        const auto* owner = scene.GetGameObject(cloth.skinTarget);
        const auto* renderer = scene.GetComponent<SkinnedMeshRenderer>(cloth.skinTarget);
        if (!owner || !owner->activeInHierarchy() || !renderer || !renderer->model || !renderer->model->skeleton) {
            return false;
        }
        const auto& skeleton = *renderer->model->skeleton;
        std::vector<math::Matrix4> boneWorld;
        // ソースが使う各ボーンのワールド行列を集める。
        for (const auto& sourceBone : source->skinBones) {
            int node = -1;
            bool found = false;
            for (const auto& bone : skeleton.bones) {
                if (bone.name != sourceBone.name) {
                    continue;
                }
                if (found) {
                    return false;
                }
                found = true;
                node = bone.nodeIndex;
            }
            if (!found || node < 0 || static_cast<size_t>(node) >= renderer->nodeEntities.size()) {
                return false;
            }
            const auto* bone = scene.GetGameObject(renderer->nodeEntities[node]);
            if (!bone || !bone->activeInHierarchy()) {
                return false;
            }
            const auto& t = bone->transform;
            const auto& q = t.worldRotation;
            const float norm = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
            if (!std::isfinite(norm) || std::abs(norm - 1.0f) > 0.01f
                || t.worldScale.x <= 0.0001f || t.worldScale.y <= 0.0001f || t.worldScale.z <= 0.0001f) {
                return false;
            }
            boneWorld.push_back(math::Matrix4::TRS(t.worldPosition, t.worldRotation, t.worldScale));
        }
        // ボーン行列から、各粒子のスキン位置を求める。
        if (!asset::EvaluateClothSkinning(*source, boneWorld, skinCenters)) {
            return false;
        }
        // 固定された粒子を記録する。
        std::vector<bool> pinned(state.restLocal.size(), false);
        for (uint32_t pin : state.pins) {
            pinned[pin] = true;
        }
        const bool reuseSkin = state.appliedSkinTarget == cloth.skinTarget
            && state.appliedSkinMaxDistance == cloth.skinMaxDistance && state.skinCenters.size() == skinCenters.size()
            && state.appliedMaxDistances == cloth.maxDistances;
        // スキン位置を、粒子の目標位置と最大移動距離へ反映する。
        for (uint32_t particle = 0; particle < skinCenters.size(); ++particle) {
            if (used[particle]) {
                continue;
            }
            const float radius = pinned[particle] ? 0.0f : (distances[particle] >= 0 ? distances[particle] : cloth.skinMaxDistance);
            // 明示 attachment から戻る固定点も、古いスキン中心ではなく実際の位置から補間する。
            const Vector3 previous = radius == 0.0f ? state.solver.Positions()[particle]
                : (reuseSkin ? state.skinCenters[particle] : skinCenters[particle]);
            result.push_back({particle, previous, skinCenters[particle], radius});
        }
    } else if (!cloth.maxDistances.empty()) {
        // スキンを使わない場合は、持ち主の姿勢を基準に、最大移動距離を持つ粒子の位置を求める。
        const auto* owner = scene.GetGameObject(state.owner);
        if (!owner) {
            return false;
        }
        for (uint32_t pin : state.pins) {
            used[pin] = 1;
        }
        // 固定点からの距離を、最大移動距離へ反映する。
        for (uint32_t particle = 0; particle < distances.size(); ++particle) {
            if (used[particle] || distances[particle] < 0) {
                continue;
            }
            const auto center = ToWorld(owner->transform,state.restLocal[particle]);
            const auto previous = distances[particle] == 0 ? state.solver.Positions()[particle] : center;
            result.push_back({particle,previous,center,distances[particle]});
        }
    }
    return true;
}

struct ClothContacts {
    std::vector<physics::ClothContact> shapes;
    std::vector<physics::RigidBody*> bodies;
    std::vector<ClothColliderPose> poses;
};
/// @see https://graphics.stanford.edu/papers/cloth-sig02/cloth.pdf Contact and Friction: 接触面との相対速度。
ClothContacts Contacts(Scene& scene, const ClothComponent& cloth, EntityID owner, physics::World& world, float dt)
{
    ClothContacts result;
    const auto* clothGo = scene.GetGameObject(owner);
    // 布が衝突できる相手の判定。レイヤーが範囲内で、布の衝突マスクと物理ワールドの衝突表の両方に合うものだけを受け付ける。
    const auto accepts = [&](const GameObject& go) {
        return go.layer >= 0 && go.layer < 32 && (cloth.collisionMask & (1u<<go.layer))
            && clothGo && world.LayersCollide(clothGo->layer,go.layer);
    };
    // 接触 1 件を結果へ追加する。相手の剛体 (自身か、指定時は親) があればその速度と逆質量を使い、
    // 無い (静的な) 相手は前フレームの姿勢との差から速度と角速度を推定する。
    const auto append = [&](physics::ClothContact contact, GameObject& go, bool attachToParentBody) {
        physics::RigidBody* body = nullptr;
        if (const auto* rb = go.GetComponent<RigidBodyComponent>(); rb && rb->enabled) {
            body = rb->rigidBody.get();
        }
        if (!body && attachToParentBody)
            for (auto* parent = go.GetParent(); parent; parent = parent->GetParent()) {
                const auto* rb = parent->GetComponent<RigidBodyComponent>();
                if (rb && rb->enabled && rb->rigidBody) {
                    body = rb->rigidBody.get();
                    break;
                }
            }
        contact.rotationCenter = go.transform.worldPosition;
        if (body && !body->IsStatic()) {
            contact.rotationCenter = body->GetPosition();
            contact.velocity = body->GetVelocity();
            contact.angularVelocity = body->GetAngularVelocity();
            if (cloth.twoWayCoupling && body->GetMass() > 0) {
                contact.inverseMass = 1.0f/body->GetMass();
                const Vector3 columns[]{body->ApplyInvInertia({1,0,0}),body->ApplyInvInertia({0,1,0}),body->ApplyInvInertia({0,0,1})};
                for (int col = 0; col < 3; ++col) {
                    contact.inverseInertia.m[0][col] = columns[col].x;
                    contact.inverseInertia.m[1][col] = columns[col].y;
                    contact.inverseInertia.m[2][col] = columns[col].z;
                }
            }
        } else {
            const auto previous = std::find_if(cloth.runtime.colliderPoses.begin(), cloth.runtime.colliderPoses.end(),
                [&](const auto& pose) { return pose.entity == go.GetID(); });
            if (previous != cloth.runtime.colliderPoses.end()
                && (contact.rotationCenter-previous->position).Length() <= cloth.teleportDistance) {
                contact.velocity = (contact.rotationCenter-previous->position)/dt;
                auto rotation = go.transform.worldRotation*previous->rotation.Inverse();
                if (rotation.w < 0) {
                    rotation.x = -rotation.x;
                    rotation.y = -rotation.y;
                    rotation.z = -rotation.z;
                    rotation.w = -rotation.w;
                }
                const Vector3 axis{rotation.x,rotation.y,rotation.z};
                const float length = axis.Length();
                if (length > 1.0e-6f) {
                    contact.angularVelocity = axis*(2.0f*std::atan2(length,rotation.w)/(length*dt));
                }
            }
        }
        result.poses.push_back({go.GetID(),go.transform.worldPosition,go.transform.worldRotation});
        result.shapes.push_back(contact);
        result.bodies.push_back(contact.inverseMass > 0 ? body : nullptr);
    };
    // 地面の平面、球コライダー、カプセルコライダーの順に接触形状を集める。球・カプセルは自身と無効・トリガーを除く。
    // 地面との接触を追加する。
    if (cloth.groundEnabled) {
        physics::ClothContact contact;
        contact.type = physics::ClothContactType::PLANE;
        contact.offset = cloth.groundHeight;
        result.shapes.push_back(contact);
        result.bodies.push_back(nullptr);
    }
    // 球コライダーとの接触を追加する。
    if (cloth.collideWithSpheres) {
        for (EntityID id : scene.GetEntities<SphereColliderComponent>()) {
            auto* go = scene.GetGameObject(id);
            const auto* col = scene.GetComponent<SphereColliderComponent>(id);
            if (id == owner || !go || !go->activeInHierarchy() || !col->enabled || col->isTrigger || !accepts(*go)) {
                continue;
            }
            physics::ClothContact contact;
            contact.a = ColliderWorldCenter(*go, *col);
            const Vector3 scale = go->transform.worldScale;
            contact.radius = col->radius * std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
            append(contact,*go,col->attachToParentBody);
        }
    }
    // カプセルコライダーとの接触を追加する。
    if (cloth.collideWithCapsules) {
        for (EntityID id : scene.GetEntities<CapsuleColliderComponent>()) {
            auto* go = scene.GetGameObject(id);
            const auto* col = scene.GetComponent<CapsuleColliderComponent>(id);
            if (id == owner || !go || !go->activeInHierarchy() || !col->enabled || col->isTrigger || !accepts(*go)) {
                continue;
            }
            physics::ClothContact contact;
            contact.type = physics::ClothContactType::CAPSULE;
            const Vector3 scale = go->transform.worldScale;
            const Vector3 center = ColliderWorldCenter(*go, *col);
            const Vector3 axis = go->transform.worldRotation * Vector3{0, col->halfHeight * std::abs(scale.y), 0};
            contact.a = center - axis;
            contact.b = center + axis;
            contact.radius = col->radius * std::max(std::abs(scale.x), std::abs(scale.z));
            append(contact,*go,col->attachToParentBody);
        }
    }
    return result;
}

} // namespace

ComponentAccess ClothSystem::GetAccess() const
{
    return ComponentAccess{}.Reads<Transform, TargetPointComponent, SphereColliderComponent, CapsuleColliderComponent, SkinnedMeshRenderer, FlowField>().Writes<ClothComponent, RigidBodyComponent>();
}
OrderingHints ClothSystem::GetOrder() const { return OrderingHints{}.After<PhysicsSystem>(); }
void ClothSystem::Update(SystemContext& ctx)
{
    if (!ctx.simulating) {
        return;
    }
    // 固定ステップが不正な値のときはソルバーを進めない (発散を避ける)。
    if (!std::isfinite(ctx.fixedDt) || ctx.fixedDt <= 0 || ctx.fixedDt > 0.1f) {
        return;
    }
    // 布同士の相互衝突は全布のステップ後にまとめて解くため、参加する布をここへ集める。
    std::vector<physics::ClothInteraction> participants;
    std::vector<std::vector<physics::ClothMotionConstraint>> participantMotion;
    const auto entities = ctx.scene.GetEntities<ClothComponent>();
    participantMotion.reserve(entities.size());
    for (EntityID id : entities) {
        auto* go = ctx.scene.GetGameObject(id);
        auto* cloth = ctx.scene.GetComponent<ClothComponent>(id);
        if (!go || !go->activeInHierarchy() || !cloth->enabled) {
            continue;
        }
        // 範囲外の設定値は失敗として記録し、その布は飛ばす (ソルバーへ不正値を渡さない)。
        if (go->layer < 0 || go->layer >= 32 || !std::isfinite(cloth->interCollisionDistance) || cloth->interCollisionDistance < 0 || cloth->interCollisionDistance > 100 || (cloth->interCollisionDistance > 0 && cloth->interCollisionDistance < 1.0e-6f)) {
            Fail(*cloth);
            continue;
        }
    // 実行時状態をアセットと同期し、取り付け先への追従拘束 (motion) を現在の姿勢から作る。
        const asset::ClothAsset* source = nullptr;
        if (!SyncClothRuntime(*cloth, go->transform, false, &source)) {
            continue;
        }
        auto& state = cloth->runtime;
        state.owner = id;
        state.ownerScene = &ctx.scene;
        std::vector<physics::ClothMotionConstraint> motion;
        std::vector<Vector3> skinCenters;
        if (!MotionConstraints(ctx.scene, *cloth, motion, skinCenters, source)) {
            Fail(*cloth);
            continue;
        }
        // ステップ前の頂点位置を控え、ピン頂点の目標を現在のワールド姿勢へ合わせる。
        state.previous = state.solver.Positions();
        for (uint32_t pin : state.pins)
            if (!state.solver.SetPinTarget(pin, ToWorld(go->transform, state.restLocal[pin]))) {
                Fail(*cloth);
            }
        // 衝突形状と風を集めて 1 ステップ進める。失敗した布は Fail で記録する。
        const auto contacts = Contacts(ctx.scene, *cloth, id, ctx.world, ctx.fixedDt);
        const auto wind = MakeFlowSampler(ctx.scene.FlowFrame(),
            {cloth->receiveFlowFields, cloth->flowFieldChannels}, ctx.time);
        if (!state.solver.Step(ctx.fixedDt, contacts.shapes, motion, wind)) {
            Fail(*cloth);
        }
        else {
            // 成功したら、次フレームの再構築判定に使う適用済みの設定とコライダー姿勢を記録する。
            state.failed = false;
            state.appliedAttachments = cloth->attachments;
            state.attachmentCenters.clear();
            for (size_t i = 0; i < cloth->attachments.size(); ++i) {
                state.attachmentCenters.push_back(motion[i].center);
            }
            state.skinCenters = std::move(skinCenters);
            state.appliedSkinTarget = cloth->skinTarget;
            state.appliedSkinMaxDistance = cloth->skinMaxDistance;
            state.appliedMaxDistances = cloth->maxDistances;
            state.colliderPoses = contacts.poses;
            // 布が受けた接触の反力を、相手の剛体へ衝撃として返す。
            const auto& responses = state.solver.ContactResponses();
            for (size_t i = 0; i < contacts.bodies.size(); ++i) if (auto* body = contacts.bodies[i]) {
                if (responses[i].impulse.LengthSq() > 0) {
                    body->ApplyImpulse(responses[i].impulse);
                }
                if (responses[i].angularImpulse.LengthSq() > 0) {
                    body->ApplyAngularImpulse(responses[i].angularImpulse);
                }
            }
            // 相互衝突を使う布は、物理ワールドで衝突し合えるレイヤーだけを残したマスクで参加者へ登録する。
            if (cloth->interCollisionDistance != 0) {
                uint32_t mask = cloth->collisionMask;
                for (int layer = 0; layer < 32; ++layer)
                    if (!ctx.world.LayersCollide(go->layer,layer)) {
                        mask &= ~(1u<<layer);
                    }
                participantMotion.push_back(std::move(motion));
                participants.push_back({&state.solver,cloth->interCollisionDistance,static_cast<uint32_t>(go->layer),mask,
                    participantMotion.back(),cloth->interCollisionFaces,cloth->interContinuousCollision});
            }
        }
        state.lastOrigin = go->transform.worldPosition;
    }
    // 全布のステップが済んだ後で布同士の衝突を解く。失敗したら相互衝突を使う布を失敗扱いにする。
    if (!physics::ClothSolver::SolveInterCollision(participants,ctx.fixedDt))
        for (EntityID id : entities) {
            auto* cloth = ctx.scene.GetComponent<ClothComponent>(id);
            if (cloth && cloth->interCollisionDistance != 0) {
                Fail(*cloth);
            }
        }
}

ComponentAccess ClothRenderSystem::GetAccess() const { return ComponentAccess{}.Unrestricted(); }
OrderingHints ClothRenderSystem::GetOrder() const
{
    return OrderingHints{}.After<TransformLateUpdate>().After<RuntimeMeshSystem>();
}
void ClothRenderSystem::Update(SystemContext& ctx)
{
    if (!ctx.resources) {
        return;
    }
    for (EntityID id : ctx.scene.GetEntities<ClothComponent>()) {
        auto* go = ctx.scene.GetGameObject(id);
        auto* cloth = ctx.scene.GetComponent<ClothComponent>(id);
        if (!go || !cloth) {
            continue;
        }
        auto* meshRenderer = go->GetComponent<MeshRenderer>();
        if (!go->activeInHierarchy() || !cloth->enabled) {
            if (meshRenderer && meshRenderer->mesh == cloth->runtimeMesh.Current()) {
                meshRenderer->enabled = false;
            }
            cloth->runtime.initialized = false;
            continue;
        }
        (void)PrepareRuntimeMesh(ctx.scene, id, cloth->runtimeMesh, *ctx.resources);
        if (!SyncClothRuntime(*cloth, go->transform, !ctx.playing && !ctx.simulating)) {
            if (meshRenderer && meshRenderer->mesh == cloth->runtimeMesh.Current()) {
                meshRenderer->enabled = false;
            }
            continue;
        }
        auto& state = cloth->runtime;
        state.ownerScene = &ctx.scene;
        state.owner = id;
        const auto& positions = state.solver.Positions();
        const float alpha = ctx.simulating ? std::clamp(ctx.interpolationAlpha, 0.0f, 1.0f) : 1.0f;
        if (!state.renderBindings.empty()) {
            std::vector<Vector3> local(positions.size()), rendered;
            for (size_t i = 0; i < local.size(); ++i) {
                local[i] = ToLocal(go->transform,Vector3::Lerp(state.previous[i],positions[i],alpha));
            }
            if (!asset::EvaluateClothRenderBindings(state.renderBindings, state.restLocal, local, rendered)) {
                Fail(*cloth);
                continue;
            }
            for (size_t i = 0; i < rendered.size(); ++i) {
                state.mesh.Vertices()[i].position = rendered[i];
            }
        } else for (size_t i = 0; i < state.renderToParticle.size(); ++i) {
            const uint32_t particle = state.renderToParticle[i];
            state.mesh.Vertices()[i].position = ToLocal(go->transform, Vector3::Lerp(state.previous[particle], positions[particle], alpha));
        }
        state.mesh.RecalculateNormals();
        state.mesh.RecalculateTangents();
        if (!UploadRuntimeMesh(cloth->runtimeMesh, *ctx.resources, state.mesh.Vertices(), state.mesh.Indices())) {
            continue;
        }
        if (!meshRenderer) {
            meshRenderer = &go->AddComponent<MeshRenderer>();
        }
        meshRenderer->mesh = cloth->runtimeMesh.Current();
        meshRenderer->enabled = true;
        // 空の参照なら同じ GameObject の既存 Material を使用する。
        if (!cloth->materialPath.empty() && state.appliedMaterial != cloth->materialPath) {
            auto* material = go->GetComponent<MaterialComponent>();
            if (!material) {
                material = &go->AddComponent<MaterialComponent>();
            }
            material->SetMaterialPath(cloth->materialPath);
            state.appliedMaterial = cloth->materialPath;
        }
    }
}
}
