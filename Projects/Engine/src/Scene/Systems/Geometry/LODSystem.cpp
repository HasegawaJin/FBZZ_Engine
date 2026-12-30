/// @file    LODSystem.cpp
/// @brief   LODGroupComponent の参照解決と Renderer 可視性の更新。
/// @author  Hasegawa Jin
/// @date    2026-07-15

/// @note enabled と lodVisible を分離し、ユーザーが設定した Renderer 有効状態を上書きしない。
#include <Engine/Scene/Systems/Geometry/LODSystem.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cmath>

namespace fbzz::scene {
namespace {

/// @note dither: Rendering/LodDither.hlsli のしきい値。0 = 遷移なし、>0 = 出現中、<0 = 退場中。
void SetRendererVisible(Scene& scene, LODRendererReference& reference, bool visible,
                        float dither = 0.0f)
{
    if (!scene.IsValid(reference.entity) && !reference.instanceId.empty()) {
        if (GameObject* resolved = scene.FindByGuid(reference.instanceId)) {
            reference.entity = resolved->GetID();
        }
    }
    if (!scene.IsValid(reference.entity)) {
        return;
    }
    if (auto* mesh = scene.GetComponent<MeshRenderer>(reference.entity)) {
        mesh->lodVisible = visible;
        mesh->lodDither  = dither;
    }
    if (auto* skinned = scene.GetComponent<SkinnedMeshRenderer>(reference.entity)) {
        skinned->lodVisible = visible;
        skinned->lodDither  = dither;
    }
}

} // namespace

ComponentAccess LODSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<CameraComponent, TargetPointComponent>()
        .Writes<LODGroupComponent, MeshRenderer, SkinnedMeshRenderer, Transform>();
}

OrderingHints LODSystem::GetOrder() const
{
    return OrderingHints{}.After<TransformLateUpdate>();
}

