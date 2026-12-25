/// @file    ViewportSceneGizmos.cpp
/// @brief   Scene View のコンポーネントアイコン・選択物の範囲ワイヤー・3D Gizmo。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include "ViewportCommon.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Editor/Inspector/Authoring/TransformAuthoringValues.hpp>
#include <Editor/Scene/Editing/SceneEditUtils.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Viewport/ViewportCamera.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Panels/Authoring/WorldAuthoringPanel.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Scene/Components/Audio/AudioListenerComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSpatialComponents.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Components/Physics/JointComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Rendering/PostProcessVolumeComponent.hpp>
#include <Engine/Scene/Components/Physics/VolumeComponent.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Water/Surface/WaterZoneSnapshot.hpp>
#include <Engine/Scene/Components/Environment/WeatherComponent.hpp>
#include <Engine/Scene/Components/World/WorldPcgAuthoringComponent.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <cmath>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::editor {

namespace {



/// @brief TargetPoint のワールドポーズが、ImGuizmo の行列演算を安全に駆動できるかを検査する。
bool IsFiniteTargetPointPose(const scene::Transform& transform)
{
    const auto& position = transform.worldPosition;
    const auto& rotation = transform.worldRotation;
    const auto& scale = transform.worldScale;
    const float rotationLengthSq = rotation.x * rotation.x + rotation.y * rotation.y
        + rotation.z * rotation.z + rotation.w * rotation.w;
    return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)
        && std::isfinite(rotationLengthSq) && rotationLengthSq > 1e-12f
        && std::isfinite(scale.x) && std::isfinite(scale.y) && std::isfinite(scale.z)
        && std::abs(scale.x) > 1e-6f && std::abs(scale.y) > 1e-6f && std::abs(scale.z) > 1e-6f;
}

/// @brief 進行中の変換ジェスチャーの状態と、確定またはロールバックに要るシーンの値。
struct GizmoEdit {
    scene::Scene* scene = nullptr; ///< 編集対象のシーン。借用で、所有は Editor 側。
    uint64_t sceneGeneration = 0; ///< ジェスチャー開始時のシーン世代。変わったら編集を破棄する。
    std::vector<scene::EntityID> selection; ///< ジェスチャー開始時の選択エンティティ。
    std::vector<scene::EntityID> entityIds; ///< 実際に変換を適用するエンティティ。
    std::vector<std::string> instanceIds; ///< entityIds に対応するインスタンス ID。
    std::vector<scene::Transform> before; ///< ジェスチャー開始時の Transform。ロールバックと Undo の元値。
    std::vector<scene::Transform> lastApplied; ///< 直前のフレームで適用した Transform。
    std::vector<math::Vector3> startWorldScale; ///< ジェスチャー開始時のワールドスケール。
    std::vector<math::Matrix4> startWorld; ///< ジェスチャー開始時のワールド行列。
    std::vector<bool> applyDelta; ///< エンティティごとに、ギズモの差分を適用するか。
    math::Matrix4 gizmoStartWorldInv = math::Matrix4::Identity(); ///< ジェスチャー開始時のギズモのワールド行列の逆行列。
    EditorContext::GizmoMode mode = EditorContext::GizmoMode::Translate; ///< 操作の種別 (移動・回転・拡縮)。
    EditorContext::GizmoSpace space = EditorContext::GizmoSpace::World; ///< 操作の座標系 (ワールド・ローカル)。
    EditorContext::GizmoPivot pivot = EditorContext::GizmoPivot::Pivot; ///< 回転・拡縮の基準点の取り方。
    math::Matrix4 playGizmoWorld = math::Matrix4::Identity(); ///< Play 中の編集で使うギズモのワールド行列。
    bool playPoseChanged = false; ///< Play 中のポーズを変更したなら true。
    bool temporary = false; ///< Play 用の一時シーンへの編集なら true。
    bool active = false; ///< ジェスチャーが進行中なら true。
};

/// @return ビューポートの通常の変換ギズモが使う、共有のジェスチャー状態。
GizmoEdit& ActiveGizmoEdit()
{
    static GizmoEdit edit;
    return edit;
}

/// @brief 変更されていないプレビュー値をロールバックし、現在のギズモのジェスチャーを無効にする。
/// @note ジェスチャー中に別途変更された対象には触れない。
void CancelGizmoEdit(EditorContext& ctx, int& lastOp, int& lastMode,
                     bool& prevOver, bool& prevUsing)
{
    auto& edit = ActiveGizmoEdit();
    bool restored = false;
    const bool sameScene = ctx.activeScene && edit.scene == ctx.activeScene
        && edit.sceneGeneration == ctx.activeScene->GetRenderSceneGeneration();
    if (edit.active && !edit.temporary && sameScene) {
        for (std::size_t i = 0; i < edit.entityIds.size()
             && i < edit.instanceIds.size() && i < edit.before.size()
             && i < edit.lastApplied.size(); ++i) {
            scene::GameObject* target = ctx.activeScene->GetGameObject(edit.entityIds[i]);
            if (!target || target->instanceId != edit.instanceIds[i]
                || ctx.activeScene->FindByGuid(edit.instanceIds[i]) != target
                || !TransformAuthoringValuesEqual(target->transform, edit.lastApplied[i])) {
                continue;
            }
            target->transform = edit.before[i];
            restored = true;
        }
    }
    if (restored && ctx.markSceneDirty) {
        ctx.markSceneDirty();
    }
    edit = {};
    prevOver = false;
    prevUsing = false;
    lastOp = -1;
    lastMode = -1;
    ImGuizmo::Enable(false);
    ImGuizmo::Enable(true);
}

/// @brief 行優先ワールド行列をローカル TRS に分解して transform へ書き戻す。
/// @note ImGuizmo の Euler 分解はエンジンのクォータニオン規約と符号・手系が合わないため、行列から直接 TRS を取り出す。
void ApplyWorldRowToTransform(scene::GameObject& go, const math::Matrix4& worldRow)
{
    math::Matrix4 localRow = worldRow;
    if (scene::GameObject* parent = go.GetParent()) {
        const math::Matrix4 parentInv = math::Matrix4::Inverse(parent->transform.GetWorldMatrix());
        localRow = parentInv * worldRow;
    }

    const float sx = std::sqrt(localRow.m[0][0]*localRow.m[0][0] + localRow.m[1][0]*localRow.m[1][0] + localRow.m[2][0]*localRow.m[2][0]);
    const float sy = std::sqrt(localRow.m[0][1]*localRow.m[0][1] + localRow.m[1][1]*localRow.m[1][1] + localRow.m[2][1]*localRow.m[2][1]);
    const float sz = std::sqrt(localRow.m[0][2]*localRow.m[0][2] + localRow.m[1][2]*localRow.m[1][2] + localRow.m[2][2]*localRow.m[2][2]);

    math::Matrix4 rotMat = math::Matrix4::Identity();
    if (!math::NearlyZero(sx)) {
        rotMat.m[0][0] = localRow.m[0][0]/sx;
        rotMat.m[1][0] = localRow.m[1][0]/sx;
        rotMat.m[2][0] = localRow.m[2][0]/sx;
    }
    if (!math::NearlyZero(sy)) {
        rotMat.m[0][1] = localRow.m[0][1]/sy;
        rotMat.m[1][1] = localRow.m[1][1]/sy;
        rotMat.m[2][1] = localRow.m[2][1]/sy;
    }
    if (!math::NearlyZero(sz)) {
        rotMat.m[0][2] = localRow.m[0][2]/sz;
        rotMat.m[1][2] = localRow.m[1][2]/sz;
        rotMat.m[2][2] = localRow.m[2][2]/sz;
    }

    go.transform.position = { localRow.m[0][3], localRow.m[1][3], localRow.m[2][3] };
    go.transform.scale    = { sx, sy, sz };
    go.transform.rotation = math::Quaternion::FromMatrix4(rotMat);
}

/// @brief TargetPoint の回転を適用する。ローカル位置と符号付きスケールは保つ。
/// @note クォータニオンを取り出す前に、ワールド行列の各列を、捕捉した符号付きスケールで割る。
bool ApplySingleTargetPointRotation(scene::GameObject& go, const math::Matrix4& worldRow,
                                    const math::Vector3& signedWorldScale)
{
    if (std::abs(signedWorldScale.x) < 1e-6f || std::abs(signedWorldScale.y) < 1e-6f
        || std::abs(signedWorldScale.z) < 1e-6f) {
        return false;
    }
    math::Matrix4 rotation = math::Matrix4::Identity();
    rotation.m[0][0] = worldRow.m[0][0] / signedWorldScale.x;
    rotation.m[1][0] = worldRow.m[1][0] / signedWorldScale.x;
    rotation.m[2][0] = worldRow.m[2][0] / signedWorldScale.x;
    rotation.m[0][1] = worldRow.m[0][1] / signedWorldScale.y;
    rotation.m[1][1] = worldRow.m[1][1] / signedWorldScale.y;
    rotation.m[2][1] = worldRow.m[2][1] / signedWorldScale.y;
    rotation.m[0][2] = worldRow.m[0][2] / signedWorldScale.z;
    rotation.m[1][2] = worldRow.m[1][2] / signedWorldScale.z;
    rotation.m[2][2] = worldRow.m[2][2] / signedWorldScale.z;
    const math::Quaternion worldRotation = math::Quaternion::FromMatrix4(rotation).Normalized();
    const scene::GameObject* parent = go.GetParent();
    go.transform.rotation = parent
        ? (parent->transform.worldRotation.Inverse() * worldRotation).Normalized()
        : worldRotation;
    scene::FlushWorldTransforms(go);
    return true;
}

/// @brief TargetPoint のスケールを適用する。ローカル位置・回転・スケールの符号は保つ。
void ApplySingleTargetPointScale(scene::GameObject& go, const math::Matrix4& worldRow,
                                 const scene::Transform& before)
{
    const scene::GameObject* parent = go.GetParent();
    const math::Vector3 parentScale = parent ? parent->transform.worldScale : math::Vector3::ONE;
    const auto scaledAxis = [](float x, float y, float z, float parentAxis, float originalLocal) {
        const float parentMagnitude = std::abs(parentAxis);
        if (parentMagnitude < 1e-6f) {
            return 0.0f;
        }
        const float sign = std::signbit(originalLocal) ? -1.0f : 1.0f;
        return sign * std::sqrt(x * x + y * y + z * z) / parentMagnitude;
    };
    go.transform.position = before.position;
    go.transform.rotation = before.rotation;
    go.transform.scale = {
        scaledAxis(worldRow.m[0][0], worldRow.m[1][0], worldRow.m[2][0], parentScale.x, before.scale.x),
        scaledAxis(worldRow.m[0][1], worldRow.m[1][1], worldRow.m[2][1], parentScale.y, before.scale.y),
        scaledAxis(worldRow.m[0][2], worldRow.m[1][2], worldRow.m[2][2], parentScale.z, before.scale.z),
    };
    scene::FlushWorldTransforms(go);
}

} // namespace

bool WorldToScreen(const math::Vector3& world,
                   const EditorContext& ctx,
                   const ImVec2& vpMin, const ImVec2& vpSize,
                   ImVec2& out)
{
    if (!ctx.editorCamera) {
        return false;
    }
    const math::Matrix4 vp = ctx.editorCamera->GetProjectionMatrix()
                           * ctx.editorCamera->GetViewMatrix();
    return WorldToScreen(world, vp, vpMin, vpSize, out);
}

bool WorldToScreen(const math::Vector3& world,
                   const math::Matrix4& viewProjection,
                   const ImVec2& vpMin, const ImVec2& vpSize,
                   ImVec2& out)
{
    const math::Vector4 clip = viewProjection * math::Vector4{ world.x, world.y, world.z, 1.0f };
    if (clip.w <= 0.001f) {
        return false;
    }
    const float ndcX =  clip.x / clip.w;
    const float ndcY = -clip.y / clip.w;
    out = {
        vpMin.x + (ndcX * 0.5f + 0.5f) * vpSize.x,
        vpMin.y + (ndcY * 0.5f + 0.5f) * vpSize.y
    };
    return true;
}

