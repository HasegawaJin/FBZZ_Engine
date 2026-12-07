/// @file    EffectRenderInputs.hpp
/// @brief   機能別の描画パスに渡す効果・サーフェスの入力。
/// @author  Hasegawa Jin
/// @date    2026-12-04
#pragma once

#include <Graphics/Frame/RenderData/Effects/RenderDecalInput.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderFiberInput.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderParticleInput.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderCustomPostInput.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderTerrainInput.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderMeshTrailInput.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderTrailInput.hpp>
#include <Graphics/RHI/Materials/RenderExtensionPayloads.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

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
    RenderExtensionPayloads extensionPayloads; ///< 拡張 (レイトレーシングなど) が抽出したエフェクト入力。拡張を登録していなければ空。
};

}
