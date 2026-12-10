/// @file    ControlPointOwnerAdapter.cpp
/// @brief   点を持つ 6 種のコンポーネントを、入力元モードを隠した共通の記述と解決済み点列へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>

#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/ControlPoints/NavigationControlPoints.hpp>
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Scene/Scene.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace fbzz::scene {
namespace {

/// @brief 読み取り境界を、既存アダプターの読み取り文脈へ写す。AUTHORING_INPUT は文脈を使わない。
ControlPointReadContext ReadContextOf(ControlPointResolveIntent intent)
{
    if (intent == ControlPointResolveIntent::RUNTIME_READ) {
        return ControlPointReadContext::RUNTIME;
    }
    return ControlPointReadContext::AUTHORING;
}

/// @brief 参照行の並びから記述の参照行を作る。
template<class Row>
void AppendBindingRows(const std::vector<Row>& bindings, ControlPointSourceView& view)
{
    view.rows.reserve(bindings.size());
    for (const Row& binding : bindings) {
        view.rows.push_back({binding.id, &binding.target});
    }
}

/// @brief 参照指定の点に、元の参照行を対応づける。数値指定または行が足りない点は nullptr のまま。
template<class Row>
const ObjectReference* BindingTargetAt(const ControlPointSourceTraits& traits,
    const std::vector<Row>& bindings, std::size_t index)
{
    if (!traits.targetObjects || index >= bindings.size()) {
        return nullptr;
    }
    return &bindings[index].target;
}

/// @brief 実行時モードを持つ 4 種 (Water / Spline / Line / Patrol) の入力元の記述を作る。
/// @param[in] kind 持ち主の種類。
/// @param[in] component 記述する部品。
/// @param[in] bindings 参照指定のときの参照行。
/// @param[in] inlineCount 数値指定のときの点の数。
/// @return 入力元の記述。
template<class Component, class Row>
ControlPointSourceView DescribeRuntimeModeSource(ControlPointOwnerKind kind, const Component& component,
    const std::vector<Row>& bindings, std::size_t inlineCount)
{
    ControlPointSourceView view;
    view.kind = kind;
    view.traits = ControlPointTraitsOf(component);
    view.hasRuntimeMode = true;
    view.runtimeMode = component.pointRuntimeMode;
    if (view.traits.targetObjects) {
        view.pointCount = bindings.size();
        AppendBindingRows(bindings, view);
    } else {
        view.pointCount = inlineCount;
    }
    return view;
}

/// @brief 読み取りの目的に応じて、元データからの解決か焼き込み込みの読み取りかを選んで呼ぶ。
/// @param[in] intent 読み取りの目的。
/// @param[in] authoring 元データから解決する関数 () -> Snapshot。
/// @param[in] read 文脈つきで読む関数 (ControlPointReadContext) -> Snapshot。
template<class AuthoringFn, class ReadFn>
auto SnapshotFor(ControlPointResolveIntent intent, AuthoringFn authoring, ReadFn read)
{
    if (intent == ControlPointResolveIntent::AUTHORING_INPUT) {
        return authoring();
    }
    return read(ReadContextOf(intent));
}

/// @brief 解決結果の共通項目 (有効・古さ・署名) を一覧へ写す。
template<class Snapshot>
void CopySnapshotHeader(OwnerControlPointList& list, const Snapshot& snapshot)
{
    list.valid = snapshot.valid;
    list.stale = snapshot.bakeStale;
    list.inputSignature = snapshot.inputSignature;
}

/// @brief 点の数だけ、添字から作った点を一覧へ並べる。
/// @param[in,out] list 追加先の一覧。
/// @param[in] count 点の数。
/// @param[in] pointAt 添字から OwnerControlPoint を作る関数。
template<class PointFn>
void AppendPoints(OwnerControlPointList& list, std::size_t count, PointFn pointAt)
{
    list.points.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        list.points.push_back(pointAt(index));
    }
}

/// @brief 一覧の持ち主の種類と、失敗時にも返す座標空間の初期値。
struct OwnerListKind {
    ControlPointOwnerKind kind; ///< 持ち主の種類。
    ControlPointPositionSpace space; ///< 失敗時にも返す座標空間の初期値。
};

/// @brief 解決結果を持つ種別 (Water / Spline / Line / Patrol) の一覧を作る共通の手順。
/// @param[in] listKind 持ち主の種類と座標空間の初期値。
/// @param[in] component 解決する部品。
/// @param[in] intent 読み取りの目的。
/// @param[in] authoring 元データから解決する関数。
/// @param[in] read 文脈つきで読む関数。
/// @param[in] fill 有効な解決結果から、座標空間と点列を一覧へ写す関数 (list, snapshot)。
template<class Component, class AuthoringFn, class ReadFn, class FillFn>
OwnerControlPointList ResolveSnapshotList(const OwnerListKind& listKind,
    const Component& component, ControlPointResolveIntent intent, AuthoringFn authoring, ReadFn read, FillFn fill)
{
    OwnerControlPointList list;
    list.kind = listKind.kind;
    list.traits = ControlPointTraitsOf(component);
    list.space = listKind.space;
    const auto snapshot = SnapshotFor(intent, authoring, read);
    CopySnapshotHeader(list, snapshot);
    if (snapshot.valid) {
        fill(list, snapshot);
    }
    return list;
}

} // namespace

