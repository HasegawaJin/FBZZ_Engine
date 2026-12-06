/// @file    EffectRenderInputs.hpp
/// @brief   機能別の描画パスに渡す効果・サーフェスの入力。
/// @author  Hasegawa Jin
/// @date    2026-12-04
#pragma once

#include <Graphics/Effects/Decals/RenderDecalInput.hpp>
#include <Graphics/Effects/Fiber/RenderFiberInput.hpp>
#include <Graphics/Effects/Particles/RenderParticleInput.hpp>
#include <Graphics/Effects/PostProcess/RenderCustomPostInput.hpp>
#include <Graphics/Effects/Surfaces/RenderTerrainInput.hpp>
#include <Graphics/Effects/Surfaces/RenderWaterInput.hpp>
#include <Graphics/Effects/Trails/RenderMeshTrailInput.hpp>
#include <Graphics/Effects/Trails/RenderTrailInput.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

enum class RenderRayUnsupportedEffect : uint8_t {
    PARTICLE, ///< レイで未対応のパーティクル。
    FIBER, ///< レイで未対応のファイバー。
};

/// @brief レイで描けないエフェクトの診断に使う発生元。
struct RenderRayEffectSource {
    uint32_t sourceIndex = 0; ///< 抽出元 Entity の添字。
    uint32_t sourceGeneration = 0; ///< Entity の添字を再利用した別個体と区別する世代。
    uint32_t layerMask = 0; ///< 発生元を含む描画レイヤーのビット集合。
    RenderRayUnsupportedEffect kind = RenderRayUnsupportedEffect::PARTICLE; ///< 診断に表示するエフェクトの種別。
};

/// @brief 地形・水面やエフェクトを各パスに渡すための値。
struct EffectRenderInputs {
    std::vector<RenderTerrainInput> terrains; ///< 地形を描くための入力。
    std::vector<RenderWaterInput> water; ///< 水域を描くための入力。
    std::vector<RenderDecalInput> decals; ///< メッシュ表面へ投影するデカール。
    std::vector<RenderFiberInput> fibers; ///< ファイバーを描くための表面入力。
    std::vector<RenderParticleInput> particles; ///< 粒子の描画・GPU 更新に使う入力。
    std::vector<RenderTrailInput> trails; ///< リボンとして軌跡を描くための入力。
    std::vector<RenderMeshTrailInput> meshTrails; ///< 残像として描くメッシュとその色。
    std::vector<RenderCustomPostInput> customPost; ///< ビューに追加するカスタムポストプロセス。
    std::vector<RenderRayEffectSource> rayUnsupportedEffects; ///< レイで描けないエフェクトの発生元。
};

}
