/// @file    RayTracingBlackboardKeys.hpp
/// @brief   レイ反射・参照パストレーシングがパス間へ渡す実行結果のブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

namespace fbzz::renderer::bbkey {

/// @note 計画時の「反射を記録できる見込み」は RenderPassContext::rayReflectionPlanned が持つ。こちらは Execute の結果。
/// @note 書き手は RayReflectionPass。読み手は DeferredLightingPass・CompositePass・RayReflectionReconstructionPass・TaaPass。
inline constexpr BlackboardKey<bool> RAY_REFLECTION_DISPATCHED{ "rayReflectionDispatched" }; ///< レイ反射のディスパッチが記録に成功したかどうか。
/// @note 書き手は RayPathTracePass。
inline constexpr BlackboardKey<bool> RAY_PATH_DISPATCHED{ "rayPathDispatched" }; ///< 参照パストレーシングのディスパッチが記録に成功したかどうか。

}
