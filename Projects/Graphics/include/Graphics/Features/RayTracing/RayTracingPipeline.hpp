/// @file    RayTracingPipeline.hpp
/// @brief   静的 Ray Scene の共有準備とビュー別の交差診断パス。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Scene/RayGeometryCache.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionResources.hpp>
#include <Graphics/Features/RayTracing/PathTracing/RayPathTraceResources.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {
struct RenderViewResources;
struct CommonRenderResources;
struct OpaqueRenderPlan;
struct ViewPipelineExtensions;
struct ComputeCall;

enum class ProjectRayQueryStatus : uint8_t {
    NOT_REQUESTED,
    UNSUPPORTED,
    DISABLED,
    PREPARATION_FAILED,
    READY
};

/// @brief プロジェクトの各パスが同じフレームに参照する Ray Scene の公開結果。
/// @note ハンドルは借用。準備したビューの記録終了後に保持しない。
struct ProjectRayQueryScene {
    ProjectRayQueryStatus status = ProjectRayQueryStatus::NOT_REQUESTED; ///< 機能・許可・準備を区別する状態。
    RaySceneGpu gpu; ///< 当該対象集合の TLAS と表、および間接参照資源。
    bool coverageComplete = false; ///< レイヤー内の形状と標準 PBR 材質に未対応入力がなかったか。

    /// @param[in,out] pipeline 当該ビューのグラフ。準備グラフで記録済みの資源を取り込む。
    /// @param[in] resources GPU 資源を準備した管理器。
    FBZZ_GRAPHICS_API void DeclareResources(RenderPipeline& pipeline, ResourceManager& resources) const;
    /// @param[in,out] builder 照会を実行するプロジェクトパスの申告先。
    FBZZ_GRAPHICS_API void DeclareReads(PassBuilder& builder) const;
    /// @param[in] resources 同じパスで申告した資源の参照先。
    /// @param[in,out] call 照会を実行する DIRECT キューの呼び出し。既存の出力や定数を保持する。
    /// @return TLAS のある非空シーンの束縛に成功した場合だけ true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Bind(const PassResources& resources, ComputeCall& call) const;
};

/// @param[in,out] context 当該フレームの抽出済みシーンと照会対象のレイヤーを持つ描画文脈。
/// @param[in,out] shared シーン間で BLAS/TLAS を再利用する GPU 資源の所有者。
/// @param[in] requested 実際にレイ照会を行うパスを登録する場合に true。
/// @return 準備状態と借用ハンドル。空集合は READY になり、TLAS の構築を省く。
[[nodiscard]] FBZZ_GRAPHICS_API ProjectRayQueryScene PrepareProjectRayQueryScene(RenderPassContext& context,
    CommonRenderResources& shared, bool requested);

/// @param[in] context 描画方式・プロジェクトの要求・実験機能の許可を持つビュー。
/// @return 当該ビューがレイ照会向けの変形・材質・LOD データを抽出するか。
[[nodiscard]] FBZZ_GRAPHICS_API bool NeedsRaySceneInputs(const RenderPassContext& context);

struct RayDebugViewResources {
    ResourceHandle<TextureTag> output; ///< レイの交差診断画像を受け取る、このビューのテクスチャ。
    ResourceHandle<ConstantBufferTag> constants; ///< 交差診断シェーダーのビュー・シーン入力を渡す定数バッファ。
    uint32_t width = 0; ///< 診断出力の幅 [px]。
    uint32_t height = 0; ///< 診断出力の高さ [px]。
    RayScene scene; ///< このビューの対象集合から抽出した CPU 側のレイシーン。
    RaySceneGpu gpu; ///< 同じレイシーンの TLAS とヒット表を参照する GPU 公開結果。
};

[[nodiscard]] FBZZ_GRAPHICS_API bool IsRayDebugView(ViewMode mode);
/// @note Enables shared point diffuse only for a typed finite b8 snapshot and live, dimension-correct irradiance/SH inputs.
[[nodiscard]] FBZZ_GRAPHICS_API bool IsRayDiffuseIndirectReady(const RenderPassContext& context, const RenderViewResources& view);
/// @note 実験 RT のセッション許可なしでは資源を生成せず false。未対応 GPU / shader / 入力失敗でも false。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareRayDebugView(RenderPassContext& context,
    RenderViewResources& view, CommonRenderResources& shared);
/// @pre PrepareRayDebugView が成功済み。outputName は当該ビューの LDR チェーン終端。
FBZZ_GRAPHICS_API void BuildRayDebugPipeline(RenderPipeline& pipeline, RenderViewResources& view,
    CommonRenderResources& shared, ResourceManager& resources, std::string_view outputName);
/// @note 保証済み PBR と滑らかな Hybrid 誘電体の被覆を確認し、未対応表面・照明・資源失敗では従来反射へ戻す。
/// @note 実験 RT のセッション許可なしでは Scene 走査・AS 構築・専用資源生成を行わない。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareRayReflectionView(RenderPassContext& context,
    RenderViewResources& view, CommonRenderResources& shared, const OpaqueRenderPlan& opaquePlan);
/// @pre PrepareRayReflectionView が成功済み。GBuffer の書き込み後、DeferredLighting より前に登録する。
FBZZ_GRAPHICS_API void BuildRayReflectionPipeline(RenderPipeline& pipeline, RenderViewResources& view,
    CommonRenderResources& shared, RenderPassContext& context);
/// @note 初期 REFERENCE の静的 PBR・発光三角形・方向光・定数環境だけを許可する。
/// @note 実験 RT のセッション許可なしでは Scene 走査・AS 構築・専用資源生成を行わない。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareRayPathView(RenderPassContext& context,
    RenderViewResources& view, CommonRenderResources& shared);
/// @pre PrepareRayPathView が成功済み。Raster 照明・TAA・HDR 拡張を登録しない。
FBZZ_GRAPHICS_API void BuildRayPathViewPipeline(RenderPipeline& pipeline, RenderPassContext& context,
    RenderViewResources& view, CommonRenderResources& shared, const ViewPipelineExtensions& extensions);
} // namespace fbzz::renderer
