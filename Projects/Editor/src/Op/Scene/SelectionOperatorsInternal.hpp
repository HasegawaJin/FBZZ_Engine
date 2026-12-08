/// @file    SelectionOperatorsInternal.hpp
/// @brief   選択を設定する Operator の登録関数。Op/Scene の登録関数から呼ぶ内部用。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

namespace fbzz::editor {

class OperatorRegistry;

/// @brief selection.set を登録する。
void RegisterSelectionOperators(OperatorRegistry& registry);

} // namespace fbzz::editor
