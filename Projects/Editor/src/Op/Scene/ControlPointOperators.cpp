/// @file    ControlPointOperators.cpp
/// @brief   制御点の正本変換、接続編集とベイクを検証付きUndoへまとめる。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Tools/AdditionalControlPointEditing.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Editor/Scene/Objects/ObjectCreation.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Scene/Components/Physics/ClothComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include "../../Tools/TerrainAuthoring.hpp"
#include "../../Tools/TerrainTool.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor {
namespace {

bool FinitePose(const scene::Transform& pose)
{
    const auto& q = pose.rotation;
    const double lengthSquared = static_cast<double>(q.x) * q.x + static_cast<double>(q.y) * q.y
        + static_cast<double>(q.z) * q.z + static_cast<double>(q.w) * q.w;
    return math::IsFinite(pose.position) && math::IsFinite(pose.scale) && std::isfinite(lengthSquared)
        && std::abs(lengthSquared - 1.0) <= 2.0e-3
        && std::abs(pose.scale.x) > 1.0e-6f && std::abs(pose.scale.y) > 1.0e-6f && std::abs(pose.scale.z) > 1.0e-6f;
}

bool FiniteChain(const scene::GameObject* object)
{
    for (; object; object = object->GetParent()) if (!FinitePose(object->transform)) return false;
    return true;
}

bool SameFloat(float lhs, float rhs)
{
    return std::bit_cast<uint32_t>(lhs) == std::bit_cast<uint32_t>(rhs);
}

bool SameVector(const math::Vector3& lhs, const math::Vector3& rhs)
{
    return SameFloat(lhs.x, rhs.x) && SameFloat(lhs.y, rhs.y) && SameFloat(lhs.z, rhs.z);
}

bool SameQuaternion(const math::Quaternion& lhs, const math::Quaternion& rhs)
{
    return SameFloat(lhs.x, rhs.x) && SameFloat(lhs.y, rhs.y) && SameFloat(lhs.z, rhs.z) && SameFloat(lhs.w, rhs.w);
}

bool EquivalentPosition(const math::Vector3& lhs, const math::Vector3& rhs)
{
    const auto near = [](float a, float b) { return std::abs(a - b) <= 1.0e-5f * (std::max)(1.0f, (std::max)(std::abs(a), std::abs(b))); };
    return math::IsFinite(lhs) && math::IsFinite(rhs) && near(lhs.x, rhs.x) && near(lhs.y, rhs.y) && near(lhs.z, rhs.z);
}

template<typename T, typename Equal>
bool SameRows(const std::vector<T>& lhs, const std::vector<T>& rhs, Equal equal)
{
    return lhs.size() == rhs.size() && std::equal(lhs.begin(), lhs.end(), rhs.begin(), equal);
}

bool SamePose(const scene::Transform& lhs, const scene::Transform& rhs)
{
    return lhs.position == rhs.position && lhs.rotation == rhs.rotation && lhs.scale == rhs.scale;
}

template<typename T>
void ClearReferenceCaches(std::vector<T>& bindings)
{
    for (auto& row : bindings) {
        row.target.id = scene::EntityID::INVALID;
        row.target.sceneGeneration = 0;
    }
}

/// @note Undoの比較はGUIDだけを使い、resolverが温めたEntityIDキャッシュを編集と見なさない。
struct PointAuthoring {
    scene::ControlPointSourceMode source = scene::ControlPointSourceMode::INLINE; ///< 制御点の供給元。INLINE はコンポーネント内の配列、POINT_OBJECTS は子の制御点オブジェクト。
    scene::ControlPointRuntimeMode runtime = scene::ControlPointRuntimeMode::LIVE; ///< 実行時の方針。LIVE は現在の参照先を追い、BAKED_STATIC は保持した焼き込み値を使う。
    std::vector<scene::WaterSplinePoint> waterPoints; ///< 水面のスプライン制御点。
    std::vector<scene::WaterLakeIslandPoint> lakeIslandPoints; ///< 湖の島を囲む制御点。
    std::vector<math::Vector3> splinePoints; ///< スプラインの制御点。ローカル座標。
    std::vector<scene::WaterControlPointBinding> waterBindings; ///< 水面制御点と子オブジェクトの対応。
    std::vector<scene::SplineControlPointBinding> splineBindings; ///< スプライン制御点と子オブジェクトの対応。
    float lakeHeight = 0.0f; ///< 湖の水面高さ [m]。
    scene::WaterSurfaceShape waterShape = scene::WaterSurfaceShape::RECTANGLE; ///< 水面の形状。
    uint32_t waterSamplesPerSegment = 8; ///< スプライン 1 区間あたりの標本数。
    bool splineClosed = false; ///< スプラインが閉曲線か。
    bool bakedSplineClosed = false; ///< 焼き込み済みスプラインが閉曲線か。
    std::vector<scene::WaterSplinePoint> waterBake; ///< 焼き込み済みの水面制御点。
    std::vector<scene::SplineControlPointValue> splineBake; ///< 焼き込み済みのスプライン制御点。
    uint64_t bakeSignature = 0; ///< 焼き込み内容の署名。変更検出に使う。
    scene::ControlPointSourceMode bakeSource = scene::ControlPointSourceMode::INLINE; ///< 焼き込み時の供給元。
    uint32_t bakeVersion = 0; ///< 焼き込み形式の版番号。
    bool bakeValid = false; ///< 焼き込みが現在の入力と一致して有効か。
    scene::WaterSurfaceShape bakedWaterShape = scene::WaterSurfaceShape::RECTANGLE; ///< 焼き込み時の水面形状。
    float bakedLakeHeight = 0.0f; ///< 焼き込み時の湖の水面高さ [m]。

    /// @brief 取り込んだ入力元モードの性質。分岐は列挙値ではなくこの値で行う。
    [[nodiscard]] scene::ControlPointSourceTraits SourceTraits() const
    {
        return scene::ControlPointSourceTraits::From(source);
    }

