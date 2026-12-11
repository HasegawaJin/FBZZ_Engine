/// @file    TerrainShadowBatch.hpp
/// @brief   地形の影ビュー選別をアトラス描画より前に記録する。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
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
struct RenderPassOutputs;
struct RenderTerrainInput;

enum class TerrainShadowCasterFilter { ALL, STATIC_ONLY, DYNAMIC_ONLY };

/// @brief 地形が方向光の静的影のベイクとキャッシュの対象か。メッシュシェーダー以外の GPU 選択の LOD は深度の再利用対象外なので、その場合は対象外。
/// @param[in] visibility 描画設定を持つパスの文脈。
/// @param[in] input 判定する地形。
[[nodiscard]] bool IsStaticShadowTerrain(const ViewVisibility& visibility, const RenderTerrainInput& input);

/// @note CPU LOD とメッシュレットは同じインデックスを使う。GPU 選択の LOD は深度の再利用対象外。
/// @note カメラ移動による LOD の変更は、そのパッチを描くカスケードにだけ反映する。
[[nodiscard]] std::array<uint64_t, kMaxShadowCascades> TerrainShadowCacheContentKeys(
    const ViewVisibility& visibility, uint32_t mask);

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

[[nodiscard]] PreparedTerrainShadowBatch PrepareTerrainShadowBatch(const ViewVisibility& visibility,
    std::span<const InstanceShadowView> views, std::vector<ComputeCall>& commands, size_t bakedViewIndex);

/// @brief 地形の影を描くときに使う、シェーダー・PSO・定数バッファのハンドル。
struct TerrainShadowHandles {
    ResourceHandle<ShaderTag> shadowShader; ///< 影の深度だけを書くシェーダー。
    ResourceHandle<PipelineStateTag> pipelineState; ///< 影の描画に使う PSO。
    ResourceHandle<ConstantBufferTag> frameCB; ///< ライト視点のフレーム定数バッファ。
    ResourceHandle<ConstantBufferTag> objectCB; ///< 地形ごとのオブジェクト定数バッファ。
};

/// @brief 1 つのビューで地形の影を描くときの選択条件。
struct TerrainShadowSelection {
    const PreparedTerrainShadowBatch* batch = nullptr; ///< 事前に準備した GPU 選択の結果。nullptr なら CPU で LOD を選ぶ。
    size_t viewIndex = 0; ///< batch 内でこのビューが占める番号。
    std::span<const uint8_t> receipts; ///< GPU 選択コマンドが成功したかの受領表 (コマンド番号で引く)。
    const math::Matrix4* lightViewProjection = nullptr; ///< メッシュシェーダー経路に渡すライトのビュー射影。nullptr ならメッシュシェーダーを使わない。
    bool usesBakedStaticDepth = false; ///< 焼き込み済みの静的深度を使い、そのベイク対象の地形を描かないか。
    TerrainShadowCasterFilter filter = TerrainShadowCasterFilter::ALL; ///< 静的・動的の一方だけに絞るフィルター。
};

/// @note Invalid or rejected selection falls back to CPU geometry for this tile.
/// @param[in,out] visibility 描画の文脈。
/// @param[in] frustum ライトの視錐台。
/// @param[in] handles 影の描画に使うハンドル。
/// @param[in] selection 描く地形の選択条件。lightViewProjection を持つこと。
void SubmitTerrainShadowBatchView(const ViewVisibility& visibility, RenderPassOutputs& out, const math::Frustum& frustum,
    const TerrainShadowHandles& handles, const TerrainShadowSelection& selection);

} // namespace fbzz::renderer
