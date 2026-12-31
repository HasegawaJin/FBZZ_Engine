/// @file    RayPathOutputPasses.hpp
/// @brief   パストレースの結果を HDR へ書き出す 2 つのパス (色の全画素への転写と、一次ヒットの深度での解決)。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/PathTracing/RayPathTraceResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

namespace fbzz::renderer {

/// @brief パストレースの色を、深度を使わずに HDR の全画素へ転写するパス。
/// @note 最遠値 0 は通常の Reversed-Z 比較を通らないため、深度で解決する前に色を全画素へ書く。
/// @note RenderPassWith で書いたパス。申告は決まった資源だけなので Plan を持たない (計画は毎フレーム行う)。
class RayPathColorPass final : public RenderPassWith<RayPathColorPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
    };

    /// @param[in] state ビューのパストレース資源。トレースが成功したか (dispatchSucceeded) を記録の時点で読む。パイプラインの実行が終わるまで生きること。
    /// @param[in] shader 色を全画面で写すシェーダー。
    /// @param[in] pipelineState 全画面描画のパイプライン状態。
    RayPathColorPass(const RayPathViewResources& state, ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
        : m_state(state), m_shader(shader), m_pipelineState(pipelineState) {}
    std::string_view Name() const override { return passname::RAY_PATH_COLOR; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    const RayPathViewResources& m_state; ///< ビューのパストレース資源 (非所有)。
    ResourceHandle<ShaderTag> m_shader; ///< 色を写すシェーダー。
    ResourceHandle<PipelineStateTag> m_pipelineState; ///< 全画面描画のパイプライン状態。
};
FBZZ_DECLARE_PASS_WITH(RayPathColorPass, FBZZ_GRAPHICS_TEMPLATE_API);

/// @brief 一次ヒットの深度で試験し、パストレースの色で HDR の該当画素だけを上書きするパス。
/// @note 深度試験は一部の画素だけを上書きするので、RayPathColorPass のクリアと転写を先に済ませる (HDR を読み書きで申告して順序を保つ)。
/// @note RenderPassWith で書いたパス。申告は決まった資源だけなので Plan を持たない (計画は毎フレーム行う)。
class RayPathResolvePass final : public RenderPassWith<RayPathResolvePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
    };

    /// @param[in] state ビューのパストレース資源。トレースが成功したか (dispatchSucceeded) を記録の時点で読む。パイプラインの実行が終わるまで生きること。
    /// @param[in] shader 一次ヒットの深度を書きながら色を写す解決のシェーダー。
    /// @param[in] pipelineState 深度試験を有効にした解決のパイプライン状態。
    RayPathResolvePass(const RayPathViewResources& state, ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
        : m_state(state), m_shader(shader), m_pipelineState(pipelineState) {}
    std::string_view Name() const override { return passname::RAY_PATH_RESOLVE; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    const RayPathViewResources& m_state; ///< ビューのパストレース資源 (非所有)。
    ResourceHandle<ShaderTag> m_shader; ///< 解決のシェーダー。
    ResourceHandle<PipelineStateTag> m_pipelineState; ///< 解決のパイプライン状態。
};
FBZZ_DECLARE_PASS_WITH(RayPathResolvePass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