namespace {

/// @brief ワールド空間の矢印を描く。
/// @param[in] direction ワールド方向。正規化は内部で行う。
void DrawDirectionLine(EditorContext& ctx,
                       ImDrawList* dl,
                       const math::Vector3& start,
                       const math::Vector3& direction,
                       float length,
                       const ImVec2& vpMin,
                       const ImVec2& vpSize,
                       ImU32 color)
{
    ImVec2 a;
    ImVec2 b;
    if (!WorldToScreen(start, ctx, vpMin, vpSize, a)) {
        return;
    }
    if (!WorldToScreen(start + direction.Normalized() * length, ctx, vpMin, vpSize, b)) {
        return;
    }

    dl->AddLine(a, b, color, 2.0f);

    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0.001f) {
        return;
    }

    const float ux = dx / len;
    const float uy = dy / len;
    const ImVec2 left  = { b.x - ux * 9.0f - uy * 4.5f, b.y - uy * 9.0f + ux * 4.5f };
    const ImVec2 right = { b.x - ux * 9.0f + uy * 4.5f, b.y - uy * 9.0f - ux * 4.5f };
    dl->AddTriangleFilled(b, left, right, color);
}

/// @brief ワールド点列を折れ線で描く。カメラ背面に落ちた点に接する辺は描かない。
void DrawWorldPolyline(EditorContext& ctx, ImDrawList* dl,
                       std::span<const math::Vector3> points, bool closed,
                       const ImVec2& vpMin, const ImVec2& vpSize, ImU32 color, float thickness)
{
    if (points.size() < 2 || !ctx.editorCamera) {
        return;
    }
    const math::Matrix4 viewProjection = ctx.editorCamera->GetProjectionMatrix()
                                       * ctx.editorCamera->GetViewMatrix();
    ImVec2 first{};
    ImVec2 prev{};
    bool firstOk = false;
    bool prevOk  = false;
    for (size_t i = 0; i < points.size(); ++i) {
        ImVec2 cur;
        const bool ok = WorldToScreen(points[i], viewProjection, vpMin, vpSize, cur);
        if (ok && prevOk) {
            dl->AddLine(prev, cur, color, thickness);
        }
        if (i == 0) {
            first = cur;
            firstOk = ok;
        }
        prev = cur;
        prevOk = ok;
    }
    if (closed && points.size() > 2 && prevOk && firstOk) {
        dl->AddLine(prev, first, color, thickness);
    }
}

/// @brief center を中心に axisU / axisV が張る面の円を描く。
/// @param[in] axisU 正規直交であること。
void DrawWorldCircle(EditorContext& ctx, ImDrawList* dl,
                     const math::Vector3& center, const math::Vector3& axisU, const math::Vector3& axisV,
                     float radius, const ImVec2& vpMin, const ImVec2& vpSize, ImU32 color, float thickness)
{
    constexpr int kSegments = 48;
    math::Vector3 points[kSegments];
    for (int i = 0; i < kSegments; ++i) {
        const float a = static_cast<float>(i) * (2.0f * math::PI / kSegments);
        points[i] = center + axisU * (std::cos(a) * radius) + axisV * (std::sin(a) * radius);
    }
    DrawWorldPolyline(ctx, dl, points, true, vpMin, vpSize, color, thickness);
}

/// @brief 色の不透明度を alpha 倍する。
ImU32 ScaleAlpha(ImU32 color, float alpha)
{
    const float a = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFFu) * math::Clamp(alpha, 0.0f, 1.0f);
    return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
}

/// @brief ワイヤー球 (軸 3 平面の円 + 視点から見た輪郭円)。
/// @note 輪郭は接線円 (中心を r²/d だけ手前へ寄せ、半径 r·√(d²-r²)/d) なので、軸の円より外へははみ出さない。
void DrawWireSphere(EditorContext& ctx, ImDrawList* dl, const math::Vector3& center, float radius,
                    const ImVec2& vpMin, const ImVec2& vpSize, ImU32 color)
{
    if (radius <= 1.0e-4f || !ctx.editorCamera) {
        return;
    }
    const ImU32 axisColor = ScaleAlpha(color, 0.45f);
    DrawWorldCircle(ctx, dl, center, math::Vector3::RIGHT, math::Vector3::FORWARD, radius, vpMin, vpSize, color, 1.5f);
    DrawWorldCircle(ctx, dl, center, math::Vector3::RIGHT, math::Vector3::UP,      radius, vpMin, vpSize, axisColor, 1.0f);
    DrawWorldCircle(ctx, dl, center, math::Vector3::UP,    math::Vector3::FORWARD, radius, vpMin, vpSize, axisColor, 1.0f);

    const bool ortho = IsOrthographicProjection(ctx.editorCamera->m_projection);
    math::Vector3 toCamera = ortho ? ctx.editorCamera->GetForward() * -1.0f
                                   : ctx.editorCamera->m_position - center;
    const float d = toCamera.Length();
    if (d <= radius + 1.0e-3f) {
        return;
    }
    const math::Vector3 n = toCamera * (1.0f / d);
    math::Vector3 u = math::Vector3::Cross(n, math::Vector3::UP);
    if (u.LengthSq() < 1.0e-6f) {
        u = math::Vector3::Cross(n, math::Vector3::RIGHT);
    }
    u = u.Normalized();
    const math::Vector3 v = math::Vector3::Cross(n, u).Normalized();
    const math::Vector3 rimCenter = ortho ? center : center + n * (radius * radius / d);
    const float rimRadius = ortho ? radius : radius * std::sqrt(d * d - radius * radius) / d;
    DrawWorldCircle(ctx, dl, rimCenter, u, v, rimRadius, vpMin, vpSize, color, 1.5f);
}

