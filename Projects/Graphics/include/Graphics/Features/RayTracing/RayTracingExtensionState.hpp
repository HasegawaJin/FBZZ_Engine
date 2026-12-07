/// @file    RayTracingExtensionState.hpp
/// @brief   RayTracing 拡張がビュー資源・共有資源へ預ける、ビュー単位と共有の状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 通常経路の RenderViewResources / CommonRenderResources は、これらの型を知らない。
/// @note       RenderExtensionState の「RayTracing」の枠へ、RT の描画計画・パス・テストだけが入れ・読む。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/PathTracing/RayPathTraceResources.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionId.hpp>
#include <Graphics/Features/RayTracing/RayTracingPipeline.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionResources.hpp>
#include <Graphics/Features/RayTracing/Scene/RayGeometryCache.hpp>

namespace fbzz::renderer {

struct RenderViewResources;
struct CommonRenderResources;

/// @brief ビューごとに持つ RayTracing の状態。ビューの資源と同じ寿命で、リサイズ・ビュー解放で解放する。
struct RayTracingViewState {
    RayDebugViewResources debug; ///< 交差診断表示のビュー別資源。
    RayReflectionViewResources reflection; ///< レイ反射のビュー別資源・履歴。
    bool reflectionCovered = false; ///< 対象集合の被覆がレイ反射の条件を満たすか。ビューの準備のたびに戻す。
    RayPathViewResources path; ///< パストレーシングのビュー別資源・履歴。
    bool pathCovered = false; ///< 対象集合の被覆がパストレーシングの条件を満たすか。ビューの準備のたびに戻す。
    bool pathPrepared = false; ///< パストレーシングの GPU 資源が今回のビューで揃ったか。ビューの準備のたびに戻す。

    /// @brief ビューの準備の開始時に、前フレームの CPU シーン・GPU 公開結果・準備結果を捨てる。履歴と資源は残す。
    FBZZ_GRAPHICS_API void BeginFrame();

    /// @brief ビュー別の RT 資源をすべて解放し、既定値へ戻す。
    /// @param[in,out] resources 資源の管理器。
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);
};

/// @brief 共有で持つ RayTracing の状態。ResourceManager と同じ寿命で、実験機能の許可を外したときに解放する。
struct RayTracingSharedState {
    RayGeometryCache geometry; ///< BLAS・TLAS・ヒット表を版つきで共有するキャッシュ。
    ResourceHandle<ShaderTag> debugShader; ///< レイ追跡結果の診断表示に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> reflectionShader; ///< レイによる反射光の計算に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> reflectionReconstructionShader; ///< レイ反射結果の再構成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> pathShader; ///< パストレーシングの記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> pathResolveShader; ///< パストレーシング結果の解決に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> gameReconstructionShader; ///< ゲーム用レイ描画結果の再構成に使うシェーダーのハンドル。
    ResourceHandle<PipelineStateTag> pathResolvePSO; ///< パストレーシング結果の解決に使うパイプライン状態のハンドル。

    /// @brief 共有の RT 資源 (幾何キャッシュ・シェーダー・PSO) をすべて解放し、ハンドルを既定値へ戻す。
    /// @param[in,out] resources 資源の管理器。
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);
};

/// @param[in,out] view 状態を預けるビューの資源。
/// @return ビューの RT 状態。無ければ既定値で作る。
[[nodiscard]] FBZZ_GRAPHICS_API RayTracingViewState& RayTracingView(RenderViewResources& view);

/// @param[in] view 状態を預けたビューの資源。
/// @return ビューの RT 状態。RT 拡張が一度も準備していないビューでは nullptr。作らない。
[[nodiscard]] FBZZ_GRAPHICS_API const RayTracingViewState* FindRayTracingView(const RenderViewResources& view);

/// @param[in,out] shared 状態を預ける共有資源。
/// @return 共有の RT 状態。無ければ既定値で作る。
[[nodiscard]] FBZZ_GRAPHICS_API RayTracingSharedState& RayTracingShared(CommonRenderResources& shared);

/// @param[in] shared 状態を預けた共有資源。
/// @return 共有の RT 状態。RT 拡張が一度も準備していなければ nullptr。作らない。
[[nodiscard]] FBZZ_GRAPHICS_API const RayTracingSharedState* FindRayTracingShared(const CommonRenderResources& shared);

} // namespace fbzz::renderer