    bool operator==(const PointAuthoring& other) const
    {
        const auto waterPoint = [](const auto& lhs, const auto& rhs) {
            return lhs.id == rhs.id && SameVector(lhs.localPosition, rhs.localPosition)
                && SameFloat(lhs.width, rhs.width) && SameFloat(lhs.depth, rhs.depth) && SameFloat(lhs.flowSpeed, rhs.flowSpeed);
        };
        const auto waterBinding = [](const auto& lhs, const auto& rhs) {
            return lhs.id == rhs.id && lhs.target.guid == rhs.target.guid
                && SameFloat(lhs.width, rhs.width) && SameFloat(lhs.depth, rhs.depth) && SameFloat(lhs.flowSpeed, rhs.flowSpeed);
        };
        return source == other.source && runtime == other.runtime && SameFloat(lakeHeight, other.lakeHeight)
            && waterShape == other.waterShape && waterSamplesPerSegment == other.waterSamplesPerSegment
            && splineClosed == other.splineClosed
            && bakedSplineClosed == other.bakedSplineClosed
            && SameRows(waterPoints, other.waterPoints, waterPoint) && SameRows(waterBake, other.waterBake, waterPoint)
            && SameRows(lakeIslandPoints, other.lakeIslandPoints, [](const auto& lhs, const auto& rhs) {
                return lhs.ring == rhs.ring && SameVector(lhs.localPosition, rhs.localPosition);
            })
            && SameRows(splinePoints, other.splinePoints, SameVector)
            && SameRows(waterBindings, other.waterBindings, waterBinding)
            && SameRows(splineBindings, other.splineBindings, [](const auto& lhs, const auto& rhs) { return lhs.id == rhs.id && lhs.target.guid == rhs.target.guid; })
            && SameRows(splineBake, other.splineBake, [](const auto& lhs, const auto& rhs) { return lhs.id == rhs.id && SameVector(lhs.localPosition, rhs.localPosition); })
            && bakeSignature == other.bakeSignature && bakeSource == other.bakeSource && bakeVersion == other.bakeVersion && bakeValid == other.bakeValid
            && bakedWaterShape == other.bakedWaterShape && SameFloat(bakedLakeHeight, other.bakedLakeHeight);
    }
};

PointAuthoring Capture(scene::GameObject& owner, bool waterKind)
{
    PointAuthoring state;
    if (waterKind) {
        const auto& water = *owner.GetComponent<scene::WaterComponent>();
        state.source = water.pointSourceMode;
        state.runtime = water.pointRuntimeMode;
        state.waterPoints = water.splinePoints;
        state.waterBindings = water.pointBindings;
        state.lakeIslandPoints = water.lakeIslandPoints;
        state.lakeHeight = water.lakePlaneHeight;
        state.waterBake = water.bakedSplinePoints;
        state.waterShape = water.surfaceShape;
        state.bakedWaterShape = water.bakedSurfaceShape;
        state.bakedLakeHeight = water.bakedLakePlaneHeight;
        state.waterSamplesPerSegment = water.splineSamplesPerSegment;
        state.bakeSignature = water.bakedInputSignature;
        state.bakeSource = water.bakedSourceMode;
        state.bakeVersion = water.bakedAdapterVersion;
        state.bakeValid = water.bakeValid;
        ClearReferenceCaches(state.waterBindings);
    } else {
        const auto& spline = *owner.GetComponent<scene::SplineComponent>();
        state.source = spline.pointSourceMode;
        state.runtime = spline.pointRuntimeMode;
        state.splinePoints = spline.points;
        state.splineBindings = spline.pointBindings;
        state.splineClosed = spline.closed;
        state.bakedSplineClosed = spline.bakedClosed;
        state.splineBake = spline.bakedPoints;
        state.bakeSignature = spline.bakedInputSignature;
        state.bakeSource = spline.bakedSourceMode;
        state.bakeVersion = spline.bakedAdapterVersion;
        state.bakeValid = spline.bakeValid;
        ClearReferenceCaches(state.splineBindings);
    }
    return state;
}

template<typename T>
void AssignChanged(T& field, const T& before, const T& after, bool apply)
{
    if (before != after) {
        field = apply ? after : before;
    }
}

/// @brief 制御点の authoring フィールドのうち、変更したものだけを GameObject へ書く。
/// @param[in,out] owner 書き込み先の GameObject。
/// @param[in] waterKind true なら Water、false なら Spline のコンポーネントへ書く。
/// @param[in] before 変更前の値。
/// @param[in] after 変更後の値。
/// @param[in] apply true なら after を、false なら before を書く。
/// @note コンポーネント全体やスナップショット・物理ハンドルは復元せず、変更した authoring フィールドだけを適用する。
void Write(scene::GameObject& owner, bool waterKind, const PointAuthoring& before,
           const PointAuthoring& after, bool apply)
{
    if (waterKind) {
        auto& water = *owner.GetComponent<scene::WaterComponent>();
        AssignChanged(water.pointSourceMode, before.source, after.source, apply);
        AssignChanged(water.pointRuntimeMode, before.runtime, after.runtime, apply);
        AssignChanged(water.splinePoints, before.waterPoints, after.waterPoints, apply);
        AssignChanged(water.lakeIslandPoints, before.lakeIslandPoints, after.lakeIslandPoints, apply);
        AssignChanged(water.pointBindings, before.waterBindings, after.waterBindings, apply);
        AssignChanged(water.lakePlaneHeight, before.lakeHeight, after.lakeHeight, apply);
        AssignChanged(water.surfaceShape, before.waterShape, after.waterShape, apply);
        AssignChanged(water.splineSamplesPerSegment, before.waterSamplesPerSegment, after.waterSamplesPerSegment, apply);
        AssignChanged(water.bakedSplinePoints, before.waterBake, after.waterBake, apply);
        AssignChanged(water.bakedInputSignature, before.bakeSignature, after.bakeSignature, apply);
        AssignChanged(water.bakedSourceMode, before.bakeSource, after.bakeSource, apply);
        AssignChanged(water.bakedAdapterVersion, before.bakeVersion, after.bakeVersion, apply);
        AssignChanged(water.bakeValid, before.bakeValid, after.bakeValid, apply);
        AssignChanged(water.bakedSurfaceShape, before.bakedWaterShape, after.bakedWaterShape, apply);
        AssignChanged(water.bakedLakePlaneHeight, before.bakedLakeHeight, after.bakedLakeHeight, apply);
        water.meshDirty = true;
        water.foamDirty = true;
    } else {
        auto& spline = *owner.GetComponent<scene::SplineComponent>();
        AssignChanged(spline.pointSourceMode, before.source, after.source, apply);
        AssignChanged(spline.pointRuntimeMode, before.runtime, after.runtime, apply);
        AssignChanged(spline.points, before.splinePoints, after.splinePoints, apply);
        AssignChanged(spline.pointBindings, before.splineBindings, after.splineBindings, apply);
        AssignChanged(spline.bakedPoints, before.splineBake, after.splineBake, apply);
        AssignChanged(spline.bakedClosed, before.bakedSplineClosed, after.bakedSplineClosed, apply);
        AssignChanged(spline.bakedInputSignature, before.bakeSignature, after.bakeSignature, apply);
        AssignChanged(spline.bakedSourceMode, before.bakeSource, after.bakeSource, apply);
        AssignChanged(spline.bakedAdapterVersion, before.bakeVersion, after.bakeVersion, apply);
        AssignChanged(spline.bakeValid, before.bakeValid, after.bakeValid, apply);
    }
}

struct PoseStamp {
    std::string guid; ///< オブジェクトの GUID。
    scene::EntityID entity = scene::EntityID::INVALID; ///< エンティティ。
    std::string parent; ///< 親の GUID。ルートなら空。
    scene::Transform pose; ///< ローカル姿勢。
    uint64_t markerLifetime = 0; ///< 制御点マーカーのコンポーネント寿命。
};

PoseStamp CapturePose(scene::Scene& scene, scene::GameObject& object)
{
    PoseStamp stamp;
    stamp.guid = object.instanceId;
    stamp.entity = object.GetID();
    stamp.pose = object.transform;
    if (const auto* parent = object.GetParent()) {
        stamp.parent = parent->instanceId;
    }
    stamp.markerLifetime = scene.GetComponentLifetime<scene::TargetPointComponent>(stamp.entity);
    return stamp;
}

bool PoseMatches(scene::Scene& scene, const PoseStamp& stamp)
{
    auto* object = scene.GetGameObject(stamp.entity);
    return object && object->instanceId == stamp.guid && SamePose(object->transform, stamp.pose)
        && (object->GetParent() ? object->GetParent()->instanceId : std::string{}) == stamp.parent
        && scene.GetComponentLifetime<scene::TargetPointComponent>(stamp.entity) == stamp.markerLifetime;
}

void CaptureChain(scene::Scene& scene, scene::GameObject* object, std::vector<PoseStamp>& stamps,
                  std::unordered_set<uint64_t>* known = nullptr)
{
    for (; object; object = object->GetParent()) {
        if (known) {
            const auto id = object->GetID();
            const uint64_t key = static_cast<uint64_t>(id.generation) << 32 | id.index;
            if (!known->insert(key).second) {
                break;
            }
            stamps.push_back(CapturePose(scene, *object));
            continue;
        }
        if (std::none_of(stamps.begin(), stamps.end(), [object](const auto& stamp) { return stamp.entity == object->GetID(); })) {
            stamps.push_back(CapturePose(scene, *object));
        }
    }
}

struct NewObject {
    std::string guid = util::GenerateUUID(); ///< 新規オブジェクトの GUID。
    std::string parent; ///< 親の GUID。
    std::string name; ///< オブジェクト名。
    math::Vector3 position{}; ///< ローカル位置 [m]。
    bool marker = false; ///< 制御点マーカーとして作るか。
    PoseStamp stamp; ///< 作成後の姿勢の記録。
};

/// @note typed referenceだけを拾う。未実体化Scriptは保存GUIDを含む場合に削除を保守的に拒否する。
class ReferenceProbe final : public scene::IReflector {
public:
    using scene::IReflector::Field;
    using scene::IReflector::ListField;
    explicit ReferenceProbe(const std::vector<NewObject>& objects) : m_objects(objects)
    {
        m_guids.reserve(objects.size());
        m_entities.reserve(objects.size());
        for (const auto& object : objects) {
            m_guids.insert(object.guid);
            if (object.stamp.entity.IsValid()) {
                m_entities.insert(EntityKey(object.stamp.entity));
            }
        }
    }
    void Field(const char*, float&) override {}
    void Field(const char*, int&) override {}
    void Field(const char*, bool&) override {}
    void Field(const char*, math::Vector2&) override {}
    void Field(const char*, math::Vector3&) override {}
    void Field(const char*, math::Vector4&) override {}
    void Field(const char*, std::string&) override {}
    void Field(const char*, math::Quaternion&) override {}
    void Field(const char*, scene::EntityID& id) override
    {
        found |= id.IsValid() && m_entities.contains(EntityKey(id));
    }
    void ListField(const char* name, std::vector<scene::EntityRef>& values) override
    {
        for (auto& value : values) {
            if (!value.guid.empty()) {
                found |= m_guids.contains(value.guid);
            } else {
                Field(name, value.id);
            }
        }
    }
    void ObjectReferenceField(const char*, scene::ObjectReference& reference) override
    {
        found |= m_guids.contains(reference.guid);
    }
    void ObjectReferenceListField(const char* name, std::vector<scene::ObjectReference>& values) override
    {
        for (auto& value : values) {
            ObjectReferenceField(name, value);
        }
    }
    bool SavedMayReference(const std::string& fields) const
    {
        return std::any_of(m_objects.begin(), m_objects.end(), [&fields](const auto& object) { return fields.find(object.guid) != std::string::npos; });
    }
    bool found = false; ///< 参照が見つかったか。
private:
    static uint64_t EntityKey(scene::EntityID id) { return static_cast<uint64_t>(id.generation) << 32 | id.index; }
    const std::vector<NewObject>& m_objects; ///< 調べる対象の新規オブジェクト。所有しない。
    std::unordered_set<std::string> m_guids; ///< 対象の GUID の集合。
    std::unordered_set<uint64_t> m_entities; ///< 対象のエンティティの集合。
};

/// @brief GameObject 上のスクリプトが持つ参照を probe へ集める。
/// @param[in,out] object 調べる GameObject。
/// @param[in,out] probe 参照の収集先。
/// @note ランタイムのスクリプトコールバックは、レジストリの汎用ラムダの外に置く。MSVC 14.51 の C1001 を避けるため。
void ProbeScriptReferences(scene::GameObject& object, ReferenceProbe& probe)
{
    if (auto* scripts = object.GetComponent<scene::ScriptComponent>()) {
        for (auto& entry : scripts->scripts) {
            if (entry.script && !entry.script->ExecuteCallback([&] {
                    entry.script->Reflect(probe);
                }, "editor.control_point_reference_snapshot")) {
                probe.found = true;
            }
            if (entry.serialized && probe.SavedMayReference(entry.serialized->fieldsToml)) {
                probe.found = true;
            }
        }
    }
}

bool HasOtherReferences(scene::Scene& scene, scene::GameObject& owner, bool waterKind,
                        const std::vector<NewObject>& objects, uint32_t ignoredClothBinding = 0)
{
    ReferenceProbe probe(objects);
    for (auto& object : scene.GameObjects()) {
        ProbeScriptReferences(object, probe);
        if (probe.found) {
            return true;
        }
        scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
            if constexpr (Registration::hasReflect && std::is_copy_constructible_v<T>) {
                if (ignoredClothBinding == 0 && &object == &owner && ((waterKind && std::is_same_v<T, scene::WaterComponent>)
                    || (!waterKind && std::is_same_v<T, scene::SplineComponent>))) {
                    return;
                }
                if (auto* component = object.GetComponent<T>()) {
                    T copy = *component;
                    if constexpr (std::is_same_v<T, scene::ClothComponent>) {
                        if (&object == &owner && ignoredClothBinding != 0)
                            for (auto& row : copy.attachments) if (row.bindingId == ignoredClothBinding) {
                                row.target = scene::EntityID::INVALID;
                                row.targetReference = {};
                            }
                    }
                    copy.Reflect(probe);
                    if constexpr (std::is_same_v<T, scene::IKSolverComponent>) for (auto& chain : copy.chains) {
                        probe.ObjectReferenceField("target", chain.targetReference);
                        probe.ObjectReferenceField("pole", chain.poleReference);
                        if (chain.targetReference.guid.empty()) {
                            probe.Field("targetEntity", chain.targetEntity);
                        }
                        if (chain.poleReference.guid.empty()) {
                            probe.Field("poleEntity", chain.poleEntity);
                        }
                    }
                    if constexpr (std::is_same_v<T, scene::LODGroupComponent>)
                        for (const auto& level : copy.levels) for (const auto& renderer : level.renderers) {
                            scene::ObjectReference reference{renderer.instanceId, renderer.entity, 0};
                            probe.ObjectReferenceField("renderer", reference);
                        }
                }
            }
        });
        if (probe.found) {
            return true;
        }
    }
    return false;
}

struct PointPlan {
    EditorContext* context = nullptr; ///< 操作対象のエディターコンテキスト。
    uint64_t sceneGeneration = 0; ///< 計画時のシーン世代。
    std::string ownerGuid; ///< 所有者の GUID。
    scene::EntityID ownerId = scene::EntityID::INVALID; ///< 所有者のエンティティ。
    uint64_t componentLifetime = 0; ///< 所有者のコンポーネント寿命。
    bool waterKind = false; ///< 水面の制御点か。false ならスプライン。
    bool markerOnly = false; ///< マーカーだけを作る計画か。
    PointAuthoring before, after; ///< 変更前後の制御点データ。
    std::vector<NewObject> created; ///< 新規に作るオブジェクト。
    std::vector<PoseStamp> dependencies; ///< 所有者と関係する親チェーンの姿勢の記録。Undo / Redo 前に変わっていないかを照合する。
    std::vector<PoseStamp> moved; ///< 移動するオブジェクトの記録。
    std::vector<math::Vector3> movedPositions; ///< 移動後のローカル位置。
    bool validateConversion = false; ///< 変換の整合性を検証するか。
};

scene::GameObject* ResolveOwner(EditorContext& ctx, const OpArgs& args)
{
    return args.GetString("node").empty() ? ctx.GetSelectedGO() : ctx.activeScene->FindByGuid(args.GetString("node"));
}