/// @brief ワールド軸に沿った箱。
/// @param[in] halfExtents 各軸の半径 [m]。
void DrawWireAabb(EditorContext& ctx, ImDrawList* dl, const math::Vector3& center, const math::Vector3& halfExtents,
                  const ImVec2& vpMin, const ImVec2& vpSize, ImU32 color)
{
    const auto corner = [&](int i) {
        return math::Vector3{ center.x + ((i & 1) ? halfExtents.x : -halfExtents.x),
                              center.y + ((i & 2) ? halfExtents.y : -halfExtents.y),
                              center.z + ((i & 4) ? halfExtents.z : -halfExtents.z) };
    };
    static constexpr int kEdges[12][2] = {
        { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
        { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    };
    for (const auto& edge : kEdges) {
        const math::Vector3 seg[2] = { corner(edge[0]), corner(edge[1]) };
        DrawWorldPolyline(ctx, dl, seg, false, vpMin, vpSize, color, 1.5f);
    }
}

bool ValidDebugBounds(const math::Vector3& low, const math::Vector3& high)
{
    return std::isfinite(low.x) && std::isfinite(low.y) && std::isfinite(low.z)
        && std::isfinite(high.x) && std::isfinite(high.y) && std::isfinite(high.z)
        && low.x <= high.x && low.y <= high.y && low.z <= high.z;
}

void DrawPcgFootprint(EditorContext& ctx, ImDrawList* draw, math::Vector3 low, math::Vector3 high,
    float y, const ImVec2& origin, const ImVec2& size, ImU32 color, const char* label)
{
    low.y = high.y = y;
    if (!ValidDebugBounds(low, high) || low.x == high.x || low.z == high.z) {
        return;
    }
    const math::Vector3 corners[]{low, {high.x,y,low.z}, high, {low.x,y,high.z}};
    DrawWorldPolyline(ctx, draw, corners, true, origin, size, color, 2.0f);
    ImVec2 screen;
    if (WorldToScreen(low * 0.5f + high * 0.5f, ctx, origin, size, screen)) {
        draw->AddText(screen, color, label);
    }
}

void DrawBiomeBounds(EditorContext& ctx, ImDrawList* draw, const scene::GameObject& owner,
    const scene::WorldBiomeVolumeComponent& biome, const ImVec2& origin, const ImVec2& size)
{
    if (!ValidDebugBounds(biome.boundsMin, biome.boundsMax)) {
        return;
    }
    const bool enabled = biome.enabled && owner.activeInHierarchy();
    const auto color = enabled ? IM_COL32(105, 231, 158, 220) : IM_COL32(160, 166, 175, 130);
    const auto center = biome.boundsMin * 0.5f + biome.boundsMax * 0.5f;
    DrawWireAabb(ctx, draw, center, biome.boundsMax * 0.5f - biome.boundsMin * 0.5f, origin, size, color);
    ImVec2 screen;
    if (WorldToScreen({center.x, biome.boundsMin.y, center.z}, ctx, origin, size, screen)) {
        char label[160];
        std::snprintf(label, sizeof(label), "%s  density %.2f  priority %d%s", biome.biome.c_str(),
            biome.density, biome.priority, enabled ? "" : "  disabled");
        draw->AddText(screen, color, label);
    }
}

/// @brief SplineComponent のローカル空間 Catmull-Rom 評価。
/// @note SplineSystem (GameplayComponentSystems.cpp の CatmullRom) と同じ式。あちらは非公開なので複製している。
math::Vector3 EvaluateSplineLocal(const scene::SplineComponent& spline, float normalized)
{
    const int count = static_cast<int>(spline.points.size());
    if (count == 0) {
        return math::Vector3::ZERO;
    }
    if (count == 1) {
        return spline.points.front();
    }
    const int segmentCount = spline.closed ? count : count - 1;
    const float scaled = math::Clamp(normalized, 0.0f, 1.0f) * static_cast<float>(segmentCount);
    const int segment = (std::min)(static_cast<int>(scaled), segmentCount - 1);
    const float t = scaled - static_cast<float>(segment);
    const auto point = [&](int index) -> const math::Vector3& {
        if (spline.closed) {
            index = (index % count + count) % count;
            return spline.points[static_cast<size_t>(index)];
        }
        return spline.points[static_cast<size_t>(std::clamp(index, 0, count - 1))];
    };
    const math::Vector3& p0 = point(segment - 1);
    const math::Vector3& p1 = point(segment);
    const math::Vector3& p2 = point(segment + 1);
    const math::Vector3& p3 = point(segment + 2);
    const float t2 = t * t;
    const float t3 = t2 * t;
    return (p1 * 2.0f + (p2 - p0) * t
        + (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * t2
        + (-p0 + p1 * 3.0f - p2 * 3.0f + p3) * t3) * 0.5f;
}

math::Vector3 TransformPoint(const math::Matrix4& world, const math::Vector3& p)
{
    const math::Vector4 v = world * math::Vector4{ p.x, p.y, p.z, 1.0f };
    return { v.x, v.y, v.z };
}

/// @brief カメラの視錐台を描く。
/// @note farZ は 1000m 級が普通で、そのまま描くと画面を線が横切るだけになる。表示上の遠平面は kFrustumDisplayFar で打ち切る。
/// @note Game Camera Culling が有効なときだけは打ち切らず、カリングに使う錐台そのものを描く。
/// @note CameraComponent は透視投影しか持たない (正投影は editor の renderer::Camera だけ)。
void DrawCameraFrustum(EditorContext& ctx,
                       ImDrawList* dl,
                       const scene::Transform& transform,
                       const scene::CameraComponent& camera,
                       const ImVec2& vpMin,
                       const ImVec2& vpSize,
                       ImU32 color)
{
    constexpr float kFrustumDisplayFar = 10.0f;
    // ゲームカメラでカリングしているときは、消える範囲と線をそろえるため遠平面を打ち切らない。
    const float displayFar = ctx.sceneViewGameCameraCulling ? camera.farZ : kFrustumDisplayFar;
    const float nearDist = (std::max)(camera.nearZ, 0.001f);
    const float farDist  = (std::max)((std::min)(camera.farZ, displayFar), nearDist + 0.01f);
    const bool  farClipped = camera.farZ > displayFar;
    const float aspect = camera.aspectRatio > 1.0e-3f ? camera.aspectRatio : 16.0f / 9.0f;
    const float tanHalfFov = std::tan(math::ToRad(math::Clamp(camera.fovY, 1.0f, 179.0f)) * 0.5f);

    const math::Vector3 origin = transform.worldPosition;
    const math::Vector3 forward = transform.forward.Normalized();
    const math::Vector3 right = transform.right.Normalized();
    const math::Vector3 up = transform.up.Normalized();

    auto corner = [&](float dist, float sx, float sy) {
        const float halfHeight = tanHalfFov * dist;
        const float halfWidth = halfHeight * aspect;
        return origin + forward * dist + right * (sx * halfWidth) + up * (sy * halfHeight);
    };

    const math::Vector3 nearCorners[4] = {
        corner(nearDist, -1.0f,  1.0f),
        corner(nearDist,  1.0f,  1.0f),
        corner(nearDist,  1.0f, -1.0f),
        corner(nearDist, -1.0f, -1.0f)
    };
    const math::Vector3 farCorners[4] = {
        corner(farDist, -1.0f,  1.0f),
        corner(farDist,  1.0f,  1.0f),
        corner(farDist,  1.0f, -1.0f),
        corner(farDist, -1.0f, -1.0f)
    };

    ImVec2 nearScreen[4];
    ImVec2 farScreen[4];
    bool nearVisible[4];
    bool farVisible[4];
    for (int i = 0; i < 4; ++i) {
        nearVisible[i] = WorldToScreen(nearCorners[i], ctx, vpMin, vpSize, nearScreen[i]);
        farVisible[i] = WorldToScreen(farCorners[i], ctx, vpMin, vpSize, farScreen[i]);
    }

    // 打ち切った遠平面は薄く描き、実際の farZ ではないことを見分けられるようにする。
    const ImU32 farColor = farClipped ? ScaleAlpha(color, 0.35f) : color;
    for (int i = 0; i < 4; ++i) {
        const int next = (i + 1) % 4;
        if (nearVisible[i] && nearVisible[next]) {
            dl->AddLine(nearScreen[i], nearScreen[next], color, 1.5f);
        }
        if (farVisible[i] && farVisible[next]) {
            dl->AddLine(farScreen[i], farScreen[next], farColor, 1.5f);
        }
        if (nearVisible[i] && farVisible[i]) {
            dl->AddLine(nearScreen[i], farScreen[i], color, 1.5f);
        }
    }
}

/// @brief ワールド座標をスクリーンへ投影し、視錐台の外なら false を返す。
/// @note NDC の z も見て、遠平面より奥のアイコンを描かない (DirectX の NDC は z ∈ [0,1])。
bool ProjectIcon(const math::Vector3& world,
                 const math::Matrix4& viewProjection,
                 const ImVec2& vpMin, const ImVec2& vpSize,
                 ImVec2& out)
{
    const math::Vector4 clip = viewProjection * math::Vector4{ world.x, world.y, world.z, 1.0f };
    if (clip.w <= 0.001f) {
        return false;
    }

    const float ndcX =  clip.x / clip.w;
    const float ndcY = -clip.y / clip.w;
    const float ndcZ =  clip.z / clip.w;
    if (ndcZ < 0.0f || ndcZ > 1.0f) {
        return false;
    }
    constexpr float kMargin = 24.0f;
    const float sx = vpMin.x + (ndcX * 0.5f + 0.5f) * vpSize.x;
    const float sy = vpMin.y + (ndcY * 0.5f + 0.5f) * vpSize.y;
    if (sx < vpMin.x - kMargin || sx > vpMin.x + vpSize.x + kMargin ||
        sy < vpMin.y - kMargin || sy > vpMin.y + vpSize.y + kMargin) {
        return false;
    }

    out = { sx, sy };
    return true;
}

enum class IconShape : uint8_t { Light, Camera, Badge };

/// @brief アイコン種別 1 行。描画・ピッキング・Overlays のトグルがすべてこの表を引く。
struct SceneIconDef {
    const char* key; ///< アイコン種別の識別キー。
    const char* label; ///< Overlays のトグルに出す表示名。
    const char* glyph; ///< アイコンに描く記号。
    ImU32       color; ///< アイコンの基調色。
    IconShape   shape; ///< アイコンの外形。
    std::span<const scene::EntityID> (*entities)(const scene::Scene&);
};

template<typename T>
std::span<const scene::EntityID> EntitiesOf(const scene::Scene& owner)
{
    return owner.GetEntities<T>();
}

/// @note メッシュを持たないコンポーネントは Hierarchy からしか選べず配置も見えないので、色と頭文字のバッジで出す。
const SceneIconDef kSceneIcons[] = {
    { "light",                "Light",                nullptr, IM_COL32(255, 200,  60, 200), IconShape::Light,  &EntitiesOf<scene::LightComponent> },
    { "camera",               "Camera",               nullptr, IM_COL32(120, 200, 255, 200), IconShape::Camera, &EntitiesOf<scene::CameraComponent> },
    { "virtual_camera",       "Virtual Camera",       "VC",    IM_COL32(120, 170, 255, 210), IconShape::Badge,  &EntitiesOf<scene::VirtualCameraComponent> },
    { "audio_source",         "Audio Source",         "A",     IM_COL32(140, 220, 150, 210), IconShape::Badge,  &EntitiesOf<scene::AudioSourceComponent> },
    { "audio_listener",       "Audio Listener",       "L",     IM_COL32(110, 200, 200, 210), IconShape::Badge,  &EntitiesOf<scene::AudioListenerComponent> },
    { "audio_reverb_zone",    "Audio Reverb Zone",    "Rv",    IM_COL32(120, 210, 180, 210), IconShape::Badge,  &EntitiesOf<scene::AudioReverbZoneComponent> },
    { "particle_emitter",     "Particle Emitter",     "P",     IM_COL32(230, 150, 230, 210), IconShape::Badge,  &EntitiesOf<scene::ParticleEmitter> },
    { "flow_field",           "Flow Field",           "F",     IM_COL32(200, 120, 240, 210), IconShape::Badge,  &EntitiesOf<scene::FlowField> },
    { "physics_volume",       "Physics Volume",       "V",     IM_COL32(110, 160, 255, 210), IconShape::Badge,  &EntitiesOf<scene::VolumeComponent> },
    { "nav_mesh_agent",       "NavMesh Agent",        "N",     IM_COL32(120, 190, 120, 210), IconShape::Badge,  &EntitiesOf<scene::NavMeshAgentComponent> },
    { "character_controller", "Character Controller", "CC",    IM_COL32(170, 200, 110, 210), IconShape::Badge,  &EntitiesOf<scene::CharacterControllerComponent> },
    { "joint",                "Joint",                "J",     IM_COL32(230, 200, 130, 210), IconShape::Badge,  &EntitiesOf<scene::JointComponent> },
    { "spline",               "Spline",               "S",     IM_COL32(255, 150, 110, 210), IconShape::Badge,  &EntitiesOf<scene::SplineComponent> },
    { "reflection_probe",     "Reflection Probe",     "R",     IM_COL32(190, 190, 240, 210), IconShape::Badge,  &EntitiesOf<scene::ReflectionProbeComponent> },
    { "light_probe_volume",   "Light Probe Volume",   "GI",    IM_COL32(240, 210, 120, 210), IconShape::Badge,  &EntitiesOf<scene::LightProbeVolumeComponent> },
    { "decal",                "Decal",                "D",     IM_COL32(240, 180, 120, 210), IconShape::Badge,  &EntitiesOf<scene::DecalComponent> },
    { "environment_light",    "Environment Light",    "E",     IM_COL32(250, 230, 150, 210), IconShape::Badge,  &EntitiesOf<scene::EnvironmentLightComponent> },
    { "post_process_volume",  "Post Process Volume",  "PP",    IM_COL32(220, 140, 180, 210), IconShape::Badge,  &EntitiesOf<scene::PostProcessVolumeComponent> },
    { "weather",              "Weather",              "W",     IM_COL32(150, 190, 230, 210), IconShape::Badge,  &EntitiesOf<scene::WeatherComponent> },
    { "volumetric_cloud",     "Volumetric Cloud",     "C",     IM_COL32(210, 215, 230, 210), IconShape::Badge,  &EntitiesOf<scene::VolumetricCloudComponent> },
};

constexpr int kSceneIconCount = static_cast<int>(sizeof(kSceneIcons) / sizeof(kSceneIcons[0]));

constexpr ImU32 kSelectedColor        = IM_COL32(255, 220, 60, 255);
/// @note これより遠いアイコンは描かない (選択中は除く)。遠景に数百個並ぶと手前の操作対象が埋もれる。
constexpr float kIconMaxDistance      = 200.0f;
/// @note この距離までは原寸。以遠は距離に反比例して kIconMinScale まで縮める。
constexpr float kIconFullSizeDistance = 15.0f;
constexpr float kIconMinScale         = 0.55f;
/// @note 最大距離の手前この割合からフェードを始める。
constexpr float kIconFadeStart        = 0.75f;
constexpr float kIconStackOffset      = 22.0f;
constexpr float kIconHitRadius        = 14.0f;

/// @brief バッジアイコン (角丸の四角 + 1〜2 文字)。
void DrawBadgeIcon(ImDrawList* dl, const SceneIconInstance& icon, const char* glyph, ImU32 color, bool selected)
{
    const float fontSize = ImGui::GetFontSize() * icon.scale;
    const ImVec2 textSize = ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, glyph);
    const float halfH = 9.0f * icon.scale;
    const float halfW = (std::max)(halfH, textSize.x * 0.5f + 3.0f * icon.scale);
    const ImVec2 a = { icon.screenPos.x - halfW, icon.screenPos.y - halfH };
    const ImVec2 b = { icon.screenPos.x + halfW, icon.screenPos.y + halfH };

    dl->AddRectFilled(a, b, color, 4.0f * icon.scale);
    dl->AddRect(a, b, IM_COL32(0, 0, 0, static_cast<int>(140 * icon.alpha)), 4.0f * icon.scale, 0, 1.5f);
    if (selected) {
        dl->AddRect({ a.x - 3.0f, a.y - 3.0f }, { b.x + 3.0f, b.y + 3.0f }, kSelectedColor, 6.0f, 0, 2.0f);
    }

    dl->AddText(ImGui::GetFont(), fontSize,
                { icon.screenPos.x - textSize.x * 0.5f, icon.screenPos.y - textSize.y * 0.5f },
                IM_COL32(15, 15, 15, static_cast<int>(230 * icon.alpha)), glyph);
}

void DrawLightIcon(ImDrawList* dl, const SceneIconInstance& icon, ImU32 col)
{
    const float r   = 8.0f * icon.scale;
    const float ray = 14.0f * icon.scale;
    constexpr int kRays = 8;
    dl->AddCircleFilled(icon.screenPos, r, col);
    dl->AddCircle(icon.screenPos, r, IM_COL32(0, 0, 0, static_cast<int>(120 * icon.alpha)), 16, 1.5f);
    for (int i = 0; i < kRays; ++i) {
        const float ang = static_cast<float>(i) * (2.0f * math::PI / kRays);
        const ImVec2 a = { icon.screenPos.x + std::cos(ang) * (r + 3.0f * icon.scale),
                           icon.screenPos.y + std::sin(ang) * (r + 3.0f * icon.scale) };
        const ImVec2 b = { icon.screenPos.x + std::cos(ang) * (r + ray),
                           icon.screenPos.y + std::sin(ang) * (r + ray) };
        dl->AddLine(a, b, col, 1.5f);
    }
}

void DrawCameraIcon(ImDrawList* dl, const SceneIconInstance& icon, ImU32 col)
{
    const float s  = icon.scale;
    const float kW = 16.0f * s, kH = 11.0f * s;
    const float kLW = 7.0f * s, kLH = 5.0f * s, kLX = 9.0f * s;
    const ImU32 dark = IM_COL32(0, 0, 0, static_cast<int>(140 * icon.alpha));
    const ImVec2 sp  = icon.screenPos;

    dl->AddRectFilled({ sp.x - kW, sp.y - kH * 0.5f }, { sp.x + kW * 0.4f, sp.y + kH * 0.5f }, col, 2.0f);
    dl->AddRect({ sp.x - kW, sp.y - kH * 0.5f }, { sp.x + kW * 0.4f, sp.y + kH * 0.5f }, dark, 2.0f);
    ImVec2 lens[4] = {
        { sp.x + kW * 0.4f, sp.y - kLH },
        { sp.x + kLX,       sp.y - kLW },
        { sp.x + kLX,       sp.y + kLW },
        { sp.x + kW * 0.4f, sp.y + kLH },
    };
    dl->AddConvexPolyFilled(lens, 4, col);
    dl->AddPolyline(lens, 4, dark, ImDrawFlags_Closed, 1.0f);
}

/// @brief 選択中の水面の範囲・実効波・水流を描く。
/// @note .mat の値ではなく倍率と環境風を掛けた実効波を描く。そうでないと風を置いても何が変わったか見えない。
void DrawWaterGizmo(EditorContext& ctx, ImDrawList* dl, const scene::GameObject& go,
                    const scene::WaterComponent& water, const ImVec2& vpMin, const ImVec2& vpSize)
{
    const math::Matrix4 world = go.transform.GetWorldMatrix();
    if (scene::UsesWaterSurfaceGeometry(water)) {
        const auto* geometry = scene::WaterSurfaceGeometry(water);
        if (geometry) {
            const auto& vertices = geometry->vertices;
            if (water.zoneSnapshot) {
                for (const auto& edge : water.zoneSnapshot->boundaryEdges) {
                    const math::Vector3 line[] = {vertices[edge[0]].worldPosition, vertices[edge[1]].worldPosition};
                    DrawWorldPolyline(ctx, dl, line, false, vpMin, vpSize, IM_COL32(80, 200, 255, 200), 1.5f);
                }
            }
            std::vector<math::Vector3> outline;
            outline.reserve(geometry->outlineIndices.size());
            for (const auto index : geometry->outlineIndices) {
                outline.push_back(vertices[index].worldPosition);
            }
            if (!outline.empty()) {
                DrawWorldPolyline(ctx, dl, outline, true, vpMin, vpSize, IM_COL32(80, 200, 255, 200), 1.5f);
            }
        }
        for (const auto& point : water.splinePoints) {
            const auto position = TransformPoint(world, point.localPosition);
            ImVec2 screen;
            if (WorldToScreen(position, ctx, vpMin, vpSize, screen)) {
                dl->AddCircleFilled(screen, 4.0f, IM_COL32(255, 215, 100, 230));
            }
            if (!geometry) {
                continue;
            }
            scene::WaterSplineSample sample;
            if (!scene::TrySampleWaterSpline(*geometry, position.x, position.z, sample)) {
                continue;
            }
            const float speed = sample.worldVelocity.Length();
            if (speed > 1.0e-3f)
                DrawDirectionLine(ctx, dl, position, sample.worldVelocity / speed,
                    (std::min)(speed * 4.0f, 10.0f), vpMin, vpSize, IM_COL32(90, 255, 230, 230));
            const math::Vector3 depthLine[] = {position, position - math::Vector3{0.0f, sample.depth, 0.0f}};
            DrawWorldPolyline(ctx, dl, depthLine, false, vpMin, vpSize, IM_COL32(100, 150, 255, 150), 1.0f);
        }
        return;
    }
    const float hx = water.extentX * 0.5f;
    const float hz = water.extentZ * 0.5f;
    const math::Vector3 corners[4] = {
        TransformPoint(world, { -hx, 0.0f, -hz }), TransformPoint(world, { hx, 0.0f, -hz }),
        TransformPoint(world, {  hx, 0.0f,  hz }), TransformPoint(world, { -hx, 0.0f, hz }),
    };
    DrawWorldPolyline(ctx, dl, corners, true, vpMin, vpSize, IM_COL32(80, 200, 255, 200), 1.5f);

    const math::Vector3 origin = go.transform.worldPosition;
    const float maxLength = (std::max)(
        (std::min)(hx * std::abs(go.transform.worldScale.x), hz * std::abs(go.transform.worldScale.z)) * 0.8f,
        0.5f);
    if (const float currentSpeed = water.current.Length(); currentSpeed > 1.0e-3f) {
        DrawDirectionLine(ctx, dl, origin,
                          { water.current.x / currentSpeed, 0.0f, water.current.y / currentSpeed },
                          (std::min)(currentSpeed * 4.0f, maxLength), vpMin, vpSize,
                          IM_COL32(90, 255, 230, 230));
    }
}

/// @brief 選択物の «見えない体積» を描く。
/// @note デカール箱・拘束・骨・VFX 形状・物理形状は Engine 側のデバッグパスが描くので、ここでは扱わない。
/// @note CharacterController は半径/高さを持たず (形状は Collider)、NavMeshModifier も体積を持たない (Collider を修飾する) ので描くものが無い。
void DrawSelectedVolumes(EditorContext& ctx, ImDrawList* dl, scene::GameObject& go,
                         const ImVec2& vpMin, const ImVec2& vpSize)
{
    const math::Vector3 pos = go.transform.worldPosition;

    if (const auto* biome = go.GetComponent<scene::WorldBiomeVolumeComponent>()) {
        DrawBiomeBounds(ctx, dl, go, *biome, vpMin, vpSize);
    }
    if (const auto* pcg = go.GetComponent<scene::WorldPcgVolumeComponent>(); pcg && pcg->overrideBounds) {
        const auto color = pcg->enabled && go.activeInHierarchy() ? IM_COL32(96, 211, 255, 230) : IM_COL32(160, 166, 175, 130);
        DrawPcgFootprint(ctx, dl, pcg->boundsMin, pcg->boundsMax, pos.y, vpMin, vpSize, color, "PCG volume");
    }

    if (const auto* probe = go.GetComponent<scene::ReflectionProbeComponent>()) {
        const ImU32 col = IM_COL32(190, 190, 240, 220);
        // ReflectionProbeCapturePass は箱をワールド軸・回転無視・スケール無視で判定する。
        if (probe->boxInfluence) {
            DrawWireAabb(ctx, dl, pos, probe->boxExtents, vpMin, vpSize, col);
        } else {
            DrawWireSphere(ctx, dl, pos, probe->influenceRadius, vpMin, vpSize, col);
        }
    }

    if (const auto* volume = go.GetComponent<scene::LightProbeVolumeComponent>()) {
        const ImU32 col = IM_COL32(240, 210, 120, 220);
        // LightProbeBakePass と同じく、箱はワールド軸・回転無視・スケール無視。
        DrawWireAabb(ctx, dl, pos, volume->boxExtents, vpMin, vpSize, col);
        // プローブは箱を格子に割った各セルの中心にある (LightProbeBakePass と同じ)。点が多すぎると絵を塞ぐので間引く。
        const auto grid = volume->ClampedGrid();
        const math::Vector3 boxMin = pos - volume->boxExtents;
        const math::Vector3 boxSize = volume->boxExtents * 2.0f;
        const auto t = [](int i, int n) { return (static_cast<float>(i) + 0.5f) / static_cast<float>(n); };
        const int stride = volume->ProbeCount() > 2048 ? 2 : 1;
        for (int z = 0; z < grid[2]; z += stride)
            for (int y = 0; y < grid[1]; y += stride)
                for (int x = 0; x < grid[0]; x += stride) {
                    const math::Vector3 p{ boxMin.x + boxSize.x * t(x, grid[0]), boxMin.y + boxSize.y * t(y, grid[1]),
                                           boxMin.z + boxSize.z * t(z, grid[2]) };
                    ImVec2 sp;
                    if (WorldToScreen(p, ctx, vpMin, vpSize, sp)) {
                        dl->AddCircleFilled(sp, 2.5f, col);
                    }
                }
    }

    if (const auto* audio = go.GetComponent<scene::AudioSourceComponent>()) {
        // spatialBlend=0 (完全 2D) では距離が効かないので薄く描く。
        const float a = audio->spatialBlend > 0.0f ? 1.0f : 0.35f;
        DrawWireSphere(ctx, dl, pos, audio->minDistance, vpMin, vpSize, ScaleAlpha(IM_COL32(140, 220, 150, 230), a));
        DrawWireSphere(ctx, dl, pos, audio->maxDistance, vpMin, vpSize, ScaleAlpha(IM_COL32(140, 220, 150, 150), a));
    }

    if (const auto* reverb = go.GetComponent<scene::AudioReverbZoneComponent>()) {
        DrawWireSphere(ctx, dl, pos, reverb->innerRadius, vpMin, vpSize, IM_COL32(120, 210, 180, 230));
        DrawWireSphere(ctx, dl, pos, reverb->outerRadius, vpMin, vpSize, IM_COL32(120, 210, 180, 150));
    }

    if (const auto* volume = go.GetComponent<scene::PostProcessVolumeComponent>(); volume && !volume->isGlobal) {
        const ImU32 col = IM_COL32(220, 140, 180, 220);
        DrawWireSphere(ctx, dl, pos, volume->influenceRadius, vpMin, vpSize, col);
        const float inner = volume->influenceRadius - volume->blendDistance;
        if (volume->blendDistance > 0.0f && inner > 0.0f) {
            DrawWireSphere(ctx, dl, pos, inner, vpMin, vpSize, ScaleAlpha(col, 0.5f));
        }
    }

    if (const auto* agent = go.GetComponent<scene::NavMeshAgentComponent>()) {
        // Agent は高さを持たない (NavMeshSurface 側のベイク設定) ので足元の半径だけ描く。
        DrawWorldCircle(ctx, dl, pos, math::Vector3::RIGHT, math::Vector3::FORWARD, agent->radius,
                        vpMin, vpSize, IM_COL32(120, 190, 120, 230), 2.0f);
    }

    if (const auto* spline = go.GetComponent<scene::SplineComponent>(); spline && !spline->points.empty()) {
        const math::Matrix4 world = go.transform.GetWorldMatrix();
        const int count = static_cast<int>(spline->points.size());
        const int segmentCount = spline->closed ? count : count - 1;
        const ImU32 col = IM_COL32(255, 150, 110, 230);
        if (segmentCount > 0) {
            constexpr int kSamplesPerSegment = 16;
            constexpr int kMaxSamples = 1024;
            const int samples = (std::min)(segmentCount * kSamplesPerSegment, kMaxSamples);
            std::vector<math::Vector3> curve;
            curve.reserve(static_cast<size_t>(samples) + 1);
            for (int i = 0; i <= samples; ++i)
                curve.push_back(TransformPoint(world,
                    EvaluateSplineLocal(*spline, static_cast<float>(i) / static_cast<float>(samples))));
            DrawWorldPolyline(ctx, dl, curve, false, vpMin, vpSize, col, 2.0f);
        }
        for (const math::Vector3& p : spline->points) {
            ImVec2 sp;
            if (WorldToScreen(TransformPoint(world, p), ctx, vpMin, vpSize, sp)) {
                dl->AddCircleFilled(sp, 3.5f, col);
                dl->AddCircle(sp, 3.5f, IM_COL32(0, 0, 0, 160), 10, 1.0f);
            }
        }
    }

    if (const auto* water = go.GetComponent<scene::WaterComponent>()) {
        DrawWaterGizmo(ctx, dl, go, *water, vpMin, vpSize);
    }
}

} // namespace

void WorldAuthoringPanel::DrawSceneDebug(EditorContext& context, const ImVec2& origin, const ImVec2& size) const
{
    if (!visible || !context.activeScene || !context.editorCamera || m_project != context.projectRoot
        || m_sceneGeneration != context.activeScene->GetRenderSceneGeneration()) {
        return;
    }
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
    if (m_showBiomeBounds) {
        std::size_t count = 0;
        for (const auto id : context.activeScene->GetEntities<scene::WorldBiomeVolumeComponent>()) {
            if (count >= 128) {
                break;
            }
            if (std::find(context.selectedEntities.begin(), context.selectedEntities.end(), id) != context.selectedEntities.end()) {
                continue;
            }
            const auto* owner = context.activeScene->GetGameObject(id);
            const auto* biome = context.activeScene->GetComponent<scene::WorldBiomeVolumeComponent>(id);
            if (!owner || !biome || owner->IsRuntimeGenerated()) {
                continue;
            }
            DrawBiomeBounds(context, draw, *owner, *biome, origin, size);
            ++count;
        }
    }

    const auto* owner = m_volume[0] ? context.activeScene->FindByGuid(m_volume) : nullptr;
    const auto* volume = owner ? context.activeScene->GetComponent<scene::WorldPcgVolumeComponent>(owner->GetID()) : nullptr;
    const bool fresh = !context.undoStack || m_previewUndoRevision == context.undoStack->GetRevision();
    const auto& snapshot = m_previewData.IsNull() ? m_volumeBounds : m_previewData;
    const auto* profile = snapshot.Find("profileReference");
    const bool current = fresh && volume && profile && profile->AsString() == volume->profilePath;
    const auto* draft = m_previewData.Find("draft");
    const bool draftPreview = draft && draft->AsBool();
    if (m_showPcgBounds) {
        const float y = owner ? owner->transform.worldPosition.y : 0.0f;
        const auto* minimum = snapshot.Find("boundsMin");
        const auto* maximum = snapshot.Find("boundsMax");
        const bool selectedOverride = volume && volume->overrideBounds
            && std::find(context.selectedEntities.begin(), context.selectedEntities.end(), owner->GetID()) != context.selectedEntities.end();
        if (current && minimum && maximum && !m_partialUpdate && (!selectedOverride || draftPreview)) {
            auto color = IM_COL32(255, 205, 105, 240);
            if (!draftPreview) {
                const bool activeVolume = volume->enabled && owner->activeInHierarchy();
                color = activeVolume ? IM_COL32(96, 211, 255, 230) : IM_COL32(160, 166, 175, 130);
            }
            DrawPcgFootprint(context, draw, minimum->AsVec3(), maximum->AsVec3(), y, origin, size, color,
                draftPreview ? LOCT("Draft PCG bounds") : "PCG volume");
        }
        // 更新範囲を優先する。範囲を編集したドラフトは、既存のプレビューに現れない変更だけ別枠で描く。
        const bool inspectDraftBounds = !m_partialUpdate && !draftPreview && m_volumeDraft && m_overrideBounds;
        const bool showDraftBounds = inspectDraftBounds && (!volume || !volume->overrideBounds
            || volume->boundsMin.x != m_boundsMin[0] || volume->boundsMin.z != m_boundsMin[2]
            || volume->boundsMax.x != m_boundsMax[0] || volume->boundsMax.z != m_boundsMax[2]);
        if (m_partialUpdate || showDraftBounds) {
            const auto& low = m_partialUpdate ? m_updateBoundsMin : m_boundsMin;
            const auto& high = m_partialUpdate ? m_updateBoundsMax : m_boundsMax;
            DrawPcgFootprint(context, draw, {low[0],y,low[2]}, {high[0],y,high[2]},
                y, origin, size, IM_COL32(255, 205, 105, 240), m_partialUpdate ? LOCT("Update region") : LOCT("Draft PCG bounds"));
        }
        if (const auto* boxes = snapshot.Find("exclusions"); current && boxes && boxes->IsArray()) {
            for (const auto& box : boxes->AsArray()) {
                const auto low = box.Find("min")->AsVec3();
                const auto high = box.Find("max")->AsVec3();
                if (ValidDebugBounds(low, high)) DrawWireAabb(context, draw, low * 0.5f + high * 0.5f,
                    high * 0.5f - low * 0.5f, origin, size, IM_COL32(255, 128, 108, 210));
            }
        }
    }

    const OpData* hovered = nullptr;
    float nearest = 49.0f;
    const auto mouse = ImGui::GetMousePos();
    const bool hover = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(origin, {origin.x + size.x, origin.y + size.y});
    const auto projection = context.editorCamera->GetViewProjection();
    const auto drawSites = [&](const char* key, bool rejected) {
        const auto* points = m_previewData.Find(key);
        if (!points || !points->IsArray()) {
            return;
        }
        constexpr ImU32 colors[]{IM_COL32(105,225,145,240), IM_COL32(95,203,255,240), IM_COL32(248,219,108,240),
            IM_COL32(196,148,255,240), IM_COL32(247,151,104,240), IM_COL32(109,238,219,240)};
        for (const auto& point : points->AsArray()) {
            const auto& rule = point.Find("rule")->AsString();
            const auto* reason = point.Find("reason");
            if ((!m_debugRule.empty() && rule != m_debugRule)
                || (rejected && !m_debugReason.empty() && reason->AsString() != m_debugReason)) {
                continue;
            }
            ImVec2 screen;
            if (!WorldToScreen(point.Find("position")->AsVec3(), projection, origin, size, screen)) {
                continue;
            }
            const auto& tint = rejected ? reason->AsString() : rule;
            const ImU32 color = colors[ImHashStr(tint.c_str()) % std::size(colors)];
            if (rejected) {
                draw->AddLine({screen.x - 3,screen.y - 3}, {screen.x + 3,screen.y + 3}, color, 1.5f);
                draw->AddLine({screen.x + 3,screen.y - 3}, {screen.x - 3,screen.y + 3}, color, 1.5f);
            } else {
                draw->AddCircleFilled(screen, 3.0f, color, 8);
            }
            if (hover) {
                const float dx = mouse.x - screen.x, dy = mouse.y - screen.y;
                if (const float distance = dx * dx + dy * dy; distance < nearest) {
                    nearest = distance;
                    hovered = &point;
                }
            }
        }
    };
    if (current && (volume->enabled || draftPreview) && owner->activeInHierarchy()) {
        if (m_showRejected) {
            drawSites("rejectedPoints", true);
        }
        if (m_showAccepted) {
            drawSites("points", false);
        }
    }
    if (hovered) {
        const auto* reason = hovered->Find("reason");
        const auto p = hovered->Find("position")->AsVec3();
        ImGui::SetTooltip(LOCT("%s  |  %s\nX %.2f  Y %.2f  Z %.2f"), hovered->Find("rule")->AsString().c_str(),
            reason ? reason->AsString().c_str() : LOCT("Accepted"), p.x, p.y, p.z);
    }
    draw->PopClipRect();
}

int SceneIconTypeCount()
{
    return kSceneIconCount;
}

const char* SceneIconTypeKey(int type)
{
    return (type >= 0 && type < kSceneIconCount) ? kSceneIcons[type].key : "";
}

const char* SceneIconTypeLabel(int type)
{
    return (type >= 0 && type < kSceneIconCount) ? kSceneIcons[type].label : "";
}

bool IsSceneIconTypeVisible(const EditorContext& ctx, int type)
{
    const std::string_view key = SceneIconTypeKey(type);
    return std::find(ctx.hiddenSceneIcons.begin(), ctx.hiddenSceneIcons.end(), key)
        == ctx.hiddenSceneIcons.end();
}

void SetSceneIconTypeVisible(EditorContext& ctx, int type, bool visible)
{
    if (type < 0 || type >= kSceneIconCount) {
        return;
    }
    const std::string_view key = SceneIconTypeKey(type);
    auto& hidden = ctx.hiddenSceneIcons;
    const auto it = std::find(hidden.begin(), hidden.end(), key);
    if (visible && it != hidden.end()) {
        hidden.erase(it);
    } else if (!visible && it == hidden.end()) {
        hidden.emplace_back(key);
    }
}

float SceneIconHitRadius(const SceneIconInstance& icon)
{
    return (std::max)(kIconHitRadius * icon.scale, 8.0f);
}

void CollectSceneIcons(const EditorContext& ctx, const ImVec2& vpMin, const ImVec2& vpSize,
                       std::vector<SceneIconInstance>& out)
{
    out.clear();
    if (!ctx.showSceneIcons || !ctx.activeScene || !ctx.editorCamera) {
        return;
    }
    FBZZ_PROFILE_SCOPE("EditorViewport::CollectSceneIcons");
    const math::Matrix4 viewProjection = ctx.editorCamera->GetProjectionMatrix()
                                       * ctx.editorCamera->GetViewMatrix();

    const bool ortho = IsOrthographicProjection(ctx.editorCamera->m_projection);
    const math::Vector3 cameraPos = ctx.editorCamera->m_position;
    std::unordered_set<const scene::GameObject*> selection;
    selection.reserve(ctx.selectedEntities.size());
    for (const auto id : ctx.selectedEntities)
        if (const auto* object = ctx.activeScene->GetGameObject(id)) {
            selection.insert(object);
        }

    std::unordered_map<uint64_t, int> stacked;
    for (int type = 0; type < kSceneIconCount; ++type) {
        if (!IsSceneIconTypeVisible(ctx, type)) {
            continue;
        }
        // GetEntities<T>() で持ち主だけを引く。VFX Graph は 1 エフェクトでノード数ぶんの GO を作るので全 GO 走査は桁で重い。
        for (const scene::EntityID id : kSceneIcons[type].entities(*ctx.activeScene)) {
            const scene::GameObject* go = ctx.activeScene->GetGameObject(id);
            if (!go) {
                continue;
            }

            const math::Vector3& world = go->transform.worldPosition;
            const bool selected = selection.contains(go);
            float scale = 1.0f;
            float alpha = 1.0f;
            // 正投影は距離で見かけの大きさが変わらないので、縮小もフェードもしない。
            if (!ortho && !selected) {
                const float dist = (world - cameraPos).Length();
                if (dist > kIconMaxDistance) {
                    continue;
                }
                scale = math::Clamp(kIconFullSizeDistance / (std::max)(dist, 1.0e-3f), kIconMinScale, 1.0f);
                const float fadeStart = kIconMaxDistance * kIconFadeStart;
                if (dist > fadeStart) {
                    alpha = 1.0f - (dist - fadeStart) / (kIconMaxDistance - fadeStart);
                }
            }

            ImVec2 sp;
            if (!ProjectIcon(world, viewProjection, vpMin, vpSize, sp)) {
                continue;
            }

            int& order = stacked[(static_cast<uint64_t>(id.index) << 32) | id.generation];
            sp.x += static_cast<float>(order) * kIconStackOffset * scale;
            ++order;

            // 非アクティブを隠すとビューポートから選び直せなくなるので、薄くして残す。
            const bool active = go->activeInHierarchy();
            if (!active) {
                alpha *= 0.35f;
            }

            SceneIconInstance icon;
            icon.id        = id;
            icon.type      = type;
            icon.screenPos = sp;
            icon.scale     = scale;
            icon.alpha     = alpha;
            icon.active    = active;
            icon.selected  = selected;
            out.push_back(icon);
        }
    }
}

void DrawSceneIcons(EditorContext& ctx, const ImVec2& vpMin, const ImVec2& vpSize)
{
    if (!ctx.activeScene || !ctx.editorCamera) {
        return;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();

    static std::vector<SceneIconInstance> icons;
    CollectSceneIcons(ctx, vpMin, vpSize, icons);

    for (const SceneIconInstance& icon : icons) {
        scene::GameObject* go = ctx.activeScene->GetGameObject(icon.id);
        if (!go) {
            continue;
        }
        const SceneIconDef& def = kSceneIcons[icon.type];
        const bool selected = icon.selected;
        const ImU32 color = ScaleAlpha(def.color, icon.alpha);

        switch (def.shape) {
        case IconShape::Light: {
            const auto* light = go->GetComponent<scene::LightComponent>();
            if (!light) {
                break;
            }
            const ImU32 col = selected ? kSelectedColor : color;
            DrawLightIcon(dl, icon, col);
            // 範囲・形状のワイヤーは Overlay の "Light Range" (LightRangeDebugPass) が描く。ここでも描くと二重線になる。
            if (icon.active && light->enabled && light->type == scene::LightComponent::Type::Directional)
                DrawDirectionLine(ctx, dl, go->transform.worldPosition, go->transform.forward,
                                  2.5f, vpMin, vpSize, col);
            break;
        }
        case IconShape::Camera: {
            const auto* camera = go->GetComponent<scene::CameraComponent>();
            if (!camera) {
                break;
            }
            const ImU32 col = selected ? kSelectedColor : color;
            DrawCameraIcon(dl, icon, col);
            DrawDirectionLine(ctx, dl, go->transform.worldPosition, go->transform.forward,
                              2.0f, vpMin, vpSize, col);
            if (icon.active && camera->enabled) {
                DrawCameraFrustum(ctx, dl, go->transform, *camera, vpMin, vpSize, col);
            }
            break;
        }
        case IconShape::Badge:
            DrawBadgeIcon(dl, icon, def.glyph, color, selected);
            break;
        }
    }

    // 範囲ワイヤーは選択中だけ。水面や音の最大距離は広く、常時出すと編集中ずっと視界を横切る。
    for (const scene::EntityID id : ctx.selectedEntities) {
        if (scene::GameObject* go = ctx.activeScene->GetGameObject(id)) {
            DrawSelectedVolumes(ctx, dl, *go, vpMin, vpSize);
        }
    }
}

bool DrawWaterHeadingEditor(EditorContext& ctx, WaterHeadingDrag& drag, const ImVec2& vpMin,
                            const ImVec2& vpSize, bool canStart)
{
    auto* object = ctx.selectedEntities.size() == 1 ? ctx.GetSelectedGO() : nullptr;
    const auto* water = object ? object->GetComponent<scene::WaterComponent>() : nullptr;
    // 選択中の水面を編集できる場合だけ、Gerstner 波の向きの操作を続ける。
    const bool canEditWater = water && water->enableGerstnerWaves && ctx.editorCamera && ctx.activeScene
        && !ctx.IsLocked(object->GetID()) && !object->IsRuntimeGenerated();
    if (!canEditWater) {
        drag = {};
        return false;
    }
    if (water->waveAuthoring.preset == scene::WaterSeaPreset::AUTHORED && water->wavesAssetRef.path.empty()) {
        drag = {};
        return false;
    }

    const auto owner = object->GetID();
    const auto generation = ctx.activeScene->GetRenderSceneGeneration();
    const auto lifetime = ctx.activeScene->GetComponentLifetime<scene::WaterComponent>(owner);
    if (drag.owner != owner || drag.generation != generation || drag.lifetime != lifetime
        || ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::GetIO().KeyAlt) {
        drag = {};
    }
    const bool active = drag.owner.IsValid();
    math::Vector3 origin = object->transform.worldPosition;
    ImVec2 screen;
    if (water->farOceanEnabled && (!WorldToScreen(origin, ctx, vpMin, vpSize, screen)
        || screen.x < vpMin.x + 40.0f || screen.x > vpMin.x + vpSize.x - 40.0f
        || screen.y < vpMin.y + 40.0f || screen.y > vpMin.y + vpSize.y - 40.0f)) {
        const math::Ray centerRay{ctx.editorCamera->m_position, ctx.editorCamera->GetForward()};
        float distance = 0.0f;
        if (centerRay.IntersectPlane(math::Plane::FromNormalAndPoint(math::Vector3::UP, origin), distance)) {
            origin = centerRay.At(distance);
        }
    }
    const math::Plane plane = math::Plane::FromNormalAndPoint(math::Vector3::UP, origin);
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const auto ray = ScreenRayFromMouse(ctx, vpMin);
        float distance = 0.0f;
        if (ray.IntersectPlane(plane, distance)) {
            const auto offset = ray.At(distance) - origin;
            if (offset.LengthSq() > 1.0e-4f) {
                drag.candidate = std::atan2(offset.z, offset.x) * (180.0f / math::PI);
                drag.moved = true;
            }
        }
    }

    const float heading = active ? drag.candidate : water->waveAuthoring.overrideHeading
        ? water->waveAuthoring.headingDegrees : water->waveDirectionDisplay.x;
    const float radians = (std::isfinite(heading) ? heading : 0.0f) * (math::PI / 180.0f);
    const auto direction = [](float angle) { return math::Vector3{std::cos(angle), 0.0f, std::sin(angle)}; };
    const float radius = (std::max)(0.5f, (std::min)(
        (origin - ctx.editorCamera->m_position).Length() * 0.14f,
        (std::min)(water->extentX * std::abs(object->transform.worldScale.x),
            water->extentZ * std::abs(object->transform.worldScale.z)) * 0.4f));
    auto* dl = ImGui::GetWindowDrawList();
    const float fullWidth = water->waveAuthoring.spreadDegrees >= 0.0f
        ? water->waveAuthoring.spreadDegrees : water->waveDirectionDisplay.y;
    const float halfWidth = (std::clamp)(fullWidth, 0.0f, 360.0f) * (math::PI / 360.0f);
    if (halfWidth > 0.0f) {
        std::array<math::Vector3, 27> outline;
        outline.front() = outline.back() = origin;
        for (size_t i = 1; i < outline.size() - 1; ++i) {
            const float t = static_cast<float>(i - 1) / static_cast<float>(outline.size() - 3);
            outline[i] = origin + direction(radians + (2.0f * t - 1.0f) * halfWidth) * radius;
        }
        DrawWorldPolyline(ctx, dl, outline, false, vpMin, vpSize, IM_COL32(255, 211, 91, 145), 1.5f);
    }
    if (water->waveAuthoring.secondaryStrength > 0.0f && std::isfinite(water->waveAuthoring.secondaryHeadingDegrees))
        DrawDirectionLine(ctx, dl, origin, direction(water->waveAuthoring.secondaryHeadingDegrees * (math::PI / 180.0f)),
            radius * 0.72f, vpMin, vpSize, IM_COL32(194, 151, 255, 225));
    DrawDirectionLine(ctx, dl, origin, direction(radians), radius, vpMin, vpSize, IM_COL32(255, 211, 91, 245));
    bool hovered = false;
    if (WorldToScreen(origin + direction(radians) * radius, ctx, vpMin, vpSize, screen)) {
        const ImVec2 mouse = ImGui::GetMousePos();
        hovered = canStart && std::hypot(mouse.x - screen.x, mouse.y - screen.y) <= 10.0f;
        dl->AddCircleFilled(screen, hovered || active ? 6.0f : 4.0f, IM_COL32(255, 211, 91, 245));
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip(LOCT("Main Swell %.1f deg\nDrag to set the travel direction"), heading);
            if (!active && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                drag = {owner, generation, lifetime, heading, false};
            }
        }
    }
    if (active && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (drag.moved && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            OpArgs args;
            args.Set("heading", drag.candidate);
            RunOperator(ctx, "water.set_wave_heading", args);
        }
        drag = {};
    }
    return active || hovered;
}

