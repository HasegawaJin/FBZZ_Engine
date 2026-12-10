/// @file    RayTracingBlackboardKeys.hpp
/// @brief   レイ反射・参照パストレーシングがパス間へ渡す実行結果のブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

namespace fbzz::renderer::bbkey {

/// @note 計画時の「反射を記録できる見込み」は RenderViewInputs::externalReflectionPlanned (RenderScreenSpaceState) が持つ。こちらは Execute の結果。
/// @note 書き手は RayReflectionPass。読み手は DeferredLightingPass・CompositePass・RayReflectionReconstructionPass・TaaPass。
inline constexpr BlackboardKey<bool> RAY_REFLECTION_DISPATCHED{ "rayReflectionDispatched" }; ///< レイ反射のディスパッチが記録に成功したかどうか。
/// @note 書き手は RayReflectionPass (生の結果) と RayReflectionReconstructionPass (成功時は再構成後の結果、失敗時は反射の出力)。複数の書き手はグラフ上で登録順に直列化される。
/// @note 読み手は DeferredLightingPass・CompositePass。RAY_REFLECTION_DISPATCHED が true のときだけ読む (そのとき RayReflectionPass が必ず書いている)。
/// @note 値は a=1 が重み付け済み鏡面間接光、a=2 がガラスの全放射輝度。a=0 は従来反射へ戻す。
inline constexpr BlackboardKey<ResourceHandle<TextureTag>> RAY_REFLECTION_RESULT{ "rayReflectionResult" }; ///< 後段が読むレイ反射の結果テクスチャ。
/// @note 書き手は RayPathTracePass。
inline constexpr BlackboardKey<bool> RAY_PATH_DISPATCHED{ "rayPathDispatched" }; ///< 参照パストレーシングのディスパッチが記録に成功したかどうか。

}