std::shared_ptr<PointPlan> MakePlan(EditorContext& ctx, const OpArgs& args)
{
    if (!IsControlPointAuthoringAllowed(ctx)) {
        return {};
    }
    if (args.GetString("kind", "water") != "water" && args.GetString("kind") != "spline") {
        return {};
    }
    auto* owner = ResolveOwner(ctx, args);
    const bool waterKind = args.GetString("kind", "water") == "water";
    if (!owner || ctx.IsLocked(owner->GetID())) {
        return {};
    }
    const uint64_t lifetime = waterKind ? ctx.activeScene->GetComponentLifetime<scene::WaterComponent>(owner->GetID())
                                       : ctx.activeScene->GetComponentLifetime<scene::SplineComponent>(owner->GetID());
    if (lifetime == 0) {
        return {};
    }
    auto plan = std::make_shared<PointPlan>();
    plan->context = &ctx;
    plan->sceneGeneration = ctx.activeScene->GetRenderSceneGeneration();
    plan->ownerGuid = owner->instanceId;
    plan->ownerId = owner->GetID();
    plan->waterKind = waterKind;
    plan->componentLifetime = lifetime;
    plan->before = Capture(*owner, waterKind);
    plan->after = plan->before;
    return plan;
}

void AddDependencies(PointPlan& plan)
{
    auto& scene = *plan.context->activeScene;
    std::unordered_set<uint64_t> known;
    for (const auto& stamp : plan.dependencies) {
        known.insert(static_cast<uint64_t>(stamp.entity.generation) << 32 | stamp.entity.index);
    }
    std::unordered_map<std::string, scene::GameObject*> objects;
    objects.reserve(scene.GameObjectCount());
    for (auto& object : scene.GameObjects()) {
        objects.emplace(object.instanceId, &object);
    }
    CaptureChain(scene, scene.GetGameObject(plan.ownerId), plan.dependencies, &known);
    const auto capture = [&](const auto& bindings) {
        for (const auto& row : bindings)
            if (const auto found = objects.find(row.target.guid); found != objects.end()) {
                CaptureChain(scene, found->second, plan.dependencies, &known);
            }
    };
    capture(plan.before.waterBindings);
    capture(plan.before.splineBindings);
}

bool ValidCreated(scene::Scene& scene, const NewObject& created)
{
    if (!PoseMatches(scene, created.stamp)) {
        return false;
    }
    auto* object = scene.GetGameObject(created.stamp.entity);
    // Undo で消す点は、作成直後のローカル姿勢とプロパティを保持している必要がある。
    const bool sameLocalPose = SameVector(object->transform.position, created.stamp.pose.position)
        && SameQuaternion(object->transform.rotation, created.stamp.pose.rotation)
        && SameVector(object->transform.scale, created.stamp.pose.scale);
    if (!sameLocalPose) {
        return false;
    }
    const bool propertiesChanged = object->name != created.name || !object->activeSelf()
        || !object->prefabAssetPath.empty() || !object->prefabSourceId.empty()
        || object->IsRuntimeGenerated() || object->tag != "Untagged" || object->layer != 0;
    if (propertiesChanged) {
        return false;
    }

    bool extraComponent = false;
    scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        if constexpr (!std::is_same_v<T, scene::TargetPointComponent>) {
            extraComponent |= object->GetComponent<T>() != nullptr;
        }
    });
    if (extraComponent) {
        return false;
    }
    if (created.marker) {
        const auto* marker = object->GetComponent<scene::TargetPointComponent>();
        const scene::TargetPointComponent defaults;
        if (!marker || marker->visible != defaults.visible || !SameFloat(marker->screenSize, defaults.screenSize)
            || !SameFloat(marker->color.x, defaults.color.x) || !SameFloat(marker->color.y, defaults.color.y)
            || !SameFloat(marker->color.z, defaults.color.z) || !SameFloat(marker->color.w, defaults.color.w)) {
            return false;
        }
    }
    return true;
}

bool ApplyPlan(const std::shared_ptr<PointPlan>& plan, bool apply, std::string& reason)
{
    auto& ctx = *plan->context;
    if (!IsControlPointAuthoringAllowed(ctx) || ctx.activeScene->GetRenderSceneGeneration() != plan->sceneGeneration) {
        reason = "The control point Scene or edit state has changed";
        return false;
    }
    auto& scene = *ctx.activeScene;
    auto* owner = scene.GetGameObject(plan->ownerId);
    const uint64_t lifetime = plan->markerOnly ? 0 : plan->waterKind
        ? scene.GetComponentLifetime<scene::WaterComponent>(plan->ownerId)
        : scene.GetComponentLifetime<scene::SplineComponent>(plan->ownerId);
    if ((!plan->ownerGuid.empty() && (!owner || owner->instanceId != plan->ownerGuid || ctx.IsLocked(owner->GetID())))
        || lifetime != plan->componentLifetime
        || (!plan->markerOnly && Capture(*owner, plan->waterKind) != (apply ? plan->before : plan->after))) {
        reason = "The owner, Component lifetime or connection settings have changed";
        return false;
    }
    if (!std::all_of(plan->dependencies.begin(), plan->dependencies.end(), [&scene](const auto& stamp) { return PoseMatches(scene, stamp); })) {
        reason = "The pose of the referent or parent has changed";
        return false;
    }
    for (size_t index = 0; index < plan->moved.size(); ++index) {
        auto expected = plan->moved[index];
        if (!apply) {
            expected.pose.position = plan->movedPositions[index];
        }
        if (!PoseMatches(scene, expected) || ctx.IsLocked(expected.entity)) {
            reason = "The point whose height is being changed has been modified";
            return false;
        }
    }
    if (!plan->created.empty()) {
        if (owner && IsInsidePrefabInstance(owner)) {
            reason = "Run Prefab instance structure edits after asset editing or unpack";
            return false;
        }
        if (apply) {
            if (!scene.CanCreateGameObjects(plan->created.size())) {
                reason = "Not enough Entity capacity to create the point";
                return false;
            }
            std::unordered_set<std::string> occupied;
            occupied.reserve(scene.GameObjectCount() + plan->created.size());
            for (auto& object : scene.GameObjects()) {
                occupied.insert(object.instanceId);
            }
            for (const auto& object : plan->created) {
                if (!occupied.insert(object.guid).second) {
                    reason = "The GUID to create is already in use";
                    return false;
                }
            }
        } else {
            std::unordered_set<std::string> createdGuids;
            for (const auto& created : plan->created) {
                createdGuids.insert(created.guid);
            }
            for (const auto& created : plan->created) {
                if (!ValidCreated(scene, created) || ctx.IsLocked(created.stamp.entity)) {
                    reason = "The created point has been edited";
                    return false;
                }
                const auto* object = scene.GetGameObject(created.stamp.entity);
                for (int index = 0; index < object->GetChildCount(); ++index) {
                    const auto* child = object->GetChild(index);
                    if (!child || !createdGuids.contains(child->instanceId)) {
                        reason = "There is another object under the created point";
                        return false;
                    }
                }
            }
            scene::GameObject* probeOwner = owner;
            if (!probeOwner) {
                probeOwner = scene.GetGameObject(plan->created.front().stamp.entity);
            }
            if (HasOtherReferences(scene, *probeOwner, plan->waterKind, plan->created)) {
                reason = "The created point is shared by another consumer";
                return false;
            }
        }
    }
    std::vector<scene::EntityID> made;
    std::unordered_map<std::string, scene::GameObject*> preparedObjects;
    if (apply) {
        for (auto& object : plan->created) {
            auto* created = scene.TryCreateGameObject(object.name);
            if (!created) {
                scene.DestroyGameObjects(made);
                reason = "Failed to create the point";
                return false;
            }
            made.push_back(created->GetID());
            created->instanceId = object.guid;
            created->transform.position = object.position;
            if (object.marker) {
                created->AddComponent<scene::TargetPointComponent>();
            }
            if (!object.parent.empty()) {
                const auto prepared = preparedObjects.find(object.parent);
                auto* parent = object.parent == plan->ownerGuid ? owner
                    : prepared != preparedObjects.end() ? prepared->second : scene.FindByGuid(object.parent);
                if (!parent || !created->SetParent(parent)) {
                    scene.DestroyGameObjects(made);
                    reason = "Failed to set the parent of the point";
                    return false;
                }
            }
            preparedObjects.emplace(object.guid, created);
            object.stamp = CapturePose(scene, *created);
        }
    }
    if (!plan->markerOnly) {
        Write(*owner, plan->waterKind, plan->before, plan->after, apply);
    }
    for (size_t index = 0; index < plan->moved.size(); ++index)
        scene.GetGameObject(plan->moved[index].entity)->transform.position = apply ? plan->movedPositions[index] : plan->moved[index].pose.position;
    scene::FlushWorldTransforms(scene);
    if (apply && plan->validateConversion) {
        bool valid = false;
        if (plan->waterKind) {
            auto points = scene::ResolveWaterControlPointAuthoring(scene, plan->ownerId, *owner->GetComponent<scene::WaterComponent>(), plan->after.runtime);
            valid = points.valid && SameRows(points.points, plan->before.waterPoints, [](const auto& lhs, const auto& rhs) {
                return lhs.id == rhs.id && EquivalentPosition(lhs.localPosition, rhs.localPosition)
                    && SameFloat(lhs.width, rhs.width) && SameFloat(lhs.depth, rhs.depth) && SameFloat(lhs.flowSpeed, rhs.flowSpeed);
            });
        } else {
            auto points = scene::ResolveSplinePointAuthoring(scene, plan->ownerId, *owner->GetComponent<scene::SplineComponent>(), plan->after.runtime);
            valid = points.valid && points.points.size() == plan->before.splinePoints.size();
            for (size_t index = 0; valid && index < points.points.size(); ++index) {
                valid = EquivalentPosition(points.points[index].localPosition, plan->before.splinePoints[index]);
            }
        }
        if (!valid) {
            Write(*owner, plan->waterKind, plan->before, plan->after, false);
            scene.DestroyGameObjects(made);
            reason = "The numeric points before and after conversion do not match";
            return false;
        }
    }
    if (!apply) {
        std::vector<scene::EntityID> removed;
        for (auto it = plan->created.rbegin(); it != plan->created.rend(); ++it) {
            removed.push_back(it->stamp.entity);
        }
        scene.DestroyGameObjects(removed);
    }
    if (ctx.markSceneDirty) {
        ctx.markSceneDirty();
    }
    reason.clear();
    return true;
}

OpResult Commit(const std::shared_ptr<PointPlan>& plan, const std::string& label)
{
    OpResult result;
    if (plan->before == plan->after && plan->created.empty() && plan->moved.empty()) {
        result.noChange = true;
        return result;
    }
    auto command = std::make_unique<CheckedLambdaCommand>(label, [plan](std::string& reason) { return ApplyPlan(plan, true, reason); }, [plan](std::string& reason) { return ApplyPlan(plan, false, reason); });
    std::string reason;
    if (!command->TryExecute(reason)) {
        return OpResult::Err("CONFLICT", std::move(reason));
    }
    result.command = std::move(command);
    OpData targets = OpData::MakeArray();
    for (const auto& object : plan->created) if (object.marker) targets.Push(object.guid);
    result.data.Set("targets", std::move(targets));
    return result;
}

scene::ObjectReference MakeReference(const NewObject& object)
{
    scene::ObjectReference reference;
    reference.guid = object.guid;
    return reference;
}

NewObject& AddContainer(PointPlan& plan)
{
    NewObject container;
    container.parent = plan.ownerGuid;
    container.name = "ControlPoints";
    plan.created.push_back(std::move(container));
    return plan.created.back();
}

NewObject& AddPoint(PointPlan& plan, const std::string& parent, math::Vector3 position, uint32_t id)
{
    NewObject point;
    point.parent = parent;
    point.name = "Point_" + std::to_string(id);
    point.marker = true;
    point.position = position;
    plan.created.push_back(std::move(point));
    return plan.created.back();
}

