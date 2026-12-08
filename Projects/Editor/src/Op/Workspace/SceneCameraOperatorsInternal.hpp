/// @file    SceneCameraOperatorsInternal.hpp
/// @brief   Scene View カメラを動かす Operator の登録関数。Op/Workspace の登録関数から呼ぶ内部用。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

namespace fbzz::editor {

class OperatorRegistry;

/// @brief viewport.set_camera を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterSceneCameraOperators(OperatorRegistry& registry);

} // namespace fbzz::editor
