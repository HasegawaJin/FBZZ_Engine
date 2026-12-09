/// @file    ParticleBlackboardKeys.hpp
/// @brief   色パスで描いた粒子の記録を後続パスへ渡すブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

namespace fbzz::renderer::bbkey {

/// @note 書き手は ParticlePass (実行のたびに空から詰め直す)。読み手は ParticleOverdrawPass と ParticleReactivePass。
/// @note 記録元のシーン・資源フレーム・資源の世代を持つので、読む側は HasCurrentParticleDraws() で現在のものか確かめる。
inline constexpr BlackboardKey<ParticleViewDraws> PARTICLE_VIEW_DRAWS{ "particleViewDraws" }; ///< 色パスで描いた粒子の記録。
/// @note 書き手は ParticleReactivePass (実行のたびに最初に false にし、マスクを描けたときだけ true)。読み手は TaaPass で、true のときだけ反応マスクを束縛する。
inline constexpr BlackboardKey<bool> PARTICLE_REACTIVE_VALID{ "particleReactiveValid" }; ///< 今回のビューで粒子の反応マスクを描き、TAA が読めるかどうか。

}
