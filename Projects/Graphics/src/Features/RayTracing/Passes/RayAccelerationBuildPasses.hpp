/// @file    RayAccelerationBuildPasses.hpp
/// @brief   加速構造 (BLAS・TLAS) を描画グラフの中で構築する 2 つのパス。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note 構築を予約するのは RayTracingScene。パスを足すのは TLAS を最初に取り込むビューのグラフ (RayTracingScene::AddPendingBuilds)。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <optional>
#include <string>
#include <vector>

namespace fbzz::renderer {

/// @brief 形状 1 つの BLAS (下位の加速構造) を構築するパス。頂点 (とインデックス) を読み、BLAS を書く。
/// @note RenderPassWith で書いたパス。申告がパス自身の引数 (資源の ID) で決まるので Plan を持たない (計画は毎フレーム行う)。
/// @note 構築を 1 度しか記録できないため、最終出力に寄与しなくても除外しない (AllowCulling が false)。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#buildraytracingaccelerationstructure BuildRaytracingAccelerationStructure
class RayBlasBuildPass final : public RenderPassWith<RayBlasBuildPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 加速構造の窓口 (RayTracing)・資源の管理器。
    };

    /// @brief パスが申告する資源の ID の組。
    struct Ids {
        GraphAccelId bottomLevel; ///< 構築する BLAS。
        GraphBufferId vertices; ///< 構築が読む頂点バッファ。
        std::optional<GraphBufferId> indices; ///< 構築が読むインデックスバッファ。インデックスの無い形状は空。
    };

    /// @param[in] ids 構築する BLAS と構築の入力の ID。
    explicit RayBlasBuildPass(const Ids& ids) : m_name("Build" + std::string(ids.bottomLevel.Name())), m_ids(ids) {}
    std::string_view Name() const override { return m_name; }
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_name; ///< パス名 ("BuildRayBLAS<形状の番号>")。
    Ids m_ids; ///< 申告する資源の ID。
};
FBZZ_DECLARE_PASS_WITH(RayBlasBuildPass, FBZZ_GRAPHICS_TEMPLATE_API);

/// @brief TLAS (最上位の加速構造) を構築するパス。すべての BLAS を読み、ビューが TRACE_READ で読む TLAS を書く。
/// @note RenderPassWith で書いたパス。申告がパス自身の引数 (資源の ID) で決まるので Plan を持たない。
/// @note 構築を 1 度しか記録できないため、最終出力に寄与しなくても除外しない (AllowCulling が false)。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#buildraytracingaccelerationstructure BuildRaytracingAccelerationStructure
class RayTlasBuildPass final : public RenderPassWith<RayTlasBuildPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 加速構造の窓口 (RayTracing)・資源の管理器。
    };

    /// @param[in] topLevel 構築する TLAS。取り込むビューが TRACE_READ で読む ID と同じもの。
    /// @param[in] bottomLevels TLAS のインスタンスが参照する BLAS の ID。構築の入力として読む。
    RayTlasBuildPass(GraphAccelId topLevel, std::vector<GraphAccelId> bottomLevels)
        : m_name("Build" + std::string(topLevel.Name())), m_topLevel(topLevel), m_bottomLevels(std::move(bottomLevels)) {}
    std::string_view Name() const override { return m_name; }
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_name; ///< パス名 ("Build" + TLAS の ID の名前)。
    GraphAccelId m_topLevel; ///< 構築する TLAS。
    std::vector<GraphAccelId> m_bottomLevels; ///< 構築が読む BLAS。
};
FBZZ_DECLARE_PASS_WITH(RayTlasBuildPass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