OpResult Convert(OpContext& context, const OpArgs& args)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan) {
        return OpResult::Err("NO_OWNER", "A Water or Spline owner is required");
    }
    const bool desiredObjects = args.GetString("source") == "POINT_OBJECTS";
    const auto desired = scene::ControlPointSourceTraits::ModeFor(desiredObjects);
    const scene::ControlPointSourceTraits beforeTraits = plan->before.SourceTraits();
    if (beforeTraits.known && beforeTraits.targetObjects == desiredObjects) {
        OpResult result;
        result.noChange = true;
        return result;
    }
    auto& scene = *context.ctx.activeScene;
    auto* owner = scene.GetGameObject(plan->ownerId);
    if (!FiniteChain(owner)) {
        return OpResult::Err("INVALID_TRANSFORM", "The owner Transform is invalid");
    }
    scene::FlushWorldTransforms(scene);
    AddDependencies(*plan);
    std::vector<scene::WaterSplinePoint> waterPoints;
    std::vector<scene::SplineControlPointValue> splinePoints;
    if (plan->waterKind) {
        auto candidate = *owner->GetComponent<scene::WaterComponent>();
        if (IsLakeSurface(candidate.surfaceShape) && desiredObjects && !candidate.splinePoints.empty()) {
            candidate.lakePlaneHeight = candidate.splinePoints.front().localPosition.y;
        }
        auto resolved = scene::ResolveWaterControlPointAuthoring(scene, plan->ownerId, candidate, scene::ControlPointRuntimeMode::LIVE);
        if (!resolved.valid) {
            return OpResult::Err("INVALID_POINTS", "Cannot resolve all Water points to valid numeric points");
        }
        waterPoints = std::move(resolved.points);
        plan->after.lakeHeight = candidate.lakePlaneHeight;
    } else {
        auto candidate = *owner->GetComponent<scene::SplineComponent>();
        auto resolved = scene::ResolveSplinePointAuthoring(scene, plan->ownerId, candidate, scene::ControlPointRuntimeMode::LIVE);
        if (!resolved.valid) {
            return OpResult::Err("INVALID_POINTS", "Cannot resolve all Spline points to valid numeric points");
        }
        splinePoints = std::move(resolved.points);
    }
    plan->after.source = desired;
    plan->after.runtime = scene::ControlPointRuntimeMode::LIVE;
    if (!desiredObjects) {
        plan->after.waterPoints = std::move(waterPoints);
        plan->after.splinePoints.clear();
        for (const auto& point : splinePoints) {
            plan->after.splinePoints.push_back(point.localPosition);
        }
        plan->after.waterBindings.clear();
        plan->after.splineBindings.clear();
    } else {
        if (IsInsidePrefabInstance(owner)) {
            return OpResult::Err("PREFAB_STRUCTURE", "Expand the points after Prefab asset editing or unpack");
        }
        const std::string parent = AddContainer(*plan).guid;
        plan->after.waterBindings.clear();
        plan->after.splineBindings.clear();
        for (const auto& value : waterPoints) {
            const auto target = MakeReference(AddPoint(*plan, parent, value.localPosition, value.id));
            plan->after.waterBindings.push_back({value.id, target, value.width, value.depth, value.flowSpeed});
        }
        for (const auto& value : splinePoints) {
            const auto target = MakeReference(AddPoint(*plan, parent, value.localPosition, value.id));
            plan->after.splineBindings.push_back({value.id, target});
        }
        plan->after.waterPoints.clear();
        plan->after.splinePoints.clear();
        plan->validateConversion = true;
    }
    return Commit(plan, "Convert Control Points");
}

template<typename T, typename GetId>
uint32_t NextUnusedId(const std::vector<T>& bindings, GetId getId)
{
    std::vector<bool> used(bindings.size() + 2, false);
    for (const auto& row : bindings) if (getId(row) < used.size()) used[getId(row)] = true;
    for (uint32_t id = 1; id < used.size(); ++id) if (!used[id]) return id;
    return 0;
}

template<typename T>
uint32_t NextId(const std::vector<T>& bindings)
{
    return NextUnusedId(bindings, [](const auto& row) { return row.id; });
}

OpResult Add(OpContext& context, const OpArgs& args)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan || !plan->before.SourceTraits().targetObjects) {
        return OpResult::Err("POINT_OBJECTS_REQUIRED", "An owner that uses a TargetPoint as its position source is required");
    }
    auto* owner = context.ctx.activeScene->GetGameObject(plan->ownerId);
    if (IsInsidePrefabInstance(owner)) {
        return OpResult::Err("PREFAB_STRUCTURE", "Add the point after Prefab asset editing or unpack");
    }
    if (!FiniteChain(owner)) {
        return OpResult::Err("INVALID_TRANSFORM", "The owner Transform is invalid");
    }
    math::Vector3 position = args.GetVec3("localPosition");
    if (!math::IsFinite(position)) {
        return OpResult::Err("BAD_POSITION", "The position must be a finite owner-local coordinate");
    }
    const size_t count = plan->waterKind ? plan->after.waterBindings.size() : plan->after.splineBindings.size();
    const size_t limit = plan->waterKind ? scene::WATER_SPLINE_MAX_CONTROL_POINTS : scene::MAX_CONTROL_POINT_BINDINGS;
    if (count >= limit) {
        return OpResult::Err("LIMIT", "The control point limit was exceeded");
    }
    if (plan->waterKind && IsLakeSurface(owner->GetComponent<scene::WaterComponent>()->surfaceShape)) {
        if (std::abs(position.y - plan->after.lakeHeight) > 1.0e-4f) {
            return OpResult::Err("LAKE_PLANE", "Specify the same local Y as Surface Height for lake points");
        }
    }
    const uint32_t id = plan->waterKind ? NextId(plan->after.waterBindings) : NextId(plan->after.splineBindings);
    std::string parent;
    const auto& firstGuid = plan->waterKind && !plan->before.waterBindings.empty() ? plan->before.waterBindings.front().target.guid
        : !plan->before.splineBindings.empty() ? plan->before.splineBindings.front().target.guid : std::string{};
    if (auto* first = context.ctx.activeScene->FindByGuid(firstGuid)) {
        auto* container = first->GetParent();
        const scene::Transform identity;
        if (container == owner) {
            parent = owner->instanceId;
        } else if (container && container->GetParent() == owner && SamePose(container->transform, identity)
                 && !container->GetComponent<scene::TargetPointComponent>() && !context.ctx.IsLocked(container->GetID())) {
            parent = container->instanceId;
            CaptureChain(*context.ctx.activeScene, container, plan->dependencies);
        }
    }
    if (parent.empty()) {
        parent = AddContainer(*plan).guid;
    }
    const auto target = MakeReference(AddPoint(*plan, parent, position, id));
    if (plan->waterKind) {
        const float width = args.GetFloat("width", 6.0f), depth = args.GetFloat("depth", 1.0f), flow = args.GetFloat("flowSpeed", 0.0f);
        if (!std::isfinite(width) || !std::isfinite(depth) || !std::isfinite(flow) || width <= 0.0f || depth < 0.0f) {
            return OpResult::Err("BAD_ATTRIBUTES", "Width must be positive, depth non-negative and flow speed finite");
        }
        plan->after.waterBindings.push_back({id, target, width, depth, flow});
    } else {
        plan->after.splineBindings.push_back({id, target});
    }
    AddDependencies(*plan);
    auto result = Commit(plan, "Add Control Point");
    result.data.Set("id", id);
    return result;
}

OpResult EditRow(OpContext& context, const OpArgs& args, const std::string& action)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan || !plan->before.SourceTraits().targetObjects) {
        return OpResult::Err("POINT_OBJECTS_REQUIRED", "An owner that uses a TargetPoint as its position source is required");
    }
    const uint32_t id = static_cast<uint32_t>(args.GetInt("id"));
    scene::ObjectReference target;
    if (action == "bind") {
        auto* object = context.ctx.activeScene->FindByGuid(args.GetString("target"));
        if (!object || !object->GetComponent<scene::TargetPointComponent>() || !object->activeInHierarchy() || !FiniteChain(object)) {
            return OpResult::Err("NO_TARGET", "A valid TargetPoint in the same Scene is required");
        }
        target.guid = object->instanceId;
    }
    const auto edit = [&](auto& bindings) -> bool {
        const auto found = std::find_if(bindings.begin(), bindings.end(), [id](const auto& row) { return row.id == id; });
        if (found == bindings.end()) {
            return false;
        }
        if (action == "bind" && std::any_of(bindings.begin(), bindings.end(), [id, &target](const auto& row) { return row.id != id && row.target.guid == target.guid; })) {
            return false;
        }
        if (action == "remove") {
            bindings.erase(found);
        } else if (action == "unbind" || action == "bind") {
            found->target = target;
        } else if (action == "reorder") {
            const int to = args.GetInt("toIndex", -1);
            if (to < 0 || static_cast<size_t>(to) >= bindings.size()) {
                return false;
            }
            auto moved = *found;
            bindings.erase(found);
            bindings.insert(bindings.begin() + to, std::move(moved));
        }
        return true;
    };
    if (!(plan->waterKind ? edit(plan->after.waterBindings) : edit(plan->after.splineBindings))) {
        return OpResult::Err("BAD_ROW", "The binding ID or destination index is invalid");
    }
    return Commit(plan, "Edit Control Point Binding");
}

OpResult Attributes(OpContext& context, const OpArgs& args)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan || !plan->waterKind || !plan->before.SourceTraits().targetObjects) {
        return OpResult::Err("WATER_REQUIRED", "A Water that uses a TargetPoint is required");
    }
    const uint32_t id = static_cast<uint32_t>(args.GetInt("id"));
    const auto row = std::find_if(plan->after.waterBindings.begin(), plan->after.waterBindings.end(), [id](const auto& value) { return value.id == id; });
    if (row == plan->after.waterBindings.end()) {
        return OpResult::Err("BAD_ROW", "The binding ID was not found");
    }
    if (args.Has("width")) {
        row->width = args.GetFloat("width");
    }
    if (args.Has("depth")) {
        row->depth = args.GetFloat("depth");
    }
    if (args.Has("flowSpeed")) {
        row->flowSpeed = args.GetFloat("flowSpeed");
    }
    const bool river = IsRiverSurface(context.ctx.activeScene->GetGameObject(plan->ownerId)->GetComponent<scene::WaterComponent>()->surfaceShape);
    if (!std::isfinite(row->width) || !std::isfinite(row->depth) || !std::isfinite(row->flowSpeed) || (river && (row->width <= 0.0f || row->depth < 0.0f))) {
        return OpResult::Err("BAD_ATTRIBUTES", "Width must be positive, depth non-negative and flow speed finite");
    }
    return Commit(plan, "Set Water Point Attributes");
}

