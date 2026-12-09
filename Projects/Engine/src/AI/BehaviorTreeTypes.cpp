/// @file    BehaviorTreeTypes.cpp
/// @brief   ノード種別の分類と表示名。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#include <Engine/AI/BehaviorTreeTypes.hpp>

namespace fbzz::ai {

bool BTNodeIsComposite(BTNodeType type) noexcept
{
    switch (type) {
    case BTNodeType::Sequence:
    case BTNodeType::Selector:
    case BTNodeType::Parallel:
    case BTNodeType::RandomSelector:
        return true;
    default:
        return false;
    }
}

bool BTNodeIsDecorator(BTNodeType type) noexcept
{
    switch (type) {
    case BTNodeType::Inverter:
    case BTNodeType::Succeeder:
    case BTNodeType::Repeat:
    case BTNodeType::Cooldown:
    case BTNodeType::BlackboardCondition:
    case BTNodeType::TimeLimit:
        return true;
    default:
        return false;
    }
}

bool BTNodeIsPureCondition(BTNodeType type) noexcept
{
    switch (type) {
    // Blackboard と知覚結果を読むだけで、何も書き換えない。
    case BTNodeType::BlackboardCondition:
    case BTNodeType::BlackboardCompare:
    case BTNodeType::HasTarget:
    case BTNodeType::IsTargetInRange:
    case BTNodeType::IsHealthBelow:
    case BTNodeType::HasLineOfSight:
        return true;

    // AlwaysSucceed/AlwaysFail は状態を読み書きしないため純粋条件に含める。
    //       AlwaysRunning は「実行中である」こと自体が状態なので除外する。
    case BTNodeType::AlwaysSucceed:
    case BTNodeType::AlwaysFail:
        return true;

    default:
        return false;
    }
}

namespace {

/// @brief BTNodeType と表示名の対応表。
struct BTNodeTypeNameEntry {
    BTNodeType  type; ///< ノード種別。
    const char* name; ///< Editor に出す表示名。
};

constexpr BTNodeTypeNameEntry BT_NODE_TYPE_NAMES[] = {
    { BTNodeType::Sequence, "Sequence" },
    { BTNodeType::Selector, "Selector" },
    { BTNodeType::Parallel, "Parallel" },
    { BTNodeType::RandomSelector, "Random Selector" },
    { BTNodeType::Inverter, "Inverter" },
    { BTNodeType::Succeeder, "Succeeder" },
    { BTNodeType::Repeat, "Repeat" },
    { BTNodeType::Cooldown, "Cooldown" },
    { BTNodeType::BlackboardCondition, "Blackboard Condition" },
    { BTNodeType::TimeLimit, "Time Limit" },
    { BTNodeType::MoveTo, "Move To" },
    { BTNodeType::Patrol, "Patrol" },
    { BTNodeType::Wait, "Wait" },
    { BTNodeType::LookAt, "Look At" },
    { BTNodeType::PlayAnimation, "Play Animation" },
    { BTNodeType::PlayAudio, "Play Sound" },
    { BTNodeType::SetBlackboard, "Set Blackboard" },
    { BTNodeType::RunScript, "Run Script" },
    { BTNodeType::HasTarget, "Has Target" },
    { BTNodeType::IsTargetInRange, "Is Target In Range" },
    { BTNodeType::IsHealthBelow, "Is Health Below" },
    { BTNodeType::BlackboardCompare, "Blackboard Compare" },
    { BTNodeType::HasLineOfSight, "Has Line Of Sight" },
    { BTNodeType::AlwaysSucceed, "Always Succeed" },
    { BTNodeType::AlwaysFail, "Always Fail" },
    { BTNodeType::AlwaysRunning, "Always Running" },
};

} // namespace

const char* BTNodeTypeName(BTNodeType type) noexcept
{
    for (const BTNodeTypeNameEntry& entry : BT_NODE_TYPE_NAMES) {
        if (entry.type == type) {
            return entry.name;
        }
    }
    return "Unknown";
}

int BTNodeMaxChildren(BTNodeType type) noexcept
{
    // 無制限
    if (BTNodeIsComposite(type)) {
        return -1;
    }
    if (BTNodeIsDecorator(type)) {
        return 1;
    }
    // リーフ
    return 0;
}

const char* BTStatusName(BTStatus status) noexcept
{
    switch (status) {
    case BTStatus::Success:
        return "Success";
    case BTStatus::Failure:
        return "Failure";
    case BTStatus::Running:
        return "Running";
    default:
        return "Unknown";
    }
}

const char* BlackboardTypeName(BlackboardType type) noexcept
{
    switch (type) {
    case BlackboardType::Bool:
        return "Bool";
    case BlackboardType::Int:
        return "Int";
    case BlackboardType::Float:
        return "Float";
    case BlackboardType::Vector3:
        return "Vector3";
    case BlackboardType::Entity:
        return "Entity";
    case BlackboardType::String:
        return "String";
    default:
        return "Unknown";
    }
}

const char* BTCompareOpName(BTCompareOp op) noexcept
{
    switch (op) {
    case BTCompareOp::Equal:
        return "==";
    case BTCompareOp::NotEqual:
        return "!=";
    case BTCompareOp::Less:
        return "<";
    case BTCompareOp::LessEqual:
        return "<=";
    case BTCompareOp::Greater:
        return ">";
    case BTCompareOp::GreaterEqual:
        return ">=";
    default:
        return "?";
    }
}

} // namespace fbzz::ai
