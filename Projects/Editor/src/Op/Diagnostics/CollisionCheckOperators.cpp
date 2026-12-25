/// @file    CollisionCheckOperators.cpp
/// @brief   2 つの物が当たらない理由を返す Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "../OperatorSupport.hpp"
#include <Editor/Diagnostics/Physics/CollisionCheck.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

/// @brief 引数で指した物を返す。引数が無ければ、選んでいる物の selectionIndex 番目を返す。
scene::GameObject* ResolveSide(const OpContext& context, const OpArgs& args, const char* name, std::size_t selectionIndex)
{
    scene::Scene* scene = context.ctx.activeScene;
    if (!scene) {
        return nullptr;
    }
    const std::string id = args.GetString(name);
    if (!id.empty()) {
        return scene->FindByGuid(id);
    }
    const auto& selected = context.ctx.selectedEntities;
    return selectionIndex < selected.size() ? scene->GetGameObject(selected[selectionIndex]) : nullptr;
}

/// @brief 調べた片側の物を、応答の形にする。
OpData DescribeSide(const scene::GameObject& object, const std::optional<physics::ColliderType>& shape)
{
    OpData side = OpData::MakeObject();
    side.Set("node", object.instanceId);
    side.Set("name", object.name);
    side.Set("layer", object.layer);
    side.Set("shape", shape ? ColliderTypeLabel(*shape) : "");
    return side;
}

/// @brief 診断の結果を、応答の形にする。
OpData DescribeDiagnosis(const scene::CollisionDiagnosis& diagnosis)
{
    const CollisionReason& reason = DescribeCollisionVerdict(diagnosis.verdict);
    OpData data = OpData::MakeObject();
    data.Set("verdict", reason.code);
    data.Set("reason", reason.reason);
    data.Set("remedy", reason.remedy);
    if (diagnosis.culprit) {
        data.Set("culprit", diagnosis.culprit->instanceId);
    }
    data.Set("a", DescribeSide(*diagnosis.objectA, diagnosis.shapeA));
    data.Set("b", DescribeSide(*diagnosis.objectB, diagnosis.shapeB));
    data.Set("gap", diagnosis.gap);
    data.Set("depth", diagnosis.depth);
    data.Set("trigger", diagnosis.hasTrigger);
    data.Set("resting", diagnosis.resting);
    data.Set("tunneling_travel_per_step", diagnosis.travelPerStep);
    return data;
}

} // namespace

void RegisterCollisionCheckOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id = "physics.explain_collision";
    op.label = "Explain Collision";
    op.category = "Physics";
    op.kind = OpKind::Query;
    op.desc = "Explains why two GameObjects do or do not collide right now, using the same rules as the physics: missing or disabled colliders, "
              "ignored layers, the same rigid body, nothing that can move, unsupported shapes, distance, triggers and tunneling.";
    op.params = {
        MakeParam("a", OpParamType::NodeId, "First GameObject. Colliders on its children are included. Defaults to the first selected object"),
        MakeParam("b", OpParamType::NodeId, "Second GameObject. Defaults to the second selected object"),
    };
    op.poll = [](const OpContext& context, const OpArgs& args) {
        const scene::GameObject* a = ResolveSide(context, args, "a", 0);
        const scene::GameObject* b = ResolveSide(context, args, "b", 1);
        return a && b && a != b;
    };
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::GameObject* a = ResolveSide(context, args, "a", 0);
        scene::GameObject* b = ResolveSide(context, args, "b", 1);
        return OpResult::Data(DescribeDiagnosis(CheckCollision(context.ctx, *a, *b)));
    };
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