OpResult Bake(OpContext& context, const OpArgs& args)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan) {
        return OpResult::Err("NO_OWNER", "A Water or Spline owner is required");
    }
    auto& scene = *context.ctx.activeScene;
    if (!FiniteChain(scene.GetGameObject(plan->ownerId))) {
        return OpResult::Err("INVALID_TRANSFORM", "The owner Transform is invalid");
    }
    scene::FlushWorldTransforms(scene);
    AddDependencies(*plan);
    auto* owner = scene.GetGameObject(plan->ownerId);
    if (plan->waterKind) {
        auto result = scene::ResolveWaterControlPointAuthoring(scene, plan->ownerId, *owner->GetComponent<scene::WaterComponent>(), scene::ControlPointRuntimeMode::BAKED_STATIC);
        if (!result.valid) {
            return OpResult::Err("INVALID_POINTS", "Cannot bake the current points");
        }
        plan->after.bakedLakeHeight = plan->before.SourceTraits().inlineNumeric
            && IsLakeSurface(plan->before.waterShape) && !result.points.empty()
            ? result.points.front().localPosition.y : plan->before.lakeHeight;
        plan->after.waterBake = std::move(result.points);
        plan->after.bakeSignature = result.inputSignature;
        plan->after.bakedWaterShape = plan->before.waterShape;
    } else {
        auto result = scene::ResolveSplinePointAuthoring(scene, plan->ownerId, *owner->GetComponent<scene::SplineComponent>(), scene::ControlPointRuntimeMode::BAKED_STATIC);
        if (!result.valid) {
            return OpResult::Err("INVALID_POINTS", "Cannot bake the current points");
        }
        plan->after.splineBake = std::move(result.points);
        plan->after.bakeSignature = result.inputSignature;
        plan->after.bakedSplineClosed = plan->before.splineClosed;
    }
    plan->after.bakeSource = plan->after.source;
    plan->after.bakeVersion = scene::CONTROL_POINT_ADAPTER_VERSION;
    plan->after.bakeValid = true;
    plan->after.runtime = scene::ControlPointRuntimeMode::BAKED_STATIC;
    return Commit(plan, "Bake Control Points");
}

OpResult LakeHeight(OpContext& context, const OpArgs& args)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan || !plan->waterKind || !plan->before.SourceTraits().targetObjects) {
        return OpResult::Err("LAKE_REQUIRED", "A lake that uses a TargetPoint is required");
    }
    auto& scene = *context.ctx.activeScene;
    auto* owner = scene.GetGameObject(plan->ownerId);
    auto* water = owner->GetComponent<scene::WaterComponent>();
    const float height = args.GetFloat("height");
    if (!IsLakeSurface(water->surfaceShape) || !std::isfinite(height)) {
        return OpResult::Err("LAKE_REQUIRED", "A lake and a finite owner-local height are required");
    }
    if (!FiniteChain(owner)) {
        return OpResult::Err("INVALID_TRANSFORM", "The owner Transform is invalid");
    }
    scene::FlushWorldTransforms(scene);
    std::vector<NewObject> targets;
    for (const auto& row : plan->before.waterBindings) {
        auto* point = scene.FindByGuid(row.target.guid);
        if (!point || !point->GetComponent<scene::TargetPointComponent>() || !point->IsDescendantOf(*owner) || context.ctx.IsLocked(point->GetID()) || !FiniteChain(point)) {
            return OpResult::Err("EXTERNAL_TARGET", "Only resolved points under the owner can be used for height changes");
        }
        if (std::any_of(targets.begin(), targets.end(), [point](const auto& target) { return target.guid == point->instanceId; })) {
            return OpResult::Err("DUPLICATE_TARGET", "The same lake point cannot be connected to multiple rows");
        }
        NewObject probe;
        probe.guid = point->instanceId;
        probe.stamp = CapturePose(scene, *point);
        targets.push_back(std::move(probe));
    }
    if (HasOtherReferences(scene, *owner, true, targets)) {
        return OpResult::Err("SHARED_TARGET", "Cannot change the height of shared points in bulk");
    }
    for (const auto& target : targets) {
        auto* point = scene.GetGameObject(target.stamp.entity);
        for (auto* parent = point->GetParent(); parent && parent != owner; parent = parent->GetParent())
            if (std::any_of(targets.begin(), targets.end(), [parent](const auto& row) { return row.guid == parent->instanceId; })) {
                return OpResult::Err("ANCESTOR_TARGET", "Cannot change the height of a lake in bulk when connected points are parent and child");
            }
    }
    auto references = plan->before.waterBindings;
    std::vector<scene::ControlPointBinding> bindings;
    for (auto& row : references) {
        bindings.push_back({row.id, &row.target});
    }
    std::vector<scene::ResolvedControlPoint> resolved;
    scene::ControlPointResolveStatus status;
    uint64_t signature = 0;
    if (!scene::ResolveControlPointBindings(scene, owner->GetID(), bindings, true, resolved, status, signature)) {
        return OpResult::Err("INVALID_TRANSFORM", "Cannot resolve all lake points to owner-local positions");
    }
    for (size_t index = 0; index < targets.size(); ++index) {
        const auto& target = targets[index];
        auto* point = scene.GetGameObject(target.stamp.entity);
        auto* parent = point->GetParent();
        CaptureChain(scene, parent, plan->dependencies);
        const auto scale = parent->transform.worldScale;
        if (!math::IsFinite(scale) || std::abs(scale.x) <= 1.0e-6f || std::abs(scale.y) <= 1.0e-6f || std::abs(scale.z) <= 1.0e-6f) {
            return OpResult::Err("INVALID_TRANSFORM", "The parent scale of the point cannot be inverted");
        }
        const auto worldDelta = owner->transform.worldRotation * math::Vector3{0.0f,
            (height - resolved[index].ownerLocalPosition.y) * owner->transform.worldScale.y, 0.0f};
        const auto delta = parent->transform.worldRotation.Inverse() * worldDelta;
        const math::Vector3 position = point->transform.position + math::Vector3{delta.x / scale.x, delta.y / scale.y, delta.z / scale.z};
        if (!math::IsFinite(position)) {
            return OpResult::Err("INVALID_TRANSFORM", "Cannot convert the height back to a finite local position");
        }
        if (position != point->transform.position) {
            plan->moved.push_back(target.stamp);
            plan->movedPositions.push_back(position);
        }
    }
    CaptureChain(scene, owner, plan->dependencies);
    plan->after.lakeHeight = height;
    return Commit(plan, "Set Lake Surface Height");
}

OpResult FitLakeShore(OpContext& context, const OpArgs& args)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan || !plan->waterKind || !plan->before.SourceTraits().inlineNumeric
        || plan->before.runtime != scene::ControlPointRuntimeMode::LIVE) {
        return OpResult::Err("LAKE_REQUIRED", "An editable Inline / Live Water is required.");
    }
    auto& world = *context.ctx.activeScene;
    auto* owner = world.GetGameObject(plan->ownerId);
    auto& water = *owner->GetComponent<scene::WaterComponent>();
    if (!water.enabled || water.farOceanEnabled || (IsSplineSurface(water.surfaceShape)
        && !IsLakeSurface(water.surfaceShape))) {
        return OpResult::Err("LAKE_REQUIRED", "Specify a finite rectangular water body or a Spline Lake.");
    }
    std::vector<TerrainAnalysisSurface> surfaces;
    if (!ResolveTerrainAnalysisSurfaces(world, world.FindByGuid(args.GetString("terrain")), args.GetData("terrainTiles"), surfaces)) {
        return OpResult::Err("NO_TERRAIN", "Specify a valid Terrain that contains the pond.");
    }
    if (!FiniteChain(owner)) {
        return OpResult::Err("INVALID_TRANSFORM", "Check the pose of the pond.");
    }

    scene::FlushWorldTransforms(world);
    const auto& pose = owner->transform;
    const auto up = pose.worldRotation * math::Vector3::UP;
    if (!math::IsFinite(pose.worldPosition) || !math::IsFinite(pose.worldScale)
        || std::abs(pose.worldScale.x) <= 1.0e-6f || std::abs(pose.worldScale.y) <= 1.0e-6f || std::abs(pose.worldScale.z) <= 1.0e-6f
        || std::abs(up.x) > 0.00001f || std::abs(up.z) > 0.00001f) {
        return OpResult::Err("INVALID_TRANSFORM", "The pond world transform must be upright and invertible.");
    }

    TerrainShoreSettings settings;
    settings.seed = args.GetVec3("seed", pose.worldPosition);
    float localHeight = IsLakeSurface(water.surfaceShape) && !water.splinePoints.empty()
        ? water.splinePoints.front().localPosition.y : 0.0f;
    settings.seed.y = pose.worldPosition.y + localHeight * pose.worldScale.y * up.y;
    settings.width = args.GetFloat("width", settings.width);
    settings.depth = args.GetFloat("depth", settings.depth);
    settings.spacing = args.GetFloat("spacing", settings.spacing);
    settings.tolerance = args.GetFloat("tolerance", settings.tolerance);
    TerrainShoreOutline shore;
    std::string diagnostic;
    std::optional<math::Vector3> spill;
    if (args.GetBool("useSpillLevel", false)) {
        TerrainDrainage drainage;
        if (!BuildTerrainDrainage(surfaces, settings, drainage, diagnostic)) {
            return OpResult::Err("DRAINAGE_NOT_FOUND", diagnostic);
        }
        const auto& seed = drainage.nodes[drainage.seed];
        const float freeboard = args.GetFloat("freeboard", 0.1f);
        if (!std::isfinite(freeboard) || freeboard <= 0.0f || seed.waterHeight - seed.ground.y <= freeboard) {
            return OpResult::Err("NO_CLOSED_BASIN", "Specify a depression that can form a closed water surface lower than the outlet.");
        }
        settings.seed.y = seed.waterHeight - freeboard;
        spill = drainage.nodes[drainage.spill].ground;
        localHeight = (settings.seed.y - pose.worldPosition.y) / (pose.worldScale.y * up.y);
    }
    if (!TraceTerrainShore(surfaces, settings, shore, diagnostic)) {
        return OpResult::Err("SHORE_NOT_FOUND", diagnostic);
    }

    plan->after.waterShape = scene::WaterSurfaceShape::SPLINE_LAKE;
    plan->after.waterSamplesPerSegment = 1;
    plan->after.lakeHeight = localHeight;
    plan->after.waterPoints.clear();
    plan->after.lakeIslandPoints.clear();
    plan->after.bakeValid = false;
    const auto inverse = pose.worldRotation.Inverse();
    const auto toLocal = [&](const math::Vector3& point) {
        const auto local = inverse * (point - pose.worldPosition);
        return math::Vector3{local.x / pose.worldScale.x, localHeight, local.z / pose.worldScale.z};
    };
    for (const auto& point : shore.outer) {
        plan->after.waterPoints.push_back({static_cast<uint32_t>(plan->after.waterPoints.size() + 1),
            toLocal(point), 0.0f, water.buoyancyDepth, 0.0f});
    }
    if (shore.islands.size() > scene::WATER_LAKE_MAX_ISLANDS) {
        return OpResult::Err("SHORE_TOO_COMPLEX", "The number of islands exceeds the limit.");
    }
    for (std::size_t ring = 0; ring < shore.islands.size(); ++ring)
        for (const auto& point : shore.islands[ring]) {
            plan->after.lakeIslandPoints.push_back({static_cast<int>(ring), toLocal(point)});
        }
    scene::WaterSplineSnapshot snapshot;
    if (!scene::BuildWaterSplineSnapshot(plan->after.waterShape, plan->after.waterPoints, 1, pose,
            snapshot, water.buoyancyDepth, water.splineMeshCellSize, plan->after.lakeIslandPoints)) {
        return OpResult::Err("INVALID_SHORE", "The outline cannot be made into a water surface. Adjust the grid spacing and simplification tolerance.");
    }
    CaptureChain(world, owner, plan->dependencies);
    auto result = Commit(plan, "Fit Lake Shore to Terrain");
    if (result.ok) {
        result.data = OpData::MakeObject();
        result.data.Set("pointCount", OpData(static_cast<int>(shore.outer.size())));
        result.data.Set("islandCount", OpData(static_cast<int>(shore.islands.size())));
        result.data.Set("waterHeight", OpData(settings.seed.y));
        if (spill) {
            result.data.Set("spill", *spill);
        }
    }
    return result;
}

