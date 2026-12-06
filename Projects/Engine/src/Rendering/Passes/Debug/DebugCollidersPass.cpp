/// @file    DebugCollidersPass.cpp
/// @brief   コライダーのワイヤーフレームを、トリガー / 剛体の状態で色分けして描く。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "DebugPasses.hpp"
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Physics/WheelColliderComponent.hpp>
#include <Engine/Scene/Systems/Physics/ColliderSync.hpp>
#include <Physics/Collision/Shapes/CylinderCollider.hpp>
#include <Physics/Debug/ColliderDebugGeometry.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>

namespace fbzz::scene {

std::string_view DebugCollidersPass::Name() const { return "DebugColliders"; }

namespace {

/// 破線 1 本ぶんのワールド長 [m] と、1 線分あたりの分割上限。
constexpr float DASH_LENGTH = 0.06f;
constexpr int   DASH_MAX    = 8;

/// @brief これを超える本数のジオメトリ (Mesh / Terrain) は実線で描く。破線にすると頂点が桁で増える。
constexpr std::size_t DASH_LINE_LIMIT = 512;

/// 三角形ワイヤーを実寸で出す半径 [m]。外側は BVH ノードの箱になる。
constexpr float DETAIL_RADIUS = 80.0f;

/// @name 色。静的 = 緑、動く剛体 = 黄、眠っている剛体 = 暗い黄、トリガー = 紫。
///@{
constexpr math::Vector4 kStaticColor   = { 0.10f, 1.00f, 0.35f, 1.0f };
constexpr math::Vector4 kDynamicColor  = { 1.00f, 0.85f, 0.20f, 1.0f };
constexpr math::Vector4 kSleepingColor = { 0.55f, 0.50f, 0.30f, 1.0f };
constexpr math::Vector4 kTriggerColor  = { 0.85f, 0.35f, 1.00f, 1.0f };
///@}

constexpr math::Vector4 WHEEL_COLOR = { 0.25f, 0.8f, 1.0f, 1.0f }; ///< 車輪とサスペンションのワイヤー色。

math::Vector4 CoarseColor(const math::Vector4& color)
{
    return { color.x * 0.7f, color.y * 0.7f, color.z * 0.7f, color.w * 0.6f };
}

/// @brief PhysicsSystem と同じ規則で、コライダーが乗る剛体を探す。無ければ nullptr。
const physics::RigidBody* FindColliderBody(GameObject& go, const ColliderComponent& collider)
{
    const auto usable = [](GameObject& object) -> const physics::RigidBody* {
        auto* rb = object.GetComponent<RigidBodyComponent>();
        return (rb && rb->enabled && rb->rigidBody) ? rb->rigidBody.get() : nullptr;
    };
    if (const physics::RigidBody* body = usable(go)) {
        return body;
    }
    if (!collider.attachToParentBody) {
        return nullptr;
    }
    for (GameObject* parent = go.GetParent(); parent; parent = parent->GetParent())
        if (const physics::RigidBody* body = usable(*parent)) {
            return body;
        }
    return nullptr;
}

math::Vector4 ColliderColor(GameObject& go, const ColliderComponent& collider)
{
    if (collider.isTrigger) {
        return kTriggerColor;
    }
    const physics::RigidBody* body = FindColliderBody(go, collider);
    if (!body || body->IsStatic()) {
        return kStaticColor;
    }
    return body->IsSleeping() ? kSleepingColor : kDynamicColor;
}

/// @brief コライダー 1 個分のワイヤーを積む。
/// @note PrepareCollider を通すのは、停止中は PhysicsSystem (SimOnly) が形状を作らないため。
template<typename T>
void DrawCollider(Scene& scene, GameObject& go, T& collider,
                  renderer::IRenderer& renderer, const physics::ColliderDebugView& view)
{
    if (!collider.enabled) {
        return;
    }
    if (!PrepareCollider(scene, go, collider)) {
        return;
    }

    const physics::ColliderDebugGeometry geometry =
        physics::BuildColliderDebugGeometry(*collider.collider, view);
    const math::Vector4 color = ColliderColor(go, collider);

    // プリミティブは破線。同じ位置のスクリプトの Gizmo (実線) と重なっても両方読める。
    const bool dashed = geometry.lines.size() <= DASH_LINE_LIMIT;
    for (std::size_t i = 0; i < geometry.lines.size(); ++i) {
        const physics::DebugLine& line = geometry.lines[i];
        // detailLineCount 以降は BVH ノードの箱。輪郭として読ませるだけなので落とす。
        const math::Vector4 lineColor = i < geometry.detailLineCount ? color : CoarseColor(color);
        if (dashed) {
            renderer::DebugDraw::LineDashed(renderer, line.from, line.to, lineColor,
                                            DASH_LENGTH, DASH_MAX);
        }
        else {
            renderer::DebugDraw::Line(renderer, line.from, line.to, lineColor);
        }
    }
}

/// @brief 型 T を持つ全エンティティを描く。走査は PhysicsSystem と同じ Entity span から。
/// @note 非アクティブな GO は物理が同期しないので描かない (消した壁のワイヤーが残らないように)。
template<typename T>
void DrawCollidersOfType(RenderPassContext& ctx, const physics::ColliderDebugView& view)
{
    for (EntityID id : ctx.scene.GetEntities<T>()) {
        GameObject* go = ctx.scene.GetGameObject(id);
        T* col = ctx.scene.GetComponent<T>(id);
        if (!go || !col || !go->activeInHierarchy()) {
            continue;
        }
        DrawCollider(ctx.scene, *go, *col, ctx.renderer, view);
    }
}

/// @brief 車輪のタイヤ寸法と、有効なサスペンションのレイの範囲を描く。
/// @param[in,out] ctx Scene View のシーンとデバッグ描画先。
void DrawWheelColliders(RenderPassContext& ctx)
{
    // 円柱のローカル +Y を、タイヤの車軸であるローカル +X に向ける。
    const auto axleRotation = math::Quaternion::FromAxisAngle(math::Vector3::FORWARD, -math::HALF_PI);
    for (EntityID id : ctx.scene.GetEntities<WheelColliderComponent>()) {
        const GameObject* object = ctx.scene.GetGameObject(id);
        const auto* wheel = ctx.scene.GetComponent<WheelColliderComponent>(id);
        if (!object || !object->activeInHierarchy() || !wheel || !wheel->enabled) {
            continue;
        }
        if (!wheel->HasValidDimensions()) {
            continue;
        }

        const Transform& transform = object->transform;
        const float halfWidth = wheel->width / 2;
        physics::CylinderCollider tyre(wheel->radius, halfWidth);
        tyre.Update(transform.worldPosition, transform.worldRotation * axleRotation);
        const auto geometry = physics::BuildColliderDebugGeometry(tyre);
        for (const auto& line : geometry.lines) {
            renderer::DebugDraw::Line(ctx.renderer, line.from, line.to, WHEEL_COLOR);
        }

        if (wheel->simulateSuspension && wheel->suspensionTravel > 0.0f) {
            const auto rayEnd = transform.worldPosition
                - transform.worldRotation * math::Vector3::UP * (wheel->radius + wheel->suspensionTravel);
            renderer::DebugDraw::LineDashed(ctx.renderer, transform.worldPosition, rayEnd,
                                            WHEEL_COLOR, DASH_LENGTH, DASH_MAX);
        }
    }
}

/// @brief 車輪以外のコライダーを既存の表示設定に従って描く。
/// @param[in,out] ctx Scene View のシーン、表示設定、デバッグ描画先。
void DrawStandardColliders(RenderPassContext& ctx)
{
    // この視点を見るのは BVH コライダー (Mesh / Terrain) だけ。
    physics::ColliderDebugView view;
    view.cameraPosition = ctx.camera.m_position;
    view.detailRadius   = DETAIL_RADIUS;
    view.enabled        = true;

    DrawCollidersOfType<AabbColliderComponent>(ctx, view);
    DrawCollidersOfType<BoxColliderComponent>(ctx, view);
    DrawCollidersOfType<SphereColliderComponent>(ctx, view);
    DrawCollidersOfType<CapsuleColliderComponent>(ctx, view);
    DrawCollidersOfType<CylinderColliderComponent>(ctx, view);
    DrawCollidersOfType<MeshColliderComponent>(ctx, view);
    DrawCollidersOfType<ConvexHullColliderComponent>(ctx, view);
    // showTerrainCollision 中は TerrainCollisionDebugPass が同じ線を描くので譲る。
    if (!ctx.debugView.showTerrainCollision) {
        DrawCollidersOfType<TerrainColliderComponent>(ctx, view);
    }
}

} // namespace

bool DebugCollidersPass::IsEnabled(const RenderPassContext& ctx) const
{
    return ctx.debugView.showColliders || ctx.debugView.showWheelColliders;
}

void DebugCollidersPass::Execute(renderer::PassResources&, RenderPassContext& ctx)
{
    renderer::DebugDraw::BeginFrame(ctx.renderer, ctx.resources, ctx.camera.GetGpuViewProjection());

    if (ctx.debugView.showColliders) {
        DrawStandardColliders(ctx);
    }
    // 同じ場所に車体などのコライダーがあるときも、車輪の線が読めるように最後に描く。
    DrawWheelColliders(ctx);

    renderer::DebugDraw::Flush();
}

} // namespace fbzz::scene
