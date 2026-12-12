/// @file    RayTracingBlackboardKeys.hpp
/// @brief   レイ反射・参照パストレーシングがパス間へ渡す実行結果のブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <cstdint>

namespace fbzz::renderer {

/// @brief 画面空間以外の経路 (レイ反射) が記録した反射の結果が、どの資源にあるか。Execute の結果。
/// @note 計画時の「反射を記録できる見込み」は RenderScreenSpaceState::specularProvider (RAY_TRACED) が持つ。こちらは実行した結果だけ。
enum class ExternalReflectionOutcome : uint8_t {
    NOT_RECORDED, ///< 記録しなかった (失敗・未実行)。後段は従来の反射 (SSR・IBL) へ戻す。
    RESULT,       ///< 最終の結果は EXTERNAL_REFLECTION_RESULT にある (再構成なしの反射、または再構成に成功)。
    RAW,          ///< 最終の結果は EXTERNAL_REFLECTION_RAW にある (再構成を準備したが、再構成に失敗した)。
};

/// @param[in] outcome 記録した結果の置き場所。NOT_RECORDED のときは呼ばないこと (読む資源が無い)。
/// @return 後段が読む反射の結果の ID。読む側はこの ID の資源を Setup で申告済みであること。
[[nodiscard]] inline GraphTextureId ExternalReflectionTexture(ExternalReflectionOutcome outcome)
{
    return outcome == ExternalReflectionOutcome::RAW ? resname::EXTERNAL_REFLECTION_RAW : resname::EXTERNAL_REFLECTION_RESULT;
}

} // namespace fbzz::renderer

namespace fbzz::renderer::bbkey {

/// @note 書き手は RayReflectionPass (記録したか・生の結果の置き場所) と RayReflectionReconstructionPass (再構成の成否で置き場所を更新)。複数の書き手はグラフ上で登録順に直列化される。
/// @note 読み手は DeferredLightingPass・CompositePass (結果の資源を ExternalReflectionTexture で選ぶ)・TaaPass (履歴の連続性)。
/// @note 値が反射の結果の資源そのものを持たないのは、資源をグラフの宣言 (型付き ID) の 1 経路だけで渡すため。
inline constexpr BlackboardKey<ExternalReflectionOutcome> EXTERNAL_REFLECTION_OUTCOME{ "externalReflectionOutcome" }; ///< 外部の反射を記録したかと、結果の置き場所。
/// @note 書き手は RayPathTracePass。
inline constexpr BlackboardKey<bool> RAY_PATH_DISPATCHED{ "rayPathDispatched" }; ///< 参照パストレーシングのディスパッチが記録に成功したかどうか。

}