namespace {
/// 距離の基準にするメインカメラ。
struct MainCameraView {
    const CameraComponent* camera = nullptr; ///< 有効で isMain のカメラ。無ければ null。
    const Transform* transform = nullptr; ///< そのカメラの変換。
};

/// @brief LODGroup が削除・無効化された直後も、前フレームの非表示状態を Renderer に残さないよう全 Renderer を可視へ戻す。
void ResetRendererLodStates(Scene& scene)
{
    FBZZ_PROFILE_SCOPE("LODSystem::RestoreRenderers");
    for (EntityID id : scene.GetEntities<MeshRenderer>())
        if (auto* renderer = scene.GetComponent<MeshRenderer>(id)) {
            renderer->lodVisible = true;
            renderer->lodDither  = 0.0f;
        }
    for (EntityID id : scene.GetEntities<SkinnedMeshRenderer>())
        if (auto* renderer = scene.GetComponent<SkinnedMeshRenderer>(id)) {
            renderer->lodVisible = true;
            renderer->lodDither  = 0.0f;
        }
}

/// @brief 距離の基準にするメインカメラ (有効で isMain のもの) を探す。
MainCameraView FindMainCameraView(Scene& scene)
{
    for (EntityID id : scene.GetEntities<CameraComponent>()) {
        const auto* candidate = scene.GetComponent<CameraComponent>(id);
        const auto* go = scene.GetGameObject(id);
        if (candidate && candidate->enabled && candidate->isMain && go && go->activeInHierarchy()) {
            return {candidate, &go->transform};
        }
    }
    return {};
}

/// @brief 全段を表示に戻し、LOD の状態を未決定へ戻す。
void RestoreAllLevels(Scene& scene, LODGroupComponent& group)
{
    for (auto& level : group.levels)
        for (auto& renderer : level.renderers) {
            SetRendererVisible(scene, renderer, true);
        }
    group.activeLevel = -1;
    group.fadingLevel = -1;
    group.fadeElapsed = 0.0f;
}

/// @brief カメラからの距離と画角、グループの大きさ・スケールから、画面に対する見かけの高さの比を求める。
float ProjectedHeightRatio(const LODGroupComponent& group, const GameObject& go, const math::Vector3& center,
                           const MainCameraView& view)
{
    constexpr float DEG_TO_RAD = 3.14159265358979323846f / 180.0f;
    const float distance = (center - view.transform->worldPosition).Length();
    const float halfFov = (std::max)(view.camera->fovY, 1.0f) * 0.5f * DEG_TO_RAD;
    const float worldScale = (std::max)(
        (std::max)(std::fabs(go.transform.worldScale.x),
                   std::fabs(go.transform.worldScale.y)),
        std::fabs(go.transform.worldScale.z));
    return distance <= 0.001f
        ? 1.0f
        : ((std::max)(group.size, 0.0f) * worldScale) /
          (2.0f * distance * std::tan(halfFov));
}

/// @brief 見かけの高さが各段のしきい値以上になる最初の段を選ぶ。どれにも満たなければ、カリング指定が無い限り最後の段にする。
/// @return 選んだ段。levels.size() は「最後のレベルより遠い = カリング」を意味する。
size_t SelectLodLevel(const LODGroupComponent& group, float projectedHeight)
{
    size_t selected = group.levels.size();
    for (size_t i = 0; i < group.levels.size(); ++i) {
        if (projectedHeight >= group.levels[i].screenRelativeHeight) {
            selected = i;
            break;
        }
    }
    if (selected == group.levels.size() && !group.cullBelowLastLevel) {
        selected = group.levels.size() - 1;
    }
    return selected;
}

/// @brief 段が切り替わった直後は旧い段をフェードアウトさせる。フェードの進み具合 fadeT (0..1) を経過時間から求めて返す。
float AdvanceLodFade(LODGroupComponent& group, int selectedLevel, float dt)
{
    // 遷移状態も同じ番号で持ち、-1 は「まだ一度も決まっていない」だけに使う。
    if (group.activeLevel != selectedLevel) {
        // 遷移中にさらに切り替わったら、退場中だったレベルは即座に消す。3 レベルを
        // 同時にディザすると市松が噛み合わず穴が開く。速く動くカメラでは 1 段飛ばしが普通に起きる。
        group.fadingLevel = (group.activeLevel >= 0) ? group.activeLevel : -1;
        group.activeLevel = selectedLevel;
        group.fadeElapsed = 0.0f;
    }

    const float fadeDuration = (std::max)(group.fadeDuration, 0.0f);
    float fadeT = 1.0f;
    if (group.fadingLevel >= 0 && fadeDuration > 0.0f) {
        group.fadeElapsed += dt;
        fadeT = (std::min)(group.fadeElapsed / fadeDuration, 1.0f);
    }
    if (fadeT >= 1.0f) {
        group.fadingLevel = -1;
    }
    return fadeT;
}

/// @brief 選んだ段 (出現側) と退場中の段を、逆向きのディザしきい値で表示する。
void ApplyLodVisibility(Scene& scene, LODGroupComponent& group, size_t selected, float fadeT)
{
    const bool fading = group.fadingLevel >= 0;
    if (selected < group.levels.size()) {
        // 出現中は正のしきい値。遷移していなければ 0 (全画素)。
        const float dither = fading ? fadeT : 0.0f;
        for (auto& renderer : group.levels[selected].renderers) {
            SetRendererVisible(scene, renderer, true, dither);
        }
    }
    if (fading && static_cast<size_t>(group.fadingLevel) < group.levels.size()) {
        // 退場中は負のしきい値。出現側と判定の向きが逆になり、2 つで画面が埋まる。
        for (auto& renderer : group.levels[group.fadingLevel].renderers) {
            SetRendererVisible(scene, renderer, true, -fadeT);
        }
    }
}

/// @brief LOD グループ 1 件について、見かけの大きさで表示する段を選び、段の切り替えをディザでフェードさせる。
void UpdateLodGroup(SystemContext& ctx, const MainCameraView& view, EntityID id)
{
    auto* group = ctx.scene.GetComponent<LODGroupComponent>(id);
    const auto* go = ctx.scene.GetGameObject(id);
    if (!group || !go) {
        return;
    }

    // いったん全段を非表示にし、以降で表示する段だけを戻す。
    for (auto& level : group->levels)
        for (auto& renderer : level.renderers) {
            SetRendererVisible(ctx.scene, renderer, false);
        }

    // 親ごと無効化された LOD も «無効» と同じく全段を戻す。描画側は activeInHierarchy で子ごと落とすので、戻しておけば再有効化で元の見た目から始まる。
    if (!group->enabled || !go->activeInHierarchy() || !view.camera || !view.transform || group->levels.empty()) {
        RestoreAllLevels(ctx.scene, *group);
        return;
    }

    // 中心の入力元 (所有者の原点か TargetPoint 参照か) はアダプターが吸収し、ここでは解決済みの位置だけを受け取る。
    math::Vector3 center = go->transform.worldPosition;
    const bool centerValid = ResolveLODGroupCenter(ctx.scene, *go, *group, center);
    // 中心が解決できない場合は、警告を (状態が変わったときだけ) 出し、全段を表示して LOD の判定を止める。
    if (!centerValid) {
        if (group->runtimeCenterValid || group->runtimeCenterDiagnosticGuid != group->centerTarget.guid)
            FBZZ_LOG_WARN("LODGroup: center reference is missing, inactive or invalid on entity %u:%u.", id.index, id.generation);
        group->runtimeCenterValid = false;
        group->runtimeCenterDiagnosticGuid = group->centerTarget.guid;
        RestoreAllLevels(ctx.scene, *group);
        return;
    }
    group->runtimeCenterValid = true;
    group->runtimeCenterDiagnosticGuid.clear();
    const float projectedHeight = ProjectedHeightRatio(*group, *go, center, view);
    const size_t selected = SelectLodLevel(*group, projectedHeight);
    const float fadeT = AdvanceLodFade(*group, static_cast<int>(selected), ctx.dt);
    ApplyLodVisibility(ctx.scene, *group, selected, fadeT);
}
}

void LODSystem::Update(SystemContext& ctx)
{
    // world は直前の TransformLateUpdate (GetOrder で必ずこの前) が確定させている。ここで全体をもう一度計算し直さない。
    // 計算し直すと 22 台 (約 9,500 個) で 0.4 ms かかるうえ、シミュレーション中は剛体の描画補間を物理の確定姿勢で上書きしてしまう。
    const auto groups = ctx.scene.GetEntities<LODGroupComponent>();
    if (groups.empty()) {
        // 表示の状態を書くのはこのシステムだけなので、LODGroup が無ければ、顔ぶれが同じ間は戻した状態のまま変わらない。
        const RestoredRenderers current{
            ctx.scene.GetRenderSceneGeneration(),
            detail::ComponentStorageAccess<LODGroupComponent>::Get(ctx.scene).GetStructureRevision(),
            detail::ComponentStorageAccess<MeshRenderer>::Get(ctx.scene).GetStructureRevision(),
            detail::ComponentStorageAccess<SkinnedMeshRenderer>::Get(ctx.scene).GetStructureRevision()
        };
        if (m_restored != current) {
            ResetRendererLodStates(ctx.scene);
            m_restored = current;
        }
        return;
    }

    m_restored.reset();
    ResetRendererLodStates(ctx.scene);
    const MainCameraView view = FindMainCameraView(ctx.scene);
    for (EntityID id : groups) {
        UpdateLodGroup(ctx, view, id);
    }
}

} // namespace fbzz::scene