OpResult FitRiverDrainage(OpContext& context, const OpArgs& args)
{
    auto plan = MakePlan(context.ctx, args);
    if (!plan || !plan->waterKind || !plan->before.SourceTraits().inlineNumeric
        || plan->before.runtime != scene::ControlPointRuntimeMode::LIVE) {
        return OpResult::Err("RIVER_REQUIRED", "An editable Inline / Live Water is required.");
    }
    auto& world = *context.ctx.activeScene;
    auto* owner = world.GetGameObject(plan->ownerId);
    auto& water = *owner->GetComponent<scene::WaterComponent>();
    if (!water.enabled || water.farOceanEnabled || (IsSplineSurface(water.surfaceShape)
        && !IsRiverSurface(water.surfaceShape))) {
        return OpResult::Err("RIVER_REQUIRED", "Specify a valid rectangular water body or a Spline River.");
    }
    std::vector<TerrainAnalysisSurface> surfaces;
    if (!ResolveTerrainAnalysisSurfaces(world, world.FindByGuid(args.GetString("terrain")), args.GetData("terrainTiles"), surfaces)) {
        return OpResult::Err("NO_TERRAIN", "Specify the Terrain to analyze the flow path.");
    }
    if (!FiniteChain(owner)) {
        return OpResult::Err("INVALID_TRANSFORM", "Check the pose of the river.");
    }
    scene::FlushWorldTransforms(world);
    const auto& pose = owner->transform;
    const auto up = pose.worldRotation * math::Vector3::UP;
    const float horizontalScale = std::abs(pose.worldScale.x);
    if (!math::IsFinite(pose.worldPosition) || !math::IsFinite(pose.worldScale) || horizontalScale < 0.0001f
        || std::abs(pose.worldScale.y) < 0.0001f || std::abs(horizontalScale - std::abs(pose.worldScale.z)) > horizontalScale * 1.0e-5f
        || std::abs(up.x) > 0.00001f || std::abs(up.z) > 0.00001f) {
        return OpResult::Err("INVALID_TRANSFORM", "The river requires an upright, horizontal, unit-scale world transform.");
    }
    TerrainShoreSettings settings;
    settings.seed = args.GetVec3("seed", pose.worldPosition);
    settings.width = args.GetFloat("width", settings.width);
    settings.depth = args.GetFloat("depth", settings.depth);
    settings.spacing = args.GetFloat("spacing", settings.spacing);
    const float minArea = args.GetFloat("minArea", 16.0f);
    if (!std::isfinite(minArea) || minArea < 0.0f) {
        return OpResult::Err("INVALID_AREA", "The minimum catchment area must be a finite non-negative value.");
    }
    TerrainDrainage drainage;
    std::string diagnostic;
    if (!BuildTerrainDrainage(surfaces, settings, drainage, diagnostic, minArea)) {
        return OpResult::Err("DRAINAGE_NOT_FOUND", diagnostic);
    }
    plan->after.waterShape = scene::WaterSurfaceShape::SPLINE_RIVER;
    plan->after.waterSamplesPerSegment = 1;
    plan->after.waterPoints.clear();
    plan->after.bakeValid = false;
    const auto inverse = pose.worldRotation.Inverse();
    for (int index = drainage.seed; index >= 0; index = drainage.nodes[index].downstream) {
        const auto& node = drainage.nodes[index];
        if (node.area < minArea) {
            continue;
        }
        auto& points = plan->after.waterPoints;
        if (points.size() == scene::WATER_SPLINE_MAX_CONTROL_POINTS) {
            return OpResult::Err("RIVER_TOO_COMPLEX", "The flow path is too long. Increase the grid spacing.");
        }
        const auto size = DrainageRiverSize(node, drainage.step);
        if (size.y > water.buoyancyDepth) {
            return OpResult::Err("RIVER_TOO_DEEP", "The required depth exceeds the Water limit.");
        }
        const auto local = inverse * (math::Vector3{node.ground.x, node.riverHeight,
            node.ground.z} - pose.worldPosition);
        points.push_back({static_cast<uint32_t>(points.size() + 1),
            {local.x / pose.worldScale.x, local.y / pose.worldScale.y, local.z / pose.worldScale.z},
            size.x / horizontalScale, size.y, 1.0f});
    }
    scene::WaterSplineSnapshot snapshot;
    if (!scene::BuildWaterSplineSnapshot(plan->after.waterShape, plan->after.waterPoints, 1, pose,
            snapshot, water.buoyancyDepth, water.splineMeshCellSize)) {
        return OpResult::Err("INVALID_RIVER", "Cannot convert the width and bends of the flow path into a valid river mesh.");
    }
    CaptureChain(world, owner, plan->dependencies);
    auto result = Commit(plan, "Fit River to Terrain Drainage");
    if (result.ok) {
        result.data = OpData::MakeObject();
        result.data.Set("pointCount", OpData(static_cast<int>(plan->after.waterPoints.size())));
        result.data.Set("spillHeight", OpData(drainage.nodes[drainage.spill].ground.y));
    }
    return result;
}

std::vector<scene::ClothAttachment> CaptureAttachments(const scene::ClothComponent& cloth)
{
    auto rows = cloth.attachments;
    for (auto& row : rows) {
        row.targetReference.id = scene::EntityID::INVALID;
        row.targetReference.sceneGeneration = 0;
        if (row.bindingId != 0) {
            row.target = scene::EntityID::INVALID;
        }
    }
    return rows;
}

bool SameAttachments(const std::vector<scene::ClothAttachment>& lhs, const std::vector<scene::ClothAttachment>& rhs)
{
    return SameRows(lhs, rhs, [](const auto& a, const auto& b) {
        return a.bindingId == b.bindingId && a.particle == b.particle && a.target == b.target
            && a.targetReference.guid == b.targetReference.guid && a.topologySignature == b.topologySignature
            && SameVector(a.localPosition, b.localPosition) && SameFloat(a.maxDistance, b.maxDistance);
    });
}

uint64_t CurrentClothTopology(const scene::ClothComponent& cloth)
{
    const asset::ClothAsset* source = nullptr;
    if (!cloth.clothAssetPath.empty()) {
        source = asset::AssetManager::Get(asset::AssetManager::Load<asset::ClothAsset>(cloth.clothAssetPath));
        if (!source) {
            return 0;
        }
    }
    return cloth.segments >= 2 ? scene::ClothTopologySignature(source, static_cast<uint32_t>(cloth.segments)) : 0;
}

struct ClothBindingPlan {
    EditorContext* context = nullptr; ///< 操作対象のエディターコンテキスト。
    uint64_t sceneGeneration = 0; ///< 計画時のシーン世代。
    std::string ownerGuid; ///< 所有者の GUID。
    scene::EntityID owner = scene::EntityID::INVALID; ///< 所有者のエンティティ。
    uint64_t lifetime = 0; ///< 所有者のコンポーネント寿命。
    uint64_t topology = 0; ///< トポロジーの署名。
    bool checkTopology = false; ///< トポロジーの変化を検査するか。
    std::vector<scene::ClothAttachment> before, after; ///< 変更前後のクロスの固定点。
    std::vector<NewObject> created; ///< 新規に作るオブジェクト。
    uint32_t editedBinding = 0; ///< 編集中の固定点の番号。
};

bool ApplyClothBinding(const std::shared_ptr<ClothBindingPlan>& plan, bool apply, std::string& reason)
{
    auto& ctx = *plan->context;
    if (!IsControlPointAuthoringAllowed(ctx) || ctx.activeScene->GetRenderSceneGeneration() != plan->sceneGeneration) {
        reason = "The cloth Scene or edit state has changed";
        return false;
    }
    auto* owner = ctx.activeScene->GetGameObject(plan->owner);
    auto* cloth = owner ? owner->GetComponent<scene::ClothComponent>() : nullptr;
    if (!cloth || owner->instanceId != plan->ownerGuid || ctx.IsLocked(plan->owner)
        || ctx.activeScene->GetComponentLifetime<scene::ClothComponent>(plan->owner) != plan->lifetime
        || !SameAttachments(CaptureAttachments(*cloth), apply ? plan->before : plan->after)
        || (plan->checkTopology && CurrentClothTopology(*cloth) != plan->topology)) {
        reason = "The cloth Component lifetime, connections or topology have changed";
        return false;
    }
    auto& scene = *ctx.activeScene;
    if (!plan->created.empty()) {
        if (IsInsidePrefabInstance(owner) || owner->IsRuntimeGenerated() || !FiniteChain(owner)) {
            reason = "The cloth hierarchy or Transform is being changed";
            return false;
        }
        for (auto* ancestor = owner; ancestor; ancestor = ancestor->GetParent()) {
            if (ancestor->IsRuntimeGenerated() || ctx.IsLocked(ancestor->GetID())) {
                reason = "The parent for the anchor is generated-only or locked";
                return false;
            }
        }
        if (apply) {
            if (!scene.CanCreateGameObjects(plan->created.size())) {
                reason = "There is no capacity to create the anchor";
                return false;
            }
            for (const auto& created : plan->created)
                if (scene.FindByGuid(created.guid)) {
                    reason = "The anchor GUID is already in use";
                    return false;
                }
        } else {
            for (const auto& created : plan->created) {
                auto* point = scene.GetGameObject(created.stamp.entity);
                if (!ValidCreated(scene, created) || ctx.IsLocked(created.stamp.entity)
                    || !point || point->GetParent() != owner || point->GetChildCount() != 0) {
                    reason = "The created anchor has been edited";
                    return false;
                }
            }
            if (HasOtherReferences(scene, *owner, false, plan->created, plan->editedBinding)) {
                reason = "The created anchor is shared by another connection";
                return false;
            }
        }
    }
    if (apply && !plan->created.empty()) {
        auto& created = plan->created.front();
        auto* point = scene.TryCreateGameObject(created.name);
        if (!point) {
            reason = "There is no capacity to create the anchor";
            return false;
        }
        const auto pointId = point->GetID();
        point->instanceId = created.guid;
        owner = scene.GetGameObject(plan->owner);
        cloth = owner ? owner->GetComponent<scene::ClothComponent>() : nullptr;
        if (!owner || !cloth || owner->instanceId != plan->ownerGuid
            || scene.GetComponentLifetime<scene::ClothComponent>(plan->owner) != plan->lifetime
            || !SameAttachments(CaptureAttachments(*cloth), plan->before) || !point->SetParent(owner)) {
            scene.DestroyGameObject(pointId);
            reason = "The Cloth owner or hierarchy changed during creation";
            return false;
        }
        point->transform.position = created.position;
        point->AddComponent<scene::TargetPointComponent>();
        created.stamp = CapturePose(scene, *point);
        owner = scene.GetGameObject(plan->owner);
        cloth = owner ? owner->GetComponent<scene::ClothComponent>() : nullptr;
        if (!cloth || owner->instanceId != plan->ownerGuid
            || scene.GetComponentLifetime<scene::ClothComponent>(plan->owner) != plan->lifetime) {
            scene.DestroyGameObject(pointId);
            reason = "The Cloth lifetime changed during creation";
            return false;
        }
    }
    cloth->attachments = apply ? plan->after : plan->before;
    if (!apply && !plan->created.empty()) {
        scene.DestroyGameObject(plan->created.front().stamp.entity);
    }
    if (!plan->created.empty()) {
        scene::FlushWorldTransforms(scene);
    }
    if (ctx.markSceneDirty) {
        ctx.markSceneDirty();
    }
    reason.clear();
    return true;
}