namespace {

/// @note ナビゲーションギズモ。ImGuizmo::ViewManipulate の立方体は向きもクリック先も読み取りづらかったので置き換えた。
/// @note 操作は «ボールをクリック = その軸の視点へ回り込む» と «ギズモ内ドラッグ = オービット» の 2 つだけ。

constexpr float kNavSize      = 104.0f;  ///< ギズモ全体の一辺 [px]
constexpr float kNavPadding   = 10.0f;   ///< ビューポート右上からの余白 [px]
constexpr float kNavBallNearR = 11.0f;   ///< 手前側のボール半径 [px]
constexpr float kNavBallFarR  = 7.5f;    ///< 奥側のボール半径 [px]
constexpr float kNavSnapTime  = 0.26f;   ///< 軸クリック時の視点移動 [s]
constexpr float kNavDragSlop  = 4.0f;    ///< クリックとドラッグを分けるしきい値 [px]
constexpr float kNavOrbitSens = 0.45f;   ///< ドラッグ 1px あたりの回転 [deg]

/// @brief 6 方向の定義。描画・当たり判定はこの並びの添字で参照する。
struct NavAxis {
    math::Vector3 dir; ///< 軸の方向 (ワールド空間の単位ベクトル)。
    int           colorIndex; ///< kNavAxisColor の添字 (X=0, Y=1, Z=2)。
    const char*   label; ///< 軸のラベル。
    bool          positive;    ///< 正方向だけ中心から線を引き、ラベルを常時出す
};

const NavAxis kNavAxes[6] = {
    { {  1.0f,  0.0f,  0.0f }, 0, "X", true  },
    { { -1.0f,  0.0f,  0.0f }, 0, "X", false },
    { {  0.0f,  1.0f,  0.0f }, 1, "Y", true  },
    { {  0.0f, -1.0f,  0.0f }, 1, "Y", false },
    { {  0.0f,  0.0f,  1.0f }, 2, "Z", true  },
    { {  0.0f,  0.0f, -1.0f }, 2, "Z", false },
};

const ImU32 kNavAxisColor[3] = {
    IM_COL32(238,  86, 100, 255),
    IM_COL32(150, 208,  72, 255),
    IM_COL32( 74, 144, 236, 255),
};

/// @brief フレームをまたぐ操作状態。
/// @note ViewportPanel が «ギズモがマウスを取っているか» を前フレームの結果で問い合わせるため静的に持つ。
struct NavGizmoState {
    bool   hovered     = false; ///< ギズモにマウスが乗っていれば true。
    int    hoveredAxis = -1; ///< ホバー中の軸の添字。なければ -1。
    bool   pressed     = false; ///< ギズモを押している間 true。
    bool   dragging    = false;  ///< しきい値を超えて回した (クリック扱いにしない)
    int    pressedAxis = -1; ///< 押した軸の添字。なければ -1。
    ImVec2 pressPos{};
    float  orbitYaw    = 0.0f;   ///< ドラッグ中に積む yaw [deg]
    float  orbitPitch  = 0.0f;   ///< ドラッグ中に積む pitch [deg]

