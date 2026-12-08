/// @file    BehaviorTreeEditOperatorsInternal.hpp
/// @brief   Behavior Tree の構造編集 Operator の登録関数。RegisterBehaviorTreeOperators だけが呼ぶ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

namespace fbzz::editor {
class OperatorRegistry;

/// @brief bt.node_* / bt.blackboard_* / bt.repair / bt.template_apply を登録する。
/// @param[in,out] registry 登録先のレジストリー。
/// @note bt.auto_layout はパネルの要求経路と同じ Operator を共有するので BehaviorTreeOperators.cpp にある。
void RegisterBehaviorTreeEditOperators(OperatorRegistry& registry);
} // namespace fbzz::editor