ControlPointSourceTraits ControlPointSourceTraits::From(ControlPointSourceMode mode)
{
    ControlPointSourceTraits traits;
    traits.inlineNumeric = mode == ControlPointSourceMode::INLINE;
    traits.targetObjects = mode == ControlPointSourceMode::POINT_OBJECTS;
    traits.known = traits.inlineNumeric || traits.targetObjects;
    return traits;
}

ControlPointSourceMode ControlPointSourceTraits::ModeFor(bool objects)
{
    if (objects) {
        return ControlPointSourceMode::POINT_OBJECTS;
    }
    return ControlPointSourceMode::INLINE;
}

bool ControlPointSourceView::HasPoints() const
{
    return traits.known && pointCount > 0;
}

bool ControlPointSourceView::ReferencesGuid(std::string_view guid) const
{
    return std::any_of(rows.begin(), rows.end(), [guid](const ControlPointRowRef& row) {
        return row.target && row.target->guid == guid;
    });
}

ControlPointSourceTraits ControlPointTraitsOf(const WaterComponent& component)
{
    return ControlPointSourceTraits::From(component.pointSourceMode);
}

ControlPointSourceTraits ControlPointTraitsOf(const SplineComponent& component)
{
    return ControlPointSourceTraits::From(component.pointSourceMode);
}

ControlPointSourceTraits ControlPointTraitsOf(const LineRendererComponent& component)
{
    return ControlPointSourceTraits::From(component.pointSourceMode);
}

ControlPointSourceTraits ControlPointTraitsOf(const NavMeshPatrolComponent& component)
{
    return ControlPointSourceTraits::From(component.pointSourceMode);
}

ControlPointSourceTraits ControlPointTraitsOf(const NavMeshOffMeshLinkComponent& component)
{
    return ControlPointSourceTraits::From(component.pointSourceMode);
}

ControlPointSourceTraits ControlPointTraitsOf(const LODGroupComponent& component)
{
    return ControlPointSourceTraits::From(component.centerSourceMode);
}

ControlPointSourceView DescribeControlPointSource(const WaterComponent& component)
{
    return DescribeRuntimeModeSource(ControlPointOwnerKind::WATER, component, component.pointBindings,
        component.splinePoints.size());
}

ControlPointSourceView DescribeControlPointSource(const SplineComponent& component)
{
    return DescribeRuntimeModeSource(ControlPointOwnerKind::SPLINE, component, component.pointBindings,
        component.points.size());
}

ControlPointSourceView DescribeControlPointSource(const LineRendererComponent& component)
{
    return DescribeRuntimeModeSource(ControlPointOwnerKind::LINE, component, component.pointBindings,
        component.points.size());
}

ControlPointSourceView DescribeControlPointSource(const NavMeshPatrolComponent& component)
{
    return DescribeRuntimeModeSource(ControlPointOwnerKind::PATROL, component, component.waypointBindings,
        component.waypoints.size());
}

ControlPointSourceView DescribeControlPointSource(const NavMeshOffMeshLinkComponent& component)
{
    ControlPointSourceView view;
    view.kind = ControlPointOwnerKind::OFF_MESH_LINK;
    view.traits = ControlPointTraitsOf(component);
    view.hasRuntimeMode = false;
    view.pointCount = 2;
    if (view.traits.targetObjects) {
        view.rows.push_back({1u, &component.startTarget});
        view.rows.push_back({2u, &component.endTarget});
    }
    return view;
}

ControlPointSourceView DescribeControlPointSource(const LODGroupComponent& component)
{
    ControlPointSourceView view;
    view.kind = ControlPointOwnerKind::LOD_CENTER;
    view.traits = ControlPointTraitsOf(component);
    view.hasRuntimeMode = false;
    if (view.traits.targetObjects) {
        view.pointCount = 1;
        view.rows.push_back({0u, &component.centerTarget});
    }
    return view;
}

OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    WaterComponent& component, ControlPointResolveIntent intent)
{
    return ResolveSnapshotList({ControlPointOwnerKind::WATER, ControlPointPositionSpace::OWNER_LOCAL}, component, intent,
        [&] { return ResolveWaterControlPointAuthoring(scene, ownerId, component, component.pointRuntimeMode); },
        [&](ControlPointReadContext context) { return ResolveWaterControlPoints(scene, ownerId, component, context); },
        [&](OwnerControlPointList& list, const auto& snapshot) {
            AppendPoints(list, snapshot.points.size(), [&](std::size_t index) {
                return OwnerControlPoint{snapshot.points[index].id, snapshot.points[index].localPosition,
                    BindingTargetAt(list.traits, component.pointBindings, index)};
            });
        });
}

OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    SplineComponent& component, ControlPointResolveIntent intent)
{
    return ResolveSnapshotList({ControlPointOwnerKind::SPLINE, ControlPointPositionSpace::OWNER_LOCAL}, component, intent,
        [&] { return ResolveSplinePointAuthoring(scene, ownerId, component, component.pointRuntimeMode); },
        [&](ControlPointReadContext context) { return ResolveSplinePoints(scene, ownerId, component, context); },
        [&](OwnerControlPointList& list, const auto& snapshot) {
            AppendPoints(list, snapshot.points.size(), [&](std::size_t index) {
                return OwnerControlPoint{snapshot.points[index].id, snapshot.points[index].localPosition,
                    BindingTargetAt(list.traits, component.pointBindings, index)};
            });
        });
}

OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    LineRendererComponent& component, ControlPointResolveIntent intent)
{
    return ResolveSnapshotList({ControlPointOwnerKind::LINE, ControlPointPositionSpace::OWNER_LOCAL}, component, intent,
        [&] { return ResolveLineControlPointAuthoring(scene, ownerId, component, component.pointRuntimeMode); },
        [&](ControlPointReadContext context) { return ResolveLineControlPoints(scene, ownerId, component, context); },
        [&](OwnerControlPointList& list, const auto& snapshot) {
            list.space = snapshot.space == LineSpace::World
                ? ControlPointPositionSpace::WORLD : ControlPointPositionSpace::OWNER_LOCAL;
            AppendPoints(list, snapshot.points.size(), [&](std::size_t index) {
                // 数値指定の安定 ID は 1 始まりの並び順、参照指定は行の ID。既存の署名計算と同じ規則。
                std::uint32_t stableId = static_cast<std::uint32_t>(index + 1);
                if (list.traits.targetObjects && index < component.pointBindings.size()) {
                    stableId = component.pointBindings[index].id;
                }
                return OwnerControlPoint{stableId, snapshot.points[index],
                    BindingTargetAt(list.traits, component.pointBindings, index)};
            });
        });
}

OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    const NavMeshPatrolComponent& component, ControlPointResolveIntent intent)
{
    return ResolveSnapshotList({ControlPointOwnerKind::PATROL, ControlPointPositionSpace::WORLD}, component, intent,
        [&] { return ResolveNavMeshPatrolPointAuthoring(scene, ownerId, component, component.pointRuntimeMode); },
        [&](ControlPointReadContext context) { return ResolveNavMeshPatrolPoints(scene, ownerId, component, context); },
        [&](OwnerControlPointList& list, const auto& snapshot) {
            AppendPoints(list, snapshot.points.size(), [&](std::size_t index) {
                return OwnerControlPoint{snapshot.points[index].stableId, snapshot.points[index].worldPosition,
                    BindingTargetAt(list.traits, component.waypointBindings, index)};
            });
        });
}

OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    const NavMeshOffMeshLinkComponent& component, ControlPointResolveIntent intent)
{
    static_cast<void>(intent);
    OwnerControlPointList list;
    list.kind = ControlPointOwnerKind::OFF_MESH_LINK;
    list.traits = ControlPointTraitsOf(component);
    list.space = ControlPointPositionSpace::WORLD;

    const NavMeshOffMeshLinkSnapshot snapshot = ResolveNavMeshOffMeshLinkEndpoints(scene, ownerId, component);
    list.valid = snapshot.valid;
    list.inputSignature = snapshot.inputSignature;
    if (!snapshot.valid) {
        return list;
    }
    const ObjectReference* startTarget = nullptr;
    const ObjectReference* endTarget = nullptr;
    if (list.traits.targetObjects) {
        startTarget = &component.startTarget;
        endTarget = &component.endTarget;
    }
    list.points.push_back({1u, snapshot.startPoint, startTarget});
    list.points.push_back({2u, snapshot.endPoint, endTarget});
    return list;
}

bool ResolveLODGroupCenter(Scene& scene, const GameObject& owner,
    LODGroupComponent& group, math::Vector3& center)
{
    center = owner.transform.worldPosition;
    const ControlPointSourceTraits traits = ControlPointTraitsOf(group);
    if (traits.inlineNumeric) {
        return true;
    }
    if (!traits.targetObjects) {
        return false;
    }

    // 参照が未設定なら欠落として扱う。解決したらキャッシュ済みの ID と世代を書き戻す。
    GameObject* target = nullptr;
    if (!group.centerTarget.guid.empty()) {
        EntityRef reference{group.centerTarget.id, group.centerTarget.guid, group.centerTarget.sceneGeneration};
        target = reference.Resolve(scene);
        group.centerTarget.id = reference.id;
        group.centerTarget.sceneGeneration = reference.sceneGeneration;
    }
    const bool targetUsable = target && target->activeInHierarchy() && target->GetComponent<TargetPointComponent>();
    if (!targetUsable) {
        return false;
    }
    center = target->transform.worldPosition;
    return std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z);
}

} // namespace fbzz::scene
