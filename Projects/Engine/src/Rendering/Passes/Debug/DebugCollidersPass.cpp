/// @file    DebugCollidersPass.cpp
/// @brief   コライダーのワイヤーフレームを、シミュレーションでの扱われ方で色分けして描く。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "DebugPasses.hpp"
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Rendering/ColliderDebugFilter.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Physics/WheelColliderComponent.hpp>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
#include <Engine/Scene/Systems/Physics/ColliderSync.hpp>
#include <Physics/Collision/Shapes/CylinderCollider.hpp>
#include <Physics/Debug/ColliderDebugGeometryCache.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cstddef>

namespace fbzz::scene {

std::string_view DebugCollidersPass::Name() const
{
    return "DebugColliders";
}

namespace {

constexpr float HIDDEN_OPACITY = 0.28f; ///< シーンの物に隠れた線の濃さ。位置は読めて、手前の線とは見分けられる値。
constexpr float MESH_SURFACE_OPACITY = 0.30f; ///< メッシュの面の格子の濃さ。輪郭より控えめにして、形の角を目立たせる。
constexpr float TERRAIN_SURFACE_OPACITY = 0.55f; ///< 地形の格子の濃さ。地形は格子そのものが形を表す。
constexpr float SELECTED_BRIGHTNESS = 0.45f; ///< 選択した物の色を白へ寄せる割合。
constexpr float MIN_VISIBLE_RATIO = 0.0015f; ///< 大きさと距離の比がこれより小さい物は、1 画素ほどにしか見えないので省く。

/// 全てのコライダーの描画で共通に使う、このフレームの視点。
struct ColliderDrawView {
    physics::ColliderDebugView geometry; ///< 線を作るときに使う視点と範囲。
    math::Frustum frustum; ///< カメラの視錐台。
    ColliderDebugFilter filter; ///< 描く区分の絞り込み。
};

/// @brief コライダーが、シミュレーションで何として扱われているかを調べる。
ColliderDebugState ClassifyCollider(GameObject& go, const ColliderComponent& collider)
{
    if (collider.isTrigger) {
        return ColliderDebugState::TRIGGER;
    }
    GameObject* owner = FindColliderBodyOwner(go, collider);
    GameObject& moved = owner ? *owner : go;
    if (const auto* controller = moved.GetComponent<CharacterControllerComponent>(); controller && controller->enabled) {
        return ColliderDebugState::CHARACTER;
    }
    const physics::RigidBody* body = owner ? owner->GetComponent<RigidBodyComponent>()->rigidBody.get() : nullptr;
    if (!body || body->IsStatic()) {
        return ColliderDebugState::STATIC;
    }
    return body->IsSleeping() ? ColliderDebugState::SLEEPING : ColliderDebugState::MOVING;
}

/// @brief 選択した物の色を明るくする。
math::Vector4 HighlightSelected(const math::Vector4& color, bool selected)
{
    if (!selected) {
        return color;
    }
    const auto brighten = [](float value) { return value + (1.0f - value) * SELECTED_BRIGHTNESS; };
    return {brighten(color.x), brighten(color.y), brighten(color.z), color.w};
}

/// @brief 画面に入っていて、点より大きく見えるか。
bool IsWorthDrawing(const physics::AABB& bounds, const ColliderDrawView& view)
{
    const math::Vector3 extents = bounds.Extents();
    if (!view.frustum.IntersectsAABB(bounds.Center(), extents)) {
        return false;
    }
    const float distance = (bounds.Center() - view.geometry.cameraPosition).Length();
    return extents.Length() >= distance * MIN_VISIBLE_RATIO;
}

/// @brief 線の並びを積む。輪郭は濃く、面の格子は薄くする。
void DrawColliderLines(renderer::DebugDraw& draw, const physics::Collider& collider,
                       const physics::ColliderDebugGeometry& geometry, const math::Vector4& color)
{
    const float surfaceOpacity = collider.GetType() == physics::ColliderType::HEIGHT_FIELD
        ? TERRAIN_SURFACE_OPACITY : MESH_SURFACE_OPACITY;
    const math::Vector4 surfaceColor = DebugColorWithAlpha(color, surfaceOpacity);
    // 面の格子を先に積む。後に積む輪郭が、重なった所で勝つ。
    for (std::size_t i = geometry.outlineLineCount; i < geometry.lines.size(); ++i) {
        draw.Line(geometry.lines[i].from, geometry.lines[i].to, surfaceColor);
    }
    for (std::size_t i = 0; i < geometry.outlineLineCount; ++i) {
        draw.Line(geometry.lines[i].from, geometry.lines[i].to, color);
    }
}

/// @brief コライダー 1 個分の線を積む。線の多い形は、視点と形が変わらない間、前のフレームの線を使い回す。
/// @note コライダーの実体は SyncRenderSceneState が描画の前に同期済み (停止中は PhysicsSystem が形状を作らないため)。ここは読むだけ。
void DrawCollider(const DebugLineInputs& in, const physics::Collider& collider, const math::Vector4& color,
                  const ColliderDrawView& view)
{
    if (physics::ColliderDebugGeometryCache::Handles(collider)) {
        auto& cache = in.view.scene.RenderState().ColliderLines();
        DrawColliderLines(in.Draw(), collider, cache.Get(collider, view.geometry), color);
        return;
    }
    DrawColliderLines(in.Draw(), collider, physics::BuildColliderDebugGeometry(collider, view.geometry), color);
}

/// @brief 型 T を持つ全エンティティのうち、絞り込みに合うものを描く。
/// @note 非アクティブな GameObject は物理が同期しないので描かない (消した壁の線が残らないように)。
template<typename T>
void DrawCollidersOfType(const DebugLineInputs& in, const ColliderDrawView& view)
{
    const ColliderDebugFilter& filter = view.filter;
    for (EntityID id : in.view.scene.GetEntities<T>()) {
        GameObject* go = in.view.scene.GetGameObject(id);
        T* col = in.view.scene.GetComponent<T>(id);
        if (!go || !col || !col->enabled || !col->collider || !go->activeInHierarchy()) {
            continue;
        }
        const bool selected = IsSelectedForDebug(*go, in.selection);
        if (filter.selectedOnly && !selected) {
            continue;
        }
        const ColliderDebugState state = ClassifyCollider(*go, *col);
        if (!filter.Shows(state) || !IsWorthDrawing(col->collider->GetAABB(), view)) {
            continue;
        }
        DrawCollider(in, *col->collider, HighlightSelected(ColliderDebugColor(state), selected), view);
    }
}

/// @brief ハブの位置へタイヤの円柱を描く。
void DrawTyre(renderer::DebugDraw& draw, const WheelColliderComponent& wheel, const math::Vector3& hub,
              const math::Quaternion& wheelRotation, const math::Vector4& color)
{
    // 円柱のローカル +Y を、タイヤの車軸であるローカル +X に向ける。
    const auto axleRotation = math::Quaternion::FromAxisAngle(math::Vector3::FORWARD, -math::HALF_PI);
    physics::CylinderCollider tyre(wheel.radius, wheel.width * 0.5f);
    tyre.Update(hub, wheelRotation * axleRotation);
    for (const auto& line : physics::BuildColliderDebugGeometry(tyre).lines) {
        draw.Line(line.from, line.to, color);
    }
}

/// @brief 車輪の寸法と、サスペンションが動く範囲を描く。
/// @note Transform の原点は最も縮んだときのハブ位置。最も伸びた位置のタイヤを薄く重ね、実際の車輪がその間にあることを示す。
void DrawWheelColliders(const DebugLineInputs& in, bool selectedOnly)
{
    constexpr float EXTENDED_OPACITY = 0.4f;
    for (EntityID id : in.view.scene.GetEntities<WheelColliderComponent>()) {
        const GameObject* object = in.view.scene.GetGameObject(id);
        const auto* wheel = in.view.scene.GetComponent<WheelColliderComponent>(id);
        if (!object || !object->activeInHierarchy() || !wheel || !wheel->enabled || !wheel->HasValidDimensions()) {
            continue;
        }
        const bool selected = IsSelectedForDebug(*object, in.selection);
        if (selectedOnly && !selected) {
            continue;
        }

        const Transform& transform = object->transform;
        const math::Vector4 color = HighlightSelected(WHEEL_DEBUG_COLOR, selected);
        DrawTyre(in.Draw(), *wheel, transform.worldPosition, transform.worldRotation, color);
        if (wheel->simulateSuspension && wheel->suspensionTravel > 0.0f) {
            const math::Vector3 extendedHub = transform.worldPosition
                - transform.worldRotation * math::Vector3::UP * wheel->suspensionTravel;
            DrawTyre(in.Draw(), *wheel, extendedHub, transform.worldRotation, DebugColorWithAlpha(color, EXTENDED_OPACITY));
            in.Draw().Line(transform.worldPosition, extendedHub, color);
        }
    }
}

/// @brief 車輪と地形以外のコライダーを、形の絞り込みに従って描く。
void DrawShapeColliders(const DebugLineInputs& in, const ColliderDrawView& view)
{
    const ColliderDebugFilter& filter = view.filter;
    if (filter.meshes) {
        DrawCollidersOfType<MeshColliderComponent>(in, view);
    }
    if (filter.convexHulls) {
        DrawCollidersOfType<ConvexHullColliderComponent>(in, view);
    }
    if (filter.primitives) {
        DrawCollidersOfType<AabbColliderComponent>(in, view);
        DrawCollidersOfType<BoxColliderComponent>(in, view);
        DrawCollidersOfType<SphereColliderComponent>(in, view);
        DrawCollidersOfType<CapsuleColliderComponent>(in, view);
        DrawCollidersOfType<CylinderColliderComponent>(in, view);
    }
}

} // namespace

void DebugCollidersPass::Setup(renderer::PassBuilder& builder) const
{
    DebugOverlayPass::Setup(builder);
    // 隠れた線を薄くするため、シーンの深度を読む。
    builder.Read(renderer::resname::HDR, renderer::PassBuilder::Purpose::DEPTH_READ);
}

bool DebugCollidersPass::IsEnabled(const Inputs& in) const
{
    const DebugViewSettings& debugView = in.view.debugView;
    return debugView.showColliders || debugView.showWheelColliders || debugView.showTerrainCollision;
}

void DebugCollidersPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    const DebugViewSettings& debugView = in.view.debugView;
    in.BeginLines();
    in.DimHiddenLines(m_target, HIDDEN_OPACITY);

    ColliderDrawView view;
    view.frustum = math::Frustum::FromViewProjection(in.core.GetCamera().GetViewProjection());
    view.geometry.cameraPosition = in.core.GetCamera().m_position;
    view.geometry.enabled = true;
    view.geometry.frustum = &view.frustum;
    // 絞り込みは Colliders の表示に付く設定。地形だけ・車輪だけの表示には効かせない。
    if (debugView.showColliders) {
        view.filter = debugView.colliderFilter;
    }

    // 線の多い物から描く。後に描く小さな形が、地形やメッシュの格子に埋もれない。
    if (debugView.showTerrainCollision || (debugView.showColliders && view.filter.terrain)) {
        DrawCollidersOfType<TerrainColliderComponent>(in, view);
    }
    if (debugView.showColliders) {
        DrawShapeColliders(in, view);
    }
    if (debugView.showWheelColliders || (debugView.showColliders && view.filter.wheels)) {
        DrawWheelColliders(in, view.filter.selectedOnly);
    }

    in.Draw().Flush();
    in.view.scene.RenderState().ColliderLines().EndFrame();
}

} // namespace fbzz::scene