std::shared_ptr<ClothBindingPlan> MakeClothBindingPlan(EditorContext& ctx, scene::GameObject& owner)
{
    auto plan = std::make_shared<ClothBindingPlan>();
    plan->context = &ctx;
    plan->sceneGeneration = ctx.activeScene->GetRenderSceneGeneration();
    plan->ownerGuid = owner.instanceId;
    plan->owner = owner.GetID();
    plan->lifetime = ctx.activeScene->GetComponentLifetime<scene::ClothComponent>(plan->owner);
    plan->before = CaptureAttachments(*owner.GetComponent<scene::ClothComponent>());
    plan->after = plan->before;
    return plan;
}

/// @brief Cloth の接続計画を作る。
/// @param[in,out] plan 作る接続計画。
/// @param[in] cloth 対象の Cloth。
/// @param[in] args Operator の引数 (particle / id など)。
/// @param[in] targetGuid 接続先の GameObject の GUID。
/// @param[in] bind true なら接続を作る。false なら解除する。
/// @return 成功か、検証に失敗した理由。
/// @note 作成と既存先への接続で同じ粒子・topology・属性検証を使い、シーンを変更する前に計画を完成させる。
OpResult PrepareClothBinding(ClothBindingPlan& plan, const scene::ClothComponent& cloth,
    const OpArgs& args, const std::string& targetGuid, bool bind)
{
    const int particle = args.GetInt("particle", -1);
    if (args.Has("id") && args.GetInt("id") < 0) {
        return OpResult::Err("BAD_ROW", "The binding ID must be a non-negative integer");
    }
    const uint32_t id = args.GetInt("id") > 0 ? static_cast<uint32_t>(args.GetInt("id")) : 0;
    auto row = std::find_if(plan.after.begin(), plan.after.end(), [id, particle](const auto& value) {
        return id != 0 ? value.bindingId == id : value.particle == particle;
    });
    plan.editedBinding = row != plan.after.end() ? row->bindingId : 0;
    if (!bind) {
        if (row == plan.after.end()) {
            return OpResult::Err("BAD_ROW", "The binding ID or particle to release was not found");
        }
        plan.after.erase(row);
    } else {
        const asset::ClothAsset* source = nullptr;
        if (!cloth.clothAssetPath.empty()) {
            source = asset::AssetManager::Get(asset::AssetManager::Load<asset::ClothAsset>(cloth.clothAssetPath));
            if (!source) {
                return OpResult::Err("NO_CLOTH_ASSET", "Cannot load the Cloth Asset");
            }
        }
        uint32_t count = 0;
        if (!args.Has("particle") || cloth.segments < 2 || !scene::ResolveClothTopologyForParticle(source,
            static_cast<uint32_t>(cloth.segments), particle, plan.topology, count)) {
            return OpResult::Err("BAD_PARTICLE", "Specify a particle in the current Cloth topology");
        }
        plan.checkTopology = true;
        if (std::any_of(plan.after.begin(), plan.after.end(), [&row, &plan, particle](const auto& value) {
            return value.particle == particle && (row == plan.after.end() || &value != &*row);
        })) {
            return OpResult::Err("DUPLICATE_PARTICLE", "The same physics particle cannot be connected to multiple anchors");
        }
        const auto offset = args.GetVec3("localPosition");
        const float radius = args.GetFloat("maxDistance", row != plan.after.end() ? row->maxDistance : 0.0f);
        if (!math::IsFinite(offset) || !std::isfinite(radius) || radius < 0.0f) {
            return OpResult::Err("BAD_ATTRIBUTES", "offset is target-local and maxDistance is a non-negative world distance in meters");
        }
        if (row == plan.after.end()) {
            if (id != 0) {
                return OpResult::Err("BAD_ROW", "The specified binding ID was not found");
            }
            if (plan.after.size() >= scene::MAX_CONTROL_POINT_BINDINGS) {
                return OpResult::Err("LIMIT", "The connection count limit was exceeded");
            }
            scene::ClothAttachment attachment;
            attachment.particle = particle;
            plan.after.push_back(attachment);
            row = std::prev(plan.after.end());
        }
        if (row->bindingId == 0) {
            row->bindingId = NextUnusedId(plan.after, [](const auto& value) { return value.bindingId; });
        }
        row->particle = particle;
        row->target = scene::EntityID::INVALID;
        row->targetReference.guid = targetGuid;
        row->targetReference.id = scene::EntityID::INVALID;
        row->targetReference.sceneGeneration = 0;
        row->localPosition = offset;
        row->maxDistance = radius;
        row->topologySignature = plan.topology;
        plan.editedBinding = row->bindingId;
    }
    return OpResult::Ok();
}

OpResult CommitClothBinding(const std::shared_ptr<ClothBindingPlan>& plan)
{
    OpResult result;
    if (SameAttachments(plan->before, plan->after) && plan->created.empty()) {
        result.noChange = true;
        return result;
    }
    auto command = std::make_unique<CheckedLambdaCommand>("Edit Cloth Target Binding", [plan](std::string& reason) { return ApplyClothBinding(plan, true, reason); }, [plan](std::string& reason) { return ApplyClothBinding(plan, false, reason); });
    std::string reason;
    if (!command->TryExecute(reason)) {
        return OpResult::Err("CONFLICT", std::move(reason));
    }
    result.data.Set("id", plan->editedBinding);
    if (!plan->created.empty()) {
        result.data.Set("target", plan->created.front().guid);
    }
    result.command = std::move(command);
    return result;
}

/// @brief Cloth の接続を作る、または解除する Operator の本体。
/// @param[in,out] context Operator の実行文脈。
/// @param[in] args Operator の引数。
/// @param[in] bind true なら接続を作る。false なら解除する。
/// @return 実行結果。
/// @note 新規または明示した再接続のときだけ、現在の topology を刻む。保存済みの接続を読み込んだだけでは verified にしない。
OpResult EditClothBinding(OpContext& context, const OpArgs& args, bool bind)
{
    auto& ctx = context.ctx;
    auto* owner = ResolveOwner(ctx, args);
    auto* cloth = owner ? owner->GetComponent<scene::ClothComponent>() : nullptr;
    if (!cloth || ctx.IsLocked(owner->GetID())) {
        return OpResult::Err("NO_CLOTH", "A Cloth owner is required");
    }
    auto plan = MakeClothBindingPlan(ctx, *owner);
    std::string targetGuid;
    if (bind) {
        auto* target = ctx.activeScene->FindByGuid(args.GetString("target"));
        if (!target || !target->activeInHierarchy() || !FiniteChain(target)) {
            return OpResult::Err("NO_TARGET", "A valid GameObject in the same Scene is required");
        }
        targetGuid = target->instanceId;
    }
    auto prepared = PrepareClothBinding(*plan, *cloth, args, targetGuid, bind);
    return prepared.ok ? CommitClothBinding(plan) : std::move(prepared);
}

OpResult CreateClothAnchor(OpContext& context, const OpArgs& args)
{
    auto& ctx = context.ctx;
    auto* owner = ResolveOwner(ctx, args);
    auto* cloth = owner ? owner->GetComponent<scene::ClothComponent>() : nullptr;
    if (!cloth || owner->IsRuntimeGenerated() || !owner->activeInHierarchy() || ctx.IsLocked(owner->GetID())) {
        return OpResult::Err("NO_CLOTH", "An editable, valid Cloth owner is required");
    }
    if (IsInsidePrefabInstance(owner)) {
        return OpResult::Err("PREFAB_STRUCTURE", "Create the anchor after Prefab asset editing or unpack");
    }
    if (!FiniteChain(owner)) {
        return OpResult::Err("INVALID_TRANSFORM", "The parent Transform of the Cloth is invalid");
    }
    const auto markerPosition = args.GetVec3("markerPosition");
    if (!math::IsFinite(markerPosition)) {
        return OpResult::Err("BAD_POSITION", "The anchor position must be a finite owner-local coordinate");
    }
    auto plan = MakeClothBindingPlan(ctx, *owner);
    NewObject marker;
    marker.marker = true;
    marker.parent = owner->instanceId;
    marker.position = markerPosition;
    auto prepared = PrepareClothBinding(*plan, *cloth, args, marker.guid, true);
    if (!prepared.ok) {
        return prepared;
    }
    marker.name = args.GetString("name", "ClothAnchor_" + std::to_string(plan->editedBinding));
    if (marker.name.empty()) {
        return OpResult::Err("BAD_NAME", "An anchor name is required");
    }
    plan->created.push_back(std::move(marker));
    return CommitClothBinding(plan);
}

OpParam Param(std::string name, OpParamType type, std::string desc, bool required = true)
{
    OpParam param;
    param.name = std::move(name);
    param.type = type;
    param.desc = std::move(desc);
    param.required = required;
    return param;
}

std::vector<OpParam> OwnerParams()
{
    auto kind = Param("kind", OpParamType::String, "Consumer Component", false);
    kind.enumValues = {"water", "spline", "cloth", "patrol", "line", "nav_link"};
    kind.defaultValue = std::string("water");
    return {Param("node", OpParamType::NodeId, "Owner GUID. Defaults to the selection when omitted", false), kind};
}

void RegisterMutation(OperatorRegistry& registry, const std::string& id, const std::string& label,
                      std::vector<OpParam> params, OpExec exec)
{
    EditorOperator op;
    op.id = id;
    op.label = label;
    op.category = "Control Points";
    op.desc = label;
    op.kind = OpKind::Mutation;
    op.undoLabel = label;
    op.params = std::move(params);
    op.exec = [id, original = std::move(exec)](OpContext& context, const OpArgs& args) {
        const std::string kind = args.GetString("kind");
        if (kind == "patrol" || kind == "line" || kind == "nav_link") {
            return InvokeAdditionalControlPointOperation(context, id, args);
        }
        return original(context, args);
    };
    op.poll = [](const OpContext& context, const OpArgs&) { return IsControlPointAuthoringAllowed(context.ctx); };
    registry.Register(std::move(op));
}

} // namespace