    /// @note 補間は Slerp でなく yaw/pitch で行う。DebugCamera は yaw/pitch から姿勢を組むので、ロールが混ざると着地時に水平がずれる。
    bool  animActive = false;
    float animT      = 0.0f; ///< 補間の進行度 (0 = from、1 = to)。
    float fromYaw = 0.0f, fromPitch = 0.0f; ///< 補間開始時の yaw [deg]。
    float toYaw   = 0.0f, toPitch   = 0.0f; ///< 補間先の yaw [deg]。
};

NavGizmoState g_navGizmo;

/// @brief 明度と不透明度をまとめて調整する (奥行きフェードとホバー強調)。
ImU32 NavShade(ImU32 color, float brightness, float alpha)
{
    const auto ch = [&](int shift) {
        const float v = static_cast<float>((color >> shift) & 0xFFu) * brightness;
        return static_cast<ImU32>(math::Clamp(v, 0.0f, 255.0f));
    };
    return IM_COL32(ch(IM_COL32_R_SHIFT), ch(IM_COL32_G_SHIFT), ch(IM_COL32_B_SHIFT),
                    static_cast<ImU32>(math::Clamp(alpha * 255.0f, 0.0f, 255.0f)));
}

/// @brief forward からエンジン規約の yaw / pitch [deg] を取り出す。
/// @note DebugCamera::Teleport と同じ式でないと、適用後に内部 yaw/pitch がずれて次のオービットで視点が飛ぶ。
void NavForwardToYawPitch(const math::Vector3& fwd, float& yaw, float& pitch)
{
    pitch = math::ToDeg(std::asin(math::Clamp(-fwd.y, -1.0f, 1.0f)));
    yaw   = math::ToDeg(std::atan2(fwd.x, fwd.z));
}

/// @brief ピボットと距離を保ったまま yaw / pitch を Teleport 要求へ流す。
/// @see PointEditorCamera
void NavApplyYawPitch(EditorContext& ctx, float yaw, float pitch)
{
    PointEditorCamera(ctx, yaw, pitch);
}

/// @return from → to の角度差を -180..180 に畳んだ値 (補間で遠回りさせない)。
float NavShortestAngle(float from, float to)
{
    float d = std::fmod(to - from + 540.0f, 360.0f);
    if (d < 0.0f) {
        d += 360.0f;
    }
    return d - 180.0f;
}

} // namespace

