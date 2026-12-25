/// @file    ParticleResources.hpp
/// @brief   粒子 (CPU・GPU・自己影・重なり診断・反応マスク) が使うシェーダー・PSO・バッファとプール。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <cstdint>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 粒子 (CPU・GPU・自己影・重なり診断・反応マスク) が使うシェーダー・PSO・バッファとプール。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct ParticleResources final : IGpuResourceOwner {
    /// @note 自己影の密度バッファ 1 辺の解像度 [px]。
    /// @note 拾うのは「煙の内部で光がどれだけ減るか」という低周波の情報で輪郭の鮮鋭さは
    /// @note 要らないため、シャドウマップより粗くしてフィルレートを抑える。
    static constexpr std::uint32_t kSelfShadowResolution = 512u;

    ResourceHandle<ShaderTag> particleShader{}; ///< 粒子の描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleGpuSimCS{}; ///< GPU 上の粒子の生成と状態更新に使うコンピュートシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleGpuShader{}; ///< GPU 粒子の描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleGpuSortKeysCS{}; ///< GPU 粒子の並べ替えキーの生成に使うコンピュートシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleGpuSortStepCS{}; ///< GPU 粒子の並べ替えの各段に使うコンピュートシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleGpuSortLocalCS{}; ///< グループ内での GPU 粒子の並べ替えに使うコンピュートシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleGpuMeshShader{}; ///< GPU 粒子のメッシュ描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleSelfShadowShader{}; ///< 粒子同士による自己影の生成に使うシェーダーのハンドル。
    SizedRenderTarget particleSelfShadowRT{}; ///< 粒子同士による自己影の生成に使う描画ターゲットとその寸法。
    ResourceHandle<ConstantBufferTag> particleSelfShadowFrameCB{}; ///< 粒子自己影の投影情報の転送に使う定数バッファのハンドル。
    ResourceHandle<PipelineStateTag> particlePSO{}; ///< 粒子の描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> particleAlphaPSO{}; ///< アルファ合成による粒子描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> particlePremultipliedPSO{}; ///< 乗算済みアルファでの粒子描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> particleReactivePSO{}; ///< 反応マスクへ粒子を加算するパイプライン状態。深度面の無い描画先に使う。
    ResourceHandle<PipelineStateTag> particleGpuPSO{}; ///< GPU 粒子の描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> particleGpuAlphaPSO{}; ///< GPU 粒子のアルファ合成に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> particleGpuPremultipliedPSO{}; ///< 乗算済みアルファでの GPU 粒子描画に使うパイプライン状態のハンドル。
    ResourceHandle<BufferTag> particleIB{}; ///< 粒子のクワッド用インデックスバッファ (最大描画数ぶん)。
    /// @note 遅延生成する粒子・カスタム合成資源も Manager の寿命に閉じる。
    ResourceHandle<ShaderTag> particleReactiveShader{}; ///< 粒子が時間方向の合成に与える影響の記録に使うシェーダーのハンドル。
    /// @note 遅延生成する粒子・カスタム合成資源も Manager の寿命に閉じる。
    ResourceHandle<ShaderTag> particleReactiveGpuShader{}; ///< 粒子が時間方向の合成に与える影響の記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleOverdrawShader{}; ///< 粒子の重なりの診断表示に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleHeatmapShader{}; ///< 粒子の重なりの診断表示に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> particleCpuInstanceShader{}; ///< CPU 粒子の描画レコードを展開して色を描くシェーダー。
    ResourceHandle<ShaderTag> particleCpuInstancePlainShader{}; ///< 計算の重い機能も点光源も使わない粒子を描く、particleCpuInstanceShader の軽い版。
    ResourceHandle<ShaderTag> particleCpuInstanceLitShader{}; ///< 点光源だけを使う粒子を描く、particleCpuInstanceShader の軽い版。
    ResourceHandle<ShaderTag> particleCpuInstanceReactiveShader{}; ///< 同じレコードから反応マスクを描くシェーダー。
    ResourceHandle<ShaderTag> particleCpuInstanceOverdrawShader{}; ///< 同じレコードから重なりを数えるシェーダー。
    DynamicVertexBufferPool particleVertexPool{}; ///< CPU 粒子の頂点を 1 エミッターぶんずつ貸し出すプール。
    DynamicVertexBufferPool particleTrailVertexPool{}; ///< 粒子のリボン軌跡の頂点を貸し出すプール。
    DynamicStructuredBufferPool particleCpuInstancePool{}; ///< 後続パスが参照する板のレコードを描画ごとに貸し出す。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
    /// @brief 解像度が固定の自己影の密度 RT を用意する。
    /// @param[in,out] resources 作成先の Manager。
    /// @note パス側で遅延生成すると、ビューごとに RT が作られて漏れる。持ち主が 1 つだけ持つ。
    /// @note 解像度が固定なのは、拾うのが «煙の内部で光がどれだけ減るか» という低周波の情報だから。
    FBZZ_GRAPHICS_API void Prepare(ResourceManager& resources);
};

/// @brief CPU 粒子の板を描くシェーダーを、エミッターが使う機能に合わせて選ぶ。
/// @param[in] particles シェーダーのハンドルの持ち主。
/// @param[in] effectsFlags エミッターの機能の印 (ParticleRenderCB::effectsFlags)。
/// @param[in] mode ビューの光源の渡し方。
/// @return 使う計算だけを持つ版。どれを選んでも色は同じ。
[[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> SelectParticleInstanceShader(const ParticleResources& particles,
    std::uint32_t effectsFlags, ClusterLightMode mode);

} // namespace fbzz::renderer