void RegisterControlPointOperators(OperatorRegistry& registry)
{
    auto params = OwnerParams();
    auto source = Param("source", OpParamType::String, "New position source");
    source.enumValues = {"INLINE", "POINT_OBJECTS"};
    params.push_back(source);
    RegisterMutation(registry, "control_points.convert", "Convert Control Points", std::move(params), Convert);
    params = OwnerParams();
    params[1].enumValues = {"cloth"};
    params[1].defaultValue = std::string("cloth");
    params.push_back(Param("particle", OpParamType::Int, "Current physics particle index of the Cloth to pin"));
    params.push_back(Param("markerPosition", OpParamType::Vec3, "Cloth owner-local position of the new TargetPoint", false));
    params.push_back(Param("localPosition", OpParamType::Vec3, "Target-local constraint offset. Defaults to the origin when omitted", false));
    params.push_back(Param("maxDistance", OpParamType::Float, "Non-negative world constraint radius [m]", false));
    params.push_back(Param("id", OpParamType::Int, "Binding ID to rebind explicitly. When omitted, the existing row of the particle or a new row is used", false));
    params.push_back(Param("name", OpParamType::String, "Display name of the new anchor", false));
    RegisterMutation(registry, "control_points.create_cloth_anchor", "Create And Bind Cloth Anchor", std::move(params), CreateClothAnchor);
    params = OwnerParams();
    params.push_back(Param("localPosition", OpParamType::Vec3, "Owner local coordinate. Mutually exclusive with worldPosition", false));
    params.push_back(Param("worldPosition", OpParamType::Vec3, "Absolute position for world point lists. Mutually exclusive with localPosition", false));
    params.push_back(Param("id", OpParamType::Int, "Fixed NavLink endpoint ID: 1=start, 2=end", false));
    for (const auto* field : {"width", "depth", "flowSpeed"}) {
        params.push_back(Param(field, OpParamType::Float, "Water point attribute", false));
    }
    RegisterMutation(registry, "control_points.add", "Add Control Point", std::move(params), Add);
    for (const auto* action : {"remove", "reorder", "unbind", "bind"}) {
        const bool clothCapable = std::string(action) == "bind" || std::string(action) == "unbind";
        params = OwnerParams();
        params.push_back(Param("id", OpParamType::Int, "Stable binding ID", !clothCapable));
        if (clothCapable) {
            params.push_back(Param("particle", OpParamType::Int, "Current physics particle index of the Cloth. Required for bind", false));
        }
        if (std::string(action) == "reorder") {
            params.push_back(Param("toIndex", OpParamType::Int, "Zero-based destination index"));
        }
        if (std::string(action) == "bind") {
            params.push_back(Param("target", OpParamType::NodeId, "TargetPoint GUID in the same Scene"));
        }
        if (std::string(action) == "bind") {
            params.push_back(Param("localPosition", OpParamType::Vec3, "Cloth target-local offset. Defaults to the origin when omitted", false));
            params.push_back(Param("maxDistance", OpParamType::Float, "Cloth world constraint radius [m]", false));
        }
        RegisterMutation(registry, "control_points." + std::string(action), "Edit Control Point Binding", std::move(params),
            [action = std::string(action)](OpContext& context, const OpArgs& args) {
                if (args.GetString("kind") == "cloth" && (action == "bind" || action == "unbind")) {
                    return EditClothBinding(context, args, action == "bind");
                }
                return EditRow(context, args, action);
            });
    }
    params = OwnerParams();
    params.push_back(Param("id", OpParamType::Int, "Stable binding ID"));
    for (const auto* field : {"width", "depth", "flowSpeed"}) {
        params.push_back(Param(field, OpParamType::Float, "Water attribute to change", false));
    }
    RegisterMutation(registry, "control_points.set_water_attributes", "Set Water Point Attributes", std::move(params), Attributes);
    params = OwnerParams();
    params.push_back(Param("id", OpParamType::Int, "Stable ID of the patrol row"));
    params.push_back(Param("waitTime", OpParamType::Float, "Wait time in seconds after arrival", false));
    params.push_back(Param("speed", OpParamType::Float, "World speed [m/s]. 0 means the Agent default", false));
    RegisterMutation(registry, "control_points.set_patrol_attributes", "Set Patrol Point Attributes", std::move(params),
        [](OpContext& context, const OpArgs& args) {
            OpArgs values = args;
            if (!values.Has("kind")) {
                values.Set("kind", std::string{"patrol"});
            }
            return InvokeAdditionalControlPointOperation(context, "control_points.set_patrol_attributes", values);
        });
    params = OwnerParams();
    params.push_back(Param("height", OpParamType::Float, "Owner local plane height"));
    RegisterMutation(registry, "control_points.set_lake_height", "Set Lake Surface Height", std::move(params), LakeHeight);
    params = OwnerParams();
    params[1].enumValues = {"water"};
    params.push_back(Param("terrain", OpParamType::NodeId, "GUID of the Terrain to analyze", false));
    params.push_back(Param("terrainTiles", OpParamType::Data, "GUID array when analyzing multiple Terrains. Up to 16", false));
    params.push_back(Param("seed", OpParamType::Vec3, "World XZ inside the submerged area. Defaults to the water body origin when omitted", false));
    params.push_back(Param("width", OpParamType::Float, "Search width in world X [m]. Default 120", false));
    params.push_back(Param("depth", OpParamType::Float, "Search width in world Z [m]. Default 120", false));
    params.push_back(Param("spacing", OpParamType::Float, "Grid spacing for ground queries [m]. Default 2", false));
    params.push_back(Param("tolerance", OpParamType::Float, "Outline simplification tolerance [m]. Default 0.5", false));
    auto drainageParams = OwnerParams();
    drainageParams[1].enumValues = {"water"};
    for (const auto& param : params)
        if (param.name == "terrain" || param.name == "terrainTiles" || param.name == "seed" || param.name == "width"
            || param.name == "depth" || param.name == "spacing") {
            drainageParams.push_back(param);
        }
    drainageParams.push_back(Param("minArea", OpParamType::Float, "Minimum catchment area to adopt [m²]. Default 16", false));
    RegisterMutation(registry, "control_points.fit_river_drainage", "Fit River to Terrain Drainage",
        std::move(drainageParams), FitRiverDrainage);
    params.push_back(Param("useSpillLevel", OpParamType::Bool, "Determine the water level from the outlet of the depression", false));
    params.push_back(Param("freeboard", OpParamType::Float, "Water level drop from the outlet [m]. Default 0.1", false));
    RegisterMutation(registry, "control_points.fit_lake_shore", "Fit Lake Shore to Terrain", std::move(params), FitLakeShore);
    RegisterMutation(registry, "control_points.bake", "Bake Control Points", OwnerParams(), Bake);
    RegisterMutation(registry, "control_points.set_runtime", "Set Control Point Runtime Mode", [&] {
        auto values = OwnerParams();
        auto mode = Param("mode", OpParamType::String, "Runtime following of the point");
        mode.enumValues = {"LIVE", "BAKED_STATIC"};
        values.push_back(mode);
        return values;
    }(), [](OpContext& context, const OpArgs& args) {
        auto plan = MakePlan(context.ctx, args);
        if (!plan) {
            return OpResult::Err("NO_OWNER", "A Water or Spline owner is required");
        }
        if (args.GetString("mode") == "BAKED_STATIC" && !plan->before.bakeValid) {
            return OpResult::Err("MISSING_BAKE", "Bake the current points first");
        }
        plan->after.runtime = args.GetString("mode") == "LIVE" ? scene::ControlPointRuntimeMode::LIVE : scene::ControlPointRuntimeMode::BAKED_STATIC;
        return Commit(plan, "Set Control Point Runtime Mode");
    });
    params = {Param("parent", OpParamType::NodeId, "Parent GUID. Defaults to the Scene root when omitted", false),
              Param("localPosition", OpParamType::Vec3, "Local coordinate of the parent", false), Param("name", OpParamType::String, "Display name of the point", false)};
    RegisterMutation(registry, "target_point.create", "Create Target Point", std::move(params), [](OpContext& context, const OpArgs& args) {
        auto& ctx = context.ctx;
        const std::string parentGuid = args.GetString("parent");
        auto* parent = parentGuid.empty() ? nullptr : ctx.activeScene->FindByGuid(parentGuid);
        if ((!parentGuid.empty() && !parent) || (parent && ctx.IsLocked(parent->GetID()))) {
            return OpResult::Err("NO_PARENT", "The parent is missing or locked");
        }
        if (IsInsidePrefabInstance(parent)) {
            return OpResult::Err("PREFAB_STRUCTURE", "Create it after Prefab asset editing or unpack");
        }
        if (parent && !FiniteChain(parent)) {
            return OpResult::Err("INVALID_TRANSFORM", "The parent Transform is invalid");
        }
        const auto position = args.GetVec3("localPosition");
        if (!math::IsFinite(position)) {
            return OpResult::Err("BAD_POSITION", "The position must be a finite local coordinate");
        }
        auto plan = std::make_shared<PointPlan>();
        plan->context = &ctx;
        plan->sceneGeneration = ctx.activeScene->GetRenderSceneGeneration();
        plan->markerOnly = true;
        if (parent) {
            plan->ownerGuid = parentGuid;
            plan->ownerId = parent->GetID();
            CaptureChain(*ctx.activeScene, parent, plan->dependencies);
        }
        auto& point = AddPoint(*plan, parentGuid, position, 1);
        point.name = args.GetString("name", "TargetPoint");
        return Commit(plan, "Create Target Point");
    });
    EditorOperator edit;
    edit.id = "control_points.edit";
    edit.label = "Edit Control Points";
    edit.category = "Control Points";
    edit.desc = "Starts or ends point editing for the owner";
    edit.kind = OpKind::Action;
    edit.params = {Param("owner", OpParamType::NodeId, "Owner GUID. Ends point editing when empty", false)};
    edit.poll = [](const OpContext& context, const OpArgs&) { return IsControlPointAuthoringAllowed(context.ctx); };
    edit.exec = [](OpContext& context, const OpArgs& args) {
        const std::string guid = args.GetString("owner");
        auto* owner = guid.empty() ? nullptr : context.ctx.activeScene->FindByGuid(guid);
        if (!guid.empty()) {
            // 開始時だけ、点を公開するコンポーネントがあり所有者を編集できるか確認する。
            constexpr char MISSING_OWNER[] = "An owner with a point list or endpoints is required";
            if (!owner) {
                return OpResult::Err("NO_OWNER", MISSING_OWNER);
            }
            const bool hasControlPoints = owner->GetComponent<scene::WaterComponent>() || owner->GetComponent<scene::SplineComponent>()
                || owner->GetComponent<scene::NavMeshPatrolComponent>() || owner->GetComponent<scene::NavMeshOffMeshLinkComponent>()
                || owner->GetComponent<scene::LineRendererComponent>() || owner->GetComponent<scene::ClothComponent>();
            if (!hasControlPoints || context.ctx.IsLocked(owner->GetID())) {
                return OpResult::Err("NO_OWNER", MISSING_OWNER);
            }

            context.ctx.clothPinPainting = false;
            if (context.ctx.mapEditingMode) {
                context.ctx.mapActiveTool = EditorContext::MapTool::Grid;
            }
            if (context.ctx.terrainTool) {
                context.ctx.terrainTool->SetActive(false);
            }
            context.ctx.gizmoMode = EditorContext::GizmoMode::Translate;
            context.ctx.vertexSnapActive = false;
            context.ctx.surfaceSnapActive = false;
        }
        context.ctx.controlPointOwnerGuid = guid;
        return OpResult::Ok();
    };
    registry.Register(std::move(edit));
    EditorOperator select;
    select.id = "control_points.select";
    select.label = "Select Point Target";
    select.category = "Control Points";
    select.desc = "Selects the connection target in the Hierarchy. For Cloth, a regular GameObject can also be selected";
    select.kind = OpKind::Action;
    select.params = {Param("target", OpParamType::NodeId, "GUID of the point or anchor to select")};
    select.poll = [](const OpContext& context, const OpArgs&) { return IsControlPointAuthoringAllowed(context.ctx); };
    select.exec = [](OpContext& context, const OpArgs& args) {
        auto* target = context.ctx.activeScene->FindByGuid(args.GetString("target"));
        if (!target) {
            return OpResult::Err("NO_TARGET", "The connection target to select was not found");
        }
        SelectEntity(context.ctx, target->GetID());
        return OpResult::Ok();
    };
    registry.Register(std::move(select));
}
} // namespace fbzz::editor