bool IsOrientationGizmoHovered()
{
    return g_navGizmo.hovered;
}
bool IsOrientationGizmoActive()
{
    return g_navGizmo.pressed || g_navGizmo.animActive;
}

void DrawOrientationGizmo(EditorContext& ctx, const ImVec2& viewportMin, const ImVec2& viewportSize)
{
    NavGizmoState& s = g_navGizmo;
    if (!ctx.editorCamera) {
        s = NavGizmoState{};
        return;
    }

    const ImVec2 center  = { viewportMin.x + viewportSize.x - kNavSize * 0.5f - kNavPadding,
                             viewportMin.y + kNavSize * 0.5f + kNavPadding };
    const float  radius  = kNavSize * 0.5f;
    const float  axisLen = radius - kNavBallNearR - 1.0f;

    // view 行列の 3x3 は R^T なので、ワールド軸 e_i のビュー空間表現はその i 列目。ビュー空間は左手系で z がそのまま奥行き。
    const math::Matrix4 view = ctx.editorCamera->GetViewMatrix();

    struct NavBall {
        int    axis  = 0; ///< kNavAxes の添字。
        ImVec2 pos{};
        float  depth = 0.0f;  ///< ビュー空間 z。大きいほど奥
    };
    NavBall balls[6];
    for (int i = 0; i < 6; ++i) {
        const math::Vector3& d = kNavAxes[i].dir;
        const math::Vector3  v = {
            view.m[0][0] * d.x + view.m[0][1] * d.y + view.m[0][2] * d.z,
            view.m[1][0] * d.x + view.m[1][1] * d.y + view.m[1][2] * d.z,
            view.m[2][0] * d.x + view.m[2][1] * d.y + view.m[2][2] * d.z,
        };
        balls[i].axis  = i;
        balls[i].pos   = { center.x + v.x * axisLen, center.y - v.y * axisLen };
        balls[i].depth = v.z;
    }

    int order[6] = { 0, 1, 2, 3, 4, 5 };
    std::sort(order, order + 6,
              [&](int a, int b) { return balls[a].depth > balls[b].depth; });

    const ImVec2 mouse = ImGui::GetMousePos();
    const float  mdx   = mouse.x - center.x;
    const float  mdy   = mouse.y - center.y;
    const bool   inRegion = ImGui::IsWindowHovered()
                         && (mdx * mdx + mdy * mdy) <= radius * radius;

    // 重なったボールは手前を優先する (order の後ろほど手前)。
    int hoverAxis = -1;
    if (inRegion && !s.pressed) {
        constexpr float kHitR = kNavBallNearR + 2.0f;
        for (int k = 5; k >= 0; --k) {
            const NavBall& b  = balls[order[k]];
            const float    hx = mouse.x - b.pos.x;
            const float    hy = mouse.y - b.pos.y;
            if (hx * hx + hy * hy <= kHitR * kHitR) {
                hoverAxis = b.axis;
                break;
            }
        }
    }
    s.hovered     = inRegion;
    s.hoveredAxis = s.dragging ? -1 : (s.pressed ? s.pressedAxis : hoverAxis);

    // Alt+左ドラッグは DebugCamera のオービットに割り当て済み。ここでも掴むと回転量が二重になる。
    if (inRegion && !ImGui::GetIO().KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        s.pressed     = true;
        s.dragging    = false;
        s.pressedAxis = hoverAxis;
        s.pressPos    = mouse;
        s.animActive  = false;
        NavForwardToYawPitch(ctx.editorCamera->GetForward(), s.orbitYaw, s.orbitPitch);
    }

    if (s.pressed) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const float mx = mouse.x - s.pressPos.x;
            const float my = mouse.y - s.pressPos.y;
            if (!s.dragging && (mx * mx + my * my) > kNavDragSlop * kNavDragSlop) {
                s.dragging = true;
            }
            if (s.dragging) {
                const ImVec2 delta = ImGui::GetIO().MouseDelta;
                s.orbitYaw   += delta.x * kNavOrbitSens;
                s.orbitPitch += delta.y * kNavOrbitSens;
                s.orbitPitch  = math::Clamp(s.orbitPitch, -89.0f, 89.0f);
                NavApplyYawPitch(ctx, s.orbitYaw, s.orbitPitch);
            }
        } else {
            if (!s.dragging && s.pressedAxis >= 0) {
                const math::Vector3 targetFwd = kNavAxes[s.pressedAxis].dir * -1.0f;
                float toYaw = 0.0f, toPitch = 0.0f;
                NavForwardToYawPitch(targetFwd, toYaw, toPitch);
                NavForwardToYawPitch(ctx.editorCamera->GetForward(), s.fromYaw, s.fromPitch);
                // 真上・真下は yaw が定まらないので今の向きを保つ。
                if (kNavAxes[s.pressedAxis].dir.y != 0.0f) {
                    toYaw = s.fromYaw;
                }
                s.toYaw      = s.fromYaw + NavShortestAngle(s.fromYaw, toYaw);
                s.toPitch    = math::Clamp(toPitch, -89.9f, 89.9f);
                s.animT      = 0.0f;
                s.animActive = true;
            }
            s.pressed  = false;
            s.dragging = false;
        }
    }

    if (s.animActive) {
        s.animT += ImGui::GetIO().DeltaTime / kNavSnapTime;
        const float t = math::Clamp(s.animT, 0.0f, 1.0f);
        const float e = t * t * (3.0f - 2.0f * t);
        NavApplyYawPitch(ctx,
                         s.fromYaw   + (s.toYaw   - s.fromYaw)   * e,
                         s.fromPitch + (s.toPitch - s.fromPitch) * e);
        if (t >= 1.0f) {
            s.animActive = false;
        }
    }

    // 背景円は描かない (シーンの見通しを塞ぐ)。代わりにボールと軸線に暗い縁取りを持たせる。
    ImDrawList* dl = ImGui::GetWindowDrawList();

    for (int k = 0; k < 6; ++k) {
        const NavBall& b  = balls[order[k]];
        const NavAxis& ax = kNavAxes[b.axis];

        const float far01 = math::Clamp(b.depth * 0.5f + 0.5f, 0.0f, 1.0f);
        const float ballR = kNavBallNearR + (kNavBallFarR - kNavBallNearR) * far01;
        const float fade  = 1.0f - far01 * 0.45f;
        const bool  hot   = (s.hoveredAxis == b.axis);
        const ImU32 base  = kNavAxisColor[ax.colorIndex];

        if (ax.positive) {
            const float w = hot ? 3.0f : 2.2f;
            dl->AddLine(center, b.pos, IM_COL32(0, 0, 0, static_cast<int>(90 * fade)), w + 2.0f);
            dl->AddLine(center, b.pos, NavShade(base, hot ? 1.15f : 1.0f, 0.9f * fade), w);
        }

        if (ax.positive || hot) {
            dl->AddCircleFilled(b.pos, ballR, NavShade(base, hot ? 1.2f : 1.0f, fade), 20);
            dl->AddCircle(b.pos, ballR, NavShade(IM_COL32(0, 0, 0, 255), 1.0f, 0.47f * fade),
                          20, 1.5f);
        } else {
            dl->AddCircleFilled(b.pos, ballR, NavShade(base, 0.30f, 0.85f * fade), 20);
            dl->AddCircle(b.pos, ballR, NavShade(base, 1.0f, 0.90f * fade), 20, 1.8f);
        }

        // 奥に回って縮んだボールは文字が潰れるのでラベルを出さない。
        if ((ax.positive || hot) && ballR >= 9.0f) {
            const ImVec2 ts = ImGui::CalcTextSize(ax.label);
            dl->AddText({ b.pos.x - ts.x * 0.5f, b.pos.y - ts.y * 0.5f },
                        NavShade(IM_COL32(18, 18, 20, 255), 1.0f, 0.92f * fade), ax.label);
        }

        if (hot) {
            dl->AddCircle(b.pos, ballR + 3.0f, IM_COL32(255, 255, 255, 210), 24, 1.6f);
        }
    }
}

