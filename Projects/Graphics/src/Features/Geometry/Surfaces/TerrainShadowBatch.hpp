/// @file    TerrainShadowBatch.hpp
/// @brief   地形の影ビュー選別をアトラス描画より前に記録する。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <array>
#include <memory>
#include <span>
#include <vector>

namespace fbzz::math {
struct Frustum;
struct Matrix4;
}

namespace fbzz::renderer {

struct InstanceShadowView;
struct RenderPassContext;
struct RenderTerrainInput;

enum class TerrainShadowCasterFilter { ALL, STATIC_ONLY, DYNAMIC_ONLY };

/// @brief 地形が方向光の静的影のベイクとキャッシュの対象か。メッシュシェーダー以外の GPU 選択の LOD は深度の再利用対象外なので、その場合は対象外。
/// @param[in] ctx 描画設定を持つパスの文脈。
/// @param[in] input 判定する地形。
[[nodiscard]] bool IsStaticShadowTerrain(const RenderPassContext& ctx, const RenderTerrainInput& input);

/// @note CPU LOD とメッシュレットは同じインデックスを使う。GPU 選択の LOD は深度の再利用対象外。
/// @note カメラ移動による LOD の変更は、そのパッチを描くカスケードにだけ反映する。
[[nodiscard]] std::array<uint64_t, kMaxShadowCascades> TerrainShadowCacheContentKeys(
    const RenderPassContext& ctx, uint32_t mask);

struct PreparedTerrainShadowSet {
    ResourceHandle<ShaderTag> shader;  ///< 影用のシェーダー。
    GpuGeometryDispatch dispatch;  ///< GPU 選択の結果。
    size_t commandIndex = SIZE_MAX;  ///< コマンドの番号。未設定は SIZE_MAX。
};

struct PreparedTerrainShadowBatch {
    std::shared_ptr<const RenderInputs> scene;  ///< 対象のシーン (共有する不変値)。
    ResourceEpoch resourceEpoch; ///< 準備時の ResourceManager の世代。
    uint64_t resourceFrame = 0;  ///< 資源のフレーム番号。
    std::vector<PreparedTerrainShadowSet> sets;  ///< 準備した影の描画セット。
};

[[nodiscard]] PreparedTerrainShadowBatch PrepareTerrainShadowBatch(RenderPassContext& ctx,
    std::span<const InstanceShadowView> views, std::vector<ComputeCall>& commands, size_t bakedViewIndex);

/// @note Invalid or rejected selection falls back to CPU geometry for this tile.
void SubmitTerrainShadowBatchView(RenderPassContext& ctx, const math::Frustum& frustum,
    const math::Matrix4& lightViewProjection,
    ResourceHandle<ShaderTag> shadowShader, ResourceHandle<PipelineStateTag> pipelineState,
    ResourceHandle<ConstantBufferTag> frameCB, ResourceHandle<ConstantBufferTag> objectCB,
    const PreparedTerrainShadowBatch& batch, size_t viewIndex, std::span<const uint8_t> receipts,
    bool usesBakedStaticDepth, TerrainShadowCasterFilter filter = TerrainShadowCasterFilter::ALL);

} // namespace fbzz::renderer