void DrawGizmo(EditorContext& ctx,
               const ImVec2& viewportMin,
               const ImVec2& viewportSize,
               int& lastOp,
               int& lastMode,
               bool& prevOver,
               bool& prevUsing)
{
    auto& edit = ActiveGizmoEdit();
    const bool temporary = ctx.playMode && !ctx.playMode->IsInEditor();
    scene::EntityID selected = ctx.PrimarySelected();
    if (!selected.IsValid() || !ctx.activeScene || !ctx.editorCamera
        || (temporary && !ctx.playMode->CanEditTemporaryScene(ctx.activeScene))) {
        if (edit.active || prevOver || prevUsing) {
            CancelGizmoEdit(ctx, lastOp, lastMode, prevOver, prevUsing);
        }
        return;
    }

    scene::GameObject* go = ctx.activeScene->GetGameObject(selected);
    if (!go || (temporary && ctx.IsLocked(selected))) {
        if (edit.active || prevOver || prevUsing) {
            CancelGizmoEdit(ctx, lastOp, lastMode, prevOver, prevUsing);
        }
        return;
    }
    const bool targetPointSelection = HasTargetPointSelection(ctx);
    if (targetPointSelection && !temporary && !IsControlPointAuthoringAllowed(ctx)) {
        if (edit.active) {
            CancelGizmoEdit(ctx, lastOp, lastMode, prevOver, prevUsing);
        }
        return;
    }
    if (targetPointSelection) {
        const bool validPose = std::all_of(ctx.selectedEntities.begin(), ctx.selectedEntities.end(),
            [&ctx](scene::EntityID id) {
                scene::GameObject* selectedObject = ctx.activeScene->GetGameObject(id);
                const auto* marker = selectedObject
                    ? selectedObject->GetComponent<scene::TargetPointComponent>() : nullptr;
                return !marker || (!ctx.IsLocked(id) && IsFiniteTargetPointPose(selectedObject->transform));
            });
        if (!validPose) {
            if (edit.active || prevOver || prevUsing) {
                CancelGizmoEdit(ctx, lastOp, lastMode, prevOver, prevUsing);
            }
            return;
        }
    }

    const math::Matrix4 view = ctx.editorCamera->GetViewMatrix();
    const math::Matrix4 projection = ctx.editorCamera->GetProjectionMatrix();

    // Pivot はプライマリのワールド行列をそのまま使う。Center は選択バウンズ中心に置き、回転は Local のときだけプライマリのワールド回転を借りる。
    // Center ではギズモ行列がどの Transform とも一致しないので、«ギズモの移動量» を全対象へ相対適用する経路に一本化する。
    const bool centerPivot = (ctx.gizmoPivot == EditorContext::GizmoPivot::Center);
    math::Matrix4 gizmoWorldRow = go->transform.GetWorldMatrix();
    if (centerPivot) {
        math::Vector3 center{};
        float         radius = 0.0f;
        if (ComputeSelectionBounds(ctx, center, radius)) {
            math::Matrix4 basis = math::Matrix4::Identity();
            if (ctx.gizmoSpace == EditorContext::GizmoSpace::Local) {
                basis = math::Matrix4::Rotate(go->transform.worldRotation);
            }
            basis.m[0][3] = center.x;
            basis.m[1][3] = center.y;
            basis.m[2][3] = center.z;
            gizmoWorldRow = basis;
        }
    }
    // シミュレーション中のオブジェクトはフレーム間で動くことがある。ImGuizmo のドラッグ基準をカーソルの下に保つ。
    math::Matrix4 worldCol = ToColumnMajor(temporary && edit.active ? edit.playGizmoWorld : gizmoWorldRow);
    const bool orthographic = IsOrthographicProjection(ctx.editorCamera->m_projection);
    if (temporary && !edit.active && !orthographic) {
        // 動いている対象がカメラの背後を通ると、ImGuizmo はクリップ矩形を戻さずに終了する。
        const math::Vector4 origin{worldCol.m[3][0], worldCol.m[3][1], worldCol.m[3][2], 1.0f};
        if ((projection * (view * origin)).z < 0.001f) {
            prevOver = false;
            return;
        }
    }

    auto& style = ImGuizmo::GetStyle();
    style.Colors[ImGuizmo::SELECTION] = ImVec4(1.0f, 0.95f, 0.05f, 1.0f);
    style.Colors[ImGuizmo::INACTIVE] = ImVec4(0.75f, 0.75f, 0.75f, 0.75f);
    style.TranslationLineThickness = 4.0f;
    style.RotationLineThickness = 4.0f;
    style.ScaleLineThickness = 4.0f;

    ImGuizmo::SetDrawlist();
    ImGuizmo::Enable(true);
    // ImGuizmo はハンドルの大きさを射影から逆算するので、ここを間違えると正投影でハンドルが伸び縮みして掴めない。
    ImGuizmo::SetOrthographic(orthographic);
    ImGuizmo::SetRect(viewportMin.x, viewportMin.y, viewportSize.x, viewportSize.y);

    ImGuizmo::OPERATION op = ImGuizmo::TRANSLATE;
    if (ctx.gizmoMode == EditorContext::GizmoMode::Rotate) {
        op = ImGuizmo::ROTATE;
    }
    if (ctx.gizmoMode == EditorContext::GizmoMode::Scale) {
        op = ImGuizmo::SCALE;
    }

    ImGuizmo::MODE mode = (ctx.gizmoSpace == EditorContext::GizmoSpace::World)
        ? ImGuizmo::WORLD
        : ImGuizmo::LOCAL;

    const float snapVal = (ctx.gizmoMode == EditorContext::GizmoMode::Rotate) ? ctx.snapRot
                        : (ctx.gizmoMode == EditorContext::GizmoMode::Scale)  ? ctx.snapScale
                        :                                                        ctx.snapPos;
    float snap[3] = { snapVal, snapVal, snapVal };
    const int opInt = static_cast<int>(op);
    const int modeInt = static_cast<int>(mode);
    if (lastOp != opInt || lastMode != modeInt) {
        lastOp = opInt;
        lastMode = modeInt;
    }

    // Unity と同じく Ctrl 押下中はモーメンタリスナップ。設定でスナップ ON なら常時。
    const bool snapActive = ctx.snapEnabled || ImGui::GetIO().KeyCtrl;

    if (edit.active) {
        bool valid = edit.scene == ctx.activeScene
            && edit.sceneGeneration == ctx.activeScene->GetRenderSceneGeneration()
            && edit.temporary == temporary
            && edit.selection == ctx.selectedEntities
            && edit.entityIds.size() == edit.instanceIds.size()
            && edit.entityIds.size() == edit.before.size()
            && edit.entityIds.size() == edit.lastApplied.size()
            && edit.entityIds.size() == edit.startWorld.size()
            && edit.entityIds.size() == edit.startWorldScale.size()
            && edit.entityIds.size() == edit.applyDelta.size()
            && edit.mode == ctx.gizmoMode
            && edit.space == ctx.gizmoSpace
            && edit.pivot == ctx.gizmoPivot;
        for (std::size_t i = 0; valid && i < edit.entityIds.size(); ++i) {
            scene::GameObject* target = ctx.activeScene->GetGameObject(edit.entityIds[i]);
            valid = target && target->instanceId == edit.instanceIds[i]
                && ctx.activeScene->FindByGuid(edit.instanceIds[i]) == target
                && (temporary || TransformAuthoringValuesEqual(target->transform, edit.lastApplied[i]));
        }
        if (!valid) {
            CancelGizmoEdit(ctx, lastOp, lastMode, prevOver, prevUsing);
            return;
        }
    }

    const math::Matrix4 viewCol = ToColumnMajor(view);
    const math::Matrix4 projCol = ToColumnMajor(projection);
    const bool manipulated = ImGuizmo::Manipulate(
        &viewCol.m[0][0],
        &projCol.m[0][0],
        op,
        mode,
        &worldCol.m[0][0],
        nullptr,
        snapActive ? snap : nullptr);

    const bool gizmoOver = ImGuizmo::IsOver();
    const bool gizmoUsing = ImGuizmo::IsUsing();
    const bool wasUsing = prevUsing;
    if (temporary && wasUsing && gizmoUsing && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        // ウィンドウの外でマウスを離すと、Scale と Rotate で ImGuizmo のドラッグ状態が残ることがある。
        CancelGizmoEdit(ctx, lastOp, lastMode, prevOver, prevUsing);
        return;
    }

    if (gizmoUsing && !wasUsing) {
        edit.scene = ctx.activeScene;
        edit.sceneGeneration = ctx.activeScene->GetRenderSceneGeneration();
        edit.selection = ctx.selectedEntities;
        edit.entityIds.clear();
        edit.instanceIds.clear();
        edit.before.clear();
        edit.lastApplied.clear();
        edit.startWorldScale.clear();
        edit.startWorld.clear();
        edit.applyDelta.clear();

        // 子は親に追従するので、選択済みの祖先を持つ対象へ delta を掛けると二重に動く。
        std::unordered_set<const scene::GameObject*> roots;
        for (const auto id : CollectHierarchyRoots(*ctx.activeScene, ctx.selectedEntities)) {
            roots.insert(ctx.activeScene->GetGameObject(id));
        }
        std::unordered_set<const scene::GameObject*> locked;
        locked.reserve(ctx.lockedEntities.size());
        for (const auto id : ctx.lockedEntities)
            if (const auto* object = ctx.activeScene->GetGameObject(id)) {
                locked.insert(object);
            }

        edit.entityIds.push_back(go->GetID());
        edit.instanceIds.push_back(go->instanceId);
        edit.before.push_back(go->transform);
        edit.lastApplied.push_back(go->transform);
        edit.startWorldScale.push_back(go->transform.worldScale);
        edit.startWorld.push_back(go->transform.GetWorldMatrix());
        edit.applyDelta.push_back(centerPivot && roots.contains(go));

        for (scene::EntityID id : ctx.selectedEntities) {
            if (id == selected) {
                continue;
            }
            scene::GameObject* sel = ctx.activeScene->GetGameObject(id);
            if (!sel || locked.contains(sel)) {
                continue;
            }
            edit.entityIds.push_back(sel->GetID());
            edit.instanceIds.push_back(sel->instanceId);
            edit.before.push_back(sel->transform);
            edit.lastApplied.push_back(sel->transform);
            edit.startWorldScale.push_back(sel->transform.worldScale);
            edit.startWorld.push_back(sel->transform.GetWorldMatrix());
            edit.applyDelta.push_back(roots.contains(sel));
        }

        edit.gizmoStartWorldInv = math::Matrix4::Inverse(gizmoWorldRow);
        edit.mode        = ctx.gizmoMode;
        edit.space       = ctx.gizmoSpace;
        edit.pivot       = ctx.gizmoPivot;
        edit.temporary   = temporary;
        edit.playPoseChanged = false;
        edit.active      = true;
    }

    if (gizmoOver != prevOver || gizmoUsing != prevUsing) {
        prevOver = gizmoOver;
        prevUsing = gizmoUsing;
    }

    const math::Matrix4 worldRow = math::Matrix4::Transpose(worldCol);
    if (temporary) {
        if (!edit.active) {
            return;
        }
        edit.playGizmoWorld = worldRow;
        edit.playPoseChanged |= manipulated;
        edit.active = gizmoUsing;
        if (!edit.playPoseChanged) {
            return;
        }
    } else if (!gizmoUsing) {
        if (wasUsing && edit.active) {
            // 全対象の before/after を 1 コマンドにまとめる。分けるとマルチ選択の移動を選択数だけ Ctrl+Z する羽目になる。
            scene::Scene* scene = ctx.activeScene;
            const std::vector<std::string> ids = edit.instanceIds;
            const std::vector<scene::Transform> before = edit.before;
            std::vector<scene::Transform> after;
            after.reserve(ids.size());
            bool anyChanged = false;
            for (std::size_t i = 0; i < ids.size(); ++i) {
                scene::GameObject* obj = scene->FindByGuid(ids[i]);
                after.push_back(obj ? obj->transform : before[i]);
                if (obj && !TransformAuthoringValuesEqual(before[i], after[i])) {
                    anyChanged = true;
                }
            }
            const auto markDirty = ctx.markSceneDirty;
            const char* description =
                edit.mode == EditorContext::GizmoMode::Rotate ? "Rotate GameObject" :
                edit.mode == EditorContext::GizmoMode::Scale ? "Scale GameObject" :
                                                               "Move GameObject";
            if (ctx.undoStack && anyChanged) {
                auto applyAll = [scene, ids, markDirty](const std::vector<scene::Transform>& values) {
                    for (std::size_t i = 0; i < ids.size(); ++i)
                        if (auto* target = scene->FindByGuid(ids[i])) {
                            target->transform = values[i];
                        }
                    if (markDirty) {
                        markDirty();
                    }
                };
                ctx.undoStack->Push(std::make_unique<LambdaCommand>(
                    description,
                    [applyAll, after]() { applyAll(after); },
                    [applyAll, before]() { applyAll(before); }));
            }
            if (anyChanged && ctx.markSceneDirty) {
                ctx.markSceneDirty();
            }
            edit.active = false;
        }
        return;
    }

    // 添字 0 (プライマリ) より先に他へ適用する。選択中の親が動いた後にプライマリのワールド行列を書けば、プライマリはギズモ位置へ一致する。
    auto applySelectionTransform = [&ctx, &edit, temporary](scene::GameObject& target,
                                                          const math::Matrix4& transform,
                                                          std::size_t index) {
        const bool singleTargetPoint = ctx.selectedEntities.size() == 1
            && target.GetComponent<scene::TargetPointComponent>() != nullptr;
        if (singleTargetPoint && edit.mode == EditorContext::GizmoMode::Rotate) {
            static_cast<void>(ApplySingleTargetPointRotation(target, transform, edit.startWorldScale[index]));
        } else if (singleTargetPoint && edit.mode == EditorContext::GizmoMode::Scale) {
            ApplySingleTargetPointScale(target, transform, edit.before[index]);
        } else {
            ApplyWorldRowToTransform(target, transform);
        }
        if (temporary) {
            // PhysicsSystem は、次の固定ステップで明示的な Transform のポーズを取り込む。
            scene::FlushWorldTransforms(target);
            auto* body = target.GetComponent<scene::RigidBodyComponent>();
            if (body && body->enabled && body->rigidBody && !body->rigidBody->IsStatic()) {
                body->rigidBody->WakeUp();
            }
        }
    };
    const math::Matrix4 delta = worldRow * edit.gizmoStartWorldInv;
    for (std::size_t i = edit.instanceIds.size(); i-- > 0; ) {
        if (!edit.applyDelta[i]) {
            continue;
        }
        if (auto* other = ctx.activeScene->FindByGuid(edit.instanceIds[i])) {
            applySelectionTransform(*other, delta * edit.startWorld[i], i);
        }
    }

    // Pivot のギズモ行列はプライマリ自身のワールド行列なので直接書き戻す。
    if (!centerPivot) {
        applySelectionTransform(*go, worldRow, 0);
    }

    for (std::size_t i = 0; i < edit.entityIds.size(); ++i) {
        if (auto* target = ctx.activeScene->GetGameObject(edit.entityIds[i])) {
            edit.lastApplied[i] = target->transform;
        }
    }
}

} // namespace fbzz::editor
